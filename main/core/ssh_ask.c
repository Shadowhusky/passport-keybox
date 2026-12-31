#include "ssh_ask.h"
#include "crypto_hash.h"

#include <string.h>

static const char KIND[] = "ecdsa-sha2-nistp256", CURVE[] = "nistp256";

typedef struct { const uint8_t *at; size_t left; bool bad; } reader_t;
typedef struct { const uint8_t *at; size_t n; } bytes_t;

static bytes_t take(reader_t *r, size_t n) {
    bytes_t b = { r->at, n };
    if (r->bad || n > r->left) { r->bad = true; return (bytes_t){ r->at, 0 }; }
    r->at += n;
    r->left -= n;
    return b;
}

static bytes_t string(reader_t *r) {
    bytes_t b = take(r, 4);
    return b.n ? take(r, (size_t)b.at[0] << 24 | (size_t)b.at[1] << 16 | (size_t)b.at[2] << 8 | b.at[3]) : b;
}

static bool is(bytes_t b, const char *text) { return b.n == strlen(text) && memcmp(b.at, text, b.n) == 0; }

static bool copy_name(char *out, size_t cap, bytes_t b) {
    if (!b.n || b.n >= cap) return false;
    for (size_t i = 0; i < b.n; i++) if (b.at[i] < 0x21 || b.at[i] > 0x7E) return false;
    memcpy(out, b.at, b.n);
    out[b.n] = '\0';
    return true;
}

static uint8_t *put(uint8_t *p, const void *data, size_t n) {
    p[0] = p[1] = p[2] = 0;
    p[3] = (uint8_t)n;
    memcpy(p + 4, data, n);
    return p + 4 + n;
}

void ssh_key_blob(const uint8_t point[SSH_POINT], uint8_t out[SSH_BLOB]) {
    put(put(put(out, KIND, strlen(KIND)), CURVE, strlen(CURVE)), point, SSH_POINT);
}

static int read_login(reader_t r, const uint8_t point[SSH_POINT], ssh_ask_t *out) {
    static const uint8_t REQUEST = 50, YES = 1;
    uint8_t mine[SSH_BLOB];
    bytes_t session = string(&r), type = take(&r, 1), user = string(&r), service = string(&r), method = string(&r), has = take(&r, 1);
    bytes_t kind = string(&r), key = string(&r);
    if (r.bad || session.n < 20 || session.n > 64 || *type.at != REQUEST || *has.at != YES) return SSH_UNKNOWN;
    bool bound = is(method, "publickey-hostbound-v00@openssh.com");
    if ((!bound && !is(method, "publickey")) || !is(service, "ssh-connection") || !is(kind, KIND)) return SSH_UNKNOWN;
    ssh_key_blob(point, mine);
    if (key.n != SSH_BLOB || memcmp(key.at, mine, SSH_BLOB) != 0) return SSH_UNKNOWN;
    if (bound) {
        bytes_t host = string(&r);
        if (r.bad || !host.n) return SSH_UNKNOWN;
        kb_sha256_bytes(host.at, host.n, out->host);
        out->bound = true;
    }
    return !r.left && copy_name(out->name, sizeof(out->name), user) ? SSH_LOGIN : SSH_UNKNOWN;
}

static int read_note(reader_t r, ssh_ask_t *out) {
    (void)take(&r, 6);
    bytes_t space = string(&r), reserved = string(&r), hash = string(&r), digest = string(&r);
    (void)reserved;
    bool ok = !r.bad && !r.left && ((is(hash, "sha512") && digest.n == 64) || (is(hash, "sha256") && digest.n == 32));
    return ok && copy_name(out->name, sizeof(out->name), space) ? SSH_NOTE : SSH_UNKNOWN;
}

int ssh_ask_read(const uint8_t *d, size_t n, const uint8_t point[SSH_POINT], ssh_ask_t *out) {
    memset(out, 0, sizeof(*out));
    reader_t r = { d, n, false };
    out->kind = n > 6 && memcmp(d, "SSHSIG", 6) == 0 ? read_note(r, out) : read_login(r, point, out);
    if (out->kind == SSH_UNKNOWN) memset(out, 0, sizeof(*out));
    return out->kind;
}

void ssh_fingerprint(const uint8_t hash[32], char out[44]) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 43; i++) {
        int bit = i * 6, two = hash[bit / 8] << 8 | (bit / 8 + 1 < 32 ? hash[bit / 8 + 1] : 0);
        out[i] = set[two >> (10 - bit % 8) & 63];
    }
    out[43] = '\0';
}

void ssh_art(const uint8_t hash[32], int steps, ssh_art_t *out) {
    int x = SSH_ART_W / 2, y = SSH_ART_H / 2;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < steps && i < SSH_ART_STEPS; i++) {
        int two = hash[i / 4] >> (i % 4 * 2);
        x += two & 1 ? 1 : -1;
        y += two & 2 ? 1 : -1;
        x = x < 0 ? 0 : x >= SSH_ART_W ? SSH_ART_W - 1 : x;
        y = y < 0 ? 0 : y >= SSH_ART_H ? SSH_ART_H - 1 : y;
        out->cell[y][x]++;
    }
    out->x = (uint8_t)x;
    out->y = (uint8_t)y;
}
