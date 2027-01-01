#include "mac_link.h"
#include "app_kb.h"
#include "audio_kit.h"
#include "crypto_hash.h"
#include "hid_engine.h"
#include "radio_mgr.h"
#include "senses.h"
#include "serial_proto.h"
#include "ssh_key.h"
#include "store.h"
#include "ui_core.h"

#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "mbedtls/gcm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

static const char *TAG = "mac_link";

enum {
    PORT = 53421, FRAME_MAX = 1300, GCM_TAG = 16, HEAD = 3,        // length (2) and type (1) before the body
    UNPLUGGED_MS = 300,                                             // a busy moment looks like a pulled cable for some ms
    GREET_MS = 4000,                                                // the hub leaves a hello within 3 s of its own unanswered
    AWAKE_MS = 15000,
    PING_MS = 10000, DEAD_MS = 25000, SPEECH = 512, SPEECH_USB = 320,
    PIECES = 6, PIECE = 2048, RING = PIECES * PIECE,                // 0.77 s of speech; small pieces fit a crowded heap
    HEARD_MS = 100,
    VOICE_LEAD = 4000,                                              // 0.25 s in store before a voice starts, or starts again
    HID_LINES = 24, HID_LINE = 24,
};

typedef struct { uint16_t len; uint8_t raw[]; } msg_t;             // raw: HEAD, body, room for the tag

static SemaphoreHandle_t s_lock;                                   // guards everything the hub told us
static QueueHandle_t s_out;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static struct {
    link_agent_t agent[LINK_MAX_AGENTS];
    int agents, working;
    link_today_t today;
    bool has_today, can_type, can_ask, can_act;
    link_alert_t alert;
    link_detail_t detail;
    link_said_t said;
    link_eye_t eye;
    uint8_t eye_bits[LINK_EYE_BYTES];
    link_order_t order;
    link_speed_t speed;
    link_clip_t clip;
    link_stats_t stats;
    link_market_t market;
    link_quote_t *quote;                                            // MARKET_ROWS of them while the page is open
    link_quote1_t *quote1;
    link_sign_t sign;
    uint32_t alerts, details, saids, eyes, orders, dids, replies, speeds, clips, stat_count, signs, markets;
    bool did_ok, replied_ok;
} s_hub;

static volatile bool s_usb_greet;                                   // a hub on the cable waits for our hello
static volatile bool s_usb_ready, s_wifi_ready;                    // the hub has said hello there
static volatile bool s_token_changed = true;
static char s_token[136], s_host[40];

typedef struct { uint8_t *piece[PIECES]; size_t head, tail; bool open, ending; } ring_t;
static struct { ring_t r; bool on, drop; } s_mic;                                   // under s_mux
static struct { ring_t r; bool wanted, flows; uint32_t since, told; unsigned dry, lost; } s_voice;  // under s_mux; lost: samples
static struct { char line[HID_LINES][HID_LINE]; int n; } s_hid;                     // under s_mux

static struct {
    int fd;
    bool keyed;
    mbedtls_gcm_context gcm;
    uint64_t sent, received;
    uint32_t last_in, last_out;
    uint8_t *in;
    size_t fill;
} s_net = { .fd = -1 };

static bool post(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static uint32_t ms(void) { return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS); }

// ---------- what the hub says ----------

static const char *text(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static double number(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

static uint32_t epoch(const cJSON *o, const char *key) {
    double v = number(o, key);
    return v > 0 && v < 4294967295.0 ? (uint32_t)v : 0;
}

static int whole(const cJSON *o, const char *key) {
    double v = number(o, key);
    return v > -1e6 && v < 1e6 ? (int)(v < 0 ? v - 0.5 : v + 0.5) : 0;
}

static bool yes(const cJSON *o, const char *key) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, key)); }

static uint8_t state_of(const char *st) {
    static const char *const NAMES[AGENT_STATES] = { "ask", "work", "limit", "done", "idle" };
    for (uint8_t i = 0; i < AGENT_STATES; i++) if (strcmp(st, NAMES[i]) == 0) return i;
    return AGENT_IDLE;
}

static void read_agent(const cJSON *o, link_agent_t *a) {
    memset(a, 0, sizeof(*a));
    ui_utf8_copy(a->id, sizeof(a->id), text(o, "id"));
    ui_utf8_copy(a->name, sizeof(a->name), text(o, "name"));
    a->state = state_of(text(o, "st"));
    a->codex = strcmp(text(o, "app"), "codex") == 0;
    a->at = epoch(o, "at");
    int v = whole(o, "v");
    a->busy = (uint8_t)(v < 0 ? 0 : v > 9 ? 9 : v);
}

static void take_hello(const cJSON *m) {
    s_hub.can_type = yes(m, "type");
    s_hub.can_ask = yes(m, "ai");
    s_hub.can_act = whole(m, "v") >= 2;
    uint32_t e = epoch(m, "epoch");
    if (e > 1700000000u) {
        int64_t off = (int64_t)e - (int64_t)time(NULL);
        struct timeval tv = { .tv_sec = (time_t)e };
        if (off > 3 || off < -3) (void)settimeofday(&tv, NULL);
    }
    if (cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(m, "tz"))) {
        int tz = whole(m, "tz");
        if (tz >= -720 && tz <= 840 && tz != store_tz_min()) store_set_tz_min(tz);
    }
}

static void take_agents(const cJSON *m) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(m, "list"), *it;
    int n = 0;
    cJSON_ArrayForEach(it, list) {
        if (n == LINK_MAX_AGENTS) break;
        read_agent(it, &s_hub.agent[n++]);
    }
    s_hub.agents = n;
    s_hub.working = whole(m, "work");
}

static void take_event(const cJSON *m) {
    link_alert_t *a = &s_hub.alert;
    read_agent(m, &a->who);
    a->secs = epoch(m, "secs");
    a->note = yes(m, "note");
    ui_utf8_copy(a->text, sizeof(a->text), text(m, "text"));
    a->who.at = (uint32_t)time(NULL);
    for (int i = 0; i < s_hub.agents; i++)
        if (strcmp(s_hub.agent[i].id, a->who.id) == 0 && s_hub.agent[i].state == a->who.state) a->who.at = s_hub.agent[i].at;
    s_hub.alerts++;
}

