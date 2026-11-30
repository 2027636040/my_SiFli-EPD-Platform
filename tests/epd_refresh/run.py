"""Exercise the platform refresh scheduler with the V1.1 chunked display path."""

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
    home = Path.home()
    sifli_cmake = home / ".sifli/tools/cmake"
    if sifli_cmake.is_dir():
        candidates += sorted(sifli_cmake.glob("*/bin"), reverse=True)
    for pf in (os.environ.get("ProgramFiles", r"C:\Program Files"),
               os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
        vs_cmake = Path(pf) / "Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin"
        candidates.append(vs_cmake)
        candidates.append(Path(pf) / "CMake/bin")
    for directory in candidates:
        c1, c2 = directory / "cmake.exe", directory / "ctest.exe"
        if c1.is_file() and c2.is_file():
            return str(c1), str(c2)
    raise FileNotFoundError("cmake/ctest not found on PATH, ~/.sifli/tools/cmake, or Visual Studio")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="Isolated CMake build directory")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    cmake, ctest = find_cmake_tools()

    def run_in(build):
        subprocess.run([cmake, "-S", str(here), "-B", str(build), "-A", "x64",
                        "-DEPD_TEST_SDK_DRIVER=OFF"], check=True)
        subprocess.run([cmake, "--build", str(build), "--config", "Release",
                        "--parallel", "4"], check=True)
        subprocess.run([ctest, "--test-dir", str(build), "-C", "Release",
                        "--output-on-failure"], check=True)

    if args.build_dir:
        run_in(args.build_dir.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix="epd-refresh-") as tmp:
            run_in(Path(tmp))


if __name__ == "__main__":
    main()
