#include <rtthread.h>
#ifdef EPD_DEBUG_CONSOLE

#include <finsh.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "bf0_hal.h"
#include "drv_common.h"
#include "drv_epic.h"
#include "epd_image.h"
#include "epd_memory.h"
#include "mbedtls/aes.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha1.h"
#include "lvgl.h"

extern int sifli_hw_trng_bytes(unsigned char *output, size_t len);
extern void *get_disp_buf(uint32_t size);

/* 32x32 baseline YCbCr 4:2:0 gradient JPEG: pixel(x,y) = ((x+y)*4)&255 */
static const uint8_t s_test_jpeg_32x32[734] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x05, 0x03, 0x04, 0x04, 0x04, 0x03, 0x05,
    0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x06, 0x07, 0x0c, 0x08, 0x07, 0x07, 0x07, 0x07, 0x0f, 0x0b,
    0x0b, 0x09, 0x0c, 0x11, 0x0f, 0x12, 0x12, 0x11, 0x0f, 0x11, 0x11, 0x13, 0x16, 0x1c, 0x17, 0x13,
    0x14, 0x1a, 0x15, 0x11, 0x11, 0x18, 0x21, 0x18, 0x1a, 0x1d, 0x1d, 0x1f, 0x1f, 0x1f, 0x13, 0x17,
    0x22, 0x24, 0x22, 0x1e, 0x24, 0x1c, 0x1e, 0x1f, 0x1e, 0xff, 0xdb, 0x00, 0x43, 0x01, 0x05, 0x05,
    0x05, 0x07, 0x06, 0x07, 0x0e, 0x08, 0x08, 0x0e, 0x1e, 0x14, 0x11, 0x14, 0x1e, 0x1e, 0x1e, 0x1e,
    0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
    0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
    0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0xff, 0xc0,
    0x00, 0x11, 0x08, 0x00, 0x20, 0x00, 0x20, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
    0x01, 0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
    0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
    0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
    0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23,
    0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a,
    0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
    0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5,
    0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1,
    0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00, 0x1f, 0x01, 0x00, 0x03,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x11, 0x00,
    0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
    0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
    0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15,
    0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27,
    0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
    0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4,
    0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9,
    0xfa, 0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0xf9,
    0x7f, 0x47, 0xd3, 0x7e, 0xef, 0xcb, 0x5d, 0x9e, 0x8f, 0xa6, 0xfd, 0xdf, 0x96, 0x8d, 0x1f, 0x4d,
    0xfb, 0xbf, 0x2d, 0x76, 0x7a, 0x3e, 0x9b, 0xf7, 0x7e, 0x5a, 0x00, 0x34, 0x7d, 0x37, 0xee, 0xfc,
    0xb5, 0xda, 0x68, 0xfa, 0x6f, 0xdd, 0xf9, 0x68, 0xd1, 0xf4, 0xdf, 0xbb, 0xf2, 0xd7, 0x67, 0xa3,
    0xe9, 0xbf, 0x77, 0xe5, 0xa0, 0x0f, 0x18, 0xd1, 0xf4, 0xdf, 0xbb, 0xf2, 0xd7, 0x69, 0xa3, 0xe9,
    0xbf, 0x77, 0xe5, 0xa3, 0x47, 0xd3, 0x7e, 0xef, 0xcb, 0x5d, 0x9e, 0x8f, 0xa6, 0xfd, 0xdf, 0x96,
    0x80, 0x0d, 0x1f, 0x4d, 0xfb, 0xbf, 0x2d, 0x76, 0x7a, 0x3e, 0x9b, 0xf7, 0x7e, 0x5a, 0x34, 0x7d,
    0x37, 0xee, 0xfc, 0xb5, 0xd9, 0xe8, 0xfa, 0x6f, 0xdd, 0xf9, 0x68, 0x03, 0xff, 0xd9
};

static uint32_t dwt_us(uint32_t start_cyc, uint32_t end_cyc)
{
    uint32_t hclk_mhz = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU) / 1000000u;
    if (!hclk_mhz) hclk_mhz = 240u;
    return (end_cyc - start_cyc) / hclk_mhz;
}

