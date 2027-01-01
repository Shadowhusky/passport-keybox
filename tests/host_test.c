#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <CommonCrypto/CommonHMAC.h>

#include "kb_input.h"
#include "hid_defs.h"
#include "totp.h"
#include "rec_fmt.h"
#include "ssh_ask.h"
#include "wake_time.h"
#include "batt_log.h"
#include "sense.h"
#include "sonar.h"
#include "crypto_hash.h"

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

static const uint8_t SSH_TEST_POINT[SSH_POINT] = {
    0x04, 0x76, 0x7f, 0xdc, 0x45, 0x08, 0x79, 0xb0, 0x6f, 0xa5, 0x79, 0x83, 0xb4, 0x41, 0x87, 0xd0, 0x51, 0xae, 0x62, 0xd7, 0x4f, 0x8b,
    0x9f, 0x69, 0xb0, 0x3f, 0xb5, 0x2d, 0xf9, 0x9e, 0xae, 0x17, 0x0a, 0x5b, 0xe1, 0x53, 0xb4, 0xb6, 0x7b, 0xb7, 0x04, 0xe2, 0x50, 0x8d,
    0xe1, 0xe3, 0x9e, 0x33, 0x3b, 0xc0, 0x17, 0xa2, 0x6a, 0x31, 0xb2, 0x00, 0x10, 0xa0, 0xdc, 0x67, 0xfd, 0xbd, 0x7f, 0x81, 0x36 };

static size_t ssh_put(uint8_t *to, size_t at, const void *data, size_t n) {
    to[at] = to[at + 1] = 0;
    to[at + 2] = (uint8_t)(n >> 8);
    to[at + 3] = (uint8_t)n;
    memcpy(to + at + 4, data, n);
    return at + 4 + n;
}

static size_t ssh_login(uint8_t *d, const char *user, const char *service, const uint8_t *point, bool bound) {
    uint8_t blob[SSH_BLOB], session[32] = { 7 };
    const char *method = bound ? "publickey-hostbound-v00@openssh.com" : "publickey";
    size_t n = ssh_put(d, 0, session, sizeof(session));
    d[n++] = 50;
    n = ssh_put(d, n, user, strlen(user));
    n = ssh_put(d, n, service, strlen(service));
    n = ssh_put(d, n, method, strlen(method));
    d[n++] = 1;
    n = ssh_put(d, n, "ecdsa-sha2-nistp256", 19);
    ssh_key_blob(point, blob);
    n = ssh_put(d, n, blob, sizeof(blob));
    return bound ? ssh_put(d, n, "the host's key", 14) : n;
}

static void test_ssh(void) {
    uint8_t d[700], blob[SSH_BLOB], hash[32], other[SSH_POINT];
    ssh_ask_t a;
    size_t n = ssh_login(d, "git", "ssh-connection", SSH_TEST_POINT, false);
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_LOGIN && !strcmp(a.name, "git") && !a.bound);
    for (size_t cut = 0; cut < n; cut++) assert(ssh_ask_read(d, cut, SSH_TEST_POINT, &a) == SSH_UNKNOWN);
    d[n] = 0;
    assert(ssh_ask_read(d, n + 1, SSH_TEST_POINT, &a) == SSH_UNKNOWN);
    memcpy(other, SSH_TEST_POINT, sizeof(other));
    other[9] ^= 1;
    assert(ssh_ask_read(d, n, other, &a) == SSH_UNKNOWN);
    n = ssh_login(d, "root", "ssh-connection", SSH_TEST_POINT, true);
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_LOGIN && !strcmp(a.name, "root") && a.bound);
    kb_sha256_bytes((const uint8_t *)"the host's key", 14, hash);
    assert(memcmp(a.host, hash, 32) == 0);
    n = ssh_login(d, "root", "something-else", SSH_TEST_POINT, false);
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_UNKNOWN);
    n = ssh_login(d, "gi t", "ssh-connection", SSH_TEST_POINT, false);
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_UNKNOWN);
    d[0] = 0xFF;                                    // a length far beyond the end
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_UNKNOWN);

    memcpy(d, "SSHSIG", 6);
    n = ssh_put(d, 6, "git", 3);
    n = ssh_put(d, n, "", 0);
    n = ssh_put(d, n, "sha512", 6);
    n = ssh_put(d, n, d + 100, 64);
    assert(ssh_ask_read(d, n, SSH_TEST_POINT, &a) == SSH_NOTE && !strcmp(a.name, "git"));
    assert(ssh_ask_read(d, n - 1, SSH_TEST_POINT, &a) == SSH_UNKNOWN);

    // As drawn by `ssh-keygen -lv` for this key; S and E mark the start and the end.
    static const char *const drawn[SSH_ART_H] = {
        " .oo ..          ", " .. +.    o   . .", "   o +.  o o o  o", "  . = ... o . ++ ", "   o   .SO   *..E",
        "        + @ =.o .", "         X @ =.  ", "          X *. . ", "            ...  " };
    static const char marks[] = " .o+=*BOX@%&#/^";
    ssh_art_t art;
    ssh_key_blob(SSH_TEST_POINT, blob);
    kb_sha256_bytes(blob, sizeof(blob), hash);
    char print[44];
    ssh_fingerprint(hash, print);
    assert(!strcmp(print, "QIhkPdqW1h817szUR26emuCE/QmXOcoccsucvR3UR+0"));
    ssh_art(hash, SSH_ART_STEPS, &art);
    for (int y = 0; y < SSH_ART_H; y++) for (int x = 0; x < SSH_ART_W; x++) {
        char c = marks[art.cell[y][x]];
        if (x == SSH_ART_W / 2 && y == SSH_ART_H / 2) c = 'S';
        if (x == art.x && y == art.y) c = 'E';
        assert(c == drawn[y][x]);
    }
    printf("[PASS] SSH requests and the picture of a key\n");
}

