#include "net_tools.h"
#include "mac_link.h"
#include "ui_core.h"
#include "store.h"
#include "radio_mgr.h"
#include "hid_engine.h"
#include "app_kb.h"
#include "rec_fmt.h"
#include "hid_defs.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define TAG_NET "NetTools"

enum {
    NET_JOB_SKEY    = NET_RESULT_HTTP,
    NET_JOB_WOL     = NET_RESULT_WOL,
    NET_JOB_NTP     = NET_RESULT_CLOCK,
};

typedef struct {
    int  kind;
    int  index;
    char action[56];
} net_job_t;

#define KB_NET_QUEUE_LEN   4
#define KB_NET_STACK_BYTES 12288

static StaticSemaphore_t  s_mutex_buf;
static SemaphoreHandle_t  s_mutex;
static StaticQueue_t      s_q_buf;
static uint8_t            s_q_storage[KB_NET_QUEUE_LEN * sizeof(net_job_t)];
static QueueHandle_t      s_q;
static portMUX_TYPE       s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int       s_task_alive;
static volatile int       s_job_running;

static int  s_job_ok     = 1;
static int  s_job_http   = 0;
static char s_job_msg[128] = "Idle";
static int  s_ntp_pending = 0;
static net_result_t s_result;
static uint32_t s_result_seq, s_clock_syncs;

/* ---------------- Small utility helpers ---------------- */

static SemaphoreHandle_t get_mutex(void) {
    taskENTER_CRITICAL(&s_init_mux);
    if (!s_mutex) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
    SemaphoreHandle_t m = s_mutex;
    taskEXIT_CRITICAL(&s_init_mux);
    return m;
}

static bool mtx_take(void) {
    SemaphoreHandle_t m = get_mutex();
    if (!m || xSemaphoreTake(m, pdMS_TO_TICKS(500)) != pdTRUE) return false;
    return true;
}

static void mtx_give(void) {
    if (s_mutex) xSemaphoreGive(s_mutex);
}

static void capsule_copy(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n > sz - 1) {
        n = sz - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--;
    }
    if (n > 0) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

// Collapses runs of control characters into one space and trims.
// Write cursor never advances past read cursor, so result length <= original strlen(s) for any buffer size.
static void clean_text(char *s) {
    if (!s) return;
    size_t j = 0;
    bool pending_space = false;
    for (size_t i = 0; s[i] != '\0'; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != 0x7F) {
            if (pending_space && j > 0) { s[j++] = ' '; }
            pending_space = false;
            s[j++] = (char)c;
        } else {
            pending_space = true;
        }
    }
    s[j] = '\0';
}

static void status_set(int ok, int http_status, const char *fmt, ...) {
    char tmp[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    clean_text(tmp);
    if (mtx_take()) {
        s_job_ok = ok ? 1 : 0;
        s_job_http = http_status;
        capsule_copy(s_job_msg, sizeof(s_job_msg), tmp);
        mtx_give();
    }
}

static void status_hint(const char *fmt, ...) {
    char tmp[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    clean_text(tmp);
    if (mtx_take()) {
        capsule_copy(s_job_msg, sizeof(s_job_msg), tmp);
        mtx_give();
    }
}

static void set_running(int running) {
    if (mtx_take()) {
        s_job_running = running ? 1 : 0;
        mtx_give();
    }
}

static void clear_ntp_pending(void) {
    if (mtx_take()) {
        s_ntp_pending = 0;
        mtx_give();
    }
}

/* ---------------- Synchronous HTTP client Executor ---------------- */

typedef struct {
    char *out;
    size_t cap;
    size_t len;
} http_cap_t;

static esp_err_t http_evt_cb(esp_http_client_event_t *evt) {
    if (!evt || evt->event_id != HTTP_EVENT_ON_DATA || !evt->data || evt->data_len <= 0) return ESP_OK;
    http_cap_t *cap = (http_cap_t *)evt->user_data;
    if (!cap || !cap->out || cap->cap == 0 || cap->len >= cap->cap - 1) return ESP_OK;
    size_t room = (cap->cap - 1) - cap->len;
    size_t n = ((size_t)evt->data_len < room) ? (size_t)evt->data_len : room;
    memcpy(cap->out + cap->len, evt->data, n);
    cap->len += n;
    cap->out[cap->len] = '\0';
    return ESP_OK;
}

static void apply_headers_nl(esp_http_client_handle_t client, const char *headers_nl) {
    if (!client || !headers_nl) return;
    const char *p = headers_nl;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len > 0 && (p[0] == ' ' || p[0] == '\t' || p[0] == '\r')) { p++; len--; }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' || p[len - 1] == '\r')) len--;
        if (len > 3) {
            const char *colon = memchr(p, ':', len);
            if (colon && colon > p) {
                size_t klen = (size_t)(colon - p);
                const char *v = colon + 1;
                size_t rem = len - klen - 1;
                while (rem > 0 && (*v == ' ' || *v == '\t')) { v++; rem--; }
                while (rem > 0 && (v[rem - 1] == ' ' || v[rem - 1] == '\t')) rem--;
                while (klen > 0 && (p[klen - 1] == ' ' || p[klen - 1] == '\t')) klen--;
                char key[64], val[256];
                if (klen > 0 && klen < sizeof(key) && rem < sizeof(val)) {
                    bool key_ok = true;
                    for (size_t i = 0; i < klen; i++) {
                        unsigned char c = (unsigned char)p[i];
                        if (c <= 0x20 || c >= 0x7F || c == ':') { key_ok = false; break; }
                    }
                    bool val_ok = true;
                    for (size_t i = 0; i < rem; i++) {
                        unsigned char c = (unsigned char)v[i];
                        if (c < 0x20 || c >= 0x7F) { val_ok = false; break; }
                    }
                    if (key_ok && val_ok) {
                        memcpy(key, p, klen); key[klen] = '\0';
                        if (rem > 0) memcpy(val, v, rem);
                        val[rem] = '\0';
                        esp_http_client_set_header(client, key, val);
                    }
                }
            }
        }
        if (!e) break;
        p = e + 1;
    }
}