static void take_today(const cJSON *m) {
    link_today_t *t = &s_hub.today;
    memset(t, 0, sizeof(*t));
    const char *cal = text(m, "cal");
    t->calendar = strcmp(cal, "ok") == 0;
    t->denied = strcmp(cal, "denied") == 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "events")) {
        if (t->count == LINK_MAX_EVENTS) break;
        link_event_t *e = &t->event[t->count++];
        e->at = epoch(it, "at");
        e->end = epoch(it, "end");
        ui_utf8_copy(e->name, sizeof(e->name), text(it, "name"));
        ui_utf8_copy(e->where, sizeof(e->where), text(it, "where"));
    }
    const cJSON *wx = cJSON_GetObjectItemCaseSensitive(m, "wx");
    if (cJSON_IsObject(wx)) {
        t->weather = true;
        t->temp = whole(wx, "temp");
        t->high = whole(wx, "high");
        t->low = whole(wx, "low");
        t->code = whole(wx, "code");
        t->rain = epoch(wx, "rain");
    }
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(m, "at"), *lat = cJSON_GetArrayItem(at, 0), *lon = cJSON_GetArrayItem(at, 1);
    if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon) && lat->valuedouble >= -90 && lat->valuedouble <= 90 &&
        lon->valuedouble >= -180 && lon->valuedouble <= 180) {
        t->placed = true;
        t->lat = (int)lat->valuedouble;
        t->lon = (int)lon->valuedouble;
    }
    s_hub.has_today = true;
}

static void take_speed(const cJSON *m) {
    const char *st = text(m, "st");
    s_hub.speed = (link_speed_t){ strcmp(st, "run") == 0 ? SPEED_RUN : strcmp(st, "done") == 0 ? SPEED_DONE : SPEED_FAIL,
                                  (float)number(m, "down"), (float)number(m, "up"), whole(m, "ms"), whole(m, "mb") };
    s_hub.speeds++;
}

static void take_clip(const cJSON *m) {
    link_clip_t *c = &s_hub.clip;
    c->ok = yes(m, "ok");
    snprintf(c->err, sizeof(c->err), "%s", text(m, "err"));
    snprintf(c->text, sizeof(c->text), "%s", text(m, "text"));
    s_hub.clips++;
}

static void take_stats(const cJSON *m) {
    link_stats_t *s = &s_hub.stats;
    memset(s, 0, sizeof(*s));
    s->cpu = whole(m, "cpu");
    s->mem = whole(m, "mem");
    s->disk = whole(m, "disk");
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "top")) {
        if (s->count == 3) break;
        ui_utf8_copy(s->top[s->count].name, sizeof(s->top[0].name), text(it, "name"));
        s->top[s->count++].cpu = (float)number(it, "cpu");
    }
    s_hub.stat_count++;
}

static uint8_t curve(const cJSON *m, const char *key, uint8_t *out, size_t cap) {
    const char *data = text(m, key);
    size_t n = 0;
    if (!data[0] || mbedtls_base64_decode(out, cap, &n, (const unsigned char *)data, strlen(data)) != 0) return 0;
    for (size_t i = 0; i < n; i++) if (out[i] > 100) out[i] = 100;
    return n < 2 ? 0 : (uint8_t)n;
}

static int hundredths(const cJSON *o, const char *key) {
    double v = number(o, key) * 100;
    return v > -1e8 && v < 1e8 ? (int)(v < 0 ? v - 0.5 : v + 0.5) : 0;
}

static void take_market(const cJSON *m) {
    static const char *const STATES[] = { "", "net", "key", "refused", "off" };
    if (!s_hub.quote) return;
    link_market_t *k = &s_hub.market;
    const char *st = text(m, "st");
    k->tab = whole(m, "tab");
    k->state = MARKET_OLD;
    for (int i = 0; i < 5; i++) if (strcmp(st, STATES[i]) == 0) k->state = MARKET_OK + i;
    k->has = yes(m, "has");
    int n = whole(m, "n"), at = whole(m, "i");
    k->count = n < 0 ? 0 : n > MARKET_ROWS ? MARKET_ROWS : n;
    ui_utf8_copy(k->at, sizeof(k->at), text(m, "at"));
    ui_utf8_copy(k->sum, sizeof(k->sum), text(m, "sum"));
    ui_utf8_copy(k->gain, sizeof(k->gain), text(m, "g"));
    k->change = hundredths(m, "c");
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "r")) {
        if (at < 0 || at >= k->count) break;
        link_quote_t *q = &s_hub.quote[at++];
        uint32_t key = epoch(it, "k");
        int change = hundredths(it, "c");
        if (q->key != key) memset(q, 0, sizeof(*q));
        else if (strcmp(q->price, text(it, "p")) != 0 && change != q->change) {
            q->moved = change < q->change ? -1 : 1;
            q->moved_ms = (uint32_t)(esp_timer_get_time() / 1000);
        }
        q->key = key;
        q->change = change;
        q->closed = yes(it, "z");
        ui_utf8_copy(q->name, sizeof(q->name), text(it, "n"));
        ui_utf8_copy(q->note, sizeof(q->note), text(it, "s"));
        ui_utf8_copy(q->price, sizeof(q->price), text(it, "p"));
        q->points = curve(it, "l", q->spark, sizeof(q->spark));
    }
    if (at >= k->count) s_hub.markets++;                  // the last part of the list
}

static void take_quote(const cJSON *m) {
    link_quote1_t *q = s_hub.quote1;
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->key = epoch(m, "k");
    q->change = hundredths(m, "c");
    q->mark = whole(m, "m");
    q->closed = yes(m, "z");
    ui_utf8_copy(q->name, sizeof(q->name), text(m, "n"));
    ui_utf8_copy(q->price, sizeof(q->price), text(m, "p"));
    ui_utf8_copy(q->gain, sizeof(q->gain), text(m, "g"));
    ui_utf8_copy(q->from, sizeof(q->from), text(m, "from"));
    ui_utf8_copy(q->to, sizeof(q->to), text(m, "to"));
    const cJSON *facts = cJSON_GetObjectItemCaseSensitive(m, "f");
    for (int i = 0; i < 3; i++) {
        const cJSON *f = cJSON_GetArrayItem(facts, i);
        ui_utf8_copy(q->fact[i], sizeof(q->fact[i]), cJSON_IsString(f) ? f->valuestring : "");
    }
    q->points = curve(m, "l", q->line, sizeof(q->line));
    s_hub.markets++;
}

