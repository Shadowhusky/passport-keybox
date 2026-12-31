#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char label[40];
    char user[96];
    char pass[128];
    uint8_t flags;   // bit0 = auto Enter after typing password
} kb_cred_rec_t;

int kb_cred_pack(const kb_cred_rec_t *in, uint8_t *out, size_t cap);
int kb_cred_unpack(kb_cred_rec_t *out, const uint8_t *in, size_t len);

typedef struct {
    char label[40];
    char b32[96];
    uint16_t period;
    uint8_t digits;
    uint8_t algo;      // 0 = SHA1, 1 = SHA256
} kb_totp_rec_t;

// The text of a QR code that phones join a network with. False when it does not fit.
bool kb_wifi_qr(const char *ssid, const char *pass, char *out, size_t cap);
int kb_totp_rec_make(kb_totp_rec_t *out, const char *label, const char *secret_b32,
                     int period, int digits, int algo);
int kb_totp_rec_pack(const kb_totp_rec_t *in, uint8_t *out, size_t cap);
int kb_totp_rec_unpack(kb_totp_rec_t *out, const uint8_t *in, size_t len);

typedef struct {
    char label[40];
    char spec[180];
} kb_macro_rec_t;

int kb_macro_rec_make(kb_macro_rec_t *out, const char *label, const char *spec);
int kb_macro_rec_pack(const kb_macro_rec_t *in, uint8_t *out, size_t cap);
int kb_macro_rec_unpack(kb_macro_rec_t *out, const uint8_t *in, size_t len);

typedef struct {
    char label[40];
    uint8_t method;      // 0 GET, 1 POST
    char url[220];
    char header[160];    // newline-separated extra header lines
    char body[140];
} kb_skey_rec_t;

int kb_skey_rec_make(kb_skey_rec_t *out, const char *label, const char *method_str,
                     const char *url, const char *header, const char *body);
int kb_skey_rec_pack(const kb_skey_rec_t *in, uint8_t *out, size_t cap);
int kb_skey_rec_unpack(kb_skey_rec_t *out, const uint8_t *in, size_t len);

int kb_mac_parse(const char *s, uint8_t mac[6]); /* 0 ok, -1 bad */
int kb_mac_format(const uint8_t mac[6], char *out, size_t cap);
int kb_wol_pack(char *out, size_t cap, const char *label, const char *mac_str); /* text label|MAC */
int kb_wol_unpack(const char *s, size_t len, char *label_out, uint8_t mac_out[6]);

#ifdef __cplusplus
}
#endif
