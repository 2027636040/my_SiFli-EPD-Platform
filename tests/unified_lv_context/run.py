"""Exercise LVGL execution context and input context isolation on host."""
import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path


def find_cmake_tools():
    cmake = shutil.which("cmake")
    ctest = shutil.which("ctest")
    if cmake and ctest:
        return cmake, ctest
    candidates = []
    sifli_cmake = Path.home() / ".sifli/tools/cmake"
    if sifli_cmake.is_dir():
        candidates += sorted(sifli_cmake.glob("*/bin"), reverse=True)
    for pf in (os.environ.get("ProgramFiles", r"C:\Program Files"),
               os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
        candidates.append(Path(pf) / "Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin")
        candidates.append(Path(pf) / "CMake/bin")
    for directory in candidates:
        c1, c2 = directory / "cmake.exe", directory / "ctest.exe"
        if c1.is_file() and c2.is_file():
            return str(c1), str(c2)
    raise FileNotFoundError("cmake/ctest not found on PATH, ~/.sifli/tools/cmake, or Visual Studio")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="Isolated CMake build directory")
    parser.add_argument("--asan", action="store_true", help="Enable AddressSanitizer/UBSan")
    parser.add_argument("--both-modes", action="store_true",
                        help="Test both CONTEXT_ENABLED=ON and CONTEXT_ENABLED=OFF")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    cmake, ctest = find_cmake_tools()

    def run_mode(build, enabled):
        cmd = [cmake, "-S", str(here), "-B", str(build),
               f"-DCONTEXT_ENABLED={'ON' if enabled else 'OFF'}",
               f"-DCONTEXT_ASAN={'ON' if args.asan else 'OFF'}"]
        if os.name == "nt":
            cmd += ["-A", "x64"]
        subprocess.run(cmd, check=True)
        build_cmd = [cmake, "--build", str(build), "--parallel", "4"]
        test_cmd = [ctest, "--test-dir", str(build), "--output-on-failure"]
        if os.name == "nt":
            build_cmd += ["--config", "Release"]
            test_cmd += ["-C", "Release"]
        subprocess.run(build_cmd, check=True)
        run_env = os.environ.copy()
        if args.asan and os.name != "nt":
            run_env.setdefault("ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1")
            run_env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1")
        subprocess.run(test_cmd, env=run_env, check=True)

    def execute(base):
        modes = (True, False) if args.both_modes else (True,)
        for enabled in modes:
            sub = base / ("enabled" if enabled else "disabled") if len(modes) > 1 else base
            run_mode(sub, enabled)

    if args.build_dir:
        execute(args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="lv-context-") as tmp:
            execute(Path(tmp))


if __name__ == "__main__":
    main()
