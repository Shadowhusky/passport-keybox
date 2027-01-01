#include "audio_kit.h"
#include "mac_link.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"

#include "bsp_audio.h"
#include "sonar.h"
#include "store.h"

#define SAMPLE_RATE_HZ          16000u
#define PCM_CHUNK_SAMPLES       240u
#define MIC_FRAME_SAMPLES       128u
#define SAY_GIVE_UP_MS          5000u
#define SONAR_VOLUME            90
#define TONE_QUEUE_CAP          32u
#define MORSE_TEXT_CAP          192u
#define MORSE_TONE_HZ           740u
#define TONE_AMPLITUDE          11000
#define TONE_MIN_HZ             40
#define TONE_MAX_HZ             7500
#define TONE_MAX_MS             10000
#define MORSE_MIN_WPM           5
#define MORSE_MAX_WPM           50
#define MIC_CLOSE_WAIT_MS       950
#define WORKER_STACK_BYTES      6144
#define WORKER_PRIORITY         5
#define TWO_PI_F                6.28318530717958647692f

typedef enum {
    PLAY_OK = 0,
    PLAY_ABORT = 1,
    PLAY_IO_ERROR = 2,
} play_result_t;

typedef struct {
    uint16_t freq;
    uint16_t ms;
} tone_step_t;

static const char *TAG = "audio_kit";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_worker_task;
static bool s_ready;
static bool s_starting;

// The following fields are serialized by s_mux (tiny, bounded critical sections).
static tone_step_t s_queue[TONE_QUEUE_CAP];
static uint32_t s_q_head, s_q_tail, s_q_count;
static uint32_t s_cancel_gen = 1, s_next_session = 1, s_active_morse_id;
static uint32_t s_mic_session_seq, s_mic_stopped_seq, s_mic_read_errors;
static char s_morse_text[MORSE_TEXT_CAP];
static uint16_t s_morse_len, s_morse_cur;
static uint32_t s_morse_unit_ms;
static char s_morse_char;
static volatile bool s_mic_req, s_mic_running, s_voice_active;
static volatile bool s_say_req;
static volatile bool s_sonar_req, s_sonar_busy;
static volatile int s_sonar_hz;
static sonar_t *s_sonar;
static uint8_t s_level[SPEC_BANDS];
static uint32_t s_noise[8];

static int16_t s_sine[257];
static spectrum_t s_spectrum;                 // worker only

static void audio_worker_task(void *arg);

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static const tone_step_t k_chime_click[] = { {1500, 20} };
static const tone_step_t k_chime_ok[] = {
    {880, 65}, {0, 12}, {1318, 110},
};
static const tone_step_t k_chime_error[] = {
    {330, 95}, {0, 25}, {233, 150},
};
static const tone_step_t k_chime_happy[] = {
    {523, 75}, {0, 12}, {659, 75}, {0, 12}, {784, 80}, {0, 12}, {1047, 175},
};
static const tone_step_t k_chime_alarm[] = {
    {1760, 85}, {0, 25}, {1320, 85}, {0, 25}, {1760, 85}, {0, 25}, {1320, 110},
};
static const tone_step_t k_chime_boot[] = {
    {523, 80}, {0, 14}, {659, 80}, {0, 14}, {784, 85}, {0, 14},
    {659, 65}, {0, 10}, {1047, 210},
};

typedef struct {
    char ch;
    const char *code;
} morse_entry_t;

