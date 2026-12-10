/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_ED25519_VERIFY_H
#define EPD_ED25519_VERIFY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_ED25519_PUBKEY_BYTES 32u
#define EPD_ED25519_SIG_BYTES    64u

/**
 * Verify an RFC 8032 Ed25519 signature without dynamic allocation or RTOS calls.
 * Safe in bare-metal RAM DFU as well as RT-Thread firmware.
 */
bool epd_ed25519_verify(const uint8_t pubkey[EPD_ED25519_PUBKEY_BYTES],
                        const uint8_t *msg, size_t msg_len,
                        const uint8_t sig[EPD_ED25519_SIG_BYTES]);

/** Decode 64-character hex string into 32-byte Ed25519 public key. */
bool epd_ed25519_parse_hex_pubkey(const char *hex, uint8_t out[EPD_ED25519_PUBKEY_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* EPD_ED25519_VERIFY_H */
