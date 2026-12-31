#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <CommonCrypto/CommonHMAC.h>

#include "kb_input.h"
#include "hid_defs.h"
#include "totp.h"
#include "rec_fmt.h"

static void ep_hmac(int sha256, const uint8_t *k, size_t kl,
                    const uint8_t *m, size_t ml, uint8_t *out) {
    uint8_t t[64];
    if (sha256) {
        CCHmac(kCCHmacAlgSHA256, k, kl, m, ml, t);
        memcpy(out, t, 32);
    } else {
        CCHmac(kCCHmacAlgSHA1, k, kl, m, ml, t);
        memcpy(out, t, 20);
        memset(out + 20, 0, 12);
    }
}

static void test_keys(void) {
    kb_input_t st;
    kb_input_init(&st);
    kb_input_on_press(&st, KB_BTN_UP, 100);
    assert(kb_input_on_release(&st, KB_BTN_UP, 150).kind == KB_ACT_TAP);

    kb_input_on_press(&st, KB_BTN_DOWN, 1000);
    kb_action_t a = kb_input_tick(&st, 1500);
    assert(a.kind == KB_ACT_LONG && a.btn == KB_BTN_DOWN);
    assert(kb_input_on_release(&st, KB_BTN_DOWN, 1700).kind == KB_ACT_RELEASE);

    kb_input_init(&st);
    kb_input_on_press(&st, KB_BTN_OK, 0);
    assert(kb_input_held_ms(&st, KB_BTN_OK, 125) == 125);
    assert(kb_input_tick(&st, 5001).kind == KB_ACT_EMERGENCY);
    assert(kb_input_on_release(&st, KB_BTN_OK, 6000).kind == KB_ACT_NONE);

    kb_input_init(&st);
    st.no_panic = true;                                   // the speech page is open
    kb_input_on_press(&st, KB_BTN_OK, 0);
    assert(kb_input_tick(&st, 500).kind == KB_ACT_LONG);
    for (uint32_t t = 520; t <= 60000; t += 20) assert(kb_input_tick(&st, t).kind == KB_ACT_NONE);
    st.no_panic = false;                                  // it closed by itself, OK is still down
    assert(kb_input_tick(&st, 60020).kind == KB_ACT_NONE);
    assert(kb_input_on_release(&st, KB_BTN_OK, 60040).kind == KB_ACT_RELEASE);
    printf("[PASS] button press/short/long/5s-recover state machine\n");
}

static void test_hid_codes(void) {
    assert(kb_hid_char('a').key == 0x04);
    assert(kb_hid_char('!').key == 0x1E && kb_hid_char('!').mod == KB_MOD_SHIFT);
    assert(kb_hid_char('0').key == 0x27);

    uint8_t mod = 0, key = 0;
    uint16_t u = 0;
    assert(kb_parse_shortcut("cmd+space", &mod, &key) == 0);
    assert(mod == KB_MOD_GUI && key == KB_K_SPACE);
    assert(kb_parse_shortcut("ctrl+cmd+q", &mod, &key) == 0);
    assert(mod == (KB_MOD_CTRL | KB_MOD_GUI) && key == 0x14);
    assert(kb_parse_shortcut("shift+cmd+4", &mod, &key) == 0);
    assert(mod == 0x0A && key == 0x21);
    assert(kb_parse_shortcut("alt+tab", &mod, &key) == 0);
    assert(mod == KB_MOD_ALT && key == KB_K_TAB);
    assert(kb_parse_shortcut("boguslit", &mod, &key) != 0);

    assert(kb_parse_consumer("vol+", &u) == 0 && u == KB_CC_VOL_UP);
    assert(kb_parse_consumer("play", &u) == 0 && u == KB_CC_PLAY_PAUSE);
    assert(kb_parse_consumer("mute", &u) == 0 && u == KB_CC_MUTE);
    printf("[PASS] US HID keyboard + consumer codes + shortcut parser\n");
}

static void test_rfc_totp(void) {
    const uint8_t k1[] = "12345678901234567890";
    const uint8_t k256[] = "12345678901234567890123456789012";
    const uint64_t times[3] = { 59ULL, 1111111109ULL, 1234567890ULL };
    const char *r1[3] = { "94287082", "07081804", "89005924" };
    const char *r2[3] = { "46119246", "68084774", "91819424" };
    char code[12];
    for (int i = 0; i < 3; i++) {
        assert(kb_totp_compute(ep_hmac, 0, k1, 20, times[i], 30, 8, code) == 0);
        assert(strcmp(code, r1[i]) == 0);
        assert(kb_totp_compute(ep_hmac, 1, k256, 32, times[i], 30, 8, code) == 0);
        assert(strcmp(code, r2[i]) == 0);
    }
    uint8_t b1[32], b2[32];
    int n1 = kb_base32_decode("JBSWY3DPEHPK3PXP", b1, sizeof(b1));
    int n2 = kb_base32_decode("jbsw y3dp-ehpk 3pxp", b2, sizeof(b2));
    assert(n1 == 10 && n2 == 10 && memcmp(b1, b2, 10) == 0);
    assert(kb_base32_decode("!!!bad", b1, sizeof(b1)) == -1);
    assert(kb_otp_remaining(30, 59) == 1);
    assert(kb_otp_remaining(30, 61) == 29);
    printf("[PASS] RFC-6238 SHA-1 and SHA-256 official vectors + Base32\n");
}

