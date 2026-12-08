// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_AUDIO_BLOCKS_H
#define RRCLIENT_AUDIO_BLOCKS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <rrclient/audio.graph.h>
#include <rrclient/audio.processors.h>
#include <rrclient/audio.engine.h>
#define RR_AUDIO_UTILITY_MAX 16
#define RR_AUDIO_MIX_INPUT_MAX 64
#define RR_AUDIO_UTILITY_EVENT "client.audio.utility.request"
/* Emitted only after successful core application. Future macro recorders can
 * subscribe here instead of guessing from GUI click/key events. Payload is
 * rr_audio_utility_request_t, including stable slot and source identity. */
#define RR_AUDIO_UTILITY_APPLIED_EVENT "client.audio.utility.applied"
/* All requests are value-copied across the GTK/TUI -> core event boundary.
 * A: add (slot=0 next free), B: clone properties to slot from source block ID (no wires),
 * D: delete, I/J: input A/B, C: control, W: wire by stable socket ID
 * O: output route L/R/S/M, P: property name/value.
 * Kinds: G noise gate, S squelch, L limiter, V speech analyzer,
 * N comfort noise generator, C inline silence replacement, W A/B input switch, D A/B output switch.
 * Q: output B mixer route. M: mono mixer, T: stereo mixer.
 * F: mono Auto-notch/CW filter (REDUCTION_DB numeric control, 0..60 dB).
 * E: listener mixer, 64 named stereo RX sources, L/R input pairs and L/R outputs.
 * K: checkbox source (source ID, value 0/1); Z: solo source (long press).

 * * F: Auto-follow active RX (value 0/1), preserving manual checks.
 * R: explicit mono resampler (one input, 16 kHz or the active HQ clock). R with value=0
 * follows the active HQ sink rate automatically. For mixers I/J add a source to L/R; X/Y remove that exact source. U: mute/unmute PCM output (value >= 0.5
 * means muted); control/PTT logic remains live. Mute does not delete cables or modify routes.
 */
/* The same block pin capabilities are consumed by every front end. The
 * renderer chooses socket coordinates, never signal identity or direction. */
enum {
   RR_UTILITY_IN_A = 1u << 0,
   RR_UTILITY_IN_B = 1u << 1,
   RR_UTILITY_OUT_A = 1u << 2,
   RR_UTILITY_OUT_B = 1u << 3,
   RR_UTILITY_CONTROL = 1u << 4,
   RR_UTILITY_COS = 1u << 5,
   RR_UTILITY_THRESHOLD = 1u << 6,
   RR_UTILITY_VALUE = 1u << 7
};
unsigned rr_audio_utility_port_mask(char kind);
/* Graph-owned radio display endpoints: only AF accepts PCM.
 * VFO and RF use receiver identity; neither exposes a fake audio output. */
#define RR_UTILITY_AF_VIEW 'H'
#define RR_UTILITY_VFO_VIEW 'U'
#define RR_UTILITY_RF_VIEW 'X'
static inline bool rr_audio_utility_radio_view(char kind) {
   return kind == RR_UTILITY_AF_VIEW || kind == RR_UTILITY_VFO_VIEW || kind == RR_UTILITY_RF_VIEW;
}
/* Backend-neutral immutable per-port descriptors. GTK, TUI, RustyScript and
 * future macro capture all use these stable names and capabilities.
 * PCM multiplicity is 64 on mixers, one on resamplers and switches.
 * State comes from the same utility instance that owns the DSP. */
