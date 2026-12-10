#!/usr/bin/env python3
"""Specialized 5-hour silent Books & Reader stress test harness for SF32LB57 EPD V1.1.

Two complementary stress profiles for parallel dual-board validation:
  1. deep-reflow-multiformat:
     - Rotates across ALL books on TF card (EPUB/TXT/MOBI/AZW3/FB2)
     - Realistic 1.0s reading turns (taps + swipes, fwd + look-back) with latency root-cause tracking
     - Dense typography reflows (font size 36..56px, line spacing/margins) via real UI menu
     - Reading font family switching across all installed fonts (`svc font select`)
     - UI TOC jumps + deterministic `svc books reader chapter` jumps + preempted double-chapter jumps
     - Open-loop 500ms rapid forward/reverse turn bursts
     - Periodic `books <-> Main / settings / gallery` eviction/reopen roundtrips
  2. rapid-churn-contention:
     - High-intensity open-loop 500ms forward, 500ms reverse, and 300ms sub-scan abuse bursts
     - Rapid book open/close/reopen churn & resume verification
     - Mid-read reading font switches & typography reflows
     - Alternating 100%-silent (`svc sound mute on`, effective=0,0,0,0) background FLAC/MP3 playback
       to hammer SDIO2 DMA + PSRAM + EPIC + RTOS scheduler concurrency during reading
     - Periodic `books <-> Main / notes` app eviction/reopen cycles

Both profiles:
  - Enforce 100% silence (`svc sound mute on`, verified `effective=0,0,0,0`; never unmutes)
  - Continuously scan every UART byte for crashes/faults/asserts/reboots/OOM/reader failures
  - Track `mem_state` (SRAM/LV/APP/ACPU/owners/retired/errors), `epd_stats`, `epd_l8_stats`,
    and `svc books reader diagnostic` (glyph hit/miss, remote-font OOM counters, font-io errors)
  - Capture lossless `epd_dump` PNG screenshots on anomalies and periodic checkpoints
  - Write live `summary.json`, `events.jsonl`, `anomalies.jsonl`, and `uart.log`
"""

from __future__ import annotations

import argparse
import codecs
from collections import deque
from datetime import datetime
import json
from pathlib import Path
import random
import re
import sys
import threading
from time import monotonic, sleep

