#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Pure RFC 4648 Base32 + RFC 4226 HOTP + RFC 6238 TOTP (trunk spacing independent of OS/time).
// `hmac_fn`: fills 20 bytes for SHA1 (first 20 of 32 buffer) or 32 for SHA256.
typedef void (*kb_hmac_fn)(int algo_sha256,
                           const uint8_t *key, size_t key_len,
                           const uint8_t *msg, size_t msg_len,
                           uint8_t *out32);

int kb_base32_decode(const char *text, uint8_t *out, size_t out_cap);
void kb_base32_clean(const char *text, char *out, size_t out_cap);  // uppercase A-Z2-7 strip separators, truncated
int kb_totp_compute(kb_hmac_fn hmac_fn, int algo_sha256,
                    const uint8_t *key, size_t key_len,
                    uint64_t epoch_seconds, int period_sec, int digits,
                    char *code_out /* >=10 bytes */);
int kb_otp_remaining(int period_sec, uint64_t epoch_seconds);

#ifdef __cplusplus
}
#endif
