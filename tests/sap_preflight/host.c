/* Host harness exercising real app_package.c streaming ELF32 import & target preflight. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _MSC_VER
#include <io.h>
#include <direct.h>
#define open(p, f) _open((p), (f) | _O_BINARY)
#define close _close
#define read(fd, buf, n) _read((fd), (buf), (unsigned)(n))
#define lseek _lseek
#else
#include <unistd.h>
#endif

#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif

#define EPD_HOST_TEST 1
#define EPD_APP_TARGET "sf32lb57-epd-gyd7n6_hcpu"
#define EPD_APP_ABI 2u
#define EPD_PACKAGE_FORMAT 1u
#define GUI_APP_ID_MAX_LEN 16
#define EPD_APP_H 1
#define APP_MODULE_H 1
#define RT_NAME_MAX 8
#define STORAGE_FLASH_ROOT "/flash"
#define STORAGE_SD_ROOT "/sdcard"

typedef int rt_base_t;
typedef int rt_err_t;
typedef uint32_t rt_uint32_t;
typedef void *rt_thread_t;
typedef enum { EPD_APP_SRAM = 0, EPD_APP_PSRAM = 1 } epd_app_memory_t;
#define EPD_MEMORY_H 1
typedef enum { STORAGE_FLASH, STORAGE_SD, STORAGE_COUNT } storage_volume_t;
typedef struct { int unused; } lv_image_dsc_t;
typedef struct { int unused; } DIR;
struct dirent { char d_name[256]; };

static const lv_image_dsc_t ui_icon_album = {0};
static int host_rt_errno;
static int rt_get_errno(void) { return host_rt_errno; }
static void rt_set_errno(int e) { host_rt_errno = e; }
static rt_base_t rt_hw_interrupt_disable(void) { return 0; }
static void rt_hw_interrupt_enable(rt_base_t l) { (void)l; }
static void *epd_app_alloc(size_t n, epd_app_memory_t region) { (void)region; return malloc(n); }
static void epd_app_free(void *p) { free(p); }
static void *rt_malloc(size_t n) { return malloc(n); }
static void rt_free(void *p) { free(p); }
static const char *storage_path_root(const char *p) { (void)p; return STORAGE_FLASH_ROOT; }
static bool storage_path_available(const char *p) { (void)p; return true; }
static bool storage_available(storage_volume_t v) { (void)v; return true; }
static bool storage_apps_enabled(storage_volume_t v) { (void)v; return true; }
static bool storage_changing(void) { return false; }
static bool storage_release_requested(void) { return false; }
static uint32_t storage_card_session(void) { return 1; }
static uint32_t storage_revision(void) { return 1; }
static bool storage_session_valid(storage_volume_t v, uint32_t s) { return v == STORAGE_FLASH || s == 1; }
static bool storage_file_writers(const char *p) { (void)p; return false; }
static uint32_t storage_path_revision(const char *p) { (void)p; return 1; }
static int app_module_verified(const char *r, const char *i, const char *l, size_t *p)
{ (void)r; (void)i; (void)l; (void)p; return 0; }

static void storage_lock(void) {}
static void storage_unlock(void) {}
static DIR *opendir(const char *p) { (void)p; return NULL; }
static struct dirent *readdir(DIR *d) { (void)d; return NULL; }
static int closedir(DIR *d) { (void)d; return 0; }

static const char *const exported_symbols[] = {
    "rt_kprintf",
    "epd_app_alloc",
    "epd_app_free",
    "lv_label_set_text",
    "gui_app_regist_msg_handler_ext",
    "optional_present_weak",
    "epd_memory_credit_commit", /* Intentionally present to prove private denylist overrides it! */
};

static bool host_symbol_exported(const char *name)
{
    for (size_t i = 0; i < sizeof(exported_symbols) / sizeof(exported_symbols[0]); ++i)
        if (!strcmp(exported_symbols[i], name)) return true;
    return false;
}
#define EPD_HOST_SYMBOL_RESOLVER host_symbol_exported

#include "epd_json.c"
#include "app_package.c"

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "usage: %s <verify|imports> <root> <app_id>\n", argv[0]);
        return 2;
    }
    epd_json_init();
    const char *mode = argv[1];
    const char *root = argv[2];
    const char *app_id = argv[3];
    if (!strcmp(mode, "imports"))
    {
        char missing[64] = {0};
        app_package_status_t st = app_package_check_imports(root, app_id, missing, sizeof(missing));
        printf("status=%d missing=%s\n", (int)st, missing);
        return 0;
    }
    if (!strcmp(mode, "verify"))
    {
        size_t peak = 0;
        app_package_status_t st = app_package_verify(root, app_id, false, &peak);
        printf("status=%d peak=%zu\n", (int)st, peak);
        return 0;
    }
    return 2;
}
