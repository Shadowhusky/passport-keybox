// main/services/screen_snap.h
// Diagnostic LVGL framebuffer capture over Base64 RLE stream -> host PNG.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Idempotent. Creates an internal mutex from static storage (no heap allocation).
// Callback capture itself uses only preallocated static .bss buffers.
void screen_snap_init(void);

// Arms one full-frame capture and invalidates ui_base_screen_root() under LVGL lock.
// Returns 1 when armed/counting started, 0 when already in progress (or capture busy).
int screen_snap_request(void);

// Poll from serial/task context every ~150 ms. Never call from ISR; caller never
// holds the LVGL lock. Returns 0 while idle/waiting/busy, 1 immediately after an
// ENTIRE snapshot (META + all DATA + END) was emitted, -1 on capture/timeout error.
//
// Serial lines (one fprintf/fwrite stdio lock unit per complete line, plus fflush):
//   KBSNAP META <width> <height> <rle_bytes> <total_lines>\n
//   KBSNAP DATA <line_index_0based> <base64_block_ascii>\n
//   KBSNAP END\n
// Base64 blocks encode <=270 raw bytes -> <=360 Base64 chars (<=384 chars, line <400 B).
// <rle_bytes> is the exact size of the concatenated binary envelope payload decoded
// from all DATA blocks concatenated via line_index 0..<total_lines-1>.
int screen_snap_poll(void);

#ifdef __cplusplus
}
#endif
