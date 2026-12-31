#include "rec_fmt.h"
#include "totp.h"
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static void cpy_lim(char *dst, const char *src, size_t maxchars) {
    size_t n = src ? strlen(src) : 0;
    if (n > maxchars) {
        n = maxchars;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--;   // never split a UTF-8 character
    }
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

int kb_cred_pack(const kb_cred_rec_t *in, uint8_t *out, size_t cap) {
    if (!in || !out) return -1;
    size_t l = strlen(in->label), u = strlen(in->user), p = strlen(in->pass);
    if (l > 39 || u > 95 || p > 127) return -1;
    size_t total = 4 + l + u + p;
    if (total > cap) return -2;
    out[0] = (uint8_t)l; out[1] = (uint8_t)u; out[2] = (uint8_t)p; out[3] = in->flags;
    size_t o = 4;
    memcpy(out + o, in->label, l); o += l;
    memcpy(out + o, in->user, u);  o += u;
    memcpy(out + o, in->pass, p);  o += p;
    return (int)total;
}

int kb_cred_unpack(kb_cred_rec_t *out, const uint8_t *in, size_t len) {
    if (!out || !in || len < 3) return -1;
    size_t l = in[0], u = in[1], p = in[2];
    size_t hdr = 4;
    uint8_t flags = 1;
    if (len == 3 + l + u + p) { hdr = 3; flags = 1; }
    if (hdr + l + u + p != len || l > 39 || u > 95 || p > 127) return -1;
    memset(out, 0, sizeof(*out));
    out->flags = flags;
    memcpy(out->label, in + hdr, l);          out->label[l] = 0;
    memcpy(out->user,  in + hdr + l, u);      out->user[u] = 0;
    memcpy(out->pass,  in + hdr + l + u, p);  out->pass[p] = 0;
    return 0;
}

int kb_totp_rec_make(kb_totp_rec_t *out, const char *label, const char *secret_b32,
                     int period, int digits, int algo) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    char all[sizeof(out->b32) + 1];
    kb_base32_clean(secret_b32 ? secret_b32 : "", all, sizeof(all));
    bool fits = strlen(all) < sizeof(out->b32);           // a key cut short makes wrong codes
    if (fits) memcpy(out->b32, all, strlen(all) + 1);
    memset(all, 0, sizeof(all));
    if (!fits) return -1;
    uint8_t raw[96];
    int r = kb_base32_decode(out->b32, raw, sizeof(raw));
    if (r < 8 || r > 64) return -1;
    cpy_lim(out->label, label && label[0] ? label : "Account", 39);
    out->period = (uint16_t)((period >= 10 && period <= 600) ? period : 30);
    out->digits = (uint8_t)((digits >= 6 && digits <= 8) ? digits : 6);
    out->algo = (algo == 1) ? 1 : 0;
    return 0;
}

int kb_totp_rec_pack(const kb_totp_rec_t *in, uint8_t *out, size_t cap) {
    if (!in || !out) return -1;
    size_t l = strlen(in->label), b = strlen(in->b32);
    if (l > 39 || b > 95 || b == 0 || 6 + l + b > cap) return -2;
    out[0] = (uint8_t)l;
    out[1] = (uint8_t)b;
    out[2] = in->digits ? in->digits : 6;
    out[3] = in->algo ? 1 : 0;
    wr16(out + 4, in->period ? in->period : 30);
    size_t o = 6;
    memcpy(out + o, in->label, l); o += l;
    memcpy(out + o, in->b32, b);   o += b;
    return (int)o;
}

int kb_totp_rec_unpack(kb_totp_rec_t *out, const uint8_t *in, size_t len) {
    if (!out || !in || len < 6) return -1;
    size_t l = in[0], b = in[1];
    if (l > 39 || b > 95 || b == 0 || 6 + l + b > len) return -1;
    memset(out, 0, sizeof(*out));
    memcpy(out->label, in + 6, l);     out->label[l] = 0;
    memcpy(out->b32, in + 6 + l, b);   out->b32[b] = 0;
    out->digits = in[2]; out->algo = in[3];
    out->period = rd16(in + 4);
    if (out->period < 1) out->period = 30;
    if (out->digits < 6 || out->digits > 8) out->digits = 6;
    out->algo = out->algo ? 1 : 0;
    return 0;
}

