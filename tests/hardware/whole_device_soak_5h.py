#!/usr/bin/env python3
"""Harsh 5-hour whole-device 8-app stress test harness for SF32LB57 EPD V1.1.

Designed to exercise the entire device under worse-than-daily-use conditions across
all 8 preinstalled dynamic .sap apps (books, weather, ai_demo, calendr,
gallery, music, notes, store), Launcher, Settings, Control Center, Lock/Wake, reading/system
fonts, background music playback (FLAC/MP3/WAV), background retention/eviction, and
memory management (excluding DFU).

Automatically captures lossless EPD push-buffer screenshots via `epd_dump` on every
anomaly and periodic checkpoint, and writes live `summary.json`, `events.jsonl`,
`anomalies.jsonl`, and `uart.log` per board.
"""

from __future__ import annotations

import argparse
import codecs
from collections import deque
from datetime import datetime
import json
import os
from pathlib import Path
import random
import re
import statistics
import sys
import threading
import time
from time import monotonic, sleep
import traceback

import serial

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOLS_DIR = ROOT / "tools"
for p in (HERE, TOOLS_DIR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

from desktop_smoke import sftool_soft_reset
import dump_epd_screen as epd_dumper

ALL_APPS = ("books", "weather", "ai_demo", "calendr", "gallery", "music", "notes", "store")

LABEL_RE = re.compile(r"ui_label \[(-?\d+),(-?\d+),(-?\d+),(-?\d+)\] ([^\r\n]*)")
UI_STATE_RE = re.compile(r"ui_state locked=(\d+) modal=(\d+) center=(\d+) navigation=(\d+)")
SWITCH_COMPLETE_RE = re.compile(r"switch app=([a-zA-Z0-9_]+) complete ms=(\d+)")
EPD_STATS_RE = re.compile(
    r"epd_stats last_mode=(\w+)[^\r\n]*[\r\n]+epd_stats completed=(\d+).*? errors=(\d+)"
)
AUDIO_STATS_RE = re.compile(
    r"epd_audio_stats\s+active=(\d+)\s+opens=(\d+)\s+closes=(\d+)\s+writes=(\d+)\s+bytes=(\d+)\s+"
    r"errs=(\d+)\s+underrun=(\d+)\s+underrun_raw=(\d+)\s+half=(\d+)\s+susp=(\d+)\s+res=(\d+)\s+"
    r"closed=(\d+)\s+max_gap_ms=(\d+)\s+gap50=(\d+)\s+gap100=(\d+)\s+rate=(\d+)\s+ch=(\d+)\s+a2dp=(\d+)"
    r"(?:\s+spk_ur=(\d+))?"
)
MUSIC_STATUS_RE = re.compile(
    r"music state=(\w+) playing=(\d+) ready=(\d+) seek=(\d+) fmt=(\S+) rate=(\d+) ch=(\d+) "
    r"pos=(\d+) dur=(\d+) err=(\d+) detail=(-?\d+) vol=(\d+) mode=(\d+) path=([^\r\n]*)"
)
MEM_STATE_RE = re.compile(
    r"mem_state initialized=(\d+) metadata=(\d+) sram=(\d+) psram=(\d+) "
    r"owners=(\d+)/(\d+) retired=(\d+) errors=(\d+) transactions=(\d+)/(\d+)"
)
MEM_HEAP_RE = re.compile(
    r"mem_heap id=(\d+) name=(\S+) region=(\d+) parent=(\d+) capacity=(\d+) unavailable=(\d+) "
    r"free=(\d+) known=(\d+) reclaim=(\d+) active=(\d+) inflight=(\d+) pending_free=(\d+) "
    r"unused=(\d+) allocating=(\d+) blocks=(\d+)"
)
MEM_OWNER_RE = re.compile(
    r"mem_owner id=(\d+) account=(\d+) parent=(\d+) kind=(\d+) app=(\S+) "
    r"closed=(\d+) refs=(\d+) blocks=(\d+) allocating=(\d+)"
)
MEM_BG_RE = re.compile(
    r"mem_background id=(\d+) requested=(\d+) effective=(\d+) actual=(\d+) foreground=(\d+) "
    r"tasks=(\d+) revision=(\d+) applied=(\d+) dirty=(\d+) saved=(\d+) result=(\d+)"
)
MEM_RES_RE = re.compile(
    r"mem_resources activities=(\d+) providers=(\d+) resources=(\d+) refs=(\d+) "
    r"physical=(\d+) reclaimed=(\d+) loads=(\d+) failed=(\d+)"
)
COMMIT_LOG_RE = re.compile(
    r"reader commit session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) "
    r"ready_to_ui_ms=(\d+) bind_ms=(\d+) draw_wait_ms=(\d+) total_ms=(\d+)"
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
FONT_IO_RE = re.compile(r"reader font-io: calls=(\d+) requested=(\d+) errors=(\d+)")
HTTP_CONN_RE = re.compile(r"http_conn ok=(\d+)\s+phase=(\d+).*?total_ms=(\d+)\s+last_ret=(-?\d+)\s+detail=(-?\d+)")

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
    ("mem_protocol_error", re.compile(r"mem_.*protocol error|owner.*leak|module.*retire.*failed", re.I)),
    ("act_work_open_fail", re.compile(r"\[act_work_open FAIL\]|\[audio_dev_mem\]")),
]

WARN_UART_PATTERNS = [
    ("font_oom_rescue", re.compile(r"reader font_oom_rescue\b")),
    ("frame_memory", re.compile(r"reader frame_memory\b")),
    ("near_block", re.compile(r"reader near_block\b")),
    ("font_wait", re.compile(r"reader font_wait\b")),
    ("reserve_expand_failed", re.compile(r"resource reserve_expand_failed\b")),
    ("reader_request_rejected", re.compile(r"reader request_rejected\b")),
    ("alloc_failed", re.compile(r"allocation failed|no memory|ENOMEM|out of memory", re.I)),
    ("audio_error", re.compile(r"^(?!.*epd_audio_stats).*(?:audio.*error|flac.*fail|mp3.*error|anyka underrun)", re.I)),
    ("epic_oom", re.compile(r"EPIC: Failed to allocate|lv_draw_buf_create_ex: No memory")),
    ("nav_failed", re.compile(r"ui\.nav.*fail|app_open_failed|dlmodule.*fail", re.I)),
]

# Expected benign strings in offline mode (BT PAN not connected) should not trigger UI error alarms.
BENIGN_UI_TEXT = (
    "未连接", "无网络", "网络不可用", "请先连接网络", "暂无天气数据", "点击同步天气",
    "暂无摘要", "暂无日程", "没有网络", "network", "offline", "网络",
)

UNEXPECTED_UI_ERROR_KEYWORDS = (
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
    "应用启动失败",
    "Out of memory",
    "Failed to open",
)

TF_PROMPT_KEYWORDS = ("是否加载 TF 卡内应用", "Load apps from the TF card")

MUSIC_TRACK_TARGETS = [
    # (page_index_1based, substring_in_ui_label, fmt_label)
    (1, "Randy Edelman", "FLAC_19MB"),
    (1, "Wiz Khalifa", "FLAC_23MB"),
    (1, "Trevor Rabin", "MP3_18MB"),
    (1, "Pianoboy", "MP3_9MB"),
    (1, "000-memory-regression", "WAV_3MB"),
    (2, "日落大道", "FLAC_98MB"),
    (2, "曾经是情侣", "FLAC_144MB"),
]

WEATHER_CITY_TARGETS = [
    ("101010100", "北京"),
    ("101020100", "上海"),
    ("101280601", "深圳"),
    ("101210101", "杭州"),
    ("101190101", "南京"),
    ("101270101", "成都"),
]

AI_PROMPTS_PINYIN = [
    (["nihao", "beijing"], "你好北京"),
    (["jintian", "tianqi"], "今天天气"),
    (["zhongguo", "shoudu"], "中国首都"),
    (["shijie", "diqiu"], "世界地球"),
    (["shenme", "guang"], "什么光"),
    (["nihao", "shijie"], "你好世界"),
]

NOTE_PROMPTS_PINYIN = [
    (["ceshi", "biji"], "测试笔记"),
    (["dushu", "jilu"], "读书记录"),
    (["gongzuo", "jihua"], "工作计划"),
    (["kaihui", "jilu"], "开会记录"),
]

CAL_TITLES_PINYIN = [
    (["huiyi"], "会议"),
    (["dushu"], "读书"),
    (["tixing"], "提醒"),
    (["ceshi"], "测试"),
]


class LiveConsole:
    """Thread-safe continuous UART reader + command executor with live telemetry & anomaly hooks."""

    def __init__(self, port: str, baud: int, log_path: Path, on_uart_alert):
        self.port_name = port
        self.baud = baud
        self.log_path = log_path
        self.on_uart_alert = on_uart_alert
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
        self.watching = False
        self.suppress_reboot_until = 0.0
        self.switch_events: deque[dict] = deque(maxlen=2000)
        self.commit_events: deque[dict] = deque(maxlen=2000)
        self.http_ok_count = 0
        self.http_fail_count = 0
        self.warn_counts = {name: 0 for name, _ in WARN_UART_PATTERNS}
        self.critical_counts = {name: 0 for name, _ in CRITICAL_UART_PATTERNS}
        self.last_rx_monotonic = 0.0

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
        self.last_rx_monotonic = monotonic()
        self._stop.clear()
        self._thread = threading.Thread(target=self._reader_loop, name=f"uart-{self.port_name}", daemon=True)
        self._thread.start()

    def close(self):
        self._stop.set()
        if self._thread:
            self._thread.join(timeout=2)
            self._thread = None
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None
        if self.log_file:
            try:
                self.log_file.flush()
                self.log_file.close()
            except Exception:
                pass
            self.log_file = None

    def _reader_loop(self):
        while not self._stop.is_set():
            try:
                waiting = self.ser.in_waiting if self.ser else 0
                data = self.ser.read(waiting or 1) if self.ser else b""
            except Exception:
                if self._stop.is_set():
                    break
                sleep(0.05)
                continue
            if not data:
                continue
            now = monotonic()
            self.last_rx_monotonic = now
            if self.log_file:
                self.log_file.write(data)
                self.log_file.flush()
            text = self._decoder.decode(data)
            with self._lock:
                self._rx_buf.extend(data)
                if len(self._rx_buf) > 512 * 1024:
                    drop = len(self._rx_buf) - 256 * 1024
                    del self._rx_buf[:drop]
                    self._rx_base += drop
            if text:
                self._ingest_text(text, now)

    def _ingest_text(self, text: str, now: float):
        buf = self._line_partial + text
        lines = buf.splitlines(keepends=True)
        self._line_partial = ""
        for raw in lines:
            if not (raw.endswith("\n") or raw.endswith("\r")):
                self._line_partial = raw
                break
            line = raw.strip()
            if not line:
                continue
            with self._lock:
                self._recent_lines.append(line)

            m_sw = SWITCH_COMPLETE_RE.search(line)
            if m_sw:
                self.switch_events.append({
                    "ts": now,
                    "app": m_sw.group(1),
                    "ms": int(m_sw.group(2)),
                })

            m_cm = COMMIT_LOG_RE.search(line)
            if m_cm:
                self.commit_events.append({
                    "ts": now,
                    "req_ready_ms": int(m_cm.group(3)),
                    "ready_ui_ms": int(m_cm.group(4)),
                    "bind_ms": int(m_cm.group(5)),
                    "draw_wait_ms": int(m_cm.group(6)),
                    "total_ms": int(m_cm.group(7)),
                })

            m_http = HTTP_CONN_RE.search(line)
            if m_http:
                if int(m_http.group(1)) == 1:
                    self.http_ok_count += 1
                else:
                    self.http_fail_count += 1

            if not self.watching:
                continue

            for name, pat in CRITICAL_UART_PATTERNS:
                if pat.search(line):
                    if name == "unexpected_reboot" and now < self.suppress_reboot_until:
                        continue
                    self.critical_counts[name] += 1
                    self.on_uart_alert("critical", name, line)
                    break

            for name, pat in WARN_UART_PATTERNS:
                if pat.search(line):
                    self.warn_counts[name] += 1
                    # Avoid spamming alerts for high-frequency benign traces; escalate select ones
                    if name in ("font_oom_rescue", "alloc_failed", "audio_error", "nav_failed", "epic_oom"):
                        self.on_uart_alert("warning", name, line)
                    break

    def rx_offset(self) -> int:
        with self._lock:
            return self._rx_base + len(self._rx_buf)

    def read_since(self, offset: int) -> str:
        with self._lock:
            rel = max(0, offset - self._rx_base)
            chunk = bytes(self._rx_buf[rel:])
        return chunk.decode("utf-8", errors="replace")

    def recent_tail(self, count: int = 80) -> list[str]:
        with self._lock:
            return list(self._recent_lines)[-count:]

    def cmd(
        self,
        command: str,
        expected: str = r"msh [^\r\n>]*>",
        timeout: float = 5.0,
        settle: float = 0.05,
        require_match: bool = True,
        log_command: str | None = None,
    ) -> str:
        if not self.ser or not self.ser.is_open:
            raise RuntimeError(f"{self.port_name}: serial port closed")
        start_off = self.rx_offset()
        shown = log_command if log_command is not None else command
        marker = f"\n>>> [{datetime.now().strftime('%H:%M:%S.%f')[:-3]}] {shown}\n".encode("utf-8")
        if self.log_file:
            self.log_file.write(marker)
            self.log_file.flush()
        self.ser.write(command.encode("utf-8") + b"\r\n")
        self.ser.flush()

        deadline = monotonic() + timeout
        matched_at = None
        last_len = 0
        last_grow = monotonic()
        while monotonic() < deadline:
            text = self.read_since(start_off)
            if len(text) != last_len:
                last_len = len(text)
                last_grow = monotonic()
            if expected and re.search(expected, text):
                if matched_at is None:
                    matched_at = monotonic()
                if monotonic() - last_grow >= settle:
                    return text
            sleep(0.02)
        text = self.read_since(start_off)
        if require_match:
            raise TimeoutError(f"{self.port_name}: {shown!r} timed out waiting for {expected!r}; got tail={text[-240:]!r}")
        return text


def parse_labels(text: str) -> list[tuple[int, int, int, int, str]]:
    return [
        (int(a), int(b), int(c), int(d), t.strip())
        for a, b, c, d, t in LABEL_RE.findall(text)
    ]


def find_label(text: str, *names: str, exact: bool = True) -> tuple[int, int, str] | None:
    lbls = parse_labels(text)
    for name in names:
        for x1, y1, x2, y2, t in lbls:
            if (t == name) if exact else (name in t):
                return (x1 + x2) // 2, (y1 + y2) // 2, t
    return None


def find_label_last(text: str, *names: str, exact: bool = True) -> tuple[int, int, str] | None:
    lbls = parse_labels(text)
    for name in names:
        for x1, y1, x2, y2, t in reversed(lbls):
            if (t == name) if exact else (name in t):
                return (x1 + x2) // 2, (y1 + y2) // 2, t
    return None


def find_label_rect(text: str, *names: str, exact: bool = True) -> tuple[int, int, int, int, str] | None:
    lbls = parse_labels(text)
    for name in names:
        for x1, y1, x2, y2, t in lbls:
            if (t == name) if exact else (name in t):
                return x1, y1, x2, y2, t
    return None


def find_font_row(text: str, target_name: str, skip_delete_subtitle: bool = False) -> tuple[int, int, str] | None:
    """Locate a reading font button/row without hitting the title bar or a '删除字体' subtitle."""
    lbls = parse_labels(text)
    delete_ys = [
        (y1 + y2) // 2 for _, y1, _, y2, t in lbls
        if t in ("删除字体", "Delete font")
    ] if skip_delete_subtitle else []
    prefix = target_name[:min(8, len(target_name))]
    ordered = sorted(lbls, key=lambda r: (r[1] + r[3]) // 2)
    for exact in (True, False):
        for x1, y1, x2, y2, t in ordered:
            cy = (y1 + y2) // 2
            if cy < 160:
                continue
            if any(20 <= (cy - dy) <= 80 for dy in delete_ys):
                continue
            if exact:
                if t == target_name:
                    return (x1 + x2) // 2, cy, t
            else:
                stripped = t.rstrip(".…")
                if prefix and len(stripped) >= 4 and (t.startswith(prefix) or target_name.startswith(stripped)):
                    return (x1 + x2) // 2, cy, t
    return None


def parse_mem_state(text: str) -> dict:
    out: dict = {"heaps": {}, "owners": [], "backgrounds": {}, "resources": {}}
    m = MEM_STATE_RE.search(text)
    if m:
        out["meta"] = {
            "initialized": int(m.group(1)),
            "metadata": int(m.group(2)),
            "sram": int(m.group(3)),
            "psram": int(m.group(4)),
            "owners_used": int(m.group(5)),
            "owners_cap": int(m.group(6)),
            "retired": int(m.group(7)),
            "errors": int(m.group(8)),
            "tx_used": int(m.group(9)),
            "tx_cap": int(m.group(10)),
        }
    for mh in MEM_HEAP_RE.finditer(text):
        out["heaps"][mh.group(2)] = {
            "id": int(mh.group(1)),
            "capacity": int(mh.group(5)),
            "unavailable": int(mh.group(6)),
            "free": int(mh.group(7)),
            "reclaim": int(mh.group(9)),
            "active": int(mh.group(10)),
            "inflight": int(mh.group(11)),
            "pending_free": int(mh.group(12)),
            "unused": int(mh.group(13)),
            "allocating": int(mh.group(14)),
            "blocks": int(mh.group(15)),
        }
    for mo in MEM_OWNER_RE.finditer(text):
        out["owners"].append({
            "id": int(mo.group(1)),
            "account": int(mo.group(2)),
            "app": mo.group(5),
            "closed": int(mo.group(6)),
            "refs": int(mo.group(7)),
            "blocks": int(mo.group(8)),
            "allocating": int(mo.group(9)),
        })
    for mb in MEM_BG_RE.finditer(text):
        out["backgrounds"][int(mb.group(1))] = {
            "requested": int(mb.group(2)),
            "effective": int(mb.group(3)),
            "actual": int(mb.group(4)),
            "foreground": int(mb.group(5)),
            "tasks": int(mb.group(6)),
            "revision": int(mb.group(7)),
            "applied": int(mb.group(8)),
            "dirty": int(mb.group(9)),
            "saved": int(mb.group(10)),
            "result": int(mb.group(11)),
        }
    mr = MEM_RES_RE.search(text)
    if mr:
        out["resources"] = {
            "activities": int(mr.group(1)),
            "providers": int(mr.group(2)),
            "resources": int(mr.group(3)),
            "refs": int(mr.group(4)),
            "physical": int(mr.group(5)),
            "reclaimed": int(mr.group(6)),
            "loads": int(mr.group(7)),
            "failed": int(mr.group(8)),
        }
    return out


def parse_audio_stats(text: str) -> dict | None:
    m = AUDIO_STATS_RE.search(text)
    if not m:
        return None
    return {
        "active": int(m.group(1)),
        "opens": int(m.group(2)),
        "closes": int(m.group(3)),
        "writes": int(m.group(4)),
        "bytes": int(m.group(5)),
        "errs": int(m.group(6)),
        "underrun": int(m.group(7)),
        "underrun_raw": int(m.group(8)),
        "half": int(m.group(9)),
        "susp": int(m.group(10)),
        "res": int(m.group(11)),
        "closed": int(m.group(12)),
        "max_gap_ms": int(m.group(13)),
        "gap50": int(m.group(14)),
        "gap100": int(m.group(15)),
        "rate": int(m.group(16)),
        "ch": int(m.group(17)),
        "a2dp": int(m.group(18)),
        "spk_ur": int(m.group(19)) if m.group(19) is not None else 0,
    }


def parse_music_status(text: str) -> dict | None:
    m = MUSIC_STATUS_RE.search(text)
    if not m:
        return None
    return {
        "state": m.group(1),
        "playing": int(m.group(2)),
        "ready": int(m.group(3)),
        "seek": int(m.group(4)),
        "fmt": m.group(5),
        "rate": int(m.group(6)),
        "ch": int(m.group(7)),
        "pos": int(m.group(8)),
        "dur": int(m.group(9)),
        "err": int(m.group(10)),
        "detail": int(m.group(11)),
        "vol": int(m.group(12)),
        "mode": int(m.group(13)),
        "path": m.group(14).strip(),
    }


class WholeDeviceSoak:
    def __init__(self, args: argparse.Namespace):
        self.args = args
        self.port = args.port
        self.profile = args.profile
        self.rng = random.Random(args.seed)
        self.out_dir = Path(args.output)
        self.shot_dir = self.out_dir / "screenshots"
        self.out_dir.mkdir(parents=True, exist_ok=True)
        self.shot_dir.mkdir(parents=True, exist_ok=True)

        self.events_fp = (self.out_dir / "events.jsonl").open("a", encoding="utf-8")
        self.anomalies_fp = (self.out_dir / "anomalies.jsonl").open("a", encoding="utf-8")
        self._anomaly_lock = threading.Lock()
        self.anomalies: list[dict] = []
        self.anomaly_counts: dict[str, int] = {}
        self.last_alert_ts: dict[str, float] = {}
        self.pending_uart_alerts: deque[dict] = deque(maxlen=200)

        self.console = LiveConsole(self.port, args.baud, self.out_dir / "uart.log", self._on_uart_alert)
        self.start_wall = datetime.now()
        self.start_mono = monotonic()
        self.deadline = self.start_mono + args.hours * 3600.0

        # Metrics & baselines
        self.cycle = 0
        self.scenario_counts: dict[str, int] = {}
        self.app_switch_ms: dict[str, list[int]] = {a: [] for a in (*ALL_APPS, "settings", "Main")}
        self.mem_baseline: dict | None = None
        self.mem_series: list[dict] = []
        self.epd_err_baseline = 0
        self.epd_frames_total = 0
        self.audio_sessions_started = 0
        self.audio_underrun_total = 0
        self.audio_spk_ur_total = 0
        self.audio_max_gap_ms = 0
        self.audio_gap100_total = 0
        self.audio_bg_checks = 0
        self.audio_bg_drops = 0
        self.audio_bg_stalls = 0
        self.font_switches = 0
        self.reading_font_switches_ui_quick = 0
        self.reading_font_switches_ui_manage = 0
        self.reading_font_switches_svc = 0
        self.reading_font_to_remote = 0
        self.reading_font_to_builtin = 0
        self.reading_font_install_browses = 0
        self.reading_font_global_isolation_checks = 0
        self.reading_font_global_isolation_violations = 0
        self.reading_font_io_calls = 0
        self.reading_font_io_errors = 0
        self.books_turns = 0
        self.gallery_views = 0
        self.gallery_rotations = 0
        self.ai_messages_sent = 0
        self.ai_replies_ok = 0
        self.ai_web_search_sent = 0
        self.ai_errors = 0
        self.weather_city_switches = 0
        self.weather_ui_city_switches = 0
        self.weather_fetches_ok = 0
        self.weather_fetches_failed = 0
        self.notes_created = 0
        self.notes_deleted = 0
        self.notes_searches = 0
        self.calendar_events_created = 0
        self.calendar_events_deleted = 0
        self.wifi_reconnects = 0
        self.chaos_interrupts = 0
        self.lock_wake_cycles = 0
        self.pressure_reclaims = 0
        self.screenshots_taken = 0
        self.last_checkpoint_shot = 0.0
        self.last_music_active = False
        self.last_music_track = ""
        self.last_music_pos = -1
        self.last_music_pos_ts = 0.0
        self.music_track_cursor = 0
        self.weather_city_cursor = 0
        self.ai_prompt_cursor = 0
        self.note_prompt_cursor = 0
        self.cal_title_cursor = 0
        self.gallery_tile_cursor = 0
        self.font_ids: list[int] = [0]
        self.fonts_by_id: dict[int, dict] = {
            0: {"id": 0, "name": "MiSans", "volume": "builtin", "size": 0}
        }
        self.current_font_id: int = 0
        self.font_switch_cursor: int = 0
        self.global_font_active_baseline: int = 0
        self.book_count = 0
        self.closed_owner_strikes: dict[int, int] = {}
        self.stop_reason = "running"

    def ensure_muted(self):
        """Enforce full silence (master/media/notification/touch = 0) across all tests."""
        if not self.args.unmuted:
            self.console.cmd("svc sound mute on", timeout=3.0, settle=0.05, require_match=False)

    def ensure_wifi(self, sync_ntp: bool = False) -> bool:
        """Verify STA IP connectivity; if configured and disconnected, rejoin silently."""
        ssid = (self.args.wifi_ssid or "").strip()
        pwd = self.args.wifi_pass or ""
        try:
            ifc = self.console.cmd("ifconfig", expected=r"ip address:", timeout=4.0, settle=0.05, require_match=False)
            m_ip = re.search(r"ip address:\s*(\d+\.\d+\.\d+\.\d+)", ifc)
            if m_ip and m_ip.group(1) != "0.0.0.0":
                return True
        except Exception:
            pass
        if not ssid:
            return False
        for attempt in range(3):
            self.console.cmd(
                f"wifi join {ssid} {pwd}",
                expected=r"wifi connect success|not find ap|msh [^\r\n>]*>",
                timeout=10.0,
                settle=0.3,
                require_match=False,
                log_command=f"wifi join {ssid} ***",
            )
            sleep(2.5)
            ifc = self.console.cmd("ifconfig", expected=r"ip address:", timeout=4.0, settle=0.05, require_match=False)
            m_ip = re.search(r"ip address:\s*(\d+\.\d+\.\d+\.\d+)", ifc)
            if m_ip and m_ip.group(1) != "0.0.0.0":
                self.wifi_reconnects += 1
                self.log_event("wifi_connected", ssid=ssid, ip=m_ip.group(1), attempt=attempt + 1)
                if sync_ntp:
                    self.console.cmd("ntp_sync", timeout=5.0, settle=0.2, require_match=False)
                    sleep(0.5)
                return True
            sleep(1.5)
        self.record_anomaly("warning", "wifi_connect_failed", f"failed to join Wi-Fi SSID={ssid}", capture_shot=False)
        return False

    def elapsed_s(self) -> float:
        return round(monotonic() - self.start_mono, 1)

    def log_event(self, kind: str, **data):
        rec = {"ts": datetime.now().isoformat(timespec="seconds"), "elapsed_s": self.elapsed_s(), "cycle": self.cycle, "kind": kind, **data}
        self.events_fp.write(json.dumps(rec, ensure_ascii=False) + "\n")
        self.events_fp.flush()

    def _on_uart_alert(self, severity: str, category: str, line: str):
        now = monotonic()
        key = f"{severity}:{category}"
        with self._anomaly_lock:
            # Rate-limit identical UART alerts to avoid log flood, while still counting all
            self.anomaly_counts[key] = self.anomaly_counts.get(key, 0) + 1
            if now - self.last_alert_ts.get(key, 0.0) < 5.0:
                return
            self.last_alert_ts[key] = now
            self.pending_uart_alerts.append({
                "ts": datetime.now().isoformat(timespec="seconds"),
                "elapsed_s": self.elapsed_s(),
                "severity": severity,
                "category": category,
                "detail": line,
            })

    def record_anomaly(self, severity: str, category: str, detail: str, capture_shot: bool = True, extra: dict | None = None):
        shot_path = None
        if capture_shot and self.screenshots_taken < 160:
            shot_path = self.take_screenshot(f"anom_{category}")
        rec = {
            "ts": datetime.now().isoformat(timespec="seconds"),
            "elapsed_s": self.elapsed_s(),
            "cycle": self.cycle,
            "severity": severity,
            "category": category,
            "detail": detail,
            "screenshot": shot_path,
            "uart_tail": self.console.recent_tail(35),
        }
        if extra:
            rec["extra"] = extra
        with self._anomaly_lock:
            self.anomalies.append(rec)
            key = f"{severity}:{category}"
            self.anomaly_counts[key] = self.anomaly_counts.get(key, 0) + 1
            self.anomalies_fp.write(json.dumps(rec, ensure_ascii=False) + "\n")
            self.anomalies_fp.flush()
        print(f"[{self.port} t={self.elapsed_s():7.1f}s cyc={self.cycle}] [{severity.upper()}] {category}: {detail}" + (f" (shot={shot_path})" if shot_path else ""), flush=True)

    def drain_uart_alerts(self):
        while True:
            with self._anomaly_lock:
                if not self.pending_uart_alerts:
                    return
                item = self.pending_uart_alerts.popleft()
            self.record_anomaly(
                item["severity"],
                item["category"],
                item["detail"],
                capture_shot=(item["severity"] == "critical"),
            )

    def take_screenshot(self, tag: str, wait_idle: bool = False) -> str | None:
        safe = re.sub(r"[^a-zA-Z0-9_-]+", "_", tag)[:48]
        fname = f"{self.screenshots_taken:04d}_{int(self.elapsed_s()):05d}s_{safe}.png"
        out_path = self.shot_dir / fname
        try:
            class _DumpWrap:
                def __init__(self, c: LiveConsole):
                    self.c = c
                def cmd(self, cmd_str: str, timeout: float = 18.0) -> str:
                    return self.c.cmd(cmd_str, expected=r"EPD_DUMP_END [^\r\n]+[\r\n]", timeout=timeout, settle=0.05)

            meta = epd_dumper.dump_epd_from_console(_DumpWrap(self.console), out_path, wait_idle=wait_idle, timeout=18.0)
            self.screenshots_taken += 1
            self.log_event("screenshot", tag=tag, file=fname, elapsed_ms=meta["elapsed_ms"], crc=meta["crc32"], enc_bytes=meta["enc_bytes"], busy=meta["busy"])
            return fname
        except Exception as exc:
            self.log_event("screenshot_error", tag=tag, error=str(exc))
            return None

    # ---- Low-level device actions ----

    def ui_tree(self, timeout: float = 9.0) -> str:
        return self.console.cmd("ui_state tree", expected=r"ui_state locked=\d+[^\r\n]*", timeout=timeout, settle=0.18)

    def tap(self, x: int, y: int, wait: float = 0.55):
        self.console.cmd(f"tp_ctrl click {int(x)} {int(y)}", timeout=3.0, settle=0.04, require_match=False)
        if wait > 0:
            sleep(wait)

    def swipe(self, x1: int, y1: int, x2: int, y2: int, ms: int = 160, wait: float = 0.65):
        ms = max(45, int(ms))
        self.console.cmd(f"ui_pointer swipe {int(x1)} {int(y1)} {int(x2)} {int(y2)} {ms}", timeout=3.0, settle=0.04, require_match=False)
        if wait > 0:
            sleep(wait)

    def tap_label(self, tree: str, *names: str, exact: bool = True, wait: float = 0.7) -> bool:
        hit = find_label(tree, *names, exact=exact)
        if not hit:
            return False
        self.tap(hit[0], hit[1], wait=wait)
        return True

    def tap_label_last(self, tree: str, *names: str, exact: bool = True, wait: float = 0.7) -> bool:
        hit = find_label_last(tree, *names, exact=exact)
        if not hit:
            return False
        self.tap(hit[0], hit[1], wait=wait)
        return True

    # ---- Real on-screen touch keyboard (epd_keyboard + Pinyin IME) ----

    def kb_geom(self, tree: str) -> dict | None:
        hit = find_label(tree, "中文拼音", "中文", "English", "数字", "CAPS", "ABC", exact=False)
        if not hit:
            return None
        _, cy, txt = hit
        bar = 68
        is_num = ("数字" in txt)
        keys_y1 = cy + bar // 2
        keys_h = (324 if is_num else 420) - bar - 8
        return {
            "x1": 8,
            "w": 668,
            "y1": keys_y1,
            "h": keys_h,
            "bar_y": cy,
            "cn": ("中文" in txt),
            "num": is_num,
        }

    def kb_tap_key(self, g: dict, key: str, wait: float = 0.16):
        c = key.lower()
        rh = g["h"] / 4.0
        if g["num"]:
            grid = {
                "1": (0, 0), "2": (0, 1), "3": (0, 2), "bs": (0, 3),
                "4": (1, 0), "5": (1, 1), "6": (1, 2), "left": (1, 3),
                "7": (2, 0), "8": (2, 1), "9": (2, 2), "right": (2, 3),
                "sym": (3, 0), "0": (3, 1), ".": (3, 2), "enter": (3, 3),
            }
            if c not in grid:
                return
            r, col = grid[c]
            self.tap(int(g["x1"] + g["w"] * (col + 0.5) / 4.0), int(g["y1"] + rh * (r + 0.5)), wait=wait)
            return
        r0, r1, r2 = "qwertyuiop", "asdfghjkl", "zxcvbnm"
        if c in r0:
            row, us, uw, tot = 0, r0.index(c) * 4, 4, 40
        elif c in r1:
            row, us, uw, tot = 1, 2 + r1.index(c) * 4, 4, 40
        elif c in r2:
            row, us, uw, tot = 2, 5 + r2.index(c) * 4, 4, 38
        elif c == " ":
            row, us, uw, tot = 3, 14, 11, 40
        elif c == "enter":
            row, us, uw, tot = 3, 34, 6, 40
        elif c == "lang":
            row, us, uw, tot = 3, 29, 5, 40
        elif c == "bs":
            row, us, uw, tot = 2, 33, 5, 38
        else:
            return
        self.tap(int(g["x1"] + g["w"] * (us + uw / 2.0) / tot), int(g["y1"] + rh * (row + 0.5)), wait=wait)

    def kb_type_pinyin(self, g: dict, words: list[str]):
        """Type real Chinese words through epd_keyboard Pinyin IME, draining any residual preedit."""
        if not g["cn"]:
            self.kb_tap_key(g, "lang", wait=0.3)
        for word in words:
            for ch in word:
                self.kb_tap_key(g, ch, wait=0.14)
            sleep(0.22)
            # Commit candidate[0]; if multi-syllable word split into 2 candidates, commit remainder too
            self.tap(65, g["bar_y"], wait=0.28)
            t_check = self.ui_tree()
            if "中文拼音" not in t_check:
                # Candidate bar still showing leftover syllable -> commit once more
                self.tap(65, g["bar_y"], wait=0.25)

    def kb_type_digits(self, g: dict, digits: str, clear_first: int = 10):
        for _ in range(clear_first):
            self.kb_tap_key(g, "bs", wait=0.10)
        for d in digits:
            self.kb_tap_key(g, d, wait=0.14)

    def ensure_unlocked(self):
        st = self.console.cmd("ui_state", expected=r"ui_state locked=\d+", timeout=4.0, settle=0.05)
        m = UI_STATE_RE.search(st)
        if not m:
            return
        locked, modal, center, nav = map(int, m.groups())
        if locked:
            self.console.cmd("sys_wake", timeout=3.0, settle=0.1, require_match=False)
            sleep(0.5)
            # Horizontal slide-to-unlock bar at bottom of lock screen:
            # tp_ctrl slide goes through real touch HAL and reliably unlocks even when ui_pointer is busy.
            self.console.cmd("tp_ctrl slide 140 1122 570 1122", timeout=3.0, settle=0.15, require_match=False)
            sleep(1.0)
            st2 = self.console.cmd("ui_state", expected=r"ui_state locked=\d+", timeout=4.0, settle=0.05)
            if "locked=1" in st2:
                self.console.cmd("tp_ctrl slide 110 1122 600 1122", timeout=3.0, settle=0.15, require_match=False)
                sleep(1.0)
                st2 = self.console.cmd("ui_state", expected=r"ui_state locked=\d+", timeout=4.0, settle=0.05)
            if "locked=1" in st2:
                self.swipe(120, 1122, 590, 1122, ms=380, wait=1.0)
                st2 = self.console.cmd("ui_state", expected=r"ui_state locked=\d+", timeout=4.0, settle=0.05)
            if "locked=1" in st2:
                self.swipe(340, 1050, 340, 220, ms=200, wait=0.9)
        if center:
            self.swipe(340, 950, 340, 180, ms=160, wait=0.6)

    def check_ui_popups(self, tree: str, context: str):
        lbls = [t for *_, t in parse_labels(tree)]
        joined = " | ".join(lbls)
        if any(k in joined for k in TF_PROMPT_KEYWORDS):
            self.tap_label(tree, "取消", "Cancel", wait=0.6)
            return
        for kw in UNEXPECTED_UI_ERROR_KEYWORDS:
            if kw in joined:
                # Ignore offline network messages
                if any(b in joined for b in BENIGN_UI_TEXT) and kw in ("加载失败", "读取失败"):
                    continue
                self.record_anomaly("error", "ui_error_popup", f"{context}: matched {kw!r} in labels={lbls[:14]}")
                self.tap_label(tree, "确定", "关闭", "好的", "取消", wait=0.6)
                break

    def nav_app(self, app: str, timeout: float = 18.0, check_slow_ms: int = 3500) -> int:
        sw_before = len(self.console.switch_events)
        t0 = monotonic()
        # Note: nav_app to the already-active app may not emit `switch app=... complete`
        out = self.console.cmd(f"nav_app {app}", expected=rf"switch app={app} complete ms=(\d+)|msh [^\r\n>]*>", timeout=timeout, settle=0.25)
        m = re.search(rf"switch app={app} complete ms=(\d+)", out)
        if not m:
            # Wait briefly to see if switch finishes asynchronously right after prompt
            deadline = monotonic() + min(6.0, timeout)
            while monotonic() < deadline:
                sleep(0.15)
                if len(self.console.switch_events) > sw_before:
                    ev = self.console.switch_events[-1]
                    if ev["app"] == app:
                        ms = ev["ms"]
                        self._record_switch(app, ms, check_slow_ms)
                        return ms
            return -1
        ms = int(m.group(1))
        self._record_switch(app, ms, check_slow_ms)
        return ms

    def _record_switch(self, app: str, ms: int, slow_threshold: int):
        self.app_switch_ms.setdefault(app, []).append(ms)
        self.log_event("app_switch", app=app, ms=ms)
        if ms > slow_threshold:
            self.record_anomaly("warning", "slow_app_switch", f"nav_app {app} took {ms} ms (threshold {slow_threshold} ms)")

    def poll_health(self, context: str, expect_music: bool | None = None):
        self.drain_uart_alerts()
        # 1. EPD stats
        try:
            epd_raw = self.console.cmd("epd_stats", expected=r"epd_stats completed=\d+", timeout=4.0, settle=0.06)
            m = EPD_STATS_RE.search(epd_raw)
            if m:
                completed, errs = int(m.group(2)), int(m.group(3))
                self.epd_frames_total = completed
                if errs > self.epd_err_baseline:
                    self.record_anomaly("error", "epd_refresh_error", f"{context}: epd_stats errors jumped {self.epd_err_baseline} -> {errs}")
                    self.epd_err_baseline = errs
        except TimeoutError as exc:
            self.record_anomaly("error", "epd_stats_timeout", f"{context}: {exc}")

        # 2. Memory state invariants
        try:
            mem_raw = self.console.cmd("mem_state", expected=r"mem_resources [^\r\n]+", timeout=5.0, settle=0.08)
            ms = parse_mem_state(mem_raw)
            meta = ms.get("meta", {})
            heaps = ms.get("heaps", {})
            res = ms.get("resources", {})
            if meta:
                if self.mem_baseline is None:
                    self.mem_baseline = ms
                snap = {
                    "elapsed_s": self.elapsed_s(),
                    "cycle": self.cycle,
                    "owners": meta["owners_used"],
                    "retired": meta["retired"],
                    "errors": meta["errors"],
                    "sram_free": heaps.get("heap", {}).get("free", -1),
                    "lv_free": heaps.get("lv_psram", {}).get("free", -1),
                    "app_free": heaps.get("app_imag", {}).get("free", -1),
                    "res_phys": res.get("physical", 0),
                    "res_refs": res.get("refs", 0),
                    "res_failed": res.get("failed", 0),
                }
                self.mem_series.append(snap)
                if len(self.mem_series) > 600:
                    self.mem_series = self.mem_series[-600:]
                self.log_event("mem_state", context=context, **snap)

                if meta["errors"] != 0:
                    self.record_anomaly("critical", "mem_protocol_errors", f"{context}: mem_state errors={meta['errors']}")
                if meta["owners_used"] >= int(meta["owners_cap"] * 0.85):
                    self.record_anomaly("error", "mem_owner_exhaustion", f"{context}: owners={meta['owners_used']}/{meta['owners_cap']}")
                if meta["retired"] >= 8:
                    self.record_anomaly("warning", "mem_retired_backlog", f"{context}: retired={meta['retired']}")

                # Zombie closed owners check (must not linger across 3+ consecutive health polls)
                live_closed_ids = set()
                for ow in ms["owners"]:
                    if ow["closed"] == 1 and (ow["refs"] > 0 or ow["blocks"] > 0):
                        oid = ow["id"]
                        live_closed_ids.add(oid)
                        self.closed_owner_strikes[oid] = self.closed_owner_strikes.get(oid, 0) + 1
                        if self.closed_owner_strikes[oid] == 3:
                            self.record_anomaly(
                                "error",
                                "zombie_closed_owner",
                                f"{context}: closed owner id={oid} app={ow['app']} lingering with refs={ow['refs']} blocks={ow['blocks']}",
                            )
                for oid in list(self.closed_owner_strikes):
                    if oid not in live_closed_ids:
                        del self.closed_owner_strikes[oid]

                # Heap critical low-water alert
                if 0 <= snap["sram_free"] < 16384:
                    self.record_anomaly("warning", "low_sram_free", f"{context}: heap free={snap['sram_free']}B")
                if 0 <= snap["lv_free"] < 65536:
                    self.record_anomaly("warning", "low_lv_psram_free", f"{context}: lv_psram free={snap['lv_free']}B")
                if 0 <= snap["app_free"] < 524288:
                    self.record_anomaly("warning", "low_app_imag_free", f"{context}: app_imag free={snap['app_free']}B")

                # Check background dirty/saved consistency or error result
                for oid, bg in ms["backgrounds"].items():
                    if bg["result"] != 0:
                        self.record_anomaly("warning", "bg_error_result", f"{context}: owner={oid} bg_result={bg['result']}")
        except TimeoutError as exc:
            self.record_anomaly("error", "mem_state_timeout", f"{context}: {exc}")

        # 3. Audio underrun / background playback liveness check
        self.poll_audio(context, expect_playing=expect_music)

        # 4. Periodic 20-minute visual checkpoint screenshot
        if monotonic() - self.last_checkpoint_shot >= 1200.0:
            self.last_checkpoint_shot = monotonic()
            self.take_screenshot(f"checkpoint_cyc{self.cycle}")

    def poll_audio(self, context: str, expect_playing: bool | None = None):
        if expect_playing is None:
            expect_playing = self.last_music_active
        try:
            ast_raw = self.console.cmd("epd_audio_stats", expected=r"epd_audio_stats ", timeout=4.0, settle=0.05)
            ast = parse_audio_stats(ast_raw)
            if ast:
                if ast["max_gap_ms"] > self.audio_max_gap_ms:
                    self.audio_max_gap_ms = ast["max_gap_ms"]
                need_reset = False
                if ast["underrun"] > 0 or ast["spk_ur"] > 0:
                    self.audio_underrun_total += ast["underrun"]
                    self.audio_spk_ur_total += ast["spk_ur"]
                    self.record_anomaly(
                        "error",
                        "audio_underrun_stutter",
                        f"{context}: PCM underrun={ast['underrun']} raw={ast['underrun_raw']} "
                        f"spk_ur={ast['spk_ur']} max_gap_ms={ast['max_gap_ms']} "
                        f"gap50={ast['gap50']} gap100={ast['gap100']} "
                        f"track={self.last_music_track}",
                        capture_shot=False,
                        extra=ast,
                    )
                    need_reset = True
                elif ast["gap100"] > 0:
                    self.audio_gap100_total += ast["gap100"]
                    self.record_anomaly(
                        "warning",
                        "audio_write_gap_gt100ms",
                        f"{context}: PCM max_gap_ms={ast['max_gap_ms']} gap100={ast['gap100']} gap50={ast['gap50']} spk_ur={ast['spk_ur']} track={self.last_music_track}",
                        capture_shot=False,
                        extra=ast,
                    )
                    need_reset = True
                if ast["errs"] > 0:
                    self.record_anomaly("error", "audio_write_error", f"{context}: epd_audio_stats errs={ast['errs']}", capture_shot=False, extra=ast)
                    need_reset = True
                if need_reset:
                    self.console.cmd("epd_audio_stats reset", timeout=3.0, settle=0.04, require_match=False)
        except TimeoutError:
            pass

        if not expect_playing:
            return
        self.audio_bg_checks += 1
        try:
            mst_raw = self.console.cmd("svc music status", expected=r"music state=|unknown service", timeout=4.0, settle=0.05)
            if "unknown service" in mst_raw:
                self.audio_bg_drops += 1
                self.record_anomaly(
                    "error",
                    "bg_music_evicted",
                    f"{context}: music service unexpectedly terminated/unloaded while playing {self.last_music_track}!",
                )
                self.last_music_active = False
                return
            mst = parse_music_status(mst_raw)
            if not mst:
                return
            self.log_event("music_bg_poll", context=context, **{k: mst[k] for k in ("state", "playing", "fmt", "pos", "dur", "err", "detail")})
            if mst["err"] != 0:
                self.record_anomaly("error", "bg_music_error", f"{context}: music err={mst['err']} detail={mst['detail']} state={mst['state']} path={mst['path']}")
                self.last_music_active = False
                return
            if mst["state"] in ("idle", "error") or not mst["playing"]:
                # Allow natural end of short tracks (e.g., WAV 000-memory-regression is ~15s)
                if mst["dur"] > 0 and self.last_music_pos >= max(0, mst["dur"] - 4):
                    self.last_music_active = False
                else:
                    self.audio_bg_drops += 1
                    self.record_anomaly(
                        "error",
                        "bg_music_stopped",
                        f"{context}: music stopped unexpectedly state={mst['state']} pos={mst['pos']}/{mst['dur']} track={self.last_music_track}",
                    )
                    self.last_music_active = False
                return
            # Check position progress (detect silent decoder hang!)
            now = monotonic()
            if mst["pos"] != self.last_music_pos:
                self.last_music_pos = mst["pos"]
                self.last_music_pos_ts = now
            elif self.last_music_pos_ts > 0 and (now - self.last_music_pos_ts) > 8.0:
                self.audio_bg_stalls += 1
                self.record_anomaly(
                    "error",
                    "bg_music_position_stalled",
                    f"{context}: music playing=1 but pos frozen at {mst['pos']}s for {now - self.last_music_pos_ts:.1f}s ({mst['fmt']} {self.last_music_track})",
                )
                self.last_music_pos_ts = now
        except TimeoutError:
            pass

    # ---- Music playback controller ----

    def _music_tap_page_arrow(self, tree: str, direction: str) -> bool:
        """Tap Music's vector `<` or `>` pagination icon flanking the `1 / 2` label."""
        rect = find_label_rect(tree, " / ", exact=False)
        if not rect:
            return False
        x1, y1, x2, y2, _ = rect
        touch = max(48, (x2 - x1) // 2)
        cy = (y1 + y2) // 2
        tx = (x1 - touch // 2) if direction == "prev" else (x2 + touch // 2)
        self.tap(tx, cy, wait=0.9)
        return True

    def start_music_track(self, target_idx: int | None = None) -> bool:
        self.ensure_muted()
        if target_idx is None:
            target_idx = self.music_track_cursor % len(MUSIC_TRACK_TARGETS)
            self.music_track_cursor += 1
        page_num, substr, tag = MUSIC_TRACK_TARGETS[target_idx]
        self.nav_app("music")
        sleep(0.6)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "music_open")
        if "文件夹" not in tree:
            # Possibly inside Now Playing view -> go back to library list
            self.tap(48, 104, wait=0.8)
            tree = self.ui_tree()
        if "文件夹" in tree:
            if page_num == 2 and "1 / 2" in tree:
                self._music_tap_page_arrow(tree, "next")
                tree = self.ui_tree()
            elif page_num == 1 and "2 / 2" in tree:
                self._music_tap_page_arrow(tree, "prev")
                tree = self.ui_tree()

        self.console.cmd("epd_audio_stats reset", timeout=3.0, settle=0.04, require_match=False)
        if not self.tap_label(tree, substr, exact=False, wait=2.2):
            # Fallback: try any visible audio item on current page
            for _, fallback_sub, fallback_tag in MUSIC_TRACK_TARGETS:
                if self.tap_label(tree, fallback_sub, exact=False, wait=2.2):
                    substr, tag = fallback_sub, fallback_tag
                    break
        mst_raw = self.console.cmd("svc music status", expected=r"music state=|unknown service", timeout=4.0, settle=0.05)
        mst = parse_music_status(mst_raw)
        if mst and mst["playing"]:
            self.audio_sessions_started += 1
            self.last_music_active = True
            self.last_music_track = f"{tag}:{substr}"
            self.last_music_pos = mst["pos"]
            self.last_music_pos_ts = monotonic()
            self.log_event("music_started", track=self.last_music_track, fmt=mst["fmt"], rate=mst["rate"], ch=mst["ch"], dur=mst["dur"])
            # Briefly open Now Playing view (renders album cover & .lrc lyrics if present)
            if self.audio_sessions_started % 2 == 1:
                self.tap(240, 1135, wait=1.0)
                self.tap(48, 104, wait=0.6)
            return True
        self.record_anomaly("warning", "music_start_failed", f"failed to start {tag}:{substr}; status={mst_raw.strip()[:180]}")
        self.last_music_active = False
        return False

    def stop_music_clean(self):
        out = self.console.cmd("svc music stop", timeout=4.0, settle=0.08, require_match=False)
        self.last_music_active = False
        self.last_music_track = ""
        sleep(0.8)
        self.log_event("music_stopped", reply=out.strip()[:120])

    # ---- Scenario 1: Background Music + Heavy Foreground Torture ----

    def scenario_bg_music_torture(self):
        self.scenario_counts["bg_music_torture"] = self.scenario_counts.get("bg_music_torture", 0) + 1
        # Systematically rotate across all 7 tracks (FLAC 19/23/98/144MB, MP3 9/18MB, WAV 3MB)
        idx = self.music_track_cursor % len(MUSIC_TRACK_TARGETS)
        self.music_track_cursor += 1
        if not self.start_music_track(idx):
            return

        # 1. Heavy foreground Books rapid 500ms page turns while music decodes in background!
        self.nav_app("books")
        sleep(0.4)
        self.poll_audio("bg_music+books_enter", expect_playing=True)
        book_idx = self.rng.randrange(max(1, min(self.book_count or 10, 24)))
        self.console.cmd(f"svc books bookshelf open {book_idx}", timeout=4.0, settle=0.1, require_match=False)
        sleep(1.8)
        for turn in range(12):
            if monotonic() >= self.deadline:
                break
            self.tap(580, 620, wait=0.45)  # Harsh 450-500ms rapid page turns
            self.books_turns += 1
            if turn in (5, 11):
                self.poll_audio(f"bg_music+books_turn{turn}", expect_playing=True)
        # Return to bookshelf
        self.console.cmd("svc books reader back", timeout=4.0, settle=0.1, require_match=False)
        sleep(0.7)

        # 2. Heavy foreground Gallery (real full-res 2-6MB PNG/JPG decode) while music still plays!
        self.nav_app("gallery")
        tree = self._wait_gallery_ready()
        self.check_ui_popups(tree, "bg_music+gallery")
        if self.tap_label(tree, "pic", exact=True, wait=1.8):
            # Open real full-res photo in 3x3 grid (row 0 col 0 -> 132, 350) & swipe 5 full-res photos!
            self.tap(132, 350, wait=2.2)
            self.gallery_views += 1
            self.poll_audio("bg_music+gallery_photo0", expect_playing=True)
            for _ in range(5):
                self.swipe(580, 600, 100, 600, ms=140, wait=1.4)
                self.gallery_views += 1
            self.poll_audio("bg_music+gallery_photos_done", expect_playing=True)
            # Open viewer bar -> tap back -> back to gallery root
            self.tap(342, 608, wait=0.6)
            self.tap(55, 100, wait=0.8)
            self.tap(48, 104, wait=0.7)

        # 3. Quick hop through Notes -> AI Demo -> Weather -> Calendar -> Store -> Home while music plays!
        for app in ("notes", "ai_demo", "weather", "calendr", "store", "Main"):
            self.nav_app(app)
            sleep(0.5)
            self.poll_audio(f"bg_music+{app}", expect_playing=True)

        # Mid-flight seek test while in background (clamped to track duration)
        if self.last_music_active:
            seek_sec = 5 if "WAV" in self.last_music_track else 35
            self.console.cmd(f"svc music seek {seek_sec}", timeout=3.0, settle=0.05, require_match=False)
            sleep(1.2)
            self.poll_audio("bg_music_after_seek", expect_playing=True)

        # Every 2nd music cycle, test pause->2s idle->resume in background (verifies Fix #3 retention!)
        if self.last_music_active and (self.scenario_counts["bg_music_torture"] % 2 == 0):
            self.console.cmd("svc music pause", timeout=3.0, settle=0.05, require_match=False)
            sleep(2.0)
            paused_st = self.console.cmd("svc music status", expected=r"music state=|unknown service", timeout=4.0, settle=0.05)
            if "unknown service" in paused_st:
                self.audio_bg_drops += 1
                self.record_anomaly(
                    "error",
                    "bg_music_pause_evicted",
                    f"music unloaded <2.0s after pause in background: track={self.last_music_track}",
                    capture_shot=(self.audio_bg_drops <= 3),
                )
                self.last_music_active = False
            else:
                res = self.console.cmd("svc music play", timeout=3.0, settle=0.05, require_match=False)
                sleep(1.5)
                if "unknown service" in res:
                    self.audio_bg_drops += 1
                    self.record_anomaly(
                        "error",
                        "bg_music_resume_failed",
                        f"music rejected resume after pause in background: track={self.last_music_track}",
                        capture_shot=(self.audio_bg_drops <= 3),
                    )
                    self.last_music_active = False
                else:
                    self.poll_audio("bg_music_after_resume", expect_playing=True)

        # Keep music running into next scenario 50% of the time (when still playing), or stop cleanly 50%
        if self.last_music_active and self.rng.random() < 0.5:
            self.stop_music_clean()
            self.nav_app("Main")
            sleep(0.8)
            self.poll_health("bg_music_after_stop", expect_music=False)
        else:
            self.poll_health("bg_music_retained_end", expect_music=self.last_music_active)

    # ---- Scenario 2: Rapid 8-App Switch + Background Close + Memory Pressure Storm ----

    def scenario_app_switch_and_reclaim(self):
        self.scenario_counts["app_switch_reclaim"] = self.scenario_counts.get("app_switch_reclaim", 0) + 1
        order = list(ALL_APPS)
        self.rng.shuffle(order)

        # Pass 1: Rapid cold/warm switch through all 8 apps + settings
        for app in order:
            if monotonic() >= self.deadline:
                return
            self.nav_app(app)
            sleep(0.35)
            tree = self.ui_tree()
            self.check_ui_popups(tree, f"rapid_switch:{app}")

        # Open Settings -> 应用与存储 -> 内存使用 to exercise the live Memory UI page
        self.nav_app("settings")
        sleep(0.4)
        tree = self.ui_tree()
        if self.tap_label(tree, "应用与存储", exact=True, wait=0.7):
            tree = self.ui_tree()
            if self.tap_label(tree, "内存使用", exact=True, wait=0.8):
                tree = self.ui_tree()
                self.tap_label(tree, "刷新", exact=True, wait=0.7)

        # Trigger cooperative memory pressure reclaim (simulates aggressive background close under pressure!)
        target_bytes = self.rng.choice([4_500_000, 6_500_000, 8_500_000])
        out = self.console.cmd(f"memory_pressure {target_bytes}", timeout=5.0, settle=0.1, require_match=False)
        self.pressure_reclaims += 1
        self.log_event("memory_pressure", target_bytes=target_bytes, reply=out.strip()[:220])
        sleep(1.5)
        self.poll_health("after_memory_pressure")

        # Immediately re-enter 4 apps right after reclaim to verify clean cold restart & speed
        for app in self.rng.sample(list(ALL_APPS), 4):
            self.nav_app(app)
            sleep(0.4)
            tree = self.ui_tree()
            self.check_ui_popups(tree, f"post_reclaim:{app}")

        self.nav_app("Main")
        sleep(0.5)
        self.poll_health("app_switch_reclaim_end")

    # ---- Scenario 3: Launcher, Widgets, Folders, Control Center, Recent, Lock/Wake ----

    def scenario_launcher_and_shell(self):
        self.scenario_counts["launcher_shell"] = self.scenario_counts.get("launcher_shell", 0) + 1
        self.nav_app("Main")
        sleep(0.6)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "launcher_start")

        # 1. Launcher folder & edit mode stress via home_qa
        self.console.cmd("home_qa folder_demo", timeout=4.0, settle=0.1, require_match=False)
        sleep(0.8)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "launcher_folder_demo")
        self.console.cmd("home_qa edit", timeout=4.0, settle=0.1, require_match=False)
        sleep(0.7)
        self.console.cmd("home_qa reset", timeout=4.0, settle=0.1, require_match=False)
        sleep(0.8)

        # 2. Swipe home pages left/right
        self.swipe(600, 650, 80, 650, ms=160, wait=0.7)
        self.swipe(80, 650, 600, 650, ms=160, wait=0.7)

        # 3. Tap desktop widgets directly (Weather widget & Continue Reading widget)
        tree = self.ui_tree()
        if self.tap_label(tree, "继续阅读", exact=True, wait=1.3):
            self.nav_app("Main")
            sleep(0.5)
        tree = self.ui_tree()
        if self.tap_label(tree, "实时天气", exact=True, wait=1.3):
            self.nav_app("Main")
            sleep(0.5)

        # 4. Open Control Center & Notification Center via top edge swipes, then close
        self.swipe(540, 20, 540, 420, ms=220, wait=0.8)
        cc_state = self.console.cmd("ui_state", expected=r"ui_state ", timeout=3.0, settle=0.05)
        self.log_event("control_center_pull", state=cc_state.strip())
        self.swipe(340, 950, 340, 150, ms=180, wait=0.7)

        # Notification center pull (top-left)
        self.swipe(140, 20, 140, 420, ms=220, wait=0.8)
        self.swipe(340, 950, 340, 150, ms=180, wait=0.7)

        # 5. Bottom dock quick-launch & back + Recent/Clear stress (avoids sys_sleep which cuts UART RX)
        # Tap bottom dock icons directly: Books (100,1115), Notes (265,1115), AI (420,1115), Settings (580,1115)
        for dock_x, dock_name in ((100, "dock_books"), (265, "dock_notes"), (420, "dock_ai"), (580, "dock_settings")):
            self.nav_app("Main")
            sleep(0.4)
            self.tap(dock_x, 1115, wait=1.3)
            tree = self.ui_tree()
            self.check_ui_popups(tree, dock_name)
        self.nav_app("Main")
        sleep(0.5)

        self.poll_health("launcher_shell_end")

    # ---- Scenario 4: Reading Font Lifecycle (Distinct from Global System Font) & Books Reader Torture ----

    def _refresh_reading_fonts(self) -> list[int]:
        fl = self.console.cmd("svc font list", expected=r"font list ", timeout=4.0, settle=0.15, require_match=False)
        found: dict[int, dict] = {}
        selected_id = self.current_font_id
        for m in FONT_ITEM_RE.finditer(fl):
            fid, avail, sel = int(m.group(1)), int(m.group(2)), int(m.group(3))
            vol, size, name = m.group(5), int(m.group(6)), m.group(8).strip()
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
        """Ensure >=2 reading fonts (builtin + external SD TTF) without altering global system font."""
        self._refresh_reading_fonts()
        if len(self.font_ids) < 2:
            candidates: list[tuple[int, int, str]] = []
            for d in ("/sdcard/Download", "/sdcard/fonts", "/sdcard/Fonts"):
                out = self.console.cmd(f"ls {d}", timeout=4.0, settle=0.15, require_match=False)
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
                print(f"[{self.port}] Auto-importing reading font from TF card: {fpath}", flush=True)
                imp = self.console.cmd(f"svc font import {fpath}", expected=r"font import ", timeout=8.0, settle=0.15, require_match=False)
                if "accepted" not in imp:
                    continue
                wait_end = monotonic() + 120.0
                while monotonic() < wait_end:
                    st = self.console.cmd("svc font status", expected=r"font status ", timeout=4.0, settle=0.08, require_match=False)
                    sm = FONT_STATUS_RE.search(st)
                    if sm and int(sm.group(2)) == 0:
                        if sm.group(3) == "done" and int(sm.group(5)) == 0:
                            imported += 1
                            print(f"[{self.port}] Imported reading font id={sm.group(8)} OK", flush=True)
                        else:
                            print(f"[{self.port}] Skipped font {fpath}: phase={sm.group(3)} err={sm.group(5)}", flush=True)
                        break
                    sleep(1.5)
                self._refresh_reading_fonts()
                if len(self.font_ids) >= 3:
                    break

        sf = self.console.cmd("sys_font", expected=r"global_font ", timeout=4.0, settle=0.1, require_match=False)
        gm = SYS_FONT_RE.search(sf)
        if gm:
            self.global_font_active_baseline = int(gm.group(1))
            self.current_font_id = int(gm.group(2))
            if int(gm.group(3)) != 0:
                self.record_anomaly("warning", "global_font_pending_at_boot", sf.strip()[:180])
        if len(self.font_ids) < 2:
            self.record_anomaly("warning", "no_external_reading_font", f"Only {self.font_ids} available; reading font switch skipped")

    def _verify_reading_font_applied(self, target_id: int, via: str) -> bool:
        applied = False
        last_st = ""
        for _ in range(45):
            st = self.console.cmd("svc font status", expected=r"font status ", timeout=4.0, settle=0.06, require_match=False)
            last_st = st.strip()[:180]
            sm = FONT_STATUS_RE.search(st)
            if sm and int(sm.group(2)) == 0:
                phase, err, sel = sm.group(3), int(sm.group(5)), int(sm.group(9))
                if phase == "failed" or err != 0:
                    self.record_anomaly("error", "reading_font_select_failed", f"via={via} target={target_id}: {last_st}")
                    return False
                if sel == target_id:
                    applied = True
                break
            sleep(0.35)
        if not applied:
            self.record_anomaly("error", "reading_font_select_mismatch", f"via={via} target={target_id}: {last_st}")
            return False

        # Strict isolation check: global system font (active + system_pending) MUST remain completely untouched!
        sf = self.console.cmd("sys_font", expected=r"global_font ", timeout=4.0, settle=0.06, require_match=False)
        gm = SYS_FONT_RE.search(sf)
        self.reading_font_global_isolation_checks += 1
        if gm:
            g_active, g_reading, g_pending = int(gm.group(1)), int(gm.group(2)), int(gm.group(3))
            if g_reading != target_id or g_active != self.global_font_active_baseline or g_pending != 0:
                self.reading_font_global_isolation_violations += 1
                self.record_anomaly(
                    "error",
                    "reading_font_global_isolation_violation",
                    f"via={via} target={target_id} global_active={g_active} reading={g_reading} system_pending={g_pending}",
                )
        self.current_font_id = target_id
        self.font_switches += 1
        if target_id > 0:
            self.reading_font_to_remote += 1
        else:
            self.reading_font_to_builtin += 1
        self.log_event(
            "reading_font_switched",
            via=via,
            font_id=target_id,
            font_name=self.fonts_by_id.get(target_id, {}).get("name", ""),
        )
        return True

    def _open_reader_fonts_tab(self) -> str | None:
        self.tap(342, 608, wait=0.9)
        mtree = self.ui_tree()
        if "排版" not in mtree or "目录" not in mtree:
            self.tap(342, 608, wait=0.9)
            mtree = self.ui_tree()
        if "排版" not in mtree:
            return None
        if not self.tap_label(mtree, "排版", "Type", exact=True, wait=0.9):
            self.tap(342, 240, wait=0.7)
            return None
        ttree = self.ui_tree()
        if not self.tap_label(ttree, "阅读字体:", "字体:", "Font:", exact=False, wait=0.9):
            self.tap(342, 240, wait=0.7)
            return None
        return self.ui_tree()

    def _dismiss_reader_menu(self):
        self.tap(342, 240, wait=0.8)
        after = self.ui_tree()
        if "排版" in after and "目录" in after:
            self.tap(342, 170, wait=0.8)

    def _switch_reading_font_in_reader(self, browse_install: bool = False):
        """Simulate real-user mid-book reading font switching (distinct from global system font)."""
        if len(self.font_ids) <= 1:
            return
        others = [fid for fid in self.font_ids if fid != self.current_font_id]
        if not others:
            return
        target_id = others[self.font_switch_cursor % len(others)]
        self.font_switch_cursor += 1
        target_name = self.fonts_by_id.get(target_id, {}).get("name", "")
        use_manage = (self.font_switch_cursor % 2 == 0)

        ftree = self._open_reader_fonts_tab()
        if ftree and target_name:
            # Optionally browse "安装字体" -> "Download" -> Back to verify reading-scope file browser without duplicating copies
            if browse_install and self.tap_label(ftree, "安装字体", "Install font", exact=True, wait=1.1):
                btree = self.ui_tree()
                self.check_ui_popups(btree, "reading_font_install_browser")
                if "重启并安装" in btree or "设为系统字体" in btree:
                    self.record_anomaly("error", "reading_font_scope_mismatch", "Books 安装字体 showed system-font prompt")
                if self.tap_label(btree, "Download", exact=True, wait=1.0):
                    self.ui_tree()
                    self.tap(48, 102, wait=0.8)
                # Back out of browser to reader
                for _ in range(4):
                    ct = self.ui_tree()
                    if "从 TF 卡选择字体" not in ct and "刷新" not in ct and "上一级" not in ct and "/sdcard" not in ct:
                        break
                    self.tap(48, 102, wait=0.9)
                self.reading_font_install_browses += 1
                ftree = self._open_reader_fonts_tab()

        if ftree and target_name:
            if not use_manage:
                hit = find_font_row(ftree, target_name, skip_delete_subtitle=False)
                if hit:
                    self.tap(hit[0], hit[1], wait=0.9)
                    ok = self._verify_reading_font_applied(target_id, "ui_quick")
                    self._dismiss_reader_menu()
                    sleep(1.8)
                    self.check_ui_popups(self.ui_tree(), "reading_font_quick_after")
                    if ok:
                        self.reading_font_switches_ui_quick += 1
                        return
                self._dismiss_reader_menu()
            else:
                if self.tap_label(ftree, "字体管理", "Manage fonts", exact=True, wait=1.3):
                    mtree = self.ui_tree()
                    self.check_ui_popups(mtree, "reading_font_manage_list")
                    if "设为系统字体" in mtree or "重启并安装" in mtree:
                        self.record_anomaly("error", "reading_font_scope_mismatch", "Books 字体管理 showed system-font action")
                    hit = find_font_row(mtree, target_name, skip_delete_subtitle=True)
                    ok = False
                    if hit:
                        self.tap(hit[0], hit[1], wait=1.8)
                        ptree = self.ui_tree()
                        self.check_ui_popups(ptree, "reading_font_preview")
                        if "设为系统字体" in ptree or "重启并安装" in ptree:
                            self.record_anomaly("error", "reading_font_scope_mismatch", "Books 字体预览 showed system-font action")
                        if self.tap_label(ptree, "设为阅读字体", "Use for reading", exact=True, wait=1.2):
                            ok = self._verify_reading_font_applied(target_id, "ui_manage")
                            sleep(0.9)
                    for _ in range(5):
                        ct = self.ui_tree()
                        in_font_page = ("字体预览" in ct or "Font preview" in ct or ("任务状态" in ct and "排版" not in ct))
                        if not in_font_page:
                            break
                        self.tap(48, 102, wait=0.9)
                    if "排版" in self.ui_tree() and "目录" in self.ui_tree():
                        self._dismiss_reader_menu()
                    sleep(1.8)
                    self.check_ui_popups(self.ui_tree(), "reading_font_manage_after")
                    if ok:
                        self.reading_font_switches_ui_manage += 1
                        return
                else:
                    self._dismiss_reader_menu()

        # Fallback via svc font select
        out = self.console.cmd(f"svc font select {target_id}", timeout=4.0, settle=0.08, require_match=False)
        self.log_event("reading_font_select_svc", font_id=target_id, reply=out.strip()[:160])
        if self._verify_reading_font_applied(target_id, "svc"):
            self.reading_font_switches_svc += 1
        sleep(1.2)

    def _wait_book_open_ready(self, timeout_s: float = 35.0) -> str:
        end = monotonic() + timeout_s
        tree = ""
        while monotonic() < end:
            tree = self.ui_tree()
            self.check_ui_popups(tree, "books_loading")
            if "正在准备文档" not in tree and "正在加载" not in tree and "书架" not in tree:
                return tree
            sleep(1.2)
        return tree

    def scenario_books_and_fonts(self):
        self.scenario_counts["books_fonts"] = self.scenario_counts.get("books_fonts", 0) + 1
        self.nav_app("books")
        sleep(0.7)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "books_shelf")

        # Flip bookshelf pages (tests cover cache + rapid shelf scan)
        for _ in range(2):
            if self.tap_label(tree, ">", exact=True, wait=0.7):
                tree = self.ui_tree()
        for _ in range(2):
            if self.tap_label(tree, "<", exact=True, wait=0.7):
                tree = self.ui_tree()

        # Open 2 different books: Book 1 exercises realistic mid-read reading-font switch + usage + typography;
        # Book 2 verifies persistence of the newly selected reading font across books + rapid turns!
        candidates = list(range(min(self.book_count or 10, 20)))
        picks = self.rng.sample(candidates, min(2, len(candidates)))
        for idx_pos, b_idx in enumerate(picks):
            if monotonic() >= self.deadline:
                break
            out = self.console.cmd(f"svc books bookshelf open {b_idx}", timeout=4.0, settle=0.1, require_match=False)
            if "rejected" in out:
                sleep(1.0)
                self.console.cmd(f"svc books bookshelf open {b_idx}", timeout=4.0, settle=0.1, require_match=False)
            tree = self._wait_book_open_ready(35.0)
            self.check_ui_popups(tree, f"books_open_{b_idx}")

            if idx_pos == 0:
                # Step 1: Realistic initial reading in current reading font (6 pages)
                for i in range(6):
                    if monotonic() >= self.deadline:
                        break
                    self.tap(100 if i == 4 else 580, 620, wait=0.85)
                    self.books_turns += 1

                # Step 2: Mid-read Reading Font Switch via real Books UI (Quick Picker / 字体管理->预览->设为阅读字体)
                self._switch_reading_font_in_reader(
                    browse_install=(self.scenario_counts["books_fonts"] % 3 == 1)
                )

                # Step 3: Immediately read 10 pages in the newly switched reading font (normal + 500ms burst)
                for i in range(10):
                    if monotonic() >= self.deadline:
                        break
                    wait_s = 0.85 if i < 4 else 0.48
                    self.tap(100 if i % 5 == 4 else 580, 620, wait=wait_s)
                    self.books_turns += 1

                # Step 4: Typography reflow (size + spacing) in the newly switched reading font
                self.tap(342, 608, wait=0.85)
                mtree = self.ui_tree()
                if self.tap_label(mtree, "排版", "Type", exact=True, wait=0.8):
                    ptree = self.ui_tree()
                    self.tap_label(ptree, self.rng.choice(["紧凑", "适中", "宽松"]), exact=True, wait=1.0)
                self._dismiss_reader_menu()
            else:
                # Book 2: Verify newly switched reading font persists across book reopen & handles 500ms burst!
                for i in range(12):
                    if monotonic() >= self.deadline:
                        break
                    self.tap(100 if i % 5 == 4 else 580, 620, wait=0.48)
                    self.books_turns += 1

            # Inspect reader font-io & remote-font health
            rdiag = self.console.cmd("svc books reader diagnostic", expected=r"reader font-io:", timeout=5.0, settle=0.1, require_match=False)
            fm = FONT_IO_RE.search(rdiag)
            if fm:
                self.reading_font_io_calls = max(self.reading_font_io_calls, int(fm.group(1)))
                self.reading_font_io_errors = max(self.reading_font_io_errors, int(fm.group(3)))
                if int(fm.group(3)) > 0:
                    self.record_anomaly("error", "reading_font_io_error", f"book={b_idx} font_io_errors={fm.group(3)}")

            # Query reader state & exit back to bookshelf
            rstate = self.console.cmd("svc books reader state", timeout=4.0, settle=0.1, require_match=False)
            self.log_event("books_reader_state", book_idx=b_idx, font_id=self.current_font_id, reply=rstate.strip()[:220])
            for _ in range(3):
                self.console.cmd("svc books reader back", timeout=4.0, settle=0.1, require_match=False)
                sleep(1.0)
                if "书架" in self.ui_tree() or "Books" in self.ui_tree():
                    break

        self.poll_health("books_fonts_end")

    # ---- Scenario 5: Deep Real End-to-End Exercise of Gallery, Notes, AI Demo, Weather, Calendar ----

    def _wait_gallery_ready(self, timeout_s: float = 6.0) -> str:
        deadline = monotonic() + timeout_s
        tree = ""
        while monotonic() < deadline:
            tree = self.ui_tree()
            if "正在读取" not in tree and ("pic" in tree or "1 / " in tree or "照片" in tree):
                if "pic" in tree or "1 / " in tree:
                    return tree
            sleep(0.6)
        return tree

    def _deep_gallery(self):
        self.nav_app("gallery")
        tree = self._wait_gallery_ready()
        self.check_ui_popups(tree, "gallery_root")
        # Ensure we see the albums (`pic`) or tap 相册 tab
        if "pic" not in tree:
            self.tap_label(tree, "相册", exact=True, wait=1.5)
            tree = self._wait_gallery_ready()
        if not self.tap_label(tree, "pic", exact=True, wait=2.0):
            return
        alb_tree = self.ui_tree()
        # Alternate between Page 1 and Page 2 of `pic` album so all 12 images (PNG & large JPGs) get opened!
        slot = self.gallery_tile_cursor % 12
        self.gallery_tile_cursor += 1
        if slot >= 9 and self.tap_label(alb_tree, ">", exact=True, wait=1.6):
            slot = slot - 9
        col, row = slot % 3, slot // 3
        tx = 132 + col * 210
        ty = 350 + row * 210
        self.tap(tx, ty, wait=2.5)
        self.gallery_views += 1
        # Verify real full-res viewer opened by tapping center to reveal viewer toolbar
        self.tap(342, 608, wait=0.7)
        vtree = self.ui_tree()
        if "旋转" in vtree and "精刷" in vtree:
            # Exercise real full-res 90-deg pixel rotation and crisp GC16 refresh!
            self.tap_label(vtree, "旋转", exact=True, wait=1.8)
            self.gallery_rotations += 1
            self.tap_label(vtree, "精刷", exact=True, wait=1.2)
            # Ensure toolbar is CLOSED before horizontal swipe so swipe actually advances to next full-res image!
            if "旋转" in self.ui_tree():
                self.tap(342, 608, wait=0.6)
            for idx in range(5):
                self.swipe(580, 600, 100, 600, ms=140, wait=1.6)
                self.gallery_views += 1
                if self.gallery_views == 2:
                    self.take_screenshot("proof_gallery_photo", wait_idle=True)
            # Open toolbar if closed, then tap back button cleanly
            if "旋转" not in self.ui_tree():
                self.tap(342, 608, wait=0.6)
            self.tap(55, 100, wait=0.8)
        else:
            self.record_anomaly("warning", "gallery_viewer_not_opened", f"expected full-res viewer toolbar at slot={slot}; labels={[t for *_, t in parse_labels(vtree) if t][:10]}")
        self.tap(48, 104, wait=0.7)

    def _deep_notes(self):
        self.nav_app("notes")
        # Wait for TF card Notes/ index scan so 新建笔记 isn't rejected with 当前操作尚未完成
        sleep(2.8)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "notes_root")

        # 1. Real note creation: tap 新建笔记 -> real Pinyin keyboard typing -> Save -> verify word count -> Trash!
        # Retry once if TF Notes/ indexing was still finishing on the first tap.
        ed_tree = ""
        g = None
        for attempt in range(2):
            if self.tap_label(tree, "新建笔记", exact=True, wait=2.2):
                ed_tree = self.ui_tree()
                g = self.kb_geom(ed_tree)
                if g:
                    break
                sleep(1.5)
                tree = self.ui_tree()
        if g:
            syllables, expected_tag = NOTE_PROMPTS_PINYIN[self.note_prompt_cursor % len(NOTE_PROMPTS_PINYIN)]
            self.note_prompt_cursor += 1
            self.kb_type_pinyin(g, syllables)
            # Tap Save checkmark in editor topbar: (width-89+32, 70+32) = (627, 102)
            self.tap(627, 102, wait=1.4)
            saved_tree = self.ui_tree()
            lbls = [t for *_, t in parse_labels(saved_tree) if t]
            if any("字" in s and "0 字" not in s for s in lbls):
                self.notes_created += 1
                self.log_event("note_created", prompt=expected_tag, labels=lbls[:6])
                if self.notes_created == 1:
                    self.take_screenshot("proof_note_created", wait_idle=True)
            else:
                self.record_anomaly("warning", "note_create_empty", f"created note had 0 chars after typing {expected_tag}: {lbls[:8]}")
            # Clean up stress-created note via More menu (634, 102) -> 移到回收站
            self.tap(634, 102, wait=0.9)
            mtree = self.ui_tree()
            if self.tap_label(mtree, "移到回收站", exact=False, wait=1.5):
                self.notes_deleted += 1
                sleep(0.8)
            else:
                self.tap(42, 102, wait=0.8)  # back to list
        elif "新建笔记" in tree:
            self.record_anomaly("warning", "notes_keyboard_missing", "epd_keyboard did not open on 新建笔记")
            if "新建笔记" not in ed_tree:
                self.tap(42, 102, wait=0.8)

        # 2. Filter tabs + open existing long note + scroll
        tree = self.ui_tree()
        for tab in ("未分类", "全部"):
            if self.tap_label(tree, tab, exact=True, wait=0.7):
                tree = self.ui_tree()
        if self.tap_label(tree, "MEMORY-NOTES", exact=False, wait=1.0):
            self.swipe(340, 950, 340, 280, ms=180, wait=0.7)
            self.swipe(340, 280, 340, 950, ms=180, wait=0.7)
            self.tap(42, 102, wait=0.8)

        # 3. Real search box open + Pinyin query + exit
        tree = self.ui_tree()
        if self.tap_label(tree, "搜索笔记", exact=True, wait=1.0):
            stree = self.ui_tree()
            g = self.kb_geom(stree)
            if g:
                self.kb_type_pinyin(g, ["ce", "shi"])
                sleep(0.8)
                self.notes_searches += 1
            self.tap(42, 102, wait=0.6)
            self.tap(42, 102, wait=0.6)

    def _deep_ai_demo(self):
        self.ensure_muted()
        online = self.ensure_wifi()
        self.nav_app("ai_demo")
        sleep(2.5)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "ai_demo_root")

        # Start a clean session via New Chat top-right icon (621, 112)
        self.tap(621, 112, wait=1.0)
        tree = self.ui_tree()

        # On a fresh storage image, pick a default DeepSeek model if the pill says 选择模型
        if "选择模型" in tree:
            if self.tap_label(tree, "选择模型", exact=True, wait=1.0):
                mtree = self.ui_tree()
                if not self.tap_label(mtree, "deepseek-chat", "deepseek-v4-pro", exact=False, wait=1.0):
                    self.tap(48, 104, wait=0.8)
                tree = self.ui_tree()

        # Toggle 联网搜索 on alternating cycles to test both standard DeepSeek & web-search DeepSeek!
        use_search = (self.ai_messages_sent % 2 == 1)
        if use_search:
            self.tap_label(tree, "联网搜索", exact=True, wait=0.6)

        # Tap composer textarea (300, 1072) to open real epd_keyboard (works with both compact & tall composer)
        g = None
        for _attempt in range(2):
            self.tap(300, 1072, wait=1.2)
            ktree = self.ui_tree()
            g = self.kb_geom(ktree)
            if g:
                break
            self.tap_label(ktree, "输入消息", exact=False, wait=1.0)
            ktree = self.ui_tree()
            g = self.kb_geom(ktree)
            if g:
                break
        if not g:
            self.record_anomaly("warning", "ai_keyboard_missing", f"epd_keyboard did not open in ai_demo")
            return

        syllables, prompt_text = AI_PROMPTS_PINYIN[self.ai_prompt_cursor % len(AI_PROMPTS_PINYIN)]
        self.ai_prompt_cursor += 1
        self.kb_type_pinyin(g, syllables)

        http_ok_before = self.console.http_ok_count
        http_fail_before = self.console.http_fail_count
        # Tap Send button: align Y dynamically to the 联网搜索 pill on the same controls row
        send_y = 678
        for x1, y1, x2, y2, txt in parse_labels(ktree):
            if "联网搜索" in txt or "deepseek" in txt.lower():
                send_y = (y1 + y2) // 2
                break
        self.tap(614, send_y, wait=0.8)
        self.ai_messages_sent += 1
        if use_search:
            self.ai_web_search_sent += 1

        # Wait up to 24s for real HTTPS DeepSeek streaming reply to finish!
        # Note: long markdown replies can scroll the 'AI' label above the viewport,
        # so accept either 'AI' label or markdown 'ui_span ' blocks.
        replied = False
        ai_bubble_seen_at = 0.0
        err_text = ""
        deadline = monotonic() + (24.0 if online else 6.0)
        while monotonic() < deadline:
            sleep(2.0)
            rtree = self.ui_tree()
            lbls = [t for *_, t in parse_labels(rtree) if t]
            for kw in ("请检查网络", "请求失败", "连接失败", "超时", "错误", "鉴权失败", "余额不足", "未配置"):
                hit_err = next((s for s in lbls if kw in s), "")
                if hit_err:
                    err_text = hit_err
                    break
            if err_text:
                break
            if "AI" in lbls or "ui_span " in rtree:
                if ai_bubble_seen_at == 0.0:
                    ai_bubble_seen_at = monotonic()
                elif monotonic() - ai_bubble_seen_at >= (10.0 if use_search else 6.0):
                    replied = True
                    break

        if replied and not err_text:
            self.ai_replies_ok += 1
            self.log_event("ai_reply_ok", prompt=prompt_text, web_search=use_search)
            if self.ai_replies_ok == 1 or self.ai_replies_ok % 10 == 0:
                self.take_screenshot(f"proof_ai_reply_{self.ai_replies_ok}", wait_idle=True)
            # Scroll chat & inspect history
            self.swipe(340, 800, 340, 350, ms=180, wait=0.6)
            self.swipe(340, 350, 340, 800, ms=180, wait=0.6)
        elif online:
            self.ai_errors += 1
            self.record_anomaly(
                "error",
                "ai_chat_failed",
                f"real DeepSeek prompt={prompt_text!r} web_search={use_search} failed: err={err_text!r}",
            )

        # Toggle 联网搜索 back off if enabled so next cycle starts deterministic
        if use_search:
            t_end = self.ui_tree()
            self.tap_label(t_end, "联网搜索", exact=True, wait=0.5)

        # Open History drawer (545, 112) & close to exercise session persistence/list
        self.tap(545, 112, wait=0.9)
        htree = self.ui_tree()
        # Periodically delete oldest stress session via '···' -> '删除' so history stays bounded
        if self.ai_messages_sent % 3 == 0:
            if self.tap_label_last(htree, "···", exact=True, wait=0.7):
                dtree = self.ui_tree()
                if self.tap_label(dtree, "删除", exact=True, wait=0.7):
                    ctree = self.ui_tree()
                    self.tap_label_last(ctree, "删除", "确定", exact=True, wait=0.8)
        self.tap(48, 104, wait=0.6)

    def _deep_weather(self):
        online = self.ensure_wifi()
        city_id, city_name = WEATHER_CITY_TARGETS[self.weather_city_cursor % len(WEATHER_CITY_TARGETS)]
        self.weather_city_cursor += 1
        self.weather_city_switches += 1

        # Alternate between Path A (Real Settings UI numeric keypad city entry!) and Path B (svc weather city + UI refresh)
        used_ui = False
        if self.weather_city_switches % 2 == 0:
            self.nav_app("settings")
            sleep(0.5)
            t1 = self.ui_tree()
            if self.tap_label(t1, "应用与存储", exact=True, wait=0.8):
                t2 = self.ui_tree()
                if self.tap_label(t2, "应用设置", exact=True, wait=0.8):
                    t3 = self.ui_tree()
                    if self.tap_label(t3, "天气", exact=False, wait=1.4):
                        t4 = self.ui_tree()
                        if self.tap_label(t4, "天气城市ID", exact=False, wait=0.9):
                            t5 = self.ui_tree()
                            if self.tap_label(t5, "已有城市", exact=False, wait=0.9):
                                t6 = self.ui_tree()
                                g = self.kb_geom(t6)
                                if g:
                                    self.kb_type_digits(g, city_id, clear_first=10)
                                    t7 = self.ui_tree()
                                    if self.tap_label(t7, "确认", exact=True, wait=2.0):
                                        used_ui = True
                                        self.weather_ui_city_switches += 1

        self.nav_app("weather")
        sleep(1.2)
        if not used_ui:
            self.console.cmd(f"svc weather city {city_id}", timeout=5.0, settle=0.1, require_match=False)

        # Wait up to 35s for real live QWeather TLS fetch (live + 3d forecast + AQI across 3 HTTPS requests)
        fetched_ok = False
        last_ws = ""
        deadline = monotonic() + (35.0 if online else 4.0)
        while monotonic() < deadline:
            sleep(2.5)
            last_ws = self.console.cmd("svc weather status", timeout=4.0, settle=0.1, require_match=False)
            if "有效    : 是" in last_ws and "状态    : 已更新" in last_ws and f"城市    : {city_name}" in last_ws:
                fetched_ok = True
                break
            if "状态    : 失败" in last_ws:
                break

        if fetched_ok:
            self.weather_fetches_ok += 1
            self.log_event("weather_fetch_ok", city=city_name, city_id=city_id, via_ui=used_ui)
            if self.weather_fetches_ok == 1 or self.weather_fetches_ok % 10 == 0:
                self.take_screenshot(f"proof_weather_{city_id}", wait_idle=True)
            # Also tap the UI 更新 button once to verify refresh button responsiveness
            wt = self.ui_tree()
            self.tap_label(wt, "更新", exact=True, wait=1.5)
        elif online:
            self.weather_fetches_failed += 1
            self.record_anomaly(
                "error",
                "weather_fetch_failed",
                f"real QWeather city={city_name}({city_id}) via_ui={used_ui} did not update: {last_ws.strip()[:260]}",
            )

    def _deep_calendr(self):
        self.nav_app("calendr")
        sleep(2.0)
        tree = self.ui_tree()
        self.check_ui_popups(tree, "calendr_root")
        # Clear any leftover draft popup or editor state
        for btn in ("放弃", "取消"):
            if self.tap_label(tree, btn, exact=True, wait=0.7):
                tree = self.ui_tree()
        if "创建日程" in tree:
            self.tap(48, 100, wait=0.8)
            tree = self.ui_tree()

        # 1. Create a real calendar event via '+' (562, 100) -> 标题 -> Pinyin keyboard -> enter -> Save (632, 100)
        # Wait/retry up to 3x in case calendr async flash load is still finishing (ready=0 busy=1)
        ed_tree = ""
        for _ in range(3):
            self.tap(562, 100, wait=1.2)
            ed_tree = self.ui_tree()
            if "标题" in ed_tree:
                break
            sleep(1.5)
        if self.tap_label(ed_tree, "标题", exact=True, wait=0.9):
            ftree = self.ui_tree()
            g = self.kb_geom(ftree)
            if g:
                syllables, expected_title = CAL_TITLES_PINYIN[self.cal_title_cursor % len(CAL_TITLES_PINYIN)]
                self.cal_title_cursor += 1
                self.kb_type_pinyin(g, syllables)
                self.kb_tap_key(g, "enter", wait=0.8)
                # Tap top-right Save check icon (632, 100)
                self.tap(632, 100, wait=1.3)
                home_tree = self.ui_tree()
                # Find any agenda event card (y between 770 and 1120, not '暂无日程' and not time '09:00')
                ev_hit = find_label(home_tree, expected_title, exact=False)
                if not ev_hit:
                    for x1, y1, x2, y2, txt in parse_labels(home_tree):
                        if 770 <= y1 <= 1110 and txt and "暂无日程" not in txt and ":" not in txt:
                            ev_hit = ((x1 + x2) // 2, (y1 + y2) // 2, txt)
                            break
                if ev_hit:
                    self.calendar_events_created += 1
                    self.log_event("calendar_event_created", title=ev_hit[2])
                    if self.calendar_events_created == 1:
                        self.take_screenshot("proof_calendr_event", wait_idle=True)
                    # Open the created event -> 删除 -> confirm modal LAST 删除!
                    self.tap(ev_hit[0], ev_hit[1], wait=0.9)
                    dtree = self.ui_tree()
                    if self.tap_label(dtree, "删除", exact=True, wait=0.8):
                        mtree = self.ui_tree()
                        if self.tap_label_last(mtree, "删除", exact=True, wait=1.0):
                            self.calendar_events_deleted += 1
                else:
                    self.record_anomaly("warning", "calendr_event_not_saved", f"event {expected_title!r} not found after save")
                    self.tap(48, 100, wait=0.8)

        # 2. Switch across all 4 calendar views (年 / 周 / 日 / 月) + swipe months + 今天
        for v in ("周", "日", "年", "月"):
            vtree = self.ui_tree()
            self.tap_label(vtree, v, exact=True, wait=0.65)
        self.swipe(580, 500, 100, 500, ms=160, wait=0.6)
        vtree = self.ui_tree()
        self.tap_label(vtree, "今天", exact=True, wait=0.6)

    def scenario_six_apps_deep(self):
        self.scenario_counts["six_apps_deep"] = self.scenario_counts.get("six_apps_deep", 0) + 1
        self.ensure_muted()
        self._deep_gallery()
        self._deep_notes()
        self._deep_ai_demo()
        self._deep_weather()
        self._deep_calendr()
        self.nav_app("Main")
        sleep(0.6)
        self.poll_health("six_apps_deep_end")

    # ---- Scenario 6: Rapid Mid-Load Interrupt Chaos ----

    def scenario_interrupt_chaos(self):
        self.scenario_counts["interrupt_chaos"] = self.scenario_counts.get("interrupt_chaos", 0) + 1
        # Rapidly fire nav_app while previous app is still mid-init / mid-load / mid-EPD-refresh!
        seq = list(ALL_APPS)
        self.rng.shuffle(seq)
        for app in seq:
            if monotonic() >= self.deadline:
                break
            self.console.cmd(f"nav_app {app}", timeout=3.0, settle=0.02, require_match=False)
            self.chaos_interrupts += 1
            sleep(self.rng.uniform(0.18, 0.45))  # Deliberately interrupt mid-switch!
            if app == "books":
                self.console.cmd("svc books bookshelf open 1", timeout=2.0, settle=0.02, require_match=False)
                sleep(0.25)
        # Settle onto Main and verify zero deadlock, zero memory protocol errors, zero stuck owners
        self.nav_app("Main", timeout=20.0)
        sleep(1.5)
        self.ensure_unlocked()
        tree = self.ui_tree(timeout=8.0)
        self.check_ui_popups(tree, "interrupt_chaos_settle")
        self.poll_health("interrupt_chaos_end")

    # ---- Initialization & Summary ----

    def bootstrap(self):
        print(f"[{self.port}] Bootstrapping whole-device 5h soak (profile={self.profile}, hours={self.args.hours}, seed={self.args.seed})...", flush=True)
        self.console.open()
        # Check responsiveness; soft-reset if stuck in deep sleep
        responsive = False
        for _ in range(3):
            try:
                out = self.console.cmd("ui_state", expected=r"ui_state ", timeout=3.0, settle=0.05)
                if "ui_state" in out:
                    responsive = True
                    break
            except TimeoutError:
                pass
        if not responsive:
            print(f"[{self.port}] Console unresponsive; triggering sftool_soft_reset...", flush=True)
            self.console.close()
            sftool_soft_reset(self.port, 1500000)
            sleep(8.0)
            self.console.open()
            for _ in range(10):
                try:
                    out = self.console.cmd("ui_state", expected=r"ui_state ", timeout=3.0, settle=0.05)
                    if "ui_state" in out:
                        break
                except TimeoutError:
                    sleep(1.0)

        self.ensure_unlocked()
        self.nav_app("Main")
        sleep(0.6)
        tree = self.ui_tree()
        if any(k in tree for k in TF_PROMPT_KEYWORDS):
            self.tap_label(tree, "取消", "Cancel", wait=0.7)

        # Mute speaker output so 5h stress is 100% silent across all music/AI/speech/UI interactions
        self.ensure_muted()

        # Connect Wi-Fi & sync NTP when credentials are provided (enables real online AI & QWeather)
        wifi_ok = self.ensure_wifi(sync_ntp=True)

        # Discover/import installed reading fonts (distinct from global system font replacement)
        self.ensure_reading_fonts()

        # Discover bookshelf count (retry once if display busy during initial shelf cover render)
        self.nav_app("books")
        sleep(2.0)
        self.book_count = 10
        for _ in range(3):
            bl = self.console.cmd("svc books bookshelf list", expected=r"books command: list complete|bookshelf |rejected", timeout=8.0, settle=0.2, require_match=False)
            m_cnt = re.search(r"bookshelf\s+\"[^\"]+\":\s*(\d+)\s+book", bl)
            if m_cnt:
                self.book_count = int(m_cnt.group(1))
                break
            sleep(1.5)
        self.nav_app("Main")
        sleep(0.6)

        # Baseline EPD error count & memory
        epd_raw = self.console.cmd("epd_stats", expected=r"epd_stats completed=\d+", timeout=4.0, settle=0.05)
        m_e = EPD_STATS_RE.search(epd_raw)
        if m_e:
            self.epd_err_baseline = int(m_e.group(3))
        self.console.cmd("epd_audio_stats reset", timeout=3.0, settle=0.04, require_match=False)

        self.console.watching = True
        self.poll_health("bootstrap", expect_music=False)
        self.take_screenshot("start_baseline", wait_idle=True)
        self.last_checkpoint_shot = monotonic()
        self.write_summary()
        print(f"[{self.port}] Bootstrap OK: fonts={self.font_ids} books={self.book_count} mem_baseline_app_free={self.mem_series[-1]['app_free'] if self.mem_series else -1}", flush=True)

    def _app_switch_stats(self) -> dict:
        out = {}
        for app, vals in self.app_switch_ms.items():
            if not vals:
                continue
            svals = sorted(vals)
            p95 = svals[min(len(svals) - 1, int(len(svals) * 0.95))]
            # Drift: compare first 25% vs last 25% when enough samples exist
            drift = None
            if len(vals) >= 8:
                q = max(2, len(vals) // 4)
                drift = round(statistics.mean(vals[-q:]) - statistics.mean(vals[:q]), 1)
            out[app] = {
                "n": len(vals),
                "p50_ms": round(statistics.median(vals), 1),
                "p95_ms": p95,
                "max_ms": max(vals),
                "drift_ms": drift,
            }
        return out

    def write_summary(self):
        mem_delta = {}
        if len(self.mem_series) >= 2:
            first, last = self.mem_series[0], self.mem_series[-1]
            mem_delta = {
                "sram_free_delta": last["sram_free"] - first["sram_free"],
                "lv_free_delta": last["lv_free"] - first["lv_free"],
                "app_free_delta": last["app_free"] - first["app_free"],
                "owners_delta": last["owners"] - first["owners"],
                "first": first,
                "last": last,
            }
        summary = {
            "port": self.port,
            "profile": self.profile,
            "started_at": self.start_wall.isoformat(timespec="seconds"),
            "updated_at": datetime.now().isoformat(timespec="seconds"),
            "target_hours": self.args.hours,
            "elapsed_s": self.elapsed_s(),
            "elapsed_hours": round(self.elapsed_s() / 3600.0, 3),
            "status": self.stop_reason,
            "cycles": self.cycle,
            "scenario_counts": self.scenario_counts,
            "counters": {
                "books_turns": self.books_turns,
                "gallery_views": self.gallery_views,
                "gallery_rotations": self.gallery_rotations,
                "font_switches": self.font_switches,
                "reading_font_switches_ui_quick": self.reading_font_switches_ui_quick,
                "reading_font_switches_ui_manage": self.reading_font_switches_ui_manage,
                "reading_font_switches_svc": self.reading_font_switches_svc,
                "reading_font_to_remote": self.reading_font_to_remote,
                "reading_font_to_builtin": self.reading_font_to_builtin,
                "reading_font_install_browses": self.reading_font_install_browses,
                "reading_font_global_isolation_checks": self.reading_font_global_isolation_checks,
                "reading_font_global_isolation_violations": self.reading_font_global_isolation_violations,
                "reading_font_io_calls": self.reading_font_io_calls,
                "reading_font_io_errors": self.reading_font_io_errors,
                "ai_messages_sent": self.ai_messages_sent,
                "ai_replies_ok": self.ai_replies_ok,
                "ai_web_search_sent": self.ai_web_search_sent,
                "ai_errors": self.ai_errors,
                "weather_city_switches": self.weather_city_switches,
                "weather_ui_city_switches": self.weather_ui_city_switches,
                "weather_fetches_ok": self.weather_fetches_ok,
                "weather_fetches_failed": self.weather_fetches_failed,
                "notes_created": self.notes_created,
                "notes_deleted": self.notes_deleted,
                "notes_searches": self.notes_searches,
                "calendar_events_created": self.calendar_events_created,
                "calendar_events_deleted": self.calendar_events_deleted,
                "wifi_reconnects": self.wifi_reconnects,
                "http_ok_count": self.console.http_ok_count,
                "http_fail_count": self.console.http_fail_count,
                "audio_sessions_started": self.audio_sessions_started,
                "audio_bg_checks": self.audio_bg_checks,
                "audio_underrun_total": self.audio_underrun_total,
                "audio_spk_ur_total": self.audio_spk_ur_total,
                "audio_max_gap_ms": self.audio_max_gap_ms,
                "audio_gap100_total": self.audio_gap100_total,
                "audio_bg_drops": self.audio_bg_drops,
                "audio_bg_stalls": self.audio_bg_stalls,
                "chaos_interrupts": self.chaos_interrupts,
                "lock_wake_cycles": self.lock_wake_cycles,
                "pressure_reclaims": self.pressure_reclaims,
                "epd_frames_total": self.epd_frames_total,
                "screenshots_taken": self.screenshots_taken,
            },
            "reading_fonts": {
                "installed": [self.fonts_by_id[fid] for fid in self.font_ids if fid in self.fonts_by_id],
                "current_id": self.current_font_id,
                "current_name": self.fonts_by_id.get(self.current_font_id, {}).get("name", ""),
                "global_system_active_baseline": self.global_font_active_baseline,
            },
            "app_switch_ms": self._app_switch_stats(),
            "memory_trend": mem_delta,
            "uart_critical_counts": self.console.critical_counts,
            "uart_warn_counts": self.console.warn_counts,
            "anomaly_counts": self.anomaly_counts,
            "total_anomalies": len(self.anomalies),
            "recent_anomalies": [
                {k: a[k] for k in ("ts", "elapsed_s", "severity", "category", "detail", "screenshot")}
                for a in self.anomalies[-15:]
            ],
        }
        tmp = self.out_dir / "summary.json.tmp"
        tmp.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        tmp.replace(self.out_dir / "summary.json")

    def recover_if_stuck(self, exc: Exception) -> bool:
        self.record_anomaly("critical", "harness_exception_or_hang", f"{type(exc).__name__}: {exc}")
        # Check if device still answers console
        try:
            self.console.cmd("ui_state", expected=r"ui_state ", timeout=4.0, settle=0.05)
            self.ensure_unlocked()
            self.nav_app("Main", timeout=15.0)
            return True
        except Exception:
            pass
        # Drain any pending crash/assert alerts from UART BEFORE resetting so they are not re-reported on the next cycle
        self.drain_uart_alerts()
        # Attempt hardware soft reset so remaining test hours can still uncover further bugs
        print(f"[{self.port}] Device unresponsive after exception; attempting sftool_soft_reset recovery...", flush=True)
        try:
            self.console.suppress_reboot_until = monotonic() + 15.0
            self.console.close()
            self.drain_uart_alerts()
            sftool_soft_reset(self.port, 1500000)
            sleep(8.0)
            self.console.open()
            for _ in range(10):
                try:
                    if "ui_state" in self.console.cmd("ui_state", expected=r"ui_state ", timeout=3.0, settle=0.05):
                        break
                except TimeoutError:
                    sleep(1.0)
            self.console.watching = True
            self.ensure_unlocked()
            self.nav_app("Main")
            if not self.args.unmuted:
                self.console.cmd("svc sound mute on", timeout=3.0, settle=0.05, require_match=False)
            self.ensure_wifi(sync_ntp=True)
            self.last_music_active = False
            self.take_screenshot("post_recovery")
            return True
        except Exception as rec_exc:
            self.record_anomaly("critical", "unrecoverable_hang", f"Recovery failed: {rec_exc}", capture_shot=False)
            return False

    def run(self) -> int:
        try:
            self.bootstrap()
            if self.profile == "churn-memory":
                weighted = [
                    self.scenario_six_apps_deep,
                    self.scenario_app_switch_and_reclaim,
                    self.scenario_bg_music_torture,
                    self.scenario_interrupt_chaos,
                    self.scenario_books_and_fonts,
                    self.scenario_launcher_and_shell,
                ]
            else:
                weighted = [
                    self.scenario_bg_music_torture,
                    self.scenario_books_and_fonts,
                    self.scenario_six_apps_deep,
                    self.scenario_app_switch_and_reclaim,
                    self.scenario_launcher_and_shell,
                    self.scenario_interrupt_chaos,
                ]

            consecutive_errors = 0
            while monotonic() < self.deadline and (self.args.max_cycles <= 0 or self.cycle < self.args.max_cycles):
                self.cycle += 1
                fn = weighted[(self.cycle - 1) % len(weighted)]
                try:
                    self.log_event("cycle_start", scenario=fn.__name__)
                    fn()
                    self.drain_uart_alerts()
                    consecutive_errors = 0
                except KeyboardInterrupt:
                    self.stop_reason = "interrupted"
                    break
                except Exception as exc:
                    consecutive_errors += 1
                    self.log_event("cycle_exception", scenario=fn.__name__, error=str(exc), tb=traceback.format_exc()[-600:])
                    if not self.recover_if_stuck(exc) or consecutive_errors >= 5:
                        self.stop_reason = f"aborted_after_errors({consecutive_errors})"
                        break
                self.write_summary()
                if self.cycle % 3 == 0 or self.cycle == 1:
                    print(
                        f"[{self.port} t={self.elapsed_s()/60.0:5.1f}m/{self.args.hours*60:.0f}m cyc={self.cycle}] "
                        f"ai={self.ai_replies_ok}/{self.ai_messages_sent} wx={self.weather_fetches_ok}/{self.weather_city_switches} "
                        f"notes={self.notes_created}/{self.notes_deleted} cal={self.calendar_events_created}/{self.calendar_events_deleted} "
                        f"gal={self.gallery_views} turns={self.books_turns} "
                        f"audio_ur={self.audio_underrun_total} spk_ur={self.audio_spk_ur_total} max_gap={self.audio_max_gap_ms}ms "
                        f"bg_drops={self.audio_bg_drops} anomalies={len(self.anomalies)}",
                        flush=True,
                    )

            if self.stop_reason == "running":
                self.stop_reason = "completed"
            # Clean teardown: stop music, restore builtin font 0, KEEP MUTED (silent requirement), final health + screenshot
            try:
                if self.last_music_active:
                    self.stop_music_clean()
                self.ensure_muted()
                self.console.cmd("svc font select 0", timeout=4.0, settle=0.05, require_match=False)
                self.nav_app("Main")
                sleep(1.0)
                self.poll_health("final_teardown", expect_music=False)
                self.take_screenshot("final_state", wait_idle=True)
            except Exception:
                pass
            self.write_summary()
            print(f"[{self.port}] FINISHED ({self.stop_reason}): elapsed={self.elapsed_s():.1f}s cycles={self.cycle} anomalies={len(self.anomalies)}", flush=True)
            return 0 if not any(a["severity"] in ("critical", "error") for a in self.anomalies) else 2
        finally:
            self.console.close()
            self.events_fp.close()
            self.anomalies_fp.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Harsh 5-hour whole-device 8-app stress harness.")
    parser.add_argument("--port", required=True, help="Target serial port (e.g., COM4 or COM21)")
    parser.add_argument("--baud", type=int, default=1_000_000)
    parser.add_argument("--hours", type=float, default=5.0, help="Duration in hours (default: 5.0)")
    parser.add_argument("--profile", choices=["mixed-harsh", "churn-memory"], default="mixed-harsh")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--output", required=True, help="Output directory for logs, summary.json, screenshots")
    parser.add_argument("--unmuted", action="store_true", help="Keep speaker unmuted during stress test")
    parser.add_argument("--wifi-ssid", default=os.environ.get("EPD_SOAK_WIFI_SSID", ""), help="Wi-Fi SSID for live online AI/Weather stress")
    parser.add_argument("--wifi-pass", default=os.environ.get("EPD_SOAK_WIFI_PASS", ""), help="Wi-Fi password (never logged)")
    parser.add_argument("--max-cycles", type=int, default=0, help="Optional cap on total cycles (0 = run full hours)")
    args = parser.parse_args(argv)
    return WholeDeviceSoak(args).run()


if __name__ == "__main__":
    raise SystemExit(main())
