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
import signal
import subprocess
import sys
from time import monotonic
import uuid

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "tests" / "suites.json"
SKIP_EXIT_CODE = 77
DEFAULT_ASAN_OPTIONS = "detect_leaks=1:halt_on_error=1"
DEFAULT_UBSAN_OPTIONS = "print_stacktrace=1:halt_on_error=1"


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
    if os.name != "nt":
        env.setdefault("ASAN_OPTIONS", DEFAULT_ASAN_OPTIONS)
        env.setdefault("UBSAN_OPTIONS", DEFAULT_UBSAN_OPTIONS)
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
            ["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, text=True, stderr=subprocess.DEVNULL, timeout=15
        ).strip()
        try:
            status = subprocess.check_output(
                ["git", "status", "--porcelain"],
                cwd=ROOT, text=True, stderr=subprocess.DEVNULL, timeout=15,
            )
            info["dirty"] = bool(status.strip())
        except subprocess.TimeoutExpired:
            status = subprocess.check_output(
                ["git", "status", "--porcelain", "--ignore-submodules=dirty"],
                cwd=ROOT, text=True, stderr=subprocess.DEVNULL, timeout=30,
            )
            info["dirty"] = True if status.strip() else None
            info["submodule_dirty_unchecked"] = True
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired):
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
            if ".." not in base_ref:
                untracked = subprocess.check_output(
                    ["git", "ls-files", "--others", "--exclude-standard"],
                    cwd=ROOT, text=True, stderr=subprocess.DEVNULL,
                )
                paths.update(line.strip().replace("\\", "/") for line in untracked.splitlines() if line.strip())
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


SHARED_HEADER_PREFIXES = (
    "src/platform/",
    "src/ui/platform/",
    "src/services/",
    "components/compute/include/",
)


def select_changed_suites(suites, changed):
    if not changed:
        return []
    infra = {"tests/run.py", "tests/suites.json", "tests/reader_prefetch/cache_run.py"}
    force_quick = any(
        path in infra
        or path == "SiFli-SDK"
        or path.startswith("SiFli-SDK/")
        or (path.endswith(".h") and any(path.startswith(pref) for pref in SHARED_HEADER_PREFIXES))
        for path in changed
    )
    selected = []
    for sid, meta in suites.items():
        covers = meta.get("covers", [])
        if any(any(path == pattern or path.startswith(pattern) for pattern in covers) for path in changed):
            selected.append(sid)
    if force_quick:
        for sid, meta in suites.items():
            if "quick" in meta.get("groups", []) and sid not in selected:
                selected.append(sid)
    return selected


def _kill_linux_tagged_descendants(run_tag):
    """Terminate any lingering Linux processes carrying EPD_HOST_RUN_ID=<run_tag> (even detached sessions)."""
    if not run_tag:
        return
    needle = f"EPD_HOST_RUN_ID={run_tag}".encode("utf-8")
    me = os.getpid()
    proc_root = Path("/proc")
    if not proc_root.is_dir():
        return
    for entry in proc_root.iterdir():
        if not entry.name.isdigit():
            continue
        pid = int(entry.name)
        if pid == me:
            continue
        try:
            environ = (entry / "environ").read_bytes()
        except OSError:
            continue
        if needle in environ.split(b"\x00"):
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass


def _kill_wsl_tagged_descendants(wsl, run_tag):
    if not wsl or not run_tag:
        return
    killer = (
        "import os, pathlib, signal; "
        f"needle = b'EPD_HOST_RUN_ID={run_tag}'; me = os.getpid()\n"
        "for e in pathlib.Path('/proc').iterdir():\n"
        "  if not e.name.isdigit(): continue\n"
        "  pid = int(e.name)\n"
        "  if pid == me: continue\n"
        "  try: env = (e / 'environ').read_bytes().split(b'\\x00')\n"
        "  except OSError: continue\n"
        "  if needle in env:\n"
        "    try: os.kill(pid, signal.SIGKILL)\n"
        "    except OSError: pass\n"
    )
    try:
        subprocess.run(
            [wsl, "-d", "Ubuntu", "--exec", "python3", "-c", killer],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
        )
    except (OSError, subprocess.TimeoutExpired):
        pass