static const morse_entry_t k_morse_table[] = {
    {'A', ".-"}, {'B', "-..."}, {'C', "-.-."}, {'D', "-.."},
    {'E', "."}, {'F', "..-."}, {'G', "--."}, {'H', "...."},
    {'I', ".."}, {'J', ".---"}, {'K', "-.-"}, {'L', ".-.."},
    {'M', "--"}, {'N', "-."}, {'O', "---"}, {'P', ".--."},
    {'Q', "--.-"}, {'R', ".-."}, {'S', "..."}, {'T', "-"},
    {'U', "..-"}, {'V', "...-"}, {'W', ".--"}, {'X', "-..-"},
    {'Y', "-.--"}, {'Z', "--.."},
    {'0', "-----"}, {'1', ".----"}, {'2', "..---"}, {'3', "...--"},
    {'4', "....-"}, {'5', "....."}, {'6', "-...."}, {'7', "--..."},
    {'8', "---.."}, {'9', "----."},
    {'.', ".-.-.-"}, {',', "--..--"}, {'?', "..--.."}, {'\'', ".----."},
    {'!', "-.-.--"}, {'/', "-..-."}, {'(', "-.--."}, {')', "-.--.-"},
    {'&', ".-..."}, {':', "---..."}, {';', "-.-.-."}, {'=', "-...-"},
    {'+', ".-.-."}, {'-', "-....-"}, {'_', "..--.-"}, {'"', ".-..-."}, {'@', ".--.-."},
};

static void tables_init_once(void) {
    for (unsigned i = 0; i <= 256; i++) {
        s_sine[i] = (int16_t)(sinf(TWO_PI_F * (float)i / 256.0f) * 32767.0f);
    }
}

static const char *morse_pattern(char c) {
    for (size_t i = 0; i < ARRAY_LEN(k_morse_table); i++) {
        if (k_morse_table[i].ch == c) return k_morse_table[i].code;
    }
    return NULL;
}

static size_t morse_sanitize(char *out, const char *src) {
    size_t n = 0;
    if (!src) return 0;
    for (size_t i = 0; src[i] != '\0' && n < MORSE_TEXT_CAP - 1; i++) {
        unsigned char uc = (unsigned char)src[i];
        if (uc > 128u) continue; // Drop bytes outside the <=128 ASCII limit.
        if (uc == ' ' || (uc >= 1u && uc <= 13u) || uc == 127u || uc == 128u) {
            if (n > 0 && out[n - 1] != ' ') out[n++] = ' ';
            continue;
        }
        char c = (char)uc;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (morse_pattern(c)) {
            out[n++] = c;
        } else if (n > 0 && out[n - 1] != ' ') {
            out[n++] = ' '; // Unsupported punctuation becomes a word boundary.
        }
    }
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
    return n;
}

static bool chime_script(int kind, const tone_step_t **script, size_t *count) {
    switch (kind) {
    case 0: *script = k_chime_click; *count = ARRAY_LEN(k_chime_click); return true;
    case 1: *script = k_chime_ok; *count = ARRAY_LEN(k_chime_ok); return true;
    case 2: *script = k_chime_error; *count = ARRAY_LEN(k_chime_error); return true;
    case 3: *script = k_chime_happy; *count = ARRAY_LEN(k_chime_happy); return true;
    case 4: *script = k_chime_alarm; *count = ARRAY_LEN(k_chime_alarm); return true;
    case 5: *script = k_chime_boot; *count = ARRAY_LEN(k_chime_boot); return true;
    default: return false;
    }
}

// Caller holds s_mux.
static void queue_push_locked(tone_step_t step) {
    s_queue[s_q_tail] = step;
    s_q_tail = (s_q_tail + 1u) % TONE_QUEUE_CAP;
    s_q_count++;
}

// Caller holds s_mux.
static void cancel_all_playback_locked(void) {
    s_q_head = s_q_tail = s_q_count = 0;
    s_cancel_gen++;
    if (s_cancel_gen == 0) s_cancel_gen = 1;
    s_active_morse_id = 0;
}

static void worker_wake(void) {
    TaskHandle_t task = s_worker_task;
    if (task) xTaskNotifyGive(task);
}

void audio_kit_init(void) {
    taskENTER_CRITICAL(&s_mux);
    if (s_ready || s_starting) {
        taskEXIT_CRITICAL(&s_mux);
        return;
    }
    s_starting = true;
    taskEXIT_CRITICAL(&s_mux);

    tables_init_once();
    TaskHandle_t created = NULL;
    BaseType_t ok = xTaskCreate(audio_worker_task, "audio_kit", WORKER_STACK_BYTES,
                                NULL, WORKER_PRIORITY, &created);
    taskENTER_CRITICAL(&s_mux);
    s_worker_task = (ok == pdPASS) ? created : NULL;
    s_ready = (ok == pdPASS);
    s_starting = false;
    taskEXIT_CRITICAL(&s_mux);
    if (ok != pdPASS) ESP_LOGE(TAG, "audio worker allocation failed");
}

