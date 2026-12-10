/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_crash_capture.h"
#include "epd_device_id.h"
#include "epd_memory.h"
#include "system_info.h"
#include "system_time.h"
#include "storage.h"
#include "ui/platform/app_recovery.h"
#include "mem_section.h"
#include <rtthread.h>
#include <rthw.h>
#include <rtm.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef RT_USING_ULOG
#include <ulog.h>
#endif

#ifdef SOC_SF32LB57X
#include "bf0_hal.h"
#include "mem_map.h"
#include "register.h"
#endif

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
#include <finsh.h>
#endif

#define CRASH_MAGIC      0x45504443u /* "EPDC" */
#define ULOG_RING_MAGIC  0x4550444Cu /* "EPDL" */
#define CRASH_SCHEMA_VER 1u
#define CRASH_STACK_WORDS 256u
#define CRASH_BT_MAX      16u
#define ULOG_RING_SIZE    12288u
#define CRASH_MAX_PENDING_FILES 5u
#define CRASH_SD_MAX_BYTES (10u * 1024u * 1024u)

#if (defined(__CC_ARM) && defined(__TARGET_FPU_VFP)) || \
    (defined(__CLANG_ARM) && defined(__VFP_FP__) && !defined(__SOFTFP__)) || \
    (defined(__ICCARM__) && defined(__ARMVFP__)) || \
    (defined(__GNUC__) && defined(__VFP_FP__) && !defined(__SOFTFP__))
#define EPD_USE_FPU 1
#else
#define EPD_USE_FPU 0
#endif

struct epd_exc_stack_frame
{
    rt_uint32_t r0, r1, r2, r3, r12, lr, pc, psr;
};

struct epd_stack_frame
{
#if EPD_USE_FPU
    rt_uint32_t flag;
#endif
    rt_uint32_t psplim;
    rt_uint32_t r4, r5, r6, r7, r8, r9, r10, r11;
    struct epd_exc_stack_frame exc;
};

struct epd_exception_info
{
    rt_uint32_t exc_return;
    struct epd_stack_frame sf;
};

typedef struct
{
    char name[24];
    uint32_t text_base;
    uint32_t text_size;
    char version[16];
} epd_crash_mod_t;

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t pending;
    uint32_t crash_type;
    uint32_t reset_reason;
    uint32_t uptime_ms;
    uint32_t boot_count;
    uint32_t total_crash_count;
    uint32_t crash_loop_count;
    uint32_t last_crash_uptime_ms;
    uint32_t seq;

    uint32_t r[13];
    uint32_t sp;
    uint32_t lr;
    uint32_t pc;
    uint32_t psr;
    uint32_t cfsr;
    uint32_t hfsr;
    uint32_t mmfar;
    uint32_t bfar;
    uint32_t shcsr;
    uint32_t exc_return;

    char thread_name[16];
    char assert_expr[96];
    char assert_func[64];
    uint32_t assert_line;

    uint32_t bt_count;
    uint32_t bt_addrs[CRASH_BT_MAX];

    uint32_t stack_words;
    uint32_t stack_dump[CRASH_STACK_WORDS];

    uint32_t module_count;
    epd_crash_mod_t modules[EPD_CRASH_MAX_MODULES];

    char build_id[68];
    char fw_version[32];

    uint32_t crc32;
} epd_crash_record_t;

typedef struct
{
    uint32_t magic;
    uint32_t write_pos;
    uint32_t total_written;
    uint32_t dropped;
    char data[ULOG_RING_SIZE];
} epd_ulog_ring_t;

/* Placed in RETM_RAM1 .epd_crash_noinit (16 KB budget, survives soft reset). */
__attribute__((section(".epd_crash_noinit"), used, aligned(8)))
static epd_crash_record_t s_crash_rec;

__attribute__((section(".epd_crash_noinit"), used, aligned(8)))
static epd_ulog_ring_t s_ulog_ring;

_Static_assert(sizeof(epd_crash_record_t) + sizeof(epd_ulog_ring_t) <= 16384u,
               "epd_crash_noinit exceeds 16 KB budget");

/* Lock-free module table & ulog backend metadata in PSRAM (zero L1 SRAM cost). */
typedef struct
{
    volatile uint32_t seq;
    epd_crash_mod_t slots[EPD_CRASH_MAX_MODULES];
    uint32_t active_mask;
#ifdef RT_USING_ULOG
    struct ulog_backend backend;
    bool backend_registered;
#endif
    bool post_boot_done;
    bool in_crash;
    bool sd_mirror_pending;
} crash_runtime_t;

L2_RET_BSS_SECT_BEGIN(epd_crash_rt)
static crash_runtime_t s_rt L2_RET_BSS_SECT(epd_crash_rt);
L2_RET_BSS_SECT_END
static bool s_rt_zeroed;

static void ensure_rt_init(void)
{
    if (!s_rt_zeroed)
    {
        memset(&s_rt, 0, sizeof(s_rt));
        s_rt_zeroed = true;
    }
}

/* Pure software CRC32 (IEEE 802.3) — safe in HardFault / IRQ / no-RTOS context. */
static uint32_t sw_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

static uint32_t crash_record_crc(const epd_crash_record_t *rec)
{
    return sw_crc32(rec, offsetof(epd_crash_record_t, crc32));
}

static bool crash_record_valid(const epd_crash_record_t *rec)
{
    return rec->magic == CRASH_MAGIC &&
           rec->version == CRASH_SCHEMA_VER &&
           rec->crc32 == crash_record_crc(rec);
}

