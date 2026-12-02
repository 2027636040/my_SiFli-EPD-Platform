"""Compile the actual project PM callback file against host hardware doubles."""
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent / "reader_prefetch"))
from cache_run import compiler_environment


def main():
    production = ROOT / "src/platform/epd_compute_pm.c"
    before = hashlib.sha256(production.read_bytes()).hexdigest()
    with tempfile.TemporaryDirectory(prefix="compute-pm-") as folder:
        output = Path(folder)
        if os.name == "nt":
            cc, env = compiler_environment(None)
            exe = output / "compute_pm_host.exe"
            command = [cc, "/nologo", "/TC", "/std:c11", "/utf-8", "/W4", "/WX", "/Od", "/RTC1",
                       "/DEPD_COMPUTE_ACPU", "/DRT_USING_PM", "/DSF32LB57X",
                       f"/I{HERE}", f"/I{ROOT / 'src/platform'}", str(production),
                       str(HERE / "host.c"), f"/Fe{exe}"]
        else:
            env = {
                **os.environ,
                "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1"),
                "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1"),
            }
            exe = output / "compute_pm_host"
            command = ["gcc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                       "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                       "-fno-omit-frame-pointer",
                       "-DEPD_COMPUTE_ACPU", "-DRT_USING_PM", "-DSF32LB57X",
                       f"-I{HERE}", f"-I{ROOT / 'src/platform'}", str(production),
                       str(HERE / "host.c"), "-o", str(exe)]
        subprocess.run(command, cwd=output, env=env, check=True, timeout=60)
        cases = subprocess.check_output([str(exe), "--list"], env=env, text=True).splitlines()
        for case in cases:
            result = subprocess.run([str(exe), case], cwd=output, env=env,
                                    capture_output=True, text=True, timeout=15)
            print(result.stdout, end="", flush=True)
            if result.stderr:
                print(result.stderr, end="", file=sys.stderr, flush=True)
            if result.returncode:
                result.check_returncode()
        assert before == hashlib.sha256(production.read_bytes()).hexdigest(), "PM source changed during test"
        print(f"Actual PM callbacks: {len(cases)}/{len(cases)} passed; source SHA256={before}", flush=True)


if __name__ == "__main__":
    main()