int net_tools_http_sync(const char *method_str, const char *url, const char *headers_nl,
                        const char *body, int timeout_ms, char *response_out, size_t response_cap) {
    if (response_out && response_cap > 0) response_out[0] = '\0';
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) return -2;
    esp_http_client_method_t method = eq_ci(method_str, "POST") ? HTTP_METHOD_POST : HTTP_METHOD_GET;
    if (timeout_ms < 1000) timeout_ms = 1000;
    if (timeout_ms > 45000) timeout_ms = 45000;

    http_cap_t cap = { .out = response_out, .cap = response_out ? response_cap : 0, .len = 0 };
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = timeout_ms,
        .disable_auto_redirect = false,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = http_evt_cb,
        .user_data = &cap,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return -1;

    if (headers_nl && headers_nl[0]) apply_headers_nl(client, headers_nl);
    if (method == HTTP_METHOD_POST) {
        const char *b = body ? body : "";
        esp_http_client_set_post_field(client, b, (int)strlen(b));
    }
    esp_err_t err = esp_http_client_perform(client);
    int st = esp_http_client_get_status_code(client);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (response_out && response_cap > 0) {
        response_out[response_cap - 1] = '\0';
        clean_text(response_out);
    }
    if (st >= 100) return st;
    int ec = (int)err;
    if (ec == 0) ec = 1;
    return ec > 0 ? -ec : ec;
}

/* ---------------- Wake-on-LAN UDP broadcast ---------------- */

int net_kit_wol_send_mac(const uint8_t mac[6]) {
    if (!mac) return 0;
    uint8_t pkt[102];
    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++) memcpy(pkt + 6 + i * 6, mac, 6);

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return 0;
    int one = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) != 0) {
        close(fd);
        return 0;
    }
    struct timeval rcv_tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof(rcv_tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    // Wi-Fi never repeats a lost broadcast and packets sent together get lost together: spread them out.
    bool ok = false;
    for (int i = 0; i < 8; i++) {
        if (i && i % 2 == 0) vTaskDelay(pdMS_TO_TICKS(300));
        sa.sin_port = htons(i % 2 ? 7 : 9);
        if (sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sa, sizeof(sa)) == (ssize_t)sizeof(pkt)) ok = true;
    }
    close(fd);
    return ok ? 1 : 0;
}

/* ---------------- NTP UDP client ---------------- */

// Returns 0 and Unix UTC seconds in *epoch_out on success, else negative.
static int ntp_query_server(const char *host, uint64_t *epoch_out) {
    if (!host || !epoch_out) return -1;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, "123", &hints, &res) != 0 || !res) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    size_t alen = (size_t)res->ai_addrlen < sizeof(sa) ? (size_t)res->ai_addrlen : sizeof(sa);
    memcpy(&sa, res->ai_addr, alen);
    freeaddrinfo(res);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(123);

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -2;
    struct timeval rcv = { .tv_sec = 3, .tv_usec = 500000 };  // 3500 ms recv timeout
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv, sizeof(rcv));

    uint8_t buf[48];
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x1B;  // LI=0, VN=3, Mode=3 (client)

    ssize_t snt = sendto(fd, buf, sizeof(buf), 0, (struct sockaddr *)&sa, sizeof(sa));
    ssize_t got = (snt == (ssize_t)sizeof(buf)) ? recvfrom(fd, buf, sizeof(buf), 0, NULL, NULL) : -1;
    close(fd);
    if (got < 48) return -3;

    uint32_t s = ((uint32_t)buf[40] << 24) | ((uint32_t)buf[41] << 16) |
                 ((uint32_t)buf[42] << 8) | (uint32_t)buf[43];
    uint64_t epoch = (uint64_t)s - 2208988800ULL;
    if (epoch <= 1700000000ULL || epoch >= 2100000000ULL) return -4;  // sanity: 2023..2034 window
    *epoch_out = epoch;
    return 0;
}

/* ---------------- Remote Bridge action helpers ---------------- */