static void crash_clean_dcache(void)
{
#if defined(__DCACHE_PRESENT) && (__DCACHE_PRESENT == 1U)
    SCB_CleanDCache_by_Addr((uint32_t *)&s_crash_rec, (int32_t)sizeof(s_crash_rec));
    SCB_CleanDCache_by_Addr((uint32_t *)&s_ulog_ring, (int32_t)sizeof(s_ulog_ring));
#endif
}

static void safe_copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; ++i)
        dst[i] = src[i];
    dst[i] = '\0';
}

/* ---------- Secret-redacting ulog ring backend ---------- */

static void ulog_ring_append_raw(const char *buf, size_t len)
{
    if (s_ulog_ring.magic != ULOG_RING_MAGIC || s_ulog_ring.write_pos >= ULOG_RING_SIZE)
    {
        s_ulog_ring.magic = ULOG_RING_MAGIC;
        s_ulog_ring.write_pos = 0;
        s_ulog_ring.total_written = 0;
        s_ulog_ring.dropped = 0;
    }
    for (size_t i = 0; i < len; ++i)
    {
        s_ulog_ring.data[s_ulog_ring.write_pos] = buf[i];
        s_ulog_ring.write_pos = (s_ulog_ring.write_pos + 1u) % ULOG_RING_SIZE;
    }
    s_ulog_ring.total_written += (uint32_t)len;
}

