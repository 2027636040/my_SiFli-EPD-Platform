/* SPDX-License-Identifier: Apache-2.0 */
#include "epd_device_id.h"
#include "epd_memory.h"
#include "storage.h"
#include "bt_pan.h"
#include <rtthread.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "mem_section.h"
#ifdef SOC_SF32LB57X
#include "bf0_hal.h"
#include "bf0_hal_efuse.h"
#include "mem_map.h"
#endif
#ifdef PKG_USING_MBEDTLS
#include "mbedtls/aes.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"
#endif
#ifdef RT_USING_PM
#include <drivers/pm.h>
#endif

#ifdef PKG_USING_MBEDTLS
extern int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen);
#endif

#define ENC_MAGIC 0x45504445u /* "EPDE" */
#define ENC_VER   1u
#define ENC_MAX_PLAIN (16u * 1024u)

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t plain_len;
    uint32_t cipher_len;
    uint8_t iv[16];
} enc_header_t;

typedef struct {
    bool ready;
    bool is_efuse;
    uint8_t raw[EPD_CHIP_ID_BYTES];
    char hex[EPD_CHIP_ID_HEX_CAP];
    char short_id[EPD_CHIP_ID_SHORT_CAP];
} device_id_state_t;

L2_RET_BSS_SECT_BEGIN(epd_device_id_state)
static device_id_state_t s_id L2_RET_BSS_SECT(epd_device_id_state);
L2_RET_BSS_SECT_END
static bool s_id_zeroed;

static void bytes_to_hex(const uint8_t *src, size_t n, char *dst, bool upper)
{
    const char *lut = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    for (size_t i = 0; i < n; ++i)
    {
        dst[2u * i] = lut[src[i] >> 4];
        dst[2u * i + 1u] = lut[src[i] & 0x0Fu];
    }
    dst[2u * n] = '\0';
}

static bool all_zero(const uint8_t *buf, size_t n)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < n; ++i) acc |= buf[i];
    return acc == 0;
}

static bool ct_memeq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

