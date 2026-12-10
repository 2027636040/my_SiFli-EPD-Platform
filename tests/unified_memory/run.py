# Copyright (c) 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
# SPDX-License-Identifier: Apache-2.0
"""Compile the real manager, SDK bridge, memheap and thread implementations."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SDK = ROOT / "SiFli-SDK/rtos/rtthread"


def _decode_wsl_output(raw):
    if not raw:
        return ""
    if b"\x00" in raw:
        return raw.decode("utf-16-le", errors="replace").strip()
    return raw.decode("utf-8", errors="replace").strip()


def probe_wsl_linux(distro="Ubuntu"):
    """Return (ok, reason) indicating whether WSL can execute Linux GCC + Python3."""
    wsl = shutil.which("wsl.exe") or shutil.which("wsl")
    if not wsl:
        return False, "wsl.exe not found; run on Linux (ubuntu-latest CI) or install WSL2"
    try:
        res = subprocess.run(
            [wsl, "-d", distro, "--exec", "sh", "-c", "command -v python3 >/dev/null && command -v gcc >/dev/null"],
            capture_output=True,
            timeout=15,
        )
    except (OSError, subprocess.TimeoutExpired) as err:
        return False, f"WSL probe failed ({err}); run in Linux or ubuntu-latest CI"
    if res.returncode == 0:
        return True, ""
    detail = _decode_wsl_output(res.stderr or res.stdout)
    first_line = next((line.strip() for line in detail.splitlines() if line.strip()), f"exit {res.returncode}")
    if "HCS_E_HYPERV_NOT_INSTALLED" in detail:
        return False, "WSL2 unavailable (Hyper-V/Virtual Machine Platform not enabled); run in Linux or ubuntu-latest CI"
    return False, f"WSL distro {distro!r} unavailable or missing gcc/python3 ({first_line})"


def main():
    if os.name == "nt":
        ok, reason = probe_wsl_linux("Ubuntu")
        if not ok:
            print(f"SKIP unified-memory: {reason}", flush=True)
            raise SystemExit(77)
        script = "/mnt/" + HERE.drive[0].lower() + HERE.as_posix()[2:] + "/run.py"
        raise SystemExit(subprocess.call(["wsl.exe", "-d", "Ubuntu", "--exec", "python3", script, *sys.argv[1:]]))
    san_env = {
        **os.environ,
        "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1"),
        "UBSAN_OPTIONS": os.environ.get("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1"),
    }
    sources = [ROOT / "src/platform/epd_memory_manager.c", ROOT / "src/platform/epd_memory_sdk.c"]
    includes = ["-I" + str(path) for path in (HERE, SDK / "include", ROOT / "src/platform",
                ROOT / "src/ui/platform", ROOT / "SiFli-SDK/middleware/app_fwk")]
    requested = sys.argv[1:]
    if not requested:
        subprocess.run([sys.executable, str(HERE / "exact_fit_run.py")], check=True, env=san_env)
    with tempfile.TemporaryDirectory(prefix="unified-memory-") as tmp:
        build = Path(tmp)
        disabled = build / "transfer-disabled"
        subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-DEPD_MEMORY_HOST", "-DEPD_MEMORY_TEST_OWNER_DISABLED",
                        "-ffunction-sections", "-fdata-sections", *includes,
                        str(HERE / "transfer_disabled.c"), str(sources[1]),
                        "-Wl,--gc-sections", "-o", str(disabled)], check=True)
        subprocess.run([str(disabled)], check=True)
        print("PASS transfer SDK-owner disabled", flush=True)
        for variant, rate in (("ticks-1000", 1000), ("ticks-100", 100), ("generations", 1000)):
            exe = build / f"unified-{variant}"
            defs = ["-DEPD_MEMORY_HOST", "-DEPD_MEMORY_DIAGNOSTIC_HOST", "-DRT_USING_MUTEX", f"-DRT_TICK_PER_SECOND={rate}"]
            if variant == "generations":
                defs += ["-DEPD_MEMORY_GENERATION_MAX=3", "-DEPD_MEMORY_DESCRIPTOR_COUNT=8",
                         "-DEPD_MEMORY_TEST_GENERATIONS"]
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                            *defs, *includes, *map(str, sources)], check=True)
            subprocess.run(["gcc", "-std=c11", "-O1", "-g", "-ffunction-sections", "-fdata-sections",
                            "-fno-pie", "-no-pie", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            "-fno-sanitize=alignment", "-fno-omit-frame-pointer",
                            "-Wno-pointer-to-int-cast", "-Wno-int-to-pointer-cast",
                            *defs, *includes, str(HERE / "host.c"), *map(str, sources),
                            str(ROOT / "src/platform/epd_resource_runtime.c"),
                            str(ROOT / "src/ui/platform/app_memory.c"),
                            str(ROOT / "src/platform/epd_memheap.c"),
                            str(ROOT / "src/platform/epd_thread_context.c"),
                            *[str(SDK / "src" / name) for name in ("thread.c", "idle.c")],
                            "-Wl,--wrap=rt_thread_init,--wrap=rt_thread_startup,--wrap=rt_thread_detach"
                            ",--wrap=rt_thread_create,--wrap=rt_thread_delete,--wrap=rt_thread_exit"
                            ",--wrap=rt_thread_control",
                            "-Wl,--gc-sections", "-o", str(exe)], check=True)
            names = (["generation_retire"] if variant == "generations" else
                     requested or subprocess.check_output([str(exe), "--list"], text=True).splitlines())
            for name in names:
                subprocess.run([str(exe), name], check=True, cwd=build, env=san_env)
            print(f"PASS {len(names)} cases: {variant}", flush=True)
        target_includes = ["-I" + str(HERE / "freestanding"), *includes]
        subprocess.run(["gcc", "-m32", "-ffreestanding", "-std=c11", "-DEPD_MEMORY_HOST",
                        "-Wall", "-Wextra", "-Werror", "-fsyntax-only", *target_includes,
                        *map(str, sources)], check=True)
        obj = build / "metadata32.o"
        subprocess.run(["gcc", "-m32", "-ffreestanding", "-std=c11", "-DEPD_MEMORY_HOST",
                        *target_includes, "-c", str(sources[0]), "-o", str(obj)], check=True)
        symbols = subprocess.check_output(["nm", "-S", str(obj)], text=True).splitlines()
        sizes = {name: int(next(line.split()[1] for line in symbols if line.endswith(" " + name)), 16)
                 for name in ("manager", "descriptors")}
        sram_budget, retained_budget = 2048, 98304
        assert sizes["manager"] <= sram_budget, f"SRAM manager metadata {sizes['manager']} > budget {sram_budget}"
        assert sizes["descriptors"] <= retained_budget, (
            f"Retained descriptor metadata {sizes['descriptors']} > budget {retained_budget}"
        )
        print(f"PASS 32-bit source syntax; metadata = {sum(sizes.values())} bytes "
              f"(SRAM {sizes['manager']}/{sram_budget}, retained {sizes['descriptors']}/{retained_budget})", flush=True)


if __name__ == "__main__":
    main()