static void take_detail(const cJSON *m) {
    link_detail_t *d = &s_hub.detail;
    const char *kind = text(m, "k"), *words = text(m, "text");
    read_agent(m, &d->who);
    ui_utf8_copy(d->ask, sizeof(d->ask), text(m, "ask"));
    ui_utf8_copy(d->text, sizeof(d->text), words);
    d->n = whole(m, "n");
    d->reply = !d->n ? REPLY_NONE : strcmp(kind, "may") == 0 ? REPLY_MAY : strcmp(kind, "pick") == 0 ? REPLY_PICK : REPLY_SAY;
    d->too_long = yes(m, "long");
    if (d->reply == REPLY_MAY && strcmp(d->text, words) != 0) { d->reply = REPLY_SAY; d->too_long = true; }
    ui_utf8_copy(d->folder, sizeof(d->folder), text(m, "dir"));
    ui_utf8_copy(d->step, sizeof(d->step), text(m, "do"));
    ui_utf8_copy(d->on, sizeof(d->on), text(m, "on"));
    d->steps = whole(m, "i");
    const char *can = text(m, "can");
    d->can_read = strchr(can, 'r');
    d->can_show = strchr(can, 'w');
    d->can_stop = strchr(can, 'x');
    d->options = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(m, "o")) {
        if (d->options == LINK_MAX_OPTIONS) break;
        ui_utf8_copy(d->option[d->options++], sizeof(d->option[0]), cJSON_IsString(it) ? it->valuestring : "");
    }
    s_hub.details++;
}

static void take_said(const cJSON *m) {
    link_said_t *s = &s_hub.said;
    s->ok = yes(m, "ok");
    ui_utf8_copy(s->how, sizeof(s->how), text(m, s->ok ? "how" : "err"));
    ui_utf8_copy(s->text, sizeof(s->text), text(m, "text"));
    if (strcmp(s->how, "heard") == 0) ui_utf8_copy(s->heard, sizeof(s->heard), text(m, "text"));
    const char *cmd = text(m, "cmd");
    s->n = strlen(cmd) < sizeof(s->cmd) ? whole(m, "n") : 0;       // never ask about a command that is not shown in full
    snprintf(s->cmd, sizeof(s->cmd), "%s", cmd);
    s->page = cJSON_GetObjectItemCaseSensitive(m, "page") ? whole(m, "page") : -1;
    s->param = whole(m, "p");
    s->steps = whole(m, "i");
    s_hub.saids++;
}

static void take_eye(const cJSON *m) {
    link_eye_t *e = &s_hub.eye;
    const char *data = text(m, "d");
    if (data[0]) {
        int w = whole(m, "w"), h = whole(m, "h");
        size_t need = (size_t)((w + 7) / 8 * h), got = 0;
        if (w < 8 || w > 120 || h < 8 || h > 60 || need > LINK_EYE_BYTES) return;
        uint8_t *bits = malloc(need);
        if (!bits) return;
        bool ok = mbedtls_base64_decode(bits, need, &got, (const unsigned char *)data, strlen(data)) == 0 && got == need;
        if (ok) {
            memcpy(s_hub.eye_bits, bits, need);
            e->w = w;
            e->h = h;
            e->picture++;
        }
        free(bits);
        if (!ok) return;
    }
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(m, "x"), *y = cJSON_GetObjectItemCaseSensitive(m, "y");
    e->x = cJSON_IsNumber(x) ? whole(m, "x") : -1;
    e->y = cJSON_IsNumber(y) ? whole(m, "y") : -1;
    if (e->x < 0 || e->y < 0 || e->x >= e->w || e->y >= e->h) e->x = e->y = -1;
    s_hub.eyes++;
}

static void take_order(const cJSON *m) {
    link_order_t *o = &s_hub.order;
    *o = (link_order_t){ .n = whole(m, "n"), .i = whole(m, "i"), .bl = -1, .vol = -1, .alerts = -1, .say = -1, .home = -1, .dim = -1, .hide = -1 };
    if (cJSON_GetObjectItemCaseSensitive(m, "bl")) o->bl = whole(m, "bl");
    if (cJSON_GetObjectItemCaseSensitive(m, "vol")) o->vol = whole(m, "vol");
    if (cJSON_GetObjectItemCaseSensitive(m, "alerts")) o->alerts = whole(m, "alerts");
    if (cJSON_GetObjectItemCaseSensitive(m, "say")) o->say = whole(m, "say");
    if (cJSON_GetObjectItemCaseSensitive(m, "home")) o->home = (int)epoch(m, "home");
    if (cJSON_GetObjectItemCaseSensitive(m, "dim")) o->dim = whole(m, "dim");
    if (cJSON_GetObjectItemCaseSensitive(m, "hide")) o->hide = whole(m, "hide");
    snprintf(o->what, sizeof(o->what), "%s", text(m, "a"));
    snprintf(o->kind, sizeof(o->kind), "%s", text(m, "k"));
    snprintf(o->lang, sizeof(o->lang), "%s", text(m, "lang"));
    if (strlen(text(m, "spec")) < sizeof(o->spec)) strcpy(o->spec, text(m, "spec"));
    if (strlen(text(m, "s")) < sizeof(o->words)) strcpy(o->words, text(m, "s"));
    s_hub.orders++;
}

static void tell_key(int n) {
    uint8_t point[SSH_POINT];
    char b64[92] = "";
    size_t len = 0;
    if (ssh_key_point(point)) (void)mbedtls_base64_encode((unsigned char *)b64, sizeof(b64), &len, point, sizeof(point));
    (void)post("{\"t\":\"key\",\"n\":%d,\"d\":\"%s\"}", n, b64);
}

static void refuse(int n, const char *why) { (void)post("{\"t\":\"sig\",\"n\":%d,\"err\":\"%s\"}", n, why); }

static void take_sign(const cJSON *m) {
    enum { MOST = 900 };
    const char *data = text(m, "d");
    int n = whole(m, "n");
    link_sign_t *s = &s_hub.sign;
    if (yes(m, "off")) {
        if (s->n == n) { s->n = 0; s_hub.signs++; }
        return;
    }
    uint8_t point[SSH_POINT], *raw = malloc(MOST);
    size_t len = 0;
    ssh_ask_t ask;
    if (!raw) refuse(n, "memory");
    else if (n <= 0 || mbedtls_base64_decode(raw, MOST, &len, (const unsigned char *)data, strlen(data)) != 0) refuse(n, "data");
    else if (!ssh_key_point(point)) refuse(n, "nokey");
    else if (ssh_ask_read(raw, len, point, &ask) == SSH_UNKNOWN) refuse(n, "unknown");
    else {
        s->ask = ask;
        kb_sha256_bytes(raw, len, s->hash);
        ui_utf8_copy(s->host, sizeof(s->host), text(m, "host"));
        ui_utf8_copy(s->by, sizeof(s->by), text(m, "by"));
        s->n = n;
        s_hub.signs++;
    }
    free(raw);
}

