// Speech for the badge: Qwen3-TTS on this Mac's processor, made ready for a very small speaker.
// In, one line each:  job <tab> voice <tab> language <tab> text. A new line ends the job before it.
// Out:                job and size in bytes (big endian, 32 bits each), then 16 kHz s16 samples. Size 0 ends a job.
#undef pthread_create
#include <arpa/inet.h>
#include <math.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "qwen_tts.h"

enum { LINE = 8192, TAPS = 96, CHUNK = 4, LEAD = 480, AHEAD = 48, SEED = 11 };

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_news = PTHREAD_COND_INITIALIZER;
static char s_line[LINE];
static bool s_fresh;
static atomic_uint s_wanted;

// The engine's threads are made here (see FLAGS in keybox_voice_install.py): they must win against whatever keeps the Mac busy.
int keybox_thread_create(pthread_t *thread, const pthread_attr_t *given, void *(*run)(void *), void *arg) {
    pthread_attr_t attr;
    if (!given) pthread_attr_init(&attr);
    else attr = *given;
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0);
    return pthread_create(thread, &attr, run, arg);
}

static void *read_orders(void *arg) {
    (void)arg;
    static char line[LINE];
    while (fgets(line, sizeof(line), stdin)) {
        pthread_mutex_lock(&s_lock);
        memcpy(s_line, line, sizeof(line));
        s_fresh = true;
        atomic_store(&s_wanted, (unsigned)strtoul(line, NULL, 10));
        pthread_cond_signal(&s_news);
        pthread_mutex_unlock(&s_lock);
    }
    _exit(0);
}

typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } biquad_t;

static biquad_t high_pass(double hz, double q) {
    double w = 2 * M_PI * hz / 16000, a = sin(w) / (2 * q), c = cos(w), n = 1 + a;
    return (biquad_t){ .b0 = (1 + c) / 2 / n, .b1 = -(1 + c) / n, .b2 = (1 + c) / 2 / n, .a1 = -2 * c / n, .a2 = (1 - a) / n };
}

static biquad_t bell(double hz, double q, double db) {
    double g = pow(10, db / 40), w = 2 * M_PI * hz / 16000, a = sin(w) / (2 * q), c = cos(w), n = 1 + a / g;
    return (biquad_t){ .b0 = (1 + a * g) / n, .b1 = -2 * c / n, .b2 = (1 - a * g) / n, .a1 = -2 * c / n, .a2 = (1 - a / g) / n };
}

static double pass(biquad_t *f, double x) {
    double y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
    return y;
}

typedef struct {
    unsigned job;
    double past[TAPS];                 // input at 48 kHz, every second sample zero
    int at, phase;
    biquad_t low[2], tone[2];
    double loud, gain, ahead[AHEAD];
    int ahead_at, quiet;
    bool speaks;
} sound_t;

static double s_taps[TAPS];

static void make_taps(void) {
    double sum = 0;
    for (int i = 0; i < TAPS; i++) {
        double t = i - (TAPS - 1) / 2.0, w = 0.42 - 0.5 * cos(2 * M_PI * i / (TAPS - 1)) + 0.08 * cos(4 * M_PI * i / (TAPS - 1));
        s_taps[i] = sin(2 * M_PI * 7400 / 48000 * t) / (M_PI * t) * w;
        sum += s_taps[i];
    }
    for (int i = 0; i < TAPS; i++) s_taps[i] *= 2 / sum;
}

static void send_sound(unsigned job, const int16_t *pcm, int n) {
    uint32_t head[2] = { htonl(job), htonl((uint32_t)n * 2) };
    if (fwrite(head, sizeof(head), 1, stdout) != 1 || (n && fwrite(pcm, 2, (size_t)n, stdout) != (size_t)n) || fflush(stdout)) _exit(0);
}

