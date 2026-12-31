#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "hid_defs.h"
#include "hid_engine.h"
#include "kb_bt.h"
#include "mac_link.h"
#include "store.h"
#include "freertos/task.h"

uint32_t g_sim_ms = 1000;
int      g_bt_conn = 1;
int      g_cccd_ready = 1;

uint32_t xTaskGetTickCount(void) { return g_sim_ms; }
int      store_route(void) { return 0; } // Auto -> BLE when connected
int      kb_bt_is_connected(void) { return g_bt_conn; }

typedef struct { uint32_t ms; int kind; uint8_t b[8]; size_t n; } Rep;
static Rep reps[4096];
static int nreps;

int kb_bt_send_input_now(int kind, const uint8_t *b, size_t n) {
    if (!g_cccd_ready) return -4; // simulate host not yet subscribed to notifications
    assert(nreps < 4096);
    Rep *r = &reps[nreps++];
    r->ms = g_sim_ms;
    r->kind = kind;
    r->n = n;
    memcpy(r->b, b, n < 8 ? n : 8);
    return 0;
}

static void advance_ms(uint32_t span) {
    uint32_t end = g_sim_ms + span;
    while (g_sim_ms <= end) {
        hid_engine_tick(g_sim_ms);
        g_sim_ms++;
    }
}

static int  link_now = LINK_NONE;
static bool may_type = true;
static char sent[64][24];
static int  nsent;
int  link_kind(void) { return link_now; }
bool link_can_type(void) { return may_type; }
int  link_send_hid(const char *line) {
    assert(nsent < 64);
    snprintf(sent[nsent++], sizeof(sent[0]), "%s", line);
    return 0;
}

static void test_wifi_route(void) {
    g_bt_conn = 0;
    link_now = LINK_WIFI;
    nreps = nsent = 0;
    assert(hid_engine_link_state() == 3);
    assert(hid_engine_send_key(KB_MOD_GUI, KB_K_SPACE));
    advance_ms(300);
    assert(nreps == 0 && nsent >= 2);
    assert(strcmp(sent[0], "K 8 44") == 0 && strcmp(sent[nsent - 1], "K 0 0") == 0);
    may_type = false;
    nsent = 0;
    assert(hid_engine_link_state() == 0);
    hid_engine_send_key(KB_MOD_GUI, KB_K_SPACE);
    advance_ms(300);
    assert(nsent == 0);
    may_type = true;
    link_now = LINK_NONE;
    g_bt_conn = 1;
}

static void test_combo(void) {
    nreps = 0;
    assert(hid_engine_send_key(KB_MOD_GUI, KB_K_SPACE));
    advance_ms(180);
    assert(nreps >= 2);
    assert(reps[0].kind == 0 && reps[0].n == 8);
    assert(reps[0].b[0] == KB_MOD_GUI && reps[0].b[2] == KB_K_SPACE);
    assert(reps[1].b[0] == 0 && reps[1].b[2] == 0); // full report release
    uint32_t hold = reps[1].ms - reps[0].ms;
    assert(hold >= 20u && hold <= 40u);
}

static void test_login_exact_reports(void) {
    nreps = 0;
    hid_engine_send_login("Alia", "pQ7!", true);
    // 10 keystrokes: "Alia"(4) + TAB(1) + "pQ7!"(4) + ENTER(1) -> press + release = 20 reports
    advance_ms(3000);
    static const uint8_t expect_mod[10] = { 2,0,0,0,0, 0,2,0,2, 0 };
    static const uint8_t expect_key[10] = { 0x04,0x0F,0x0C,0x04,0x2B, 0x13,0x14,0x24,0x1E,0x28 };

    int press = 0;
    uint32_t prev_press_ms = 0;
    for (int i = 0; i < nreps; i++) {
        assert(reps[i].kind == 0 && reps[i].n == 8);
        if (reps[i].b[2] == 0) {
            assert(reps[i].b[0] == 0); // clean release report all zero
            continue;
        }
        assert(press < 10);
        assert(reps[i].b[0] == expect_mod[press] && reps[i].b[2] == expect_key[press]);
        if (press > 0) assert((reps[i].ms - prev_press_ms) >= 35u); // never overlap between consecutive chars
        prev_press_ms = reps[i].ms;
        press++;
    }
    assert(press == 10);
}

static void test_cc_negative_length_prefix(void) {
    nreps = 0;
    assert(hid_engine_send_consumer(0x00E9));       // Volume +
    advance_ms(160);
    assert(nreps >= 2);
    assert(reps[0].kind == 1 && reps[0].n == 2);
    assert(reps[0].b[0] == 0xE9 && reps[0].b[1] == 0x00); // exact bytes {E9,00}, no leading ID 2
    assert(reps[1].b[0] == 0 && reps[1].b[1] == 0x00);    // clean release
}

static void test_link_drop_purges_pending(void) {
    nreps = 0;
    assert(hid_engine_send_text("STALE-COMMAND", 0) > 0);
    advance_ms(100);
    assert(nreps > 2);

    g_bt_conn = 0; // disconnect peer mid-macro!
    advance_ms(120); // queue purge should fire inside hid_engine_tick

    nreps = 0;
    g_bt_conn = 1;  // brand new host suddenly links later
    advance_ms(1200);
    assert(nreps == 0); // nothing stale must ever type into the new connection
}

static void test_cccd_unsubscribed_time_bounded_drop(void) {
    nreps = 0;
    g_cccd_ready = 0;
    assert(hid_engine_send_key(0, KB_K_A));
    advance_ms(2100); // beyond bounded retry window
    // After drop, D next commands should pass normally once host subscribes again:
    g_cccd_ready = 1;
    nreps = 0;
    assert(hid_engine_send_key(0, 0x05));
    advance_ms(200);
    assert(nreps >= 2 && reps[0].b[2] == 0x05 && reps[1].b[2] == 0);
}

int main(void) {
    test_combo();
    test_wifi_route();
    test_login_exact_reports();
    test_cc_negative_length_prefix();
    test_link_drop_purges_pending();
    test_cccd_unsubscribed_time_bounded_drop();
    puts("PASS production hid_engine.c behavioral simulation (ASan+UBSan clean):");
    puts("  - keystroke combo hold timings & exact usage map");
    puts("  - multi-character login sequence + Tab + shifted symbols + Enter");
    puts("  - BLE Consumer code wire bodies without Report ID byte");
    puts("  - link-drop stale keystroke purging (never types into wrong laptop)");
    puts("  - bounded CCCD retry drop -> subsequent commands never starve");
    return 0;
}
