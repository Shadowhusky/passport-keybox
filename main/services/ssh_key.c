#include "ssh_key.h"
#include "crypto_hash.h"
#include "store.h"

#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/ecdsa.h"

#include <string.h>

enum { SECRET = 32 };

static uint8_t s_point[SSH_POINT];
static enum { NOT_READ, NONE, READY } s_state;

typedef struct { uint32_t noise[8]; uint32_t turn; } source_t;

static int random_bytes(void *source, unsigned char *out, size_t n) {
    source_t *s = source;
    while (n) {
        struct { source_t s; uint32_t chip[8]; int64_t us; } in = { .s = *s, .us = esp_timer_get_time() };
        uint8_t mix[32];
        size_t part = n < sizeof(mix) ? n : sizeof(mix);
        esp_fill_random(in.chip, sizeof(in.chip));
        kb_sha256_bytes((const uint8_t *)&in, sizeof(in), mix);
        s->turn++;
        memcpy(out, mix, part);
        memset(mix, 0, sizeof(mix));
        memset(&in, 0, sizeof(in));
        out += part;
        n -= part;
    }
    return 0;
}

bool ssh_key_point(uint8_t out[SSH_POINT]) {
    if (s_state == NOT_READ) {
        uint8_t raw[SECRET + SSH_POINT];
        s_state = store_ssh_read(raw) ? READY : NONE;
        memcpy(s_point, raw + SECRET, SSH_POINT);
        memset(raw, 0, sizeof(raw));
    }
    if (s_state != READY) return false;
    if (out) memcpy(out, s_point, SSH_POINT);
    return true;
}

bool ssh_key_make(const uint32_t noise[8]) {
    mbedtls_ecp_keypair k;
    source_t from = { .turn = 0 };
    uint8_t raw[SECRET + SSH_POINT] = {0};
    size_t n = 0;
    memcpy(from.noise, noise, sizeof(from.noise));
    mbedtls_ecp_keypair_init(&k);
    bool ok = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &k, random_bytes, &from) == 0 &&
              mbedtls_ecp_check_pub_priv(&k, &k, random_bytes, &from) == 0 &&
              mbedtls_mpi_write_binary(&k.MBEDTLS_PRIVATE(d), raw, SECRET) == 0 &&
              mbedtls_ecp_point_write_binary(&k.MBEDTLS_PRIVATE(grp), &k.MBEDTLS_PRIVATE(Q), MBEDTLS_ECP_PF_UNCOMPRESSED, &n,
                                             raw + SECRET, SSH_POINT) == 0 && n == SSH_POINT && store_ssh_save(raw);
    if (ok) {
        memcpy(s_point, raw + SECRET, SSH_POINT);
        s_state = READY;
    }
    memset(raw, 0, sizeof(raw));
    memset(&from, 0, sizeof(from));
    mbedtls_ecp_keypair_free(&k);
    return ok;
}

void ssh_key_forget(void) {
    store_ssh_del();
    s_state = NONE;
}

bool ssh_key_sign(const uint8_t hash[32], uint8_t sig[64]) {
    uint8_t raw[SECRET + SSH_POINT];
    if (!store_ssh_read(raw)) return false;
    mbedtls_ecp_group grp;
    mbedtls_mpi d, r, s;
    source_t from = { .turn = 0 };
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    // Deterministic: a signature with a weak random number would give the key away.
    bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 && mbedtls_mpi_read_binary(&d, raw, SECRET) == 0 &&
              mbedtls_ecdsa_sign_det_ext(&grp, &r, &s, &d, hash, 32, MBEDTLS_MD_SHA256, random_bytes, &from) == 0 &&
              mbedtls_mpi_write_binary(&r, sig, 32) == 0 && mbedtls_mpi_write_binary(&s, sig + 32, 32) == 0;
    memset(raw, 0, sizeof(raw));
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecp_group_free(&grp);
    return ok;
}