static void test_wake(void) {
    const uint32_t fri = 1798761600u;               // Friday, 1 January 2027, 00:00
    assert(wake_in(fri, 450, WAKE_ONCE) == 450 * 60);
    assert(wake_in(fri + 450 * 60, 450, WAKE_DAILY) == 86400);
    assert(wake_in(fri + 450 * 60 - 1, 450, WAKE_WORKDAYS) == 1);
    assert(wake_in(fri + 450 * 60, 450, WAKE_WORKDAYS) == 3 * 86400);
    assert(wake_in(fri + 86400, 0, WAKE_WORKDAYS) == 2 * 86400);
    assert(wake_nap(0) == 0 && wake_nap(200) == 0);
    for (int off = -5; off <= 5; off += 5) {        // a clock that is 5 % wrong still wakes in time
        uint32_t left = 3 * 86400;
        for (int i = 0; wake_nap(left); i++) {
            uint32_t slept = wake_nap(left) * (uint32_t)(100 + off) / 100;
            assert(slept < left && i < 8);
            left -= slept;
        }
        assert(left > 60 && left < 600);
    }
    printf("[PASS] alarm times\n");
}

static void test_battery(void) {
    static batt_log_t l;
    memset(&l, 0xA5, sizeof(l));                    // what the memory holds after power was lost
    assert(batt_minutes_left(&l) == -1 && !batt_charging(&l));
    uint32_t t = 1798761600u;
    for (int i = 0; i <= 24; i++) batt_log_add(&l, t + (uint32_t)i * 300, 90 - i / 2);     // 12 % in 2 hours
    assert(l.n == 25 && batt_minutes_left(&l) == 78 * 120 / 12);
    batt_log_add(&l, t + 24 * 300 + 200, 10);
    assert(l.n == 25);
    batt_log_add(&l, t + 30 * 300, 70);
    assert(l.n == 31 && l.soc[29] == BATT_GAP && l.soc[30] == 70 && batt_minutes_left(&l) == -1);
    batt_log_add(&l, t + 31 * 300, 71);
    assert(batt_charging(&l) && batt_minutes_left(&l) == -1);
    for (int i = 32; i < 700; i++) batt_log_add(&l, t + (uint32_t)i * 300, 50);
    assert(l.n == BATT_SLOTS && !batt_charging(&l));
    batt_log_add(&l, t, 40);
    assert(l.n == 1);
    printf("[PASS] battery log\n");
}

// Echoes over two paths; `move` turns the second one, as a body in the room does.
static void room(int8_t raw[SENSE_RAW], double move, int gain) {
    for (int k = 0; k < 64; k++) {
        double c = k < 32 ? k : k - 64, a = 1 + 0.5 * cos(c * 0.21 + 1 + move);
        raw[k * 2 + 1] = (int8_t)(a * gain + rand() % 3 - 1);
        raw[k * 2] = (int8_t)(rand() % 3 - 1);
    }
}

