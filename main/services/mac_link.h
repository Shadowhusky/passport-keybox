#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "ssh_ask.h"

#ifdef __cplusplus
extern "C" {
#endif

// The badge's connection to `keybox hub` on the Mac, over USB or Wi-Fi. See docs/link-protocol.md.
// Everything here may be called from any task; readers get copies.

enum { LINK_NONE, LINK_WIFI, LINK_USB };
enum { AGENT_ASK, AGENT_WORK, AGENT_LIMIT, AGENT_DONE, AGENT_IDLE, AGENT_STATES };   // most urgent first
enum { SPEED_NONE, SPEED_RUN, SPEED_DONE, SPEED_FAIL };
enum { LINK_MAX_AGENTS = 8, LINK_MAX_EVENTS = 4 };

typedef struct {
    char id[10], name[64];
    uint8_t state, busy;     // busy: 0..9, how much it wrote in the last second
    bool codex;              // of Codex, not of Claude Code
    uint32_t at;             // epoch seconds: start of the state; for AGENT_LIMIT the end of it
} link_agent_t;

typedef struct { uint32_t at, end; char name[64], where[40]; } link_event_t;

typedef struct {
    bool calendar, denied;
    int count;
    link_event_t event[LINK_MAX_EVENTS];
    bool weather;
    int temp, high, low, code;
    uint32_t rain;           // epoch seconds, 0 = none in the next hours
    bool placed;
    int lat, lon;            // where the weather is, whole degrees
} link_today_t;

typedef struct { link_agent_t who; uint32_t secs; bool note; char text[204]; } link_alert_t;     // note: the owner asked to be told
enum { REPLY_NONE, REPLY_SAY, REPLY_PICK, REPLY_MAY };    // how the badge can answer a session: with words, one of its options, yes or no
enum { LINK_MAX_OPTIONS = 4 };
typedef struct {
    link_agent_t who;
    char ask[164], text[648];    // REPLY_MAY: what for, and all that would run
    int n, reply, options;       // n: number of the question
    bool too_long;               // it wants a yes or no, but does not fit the screen
    char option[LINK_MAX_OPTIONS][60];
    char folder[36], step[8], on[64];   // at work: the kind of its last step, and on what
    int steps;                   // how many it has taken for this request
    bool can_read, can_show, can_stop;
} link_detail_t;
typedef struct { uint8_t state; float down, up; int ms, mb; } link_speed_t;     // Mbit/s
typedef struct { bool ok; char err[8], text[332]; } link_clip_t;
typedef struct { int cpu, mem, disk, count; struct { char name[32]; float cpu; } top[3]; } link_stats_t;   // percent of the whole Mac; free GB
enum { MARKET_UNKNOWN, MARKET_OK, MARKET_OLD, MARKET_NO_KEY, MARKET_REFUSED, MARKET_EMPTY };
enum { MARKET_ROWS = 40, MARKET_SPARK = 20, MARKET_LINE = 96 };
typedef struct {
    int tab, state, count, change;                    // tab: 0 the holdings, 1 the watchlist; change: 1/100 percent
    bool has;                                         // there are prices to show, maybe those of `at`
    char at[6], sum[24], gain[20];
} link_market_t;
typedef struct {
    uint32_t key, moved_ms;                           // when the price last changed, in ms since the start
    char name[46], note[16], price[20];
    int change;
    int8_t moved;                                     // -1 fell, 1 rose
    bool closed;
    uint8_t points, spark[MARKET_SPARK];
} link_quote_t;
typedef struct {
    uint32_t key;
    char name[46], price[20], gain[20], fact[3][20], from[6], to[6];
    int change, mark;                                 // mark: where the price it is compared with lies in the line, 0..100, -1 = outside
    bool closed;
    uint8_t points, line[MARKET_LINE];
} link_quote1_t;
typedef struct {
    bool ok;
    char how[8], text[608];      // not ok: `how` is the reason
    char heard[164], cmd[240];   // the assistant: what it understood, the command it asks about
    int n, page, param;          // number of its question; the page to open, -1 = none
    int steps;                   // how many it has taken so far, 0 = not told
} link_said_t;
enum { LINK_EYE_BYTES = 720 };
typedef struct { int w, h, x, y; uint32_t picture; } link_eye_t;   // x, y: where it points, -1 = nowhere; picture: grows with every new one
typedef struct {
    int n;                       // 0 = nothing to sign, or no longer
    ssh_ask_t ask;               // read from the signed bytes
    uint8_t hash[32];
    char host[48], by[28];       // the hub's word: where it goes, and which program asks
} link_sign_t;
typedef struct {
    int n, i, bl, vol, alerts, say, home, dim, hide;    // settings: -1 = leave it as it is
    char what[8], kind[8], lang[4], spec[48], words[204];
} link_order_t;                                         // the assistant wants something of the badge

void link_init(void);
void link_note_usb(void);                         // a ping arrived over USB
struct cJSON;
void link_usb_message(const struct cJSON *msg);
int  link_kind(void);
bool link_paired(void);                           // the badge knows a Mac to look for
void link_forget_pairing_cache(void);             // the saved token changed

int  link_agents(link_agent_t out[LINK_MAX_AGENTS], int count[AGENT_STATES]);
bool link_today(link_today_t *out);
uint32_t link_alert(link_alert_t *out);           // these return a number that grows with every message
uint32_t link_details(void);
bool link_detail(const char *id, link_detail_t *out);   // false when the newest one is of another session
uint32_t link_said(link_said_t *out);
uint32_t link_eye(link_eye_t *out);               // what the assistant sees of the Mac's screen
bool link_eye_row(int y, uint8_t row[15]);        // 1 bit per pixel, most significant first, 1 = white
void link_eye_forget(void);

bool link_ask_detail(const char *id, bool peek);  // peek: a look from the list, it does not count as read
void link_detail_done(void);                      // nobody looks at a session any more
enum { ACT_READ, ACT_SHOW, ACT_STOP };
bool link_act(const char *id, int act);           // read its words aloud, bring its window to the front, end it. link_replied() tells
bool link_can_act(void);                          // this hub knows peek and act
enum { TALK_TO_TYPE, TALK_TO_NOTE, TALK_TO_ASK, TALK_TO_REPLY };
bool link_talk_start(int purpose, int question, bool say);   // the question only for TALK_TO_REPLY; say: the answer aloud
bool link_reply(int question, int choice);        // an option, or 1 = yes and 0 = no
bool link_reply_spoken(int question);             // what was just said
bool link_reply_words(int question, const char *words);   // words of our own, without quotes in them
uint32_t link_replied(bool *ok);                  // whether the last choice reached the session
bool link_can_ask(void);                          // the hub has a key for the assistant
bool link_may(int question, bool ok, bool shown);   // not shown: the command does not fit the screen
uint32_t link_order(link_order_t *out);
bool link_answer(int order, bool ok, const char *err, struct cJSON *names);   // frees `names`
uint32_t link_sign(link_sign_t *out);             // a computer wants something signed
bool link_signed(int n, const uint8_t sig[64]);   // NULL = no
bool link_tell_key(void);                         // the key is new, or gone
bool link_tell_guard(const char *what);           // "on", "off", "move", "noise"
void link_talk_audio(const int16_t *pcm, int samples);   // audio task only
bool link_talk_stop(bool drop);
int  link_voice_take(int16_t *pcm, int want);     // audio task only: 0 = none yet, -1 = over
void link_voice_stop(void);                       // no word more, now or later
bool link_mac_action(const char *action);
uint32_t link_did(bool *ok);                       // whether the last action worked
bool link_tool(const char *tool);                  // "speed", "stop", "clip", "stats"
uint32_t link_speed(link_speed_t *out);
uint32_t link_clip(link_clip_t *out);
void link_clip_forget(void);
uint32_t link_stats(link_stats_t *out);
void link_market_open(void);                       // starts empty; the rows take memory until close
void link_market_close(void);
bool link_market_ask(int tab, uint32_t key);      // key: the quote to tell all about, 0 = none
uint32_t link_market(link_market_t *out);
bool link_quote(int row, link_quote_t *out);
int  link_quote_row(uint32_t key);                // -1 = no longer there
bool link_quote1(link_quote1_t *out);
bool link_can_type(void);                         // this Mac lets the hub press keys
int  link_send_hid(const char *line);             // 0 = queued

#ifdef __cplusplus
}
#endif
