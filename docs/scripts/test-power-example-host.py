#!/usr/bin/env python3
"""Compile & execute the verbatim zh + en power-management.md C examples on host (gcc or MSVC cl),
verifying normal retry, concurrent mutation during write, and dirty -> immediate STOP drain semantics."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DOCS_ROOT = Path(__file__).resolve().parents[1]

HARNESS_HEADER = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int32_t rt_int32_t;
typedef uint32_t epd_memory_owner_t;
#define EPD_MEMORY_OWNER_INVALID 0u
#define EPD_MEMORY_OWNER_WORKER  1u
#define EPD_MEMORY_OWNER_CLEANUP 2u

#define RT_TICK_PER_SECOND 1000
#define EPD_SERVICE_WAKE 1u
#define EPD_SERVICE_NETWORK 2u
#define EPD_SERVICE_STOP 4u
#define STORAGE_PATH_MAX 128

typedef enum { STORAGE_APP_CODE, STORAGE_APP_DATA, STORAGE_APP_CACHE } storage_app_area_t;
typedef struct epd_service epd_service_t;
typedef struct {
    void (*run)(epd_service_t *service);
    uint32_t stack_size;
    uint8_t priority;
    bool network;
    int (*command)(int argc, char **argv);
    bool (*ui_process)(epd_service_t *service, bool stopping);
    bool (*flush)(void);
} epd_background_t;

#define LOG_I(...) ((void)0)

static void rt_enter_critical(void) {}
static void rt_exit_critical(void) {}

struct epd_service {
    bool stopping;
    bool worker_done;
    bool framework_dirty;
    uint32_t reclaim_work_revision;
    uint32_t saved_work_revision;
    uint32_t reclaim_holds;
    uint32_t cleanup_holds;
    bool cleanup_retry;
    uint32_t cleanup_retry_ms;
    uint32_t cleanup_retry_deadline;
    uint32_t pending_events;
    bool sleep_held;
    bool cleanup_sleep_held;
};

static uint32_t g_now_ms;
static epd_memory_owner_t g_current_owner = EPD_MEMORY_OWNER_WORKER;
static uint32_t g_retained_cleanup_refs;
static bool g_storage_available = true;
static int g_fail_next_saves;
static uint32_t g_write_calls;
static uint32_t g_last_written_val;
static void (*g_mid_save_hook)(void);
static void (*g_before_first_wait_hook)(epd_service_t *svc);
static bool g_before_wait_fired;

static void rt_thread_mdelay(int32_t ms) {
    if (ms > 0) g_now_ms += (uint32_t)ms;
}

static bool epd_service_cancelled(epd_service_t *svc) {
    return !svc || svc->stopping;
}

static bool epd_service_reclaim_hold(epd_service_t *svc) {
    if (!svc || epd_service_cancelled(svc)) return false;
    svc->reclaim_holds++;
    svc->reclaim_work_revision++;
    return true;
}

static void epd_service_reclaim_release(epd_service_t *svc) {
    assert(svc && svc->reclaim_holds > 0);
    svc->reclaim_holds--;
}

static bool epd_service_mark_dirty(epd_service_t *svc) {
    if (!svc) return false;
    svc->reclaim_work_revision++;
    svc->framework_dirty = true;
    if (!svc->cleanup_holds) svc->cleanup_retry = false;
    return true;
}

static void epd_service_wake(epd_service_t *svc) {
    if (svc) svc->pending_events |= EPD_SERVICE_WAKE;
}

static uint32_t epd_service_wait(epd_service_t *svc, rt_int32_t ticks) {
    (void)ticks;
    if (!g_before_wait_fired && g_before_first_wait_hook) {
        g_before_wait_fired = true;
        g_before_first_wait_hook(svc);
    }
    if (epd_service_cancelled(svc)) return EPD_SERVICE_STOP;
    uint32_t ev = svc->pending_events;
    svc->pending_events = 0;
    if (!ev) {
        /* Idle timeout with no more scripted events -> stop loop cleanly */
        svc->stopping = true;
        return EPD_SERVICE_STOP;
    }
    return ev;
}

static bool epd_service_sleep_acquire(epd_service_t *svc) {
    /* Exact app_service.c:361 rule: returns false once stopping! */
    if (!svc || epd_service_cancelled(svc)) return false;
    svc->sleep_held = true;
    return true;
}

static void epd_service_sleep_release(epd_service_t *svc) {
    if (svc && !svc->stopping) svc->sleep_held = false;
}

static epd_memory_owner_t epd_service_owner_acquire(epd_service_t *svc, bool cleanup) {
    if (!svc) return EPD_MEMORY_OWNER_INVALID;
    if (!cleanup && epd_service_cancelled(svc)) return EPD_MEMORY_OWNER_INVALID;
    if (cleanup) g_retained_cleanup_refs++;
    return cleanup ? EPD_MEMORY_OWNER_CLEANUP : EPD_MEMORY_OWNER_WORKER;
}

static epd_memory_owner_t epd_memory_owner_enter(epd_memory_owner_t owner) {
    if (owner == EPD_MEMORY_OWNER_INVALID) return EPD_MEMORY_OWNER_INVALID;
    epd_memory_owner_t prev = g_current_owner;
    g_current_owner = owner;
    return prev;
}

static void epd_memory_owner_leave(epd_memory_owner_t previous) {
    assert(previous != EPD_MEMORY_OWNER_INVALID);
    g_current_owner = previous;
}

static void epd_memory_owner_release(epd_memory_owner_t owner) {
    if (owner == EPD_MEMORY_OWNER_CLEANUP) {
        assert(g_retained_cleanup_refs > 0);
        g_retained_cleanup_refs--;
    }
}

static bool epd_service_cleanup_hold(epd_service_t *svc) {
    /* Exact app_service.c:850-870 preconditions */
    if (!svc || g_current_owner != EPD_MEMORY_OWNER_CLEANUP) return false;
    if (!svc->framework_dirty) return false;
    if (svc->cleanup_retry && (int32_t)(g_now_ms - svc->cleanup_retry_deadline) < 0) return false;
    svc->cleanup_holds++;
    svc->cleanup_sleep_held = true;
    svc->reclaim_work_revision++;
    svc->cleanup_retry = true;
    svc->cleanup_retry_ms = svc->cleanup_retry_ms ? (svc->cleanup_retry_ms < 2500u ? svc->cleanup_retry_ms * 2u : 5000u) : 500u;
    svc->cleanup_retry_deadline = g_now_ms + svc->cleanup_retry_ms;
    return true;
}

static void epd_service_cleanup_release(epd_service_t *svc) {
    assert(svc && svc->cleanup_holds > 0);
    svc->cleanup_holds--;
    if (!svc->cleanup_holds) svc->cleanup_sleep_held = false;
}

static bool storage_app_available(const char *id) {
    return strcmp(id, "pmapp") == 0 && g_storage_available;
}

static bool storage_app_path(char *out, size_t size, const char *id, storage_app_area_t area, const char *rel) {
    (void)area;
    int n = snprintf(out, size, "/data/%s/%s", id, rel);
    return n > 0 && (size_t)n < size;
}

static bool storage_mkdirs(const char *path) {
    /* Verify example never passes state.bin file path into storage_mkdirs */
    assert(strstr(path, "state.bin") == NULL);
    return g_storage_available;
}

static bool storage_record_save(const char *path, uint32_t magic, uint32_t ver, const void *data, size_t size) {
    assert(strstr(path, "state.bin") != NULL);
    assert(magic == 0x504D4150u && ver == 1u && size == sizeof(uint32_t));
    if (g_mid_save_hook) {
        void (*fn)(void) = g_mid_save_hook;
        g_mid_save_hook = NULL;
        fn();
    }
    if (g_fail_next_saves > 0) {
        g_fail_next_saves--;
        return false;
    }
    g_write_calls++;
    memcpy(&g_last_written_val, data, sizeof(uint32_t));
    return true;
}
"""