// ---------- sound in store ----------

static uint8_t *ring_at(ring_t *r, size_t pos) { return &r->piece[pos % RING / PIECE][pos % PIECE]; }

static bool ring_pieces(uint8_t *piece[PIECES]) {
    bool ok = true;
    for (int i = 0; i < PIECES; i++) ok = (piece[i] = malloc(PIECE)) && ok;
    if (!ok) for (int i = 0; i < PIECES; i++) free(piece[i]);
    return ok;
}

static void ring_close(ring_t *r) {
    uint8_t *old[PIECES];
    taskENTER_CRITICAL(&s_mux);
    memcpy(old, r->piece, sizeof(old));
    memset(r, 0, sizeof(*r));
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < PIECES; i++) free(old[i]);
}

static bool ring_put(ring_t *r, const uint8_t *in, size_t n) {
    taskENTER_CRITICAL(&s_mux);
    bool fits = r->open && !r->ending && r->head - r->tail + n <= RING;
    if (fits) {
        for (size_t i = 0; i < n; i++) *ring_at(r, r->head + i) = in[i];
        r->head += n;
    }
    taskEXIT_CRITICAL(&s_mux);
    return fits;
}

static int16_t from_ulaw(uint8_t u) {
    u = (uint8_t)~u;
    int v = ((((u & 0x0F) << 3) + 0x84) << (u >> 4 & 7)) - 0x84;
    return (int16_t)(u & 0x80 ? -v : v);
}

int link_voice_take(int16_t *pcm, int want) {
    uint8_t u[160];
    int n = 0;
    if (want > (int)sizeof(u)) want = sizeof(u);
    taskENTER_CRITICAL(&s_mux);
    ring_t *r = &s_voice.r;
    int have = (int)(r->head - r->tail);
    if (have >= VOICE_LEAD || r->ending) s_voice.flows = true;
    else if (have < want) {
        s_voice.dry += s_voice.flows;
        s_voice.flows = false;
    }
    if (!r->open || (r->ending && !have)) n = -1;
    else if (s_voice.flows) {
        n = have < want ? have : want;
        for (int i = 0; i < n; i++) u[i] = *ring_at(r, r->tail + (size_t)i);
        r->tail += (size_t)n;
    }
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < n; i++) pcm[i] = from_ulaw(u[i]);
    return n;
}

static void voice_begin(void) {
    uint8_t *piece[PIECES];
    if (!s_voice.wanted || s_voice.r.open || s_mic.r.open || !ring_pieces(piece)) return;
    taskENTER_CRITICAL(&s_mux);
    memset(&s_voice.r, 0, sizeof(s_voice.r));
    memcpy(s_voice.r.piece, piece, sizeof(piece));
    s_voice.flows = false;
    s_voice.dry = s_voice.lost = 0;
    s_voice.r.open = true;
    s_voice.since = s_voice.told = ms();
    taskEXIT_CRITICAL(&s_mux);
    audio_kit_say();
    (void)post("{\"t\":\"heard\",\"n\":0}");
}

static void voice_put(const uint8_t *u, size_t n) {
    if (s_voice.r.open && !ring_put(&s_voice.r, u, n)) s_voice.lost += n;
}

static void take_voice(const cJSON *m) {
    const char *data = text(m, "d");
    if (data[0]) {
        uint8_t u[SPEECH];
        size_t n = 0;
        if (mbedtls_base64_decode(u, sizeof(u), &n, (const unsigned char *)data, strlen(data)) == 0) {
            const cJSON *at = cJSON_GetObjectItemCaseSensitive(m, "at");             // USB can lose a line
            unsigned here = (unsigned)s_voice.r.head + s_voice.lost;
            if (cJSON_IsNumber(at) && at->valuedouble > here) s_voice.lost += (unsigned)at->valuedouble - here;
            voice_put(u, n);
        }
    } else if (yes(m, "on")) voice_begin();
    else {
        taskENTER_CRITICAL(&s_mux);
        s_voice.r.ending = true;
        s_voice.wanted = false;
        taskEXIT_CRITICAL(&s_mux);
    }
}

// The hub sends by what the speaker has played, not by its own clock. The pieces go back once the last of them was read.
static void step_voice(void) {
    if (!s_voice.r.open) return;
    bool over = !audio_kit_saying() && ms() - s_voice.since > 200u;
    if (over || ms() - s_voice.told >= HEARD_MS) {
        s_voice.told = ms();
        (void)post("{\"t\":\"heard\",\"n\":%u,\"dry\":%u,\"lost\":%u}", (unsigned)s_voice.r.tail + s_voice.lost, s_voice.dry, s_voice.lost);
    }
    if (over) ring_close(&s_voice.r);
}

static uint32_t s_used_ms;       // when the badge and the hub last had something to say to each other