// Strict action id whitelist: [a-zA-Z0-9_-]{1,48}. Never inject raw JSON or path strings.
static bool action_id_valid(const char *s) {
    if (!s) return false;
    size_t n = strlen(s);
    if (n < 1 || n > 48) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static const struct { const char *from; const char *to; } KB_ACTION_MAP[] = {
    { "vol_up", "vol_up" }, { "volume_up", "vol_up" },
    { "vol_down", "vol_down" }, { "volume_down", "vol_down" },
    { "mute", "mute" }, { "play_pause", "play_pause" },
    { "play", "play_pause" }, { "pause", "play_pause" },
    { "next", "next" }, { "prev", "prev" }, { "previous", "prev" },
    { "lock", "lock" }, { "lock_screen", "lock" },
    { "mission", "mission" }, { "mission_control", "mission" },
    // Friendly media-* preset labels map to bridge's live consumer-key actions for out-of-box compatibility.
    { "media-play", "play_pause" }, { "media-pause", "play_pause" },
    { "media-next", "next" }, { "media-prev", "prev" }, { "media-previous", "prev" },
};

static bool map_action_id(const char *in, char *out, size_t cap) {
    if (!in || !out || cap == 0 || !action_id_valid(in)) return false;
    for (size_t i = 0; i < sizeof(KB_ACTION_MAP) / sizeof(KB_ACTION_MAP[0]); i++) {
        if (eq_ci(in, KB_ACTION_MAP[i].from)) {
            capsule_copy(out, cap, KB_ACTION_MAP[i].to);
            return true;
        }
    }
    // Direct validated passthrough covers preset IDs like media-play, media-next, custom action_1.
    capsule_copy(out, cap, in);
    return true;
}

/* ---------------- Worker job bodies ---------------- */

static void run_job_skey(int index) {
    if (index < 0 || index >= KB_MAX_SKEY) { status_set(0, 0, "Bad SKey slot"); return; }
    kb_skey_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (store_skey_read(index, &rec) != 1) {
        status_set(0, 0, "SKey %d empty", index + 1);
        return;
    }
    if (radio_kind() != KB_RADIO_WIFI || !radio_wifi_connected()) {
        status_set(0, 0, "No Wi-Fi (SKey %d)", index + 1);
        memset(&rec, 0, sizeof(rec));
        return;
    }
    const char *m = rec.method ? "POST" : "GET";
    const char *body = rec.method ? rec.body : NULL;
    char resp[160];
    memset(resp, 0, sizeof(resp));
    status_hint("SKey %d firing...", index + 1);
    int st = net_tools_http_sync(m, rec.url, rec.header, body, 12000, resp, sizeof(resp));
    memset(&rec, 0, sizeof(rec));  // wipe header/url data (may contain tokens) promptly
    if (st >= 200 && st < 300) {
        if (resp[0]) status_set(1, st, "HTTP %d ok: %.68s", st, resp);
        else         status_set(1, st, "HTTP %d ok", st);
    } else if (st >= 100) {
        status_set(0, st, "HTTP %d rejected", st);
    } else {
        status_set(0, 0, "HTTP error %d", st);
    }
}

static void run_job_wol(int index) {
    if (index < 0 || index >= KB_MAX_WOL) { status_set(0, 0, "Bad WoL slot"); return; }
    char label[40];
    uint8_t mac[6];
    memset(label, 0, sizeof(label));
    memset(mac, 0, sizeof(mac));
    if (store_wol_read(index, label, sizeof(label), mac) != 1) {
        status_set(0, 0, "WoL %d empty", index + 1);
        return;
    }
    if (radio_kind() != KB_RADIO_WIFI) {
        status_set(0, 0, "Wi-Fi off (WoL)");
        return;
    }
    status_hint("WoL %s...", label);
    int ok = net_kit_wol_send_mac(mac);
    memset(mac, 0, sizeof(mac));
    if (ok) status_set(1, 0, "WoL sent: %.24s", label);
    else    status_set(0, 0, "WoL send failed (no netif?)");
}

static void run_job_ntp(void) {
    if (radio_kind() != KB_RADIO_WIFI || !radio_wifi_connected()) {
        status_set(0, 0, "NTP failed: Wi-Fi not connected");
        return;
    }
    status_hint("Syncing clock...");
    uint64_t epoch = 0;
    int r = ntp_query_server("pool.ntp.org", &epoch);
    if (r != 0) r = ntp_query_server("time.google.com", &epoch);
    if (r != 0) { status_set(0, 0, "NTP unreachable"); return; }

    struct timeval tv;
    memset(&tv, 0, sizeof(tv));
    tv.tv_sec = (time_t)epoch;
    tv.tv_usec = 0;
    if (settimeofday(&tv, NULL) != 0) { status_set(0, 0, "settimeofday failed"); return; }
    status_set(1, 0, "Clock synced");
}

/* ---------------- Worker task & public job enqueue API ---------------- */

static void net_worker_main(void *arg) {
    (void)arg;
    for (;;) {
        net_job_t job;
        memset(&job, 0, sizeof(job));
        if (xQueueReceive(s_q, &job, pdMS_TO_TICKS(10000)) != pdTRUE) {
            // Its large stack is given back with Bluetooth on. On Wi-Fi there may be no room to start it again.
            if (radio_kind() == KB_RADIO_WIFI || !mtx_take()) continue;
            bool idle = uxQueueMessagesWaiting(s_q) == 0;
            if (idle) s_task_alive = 0;
            mtx_give();
            if (idle) vTaskDelete(NULL);
            continue;
        }
        set_running(1);
        switch (job.kind) {
        case NET_JOB_SKEY:   run_job_skey(job.index); break;
        case NET_JOB_WOL:    run_job_wol(job.index); break;
        case NET_JOB_NTP:    run_job_ntp(); clear_ntp_pending(); s_clock_syncs += s_job_ok != 0; break;
        default:             status_set(0, 0, "Unknown job"); break;
        }
        set_running(0);
        if (!(job.kind == NET_JOB_NTP && job.index) && mtx_take()) {
            s_result = (net_result_t){ job.kind, s_job_ok != 0, s_job_http };   // job kinds match NET_RESULT_*
            s_result_seq++;
            mtx_give();
        }
        vTaskDelay(pdMS_TO_TICKS(20));  // small breather between back-to-back jobs / TLS heap settle
    }
}

static bool ensure_worker(void) {
    if (s_q && s_task_alive) return true;
    SemaphoreHandle_t m = get_mutex();
    if (!m || xSemaphoreTake(m, pdMS_TO_TICKS(1000)) != pdTRUE) return false;
    if (!s_q) s_q = xQueueCreateStatic(KB_NET_QUEUE_LEN, sizeof(net_job_t), s_q_storage, &s_q_buf);
    if (s_q && !s_task_alive) {
        s_task_alive = 1;
        TaskHandle_t th = NULL;
        BaseType_t r = xTaskCreate(net_worker_main, "kb_net", KB_NET_STACK_BYTES, NULL, 5, &th);
        if (r != pdPASS) s_task_alive = 0;
    }
    xSemaphoreGive(m);
    return s_q != NULL && s_task_alive != 0;
}

static int enqueue_job(const net_job_t *job) {
    if (!job || !ensure_worker()) return 0;
    if (xQueueSend(s_q, job, 0) != pdTRUE) return 0;
    return ensure_worker();                          // again: the task may have just gone to rest
}

void net_tools_status(int *out_busy, int *out_ok, int *out_http_status, char *out_msg, size_t msg_cap) {
    if (out_busy) *out_busy = 0;
    if (out_ok) *out_ok = 0;
    if (out_http_status) *out_http_status = 0;
    if (out_msg && msg_cap > 0) out_msg[0] = '\0';

    int qcnt = (s_q != NULL) ? (int)uxQueueMessagesWaiting(s_q) : 0;
    int busy = s_job_running ? 1 : (qcnt > 0 ? 1 : 0);
    int ok = 0, st = 0;
    char msg[128];
    msg[0] = '\0';
    if (mtx_take()) {
        ok = s_job_ok;
        st = s_job_http;
        capsule_copy(msg, sizeof(msg), s_job_msg);
        mtx_give();
    } else {
        capsule_copy(msg, sizeof(msg), s_job_msg);
    }
    if (out_busy) *out_busy = busy;
    if (out_ok) *out_ok = ok;
    if (out_http_status) *out_http_status = st;
    if (out_msg && msg_cap > 0) capsule_copy(out_msg, msg_cap, msg);
}

uint32_t net_tools_clock_syncs(void) { return s_clock_syncs; }

uint32_t net_tools_result(net_result_t *out) {
    static uint32_t last;
    if (!mtx_take()) return last;
    *out = s_result;
    last = s_result_seq;
    mtx_give();
    return last;
}

int net_tools_fire_skey(int index) {
    if (index < 0 || index >= KB_MAX_SKEY) return 0;
    net_job_t job;
    memset(&job, 0, sizeof(job));
    job.kind = NET_JOB_SKEY;
    job.index = index;
    return enqueue_job(&job);
}

int net_tools_fire_wol(int index) {
    if (index < 0 || index >= KB_MAX_WOL) return 0;
    net_job_t job;
    memset(&job, 0, sizeof(job));
    job.kind = NET_JOB_WOL;
    job.index = index;
    return enqueue_job(&job);
}

int net_tools_sync_now(bool quiet) {
    if (!ensure_worker()) return 0;
    if (mtx_take()) {
        if (s_ntp_pending) { mtx_give(); return 0; }
        s_ntp_pending = 1;
        mtx_give();
    } else {
        return 0;
    }
    net_job_t job;
    memset(&job, 0, sizeof(job));
    job.kind = NET_JOB_NTP;
    job.index = quiet;
    int ok = enqueue_job(&job);
    if (!ok) clear_ntp_pending();
    return ok;
}

static httpd_handle_t s_httpd;
static uint32_t s_pin_code;

bool net_web_running(void) {
    return s_httpd != NULL;
}

void net_web_stop(void) {
    httpd_handle_t h = s_httpd;
    s_httpd = NULL;
    if (h) httpd_stop(h);
    s_pin_code = 0;
}

/* ---------------- Embedded Web Remote UI (dark, mobile-first, offline) ---------------- */

extern const char INDEX_HTML[] asm("_binary_index_html_start");

/* ---------------- HTTP Server Helpers ---------------- */

static esp_err_t send_fixed_json(httpd_req_t *req, const char *status_line, const char *lit) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (status_line) httpd_resp_set_status(req, status_line);
    return httpd_resp_sendstr(req, lit);
}

