#include "fx.h"
#include "ui_core.h"
#include <string.h>

uint8_t fx_bits[FX_H][FX_W / 4];

enum { RIBBONS = 4, WAVE_W = 240 };
typedef struct { int16_t y[RIBBONS]; uint8_t thick[RIBBONS], from, to; } WaveColumn;      // 1/16 pixel up and down from the thread
_Static_assert(sizeof(WaveColumn) * WAVE_W <= sizeof(fx_bits), "the wave borrows the canvas");
static struct { bool shown; int cy, reach; } s_wave;

static const uint8_t BAYER[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
static const int16_t QUARTER[65] = {
    0, 101, 201, 301, 401, 501, 601, 700, 799, 897, 995, 1092, 1189, 1285, 1380, 1474, 1567, 1660, 1751, 1842, 1931, 2019,
    2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824, 2896, 2967, 3035, 3102, 3166, 3229, 3290, 3349, 3406, 3461,
    3513, 3564, 3612, 3659, 3703, 3745, 3784, 3822, 3857, 3889, 3920, 3948, 3973, 3996, 4017, 4036, 4052, 4065, 4076, 4085,
    4091, 4095, 4096,
};

int fx_sin(int a) {
    a &= 4095;
    int half = a & 2047, q = half > 1024 ? 2048 - half : half;
    int v = q == 1024 ? 4096 : QUARTER[q >> 4] + (((QUARTER[(q >> 4) + 1] - QUARTER[q >> 4]) * (q & 15)) >> 4);
    return a > 2047 ? -v : v;
}

uint32_t fx_hash(uint32_t v) {
    v = (v ^ (v >> 15)) * 0x2C1B3C6Du;
    v = (v ^ (v >> 12)) * 0x297A2D39u;
    return v ^ (v >> 15);
}

static int root(int v) {
    int r = 0;
    for (int b = 1 << 14; b; b >>= 1) if ((r + b) * (r + b) <= v) r += b;
    return r;
}

static int clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------- pixels ----------

void fx_clear(void) { memset(fx_bits, 0, sizeof(fx_bits)); s_wave.shown = false; }

static inline void put(int x, int y, int c) {
    uint8_t *b = &fx_bits[y][x >> 2];
    int s = 6 - (x & 3) * 2;
    *b = (uint8_t)((*b & ~(3 << s)) | (c << s));
}

void fx_dot(int x, int y, int c) { if ((unsigned)x < FX_W && (unsigned)y < FX_H && !s_wave.shown) put(x, y, c); }

void fx_box(int x, int y, int w, int h, int c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) fx_dot(i, j, c);
}

void fx_shade(int x, int y, int level, int c) { if (level > BAYER[y & 3][x & 3]) fx_dot(x, y, c); }

void fx_shade_box(int x, int y, int w, int h, int level, int c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) fx_shade(i, j, level, c);
}

void fx_line(int x0, int y0, int x1, int y1, int c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (;;) {
        fx_dot(x0, y0, c);
        if (x0 == x1 && y0 == y1) return;
        int e2 = 2 * e;
        if (e2 >= dy) { e += dy; x0 += sx; }
        if (e2 <= dx) { e += dx; y0 += sy; }
    }
}

