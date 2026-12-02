"""Realistic unattended multi-hour TF-card reader soak test for SF32LB57 EPD V1.1.

Drives real user reading sessions on a live TEST_DEBUG=1 (+ INPUT_TEST=1) device
over UART (`tp_ctrl` + `ui_state` + `mem_state` + `epd_stats` + `pm_dump`),
continuously monitoring every byte of UART output on a background thread.

Key capabilities:
  - Prevents auto-lock / deep sleep (verifies & sets Screen sleep / System sleep = Never)
  - Rotates across real books on the TF card across all bookshelf pages
  - Simulates realistic human reading cadence (normal reading, deep pauses,
    brief skimming bursts, look-back pages, mix of right/left taps & horizontal swipes)
  - Exercises mid-reading menu actions: font size changes (36px..60px), line spacing,
    margins, TOC chapter jumps, bookshelf returns, and periodic Home/Settings switches
  - Real-time UART anomaly detection (HardFault/assert/reboot, `font memory denied`,
    `reader failure ... selected=1`, `reader resource_block ... required=1`,
    UI error popups, EPD refresh errors, memory leaks, UI freezes)
  - Emits continuous uart.log, events.jsonl, and live summary.json; fails fast with a
    full diagnostic bundle on the first real defect so bugs can be fixed immediately.
"""

import argparse
import codecs
from collections import deque
from datetime import datetime
import json
import os
from pathlib import Path
import random
import re
import sys
import threading
from time import monotonic, sleep

import serial

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from desktop_smoke import sftool_soft_reset

LABEL_RE = re.compile(r"ui_label \[(-?\d+),(-?\d+),(-?\d+),(-?\d+)\] ([^\r\n]*)")
UI_STATE_RE = re.compile(r"ui_state locked=(\d+) modal=(\d+) center=(\d+) navigation=(\d+)")
EPD_STATS_RE = re.compile(
    r"epd_stats last_mode=(\w+)[^\r\n]*[\r\n]+epd_stats completed=(\d+).*? errors=(\d+)"
)
MEM_STATE_RE = re.compile(
    r"mem_state initialized=(\d+).*?owners=(\d+)/(\d+).*?errors=(\d+)"
)
MEM_HEAP_RE = re.compile(
    r"mem_heap id=(\d+) name=(\S+).*?capacity=(\d+).*?unavailable=(\d+).*?free=(\d+).*?active=(\d+).*?blocks=(\d+)"
)
MEM_RES_RE = re.compile(
    r"mem_resources activities=(\d+) providers=(\d+) resources=(\d+) refs=(\d+) "
    r"physical=(\d+) reclaimed=(\d+) loads=(\d+) failed=(\d+)"
)
FRAME_LOG_RE = re.compile(
    r"reader frame session=(\d+) intent=(\d+) required=(\d+).*?"
    r"resources_ms=(\d+) raster_ms=(\d+) bytes=(\d+)"
)
REQUEST_LOG_RE = re.compile(
    r"reader request session=(\d+) intent=(\d+) kind=(\S+).*?enqueue_ms=(\d+)"
)
READY_LOG_RE = re.compile(
    r"reader ready session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) tick=(\d+) "
    r"runs=(\d+) text_bytes=(\d+) images=(\d+) source=\S+ prepared=(\d+)"
)
COMMIT_LOG_RE = re.compile(
    r"reader commit session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) "
    r"ready_to_ui_ms=(\d+) bind_ms=(\d+) draw_wait_ms=(\d+) total_ms=(\d+)"
)
PANEL_LOG_RE = re.compile(
    r"books panel page=(\d+) commit_to_idle_ms=(\d+) font_scope=(\S+) "
    r"glyph_hit=(\d+) glyph_miss=(\d+) source_calls=(\d+) source_ms=(\d+) prepare_fail=(\d+)"
)
TARGET_DETAIL_RE = re.compile(
    r"reader target_detail page=(\d+) read_ms=(\d+) layout_ms=(\d+) metric_ms=(\d+) "
    r"metric_calls=(\d+) warm_bytes=(\d+) record_wait_ms=(\d+) glyph_wait_ms=(\d+)"
)
NEAR_DETAIL_RE = re.compile(
    r"reader near_detail session=(\d+) intent=(\d+) page=(\d+).*?total_ms=(\d+) "
    r"read_ms=(\d+) metric_ms=(\d+) layout_ms=(\d+) record_wait_ms=(\d+) glyph_wait_ms=(\d+).*?"
    r"next_queued=(\d+) next_ready=(\d+)"
)
FONT_WAIT_RE = re.compile(r"reader font_wait session=(\d+) intent=(\d+).*?elapsed_ms=(\d+)")
READER_WAIT_RE = re.compile(r"reader wait session=(\d+) intent=(\d+) ms=(\d+)")
IMAGE_DONE_RE = re.compile(r"reader image record=(\d+) result=(-?\d+) ms=(\d+)")
SHELF_PAGE_RE = re.compile(r"^(\d+)\s*/\s*(\d+)$")
PERCENT_RE = re.compile(r"^(\d+)%$")
FONT_PX_RE = re.compile(r"^(\d+)px$")

FATAL_UART_PATTERNS = [
    ("crash_or_assert", re.compile(
        r"HardFault|UsageFault|BusFault|MemManage|dump_stack|Backtrace|"
        r"Assertion failed|RT_ASSERT|\bpsr:\s*0x|\bpc:\s*0x|watchdog", re.I
    )),
    ("unexpected_reboot", re.compile(r"\bepd_boot:\s+target=")),
    ("font_memory_denied", re.compile(r"font memory denied\b")),
    ("reader_fg_failure", re.compile(r"reader failure\b.*\bselected=1\b")),
    ("reader_fg_resource_block", re.compile(r"reader resource_block\b.*\brequired=1\b")),
    ("reader_request_rejected", re.compile(r"reader request_rejected\b")),
    ("reader_font_apply_failed", re.compile(r"reader font apply\b.*\bresult=failed\b")),
    ("reader_page_error", re.compile(r"reader page_error\b")),
    ("books_history_save_failed", re.compile(r"books: history save failed:")),
]

TRACKED_UART_PATTERNS = [
    ("font_oom_rescue", re.compile(r"reader font_oom_rescue\b")),
    ("frame_memory", re.compile(r"reader frame_memory\b")),
    ("near_block", re.compile(r"reader near_block\b")),
    ("font_wait", re.compile(r"reader font_wait\b")),
    ("reserve_expand_failed", re.compile(r"resource reserve_expand_failed\b")),
    ("cleanup_done", re.compile(r"\[document\] cleanup_done\b")),
]

UI_ERROR_KEYWORDS = (
    "字体内存不足",
    "文档处理内存申请失败",
    "请返回书架重新打开",
    "进度保存失败",
    "内存不足",
    "打开失败",
    "无法打开",
    "加载失败",
    "读取失败",
    "翻页失败",
    "存储不可用",
    "请重新打开",
    "扫描失败",
    "Font memory",
    "Out of memory",
    "Failed to open",
)

TF_PROMPT_KEYWORDS = ("是否加载 TF 卡内应用", "Load apps from the TF card")


class SoakFailure(RuntimeError):
    def __init__(self, category, detail):
        super().__init__(f"[{category}] {detail}")
        self.category = category
        self.detail = detail


