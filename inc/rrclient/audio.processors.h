// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_AUDIO_PROCESSORS_H
#define RRCLIENT_AUDIO_PROCESSORS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* All processors work on interleaved normalized float PCM. The caller owns
 * routing, frame conversion and block storage; this layer has no GTK or
 * GStreamer dependencies. Attack/release/hang times are milliseconds. */
typedef struct {
   float threshold_open_db, threshold_close_db;
   float attack_ms, release_ms, hang_ms;
   unsigned sample_rate, channels;
   float gain, energy;
   float meter_coeff, attack_coeff, release_coeff; /* precomputed per sample rate */
   unsigned hang_frames;
   bool open;
} rr_audio_gate_t;

void rr_audio_gate_init(rr_audio_gate_t *gate, unsigned rate, unsigned channels);
void rr_audio_gate_set(rr_audio_gate_t *gate, float open_db, float close_db, float attack_ms, float release_ms, float hang_ms);
float rr_audio_gate_process(rr_audio_gate_t *gate, const float *in, float *out, size_t frames, float control);
/* control < 0 means internal RMS noise gate; control >= 0 means external
 * normalized squelch signal (0..1), compared with open/close thresholds. */
void rr_audio_squelch_set(rr_audio_gate_t *gate, float open_level, float close_level);

typedef struct {
   unsigned sample_rate, channels;
   float on_threshold, off_threshold;
   float crossfade_ms, blend;
   bool select_b;
} rr_audio_switch_t;

void rr_audio_switch_init(rr_audio_switch_t *sw, unsigned rate, unsigned channels);
void rr_audio_switch_set(rr_audio_switch_t *sw, float on, float off, float fade_ms);
void rr_audio_switch_process(rr_audio_switch_t *sw, const float *a, const float *b, float *out, size_t frames, float select);

/* Source block: shaped, uncorrelated comfort noise with a smooth enable
 * envelope. Independent mono/stereo PCM output, not a carrier or PTT gate.
 * An optional squelch wire can drive enable=1 while squelch is closed.
 * Seed is per-instance; zero selects a deterministic nonzero fallback. */
typedef struct {
   unsigned sample_rate, channels;
   uint32_t rng;
   float level_db, fade_ms, gain;
   float lowpass[2], dc[2];
} rr_comfort_noise_t;
void rr_comfort_noise_init(rr_comfort_noise_t *noise, unsigned rate, unsigned channels, uint32_t seed);
void rr_comfort_noise_set(rr_comfort_noise_t *noise, float level_db, float fade_ms);
void rr_comfort_noise_process(rr_comfort_noise_t *noise, float *out, size_t frames, bool enabled);
/* Add comfort noise beneath squelched PCM; returns the same destination.
 * Noise is suppressed whenever the gate's speech/audio path is open. */
void rr_audio_squelch_comfort(rr_comfort_noise_t *noise, const rr_audio_gate_t *gate, float *pcm, size_t frames, bool enabled);

/* Inline squelch/noise-gate processor: the same audio path carries audio
 * when open and optional shaped comfort noise when closed. No PCM buffers
 * are allocated in the processing call. Control < 0 selects signal-level
 * noise gating; otherwise control is a normalized external detector input.
 * Comfort noise defaults OFF and never keys PTT. */
typedef struct {
   rr_audio_gate_t gate;
   rr_comfort_noise_t noise;
   bool comfort_enabled;
   bool comfort_adaptive;  /* track recent open-gate PCM for CNG level */
   float comfort_below_db; /* target noise RMS below recent audio RMS */
   float comfort_max_db;   /* adaptive-only amplitude safety ceiling */
   float recent_power;     /* smoothed average power, held while closed */
   bool recent_valid;
} rr_audio_inline_gate_t;
void rr_audio_inline_gate_set_adaptive(rr_audio_inline_gate_t *block, bool enabled, float below_db);
void rr_audio_inline_gate_set_max_level(rr_audio_inline_gate_t *block, float max_db);
float rr_audio_inline_gate_recent_db(const rr_audio_inline_gate_t *block);
void rr_audio_inline_gate_init(rr_audio_inline_gate_t *block, unsigned rate, unsigned channels, uint32_t seed);
void rr_audio_inline_gate_process(rr_audio_inline_gate_t *block, const float *in, float *out, size_t frames, float control);

