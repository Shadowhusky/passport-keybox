// Bounded 16-color palette 2x-downsampled live LCD screen snapshot over USB Serial/JTAG.
//
// Why a packed 120x160 grid:
// 1) Arbitrary dense LVGL glyph draws arrive as hundreds of tiny flush rectangles.
//    Sending each flush rectangle separately with its own 10-byte header overflowed
//    a fixed 24KB RLE arena (KB PNG ERROR FULL).
// 2) Quantizing latest drawn coordinates directly into a fixed 120x160 palette grid:
//      - Independent of how many rectangles/overlaps LVGL flushed
//      - Fixed 9,600-byte packed nibble RAM, allocated only while capturing
//      - Impossible to overflow regardless of scene text density
//      - Streamed straight to Base64 DATA blocks in small 192-byte raw chunks
//        (192 is divisible by 3 -> intermediate chunks have zero '=' padding,
//         concatenated Base64 decodes cleanly with existing host parser).

#include "screen_snap.h"
#include "bsp_display_capture.h"
#include "bsp_display.h"
#include "ui_core.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define SNAP_LIWIDTH            120u
#define SNAP_HEIGHT             160u
#define SNAP_GRID_CELLS         (SNAP_LIWIDTH * SNAP_HEIGHT)      // 19,200 logical cells
#define SNAP_PACK_BYTES         (SNAP_GRID_CELLS / 2u)            // 9,600 bytes (2 RGB idx/byte)
#define SNAP_HALF               (SNAP_PACK_BYTES / 2u)
#define SNAP_HEADER_BYTES       10u
#define SNAP_DATA_RAW_CHUNK     192u                             // 192 % 3 == 0
#define SNAP_QUIET_MS           260u
#define SNAP_FORCE_EMIT_MS      1150u
#define SNAP_TOTAL_TIMEOUT_MS   6000u
#define SNAP_LOCK_TIMEOUT_MS    500u

static const uint32_t PAL_HEX[16] = {      // greys of the ink drawings, then the red and its edges
    0x000000u, 0x0B0B0Bu, 0x2A2A2Au, 0x484848u, 0x6A6A6Au, 0x8A8A8Au, 0xA8A8A8u, 0xC0C0C0u,
    0xD6D6D6u, 0xEBEBEBu, 0xFFFFFFu, 0xEB2310u, 0xF27A6Eu, 0xF8C0BAu, 0x9A1A0Eu, 0x4F100Au
};

enum { PAL_WHITE = 10 };

static uint8_t *s_packed[2];           // only while a picture is being taken; halves fit a crowded heap
static StaticSemaphore_t s_mtx_storage;
static SemaphoreHandle_t s_mtx;
static portMUX_TYPE s_spin = portMUX_INITIALIZER_UNLOCKED;

static volatile uint8_t s_active;  // 1 while capture registration is armed/running
static volatile uint32_t s_area_count;
static volatile uint32_t s_armed_ms;
static volatile uint32_t s_last_area_ms;

// Tiny direct-mapped cache in callback to skip 16-way distance on repetitive solid fills.
static uint16_t cache_key[16];
static uint8_t cache_val[16];
static uint8_t cache_valid;

void screen_snap_init(void) {
    if (s_mtx) return;
    taskENTER_CRITICAL(&s_spin);
    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutexStatic(&s_mtx_storage);
    }
    taskEXIT_CRITICAL(&s_spin);
}

