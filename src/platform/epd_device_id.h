/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_DEVICE_ID_H
#define EPD_DEVICE_ID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_CHIP_ID_BYTES     16u
#define EPD_CHIP_ID_HEX_LEN   32u
#define EPD_CHIP_ID_HEX_CAP   33u
#define EPD_CHIP_ID_SHORT_CAP 12u

/** Initialize and cache 128-bit hardware eFuse UID (or MAC fallback on blank samples). */
void epd_device_id_init(void);

/** 32-char lowercase hex Chip ID. */
const char *epd_device_id_get(void);

/** Human-friendly short code (XXXX-YYYY, uppercase). */
const char *epd_device_id_short(void);

/** "efuse" or "mac_fallback". */
const char *epd_device_id_uid_source(void);

/** Copy raw 16-byte device UID. */
bool epd_device_id_raw(uint8_t out[EPD_CHIP_ID_BYTES]);

/** Compute 64-char hex HMAC-SHA256(secret, method + "\n" + path + "\n" + ts + "\n" + sha256(body)). */
bool epd_device_hmac_sign(const char *secret, const char *method, const char *path,
                          const char *timestamp, const void *body, size_t body_len,
                          char out_hex[65]);

/** Encrypt payload using hardware AES-128-CBC + SHA-256 MAC bound to eFuse UID and salt. */
bool epd_device_encrypt_file(const char *path, const char *salt,
                             const void *plain, size_t plain_len);

/** Decrypt and authenticate file encrypted with epd_device_encrypt_file(). */
bool epd_device_decrypt_file(const char *path, const char *salt,
                             void *out_buf, size_t out_cap, size_t *out_len);

/** Overwrite file with zeros before unlinking (best-effort secure erase). */
void epd_device_secure_delete_file(const char *path);

/** Fill buffer with hardware TRNG bytes (mbedTLS fallback if needed). */
bool epd_device_random_bytes(uint8_t *out, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* EPD_DEVICE_ID_H */
