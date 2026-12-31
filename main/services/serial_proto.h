#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Starts the JSON-over-USB-Serial operator customization console task
// (low/medium priority FreeRTOS task, ~6144-byte stack).
//
// - Disables stdin TTY ECHO/ICANON (and sets VMIN=0) when isatty(STDIN_FILENO)
//   so passwords sent into the vault are never echoed back to stdout.
// - Sets STDIN_FILENO non-blocking (O_NONBLOCK) and frames lines on CR or LF,
//   answering on one line with prefix "KBOUT " + compact JSON + "\n".
// - Radio switching is never performed from the serial task itself; instead
//   requests KB_REQ_TO_BLE / KB_REQ_TO_WIFI are posted to app_main, which
//   switches radio stacks and starts Wi-Fi STA (radio_wifi_start_sta(true))
//   using credentials saved by store_set_wifi().
void serial_proto_init(void);

// One line for `keybox hub` on the Mac: prefix, body, newline.
void serial_proto_line(const char *prefix, const char *body, size_t len);

#ifdef __cplusplus
}
#endif