static void test_sense(void) {
    sense_t s;
    int8_t raw[SENSE_RAW];
    srand(7);
    sense_start(&s);
    for (int i = 0; i < SENSE_LEARN + 2000; i++) {
        room(raw, 0, 25 + rand() % 30);             // the gain changes all the time, the room does not
        (void)sense_frame(&s, raw);
        assert(!sense_moved(&s));
    }
    assert(!sense_learning(&s));
    for (int i = 0; i < 80; i++) {                  // the router changes between its aerials
        room(raw, i / 20 % 2 ? 1.5 : 0, 40);
        (void)sense_frame(&s, raw);
        assert(!sense_moved(&s));
    }
    int n = 0;
    while (!sense_moved(&s) && n < 200) { room(raw, n++ * 0.3, 40); (void)sense_frame(&s, raw); }
    assert(n >= 14 && n < 30);
    for (int i = 0; i < 200; i++) { room(raw, n++ * 0.3, 40); (void)sense_frame(&s, raw); }
    assert(sense_moved(&s));
    for (int i = 0; i < 60; i++) { room(raw, n * 0.3, 40); (void)sense_frame(&s, raw); }
    assert(!sense_moved(&s));
    printf("[PASS] movement in a room\n");
}

static int s_warmth;                                        // of the speaker, in 1/1000 of its chirp: the case rings on by so much

// One round of the microphone: the chirp, a surface at mm, something weaker at 40 cm, and noise.
static void sonar_round(sonar_t *s, int mm, int loud, int noise) {
    static int32_t x[SONAR_CHUNK * SONAR_FAR];
    static uint32_t dice = 1;
    int n = SONAR_CHUNK * s->chunks;
    memset(x, 0, sizeof(x));
    for (int i = 0; i < SONAR_CHIRP; i++) {
        x[(1100 + i) % n] += s->wave[i] / 2;
        if (mm) x[(1100 + (mm - 12) * 2 * 48 / 343 + i) % n] += s->wave[i] * loud / mm / 100;
        x[(1100 + 112 + i) % n] += s->wave[i] / 2000;
        x[(1100 + 18 + i) % n] += s->wave[i] * s_warmth / 2000;
    }
    for (int i = 0; i < n; i += SONAR_CHUNK) {
        int16_t pcm[SONAR_CHUNK];
        for (int k = 0; k < SONAR_CHUNK; k++) {
            dice = dice * 1664525u + 1013904223u;
            pcm[k] = (int16_t)(x[i + k] + (noise ? (int)((dice >> 16) % (uint32_t)(noise * 2 + 1)) - noise : 0));
        }
        sonar_hear(s, pcm);
    }
    assert(s->ready >= 0);
}

static void test_sonar(void) {
    static sonar_t s;
    static sonar_view_t v;
    sonar_init(&s, SONAR_FAR);
    for (int i = 0; i < SONAR_FAR; i++) sonar_hear(&s, (int16_t[SONAR_CHUNK]){ 0 });
    assert(!sonar_look(&s, &v) && s.ready == -1);
    for (int mm = 500; mm <= 4700; mm += 350) {
        for (int noise = 5; noise <= 105; noise += 100) {
            sonar_forget(&s);
            int steady = 0;
            for (int i = 0; i < 30; i++) {
                sonar_round(&s, mm, 450, noise);
                assert(sonar_look(&s, &v));
                if (v.is_steady) { steady++; assert(abs(v.mm - mm) <= 12); }
            }
            assert(steady > 10 || (noise > 5 && mm > 2000));
        }
    }
    sonar_forget(&s);
    for (int i = 0; i < 30; i++) { sonar_round(&s, 0, 0, 5); assert(sonar_look(&s, &v) && !v.is_steady); }      // nothing there: no number that it trusts

    sonar_init(&s, SONAR_FAST);
    for (int i = 0; i < SONAR_LEARNS; i++) { s_warmth = i / 2; sonar_round(&s, 0, 0, 5); assert(sonar_hand(&s) == -1); }
    for (int i = 0; i < 200; i++) { s_warmth = 18 + i / 2; sonar_round(&s, 0, 0, 5); assert(sonar_hand(&s) == 0); }      // nobody there, and the speaker gets warm
    for (int mm = 140; mm <= 500; mm += 20) { sonar_round(&s, mm, 250, 5); assert(abs(sonar_hand(&s) - mm) <= 15); }
    for (int i = 0; i < 20; i++) { sonar_round(&s, 0, 0, 5); assert(sonar_hand(&s) == 0); }
    int seen = 0;
    for (int i = 0; i < 300; i++) { sonar_round(&s, 260, 250, 5); seen += sonar_hand(&s) > 0; }        // a cup that was put there is no hand for long
    assert(seen > 20 && seen < 200);
    printf("[PASS] distance by sound\n");
}

int main(void) {
    test_ssh();
    test_wake();
    test_battery();
    test_sense();
    test_sonar();
    test_wifi_qr();
    test_shortcuts_and_utf8();
    test_keys();
    test_hid_codes();
    test_rfc_totp();
    test_formats();
    printf("\nALL HOST UNIT TESTS PASSED\n");
    return 0;
}