def kill_process_tree(proc, run_tag=None, wsl=None):
    if proc.poll() is None:
        if os.name == "nt":
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        else:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                proc.kill()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass
    if os.name != "nt":
        _kill_linux_tagged_descendants(run_tag)
    elif wsl:
        _kill_wsl_tagged_descendants(wsl, run_tag)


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


def to_wsl_path(path, wsl=None) -> str:
    raw = str(path)
    wsl_bin = wsl or shutil.which("wsl.exe") or shutil.which("wsl")
    if wsl_bin:
        try:
            res = subprocess.run(
                [wsl_bin, "-d", "Ubuntu", "--exec", "wslpath", "-a", "-u", raw],
                capture_output=True, timeout=15,
            )
            if res.returncode == 0:
                converted = res.stdout.decode("utf-8", errors="replace").strip()
                if converted:
                    return converted
        except (OSError, subprocess.TimeoutExpired):
            pass
    resolved = Path(path).resolve()
    if resolved.drive:
        return f"/mnt/{resolved.drive[0].lower()}{resolved.as_posix()[2:]}"
    return resolved.as_posix()


def _translate_wsl_arg(arg: str, wsl: str) -> str:
    if (len(arg) >= 3 and arg[1] == ":" and arg[2] in ("\\", "/")) or arg.lower().startswith(("\\\\wsl", "//wsl")):
        return to_wsl_path(arg, wsl)
    return arg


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

    run_tag = uuid.uuid4().hex
    child_env = {**env, "EPD_HOST_RUN_ID": run_tag}
    wsl_used = None
    popen_kwargs = {}
    if plat == "linux-asan" and os.name == "nt":
        wsl_used = shutil.which("wsl.exe") or shutil.which("wsl")
        wsl_root = to_wsl_path(ROOT, wsl_used)
        wsl_entry = to_wsl_path(ROOT / meta["entry"], wsl_used)
        wsl_args = [_translate_wsl_arg(a, wsl_used) for a in meta.get("args", [])]
        asan_opts = env.get("ASAN_OPTIONS", DEFAULT_ASAN_OPTIONS)
        ubsan_opts = env.get("UBSAN_OPTIONS", DEFAULT_UBSAN_OPTIONS)
        cmd = [
            wsl_used, "-d", "Ubuntu", "--exec", "env",
            f"EPD_HOST_RUN_ID={run_tag}",
            f"ASAN_OPTIONS={asan_opts}",
            f"UBSAN_OPTIONS={ubsan_opts}",
            "sh", "-c", 'cd "$1" && shift && exec "$@"', "_",
            wsl_root, "python3", "-u", wsl_entry, *wsl_args,
        ]
    else:
        cmd = [sys.executable, "-u", meta["entry"], *meta.get("args", [])]
        if os.name != "nt":
            popen_kwargs["start_new_session"] = True
    start = monotonic()
    with log_path.open("wb") as stream:
        proc = subprocess.Popen(
            cmd, cwd=None if wsl_used else ROOT, env=child_env,
            stdout=stream, stderr=subprocess.STDOUT, **popen_kwargs,
        )
        try:
            code = proc.wait(timeout=timeout_s)
        except subprocess.TimeoutExpired:
            kill_process_tree(proc, run_tag=run_tag, wsl=wsl_used)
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
    print(f"{'ID':<26} {'PLATFORM':<12} {'GROUPS':<14} {'RISKS':<18} ENTRY")
    print("-" * 98)
    for sid, meta in suites.items():
        groups = ",".join(meta.get("groups", []))
        risks = ",".join(meta.get("risks", []))
        print(f"{sid:<26} {meta.get('platform', 'windows'):<12} {groups:<14} {risks:<18} {meta['entry']}")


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
    parser.add_argument("--fail-on-skip", action="store_true",
                        help="Exit non-zero if any selected suite is skipped (recommended for CI)")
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
            msg = f"No suites matched platform={args.platform} (mode={selection_mode})."
            if selection_mode == "explicit" or args.fail_on_skip:
                print(f"ERROR: {msg}", file=sys.stderr)
                return 1
            print(msg)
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
            print(f"{tag:<7} {sid:<26} ({res['seconds']:5.1f} s){extra}", flush=True)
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
                print(f"{tag:<7} {sid:<26} ({res['seconds']:5.1f} s){extra}", flush=True)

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
    if args.fail_on_skip and skipped:
        print(f"ERROR: --fail-on-skip rejected {len(skipped)} skipped suite(s).")
        return 1
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
