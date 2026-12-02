# SPDX-License-Identifier: Apache-2.0
"""Direct-compile host tests for epd_widget_store, words (FSRS+learning), weather_retry, and calendar model/store."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True

STUB_HEADERS = {
    "rtthread.h": """#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RT_TICK_PER_SECOND 1000u
#define RTM_EXPORT(sym)
typedef int rt_base_t;
typedef int rt_err_t;
typedef uint32_t rt_tick_t;
""",
    "rthw.h": """#pragma once
#include "rtthread.h"
int rt_hw_interrupt_disable(void);
void rt_hw_interrupt_enable(int level);
""",
    "rtm.h": "#pragma once\n#define RTM_EXPORT(sym)\n",
    "epd_memory.h": """#pragma once
#include <stddef.h>
#define EPD_APP_PSRAM 1
void *epd_app_alloc(size_t size, int region);
void epd_app_free(void *ptr);
""",
    "storage_internal.h": """#pragma once
#include <stdbool.h>
#define STORAGE_FLASH_ROOT "/flash"
#define STORAGE_FLASH 0
void storage_lock(void);
void storage_unlock(void);
bool storage_changing(void);
bool storage_available(int vol);
""",
    "storage_file.h": """#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
bool storage_record_save(const char *path, uint32_t magic, uint32_t version, const void *data, size_t size);
bool storage_record_load(const char *path, uint32_t magic, uint32_t version, void *out, size_t size);
""",
    "dfs_posix.h": """#pragma once
#include <stddef.h>
#define WIDGET_O_RDONLY 0
#define WIDGET_O_WRONLY 1
#define WIDGET_O_CREAT  2
#define WIDGET_O_TRUNC  4
#undef O_RDONLY
#undef O_WRONLY
#undef O_CREAT
#undef O_TRUNC
#define O_RDONLY WIDGET_O_RDONLY
#define O_WRONLY WIDGET_O_WRONLY
#define O_CREAT  WIDGET_O_CREAT
#define O_TRUNC  WIDGET_O_TRUNC
int widget_host_mkdir(const char *path, int mode);
int widget_host_open(const char *path, int flags, int mode);
int widget_host_write(int fd, const void *buf, size_t count);
int widget_host_read(int fd, void *buf, size_t count);
int widget_host_fsync(int fd);
int widget_host_close(int fd);
int widget_host_unlink(const char *path);
int widget_host_rename(const char *oldpath, const char *newpath);
#define mkdir  widget_host_mkdir
#define open   widget_host_open
#define write  widget_host_write
#define read   widget_host_read
#define fsync  widget_host_fsync
#define close  widget_host_close
#define unlink widget_host_unlink
#define rename widget_host_rename
""",
}


def compile_and_run(cc, env, build: Path, name: str, includes, sources, extra_defs=(), per_file_gcc_flags=None):
    exe = build / (f"{name}.exe" if os.name == "nt" else name)
    per_file_gcc_flags = per_file_gcc_flags or {}
    if Path(cc).stem.lower() == "cl":
        cmd = [
            cc, "/nologo", "/std:c11", "/utf-8", "/W3", "/WX", "/wd4267", "/Od", "/RTC1",
            "/D_CRT_SECURE_NO_WARNINGS", "/D_CRT_NONSTDC_NO_WARNINGS", *(f"/D{d}" for d in extra_defs),
            *(f"/I{p}" for p in includes), *map(str, sources), f"/Fe:{exe}",
        ]
        subprocess.run(cmd, cwd=build, env=env, check=True, timeout=60)
    else:
        base_flags = [
            "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
            "-fno-omit-frame-pointer", *(f"-D{d}" for d in extra_defs),
            *(f"-I{p}" for p in includes),
        ]
        if per_file_gcc_flags:
            objects = []
            for idx, src in enumerate(sources):
                obj = build / f"{name}_{idx}_{Path(src).stem}.o"
                extra = per_file_gcc_flags.get(Path(src).name, ())
                subprocess.run([cc, *base_flags, *extra, "-c", str(src), "-o", str(obj)],
                               cwd=build, env=env, check=True, timeout=60)
                objects.append(obj)
            subprocess.run([cc, "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            *map(str, objects), "-lm", "-o", str(exe)],
                           cwd=build, env=env, check=True, timeout=60)
        else:
            cmd = [cc, *base_flags, *map(str, sources), "-lm", "-o", str(exe)]
            subprocess.run(cmd, cwd=build, env=env, check=True, timeout=60)
    subprocess.run([str(exe)], cwd=build, env=env, check=True, timeout=20)


def main():
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(os.environ.get("CC"))

    with tempfile.TemporaryDirectory(prefix="widget-apps-") as tmp:
        build = Path(tmp)
        for rel, content in STUB_HEADERS.items():
            p = build / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")

        # 1. epd_widget_store + words (FSRS-6 & learning) + weather_retry
        compile_and_run(
            cc, env, build, "widget_apps",
            includes=[build, ROOT / "src/ui", ROOT / "modules/words/core", ROOT / "modules/weather"],
            sources=[
                HERE / "host.c",
                ROOT / "src/ui/platform/epd_widget_store.c",
                ROOT / "modules/words/core/words_fsrs.c",
                ROOT / "modules/words/core/words_learning.c",
                ROOT / "modules/weather/weather_retry.c",
            ],
        )

        # 2. Calendar core (epd_calendar + calendar_model + calendar_store via existing calendar_test.c)
        # Scope GCC warning exemptions per production file; keep calendar_test.c under strict -Wall -Wextra -Werror.
        compile_and_run(
            cc, env, build, "calendar_core",
            includes=[ROOT / "modules/calendr", ROOT / "src/platform"],
            sources=[
                ROOT / "tests/calendar/calendar_test.c",
                ROOT / "modules/calendr/calendar_model.c",
                ROOT / "modules/calendr/calendar_store.c",
                ROOT / "src/platform/epd_calendar.c",
            ],
            extra_defs=("CAL_HOST", "EPD_CALENDAR_HOST"),
            per_file_gcc_flags={
                "calendar_model.c": ("-Wno-misleading-indentation", "-Wno-sign-compare"),
                "calendar_store.c": ("-Wno-misleading-indentation",),
                "epd_calendar.c": ("-Wno-misleading-indentation",),
            },
        )
        print("PASS calendar core (199-year lunar/solar roundtrip, recurrence, encode/decode)")


if __name__ == "__main__":
    main()