// Sends json_obj as JSON (NULL-terminates lifetime during content generation), then releases obj + req_root.
static esp_err_t send_json_take(httpd_req_t *req, const char *status_line, cJSON *obj, cJSON *req_root) {
    char *out = obj ? cJSON_PrintUnformatted(obj) : NULL;
    if (obj) cJSON_Delete(obj);
    if (req_root) cJSON_Delete(req_root);
    esp_err_t rc;
    if (!out) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        rc = send_fixed_json(req, "500 Internal Server Error", "{\"ok\":false,\"err\":\"out of memory\"}");
        return rc;
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (status_line) httpd_resp_set_status(req, status_line);
    rc = httpd_resp_sendstr(req, out);
    free(out);
    return rc;
}

static cJSON *parse_req_body(httpd_req_t *req) {
    size_t len = req->content_len;
    if (len == 0) return cJSON_CreateObject();
    if (len > 2048 || len < 2) return NULL;
    char *buf = (char *)malloc(len + 1);
    if (!buf) return NULL;
    size_t off = 0;
    while (off < len) {
        int r = httpd_req_recv(req, buf + off, len - off);
        if (r <= 0) { free(buf); return NULL; }
        off += (size_t)r;
    }
    buf[off] = '\0';
    cJSON *root = cJSON_ParseWithLength(buf, off);
    memset(buf, 0, off);
    free(buf);
    return root;
}

static bool parse_pin_value(const cJSON *item, uint32_t *out) {
    if (!item || !out) return false;
    if (cJSON_IsNumber(item)) {
        double d = cJSON_GetNumberValue(item);
        if (d >= 0.0 && d <= 4294967295.0) { *out = (uint32_t)d; return true; }
        return false;
    }
    if (cJSON_IsString(item)) {
        char *sp = cJSON_GetStringValue(item);
        if (!sp || !sp[0]) return false;
        for (const char *p = sp; *p; p++) {
            if (*p < '0' || *p > '9') return false;
        }
        unsigned long v = strtoul(sp, NULL, 10);
        *out = (uint32_t)v;
        return true;
    }
    return false;
}

