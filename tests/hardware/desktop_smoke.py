"""Single USB-C desktop smoke & performance baseline runner for SF32LB57 DevKit EPD V1.1.

Closed-loop workflow:
  1. Flash candidate TEST_DEBUG=1 firmware with explicit `sftool write_flash --verify`
  2. Passively capture & verify one-way UART TX `epd_boot:` identity banner (dtr=False, rts=False)
  3. Run UI smoke (`tests/hardware/run.py`) collecting per-app switch_ms and refresh stats
  4. Run refresh/power checks (`tests/hardware/refresh_power.py`) collecting clean/idle/touch metrics
  5. Run multi-round app-switch stability loop collecting `mem_state`, `mem_topology`, `epd_stats`, `epd_l8_stats`
  6. Compare all metrics against `tests/hardware/baseline_v1_1.json` and emit summary.json + report.md
"""

import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from time import monotonic, sleep

import serial

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from console import Console, find_port

DEFAULT_BOARD = "sf32lb57-epd-gyd7n6_hcpu"
DEFAULT_FIRMWARE = ROOT / "project" / f"build_{DEFAULT_BOARD}"
DEFAULT_BASELINE = HERE / "baseline_v1_1.json"

BOOT_RE = re.compile(
    r"epd_boot:\s+target=(\S+)\s+variant=(\S+)\s+abi=(\d+)\s+build_id=(\S+)\s+boot_session=(\S+)"
)
READY_RE = r"ui_state locked=0 modal=0 center=0 navigation=0"
PROMPT_RE = r"msh [^\r\n>]*>"
EPD_STATS_RE = r"input_pixels=\d+[^\r\n]*[\r\n]"
MEM_STATE_END_RE = r"mem_resources [^\r\n]*[\r\n]"
MEM_TOPOLOGY_RE = r"mem_topology heaps=(\d+)"
EPD_L8_RE = r"epd_l8 [^\r\n]*[\r\n]"


def find_sftool():
    found = shutil.which("sftool")
    if found:
        return found
    base = Path.home() / ".sifli/tools/sftool"
    if base.is_dir():
        for exe in sorted(base.rglob("sftool.exe" if os.name == "nt" else "sftool"), reverse=True):
            if exe.is_file():
                return str(exe)
    raise FileNotFoundError("sftool not found on PATH or ~/.sifli/tools/sftool; activate SiFli-SDK/export.ps1")


def parse_kv_line(text):
    out = {}
    for key, value in re.findall(r"\b([a-zA-Z_]\w*)=([^\s\r\n]+)", text):
        if re.fullmatch(r"-?\d+", value):
            out[key] = int(value)
        else:
            out[key] = value
    return out


def flash_firmware(firmware_dir, port, baud, preserve_data, log_path):
    param_file = firmware_dir / "sftool_param.json"
    if not param_file.is_file():
        raise FileNotFoundError(f"Missing {param_file}")
    cfg = json.loads(param_file.read_text(encoding="utf-8"))
    chip = cfg.get("chip", "SF32LB57")
    memory = str(cfg.get("memory", "nor")).lower()
    files = cfg.get("write_flash", {}).get("files", [])
    if not files:
        raise ValueError(f"No write_flash.files entries in {param_file}")

    specs = []
    skipped = []
    for entry in files:
        rel = str(entry["path"])
        if preserve_data and "fs_root" in rel.replace("\\", "/"):
            skipped.append(rel)
            continue
        resolved = (firmware_dir / rel).resolve()
        if not resolved.is_file():
            raise FileNotFoundError(f"Flash image missing: {resolved}")
        specs.append(f"{resolved}@{entry['address']}")

    sftool = find_sftool()
    cmd = [sftool, "-p", port, "-b", str(baud), "-c", chip, "-m", memory, "write_flash", "--verify", *specs]
    start = monotonic()
    with log_path.open("wb") as log:
        log.write(("COMMAND: " + subprocess.list2cmdline(cmd) + "\n").encode("utf-8"))
        log.flush()
        proc = subprocess.run(cmd, cwd=firmware_dir, stdout=log, stderr=subprocess.STDOUT, timeout=300)
    seconds = round(monotonic() - start, 3)
    if proc.returncode != 0:
        raise RuntimeError(f"sftool write_flash --verify failed (exit {proc.returncode}); see {log_path}")
    return {
        "verified": True,
        "chip": chip,
        "memory": memory,
        "files_flashed": len(specs),
        "skipped": skipped,
        "seconds": seconds,
        "log": log_path.name,
    }


