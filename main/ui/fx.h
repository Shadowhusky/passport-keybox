#pragma once
// The moving part of the screen: 120x160 big pixels of 2 bits, shown twice as large.
// They are mixed into the finished picture just before it goes to the panel, only where it is black, so text stays on top.
// All fx_ calls belong between ui_begin() and ui_end().
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "art/sprites.h"

enum { FX_W = 120, FX_H = 160 };
enum { FX_NONE, FX_WHITE, FX_RED, FX_GREY };

extern uint8_t fx_bits[FX_H][FX_W / 4];

int  fx_sin(int a);                                  // 4096 to a turn, result in 1/4096
static inline int fx_cos(int a) { return fx_sin(a + 1024); }
uint32_t fx_hash(uint32_t v);

void fx_clear(void);
void fx_dot(int x, int y, int c);
void fx_box(int x, int y, int w, int h, int c);
void fx_shade(int x, int y, int level, int c);       // a dot of the 4x4 dither pattern, level 0..16
void fx_shade_box(int x, int y, int w, int h, int level, int c);
void fx_line(int x0, int y0, int x1, int y1, int c);

int  fx_sprite(int id, uint32_t ms, int bottom);     // stands on the line `bottom`; returns the row where it starts
// A husky on a line, still but for its eyes.  value: at work the steps typed so far, out of quota what is left to wait, 0..1000.
void fx_dog(int id, uint32_t ms, int bottom, int value);
// A voice as silk: four ribbons on one thread, each moved by its own part of the sound. In real shades and at the full
// resolution of the screen, so it takes the place of the canvas until the next fx_clear(): nothing else fits beside it.
enum { FX_BANDS = 32 };
enum { FX_HEARS, FX_THINKS, FX_RESTS };              // follows `level`; a slow braid; a thread that hardly moves
void fx_wave_start(void);
void fx_wave(int cy, int high, uint32_t ms, const uint8_t level[FX_BANDS], int mood);    // screen rows; high: up and down from cy, at most 96
bool fx_wave_rows(int *y0, int *y1);                 // the rows it covers; false without a wave
void fx_globe(int cx, int cy, int r, int lon, uint32_t utc, bool marked, int city_lat, int city_lon, uint32_t ms);   // degrees
void fx_rain(int x, int y, int w, int h, uint32_t ms, bool snow);
void fx_glass(int cx, int y, int h, int left, uint32_t ms, bool running);         // left: 0..1000
void fx_spin(const uint32_t *rows, int w, int h, int cx, int cy, int scale, int angle);   // rows: bit 31 is the left pixel
void fx_area(int x, int y, int w, int h, const uint8_t *v, int n, int c);         // v: 0..100, oldest first
void fx_ring(int cx, int cy, int r, int lit, int c);     // 30 squares, the last `lit` of them on
void fx_ping(int cx, int cy, int r, int c);

// One flushed area of RGB565 pixels.  Rows y0..y1 of the screen show the canvas, except inside `hole`.
typedef struct { int16_t x, y, w, h; } FxBox;
typedef struct { FxBox at; uint16_t fill; } FxInvert;   // white text on black turns into black on `fill`
void fx_compose(int x1, int y1, int x2, int y2, uint8_t *px, size_t stride, int y0, int y_end, const FxBox *hole,
                const FxInvert *inv, int veil);          // veil: 0 shows all, 16 hides all