int audio_kit_beep(int freq_hz, int duration_ms) {
    if (freq_hz < TONE_MIN_HZ || freq_hz > TONE_MAX_HZ ||
        duration_ms < 1 || duration_ms > TONE_MAX_MS) {
        return 0;
    }
    tone_step_t step = { (uint16_t)freq_hz, (uint16_t)duration_ms };
    int queued = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_q_count < TONE_QUEUE_CAP) {
        queue_push_locked(step);
        queued = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (queued) worker_wake();
    return queued;
}

int audio_kit_chime(int kind) {
    const tone_step_t *script = NULL;
    size_t count = 0;
    if (!chime_script(kind, &script, &count) || count > TONE_QUEUE_CAP) return 0;

    int queued = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_q_count <= TONE_QUEUE_CAP - count) {
        for (size_t i = 0; i < count; i++) queue_push_locked(script[i]);
        queued = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (queued) worker_wake();
    return queued;
}

int audio_kit_morse_start(const char *text, int wpm) {
    char clean[MORSE_TEXT_CAP];
    size_t len = morse_sanitize(clean, text);
    if (len == 0) return 0;
    if (wpm < MORSE_MIN_WPM) wpm = MORSE_MIN_WPM;
    if (wpm > MORSE_MAX_WPM) wpm = MORSE_MAX_WPM;
    uint32_t unit_ms = (1200u + (uint32_t)wpm / 2u) / (uint32_t)wpm;

    int started = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_ready && !s_mic_req && !s_mic_running && !s_voice_active &&
        s_q_count == 0 && s_active_morse_id == 0) {
        memcpy(s_morse_text, clean, len + 1);
        s_morse_len = (uint16_t)len;
        s_morse_cur = 1;
        s_morse_unit_ms = unit_ms;
        s_morse_char = clean[0];
        s_next_session++;
        if (s_next_session == 0) s_next_session = 1;
        s_active_morse_id = s_next_session;
        started = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (started) worker_wake();
    return started;
}

void audio_kit_morse_stop(void) {
    taskENTER_CRITICAL(&s_mux);
    cancel_all_playback_locked();
    s_morse_len = 0;
    s_morse_cur = 0;
    taskEXIT_CRITICAL(&s_mux);
    worker_wake();
}

bool audio_kit_is_busy(void) {
    bool busy;
    taskENTER_CRITICAL(&s_mux);
    busy = !s_mic_req && !s_mic_running &&
           (s_voice_active || s_q_count > 0 || s_active_morse_id != 0);
    taskEXIT_CRITICAL(&s_mux);
    return busy;
}

int audio_kit_morse_progress(char *buf_out, size_t cap) {
    if (!buf_out || cap == 0) return 0;
    uint16_t cur = 0, total = 0;
    char current = '?';
    bool active;
    taskENTER_CRITICAL(&s_mux);
    active = s_active_morse_id != 0 && s_morse_len > 0;
    cur = s_morse_cur;
    total = s_morse_len;
    current = s_morse_char;
    taskEXIT_CRITICAL(&s_mux);
    if (!active) { buf_out[0] = '\0'; return 0; }

    char text[40];
    snprintf(text, sizeof(text), "Morse %u/%u %c",
             (unsigned)cur, (unsigned)total, current);
    size_t len = strlen(text);
    if (len >= cap) len = cap - 1;
    memcpy(buf_out, text, len);
    buf_out[len] = '\0';
    return (int)len;
}

void audio_kit_mic_open(void) {
    int changed = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_ready && !s_mic_req) {
        cancel_all_playback_locked();
        s_mic_req = true;
        s_mic_session_seq++;
        if (s_mic_session_seq == 0) s_mic_session_seq = 1;
        memset(s_level, 0, sizeof(s_level));
        changed = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (changed) worker_wake();
}