/* Zero-latency sample-peak limiter or clipper, not a true-peak
 * oversampled broadcast limiter. Both channels share the same peak
 * detector to preserve stereo image. */
typedef enum { RR_AUDIO_LIMITER = 0, RR_AUDIO_CLIP_HARD = 1, RR_AUDIO_CLIP_SOFT = 2 } rr_audio_limit_mode_t;
typedef struct {
   unsigned sample_rate, channels;
   rr_audio_limit_mode_t mode;
   float ceiling_db, release_ms;
   float gain; /* linked stereo peak envelope */
} rr_audio_limiter_t;
void rr_audio_limiter_init(rr_audio_limiter_t *limiter, unsigned rate, unsigned channels);
void rr_audio_limiter_set(rr_audio_limiter_t *limiter, rr_audio_limit_mode_t mode, float ceiling_db, float release_ms);
void rr_audio_limiter_process(rr_audio_limiter_t *limiter, const float *input, float *output, size_t frames);

/* A cheap, explicitly non-neural speech-likelihood estimator. Its score is
 * not a calibrated probability. Production VAD can replace this detector
 * without changing the normalized score / 5-state display contract. */
typedef struct {
   unsigned sample_rate;
   float score;
   float hang_ms;
   unsigned hang_frames;
} rr_speech_detector_t;
typedef enum { RR_SPEECH_NONE = 0, RR_SPEECH_MAYBE = 1, RR_SPEECH_PROBABLY = 2, RR_SPEECH_YES = 3, RR_SPEECH_DEFINITELY = 4 } rr_speech_level_t;
void rr_speech_detector_init(rr_speech_detector_t *vad, unsigned rate);
float rr_speech_detector_process(rr_speech_detector_t *vad, const float *mono, size_t frames);
rr_speech_level_t rr_speech_level(float score);
const char *rr_speech_level_name(rr_speech_level_t level);

/* Mono 16 kHz adaptive notch bank: up to four independent narrow tones.
 * Detection lives at 20ms cadence; the per-sample IIR and fade are real-time
 * safe (no allocations, locks, or GUI calls). */
#define RR_AUDIO_AUTONOTCH_TRACKS 4
typedef struct {
   float hz, b0, b1, b2, a1, a2, z1, z2, blend, peak_power;
   bool history_reacquire;
   unsigned hold_frames, age_windows, on_windows, off_windows;
   unsigned bursts, steady_windows;
   unsigned mode; /* 0 candidate/history, 1 CW, 2 continuous carrier */
   bool observed;
} rr_audio_notch_track_t;
typedef struct {
   float window[320];
   unsigned window_count;
   unsigned candidate_bin, candidate_frames; /* legacy diagnostic fields */
   unsigned cadence_bursts, cadence_off_frames;
   unsigned steady_windows, steady_misses;
   unsigned hold_frames;
   float hold_ms; /* legacy alias of CW tail */
   float frequency_hz, candidate_hz, steady_hz, blend;
   float b0, b1, b2, a1, a2, z1, z2; /* legacy diagnostics */
   bool cw_enabled, carrier_enabled;
   float cw_tail_ms, carrier_tail_ms;
   float cw_detect_ms, carrier_detect_ms;
   unsigned max_cw, max_carriers;
   rr_audio_notch_track_t tracks[RR_AUDIO_AUTONOTCH_TRACKS];
   unsigned active_count;
} rr_audio_autonotch_t;
void rr_audio_autonotch_init(rr_audio_autonotch_t *notch);
void rr_audio_autonotch_process(rr_audio_autonotch_t *notch, const float *in, float *out, size_t frames, float reduction_db);

#endif
