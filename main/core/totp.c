#include "totp.h"
#include <string.h>
#include <ctype.h>
#include <stdio.h>

void kb_base32_clean(const char *text, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    if (!text) return;
    size_t w = 0;
    for (const char *p = text; *p && w + 1 < out_cap; ++p) {
        unsigned char c = (unsigned char)*p;
        int v = -1;
        if (c >= 'a' && c <= 'z') v = c - 'a' + 1;      // 1..26 for a-z
        else if (c >= 'A' && c <= 'Z') v = c - 'A' + 1;
        else if (c >= '2' && c <= '7') v = c - '2' + 27;
        if (v < 1 || v > 32) continue;  // ignore -, spaces, _, = padding
        out[w++] = (v <= 26) ? (char)('A' + (v - 1)) : (char)('2' + (v - 27));
    }
    out[w] = '\0';
}

int kb_base32_decode(const char *text, uint8_t *out, size_t out_cap) {
    if (!text || !out) return -1;
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (const char *p = text; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        int val = -1;
        if (c >= 'a' && c <= 'z') val = c - 'a';
        else if (c >= 'A' && c <= 'Z') val = c - 'A';
        else if (c >= '2' && c <= '7') val = c - '2' + 26;
        else if (c == ' ' || c == '-' || c == '_' || c == '\t' || c == '\r' || c == '\n' || c == '=') continue;
        else return -1;  // invalid base32 character
        acc = (acc << 5) | (uint32_t)val;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            if (n >= out_cap) return -1;
            out[n++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return (int)n;
}

static int compute_hotp_digest(kb_hmac_fn hmac_fn, int algo_sha256,
                               const uint8_t *key, size_t key_len, uint64_t counter,
                               int digits, char *code_out) {
    if (!hmac_fn || !key || key_len == 0 || !code_out) return -1;
    if (digits < 4 || digits > 10) digits = 6;
    uint8_t msg[8];
    for (int i = 0; i < 8; ++i) msg[7 - i] = (uint8_t)((counter >> (8 * i)) & 0xFFu);
    uint8_t digest[32];
    memset(digest, 0, sizeof(digest));
    hmac_fn(algo_sha256, key, key_len, msg, sizeof(msg), digest);
    uint8_t offset = (uint8_t)(digest[algo_sha256 ? 31 : 19] & 0x0Fu);
    uint32_t binary = ((uint32_t)(digest[offset] & 0x7Fu) << 24)
                    | ((uint32_t)(digest[offset + 1] & 0xFFu) << 16)
                    | ((uint32_t)(digest[offset + 2] & 0xFFu) << 8)
                    | ((uint32_t)(digest[offset + 3] & 0xFFu));
    uint32_t modulus = 1;
    for (int i = 0; i < digits; ++i) modulus *= 10u;
    uint32_t code = binary % modulus;
    // Zero-padded fixed-width printing (format without %0*u for deterministic embedded libc)
    for (int i = digits - 1; i >= 0; --i) {
        code_out[i] = (char)('0' + (code % 10u));
        code /= 10u;
    }
    code_out[digits] = '\0';
    return 0;
}

int kb_totp_compute(kb_hmac_fn hmac_fn, int algo_sha256,
                    const uint8_t *key, size_t key_len,
                    uint64_t epoch_seconds, int period_sec, int digits,
                    char *code_out) {
    if (!code_out) return -1;
    code_out[0] = '\0';
    if (period_sec <= 0) period_sec = 30;
    if (digits < 6 || digits > 8) digits = 6;
    uint64_t counter = epoch_seconds / (uint64_t)period_sec;
    return compute_hotp_digest(hmac_fn, algo_sha256, key, key_len, counter, digits, code_out);
}

int kb_otp_remaining(int period_sec, uint64_t epoch_seconds) {
    if (period_sec <= 0) period_sec = 30;
    int rem = (int)period_sec - (int)(epoch_seconds % (uint64_t)period_sec);
    return (rem <= 0) ? period_sec : rem;
}