int kb_macro_rec_make(kb_macro_rec_t *out, const char *label, const char *spec) {
    if (!out || !spec || !spec[0]) return -1;
    memset(out, 0, sizeof(*out));
    cpy_lim(out->label, label && label[0] ? label : "Macro", 39);
    cpy_lim(out->spec, spec, 179);
    return 0;
}

int kb_macro_rec_pack(const kb_macro_rec_t *in, uint8_t *out, size_t cap) {
    if (!in || !out) return -1;
    size_t l = strlen(in->label), s = strlen(in->spec);
    if (l > 39 || s > 179 || s == 0 || 3 + l + s > cap) return -2;
    out[0] = (uint8_t)l;
    wr16(out + 1, (uint16_t)s);
    size_t total = 3 + l + s, o = 3;
    memcpy(out + o, in->label, l); o += l;
    memcpy(out + o, in->spec, s);  o += s;
    return (int)total;
}

int kb_macro_rec_unpack(kb_macro_rec_t *out, const uint8_t *in, size_t len) {
    if (!out || !in || len < 3) return -1;
    size_t l = in[0], s = rd16(in + 1);
    if (l > 39 || s > 179 || s == 0 || 3 + l + s > len) return -1;
    memset(out, 0, sizeof(*out));
    memcpy(out->label, in + 3, l);       out->label[l] = 0;
    memcpy(out->spec, in + 3 + l, s);    out->spec[s] = 0;
    return 0;
}

int kb_skey_rec_make(kb_skey_rec_t *out, const char *label, const char *method_str,
                     const char *url, const char *header, const char *body) {
    if (!out || !url || strlen(url) < 8 || strlen(url) > 219) return -1;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return -1;
    memset(out, 0, sizeof(*out));
    cpy_lim(out->label, label && label[0] ? label : "HTTP", 39);
    cpy_lim(out->url, url, 219);
    cpy_lim(out->header, header ? header : "", 159);
    cpy_lim(out->body, body ? body : "", 139);
    out->method = (method_str && eq_ci(method_str, "POST")) ? 1 : 0;
    return 0;
}

int kb_skey_rec_pack(const kb_skey_rec_t *in, uint8_t *out, size_t cap) {
    if (!in || !out) return -1;
    size_t l = strlen(in->label), u = strlen(in->url), h = strlen(in->header), b = strlen(in->body);
    if (l > 39 || u == 0 || u > 219 || h > 159 || b > 139) return -1;
    size_t total = 8 + l + u + h + b;
    if (total > cap) return -2;
    out[0] = (uint8_t)l; out[1] = in->method ? 1 : 0;
    wr16(out + 2, (uint16_t)u);
    wr16(out + 4, (uint16_t)h);
    wr16(out + 6, (uint16_t)b);
    size_t o = 8;
    memcpy(out + o, in->label,  l); o += l;
    memcpy(out + o, in->url,    u); o += u;
    memcpy(out + o, in->header, h); o += h;
    memcpy(out + o, in->body,   b); o += b;
    return (int)total;
}

int kb_skey_rec_unpack(kb_skey_rec_t *out, const uint8_t *in, size_t len) {
    if (!out || !in || len < 8) return -1;
    size_t l = in[0], u = rd16(in + 2), h = rd16(in + 4), b = rd16(in + 6);
    if (l > 39 || u == 0 || u > 219 || h > 159 || b > 139 || 8 + l + u + h + b > len) return -1;
    memset(out, 0, sizeof(*out));
    out->method = in[1] ? 1 : 0;
    memcpy(out->label,  in + 8,         l); out->label[l] = 0;
    memcpy(out->url,    in + 8 + l,     u); out->url[u] = 0;
    memcpy(out->header, in + 8 + l + u, h); out->header[h] = 0;
    memcpy(out->body,   in + 8 + l + u + h, b); out->body[b] = 0;
    return 0;
}