void audio_kit_mic_close(void) {
    TickType_t started = xTaskGetTickCount();
    uint32_t target;
    taskENTER_CRITICAL(&s_mux);
    s_mic_req = false;
    target = s_mic_session_seq;
    taskEXIT_CRITICAL(&s_mux);

    for (;;) {
        bool done;
        taskENTER_CRITICAL(&s_mux);
        done = s_mic_stopped_seq >= target;
        taskEXIT_CRITICAL(&s_mux);
        TickType_t now = xTaskGetTickCount();
        uint32_t elapsed_ms = (uint32_t)(now - started) * portTICK_PERIOD_MS;
        if (done || elapsed_ms >= MIC_CLOSE_WAIT_MS) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool audio_kit_mic_running(void) {
    bool running;
    taskENTER_CRITICAL(&s_mux);
    running = s_mic_running;
    taskEXIT_CRITICAL(&s_mux);
    return running;
}

void audio_kit_spectrum(uint8_t out[SPEC_BANDS]) {
    taskENTER_CRITICAL(&s_mux);
    memcpy(out, s_level, sizeof(s_level));
    taskEXIT_CRITICAL(&s_mux);
}

void audio_kit_say(void) {
    s_say_req = true;
    worker_wake();
}

void audio_kit_say_stop(void) { s_say_req = false; }
bool audio_kit_saying(void) { return s_say_req; }

void audio_kit_sonar_start(sonar_t *sonar) {
    if (s_sonar_req || s_sonar_busy) return;
    s_sonar = sonar;
    s_sonar_hz = 0;
    s_sonar_req = true;
    worker_wake();
}

void audio_kit_sonar_tone(int hz) { s_sonar_hz = hz; }

bool audio_kit_sonar_stop(void) {
    bool busy = true;
    taskENTER_CRITICAL(&s_mux);
    s_sonar_req = false;
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < 200 && (busy = s_sonar_busy); i++) vTaskDelay(pdMS_TO_TICKS(10));
    return !busy;
}

static bool play_aborted(uint32_t gen, uint32_t morse_id) {
    bool stop;
    taskENTER_CRITICAL(&s_mux);
    stop = (s_cancel_gen != gen) || s_mic_req ||
           (morse_id != 0 && s_active_morse_id != morse_id);
    taskEXIT_CRITICAL(&s_mux);
    return stop;
}

// WORKER TASK ONLY; callers guarantee all previous PCM loops have returned.
static bool worker_codec_open_at(uint32_t hz) {
    esp_err_t e = bsp_audio_init();
    if (e == ESP_OK) e = bsp_audio_wake(); // Idempotent; wakes when s_sleeping.
    if (e == ESP_OK) e = bsp_audio_set_format(hz, 16, 1);
    if (e != ESP_OK) {
        (void)bsp_audio_sleep();
        ESP_LOGW(TAG, "codec open failed: %s", esp_err_to_name(e));
        return false;
    }
    return true;
}

static bool worker_codec_open(bool microphone) {
    if (!worker_codec_open_at(SAMPLE_RATE_HZ)) return false;
    if (!microphone) {
        int vol = store_volume();
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        bsp_audio_set_volume((uint8_t)vol);
    }
    return true;
}

static int32_t sine_lookup(uint32_t phase) {
    unsigned index = phase >> 24;
    int32_t frac = (int32_t)((phase >> 8) & 0xFFFFu);
    int32_t a = s_sine[index];
    int32_t delta = (int32_t)s_sine[index + 1] - a;
    return a + (delta * frac) / 65536;
}

// WORKER TASK ONLY: one silent PCM run, checking cooperative cancel <=15 ms.
static play_result_t play_silence_ms(uint32_t duration_ms, uint32_t gen,
                                     uint32_t morse_id) {
    int16_t pcm[PCM_CHUNK_SAMPLES];
    uint64_t samples64 = ((uint64_t)duration_ms * SAMPLE_RATE_HZ) / 1000ULL;
    size_t remaining = (size_t)samples64;
    memset(pcm, 0, sizeof(pcm));
    while (remaining > 0) {
        if (play_aborted(gen, morse_id)) return PLAY_ABORT;
        size_t n = remaining > PCM_CHUNK_SAMPLES ? PCM_CHUNK_SAMPLES : remaining;
        if (bsp_audio_write(pcm, n * sizeof(pcm[0])) != ESP_OK) return PLAY_IO_ERROR;
        remaining -= n;
    }
    return PLAY_OK;
}

// WORKER TASK ONLY: bounded 4 ms attack/release avoids start/stop clicks.
static play_result_t play_tone_ms(int freq_hz, uint32_t duration_ms,
                                  uint32_t gen, uint32_t morse_id) {
    int16_t pcm[PCM_CHUNK_SAMPLES];
    size_t total = (size_t)(((uint64_t)duration_ms * SAMPLE_RATE_HZ) / 1000ULL);
    if (total == 0) return PLAY_OK;
    uint32_t fade = (uint32_t)total / 8u;
    if (fade > 64u) fade = 64u; // 4 ms at 16 kHz.
    uint32_t phase = 0;
    uint32_t phase_inc = (uint32_t)(((uint64_t)freq_hz * 4294967296ULL +
                                     SAMPLE_RATE_HZ / 2u) / SAMPLE_RATE_HZ);
    size_t produced = 0, remaining = total;

    while (remaining > 0) {
        if (play_aborted(gen, morse_id)) return PLAY_ABORT;
        size_t n = remaining > PCM_CHUNK_SAMPLES ? PCM_CHUNK_SAMPLES : remaining;
        for (size_t i = 0; i < n; i++) {
            size_t pos = produced + i;
            int32_t env = 4096;
            if (fade > 0 && pos < fade)
                env = (int32_t)((pos + 1u) * 4096u / (fade + 1u));
            size_t left = total - pos;
            if (fade > 0 && left < fade) {
                int32_t rel = (int32_t)(left * 4096u / (fade + 1u));
                if (rel < env) env = rel;
            }
            phase += phase_inc;
            int32_t sample = (sine_lookup(phase) * env) >> 12;
            pcm[i] = (int16_t)((sample * TONE_AMPLITUDE) / 32768);
        }
        if (bsp_audio_write(pcm, n * sizeof(pcm[0])) != ESP_OK) return PLAY_IO_ERROR;
        produced += n;
        remaining -= n;
    }
    return PLAY_OK;
}

// WORKER TASK ONLY.
static void morse_publish_cursor(uint32_t id, uint16_t pos, char ch) {
    taskENTER_CRITICAL(&s_mux);
    if (s_active_morse_id == id && pos > 0) {
        s_morse_cur = pos;
        s_morse_char = ch;
    }
    taskEXIT_CRITICAL(&s_mux);
}

// WORKER TASK ONLY: ITU timing — intra gap 1, char gap 3, word gap 7 units.
static play_result_t worker_run_morse(uint32_t gen, uint32_t id,
                                      uint16_t len, uint32_t unit_ms) {
    size_t pos = 0, sym = 0;
    play_result_t result = PLAY_OK;
    while (pos < len) {
        if (play_aborted(gen, id)) return PLAY_ABORT;
        char ch = s_morse_text[pos];
        if (ch == ' ') {
            size_t next = pos + 1;
            while (next < len && s_morse_text[next] == ' ') next++;
            pos = next;
            sym = 0;
            if (pos >= len) break;
            result = play_silence_ms(unit_ms * 7u, gen, id);
        } else {
            const char *code = morse_pattern(ch);
            if (!code) { pos++; sym = 0; continue; }
            morse_publish_cursor(id, (uint16_t)(pos + 1u), ch);
            uint32_t units = code[sym] == '.' ? 1u : 3u;
            result = play_tone_ms(MORSE_TONE_HZ, unit_ms * units, gen, id);
            if (result != PLAY_OK) return result;
            sym++;
            if (code[sym]) {
                result = play_silence_ms(unit_ms, gen, id);
            } else {
                pos++;
                sym = 0;
                if (pos < len && s_morse_text[pos] != ' ')
                    result = play_silence_ms(unit_ms * 3u, gen, id);
            }
        }
        if (result != PLAY_OK) return result;
    }
    return result;
}

static void show_sound(const int16_t *pcm, int samples) {
    if (!spectrum_feed(&s_spectrum, pcm, samples)) return;
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_level, s_spectrum.level, sizeof(s_level));
    taskEXIT_CRITICAL(&s_mux);
}