typedef enum { RR_UTILITY_PCM = 1, RR_UTILITY_NUMBER, RR_UTILITY_BOOLEAN } rr_utility_signal_t;
typedef struct {
   unsigned port_id; /* Stable module-local ID; RR_UTILITY_* bit values. */
   char name[16]; /* Display label only. */
   rr_utility_signal_t signal;
   bool output;
   unsigned multiplicity;
   char unit[16];
   bool has_range;
   double minimum, maximum;
   bool valid;
   double current;
   unsigned rate_hz;
} rr_audio_utility_port_t;
#define RR_AUDIO_UTILITY_PORT_MAX 132
size_t rr_audio_utility_describe(unsigned slot, rr_audio_utility_port_t *out, size_t capacity);
typedef struct {
   char action, kind, route;
   unsigned slot;
   unsigned port_id; /* W: destination socket ID, value: connect/disconnect. */
   char source[64], property[32];
   float value;
} rr_audio_utility_request_t;
typedef struct {
   bool active;
   char kind, route, route_b;
   char source_a[64], source_b[64], control[64];
   char selected_source[64]; /* E: effective stable source ID */
   char manual_source[64];   /* E: remembered manual selection */
   bool auto_follow;         /* E: follow core active_rx, never PTT */
   bool mixer_running;       /* Core PCM clock currently active; useful for tests. */
   unsigned rate_hz;
   bool rate_auto; /* Resampler follows active HQ clock across restarts. */
   bool muted_pcm; /* Mutes PCM only; Boolean/COS controls remain active. */
   float value, threshold, offset, score;
   float reduction_db; /* F: persisted 0..60 dB narrowband carrier suppression */
   float notch_hold_ms; /* F: legacy alias of CW tail */
   float notch_cw_tail_ms, notch_carrier_tail_ms;
   float notch_cw_detect_ms, notch_carrier_detect_ms;
   unsigned notch_max_cw, notch_max_carriers;
   bool notch_cw_enabled, notch_carrier_enabled;
   unsigned notch_count; /* simultaneously active filters */
   /* Live per-slot telemetry: mode 0=idle/history, 1=CW, 2=carrier. */
   struct { float hz, width_hz, reduction_db; unsigned mode, hold_ms; bool active, observed; } notch_tracks[RR_AUDIO_AUTONOTCH_TRACKS];
   float notch_hz;     /* F: detected sustained tone center; zero if none */
   float notch_width_hz; /* F: nominal -3dB width of the current IIR notch */
   bool notch_active;  /* F: DSP actually engaged, not merely detected */
   bool speech_detected;
   unsigned limiter_mode;
   bool comfort, adaptive;
} rr_audio_utility_info_t;
/* One typed property catalog for GTK, TUI and RustyScript inspectors.
 * Writable properties use the existing validated action='P' request; live
 * measurement fields remain read-only. Names are stable API keys. */
typedef struct {
   const char *name, *label, *unit;
   double value, minimum, maximum, step;
   bool writable, boolean;
} rr_audio_utility_property_t;
size_t rr_audio_utility_properties(unsigned slot, rr_audio_utility_property_t *out, size_t capacity);
void rr_audio_utility_request(const rr_audio_utility_request_t *request);
void rr_audio_utility_init(void);
void rr_audio_utility_stop(void);
void rr_audio_utility_publish(rr_audio_graph_t *graph);
bool rr_audio_utility_get(unsigned slot, rr_audio_utility_info_t *out);
/* Read the first exact input source of a mixer/resampler for editor controls. */
bool rr_audio_utility_input(unsigned slot, char *out, size_t size);
/* Inspect all physical mixer/resampler input cables by stable slot. */
bool rr_audio_utility_mix_input(unsigned slot, unsigned index, char *source, size_t size, unsigned *mask);
/* Per-source manual checkbox; Auto follow does not mutate these choices. */
bool rr_audio_utility_listener_checked(unsigned slot, unsigned index);
bool rr_audio_utility_score(const char *id, double *out);
/* Core-only, accepts 16 kHz mono S16LE; returns number of processors fed. */
unsigned rr_audio_utility_feed(const char *source, const int16_t *pcm, size_t frames);
unsigned rr_audio_utility_feed_format(const char *source, const void *pcm, size_t frames, const rr_pcm_stream_format_t *format);
bool rr_audio_utility_wants(const char *source);
#endif
