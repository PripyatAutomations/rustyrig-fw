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
   float threshold_open_db,threshold_close_db;
   float attack_ms,release_ms,hang_ms;
   unsigned sample_rate,channels;
   float gain,energy;
   unsigned hang_frames;
   bool open;
} rr_audio_gate_t;

void rr_audio_gate_init(rr_audio_gate_t *gate,unsigned rate,unsigned channels);
void rr_audio_gate_set(rr_audio_gate_t *gate,float open_db,float close_db,
                       float attack_ms,float release_ms,float hang_ms);
float rr_audio_gate_process(rr_audio_gate_t *gate,const float *in,
                            float *out,size_t frames,float control);
/* control < 0 means internal RMS noise gate; control >= 0 means external
 * normalized squelch signal (0..1), compared with open/close thresholds. */
void rr_audio_squelch_set(rr_audio_gate_t *gate,float open_level,float close_level);

typedef struct {
   unsigned sample_rate,channels;
   float on_threshold,off_threshold;
   float crossfade_ms,blend;
   bool select_b;
} rr_audio_switch_t;

void rr_audio_switch_init(rr_audio_switch_t *sw,unsigned rate,unsigned channels);
void rr_audio_switch_set(rr_audio_switch_t *sw,float on,float off,float fade_ms);
void rr_audio_switch_process(rr_audio_switch_t *sw,const float *a,
                             const float *b,float *out,size_t frames,float select);

/* A cheap, explicitly non-neural speech-likelihood estimator. Its score is
 * not a calibrated probability. Production VAD can replace this detector
 * without changing the score / 4-state control contract. */
typedef struct {
   unsigned sample_rate;
   float score;
   float hang_ms;
   unsigned hang_frames;
} rr_speech_detector_t;
typedef enum {
   RR_SPEECH_NONE=0,
   RR_SPEECH_MAYBE=1,
   RR_SPEECH_PROBABLY=2,
   RR_SPEECH_DEFINITELY=3
} rr_speech_level_t;
void rr_speech_detector_init(rr_speech_detector_t *vad,unsigned rate);
float rr_speech_detector_process(rr_speech_detector_t *vad,
                                 const float *mono,size_t frames);
rr_speech_level_t rr_speech_level(float score);

#endif