static void stir_noise(const int16_t *pcm, int samples) {
    for (int i = 0; i < samples; i++) {
        uint32_t *w = &s_noise[i & 7];
        *w = ((*w << 7 | *w >> 25) ^ (uint16_t)pcm[i]) * 0x9E3779B1u;
    }
}

void audio_kit_noise(uint32_t out[8]) { memcpy(out, s_noise, sizeof(s_noise)); }

static bool mic_session_should_run(uint32_t seq) {
    bool run;
    taskENTER_CRITICAL(&s_mux);
    run = s_mic_req && s_mic_session_seq == seq;
    taskEXIT_CRITICAL(&s_mux);
    return run;
}

static void mic_mark_stopped_after_sleep(uint32_t seq) {
    taskENTER_CRITICAL(&s_mux);
    s_mic_running = false;
    if (s_mic_session_seq == seq) s_mic_req = false;
    if (s_mic_stopped_seq < seq) s_mic_stopped_seq = seq;
    memset(s_level, 0, sizeof(s_level));
    taskEXIT_CRITICAL(&s_mux);
}

// WORKER TASK ONLY: starts, samples and leaves microphone mode with BSP asleep.
static void worker_mic_session(uint32_t seq) {
    int16_t pcm[MIC_FRAME_SAMPLES];
    spectrum_start(&s_spectrum);

    if (!mic_session_should_run(seq)) {
        (void)bsp_audio_sleep();
        mic_mark_stopped_after_sleep(seq);
        return;
    }
    if (!worker_codec_open(true)) {
        mic_mark_stopped_after_sleep(seq);
        return;
    }

    taskENTER_CRITICAL(&s_mux);
    bool active = s_mic_req && s_mic_session_seq == seq;
    if (active) s_mic_running = true;
    taskEXIT_CRITICAL(&s_mux);

    while (active && mic_session_should_run(seq)) {
        if (bsp_audio_read(pcm, sizeof(pcm)) != ESP_OK) {
            taskENTER_CRITICAL(&s_mux);
            s_mic_read_errors++;
            taskEXIT_CRITICAL(&s_mux);
            ESP_LOGW(TAG, "microphone read failed (#%u); exiting mic mode",
                     (unsigned)s_mic_read_errors);
            break;
        }
        link_talk_audio(pcm, MIC_FRAME_SAMPLES);
        stir_noise(pcm, MIC_FRAME_SAMPLES);
        show_sound(pcm, MIC_FRAME_SAMPLES);
    }

    taskENTER_CRITICAL(&s_mux);
    s_mic_running = false; // All bsp_audio_read calls above have returned.
    taskEXIT_CRITICAL(&s_mux);
    (void)bsp_audio_sleep();
    mic_mark_stopped_after_sleep(seq);
}