HARNESS_FOOTER = r"""
static bool simulate_service_flush(epd_service_t *svc) {
    if (svc->worker_done && !svc->framework_dirty && !svc->reclaim_holds && !svc->cleanup_holds) {
        return true;
    }
    if (svc->cleanup_holds) return false;
    uint32_t rev = svc->reclaim_work_revision;
    epd_memory_owner_t prev = epd_memory_owner_enter(EPD_MEMORY_OWNER_CLEANUP);
    bool saved = epd_app_background.flush();
    epd_memory_owner_leave(prev);
    saved = saved && rev == svc->reclaim_work_revision && !svc->cleanup_holds && !svc->reclaim_holds;
    if (saved) {
        svc->saved_work_revision = rev;
        svc->framework_dirty = false;
        svc->cleanup_retry = false;
        svc->cleanup_retry_ms = 0;
    }
    return saved;
}

static void reset_env(epd_service_t *svc) {
    memset(svc, 0, sizeof(*svc));
    g_service = NULL;
    g_dirty = false;
    g_saving = false;
    g_counter = 0;
    g_saved_counter = 0;
    g_now_ms = 1000;
    g_current_owner = EPD_MEMORY_OWNER_WORKER;
    g_retained_cleanup_refs = 0;
    g_storage_available = true;
    g_fail_next_saves = 0;
    g_write_calls = 0;
    g_last_written_val = 0;
    g_mid_save_hook = NULL;
    g_before_first_wait_hook = NULL;
    g_before_wait_fired = false;
}

/* Scenario 1: Dirty -> immediate STOP before worker runs (the exact re-audit P1 bug!) */
static void hook_dirty_then_immediate_stop(epd_service_t *svc) {
    assert(pmapp_record_step(7) == true);
    assert(g_dirty == true && svc->framework_dirty == true);
    /* Service manager sets stopping = true and sends EPD_SERVICE_STOP before worker wakes */
    svc->stopping = true;
    svc->pending_events |= EPD_SERVICE_STOP;
    /* Any new step after STOP must be rejected */
    assert(pmapp_record_step(99) == false);
}

/* Scenario 2: Dirty -> immediate STOP + first save fails transiently -> 500 ms backoff retry */
static void hook_dirty_stop_with_transient_fail(epd_service_t *svc) {
    assert(pmapp_record_step(42) == true);
    g_fail_next_saves = 1;
    svc->stopping = true;
    svc->pending_events |= EPD_SERVICE_STOP;
}

/* Scenario 3: Normal save with concurrent mutation mid-write */
static void hook_mutate_mid_write(void) {
    assert(pmapp_record_step(5) == true);
}
static void hook_start_normal_work(epd_service_t *svc) {
    (void)svc;
    assert(pmapp_record_step(10) == true);
    g_mid_save_hook = hook_mutate_mid_write;
}

int main(void) {
    epd_service_t svc;

    /* Test 1: Dirty -> immediate STOP */
    reset_env(&svc);
    g_before_first_wait_hook = hook_dirty_then_immediate_stop;
    epd_app_background.run(&svc);
    svc.worker_done = true;
    assert(g_service == NULL);
    assert(g_write_calls == 1);
    assert(g_last_written_val == 7);
    assert(g_dirty == false);
    assert(g_retained_cleanup_refs == 0 && svc.cleanup_holds == 0 && !svc.cleanup_sleep_held);
    assert(simulate_service_flush(&svc) == true);
    assert(svc.framework_dirty == false);

    /* Test 2: Dirty -> immediate STOP + transient write failure -> 500 ms retry */
    reset_env(&svc);
    g_before_first_wait_hook = hook_dirty_stop_with_transient_fail;
    epd_app_background.run(&svc);
    svc.worker_done = true;
    assert(g_write_calls == 1);
    assert(g_last_written_val == 42);
    assert(g_dirty == false);
    assert(simulate_service_flush(&svc) == true);
    assert(svc.framework_dirty == false);

    /* Test 3: Concurrent mutation during active write triggers second write before clean exit */
    reset_env(&svc);
    g_before_first_wait_hook = hook_start_normal_work;
    epd_app_background.run(&svc);
    svc.worker_done = true;
    assert(g_write_calls == 2);
    assert(g_last_written_val == 15);
    assert(g_dirty == false && !svc.sleep_held);
    assert(simulate_service_flush(&svc) == true);
    assert(svc.framework_dirty == false);

    printf("PASS power-management host execution scenarios\n");
    return 0;
}
"""


