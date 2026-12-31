#include "hid_engine.h"
#include "hid_defs.h"
#include "store.h"
#include "kb_bt.h"
#include "mac_link.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stdarg.h>

#define QBITS 512u
#define QMASK (QBITS - 1u)

typedef struct {
    uint8_t type;      // 1 = keyboard key tap, 2 = consumer tap, 3 = delay
    uint8_t a;         // key: mod; consumer: unused; delay: low byte part
    uint8_t b;         // key: keycode
    uint8_t pad;
    uint16_t ms;       // key: post-release gap ms; delay: wait ms (chunked <=60000)
} htok_t;

static htok_t qring[QBITS];
static size_t q_r, q_w, q_n;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t bridge_seen_ms;

static uint8_t m_buttons;
static volatile int sdx, sdy, swheel;
static uint32_t last_mouse_send_ms;

static int phase;          // 0 idle, 1 key-hold, 2 post-gap, 3 consumer-hold, 4 delay-wait
static uint32_t due_ms;
static htok_t active_tok;
static uint32_t last_link_state;

static uint32_t millis_now(void) {
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void hid_engine_note_usb_bridge(void) {
    bridge_seen_ms = millis_now();
}

void hid_engine_forget_usb_bridge(void) {
    bridge_seen_ms = 0;
}

bool hid_engine_usb_bridge_active(void) {
    uint32_t b = bridge_seen_ms;
    if (!b) return false;
    uint32_t now = millis_now();
    return (uint32_t)(now - b) < 6500u;
}

int hid_engine_link_state(void) {
    int route = store_route();
    bool bt_ok = kb_bt_is_connected();
    bool us_ok = hid_engine_usb_bridge_active();
    if (route == 1) return bt_ok ? 1 : 0;
    if (route == 2) return us_ok ? 2 : 0;
    if (bt_ok) return 1;
    if (us_ok) return 2;
    return link_kind() == LINK_WIFI && link_can_type() ? 3 : 0;
}

// The hub on the Mac presses the key: the same line over USB and over Wi-Fi.
static int emit_line(int link, const char *fmt, ...) {
    char line[24];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (link == 3) return link_send_hid(line);
    int n = printf("KBHID %s\n", line);
    fflush(stdout);
    return n >= 0 ? 0 : -7;
}

static int emit_key(uint8_t mod, uint8_t key) {
    int r = hid_engine_link_state();
    if (r == 1) {
        uint8_t pkt[8] = { 0 };
        pkt[0] = mod;
        pkt[2] = key;
        return kb_bt_send_input_now(0, pkt, 8);
    }
    if (r >= 2) return emit_line(r, "K %u %u", (unsigned)mod, (unsigned)key);
    return -2;
}

static int emit_consumer(uint16_t usage) {
    int r = hid_engine_link_state();
    if (r == 1) {
        uint8_t pkt[2] = { (uint8_t)(usage & 0xFFu), (uint8_t)(usage >> 8) };
        return kb_bt_send_input_now(1, pkt, 2);
    }
    if (r >= 2) return emit_line(r, "C %u", (unsigned)usage);
    return -2;
}


static void clear_queue(void) {
    taskENTER_CRITICAL(&s_mux);
    q_r = q_w = q_n = 0;
    phase = 0;
    due_ms = 0;
    taskEXIT_CRITICAL(&s_mux);
}

int hid_engine_queue_pending(void) {
    return (int)q_n;
}
void hid_engine_abort_queue(void) {
    clear_queue();
    emit_key(0, 0);
}

static int push_key_full(uint8_t mod, uint8_t key, uint16_t gap_ms) {
    if (key == 0) return 0; // unprintable char silently skipped
    taskENTER_CRITICAL(&s_mux);
    if (q_n >= QBITS - 16u) { taskEXIT_CRITICAL(&s_mux); return 0; }
    htok_t t = { 1, mod, key, 0, gap_ms ? gap_ms : 24 };
    qring[q_w] = t; q_w = (q_w + 1u) & QMASK; q_n++;
    taskEXIT_CRITICAL(&s_mux);
    return 1;
}

int hid_engine_send_key(uint8_t mod, uint8_t key) {
    return push_key_full(mod, key, 24);
}

int hid_engine_send_consumer(uint16_t usage) {
    taskENTER_CRITICAL(&s_mux);
    if (q_n >= QBITS - 16u) { taskEXIT_CRITICAL(&s_mux); return 0; }
    htok_t t = { 2, 0, 0, 0, usage };
    qring[q_w] = t; q_w = (q_w + 1u) & QMASK; q_n++;
    taskEXIT_CRITICAL(&s_mux);
    return 1;
}

int hid_engine_send_text(const char *text, uint32_t pre_delay_ms) {
    if (!text) return 0;
    if (pre_delay_ms > 0) {
        uint32_t left = pre_delay_ms;
        while (left > 0) {
            uint16_t part = left > 60000u ? 60000u : (uint16_t)left;
            taskENTER_CRITICAL(&s_mux);
            if (q_n >= QBITS) { taskEXIT_CRITICAL(&s_mux); return 0; }
            htok_t d = { 3, 0, 0, 0, part };
            qring[q_w] = d; q_w = (q_w + 1u) & QMASK; q_n++;
            taskEXIT_CRITICAL(&s_mux);
            left -= part;
        }
    }
    int added = 0;
    for (const char *p = text; *p; ++p) {
        kb_hid_keycode_t c = kb_hid_char(*p);
        if (c.key) {
            if (push_key_full(c.mod, c.key, 24)) added++;
        }
    }
    return added;
}

int hid_engine_send_login(const char *user, const char *pass, bool auto_enter) {
    hid_engine_send_text(user ? user : "", 0);
    int r = push_key_full(0, KB_K_TAB, 180);
    int r2 = hid_engine_send_text(pass ? pass : "", 0);
    int r3 = 1;
    if (auto_enter) r3 = push_key_full(0, KB_K_ENTER, 40);
    return r + r2 + r3;
}

int hid_engine_run_macro_spec(const char *spec) {
    if (!spec || !spec[0]) return 0;
    if (strncmp(spec, "c:", 2) == 0) {
        uint16_t usage = 0;
        if (kb_parse_consumer(spec + 2, &usage) != 0) return 0;
        return hid_engine_send_consumer(usage);
    }
    if (strncmp(spec, "text:", 5) == 0) {
        return hid_engine_send_text(spec + 5, 0);
    }
    uint8_t mod = 0, key = 0;
    if (kb_parse_shortcut(spec, &mod, &key) != 0) return 0;
    return hid_engine_send_key(mod, key);
}



static void send_mouse_pkt(int link, uint8_t b0, int dx, int dy, int wh) {
    if (link == 1) {
        uint8_t pkt[4] = { b0, (uint8_t)(int8_t)dx, (uint8_t)(int8_t)dy, (uint8_t)(int8_t)wh };
        kb_bt_send_input_now(2, pkt, 4);
    } else if (link >= 2) {
        emit_line(link, "M %u %d %d %d", (unsigned)b0, dx, dy, wh);
    }
}

void hid_engine_mouse_step(int8_t dx, int8_t dy, int8_t wheel) {
    taskENTER_CRITICAL(&s_mux);
    sdx += dx;
    sdy += dy;
    swheel += wheel;
    if (sdx > 900) sdx = 900;
    if (sdx < -900) sdx = -900;
    if (sdy > 900) sdy = 900;
    if (sdy < -900) sdy = -900;
    taskEXIT_CRITICAL(&s_mux);
}

static bool click_pending;
static uint32_t click_due_ms;

void hid_engine_mouse_click(uint8_t buttons) {
    m_buttons = buttons;
    click_pending = true;
    int link = hid_engine_link_state();
    send_mouse_pkt(link, buttons, 0, 0, 0);
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    click_due_ms = now + 45u;
}

static void q_pop_front(void) {
    taskENTER_CRITICAL(&s_mux);
    if (q_n > 0) { q_r = (q_r + 1u) & QMASK; q_n--; }
    taskEXIT_CRITICAL(&s_mux);
}

static uint32_t next_retry_ms;
static uint32_t retry_window_ms;
static uint32_t offline_since_ms;

static void step_mouse_flow(uint32_t now, int link) {
    if (click_pending && (int32_t)(now - click_due_ms) >= 0) {
        click_pending = false;
        m_buttons = 0;
        send_mouse_pkt(link, 0, 0, 0, 0);
    }
    if (!link || (uint32_t)(now - last_mouse_send_ms) < 20u) return;

    int dx = 0, dy = 0, wh = 0;
    taskENTER_CRITICAL(&s_mux);
    int a = sdx, b = sdy, c = swheel;
    if (a || b || c) {
        dx = a > 96 ? 96 : (a < -96 ? -96 : a);
        dy = b > 96 ? 96 : (b < -96 ? -96 : b);
        wh = c > 30 ? 30 : (c < -30 ? -30 : c);
        sdx -= dx; sdy -= dy; swheel -= wh;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (dx || dy || wh) {
        last_mouse_send_ms = now;
        send_mouse_pkt(link, m_buttons, dx, dy, wh);
    }
}

static void step_offline_queue(uint32_t now, int link) {
    if (link == 0) {
        if (phase != 0) {
            phase = 0;
            active_tok.type = 0;
        }
        if (last_link_state != 0) {
            q_r = q_w = q_n = 0;
        }
        if (q_n > 0) {
            if (!offline_since_ms) offline_since_ms = now;
            if ((uint32_t)(now - offline_since_ms) > 8000u) { clear_queue(); }
        } else {
            offline_since_ms = 0;
        }
        last_link_state = 0;
        return;
    }
    offline_since_ms = 0;
    last_link_state = link;
}

static bool pop_one(uint32_t now) {
    htok_t tok;
    bool have = false;
    taskENTER_CRITICAL(&s_mux);
    if (q_n > 0) { tok = qring[q_r]; have = true; }
    taskEXIT_CRITICAL(&s_mux);
    if (!have) return false;

    if (tok.type == 3) {
        q_pop_front();
        unsigned span = tok.ms < 20 ? 20 : tok.ms;
        active_tok = tok;
        phase = 4;
        due_ms = now + span;
        return true;
    }

    int rc = -1;
    if (tok.type == 2) rc = emit_consumer(tok.ms);
    else rc = emit_key(tok.a, tok.b);

    if (rc == 0) {
        q_pop_front();
        active_tok = tok;
        if (tok.type == 2) { phase = 3; due_ms = now + 32u; }
        else { phase = 1; due_ms = now + 22u; }
        next_retry_ms = 0;
        retry_window_ms = 0;
        return true;
    }

    if (!retry_window_ms) retry_window_ms = now;
    if ((uint32_t)(now - retry_window_ms) > 1800u) {
        q_pop_front();
        retry_window_ms = 0;
        ESP_LOGW("hid_engine", "Dropped key blocked by unready CCCD transport");
        next_retry_ms = now + 20u;
        return true;
    }
    next_retry_ms = now + 40u;
    return false;
}

static void finish_or_release_active(uint32_t now) {
    if (phase == 0 || phase == 4) {
        if (phase == 4 && (int32_t)(now - due_ms) >= 0) { phase = 0; active_tok.type = 0; }
        return;
    }
    if (phase == 2) {
        phase = (int32_t)(now - due_ms) >= 0 ? 0 : 2;
        if (phase == 0) active_tok.type = 0;
        return;
    }
    if ((int32_t)(now - due_ms) < 0) return;

    if (phase == 1) {
        emit_key(0, 0);
        unsigned gap = active_tok.ms ? active_tok.ms : 24;
        phase = 2;
        due_ms = now + (gap < 18u ? 18u : (gap > 2000u ? 2000u : gap));
    } else if (phase == 3) {
        emit_consumer(0);
        phase = 2;
        due_ms = now + 28u;
    }
}

void hid_engine_tick(uint32_t now) {
    int link = hid_engine_link_state();
    step_mouse_flow(now, link);
    step_offline_queue(now, link);
    if (!link) return;

    if (phase == 0 && (int32_t)(now - next_retry_ms) >= 0) {
        pop_one(now);
    }
    finish_or_release_active(now);
}