static void take(const cJSON *m) {
    const char *t = text(m, "t");
    if (strcmp(t, "agents") != 0 && strcmp(t, "today") != 0 && strcmp(t, "ping") != 0) s_used_ms = ms();
    if (strcmp(t, "voice") == 0) { take_voice(m); return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (strcmp(t, "hello") == 0) take_hello(m);
    else if (strcmp(t, "agents") == 0) take_agents(m);
    else if (strcmp(t, "event") == 0) take_event(m);
    else if (strcmp(t, "today") == 0) take_today(m);
    else if (strcmp(t, "speed") == 0) take_speed(m);
    else if (strcmp(t, "clip") == 0) take_clip(m);
    else if (strcmp(t, "stats") == 0) take_stats(m);
    else if (strcmp(t, "mkt") == 0) take_market(m);
    else if (strcmp(t, "mkt1") == 0) take_quote(m);
    else if (strcmp(t, "sign") == 0) take_sign(m);
    else if (strcmp(t, "key") == 0) tell_key(whole(m, "n"));
    else if (strcmp(t, "agent") == 0) {
        take_detail(m);
    } else if (strcmp(t, "said") == 0) {
        take_said(m);
    } else if (strcmp(t, "eye") == 0) {
        take_eye(m);
    } else if (strcmp(t, "ask") == 0) {
        take_order(m);
    } else if (strcmp(t, "did") == 0) {
        bool reply = strcmp(text(m, "a"), "reply") == 0 || strcmp(text(m, "a"), "act") == 0;
        *(reply ? &s_hub.replied_ok : &s_hub.did_ok) = yes(m, "ok");
        (*(reply ? &s_hub.replies : &s_hub.dids))++;
    }
    xSemaphoreGive(s_lock);
}

static void forget_hub(void) {
    if (s_usb_ready || s_wifi_ready) return;
    s_voice.wanted = false;
    audio_kit_say_stop();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_hub.agents = s_hub.working = 0;
    s_hub.has_today = s_hub.can_type = s_hub.can_ask = false;
    if (s_hub.sign.n) { s_hub.sign.n = 0; s_hub.signs++; }
    xSemaphoreGive(s_lock);
}

// ---------- sending ----------

static bool post(const char *fmt, ...) {
    if (!s_out || link_kind() == LINK_NONE) return false;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    msg_t *m = malloc(sizeof(*m) + HEAD + n + 1 + GCM_TAG);
    if (!m) return false;
    m->len = (uint16_t)n;
    va_start(ap, fmt);
    vsnprintf((char *)m->raw + HEAD, (size_t)n + 1, fmt, ap);
    va_end(ap);
    if (xQueueSend(s_out, &m, 0) == pdTRUE) return true;
    free(m);
    return false;
}

static void net_close(const char *why) {
    if (s_net.fd < 0) return;
    close(s_net.fd);
    s_net.fd = -1;
    mbedtls_gcm_free(&s_net.gcm);
    free(s_net.in);
    s_net.in = NULL;
    s_wifi_ready = false;
    ESP_LOGI(TAG, "link closed: %s", why);
    forget_hub();
}

static bool send_all(const uint8_t *p, size_t n) {
    while (n) {
        int w = send(s_net.fd, p, n, 0);
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    s_net.last_out = ms();
    return true;
}

static void nonce(uint8_t out[12], uint8_t direction, uint64_t counter) {
    memset(out, 0, 12);
    out[0] = direction;
    for (int i = 0; i < 8; i++) out[11 - i] = (uint8_t)(counter >> (8 * i));
}

// `raw` holds HEAD bytes, `len` bytes of body, and room for the tag.
static bool net_send(uint8_t *raw, size_t len, char type) {
    uint8_t iv[12];
    size_t plain = len + 1, wire = plain + GCM_TAG;
    raw[2] = (uint8_t)type;
    nonce(iv, 2, s_net.sent++);
    if (mbedtls_gcm_crypt_and_tag(&s_net.gcm, MBEDTLS_GCM_ENCRYPT, plain, iv, sizeof(iv), NULL, 0,
                                  raw + 2, raw + 2, GCM_TAG, raw + 2 + plain) != 0) return false;
    raw[0] = (uint8_t)(wire >> 8);
    raw[1] = (uint8_t)wire;
    return send_all(raw, 2 + wire);
}

static bool net_json(const char *body) {
    uint8_t raw[HEAD + 96 + GCM_TAG];
    size_t n = strlen(body);
    if (n > 96) return false;
    memcpy(raw + HEAD, body, n);
    return net_send(raw, n, 'J');
}

static void hello(char *out, size_t cap) {
    snprintf(out, cap, "{\"t\":\"hello\",\"fw\":\"%s\",\"lang\":\"%s\"}", KB_FW_VERSION, ui_lang() ? "zh" : "en");
}

static void send_msg(msg_t *m) {
    if (s_usb_ready) serial_proto_line("KBHUB ", (char *)m->raw + HEAD, m->len);
    else if (s_wifi_ready && !net_send(m->raw, m->len, 'J')) net_close("send");
}

static void flush_hid(void) {
    char lines[HID_LINES][HID_LINE];
    int n;
    if (!s_wifi_ready || !s_hid.n) return;
    taskENTER_CRITICAL(&s_mux);
    n = s_hid.n;
    memcpy(lines, s_hid.line, (size_t)n * HID_LINE);
    s_hid.n = 0;
    taskEXIT_CRITICAL(&s_mux);
    uint8_t *raw = malloc(HEAD + 24 + HID_LINES * (HID_LINE + 3) + GCM_TAG);
    if (!raw) return;
    char *p = (char *)raw + HEAD;
    int at = sprintf(p, "{\"t\":\"hid\",\"l\":[");
    for (int i = 0; i < n; i++) at += sprintf(p + at, "%s\"%s\"", i ? "," : "", lines[i]);
    at += sprintf(p + at, "]}");
    if (!net_send(raw, (size_t)at, 'J')) net_close("send");
    free(raw);
}

static uint8_t ulaw(int16_t v) {
    int s = v, sign = 0;
    if (s < 0) { s = -s; sign = 0x80; }
    if (s > 32635) s = 32635;
    s += 132;
    int e = 7;
    for (int mask = 0x4000; e > 0 && !(s & mask); mask >>= 1) e--;
    return (uint8_t)~(sign | (e << 4) | ((s >> (e + 3)) & 0x0F));
}

static size_t mic_take(uint8_t *out, size_t want, bool *last) {
    ring_t *r = &s_mic.r;
    size_t n = 0;
    *last = false;
    taskENTER_CRITICAL(&s_mux);
    if (r->open) {
        size_t have = r->head - r->tail;
        if (have >= want || r->ending) {
            n = have < want ? have : want;
            for (size_t i = 0; i < n; i++) out[i] = *ring_at(r, r->tail + i);
            r->tail += n;
            *last = r->ending && r->head == r->tail;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

static void flush_mic(void) {
    uint8_t raw[HEAD + SPEECH + GCM_TAG];
    bool last = false;
    while (s_mic.r.open && !last) {
        if (link_kind() == LINK_NONE) { s_mic.on = false; ring_close(&s_mic.r); return; }
        bool usb = s_usb_ready, drop = s_mic.drop;
        size_t n = mic_take(raw + HEAD, usb ? SPEECH_USB : SPEECH, &last);
        if (!n && !last) return;
        if (n && !drop) {
            if (usb) {
                char b64[SPEECH_USB * 4 / 3 + 8];
                size_t len = 0;
                (void)mbedtls_base64_encode((unsigned char *)b64, sizeof(b64), &len, raw + HEAD, n);
                serial_proto_line("KBMIC ", b64, len);
            } else if (!net_send(raw, n, 'A')) {
                net_close("speech");
            }
        }
        if (last) {
            ring_close(&s_mic.r);
            (void)post("{\"t\":\"rec\",\"on\":false%s}", drop ? ",\"drop\":true" : "");
        }
    }
}

// ---------- Wi-Fi ----------

static void load_pairing(void) {
    char url[192];
    s_token_changed = false;
    store_bridge(url, sizeof(url), s_token, sizeof(s_token));
    s_host[0] = '\0';
    const char *h = strstr(url, "://");
    if (h) (void)sscanf(h + 3, "%39[0-9.]", s_host);
}

static bool find_hub(struct sockaddr_in *hub) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    int on = 1;
    struct timeval wait = { .tv_usec = 250000 };
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    uint8_t ask[14] = "KBHUB?", back[16];
    esp_fill_random(ask + 6, 8);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_BROADCAST) };
    (void)sendto(fd, ask, sizeof(ask), 0, (struct sockaddr *)&to, sizeof(to));
    if (s_host[0] && inet_aton(s_host, &to.sin_addr)) (void)sendto(fd, ask, sizeof(ask), 0, (struct sockaddr *)&to, sizeof(to));
    bool found = false;
    for (int i = 0; i < 4 && !found; i++) {
        socklen_t len = sizeof(*hub);
        int n = recvfrom(fd, back, sizeof(back), 0, (struct sockaddr *)hub, &len);
        found = n == 14 && memcmp(back, "KBHUB!", 6) == 0 && memcmp(back + 6, ask + 6, 8) == 0;
    }
    close(fd);
    hub->sin_port = htons(PORT);
    return found;
}

static bool recv_all(int fd, uint8_t *p, size_t n) {
    while (n) {
        int r = recv(fd, p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

static bool connect_within(int fd, const struct sockaddr_in *to, int wait_ms) {
    int flags = fcntl(fd, F_GETFL, 0), err = 0;
    socklen_t len = sizeof(err);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (const struct sockaddr *)to, sizeof(*to)) != 0) {
        if (errno != EINPROGRESS) return false;
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = { .tv_sec = wait_ms / 1000, .tv_usec = wait_ms % 1000 * 1000 };
        if (select(fd + 1, NULL, &w, NULL, &tv) <= 0) return false;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err) return false;
    }
    fcntl(fd, F_SETFL, flags);
    return true;
}

static void net_open(void) {
    struct sockaddr_in hub;
    if (!find_hub(&hub)) return;
    int fd = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    if (fd < 0) return;
    struct timeval wait = { .tv_sec = 3 };
    uint8_t hi[20], msg[11 + 32], key[32];
    memcpy(msg, "keybox-link", 11);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    if (!connect_within(fd, &hub, 3000) || !recv_all(fd, hi, sizeof(hi)) || memcmp(hi, "KBH1", 4) != 0) { close(fd); return; }
    memcpy(msg + 11, hi + 4, 16);
    memcpy(hi, "KBC1", 4);
    esp_fill_random(hi + 4, 16);
    memcpy(msg + 27, hi + 4, 16);
    uint8_t *in = malloc(FRAME_MAX);
    if (!in || send(fd, hi, sizeof(hi), 0) != sizeof(hi)) { free(in); close(fd); return; }
    kb_hmac_digest(1, (const uint8_t *)s_token, strlen(s_token), msg, sizeof(msg), key);
    mbedtls_gcm_init(&s_net.gcm);
    (void)mbedtls_gcm_setkey(&s_net.gcm, MBEDTLS_CIPHER_ID_AES, key, 256);
    memset(key, 0, sizeof(key));
    s_net.fd = fd;
    s_net.in = in;
    s_net.fill = 0;
    s_net.sent = s_net.received = 0;
    s_net.last_in = s_net.last_out = ms();
    char h[96];
    hello(h, sizeof(h));
    if (!net_json(h)) net_close("hello");
}

static bool take_frame(uint8_t *body, size_t n) {
    uint8_t iv[12];
    size_t plain = n - GCM_TAG;
    nonce(iv, 1, s_net.received++);
    if (mbedtls_gcm_auth_decrypt(&s_net.gcm, plain, iv, sizeof(iv), NULL, 0, body + plain, GCM_TAG, body, body) != 0) return false;
    if (body[0] == 'A') voice_put(body + 1, plain - 1);
    if (body[0] != 'J') return true;
    cJSON *m = cJSON_ParseWithLength((const char *)body + 1, plain - 1);
    if (!m) return true;
    take(m);
    if (strcmp(text(m, "t"), "hello") == 0) {
        if (!s_wifi_ready) ESP_LOGI(TAG, "linked over Wi-Fi, heap %u", (unsigned)esp_get_free_heap_size());
        s_wifi_ready = true;
    }
    cJSON_Delete(m);
    return true;
}

static void net_read(int wait_ms) {
    fd_set r;
    FD_ZERO(&r);
    FD_SET(s_net.fd, &r);
    struct timeval tv = { .tv_usec = wait_ms * 1000 };
    if (select(s_net.fd + 1, &r, NULL, NULL, &tv) > 0) {
        int n = recv(s_net.fd, s_net.in + s_net.fill, FRAME_MAX - s_net.fill, MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { net_close("the hub left"); return; }
        if (n > 0) {
            s_net.fill += (size_t)n;
            s_net.last_in = ms();
        }
        while (s_net.fill > 2) {
            size_t len = (size_t)s_net.in[0] << 8 | s_net.in[1];
            if (len <= GCM_TAG || len > FRAME_MAX - 2) { net_close("frame length"); return; }
            if (s_net.fill < 2 + len) break;
            if (!take_frame(s_net.in + 2, len)) { net_close("wrong key"); return; }
            s_net.fill -= 2 + len;
            memmove(s_net.in, s_net.in + 2 + len, s_net.fill);
        }
    }
    uint32_t now = ms();
    if (now - s_net.last_in > DEAD_MS) net_close("silence");
    else if (now - s_net.last_out > PING_MS && !net_json("{\"t\":\"ping\"}")) net_close("ping");
}

static void step_usb(void) {
    static uint32_t plugged_ms, greeted_ms;
    static bool greeted;
    uint32_t now = ms();
    if (usb_serial_jtag_is_connected()) plugged_ms = now;
    else if (now - plugged_ms > UNPLUGGED_MS) hid_engine_forget_usb_bridge();
    if (!hid_engine_usb_bridge_active()) {
        greeted = false;
        if (s_usb_ready) { s_usb_ready = false; forget_hub(); }
    } else if (!greeted || s_usb_greet || (!s_usb_ready && now - greeted_ms > GREET_MS)) {
        s_usb_greet = false;
        char h[96];
        hello(h, sizeof(h));
        serial_proto_line("KBHUB ", h, strlen(h));
        greeted = true;
        greeted_ms = now;
    }
}

// A radio that sleeps between the router's beacons saves battery, but hears everything 50 to 200 ms late.
static void step_radio(bool wifi) {
    static bool awake;
    bool want = wifi && (senses_watching() || (s_net.fd >= 0 && (s_mic.r.open || s_voice.r.open || ms() - s_used_ms < AWAKE_MS)));
    if (!wifi) awake = false;
    else if (want != awake && esp_wifi_set_ps(want ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM) == ESP_OK) awake = want;
}

static void link_task(void *arg) {
    (void)arg;
    uint32_t next_try = 0;
    int misses = 0;
    for (;;) {
        step_usb();
        if (s_token_changed) { net_close("new pairing"); load_pairing(); next_try = ms(); misses = 0; }
        bool wifi = radio_kind() == KB_RADIO_WIFI && radio_wifi_connected() && app_keybox_hotspot_state() == KB_HOTSPOT_OFF;
        if (!wifi) { net_close("Wi-Fi is off"); misses = 0; }
        else if (s_net.fd < 0 && !s_usb_ready && s_token[0] && (int32_t)(ms() - next_try) >= 0) {
            net_open();
            misses = s_net.fd < 0 ? misses + 1 : 0;
            next_try = ms() + (misses > 10 ? 12000u : 2500u);
        }
        msg_t *m;
        while (xQueueReceive(s_out, &m, 0) == pdTRUE) {
            send_msg(m);
            free(m);
            s_used_ms = ms();
        }
        step_radio(wifi);
        flush_hid();
        flush_mic();
        step_voice();
        if (s_net.fd >= 0) net_read(20);
        else vTaskDelay(pdMS_TO_TICKS(s_usb_ready ? 20 : 100));
    }
}

// ---------- for the rest of the badge ----------

void link_init(void) {
    s_lock = xSemaphoreCreateMutex();
    s_out = xQueueCreate(8, sizeof(msg_t *));
    if (xTaskCreate(link_task, "mac_link", 5120, NULL, 4, NULL) != pdPASS) ESP_LOGE(TAG, "no memory for the link task");
}

void link_note_usb(void) { hid_engine_note_usb_bridge(); }

void link_usb_message(const cJSON *msg) {
    if (!s_lock || !cJSON_IsObject(msg)) return;
    take(msg);
    if (strcmp(text(msg, "t"), "hello") == 0) s_usb_ready = s_usb_greet = true;    // it may have just been restarted
}

int link_kind(void) { return s_usb_ready ? LINK_USB : s_wifi_ready ? LINK_WIFI : LINK_NONE; }
bool link_can_type(void) { return s_hub.can_type; }
bool link_can_ask(void) { return s_hub.can_ask; }
bool link_can_act(void) { return s_hub.can_act; }
void link_forget_pairing_cache(void) { s_token_changed = true; }

bool link_paired(void) { return s_token[0] != '\0'; }

int link_agents(link_agent_t out[LINK_MAX_AGENTS], int count[AGENT_STATES]) {
    memset(count, 0, sizeof(int) * AGENT_STATES);
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_hub.agents;
    memcpy(out, s_hub.agent, sizeof(link_agent_t) * (size_t)n);
    for (int i = 0; i < n; i++) count[s_hub.agent[i].state]++;
    if (s_hub.working > count[AGENT_WORK]) count[AGENT_WORK] = s_hub.working;    // more than the list can hold
    xSemaphoreGive(s_lock);
    return n;
}

bool link_today(link_today_t *out) {
    if (!s_lock || link_kind() == LINK_NONE) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_hub.has_today;
    *out = s_hub.today;
    xSemaphoreGive(s_lock);
    return ok;
}

#define COPY_OUT(field, number) \
    if (!s_lock) return 0; \
    xSemaphoreTake(s_lock, portMAX_DELAY); \
    if (out) *out = field; \
    uint32_t n = number; \
    xSemaphoreGive(s_lock); \
    return n

uint32_t link_alert(link_alert_t *out)   { COPY_OUT(s_hub.alert, s_hub.alerts); }
uint32_t link_details(void)              { uint32_t *out = NULL; COPY_OUT(s_hub.details, s_hub.details); }
bool link_detail(const char *id, link_detail_t *out) {
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool same = strcmp(s_hub.detail.who.id, id) == 0;
    if (same) *out = s_hub.detail;
    xSemaphoreGive(s_lock);
    return same;
}
uint32_t link_said(link_said_t *out)     { COPY_OUT(s_hub.said, s_hub.saids); }
uint32_t link_order(link_order_t *out)   { COPY_OUT(s_hub.order, s_hub.orders); }
uint32_t link_did(bool *out)             { COPY_OUT(s_hub.did_ok, s_hub.dids); }
uint32_t link_replied(bool *out)         { COPY_OUT(s_hub.replied_ok, s_hub.replies); }
uint32_t link_speed(link_speed_t *out)   { COPY_OUT(s_hub.speed, s_hub.speeds); }
uint32_t link_clip(link_clip_t *out)     { COPY_OUT(s_hub.clip, s_hub.clips); }
uint32_t link_stats(link_stats_t *out)   { COPY_OUT(s_hub.stats, s_hub.stat_count); }

void link_market_close(void) {
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_hub.quote) memset(s_hub.quote, 0, MARKET_ROWS * sizeof(*s_hub.quote));      // what somebody owns does not stay behind
    if (s_hub.quote1) memset(s_hub.quote1, 0, sizeof(*s_hub.quote1));
    free(s_hub.quote);
    free(s_hub.quote1);
    s_hub.quote = NULL;
    s_hub.quote1 = NULL;
    memset(&s_hub.market, 0, sizeof(s_hub.market));
    xSemaphoreGive(s_lock);
}

void link_market_open(void) {
    if (!s_lock) return;
    link_market_close();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_hub.quote = calloc(MARKET_ROWS, sizeof(*s_hub.quote));
    s_hub.quote1 = calloc(1, sizeof(*s_hub.quote1));
    xSemaphoreGive(s_lock);
}

bool link_market_ask(int tab, uint32_t key) {
    return post("{\"t\":\"mkt\",\"tab\":%d,\"k\":%u,\"l\":\"%s\"}", tab, (unsigned)key, ui_lang() == UI_LANG_ZH ? "zh" : "en");
}

uint32_t link_market(link_market_t *out) { COPY_OUT(s_hub.market, s_hub.markets); }

bool link_quote(int row, link_quote_t *out) {
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_hub.quote && row >= 0 && row < s_hub.market.count;
    if (ok) *out = s_hub.quote[row];
    xSemaphoreGive(s_lock);
    return ok;
}

int link_quote_row(uint32_t key) {
    int at = -1;
    if (!s_lock) return at;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; s_hub.quote && at < 0 && i < s_hub.market.count; i++) if (s_hub.quote[i].key == key) at = i;
    xSemaphoreGive(s_lock);
    return at;
}

bool link_quote1(link_quote1_t *out) {
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_hub.quote1 && s_hub.quote1->key;
    if (ok) *out = *s_hub.quote1;
    xSemaphoreGive(s_lock);
    return ok;
}

uint32_t link_sign(link_sign_t *out)     { COPY_OUT(s_hub.sign, s_hub.signs); }
uint32_t link_eye(link_eye_t *out)       { COPY_OUT(s_hub.eye, s_hub.eyes); }

bool link_eye_row(int y, uint8_t row[15]) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t wide = (size_t)(s_hub.eye.w + 7) / 8;
    bool ok = y >= 0 && y < s_hub.eye.h;
    if (ok) memcpy(row, s_hub.eye_bits + wide * (size_t)y, wide);
    xSemaphoreGive(s_lock);
    return ok;
}