static void test_formats(void) {
    uint8_t buf[1024];

    kb_cred_rec_t c = {0}, check = {0};
    strcpy(c.label, "GitHub");
    strcpy(c.user, "sam");
    strcpy(c.pass, "Odd!pass#123$%");
    c.flags = 1;
    int n = kb_cred_pack(&c, buf, sizeof(buf));
    assert(n > 0 && kb_cred_unpack(&check, buf, (size_t)n) == 0);
    assert(strcmp(check.label, c.label) == 0 && strcmp(check.pass, c.pass) == 0);
    assert(check.flags == 1);

    kb_totp_rec_t t = {0}, tback = {0};
    assert(kb_totp_rec_make(&t, "GitHub", "jbsw y3dp-ehpk 3pxp", 30, 6, 0) == 0);
    assert(kb_totp_rec_make(&t, "bad", "xx", 30, 6, 0) != 0);
    char key[97];
    memset(key, 'A', 96); key[96] = 0;
    assert(kb_totp_rec_make(&t, "too long", key, 30, 6, 0) != 0);
    key[95] = 0;
    assert(kb_totp_rec_make(&t, "longest", key, 30, 6, 0) == 0);
    n = kb_totp_rec_pack(&t, buf, sizeof(buf));
    assert(kb_totp_rec_unpack(&tback, buf, (size_t)n) == 0);
    assert(strcmp(t.b32, tback.b32) == 0);

    kb_macro_rec_t m = {0}, mback = {0};
    assert(kb_macro_rec_make(&m, "Spotlight", "cmd+space") == 0);
    n = kb_macro_rec_pack(&m, buf, sizeof(buf));
    assert(kb_macro_rec_unpack(&mback, buf, (size_t)n) == 0);
    assert(strcmp(mback.spec, "cmd+space") == 0);

    kb_skey_rec_t sk = {0}, skback = {0};
    assert(kb_skey_rec_make(&sk, "Lamp", "POST", "http://192.168.1.50/api/lamp",
                            "X-Token: 7\nContent-Type: application/json", "{}") == 0);
    n = kb_skey_rec_pack(&sk, buf, sizeof(buf));
    assert(kb_skey_rec_unpack(&skback, buf, (size_t)n) == 0);
    assert(skback.method == 1 && strcmp(skback.header, sk.header) == 0);
    assert(strcmp(skback.body, "{}") == 0);

    uint8_t mac_a[6], mac_b[6];
    char wbuf[64], label_buf[40];
    assert(kb_mac_parse("a0-b1-c2-d3-e4-f5", mac_a) == 0);
    int wn = kb_wol_pack(wbuf, sizeof(wbuf), "Workstation", "A0:B1:C2:D3:E4:F5");
    assert(wn > 0 && kb_wol_unpack(wbuf, (size_t)wn, label_buf, mac_b) == 0);
    assert(strcmp(label_buf, "Workstation") == 0 && memcmp(mac_a, mac_b, 6) == 0);
    assert(kb_mac_parse("invalid", mac_a) != 0);
    printf("[PASS] structured credential/TOTP/macro/HTTP/WoL codecs\n");
}

static void test_shortcuts_and_utf8(void) {
    const char *good[] = { "cmd+z", "cmd+shift+4", "c:mute", "c:vol+", "text:Hello, 100%" };
    const char *bad[] = { "", "c:", "c:louder", "text:", "text:\xE4\xBD\xA0", "{ENTER}", "cmd+hello" };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) assert(kb_spec_ok(good[i]));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) assert(!kb_spec_ok(bad[i]));

    kb_macro_rec_t m = {0};   // 14 characters of 3 bytes do not fit in 39: 13 whole ones must remain
    assert(kb_macro_rec_make(&m, "\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0"
                                 "\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0", "cmd+z") == 0);
    assert(strlen(m.label) == 39);
    assert(kb_macro_rec_make(&m, "a\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0"
                                 "\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0\xE4\xBD\xA0", "cmd+z") == 0);
    assert(strlen(m.label) == 37);
    printf("[PASS] shortcut validation and Chinese labels\n");
}

static void test_wifi_qr(void) {
    char out[240], tight[24];
    assert(kb_wifi_qr("Home", "secret12", out, sizeof(out)) && !strcmp(out, "WIFI:T:WPA;S:Home;P:secret12;;"));
    assert(kb_wifi_qr("Cafe", "", out, sizeof(out)) && !strcmp(out, "WIFI:T:nopass;S:Cafe;;"));
    assert(kb_wifi_qr("a;b,c", "p:q\\r\"s", out, sizeof(out)) && !strcmp(out, "WIFI:T:WPA;S:a\\;b\\,c;P:p\\:q\\\\r\\\"s;;"));
    assert(!kb_wifi_qr("", "secret12", out, sizeof(out)) && !kb_wifi_qr("Home", "secret12", tight, sizeof(tight)));
    char ssid[33], pass[65];
    memset(ssid, ';', 32); ssid[32] = 0;
    memset(pass, ';', 64); pass[64] = 0;
    assert(kb_wifi_qr(ssid, pass, out, sizeof(out)));
    printf("[PASS] Wi-Fi code\n");
}

int main(void) {
    test_wifi_qr();
    test_shortcuts_and_utf8();
    test_keys();
    test_hid_codes();
    test_rfc_totp();
    test_formats();
    printf("\nALL HOST UNIT TESTS PASSED\n");
    return 0;
}