def strip_includes(code: str) -> str:
    return re.sub(r"^[ \t]*#[ \t]*include[^\n]*\n", "", code, flags=re.MULTILINE)


def find_host_c_compiler():
    for cc in ("gcc", "clang", "cc"):
        found = shutil.which(cc)
        if found:
            return ("unix", found)
    cl = shutil.which("cl")
    if cl:
        return ("msvc", cl)
    # Try locating MSVC via vswhere on Windows (same as tests/sap_preflight/run.py)
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if os.name == "nt" and vswhere.is_file():
        res = subprocess.run(
            [str(vswhere), "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
            capture_output=True, text=True, encoding="utf-8", errors="replace"
        )
        inst = res.stdout.strip()
        if inst:
            vcvars = Path(inst) / "VC/Auxiliary/Build/vcvars64.bat"
            if vcvars.is_file():
                return ("vcvars", str(vcvars))
    return None


def main() -> int:
    compiler = find_host_c_compiler()
    if compiler is None:
        if os.environ.get("DOCS_REQUIRE_C_CHECK") == "1":
            sys.stderr.write("Host C compiler required by DOCS_REQUIRE_C_CHECK=1 but none found.\n")
            return 1
        print("Skipped host execution check for power-management.md (no host C compiler).")
        return 0

    kind, tool = compiler
    for locale, rel in (
        ("zh", "content/services/power-management.md"),
        ("en", "content-en/services/power-management.md"),
    ):
        md_text = (DOCS_ROOT / rel).read_text(encoding="utf-8")
        c_blocks = re.findall(r"```c\r?\n([\s\S]*?)```", md_text)
        assert c_blocks, f"No C blocks in {rel}"
        example = strip_includes(c_blocks[-1])
        full_src = HARNESS_HEADER + "\n" + example + "\n" + HARNESS_FOOTER

        with tempfile.TemporaryDirectory(prefix=f"pm-doc-{locale}-") as tmp:
            tmpdir = Path(tmp)
            src_c = tmpdir / "test_pm.c"
            exe = tmpdir / ("test_pm.exe" if os.name == "nt" else "test_pm")
            src_c.write_text(full_src, encoding="utf-8")

            if kind == "unix":
                subprocess.run([tool, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(src_c), "-o", str(exe)], check=True)
            elif kind == "msvc":
                subprocess.run([tool, "/nologo", "/utf-8", "/W4", "/WX", str(src_c), f"/Fe:{exe}"], cwd=tmpdir, check=True)
            else:
                bat = tmpdir / "build_pm.bat"
                bat.write_text(
                    f'@echo off\ncall "{tool}" >nul || exit /b 1\ncl /nologo /utf-8 /W4 /WX "{src_c}" /Fe:"{exe}"\n',
                    encoding="utf-8",
                )
                subprocess.run(["cmd.exe", "/d", "/c", str(bat)], cwd=tmpdir, check=True)

            out = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            assert "PASS power-management host execution scenarios" in out.stdout, out.stdout
            print(f"[{locale}] {out.stdout.strip()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