static bool pin_authorized(httpd_req_t *req, const cJSON *root) {
    if (s_pin_code == 0) return true;
    uint32_t got = 0;
    bool ok = false;
    if (root) ok = parse_pin_value(cJSON_GetObjectItem(root, "pin"), &got);
    if (!ok) {
        char hval[24];
        memset(hval, 0, sizeof(hval));
        if (httpd_req_get_hdr_value_str(req, "X-KeyBox-PIN", hval, sizeof(hval)) == ESP_OK) {
            bool digits = hval[0] != '\0';
            for (const char *p = hval; *p; p++) if (*p < '0' || *p > '9') digits = false;
            if (digits) { got = (uint32_t)strtoul(hval, NULL, 10); ok = true; }
        }
        memset(hval, 0, sizeof(hval));
    }
    if (ok && got == s_pin_code) return true;
    vTaskDelay(pdMS_TO_TICKS(100));
    send_fixed_json(req, "403 Forbidden", "{\"ok\":false,\"code\":\"badpin\",\"err\":\"bad pin\"}");
    return false;
}

static const char *json_str(const cJSON *root, const char *key, const char *def) {
    if (!root || !key) return def ? def : "";
    const cJSON *it = cJSON_GetObjectItem(root, key);
    if (!cJSON_IsString(it)) return def ? def : "";
    const char *s = cJSON_GetStringValue(it);
    return s ? s : (def ? def : "");
}

static int json_int(const cJSON *root, const char *key, int def) {
    if (!root || !key) return def;
    const cJSON *it = cJSON_GetObjectItem(root, key);
    if (cJSON_IsNumber(it)) return (int)cJSON_GetNumberValue(it);
    if (cJSON_IsTrue(it)) return 1;
    if (cJSON_IsString(it)) {
        char *end = NULL;
        const char *s = cJSON_GetStringValue(it);
        if (!s || !s[0]) return def;
        long v = strtol(s, &end, 10);
        if (end && *end == '\0') {
            if (v > 2147483647L) v = 2147483647L;
            if (v < -2147483647L) v = -2147483647L;
            return (int)v;
        }
    }
    return def;
}

static bool json_bool_def(const cJSON *root, const char *key, bool def) {
    if (!root || !key) return def;
    const cJSON *it = cJSON_GetObjectItem(root, key);
    if (cJSON_IsTrue(it)) return true;
    if (it && (it->type & cJSON_False) != 0) return false;
    if (cJSON_IsNumber(it)) return cJSON_GetNumberValue(it) != 0.0;
    return def;
}

// Validates PIN & JSON body for POST handlers. On failure sends error response, returns false.
// Returns owned cJSON root in *out_root on true; caller must delete *out_root.
static bool prep_post(httpd_req_t *req, cJSON **out_root) {
    if (!out_root) {
        // Caller supplied no slot for root: still consume & answer request safely.
        send_fixed_json(req, "500 Internal Server Error", "{\"ok\":false,\"err\":\"internal\"}");
        return false;
    }
    *out_root = NULL;
    cJSON *root = parse_req_body(req);
    if (!pin_authorized(req, root)) {
        if (root) cJSON_Delete(root);
        return false;
    }
    if (!root) {
        send_fixed_json(req, "400 Bad Request", "{\"ok\":false,\"err\":\"bad json\"}");
        return false;
    }
    *out_root = root;
    return true;
}

// Build a standard result JSON object (caller passes to send_json_take). When slot >= 0 both index & slot carry it.
static cJSON *make_result_obj(bool ok, int slot, const char *stop_str, const char *msg_str);

static cJSON *make_error_obj(const char *code, const char *text) {
    cJSON *o = make_result_obj(false, -1, text, NULL);
    cJSON_AddStringToObject(o, "code", code);
    return o;
}

static cJSON *make_result_obj(bool ok, int slot, const char *stop_str, const char *msg_str) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", ok);
    if (slot >= 0) {
        cJSON_AddNumberToObject(o, "index", slot);
        cJSON_AddNumberToObject(o, "slot", slot);
    } else {
        cJSON_AddNumberToObject(o, "index", slot);
    }
    if (ok) {
        cJSON_AddStringToObject(o, "msg", (msg_str && msg_str[0]) ? msg_str : "ok");
    } else {
        const char *e = (stop_str && stop_str[0]) ? stop_str : (msg_str && msg_str[0] ? msg_str : "failed");
        cJSON_AddStringToObject(o, "err", e);
    }
    return o;
}

static esp_err_t h_root(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static void radio_mode_string(char *out, size_t cap) {
    kb_radio_kind_t k = radio_kind();
    const char *m = "none";
    if (k == KB_RADIO_WIFI) m = "wifi";
    else if (k == KB_RADIO_BT) m = "bt";
    capsule_copy(out, cap, m);
}

static esp_err_t h_status(httpd_req_t *req) {
    char ip[24] = {0};
    char msg[128] = {0};
    char rmode[12] = {0};
    radio_wifi_ip(ip, sizeof(ip));
    int busy = 0, ok = 0, st = 0;
    net_tools_status(&busy, &ok, &st, msg, sizeof(msg));
    radio_mode_string(rmode, sizeof(rmode));
    const char *aps = radio_ap_ssid();

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddStringToObject(o, "fw", KB_FW_VERSION);
    cJSON_AddStringToObject(o, "ip", ip);
    cJSON_AddStringToObject(o, "lang", store_lang() ? "zh" : "en");
    cJSON_AddBoolToObject(o, "hotspot", app_keybox_hotspot_state() == KB_HOTSPOT_ON);
    cJSON_AddBoolToObject(o, "pin_active", true);
    cJSON_AddStringToObject(o, "ap_ssid", (aps && aps[0]) ? aps : "KeyBox-Setup");
    cJSON_AddStringToObject(o, "radio_mode", rmode);
    cJSON_AddNumberToObject(o, "bt_link", hid_engine_link_state());
    cJSON_AddNumberToObject(o, "job_busy", busy);
    cJSON_AddNumberToObject(o, "job_ok", ok);
    cJSON_AddNumberToObject(o, "job_status", st);
    cJSON_AddStringToObject(o, "job_msg", msg);
    return send_json_take(req, NULL, o, NULL);
}

static esp_err_t h_list(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddBoolToObject(o, "mac", link_kind() != LINK_NONE);
    char name[44], line[64], link[204];
    store_pass(name, sizeof(name), line, sizeof(line), link, sizeof(link));
    cJSON *pass = cJSON_AddObjectToObject(o, "pass");
    cJSON_AddStringToObject(pass, "name", name);
    cJSON_AddStringToObject(pass, "line", line);
    cJSON_AddStringToObject(pass, "link", link);
    cJSON *keys = cJSON_AddArrayToObject(o, "keys");
    kb_skey_rec_t *k = malloc(sizeof(*k));
    for (int i = 0; k && i < KB_MAX_SKEY; i++) {
        if (store_skey_read(i, k) != 1) continue;
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "i", i);
        cJSON_AddStringToObject(it, "label", k->label);
        cJSON_AddItemToArray(keys, it);
    }
    if (k) memset(k, 0, sizeof(*k));
    free(k);
    cJSON *wol = cJSON_AddArrayToObject(o, "wol");
    for (int i = 0; i < KB_MAX_WOL; i++) {
        char lb[40];
        uint8_t m[6];
        if (store_wol_read(i, lb, sizeof(lb), m) != 1) continue;
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "i", i);
        cJSON_AddStringToObject(it, "label", lb);
        cJSON_AddItemToArray(wol, it);
    }
    return send_json_take(req, NULL, o, r);
}

