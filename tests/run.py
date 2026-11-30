"""Unified host regression runner driven by tests/suites.json.

Examples:
  python tests/run.py quick
  python tests/run.py full
  python tests/run.py --suite refresh --suite sap-preflight
  python tests/run.py --changed
  python tests/run.py --changed HEAD~1
  python tests/run.py --list
"""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
from time import monotonic

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "tests" / "suites.json"
SKIP_EXIT_CODE = 77


def load_manifest():
    data = json.loads(MANIFEST.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1 or not isinstance(data.get("suites"), list):
        raise ValueError(f"Unsupported manifest format in {MANIFEST}")
    suites = {}
    for entry in data["suites"]:
        sid = entry["id"]
        if sid in suites:
            raise ValueError(f"Duplicate suite id in {MANIFEST}: {sid}")
        suites[sid] = entry
    return suites


def augmented_env():
    """Ensure CMake/CTest from ~/.sifli or VS are visible even without export.ps1."""
    env = os.environ.copy()
    if os.name == "nt" and not shutil.which("cmake", path=env.get("PATH", "")):
        extra = []
        sifli_cmake = Path.home() / ".sifli/tools/cmake"
        if sifli_cmake.is_dir():
            extra += [str(p) for p in sorted(sifli_cmake.glob("*/bin"), reverse=True)]
        for pf in (env.get("ProgramFiles", r"C:\Program Files"),
                   env.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
            vs_bin = Path(pf) / "Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin"
            if vs_bin.is_dir():
                extra.append(str(vs_bin))
            cm_bin = Path(pf) / "CMake/bin"
            if cm_bin.is_dir():
                extra.append(str(cm_bin))
        if extra:
            env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
    return env


def git_metadata():
    info = {"commit": "", "dirty": False}
    try:
        info["commit"] = subprocess.check_output(
            ["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, text=True, stderr=subprocess.DEVNULL
        ).strip()
        status = subprocess.check_output(
            ["git", "status", "--porcelain"], cwd=ROOT, text=True, stderr=subprocess.DEVNULL
        )
        info["dirty"] = bool(status.strip())
    except (OSError, subprocess.CalledProcessError):
        pass
    return info


def changed_files(base_ref=None):
    paths = set()
    try:
        if base_ref:
            out = subprocess.check_output(
                ["git", "diff", "--name-only", base_ref], cwd=ROOT, text=True, stderr=subprocess.DEVNULL
            )
            paths.update(line.strip().replace("\\", "/") for line in out.splitlines() if line.strip())
        else:
            for cmd in (
                ["git", "diff", "--name-only", "HEAD"],
                ["git", "diff", "--name-only", "--cached"],
                ["git", "ls-files", "--others", "--exclude-standard"],
            ):
                out = subprocess.check_output(cmd, cwd=ROOT, text=True, stderr=subprocess.DEVNULL)
                paths.update(line.strip().replace("\\", "/") for line in out.splitlines() if line.strip())
    except (OSError, subprocess.CalledProcessError) as err:
        raise RuntimeError(f"Unable to determine changed files via git: {err}") from err
    return sorted(paths)


def select_changed_suites(suites, changed):
    if not changed:
        return []
    infra = {"tests/run.py", "tests/suites.json"}
    if any(path in infra for path in changed):
        return [sid for sid, meta in suites.items() if "quick" in meta.get("groups", [])]
    selected = []
    for sid, meta in suites.items():
        covers = meta.get("covers", [])
        for path in changed:
            if any(path == pattern or path.startswith(pattern) for pattern in covers):
                selected.append(sid)
                break
    return selected


def kill_process_tree(proc):
    if proc.poll() is not None:
        return
    if os.name == "nt":
        subprocess.run(
            ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    else:
        proc.kill()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        pass


def probe_linux_asan():
    if os.name != "nt":
        if shutil.which("gcc") and shutil.which("python3"):
            return True, ""
        return False, "gcc or python3 missing on Linux host"
    wsl = shutil.which("wsl.exe") or shutil.which("wsl")
    if not wsl:
        return False, "wsl.exe not installed; run linux-asan suites on Linux or Ubuntu CI"
    try:
        res = subprocess.run(
            [wsl, "-d", "Ubuntu", "--exec", "sh", "-c", "command -v python3 >/dev/null && command -v gcc >/dev/null"],
            capture_output=True,
            timeout=15,
        )
    except (OSError, subprocess.TimeoutExpired) as err:
        return False, f"WSL probe failed ({err}); run in Linux or Ubuntu CI"
    if res.returncode == 0:
        return True, ""
    raw = res.stderr or res.stdout or b""
    text = raw.decode("utf-16-le", errors="replace") if b"\x00" in raw else raw.decode("utf-8", errors="replace")
    if "HCS_E_HYPERV_NOT_INSTALLED" in text:
        return False, "WSL2 unavailable (Hyper-V/Virtual Machine Platform not enabled); run in Linux or Ubuntu CI"
    first = next((line.strip() for line in text.splitlines() if line.strip()), f"exit {res.returncode}")
    return False, f"WSL Ubuntu unavailable ({first})"


def run_suite(meta, output_dir, env, linux_probe):
    sid = meta["id"]
    plat = meta.get("platform", "windows")
    timeout_s = int(meta.get("timeout_s", 300))
    log_path = output_dir / f"{sid}.log"
    rerun_cmd = f"python tests/run.py --suite {sid}"

    # Platform filtering & explicit tracking (never silently drop linux-asan!)
    if plat == "windows" and os.name != "nt":
        reason = "Windows MSVC host suite skipped on non-Windows host"
        log_path.write_text(f"SKIP {sid}: {reason}\n", encoding="utf-8")
        return {
            "suite": sid, "platform": plat, "status": "skipped", "exit_code": 0,
            "seconds": 0.0, "log": log_path.name, "risks": meta.get("risks", []),
            "skip_reason": reason, "rerun": rerun_cmd,
        }
    if plat == "linux-asan":
        ok, reason = linux_probe()
        if not ok:
            log_path.write_text(f"SKIP {sid}: {reason}\n", encoding="utf-8")
            return {
                "suite": sid, "platform": plat, "status": "skipped", "exit_code": 0,
                "seconds": 0.0, "log": log_path.name, "risks": meta.get("risks", []),
                "skip_reason": reason, "rerun": rerun_cmd,
            }

    cmd = [sys.executable, "-u", meta["entry"], *meta.get("args", [])]
    start = monotonic()
    with log_path.open("wb") as stream:
        proc = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=stream, stderr=subprocess.STDOUT)
        try:
            code = proc.wait(timeout=timeout_s)
        except subprocess.TimeoutExpired:
            kill_process_tree(proc)
            stream.write(f"\nSuite exceeded its {timeout_s} s timeout and was terminated.\n".encode("utf-8"))
            code = 124
    seconds = round(monotonic() - start, 3)

    if code == SKIP_EXIT_CODE:
        tail = log_path.read_text(encoding="utf-8", errors="replace").strip().splitlines()
        reason = tail[-1] if tail else "Suite returned skip code 77"
        return {
            "suite": sid, "platform": plat, "status": "skipped", "exit_code": 0,
            "seconds": seconds, "log": log_path.name, "risks": meta.get("risks", []),
            "skip_reason": reason, "rerun": rerun_cmd,
        }

    status = "pass" if code == 0 else "fail"
    return {
        "suite": sid, "platform": plat, "status": status, "exit_code": code,
        "seconds": seconds, "log": log_path.name, "risks": meta.get("risks", []),
        "rerun": rerun_cmd,
    }


def print_suite_list(suites):
    print(f"{'ID':<20} {'PLATFORM':<12} {'GROUPS':<14} {'RISKS':<18} ENTRY")
    print("-" * 92)
    for sid, meta in suites.items():
        groups = ",".join(meta.get("groups", []))
        risks = ",".join(meta.get("risks", []))
        print(f"{sid:<20} {meta.get('platform', 'windows'):<12} {groups:<14} {risks:<18} {meta['entry']}")


def main():
    suites = load_manifest()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("group", nargs="?", choices=("quick", "full"), default="quick")
    parser.add_argument("--suite", choices=list(suites), action="append", help="Run specific suite(s)")
    parser.add_argument("--changed", nargs="?", const="", default=None, metavar="GIT_REF",
                        help="Select suites affected by working-tree changes (or diff vs GIT_REF)")
    parser.add_argument("--platform", choices=("auto", "windows", "linux-asan", "all"), default="auto",
                        help="Filter by suite platform (default: auto)")
    parser.add_argument("-j", "--jobs", type=int, default=1, help="Parallel worker count (default: 1)")
    parser.add_argument("--list", action="store_true", help="List all registered suites and exit")
    parser.add_argument("--output", type=Path, help="Output directory for logs and results.json")
    args = parser.parse_args()

    if args.list:
        print_suite_list(suites)
        return 0
    if args.jobs < 1:
        parser.error("--jobs must be >= 1")

    changed_list = None
    if args.suite:
        selected = list(dict.fromkeys(args.suite))
        selection_mode = "explicit"
    elif args.changed is not None:
        ref = args.changed or None
        changed_list = changed_files(ref)
        selected = select_changed_suites(suites, changed_list)
        selection_mode = f"changed({ref or 'working-tree'})"
        if not selected:
            print(f"No host suites matched {len(changed_list)} changed file(s); nothing to run.")
            return 0
        print(f"Matched {len(selected)} suite(s) for {len(changed_list)} changed file(s): {', '.join(selected)}",
              flush=True)
    else:
        selected = [sid for sid, meta in suites.items() if args.group in meta.get("groups", [])]
        selection_mode = args.group

    if args.platform in ("windows", "linux-asan"):
        selected = [sid for sid in selected if suites[sid].get("platform", "windows") == args.platform]
        if not selected:
            print(f"No suites matched platform={args.platform}.")
            return 0

    output = args.output or ROOT / "outputs" / "host-tests" / datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    output.mkdir(parents=True, exist_ok=True)
    env = augmented_env()

    linux_cache = []

    def cached_linux_probe():
        if not linux_cache:
            linux_cache.append(probe_linux_asan())
        return linux_cache[0]

    total_start = monotonic()
    results_map = {}

    if args.jobs == 1 or len(selected) == 1:
        for sid in selected:
            res = run_suite(suites[sid], output, env, cached_linux_probe)
            results_map[sid] = res
            tag = res["status"].upper()
            extra = f" [{res['skip_reason']}]" if res["status"] == "skipped" else f" {output / res['log']}"
            print(f"{tag:<7} {sid:<20} ({res['seconds']:5.1f} s){extra}", flush=True)
    else:
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            futures = {
                pool.submit(run_suite, suites[sid], output, env, cached_linux_probe): sid
                for sid in selected
            }
            for fut in as_completed(futures):
                res = fut.result()
                sid = res["suite"]
                results_map[sid] = res
                tag = res["status"].upper()
                extra = f" [{res['skip_reason']}]" if res["status"] == "skipped" else f" {output / res['log']}"
                print(f"{tag:<7} {sid:<20} ({res['seconds']:5.1f} s){extra}", flush=True)

    ordered = [results_map[sid] for sid in selected]
    total_seconds = round(monotonic() - total_start, 3)
    passed = sum(1 for r in ordered if r["status"] == "pass")
    failed = [r for r in ordered if r["status"] == "fail"]
    skipped = [r for r in ordered if r["status"] == "skipped"]

    report = {
        "schema_version": 1,
        "generated_at": datetime.now().isoformat(timespec="seconds"),
        "mode": selection_mode,
        "platform_filter": args.platform,
        "host": {"os": os.name, "system": platform.system(), "python": platform.python_version()},
        "git": git_metadata(),
        "summary": {
            "total": len(ordered),
            "passed": passed,
            "failed": len(failed),
            "skipped": len(skipped),
            "seconds": total_seconds,
        },
        "suites": ordered,
    }
    if changed_list is not None:
        report["changed_files"] = changed_list

    results_file = output / "results.json"
    results_file.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    print("-" * 72)
    print(f"SUMMARY: {passed} passed, {len(failed)} failed, {len(skipped)} skipped "
          f"({len(ordered)} total) in {total_seconds:.1f} s")
    print(f"REPORT : {results_file}")
    if skipped:
        for r in skipped:
            print(f"  SKIP {r['suite']}: {r['skip_reason']}")
    if failed:
        print("FAILED SUITES (rerun commands):")
        for r in failed:
            print(f"  FAIL {r['suite']} (exit {r['exit_code']}): {r['rerun']}  # log: {output / r['log']}")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
