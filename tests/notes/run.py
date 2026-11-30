"""Run Notes host regression suite (model, archive, recording, AI, markdown, edit, notebooks, UI)."""
import argparse
import os
import shutil
import subprocess
import sys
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


def run_cmake_suite(cmake, ctest, source_dir, build_dir):
    cmd = [cmake, "-S", str(source_dir), "-B", str(build_dir)]
    if os.name == "nt":
        cmd += ["-A", "x64"]
    subprocess.run(cmd, check=True)
    build_cmd = [cmake, "--build", str(build_dir), "--parallel", "4"]
    test_cmd = [ctest, "--test-dir", str(build_dir), "--output-on-failure"]
    if os.name == "nt":
        build_cmd += ["--config", "Release"]
        test_cmd += ["-C", "Release"]
    subprocess.run(build_cmd, check=True)
    subprocess.run(test_cmd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="Optional isolated build directory")
    parser.add_argument("--ui-only", action="store_true", help="Run only tests/notes/ui")
    parser.add_argument("--skip-ui", action="store_true", help="Skip tests/notes/ui LVGL build")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    cmake, ctest = find_cmake_tools()

    def execute(base):
        if not args.ui_only:
            run_cmake_suite(cmake, ctest, here, base / "core")
        if not args.skip_ui:
            run_cmake_suite(cmake, ctest, here / "ui", base / "ui")

    if args.build_dir:
        execute(args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="notes-tests-") as tmp:
            execute(Path(tmp))
    print("PASS notes host suites", flush=True)


if __name__ == "__main__":
    main()