static bool ascii_ci_starts(const char *s, size_t rem, const char *pat)
{
    size_t i = 0;
    while (pat[i])
    {
        if (i >= rem) return false;
        char a = s[i];
        char b = pat[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
        ++i;
    }
    return true;
}

static bool is_token_char(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '-' || c == '_' ||
           c == '.' || c == '/' || c == '+' || c == '=';
}

static void ulog_ring_append_redacted(const char *log, size_t len)
{
    static const char *const k_key_prefixes[] = {
        "api_key=", "api_key\":", "apikey=", "apikey\":",
        "secret=", "secret\":", "token=", "token\":",
        "password=", "password\":", "authorization:",
        "x-epd-sig:", "x-qweather-key:", "bearer "
    };
    char out[280];
    size_t out_len = 0;
    size_t i = 0;
    while (i < len && out_len + 16 < sizeof(out))
    {
        /* Detect sk-... keys directly */
        if (i + 3 < len && log[i] == 's' && log[i + 1] == 'k' && log[i + 2] == '-' && is_token_char(log[i + 3]))
        {
            memcpy(out + out_len, "sk-[REDACTED]", 13);
            out_len += 13;
            i += 3;
            while (i < len && is_token_char(log[i])) ++i;
            continue;
        }
        bool matched = false;
        for (size_t k = 0; k < sizeof(k_key_prefixes) / sizeof(k_key_prefixes[0]); ++k)
        {
            const char *pat = k_key_prefixes[k];
            size_t plen = strlen(pat);
            if (ascii_ci_starts(log + i, len - i, pat))
            {
                if (out_len + plen + 12 >= sizeof(out)) break;
                memcpy(out + out_len, log + i, plen);
                out_len += plen;
                i += plen;
                while (i < len && (log[i] == ' ' || log[i] == '"' || log[i] == '\''))
                {
                    if (out_len + 12 < sizeof(out)) out[out_len++] = log[i];
                    ++i;
                }
                memcpy(out + out_len, "[REDACTED]", 10);
                out_len += 10;
                while (i < len && log[i] != ' ' && log[i] != '\n' && log[i] != '\r' &&
                       log[i] != ',' && log[i] != '"' && log[i] != '\'' && log[i] != '&' && log[i] != '}')
                    ++i;
                matched = true;
                break;
            }
        }
        if (!matched)
            out[out_len++] = log[i++];
    }
    rt_base_t level = rt_hw_interrupt_disable();
    ulog_ring_append_raw(out, out_len);
    rt_hw_interrupt_enable(level);
}

#ifdef RT_USING_ULOG
static void epd_ulog_output(struct ulog_backend *backend, rt_uint32_t level,
                            const char *tag, rt_bool_t is_raw, const char *log, size_t len)
{
    (void)backend; (void)level; (void)tag; (void)is_raw;
    if (!log || len == 0) return;
    ulog_ring_append_redacted(log, len);
}
#endif

/* ---------- Lock-free loaded .so tracking ---------- */

void epd_crash_register_module(const char *name, uint32_t text_base,
                               uint32_t text_size, const char *version)
{
    if (!name || !name[0] || !text_base) return;
    ensure_rt_init();
    rt_base_t level = rt_hw_interrupt_disable();
    s_rt.seq++;
    int free_idx = -1;
    int match_idx = -1;
    for (int i = 0; i < (int)EPD_CRASH_MAX_MODULES; ++i)
    {
        if (s_rt.active_mask & (1u << i))
        {
            if (strncmp(s_rt.slots[i].name, name, sizeof(s_rt.slots[i].name)) == 0)
            {
                match_idx = i;
                break;
            }
        }
        else if (free_idx < 0)
        {
            free_idx = i;
        }
    }
    int idx = (match_idx >= 0) ? match_idx : free_idx;
    if (idx >= 0)
    {
        safe_copy_str(s_rt.slots[idx].name, sizeof(s_rt.slots[idx].name), name);
        s_rt.slots[idx].text_base = text_base;
        s_rt.slots[idx].text_size = text_size;
        safe_copy_str(s_rt.slots[idx].version, sizeof(s_rt.slots[idx].version),
                      (version && version[0]) ? version : "1.0.0");
        s_rt.active_mask |= (1u << idx);
    }
    s_rt.seq++;
    rt_hw_interrupt_enable(level);
}

void epd_crash_unregister_module(const char *name)
{
    if (!name || !name[0] || !s_rt_zeroed) return;
    rt_base_t level = rt_hw_interrupt_disable();
    s_rt.seq++;
    for (int i = 0; i < (int)EPD_CRASH_MAX_MODULES; ++i)
    {
        if ((s_rt.active_mask & (1u << i)) &&
            strncmp(s_rt.slots[i].name, name, sizeof(s_rt.slots[i].name)) == 0)
        {
            s_rt.active_mask &= ~(1u << i);
            memset(&s_rt.slots[i], 0, sizeof(s_rt.slots[i]));
            break;
        }
    }
    s_rt.seq++;
    rt_hw_interrupt_enable(level);
}

/* ---------- Core crash snapshot (called with IRQ disabled / fault context) ---------- */

static bool is_valid_ram_addr(uint32_t addr)
{
    /* HCPU SRAM0/1/2: 0x20000000..0x20100000, PSRAM: 0x60000000..0x61000000 */
    return (addr >= 0x20000000u && addr < 0x20100000u) ||
           (addr >= 0x60000000u && addr < 0x61000000u);
}

static bool is_plausible_code_addr(uint32_t addr)
{
    if ((addr & 1u) == 0u) return false; /* Thumb bit */
    uint32_t raw = addr & ~1u;
    /* Main firmware XIP Flash (HCPU ROM) */
    if (raw >= 0x12000000u && raw < 0x12B60000u) return true;
    /* RETM_RAM1 retained code */
    if (raw >= 0x2002F800u && raw < 0x20040000u) return true;
    /* Loaded .so modules in PSRAM */
    for (uint32_t i = 0; i < s_crash_rec.module_count; ++i)
    {
        uint32_t base = s_crash_rec.modules[i].text_base;
        uint32_t sz = s_crash_rec.modules[i].text_size;
        if (sz == 0) sz = 512u * 1024u;
        if (raw >= base && raw < base + sz) return true;
    }
    return false;
}

static void snapshot_common_prefix(epd_crash_type_t type)
{
    uint32_t prev_boot = crash_record_valid(&s_crash_rec) ? s_crash_rec.boot_count : 0u;
    uint32_t prev_crashes = crash_record_valid(&s_crash_rec) ? s_crash_rec.total_crash_count : 0u;
    uint32_t prev_loop = crash_record_valid(&s_crash_rec) ? s_crash_rec.crash_loop_count : 0u;
    uint32_t prev_seq = crash_record_valid(&s_crash_rec) ? s_crash_rec.seq : 0u;

    memset(&s_crash_rec, 0, sizeof(s_crash_rec));
    s_crash_rec.magic = CRASH_MAGIC;
    s_crash_rec.version = CRASH_SCHEMA_VER;
    s_crash_rec.pending = 1u;
    s_crash_rec.crash_type = (uint32_t)type;
    s_crash_rec.boot_count = prev_boot;
    s_crash_rec.total_crash_count = prev_crashes + 1u;
    s_crash_rec.crash_loop_count = prev_loop;
    s_crash_rec.seq = prev_seq + 1u;
    s_crash_rec.uptime_ms = (uint32_t)((uint64_t)rt_tick_get() * 1000u / RT_TICK_PER_SECOND);

#ifdef SOC_SF32LB57X
    s_crash_rec.cfsr = SCB->CFSR;
    s_crash_rec.hfsr = SCB->HFSR;
    s_crash_rec.mmfar = SCB->MMFAR;
    s_crash_rec.bfar = SCB->BFAR;
    s_crash_rec.shcsr = SCB->SHCSR;
#endif

    rt_thread_t cur = rt_thread_self();
    if (cur)
        safe_copy_str(s_crash_rec.thread_name, sizeof(s_crash_rec.thread_name), cur->name);
    else
        safe_copy_str(s_crash_rec.thread_name, sizeof(s_crash_rec.thread_name), "isr/none");

    safe_copy_str(s_crash_rec.build_id, sizeof(s_crash_rec.build_id), system_info_build_id());
    system_info_t si;
    system_info_identity(&si);
    safe_copy_str(s_crash_rec.fw_version, sizeof(s_crash_rec.fw_version), si.ui_version);

    /* Copy loaded .so module table (lock-free, safe even if PSRAM valid). */
    s_crash_rec.module_count = 0;
    if (s_rt_zeroed)
    {
        for (int i = 0; i < (int)EPD_CRASH_MAX_MODULES && s_crash_rec.module_count < EPD_CRASH_MAX_MODULES; ++i)
        {
            if (s_rt.active_mask & (1u << i))
                s_crash_rec.modules[s_crash_rec.module_count++] = s_rt.slots[i];
        }
    }
}

static void capture_stack_and_backtrace(uint32_t sp, uint32_t pc, uint32_t lr)
{
    s_crash_rec.bt_count = 0;
    if (pc && s_crash_rec.bt_count < CRASH_BT_MAX)
        s_crash_rec.bt_addrs[s_crash_rec.bt_count++] = pc & ~1u;
    if (lr && lr != 0xFFFFFFFFu && (lr & 0xF0000000u) != 0xF0000000u &&
        s_crash_rec.bt_count < CRASH_BT_MAX)
        s_crash_rec.bt_addrs[s_crash_rec.bt_count++] = (lr & ~1u) >= 4u ? (lr & ~1u) - 4u : (lr & ~1u);

    s_crash_rec.stack_words = 0;
    if (!is_valid_ram_addr(sp) || (sp & 3u) != 0u) return;

    const uint32_t *ptr = (const uint32_t *)(uintptr_t)sp;
    for (uint32_t i = 0; i < CRASH_STACK_WORDS; ++i)
    {
        uint32_t addr = sp + i * 4u;
        if (!is_valid_ram_addr(addr)) break;
        uint32_t w = ptr[i];
        s_crash_rec.stack_dump[i] = w;
        s_crash_rec.stack_words = i + 1u;
        if (s_crash_rec.bt_count < CRASH_BT_MAX && is_plausible_code_addr(w))
        {
            uint32_t cand = (w & ~1u) >= 4u ? (w & ~1u) - 4u : (w & ~1u);
            bool dup = false;
            for (uint32_t j = 0; j < s_crash_rec.bt_count; ++j)
                if (s_crash_rec.bt_addrs[j] == cand) { dup = true; break; }
            if (!dup) s_crash_rec.bt_addrs[s_crash_rec.bt_count++] = cand;
        }
    }
}

static void finalize_and_reset(void)
{
    s_crash_rec.crc32 = crash_record_crc(&s_crash_rec);
    crash_clean_dcache();
    rt_kprintf("\n[epd_crash] captured type=%lu pc=0x%08lx lr=0x%08lx sp=0x%08lx thr=%s — resetting\n",
               (unsigned long)s_crash_rec.crash_type,
               (unsigned long)s_crash_rec.pc,
               (unsigned long)s_crash_rec.lr,
               (unsigned long)s_crash_rec.sp,
               s_crash_rec.thread_name);
    rt_kprintf("[epd_crash] cfsr=0x%08lx mmfar=0x%08lx r0=0x%08lx bt=0x%08lx,0x%08lx,0x%08lx,0x%08lx,0x%08lx,0x%08lx\n",
               (unsigned long)s_crash_rec.cfsr,
               (unsigned long)s_crash_rec.mmfar,
               (unsigned long)s_crash_rec.r[0],
               (unsigned long)(s_crash_rec.bt_count > 2 ? s_crash_rec.bt_addrs[2] : 0),
               (unsigned long)(s_crash_rec.bt_count > 3 ? s_crash_rec.bt_addrs[3] : 0),
               (unsigned long)(s_crash_rec.bt_count > 4 ? s_crash_rec.bt_addrs[4] : 0),
               (unsigned long)(s_crash_rec.bt_count > 5 ? s_crash_rec.bt_addrs[5] : 0),
               (unsigned long)(s_crash_rec.bt_count > 6 ? s_crash_rec.bt_addrs[6] : 0),
               (unsigned long)(s_crash_rec.bt_count > 7 ? s_crash_rec.bt_addrs[7] : 0));
#ifdef SOC_SF32LB57X
    NVIC_SystemReset();
#else
    rt_hw_cpu_reset();
#endif
    while (1) {}
}

/* ---------- Linker-wrapped HardFault / MemManage / Assert hooks ---------- */

static void capture_cpu_exception(epd_crash_type_t type, struct epd_exception_info *info)
{
    rt_hw_interrupt_disable();
    if (s_rt_zeroed && s_rt.in_crash)
    {
#ifdef SOC_SF32LB57X
        NVIC_SystemReset();
#endif
        while (1) {}
    }
    if (s_rt_zeroed) s_rt.in_crash = true;

    snapshot_common_prefix(type);
    if (info)
    {
        s_crash_rec.exc_return = info->exc_return;
        s_crash_rec.r[0]  = info->sf.exc.r0;
        s_crash_rec.r[1]  = info->sf.exc.r1;
        s_crash_rec.r[2]  = info->sf.exc.r2;
        s_crash_rec.r[3]  = info->sf.exc.r3;
        s_crash_rec.r[4]  = info->sf.r4;
        s_crash_rec.r[5]  = info->sf.r5;
        s_crash_rec.r[6]  = info->sf.r6;
        s_crash_rec.r[7]  = info->sf.r7;
        s_crash_rec.r[8]  = info->sf.r8;
        s_crash_rec.r[9]  = info->sf.r9;
        s_crash_rec.r[10] = info->sf.r10;
        s_crash_rec.r[11] = info->sf.r11;
        s_crash_rec.r[12] = info->sf.exc.r12;
        s_crash_rec.lr    = info->sf.exc.lr;
        s_crash_rec.pc    = info->sf.exc.pc;
        s_crash_rec.psr   = info->sf.exc.psr;

        uint32_t orig_sp;
        if (info->exc_return & 0x10u)
            orig_sp = (uint32_t)(uintptr_t)(&info->sf.exc + 1);
        else
            orig_sp = (uint32_t)(uintptr_t)&info->sf.exc + 8u * 4u + 18u * 4u;
        if (info->sf.exc.psr & 0x200u)
            orig_sp += 4u;
        s_crash_rec.sp = orig_sp;
        capture_stack_and_backtrace(orig_sp, s_crash_rec.pc, s_crash_rec.lr);
    }
    finalize_and_reset();
}

void __wrap_rt_hw_hard_fault_exception(void *exception_info)
{
    capture_cpu_exception(EPD_CRASH_HARDFAULT, (struct epd_exception_info *)exception_info);
}

void __wrap_rt_hw_mem_manage_exception(void *exception_info)
{
    capture_cpu_exception(EPD_CRASH_MEMMANAGE, (struct epd_exception_info *)exception_info);
}

static void capture_assert_common(const char *expr, const char *func, uint32_t line, uint32_t lr_addr)
{
    rt_hw_interrupt_disable();
    if (s_rt_zeroed && s_rt.in_crash)
    {
#ifdef SOC_SF32LB57X
        NVIC_SystemReset();
#endif
        while (1) {}
    }
    if (s_rt_zeroed) s_rt.in_crash = true;

    uint32_t cur_sp = 0;
#if defined(__GNUC__) && (defined(__arm__) || defined(__thumb__))
    __asm__ volatile ("mov %0, sp" : "=r"(cur_sp));
#endif
    snapshot_common_prefix(EPD_CRASH_ASSERT);
    safe_copy_str(s_crash_rec.assert_expr, sizeof(s_crash_rec.assert_expr), expr);
    safe_copy_str(s_crash_rec.assert_func, sizeof(s_crash_rec.assert_func), func);
    s_crash_rec.assert_line = line;
    s_crash_rec.sp = cur_sp;
    s_crash_rec.lr = lr_addr;
    s_crash_rec.pc = lr_addr;
    capture_stack_and_backtrace(cur_sp, lr_addr, lr_addr);
    finalize_and_reset();
}

void __wrap_rt_assert_handler(const char *ex_string, const char *func, rt_size_t line)
{
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
    capture_assert_common(ex_string, func, (uint32_t)line, caller);
}

void __wrap___assert_func(const char *file, int line, const char *func, const char *failedexpr)
{
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
    capture_assert_common(failedexpr ? failedexpr : file,
                          func ? func : (file ? file : "assert"),
                          (uint32_t)(line > 0 ? line : 0), caller);
}

static void epd_rt_assert_hook(const char *ex, const char *func, rt_size_t line)
{
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
    capture_assert_common(ex, func, (uint32_t)line, caller);
}

/* ---------- Post-boot JSON serialization & storage ---------- */

static const char *crash_type_name(uint32_t t)
{
    switch (t)
    {
    case EPD_CRASH_HARDFAULT: return "hardfault";
    case EPD_CRASH_MEMMANAGE: return "memmanage";
    case EPD_CRASH_ASSERT:    return "assert";
    case EPD_CRASH_WDT:       return "wdt";
    case EPD_CRASH_APP_ERROR: return "app_error";
    default:                  return "unknown";
    }
}

static void ensure_dir_exists(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) return;
    mkdir(path, 0755);
}