typedef struct {
    bool codec_open;
    bool drain_tail;
} worker_io_t;

// WORKER TASK ONLY. A gap in the link is filled with silence, so that the codec never runs dry.
static bool worker_say(worker_io_t *io) {
    int16_t pcm[MIC_FRAME_SAMPLES];
    uint32_t quiet = 0;
    if (!s_say_req) return false;
    if (!io->codec_open) io->codec_open = worker_codec_open(false);
    spectrum_start(&s_spectrum);
    while (io->codec_open && s_say_req && !s_mic_req && quiet < SAY_GIVE_UP_MS * SAMPLE_RATE_HZ / 1000u) {
        int n = link_voice_take(pcm, MIC_FRAME_SAMPLES);
        if (n < 0) break;
        memset(pcm + n, 0, (MIC_FRAME_SAMPLES - (size_t)n) * sizeof(pcm[0]));
        quiet = n ? 0 : quiet + MIC_FRAME_SAMPLES;
        show_sound(pcm, MIC_FRAME_SAMPLES);
        if (bsp_audio_write(pcm, sizeof(pcm)) != ESP_OK) break;
    }
    s_say_req = false;
    taskENTER_CRITICAL(&s_mux);
    memset(s_level, 0, sizeof(s_level));
    taskEXIT_CRITICAL(&s_mux);
    io->drain_tail = true;
    return true;
}

