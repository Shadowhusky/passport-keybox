#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Background network toolbox worker and local Wi-Fi HTTP server.
// radio_mgr owns Wi-Fi stack lifecycle; callers start Wi-Fi (via radio_mgr or app_keybox_post_request) first.

// Async job requests. Enqueue to net worker and return immediately (never block LVGL thread).
// Returns 1 if queued, 0 if busy/queue full/invalid index/no action.
int  net_tools_fire_skey(int index);      // 0..KB_MAX_SKEY-1 HTTP smart key (GET/POST + headers/body)
int  net_tools_fire_wol(int index);       // 0..KB_MAX_WOL-1 Wake-on-LAN magic packets via UDP broadcast
// Snapshot latest worker job status: busy (running or queued), ok (1 succeeded, 0 failed), http_status (0 non-HTTP),
// out_msg short printable summary truncated to msg_cap (always NUL-terminated when out_msg && msg_cap > 0).
void net_tools_status(int *out_busy, int *out_ok, int *out_http_status, char *out_msg, size_t msg_cap);
// The outcome of the last finished job. Returns a number that grows with every job.
enum { NET_RESULT_HTTP = 1, NET_RESULT_WOL, NET_RESULT_CLOCK };
typedef struct { int kind; bool ok; int http; } net_result_t;
uint32_t net_tools_result(net_result_t *out);
// Trigger background NTP UDP time sync (pool.ntp.org -> time.google.com, UTC settimeofday).
// Returns 1 queued, 0 already pending/running or queue full. UI clock getters should read time(NULL) + store_tz_min()*60.
uint32_t net_tools_clock_syncs(void);  // how often the clock was set from a time server
int  net_tools_sync_now(bool quiet);   // quiet: the badge shows no message about it

// Synchronous HTTP helper (blocking network I/O up to timeout_ms: NEVER call directly from LVGL/UI thread).
// Returns integer HTTP status (>=100) when an HTTP response was received, or negative error code on transport failure.
// response_out (when non-NULL and response_cap > 0) receives a clean printable response snippet.
int net_tools_http_sync(const char *method_str, const char *url, const char *headers_nl,
                        const char *body, int timeout_ms, char *response_out, size_t response_cap);
// Send 102-byte Wake-on-LAN packet to 255.255.255.255 UDP ports 9, 7, 9. Returns 1 on success, 0 on socket error.
int net_kit_wol_send_mac(const uint8_t mac[6]);

// Embedded dark mobile-friendly HTTP remote + PIN-gated config server on port 80.
esp_err_t net_web_start(uint32_t pin_code);
void      net_web_stop(void);
bool      net_web_running(void);

#ifdef __cplusplus
}
#endif