static size_t json_escape_append(char *dst, size_t cap, size_t pos, const char *src, size_t max_in)
{
    if (!src) return pos;
    for (size_t i = 0; i < max_in && src[i] && pos + 8 < cap; ++i)
    {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\')
        {
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        }
        else if (c == '\n') { dst[pos++] = '\\'; dst[pos++] = 'n'; }
        else if (c == '\r') { dst[pos++] = '\\'; dst[pos++] = 'r'; }
        else if (c == '\t') { dst[pos++] = '\\'; dst[pos++] = 't'; }
        else if (c < 0x20u)
        {
            int n = rt_snprintf(dst + pos, cap - pos, "\\u%04x", (unsigned)c);
            if (n > 0) pos += (size_t)n;
        }
        else
        {
            dst[pos++] = (char)c;
        }
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static void prune_directory(const char *dir_path, uint32_t max_files, uint64_t max_bytes)
{
    for (int pass = 0; pass < 16; ++pass)
    {
        DIR *d = opendir(dir_path);
        if (!d) return;
        uint32_t count = 0;
        uint64_t total_bytes = 0;
        char oldest[128] = {0};
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL)
        {
            if (ent->d_name[0] == '.') continue;
            if (strncmp(ent->d_name, "crash_", 6) != 0 && strncmp(ent->d_name, "err_", 4) != 0) continue;
            char full[192];
            rt_snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
            struct stat st;
            if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
            count++;
            total_bytes += (uint64_t)st.st_size;
            if (!oldest[0] || strcmp(ent->d_name, oldest) < 0)
                safe_copy_str(oldest, sizeof(oldest), ent->d_name);
        }
        closedir(d);
        if ((max_files == 0 || count <= max_files) && (max_bytes == 0 || total_bytes <= max_bytes))
            break;
        if (!oldest[0]) break;
        char rm_path[192];
        rt_snprintf(rm_path, sizeof(rm_path), "%s/%s", dir_path, oldest);
        unlink(rm_path);
    }
}

static bool write_text_file(const char *path, const char *buf, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    ssize_t w = write(fd, buf, len);
    if (w == (ssize_t)len) fsync(fd);
    close(fd);
    return w == (ssize_t)len;
}

static void extract_ulog_tail(char *dst, size_t cap)
{
    if (!dst || cap < 2) return;
    dst[0] = '\0';
    if (s_ulog_ring.magic != ULOG_RING_MAGIC || s_ulog_ring.total_written == 0)
        return;
    size_t avail = s_ulog_ring.total_written < ULOG_RING_SIZE ? s_ulog_ring.total_written : ULOG_RING_SIZE;
    size_t take = avail < (cap - 1u) ? avail : (cap - 1u);
    size_t start = (s_ulog_ring.write_pos + ULOG_RING_SIZE - take) % ULOG_RING_SIZE;
    for (size_t i = 0; i < take; ++i)
        dst[i] = s_ulog_ring.data[(start + i) % ULOG_RING_SIZE];
    dst[take] = '\0';
}

static void persist_crash_record(const epd_crash_record_t *rec)
{
    const size_t buf_cap = 16u * 1024u;
    char *json = epd_app_alloc(buf_cap, EPD_APP_PSRAM);
    if (!json) return;

    char *ulog_tail = epd_app_alloc(4096u, EPD_APP_PSRAM);
    if (ulog_tail) extract_ulog_tail(ulog_tail, 4096u);

    int64_t now_utc = system_time_get_utc();
    unsigned long now_u = (now_utc > 0) ? (unsigned long)now_utc : 0ul;
    size_t pos = 0;
    pos += (size_t)rt_snprintf(
        json + pos, buf_cap - pos,
        "{\"schema\":1,\"chip_id\":\"%s\",\"crash_type\":\"%s\",\"fw_version\":\"%s\","
        "\"build_id\":\"%s\",\"uptime_ms\":%lu,\"boot_count\":%lu,\"crash_loop_count\":%lu,"
        "\"reset_reason\":%lu,\"occurred_at\":%lu,\"thread\":\"%s\","
        "\"registers\":{\"r0\":\"0x%08lx\",\"r1\":\"0x%08lx\",\"r2\":\"0x%08lx\",\"r3\":\"0x%08lx\","
        "\"r4\":\"0x%08lx\",\"r5\":\"0x%08lx\",\"r6\":\"0x%08lx\",\"r7\":\"0x%08lx\","
        "\"r8\":\"0x%08lx\",\"r9\":\"0x%08lx\",\"r10\":\"0x%08lx\",\"r11\":\"0x%08lx\","
        "\"r12\":\"0x%08lx\",\"sp\":\"0x%08lx\",\"lr\":\"0x%08lx\",\"pc\":\"0x%08lx\","
        "\"psr\":\"0x%08lx\",\"exc_return\":\"0x%08lx\"},"
        "\"fault_regs\":{\"cfsr\":\"0x%08lx\",\"hfsr\":\"0x%08lx\",\"mmfar\":\"0x%08lx\","
        "\"bfar\":\"0x%08lx\",\"shcsr\":\"0x%08lx\"},",
        epd_device_id_get(),
        crash_type_name(rec->crash_type),
        rec->fw_version[0] ? rec->fw_version : "unknown",
        rec->build_id,
        (unsigned long)rec->uptime_ms,
        (unsigned long)rec->boot_count,
        (unsigned long)rec->crash_loop_count,
        (unsigned long)rec->reset_reason,
        now_u,
        rec->thread_name,
        (unsigned long)rec->r[0], (unsigned long)rec->r[1], (unsigned long)rec->r[2], (unsigned long)rec->r[3],
        (unsigned long)rec->r[4], (unsigned long)rec->r[5], (unsigned long)rec->r[6], (unsigned long)rec->r[7],
        (unsigned long)rec->r[8], (unsigned long)rec->r[9], (unsigned long)rec->r[10], (unsigned long)rec->r[11],
        (unsigned long)rec->r[12], (unsigned long)rec->sp, (unsigned long)rec->lr, (unsigned long)rec->pc,
        (unsigned long)rec->psr, (unsigned long)rec->exc_return,
        (unsigned long)rec->cfsr, (unsigned long)rec->hfsr, (unsigned long)rec->mmfar,
        (unsigned long)rec->bfar, (unsigned long)rec->shcsr);

    /* Assert info */
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\"assert\":{\"expr\":\"");
    pos = json_escape_append(json, buf_cap, pos, rec->assert_expr, sizeof(rec->assert_expr));
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\",\"func\":\"");
    pos = json_escape_append(json, buf_cap, pos, rec->assert_func, sizeof(rec->assert_func));
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\",\"line\":%lu},", (unsigned long)rec->assert_line);

    /* Backtrace addresses */
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\"backtrace\":[");
    for (uint32_t i = 0; i < rec->bt_count && i < CRASH_BT_MAX && pos + 20 < buf_cap; ++i)
    {
        pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "%s\"0x%08lx\"",
                                   i ? "," : "", (unsigned long)rec->bt_addrs[i]);
    }
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "],");

    /* Loaded .so modules */
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\"loaded_modules\":[");
    for (uint32_t i = 0; i < rec->module_count && i < EPD_CRASH_MAX_MODULES && pos + 128 < buf_cap; ++i)
    {
        pos += (size_t)rt_snprintf(
            json + pos, buf_cap - pos,
            "%s{\"name\":\"%s\",\"text_base\":\"0x%08lx\",\"text_size\":%lu,\"version\":\"%s\"}",
            i ? "," : "",
            rec->modules[i].name,
            (unsigned long)rec->modules[i].text_base,
            (unsigned long)rec->modules[i].text_size,
            rec->modules[i].version);
    }
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "],");

    /* Stack words (up to 64 words = 256 bytes in JSON to stay compact) */
    uint32_t sw = rec->stack_words < 64u ? rec->stack_words : 64u;
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\"stack_words\":[");
    for (uint32_t i = 0; i < sw && pos + 16 < buf_cap; ++i)
    {
        pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "%s\"0x%08lx\"",
                                   i ? "," : "", (unsigned long)rec->stack_dump[i]);
    }
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "],\"ulog_tail\":\"");
    if (ulog_tail)
        pos = json_escape_append(json, buf_cap, pos, ulog_tail, 3800u);
    pos += (size_t)rt_snprintf(json + pos, buf_cap - pos, "\"}");

    if (ulog_tail) epd_app_free(ulog_tail);

    char fname[64];
    rt_snprintf(fname, sizeof(fname), "crash_%08lu.json", (unsigned long)rec->seq);

    storage_lock();
    ensure_dir_exists("/flash/system");
    ensure_dir_exists(EPD_CRASH_PENDING_DIR);
    char flash_path[160];
    rt_snprintf(flash_path, sizeof(flash_path), "%s/%s", EPD_CRASH_PENDING_DIR, fname);
    (void)write_text_file(flash_path, json, pos);
    prune_directory(EPD_CRASH_PENDING_DIR, CRASH_MAX_PENDING_FILES, 0);

    if (storage_card_io_available())
    {
        ensure_dir_exists(EPD_CRASH_SD_LOG_DIR);
        char sd_path[160];
        rt_snprintf(sd_path, sizeof(sd_path), "%s/%s", EPD_CRASH_SD_LOG_DIR, fname);
        (void)write_text_file(sd_path, json, pos);
        prune_directory(EPD_CRASH_SD_LOG_DIR, 64u, CRASH_SD_MAX_BYTES);
    }
    else
    {
        s_rt.sd_mirror_pending = true;
    }
    storage_unlock();

    rt_kprintf("[epd_crash] persisted %s (%u bytes) type=%s pc=0x%08lx\n",
               fname, (unsigned)pos, crash_type_name(rec->crash_type), (unsigned long)rec->pc);
    epd_app_free(json);
}

