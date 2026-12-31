#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Pure portable FIPS 180-4 SHA-1 (20-byte output), SHA-256 (32-byte output) and HMAC.
// Zero external library/state dependencies — verified against CommonCrypto on host tests.

void kb_sha1_bytes(const uint8_t *data, size_t len, uint8_t out20[20]);
void kb_sha256_bytes(const uint8_t *data, size_t len, uint8_t out32[32]);
void kb_hmac_digest(int algorithm_sha256,
                    const uint8_t *key, size_t key_len,
                    const uint8_t *msg, size_t msg_len,
                    uint8_t *out);

#ifdef __cplusplus
}
#endif