class LiveConsole:
    """Continuous UART reader + command runner with real-time anomaly scanning."""

    def __init__(self, port, baud, log_path, on_event):
        self.port_name = port
        self.baud = baud
        self.log_path = log_path
        self.on_event = on_event
        self.ser = None
        self.log_file = None
        self._stop = threading.Event()
        self._thread = None
        self._lock = threading.Lock()
        self._rx_buf = bytearray()
        self._rx_base = 0
        self._recent_lines = deque(maxlen=300)
        self._line_partial = ""
        self._decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
        self.watching_fatal = False
        self.fatal_hit = None
        self.tracked_counts = {name: 0 for name, _ in TRACKED_UART_PATTERNS}
        self._expand_fail_times = deque(maxlen=40)
        self.frame_samples = 0
        self.max_raster_ms = 0
        self.max_resources_ms = 0
        self._telemetry = deque(maxlen=600)
        self._telemetry_seq = 0

    def telemetry_seq(self):
        with self._lock:
            return self._telemetry_seq

    def telemetry_since(self, seq):
        with self._lock:
            return [ev for ev in self._telemetry if ev["seq"] > seq]

    def _record_telemetry(self, kind, data):
        with self._lock:
            self._telemetry_seq += 1
            self._telemetry.append({
                "seq": self._telemetry_seq,
                "ts": monotonic(),
                "kind": kind,
                **data,
            })

    def open(self):
        self.log_file = self.log_path.open("ab")
        self.ser = serial.Serial(baudrate=self.baud, timeout=0.05, write_timeout=2)
        self.ser.port = self.port_name
        self.ser.dtr = False
        self.ser.rts = False
        self.ser.open()
        self._stop.clear()
        self._thread = threading.Thread(target=self._reader_loop, name="uart-rx", daemon=True)
        self._thread.start()

    def close(self):
        self._stop.set()
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=2.0)
        if self.ser and self.ser.is_open:
            self.ser.close()
        if self.log_file:
            self.log_file.close()

    def _reader_loop(self):
        while not self._stop.is_set():
            try:
                waiting = self.ser.in_waiting
                data = self.ser.read(waiting or 1)
            except Exception as err:
                if not self._stop.is_set():
                    with self._lock:
                        if self.fatal_hit is None:
                            self.fatal_hit = ("serial_error", str(err))
                break
            if not data:
                continue
            now_ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
            with self._lock:
                self._rx_buf.extend(data)
                if len(self._rx_buf) > 256 * 1024:
                    drop = len(self._rx_buf) - 128 * 1024
                    del self._rx_buf[:drop]
                    self._rx_base += drop
            text = self._decoder.decode(data, final=False)
            self._line_partial += text
            lines = self._line_partial.splitlines(keepends=True)
            self._line_partial = ""
            if lines and not lines[-1].endswith(("\n", "\r")):
                self._line_partial = lines.pop()
            for raw in lines:
                clean = raw.rstrip("\r\n")
                stamped = f"[{now_ts}] {clean}\n".encode("utf-8", errors="replace")
                self.log_file.write(stamped)
                if not clean:
                    continue
                with self._lock:
                    self._recent_lines.append(f"[{now_ts}] {clean}")
                self._inspect_line(clean)
            self.log_file.flush()

    def _inspect_line(self, line):
        m = FRAME_LOG_RE.search(line)
        if m:
            self.frame_samples += 1
            res_ms, ras_ms = int(m[4]), int(m[5])
            if res_ms > self.max_resources_ms:
                self.max_resources_ms = res_ms
            if ras_ms > self.max_raster_ms:
                self.max_raster_ms = ras_ms
            self._record_telemetry("frame", {
                "session": int(m[1]), "intent": int(m[2]), "required": int(m[3]),
                "resources_ms": res_ms, "raster_ms": ras_ms, "bytes": int(m[6]),
            })
        elif (m := COMMIT_LOG_RE.search(line)):
            self._record_telemetry("commit", {
                "session": int(m[1]), "intent": int(m[2]),
                "request_to_ready_ms": int(m[3]), "ready_to_ui_ms": int(m[4]),
                "bind_ms": int(m[5]), "draw_wait_ms": int(m[6]), "total_ms": int(m[7]),
            })
        elif (m := PANEL_LOG_RE.search(line)):
            self._record_telemetry("panel", {
                "page": int(m[1]), "commit_to_idle_ms": int(m[2]), "font_scope": m[3],
                "glyph_hit": int(m[4]), "glyph_miss": int(m[5]),
                "source_calls": int(m[6]), "source_ms": int(m[7]), "prepare_fail": int(m[8]),
            })
        elif (m := READY_LOG_RE.search(line)):
            self._record_telemetry("ready", {
                "session": int(m[1]), "intent": int(m[2]),
                "request_to_ready_ms": int(m[3]), "runs": int(m[5]),
                "text_bytes": int(m[6]), "images": int(m[7]), "prepared": int(m[8]),
            })
        elif (m := REQUEST_LOG_RE.search(line)):
            self._record_telemetry("request", {
                "session": int(m[1]), "intent": int(m[2]),
                "req_kind": m[3], "enqueue_ms": int(m[4]),
            })
        elif (m := TARGET_DETAIL_RE.search(line)):
            self._record_telemetry("target_detail", {
                "page": int(m[1]), "read_ms": int(m[2]), "layout_ms": int(m[3]),
                "metric_ms": int(m[4]), "record_wait_ms": int(m[7]), "glyph_wait_ms": int(m[8]),
            })
        elif (m := NEAR_DETAIL_RE.search(line)):
            self._record_telemetry("near_detail", {
                "page": int(m[3]), "total_ms": int(m[4]), "read_ms": int(m[5]),
                "metric_ms": int(m[6]), "layout_ms": int(m[7]),
                "record_wait_ms": int(m[8]), "glyph_wait_ms": int(m[9]),
                "next_queued": int(m[10]), "next_ready": int(m[11]),
            })
        elif (m := FONT_WAIT_RE.search(line)):
            self._record_telemetry("font_wait", {"elapsed_ms": int(m[3])})
        elif (m := READER_WAIT_RE.search(line)):
            self._record_telemetry("reader_wait", {"ms": int(m[3])})
        elif (m := IMAGE_DONE_RE.search(line)):
            self._record_telemetry("image_done", {"result": int(m[2]), "ms": int(m[3])})
        elif "reader input_wait " in line:
            self._record_telemetry("input_wait", {"line": line})
        for name, pat in TRACKED_UART_PATTERNS:
            if pat.search(line):
                self.tracked_counts[name] += 1
                if name != "font_wait":
                    self._record_telemetry(name, {"line": line})
                self.on_event("uart_signal", {"kind": name, "line": line})
                if name == "reserve_expand_failed" and self.watching_fatal:
                    now = monotonic()
                    self._expand_fail_times.append(now)
                    if len(self._expand_fail_times) >= 35 and (now - self._expand_fail_times[0]) <= 3.0:
                        with self._lock:
                            if self.fatal_hit is None:
                                self.fatal_hit = (
                                    "reserve_expand_livelock",
                                    f"35+ reserve_expand_failed within {now - self._expand_fail_times[0]:.2f}s: {line}",
                                )
                        self.on_event("fatal_uart", {"kind": "reserve_expand_livelock", "line": line})
        if not self.watching_fatal:
            return
        for name, pat in FATAL_UART_PATTERNS:
            if pat.search(line):
                with self._lock:
                    if self.fatal_hit is None:
                        self.fatal_hit = (name, line)
                self.on_event("fatal_uart", {"kind": name, "line": line})
                break

    def check_fatal(self):
        with self._lock:
            hit = self.fatal_hit
        if hit:
            raise SoakFailure(hit[0], hit[1])

    def recent_lines(self, count=120):
        with self._lock:
            return list(self._recent_lines)[-count:]

    def command(self, cmd, expected, timeout=6.0, settle=0.15, retries=2):
        for attempt in range(retries + 1):
            self.check_fatal()
            with self._lock:
                start_abs = self._rx_base + len(self._rx_buf)
            now_ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
            suffix = "" if attempt == 0 else f" (retry {attempt})"
            self.log_file.write(f"[{now_ts}] >>> {cmd}{suffix}\n".encode("utf-8"))
            self.log_file.flush()
            if attempt > 0:
                self.ser.write(b"\r")
                self.ser.flush()
                sleep(0.05)
                with self._lock:
                    start_abs = self._rx_base + len(self._rx_buf)
            self.ser.write(cmd.encode("ascii") + b"\r")
            self.ser.flush()
            deadline = monotonic() + timeout
            last_len = 0
            last_change = monotonic()
            matched_at = None
            tx_corrupted = False
            while monotonic() < deadline:
                self.check_fatal()
                with self._lock:
                    rel = max(0, start_abs - self._rx_base)
                    chunk = bytes(self._rx_buf[rel:])
                now = monotonic()
                if len(chunk) != last_len:
                    last_len = len(chunk)
                    last_change = now
                decoded = chunk.decode("utf-8", errors="replace")
                m = re.search(expected, decoded)
                if m:
                    if matched_at is None:
                        matched_at = now
                    prompt_after = re.search(r"msh [^\r\n>]*>", decoded[m.end():]) is not None
                    if prompt_after or (now - last_change) >= settle or (now - matched_at) >= max(settle, 0.5):
                        return decoded
                if attempt < retries and "command not found." in decoded:
                    tx_corrupted = True
                    break
                sleep(0.04)
            if tx_corrupted:
                self.on_event("uart_tx_retry", {"cmd": cmd, "attempt": attempt + 1, "reason": "command_not_found"})
                continue
            if attempt < retries:
                # 1Mbps USB-UART without flow control occasionally drops the trailing '\r'
                # (leaving the command sitting in finsh's line buffer) or corrupts bytes
                # without triggering 'command not found.'. Probe with a bare '\r':
                # - If the buffered command executes and matches `expected`, recover in place
                #   without re-sending (prevents duplicate taps/swipes).
                # - If the shell responds with a prompt or 'command not found.', the shell is
                #   alive and the previous TX was lost/corrupted -> retry.
                # - If the shell doesn't even respond to bare '\r', fail fast as a real hang.
                with self._lock:
                    flush_abs = self._rx_base + len(self._rx_buf)
                flush_ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
                self.log_file.write(f"[{flush_ts}] >>> <flush \\r after timeout for {cmd}>\n".encode("utf-8"))
                self.log_file.flush()
                self.ser.write(b"\r")
                self.ser.flush()
                flush_deadline = monotonic() + 1.2
                flush_last_len = last_len
                flush_last_change = monotonic()
                flush_matched_at = None
                shell_alive = False
                while monotonic() < flush_deadline:
                    self.check_fatal()
                    with self._lock:
                        rel_all = max(0, start_abs - self._rx_base)
                        chunk_all = bytes(self._rx_buf[rel_all:])
                        rel_flush = max(0, flush_abs - self._rx_base)
                        chunk_flush = bytes(self._rx_buf[rel_flush:])
                    now = monotonic()
                    if len(chunk_all) != flush_last_len:
                        flush_last_len = len(chunk_all)
                        flush_last_change = now
                    decoded_all = chunk_all.decode("utf-8", errors="replace")
                    decoded_flush = chunk_flush.decode("utf-8", errors="replace")
                    m = re.search(expected, decoded_all)
                    if m:
                        if flush_matched_at is None:
                            flush_matched_at = now
                            flush_deadline = max(flush_deadline, now + max(settle, 0.5) + 0.1)
                        prompt_after = re.search(r"msh [^\r\n>]*>", decoded_all[m.end():]) is not None
                        if prompt_after or (now - flush_last_change) >= settle or (now - flush_matched_at) >= max(settle, 0.5):
                            self.on_event("uart_tx_flush_recovered", {"cmd": cmd, "attempt": attempt})
                            return decoded_all
                    elif "command not found." in decoded_flush or re.search(r"msh [^\r\n>]*>", decoded_flush):
                        shell_alive = True
                        break
                    sleep(0.04)
                if shell_alive:
                    self.on_event("uart_tx_retry", {"cmd": cmd, "attempt": attempt + 1, "reason": "timeout_flush"})
                    continue
            with self._lock:
                rel = max(0, start_abs - self._rx_base)
                decoded = bytes(self._rx_buf[rel:]).decode("utf-8", errors="replace")
            raise SoakFailure(
                "command_timeout",
                f"Command {cmd!r} timed out after {timeout}s waiting for {expected!r}; tail={decoded[-240:]!r}",
            )

    def dwell(self, seconds):
        """Sleep like a human while checking fatal UART signals every 200ms."""
        end = monotonic() + seconds
        while monotonic() < end:
            self.check_fatal()
            sleep(min(0.2, max(0.02, end - monotonic())))


