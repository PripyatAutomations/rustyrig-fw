// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RACK_VOLTAGE_H
#define RRCLIENT_RACK_VOLTAGE_H
/*
 * Explicit RackBay voltage semantics, independent of radio CAT numbers,
 * sample-rate PCM transport and the existing untyped RR_AG_NUMBER paths.
 * Pure arithmetic/state: safe for core and standalone unit tests.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RR_RACK_MAX_VOICES 16u
#define RR_RACK_GATE_V 10.0
#define RR_RACK_TRIGGER_HIGH_V 1.0
#define RR_RACK_TRIGGER_LOW_V 0.1
#define RR_RACK_AUDIO_PEAK_V 5.0
#define RR_RACK_DBFS_REFERENCE_V 10.0
#define RR_RACK_C4_HZ 261.6255653005986

typedef enum {
   RR_RACK_VOLT_GENERIC = 0,
   RR_RACK_VOLT_AUDIO,
   RR_RACK_VOLT_CV,
   RR_RACK_VOLT_PITCH,
   RR_RACK_VOLT_GATE,
   RR_RACK_VOLT_TRIGGER,
   RR_RACK_VOLT_CLOCK
} rr_rack_voltage_kind_t;
typedef struct {
   double volts[RR_RACK_MAX_VOICES];
   unsigned channels; /* 0 disconnected, 1 mono, 2..16 poly */
   rr_rack_voltage_kind_t kind;
} rr_rack_voltage_t;
static inline double rr_rack_finite(double value) {
   return isfinite(value) ? value : 0.;
}
/* MIDI 60 (C4) = 0 V, 72 (C5) = +1 V, 48 (C3) = -1 V. */
static inline double rr_rack_midi_to_voct(unsigned note) {
   return ((double)(note > 127 ? 127 : note) - 60.) / 12.;
}
static inline double rr_rack_voct_frequency(double volts, double base_hz) {
   if (!isfinite(volts) || !isfinite(base_hz) || base_hz <= 0.) {
      return 0.;
   }
   double f = base_hz * exp2(volts);
   return rr_rack_finite(f);
}
/* PCM sample -1..+1 traditionally represents ~10 Vpp Rack audio, not
 * a change to the actual PCM wire format. */
static inline double rr_rack_pcm_to_volts(double pcm) {
   return rr_rack_finite(pcm) * RR_RACK_AUDIO_PEAK_V;
}
static inline double rr_rack_volts_to_pcm(double volts) {
   return rr_rack_finite(volts) / RR_RACK_AUDIO_PEAK_V;
}
/* No implicit hard clipping on CV, audio processors may saturate explicitly. */
static inline double rr_rack_gate_voltage(bool on) {
   return on ? RR_RACK_GATE_V : 0.;
}
static inline unsigned rr_rack_channels(unsigned channels) {
   return channels > RR_RACK_MAX_VOICES ? RR_RACK_MAX_VOICES : channels;
}
static inline double rr_rack_poly_voltage(const rr_rack_voltage_t *port, unsigned voice) {
   if (!port || !port->channels || voice >= RR_RACK_MAX_VOICES) {
      return 0.;
   }
   unsigned count = rr_rack_channels(port->channels);
   if (count == 1) {
      return rr_rack_finite(port->volts[0]);
   }
   return voice < count ? rr_rack_finite(port->volts[voice]) : 0.;
}
static inline double rr_rack_poly_audio_sum(const rr_rack_voltage_t *port) {
   if (!port) {
      return 0.;
   }
   double sum = 0.;
   for (unsigned i = 0; i < rr_rack_channels(port->channels); i++) {
      sum += rr_rack_finite(port->volts[i]);
   }
   return rr_rack_finite(sum);
}
typedef struct {
   bool high;
} rr_rack_schmitt_t;
/* 0.1 V release, 1 V assertion. Returns true only for rising edges. */
static inline bool rr_rack_schmitt_process(rr_rack_schmitt_t *s, double volts) {
   if (!s) {
      return false;
   }
   volts = rr_rack_finite(volts);
   if (s->high) {
      if (volts <= RR_RACK_TRIGGER_LOW_V) {
         s->high = false;
      }
      return false;
   }
   if (volts >= RR_RACK_TRIGGER_HIGH_V) {
      s->high = true;
      return true;
   }
   return false;
}
typedef struct {
   unsigned remaining;
} rr_rack_pulse_t;
static inline unsigned rr_rack_trigger_samples(unsigned sample_rate) {
   /* 1 ms minimum, round up so no pulse is shorter than 1 ms. */
   return sample_rate ? ((sample_rate - 1) / 1000 + 1) : 0;
}
static inline void rr_rack_pulse_trigger(rr_rack_pulse_t *pulse, unsigned sample_rate) {
   if (pulse) {
      pulse->remaining = rr_rack_trigger_samples(sample_rate);
   }
}
static inline double rr_rack_pulse_process(rr_rack_pulse_t *pulse) {
   if (!pulse || !pulse->remaining) {
      return 0.;
   }
   pulse->remaining--;
   return RR_RACK_GATE_V;
}
/* CLOCK/RESET modules should suppress clock for at least 1 ms following
 * reset; this does not impose Rack's one-sample-per-cable delay on old
 * RustyRig routing (timing is implementation-specific). */
typedef struct {
   unsigned clock_blocked;
} rr_rack_reset_guard_t;
static inline void rr_rack_reset_guard_reset(rr_rack_reset_guard_t *guard, unsigned sample_rate) {
   if (guard) {
      guard->clock_blocked = rr_rack_trigger_samples(sample_rate);
   }
}
static inline bool rr_rack_reset_guard_clock(rr_rack_reset_guard_t *guard, bool clock_edge) {
   if (!guard) {
      return false;
   }
   bool allowed = !guard->clock_blocked && clock_edge;
   if (guard->clock_blocked) {
      guard->clock_blocked--;
   }
   return allowed;
}
#endif
