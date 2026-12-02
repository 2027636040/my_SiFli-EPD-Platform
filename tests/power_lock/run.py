# SPDX-License-Identifier: Apache-2.0
"""Direct-compile host tests for sleep_guard.c, epd_power_policy.c, and epd_lock.c."""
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
#define RT_EOK 0
#define RT_NAME_MAX 8
typedef int rt_base_t;
typedef int rt_err_t;
typedef uint32_t rt_tick_t;
uint32_t rt_tick_get(void);
""",
    "rthw.h": """#pragma once
#include "rtthread.h"
int rt_hw_interrupt_disable(void);
void rt_hw_interrupt_enable(int level);
""",
    "rtm.h": "#pragma once\n#define RTM_EXPORT(sym)\n",
    "lvgl.h": """#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct lv_obj_s { int unused; } lv_obj_t;
typedef struct lv_area_s { int32_t x1, y1, x2, y2; } lv_area_t;
typedef struct lv_display_s { int unused; } lv_display_t;
void lv_display_trigger_activity(lv_display_t *disp);
""",
    "gui_app_fwk.h": """#pragma once
#include <stdbool.h>
#include <stdint.h>
#define GUI_APP_ID_MAX_LEN 16
#define GUI_MAX_RUNNING_APPS 2
typedef struct host_intent *intent_t;
intent_t intent_init(const char *app_id);
int intent_set_string(intent_t intent, const char *k, const char *v);
int intent_runapp(intent_t intent);
void intent_deinit(intent_t intent);
bool gui_app_is_actived(const char *app_id);
void gui_app_exec_now(void);
int gui_app_exit(const char *app_id);
int gui_app_goback(void);
""",
    "storage_file_internal.h": """#pragma once
#include <stdbool.h>
#include <stdint.h>
#define STORAGE_FLASH_ROOT "/flash"
#define STORAGE_FLASH_APPS "/flash/apps"
typedef enum { STORAGE_FLASH = 0, STORAGE_SD = 1 } storage_volume_t;
typedef struct { uint32_t generation; } storage_watch_t;
typedef struct { uint32_t hash; } app_package_revision_t;
bool storage_changing(void);
uint32_t storage_revision(void);
""",
    "storage_file.h": """#pragma once
#include "storage_file_internal.h"
#include <stddef.h>
bool storage_record_load(const char *path, uint32_t magic, uint32_t version, void *out, size_t size);
bool storage_record_save(const char *path, uint32_t magic, uint32_t version, const void *data, size_t size);
""",
    "ui_navigation.h": """#pragma once
#include <stdbool.h>
#include "ui_model.h"
void ui_navigation_cancel(void);
bool ui_navigation_open(int page_id);
""",
    "launcher.h": "#pragma once\nint launcher_current_page(void);\n",
    "ui_shell.h": "#pragma once\nvoid ui_shell_prepare_lock(void);\n",
    "frontlight.h": "#pragma once\n#include <stdbool.h>\nvoid frontlight_set_locked(bool locked);\n",
}


def main():
    spec = importlib.util.spec_from_file_location("compiler", ROOT / "tests/reader_prefetch/cache_run.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    cc, env = mod.compiler_environment(os.environ.get("CC"))

    with tempfile.TemporaryDirectory(prefix="power-lock-") as tmp:
        build = Path(tmp)
        for rel, content in STUB_HEADERS.items():
            p = build / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")

        exe = build / ("power_lock_host.exe" if os.name == "nt" else "power_lock_host")
        includes = [build, ROOT / "src/services", ROOT / "src/ui/platform", ROOT / "src/ui"]
        sources = [
            HERE / "host.c",
            ROOT / "src/services/sleep_guard.c",
            ROOT / "src/ui/platform/epd_power_policy.c",
            ROOT / "src/ui/platform/epd_lock.c",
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
