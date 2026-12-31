#include "hid_defs.h"
#include <string.h>
#include <ctype.h>
#include <stdlib.h>
#include <stdio.h>

kb_hid_keycode_t kb_hid_char(char ch) {
    unsigned char u = (unsigned char)ch;
    if (u >= 'a' && u <= 'z') return (kb_hid_keycode_t){ 0, (uint8_t)(KB_K_A + (u - 'a')) };
    if (u >= 'A' && u <= 'Z') return (kb_hid_keycode_t){ KB_MOD_SHIFT, (uint8_t)(KB_K_A + (u - 'A')) };
    if (u >= '1' && u <= '9') return (kb_hid_keycode_t){ 0, (uint8_t)(KB_K_1 + (u - '1')) };
    switch (ch) {
        case '0':  return (kb_hid_keycode_t){ 0, KB_K_0 };
        case ' ':  return (kb_hid_keycode_t){ 0, KB_K_SPACE };
        case '\n':
        case '\r': return (kb_hid_keycode_t){ 0, KB_K_ENTER };
        case '\t': return (kb_hid_keycode_t){ 0, KB_K_TAB };
        case '-':  return (kb_hid_keycode_t){ 0, 0x2D };
        case '_':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x2D };
        case '=':  return (kb_hid_keycode_t){ 0, 0x2E };
        case '+':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x2E };
        case '[':  return (kb_hid_keycode_t){ 0, 0x2F };
        case '{':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x2F };
        case ']':  return (kb_hid_keycode_t){ 0, 0x30 };
        case '}':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x30 };
        case '\\': return (kb_hid_keycode_t){ 0, 0x31 };
        case '|':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x31 };
        case ';':  return (kb_hid_keycode_t){ 0, 0x33 };
        case ':':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x33 };
        case '\'': return (kb_hid_keycode_t){ 0, 0x34 };
        case '"':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x34 };
        case '`':  return (kb_hid_keycode_t){ 0, 0x35 };
        case '~':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x35 };
        case ',':  return (kb_hid_keycode_t){ 0, 0x36 };
        case '<':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x36 };
        case '.':  return (kb_hid_keycode_t){ 0, 0x37 };
        case '>':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x37 };
        case '/':  return (kb_hid_keycode_t){ 0, 0x38 };
        case '?':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x38 };
        case '!':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x1E };
        case '@':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x1F };
        case '#':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x20 };
        case '$':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x21 };
        case '%':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x22 };
        case '^':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x23 };
        case '&':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x24 };
        case '*':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x25 };
        case '(':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x26 };
        case ')':  return (kb_hid_keycode_t){ KB_MOD_SHIFT, 0x27 };
        default:   return (kb_hid_keycode_t){ 0, 0 };
    }
}

static int name_to_key(const char *name, uint8_t *mod_extra, uint8_t *key_out) {
    char l[26];
    size_t n = strlen(name);
    if (n == 0 || n >= sizeof(l)) return -2;
    for (size_t i = 0; i < n; ++i) l[i] = (char)tolower((unsigned char)name[i]);
    l[n] = 0;

    struct pair { const char *name; uint16_t key; uint8_t mod; } tab[] = {
        {"space", KB_K_SPACE, 0}, {"enter", KB_K_ENTER, 0}, {"return", KB_K_ENTER, 0},
        {"esc", KB_K_ESC, 0}, {"escape", KB_K_ESC, 0}, {"tab", KB_K_TAB, 0},
        {"backspace", KB_K_BACKSPACE, 0}, {"bksp", KB_K_BACKSPACE, 0}, {"delete", 0x4C, 0}, {"del", 0x4C, 0},
        {"up", KB_K_UP, 0}, {"down", KB_K_DOWN, 0}, {"left", KB_K_LEFT, 0}, {"right", KB_K_RIGHT, 0},
        {"home", KB_K_HOME, 0}, {"end", KB_K_END, 0}, {"pageup", KB_K_PAGEUP, 0}, {"pgup", KB_K_PAGEUP, 0},
        {"pagedown", 0x4E, 0}, {"pgdn", 0x4E, 0}, {"capslock", KB_K_CAPSLOCK, 0}, {"prtscr", KB_K_PRTSCR, 0},
        {"f1", 0x3A, 0}, {"f2", 0x3B, 0}, {"f3", 0x3C, 0}, {"f4", 0x3D, 0}, {"f5", 0x3E, 0}, {"f6", 0x3F, 0},
        {"f7", 0x40, 0}, {"f8", 0x41, 0}, {"f9", 0x42, 0}, {"f10", 0x43, 0}, {"f11", 0x44, 0}, {"f12", 0x45, 0},
    };
    size_t count = sizeof(tab) / sizeof(tab[0]);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(l, tab[i].name) == 0) {
            *mod_extra = tab[i].mod;
            *key_out = (uint8_t)tab[i].key; // Safe: 8-bit HID usage, 0x6A fits <=255? 0x6A=106 yes
            return 0;
        }
    }
    if (n == 1) {
        kb_hid_keycode_t hc = kb_hid_char(l[0]);
        if (hc.key != 0) {
            *mod_extra = hc.mod;
            *key_out = hc.key;
            return 0;
        }
    }
    return -2;
}