static uint32_t now_ms_ticks(void) {
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static inline uint16_t q_color565(uint32_t hex_rgb) {
    uint16_t r = (uint16_t)((hex_rgb >> 16) & 0xFFu);
    uint16_t g = (uint16_t)((hex_rgb >> 8) & 0xFFu);
    uint16_t b = (uint16_t)(hex_rgb & 0xFFu);
    return (uint16_t)(((r >> 3u) << 11u) | ((g >> 2u) << 5u) | (b >> 3u));
}

static uint8_t nearest_palette_index(uint16_t c565) {
    if (!cache_valid) {
        memset(cache_key, 0xFF, sizeof(cache_key));       // 0xFFFF is white
        memset(cache_val, PAL_WHITE, sizeof(cache_val));
        cache_valid = 1;
    }
    uint32_t hash = ((uint32_t)c565 * 40543u) >> 12u;
    unsigned slot = hash & 15u;
    if (cache_key[slot] == c565) return cache_val[slot];

    uint32_t r = ((c565 >> 11u) & 31u) * 255u / 31u;
    uint32_t g = ((c565 >> 5u) & 63u) * 255u / 63u;
    uint32_t b = (c565 & 31u) * 255u / 31u;

    uint32_t bestd = 0xFFFFFFFFu;
    uint8_t besti = 1;
    for (uint32_t i = 0; i < 16u; i++) {
        uint32_t h = PAL_HEX[i];
        int32_t dr = (int32_t)r - (int32_t)((h >> 16u) & 0xFFu);
        int32_t dg = (int32_t)g - (int32_t)((h >> 8u) & 0xFFu);
        int32_t db = (int32_t)b - (int32_t)(h & 0xFFu);
        uint32_t d = (uint32_t)(dr * dr) * 2u + (uint32_t)(dg * dg) * 3u + (uint32_t)(db * db);
        if (d < bestd) {
            bestd = d;
            besti = (uint8_t)i;
        }
    }
    cache_key[slot] = c565;
    cache_val[slot] = besti;
    return besti;
}

// Stores sample into compact nibble grid and marks touched tile indicator in one bounded write (>=16 bits).
static inline void grid_put(int32_t gx, int32_t gy, uint8_t idx) {
    uint32_t cell = (uint32_t)gy * SNAP_LIWIDTH + (uint32_t)gx;
    uint32_t bpos = cell >> 1u;
    uint8_t *at = &s_packed[bpos / SNAP_HALF][bpos % SNAP_HALF], cur = *at;
    if (cell & 1u) {
        *at = (uint8_t)((cur & 0xF0u) | (idx & 0x0Fu));
    } else {
        *at = (uint8_t)((cur & 0x0Fu) | ((idx & 0x0Fu) << 4u));
    }
}

static inline uint8_t grid_get(uint32_t cell) {
    uint8_t b = s_packed[(cell >> 1u) / SNAP_HALF][(cell >> 1u) % SNAP_HALF];
    return (cell & 1u) ? (b & 0x0Fu) : ((b >> 4u) & 0x0Fu);
}

static void snap_capture_cb(const bsp_display_capture_area_t *area) {
    if (!area || area->w <= 0 || area->h <= 0 || !area->pixels || !s_active) return;

    int32_t ax1 = area->x, ax2 = area->x + area->w;
    int32_t ay1 = area->y, ay2 = area->y + area->h;
    if (ax1 < 0) ax1 = 0;
    if (ay1 < 0) ay1 = 0;
    if (ax2 > 240) ax2 = 240;
    if (ay2 > 320) ay2 = 320;
    if (ax1 >= ax2 || ay1 >= ay2) return;

    // Destination grid coordinate (gx,gy) reads exact source screen pixel (2*gx, 2*gy) if inside this flushed rect.
    int32_t gx_lo = ax1 >> 1;
    int32_t gx_hi = ((ax2 - 1) >> 1) + 1;
    int32_t gy_lo = ay1 >> 1;
    int32_t gy_hi = ((ay2 - 1) >> 1) + 1;
    if (gx_lo < 0) gx_lo = 0;
    if (gy_lo < 0) gy_lo = 0;
    if (gx_hi > (int32_t)SNAP_LIWIDTH) gx_hi = (int32_t)SNAP_LIWIDTH;
    if (gy_hi > (int32_t)SNAP_HEIGHT) gy_hi = (int32_t)SNAP_HEIGHT;

    uint16_t cache_col = 0xFFFFu;
    uint8_t cache_idx = PAL_WHITE;
    for (int32_t gy = gy_lo; gy < gy_hi; gy++) {
        int32_t sy = gy * 2;
        if (sy < area->y || sy >= area->y + area->h || sy < 0 || sy >= 320) continue;
        uint32_t row_offset = (uint32_t)(sy - area->y) * area->stride;
        const uint8_t *rowp = area->pixels + row_offset;
        for (int32_t gx = gx_lo; gx < gx_hi; gx++) {
            int32_t sx = gx * 2;
            if (sx < area->x || sx >= area->x + area->w || sx < 0 || sx >= 240) continue;
            uint32_t px_off = (uint32_t)(sx - area->x) * 2u;
            uint16_t col = (uint16_t)rowp[px_off] | ((uint16_t)rowp[px_off + 1u] << 8u);
            uint8_t pid;
            if (col == cache_col) {
                pid = cache_idx;
            } else {
                pid = nearest_palette_index(col);
                cache_col = col;
                cache_idx = pid;
            }
            grid_put(gx, gy, pid);
        }
    }
    s_area_count++;
    s_last_area_ms = now_ms_ticks();
}

typedef void (*walk_pair_fn)(uint16_t run_count, uint16_t color565, void *ctx);

// Groups horizontally and across rows where palette index is identical. Total cells=19,200 (<65535),
// so no single run ever needs splitting beyond uint16_t count.
static void walk_grid_runs(walk_pair_fn fn, void *ctx) {
    uint32_t pos = 0;
    while (pos < SNAP_GRID_CELLS) {
        uint8_t pid = grid_get(pos);
        uint32_t run = 1;
        pos++;
        while (pos < SNAP_GRID_CELLS && grid_get(pos) == pid) {
            run++;
            pos++;
        }
        fn((uint16_t)run, q_color565(PAL_HEX[pid]), ctx);
    }
}

typedef struct { uint32_t *count_out; } count_pair_wrap;

// Adapter with compact return-int signature:
static void count_pair_cb2(uint16_t rc, uint16_t c, void *ctx) {
    (void)rc; (void)c;
    count_pair_wrap *w = (count_pair_wrap *)ctx;
    (*w->count_out)++;
}

// Tiny streaming chunk assembler: every FULL raw chunk is exactly 192 bytes (192 % 3 == 0),
// so base64 of every chunk before the VERY LAST has zero '=' padding; concatenated Base64 on the
// host decodes identically to decoding raw chunks in sequence.
typedef struct {
    uint8_t raw[SNAP_DATA_RAW_CHUNK];
    size_t used;
    uint32_t block_index;
} stream_ctx_t;

static const char B64_TAB[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode_block(const uint8_t *src, size_t len, char *dst, size_t cap) {
    size_t o = 0;
    size_t i = 0;
    while (i + 3u <= len) {
        if (o + 4u >= cap) return o;
        uint32_t v = ((uint32_t)src[i] << 16u) | ((uint32_t)src[i + 1u] << 8u) | src[i + 2u];
        dst[o++] = B64_TAB[(v >> 18u) & 63u];
        dst[o++] = B64_TAB[(v >> 12u) & 63u];
        dst[o++] = B64_TAB[(v >> 6u) & 63u];
        dst[o++] = B64_TAB[v & 63u];
        i += 3u;
    }
    size_t rem = len - i;
    if (rem == 1u && o + 4u < cap) {
        uint32_t v = ((uint32_t)src[i] << 16u);
        dst[o++] = B64_TAB[(v >> 18u) & 63u];
        dst[o++] = B64_TAB[(v >> 12u) & 63u];
        dst[o++] = '=';
        dst[o++] = '=';
    } else if (rem == 2u && o + 4u < cap) {
        uint32_t v = ((uint32_t)src[i] << 16u) | ((uint32_t)src[i + 1u] << 8u);
        dst[o++] = B64_TAB[(v >> 18u) & 63u];
        dst[o++] = B64_TAB[(v >> 12u) & 63u];
        dst[o++] = B64_TAB[(v >> 6u) & 63u];
        dst[o++] = '=';
    }
    dst[o] = '\0';
    return o;
}

static void emit_full_192_chunk(stream_ctx_t *sc) {
    char b64[260];
    char line[320];
    b64_encode_block(sc->raw, SNAP_DATA_RAW_CHUNK, b64, sizeof(b64));
    snprintf(line, sizeof(line), "KBSNAP DATA %u %s\n", (unsigned)sc->block_index++, b64);
    fputs(line, stdout);
    fflush(stdout);
    sc->used = 0;
}

static void put_stream_byte(uint8_t byte, void *ctx) {
    stream_ctx_t *sc = (stream_ctx_t *)ctx;
    sc->raw[sc->used++] = byte;
    if (sc->used == SNAP_DATA_RAW_CHUNK) {
        emit_full_192_chunk(sc);
    }
}

static inline void put16_stream(uint16_t v, stream_ctx_t *sc) {
    uint8_t b[2] = { (uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu) };
    put_stream_byte(b[0], sc);
    put_stream_byte(b[1], sc);
}

static void emit_pair_cb(uint16_t run_count, uint16_t color565, void *ctx) {
    stream_ctx_t *sc = (stream_ctx_t *)ctx;
    put16_stream(run_count, sc);
    put16_stream(color565, sc);
}

static void emit_error_status(const char *reason) {
    int n = snprintf(NULL, 0, "%s", reason ? reason : "ERR");
    (void)n;
    char line[96];
    snprintf(line, sizeof(line), "KB PNG ERROR %s\n", reason ? reason : "ERR");
    fputs(line, stdout);
    snprintf(line, sizeof(line), "KBSNAP ERROR %s\n", reason ? reason : "ERR");
    fputs(line, stdout);
    fflush(stdout);
}

static void drop_grid(void) {
    for (int i = 0; i < 2; i++) {
        free(s_packed[i]);
        s_packed[i] = NULL;
    }
}

int screen_snap_request(void) {
    screen_snap_init();
    bool armed = false;
    if (bsp_lvgl_lock(SNAP_LOCK_TIMEOUT_MS)) {
        taskENTER_CRITICAL(&s_spin);
        uint8_t was_busy = s_active;
        taskEXIT_CRITICAL(&s_spin);
        if (was_busy) {
            bsp_lvgl_unlock();
            return 0; // duplicate press during active capture -> deduplicate cleanly
        }

        // Make sure no stale BSP capture hook is attached; we exclusively own diagnostic capture.
        bsp_display_capture_end();
        cache_valid = 0;
        for (int i = 0; i < 2; i++) s_packed[i] = calloc(1, SNAP_HALF);
        if (!s_packed[0] || !s_packed[1]) { drop_grid(); bsp_lvgl_unlock(); return 0; }
        s_area_count = 0;

        taskENTER_CRITICAL(&s_spin);
        s_active = 1;
        taskEXIT_CRITICAL(&s_spin);

        armed = bsp_display_capture_begin(snap_capture_cb);
        uint32_t nw = now_ms_ticks();
        s_armed_ms = nw;
        s_last_area_ms = nw;

        if (armed) {
            lv_obj_t *root = NULL;
            ui_base_screen_root(&root);
            lv_obj_invalidate(root ? root : lv_screen_active());
        } else {
            taskENTER_CRITICAL(&s_spin);
            s_active = 0;
            taskEXIT_CRITICAL(&s_spin);
            drop_grid();
        }
        bsp_lvgl_unlock();
    }
    return armed ? 1 : 0;
}

int screen_snap_poll(void) {
    if (!s_active) return 0;

    uint32_t now = now_ms_ticks();
    uint32_t age = now - s_armed_ms;
    uint32_t quiet = now - s_last_area_ms;
    uint32_t areas = s_area_count;

    if (areas == 0 && age > SNAP_TOTAL_TIMEOUT_MS) {
        if (bsp_lvgl_lock(300)) {
            bsp_display_capture_end();
            taskENTER_CRITICAL(&s_spin);
            s_active = 0;
            taskEXIT_CRITICAL(&s_spin);
            bsp_lvgl_unlock();
        } else {
            taskENTER_CRITICAL(&s_spin);
            s_active = 0;
            taskEXIT_CRITICAL(&s_spin);
            bsp_display_capture_end();
        }
        drop_grid();
        emit_error_status("TIMEOUT");
        return -1;
    }

    bool complete = (areas > 0) && (quiet >= SNAP_QUIET_MS || age >= SNAP_FORCE_EMIT_MS);
    if (!complete) return 0;

    // Stop delivery while holding LVGL lock so grid is immutable during serialization.
    if (bsp_lvgl_lock(SNAP_LOCK_TIMEOUT_MS)) {
        bsp_display_capture_end();
        taskENTER_CRITICAL(&s_spin);
        s_active = 0;
        taskEXIT_CRITICAL(&s_spin);
        bsp_lvgl_unlock();
    } else {
        return 0; // UI busy, retry emission on next ~120ms poll without losing grid
    }

    // Pass 1: count RLE pairs -> exact byte count and final DATA line count.
    uint32_t pair_count = 0;
    count_pair_wrap wrap = { &pair_count };
    walk_grid_runs(count_pair_cb2, &wrap);
    uint32_t total_bytes = SNAP_HEADER_BYTES + pair_count * 4u;

    char meta[96];
    uint32_t expect_lines = (total_bytes + SNAP_DATA_RAW_CHUNK - 1u) / SNAP_DATA_RAW_CHUNK;
    snprintf(meta, sizeof(meta), "KBSNAP META %u %u %u %u\n",
             (unsigned)SNAP_LIWIDTH, (unsigned)SNAP_HEIGHT,
             (unsigned)total_bytes, (unsigned)expect_lines);
    fputs(meta, stdout);
    fflush(stdout);

    // Pass 2: emit ONE envelope record (x=0,y=0,w=120,h=160) followed by exact pair_count RLE records.
    stream_ctx_t sc;
    memset(&sc, 0, sizeof(sc));
    put_stream_byte(0x5Au, &sc);
    put_stream_byte(0xA5u, &sc);
    put16_stream(0u, &sc);                  // x=0
    put16_stream(0u, &sc);                  // y=0
    put16_stream((uint16_t)SNAP_LIWIDTH, &sc);
    put16_stream((uint16_t)SNAP_HEIGHT, &sc);
    walk_grid_runs(emit_pair_cb, &sc);

    if (sc.used > 0) {
        char b64_last[260];
        char line_last[320];
        b64_encode_block(sc.raw, sc.used, b64_last, sizeof(b64_last));
        snprintf(line_last, sizeof(line_last), "KBSNAP DATA %u %s\n", (unsigned)sc.block_index++, b64_last);
        fputs(line_last, stdout);
        fflush(stdout);
    }

    drop_grid();
    fputs("KBSNAP END\n", stdout);
    fflush(stdout);
    return 1; // happened to emit the full snapshot in exactly this call
}