static uint32_t sw_crc32_ref(uint32_t crc, const uint8_t *data, size_t len)
{
    crc = ~crc;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

static size_t bench_lz4_compress_2k(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    uint32_t *ht = rt_calloc(512u, sizeof(uint32_t));
    if (!ht) return 0;
    size_t ip = 0, anchor = 0, op = 0;
    size_t mflimit = src_len >= 12u ? src_len - 12u : 0;
    size_t mlimit = src_len >= 5u ? src_len - 5u : 0;
    while (ip <= mflimit && src_len >= 12u)
    {
        uint32_t v;
        memcpy(&v, src + ip, 4u);
        uint32_t h = (v * 2654435761u) >> 23;
        size_t ref = ht[h];
        ht[h] = (uint32_t)ip;
        if (ref < ip && ip - ref <= 2048u && memcmp(src + ref, src + ip, 4u) == 0)
        {
            size_t ml = 4u;
            while (ip + ml < mlimit && src[ref + ml] == src[ip + ml]) ++ml;
            size_t lit = ip - anchor, mrem = ml - 4u;
            if (op + lit + 64u > dst_cap) { rt_free(ht); return 0; }
            dst[op++] = (uint8_t)(((lit < 15u ? lit : 15u) << 4) | (mrem < 15u ? mrem : 15u));
            if (lit >= 15u) { size_t r = lit - 15u; while (r >= 255u) { dst[op++] = 255u; r -= 255u; } dst[op++] = (uint8_t)r; }
            if (lit) { memcpy(dst + op, src + anchor, lit); op += lit; }
            uint32_t d = (uint32_t)(ip - ref);
            dst[op++] = (uint8_t)(d & 0xFFu);
            dst[op++] = (uint8_t)((d >> 8) & 0xFFu);
            if (mrem >= 15u) { size_t r = mrem - 15u; while (r >= 255u) { dst[op++] = 255u; r -= 255u; } dst[op++] = (uint8_t)r; }
            ip += ml; anchor = ip;
        }
        else ++ip;
    }
    size_t lit = src_len - anchor;
    if (op + lit + 16u > dst_cap) { rt_free(ht); return 0; }
    dst[op++] = (uint8_t)((lit < 15u ? lit : 15u) << 4);
    if (lit >= 15u) { size_t r = lit - 15u; while (r >= 255u) { dst[op++] = 255u; r -= 255u; } dst[op++] = (uint8_t)r; }
    if (lit) { memcpy(dst + op, src + anchor, lit); op += lit; }
    rt_free(ht);
    return op;
}

static int cmd_hw_accel_bench(int argc, char **argv)
{
    (void)argc; (void)argv;
    int fails = 0;
    uint32_t hclk = HAL_RCC_GetHCLKFreq(CORE_ID_HCPU);
    rt_kprintf("=== HW_ACCEL_BENCH (HCLK=%u MHz) ===\n", (unsigned)(hclk / 1000000u));

    /* 1. TRNG */
    {
        uint8_t *rnd = rt_malloc(4096);
        uint32_t t0 = HAL_DBG_DWT_GetCycles();
        int rc = rnd ? sifli_hw_trng_bytes(rnd, 4096) : -1;
        uint32_t us = dwt_us(t0, HAL_DBG_DWT_GetCycles());
        uint32_t sum = 0;
        uint8_t seen[256] = {0};
        unsigned uniq = 0;
        if (rc == 0)
        {
            for (int i = 0; i < 4096; ++i) { sum += rnd[i]; if (!seen[rnd[i]]) { seen[rnd[i]] = 1; ++uniq; } }
        }
        bool ok = (rc == 0 && uniq > 240 && sum / 4096 > 100 && sum / 4096 < 155);
        if (!ok) ++fails;
        rt_kprintf("[TRNG] %s 4KB in %u us (%u KB/s), mean=%u, uniq=%u/256\n",
                   ok ? "PASS" : "FAIL", (unsigned)us, us ? (unsigned)(4000000u / us) : 0u,
                   (unsigned)(sum / 4096), uniq);
        rt_free(rnd);
    }

    /* 2. AES_ACC via mbedTLS AES_ALT (NIST FIPS-197 + 64KB CBC) */
    {
        static const uint8_t key128[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
        static const uint8_t pt128[16]  = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
        static const uint8_t ct128[16]  = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
        uint8_t out[16], back[16];
        mbedtls_aes_context ctx;
        mbedtls_aes_init(&ctx);
        bool ok = (mbedtls_aes_setkey_enc(&ctx, key128, 128) == 0 &&
                   mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, pt128, out) == 0 &&
                   memcmp(out, ct128, 16) == 0 &&
                   mbedtls_aes_setkey_dec(&ctx, key128, 128) == 0 &&
                   mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, ct128, back) == 0 &&
                   memcmp(back, pt128, 16) == 0);
        uint8_t *buf_a = epd_app_alloc(65536 + 64, EPD_APP_PSRAM);
        uint8_t *buf_b = epd_app_alloc(65536 + 64, EPD_APP_PSRAM);
        uint32_t us_enc = 0, us_dec = 0;
        if (ok && buf_a && buf_b)
        {
            uint8_t *a = (uint8_t *)RT_ALIGN((uintptr_t)buf_a, 32);
            uint8_t *b = (uint8_t *)RT_ALIGN((uintptr_t)buf_b, 32);
            for (int i = 0; i < 65536; ++i) a[i] = (uint8_t)(i * 37u + 11u);
            uint8_t iv1[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
            uint8_t iv2[16]; memcpy(iv2, iv1, 16);
            mbedtls_aes_setkey_enc(&ctx, key128, 128);
            uint32_t t0 = HAL_DBG_DWT_GetCycles();
            int r1 = mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_ENCRYPT, 65536, iv1, a, b);
            us_enc = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            mbedtls_aes_setkey_dec(&ctx, key128, 128);
            t0 = HAL_DBG_DWT_GetCycles();
            int r2 = mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_DECRYPT, 65536, iv2, b, b);
            us_dec = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            ok = (r1 == 0 && r2 == 0 && memcmp(a, b, 65536) == 0);
        }
        mbedtls_aes_free(&ctx);
        epd_app_free(buf_a);
        epd_app_free(buf_b);
        if (!ok) ++fails;
        rt_kprintf("[AES_ACC] %s NIST-128 + 64KB CBC enc=%u us (%u MB/s) dec=%u us (%u MB/s)\n",
                   ok ? "PASS" : "FAIL", (unsigned)us_enc, us_enc ? (unsigned)(65536u / us_enc) : 0u,
                   (unsigned)us_dec, us_dec ? (unsigned)(65536u / us_dec) : 0u);
    }

    /* 3. HASH_ACC via mbedTLS SHA256_ALT & SHA1_ALT (NIST vectors + 64KB streaming) */
    {
        static const uint8_t exp_sha256_abc[32] = {
            0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
            0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
        };
        static const uint8_t exp_sha256_2blk[32] = {
            0x24,0x8d,0x6a,0x61,0xd2,0x06,0x38,0xb8,0xe5,0xc0,0x26,0x93,0x0c,0x3e,0x60,0x39,
            0xa3,0x3c,0xe4,0x59,0x64,0xff,0x21,0x67,0xf6,0xec,0xed,0xd4,0x19,0xdb,0x06,0xc1
        };
        static const uint8_t exp_sha1_abc[20] = {
            0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d
        };
        uint8_t d256[32], d256_2[32], d1[20];
        const char *s2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        mbedtls_sha256_ret((const unsigned char *)"abc", 3, d256, 0);
        /* Multi-chunk streaming test */
        mbedtls_sha256_context sctx;
        mbedtls_sha256_init(&sctx);
        mbedtls_sha256_starts_ret(&sctx, 0);
        mbedtls_sha256_update_ret(&sctx, (const unsigned char *)s2, 13);
        mbedtls_sha256_update_ret(&sctx, (const unsigned char *)s2 + 13, 27);
        mbedtls_sha256_update_ret(&sctx, (const unsigned char *)s2 + 40, 16);
        mbedtls_sha256_finish_ret(&sctx, d256_2);
        mbedtls_sha256_free(&sctx);
        mbedtls_sha1_ret((const unsigned char *)"abc", 3, d1);
        bool ok = (memcmp(d256, exp_sha256_abc, 32) == 0 &&
                   memcmp(d256_2, exp_sha256_2blk, 32) == 0 &&
                   memcmp(d1, exp_sha1_abc, 20) == 0);

        uint8_t *buf = epd_app_alloc(65536 + 64, EPD_APP_PSRAM);
        uint32_t us256 = 0, us1 = 0;
        if (buf)
        {
            uint8_t *p = (uint8_t *)RT_ALIGN((uintptr_t)buf, 32);
            for (int i = 0; i < 65536; ++i) p[i] = (uint8_t)(i ^ (i >> 8));
            uint32_t t0 = HAL_DBG_DWT_GetCycles();
            mbedtls_sha256_ret(p, 65536, d256, 0);
            us256 = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            /* Verify streaming chunked matches one-shot */
            mbedtls_sha256_init(&sctx);
            mbedtls_sha256_starts_ret(&sctx, 0);
            mbedtls_sha256_update_ret(&sctx, p, 1000);
            mbedtls_sha256_update_ret(&sctx, p + 1000, 63536);
            mbedtls_sha256_update_ret(&sctx, p + 64536, 1000);
            mbedtls_sha256_finish_ret(&sctx, d256_2);
            mbedtls_sha256_free(&sctx);
            if (memcmp(d256, d256_2, 32) != 0) ok = false;

            t0 = HAL_DBG_DWT_GetCycles();
            mbedtls_sha1_ret(p, 65536, d1);
            us1 = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            epd_app_free(buf);
        }
        if (!ok) ++fails;
        rt_kprintf("[HASH_ACC] %s NIST SHA256+SHA1; 64KB SHA256=%u us (%u MB/s) SHA1=%u us (%u MB/s)\n",
                   ok ? "PASS" : "FAIL",
                   (unsigned)us256, us256 ? (unsigned)(65536u / us256) : 0u,
                   (unsigned)us1, us1 ? (unsigned)(65536u / us1) : 0u);
    }

    /* 4. CRC1 HW accelerator */
    {
        uint32_t c_ieee = drv_hw_crc32(0, (const uint8_t *)"123456789", 9);
        bool ok = (c_ieee == 0xCBF43926u);
        uint8_t *buf = epd_app_alloc(65536 + 64, EPD_APP_PSRAM);
        uint32_t us_hw = 0, us_sw = 0;
        if (buf)
        {
            uint8_t *p = buf + 3; /* deliberately unaligned! */
            for (int i = 0; i < 65536; ++i) p[i] = (uint8_t)(i * 131u + 7u);
            uint32_t t0 = HAL_DBG_DWT_GetCycles();
            uint32_t hw = drv_hw_crc32(0, p, 65536);
            us_hw = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            uint32_t hw_chunk = drv_hw_crc32(0, p, 137);
            hw_chunk = drv_hw_crc32(hw_chunk, p + 137, 65536 - 137);
            t0 = HAL_DBG_DWT_GetCycles();
            uint32_t sw = sw_crc32_ref(0, p, 65536);
            us_sw = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            if (hw != sw || hw_chunk != sw) ok = false;
            epd_app_free(buf);
        }
        if (!ok) ++fails;
        rt_kprintf("[CRC1] %s ieee=0x%08x; 64KB unaligned hw=%u us (%u MB/s) vs sw=%u us\n",
                   ok ? "PASS" : "FAIL", (unsigned)c_ieee,
                   (unsigned)us_hw, us_hw ? (unsigned)(65536u / us_hw) : 0u, (unsigned)us_sw);
    }

    /* 5. EPIC GRAY4 nibble order probe + 684x1216 FSD_EN transform */
    {
        uint8_t *smem = epd_app_alloc(684u * 1216u + 64u, EPD_APP_PSRAM);
        uint8_t *dmem = epd_app_alloc(684u * 1216u + 64u, EPD_APP_PSRAM);
        bool ok = false;
        bool gray8_exact = false;
        uint8_t probe_b0 = 0, probe_b1 = 0;
        uint32_t us_fsd = 0, us_scale = 0;
        if (smem && dmem)
        {
            uint8_t *src = (uint8_t *)RT_ALIGN((uintptr_t)smem, 32);
            uint8_t *dst = (uint8_t *)RT_ALIGN((uintptr_t)dmem, 32);
            /* Verify 1:1 unity GRAY8 across all 256 levels (GREY_CONV sum == 1024) */
            gray8_exact = true;
            for (unsigned i = 0; i < 256u; ++i) src[i] = (uint8_t)i;
            if (!epd_image_epic_gray_transform(src, 256, 0, 0, 256, 1, dst, 256, 1, 256, 256,
                                               false, false, NULL, NULL))
                gray8_exact = false;
            else
            {
                for (unsigned i = 0; i < 256u; ++i)
                    if (dst[i] != (uint8_t)i) { gray8_exact = false; break; }
            }

            /* Probe nibble order with distinct pixels: [0xF0, 0x00, 0xA0, 0x50] -> expect 0xF0, 0xA5 */
            src[0] = 0xF0; src[1] = 0x00; src[2] = 0xA0; src[3] = 0x50;
            src[4] = 0xF0; src[5] = 0x00; src[6] = 0xA0; src[7] = 0x50;
            bool p_ok = epd_image_epic_gray_transform(src, 4, 0, 0, 4, 2, dst, 4, 2, 2, 32,
                                                      true, false, NULL, NULL);
            probe_b0 = dst[0];
            probe_b1 = dst[1];

            /* Full 684x1216 L8 -> GRAY4 + FSD_EN benchmark */
            for (unsigned y = 0; y < 1216; ++y)
                for (unsigned x = 0; x < 684; ++x)
                    src[y * 684u + x] = (uint8_t)((x * 255u) / 683u);
            uint32_t t0 = HAL_DBG_DWT_GetCycles();
            bool fsd_ok = epd_image_epic_gray_transform(src, 684, 0, 0, 684, 1216,
                                                        dst, 684, 1216, 342, RT_ALIGN(342u * 1216u, 32),
                                                        true, true, NULL, NULL);
            us_fsd = dwt_us(t0, HAL_DBG_DWT_GetCycles());

            /* Crop + Scale + FSD_EN benchmark (500x900 -> 684x1216) */
            t0 = HAL_DBG_DWT_GetCycles();
            bool sc_ok = epd_image_epic_gray_transform(src, 684, 92, 158, 500, 900,
                                                       dst, 684, 1216, 342, RT_ALIGN(342u * 1216u, 32),
                                                       true, true, NULL, NULL);
            us_scale = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            ok = gray8_exact && p_ok && fsd_ok && sc_ok && (probe_b0 == 0xF0u && probe_b1 == 0xA5u);
        }
        epd_app_free(smem);
        epd_app_free(dmem);
        if (!ok) ++fails;
        rt_kprintf("[EPIC_FSD] %s gray8_256=%d nibble_probe=[0x%02x,0x%02x](exp 0xF0,0xA5) 684x1216_FSD=%u us scale+FSD=%u us\n",
                   ok ? "PASS" : "FAIL", gray8_exact ? 1 : 0, probe_b0, probe_b1, (unsigned)us_fsd, (unsigned)us_scale);
    }

    /* 6. JPEGD hardware decode */
    {
        epd_jpeg_layout_t lay = {0};
        bool ok = epd_image_jpeg_layout(32, 32, &lay);
        void *in_mem = ok ? epd_app_alloc(RT_ALIGN(sizeof(s_test_jpeg_32x32), 32) + 32, EPD_APP_PSRAM) : NULL;
        void *out_mem = ok ? epd_app_alloc(lay.buffer_size + 64, EPD_APP_PSRAM) : NULL;
        uint32_t us_jpg = 0;
        unsigned y00 = 0, y31 = 0;
        if (ok && in_mem && out_mem)
        {
            uint8_t *in_p = (uint8_t *)RT_ALIGN((uintptr_t)in_mem, 32);
            uint8_t *out_p = (uint8_t *)RT_ALIGN((uintptr_t)out_mem, 64);
            memcpy(in_p, s_test_jpeg_32x32, sizeof(s_test_jpeg_32x32));
            uint32_t t0 = HAL_DBG_DWT_GetCycles();
            ok = epd_image_jpeg_decode(in_p, sizeof(s_test_jpeg_32x32), &lay, out_p, NULL, NULL);
            us_jpg = dwt_us(t0, HAL_DBG_DWT_GetCycles());
            if (ok)
            {
                const uint8_t *yp = out_p + lay.work_size;
                y00 = yp[0];
                y31 = yp[31u * lay.stride + 31u];
                ok = (y00 < 20 && y31 > 220);
            }
        }
        else ok = false;
        epd_app_free(in_mem);
        epd_app_free(out_mem);
        if (!ok) ++fails;
        rt_kprintf("[JPEGD] %s 32x32 decode=%u us y(0,0)=%u y(31,31)=%u\n",
                   ok ? "PASS" : "FAIL", (unsigned)us_jpg, y00, y31);
    }

    /* 7. EZIP LZ4 hardware decompress (2x back-to-back 64KB) */
    {
        const size_t raw_sz = 65536u;
        uint8_t *raw_m = epd_app_alloc(raw_sz + 64u, EPD_APP_PSRAM);
        uint8_t *cmp_m = epd_app_alloc(raw_sz + 4096u, EPD_APP_PSRAM);
        uint8_t *dec_m = epd_app_alloc(raw_sz + 64u, EPD_APP_PSRAM);
        bool ok = false;
        size_t lz4_len = 0;
        uint32_t us_ez1 = 0, us_ez2 = 0;
        if (raw_m && cmp_m && dec_m)
        {
            uint8_t *raw = (uint8_t *)RT_ALIGN((uintptr_t)raw_m, 32);
            uint8_t *cmp = (uint8_t *)RT_ALIGN((uintptr_t)cmp_m, 32);
            uint8_t *dec = (uint8_t *)RT_ALIGN((uintptr_t)dec_m, 32);
            for (size_t i = 0; i < raw_sz; ++i)
                raw[i] = (uint8_t)(((i >> 4) & 0x0Fu) * 17u ^ ((i & 7u) == 0 ? 0x55u : 0u));
            lz4_len = bench_lz4_compress_2k(raw, raw_sz, cmp + 4u, raw_sz + 2048u);
            if (lz4_len > 4u)
            {
                uint32_t l32 = (uint32_t)lz4_len;
                memcpy(cmp, &l32, 4u);
                memset(dec, 0, raw_sz);
                uint32_t t0 = HAL_DBG_DWT_GetCycles();
                bool ok1 = epd_image_ezip_lz4_decompress(cmp, 4u + lz4_len, dec, raw_sz, raw_sz);
                us_ez1 = dwt_us(t0, HAL_DBG_DWT_GetCycles());
                bool eq1 = ok1 && (memcmp(raw, dec, raw_sz) == 0);
                memset(dec, 0xAA, raw_sz);
                t0 = HAL_DBG_DWT_GetCycles();
                bool ok2 = epd_image_ezip_lz4_decompress(cmp, 4u + lz4_len, dec, raw_sz, raw_sz);
                us_ez2 = dwt_us(t0, HAL_DBG_DWT_GetCycles());
                bool eq2 = ok2 && (memcmp(raw, dec, raw_sz) == 0);
                ok = eq1 && eq2;
            }
        }
        epd_app_free(raw_m);
        epd_app_free(cmp_m);
        epd_app_free(dec_m);
        if (!ok) ++fails;
        rt_kprintf("[EZIP_LZ4] %s 64KB->%u B; run1=%u us (%u MB/s) run2=%u us\n",
                   ok ? "PASS" : "FAIL", (unsigned)lz4_len,
                   (unsigned)us_ez1, us_ez1 ? (unsigned)(raw_sz / us_ez1) : 0u, (unsigned)us_ez2);
    }

    /* 8. Route A2 L8 Display & SDIO Clock Inspection */
    {
        lv_display_t *disp = lv_display_get_default();
        lv_color_format_t cf = disp ? lv_display_get_color_format(disp) : LV_COLOR_FORMAT_UNKNOWN;
        void *rl_buf = get_disp_buf(1);
        bool in_l1 = ((uintptr_t)rl_buf >= 0x20000000u && (uintptr_t)rl_buf < 0x20080000u);
        bool in_psram = ((uintptr_t)rl_buf >= 0x60000000u && (uintptr_t)rl_buf < 0x64000000u);
        bool l8_ok = (cf == LV_COLOR_FORMAT_L8 && (in_l1 || in_psram));
        if (!l8_ok) ++fails;
        rt_kprintf("[DISP_L8] %s cf=%u (L8=%u) res=%dx%d rl_buf=%p (%s)\n",
                   l8_ok ? "PASS" : "FAIL", (unsigned)cf, (unsigned)LV_COLOR_FORMAT_L8,
                   disp ? (int)lv_display_get_horizontal_resolution(disp) : 0,
                   disp ? (int)lv_display_get_vertical_resolution(disp) : 0,
                   rl_buf, in_l1 ? "L1_SRAM" : in_psram ? "PSRAM" : "OTHER");

        uint32_t sd1_div = (hwp_sdmmc1->CLKCR & SD_CLKCR_DIV_Msk) >> SD_CLKCR_DIV_Pos;
        uint32_t sd2_div = (hwp_sdmmc2->CLKCR & SD_CLKCR_DIV_Msk) >> SD_CLKCR_DIV_Pos;
        rt_kprintf("[SDIO_CLK] SDMMC1 div=%u (~%u MHz) IER=0x%08x; SDMMC2 div=%u (~%u MHz)\n",
                   (unsigned)sd1_div, (unsigned)(hclk / (sd1_div + 1u) / 1000000u),
                   (unsigned)hwp_sdmmc1->IER,
                   (unsigned)sd2_div, (unsigned)(hclk / (sd2_div + 1u) / 1000000u));
    }

    /* 9. SF32LB57X EPIC non-gray -> GRAY8/GRAY4 format switch regression test */
    {
        uint8_t *l1_raw = rt_malloc(20480u + 64u);
        uint8_t *ps_raw = epd_app_alloc(65536u + 64u, EPD_APP_PSRAM);
        bool ok = false;
        if (l1_raw && ps_raw && drv_gpu_take(5000) == RT_EOK)
        {
            uint8_t *l1 = (uint8_t *)RT_ALIGN((uintptr_t)l1_raw, 64u);
            uint8_t *ps = (uint8_t *)RT_ALIGN((uintptr_t)ps_raw, 64u);
            EPIC_HandleTypeDef h;
            memset(&h, 0, sizeof(h));
            h.Instance = EPIC;
            h.HwInstance = EPIC;
            h.State = HAL_EPIC_STATE_READY;

            EPIC_FillingCfgTypeDef f;
            HAL_EPIC_FillDataInit(&f);
            f.start = ps;
            f.color_mode = EPIC_OUTPUT_ARGB8888;
            f.width = 162; f.height = 14; f.total_width = 620;
            f.alpha = 255; f.color_r = 0xCC; f.color_g = 0xCC; f.color_b = 0xCC;

            bool r1 = (HAL_EPIC_FillStart(&h, &f) == HAL_OK);

            memset(l1, 0x5A, 620u * 26u);
            HAL_EPIC_FillDataInit(&f);
            f.start = l1;
            f.color_mode = EPIC_OUTPUT_GRAY8;
            f.width = 620; f.height = 26; f.total_width = 620;
            f.alpha = 255; f.color_r = 0xEE; f.color_g = 0xEE; f.color_b = 0xEE;
            bool r2 = (HAL_EPIC_FillStart(&h, &f) == HAL_OK);
            bool px2 = (l1[0] == 0xEEu && l1[620u * 26u - 1u] == 0xEEu);

            HAL_EPIC_FillDataInit(&f);
            f.start = ps;
            f.color_mode = EPIC_OUTPUT_ARGB8888;
            f.width = 64; f.height = 16; f.total_width = 64;
            f.alpha = 255; f.color_r = 0xAA; f.color_g = 0xAA; f.color_b = 0xAA;
            bool r3 = (HAL_EPIC_FillStart(&h, &f) == HAL_OK);

            memset(l1, 0x5A, 310u * 26u);
            HAL_EPIC_FillDataInit(&f);
            f.start = l1;
            f.color_mode = EPIC_OUTPUT_GRAY4;
            f.width = 620; f.height = 26; f.total_width = 620;
            f.alpha = 255; f.color_r = 0xCC; f.color_g = 0xCC; f.color_b = 0xCC;
            bool r4 = (HAL_EPIC_FillStart(&h, &f) == HAL_OK);
            bool px4 = (l1[0] == 0xCCu && l1[310u * 26u - 1u] == 0xCCu);

            drv_gpu_release();
            ok = r1 && r2 && px2 && r3 && r4 && px4;
        }
        rt_free(l1_raw);
        epd_app_free(ps_raw);
        if (!ok) ++fails;
        rt_kprintf("[EPIC_FMT_SW] %s ARGB8888->GRAY8 & ARGB8888->GRAY4\n", ok ? "PASS" : "FAIL");
    }

    rt_kprintf("=== HW_ACCEL_BENCH DONE: fails=%d ===\n", fails);
    return fails ? -1 : 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_hw_accel_bench, hw_accel_bench, Verify and benchmark full-pipeline HW accelerators);

#endif /* EPD_DEBUG_CONSOLE */