static int is_modifier_token(const char *tok, uint8_t *mask) {
    if (!strcmp(tok, "ctrl") || !strcmp(tok, "control")) { *mask = KB_MOD_CTRL; return 1; }
    if (!strcmp(tok, "shift")) { *mask = KB_MOD_SHIFT; return 1; }
    if (!strcmp(tok, "alt") || !strcmp(tok, "opt") || !strcmp(tok, "option")) { *mask = KB_MOD_ALT; return 1; }
    if (!strcmp(tok, "cmd") || !strcmp(tok, "win") || !strcmp(tok, "gui") || !strcmp(tok, "meta") || !strcmp(tok, "super")) {
        *mask = KB_MOD_GUI; return 1;
    }
    return 0;
}

// Parse friendly keyboard combos such as:
//   "cmd+space", "ctrl+cmd+q", "shift+cmd+4", "alt+tab", "a", "f5"
int kb_parse_shortcut(const char *spec, uint8_t *out_mod, uint8_t *out_key) {
    if (!spec || !out_mod || !out_key) return -1;
    if (strncmp(spec, "key:", 4) == 0) {
        // Direct hex form: "key:09:14" -> modifier hex, usage hex
        unsigned m = 0, k = 0;
        if (sscanf(spec + 4, "%x:%x", &m, &k) != 2) return -1;
        if (m > 0xFF || k > 0xFF) return -1;
        *out_mod = (uint8_t)m; *out_key = (uint8_t)k;
        return 0;
    }
    size_t len = strlen(spec);
    if (len == 0 || len >= 96) return -1;

    char work[96];
    memset(work, 0, sizeof(work));
    for (size_t i = 0; i < len; ++i) work[i] = (char)tolower((unsigned char)spec[i]);

    // Strip token prefix "shortcut:" if present
    const char *body = work;
    if (strncmp(body, "short:", 6) == 0) body += 6;
    else if (strncmp(body, "sc:", 3) == 0) body += 3;

    uint8_t mod = 0;
    uint8_t token_max = *out_key;
    (void)token_max;
    // Tokenize by '+' preserving '+' itself as a key when non-separated spec "+" appears
    if (strcmp(body, "+") == 0) {
        kb_hid_keycode_t kc = kb_hid_char('+');
        *out_mod = kc.mod; *out_key = kc.key; return 0;
    }
    uint8_t key = 0;
    int keys_found = 0;
    int within_word = 0;
    int have_last_token = 0;
    char tok[24];
    while (*body) {
        if (*body == '+' && (body[1] != '\0') && (body[1] != '+')) {
            tok[within_word] = 0;
            uint8_t m; uint8_t k, extra;
            if (tok[0] == 0) return -1;
            if (is_modifier_token(tok, &m)) {
                mod |= m;
            } else if (name_to_key(tok, &extra, &k) == 0) {
                if (keys_found >= 1) return -1; // non-modifier multiple keys unsupported
                key = k; mod |= extra; keys_found++;
            } else {
                return -1;
            }
            within_word = 0;
            have_last_token = 1;
            body++;
            continue;
        }
        if (within_word < (int)sizeof(tok) - 1) {
            if (*body == ' ') {
                // add spaces inside single-key args: "cmd+ " not trivial; skip whitespace edges
                body++;
                continue;
            }
            tok[within_word++] = *body;
            have_last_token = 0;
        }
        body++;
    }
    tok[within_word] = 0;
    if (tok[0]) {
        uint8_t m; uint8_t k, extra;
        if (is_modifier_token(tok, &m)) {
            // trailing lone modifier -> press modifier itself
            if (m == KB_MOD_CTRL) key = 0xE0;
            else if (m == KB_MOD_SHIFT) key = 0xE1;
            else if (m == KB_MOD_ALT) key = 0xE2;
            else key = 0xE3;
            mod |= m; keys_found++;
        } else if (name_to_key(tok, &extra, &k) == 0) {
            if (keys_found >= 1) return -1;
            key = k; mod |= extra; keys_found++;
        } else {
            (void)have_last_token;
            return -1;
        }
    }
    *out_mod = mod;
    *out_key = key;
    return key > 0 ? 0 : -1;
}

