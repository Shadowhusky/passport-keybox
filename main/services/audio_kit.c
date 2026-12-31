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
#include "store.h"

#define SAMPLE_RATE_HZ          16000u
#define PCM_CHUNK_SAMPLES       240u
#define MIC_FRAME_SAMPLES       128u
#define MIC_PUBLISH_MS          40u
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
static int s_bands[10];

static int16_t s_sine[257];
static float s_hann[MIC_FRAME_SAMPLES];
static float s_gcoeff[10];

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
    for (unsigned i = 0; i < MIC_FRAME_SAMPLES; i++) {
        s_hann[i] = 0.5f - 0.5f * cosf(TWO_PI_F * (float)i / (float)(MIC_FRAME_SAMPLES - 1));
    }
    for (unsigned b = 0; b < 10; b++) {
        float f = 90.0f * powf(5700.0f / 90.0f, (float)b / 9.0f);
        s_gcoeff[b] = 2.0f * cosf(TWO_PI_F * f / (float)SAMPLE_RATE_HZ);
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
        for (int i = 0; i < 10; i++) s_bands[i] = 0;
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

void audio_kit_mic_bands(int out10[10]) {
    if (!out10) return;
    int copy[10];
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < 10; i++) copy[i] = s_bands[i];
    taskEXIT_CRITICAL(&s_mux);
    memcpy(out10, copy, sizeof(copy));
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
static bool worker_codec_open(bool microphone) {
    esp_err_t e = bsp_audio_init();
    if (e == ESP_OK) e = bsp_audio_wake(); // Idempotent; wakes when s_sleeping.
    if (e == ESP_OK) e = bsp_audio_set_format(16000, 16, 1);
    if (e != ESP_OK) {
        (void)bsp_audio_sleep();
        ESP_LOGW(TAG, "codec open failed: %s", esp_err_to_name(e));
        return false;
    }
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

static float goertzel_power(const float *frame, unsigned band) {
    const float coeff = s_gcoeff[band];
    float s1 = 0.0f, s2 = 0.0f;
    for (unsigned i = 0; i < MIC_FRAME_SAMPLES; i++) {
        float s0 = frame[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    float p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return p > 0.0f ? p : 0.0f;
}

static void clear_bands_locked(void) {
    for (int i = 0; i < 10; i++) s_bands[i] = 0;
}

static void mic_publish_smooth(const float smooth[10]) {
    int values[10];
    for (int i = 0; i < 10; i++) {
        int v = (int)(smooth[i] + 0.5f);
        values[i] = v < 0 ? 0 : (v > 100 ? 100 : v);
    }
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_bands, values, sizeof(values));
    taskEXIT_CRITICAL(&s_mux);
}

static bool mic_session_should_run(uint32_t seq) {
    bool run;
    taskENTER_CRITICAL(&s_mux);
    run = s_mic_req && s_mic_session_seq == seq;
    taskEXIT_CRITICAL(&s_mux);
    return run;
}

// One 128-sample Goertzel pass per 40 ms; other 8 ms reads just drain RX keeping DMA realtime.
static void mic_analyze_128(const int16_t *pcm, float smooth[10]) {
    float frame[MIC_FRAME_SAMPLES];
    int32_t sum = 0;
    for (unsigned i = 0; i < MIC_FRAME_SAMPLES; i++) sum += pcm[i];
    float mean = (float)sum / (float)MIC_FRAME_SAMPLES;
    for (unsigned i = 0; i < MIC_FRAME_SAMPLES; i++)
        frame[i] = ((float)pcm[i] - mean) * s_hann[i];

    for (unsigned b = 0; b < 10; b++) {
        float amp = sqrtf(goertzel_power(frame, b)) * (4.0f / MIC_FRAME_SAMPLES);
        float dbfs = 20.0f * log10f(amp + 0.001f) - 90.3094f + (float)b * 1.2f;
        float target = (dbfs + 60.0f) * (100.0f / 52.0f); // approximately -60..-8 dBFS
        if (target < 0.0f) target = 0.0f;
        if (target > 100.0f) target = 100.0f;
        float alpha = target > smooth[b] ? 0.62f : 0.30f;
        smooth[b] += alpha * (target - smooth[b]);
    }
    mic_publish_smooth(smooth);
}

static void mic_mark_stopped_after_sleep(uint32_t seq) {
    taskENTER_CRITICAL(&s_mux);
    s_mic_running = false;
    if (s_mic_session_seq == seq) s_mic_req = false;
    if (s_mic_stopped_seq < seq) s_mic_stopped_seq = seq;
    clear_bands_locked();
    taskEXIT_CRITICAL(&s_mux);
}

// WORKER TASK ONLY: starts, samples and leaves microphone mode with BSP asleep.
static void worker_mic_session(uint32_t seq) {
    int16_t pcm[MIC_FRAME_SAMPLES];
    float smooth[10] = {0};
    TickType_t last_pub = xTaskGetTickCount() - pdMS_TO_TICKS(MIC_PUBLISH_MS);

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
        TickType_t now = xTaskGetTickCount();
        uint32_t elapsed_ms = (uint32_t)(now - last_pub) * portTICK_PERIOD_MS;
        if (elapsed_ms >= MIC_PUBLISH_MS) {
            last_pub = now; // Samples stay transient on this worker's stack only.
            mic_analyze_128(pcm, smooth);
        }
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
    bool idle = !s_mic_req && !s_mic_running && s_q_count == 0 && s_active_morse_id == 0;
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
                                  s_mic_req || s_cancel_gen != gen;
            taskEXIT_CRITICAL(&s_mux);
            if (preempted_tail) break;
        }
    }
    io->drain_tail = false;

    taskENTER_CRITICAL(&s_mux);
    bool sleep_now = !s_mic_req && !s_mic_running && s_q_count == 0 && s_active_morse_id == 0;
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

        if (!worker_playback_step(&io) && worker_idle_to_sleep(&io)) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        }
    }
}

