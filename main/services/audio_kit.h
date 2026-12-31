#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Passport KeyBox standalone audio service. All bsp_audio_* access is owned by
// one internal FreeRTOS worker; callers never need to serialize BSP calls.
void audio_kit_init(void);

// Non-blocking enqueue. Returns 1 queued, 0 ring full/out-of-range.
// Valid beep range: 40..7500 Hz, 1..10000 ms. Items queued while mic owns audio
// play only after the microphone loop releases audio.
int  audio_kit_beep(int freq_hz, int duration_ms);

// Non-blocking chime enqueue: 0 click, 1 ok, 2 error, 3 chime/happy,
// 4 alarm, 5 boot jingle. Returns 1 queued, 0 invalid kind/ring full (deferred in mic).
int  audio_kit_chime(int kind);

// Non-blocking, non-preemptive Morse start. ASCII text is uppercased and
// sanitized to standard Morse punctuation; wpm is clamped to 5..50.
// Returns 1 started, 0 busy (or empty/null text; returns 0 when mic owns audio).
int  audio_kit_morse_start(const char *text, int wpm);

// Cancels active Morse and queued/current tones so UI back/next exits quickly.
void audio_kit_morse_stop(void);

// True while tones/Morse are active or queued to produce sound (false in mic mode).
bool audio_kit_is_busy(void);

// Writes optional UI status such as "Morse 3/12 K" and returns bytes copied
// excluding NUL (0 and empty string when Morse is inactive).
int  audio_kit_morse_progress(char *buf_out, size_t cap);

// Non-blocking ownership negotiation with playback. Mic takes priority and
// cancels playback; the single worker suspends codec then starts 16 kHz capture.
void audio_kit_mic_open(void);

// Requests mic loop exit and waits <=950 ms for clean loop exit + codec suspend.
void audio_kit_mic_close(void);

// True only while the microphone sampling loop is actively running.
bool audio_kit_mic_running(void);

// Copies 10 log-scaled, smoothed band values in 0..100 (40 ms refresh cadence).
void audio_kit_mic_bands(int out10[10]);

#ifdef __cplusplus
}
#endif