int kb_parse_consumer(const char *name, uint16_t *out_usage) {
    if (!name || !out_usage) return -1;
    char low[32];
    size_t n = strlen(name);
    if (n == 0 || n >= sizeof(low)) return -1;
    for (size_t i = 0; i < n; ++i) low[i] = (char)tolower((unsigned char)name[i]);
    low[n] = 0;
    if (!strcmp(low, "vol+") || !strcmp(low, "volup") || !strcmp(low, "volume_up")) { *out_usage = KB_CC_VOL_UP; return 0; }
    if (!strcmp(low, "vol-") || !strcmp(low, "voldown") || !strcmp(low, "volume_down")) { *out_usage = KB_CC_VOL_DOWN; return 0; }
    if (!strcmp(low, "play") || !strcmp(low, "playpause")) { *out_usage = KB_CC_PLAY_PAUSE; return 0; }
    if (!strcmp(low, "next")) { *out_usage = KB_CC_NEXT; return 0; }
    if (!strcmp(low, "prev") || !strcmp(low, "previous")) { *out_usage = KB_CC_PREV; return 0; }
    if (!strcmp(low, "stop")) { *out_usage = KB_CC_STOP; return 0; }
    if (!strcmp(low, "mute")) { *out_usage = KB_CC_MUTE; return 0; }
    if (strncmp(low, "0x", 2) == 0 || strncmp(low, "cc:", 3) == 0) {
        const char *p = !strncmp(low, "cc:", 3) ? low + 3 : low + 2;
        unsigned long v = strtoul(p, NULL, 16);
        if (v <= 0xFFFF) { *out_usage = (uint16_t)v; return 0; }
    }
    return -1;
}

uint16_t kb_cc_name_usage(const char *name) {
    uint16_t u = 0;
    return kb_parse_consumer(name, &u) == 0 ? u : 0;
}

const char *kb_cc_name_of(uint16_t usage) {
    switch (usage) {
        case KB_CC_VOL_UP: return "Vol +";
        case KB_CC_VOL_DOWN: return "Vol -";
        case KB_CC_PLAY_PAUSE: return "Play/Pause";
        case KB_CC_NEXT: return "Next Track";
        case KB_CC_PREV: return "Previous Track";
        case KB_CC_MUTE: return "Mute";
        case KB_CC_STOP: return "Stop";
        case KB_CC_BRI_UP: return "Bright +";
        case KB_CC_BRI_DOWN: return "Bright -";
        default: return "Action";
    }
}

bool kb_spec_ok(const char *spec) {
    if (!spec || !spec[0]) return false;
    if (strncmp(spec, "c:", 2) == 0) {
        uint16_t usage = 0;
        return kb_parse_consumer(spec + 2, &usage) == 0;
    }
    if (strncmp(spec, "text:", 5) == 0) {
        for (const char *p = spec + 5; *p; p++) if (kb_hid_char(*p).key == 0) return false;
        return spec[5] != '\0';
    }
    uint8_t mod = 0, key = 0;
    return kb_parse_shortcut(spec, &mod, &key) == 0;
}