import serial

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS_DIR = ROOT / "tools"
for p in (HERE, TOOLS_DIR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

from desktop_smoke import sftool_soft_reset
import dump_epd_screen as epd_dumper

LABEL_RE = re.compile(r"ui_label \[(-?\d+),(-?\d+),(-?\d+),(-?\d+)\] ([^\r\n]*)")
UI_STATE_RE = re.compile(r"ui_state locked=(\d+) modal=(\d+) center=(\d+) navigation=(\d+)")
EPD_STATS_RE = re.compile(
    r"epd_stats last_mode=(\w+)[^\r\n]*[\r\n]+epd_stats completed=(\d+).*? errors=(\d+)"
)
EPD_L8_RE = re.compile(
    r"epd_l8 du=(\d+) gl=(\d+) armed=(\d+) fired=(\d+) done=(\d+) deferred=(\d+) "
    r"retry=(\d+) cancelled=(\d+)"
)
MEM_STATE_RE = re.compile(
    r"mem_state initialized=(\d+) metadata=(\d+) sram=(\d+) psram=(\d+) "
    r"owners=(\d+)/(\d+) retired=(\d+) errors=(\d+)"
)
MEM_HEAP_RE = re.compile(
    r"mem_heap id=(\d+) name=(\S+).*?capacity=(\d+).*?unavailable=(\d+).*?free=(\d+).*?active=(\d+).*?blocks=(\d+)"
)
MEM_RES_RE = re.compile(
    r"mem_resources activities=(\d+) providers=(\d+) resources=(\d+) refs=(\d+) "
    r"physical=(\d+) reclaimed=(\d+) loads=(\d+) failed=(\d+)"
)
FONT_ITEM_RE = re.compile(
    r"font id=(\d+) available=(\d+) selected=(\d+) preferred=(\d+) volume=(\S+) size=(\d+) signature=(\d+) name=([^\r\n]+)"
)
FONT_STATUS_RE = re.compile(
    r"font status ready=(\d+) busy=(\d+) phase=(\S+) ticket=(\d+) error=(-?\d+) "
    r"completed=(\d+) total=(\d+) result_id=(\d+) selected=(\d+) preferred=(\d+) revision=(\d+)"
)
SYS_FONT_RE = re.compile(
    r"global_font\s+active=(\d+)\s+reading=(\d+)\s+system_pending=(\d+)\s+"
    r"ready=(\d+)\s+busy=(\d+)\s+phase=(\d+)\s+error=(-?\d+)"
)
SD_FONT_FILE_RE = re.compile(r"^\s*([^\s/\\]+\.(?:ttf|otf))\s+(\d+)\s*$", re.I)
BOOK_LIST_RE = re.compile(r"bookshelf item index=(\d+)\s+(.*)")
BOOK_LIST_ALT_RE = re.compile(r"^\s*\[?(\d+)\]?\s+(.+\.(?:epub|txt|mobi|azw3|fb2|pdf|docx))\b", re.I)
TOC_ITEM_RE = re.compile(r"(?:toc|chapter)\s+(?:item\s+)?(?:index=)?(\d+)\b", re.I)

FRAME_LOG_RE = re.compile(
    r"reader frame session=(\d+) intent=(\d+) required=(\d+).*?"
    r"resources_ms=(\d+) raster_ms=(\d+) bytes=(\d+)"
)
REQ_LOG_RE = re.compile(
    r"reader request session=(\d+) intent=(\d+) kind=(\S+)(?:\s+value=(-?\d+))?.*?enqueue_ms=(\d+)"
)
READY_LOG_RE = re.compile(
    r"reader ready session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) tick=(\d+) "
    r"runs=(\d+) text_bytes=(\d+) images=(\d+) source=(\S+) prepared=(\d+)"
)
COMMIT_LOG_RE = re.compile(
    r"reader commit session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) "
    r"ready_to_ui_ms=(\d+) bind_ms=(\d+) draw_wait_ms=(\d+) total_ms=(\d+)"
)
PANEL_LOG_RE = re.compile(
    r"books panel page=(\d+) commit_to_idle_ms=(\d+) font_scope=(\S+) "
    r"glyph_hit=(\d+) glyph_miss=(\d+) source_calls=(\d+) source_ms=(\d+) prepare_fail=(\d+)"
)
FRAME_DROP_RE = re.compile(r"reader frame_drop\b")
FRAME_RECLAIM_RE = re.compile(r"reader frame_reclaim\b")
REMOTE_OOM_RE = re.compile(
    r"reader remote-fonts: oom_budget=(\d+) reserve=(\d+) alloc=(\d+) postcheck=(\d+)"
)
FONT_IO_RE = re.compile(
    r"reader font-io: calls=(\d+) requested=(\d+) errors=(\d+)"
)
FONT_PREP_RE = re.compile(
    r"reader fonts: hits=(\d+) misses=(\d+) prepare_failures=(\d+)"
)

SHELF_PAGE_RE = re.compile(r"^(\d+)\s*/\s*(\d+)$")
PERCENT_RE = re.compile(r"^(\d+)%$")
FONT_PX_RE = re.compile(r"^(\d+)px$")

CRITICAL_UART_PATTERNS = [
    ("crash_or_assert", re.compile(
        r"HardFault|UsageFault|BusFault|MemManage|dump_stack|Backtrace|"
        r"Assertion failed|RT_ASSERT|\bpsr:\s*0x|\bpc:\s*0x|watchdog", re.I
    )),
    ("unexpected_reboot", re.compile(r"\bepd_boot:\s+target=")),
    ("font_memory_denied", re.compile(r"font memory denied\b")),
    ("reader_fg_failure", re.compile(r"reader failure\b.*\bselected=1\b")),
    ("reader_fg_resource_block", re.compile(r"reader resource_block\b.*\brequired=1\b")),
    ("reader_font_apply_failed", re.compile(r"reader font apply\b.*\bresult=failed\b")),
    ("reader_page_error", re.compile(r"reader page_error\b")),
    ("books_history_save_failed", re.compile(r"books: history save failed:")),
    ("mem_protocol_error", re.compile(r"mem_.*protocol error|module.*retire.*failed", re.I)),
    ("act_work_open_fail", re.compile(r"\[act_work_open FAIL\]")),
    ("epic_oom", re.compile(r"EPIC: Failed to allocate|lv_draw_buf_create_ex: No memory")),
]

WARN_UART_PATTERNS = [
    ("font_oom_rescue", re.compile(r"reader font_oom_rescue\b")),
    ("image_oom_rescue", re.compile(r"reader image_oom_rescue\b")),
    ("frame_memory", re.compile(r"reader frame_memory\b")),
    ("near_block", re.compile(r"reader near_block\b")),
    ("font_wait", re.compile(r"reader font_wait\b")),
    ("reserve_expand_failed", re.compile(r"resource reserve_expand_failed\b")),
    ("reader_request_rejected", re.compile(r"reader request_rejected\b")),
    ("sdio_error", re.compile(r"sdmmc.*timeout|sdio.*error|CMD17|CMD18|CMD12.*err", re.I)),
    ("alloc_failed", re.compile(r"allocation failed|ENOMEM|out of memory", re.I)),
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

MUSIC_TRACK_TARGETS = [
    (1, "Randy Edelman", "FLAC_19MB"),
    (1, "Wiz Khalifa", "FLAC_23MB"),
    (1, "Trevor Rabin", "MP3_18MB"),
    (1, "Pianoboy", "MP3_9MB"),
]


class StressFailure(RuntimeError):
    def __init__(self, category: str, detail: str):
        super().__init__(f"[{category}] {detail}")
        self.category = category
        self.detail = detail


def pct(values: list[int], p: float) -> int:
    if not values:
        return 0
    s = sorted(values)
    idx = min(len(s) - 1, int(round((len(s) - 1) * p)))
    return s[idx]


def parse_labels(tree: str) -> list[dict]:
    items = []
    for x1, y1, x2, y2, text in LABEL_RE.findall(tree):
        x1, y1, x2, y2 = int(x1), int(y1), int(x2), int(y2)
        items.append({
            "x1": x1, "y1": y1, "x2": x2, "y2": y2,
            "cx": (x1 + x2) // 2, "cy": (y1 + y2) // 2,
            "text": text.strip(),
        })
    return items


def find_label(labels: list[dict], *names: str, substr: bool = False) -> dict | None:
    for item in labels:
        t = item["text"]
        for name in names:
            if (name in t) if substr else (t == name):
                return item
    return None


def find_font_row_label(labels: list[dict], target_name: str, skip_delete_subtitle: bool = False) -> dict | None:
    """Locate a reading font button/row without hitting the title bar or a '删除字体' subtitle."""
    delete_ys = [
        it["cy"] for it in labels
        if it["text"] in ("删除字体", "Delete font")
    ] if skip_delete_subtitle else []
    prefix = target_name[:min(8, len(target_name))]
    ordered = sorted(labels, key=lambda it: it["cy"])
    for exact in (True, False):
        for it in ordered:
            if it["cy"] < 160:
                continue
            if any(20 <= (it["cy"] - dy) <= 80 for dy in delete_ys):
                continue
            t = it["text"]
            if exact:
                if t == target_name:
                    return it
            else:
                if prefix and (t.startswith(prefix) or target_name.startswith(t.rstrip(".…"))):
                    if len(t.rstrip(".…")) >= 4:
                        return it
    return None


def parse_ui_flags(tree: str) -> dict | None:
    cleaned = re.sub(r"\[\d+\]\s+[A-Z]/[^\r\n]*[\r\n]*", "", tree)
    m = UI_STATE_RE.search(cleaned)
    if not m:
        return None
    return {
        "locked": int(m[1]),
        "modal": int(m[2]),
        "center": int(m[3]),
        "navigation": int(m[4]),
    }


def parse_mem_state(raw: str) -> dict:
    info: dict = {"heaps": {}, "resources": {}}
    m = MEM_STATE_RE.search(raw)
    if m:
        info["initialized"] = int(m[1])
        info["owners_used"] = int(m[5])
        info["owners_cap"] = int(m[6])
        info["retired"] = int(m[7])
        info["protocol_errors"] = int(m[8])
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


def parse_epd_stats(raw: str) -> dict | None:
    m = EPD_STATS_RE.search(raw)
    if not m:
        return None
    return {"last_mode": m[1], "completed": int(m[2]), "errors": int(m[3])}


class BooksConsole:
    """Thread-safe continuous UART reader + command executor with live telemetry & anomaly detection."""

    def __init__(self, port: str, baud: int, log_path: Path, on_event, on_warn):
        self.port_name = port
        self.baud = baud
        self.log_path = log_path
        self.on_event = on_event
        self.on_warn = on_warn
        self.ser: serial.Serial | None = None
        self.log_file = None
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._lock = threading.Lock()
        self._rx_buf = bytearray()
        self._rx_base = 0
        self._recent_lines: deque[str] = deque(maxlen=400)
        self._line_partial = ""
        self._decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
        self.watching_fatal = False
        self.fatal_hit: tuple[str, str] | None = None
        self.warn_counts = {name: 0 for name, _ in WARN_UART_PATTERNS}
        self.critical_counts = {name: 0 for name, _ in CRITICAL_UART_PATTERNS}
        self._expand_fail_times: deque[float] = deque(maxlen=40)
        self._telemetry: deque[dict] = deque(maxlen=1200)
        self._telemetry_seq = 0
        self.burst_recording = False
        self.burst_events: list[dict] = []
        self.frame_samples = 0
        self.max_raster_ms = 0
        self.max_resources_ms = 0

    def open(self):
        self.log_file = self.log_path.open("ab")
        self.ser = serial.Serial()
        self.ser.port = self.port_name
        self.ser.baudrate = self.baud
        self.ser.timeout = 0.05
        self.ser.write_timeout = 2
        self.ser.dtr = False
        self.ser.rts = False
        self.ser.open()
        self._stop.clear()
        self._thread = threading.Thread(target=self._reader_loop, name=f"uart-{self.port_name}", daemon=True)
        self._thread.start()

    def close(self):
        self._stop.set()
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=2.0)
        if self.ser and self.ser.is_open:
            try:
                self.ser.close()
            except Exception:
                pass
        if self.log_file:
            try:
                self.log_file.flush()
                self.log_file.close()
            except Exception:
                pass

    def telemetry_seq(self) -> int:
        with self._lock:
            return self._telemetry_seq

    def telemetry_since(self, seq: int) -> list[dict]:
        with self._lock:
            return [ev for ev in self._telemetry if ev["seq"] > seq]

    def start_burst_capture(self):
        with self._lock:
            self.burst_events = []
            self.burst_recording = True

    def stop_burst_capture(self) -> list[dict]:
        with self._lock:
            self.burst_recording = False
            return list(self.burst_events)

    def _rec_tel(self, kind: str, data: dict):
        now = monotonic()
        with self._lock:
            self._telemetry_seq += 1
            ev = {"seq": self._telemetry_seq, "ts": now, "kind": kind, **data}
            self._telemetry.append(ev)
            if self.burst_recording:
                self.burst_events.append(ev)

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
                if len(self._rx_buf) > 512 * 1024:
                    drop = len(self._rx_buf) - 256 * 1024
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

    def _inspect_line(self, line: str):
        m = FRAME_LOG_RE.search(line)
        if m:
            self.frame_samples += 1
            res_ms, ras_ms = int(m[4]), int(m[5])
            self.max_resources_ms = max(self.max_resources_ms, res_ms)
            self.max_raster_ms = max(self.max_raster_ms, ras_ms)
            self._rec_tel("frame", {
                "session": int(m[1]), "intent": int(m[2]), "required": int(m[3]),
                "resources_ms": res_ms, "raster_ms": ras_ms, "bytes": int(m[6]),
            })
        elif (m := COMMIT_LOG_RE.search(line)):
            self._rec_tel("commit", {
                "session": int(m[1]), "intent": int(m[2]),
                "r2r_ms": int(m[3]), "ready_to_ui_ms": int(m[4]),
                "bind_ms": int(m[5]), "draw_wait_ms": int(m[6]), "total_ms": int(m[7]),
            })
        elif (m := PANEL_LOG_RE.search(line)):
            self._rec_tel("panel", {
                "page": int(m[1]), "panel_ms": int(m[2]), "font_scope": m[3],
                "glyph_hit": int(m[4]), "glyph_miss": int(m[5]),
                "source_calls": int(m[6]), "source_ms": int(m[7]), "prepare_fail": int(m[8]),
            })
        elif (m := READY_LOG_RE.search(line)):
            self._rec_tel("ready", {
                "session": int(m[1]), "intent": int(m[2]),
                "r2r_ms": int(m[3]), "images": int(m[7]),
                "source": m[8], "prepared": int(m[9]),
            })
        elif (m := REQ_LOG_RE.search(line)):
            self._rec_tel("request", {
                "session": int(m[1]), "intent": int(m[2]),
                "req_kind": m[3], "value": int(m[4]) if m[4] else 0,
                "enqueue_ms": int(m[5]),
            })
        elif FRAME_DROP_RE.search(line):
            self._rec_tel("frame_drop", {"line": line})
        elif FRAME_RECLAIM_RE.search(line):
            self._rec_tel("frame_reclaim", {"line": line})

        for name, pat in WARN_UART_PATTERNS:
            if pat.search(line):
                self.warn_counts[name] += 1
                self.on_warn(name, line)
                if name == "reserve_expand_failed" and self.watching_fatal:
                    now = monotonic()
                    self._expand_fail_times.append(now)
                    if len(self._expand_fail_times) >= 35 and (now - self._expand_fail_times[0]) <= 3.0:
                        with self._lock:
                            if self.fatal_hit is None:
                                self.fatal_hit = (
                                    "reserve_expand_livelock",
                                    f"35+ reserve_expand_failed in {now - self._expand_fail_times[0]:.2f}s: {line}",
                                )
                        self.on_event("fatal_uart", {"kind": "reserve_expand_livelock", "line": line})
                break

        if not self.watching_fatal:
            return
        for name, pat in CRITICAL_UART_PATTERNS:
            if pat.search(line):
                self.critical_counts[name] += 1
                with self._lock:
                    if self.fatal_hit is None:
                        self.fatal_hit = (name, line)
                self.on_event("fatal_uart", {"kind": name, "line": line})
                break

    def check_fatal(self):
        with self._lock:
            hit = self.fatal_hit
        if hit:
            raise StressFailure(hit[0], hit[1])

    def recent_lines(self, count: int = 160) -> list[str]:
        with self._lock:
            return list(self._recent_lines)[-count:]

    def command(self, cmd: str, expected: str = r"msh [^\r\n>]*>", timeout: float = 8.0,
                settle: float = 0.15, retries: int = 2, require_match: bool = True) -> str:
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
                sleep(0.03)
            if tx_corrupted:
                continue
            if attempt < retries:
                self.ser.write(b"\r")
                self.ser.flush()
                sleep(0.25)
                with self._lock:
                    rel = max(0, start_abs - self._rx_base)
                    decoded = bytes(self._rx_buf[rel:]).decode("utf-8", errors="replace")
                if re.search(expected, decoded):
                    return decoded
                if re.search(r"msh [^\r\n>]*>", decoded):
                    continue
            with self._lock:
                rel = max(0, start_abs - self._rx_base)
                decoded = bytes(self._rx_buf[rel:]).decode("utf-8", errors="replace")
            if not require_match:
                return decoded
            raise StressFailure(
                "command_timeout",
                f"Command {cmd!r} timed out after {timeout}s waiting for {expected!r}; tail={decoded[-220:]!r}",
            )
        return ""

    def dwell(self, seconds: float):
        end = monotonic() + seconds
        while monotonic() < end:
            self.check_fatal()
            sleep(min(0.15, max(0.02, end - monotonic())))


class BooksReadingStressRunner:
    def __init__(self, args):
        self.args = args
        self.rng = random.Random(args.seed)
        self.out_dir = Path(args.output)
        self.out_dir.mkdir(parents=True, exist_ok=True)
        self.shots_dir = self.out_dir / "screenshots"
        self.shots_dir.mkdir(parents=True, exist_ok=True)
        self.events_path = self.out_dir / "events.jsonl"
        self.anomalies_path = self.out_dir / "anomalies.jsonl"
        self.summary_path = self.out_dir / "summary.json"
        self.uart_path = self.out_dir / "uart.log"
        self.console = BooksConsole(args.port, args.baud, self.uart_path, self.log_event, self._on_warn)

        self.started_at = monotonic()
        self.started_iso = datetime.now().isoformat(timespec="seconds")
        self.deadline = self.started_at + args.hours * 3600.0
        self.status = "running"
        self.failure_info: dict | None = None
        self.cycles = 0
        self.current_book: str | None = None
        self.book_indices: list[int] = []
        self.book_titles: dict[int, str] = {}
        self.visited_indices: set[int] = set()
        self.font_ids: list[int] = [0]
        self.fonts_by_id: dict[int, dict] = {
            0: {"id": 0, "name": "MiSans", "volume": "builtin", "size": 0}
        }
        self.current_font_id: int = 0
        self.font_switch_cursor: int = 0
        self.global_font_active_baseline: int = 0
        self.epd_errors_baseline = 0
        self.bg_music_active = False
        self.bg_music_track = ""
        self.last_checkpoint_ts = 0.0
        self.shot_seq = 0

        self.counters = {
            "books_opened": 0,
            "turns_normal_fwd": 0,
            "turns_normal_back": 0,
            "rapid_500ms_bursts": 0,
            "rapid_500ms_presses": 0,
            "rapid_500ms_commits": 0,
            "abuse_300ms_bursts": 0,
            "abuse_300ms_presses": 0,
            "abuse_300ms_commits": 0,
            "typography_changes": 0,
            "layout_changes": 0,
            "font_family_switches": 0,
            "reading_font_switches_ui_quick": 0,
            "reading_font_switches_ui_manage": 0,
            "reading_font_switches_svc": 0,
            "reading_font_to_remote": 0,
            "reading_font_to_builtin": 0,
            "reading_font_remote_pages_turned": 0,
            "reading_font_builtin_pages_turned": 0,
            "reading_font_global_isolation_checks": 0,
            "reading_font_global_isolation_violations": 0,
            "toc_jumps": 0,
            "preempted_chapter_jumps": 0,
            "reopen_resume_checks": 0,
            "app_roundtrips": 0,
            "bg_music_starts": 0,
            "screenshots_taken": 0,
        }
        self.turn_e2e_ms: list[int] = []
        self.turn_panel_ms: list[int] = []
        self.turn_r2r_ms: list[int] = []
        self.turn_within_1s = 0
        self.turn_over_1s = 0
        self.turn_dropped = 0
        self.prep_hits = 0
        self.prep_misses = 0
        self.worst_gap_ms = 0
        self.total_frame_drops = 0
        self.total_frame_reclaims = 0

        self.mem_first: dict | None = None
        self.mem_last: dict | None = None
        self.min_sram_free: int | None = None
        self.min_lv_free: int | None = None
        self.min_app_free: int | None = None
        self.max_acpu_used = 0
        self.max_owners = 0
        self.last_reader_diag: dict = {}
        self.last_l8_stats: dict = {}
        self.anomaly_counts: dict[str, int] = {}
        self.recent_anomalies: deque[dict] = deque(maxlen=25)

    def elapsed_s(self) -> float:
        return round(monotonic() - self.started_at, 1)

    def log_event(self, kind: str, data: dict | None = None):
        rec = {
            "ts": datetime.now().isoformat(timespec="seconds"),
            "elapsed_s": self.elapsed_s(),
            "cycle": self.cycles,
            "kind": kind,
            "book": self.current_book,
        }
        if data:
            rec.update(data)
        with self.events_path.open("a", encoding="utf-8") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    def _on_warn(self, name: str, line: str):
        self.log_event("uart_warn", {"warn": name, "line": line[:220]})

    def record_anomaly(self, severity: str, category: str, detail: str, take_shot: bool = False):
        key = f"{severity}:{category}"
        self.anomaly_counts[key] = self.anomaly_counts.get(key, 0) + 1
        shot_name = None
        if take_shot:
            shot_name = self.capture_screenshot(f"anom_{category}")
        rec = {
            "ts": datetime.now().isoformat(timespec="seconds"),
            "elapsed_s": self.elapsed_s(),
            "cycle": self.cycles,
            "severity": severity,
            "category": category,
            "book": self.current_book,
            "detail": detail,
            "screenshot": shot_name,
        }
        self.recent_anomalies.append(rec)
        with self.anomalies_path.open("a", encoding="utf-8") as f:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
        print(f"  [ANOMALY {severity.upper()}] {category}: {detail}", flush=True)

    def capture_screenshot(self, tag: str) -> str | None:
        if not self.console.ser or not self.console.ser.is_open:
            return None
        try:
            self.shot_seq += 1
            safe_tag = re.sub(r"[^a-zA-Z0-9_-]+", "_", tag)[:36]
            fname = f"{self.shot_seq:04d}_{int(self.elapsed_s())}s_{safe_tag}.png"
            out_path = self.shots_dir / fname
            raw = self.console.command("epd_dump", expected=r"EPD_DUMP_END", timeout=18.0, settle=0.15, retries=1)
            img, _meta = epd_dumper.decode_epd_dump_lines(raw.splitlines(), portrait=True)
            img.save(out_path)
            self.counters["screenshots_taken"] += 1
            return fname
        except Exception as err:
            self.log_event("screenshot_failed", {"tag": tag, "error": str(err)[:160]})
            return None

    def write_summary(self):
        prep_tot = self.prep_hits + self.prep_misses
        norm_tot = self.turn_within_1s + self.turn_over_1s
        summary = {
            "status": self.status,
            "port": self.args.port,
            "profile": self.args.profile,
            "started_at": self.started_iso,
            "updated_at": datetime.now().isoformat(timespec="seconds"),
            "target_hours": self.args.hours,
            "elapsed_s": self.elapsed_s(),
            "elapsed_hours": round(self.elapsed_s() / 3600.0, 3),
            "cycles": self.cycles,
            "total_books_discovered": len(self.book_indices),
            "distinct_books_opened": len(self.visited_indices),
            "current_book": self.current_book,
            "bg_music_active": self.bg_music_active,
            "bg_music_track": self.bg_music_track,
            "reading_fonts": {
                "installed": [self.fonts_by_id[fid] for fid in self.font_ids if fid in self.fonts_by_id],
                "current_id": self.current_font_id,
                "current_name": self.fonts_by_id.get(self.current_font_id, {}).get("name", ""),
                "global_system_active_baseline": self.global_font_active_baseline,
                "switches_ui_quick": self.counters["reading_font_switches_ui_quick"],
                "switches_ui_manage": self.counters["reading_font_switches_ui_manage"],
                "switches_svc": self.counters["reading_font_switches_svc"],
                "to_remote": self.counters["reading_font_to_remote"],
                "to_builtin": self.counters["reading_font_to_builtin"],
                "remote_pages_turned": self.counters["reading_font_remote_pages_turned"],
                "builtin_pages_turned": self.counters["reading_font_builtin_pages_turned"],
                "global_isolation_checks": self.counters["reading_font_global_isolation_checks"],
                "global_isolation_violations": self.counters["reading_font_global_isolation_violations"],
            },
            "counters": dict(self.counters),
            "turn_metrics": {
                "normal_measured": norm_tot,
                "within_1s_pct": round(100.0 * self.turn_within_1s / norm_tot, 1) if norm_tot else 0.0,
                "dropped": self.turn_dropped,
                "prepared_hit_pct": round(100.0 * self.prep_hits / prep_tot, 1) if prep_tot else 0.0,
                "e2e_p50_ms": pct(self.turn_e2e_ms, 0.50),
                "e2e_p95_ms": pct(self.turn_e2e_ms, 0.95),
                "e2e_max_ms": max(self.turn_e2e_ms, default=0),
                "r2r_p50_ms": pct(self.turn_r2r_ms, 0.50),
                "r2r_p95_ms": pct(self.turn_r2r_ms, 0.95),
                "panel_p50_ms": pct(self.turn_panel_ms, 0.50),
                "panel_p95_ms": pct(self.turn_panel_ms, 0.95),
                "rapid_commit_ratio_pct": round(
                    100.0 * self.counters["rapid_500ms_commits"] / self.counters["rapid_500ms_presses"], 1
                ) if self.counters["rapid_500ms_presses"] else 0.0,
                "worst_rapid_gap_ms": self.worst_gap_ms,
                "total_frame_drops": self.total_frame_drops,
                "total_frame_reclaims": self.total_frame_reclaims,
            },
            "memory": {
                "first": self.mem_first,
                "last": self.mem_last,
                "min_sram_free": self.min_sram_free,
                "min_lv_free": self.min_lv_free,
                "min_app_free": self.min_app_free,
                "max_acpu_used": self.max_acpu_used,
                "max_owners": self.max_owners,
            },
            "last_reader_diag": self.last_reader_diag,
            "last_l8_stats": self.last_l8_stats,
            "uart_critical_counts": dict(self.console.critical_counts),
            "uart_warn_counts": dict(self.console.warn_counts),
            "anomaly_counts": dict(self.anomaly_counts),
            "recent_anomalies": list(self.recent_anomalies),
            "failure": self.failure_info,
        }
        tmp = self.summary_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        tmp.replace(self.summary_path)

    def ensure_silent(self):
        out = self.console.command("svc sound mute on", expected=r"effective=0,0,0,0|sound mute", timeout=5.0, settle=0.1, require_match=False)
        if "effective=0,0,0,0" not in out:
            st = self.console.command("svc sound status", expected=r"effective=", timeout=4.0, settle=0.08, require_match=False)
            if "effective=0,0,0,0" not in st:
                raise StressFailure("mute_failed", f"Could not verify 100% silence: {st.strip()[:180]}")

    def tap(self, x: int, y: int, wait: float = 0.55):
        x = max(10, min(674, int(x)))
        y = max(10, min(1206, int(y)))
        self.console.command(
            f"tp_ctrl click {x} {y}",
            expected=r"Clicked at \d+,\d+[\s\S]*?msh [^\r\n>]*>",
            timeout=6.0,
            settle=0.08,
            require_match=False,
        )
        if wait > 0:
            self.console.dwell(wait)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, wait: float = 0.65):
        self.console.command(
            f"tp_ctrl slide {int(x1)} {int(y1)} {int(x2)} {int(y2)}",
            expected=r"Slide frome \d+,\d+[\s\S]*?msh [^\r\n>]*>",
            timeout=6.0,
            settle=0.12,
        )
        if wait > 0:
            self.console.dwell(wait)

    def ui_tree(self, check_errors: bool = True) -> tuple[dict, list[dict], str]:
        raw = ""
        flags = None
        labels: list[dict] = []
        for attempt in range(3):
            raw = self.console.command(
                "ui_state tree",
                expected=r"ui_state locked=\d[\s\S]*?navigation=\d",
                timeout=10.0,
                settle=0.2,
                require_match=False,
            )
            flags = parse_ui_flags(raw)
            labels = parse_labels(raw)
            if flags:
                break
            self.console.dwell(0.25)
        if not flags:
            raise StressFailure("ui_state_parse", f"Missing ui_state header: {raw[-200:]!r}")
        if flags["locked"]:
            raise StressFailure("unexpected_lock", "Device unexpectedly locked during Books stress test")
        if check_errors:
            for item in labels:
                for kw in UI_ERROR_KEYWORDS:
                    if kw in item["text"]:
                        self.record_anomaly("critical", "ui_error_popup", f"UI error text {item['text']!r}", take_shot=True)
                        raise StressFailure("ui_error_popup", f"Visible UI error text {item['text']!r} in {self.current_book!r}")
        return flags, labels, raw

    def dismiss_tf_prompt(self):
        _, labels, _ = self.ui_tree(check_errors=False)
        if find_label(labels, *TF_PROMPT_KEYWORDS, substr=True):
            cancel = find_label(labels, "取消", "Cancel")
            if cancel:
                self.tap(cancel["cx"], cancel["cy"], wait=0.8)

    def sample_health(self, tag: str, include_reader_diag: bool = False):
        mem_raw = self.console.command("mem_state", expected=r"mem_resources [^\r\n]*", timeout=8.0, settle=0.15)
        mem = parse_mem_state(mem_raw)
        epd_raw = self.console.command("epd_stats", expected=r"epd_stats completed=\d+[^\r\n]*", timeout=6.0, settle=0.1)
        epd = parse_epd_stats(epd_raw)
        l8_raw = self.console.command("epd_l8_stats", expected=r"epd_l8 ", timeout=4.0, settle=0.05, require_match=False)
        lm = EPD_L8_RE.search(l8_raw)
        if lm:
            self.last_l8_stats = {
                "du": int(lm[1]), "gl": int(lm[2]), "armed": int(lm[3]),
                "fired": int(lm[4]), "done": int(lm[5]), "deferred": int(lm[6]),
                "retry": int(lm[7]), "cancelled": int(lm[8]),
            }

        if not mem.get("heaps"):
            raise StressFailure("mem_state_parse", f"Unparseable mem_state: {mem_raw[-200:]!r}")
        if mem.get("protocol_errors", 0) > 0:
            raise StressFailure("mem_protocol_error", f"mem_state errors={mem['protocol_errors']}")
        if mem.get("retired", 0) > 0:
            self.record_anomaly("warning", "retired_owners_nonzero", f"mem_state retired={mem['retired']}")
        if epd and epd["errors"] > self.epd_errors_baseline:
            self.record_anomaly("critical", "epd_refresh_error", f"epd_stats errors rose to {epd['errors']}", take_shot=True)
            raise StressFailure("epd_refresh_error", f"epd_stats errors={epd['errors']} > baseline={self.epd_errors_baseline}")

        sram_free = mem["heaps"].get("heap", {}).get("free", 0)
        lv_free = mem["heaps"].get("lv_psram", {}).get("free", 0)
        app_free = mem["heaps"].get("app_imag", {}).get("free", 0)
        acpu_used = mem["heaps"].get("acpu_algorithm", {}).get("unavailable", 0)
        owners = mem.get("owners_used", 0)

        self.min_sram_free = sram_free if self.min_sram_free is None else min(self.min_sram_free, sram_free)
        self.min_lv_free = lv_free if self.min_lv_free is None else min(self.min_lv_free, lv_free)
        self.min_app_free = app_free if self.min_app_free is None else min(self.min_app_free, app_free)
        self.max_acpu_used = max(self.max_acpu_used, acpu_used)
        self.max_owners = max(self.max_owners, owners)

        if app_free and app_free < 192 * 1024:
            raise StressFailure("psram_critical", f"app_imag free={app_free}")
        if sram_free and sram_free < 6 * 1024:
            raise StressFailure("sram_critical", f"SRAM heap free={sram_free}")
        if owners >= mem.get("owners_cap", 128) - 8:
            raise StressFailure("owner_leak", f"owners={owners}/{mem.get('owners_cap')}")

        snap = {
            "elapsed_s": self.elapsed_s(),
            "cycle": self.cycles,
            "sram_free": sram_free,
            "lv_free": lv_free,
            "app_free": app_free,
            "acpu_used": acpu_used,
            "owners": owners,
            "retired": mem.get("retired", 0),
            "errors": mem.get("protocol_errors", 0),
            "resources": mem.get("resources", {}),
            "epd": epd,
        }
        if self.mem_first is None:
            self.mem_first = snap
        self.mem_last = snap

        if include_reader_diag:
            diag_raw = self.console.command("svc books reader diagnostic", expected=r"reader font-io:", timeout=6.0, settle=0.1, require_match=False)
            d: dict = {}
            if (m := FONT_PREP_RE.search(diag_raw)):
                d.update({"glyph_hits": int(m[1]), "glyph_misses": int(m[2]), "prepare_failures": int(m[3])})
                if int(m[3]) > 0:
                    self.record_anomaly("warning", "glyph_prepare_failures", f"prepare_failures={m[3]}")
            if (m := REMOTE_OOM_RE.search(diag_raw)):
                d.update({"oom_budget": int(m[1]), "oom_reserve": int(m[2]), "oom_alloc": int(m[3]), "oom_postcheck": int(m[4])})
            if (m := FONT_IO_RE.search(diag_raw)):
                d.update({"font_io_calls": int(m[1]), "font_io_errors": int(m[3])})
                if int(m[3]) > 0:
                    self.record_anomaly("error", "font_io_errors", f"font-io errors={m[3]}")
            if d:
                self.last_reader_diag = d

        self.log_event("health", {"tag": tag, **snap})
        self.write_summary()
        print(
            f"[{self.args.port} {self.elapsed_s():7.1f}s C{self.cycles:03d}] {tag:16s} "
            f"book={str(self.current_book or '-'):16.16s} "
            f"sram={sram_free//1024:3d}K lv={lv_free//1024:4d}K app={app_free//1024:5d}K "
            f"own={owners:2d} ret={mem.get('retired',0)} "
            f"turns={self.counters['turns_normal_fwd']+self.counters['turns_normal_back']+self.counters['rapid_500ms_commits']+self.counters['abuse_300ms_commits']}",
            flush=True,
        )
        return epd

    def bootstrap(self):
        self.console.watching_fatal = False
        try:
            self.console.command("", expected=r"msh [^\r\n>]*>", timeout=4.0, settle=0.08)
        except StressFailure:
            self.console.close()
            sftool_soft_reset(self.args.port, 1500000)
            sleep(5.0)
            self.console.open()
            self.console.command("ui_state", expected=r"ui_state locked=\d", timeout=25.0, settle=0.25)

        self.ensure_silent()

        pm = self.console.command("pm_dump", expected=r"pm current sleep mode: [^\r\n]+", timeout=5.0, settle=0.1, require_match=False)
        if "Idle Mode" not in pm:
            self.record_anomaly("warning", "pm_mode_unexpected", pm.strip()[:160])

        flags, _, _ = self.ui_tree(check_errors=False)
        if flags["locked"]:
            self.swipe(120, 1120, 580, 1120, wait=1.0)
        self.dismiss_tf_prompt()

        # Discover installed reading fonts; auto-import from TF card if only builtin exists
        self.ensure_reading_fonts()

        # Ensure screen/system sleep = Never in Settings
        self.console.command("nav_app settings", expected=r"switch app=settings complete|msh [^\r\n>]*>", timeout=20.0, settle=0.6)
        self.console.dwell(0.6)
        self.dismiss_tf_prompt()
        _, labels, _ = self.ui_tree(check_errors=False)
        lock_row = find_label(labels, "桌面与锁屏", "锁屏与墙纸", "Home & Lock")
        if lock_row:
            self.tap(lock_row["cx"], lock_row["cy"], wait=0.7)
            _, labels, _ = self.ui_tree(check_errors=False)
            for item_name in ("屏幕睡眠", "系统休眠"):
                row = find_label(labels, item_name)
                if not row:
                    continue
                if any(abs(it["cy"] - (row["cy"] + 52)) < 28 and it["text"] == "永不" for it in labels):
                    continue
                self.tap(row["cx"], row["cy"], wait=0.6)
                _, sub, _ = self.ui_tree(check_errors=False)
                never = find_label(sub, "永不", "Never")
                if never:
                    self.tap(never["cx"], never["cy"], wait=0.6)
                _, after, _ = self.ui_tree(check_errors=False)
                if find_label(after, "永不", "Never"):
                    self.tap(48, 102, wait=0.6)
                _, labels, _ = self.ui_tree(check_errors=False)

        epd_raw = self.console.command("epd_stats", expected=r"epd_stats completed=\d+[^\r\n]*", timeout=6.0, settle=0.1)
        epd = parse_epd_stats(epd_raw)
        if epd:
            self.epd_errors_baseline = epd["errors"]

        # Open Books app and discover all books via `svc books bookshelf list`
        self.open_bookshelf()
        blist = self.console.command("svc books bookshelf list", expected=r"bookshelf|msh [^\r\n>]*>", timeout=12.0, settle=0.4, require_match=False)
        self.console.dwell(1.2)
        # Also pull recent lines in case async worker printed list lines after msh prompt
        combined = blist + "\n" + "\n".join(self.console.recent_lines(80))
        for line in combined.splitlines():
            m = BOOK_LIST_RE.search(line)
            if m:
                idx = int(m[1])
                self.book_titles[idx] = m[2].strip()[:48]
            else:
                m2 = BOOK_LIST_ALT_RE.search(line)
                if m2:
                    idx = int(m2[1])
                    self.book_titles[idx] = m2[2].strip()[:48]
        if self.book_titles:
            self.book_indices = sorted(self.book_titles.keys())
        else:
            # Fallback: discover count from shelf pages (9 per page)
            _, labels, _ = self.ui_tree(check_errors=False)
            _, tot_p = self.bookshelf_page_info(labels)
            self.book_indices = list(range(max(9, (tot_p - 1) * 9 + 1)))
        print(f"[{self.args.port}] Discovered {len(self.book_indices)} books for stress rotation", flush=True)

        self.console.watching_fatal = True
        self.sample_health("bootstrap_ready", include_reader_diag=True)
        self.capture_screenshot("bootstrap_bookshelf")
        self.last_checkpoint_ts = monotonic()

    def bookshelf_page_info(self, labels: list[dict]) -> tuple[int, int]:
        for it in labels:
            m = SHELF_PAGE_RE.match(it["text"])
            if m and it["cy"] > 1050:
                return int(m[1]), int(m[2])
        return 1, 1

    def is_in_reader(self, labels: list[dict]) -> bool:
        if find_label(labels, "书架", "Books", "Bookshelf"):
            return False
        if find_label(labels, "电量：", substr=True) is not None:
            return True
        if any(PERCENT_RE.match(it["text"]) and it["cy"] > 1140 for it in labels):
            return True
        return any((it["x2"] - it["x1"]) >= 600 and (it["y2"] - it["y1"]) >= 1000 for it in labels)

    def is_reader_menu_open(self, labels: list[dict]) -> bool:
        return find_label(labels, "目录") is not None and find_label(labels, "排版") is not None

    def is_reader_loading(self, labels: list[dict]) -> bool:
        return find_label(labels, "正在准备文档", "正在加载", "Loading", substr=True) is not None

    def open_bookshelf(self):
        self.current_book = None
        self.console.command("nav_app books", expected=r"switch app=books complete|msh [^\r\n>]*>", timeout=25.0, settle=0.8)
        self.console.dwell(1.2)
        self.dismiss_tf_prompt()
        _, labels, _ = self.ui_tree()
        if not find_label(labels, "书架", "Books", "Bookshelf"):
            self.exit_reader_to_bookshelf()

    def exit_reader_to_bookshelf(self):
        # If ACPU is actively converting a deep chapter ("正在准备文档"), wait up to 75s before backing out.
        load_wait_end = monotonic() + 75.0
        while monotonic() < load_wait_end:
            _, labels, _ = self.ui_tree(check_errors=True)
            if find_label(labels, "书架", "Books", "Bookshelf"):
                self.current_book = None
                return
            if not self.is_reader_loading(labels):
                break
            self.console.dwell(1.5)

        for _ in range(6):
            out = self.console.command(
                "svc books reader back",
                expected=r"dispatched|rejected|busy|msh [^\r\n>]*>",
                timeout=5.0,
                settle=0.15,
                require_match=False,
            )
            self.console.dwell(1.5)
            _, labels, _ = self.ui_tree(check_errors=True)
            if find_label(labels, "书架", "Books", "Bookshelf"):
                self.current_book = None
                return
            if "busy" in out or self.is_reader_loading(labels):
                self.console.dwell(2.0)
                continue
            if self.is_reader_menu_open(labels):
                self.tap(48, 56, wait=1.8)
            else:
                self.tap(342, 608, wait=0.9)
                _, mlabels, _ = self.ui_tree(check_errors=True)
                if self.is_reader_menu_open(mlabels):
                    self.tap(48, 56, wait=1.8)
        _, labels, _ = self.ui_tree(check_errors=True)
        if not find_label(labels, "书架", "Books", "Bookshelf"):
            raise StressFailure("exit_reader_stuck", f"Stuck leaving reader for {self.current_book!r}")
        self.current_book = None

    def open_book_by_index(self, idx: int) -> str:
        self.dismiss_tf_prompt()
        title = self.book_titles.get(idx, f"book_{idx}")
        self.current_book = title
        self.log_event("open_book_start", {"index": idx, "title": title})
        dispatched = False
        for attempt in range(12):
            out = self.console.command(
                f"svc books bookshelf open {idx}",
                expected=r"dispatched to UI|rejected:",
                timeout=6.0,
                settle=0.3,
                require_match=False,
            )
            if "run svc bookshelf list" in out:
                self.console.command(
                    "svc books bookshelf list",
                    expected=r"list complete",
                    timeout=12.0,
                    settle=0.4,
                    require_match=False,
                )
                self.console.dwell(0.5)
                continue
            if "rejected:" in out and "dispatched to UI" not in out:
                self.console.dwell(1.2)
                continue
            if "dispatched to UI" in out:
                dispatched = True
                break
            self.console.dwell(0.8)
        if not dispatched:
            raise StressFailure("open_book_dispatch_failed", f"Book idx={idx} ({title}) rejected across 12 attempts")
        start_ts = monotonic()
        deadline = start_ts + 90.0
        hard_deadline = start_ts + 300.0
        while True:
            _, labels, _ = self.ui_tree(check_errors=True)
            if self.is_in_reader(labels) and not self.is_reader_loading(labels):
                break
            now = monotonic()
            if now >= deadline:
                if now < hard_deadline and self.is_reader_loading(labels):
                    mem_raw = self.console.command("mem_state", expected=r"mem_resources [^\r\n]*", timeout=8.0, settle=0.15)
                    acpu_used = parse_mem_state(mem_raw).get("heaps", {}).get("acpu_algorithm", {}).get("unavailable", 0)
                    if acpu_used > 4096:
                        deadline = min(hard_deadline, now + 30.0)
                        self.console.dwell(1.5)
                        continue
                raise StressFailure("open_book_timeout", f"Book idx={idx} ({title}) did not load within {int(now-start_ts)}s")
            self.console.dwell(1.2)

        rstate = self.console.command("svc books reader state", expected=r"reader state|msh [^\r\n>]*>", timeout=5.0, settle=0.1, require_match=False)
        self.counters["books_opened"] += 1
        self.visited_indices.add(idx)
        self.log_event("open_book_ready", {"index": idx, "title": title, "load_s": round(monotonic() - start_ts, 2), "state": rstate.strip()[:180]})
        return title

    def _refresh_font_catalog(self) -> list[int]:
        flist = self.console.command(
            "svc font list", expected=r"font list count=", timeout=6.0, settle=0.2, require_match=False
        )
        found: dict[int, dict] = {}
        selected_id = self.current_font_id
        for m in FONT_ITEM_RE.finditer(flist):
            fid = int(m[1])
            avail = int(m[2])
            sel = int(m[3])
            vol = m[5]
            size = int(m[6])
            name = m[8].strip()
            if avail == 1 and (fid == 0 or size >= 100_000):
                found[fid] = {"id": fid, "name": name, "volume": vol, "size": size}
                if sel == 1:
                    selected_id = fid
        if found:
            self.fonts_by_id = found
            self.font_ids = sorted(found.keys())
            self.current_font_id = selected_id if selected_id in found else self.font_ids[0]
        return self.font_ids

    def ensure_reading_fonts(self):
        """Ensure >=2 reading fonts (builtin + external TTF on TF card) without touching global system font."""
        self._refresh_font_catalog()
        if len(self.font_ids) < 2:
            candidates: list[tuple[int, int, str]] = []
            for d in ("/sdcard/Download", "/sdcard/fonts", "/sdcard/Fonts"):
                out = self.console.command(f"ls {d}", expected=r"msh [^\r\n>]*>", timeout=5.0, settle=0.15, require_match=False)
                if "No such directory" in out:
                    continue
                for line in out.splitlines():
                    m = SD_FONT_FILE_RE.match(line)
                    if not m:
                        continue
                    fname, fsize = m.group(1), int(m.group(2))
                    if 100_000 <= fsize <= 32_000_000:
                        prio = 0 if "lxgw" in fname.lower() else (1 if "noto" in fname.lower() or "source" in fname.lower() else 2)
                        candidates.append((prio, -fsize, f"{d}/{fname}"))
            candidates.sort()
            imported = 0
            for _, _, fpath in candidates:
                if imported >= 2:
                    break
                print(f"[{self.args.port}] Auto-importing reading font from TF card: {fpath}", flush=True)
                imp = self.console.command(
                    f"svc font import {fpath}",
                    expected=r"font import ",
                    timeout=8.0,
                    settle=0.15,
                    require_match=False,
                )
                if "accepted" not in imp:
                    continue
                wait_end = monotonic() + 120.0
                while monotonic() < wait_end:
                    st = self.console.command(
                        "svc font status", expected=r"font status ", timeout=5.0, settle=0.08, require_match=False
                    )
                    sm = FONT_STATUS_RE.search(st)
                    if sm and int(sm.group(2)) == 0:
                        if sm.group(3) == "done" and int(sm.group(5)) == 0:
                            imported += 1
                            print(f"[{self.args.port}] Imported reading font id={sm.group(8)} OK", flush=True)
                        else:
                            print(f"[{self.args.port}] Skipped font {fpath}: phase={sm.group(3)} err={sm.group(5)}", flush=True)
                        break
                    self.console.dwell(1.5)
                self._refresh_font_catalog()
                if len(self.font_ids) >= 3:
                    break

        sf = self.console.command("sys_font", expected=r"global_font ", timeout=5.0, settle=0.1, require_match=False)
        sm = SYS_FONT_RE.search(sf)
        if sm:
            self.global_font_active_baseline = int(sm.group(1))
            self.current_font_id = int(sm.group(2))
            if int(sm.group(3)) != 0:
                self.record_anomaly("warning", "global_font_pending_at_boot", sf.strip()[:180])
        desc = [(fid, self.fonts_by_id[fid]["name"], self.fonts_by_id[fid]["volume"]) for fid in self.font_ids]
        print(f"[{self.args.port}] Reading fonts ready (distinct from global system font): {desc}", flush=True)
        if len(self.font_ids) < 2:
            self.record_anomaly("warning", "no_external_reading_font", f"Only {self.font_ids} available; reading font switch skipped")

    def _verify_reading_font_applied(self, target_id: int, via: str) -> bool:
        """Wait for reading font select to finish and verify strict isolation from global system font."""
        applied = False
        last_st = ""
        for _ in range(50):
            st = self.console.command(
                "svc font status", expected=r"font status ", timeout=4.0, settle=0.06, require_match=False
            )
            last_st = st.strip()[:180]
            sm = FONT_STATUS_RE.search(st)
            if sm and int(sm.group(2)) == 0:
                phase = sm.group(3)
                err = int(sm.group(5))
                sel = int(sm.group(9))
                if phase == "failed" or err != 0:
                    self.record_anomaly("error", "reading_font_select_failed", f"via={via} target={target_id}: {last_st}", take_shot=True)
                    return False
                if sel == target_id:
                    applied = True
                break
            self.console.dwell(0.35)

        if not applied:
            self.record_anomaly("error", "reading_font_select_mismatch", f"via={via} target={target_id}: {last_st}", take_shot=True)
            return False

        # Verify strict isolation from Global System Font (active unchanged, system_pending=0, no DFU reboot)
        sf = self.console.command("sys_font", expected=r"global_font ", timeout=5.0, settle=0.08, require_match=False)
        gm = SYS_FONT_RE.search(sf)
        self.counters["reading_font_global_isolation_checks"] += 1
        if gm:
            g_active, g_reading, g_pending = int(gm.group(1)), int(gm.group(2)), int(gm.group(3))
            if g_reading != target_id or g_active != self.global_font_active_baseline or g_pending != 0:
                self.counters["reading_font_global_isolation_violations"] += 1
                self.record_anomaly(
                    "error",
                    "reading_font_global_isolation_violation",
                    f"via={via} target={target_id} global_active={g_active} reading={g_reading} system_pending={g_pending}",
                    take_shot=True,
                )
        self.current_font_id = target_id
        self.counters["font_family_switches"] += 1
        if target_id > 0:
            self.counters["reading_font_to_remote"] += 1
        else:
            self.counters["reading_font_to_builtin"] += 1
        self.log_event("reading_font_switched", {
            "via": via,
            "font_id": target_id,
            "font_name": self.fonts_by_id.get(target_id, {}).get("name", ""),
            "volume": self.fonts_by_id.get(target_id, {}).get("volume", ""),
        })
        return True

    def _open_reader_fonts_tab(self) -> list[dict] | None:
        """Simulate user opening Reader Menu -> 排版 -> 阅读字体 list."""
        for _ in range(6):
            _, pre_labels, _ = self.ui_tree(check_errors=True)
            if not self.is_reader_loading(pre_labels):
                break
            self.console.dwell(1.5)
        self.tap(342, 608, wait=0.9)
        _, labels, _ = self.ui_tree(check_errors=True)
        if not self.is_reader_menu_open(labels):
            self.tap(342, 608, wait=1.0)
            _, labels, _ = self.ui_tree(check_errors=True)
        if not self.is_reader_menu_open(labels):
            return None
        tab = find_label(labels, "排版", "Type")
        if not tab:
            self.tap(342, 240, wait=0.8)
            return None
        self.tap(tab["cx"], tab["cy"], wait=0.9)
        _, labels, _ = self.ui_tree(check_errors=True)
        fbtn = find_label(labels, "阅读字体:", "字体:", "Font:", substr=True)
        if not fbtn:
            self.tap(342, 240, wait=0.8)
            return None
        self.tap(fbtn["cx"], fbtn["cy"], wait=0.9)
        _, labels, _ = self.ui_tree(check_errors=True)
        return labels

    def _dismiss_reader_menu(self):
        self.tap(342, 240, wait=0.9)
        _, after, _ = self.ui_tree(check_errors=True)
        if self.is_reader_menu_open(after):
            self.tap(342, 170, wait=0.9)
            _, after, _ = self.ui_tree(check_errors=True)
        if self.is_reader_menu_open(after):
            self.tap(632, 480, wait=0.9)

    def switch_reading_font(self, in_reader: bool = True, via: str = "auto"):
        """Simulate normal user reading-font switching (distinct from global system font replacement).

        Paths simulated when reading a book:
          - ui_quick : Reader Menu -> 排版 -> 阅读字体 -> tap target font -> close menu -> keep reading
          - ui_manage: Reader Menu -> 排版 -> 阅读字体 -> 字体管理 -> tap font -> 字体预览 -> 设为阅读字体 -> Back -> keep reading
          - svc      : `svc font select <id>` (used outside reader or fallback)
        """
        if len(self.font_ids) <= 1:
            return
        others = [fid for fid in self.font_ids if fid != self.current_font_id]
        if not others:
            return
        target_id = others[self.font_switch_cursor % len(others)]
        self.font_switch_cursor += 1
        target_name = self.fonts_by_id.get(target_id, {}).get("name", "")

        if in_reader and target_name:
            mode = via
            if mode == "auto":
                mode = "ui_manage" if (self.font_switch_cursor % 3 == 0) else "ui_quick"

            if mode == "ui_quick":
                labels = self._open_reader_fonts_tab()
                if labels:
                    btn = find_font_row_label(labels, target_name, skip_delete_subtitle=False)
                    if btn:
                        self.tap(btn["cx"], btn["cy"], wait=0.9)
                        ok = self._verify_reading_font_applied(target_id, "ui_quick")
                        self._dismiss_reader_menu()
                        self.console.dwell(2.0)
                        self.ui_tree(check_errors=True)
                        if ok:
                            self.counters["reading_font_switches_ui_quick"] += 1
                            return
                    else:
                        self._dismiss_reader_menu()

            elif mode == "ui_manage":
                labels = self._open_reader_fonts_tab()
                if labels:
                    mg = find_label(labels, "字体管理", "Manage fonts")
                    if mg:
                        self.tap(mg["cx"], mg["cy"], wait=1.3)
                        _, mlabels, mraw = self.ui_tree(check_errors=True)
                        if "设为系统字体" in mraw or "重启并安装" in mraw:
                            self.record_anomaly(
                                "error", "reading_font_scope_mismatch",
                                "Books 字体管理 unexpectedly showed system-font/restart action", take_shot=True
                            )
                        row = find_font_row_label(mlabels, target_name, skip_delete_subtitle=True)
                        ok = False
                        if row:
                            self.tap(row["cx"], row["cy"], wait=1.8)
                            _, plabels, praw = self.ui_tree(check_errors=True)
                            if "设为系统字体" in praw or "重启并安装" in praw:
                                self.record_anomaly(
                                    "error", "reading_font_scope_mismatch",
                                    "Books 字体预览 unexpectedly showed system-font/restart action", take_shot=True
                                )
                            apply_btn = find_label(plabels, "设为阅读字体", "Use for reading")
                            if apply_btn:
                                self.tap(apply_btn["cx"], apply_btn["cy"], wait=1.2)
                                ok = self._verify_reading_font_applied(target_id, "ui_manage")
                                # Wait for preview page to finish refreshing "设为阅读字体" -> "当前使用"
                                self.console.dwell(0.9)
                        # Navigate back cleanly: Preview -> Manage List -> Books Reader
                        for _ in range(5):
                            _, cur_labels, _ = self.ui_tree(check_errors=True)
                            in_font_page = (
                                find_label(cur_labels, "字体预览", "Font preview") is not None
                                or (find_label(cur_labels, "任务状态", "Task status") is not None
                                    and find_label(cur_labels, "排版") is None)
                            )
                            if not in_font_page:
                                break
                            self.tap(48, 102, wait=1.0)
                        _, after_back, _ = self.ui_tree(check_errors=True)
                        if self.is_reader_menu_open(after_back):
                            self._dismiss_reader_menu()
                        self.console.dwell(2.0)
                        self.ui_tree(check_errors=True)
                        if ok:
                            self.counters["reading_font_switches_ui_manage"] += 1
                            return
                    else:
                        self._dismiss_reader_menu()

        # Service path (pre-book or fallback if UI menu couldn't open)
        out = self.console.command(
            f"svc font select {target_id}", expected=r"font select ", timeout=5.0, settle=0.1, require_match=False
        )
        self.log_event("font_family_select_svc", {"font_id": target_id, "reply": out.strip()[:140]})
        if self._verify_reading_font_applied(target_id, "svc"):
            self.counters["reading_font_switches_svc"] += 1
        self.console.dwell(1.5)
        self.ui_tree(check_errors=True)

    def exercise_typography_ui(self):
        self.tap(342, 608, wait=0.85)
        _, labels, _ = self.ui_tree(check_errors=True)
        if not self.is_reader_menu_open(labels):
            self.tap(342, 608, wait=0.9)
            _, labels, _ = self.ui_tree(check_errors=True)
        if not self.is_reader_menu_open(labels):
            return
        tab = find_label(labels, "排版")
        if not tab:
            self.tap(342, 200, wait=0.7)
            return
        self.tap(tab["cx"], tab["cy"], wait=0.8)
        _, labels, _ = self.ui_tree(check_errors=True)
        px_item = next((it for it in labels if FONT_PX_RE.match(it["text"])), None)
        if px_item:
            cur_px = int(FONT_PX_RE.match(px_item["text"])[1])
            grow = True if cur_px <= 36 else (False if cur_px >= 56 else self.rng.random() < 0.5)
            steps = self.rng.choice([1, 2])
            for _ in range(steps):
                btn_x = 300 if grow else 72
                self.tap(btn_x, px_item["cy"], wait=1.3)
                self.counters["typography_changes"] += 1
            if self.rng.random() < 0.5:
                choice = self.rng.choice(["紧凑", "适中", "宽松"])
                opt = find_label(labels, choice)
                if opt:
                    self.tap(opt["cx"], opt["cy"], wait=1.1)
                    self.counters["layout_changes"] += 1
        # Dismiss menu
        self.tap(342, 200, wait=0.8)
        _, after, _ = self.ui_tree(check_errors=True)
        if self.is_reader_menu_open(after):
            self.tap(342, 150, wait=0.8)
        self.console.dwell(1.8)
        self.ui_tree(check_errors=True)

    def exercise_toc_and_preempt(self):
        # 1) Query TOC via `svc books reader toc` and test preempted chapter jump (commit 1cdb7d8 path!)
        toc_raw = self.console.command("svc books reader toc", expected=r"msh [^\r\n>]*>", timeout=6.0, settle=0.2, require_match=False)
        self.console.dwell(0.5)
        combined = toc_raw + "\n" + "\n".join(self.console.recent_lines(30))
        chap_ids = sorted({int(m[1]) for m in TOC_ITEM_RE.finditer(combined)})
        if len(chap_ids) >= 3:
            c1, c2 = self.rng.sample(chap_ids, 2)
            # Fire chapter c1 then preempt quickly with chapter c2
            self.console.command(f"svc books reader chapter {c1}", expected=r"msh [^\r\n>]*>", timeout=4.0, settle=0.05, require_match=False)
            self.console.dwell(0.45)
            self.console.command(f"svc books reader chapter {c2}", expected=r"msh [^\r\n>]*>", timeout=4.0, settle=0.1, require_match=False)
            self.counters["preempted_chapter_jumps"] += 1
            self.counters["toc_jumps"] += 2
            self.console.dwell(2.8)
            self.ui_tree(check_errors=True)
            return

        # 2) Fallback: real UI 目录 tab jump
        self.tap(342, 608, wait=0.85)
        _, labels, _ = self.ui_tree(check_errors=True)
        if not self.is_reader_menu_open(labels):
            return
        toc_tab = find_label(labels, "目录")
        if not toc_tab:
            self.tap(342, 200, wait=0.7)
            return
        self.tap(toc_tab["cx"], toc_tab["cy"], wait=1.0)
        _, labels, _ = self.ui_tree(check_errors=True)
        chapters = [
            it for it in labels
            if 360 <= it["cy"] <= 1020 and it["x1"] <= 120 and len(it["text"]) >= 1
            and not SHELF_PAGE_RE.match(it["text"])
        ]
        if chapters:
            pick = self.rng.choice(chapters)
            self.tap(pick["cx"], pick["cy"], wait=2.2)
            self.counters["toc_jumps"] += 1
            self.console.dwell(1.5)
            _, after, _ = self.ui_tree(check_errors=True)
            if self.is_reader_menu_open(after):
                self.tap(342, 150, wait=0.8)
        else:
            self.tap(342, 150, wait=0.8)

    def turn_page_measured(self, forward: bool = True, interval_s: float = 0.95):
        use_swipe = self.rng.random() < 0.25
        seq0 = self.console.telemetry_seq()
        t0 = monotonic()
        if use_swipe:
            y = self.rng.randint(460, 820)
            if forward:
                self.swipe(570, y, 140, y, wait=0.0)
            else:
                self.swipe(140, y, 570, y, wait=0.0)
        else:
            x = self.rng.randint(540, 635) if forward else self.rng.randint(55, 145)
            y = self.rng.randint(460, 920)
            self.tap(x, y, wait=0.0)
        if forward:
            self.counters["turns_normal_fwd"] += 1
        else:
            self.counters["turns_normal_back"] += 1
        if self.current_font_id > 0:
            self.counters["reading_font_remote_pages_turned"] += 1
        else:
            self.counters["reading_font_builtin_pages_turned"] += 1

        commit = panel = ready = None
        req_intent = None
        wait_end = t0 + 4.5
        no_commit_end = t0 + 1.5
        while monotonic() < wait_end:
            self.console.check_fatal()
            evs = self.console.telemetry_since(seq0)
            for ev in evs:
                if ev["kind"] == "request":
                    req_intent = ev.get("intent")
                elif ev["kind"] == "ready" and (req_intent is None or ev.get("intent") == req_intent):
                    ready = ev
                elif ev["kind"] == "commit" and (req_intent is None or ev.get("intent") == req_intent):
                    commit = ev
                elif ev["kind"] == "panel" and commit and ev["ts"] >= commit["ts"] - 0.05:
                    panel = ev
            if commit and panel:
                break
            if not commit and monotonic() >= no_commit_end:
                if not any(e["kind"] == "request" for e in evs):
                    break
            sleep(0.02)

        if ready is not None:
            if ready["prepared"]:
                self.prep_hits += 1
            else:
                self.prep_misses += 1

        if not commit:
            self.turn_dropped += 1
            self.turn_over_1s += 1
        else:
            t_done = panel["ts"] if panel else commit["ts"]
            e2e = int(round((t_done - t0) * 1000))
            self.turn_e2e_ms.append(e2e)
            self.turn_r2r_ms.append(commit["r2r_ms"])
            if panel:
                self.turn_panel_ms.append(panel["panel_ms"])
            if e2e <= 1000:
                self.turn_within_1s += 1
            else:
                self.turn_over_1s += 1

        rem = interval_s - (monotonic() - t0)
        if rem > 0.01:
            self.console.dwell(rem)

    def run_open_loop_burst(self, turns: int, interval_ms: int, direction: int, label: str):
        self.console.command("ui_state", expected=r"ui_state locked=\d", timeout=5.0, settle=0.08)
        self.console.start_burst_capture()
        t0 = monotonic()
        next_fire = t0
        interval_s = interval_ms / 1000.0
        press_times = []
        x = 590 if direction > 0 else 90
        for _ in range(turns):
            now = monotonic()
            if next_fire > now:
                sleep(next_fire - now)
            self.console.check_fatal()
            press_times.append(monotonic())
            self.console.ser.write(f"tp_ctrl click {x} 610\r\n".encode("ascii"))
            self.console.ser.flush()
            next_fire += interval_s

        self.console.dwell(2.5)
        events = self.console.stop_burst_capture()
        self.console.command("ui_state", expected=r"ui_state locked=\d", timeout=8.0, settle=0.1)

        readys = [e for e in events if e["kind"] == "ready"]
        commits = [e for e in events if e["kind"] == "commit"]
        drops = [e for e in events if e["kind"] == "frame_drop"]
        reclaims = [e for e in events if e["kind"] == "frame_reclaim"]
        self.total_frame_drops += len(drops)
        self.total_frame_reclaims += len(reclaims)
        for r in readys:
            if r["prepared"]:
                self.prep_hits += 1
            else:
                self.prep_misses += 1

        ctimes = [c["ts"] for c in commits]
        gaps = []
        if ctimes:
            gaps.append(int(round((ctimes[0] - press_times[0]) * 1000)))
            for a, b in zip(ctimes, ctimes[1:]):
                gaps.append(int(round((b - a) * 1000)))
        max_gap = max(gaps, default=0)
        if label == "rapid500":
            self.counters["rapid_500ms_bursts"] += 1
            self.counters["rapid_500ms_presses"] += turns
            self.counters["rapid_500ms_commits"] += len(commits)
            self.worst_gap_ms = max(self.worst_gap_ms, max_gap)
        else:
            self.counters["abuse_300ms_bursts"] += 1
            self.counters["abuse_300ms_presses"] += turns
            self.counters["abuse_300ms_commits"] += len(commits)
        if self.current_font_id > 0:
            self.counters["reading_font_remote_pages_turned"] += len(commits)
        else:
            self.counters["reading_font_builtin_pages_turned"] += len(commits)

        if max_gap > 4500:
            self.record_anomaly("warning", f"{label}_freeze_gap", f"book={self.current_book} max_gap={max_gap}ms commits={len(commits)}/{turns}", take_shot=True)
        self.log_event("open_loop_burst", {
            "label": label, "dir": "fwd" if direction > 0 else "rev",
            "interval_ms": interval_ms, "presses": turns, "commits": len(commits),
            "max_gap_ms": max_gap, "drops": len(drops), "reclaims": len(reclaims),
        })

    def toggle_silent_bg_music(self, enable: bool):
        self.ensure_silent()
        if not enable:
            if self.bg_music_active:
                self.console.command("svc music stop", expected=r"msh [^\r\n>]*>", timeout=4.0, settle=0.1, require_match=False)
                self.bg_music_active = False
                self.bg_music_track = ""
            return
        self.console.command("nav_app music", expected=r"switch app=music complete|msh [^\r\n>]*>", timeout=20.0, settle=0.8)
        self.console.dwell(1.0)
        self.ensure_silent()
        _, labels, _ = self.ui_tree(check_errors=False)
        _, substr, tag = self.rng.choice(MUSIC_TRACK_TARGETS)
        row = find_label(labels, substr, substr=True)
        if row:
            self.tap(row["cx"], row["cy"], wait=1.5)
            self.ensure_silent()
            st = self.console.command("svc music status", expected=r"music state=|msh [^\r\n>]*>", timeout=4.0, settle=0.1, require_match=False)
            if "playing=1" in st:
                self.bg_music_active = True
                self.bg_music_track = tag
                self.counters["bg_music_starts"] += 1
                self.log_event("bg_music_started", {"track": tag})

    def app_roundtrip(self):
        self.counters["app_roundtrips"] += 1
        self.console.command("nav_app Main", expected=r"switch app=Main complete|msh [^\r\n>]*>", timeout=20.0, settle=0.6)
        self.console.dwell(1.5)
        self.ui_tree(check_errors=True)
        other = self.rng.choice(["settings", "gallery", "notes"])
        self.console.command(f"nav_app {other}", expected=rf"switch app={other} complete|msh [^\r\n>]*>", timeout=20.0, settle=0.7)
        self.console.dwell(1.5)
        self.ui_tree(check_errors=True)
        self.sample_health(f"after_{other}")
        self.open_bookshelf()

    def pick_next_book_index(self) -> int:
        unvisited = [i for i in self.book_indices if i not in self.visited_indices]
        if unvisited:
            return self.rng.choice(unvisited)
        return self.rng.choice(self.book_indices)

    def run_cycle_deep_reflow(self):
        # Flip bookshelf pages to stress cover thumbnail cache
        for _ in range(2):
            _, labels, _ = self.ui_tree(check_errors=True)
            nxt = find_label(labels, ">")
            if nxt:
                self.tap(nxt["cx"], nxt["cy"], wait=0.7)

        idx = self.pick_next_book_index()
        self.open_book_by_index(idx)
        self.console.dwell(2.0)

        # Phase 1: Normal reading in current reading font (8 pages, fwd + look-back)
        for i in range(8):
            if monotonic() >= self.deadline:
                return
            self.turn_page_measured(forward=(i % 5 != 4), interval_s=0.95)

        # Phase 2: Realistic mid-read Reading Font Switch via Books UI (alternates Quick Picker & 字体管理->预览->设为阅读字体)
        self.switch_reading_font(in_reader=True, via="auto")

        # Phase 3: Immediately read 10 pages in the newly switched reading font (normal taps/swipes + look-back)
        for i in range(10):
            if monotonic() >= self.deadline:
                return
            self.turn_page_measured(forward=(i % 5 != 4), interval_s=0.95)

        # Typography & layout reflow while using the active reading font
        self.exercise_typography_ui()
        # TOC jump + preempted chapter jump in active reading font
        self.exercise_toc_and_preempt()
        # 500ms rapid forward + reverse burst in active reading font
        self.run_open_loop_burst(turns=28, interval_ms=500, direction=+1, label="rapid500")
        self.run_open_loop_burst(turns=10, interval_ms=500, direction=-1, label="rapid500")

        self.ui_tree(check_errors=True)
        self.sample_health("mid_book", include_reader_diag=True)

        # Exit, reopen same book to verify reading-font persistence & clean session teardown every 3 cycles
        self.exit_reader_to_bookshelf()
        if self.cycles % 3 == 0 and monotonic() < self.deadline:
            self.open_book_by_index(idx)
            self.counters["reopen_resume_checks"] += 1
            self.turn_page_measured(forward=True, interval_s=0.95)
            self.turn_page_measured(forward=True, interval_s=0.95)
            self.exit_reader_to_bookshelf()

        self.sample_health("returned_shelf")
        if self.cycles % 4 == 0 and monotonic() < self.deadline:
            self.app_roundtrip()

    def run_cycle_rapid_contention(self):
        # Toggle 100%-silent background FLAC/MP3 music every 3 cycles for SDIO/PSRAM contention!
        if self.cycles % 3 == 1 and not self.bg_music_active:
            self.toggle_silent_bg_music(True)
            self.open_bookshelf()
        elif self.cycles % 3 == 0 and self.bg_music_active:
            self.toggle_silent_bg_music(False)
            self.open_bookshelf()

        idx = self.pick_next_book_index()
        self.open_book_by_index(idx)
        self.console.dwell(2.2)

        # Harsh 500ms forward burst in current reading font
        self.run_open_loop_burst(turns=40, interval_ms=500, direction=+1, label="rapid500")
        self.ui_tree(check_errors=True)

        # Mid-read Reading Font Switch via real Books UI right under SDIO2 audio + PSRAM contention!
        self.switch_reading_font(in_reader=True, via="auto")

        # Immediately read 4 normal pages + reverse 500ms + 300ms sub-scan abuse burst in the newly switched reading font!
        for _ in range(4):
            if monotonic() >= self.deadline:
                return
            self.turn_page_measured(forward=True, interval_s=0.95)
        self.run_open_loop_burst(turns=15, interval_ms=500, direction=-1, label="rapid500")
        self.ui_tree(check_errors=True)
        self.run_open_loop_burst(turns=18, interval_ms=300, direction=+1, label="abuse300")
        self.ui_tree(check_errors=True)

        if self.cycles % 2 == 0:
            self.exercise_typography_ui()
            self.exercise_toc_and_preempt()

        self.sample_health("burst_done", include_reader_diag=True)
        self.exit_reader_to_bookshelf()

        # Quick reopen churn of a second book in the newly switched reading font (persistence across book switch)
        if monotonic() < self.deadline:
            idx2 = self.pick_next_book_index()
            self.open_book_by_index(idx2)
            self.counters["reopen_resume_checks"] += 1
            self.run_open_loop_burst(turns=15, interval_ms=500, direction=+1, label="rapid500")
            self.exit_reader_to_bookshelf()

        self.sample_health("churn_done")
        if self.cycles % 4 == 0 and monotonic() < self.deadline:
            self.app_roundtrip()

    def dump_failure(self, err: Exception):
        self.status = "failed"
        self.failure_info = {
            "category": err.category if isinstance(err, StressFailure) else type(err).__name__,
            "detail": str(err),
        }
        self.log_event("stress_failed", self.failure_info)
        self.console.watching_fatal = False
        self.console.fatal_hit = None
        self.capture_screenshot(f"fail_{self.failure_info['category']}")
        diag_path = self.out_dir / "failure_diagnostics.txt"
        sections = [f"FAILURE: {self.failure_info}\n"]
        for cmd, pat in (
            ("ui_state tree", r"ui_state locked=\d"),
            ("mem_state scopes", r"mem_resources [^\r\n]*"),
            ("svc books reader diagnostic", r"reader font-io:"),
            ("epd_stats", r"epd_stats completed=\d+"),
            ("epd_l8_stats", r"epd_l8 "),
            ("ps", r"msh [^\r\n>]*>"),
        ):
            try:
                out = self.console.command(cmd, expected=pat, timeout=4.0, settle=0.15, retries=0, require_match=False)
                sections.append(f"=== {cmd} ===\n{out}\n")
            except Exception as derr:
                sections.append(f"=== {cmd} FAILED: {derr} ===\n")
        sections.append("=== LAST 200 UART LINES ===\n" + "\n".join(self.console.recent_lines(200)) + "\n")
        diag_path.write_text("\n".join(sections), encoding="utf-8")
        self.write_summary()
        print(f"\n[{self.args.port}] FAIL: {err}\nDiagnostics: {diag_path}", flush=True)

    def run(self) -> int:
        self.console.open()
        try:
            self.bootstrap()
            while monotonic() < self.deadline:
                self.cycles += 1
                self.console.check_fatal()
                self.ensure_silent()
                if self.args.profile == "deep-reflow-multiformat":
                    self.run_cycle_deep_reflow()
                else:
                    self.run_cycle_rapid_contention()

                # Periodic visual checkpoint every ~25 minutes
                if monotonic() - self.last_checkpoint_ts >= 1500.0:
                    self.capture_screenshot(f"ckpt_C{self.cycles}")
                    self.last_checkpoint_ts = monotonic()

            if self.bg_music_active:
                self.toggle_silent_bg_music(False)
            self.status = "passed"
            self.sample_health("final_complete", include_reader_diag=True)
            self.capture_screenshot("final_pass")
            self.write_summary()
            print(f"\n[{self.args.port}] PASS: Completed {self.elapsed_s()/3600.0:.2f}h ({self.cycles} cycles), 0 criticals!", flush=True)
            return 0
        except Exception as err:
            self.dump_failure(err)
            return 1
        finally:
            try:
                if self.console.ser and self.console.ser.is_open:
                    self.console.ser.write(b"svc sound mute on\r")
                    self.console.ser.flush()
            except Exception:
                pass
            self.console.close()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=1_000_000)
    ap.add_argument("--hours", type=float, default=5.0)
    ap.add_argument("--profile", choices=("deep-reflow-multiformat", "rapid-churn-contention"), required=True)
    ap.add_argument("--seed", type=int, default=20261204)
    ap.add_argument("--output", type=Path, required=True)
    args = ap.parse_args()
    return BooksReadingStressRunner(args).run()


if __name__ == "__main__":
    raise SystemExit(main())