def sftool_soft_reset(port, baud, chip="SF32LB57", memory="nor", log_path=None):
    """Trigger a clean hardware reset via sftool (works even from DEEP sleep or RELEASE_SLIM)."""
    sftool = find_sftool()
    with tempfile.TemporaryDirectory(prefix="epd-reset-") as tmp:
        probe = Path(tmp) / "probe.bin"
        cmd = [
            sftool, "-p", port, "-b", str(baud), "-c", chip, "-m", memory,
            "--before", "default_reset", "--after", "soft_reset",
            "read_flash", f"{probe}@0x12000000:4",
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        if log_path is not None:
            with log_path.open("ab") as log:
                log.write(f"\n>>> [desktop_smoke] sftool_soft_reset exit={res.returncode}\n".encode("utf-8"))
                if res.stdout:
                    log.write(res.stdout.encode("utf-8", errors="replace"))
                if res.stderr:
                    log.write(res.stderr.encode("utf-8", errors="replace"))
        if res.returncode != 0:
            raise RuntimeError(f"sftool soft reset failed (exit {res.returncode}): {res.stderr or res.stdout}")


def capture_boot_banner(port, baud, log_path, *, passive_timeout=15.0, trigger_reboot=False,
                        allow_reboot_fallback=True, chip="SF32LB57", memory="nor"):
    """Passively capture one-way UART TX `epd_boot:` line without toggling DTR/RTS."""
    def listen_port(seconds, send_cmd=None, mode_note=None):
        ser = serial.Serial(baudrate=baud, timeout=0.05, write_timeout=1)
        ser.port = port
        ser.dtr = False
        ser.rts = False
        ser.open()
        try:
            with log_path.open("ab") as log:
                if mode_note:
                    log.write(mode_note.encode("utf-8"))
                    log.flush()
                if send_cmd:
                    ser.write(send_cmd)
                    ser.flush()
                deadline = monotonic() + seconds
                buf = bytearray()
                while monotonic() < deadline:
                    chunk = ser.read(ser.in_waiting or 1)
                    if chunk:
                        log.write(chunk)
                        log.flush()
                        buf.extend(chunk)
                        decoded = buf.decode("utf-8", errors="replace")
                        m = BOOT_RE.search(decoded)
                        if m:
                            return m
        finally:
            ser.close()
        return None

    log_path.write_bytes(b"")
    match = None
    mode = "passive"
    if trigger_reboot:
        mode = "reboot"
        match = listen_port(min(6.0, passive_timeout), send_cmd=b"\rreboot\r")
        if match is None:
            mode = "sftool_reset"
            sftool_soft_reset(port, baud, chip=chip, memory=memory, log_path=log_path)
            match = listen_port(passive_timeout)
    else:
        match = listen_port(passive_timeout)
        if match is None and allow_reboot_fallback:
            mode = "reboot_fallback"
            match = listen_port(
                min(6.0, passive_timeout),
                send_cmd=b"\rreboot\r",
                mode_note="\n>>> [desktop_smoke] epd_boot not seen passively; requesting reboot\n",
            )
        if match is None and allow_reboot_fallback:
            mode = "sftool_reset_fallback"
            sftool_soft_reset(port, baud, chip=chip, memory=memory, log_path=log_path)
            match = listen_port(passive_timeout)

    if match is None:
        raise TimeoutError(f"Timed out waiting for epd_boot banner on {port}; see {log_path}")
    return {
        "capture_mode": mode,
        "target": match.group(1),
        "variant": match.group(2),
        "abi": int(match.group(3)),
        "build_id": match.group(4),
        "boot_session": match.group(5),
        "log": log_path.name,
    }


def verify_boot_identity(banner, profile, expected_variant):
    errors = []
    expected_target = profile.get("board", DEFAULT_BOARD)
    expected_build = profile.get("build_id", "")
    if banner["target"] != expected_target:
        errors.append(f"target mismatch: got {banner['target']}, expected {expected_target}")
    if banner["abi"] != 2:
        errors.append(f"abi mismatch: got {banner['abi']}, expected 2")
    if expected_variant and banner["variant"] != expected_variant:
        errors.append(f"variant mismatch: got {banner['variant']}, expected {expected_variant}")
    if expected_build and banner["build_id"] != expected_build:
        errors.append(f"build_id mismatch: got {banner['build_id']}, expected {expected_build}")
    banner["expected_target"] = expected_target
    banner["expected_variant"] = expected_variant
    banner["expected_build_id"] = expected_build
    banner["verified"] = not errors
    if errors:
        banner["errors"] = errors
        raise AssertionError("; ".join(errors))
    return banner


def run_child_script(script_path, args, log_path, timeout=300):
    cmd = [sys.executable, "-u", str(script_path), *args]
    start = monotonic()
    with log_path.open("wb") as log:
        proc = subprocess.run(cmd, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
    return proc.returncode, round(monotonic() - start, 3)


def query_mem_state(dut):
    reply = dut.command("mem_state", MEM_STATE_END_RE, timeout=8, settle=0.15)
    summary = {}
    heaps = {}
    resources = {}
    for line in reply.splitlines():
        line = line.strip()
        if line.startswith("mem_state "):
            summary = parse_kv_line(line)
        elif line.startswith("mem_heap "):
            kv = parse_kv_line(line)
            if "name" in kv:
                heaps[str(kv["name"])] = kv
        elif line.startswith("mem_resources "):
            resources = parse_kv_line(line)
    return {"summary": summary, "heaps": heaps, "resources": resources}


def query_mem_topology(dut):
    """Opportunistically query mem_topology (compiled when INPUT_TEST=1)."""
    try:
        reply = dut.command("mem_topology", MEM_TOPOLOGY_RE, timeout=3, settle=0.25)
    except TimeoutError:
        return {"available": False, "header": {}, "heaps": {}}
    header = {}
    heaps = {}
    for line in reply.splitlines():
        line = line.strip()
        if line.startswith("mem_topology "):
            header = parse_kv_line(line)
        elif line.startswith("topology "):
            kv = parse_kv_line(line)
            if "name" in kv:
                heaps[str(kv["name"])] = kv
    return {"available": bool(heaps), "header": header, "heaps": heaps}


def query_epd_stats(dut):
    reply = dut.command("epd_stats", EPD_STATS_RE, timeout=6, settle=0.1)
    out = {}
    for line in reply.splitlines():
        line = line.strip()
        if line.startswith("epd_stats "):
            out.update(parse_kv_line(line))
    return out


def query_epd_l8_stats(dut):
    try:
        reply = dut.command("epd_l8_stats", EPD_L8_RE, timeout=4, settle=0.1)
        for line in reply.splitlines():
            line = line.strip()
            if line.startswith("epd_l8 "):
                return parse_kv_line(line)
        return {}
    except TimeoutError:
        return {}


def ensure_home(dut):
    dut.command("nav_app Main", PROMPT_RE, timeout=10, settle=0.25)
    dut.command("ui_state", READY_RE, timeout=15, settle=0.15)


def collect_memory_stability(port, baud, rounds, log_path):
    apps = ("settings", "books", "gallery")
    with log_path.open("wb") as log, Console(port, baud, log) as dut:
        # Ensure shell and UI are settled
        dut.command("ui_state", READY_RE, timeout=15, settle=0.15)
        ensure_home(dut)
        sleep(0.5)

        initial_mem = query_mem_state(dut)
        initial_topo = query_mem_topology(dut)
        initial_epd = query_epd_stats(dut)
        initial_l8 = query_epd_l8_stats(dut)

        round_records = []
        for idx in range(rounds):
            switches = {}
            for app in apps:
                pattern = rf"switch app={app} complete ms=(\d+)"
                reply = dut.command(f"nav_app {app}", pattern, timeout=30, settle=0.15)
                m = re.search(pattern, reply)
                switches[app] = int(m.group(1))
                sleep(0.3)
                ensure_home(dut)
                sleep(0.25)
            sleep(0.5)
            mem = query_mem_state(dut)
            topo = query_mem_topology(dut)
            epd = query_epd_stats(dut)
            round_records.append({
                "round": idx + 1,
                "switch_ms": switches,
                "mem_state": mem,
                "mem_topology": topo,
                "epd_stats": epd,
            })

        final_mem = round_records[-1]["mem_state"] if round_records else initial_mem
        final_topo = round_records[-1]["mem_topology"] if round_records else initial_topo
        final_epd = round_records[-1]["epd_stats"] if round_records else initial_epd
        final_l8 = query_epd_l8_stats(dut)

    # Compute net deltas from mem_state (always present on TEST_DEBUG=1), enriched with mem_topology if available
    warm_mem = round_records[0]["mem_state"] if round_records else initial_mem
    warm_topo = round_records[0]["mem_topology"] if round_records else initial_topo
    topo_available = bool(final_topo.get("available"))
    heap_deltas = {}
    all_topo_valid = True

    if topo_available:
        for name, f_heap in final_topo["heaps"].items():
            if f_heap.get("valid", 0) != 1:
                all_topo_valid = False
            i_avail = initial_topo["heaps"].get(name, {}).get("available", f_heap.get("available", 0))
            w_avail = warm_topo["heaps"].get(name, {}).get("available", f_heap.get("available", 0))
            f_avail = f_heap.get("available", 0)
            heap_deltas[name] = {
                "source": "mem_topology",
                "initial_available": i_avail,
                "warm_available": w_avail,
                "final_available": f_avail,
                "total_net_used_delta": i_avail - f_avail,
                "steady_net_used_delta": w_avail - f_avail,
                "final_largest_block": f_heap.get("largest", 0),
                "final_free_blocks": f_heap.get("free_blocks", 0),
                "valid": f_heap.get("valid", 0) == 1,
            }
    else:
        for name, f_heap in final_mem["heaps"].items():
            i_h = initial_mem["heaps"].get(name, f_heap)
            w_h = warm_mem["heaps"].get(name, f_heap)
            i_free = i_h.get("free", 0)
            w_free = w_h.get("free", 0)
            f_free = f_heap.get("free", 0)
            heap_deltas[name] = {
                "source": "mem_state",
                "capacity": f_heap.get("capacity", 0),
                "initial_available": i_free,
                "warm_available": w_free,
                "final_available": f_free,
                "total_net_used_delta": i_free - f_free,
                "steady_net_used_delta": w_free - f_free,
                "final_active_bytes": f_heap.get("active", 0),
                "final_reclaim_bytes": f_heap.get("reclaim", 0),
                "final_blocks": f_heap.get("blocks", 0),
                "valid": True,
            }

    median_switch_ms = {}
    for app in apps:
        vals = [r["switch_ms"][app] for r in round_records if app in r["switch_ms"]]
        if vals:
            median_switch_ms[app] = round(statistics.median(vals), 1)

    return {
        "rounds": rounds,
        "median_switch_ms": median_switch_ms,
        "protocol_errors": final_mem["summary"].get("errors", 0),
        "epd_completed_delta": final_epd.get("completed", 0) - initial_epd.get("completed", 0),
        "epd_errors_total": final_epd.get("errors", 0),
        "epd_errors_delta": final_epd.get("errors", 0) - initial_epd.get("errors", 0),
        "all_topology_valid": all_topo_valid,
        "heaps": heap_deltas,
        "l8_before": initial_l8,
        "l8_after": final_l8,
        "log": log_path.name,
    }


def extract_metrics(ui_results, power_results, mem_stability):
    metrics = {"switch_ms": {}, "console_idle_max_reply_ms": 0.0}
    for item in ui_results:
        case = item.get("case")
        details = item.get("details")
        if case == "console-idle" and isinstance(details, list) and details:
            metrics["console_idle_max_reply_ms"] = max(float(d.get("reply_ms", 0)) for d in details)
        elif case in ("settings", "books", "gallery") and isinstance(details, dict):
            metrics["switch_ms"][case] = int(details.get("switch_ms", 0))

    # Merge steady-state median switch_ms for stability reference
    metrics["steady_switch_ms"] = mem_stability.get("median_switch_ms", {})

    clean = power_results.get("clean", {}).get("details", [])
    if isinstance(clean, list) and clean:
        powerons = [int(c["poweron_ms"]) for c in clean if "poweron_ms" in c]
        poweroffs = [int(c["poweroff_ms"]) for c in clean if "poweroff_ms" in c]
        elapsed = [int(c["elapsed_ms"]) for c in clean if "elapsed_ms" in c]
        metrics["clean_refresh"] = {
            "samples": len(clean),
            "frame_count": clean[-1].get("frame_count"),
            "elapsed_ms_median": round(statistics.median(elapsed), 1) if elapsed else None,
            "poweron_ms_max": max(powerons) if powerons else None,
            "poweroff_ms_median": round(statistics.median(poweroffs), 1) if poweroffs else None,
            "poweroff_ms_max": max(poweroffs) if poweroffs else None,
            "errors": clean[-1].get("errors", 0),
        }

    idle = power_results.get("idle", {}).get("details", {})
    if isinstance(idle, dict) and idle:
        bat_before = idle.get("battery_before", {})
        bat_after = idle.get("battery_after", {})
        metrics["idle_power"] = {
            "sleep_mode": idle.get("sleep_mode"),
            "links_up": idle.get("network", {}).get("links_up", 0),
            "cyclic_timers": idle.get("network", {}).get("cyclic_timers", 0),
            "battery_status_samples_delta": (
                bat_after.get("status_samples", 0) - bat_before.get("status_samples", 0)
            ),
        }

    metrics["memory"] = {
        "protocol_errors": mem_stability.get("protocol_errors", 0),
        "all_topology_valid": mem_stability.get("all_topology_valid", False),
        "heaps": mem_stability.get("heaps", {}),
    }
    metrics["epd_errors_total"] = max(
        mem_stability.get("epd_errors_total", 0),
        metrics.get("clean_refresh", {}).get("errors", 0),
    )
    return metrics


def build_baseline_document(metrics, banner):
    switch_limits = {}
    for app, ms in metrics.get("switch_ms", {}).items():
        # Allow +35% or +400 ms headroom over measured V1.1 baseline
        switch_limits[app] = {"baseline_ms": ms, "max_ms": max(int(ms * 1.35), ms + 400)}

    heap_limits = {}
    for name, info in metrics.get("memory", {}).get("heaps", {}).items():
        avail = info.get("final_available", 0)
        steady_drift = abs(info.get("steady_net_used_delta", 0))
        entry = {
            "baseline_available": avail,
            "min_available": int(avail * 0.80),
            "max_steady_drift_bytes": max(16384, steady_drift * 2),
        }
        if "final_largest_block" in info:
            largest = info["final_largest_block"]
            entry["baseline_largest_block"] = largest
            entry["min_largest_block"] = int(largest * 0.75)
        heap_limits[name] = entry

    clean = metrics.get("clean_refresh", {})
    return {
        "schema_version": 1,
        "board": banner.get("target", DEFAULT_BOARD),
        "recorded_at": datetime.now().isoformat(timespec="seconds"),
        "recorded_build_id": banner.get("build_id", ""),
        "recorded_variant": banner.get("variant", ""),
        "thresholds": {
            "epd_errors_max": 0,
            "mem_protocol_errors_max": 0,
            "net_cyclic_timers_offline_max": 0,
            "battery_status_samples_6s_max": 2,
            "clean_poweron_ms_max": 230,
            "clean_poweroff_ms_max": 230,
            "clean_frame_count_min": 45,
            "clean_frame_count_max": 85,
            "clean_elapsed_ms_max": max(
                1600, int((clean.get("elapsed_ms_median") or 1100) * 1.35)
            ),
            "console_idle_max_reply_ms": max(500.0, round(metrics.get("console_idle_max_reply_ms", 0) * 2.0, 1)),
            "switch_ms": switch_limits,
            "heaps": heap_limits,
        },
        "measured_snapshot": {
            "switch_ms": metrics.get("switch_ms", {}),
            "steady_switch_ms": metrics.get("steady_switch_ms", {}),
            "clean_refresh": clean,
            "idle_power": metrics.get("idle_power", {}),
        },
    }


def compare_against_baseline(metrics, baseline):
    checks = []
    th = baseline.get("thresholds", {})

    def record(name, measured, limit, ok):
        checks.append({"metric": name, "measured": measured, "limit": limit, "status": "pass" if ok else "fail"})

    record("epd_errors_total", metrics.get("epd_errors_total", 0),
           f"<= {th.get('epd_errors_max', 0)}",
           metrics.get("epd_errors_total", 0) <= th.get("epd_errors_max", 0))
    record("mem_protocol_errors", metrics.get("memory", {}).get("protocol_errors", 0),
           f"<= {th.get('mem_protocol_errors_max', 0)}",
           metrics.get("memory", {}).get("protocol_errors", 0) <= th.get("mem_protocol_errors_max", 0))
    record("mem_topology_valid", metrics.get("memory", {}).get("all_topology_valid", False),
           "== True", bool(metrics.get("memory", {}).get("all_topology_valid", False)))

    idle = metrics.get("idle_power", {})
    if idle and not idle.get("links_up"):
        record("net_cyclic_timers_offline", idle.get("cyclic_timers", 0),
               f"<= {th.get('net_cyclic_timers_offline_max', 0)}",
               idle.get("cyclic_timers", 0) <= th.get("net_cyclic_timers_offline_max", 0))
    if idle:
        record("battery_status_samples_6s", idle.get("battery_status_samples_delta", 0),
               f"<= {th.get('battery_status_samples_6s_max', 2)}",
               idle.get("battery_status_samples_delta", 0) <= th.get("battery_status_samples_6s_max", 2))

    clean = metrics.get("clean_refresh", {})
    if clean:
        p_on = clean.get("poweron_ms_max")
        if p_on is not None:
            hi = th.get("clean_poweron_ms_max", 230)
            record("clean_poweron_ms_max", p_on, f"< {hi}", p_on < hi)
        p_off = clean.get("poweroff_ms_max")
        if p_off is not None:
            hi = th.get("clean_poweroff_ms_max", 230)
            record("clean_poweroff_ms_max", p_off, f"< {hi}", p_off < hi)
        if clean.get("frame_count") is not None:
            lo = th.get("clean_frame_count_min", 45)
            hi = th.get("clean_frame_count_max", 85)
            record("clean_frame_count", clean["frame_count"], f"[{lo}, {hi}]", lo <= clean["frame_count"] <= hi)
        if clean.get("elapsed_ms_median") is not None:
            hi = th.get("clean_elapsed_ms_max", 1600)
            record("clean_elapsed_ms_median", clean["elapsed_ms_median"], f"<= {hi}", clean["elapsed_ms_median"] <= hi)

    if "console_idle_max_reply_ms" in metrics and "console_idle_max_reply_ms" in th:
        val = metrics["console_idle_max_reply_ms"]
        hi = th["console_idle_max_reply_ms"]
        record("console_idle_max_reply_ms", val, f"<= {hi}", val <= hi)

    for app, lim in th.get("switch_ms", {}).items():
        if app in metrics.get("switch_ms", {}):
            val = metrics["switch_ms"][app]
            record(f"switch_ms.{app}", val, f"<= {lim['max_ms']} (base {lim['baseline_ms']})", val <= lim["max_ms"])

    for heap_name, lim in th.get("heaps", {}).items():
        h = metrics.get("memory", {}).get("heaps", {}).get(heap_name)
        if not h:
            continue
        drift = h.get("steady_net_used_delta", 0)
        record(f"heap.{heap_name}.steady_drift_B", drift,
               f"<= {lim['max_steady_drift_bytes']}",
               drift <= lim["max_steady_drift_bytes"])
        if "min_available" in lim:
            avail = h.get("final_available", 0)
            record(f"heap.{heap_name}.available_B", avail,
                   f">= {lim['min_available']} (base {lim['baseline_available']})",
                   avail >= lim["min_available"])
        if "min_largest_block" in lim and "final_largest_block" in h:
            largest = h["final_largest_block"]
            record(f"heap.{heap_name}.largest_block_B", largest,
                   f">= {lim['min_largest_block']} (base {lim['baseline_largest_block']})",
                   largest >= lim["min_largest_block"])

    return checks


def render_markdown_report(summary):
    lines = [
        "# V1.1 Single USB-C Desktop Smoke & Baseline Report",
        "",
        f"- **Generated**: `{summary['generated_at']}`",
        f"- **Port / Baud**: `{summary['port']}` @ `{summary['baud']}`",
        f"- **Firmware**: `{summary['firmware']}`",
        f"- **Overall**: **{'PASS' if summary['passed'] else 'FAIL'}** ({summary['total_seconds']:.1f} s)",
        "",
    ]
    boot = summary.get("boot") or {}
    if boot:
        lines += [
            "## Boot Identity (`epd_boot:`)",
            "",
            f"- `target`: `{boot.get('target')}`",
            f"- `variant`: `{boot.get('variant')}`",
            f"- `abi`: `{boot.get('abi')}`",
            f"- `build_id`: `{boot.get('build_id')}`",
            f"- `boot_session`: `{boot.get('boot_session')}` ({boot.get('capture_mode')})",
            "",
        ]
    checks = summary.get("baseline_checks") or []
    if checks:
        lines += [
            "## Baseline Comparison",
            "",
            "| Metric | Measured | Limit | Status |",
            "| --- | --- | --- | --- |",
        ]
        for c in checks:
            lines.append(f"| `{c['metric']}` | `{c['measured']}` | `{c['limit']}` | **{c['status'].upper()}** |")
        lines.append("")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", help="Serial port (e.g. COM9)")
    parser.add_argument("--usb-serial")
    parser.add_argument("--usb-location")
    parser.add_argument("--baud", type=int, default=1_000_000)
    parser.add_argument("--firmware", type=Path, default=DEFAULT_FIRMWARE)
    parser.add_argument("--expected-variant", default="debug")
    parser.add_argument("--skip-flash", action="store_true")
    parser.add_argument("--preserve-data", action="store_true", help="Skip fs_root.bin during flash")
    parser.add_argument("--reboot", action="store_true", help="Send reboot before capturing epd_boot when --skip-flash")
    parser.add_argument("--boot-timeout", type=float, default=18.0)
    parser.add_argument("--samples", type=int, default=2, help="Clean refresh samples for refresh_power.py")
    parser.add_argument("--switch-rounds", type=int, default=3, help="App switch stability rounds")
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--update-baseline", action="store_true", help="Write measured metrics to --baseline")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()

    if not args.port and not (args.usb_serial or args.usb_location):
        parser.error("Specify --port (e.g. --port COM9) or --usb-serial / --usb-location")

    port = find_port(args.port, args.usb_serial, args.usb_location)
    firmware_dir = args.firmware.resolve()
    profile_path = firmware_dir / "app-profile.json"
    profile = json.loads(profile_path.read_text(encoding="utf-8")) if profile_path.is_file() else {}

    output = args.output or ROOT / "outputs" / "hardware-tests" / datetime.now().strftime("desktop-smoke-%Y%m%d-%H%M%S")
    output.mkdir(parents=True, exist_ok=True)
    started = monotonic()

    summary = {
        "schema_version": 1,
        "generated_at": datetime.now().isoformat(timespec="seconds"),
        "port": port,
        "baud": args.baud,
        "firmware": str(firmware_dir),
        "stages": {},
        "passed": False,
    }

    try:
        # 1. Verified flash
        if not args.skip_flash:
            print(f"[1/5] Flashing with --verify -> {port} ...", flush=True)
            flash_info = flash_firmware(firmware_dir, port, args.baud, args.preserve_data, output / "flash.log")
            summary["flash"] = flash_info
            summary["stages"]["flash"] = "pass"
            print(f"      PASS flashed {flash_info['files_flashed']} images in {flash_info['seconds']:.1f} s", flush=True)
        else:
            summary["stages"]["flash"] = "skipped"

        # 2. Capture & verify epd_boot identity line
        print(f"[2/5] Capturing epd_boot identity on {port} (dtr=False, rts=False) ...", flush=True)
        banner = capture_boot_banner(
            port, args.baud, output / "boot.log",
            passive_timeout=args.boot_timeout,
            trigger_reboot=(args.skip_flash and args.reboot),
            allow_reboot_fallback=True,
        )
        verify_boot_identity(banner, profile, args.expected_variant)
        summary["boot"] = banner
        summary["stages"]["boot_identity"] = "pass"
        print(f"      PASS epd_boot target={banner['target']} variant={banner['variant']} "
              f"build_id={banner['build_id'][:12]}... session={banner['boot_session']} ({banner['capture_mode']})",
              flush=True)

        # 3. UI smoke (tests/hardware/run.py)
        print("[3/5] Running tests/hardware/run.py (UI smoke) ...", flush=True)
        ui_dir = output / "ui-smoke"
        ui_rc, ui_s = run_child_script(
            HERE / "run.py",
            ["--port", port, "--baud", str(args.baud), "--output", str(ui_dir)],
            output / "ui-smoke.log",
            timeout=240,
        )
        ui_results = json.loads((ui_dir / "results.json").read_text(encoding="utf-8")) if (ui_dir / "results.json").is_file() else []
        summary["ui_smoke"] = {"exit_code": ui_rc, "seconds": ui_s, "cases": ui_results}
        summary["stages"]["ui_smoke"] = "pass" if ui_rc == 0 else "fail"
        print(f"      {'PASS' if ui_rc == 0 else 'FAIL'} ui-smoke ({ui_s:.1f} s)", flush=True)

        # 4. Multi-round switch stability + memory & L8 telemetry (while unlocked on Home)
        print(f"[4/5] Running {args.switch_rounds}-round memory/L8 stability probe ...", flush=True)
        mem_info = collect_memory_stability(port, args.baud, args.switch_rounds, output / "memory-stability.log")
        summary["memory_stability"] = mem_info
        mem_ok = (mem_info["protocol_errors"] == 0 and mem_info["epd_errors_total"] == 0
                  and mem_info["all_topology_valid"])
        summary["stages"]["memory_stability"] = "pass" if mem_ok else "fail"
        print(f"      {'PASS' if mem_ok else 'FAIL'} memory-stability "
              f"(epd_errors={mem_info['epd_errors_total']}, mem_errors={mem_info['protocol_errors']})",
              flush=True)

        # 5. Refresh & idle power telemetry (tests/hardware/refresh_power.py; exercises sleep/lock)
        print("[5/5] Running tests/hardware/refresh_power.py (clean/idle/touch) ...", flush=True)
        pwr_dir = output / "refresh-power"
        pwr_rc, pwr_s = run_child_script(
            HERE / "refresh_power.py",
            ["--port", port, "--baud", str(args.baud), "--case", "clean", "--case", "idle", "--case", "touch",
             "--samples", str(args.samples), "--expect-single-cycle", "--output", str(pwr_dir)],
            output / "refresh-power.log",
            timeout=240,
        )
        pwr_results = json.loads((pwr_dir / "results.json").read_text(encoding="utf-8")) if (pwr_dir / "results.json").is_file() else {}
        summary["refresh_power"] = {"exit_code": pwr_rc, "seconds": pwr_s, "cases": pwr_results}
        summary["stages"]["refresh_power"] = "pass" if pwr_rc == 0 else "fail"
        print(f"      {'PASS' if pwr_rc == 0 else 'FAIL'} refresh-power ({pwr_s:.1f} s)", flush=True)

        # 6. Metrics extraction & baseline comparison / update
        metrics = extract_metrics(ui_results, pwr_results, mem_info)
        summary["metrics"] = metrics

        hard_ok = (ui_rc == 0 and pwr_rc == 0 and mem_ok and banner["verified"])
        if args.update_baseline:
            if not hard_ok:
                raise RuntimeError("Refusing to update baseline because one or more hard stages failed")
            doc = build_baseline_document(metrics, banner)
            args.baseline.parent.mkdir(parents=True, exist_ok=True)
            args.baseline.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            print(f"Updated baseline: {args.baseline}", flush=True)

        if args.baseline.is_file():
            baseline_doc = json.loads(args.baseline.read_text(encoding="utf-8"))
            checks = compare_against_baseline(metrics, baseline_doc)
            summary["baseline_file"] = str(args.baseline)
            summary["baseline_checks"] = checks
            baseline_ok = all(c["status"] == "pass" for c in checks)
            summary["stages"]["baseline"] = "pass" if baseline_ok else "fail"
        else:
            checks = []
            baseline_ok = True
            summary["stages"]["baseline"] = "no-baseline"

        summary["passed"] = hard_ok and baseline_ok
    except Exception as err:
        summary["error"] = str(err)
        print(f"ERROR: {err}", file=sys.stderr, flush=True)

    summary["total_seconds"] = round(monotonic() - started, 3)
    (output / "summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (output / "report.md").write_text(render_markdown_report(summary), encoding="utf-8")

    print("-" * 72)
    print(f"DESKTOP SMOKE: {'PASS' if summary['passed'] else 'FAIL'} ({summary['total_seconds']:.1f} s)")
    print(f"OUTPUT       : {output}")
    for c in summary.get("baseline_checks", []):
        print(f"  {c['status'].upper():<5} {c['metric']:<34} measured={c['measured']}  limit={c['limit']}")
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