static void derive_file_key(const char *salt, uint8_t out_key[16], uint8_t out_mac_key[16])
{
    epd_device_id_init();
#ifdef PKG_USING_MBEDTLS
    mbedtls_sha256_context ctx;
    uint8_t digest[32];
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts_ret(&ctx, 0);
    mbedtls_sha256_update_ret(&ctx, s_id.raw, sizeof(s_id.raw));
    if (salt && salt[0])
        mbedtls_sha256_update_ret(&ctx, (const unsigned char *)salt, strlen(salt));
    mbedtls_sha256_finish_ret(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    memcpy(out_key, digest, 16u);
    memcpy(out_mac_key, digest + 16u, 16u);
    memset(digest, 0, sizeof(digest));
#else
    memset(out_key, 0x5A, 16u);
    memset(out_mac_key, 0xA5, 16u);
#endif
}

void epd_device_id_init(void)
{
    if (!s_id_zeroed)
    {
        memset(&s_id, 0, sizeof(s_id));
        s_id_zeroed = true;
    }
    if (s_id.ready) return;

    uint8_t uid[EPD_CHIP_ID_BYTES];
    memset(uid, 0, sizeof(uid));
    bool got_efuse = false;

#if defined(SOC_SF32LB57X) && defined(HAL_EFUSE_MODULE_ENABLED)
#ifdef RT_USING_PM
    rt_pm_request(PM_SLEEP_MODE_IDLE);
#endif
    HAL_EFUSE_Init();
    if (HAL_EFUSE_Read(EFUSE_UID_OFFSET, uid, EFUSE_UID_BYTE_SIZE) == (int32_t)EFUSE_UID_BYTE_SIZE &&
        !all_zero(uid, sizeof(uid)))
    {
        got_efuse = true;
    }
#ifdef RT_USING_PM
    rt_pm_release(PM_SLEEP_MODE_IDLE);
#endif
#endif

    if (!got_efuse)
    {
        char bt_mac[32] = {0};
        (void)btpan_get_local_addr(bt_mac, sizeof(bt_mac));
        char seed[96];
        int n = rt_snprintf(seed, sizeof(seed), "fallback:%s", bt_mac[0] ? bt_mac : "00:00:00:00:00:00");
        if (n < 0) n = 0;
#ifdef PKG_USING_MBEDTLS
        uint8_t digest[32];
        mbedtls_sha256_ret((const unsigned char *)seed, (size_t)n, digest, 0);
        memcpy(uid, digest, EPD_CHIP_ID_BYTES);
#else
        memcpy(uid, seed, EPD_CHIP_ID_BYTES);
#endif
    }

    memcpy(s_id.raw, uid, EPD_CHIP_ID_BYTES);
    s_id.is_efuse = got_efuse;
    bytes_to_hex(s_id.raw, EPD_CHIP_ID_BYTES, s_id.hex, false);
    char upper[EPD_CHIP_ID_HEX_CAP];
    bytes_to_hex(s_id.raw, EPD_CHIP_ID_BYTES, upper, true);
    rt_snprintf(s_id.short_id, sizeof(s_id.short_id), "%.4s-%.4s", upper, upper + 28);
    s_id.ready = true;
}

const char *epd_device_id_get(void)
{
    epd_device_id_init();
    return s_id.hex;
}

const char *epd_device_id_short(void)
{
    epd_device_id_init();
    return s_id.short_id;
}

const char *epd_device_id_uid_source(void)
{
    epd_device_id_init();
    return s_id.is_efuse ? "efuse" : "mac_fallback";
}

bool epd_device_id_raw(uint8_t out[EPD_CHIP_ID_BYTES])
{
    if (!out) return false;
    epd_device_id_init();
    memcpy(out, s_id.raw, EPD_CHIP_ID_BYTES);
    return true;
}

bool epd_device_random_bytes(uint8_t *out, size_t len)
{
    if (!out || len == 0) return false;
#if defined(SOC_SF32LB57X) && defined(PKG_USING_MBEDTLS) && defined(HAL_RNG_MODULE_ENABLED)
    size_t olen = 0;
    if (mbedtls_hardware_poll(NULL, out, len, &olen) == 0 && olen == len) return true;
#endif
    uint32_t x = (uint32_t)rt_tick_get() ^ 0xA5C35A3Cu;
    for (size_t i = 0; i < len; ++i)
    {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        out[i] = (uint8_t)(x & 0xFFu);
    }
    return true;
}

bool epd_device_hmac_sign(const char *secret, const char *method, const char *path,
                          const char *timestamp, const void *body, size_t body_len,
                          char out_hex[65])
{
#ifndef PKG_USING_MBEDTLS
    (void)secret; (void)method; (void)path; (void)timestamp; (void)body; (void)body_len; (void)out_hex;
    return false;
#else
    if (!secret || !secret[0] || !method || !path || !timestamp || !out_hex) return false;
    uint8_t body_sha[32];
    char body_hex[65];
    mbedtls_sha256_context sctx;
    mbedtls_sha256_init(&sctx);
    mbedtls_sha256_starts_ret(&sctx, 0);
    if (body && body_len > 0)
        mbedtls_sha256_update_ret(&sctx, (const unsigned char *)body, body_len);
    mbedtls_sha256_finish_ret(&sctx, body_sha);
    mbedtls_sha256_free(&sctx);
    bytes_to_hex(body_sha, 32u, body_hex, false);

    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return false;
    mbedtls_md_context_t mctx;
    mbedtls_md_init(&mctx);
    bool ok = false;
    if (mbedtls_md_setup(&mctx, md, 1) == 0 &&
        mbedtls_md_hmac_starts(&mctx, (const unsigned char *)secret, strlen(secret)) == 0)
    {
        const unsigned char nl = '\n';
        mbedtls_md_hmac_update(&mctx, (const unsigned char *)method, strlen(method));
        mbedtls_md_hmac_update(&mctx, &nl, 1u);
        mbedtls_md_hmac_update(&mctx, (const unsigned char *)path, strlen(path));
        mbedtls_md_hmac_update(&mctx, &nl, 1u);
        mbedtls_md_hmac_update(&mctx, (const unsigned char *)timestamp, strlen(timestamp));
        mbedtls_md_hmac_update(&mctx, &nl, 1u);
        mbedtls_md_hmac_update(&mctx, (const unsigned char *)body_hex, 64u);
        uint8_t mac[32];
        if (mbedtls_md_hmac_finish(&mctx, mac) == 0)
        {
            bytes_to_hex(mac, 32u, out_hex, false);
            ok = true;
        }
    }
    mbedtls_md_free(&mctx);
    return ok;
#endif
}

bool epd_device_encrypt_file(const char *path, const char *salt,
                             const void *plain, size_t plain_len)
{
#ifndef PKG_USING_MBEDTLS
    (void)path; (void)salt; (void)plain; (void)plain_len;
    return false;
#else
    if (!path || !plain || plain_len == 0 || plain_len > ENC_MAX_PLAIN) return false;

    size_t pad = 16u - (plain_len % 16u);
    size_t cipher_len = plain_len + pad;
    size_t total_len = sizeof(enc_header_t) + cipher_len + 32u;
    uint8_t *buf = epd_app_alloc(total_len, EPD_APP_PSRAM);
    if (!buf) return false;

    enc_header_t *hdr = (enc_header_t *)buf;
    hdr->magic = ENC_MAGIC;
    hdr->version = ENC_VER;
    hdr->plain_len = (uint32_t)plain_len;
    hdr->cipher_len = (uint32_t)cipher_len;
    epd_device_random_bytes(hdr->iv, sizeof(hdr->iv));

    uint8_t *work = buf + sizeof(enc_header_t);
    memcpy(work, plain, plain_len);
    memset(work + plain_len, (int)pad, pad);

    uint8_t key[16], mac_key[16], iv_copy[16];
    derive_file_key(salt, key, mac_key);
    memcpy(iv_copy, hdr->iv, 16u);

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    bool ok = (mbedtls_aes_setkey_enc(&aes, key, 128u) == 0 &&
               mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, cipher_len, iv_copy, work, work) == 0);
    mbedtls_aes_free(&aes);

    if (ok)
    {
        const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        mbedtls_md_context_t mctx;
        mbedtls_md_init(&mctx);
        ok = (md != NULL &&
              mbedtls_md_setup(&mctx, md, 1) == 0 &&
              mbedtls_md_hmac_starts(&mctx, mac_key, sizeof(mac_key)) == 0 &&
              mbedtls_md_hmac_update(&mctx, buf, sizeof(enc_header_t) + cipher_len) == 0 &&
              mbedtls_md_hmac_finish(&mctx, buf + sizeof(enc_header_t) + cipher_len) == 0);
        mbedtls_md_free(&mctx);
    }

    memset(key, 0, sizeof(key));
    memset(mac_key, 0, sizeof(mac_key));

    if (ok)
    {
        char tmp_path[160];
        rt_snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
        storage_lock();
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0)
        {
            ssize_t w = write(fd, buf, total_len);
            if (w == (ssize_t)total_len) fsync(fd);
            close(fd);
            if (w == (ssize_t)total_len)
            {
                unlink(path);
                ok = (rename(tmp_path, path) == 0);
            }
            else
            {
                unlink(tmp_path);
                ok = false;
            }
        }
        else ok = false;
        storage_unlock();
    }

    memset(buf, 0, total_len);
    epd_app_free(buf);
    return ok;
