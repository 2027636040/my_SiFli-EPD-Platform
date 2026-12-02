"""Strict open-loop 500ms rapid page-turn stress test & fluency benchmark for SF32LB57 EPD.

Fires page turns on a strict wall-clock cadence (default 500ms, plus optional
reverse turns and 300ms sub-scan abuse bursts) WITHOUT waiting for the previous
turn or EPD scan to complete.

Measures:
  - commit_ratio_pct: commits / presses (target >= 95-100%)
  - max_unresponsive_gap_ms: worst blank freeze gap while pressing (target <= 1000ms)
  - prepared_hit_pct: fraction of turns hitting prepared=1 (target >= 95% steady state)
  - max_turn_value / runaway_reqs_gt2: detects turn_delta cancellation death spiral
  - frame_drops & frame_reclaims: detects cancelled renders & forward-frame eviction
  - Exact per-stage timings (r2r, commit_total, panel_ms, resources_ms, raster_ms, near_detail)
  - Full fatal firmware monitoring (crash/assert/reboot, font/layout OOM, reader failure,
    page_error, EPD errors, memory leaks).
"""

import argparse
from datetime import datetime
import json
from pathlib import Path
import random
import re
import sys
from time import monotonic, sleep

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from reader_soak import (  # noqa: E402
    LiveConsole,
    ReaderSoakRunner,
    SoakFailure,
    parse_epd_stats,
)

REQ_VALUE_RE = re.compile(
    r"reader request session=(\d+) intent=(\d+) kind=(\d+) value=(-?\d+) tick=(\d+) enqueue_ms=(\d+)"
)
FRAME_DROP_RE = re.compile(
    r"reader frame_drop session=(\d+) intent=(\d+) from=(\d+) page=(\d+).*?age_ms=(\d+).*?cancelled=(\d+)"
)
FRAME_RECLAIM_RE = re.compile(
    r"reader frame_reclaim session=(\d+) intent=(\d+) cause=(\S+) victim=\S+:(\d+).*?victim_d=(\d+).*?request_d=(\d+)"
)
MEM_PRESSURE_RE = re.compile(r"mem pressure gen=(\d+)")
READY_EXT_RE = re.compile(
    r"reader ready session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) tick=(\d+) "
    r"runs=(\d+) text_bytes=(\d+) images=(\d+) source=(\S+) prepared=(\d+)"
)
COMMIT_EXT_RE = re.compile(
    r"reader commit session=(\d+) intent=(\d+) request_to_ready_ms=(\d+) "
    r"ready_to_ui_ms=(\d+) bind_ms=(\d+) draw_wait_ms=(\d+) total_ms=(\d+)"
)
PANEL_EXT_RE = re.compile(
    r"books panel page=(\d+) commit_to_idle_ms=(\d+)"
)
FRAME_EXT_RE = re.compile(
    r"reader frame session=(\d+) intent=(\d+) required=(\d+) source=(\S+) "
    r"resources_ms=(\d+) raster_ms=(\d+) bytes=(\d+)"
)
NEAR_EXT_RE = re.compile(
    r"reader near_detail session=(\d+) intent=(\d+) page=(\d+) chapter=(\d+) end=(\S+) "
    r"start=\S+ cursor=\S+ total_ms=(\d+) read_ms=(\d+) metric_ms=(\d+) layout_ms=(\d+) "
    r"record_wait_ms=(\d+) glyph_wait_ms=(\d+) service_ms=(\d+) calls=(\d+) done=(\d+)"
)