void epd_crash_capture_post_boot(void)
{
    ensure_rt_init();
    if (s_rt.post_boot_done) return;
    s_rt.post_boot_done = true;

    bool valid = crash_record_valid(&s_crash_rec);
    if (!valid)
    {
        memset(&s_crash_rec, 0, sizeof(s_crash_rec));
        s_crash_rec.magic = CRASH_MAGIC;
        s_crash_rec.version = CRASH_SCHEMA_VER;
        s_crash_rec.boot_count = 1u;
    }
    else
    {
        s_crash_rec.boot_count++;
        if (s_crash_rec.pending)
        {
            /* 3-in-60s crash-loop guard -> auto arm app recovery on next boot. */
            if (s_crash_rec.uptime_ms < 60000u)
                s_crash_rec.crash_loop_count++;
            else
                s_crash_rec.crash_loop_count = 1u;

            if (s_crash_rec.crash_loop_count >= 3u)
            {
                rt_kprintf("[epd_crash] crash loop (%lu consecutive <60s) -> arming safe recovery\n",
                           (unsigned long)s_crash_rec.crash_loop_count);
                (void)app_recovery_set_next_boot(true);
            }

            epd_crash_record_t copy = s_crash_rec;
            /* Clear pending and refresh CRC/cache BEFORE persisting so a fault in persistence
             * can never trigger an infinite boot loop. */
            s_crash_rec.pending = 0u;
            s_crash_rec.crc32 = crash_record_crc(&s_crash_rec);
            crash_clean_dcache();
            persist_crash_record(&copy);
        }
        else
        {
            s_crash_rec.crash_loop_count = 0u;
        }
    }
    s_crash_rec.crc32 = crash_record_crc(&s_crash_rec);
    crash_clean_dcache();

    /* Reset ulog ring for this fresh boot. */
    rt_base_t level = rt_hw_interrupt_disable();
    s_ulog_ring.magic = ULOG_RING_MAGIC;
    s_ulog_ring.write_pos = 0;
    s_ulog_ring.total_written = 0;
    s_ulog_ring.dropped = 0;
    rt_hw_interrupt_enable(level);

#ifdef RT_USING_ULOG
    if (!s_rt.backend_registered)
    {
        memset(&s_rt.backend, 0, sizeof(s_rt.backend));
        s_rt.backend.output = epd_ulog_output;
        if (ulog_backend_register(&s_rt.backend, "epd_crsh", RT_FALSE) == RT_EOK)
            s_rt.backend_registered = true;
    }
#endif

    /* Override bf0_common.c INIT_APP_EXPORT assert hook with our RETM capture hook. */
    rt_assert_set_hook(epd_rt_assert_hook);
    if (epd_crash_pending_count() > 0u)
        s_rt.sd_mirror_pending = true;
}