#endif
}

bool epd_device_decrypt_file(const char *path, const char *salt,
                             void *out_buf, size_t out_cap, size_t *out_len)
{
#ifndef PKG_USING_MBEDTLS
    (void)path; (void)salt; (void)out_buf; (void)out_cap; (void)out_len;
    return false;
#else
    if (!path || !out_buf || out_cap == 0) return false;

    storage_lock();
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < (off_t)(sizeof(enc_header_t) + 16u + 32u) ||
        st.st_size > (off_t)(sizeof(enc_header_t) + ENC_MAX_PLAIN + 16u + 32u))
    {
        storage_unlock();
        return false;
    }
    size_t total_len = (size_t)st.st_size;
    uint8_t *buf = epd_app_alloc(total_len, EPD_APP_PSRAM);
    if (!buf) { storage_unlock(); return false; }

    int fd = open(path, O_RDONLY);
    ssize_t r = (fd >= 0) ? read(fd, buf, total_len) : -1;
    if (fd >= 0) close(fd);
    storage_unlock();

    bool ok = false;
    if (r == (ssize_t)total_len)
    {
        const enc_header_t *hdr = (const enc_header_t *)buf;
        if (hdr->magic == ENC_MAGIC && hdr->version == ENC_VER &&
            hdr->cipher_len >= 16u && (hdr->cipher_len % 16u) == 0 &&
            sizeof(enc_header_t) + hdr->cipher_len + 32u == total_len &&
            hdr->plain_len > 0 && hdr->plain_len <= hdr->cipher_len &&
            hdr->plain_len <= out_cap)
        {
            uint8_t key[16], mac_key[16], mac[32], iv_copy[16];
            derive_file_key(salt, key, mac_key);
            const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            mbedtls_md_context_t mctx;
            mbedtls_md_init(&mctx);
            bool mac_ok = (md != NULL &&
                           mbedtls_md_setup(&mctx, md, 1) == 0 &&
                           mbedtls_md_hmac_starts(&mctx, mac_key, sizeof(mac_key)) == 0 &&
                           mbedtls_md_hmac_update(&mctx, buf, sizeof(enc_header_t) + hdr->cipher_len) == 0 &&
                           mbedtls_md_hmac_finish(&mctx, mac) == 0 &&
                           ct_memeq(mac, buf + sizeof(enc_header_t) + hdr->cipher_len, 32u));
            mbedtls_md_free(&mctx);

            if (mac_ok)
            {
                memcpy(iv_copy, hdr->iv, 16u);
                uint8_t *work = buf + sizeof(enc_header_t);
                mbedtls_aes_context aes;
                mbedtls_aes_init(&aes);
                if (mbedtls_aes_setkey_dec(&aes, key, 128u) == 0 &&
                    mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, hdr->cipher_len, iv_copy, work, work) == 0)
                {
                    memcpy(out_buf, work, hdr->plain_len);
                    if (out_len) *out_len = hdr->plain_len;
                    ok = true;
                }
                mbedtls_aes_free(&aes);
            }
            memset(key, 0, sizeof(key));
            memset(mac_key, 0, sizeof(mac_key));
        }
    }

    memset(buf, 0, total_len);
    epd_app_free(buf);
    return ok;
#endif
}

void epd_device_secure_delete_file(const char *path)
{
    if (!path || !path[0]) return;
    storage_lock();
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 0 && st.st_size <= (off_t)(64 * 1024))
    {
        int fd = open(path, O_WRONLY);
        if (fd >= 0)
        {
            uint8_t zero[256];
            memset(zero, 0, sizeof(zero));
            off_t rem = st.st_size;
            while (rem > 0)
            {
                size_t chunk = (size_t)(rem > (off_t)sizeof(zero) ? (off_t)sizeof(zero) : rem);
                if (write(fd, zero, chunk) <= 0) break;
                rem -= (off_t)chunk;
            }
            fsync(fd);
            close(fd);
        }
    }
    unlink(path);
    storage_unlock();
}