static esp_err_t reply_queued(httpd_req_t *req, cJSON *r, int q, const char *act) {
    int busy = 0, ok = 0, st = 0;
    char snap[128] = {0};
    net_tools_status(&busy, &ok, &st, snap, sizeof(snap));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", q != 0);
    cJSON_AddNumberToObject(o, "queued", q);
    if (act) cJSON_AddStringToObject(o, "action", act);
    else if (r) {
        int si = json_int(r, "i", json_int(r, "index", -1));
        if (si >= 0) cJSON_AddNumberToObject(o, "i", si);
    }
    cJSON_AddNumberToObject(o, "busy", busy);
    cJSON_AddNumberToObject(o, "job_ok", ok);
    cJSON_AddNumberToObject(o, "status", st);
    char ready_msg[128];
    if (q) capsule_copy(ready_msg, sizeof(ready_msg), "Queued");
    else capsule_copy(ready_msg, sizeof(ready_msg), snap[0] ? snap : "Busy - not queued");
    cJSON_AddStringToObject(o, "msg", ready_msg);
    return send_json_take(req, NULL, o, r);
}

static esp_err_t h_key(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    int i = json_int(r, "i", json_int(r, "index", -1));
    if (i < 0 || i >= KB_MAX_SKEY) {
        return send_json_take(req, "400 Bad Request", make_result_obj(false, i, "bad slot (0..7)", NULL), r);
    }
    int q = net_tools_fire_skey(i);
    return reply_queued(req, r, q, NULL);
}

static esp_err_t h_wol(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    int i = json_int(r, "i", json_int(r, "index", -1));
    if (i < 0 || i >= KB_MAX_WOL) {
        return send_json_take(req, "400 Bad Request", make_result_obj(false, i, "bad slot (0..3)", NULL), r);
    }
    int q = net_tools_fire_wol(i);
    return reply_queued(req, r, q, NULL);
}

static esp_err_t h_remote_action(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;

    const char *raw = json_str(r, "preset", "");
    if (!raw[0]) raw = json_str(r, "act", "");
    if (!raw[0]) raw = json_str(r, "action", "");
    if (!raw[0]) {
        int idx = json_int(r, "i", -1);
        if (idx >= 0 && idx < KB_MAX_SKEY) {
            int q = net_tools_fire_skey(idx);
            return reply_queued(req, r, q, NULL);
        }
        return send_json_take(req, "400 Bad Request", make_result_obj(false, -1, "missing action/act/preset", NULL), r);
    }
    char act[56];
    if (!map_action_id(raw, act, sizeof(act))) {
        return send_json_take(req, "400 Bad Request", make_result_obj(false, -1, "bad action (use [a-zA-Z0-9_-] (1..48))", NULL), r);
    }
    int q = link_mac_action(act);
    return reply_queued(req, r, q, act);
}

static esp_err_t h_wifi(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *ssid = json_str(r, "ssid", "");
    const char *pass = json_str(r, "pass", "");
    size_t pl = strlen(pass);
    if (!ssid[0] || strlen(ssid) > 32 || pl > 63 || (pl > 0 && pl < 8)) {
        return send_json_take(req, "400 Bad Request", make_error_obj("badwifi", "invalid ssid (1..32) or pass (0 or 8..63)"), r);
    }
    store_set_wifi(ssid, pass);
    esp_err_t rc = send_json_take(req, NULL, make_result_obj(true, -1, NULL, "saved"), r);
    if (app_keybox_hotspot_state() == KB_HOTSPOT_ON) {
        vTaskDelay(pdMS_TO_TICKS(400));      // let the phone receive the answer before the hotspot closes
        app_keybox_post_request(KB_REQ_TO_WIFI);
    }
    return rc;
}

static esp_err_t h_totp(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *label  = json_str(r, "label", "Account");
    const char *secret = json_str(r, "secret", "");
    int period = json_int(r, "period", 30);
    int digits = json_int(r, "digits", 6);
    int algo = 0;
    const cJSON *ja = cJSON_GetObjectItem(r, "algo");
    if (cJSON_IsNumber(ja)) algo = (ja->valueint == 1) ? 1 : 0;
    else if (json_str(r, "algo", "")[0] && (eq_ci(json_str(r, "algo", ""), "SHA256") || eq_ci(json_str(r, "algo", ""), "1"))) algo = 1;

    kb_totp_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (!secret[0] || kb_totp_rec_make(&rec, label[0] ? label : "Account", secret, period, digits, algo) != 0) {
        return send_json_take(req, "400 Bad Request", make_error_obj("badsecret", "invalid base32 secret"), r);
    }
    int slot = store_totp_add(&rec);
    memset(&rec, 0, sizeof(rec));
    return send_json_take(req, slot >= 0 ? NULL : "400 Bad Request",
        slot >= 0 ? make_result_obj(true, slot, NULL, NULL) : make_error_obj("full", "totp storage full"), r);
}