void epd_crash_mirror_pending_to_sd(void)
{
    if (!s_rt_zeroed || !s_rt.sd_mirror_pending) return;
    if (!storage_card_io_available()) return;

    char *buf = epd_app_alloc(16u * 1024u, EPD_APP_PSRAM);
    if (!buf) return;

    bool mirrored_any = false;
    storage_lock();
    if (storage_card_io_available())
    {
        ensure_dir_exists(EPD_CRASH_SD_LOG_DIR);
        DIR *d = opendir(EPD_CRASH_PENDING_DIR);
        if (d)
        {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL)
            {
                if (strncmp(ent->d_name, "crash_", 6) != 0 && strncmp(ent->d_name, "err_", 4) != 0)
                    continue;
                char src[160], dst[160];
                rt_snprintf(src, sizeof(src), "%s/%s", EPD_CRASH_PENDING_DIR, ent->d_name);
                rt_snprintf(dst, sizeof(dst), "%s/%s", EPD_CRASH_SD_LOG_DIR, ent->d_name);
                struct stat st_dst;
                if (stat(dst, &st_dst) == 0) continue;
                int fd = open(src, O_RDONLY);
                if (fd < 0) continue;
                ssize_t r = read(fd, buf, 16u * 1024u);
                close(fd);
                if (r > 0 && write_text_file(dst, buf, (size_t)r))
                    mirrored_any = true;
            }
            closedir(d);
        }
        if (mirrored_any)
            prune_directory(EPD_CRASH_SD_LOG_DIR, 64u, CRASH_SD_MAX_BYTES);
        s_rt.sd_mirror_pending = false;
    }
    storage_unlock();
    epd_app_free(buf);
}

