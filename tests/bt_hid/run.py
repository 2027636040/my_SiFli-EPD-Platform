"""Host unit tests for src/services/net/bt_hid.c."""
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]


def main():
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / \
        "Microsoft Visual Studio/Installer/vswhere.exe"
    vs = subprocess.check_output(
        [str(vswhere), "-latest", "-products", "*",
         "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
         "-property", "installationPath"],
        text=True,
    ).strip()
    setup = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    with tempfile.TemporaryDirectory(prefix="bt-hid-host-", ignore_cleanup_errors=True) as directory:
        build = Path(directory)
        (build / "rtthread.h").write_text("/* stubbed by host_test.c */\n", encoding="utf-8")
        exe = build / "bt_hid_test.exe"
        script = build / "build.cmd"
        script.write_text(
            "@echo off\n"
            f'call "{setup}" >nul && cl /nologo /std:c11 /utf-8 /W4 /WX /Od /RTC1 '
            f'/D_CRT_SECURE_NO_WARNINGS /I"{HERE}" /I"{build}" '
            f'/I"{REPO / "src"}" /I"{REPO / "src/services"}" '
            f'"{HERE / "host_test.c"}" /Fe:"{exe}"\n',
            encoding="utf-8",
        )
        subprocess.run(["cmd", "/d", "/c", str(script)], cwd=build, check=True, timeout=60)
        subprocess.run([str(exe)], cwd=build, check=True, timeout=20)


if __name__ == "__main__":
    main()