void link_eye_forget(void) {
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_hub.eye.w = s_hub.eye.h = 0;
    s_hub.eye.x = s_hub.eye.y = -1;
    xSemaphoreGive(s_lock);
}

void link_clip_forget(void) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_hub.clip, 0, sizeof(s_hub.clip));
    xSemaphoreGive(s_lock);
}

bool link_signed(int n, const uint8_t sig[64]) {
    char b64[92] = "";
    size_t len = 0;
    if (!sig) return post("{\"t\":\"sig\",\"n\":%d,\"err\":\"no\"}", n);
    (void)mbedtls_base64_encode((unsigned char *)b64, sizeof(b64), &len, sig, 64);
    return post("{\"t\":\"sig\",\"n\":%d,\"s\":\"%s\"}", n, b64);
}

bool link_tell_key(void) {
    if (link_kind() == LINK_NONE) return false;
    tell_key(0);
    return true;
}

bool link_tell_guard(const char *what) { return post("{\"t\":\"guard\",\"k\":\"%s\"}", what); }

bool link_tool(const char *tool) { return post("{\"t\":\"tool\",\"a\":\"%s\"}", tool); }

static bool is_id(const char *id) { return id[0] && strspn(id, "0123456789abcdefghijklmnopqrstuvwxyz") == strlen(id); }

