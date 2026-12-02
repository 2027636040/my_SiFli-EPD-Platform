# SPDX-License-Identifier: Apache-2.0
"""Direct-compile host tests for src/services/portal/portal_protocol.c and portal_files.c."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True

DFS_POSIX_STUB = """#pragma once
#include <stddef.h>

#define PORTAL_S_IFREG 0100000
#define PORTAL_S_IFDIR 0040000
#undef S_ISREG
#undef S_ISDIR
#define S_ISREG(m) (((m) & 0170000) == PORTAL_S_IFREG)
#define S_ISDIR(m) (((m) & 0170000) == PORTAL_S_IFDIR)

struct portal_host_stat { unsigned int st_mode; };
struct portal_host_dirent { char d_name[128]; };
typedef struct portal_host_dir portal_host_dir_t;

int portal_host_stat(const char *path, struct portal_host_stat *st);
int portal_host_unlink(const char *path);
int portal_host_rmdir(const char *path);
int portal_host_rename(const char *oldpath, const char *newpath);
portal_host_dir_t *portal_host_opendir(const char *path);
struct portal_host_dirent *portal_host_readdir(portal_host_dir_t *d);
int portal_host_closedir(portal_host_dir_t *d);

#define stat portal_host_stat
#define dirent portal_host_dirent
#define DIR portal_host_dir_t
#define unlink portal_host_unlink
#define rmdir portal_host_rmdir
#define rename portal_host_rename
#define opendir portal_host_opendir
#define readdir portal_host_readdir
#define closedir portal_host_closedir
"""


def main():
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(os.environ.get("CC"))

    with tempfile.TemporaryDirectory(prefix="portal-host-") as tmp:
        build = Path(tmp)
        (build / "dfs_posix.h").write_text(DFS_POSIX_STUB, encoding="utf-8")

        exe = build / ("portal_host.exe" if os.name == "nt" else "portal_host")
        includes = [build, ROOT / "src/services/portal"]
        sources = [
            HERE / "host.c",
            ROOT / "src/services/portal/portal_protocol.c",
            ROOT / "src/services/portal/portal_files.c",
        ]
        if Path(cc).stem.lower() == "cl":
            cmd = [
                cc, "/nologo", "/std:c11", "/utf-8", "/W4", "/WX", "/Od", "/RTC1",
                "/D_CRT_SECURE_NO_WARNINGS",
                *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
            ]
        else:
            cmd = [
                cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                "-fno-omit-frame-pointer",
                *(f"-I{p}" for p in includes), *map(str, sources), "-o", str(exe),
            ]
        subprocess.run(cmd, cwd=build, env=env, check=True, timeout=60)
        subprocess.run([str(exe)], cwd=build, env=env, check=True, timeout=15)


if __name__ == "__main__":
    main()