void fx_ping(int cx, int cy, int r, int c) {
    int x = r, y = 0, e = 1 - r;
    while (x >= y) {
        const int8_t s[4][2] = { { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
        for (int i = 0; i < 4; i++) { fx_dot(cx + s[i][0] * x, cy + s[i][1] * y, c); fx_dot(cx + s[i][0] * y, cy + s[i][1] * x, c); }
        y++;
        if (e < 0) e += 2 * y + 1;
        else { x--; e += 2 * (y - x) + 1; }
    }
}

// ---------- pictures ----------

int fx_sprite(int id, uint32_t ms, int bottom) {
    const Sprite *s = &sprites[id];
    int top = bottom - s->h, size = s->h * (FX_W / 4), n = 0;
    if (top < 0 || bottom > FX_H) return top;
    const uint8_t *in = s->data + s->at[s->order[ms / s->ms % s->steps]];
    uint8_t *out = fx_bits[top];
    while (n < size) {                               // see squeeze() in tools/gen_sprites.py
        int t = *in++;
        if (t < 128) { memcpy(out + n, in, (size_t)t + 1); in += t + 1; n += t + 1; }
        else { int off = *in++; for (int k = (t & 127) + 2; k; k--, n++) out[n] = out[n - off]; }
    }
    return top;
}

static void letter_z(int x, int y, int size) {
    fx_box(x, y, size, 1, FX_WHITE);
    fx_box(x, y + size - 1, size, 1, FX_WHITE);
    for (int i = 1; i < size - 1; i++) fx_dot(x + size - 1 - i, y + i, FX_WHITE);
}

// A listing that is being typed: 40 steps fill a line, 8 more push it up by its 4 rows.
static void typing(int x, int y, int w, int h, uint32_t step) {
    uint32_t line = step / 48u;
    int pos = (int)(step % 48u), up = pos >= 40 ? (pos - 40) / 2 : 0;
    for (int back = 0; back <= h / 4 + 1; back++) {
        int row = y + h - 2 - back * 4 - up;
        if (row < y || row >= y + h || (uint32_t)back > line) continue;
        uint32_t k = fx_hash(line - (uint32_t)back);
        int at = (int)(k % 4u) * 3, end = 14 + (int)(k >> 4 & 15u) + at, c = k >> 28 < 3u ? FX_GREY : FX_WHITE;
        if (end > w - 3) end = w - 3;
        int typed = back || pos >= 40 ? end : at + (end - at) * pos / 40, gap = at + 4 + (int)(k >> 8 & 7u), gap2 = gap + 5 + (int)(k >> 12 & 7u);
        for (int i = at; i < typed; i++) if (i != gap && i != gap2) fx_dot(x + i, row, c);
        if (!back) fx_box(x + typed, row - 1, 2, 3, FX_WHITE);
    }
}

void fx_dog(int id, uint32_t ms, int bottom, int value) {
    fx_sprite(id, ms, bottom);
    fx_box(0, bottom, FX_W, 1, FX_WHITE);
    if (id == SP_WORK) typing(70, bottom - 46, 36, 34, (uint32_t)value);
    else if (id == SP_NEEDS) { fx_box(9, bottom - 58, 6, 30, FX_RED); fx_box(9, bottom - 23, 6, 6, FX_RED); }
    else if (id == SP_LIMIT) fx_glass(101, bottom - 48, 48, value, ms / 4u, true);
    else if (id == SP_IDLE) for (int i = 0, n = (int)(ms / 900u % 5u); i < 3 && i < n; i++) letter_z(96 + i * 6 + i * i, bottom - 63 - i * 6, 4 + i);
}

// ---------- a voice ----------

static struct { uint16_t level[FX_BANDS]; int wide, calm; int32_t turn[RIBBONS]; uint32_t ms; } s_silk;     // level: 1/256 of a percent; wide, calm: 0..256; turn: 4096 * 4096 to a full one

void fx_wave_start(void) { memset(&s_silk, 0, sizeof(s_silk)); s_silk.wide = 256; }

static void soften(uint16_t v[FX_BANDS]) {               // neighbours melt together
    uint16_t in[FX_BANDS];
    memcpy(in, v, sizeof(in));
    for (int i = 0; i < FX_BANDS; i++) {
        #define NEAR(k) in[clamp(i + (k), 0, FX_BANDS - 1)]
        v[i] = (uint16_t)((NEAR(-2) + 4 * NEAR(-1) + 6 * in[i] + 4 * NEAR(1) + NEAR(2)) >> 4);
        #undef NEAR
    }
}

static int silk_at(const uint16_t *v, int at) {          // at: 0..4096 from the lowest to the highest sound; a spline, so that no band shows as a step
    int p = clamp(at, 0, 4095) * (FX_BANDS - 1) + 2048, i = p >> 12, f = p & 4095;
    int before = (4096 - f) * (4096 - f) >> 13, after = f * f >> 13;
    return (before * v[i ? i - 1 : 0] + (4096 - before - after) * v[i] + after * v[i + 1 < FX_BANDS ? i + 1 : i]) >> 12;
}

static int near_to(int from, int to, int ms, int pace) {     // the same way in the same time, however often it is drawn
    int d = (to - from) * (ms < pace ? ms : pace) / pace;
    return from + (d ? d : (to > from) - (to < from));
}

void fx_wave(int cy, int high, uint32_t ms, const uint8_t level[FX_BANDS], int mood) {
    static const struct { int16_t turns, speed, start, part; } R[RIBBONS] = {      // turns: 4096 = one from end to end; part: which sounds
        { 4300, 256, 0, 0 }, { 5900, -320, 850, 740 }, { 7700, 410, 1690, 330 }, { 10200, -500, 2600, 1430 } };
    WaveColumn *col = (WaveColumn *)(void *)fx_bits;
    uint16_t now[FX_BANDS];
    int gone = (int)(ms - s_silk.ms), loud = 0;
    s_silk.ms = ms;
    if (gone < 0 || gone > 200) gone = 40;
    for (int i = 0; i < FX_BANDS; i++) {
        int to = mood == FX_HEARS ? level[i] * 256 : mood == FX_THINKS ? 9200 : 0;
        s_silk.level[i] = (uint16_t)near_to(s_silk.level[i], to, gone, to > s_silk.level[i] ? 62 : 170);
        loud += s_silk.level[i] / FX_BANDS;
    }
    s_silk.wide = near_to(s_silk.wide, mood == FX_THINKS ? 150 : 256, gone, 240);
    s_silk.calm = near_to(s_silk.calm, mood == FX_THINKS ? 256 : 0, gone, 240);
    memcpy(now, s_silk.level, sizeof(now));
    for (int i = 0; i < 4; i++) soften(now);
    if (high > 96) high = 96;
    int rest = 24 + high / 4, last[RIBBONS] = { 0 };
    for (int r = 0; r < RIBBONS; r++) {
        int pace = R[r].speed + s_silk.calm * (300 - R[r].speed) / 256;
        s_silk.turn[r] = (s_silk.turn[r] + gone * (22 + loud / 480) * pace) & 0xFFFFFF;
    }
    s_wave.shown = true;
    s_wave.cy = cy;
    s_wave.reach = 0;
    for (int x = 0; x < WAVE_W; x++) {
        int u = (2 * x + 1 - WAVE_W) * 4096 / WAVE_W * 256 / s_silk.wide, uu = u > -4096 && u < 4096 ? u * u >> 12 : 4096;
        int e = 4096 - uu, tight = (e + (e * e >> 12)) / 2, from = 0, to = 0;         // both ends run out into the thread
        for (int r = 0; r < RIBBONS; r++) {
            int heard = silk_at(now, uu * 3 / 4 + R[r].part) * (high - 3) / 1600;      // 1/16 pixel
            int even = s_silk.calm * (r * 4096 / RIBBONS - R[r].start) / 256;          // a braid has its ribbons at even distances
            int wind = R[r].turns + s_silk.calm * (5200 - R[r].turns) / 256;
            int y = (((heard + rest) * tight >> 12) * fx_sin((u * wind >> 13) + R[r].start + even + (s_silk.turn[r] >> 12))) >> 12;
            int lean = x ? y - last[r] : 0;
            if (lean < 0) lean = -lean;
            int thick = (lean > 16 ? lean + 6 : 16 + lean * 3 / 8) * (r ? 10 : 13) / 16;         // as wide on a slope as on the flat
            col[x].y[r] = (int16_t)y;
            col[x].thick[r] = (uint8_t)(thick > 250 ? 250 : thick);
            last[r] = y;
            int far = (thick + 24) >> 4;
            if (-(y >> 4) + far > from) from = -(y >> 4) + far;
            if ((y >> 4) + far > to) to = (y >> 4) + far;
        }
        col[x].from = (uint8_t)(from > high ? high : from);
        col[x].to = (uint8_t)(to > high ? high : to);
        if (from > s_wave.reach) s_wave.reach = from;
        if (to > s_wave.reach) s_wave.reach = to;
    }
    if (s_wave.reach > high) s_wave.reach = high;
}

bool fx_wave_rows(int *y0, int *y1) {
    *y0 = s_wave.cy - s_wave.reach;
    *y1 = s_wave.cy + s_wave.reach + 1;
    return s_wave.shown;
}

static void wave_row(int y, int x1, int x2, uint16_t *row) {
    static const uint8_t LINE[RIBBONS] = { 255, 235, 150, 95 }, SILK[RIBBONS] = { 205, 120, 80, 55 };       // the first one is red
    const WaveColumn *col = (const WaveColumn *)(const void *)fx_bits;
    int d = y - s_wave.cy, off = d < 0 ? -d : d;
    if (off > s_wave.reach) return;
    for (int x = x1; x <= x2; x++) {
        const WaveColumn *c = &col[x];
        if (row[x] || off > (d < 0 ? c->from : c->to)) continue;
        int red = 0, white = 0;
        for (int r = 0; r < RIBBONS; r++) {
            int at = c->y[r], miss = d * 16 - at, light = 0;
            if (miss < 0) miss = -miss;
            if (miss < c->thick[r] + 8) { light = c->thick[r] + 8 - miss; light = LINE[r] * (light > 16 ? 16 : light) >> 4; }
            if ((at < 0) == (d < 0)) {
                int tall = at < 0 ? -at : at, k = tall > off * 16 ? off * 4096 / tall : 0;          // the silk is brighter near its edge
                k = SILK[r] * (k * k >> 8) >> 8;
                if (k > light) light = k;
            }
            if (r) white += light; else red = light;
        }
        if (!(red | white)) continue;
        int grain = BAYER[y & 3][x & 3], R = white + (red * 240 >> 8) + (grain >> 1), G = white + (red * 40 >> 8) + (grain >> 2), B = white + (red * 20 >> 8) + (grain >> 1);
        row[x] = (uint16_t)((R > 255 ? 31 : R >> 3) << 11 | (G > 255 ? 63 : G >> 2) << 5 | (B > 255 ? 31 : B >> 3));
    }
}

// ---------- the world ----------

static const uint8_t ATAN[33] = { 0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 22, 24, 25, 27, 28, 29, 31, 32, 33, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45 };
static const uint8_t ASIN[33] = { 0, 2, 4, 5, 7, 9, 11, 13, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 39, 41, 43, 46, 49, 51, 54, 57, 61, 65, 70, 76, 90 };

static int bearing(int y, int x) {                   // atan2 in degrees
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (!(ax | ay)) return 0;
    int d = ax >= ay ? ATAN[ay * 32 / ax] : 90 - ATAN[ax * 32 / ay];
    if (x < 0) d = 180 - d;
    return y < 0 ? -d : d;
}

static int turn(int degrees) { return degrees * 4096 / 360; }

void fx_globe(int cx, int cy, int r, int lon, uint32_t utc, bool marked, int city_lat, int city_lon, uint32_t ms) {
    enum { TILT = 24 };                              // seen from a little north
    int st = fx_sin(turn(TILT)) >> 4, ct = fx_cos(turn(TILT)) >> 4;                    // in 1/256
    int day = (int)(utc / 86400u % 1461u * 100u % 36525u) / 100;                       // 1970 began on 1 January
    int decl = -23 * fx_cos((day + 10) * 4096 / 365) / 4096;
    int noon = 180 - (int)(utc % 86400u) / 240 - lon;                                  // where the sun is overhead, from the middle
    int sx = (fx_cos(turn(decl)) >> 4) * (fx_sin(turn(noon)) >> 4) >> 8;
    int sy = fx_sin(turn(decl)) >> 4, sz = (fx_cos(turn(decl)) >> 4) * (fx_cos(turn(noon)) >> 4) >> 8;
    int rr = r * r;
    for (int y = -r; y <= r; y++) {
        int half = root(rr - y * y), z = 0;
        for (int x = -half; x <= half; x++) {
            int zz = rr - y * y - x * x;
            while ((z + 1) * (z + 1) <= zz) z++;
            while (z * z > zz) z--;
            int north = (-y * ct + z * st) >> 8, front = (z * ct + y * st) >> 8;       // around the axis of the earth
            int lat = ASIN[clamp((north < 0 ? -north : north) * 32 / r, 0, 32)];
            int l = bearing(x, front) + lon + 540;
            int row = clamp((90 - (north < 0 ? -lat : lat)) >> 1, 0, 89), col = (l % 360) >> 1;
            bool land = land_map[row][col >> 3] >> (7 - (col & 7)) & 1;
            int sun = (x * sx + north * sy + front * sz) / r;                          // -256..256
            int lit = clamp((sun + 40) / 5, 0, 16);
            int level = land ? 3 + lit : lit / 8;
            if (rr - x * x - y * y < 2 * r) level = 5 + lit;
            fx_shade(cx + x, cy + y, level, FX_WHITE);
        }
    }
    if (!marked) return;
    int dl = turn(city_lon - lon), la = turn(city_lat);
    int north = r * (fx_sin(la) >> 4) >> 8, flat = r * (fx_cos(la) >> 4) >> 8;
    int x = flat * (fx_sin(dl) >> 4) >> 8, front = flat * (fx_cos(dl) >> 4) >> 8;
    int y = -((north * ct - front * st) >> 8), z = (north * st + front * ct) >> 8;
    if (z <= 0) return;
    fx_box(cx + x - 2, cy + y - 2, 5, 5, FX_NONE);
    fx_box(cx + x - 1, cy + y - 1, 3, 3, FX_RED);
    uint32_t p = ms % 2400u;
    if (p < 700u) fx_ping(cx + x, cy + y, 3 + (int)p / 90, FX_RED);
}

void fx_rain(int x, int y, int w, int h, uint32_t ms, bool snow) {
    for (int i = 0; i < w / 5; i++) {
        uint32_t k = fx_hash((uint32_t)i + 77u);
        int speed = snow ? 9 + (int)(k % 7u) : 70 + (int)(k % 50u);                    // big pixels a second
        int span = h + 8, fall = (int)((ms * (uint32_t)speed / 1000u + (k >> 8)) % (uint32_t)span);
        int px = x + (int)((k >> 16) % (uint32_t)w);
        if (snow) { fx_dot(px + fx_sin((int)ms / 2 + (int)(k & 4095u)) / 2048, y + fall - 4, FX_WHITE); continue; }
        for (int j = 0; j < 4; j++) if (fall - j >= 0 && fall - j < h) fx_dot(px - (fall - j) / 6, y + fall - j, j ? FX_GREY : FX_WHITE);
    }
}

// ---------- things that count ----------

void fx_glass(int cx, int y, int h, int left, uint32_t ms, bool running) {
    static const uint8_t WIDE[17] = { 3, 5, 9, 13, 18, 22, 26, 29, 31, 33, 34, 35, 35, 35, 35, 35, 35 };   // from the neck out, of 35
    int bulb = h / 2 - 6, mid = y + h / 2, full = bulb * 35 / 52;                     // half the width of a bulb
    int wide[64], room = 0;
    if (bulb > 63) return;
    for (int i = 0; i <= bulb; i++) {
        int k = i * 256 / bulb, e = k >> 4;
        int v = e >= 16 ? WIDE[16] * 16 : WIDE[e] * (16 - (k & 15)) + WIDE[e + 1] * (k & 15);
        wide[i] = v * full / (35 * 16);
        if (i && i < bulb - 2) room += 2 * wide[i] - 1;
    }
    for (int s = 0; s < 2; s++) {
        int cap = s ? y + h - 5 : y;
        fx_box(cx - full - 5, cap, 2 * full + 11, 5, FX_WHITE);
        for (int i = -full - 3; i <= full + 3; i++) for (int j = 1; j < 4; j++) if ((i + j) & 1) fx_dot(cx + i, cap + j, FX_NONE);
    }
    for (int i = 0; i <= bulb; i++) {
        int from = i ? wide[i - 1] : wide[0], to = wide[i];
        for (int v = from; v <= to; v++) for (int s = 0; s < 4; s++)
            fx_dot(cx + (s & 1 ? v + 1 : -v - 1), s & 2 ? mid + i : mid - i, FX_WHITE);
        if (from == to) for (int s = 0; s < 4; s++) fx_dot(cx + (s & 1 ? to + 1 : -to - 1), s & 2 ? mid + i : mid - i, FX_WHITE);
    }
    int up = room / 100 * clamp(left, 0, 1000) / 10, down = room - up, top = 0;
    for (int i = 1; i < bulb - 2 && up > 0; i++) { up -= 2 * wide[i] - 1; top = i; }
    for (int i = 1; i <= top; i++) for (int x = 1 - wide[i]; x < wide[i]; x++) {
        int dip = top - (wide[top] - (x < 0 ? -x : x)) / 5;                            // it sinks in the middle
        if (i <= dip || top < 4) fx_shade(cx + x, mid - i, 9, FX_WHITE);
    }
    int peak = 0;
    for (int area = 0; peak < bulb * 2 && area < down; peak++) {                      // a heap, higher in the middle
        area = 0;
        for (int i = 2; i < bulb - 1; i++) {
            int half = (peak - (bulb - 2 - i)) * 5 / 3;
            if (half > 0) area += 2 * (half < wide[i] ? half : wide[i]) - 1;
        }
    }
    int crest = bulb;
    for (int i = 2; i < bulb - 1 && peak; i++) {
        int half = (peak - (bulb - 2 - i)) * 5 / 3;
        if (half > wide[i]) half = wide[i];
        if (half > 0 && i < crest) crest = i;
        for (int x = 1 - half; x < half; x++) fx_shade(cx + x, mid + i, 9, FX_WHITE);
    }
    if (running && left > 0) for (int i = 0; i < crest; i++) {
        uint32_t k = fx_hash((uint32_t)(i - (int)(ms / 28u)) & 0xFFFFu);
        if (k % 3u == 0) fx_dot(cx + (int)(k >> 8 & 1u) * (i > 6), mid + i, FX_WHITE);
    }
}

void fx_ring(int cx, int cy, int r, int lit, int c) {
    for (int i = 0; i < 30; i++) {                              // goes out clockwise from the top
        int a = i * 4096 / 30 + 68, x = cx + (r * fx_sin(a) + 2048 + 4096 * r) / 4096 - r, y = cy - (r * fx_cos(a) + 2048 + 4096 * r) / 4096 + r;
        if (i >= 30 - lit) fx_box(x - 1, y - 1, 3, 3, c);
        else fx_dot(x, y, FX_GREY);
    }
}

void fx_spin(const uint32_t *rows, int w, int h, int cx, int cy, int scale, int angle) {
    enum { DEEP = 3 };
    int c = fx_cos(angle), s = fx_sin(angle), near_ = c >= 0 ? 1 : -1;
    for (int k = -DEEP; k <= DEEP; k++) {
        int d = k * near_;
        for (int j = 0; j < h; j++) {
            int y0 = cy + (2 * j - h) * scale / 2 - d * near_ / 2;
            for (int i = 0; i < w; i++) {
                if (!(rows[j] >> (31 - i) & 1u)) continue;
                int a = ((2 * i - w) * c / 2 + d * s) * scale, b = ((2 * i + 2 - w) * c / 2 + d * s) * scale;
                if (a > b) { int t = a; a = b; b = t; }
                int x0 = cx + (a >> 12), x1 = cx + (b >> 12);
                if (x1 <= x0) x1 = x0 + 1;
                for (int y = y0; y < y0 + scale; y++) for (int x = x0; x < x1; x++) {
                    if (k == DEEP) fx_dot(x, y, FX_WHITE);
                    else fx_dot(x, y, 7 > BAYER[y & 3][x & 3] ? FX_WHITE : FX_NONE);
                }
            }
        }
    }
}

void fx_area(int x, int y, int w, int h, const uint8_t *v, int n, int c) {
    for (int i = 0; i < w; i++) {
        int at = i * (n - 1) * 16 / (w - 1), k = at >> 4, f = at & 15;
        int val = k + 1 < n ? (v[k] * (16 - f) + v[k + 1] * f) >> 4 : v[n - 1];
        int top = h - 1 - val * (h - 1) / 100;
        fx_dot(x + i, y + top, c);
        for (int j = top + 1; j < h; j++) fx_shade(x + i, y + j, 2 + 7 * (h - j) / h, c);
    }
}

// ---------- onto the panel ----------

static uint16_t rgb(uint32_t c) { return (uint16_t)((c >> 8 & 0xF800u) | (c >> 5 & 0x07E0u) | (c >> 3 & 0x1Fu)); }

void fx_compose(int x1, int y1, int x2, int y2, uint8_t *px, size_t stride, int y0, int y_end, const FxBox *hole,
                const FxInvert *inv, int veil) {
    const uint16_t ink[4] = { 0, rgb(C_TEXT), rgb(C_HOT), rgb(C_MUTED) };
    for (int y = y1; y <= y2; y++, px += stride) {
        uint16_t *row = (uint16_t *)(void *)px - x1;
        if (y >= y0 && y < y_end && s_wave.shown) wave_row(y, x1, x2, row);
        else if (y >= y0 && y < y_end) {
            const uint8_t *bits = fx_bits[y >> 1];
            bool cut = hole->w && y >= hole->y && y < hole->y + hole->h;
            for (int b = x1 >> 3; b <= x2 >> 3; b++) {
                int v = bits[b];
                if (!v) continue;
                for (int p = 0; p < 4; p++) {
                    int c = v >> (6 - 2 * p) & 3;
                    if (!c) continue;
                    for (int x = b * 8 + p * 2, e = x + 2; x < e; x++) {
                        if (x < x1 || x > x2 || row[x] || (cut && x >= hole->x && x < hole->x + hole->w)) continue;
                        row[x] = ink[c];
                    }
                }
            }
        }
        if (inv->at.w && y >= inv->at.y && y < inv->at.y + inv->at.h) {
            int a = inv->at.x > x1 ? inv->at.x : x1, b = inv->at.x + inv->at.w - 1 < x2 ? inv->at.x + inv->at.w - 1 : x2;
            for (int x = a; x <= b; x++) row[x] = row[x] ? 0 : inv->fill;
        }
        if (veil) for (int x = x1; x <= x2; x++) if (BAYER[y >> 2 & 3][x >> 2 & 3] < veil) row[x] = 0;
    }
}