bool link_ask_detail(const char *id, bool peek) { return is_id(id) && post("{\"t\":\"get\",\"id\":\"%s\"%s}", id, peek ? ",\"peek\":true" : ""); }
void link_detail_done(void) { if (s_hub.can_act) (void)post("{\"t\":\"get\",\"id\":\"\"}"); }

bool link_act(const char *id, int act) {
    static const char *const name[] = { "read", "show", "stop" };
    if (act == ACT_READ) link_voice_stop();
    if (!is_id(id) || !post("{\"t\":\"act\",\"id\":\"%s\",\"a\":\"%s\"}", id, name[act])) return false;
    if (act == ACT_READ) s_voice.wanted = true;
    return true;
}

bool link_mac_action(const char *action) { return post("{\"t\":\"do\",\"a\":\"%s\"}", action); }

bool link_may(int question, bool ok, bool shown) {
    return post("{\"t\":\"may\",\"n\":%d,\"ok\":%s,\"shown\":%s}", question, ok ? "true" : "false", shown ? "true" : "false");
}

bool link_reply(int question, int choice) { return post("{\"t\":\"reply\",\"n\":%d,\"i\":%d}", question, choice); }
bool link_reply_spoken(int question) { return post("{\"t\":\"reply\",\"n\":%d}", question); }
bool link_reply_words(int question, const char *words) { return post("{\"t\":\"reply\",\"n\":%d,\"s\":\"%s\"}", question, words); }