def parse_labels(tree):
    items = []
    for x1, y1, x2, y2, text in LABEL_RE.findall(tree):
        x1, y1, x2, y2 = int(x1), int(y1), int(x2), int(y2)
        items.append({
            "x1": x1, "y1": y1, "x2": x2, "y2": y2,
            "cx": (x1 + x2) // 2, "cy": (y1 + y2) // 2,
            "text": text.strip(),
        })
    return items


def find_label(labels, *names, substr=False):
    for item in labels:
        t = item["text"]
        for name in names:
            if (name in t) if substr else (t == name):
                return item
    return None


def parse_ui_flags(tree):
    m = UI_STATE_RE.search(tree)
    if not m:
        return None
    return {
        "locked": int(m[1]),
        "modal": int(m[2]),
        "center": int(m[3]),
        "navigation": int(m[4]),
    }


def parse_mem_state(raw):
    info = {"heaps": {}, "resources": {}}
    m = MEM_STATE_RE.search(raw)
    if m:
        info["initialized"] = int(m[1])
        info["owners_used"] = int(m[2])
        info["owners_cap"] = int(m[3])
        info["protocol_errors"] = int(m[4])
    for hm in MEM_HEAP_RE.finditer(raw):
        info["heaps"][hm[2]] = {
            "id": int(hm[1]),
            "capacity": int(hm[3]),
            "unavailable": int(hm[4]),
            "free": int(hm[5]),
            "active": int(hm[6]),
            "blocks": int(hm[7]),
        }
    rm = MEM_RES_RE.search(raw)
    if rm:
        info["resources"] = {
            "activities": int(rm[1]),
            "providers": int(rm[2]),
            "resources": int(rm[3]),
            "refs": int(rm[4]),
            "physical": int(rm[5]),
            "reclaimed": int(rm[6]),
            "loads": int(rm[7]),
            "failed": int(rm[8]),
        }
    return info


def parse_epd_stats(raw):
    m = EPD_STATS_RE.search(raw)
    if not m:
        return None
    return {"last_mode": m[1], "completed": int(m[2]), "errors": int(m[3])}