void epd_error_report(const char *app_id, const char *category, const char *detail)
{
    ensure_rt_init();
    if (!category || !category[0]) return;

    const size_t cap = 2048u;
    char *json = epd_app_alloc(cap, EPD_APP_PSRAM);
    if (!json) return;

    system_info_t si;
    system_info_identity(&si);
    int64_t now_utc = system_time_get_utc();
    unsigned long now_u = (now_utc > 0) ? (unsigned long)now_utc : 0ul;
    uint32_t seq = ++s_crash_rec.seq;
    s_crash_rec.crc32 = crash_record_crc(&s_crash_rec);

    size_t pos = 0;
    pos += (size_t)rt_snprintf(
        json + pos, cap - pos,
        "{\"schema\":1,\"chip_id\":\"%s\",\"crash_type\":\"app_error\",\"fw_version\":\"%s\","
        "\"build_id\":\"%s\",\"uptime_ms\":%lu,\"occurred_at\":%lu,\"app_id\":\"",
        epd_device_id_get(),
        si.ui_version,
        system_info_build_id(),
        (unsigned long)((uint64_t)rt_tick_get() * 1000u / RT_TICK_PER_SECOND),
        now_u);
    pos = json_escape_append(json, cap, pos, app_id ? app_id : "system", 32u);
    pos += (size_t)rt_snprintf(json + pos, cap - pos, "\",\"category\":\"");
    pos = json_escape_append(json, cap, pos, category, 64u);
    pos += (size_t)rt_snprintf(json + pos, cap - pos, "\",\"detail\":\"");
    pos = json_escape_append(json, cap, pos, detail ? detail : "", 512u);
    pos += (size_t)rt_snprintf(json + pos, cap - pos, "\"}");

    char fname[64];
    rt_snprintf(fname, sizeof(fname), "err_%08lu.json", (unsigned long)seq);

    storage_lock();
    ensure_dir_exists("/flash/system");
    ensure_dir_exists(EPD_CRASH_PENDING_DIR);
    char flash_path[160];
    rt_snprintf(flash_path, sizeof(flash_path), "%s/%s", EPD_CRASH_PENDING_DIR, fname);
    (void)write_text_file(flash_path, json, pos);
    prune_directory(EPD_CRASH_PENDING_DIR, CRASH_MAX_PENDING_FILES, 0);
    storage_unlock();

    epd_app_free(json);
}
RTM_EXPORT(epd_error_report);

