#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "lvgl.h"
#include "fonts/ui_icons.h"
#include "fx.h"

#ifdef __cplusplus
extern "C" {
#endif

// White light on black. Red marks only what is live or needs the owner.
#define C_BG       0x000000
#define C_TEXT     0xFFFFFF
#define C_MUTED    0x9C9C9C
#define C_PANEL2   0x3C3C3C   // tracks and things that are off
#define C_HOT      0xF02814
#define C_INK      0x000000   // text on white or red; the canvas of fx.h shines through it

enum { UI_LANG_EN = 0, UI_LANG_ZH = 1 };
int  ui_lang(void);
void ui_set_lang(int lang);
#define BIG(en, zh) T(en, zh)     // a headline
#define T(en, zh) (ui_lang() == UI_LANG_ZH ? (zh) : (en))
typedef struct { const char *en, *zh; } Tr;
static inline const char *tr(Tr t) { return T(t.en, t.zh); }

enum { F_XS = 0, F_S, F_M, F_L, F_LB, F_XL, F_2XL, F_3XL, F_COUNT };   // 12, 16, 16, 24, 24 bold, 36 bold, numbers: 44, 66
enum { AL_LEFT = 0, AL_CENTER, AL_RIGHT };

enum {
    IK_OPEN = 1,       // opens page `arg` with context `arg2`
    IK_ACTION = 2,     // runs action code `arg` with `arg2`, stays on the list
};

typedef struct {
    char label[42];
    char right[24];
    const char *icon;
    bool hot;          // needs the owner: drawn in red
    uint32_t key;      // non-zero: the cursor follows this row when a live list reorders
    uint8_t kind;
    int arg;
    int arg2;
} MItem;

enum {
    PG_HOME = 1,
    PG_KEYS = 2,
    PG_TOTP_MENU = 3,
    PG_VAULT_MENU = 4,
    PG_MACRO_MENU = 5,
    PG_HTTP_MENU = 6,
    PG_REMOTES = 7,
    PG_WIFI_MENU = 8,
    PG_WOL_MENU = 9,
    PG_BLE_MENU = 10,
    PG_LAB_MENU = 11,
    PG_GAMES_MENU = 12,
    PG_SETTINGS = 13,
    PG_WIFI_SCAN = 14,
    PG_MAC_BRIDGE = 15,
    PG_AGENTS = 16,
    PG_TODAY = 17,
    PG_EXTRAS = 18,
    PG_HOME_PAGES = 19,
    PG_MENU_LAST = 19,

    PG_TOTP_LIVE = 30,
    PG_VAULT_LIVE = 31,
    PG_MEDIA_REMOTE = 32,
    PG_PRES_REMOTE = 33,
    PG_MOUSE_REMOTE = 34,
    PG_RF_CHART = 35,
    PG_BLE_TRACKER = 36,
    PG_TIMERS = 37,
    PG_BRIGHT_SLIDER = 38,
    PG_SCOREBOARD = 39,
    PG_KEY_GEN = 40,
    PG_SNAKE = 41,
    PG_FLAPPY = 42,
    PG_TORCH = 43,
    PG_SYNTH = 44,
    PG_MORSE_VIEW = 45,
    PG_MIC_VIEW = 46,
    PG_INFO_CARD = 48,
    PG_TIMEZONE = 49,
    PG_CONFIRM = 50,
    PG_PHONE_SETUP = 51,     // QR code of the setup hotspot
    PG_AGENT = 52,           // arg: agent_key()
    PG_ALERT = 53,
    PG_TALK = 54,            // arg: TALK_ flags
    PG_PASS = 55,
    PG_SPEED = 56,
    PG_WIFI_SHARE = 57,
    PG_CLIP = 58,
    PG_MAC_STATS = 59,
    PG_ALARM = 60,
    PG_WAKE = 61,            // the alarm rings, or the sun rises before it
    PG_GUARD = 62,
    PG_VITALS = 63,
    PG_SSH_KEY = 64,
    PG_SSH_ASK = 65,
    PG_SONAR = 66,
    PG_MARKET = 67,          // arg: 1 = the watchlist first
    PG_AIR = 68,
};

// PG_HOME starts with full-screen faces, the ones the owner wants in the order they were turned on; the menu rows follow.
enum { FACE_AGENTS, FACE_TODAY, FACE_PASS, FACE_INVEST, FACE_MARKETS, FACE_MAC, FACE_KINDS, FACE_NONE = -1 };
enum { TALK_NOTE = 1, TALK_HELD = 2, TALK_ASK = 4, TALK_MORE = 8, TALK_REPLY = 16 };   // MORE: it works on something already; REPLY: to the session on the page before
enum { ALERTS_ALL, ALERTS_ASKS, ALERTS_OFF };

enum {
    CF_CLEAR_BONDS = 1,
    CF_DEEP_SLEEP = 2,
    CF_BOOT_STOCK = 3,
    CF_REBOOT_DEVICE = 4,
    CF_FORGET_WIFI = 5,
    CF_FORGET_SSH = 6,
};

enum { UI_MAX_ITEMS = 32 };

typedef struct {
    int page;
    int param;
    int sel;
    int back[16];
    int back_param[16];
    int back_sel[16];
    int back_top;

    MItem items[UI_MAX_ITEMS];
    int item_count;

    bool dirty;
    uint32_t last_activity_ms;
    uint32_t wake_ignore_until_ms;

    char toast[100];
    bool toast_warn;
    uint32_t toast_until;
} UiState;

extern UiState g_ui;     // owned by the main task

// ---------- ui_main.c ----------
void ui_handle_action(int kind, int btn);   // kind = KB_ACT_TAP or KB_ACT_LONG
void ui_tick(uint32_t now_ms);
void ui_open_page(int page, int param);
void ui_open_from_item(int page, int param);  // pushes history
void ui_go_home(void);
void ui_go_back(void);
void ui_toast(const char *msg, bool is_warning, uint32_t now_ms);
void ui_recount_items(void);
const char *ui_no_computer(void);                 // why keys cannot be sent right now
void ui_wake(void);
void ui_start_dark(void);                 // the alarm woke the badge at night: no light and no alerts until a press or the sunrise
bool ui_is_dark(void);
bool ui_is_dimmed(void);

// ---------- ui_catalog.c ----------
void catalog_fill(int page, MItem out[UI_MAX_ITEMS], int *out_count);
void menu_run_action(int code, int arg2);
int  home_faces(void);                            // how many
int  home_face(int row);                          // FACE_NONE for a row of the menu
int  home_pages(void);                            // packed like store_home()
void home_set_pages(int packed);
const char *help_card_body(int doc_id);
const char *help_card_title(int doc_id);
#define DOC_PAIRING       1
#define DOC_WIFI_SETUP    2
#define DOC_VAULT_TOTP    3
#define DOC_HTTP_WOL      4
#define DOC_HARDWARE      6
#define DOC_USB_RECOVERY  7
#define DOC_MACROS        8
#define DOC_HUB           9
#define DOC_PASS          10
#define DOC_PORTAL_LIVE   20

// ---------- ui_font.c ----------
const lv_font_t *ui_font(int size);
const lv_font_t *ui_icon_font(int px);
int  ui_icon_rows(const char *icon, uint32_t rows[24], int *w);   // the 20 px icon as bits, returns its height
uint32_t ui_utf8_next(const char **p);                    // 0 at the end; invalid bytes come back as '?'
size_t ui_utf8_copy(char *dst, size_t cap, const char *src);  // never splits a character; control bytes become spaces
int  ui_text_width(const char *txt, int font);
int  ui_head_font(const char *txt, int max_w);   // the largest headline size that fits
size_t ui_line_break(const char *txt, int font, int max_w);   // bytes that fit on the first line

// ---------- ui_kit.c: immediate-mode canvas ----------
// Every frame is: if (!ui_begin(title)) return; ...draw calls...; ui_end();
// ui_end() compares the frame with the one on screen and repaints only what changed.
void ui_init_shell(void);
void ui_boot_screen(void);                                // moves by itself until ui_boot_done()
void ui_boot_done(void);
void ui_compose(int x1, int y1, int x2, int y2, uint8_t *px, size_t stride);   // the display calls this for every part it sends
void ui_base_screen_root(lv_obj_t **root_out);
void ui_qr_plate(int x, int y, int size);                 // the white paper a code needs around it
void ui_qr_show(const char *data, int x, int y, int size);
void ui_qr_hide(void);

bool ui_begin(const char *title);
void ui_title(const char *title);                         // the header alone
bool ui_begin_bare(void);                                 // no header, no legend
void ui_end(void);
void ui_dissolve(void);                                   // the next page comes out of the dark in a few steps
bool ui_moving(void);                                     // something short is still running: draw again soon
void ui_fx(int y0, int y1);                               // clears the canvas of fx.h and shows it between these rows of the screen
void ui_select(int x, int y, int w, int h, uint32_t fill);   // turns this part around: black on `fill`. One in a frame
int  ui_glide(int *pos, int target);                      // moves on by one step; returns the new place
void ui_head(const char *txt, int x, int cy, int max_w, uint32_t color);   // the headline of a page; types itself when it changes
void ui_head_mid(const char *txt, int cy, int max_w, uint32_t color);
const char *ui_caps(const char *txt);                     // for our own words, never for names
void ui_rect(int x, int y, int w, int h, uint32_t color, int radius);
void ui_panel(int x, int y, int w, int h);                // black box with a white frame
void ui_box(int x, int y, int w, int h, uint32_t fill);   // the same, filled
void ui_ring(int x, int y, int w, int h, uint32_t color, int radius, int border);
void ui_text(const char *txt, int x, int y, int w, int align, uint32_t color, int font);   // one line, ends in "..." when too long
void ui_text_mid(const char *txt, int cx, int cy, int max_w, uint32_t color, int font);    // centred on a point
int  ui_text_wrap(const char *txt, int x, int y, int w, int max_lines, int align, uint32_t color, int font); // returns the height used
void ui_text_marquee(const char *txt, int x, int y, int w, uint32_t color, int font, uint32_t since_ms, uint32_t now_ms);
void ui_icon(const char *icon, int cx, int cy, int px, uint32_t color);  // px: 14, 22 or 36
void ui_chip(const char *txt, int x, int y, int w, int h, uint32_t bg, uint32_t fg, int font);
void ui_bar(int x, int y, int w, int h, int permille, uint32_t color);
void ui_legend_tap(const char *up, const char *ok, const char *down);
void ui_legend_hold(const char *up, const char *down);    // hold OK is always Back
void ui_legend_held(const char *up, const char *ok, const char *down, bool bright);     // except where it speaks
void ui_legend_list(void);
void ui_legend_row(const char *move, const char *ok);     // the same line with other words
void ui_floor(int y);                                     // messages appear above this line

#define UI_BODY_TOP   50
#define UI_BODY_BOT   262   // above the two-line legend

#ifdef __cplusplus
}
#endif