bool link_answer(int order, bool ok, const char *err, cJSON *names) {
    char *list = names ? cJSON_PrintUnformatted(names) : NULL;
    cJSON_Delete(names);
    bool sent = post("{\"t\":\"ans\",\"n\":%d,\"ok\":%s,\"err\":\"%s\",\"l\":%s}", order, ok ? "true" : "false", err, list ? list : "[]");
    cJSON_free(list);
    return sent;
}

bool link_talk_start(int purpose, int question, bool say) {
    link_voice_stop();
    if (link_kind() == LINK_NONE || s_mic.r.open) return false;
    static const char *const to[] = { "type", "note", "ask", "reply" };
    uint8_t *piece[PIECES];
    if (!ring_pieces(piece)) return false;
    if (!post("{\"t\":\"rec\",\"on\":true,\"to\":\"%s\",\"n\":%d,\"part\":true%s}", to[purpose], question, say ? ",\"say\":true" : "")) {
        for (int i = 0; i < PIECES; i++) free(piece[i]);
        return false;
    }
    taskENTER_CRITICAL(&s_mux);
    memset(&s_mic, 0, sizeof(s_mic));
    memcpy(s_mic.r.piece, piece, sizeof(piece));
    s_mic.r.open = s_mic.on = true;
    s_voice.wanted = say;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

void link_talk_audio(const int16_t *pcm, int samples) {
    if (!s_mic.on) return;
    uint8_t u[160];
    if (samples > (int)sizeof(u)) samples = sizeof(u);
    for (int i = 0; i < samples; i++) u[i] = ulaw(pcm[i]);
    ring_put(&s_mic.r, u, (size_t)samples);
}

bool link_talk_stop(bool drop) {
    taskENTER_CRITICAL(&s_mux);
    bool was = s_mic.on;
    s_mic.on = false;
    if (was) { s_mic.r.ending = true; s_mic.drop = drop; }
    if (drop) s_voice.wanted = false;
    taskEXIT_CRITICAL(&s_mux);
    if (!was && drop) (void)post("{\"t\":\"rec\",\"on\":false,\"drop\":true}");
    return was && link_kind() != LINK_NONE;
}

void link_voice_stop(void) {
    bool waits = s_voice.wanted || audio_kit_saying();
    s_voice.wanted = false;
    if (!waits) return;
    audio_kit_say_stop();
    ring_close(&s_voice.r);                 // now: what is said next needs the memory
    (void)post("{\"t\":\"hush\"}");
}

int link_send_hid(const char *line) {
    if (!s_wifi_ready || strlen(line) >= HID_LINE) return -2;
    int rc = -7;
    taskENTER_CRITICAL(&s_mux);
    if (s_hid.n < HID_LINES) { strcpy(s_hid.line[s_hid.n++], line); rc = 0; }
    taskEXIT_CRITICAL(&s_mux);
    return rc;
}