uint32_t epd_crash_pending_count(void)
{
    uint32_t count = 0;
    storage_lock();
    DIR *d = opendir(EPD_CRASH_PENDING_DIR);
    if (d)
    {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL)
        {
            if (strncmp(ent->d_name, "crash_", 6) == 0 || strncmp(ent->d_name, "err_", 4) == 0)
                count++;
        }
        closedir(d);
    }
    storage_unlock();
    return count;
}

bool epd_crash_next_pending(char *out_path, size_t out_cap)
{
    if (!out_path || out_cap < 32u) return false;
    out_path[0] = '\0';
    char oldest[128] = {0};
    storage_lock();
    DIR *d = opendir(EPD_CRASH_PENDING_DIR);
    if (d)
    {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL)
        {
            if (strncmp(ent->d_name, "crash_", 6) != 0 && strncmp(ent->d_name, "err_", 4) != 0)
                continue;
            if (!oldest[0] || strcmp(ent->d_name, oldest) < 0)
                safe_copy_str(oldest, sizeof(oldest), ent->d_name);
        }
        closedir(d);
    }
    storage_unlock();
    if (!oldest[0]) return false;
    rt_snprintf(out_path, out_cap, "%s/%s", EPD_CRASH_PENDING_DIR, oldest);
    return true;
}

void epd_crash_mark_uploaded(const char *path)
{
    if (!path || !path[0]) return;
    storage_lock();
    unlink(path);
    storage_unlock();
}

void epd_crash_get_boot_stats(uint32_t *out_boot_count,
                              uint32_t *out_crash_count,
                              uint32_t *out_last_reset_reason)
{
    bool valid = crash_record_valid(&s_crash_rec);
    if (out_boot_count) *out_boot_count = valid ? s_crash_rec.boot_count : 1u;
    if (out_crash_count) *out_crash_count = valid ? s_crash_rec.total_crash_count : 0u;
    if (out_last_reset_reason) *out_last_reset_reason = valid ? s_crash_rec.reset_reason : 0u;
}

#if defined(RT_USING_FINSH) && defined(EPD_DEBUG_CONSOLE)
static void epd_crash_test(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0)
    {
        rt_kprintf("epd_crash: boot=%lu crashes=%lu loop=%lu pending=%lu modules=0x%lx ulog=%lu\n",
                   (unsigned long)s_crash_rec.boot_count,
                   (unsigned long)s_crash_rec.total_crash_count,
                   (unsigned long)s_crash_rec.crash_loop_count,
                   (unsigned long)epd_crash_pending_count(),
                   (unsigned long)(s_rt_zeroed ? s_rt.active_mask : 0u),
                   (unsigned long)s_ulog_ring.total_written);
        return;
    }
    if (strcmp(argv[1], "assert") == 0)
    {
        rt_kprintf("epd_crash_test: triggering RT_ASSERT...\n");
        RT_ASSERT(0 && "epd_crash_test_assert");
    }
    else if (strcmp(argv[1], "hardfault") == 0)
    {
        rt_kprintf("epd_crash_test: triggering HardFault (UDF)...\n");
        __asm__ volatile ("udf #0");
    }
    else if (strcmp(argv[1], "app_error") == 0)
    {
        epd_error_report("books", "test_error", "Synthetic non-fatal app error test");
        rt_kprintf("epd_crash_test: app_error recorded, pending=%lu\n",
                   (unsigned long)epd_crash_pending_count());
    }
    else
    {
        rt_kprintf("usage: epd_crash_test [status|assert|hardfault|app_error]\n");
    }
}
MSH_CMD_EXPORT(epd_crash_test, Crash capture status and self-test);
#endif