class ReaderSoakRunner:
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        run_id = datetime.now().strftime("%Y%m%d-%H%M%S")
        self.out_dir = (args.output or (ROOT / "outputs" / "hardware-soak" / run_id))
        self.out_dir.mkdir(parents=True, exist_ok=True)
        self.events_path = self.out_dir / "events.jsonl"
        self.summary_path = self.out_dir / "summary.json"
        self.uart_path = self.out_dir / "uart.log"
        self.console = LiveConsole(args.port, args.baud, self.uart_path, self.log_event)

        self.started_at = monotonic()
        self.deadline = self.started_at + args.duration_hours * 3600.0
        self.books_opened = 0
        self.books_seen = []
        self.pages_forward = 0
        self.pages_back = 0
        self.swipes_used = 0
        self.taps_used = 0
        self.font_changes = 0
        self.layout_changes = 0
        self.toc_jumps = 0
        self.app_switches = 0
        self.epd_errors_baseline = 0
        self.mem_baseline = None
        self.min_psram_free = None
        self.min_lv_psram_free = None
        self.min_sram_free = None
        self.max_acpu_used = 0
        self.max_owners = 0
        self.last_mem = None
        self.current_book = None
        self.status = "running"
        self.failure_info = None
        self.font_sizes_cycle = ["36px", "40px", "44px", "48px", "52px", "56px"]
        self.turn_interval = getattr(args, "turn_interval", 1.0)
        self.slow_threshold_ms = getattr(args, "slow_turn_threshold_ms", 1000)
        self.turn_e2e_samples = []
        self.turn_fw_samples = []
        self.turn_within_1s = 0
        self.turn_over_1s = 0
        self.turn_dropped = 0
        self.turn_prepared_hits = 0
        self.turn_prepared_misses = 0
        self.slow_reason_counts = {}
        self.per_book_turns = {}
        self.worst_turns = []

    def _turn_latency_summary(self):
        samples = sorted(self.turn_e2e_samples)
        fw_samples = sorted(self.turn_fw_samples)

        def pct(arr, p):
            if not arr:
                return 0
            idx = min(len(arr) - 1, int(round((len(arr) - 1) * p)))
            return arr[idx]

        prep_total = self.turn_prepared_hits + self.turn_prepared_misses
        total = self.turn_within_1s + self.turn_over_1s
        return {
            "target_interval_s": self.turn_interval,
            "slow_threshold_ms": self.slow_threshold_ms,
            "measured_turns": total,
            "within_1s": self.turn_within_1s,
            "over_1s": self.turn_over_1s,
            "within_1s_pct": round(100.0 * self.turn_within_1s / total, 2) if total else 0.0,
            "dropped_or_uncommitted": self.turn_dropped,
            "prepared_hits": self.turn_prepared_hits,
            "prepared_misses": self.turn_prepared_misses,
            "prepared_hit_rate_pct": round(100.0 * self.turn_prepared_hits / prep_total, 2) if prep_total else 0.0,
            "wall_e2e_p50_ms": pct(samples, 0.50),
            "wall_e2e_p90_ms": pct(samples, 0.90),
            "wall_e2e_p95_ms": pct(samples, 0.95),
            "wall_e2e_p99_ms": pct(samples, 0.99),
            "wall_e2e_max_ms": samples[-1] if samples else 0,
            "wall_e2e_avg_ms": round(sum(samples) / len(samples), 1) if samples else 0.0,
            "fw_e2e_p50_ms": pct(fw_samples, 0.50),
            "fw_e2e_p95_ms": pct(fw_samples, 0.95),
            "fw_e2e_max_ms": fw_samples[-1] if fw_samples else 0,
            "slow_reasons": dict(sorted(self.slow_reason_counts.items(), key=lambda kv: -kv[1])),
            "per_book": self.per_book_turns,
            "worst_turns": self.worst_turns[:15],
        }

    def elapsed_s(self):
        return round(monotonic() - self.started_at, 1)

    def log_event(self, kind, data=None):
        rec = {
            "ts": datetime.now().isoformat(timespec="seconds"),
            "elapsed_s": self.elapsed_s(),
            "kind": kind,
            "book": self.current_book,
        }
        if data:
            rec.update(data)
        with self.events_path.open("a", encoding="utf-8") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    def write_summary(self):
        summary = {
            "status": self.status,
            "port": self.args.port,
            "target_hours": self.args.duration_hours,
            "elapsed_s": self.elapsed_s(),
            "elapsed_hours": round(self.elapsed_s() / 3600.0, 3),
            "books_opened": self.books_opened,
            "distinct_books": len(set(self.books_seen)),
            "books_history": self.books_seen[-30:],
            "current_book": self.current_book,
            "pages_forward": self.pages_forward,
            "pages_back": self.pages_back,
            "total_page_turns": self.pages_forward + self.pages_back,
            "taps_used": self.taps_used,
            "swipes_used": self.swipes_used,
            "font_changes": self.font_changes,
            "layout_changes": self.layout_changes,
            "toc_jumps": self.toc_jumps,
            "app_switches": self.app_switches,
            "frame_samples": self.console.frame_samples,
            "max_resources_ms": self.console.max_resources_ms,
            "max_raster_ms": self.console.max_raster_ms,
            "turn_latency": self._turn_latency_summary(),
            "uart_signals": dict(self.console.tracked_counts),
            "min_psram_free": self.min_psram_free,
            "min_lv_psram_free": self.min_lv_psram_free,
            "min_sram_free": self.min_sram_free,
            "max_acpu_used": self.max_acpu_used,
            "max_owners": self.max_owners,
            "last_mem": self.last_mem,
            "failure": self.failure_info,
            "output_dir": str(self.out_dir),
        }
        tmp = self.summary_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        tmp.replace(self.summary_path)

    def tap(self, x, y, wait=0.65, settle=0.15):
        x = max(10, min(674, int(x)))
        y = max(10, min(1206, int(y)))
        self.console.command(
            f"tp_ctrl click {x} {y}",
            r"Clicked at \d+,\d+[\s\S]*?msh [^\r\n>]*>",
            timeout=6,
            settle=settle,
        )
        self.taps_used += 1
        if wait > 0:
            self.console.dwell(wait)

    def swipe(self, x1, y1, x2, y2, wait=0.75, settle=0.2):
        self.console.command(
            f"tp_ctrl slide {int(x1)} {int(y1)} {int(x2)} {int(y2)}",
            r"Slide frome \d+,\d+[\s\S]*?msh [^\r\n>]*>",
            timeout=6,
            settle=settle,
        )
        self.swipes_used += 1
        if wait > 0:
            self.console.dwell(wait)

    def ui_tree(self, check_errors=True):
        raw = self.console.command("ui_state tree", r"ui_state locked=\d", timeout=10, settle=0.25)
        flags = parse_ui_flags(raw)
        labels = parse_labels(raw)
        if not flags:
            raise SoakFailure("ui_state_parse", f"Missing ui_state header: {raw[-200:]!r}")
        if flags["locked"]:
            self.log_event("unexpected_lock", {"flags": flags})
            raise SoakFailure("unexpected_lock", "Device entered lock screen despite Screen sleep = Never")
        if check_errors:
            for item in labels:
                for kw in UI_ERROR_KEYWORDS:
                    if kw in item["text"]:
                        raise SoakFailure(
                            "ui_error_popup",
                            f"Visible UI error text {item['text']!r} while reading {self.current_book!r}",
                        )
        return flags, labels, raw

    def dismiss_tf_prompt_if_present(self):
        _, labels, _ = self.ui_tree(check_errors=False)
        if find_label(labels, *TF_PROMPT_KEYWORDS, substr=True):
            cancel = find_label(labels, "取消", "Cancel")
            if cancel:
                self.log_event("dismiss_tf_prompt", {"at": [cancel["cx"], cancel["cy"]]})
                self.tap(cancel["cx"], cancel["cy"], wait=0.9)
                return True
        return False

    def sample_health(self, tag):
        mem_raw = self.console.command("mem_state", r"mem_resources [^\r\n]*", timeout=8, settle=0.2)
        mem = parse_mem_state(mem_raw)
        epd_raw = self.console.command("epd_stats", r"epd_stats completed=\d+[^\r\n]*", timeout=6, settle=0.15)
        epd = parse_epd_stats(epd_raw)
        if not mem.get("heaps"):
            raise SoakFailure("mem_state_parse", f"Could not parse mem_state: {mem_raw[-200:]!r}")
        if mem.get("protocol_errors", 0) > 0:
            raise SoakFailure("mem_protocol_error", f"mem_state protocol_errors={mem['protocol_errors']}")
        if epd and epd["errors"] > self.epd_errors_baseline:
            raise SoakFailure("epd_refresh_error", f"epd_stats errors rose to {epd['errors']}")

        psram_free = mem["heaps"].get("app_imag", {}).get("free")
        lv_free = mem["heaps"].get("lv_psram", {}).get("free")
        sram_free = mem["heaps"].get("heap", {}).get("free")
        acpu_used = mem["heaps"].get("acpu_algorithm", {}).get("unavailable", 0)
        owners = mem.get("owners_used", 0)

        if self.mem_baseline is None:
            self.mem_baseline = mem
        if psram_free is not None:
            self.min_psram_free = psram_free if self.min_psram_free is None else min(self.min_psram_free, psram_free)
            if psram_free < 192 * 1024:
                raise SoakFailure("psram_critical", f"app_imag free dropped to {psram_free} bytes")
        if lv_free is not None:
            self.min_lv_psram_free = lv_free if self.min_lv_psram_free is None else min(self.min_lv_psram_free, lv_free)
        if sram_free is not None:
            self.min_sram_free = sram_free if self.min_sram_free is None else min(self.min_sram_free, sram_free)
            if sram_free < 6 * 1024:
                raise SoakFailure("sram_critical", f"SRAM heap free dropped to {sram_free} bytes")
        if acpu_used > self.max_acpu_used:
            self.max_acpu_used = acpu_used
        if owners > self.max_owners:
            self.max_owners = owners
        if owners >= mem.get("owners_cap", 128) - 8:
            raise SoakFailure("owner_leak", f"mem_state owners={owners}/{mem.get('owners_cap')}")

        self.last_mem = {
            "psram_free": psram_free,
            "lv_psram_free": lv_free,
            "sram_free": sram_free,
            "acpu_used": acpu_used,
            "owners": owners,
            "resources": mem.get("resources", {}),
            "epd": epd,
        }
        self.log_event("health", {"tag": tag, **self.last_mem})
        self.write_summary()
        print(
            f"[{self.elapsed_s():7.1f}s] {tag:18s} book={str(self.current_book):16.16s} "
            f"turns={self.pages_forward + self.pages_back:4d} "
            f"psram={psram_free // 1024 if psram_free else 0:5d}KiB "
            f"acpu={acpu_used // 1024:4d}KiB "
            f"sram={sram_free // 1024 if sram_free else 0:3d}KiB "
            f"owners={owners:2d} rescue={self.console.tracked_counts['font_oom_rescue']}",
            flush=True,
        )
        return epd

    def ensure_awake_and_no_sleep(self):
        """Ensure device is awake, in Idle Mode, unlocked, and sleep/lock set to Never."""
        self.console.watching_fatal = False
        try:
            self.console.command("", r"msh [^\r\n>]*>", timeout=4, settle=0.1)
        except SoakFailure:
            print("Console silent; triggering sftool_soft_reset to wake device...", flush=True)
            self.console.close()
            sftool_soft_reset(self.args.port, 1500000)
            sleep(4.5)
            self.console.open()
            self.console.command("ui_state", r"ui_state locked=\d", timeout=20, settle=0.3)

        pm = self.console.command("pm_dump", r"pm current sleep mode: [^\r\n]+", timeout=5, settle=0.15)
        if "Idle Mode" not in pm:
            raise SoakFailure("wrong_pm_mode", f"Expected TEST_DEBUG=1 Idle Mode, got: {pm}")

        # Unlock if locked
        raw = self.console.command("ui_state tree", r"ui_state locked=\d", timeout=10, settle=0.25)
        flags = parse_ui_flags(raw)
        if flags and flags["locked"]:
            self.swipe(120, 1120, 580, 1120, wait=1.0)
            raw = self.console.command("ui_state tree", r"ui_state locked=\d", timeout=10, settle=0.25)
            flags = parse_ui_flags(raw)
            if flags and flags["locked"]:
                raise SoakFailure("unlock_failed", "Could not unlock lockscreen")

        self.dismiss_tf_prompt_if_present()

        # Verify Screen sleep & System sleep = Never in Settings
        self.console.command("nav_app settings", r"switch app=settings complete|msh [^\r\n>]*>", timeout=20, settle=0.8)
        self.console.dwell(0.8)
        self.dismiss_tf_prompt_if_present()
        _, labels, _ = self.ui_tree(check_errors=False)
        lock_row = find_label(labels, "桌面与锁屏", "锁屏与墙纸", "Home & Lock")
        if lock_row:
            self.tap(lock_row["cx"], lock_row["cy"], wait=0.8)
            _, labels, _ = self.ui_tree(check_errors=False)
            for item_name in ("屏幕睡眠", "系统休眠"):
                row = find_label(labels, item_name)
                if not row:
                    continue
                # Check if value label right below already says 永不
                val_below = [
                    it for it in labels
                    if abs(it["cy"] - (row["cy"] + 52)) < 28 and it["text"] == "永不"
                ]
                if val_below:
                    continue
                self.tap(row["cx"], row["cy"], wait=0.7)
                _, sub_labels, _ = self.ui_tree(check_errors=False)
                never = find_label(sub_labels, "永不", "Never")
                if never:
                    self.tap(never["cx"], never["cy"], wait=0.7)
                _, after_labels, _ = self.ui_tree(check_errors=False)
                if find_label(after_labels, "永不", "Never"):
                    self.tap(48, 102, wait=0.7)
                _, labels, _ = self.ui_tree(check_errors=False)

        epd_raw = self.console.command("epd_stats", r"epd_stats completed=\d+[^\r\n]*", timeout=6, settle=0.15)
        epd = parse_epd_stats(epd_raw)
        if epd:
            self.epd_errors_baseline = epd["errors"]
        # Now start strict fatal monitoring!
        self.console.watching_fatal = True
        self.log_event("soak_started", {"duration_hours": self.args.duration_hours, "seed": self.args.seed})

    def open_bookshelf(self):
        self.current_book = None
        self.console.command("nav_app books", r"switch app=books complete|msh [^\r\n>]*>", timeout=25, settle=1.0)
        self.console.dwell(1.8)
        self.dismiss_tf_prompt_if_present()
        # If books restored directly into a book, exit back to bookshelf via menu back button
        _, labels, _ = self.ui_tree()
        if not find_label(labels, "书架", "Books", "Bookshelf"):
            self.exit_reader_to_bookshelf()
        _, labels, _ = self.ui_tree()
        if not find_label(labels, "书架", "Books", "Bookshelf"):
            raise SoakFailure("bookshelf_unreachable", "Could not reach Bookshelf screen")

    def bookshelf_page_info(self, labels):
        for it in labels:
            m = SHELF_PAGE_RE.match(it["text"])
            if m and it["cy"] > 1050:
                return int(m[1]), int(m[2])
        return 1, 1

    def bookshelf_visible_books(self, labels):
        """Return list of (title, tap_x, tap_y) for all book cards on current shelf page."""
        # Book titles sit in rows near y ~ 412, 732, 1052 (height ~30, x spans col 0/1/2)
        title_ys = (412, 732, 1052)
        books = []
        for it in labels:
            if not it["text"]:
                continue
            if any(abs(it["cy"] - ty) <= 30 for ty in title_ys):
                # Exclude status lines like 未读 / 12%
                if it["text"] in ("未读", "Unread") or PERCENT_RE.match(it["text"]):
                    continue
                # Exclude format badges inside cover box (y ~ 208, 528, 848)
                books.append((it["text"], it["cx"], it["cy"] - 85))
        return books

    def goto_bookshelf_page(self, target_page):
        for _ in range(8):
            _, labels, _ = self.ui_tree()
            cur, total = self.bookshelf_page_info(labels)
            target = max(1, min(total, target_page))
            if cur == target:
                return labels
            btn = find_label(labels, ">" if cur < target else "<")
            if not btn:
                break
            self.tap(btn["cx"], btn["cy"], wait=1.1)
        _, labels, _ = self.ui_tree()
        return labels

    def is_in_reader(self, labels):
        if find_label(labels, "书架", "Books", "Bookshelf"):
            return False
        if find_label(labels, "电量：", substr=True) is not None:
            return True
        if any(PERCENT_RE.match(it["text"]) and it["cy"] > 1140 for it in labels):
            return True
        # Full-bleed cover/image pages hide header/footer bars, leaving a
        # full-screen reader canvas label (e.g. [0,0,683,1215]).
        return any((it["x2"] - it["x1"]) >= 600 and (it["y2"] - it["y1"]) >= 1000 for it in labels)

    def is_reader_menu_open(self, labels):
        return (
            find_label(labels, "目录") is not None
            and find_label(labels, "排版") is not None
        )

    def is_reader_loading(self, labels):
        return find_label(labels, "正在准备文档", "正在加载", "Loading", substr=True) is not None

    def open_book_from_shelf(self, title, x, y):
        self.log_event("open_book_start", {"title": title, "tap": [x, y]})
        self.current_book = title
        self.tap(x, y, wait=1.5)
        # Wait up to 90s by default; if the reader is still on the loading screen
        # AND ACPU is actively converting a huge uncached collection (e.g. deep
        # anchor resume in a 328MB MOBI), extend in 30s steps up to 360s.
        start_ts = monotonic()
        deadline = start_ts + 90.0
        hard_deadline = start_ts + 360.0
        ready = False
        labels = []
        while True:
            _, labels, _ = self.ui_tree(check_errors=True)
            if self.is_in_reader(labels) and not self.is_reader_loading(labels):
                ready = True
                break
            now = monotonic()
            if now >= deadline:
                if now < hard_deadline and self.is_reader_loading(labels):
                    mem_raw = self.console.command("mem_state", r"mem_resources [^\r\n]*", timeout=8, settle=0.2)
                    mem = parse_mem_state(mem_raw)
                    acpu_used = mem.get("heaps", {}).get("acpu_algorithm", {}).get("unavailable", 0)
                    if acpu_used > 4096:
                        elapsed_s = round(now - start_ts, 1)
                        self.log_event("open_book_converting_extend", {
                            "title": title, "elapsed_s": elapsed_s, "acpu_used": acpu_used,
                        })
                        deadline = min(hard_deadline, now + 30.0)
                        self.console.dwell(1.5)
                        continue
                break
            self.console.dwell(1.5)
        if not ready:
            elapsed_s = int(round(monotonic() - start_ts))
            raise SoakFailure("open_book_timeout", f"Book {title!r} did not finish loading within {elapsed_s}s")
        # Realistic pause while user reads page 1
        self.console.dwell(self.rng.uniform(2.5, 4.5))
        _, labels, _ = self.ui_tree(check_errors=True)
        self.books_opened += 1
        self.books_seen.append(title)
        self.log_event("open_book_ready", {"title": title})

    def open_reader_menu(self):
        _, labels, _ = self.ui_tree()
        if self.is_reader_menu_open(labels):
            return labels
        self.tap(342 + self.rng.randint(-30, 30), 608 + self.rng.randint(-40, 40), wait=1.0)
        _, labels, _ = self.ui_tree()
        if not self.is_reader_menu_open(labels):
            # Retry once
            self.tap(342, 608, wait=1.1)
            _, labels, _ = self.ui_tree()
        return labels

    def close_reader_menu(self):
        _, labels, _ = self.ui_tree()
        if not self.is_reader_menu_open(labels):
            return
        # Tap upper live reading preview area (below 112px header, above bottom sheet)
        self.tap(342, 210, wait=0.9)
        _, labels, _ = self.ui_tree()
        if self.is_reader_menu_open(labels):
            # If TOC sheet covers y=210, tap y=150
            self.tap(342, 150, wait=0.9)

    def exit_reader_to_bookshelf(self):
        for attempt in range(4):
            _, labels, _ = self.ui_tree(check_errors=True)
            if find_label(labels, "书架", "Books", "Bookshelf"):
                self.current_book = None
                return
            labels = self.open_reader_menu()
            if self.is_reader_menu_open(labels):
                # Top-left Back button at (48, 56) in portrait reader menu
                self.tap(48, 56, wait=2.2)
            else:
                self.console.dwell(1.5)
        _, labels, _ = self.ui_tree(check_errors=True)
        if not find_label(labels, "书架", "Books", "Bookshelf"):
            raise SoakFailure("exit_reader_stuck", f"Could not exit reader back to Bookshelf from {self.current_book!r}")
        self.current_book = None

    def exercise_typography(self):
        """Realistically open 排版, step font size +/- or tweak spacing, and verify reflow."""
        labels = self.open_reader_menu()
        if not self.is_reader_menu_open(labels):
            return
        type_tab = find_label(labels, "排版")
        if not type_tab:
            self.close_reader_menu()
            return
        self.tap(type_tab["cx"], type_tab["cy"], wait=0.9)
        _, labels, _ = self.ui_tree()
        px_item = next((it for it in labels if FONT_PX_RE.match(it["text"])), None)
        if px_item:
            cur_px = int(FONT_PX_RE.match(px_item["text"])[1])
            # Decide whether to increase or decrease realistically within 36..56px
            if cur_px <= 36:
                grow = True
            elif cur_px >= 56:
                grow = False
            else:
                grow = self.rng.random() < 0.55
            steps = self.rng.choice([1, 1, 2])
            for _ in range(steps):
                # Minus button sits left of px label (~72, py), Plus sits right (~300, py)
                btn_x = 300 if grow else 72
                self.tap(btn_x, px_item["cy"], wait=1.4)
                self.font_changes += 1
            # Occasionally also tweak line spacing or margin
            if self.rng.random() < 0.35:
                choice = self.rng.choice(["紧凑", "适中", "宽松"])
                opt = find_label(labels, choice)
                if opt:
                    self.tap(opt["cx"], opt["cy"], wait=1.2)
                    self.layout_changes += 1
            self.log_event("typography_change", {"from_px": cur_px, "grow": grow, "steps": steps})
        self.close_reader_menu()
        # Give reflow + font rasterization realistic settle time and inspect for errors
        self.console.dwell(self.rng.uniform(2.5, 4.0))
        self.ui_tree(check_errors=True)

    def exercise_toc_jump(self):
        """Open 目录, optionally flip TOC page, and jump to a real chapter."""
        labels = self.open_reader_menu()
        if not self.is_reader_menu_open(labels):
            return
        toc_tab = find_label(labels, "目录")
        if not toc_tab:
            self.close_reader_menu()
            return
        self.tap(toc_tab["cx"], toc_tab["cy"], wait=1.2)
        _, labels, _ = self.ui_tree()
        # Maybe advance TOC page if multiple TOC pages exist
        toc_pager = next((it for it in labels if SHELF_PAGE_RE.match(it["text"]) and 980 <= it["cy"] <= 1120), None)
        if toc_pager and self.rng.random() < 0.45:
            m = SHELF_PAGE_RE.match(toc_pager["text"])
            cur_p, tot_p = int(m[1]), int(m[2])
            if tot_p > 1:
                next_x = 600 if cur_p < tot_p else 80
                self.tap(next_x, toc_pager["cy"], wait=0.9)
                _, labels, _ = self.ui_tree()
        # Chapter rows sit between y=360 and y=1020
        chapters = [
            it for it in labels
            if 360 <= it["cy"] <= 1020 and it["x1"] <= 120 and len(it["text"]) >= 1
            and not SHELF_PAGE_RE.match(it["text"])
        ]
        if chapters:
            pick = self.rng.choice(chapters)
            self.log_event("toc_jump", {"chapter": pick["text"]})
            self.tap(pick["cx"], pick["cy"], wait=2.5)
            self.toc_jumps += 1
            # Wait for chapter load & render
            self.console.dwell(self.rng.uniform(2.0, 3.5))
            _, after, _ = self.ui_tree(check_errors=True)
            if self.is_reader_menu_open(after):
                self.close_reader_menu()
        else:
            self.close_reader_menu()

    def _classify_slow_turn(self, events, commit, panel, ready, cmd_ms, wall_e2e_ms, fw_e2e_ms):
        """Return (primary_reason, all_reasons, breakdown) explaining why a turn exceeded 1s."""
        reasons = []
        frames = [e for e in events if e["kind"] == "frame" and e.get("required") == 1]
        tdetails = [e for e in events if e["kind"] == "target_detail"]
        ndetails = [e for e in events if e["kind"] == "near_detail"]
        font_waits = [e for e in events if e["kind"] == "font_wait"]
        rwaits = [e for e in events if e["kind"] == "reader_wait"]
        near_blocks = [e for e in events if e["kind"] == "near_block"]
        expand_fails = [e for e in events if e["kind"] == "reserve_expand_failed"]
        rescues = [e for e in events if e["kind"] == "font_oom_rescue"]
        input_waits = [e for e in events if e["kind"] == "input_wait"]
        images = [e for e in events if e["kind"] == "image_done"]
        reqs = [e for e in events if e["kind"] == "request"]

        req_to_ready = commit["request_to_ready_ms"] if commit else 0
        ready_to_ui = commit["ready_to_ui_ms"] if commit else 0
        bind_ms = commit["bind_ms"] if commit else 0
        draw_wait_ms = commit["draw_wait_ms"] if commit else 0
        commit_total = commit["total_ms"] if commit else 0
        panel_ms = panel["commit_to_idle_ms"] if panel else 0
        prepared = ready["prepared"] if ready else None
        max_raster = max((f.get("raster_ms", 0) for f in frames), default=0)
        max_res = max((f.get("resources_ms", 0) for f in frames), default=0)
        max_read = max((t.get("read_ms", 0) for t in tdetails), default=0)
        max_layout = max((t.get("layout_ms", 0) for t in tdetails), default=0)
        max_metric = max((t.get("metric_ms", 0) for t in tdetails), default=0)
        max_rec_wait = max((t.get("record_wait_ms", 0) for t in tdetails), default=0)
        max_glyph_wait = max((t.get("glyph_wait_ms", 0) for t in tdetails), default=0)
        max_font_wait = max((f.get("elapsed_ms", 0) for f in font_waits), default=0)
        max_img_ms = max((im.get("ms", 0) for im in images), default=0)
        enqueue_ms = max((rq.get("enqueue_ms", 0) for rq in reqs), default=0)

        if not commit:
            if not reqs:
                reasons.append("touch_ignored_or_eof")
            elif rwaits or input_waits:
                reasons.append("document_wait_timeout")
            else:
                reasons.append("commit_timeout_after_request")
        else:
            if prepared == 0 or req_to_ready >= 200:
                if rescues or near_blocks or expand_fails:
                    reasons.append("prefetch_blocked_memory")
                if max_font_wait >= 100 or max_glyph_wait >= 100 or (panel and panel["glyph_miss"] > 0 and panel["source_ms"] >= 100):
                    reasons.append("prefetch_miss_font_wait")
                if max_rec_wait >= 100 or rwaits or input_waits:
                    reasons.append("prefetch_miss_document_wait")
                if max_res >= 150 or max_img_ms >= 150 or (ready and ready["images"] > 0 and req_to_ready >= 250):
                    reasons.append("prefetch_miss_image_decode")
                if max_raster >= 200:
                    reasons.append("prefetch_miss_raster_slow")
                if max_layout >= 150 or max_metric >= 150:
                    reasons.append("prefetch_miss_layout_slow")
                if not reasons:
                    reasons.append("prefetch_miss_not_ready")
            if draw_wait_ms >= 250:
                reasons.append("draw_wait_panel_busy")
            if panel_ms >= 550:
                reasons.append("epd_panel_scan_slow")
            if ready_to_ui >= 100 or bind_ms >= 150 or enqueue_ms >= 100:
                reasons.append("ui_dispatch_or_bind_slow")
            if not panel and commit:
                reasons.append("panel_idle_delayed")
            if cmd_ms >= 350 and fw_e2e_ms <= self.slow_threshold_ms:
                reasons.append("host_uart_input_overhead")
            if not reasons:
                reasons.append("combined_stage_budget_exceeded")

        breakdown = {
            "wall_e2e_ms": wall_e2e_ms,
            "fw_e2e_ms": fw_e2e_ms,
            "cmd_ms": cmd_ms,
            "prepared": prepared,
            "req_to_ready_ms": req_to_ready,
            "ready_to_ui_ms": ready_to_ui,
            "bind_ms": bind_ms,
            "draw_wait_ms": draw_wait_ms,
            "commit_total_ms": commit_total,
            "panel_ms": panel_ms,
            "raster_ms": max_raster,
            "resources_ms": max_res,
            "layout_ms": max_layout,
            "metric_ms": max_metric,
            "record_wait_ms": max_rec_wait,
            "glyph_wait_ms": max_glyph_wait,
            "font_wait_ms": max_font_wait,
            "image_ms": max_img_ms,
            "near_blocks": len(near_blocks),
            "expand_fails": len(expand_fails),
            "near_total_ms": ndetails[-1]["total_ms"] if ndetails else 0,
            "glyph_miss": panel["glyph_miss"] if panel else 0,
            "source_ms": panel["source_ms"] if panel else 0,
        }
        return reasons[0], reasons, breakdown

    def turn_page(self, forward=True, skimming=False):
        use_swipe = self.rng.random() < 0.25
        seq0 = self.console.telemetry_seq()
        t_send = monotonic()
        gesture = "swipe" if use_swipe else "tap"
        if use_swipe:
            y = self.rng.randint(460, 820)
            if forward:
                self.swipe(
                    self.rng.randint(520, 610), y,
                    self.rng.randint(100, 190), y + self.rng.randint(-20, 20),
                    wait=0.0, settle=0.04,
                )
            else:
                self.swipe(
                    self.rng.randint(100, 190), y,
                    self.rng.randint(520, 610), y + self.rng.randint(-20, 20),
                    wait=0.0, settle=0.04,
                )
        else:
            if forward:
                x = self.rng.randint(530, 635)
                y = self.rng.randint(440, 960)
            else:
                x = self.rng.randint(55, 155)
                y = self.rng.randint(440, 860)
            self.tap(x, y, wait=0.0, settle=0.04)
        cmd_ms = int(round((monotonic() - t_send) * 1000))

        if forward:
            self.pages_forward += 1
        else:
            self.pages_back += 1

        # Wait for reader commit + panel completion, checking whether we meet <= 1s/page.
        # Fast turns finish in ~380-550ms and then wait the remainder of turn_interval (1.0s).
        # Slow turns wait up to 3.5s so we capture the full firmware/panel root-cause telemetry.
        commit = None
        panel = None
        ready = None
        req_intent = None
        events = []
        wait_limit = t_send + max(self.turn_interval + 4.5, 5.5)
        no_commit_limit = t_send + max(self.turn_interval + 0.6, 1.6)
        while monotonic() < wait_limit:
            self.console.check_fatal()
            events = self.console.telemetry_since(seq0)
            for ev in events:
                if ev["kind"] == "request":
                    req_intent = ev.get("intent")
                elif ev["kind"] == "ready":
                    if req_intent is None or ev.get("intent") == req_intent:
                        ready = ev
                elif ev["kind"] == "commit":
                    if req_intent is None or ev.get("intent") == req_intent:
                        commit = ev
                elif ev["kind"] == "panel" and commit and ev["ts"] >= commit["ts"] - 0.05:
                    panel = ev
            if commit and panel:
                break
            if not commit and monotonic() >= no_commit_limit:
                # If firmware emitted request/reader_wait/input_wait, allow up to wait_limit to catch it
                if not any(e["kind"] in ("request", "reader_wait", "input_wait") for e in events):
                    break
            sleep(0.02)

        t_done = panel["ts"] if panel else (commit["ts"] if commit else monotonic())
        wall_e2e_ms = int(round((t_done - t_send) * 1000))
        fw_e2e_ms = (commit["total_ms"] if commit else 0) + (panel["commit_to_idle_ms"] if panel else 0)

        if ready is not None:
            if ready["prepared"]:
                self.turn_prepared_hits += 1
            else:
                self.turn_prepared_misses += 1

        book_key = self.current_book or "<unknown>"
        bstat = self.per_book_turns.setdefault(book_key, {
            "turns": 0, "within_1s": 0, "over_1s": 0, "dropped": 0,
            "prep_hits": 0, "prep_misses": 0, "max_ms": 0, "sum_ms": 0,
            "slow_reasons": {},
        })
        bstat["turns"] += 1
        if ready is not None:
            if ready["prepared"]:
                bstat["prep_hits"] += 1
            else:
                bstat["prep_misses"] += 1

        is_slow = (not commit) or (wall_e2e_ms > self.slow_threshold_ms) or (fw_e2e_ms > self.slow_threshold_ms)
        if not commit:
            self.turn_dropped += 1
            bstat["dropped"] += 1
        else:
            self.turn_e2e_samples.append(wall_e2e_ms)
            if fw_e2e_ms > 0:
                self.turn_fw_samples.append(fw_e2e_ms)
            bstat["sum_ms"] += wall_e2e_ms
            if wall_e2e_ms > bstat["max_ms"]:
                bstat["max_ms"] = wall_e2e_ms

        if is_slow:
            self.turn_over_1s += 1
            bstat["over_1s"] += 1
            primary, all_reasons, breakdown = self._classify_slow_turn(
                events, commit, panel, ready, cmd_ms, wall_e2e_ms, fw_e2e_ms
            )
            self.slow_reason_counts[primary] = self.slow_reason_counts.get(primary, 0) + 1
            bstat["slow_reasons"][primary] = bstat["slow_reasons"].get(primary, 0) + 1
            rec = {
                "turn": self.pages_forward + self.pages_back,
                "book": book_key,
                "dir": "fwd" if forward else "back",
                "gesture": gesture,
                "primary_reason": primary,
                "reasons": all_reasons,
                **breakdown,
            }
            self.log_event("slow_turn", rec)
            self.worst_turns.append(rec)
            self.worst_turns.sort(key=lambda r: -(r["wall_e2e_ms"] or 0))
            del self.worst_turns[15:]
            print(
                f"  [SLOW TURN #{rec['turn']}] {book_key:16.16s} {gesture:5s} "
                f"wall={wall_e2e_ms:4d}ms fw={fw_e2e_ms:4d}ms reason={primary} "
                f"(prep={breakdown['prepared']} r2r={breakdown['req_to_ready_ms']} "
                f"ui={breakdown['ready_to_ui_ms']} bind={breakdown['bind_ms']} "
                f"draw={breakdown['draw_wait_ms']} panel={breakdown['panel_ms']} "
                f"ras={breakdown['raster_ms']} res={breakdown['resources_ms']})",
                flush=True,
            )
        else:
            self.turn_within_1s += 1
            bstat["within_1s"] += 1

        # Hold strict target cadence (default 1.0s/page): sleep only the remaining slice
        remaining = self.turn_interval - (monotonic() - t_send)
        if remaining > 0.01:
            self.console.dwell(remaining)

    def read_book_session(self, title, target_pages):
        """Read one book realistically with periodic health checks, font tweaks, and TOC jumps."""
        epd_prev = self.sample_health("book_opened")
        prev_completed = epd_prev["completed"] if epd_prev else 0
        no_refresh_streak = 0
        skim_left = 0
        next_type_at = self.rng.randint(14, 24)
        next_toc_at = self.rng.randint(20, 34)
        done = 0

        while done < target_pages and monotonic() < self.deadline:
            # Decide realistic action
            if done == next_type_at:
                self.exercise_typography()
                self.sample_health("after_typography")
                next_type_at += self.rng.randint(22, 36)
                continue
            if done == next_toc_at:
                self.exercise_toc_jump()
                self.sample_health("after_toc")
                next_toc_at += self.rng.randint(25, 42)
                continue

            # Occasional look-back (re-reading 1-2 previous pages)
            if done >= 4 and skim_left == 0 and self.rng.random() < 0.10:
                back_n = self.rng.choice([1, 1, 2])
                for _ in range(back_n):
                    self.turn_page(forward=False, skimming=False)
                # Then read forward again
                for _ in range(back_n):
                    self.turn_page(forward=True, skimming=True)
                continue

            if skim_left == 0 and self.rng.random() < 0.08:
                skim_left = self.rng.randint(3, 6)

            self.turn_page(forward=True, skimming=(skim_left > 0))
            if skim_left > 0:
                skim_left -= 1
            done += 1

            # Periodic UI & memory check every 16 pages (avoids breaking 1s/page cadence on every few pages)
            if done % 16 == 0:
                _, labels, _ = self.ui_tree(check_errors=True)
                if self.is_reader_menu_open(labels):
                    self.close_reader_menu()
                if not self.is_in_reader(labels):
                    raise SoakFailure("unexpected_exit_reader", f"Left reader unexpectedly while reading {title!r}")
                epd_now = self.sample_health(f"page_{done}")
                if epd_now:
                    if epd_now["completed"] == prev_completed:
                        no_refresh_streak += 1
                        # Might be at book EOF; try a TOC jump once before declaring freeze
                        if no_refresh_streak == 1:
                            self.log_event("no_refresh_check", {"book": title, "done": done})
                            self.exercise_toc_jump()
                        elif no_refresh_streak >= 2:
                            raise SoakFailure(
                                "reader_frozen",
                                f"Zero EPD frame completions across 16 page turns in {title!r}",
                            )
                    else:
                        no_refresh_streak = 0
                    prev_completed = epd_now["completed"]

    def periodic_app_roundtrip(self):
        """Occasionally return to Home/Settings like a real user checking time/battery."""
        self.app_switches += 1
        self.log_event("app_roundtrip", {"count": self.app_switches})
        self.console.command("nav_app Main", r"switch app=Main complete|msh [^\r\n>]*>", timeout=20, settle=0.8)
        self.console.dwell(self.rng.uniform(2.0, 4.0))
        self.ui_tree(check_errors=True)
        if self.rng.random() < 0.5:
            self.console.command("nav_app settings", r"switch app=settings complete|msh [^\r\n>]*>", timeout=20, settle=0.8)
            self.console.dwell(self.rng.uniform(1.5, 3.0))
            self.ui_tree(check_errors=True)
        self.sample_health("after_app_switch")

    def dump_failure_diagnostics(self, err):
        self.status = "failed"
        self.failure_info = {
            "category": err.category if isinstance(err, SoakFailure) else type(err).__name__,
            "detail": str(err),
        }
        self.log_event("soak_failed", self.failure_info)
        diag_path = self.out_dir / "failure_diagnostics.txt"
        sections = [f"FAILURE: {self.failure_info}\n"]
        # Disable fatal watcher while collecting post-mortem snapshot
        self.console.watching_fatal = False
        self.console.fatal_hit = None
        for cmd, pat in (
            ("ui_state tree", r"ui_state locked=\d"),
            ("mem_state scopes", r"mem_resources [^\r\n]*"),
            ("epd_stats", r"epd_stats completed=\d+"),
            ("pm_dump", r"pm current sleep mode: [^\r\n]+"),
        ):
            try:
                out = self.console.command(cmd, pat, timeout=5, settle=0.2)
                sections.append(f"=== {cmd} ===\n{out}\n")
            except Exception as diag_err:
                sections.append(f"=== {cmd} FAILED: {diag_err} ===\n")
        sections.append("=== LAST 150 UART LINES ===\n" + "\n".join(self.console.recent_lines(150)) + "\n")
        diag_path.write_text("\n".join(sections), encoding="utf-8")
        self.write_summary()
        print(f"\nFAIL: {err}\nDiagnostics saved to: {diag_path}", flush=True)

    def run(self):
        self.console.open()
        try:
            self.ensure_awake_and_no_sleep()
            self.open_bookshelf()
            self.sample_health("initial_bookshelf")

            # Discover total bookshelf pages
            _, labels, _ = self.ui_tree()
            _, total_pages = self.bookshelf_page_info(labels)
            page_cursor = 1
            book_round = 0
            recent_titles = deque(maxlen=6)

            while monotonic() < self.deadline:
                labels = self.goto_bookshelf_page(page_cursor)
                visible = self.bookshelf_visible_books(labels)
                if not visible:
                    raise SoakFailure("empty_bookshelf", f"No books detected on bookshelf page {page_cursor}")

                # Prefer books not read very recently
                candidates = [b for b in visible if b[0] not in recent_titles] or visible
                title, bx, by = self.rng.choice(candidates)
                recent_titles.append(title)

                self.open_book_from_shelf(title, bx, by)
                # Realistic reading session: ~40..75 pages (~4..8 min per book)
                # so across 5 hours we exercise ~30-50 sessions across many TF books!
                pages_this_book = self.rng.randint(self.args.min_pages_per_book, self.args.max_pages_per_book)
                self.read_book_session(title, pages_this_book)
                self.exit_reader_to_bookshelf()
                self.sample_health("returned_shelf")

                book_round += 1
                page_cursor = (page_cursor % max(1, total_pages)) + 1
                if book_round % 4 == 0 and monotonic() < self.deadline:
                    self.periodic_app_roundtrip()
                    self.open_bookshelf()

            self.status = "passed"
            self.sample_health("final_complete")
            self.log_event("soak_passed", {"total_turns": self.pages_forward + self.pages_back})
            self.write_summary()
            print(
                f"\nPASS: Completed {self.elapsed_s()/3600.0:.2f}h soak — "
                f"{self.books_opened} books opened ({len(set(self.books_seen))} distinct), "
                f"{self.pages_forward + self.pages_back} page turns, "
                f"{self.font_changes} font changes, {self.toc_jumps} TOC jumps, 0 fatal errors.\n"
                f"Report: {self.summary_path}",
                flush=True,
            )
            return 0
        except (SoakFailure, Exception) as err:
            self.dump_failure_diagnostics(err)
            return 1
        finally:
            self.console.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM4")
    parser.add_argument("--baud", type=int, default=1_000_000)
    parser.add_argument("--duration-hours", type=float, default=5.0)
    parser.add_argument("--turn-interval", type=float, default=1.0,
                        help="Target seconds per page turn (default: 1.0s/page)")
    parser.add_argument("--slow-turn-threshold-ms", type=int, default=1000,
                        help="Latency threshold in ms above which a turn is diagnosed (default: 1000ms)")
    parser.add_argument("--min-pages-per-book", type=int, default=48)
    parser.add_argument("--max-pages-per-book", type=int, default=96)
    parser.add_argument("--seed", type=int, default=20261201)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    runner = ReaderSoakRunner(args)
    return runner.run()


if __name__ == "__main__":
    sys.exit(main())
