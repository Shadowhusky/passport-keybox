#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "rec_fmt.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KB_MAX_VAULT    16
#define KB_MAX_TOTP     20
#define KB_MAX_MACRO    24
#define KB_MAX_SKEY     8
#define KB_MAX_WOL      4

void store_init(void);

int  store_brightness(void);   void store_set_brightness(int value);
int  store_volume(void);       void store_set_volume(int value);
int  store_sleep_sec(void);    void store_set_sleep_sec(int seconds);  // 0 = never turn off backlight automatically
int  store_tz_min(void);       void store_set_tz_min(int minutes_from_utc);
int  store_route(void);        void store_set_route(int mode);          // 0=Auto, 1=BLE HID only, 2=USB serial bridge
int  store_lang(void);         void store_set_lang(int lang);         // 0 English, 1 Chinese
int  store_say(void);          void store_set_say(int on);              // answers spoken aloud
int  store_home(void);         void store_set_home(int packed);         // faces of the home screen, 4 bits each and counted from 1; 0 = as delivered
int  store_money_hidden(void); void store_set_money_hidden(int on);     // amounts of money covered
int  store_alerts(void);       void store_set_alerts(int mode);         // 0 all, 1 questions only, 2 off
int  store_alarm(void);        void store_set_alarm(int packed);       // see alarm in ui/live_senses.c
int  store_last_radio(void);   void store_set_last_radio(int kind);     // the badge starts with the radio used last
void store_pass(char *name, size_t name_cap, char *line, size_t line_cap, char *link, size_t link_cap);
void store_set_pass(const char *name, const char *line, const char *link);
void store_btname(char *out, size_t cap);
void store_set_btname(const char *name);

void store_wifi_ssid(char *out, size_t cap);
int  store_wifi_pass(char *out, size_t cap);
void store_set_wifi(const char *ssid, const char *pass);
void store_forget_wifi(void);

void store_bridge(char *url_out, size_t url_cap, char *tok_out, size_t tok_cap);
void store_set_bridge(const char *url, const char *tok);

int  store_vault_save(int index, const kb_cred_rec_t *rec);
int  store_vault_add(const kb_cred_rec_t *rec);
int  store_vault_read(int index, kb_cred_rec_t *out);
int  store_vault_del(int index);

bool store_ssh_read(uint8_t out[97]);          // the private number and the public point; not part of any backup
bool store_ssh_save(const uint8_t in[97]);
void store_ssh_del(void);

int  store_totp_save(int index, const kb_totp_rec_t *rec);
int  store_totp_add(const kb_totp_rec_t *rec);
int  store_totp_read(int index, kb_totp_rec_t *out);
int  store_totp_del(int index);

int  store_macro_save(int index, const kb_macro_rec_t *rec);
int  store_macro_add(const kb_macro_rec_t *rec);
int  store_macro_read(int index, kb_macro_rec_t *out);
int  store_macro_del(int index);

int  store_skey_save(int index, const kb_skey_rec_t *rec);
int  store_skey_read(int index, kb_skey_rec_t *out);
int  store_skey_del(int index);

int  store_wol_save(int index, const char *label, const char *mac_str);
int  store_wol_read(int index, char *label_out, size_t label_cap, uint8_t mac[6]);
int  store_wol_del(int index);

// Plain-text snapshot, secrets included: for the local USB command line only.
// Adds a small batch to `data` and returns the next cursor, or -1 after the last batch. Start with 0.
struct cJSON;
int store_backup_page(int cursor, struct cJSON *data);

#ifdef __cplusplus
}
#endif