static esp_err_t h_vault(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    kb_cred_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (strlen(json_str(r, "username", "")) >= sizeof(rec.user) || strlen(json_str(r, "password", "")) >= sizeof(rec.pass)) {
        return send_json_take(req, "400 Bad Request", make_error_obj("toolong", "user name (<=95) or password (<=127) too long"), r);
    }
    capsule_copy(rec.label, 40, json_str(r, "label", "Item"));
    capsule_copy(rec.user,  96, json_str(r, "username", ""));
    capsule_copy(rec.pass, 128, json_str(r, "password", ""));
    rec.flags = (uint8_t)(json_bool_def(r, "auto_enter", false) ? 1 : 0);
    if (!rec.label[0]) capsule_copy(rec.label, sizeof(rec.label), "Item");

    int slot = store_vault_add(&rec);
    memset(&rec, 0, sizeof(rec));
    return send_json_take(req, slot >= 0 ? NULL : "400 Bad Request",
        slot >= 0 ? make_result_obj(true, slot, NULL, NULL) : make_error_obj("full", "vault storage full"), r);
}

static esp_err_t h_macro(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *spec = json_str(r, "spec", "");
    kb_macro_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (strlen(spec) >= sizeof(rec.spec)) {
        return send_json_take(req, "400 Bad Request", make_error_obj("toolong", "macro text too long (<=179)"), r);
    }
    if (!kb_spec_ok(spec)) {
        return send_json_take(req, "400 Bad Request", make_error_obj("badspec", "not a shortcut the badge can send"), r);
    }
    if (!spec[0] || kb_macro_rec_make(&rec, json_str(r, "label", "Macro"), spec) != 0) {
        return send_json_take(req, "400 Bad Request", make_result_obj(false, -1, "empty macro spec", NULL), r);
    }
    int slot = store_macro_add(&rec);
    memset(&rec, 0, sizeof(rec));
    return send_json_take(req, slot >= 0 ? NULL : "400 Bad Request",
        slot >= 0 ? make_result_obj(true, slot, NULL, NULL) : make_error_obj("full", "macro storage full"), r);
}

static esp_err_t h_skey(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *url = json_str(r, "url", "");
    const cJSON *jm = cJSON_GetObjectItem(r, "method");
    bool is_post = (cJSON_IsNumber(jm) && jm->valueint == 1) ||
                   (cJSON_IsString(jm) && (eq_ci(json_str(r, "method", ""), "POST") || eq_ci(json_str(r, "method", ""), "1")));

    kb_skey_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    if (kb_skey_rec_make(&rec, json_str(r, "label", "HTTP"), is_post ? "POST" : "GET", url,
                         json_str(r, "header", ""), json_str(r, "body", "")) != 0) {
        return send_json_take(req, "400 Bad Request", make_error_obj("badurl", "bad url (http:// or https://, <= 219 chars)"), r);
    }
    int idx = json_int(r, "index", json_int(r, "i", -1));
    if (idx < 0 || idx >= KB_MAX_SKEY) {
        idx = -1;
        for (int i = 0; i < KB_MAX_SKEY; i++) {
            kb_skey_rec_t tmp;
            if (store_skey_read(i, &tmp) != 1) { idx = i; break; }
        }
        if (idx < 0) {
            memset(&rec, 0, sizeof(rec));
            return send_json_take(req, "409 Conflict", make_error_obj("full", "no free skey slot (set index 0..7)"), r);
        }
    }
    int ok = store_skey_save(idx, &rec);
    memset(&rec, 0, sizeof(rec));
    cJSON *o = make_result_obj(ok == 1, ok ? idx : -1, "store_skey_save failed", NULL);
    return send_json_take(req, ok ? NULL : "500 Internal Server Error", o, r);
}

static int find_free_wol_idx(void) {
    for (int i = 0; i < KB_MAX_WOL; i++) {
        char lb[40];
        uint8_t m[6];
        if (store_wol_read(i, lb, sizeof(lb), m) != 1) return i;
    }
    return -1;
}

static void clean_wol_label(char *dst, size_t cap, const char *src) {
    char tmp[29];
    capsule_copy(tmp, sizeof(tmp), src);
    for (char *c = tmp; *c; c++) if (*c == '|') *c = ' ';
    clean_text(tmp);
    capsule_copy(dst, cap, tmp[0] ? tmp : "PC");
}

static esp_err_t h_wolcfg(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *mac = json_str(r, "mac", "");
    uint8_t m6[6];
    if (kb_mac_parse(mac, m6) != 0) {
        return send_json_take(req, "400 Bad Request", make_error_obj("badmac", "invalid MAC (AA:BB:CC:DD:EE:FF)"), r);
    }
    int idx = json_int(r, "index", json_int(r, "i", -1));
    if (idx < 0 || idx >= KB_MAX_WOL) idx = find_free_wol_idx();
    if (idx < 0) {
        return send_json_take(req, "409 Conflict", make_error_obj("full", "no free wol slot (set index 0..3)"), r);
    }
    char lbl[32];
    clean_wol_label(lbl, sizeof(lbl), json_str(r, "label", "PC"));
    int ok = store_wol_save(idx, lbl, mac);
    return send_json_take(req, ok ? NULL : "500 Internal Server Error",
        make_result_obj(ok == 1, ok ? idx : -1, "store_wol_save failed", NULL), r);
}