static bool sonar_should_run(void) {
    bool run;
    taskENTER_CRITICAL(&s_mux);
    run = s_sonar_req && !s_mic_req && !s_say_req && s_q_count == 0 && s_active_morse_id == 0;
    s_sonar_busy = run;
    taskEXIT_CRITICAL(&s_mux);
    return run;
}

typedef struct { uint32_t phase; float step; int32_t loud; } voice_t;

// The codec plays at the chirp's volume, so the owner's volume is applied here. Chirp and tone together stay below the limit.
static void sing(voice_t *v, int16_t *pcm, int volume) {
    int hz = s_sonar_hz;
    int32_t want = hz ? 11000 * volume / 100 * volume / 100 : 0;
    float step = (float)hz * (4294967296.0f / SONAR_HZ);
    if (hz && !v->loud) v->step = step;
    if (hz) v->step += (step - v->step) * 0.16f;
    if (!want && !v->loud) return;
    uint32_t each = (uint32_t)v->step;
    for (unsigned i = 0; i < PCM_CHUNK_SAMPLES; i++) {
        v->loud += v->loud < want ? (want - v->loud + 255) / 256 : -((v->loud - want + 255) / 256);
        v->phase += each;
        int32_t a = sine_lookup(v->phase) + sine_lookup(v->phase * 2u) / 4;
        pcm[i] = (int16_t)(pcm[i] + (a / 4 * v->loud >> 13) * 4 / 5);
    }
}

// WORKER TASK ONLY; the codec sleeps before and after. Writing and reading take turns, so the chirp always comes back after the same time.
static bool worker_sonar(void) {
    int16_t pcm[PCM_CHUNK_SAMPLES];
    voice_t voice = { 0 };
    if (!sonar_should_run()) return false;
    if (!worker_codec_open_at(SONAR_HZ)) {
        s_sonar_req = s_sonar_busy = false;
        return true;
    }
    int volume = store_volume();
    bsp_audio_set_volume(SONAR_VOLUME);
    s_sonar->at = 0;
    for (int k = 0; sonar_should_run(); k = (k + 1) % s_sonar->chunks) {
        int from = k * (int)PCM_CHUNK_SAMPLES;
        memset(pcm, 0, sizeof(pcm));
        if (from < SONAR_CHIRP) memcpy(pcm, s_sonar->wave + from, sizeof(pcm));
        sing(&voice, pcm, volume);
        if (bsp_audio_write(pcm, sizeof(pcm)) != ESP_OK || bsp_audio_read(pcm, sizeof(pcm)) != ESP_OK) { s_sonar_req = false; break; }
        sonar_hear(s_sonar, pcm);
    }
    (void)bsp_audio_sleep();
    s_sonar_busy = false;
    return true;
}

// WORKER TASK ONLY: executes at most one Morse run or one queued segment.
static bool worker_playback_step(worker_io_t *io) {
    tone_step_t step = {0, 0};
    uint32_t morse_id = 0, gen = 0, unit_ms = 0;
    uint16_t morse_len = 0;
    bool found = false;

    taskENTER_CRITICAL(&s_mux);
    if (!s_mic_req) {
        gen = s_cancel_gen;
        if (s_active_morse_id != 0 && s_morse_len > 0) {
            morse_id = s_active_morse_id;
            morse_len = s_morse_len;
            unit_ms = s_morse_unit_ms;
            found = true;
        } else if (s_q_count > 0) {
            step = s_queue[s_q_head];
            s_q_head = (s_q_head + 1u) % TONE_QUEUE_CAP;
            s_q_count--;
            found = true;
        }
        if (found) s_voice_active = true;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!found) return false;

    play_result_t r = PLAY_OK;
    if (!io->codec_open) {
        if (worker_codec_open(false)) io->codec_open = true;
        else r = PLAY_IO_ERROR;
    }
    if (r == PLAY_OK && play_aborted(gen, morse_id)) r = PLAY_ABORT;
    if (r == PLAY_OK) {
        if (morse_id != 0)
            r = worker_run_morse(gen, morse_id, morse_len, unit_ms);
        else if (step.freq != 0)
            r = play_tone_ms(step.freq, step.ms, gen, 0);
        else
            r = play_silence_ms(step.ms, gen, 0);
    }

    taskENTER_CRITICAL(&s_mux);
    if (morse_id != 0 && s_active_morse_id == morse_id) s_active_morse_id = 0;
    if (r == PLAY_IO_ERROR) cancel_all_playback_locked();
    taskEXIT_CRITICAL(&s_mux);
    io->drain_tail = (r == PLAY_OK);
    return true;
}