class RapidConsole(LiveConsole):
    """Extends LiveConsole with high-resolution burst telemetry capture."""

    def __init__(self, port, baud, log_path, on_event):
        super().__init__(port, baud, log_path, on_event)
        self.burst_events = []
        self.burst_recording = False

    def start_burst_capture(self):
        with self._lock:
            self.burst_events = []
            self.burst_recording = True

    def stop_burst_capture(self):
        with self._lock:
            self.burst_recording = False
            return list(self.burst_events)

    def _rec_burst(self, kind, data):
        with self._lock:
            if self.burst_recording:
                self.burst_events.append({"ts": monotonic(), "kind": kind, **data})

    def _inspect_line(self, line):
        super()._inspect_line(line)
        m = REQ_VALUE_RE.search(line)
        if m:
            self._rec_burst("request", {
                "session": int(m.group(1)),
                "intent": int(m.group(2)),
                "kind_id": int(m.group(3)),
                "value": int(m.group(4)),
                "enqueue_ms": int(m.group(6)),
            })
            return
        m = READY_EXT_RE.search(line)
        if m:
            self._rec_burst("ready", {
                "session": int(m.group(1)),
                "intent": int(m.group(2)),
                "r2r_ms": int(m.group(3)),
                "images": int(m.group(7)),
                "source": m.group(8),
                "prepared": int(m.group(9)),
            })
            return
        m = COMMIT_EXT_RE.search(line)
        if m:
            self._rec_burst("commit", {
                "session": int(m.group(1)),
                "intent": int(m.group(2)),
                "r2r_ms": int(m.group(3)),
                "ready_to_ui_ms": int(m.group(4)),
                "bind_ms": int(m.group(5)),
                "draw_wait_ms": int(m.group(6)),
                "total_ms": int(m.group(7)),
            })
            return
        m = PANEL_EXT_RE.search(line)
        if m:
            self._rec_burst("panel", {
                "page": int(m.group(1)),
                "panel_ms": int(m.group(2)),
            })
            return
        m = FRAME_EXT_RE.search(line)
        if m:
            self._rec_burst("frame", {
                "session": int(m.group(1)),
                "intent": int(m.group(2)),
                "required": int(m.group(3)),
                "source": m.group(4),
                "resources_ms": int(m.group(5)),
                "raster_ms": int(m.group(6)),
            })
            return
        m = NEAR_EXT_RE.search(line)
        if m:
            self._rec_burst("near_detail", {
                "page": int(m.group(3)),
                "chapter": int(m.group(4)),
                "end": m.group(5),
                "total_ms": int(m.group(6)),
                "read_ms": int(m.group(7)),
                "metric_ms": int(m.group(8)),
                "layout_ms": int(m.group(9)),
                "record_wait_ms": int(m.group(10)),
                "glyph_wait_ms": int(m.group(11)),
                "service_ms": int(m.group(12)),
                "calls": int(m.group(13)),
                "done": int(m.group(14)),
            })
            return
        m = FRAME_DROP_RE.search(line)
        if m:
            self._rec_burst("frame_drop", {
                "intent": int(m.group(2)),
                "from_intent": int(m.group(3)),
                "page": int(m.group(4)),
                "age_ms": int(m.group(5)),
                "cancelled": int(m.group(6)),
            })
            return
        m = FRAME_RECLAIM_RE.search(line)
        if m:
            self._rec_burst("frame_reclaim", {
                "intent": int(m.group(2)),
                "cause": m.group(3),
                "victim_d": int(m.group(5)),
                "request_d": int(m.group(6)),
            })
            return
        m = MEM_PRESSURE_RE.search(line)
        if m:
            self._rec_burst("mem_pressure", {"gen": int(m.group(1))})


def percentile(values, p):
    if not values:
        return 0
    s = sorted(values)
    idx = min(len(s) - 1, int(round((len(s) - 1) * p / 100.0)))
    return s[idx]