// A speaker of this size plays nothing below 200 Hz and little of what is quiet: cut the one, lift the other.
static double shape(sound_t *s, double x) {
    x = pass(&s->low[0], x);
    x = pass(&s->low[1], x);
    x = pass(&s->tone[0], x);
    x = pass(&s->tone[1], x);
    double power = x * x;
    s->loud += (power - s->loud) * (power > s->loud ? 0.004 : 0.0006);
    double level = 10 * log10(s->loud + 1e-9), up = level < -50 ? 6 : level < -14 ? (-14 - level) * 0.6 : 0;
    double late = s->ahead[s->ahead_at];
    s->ahead[s->ahead_at] = x * pow(10, fmin(up, 12) / 20);
    double peak = 0;
    for (int i = 0; i < AHEAD; i++) peak = fmax(peak, fabs(s->ahead[i]));
    s->ahead_at = (s->ahead_at + 1) % AHEAD;
    double safe = peak > 0.89 ? 0.89 / peak : 1;
    s->gain += (safe - s->gain) * (safe < s->gain ? 0.12 : 0.002);
    return fmax(-0.97, fmin(0.97, late * s->gain));
}

static int take_sound(const float *in, int n, void *arg) {
    sound_t *s = arg;
    int16_t out[4096];
    int filled = 0;
    if (atomic_load(&s_wanted) != s->job) return 1;
    for (int i = 0; i < n; i++) {
        if (!s->speaks) {
            if (fabsf(in[i]) < 0.012f) { s->quiet++; continue; }
            s->speaks = true;
            i = i > LEAD ? i - LEAD : 0;
        }
        for (int half = 0; half < 2; half++) {
            s->past[s->at] = half ? 0 : in[i];
            s->at = (s->at + 1) % TAPS;
            if (s->phase++ % 3) continue;
            double y = 0;
            for (int k = 0; k < TAPS; k++) y += s_taps[k] * s->past[(s->at + k) % TAPS];
            out[filled++] = (int16_t)lrint(shape(s, y) * 32767);
            if (filled == 4096) { send_sound(s->job, out, filled); filled = 0; }
        }
    }
    if (filled) send_sound(s->job, out, filled);
    return 0;
}

static int is_stale(void *arg) { return atomic_load(&s_wanted) != ((sound_t *)arg)->job; }

static void speak(qwen_tts_ctx_t *ctx, char *line) {
    char *part[4] = { line };
    for (int i = 1; i < 4; i++) {
        if (!(part[i] = strchr(part[i - 1], '\t'))) return;
        *part[i]++ = 0;
    }
    part[3][strcspn(part[3], "\r\n")] = 0;
    int voice = qwen_tts_resolve_speaker(ctx, part[1]);
    sound_t s = { .job = (unsigned)strtoul(line, NULL, 10), .gain = 1,
                  .low = { high_pass(190, 0.54), high_pass(190, 1.31) }, .tone = { bell(420, 0.9, -2), bell(3000, 0.8, 3) } };
    if (voice >= 0 && part[3][0]) {
        ctx->speaker_id = voice;
        ctx->language_id = qwen_tts_language_id(part[2]);
        ctx->seed = SEED;
        ctx->max_tokens = 40 + 4 * (int)strlen(part[3]);         // a voice that finds no end must not talk forever
        ctx->cancel_cb = is_stale;
        ctx->cancel_cb_userdata = &s;
        qwen_tts_set_audio_callback(ctx, take_sound, &s);
        float *all = NULL;
        int n = 0;
        (void)qwen_tts_generate(ctx, part[3], &all, &n);
        free(all);
    }
    if (!is_stale(&s)) send_sound(s.job, NULL, 0);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    qwen_set_threads(3);
    make_taps();
    qwen_tts_ctx_t *ctx = qwen_tts_load_ex(argv[1], 1, 1, 0);
    if (!ctx) return 1;
    ctx->temperature = 0.6f;
    ctx->stream = 1;
    ctx->stream_chunk_frames = CHUNK;
    speak(ctx, (char[]){ "1\tvivian\tChinese\t好" });            // stale at once, but the next one starts sooner
    pthread_t reader;
    pthread_create(&reader, NULL, read_orders, NULL);
    static char line[LINE];
    for (;;) {
        pthread_mutex_lock(&s_lock);
        while (!s_fresh) pthread_cond_wait(&s_news, &s_lock);
        memcpy(line, s_line, sizeof(line));
        s_fresh = false;
        pthread_mutex_unlock(&s_lock);
        speak(ctx, line);
    }
}