static esp_err_t h_pass(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *name = json_str(r, "name", ""), *line = json_str(r, "line", ""), *link = json_str(r, "link", "");
    if (strlen(name) > 40 || strlen(line) > 60 || strlen(link) > 200) {
        return send_json_take(req, "400 Bad Request", make_error_obj("toolong", "name 40, line 60, link 200 bytes"), r);
    }
    store_set_pass(name, line, link);
    ui_recount_items();
    return send_json_take(req, NULL, make_result_obj(true, -1, NULL, "Saved"), r);
}

static esp_err_t h_sys(httpd_req_t *req) {
    cJSON *r = NULL;
    if (!prep_post(req, &r)) return ESP_OK;
    const char *cmd = json_str(r, "cmd", json_str(r, "do", ""));
    if (eq_ci(cmd, "sync") || eq_ci(cmd, "time")) {
        int q = net_tools_sync_now(false);
        return send_json_take(req, NULL, make_result_obj(q != 0, -1, "sync already queued", q ? "NTP sync queued" : NULL), r);
    }
    int r_id = KB_REQ_NONE;
    const char *ok_msg = "Scheduled";
    if (eq_ci(cmd, "reboot")) { r_id = KB_REQ_REBOOT; ok_msg = "Rebooting..."; }
    else if (eq_ci(cmd, "ble") || eq_ci(cmd, "bt")) { r_id = KB_REQ_TO_BLE; ok_msg = "Switching to BLE HID..."; }
    else if (eq_ci(cmd, "wifi")) { r_id = KB_REQ_TO_WIFI; ok_msg = "Switching to Wi-Fi (check Wi-Fi Hub)..."; }
    else if (eq_ci(cmd, "stock")) { r_id = KB_REQ_BOOT_STOCK; ok_msg = "Booting stock firmware..."; }
    else if (eq_ci(cmd, "web_toggle") || eq_ci(cmd, "web_off")) { r_id = KB_REQ_WEB_TOGGLE; ok_msg = "Toggling web server..."; }

    if (r_id == KB_REQ_NONE) {
        return send_json_take(req, "400 Bad Request", make_result_obj(false, -1, "unknown cmd (sync/stock/reboot/ble/wifi/web_off)", NULL), r);
    }
    esp_err_t rc = send_json_take(req, NULL, make_result_obj(true, -1, NULL, ok_msg), r);
    vTaskDelay(pdMS_TO_TICKS(300));          // the radio goes away next: let the answer out first
    app_keybox_post_request(r_id);
    return rc;
}

/* ---------------- Server lifecycle ---------------- */

typedef struct {
    const char      *uri;
    httpd_method_t   method;
    esp_err_t      (*handler)(httpd_req_t *r);
} nt_route_t;

static const nt_route_t KB_ROUTES[] = {
    { "/",                        HTTP_GET,  h_root },
    { "/api/status",              HTTP_GET,  h_status },
    { "/api/list",                HTTP_POST, h_list },
    { "/api/pass",                HTTP_POST, h_pass },
    { "/api/key",                 HTTP_POST, h_key },
    { "/api/wol",                 HTTP_POST, h_wol },
    { "/api/bridge",              HTTP_POST, h_remote_action },
    { "/api/preset",              HTTP_POST, h_remote_action },
    { "/api/web_actions",         HTTP_POST, h_remote_action },
    { "/api/wifi",                HTTP_POST, h_wifi },
    { "/api/totp",                HTTP_POST, h_totp },
    { "/api/vault",               HTTP_POST, h_vault },
    { "/api/macro",               HTTP_POST, h_macro },
    { "/api/skey",                HTTP_POST, h_skey },
    { "/api/wolcfg",              HTTP_POST, h_wolcfg },
    { "/api/sys",                 HTTP_POST, h_sys },
    // Captive-portal detection probes get the normal web page so OS captive-popup opens KeyBox UI.
    { "/generate_204",            HTTP_GET,  h_root },
    { "/hotspot-detect.html",     HTTP_GET,  h_root },
    { "/library/test/success.html", HTTP_GET, h_root },
    { "/connecttest.txt",         HTTP_GET,  h_root },
    { "/mobile/status.php",       HTTP_GET,  h_root },
    { "/success.txt",             HTTP_GET,  h_root },
};

esp_err_t net_web_start(uint32_t pin_code) {
    if (s_httpd) net_web_stop();
    if (radio_kind() != KB_RADIO_WIFI) {
        ESP_LOGW(TAG_NET, "net_web_start refused: radio_kind != WIFI");
        return ESP_ERR_INVALID_STATE;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 24;  // >= 12 required; fits 20 explicit routes with headroom
    s_pin_code = pin_code;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK || !s_httpd) {
        s_httpd = NULL;
        s_pin_code = 0;
        return err != ESP_OK ? err : ESP_FAIL;
    }

    for (size_t i = 0; i < sizeof(KB_ROUTES) / sizeof(KB_ROUTES[0]); i++) {
        httpd_uri_t u = {
            .uri = KB_ROUTES[i].uri,
            .method = KB_ROUTES[i].method,
            .handler = KB_ROUTES[i].handler,
            .user_ctx = NULL,
        };
        err = httpd_register_uri_handler(s_httpd, &u);
        if (err != ESP_OK) {
            ESP_LOGE(TAG_NET, "uri %s register err 0x%x", KB_ROUTES[i].uri, (unsigned)err);
            httpd_stop(s_httpd);
            s_httpd = NULL;
            s_pin_code = 0;
            return err;
        }
    }
    ESP_LOGI(TAG_NET, "Web remote listening on :80 (pin %s)", pin_code ? "enabled" : "open");
    return ESP_OK;
}