class RapidTurnRunner(ReaderSoakRunner):
    def __init__(self, args):
        super().__init__(args)
        # Swap LiveConsole with RapidConsole before opening
        self.console = RapidConsole(args.port, args.baud, self.uart_path, self.log_event)
        self.all_bursts = []
        self.visited_books = set()

    def fire_turn_async(self, direction: int):
        x = 590 if direction > 0 else 90
        y = 600
        if self.args.method == "ui_pointer":
            cmd = f"ui_pointer tap {x} {y} 20\r\n"
        else:
            cmd = f"tp_ctrl click {x} {y}\r\n"
        self.console.ser.write(cmd.encode("ascii"))
        self.console.ser.flush()

    def run_open_loop_burst(self, book_name: str, turns: int, interval_ms: int, direction: int, settle_s: float = 3.0):
        self.console.command("ui_state", r"ui_state locked=\d", timeout=5.0, settle=0.1)
        self.console.start_burst_capture()
        burst_t0 = monotonic()
        press_times = []
        next_fire = burst_t0
        interval_s = interval_ms / 1000.0
        for _ in range(turns):
            now = monotonic()
            if next_fire > now:
                sleep(next_fire - now)
            self.console.check_fatal()
            press_times.append(monotonic())
            self.fire_turn_async(direction)
            next_fire += interval_s

        end_wait = monotonic() + settle_s
        while monotonic() < end_wait:
            self.console.check_fatal()
            sleep(0.05)

        events = self.console.stop_burst_capture()
        sleep(0.15)
        self.console.command("ui_state", r"ui_state locked=\d", timeout=6.0, settle=0.1)

        # kind=2 is INTENT_TURN in reader_view.c (0=NONE, 1=SEEK, 2=TURN, ...)
        turn_reqs = [e for e in events if e["kind"] == "request" and e["kind_id"] == 2]
        readys = [e for e in events if e["kind"] == "ready"]
        commits = [e for e in events if e["kind"] == "commit"]
        panels = [e for e in events if e["kind"] == "panel"]
        frames = [e for e in events if e["kind"] == "frame"]
        nears = [e for e in events if e["kind"] == "near_detail"]
        drops = [e for e in events if e["kind"] == "frame_drop"]
        reclaims = [e for e in events if e["kind"] == "frame_reclaim"]
        pressures = [e for e in events if e["kind"] == "mem_pressure"]

        commit_times = [e["ts"] for e in commits]
        press_end = press_times[-1] if press_times else burst_t0
        commit_gaps_ms = []
        if commit_times:
            commit_gaps_ms.append(int(round((commit_times[0] - press_times[0]) * 1000)))
            for a, b in zip(commit_times, commit_times[1:]):
                commit_gaps_ms.append(int(round((b - a) * 1000)))
            if press_end > commit_times[-1] + interval_s:
                commit_gaps_ms.append(int(round((press_end - commit_times[-1]) * 1000)))
        else:
            commit_gaps_ms.append(int(round((press_end - press_times[0]) * 1000)))

        inter_commit_ms = [int(round((b - a) * 1000)) for a, b in zip(commit_times, commit_times[1:])]
        on_time_commits = sum(1 for c in commits if c["total_ms"] <= 150)
        max_turn_value = max((abs(r["value"]) for r in turn_reqs), default=0)
        runaway_reqs = sum(1 for r in turn_reqs if abs(r["value"]) > 2)
        prepared_hits = sum(1 for r in readys if r["prepared"] == 1)
        prepared_rate = (100.0 * prepared_hits / len(readys)) if readys else 0.0
        commit_ratio = (100.0 * len(commits) / turns) if turns else 0.0
        panel_ratio = (100.0 * len(panels) / turns) if turns else 0.0
        r2r_list = [c["r2r_ms"] for c in commits]
        commit_total_list = [c["total_ms"] for c in commits]
        panel_list = [p["panel_ms"] for p in panels]
        res_list = [f["resources_ms"] for f in frames]
        ras_list = [f["raster_ms"] for f in frames]
        near_total_list = [n["total_ms"] for n in nears if n["done"] == 1]
        near_layout_list = [n["layout_ms"] for n in nears if n["done"] == 1]
        near_glyph_list = [n["glyph_wait_ms"] for n in nears if n["done"] == 1]

        if direction > 0:
            self.pages_forward += len(commits)
        else:
            self.pages_back += len(commits)

        return {
            "book": book_name,
            "direction": "fwd" if direction > 0 else "rev",
            "interval_ms": interval_ms,
            "presses": turns,
            "turn_requests": len(turn_reqs),
            "readys": len(readys),
            "commits": len(commits),
            "panels": len(panels),
            "distinct_pages": len({r["source"] for r in readys}),
            "commit_ratio_pct": round(commit_ratio, 1),
            "panel_ratio_pct": round(panel_ratio, 1),
            "prepared_hit_pct": round(prepared_rate, 1),
            "on_time_commit_pct": round(100.0 * on_time_commits / turns, 1) if turns else 0.0,
            "max_unresponsive_gap_ms": max(commit_gaps_ms) if commit_gaps_ms else 0,
            "inter_commit_p50_ms": percentile(inter_commit_ms, 50),
            "inter_commit_p95_ms": percentile(inter_commit_ms, 95),
            "inter_commit_max_ms": max(inter_commit_ms, default=0),
            "r2r_p50_ms": percentile(r2r_list, 50),
            "r2r_p95_ms": percentile(r2r_list, 95),
            "r2r_max_ms": max(r2r_list, default=0),
            "commit_total_p50_ms": percentile(commit_total_list, 50),
            "commit_total_p95_ms": percentile(commit_total_list, 95),
            "commit_total_max_ms": max(commit_total_list, default=0),
            "panel_p50_ms": percentile(panel_list, 50),
            "panel_p95_ms": percentile(panel_list, 95),
            "panel_max_ms": max(panel_list, default=0),
            "frame_count": len(frames),
            "frame_res_p50_ms": percentile(res_list, 50),
            "frame_res_max_ms": max(res_list, default=0),
            "frame_ras_p50_ms": percentile(ras_list, 50),
            "frame_ras_max_ms": max(ras_list, default=0),
            "near_done_count": len(near_total_list),
            "near_total_p50_ms": percentile(near_total_list, 50),
            "near_layout_p50_ms": percentile(near_layout_list, 50),
            "near_glyph_p50_ms": percentile(near_glyph_list, 50),
            "max_turn_value": max_turn_value,
            "runaway_reqs_gt2": runaway_reqs,
            "frame_drops": len(drops),
            "frame_reclaims": len(reclaims),
            "mem_pressures": len(pressures),
        }

    def pick_shelf_book(self, preferred_substring: str):
        _, labels, _ = self.ui_tree()
        _, total_pages = self.bookshelf_page_info(labels)
        if preferred_substring:
            for p in range(1, total_pages + 1):
                labels = self.goto_bookshelf_page(p)
                for title, x, y in self.bookshelf_visible_books(labels):
                    if preferred_substring in title:
                        return title, x, y
        # Otherwise pick an unvisited book on a random page
        pages = list(range(1, total_pages + 1))
        self.rng.shuffle(pages)
        for p in pages:
            labels = self.goto_bookshelf_page(p)
            books = self.bookshelf_visible_books(labels)
            unvisited = [b for b in books if b[0] not in self.visited_books]
            if unvisited:
                return self.rng.choice(unvisited)
        labels = self.goto_bookshelf_page(self.rng.randint(1, total_pages))
        books = self.bookshelf_visible_books(labels)
        return self.rng.choice(books) if books else None

    def write_rapid_summary(self, status: str, cycle: int, extra=None):
        fwd_bursts = [b for b in self.all_bursts if b["phase"] == "forward"]
        summary = {
            "status": status,
            "port": self.args.port,
            "elapsed_s": self.elapsed_s(),
            "cycles": cycle,
            "tracked": dict(self.console.tracked_counts),
            "latest_mem": self.last_mem,
            "forward_summary": {
                "bursts": len(fwd_bursts),
                "total_presses": sum(b["presses"] for b in fwd_bursts),
                "total_commits": sum(b["commits"] for b in fwd_bursts),
                "avg_commit_ratio_pct": round(
                    sum(b["commit_ratio_pct"] for b in fwd_bursts) / len(fwd_bursts), 1
                ) if fwd_bursts else 0.0,
                "avg_prepared_hit_pct": round(
                    sum(b["prepared_hit_pct"] for b in fwd_bursts) / len(fwd_bursts), 1
                ) if fwd_bursts else 0.0,
                "worst_max_gap_ms": max((b["max_unresponsive_gap_ms"] for b in fwd_bursts), default=0),
                "worst_turn_value": max((b["max_turn_value"] for b in fwd_bursts), default=0),
                "total_frame_drops": sum(b["frame_drops"] for b in fwd_bursts),
                "total_frame_reclaims": sum(b["frame_reclaims"] for b in fwd_bursts),
                "total_mem_pressures": sum(b["mem_pressures"] for b in fwd_bursts),
            },
            "bursts": self.all_bursts[-40:],
        }
        if extra:
            summary.update(extra)
        self.summary_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
        return summary

    def run(self):
        self.console.open()
        cycle = 0
        try:
            self.ensure_awake_and_no_sleep()
            self.open_bookshelf()
            self.sample_health("initial_bookshelf")

            deadline = (
                self.started_at + self.args.duration_hours * 3600.0
                if self.args.duration_hours > 0
                else None
            )
            while True:
                if deadline is not None:
                    if monotonic() >= deadline:
                        break
                elif cycle >= self.args.bursts:
                    break
                cycle += 1
                self.console.check_fatal()

                pref = self.args.book if (cycle == 1 and self.args.book) else ""
                choice = self.pick_shelf_book(pref)
                if not choice:
                    raise SoakFailure("no_books", "No books found on bookshelf")
                title, bx, by = choice
                self.visited_books.add(title)
                self.open_book_from_shelf(title, bx, by)
                # Let initial 3-page forward prefetch settle before timed burst
                self.console.dwell(3.0)

                res = self.run_open_loop_burst(
                    title, self.args.turns_per_burst, self.args.interval_ms, +1
                )
                res["cycle"] = cycle
                res["phase"] = "forward"
                self.all_bursts.append(res)
                self.log_event("burst", res)
                print(
                    f"[C{cycle:02d} FWD {self.args.interval_ms}ms] {title[:18]:<18} "
                    f"commits={res['commits']:2d}/{res['presses']} ({res['commit_ratio_pct']:5.1f}%) "
                    f"panels={res['panels']:2d} prep={res['prepared_hit_pct']:5.1f}% "
                    f"max_gap={res['max_unresponsive_gap_ms']:5d}ms "
                    f"r2r_p50={res['r2r_p50_ms']:3d}ms tot_p50={res['commit_total_p50_ms']:3d}ms "
                    f"panel_p50={res['panel_p50_ms']:3d}ms "
                    f"frame(res={res['frame_res_p50_ms']:3d}/ras={res['frame_ras_p50_ms']:3d}) "
                    f"near={res['near_total_p50_ms']:3d}ms(lay={res['near_layout_p50_ms']:3d},gly={res['near_glyph_p50_ms']:3d}) "
                    f"max_val={res['max_turn_value']:2d} drops={res['frame_drops']:2d} "
                    f"reclaim={res['frame_reclaims']:2d} press={res['mem_pressures']:2d}",
                    flush=True,
                )
                self.ui_tree(check_errors=True)

                if self.args.reverse_turns > 0:
                    self.console.dwell(1.5)
                    rev = self.run_open_loop_burst(
                        title, self.args.reverse_turns, self.args.interval_ms, -1
                    )
                    rev["cycle"] = cycle
                    rev["phase"] = "reverse"
                    self.all_bursts.append(rev)
                    self.log_event("burst", rev)
                    print(
                        f"[C{cycle:02d} REV {self.args.interval_ms}ms] {title[:18]:<18} "
                        f"commits={rev['commits']:2d}/{rev['presses']} ({rev['commit_ratio_pct']:5.1f}%) "
                        f"panels={rev['panels']:2d} prep={rev['prepared_hit_pct']:5.1f}% "
                        f"max_gap={rev['max_unresponsive_gap_ms']:5d}ms "
                        f"r2r_p50={rev['r2r_p50_ms']:3d}ms panel_p50={rev['panel_p50_ms']:3d}ms "
                        f"max_val={rev['max_turn_value']:2d} drops={rev['frame_drops']:2d}",
                        flush=True,
                    )
                    self.ui_tree(check_errors=True)

                if self.args.abuse_interval_ms > 0 and self.args.abuse_turns > 0:
                    self.console.dwell(1.5)
                    ab = self.run_open_loop_burst(
                        title, self.args.abuse_turns, self.args.abuse_interval_ms, +1
                    )
                    ab["cycle"] = cycle
                    ab["phase"] = "abuse"
                    self.all_bursts.append(ab)
                    self.log_event("burst", ab)
                    print(
                        f"[C{cycle:02d} ABU {self.args.abuse_interval_ms}ms] {title[:18]:<18} "
                        f"commits={ab['commits']:2d}/{ab['presses']} ({ab['commit_ratio_pct']:5.1f}%) "
                        f"panels={ab['panels']:2d} max_gap={ab['max_unresponsive_gap_ms']:5d}ms "
                        f"max_val={ab['max_turn_value']:2d} drops={ab['frame_drops']:2d}",
                        flush=True,
                    )
                    self.ui_tree(check_errors=True)

                self.sample_health(f"cycle_{cycle}")
                self.write_rapid_summary("running", cycle)

                if self.args.strict_fail:
                    if res["max_unresponsive_gap_ms"] > self.args.max_gap_ms:
                        raise SoakFailure(
                            "unresponsive_freeze",
                            f"{title} max_gap={res['max_unresponsive_gap_ms']}ms > {self.args.max_gap_ms}ms "
                            f"(max_val={res['max_turn_value']} commits={res['commits']}/{res['presses']})",
                        )
                    if res["commit_ratio_pct"] < self.args.min_commit_ratio:
                        raise SoakFailure(
                            "low_commit_ratio",
                            f"{title} commit_ratio={res['commit_ratio_pct']}% < {self.args.min_commit_ratio}%",
                        )

                self.exit_reader_to_bookshelf()
                self.sample_health("returned_shelf")
                if self.args.duration_hours > 0 and cycle % 5 == 0:
                    self.periodic_app_roundtrip()
                    self.open_bookshelf()

            summary = self.write_rapid_summary("PASS", cycle)
            fs = summary["forward_summary"]
            print(
                f"[DONE] PASS elapsed={summary['elapsed_s']}s cycles={cycle} "
                f"fwd_commit={fs['avg_commit_ratio_pct']}% prep={fs['avg_prepared_hit_pct']}% "
                f"worst_gap={fs['worst_max_gap_ms']}ms worst_val={fs['worst_turn_value']} "
                f"drops={fs['total_frame_drops']} reclaims={fs['total_frame_reclaims']}",
                flush=True,
            )
            return 0
        except SoakFailure as exc:
            print(f"[FAIL] {exc}", flush=True)
            self.dump_failure_diagnostics({"category": exc.category, "detail": exc.detail})
            self.write_rapid_summary("FAIL", cycle, {"failure": {"category": exc.category, "detail": exc.detail}})
            return 1
        finally:
            self.console.close()


def main():
    ap = argparse.ArgumentParser(description="Strict 500ms rapid page-turn stress test")
    ap.add_argument("--port", default="COM21")
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--interval-ms", type=int, default=500)
    ap.add_argument("--turns-per-burst", type=int, default=60)
    ap.add_argument("--reverse-turns", type=int, default=15)
    ap.add_argument("--abuse-interval-ms", type=int, default=0)
    ap.add_argument("--abuse-turns", type=int, default=20)
    ap.add_argument("--bursts", type=int, default=1)
    ap.add_argument("--duration-hours", type=float, default=0.0)
    ap.add_argument("--book", default="")
    ap.add_argument("--method", choices=("ui_pointer", "tp_ctrl"), default="ui_pointer")
    ap.add_argument("--strict-fail", action="store_true")
    ap.add_argument("--max-gap-ms", type=int, default=2500)
    ap.add_argument("--min-commit-ratio", type=float, default=90.0)
    ap.add_argument("--seed", type=int, default=20261202)
    ap.add_argument("--output", type=Path, default=Path("outputs/rapid_500ms"))
    args = ap.parse_args()
    runner = RapidTurnRunner(args)
    return runner.run()


if __name__ == "__main__":
    raise SystemExit(main())