// WORKER TASK ONLY: drain queued DAC samples only when about to become silent.
static bool worker_idle_to_sleep(worker_io_t *io) {
    taskENTER_CRITICAL(&s_mux);
    bool idle = !s_mic_req && !s_say_req && !s_mic_running && s_q_count == 0 && s_active_morse_id == 0;
    uint32_t gen = s_cancel_gen;
    taskEXIT_CRITICAL(&s_mux);
    if (!idle) return false;

    if (io->drain_tail && io->codec_open) {
        uint32_t left_ms = 200; // Covers full 6 x 240 frame I2S DMA backlog.
        while (left_ms > 0) {
            uint32_t chunk = left_ms > 20u ? 20u : left_ms;
            if (play_silence_ms(chunk, gen, 0) != PLAY_OK) break;
            left_ms -= chunk;
            taskENTER_CRITICAL(&s_mux);
            bool preempted_tail = s_q_count > 0 || s_active_morse_id != 0 ||
                                  s_mic_req || s_say_req || s_cancel_gen != gen;
            taskEXIT_CRITICAL(&s_mux);
            if (preempted_tail) break;
        }
    }
    io->drain_tail = false;

    taskENTER_CRITICAL(&s_mux);
    bool sleep_now = !s_mic_req && !s_say_req && !s_mic_running && s_q_count == 0 && s_active_morse_id == 0;
    uint32_t ack_seq = sleep_now ? s_mic_session_seq : 0;
    bool need_suspend = sleep_now && (io->codec_open || s_mic_stopped_seq < ack_seq);
    taskEXIT_CRITICAL(&s_mux);
    if (!sleep_now) return false; // New work arrived during tail; reuse open codec.

    if (need_suspend) {
        (void)bsp_audio_sleep(); // No reader/writer loop is active anywhere.
        io->codec_open = false;
    }
    taskENTER_CRITICAL(&s_mux);
    if (s_q_count == 0 && s_active_morse_id == 0) s_voice_active = false;
    if (s_mic_stopped_seq < ack_seq) s_mic_stopped_seq = ack_seq;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

// Single owner of ALL bsp_audio_* calls for the lifetime of Passport KeyBox.
static void audio_worker_task(void *arg) {
    (void)arg;
    worker_io_t io = {false, false};

    for (;;) {
        uint32_t mic_seq = 0;
        taskENTER_CRITICAL(&s_mux);
        if (s_mic_req) mic_seq = s_mic_session_seq;
        taskEXIT_CRITICAL(&s_mux);

        if (mic_seq != 0) {
            // Playback helpers have all returned, so this PCM/codec boundary is quiescent.
            if (io.codec_open) {
                (void)bsp_audio_sleep();
                io.codec_open = false;
            }
            io.drain_tail = false;
            taskENTER_CRITICAL(&s_mux);
            s_voice_active = false;
            taskEXIT_CRITICAL(&s_mux);
            worker_mic_session(mic_seq); // Leaves BSP asleep (and io.codec_open false).
            continue;
        }

        if (!worker_say(&io) && !worker_playback_step(&io) && worker_idle_to_sleep(&io) && !worker_sonar()) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        }
    }
}