static int hex2(const char *p, int *out) {
        int r0 = -1, r1 = -1;
    if (p[0] >= '0' && p[0] <= '9') r0 = p[0] - '0';
    else if (p[0] >= 'a' && p[0] <= 'f') r0 = p[0] - 'a' + 10;
    else if (p[0] >= 'A' && p[0] <= 'F') r0 = p[0] - 'A' + 10;
    if (p[1] >= '0' && p[1] <= '9') r1 = p[1] - '0';
    else if (p[1] >= 'a' && p[1] <= 'f') r1 = p[1] - 'a' + 10;
    else if (p[1] >= 'A' && p[1] <= 'F') r1 = p[1] - 'A' + 10;
    if (r0 < 0 || r1 < 0) return -1;
    *out = (r0 << 4) | r1;
    return 0;
}

int kb_mac_parse(const char *s, uint8_t mac[6]) {
    if (!s || !mac) return -1;
    const char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    char sep = 0;
    for (int i = 0; i < 6; i++) {
        int v = 0;
        if (hex2(p, &v) != 0) return -1;
        mac[i] = (uint8_t)v;
        p += 2;
        if (i < 5) {
            if (*p != ':' && *p != '-' && *p != ' ') return -1;
            sep = *p++;
            if (sep == ' ') { while (*p == ' ') p++; }
            // accept the initial sep once
        }
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '\0') return -1;
    return 0;
}

int kb_mac_format(const uint8_t mac[6], char *out, size_t cap) {
    if (!out || cap < 18) return -1;
    snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 0;
}

int kb_wol_pack(char *out, size_t cap, const char *label, const char *mac_str) {
    if (!out) return -1;
    uint8_t mac[6];
    if (!label || !mac_str || !strlen(mac_str)) return -1;
    size_t l = strlen(label), m = strlen(mac_str);
    if (l == 0 || l > 28 || m > 30 || l + 1 + m + 1 > cap) return -1;
    if (memchr(label, '|', l) != NULL) return -1;
    if (kb_mac_parse(mac_str, mac) != 0) return -1;
    char fm[24];
    kb_mac_format(mac, fm, sizeof(fm));
    int n = snprintf(out, cap, "%s|%s", label, fm);
    return (n >= 0) ? n : -1;
}

int kb_wol_unpack(const char *s, size_t len, char *label_out, uint8_t mac_out[6]) {
    if (!s || !label_out || !mac_out) return -1;
    const char *bar = memchr(s, '|', len);
    if (!bar) return -1;
    size_t l = (size_t)(bar - s);
    size_t m = (size_t)(len - l - 1);
    if (l == 0 || l > 28 || m == 0 || m > 30) return -1;
    memcpy(label_out, s, l); label_out[l] = 0;
    char mb[32];
    if (m + 1 > sizeof(mb)) return -1;
    memcpy(mb, bar + 1, m); mb[m] = 0;
    return kb_mac_parse(mb, mac_out);
}

static bool put_escaped(char *out, size_t cap, size_t *at, const char *s) {
    for (; *s; s++) {
        bool special = strchr("\\;,:\"", *s) != NULL;
        if (*at + 1 + special >= cap) return false;
        if (special) out[(*at)++] = '\\';
        out[(*at)++] = *s;
    }
    out[*at] = 0;
    return true;
}

bool kb_wifi_qr(const char *ssid, const char *pass, char *out, size_t cap) {
    size_t at = (size_t)snprintf(out, cap, "WIFI:T:%s;S:", pass[0] ? "WPA" : "nopass");
    if (!ssid[0] || at >= cap || !put_escaped(out, cap, &at, ssid)) return false;
    if (pass[0]) {
        if (at + 3 >= cap) return false;
        memcpy(out + at, ";P:", 4);
        at += 3;
        if (!put_escaped(out, cap, &at, pass)) return false;
    }
    if (at + 2 >= cap) return false;
    memcpy(out + at, ";;", 3);
    return true;
}
