// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/audio.processors.h>
#include <math.h>
#include <string.h>

static float bounded(float v, float low, float high) {
   return isfinite(v) ? fminf(high, fmaxf(low, v)) : low;
}
static float coefficient(float ms, unsigned rate) {
   if (ms <= 0.f || !rate) {
      return 1.f;
   }
   return -expm1f(-1000.f / (ms * (float)rate));
}
static float dbfs(float rms) {
   return 20.f * log10f(fmaxf(rms, 1e-9f));
}
void rr_audio_gate_init(rr_audio_gate_t *g, unsigned rate, unsigned channels) {
   if (!g) {
      return;
   }
   memset(g, 0, sizeof(*g));
   g->sample_rate = rate;
   g->channels = channels;
   rr_audio_gate_set(g, -36.f, -42.f, 5.f, 100.f, 150.f);
}
void rr_audio_gate_set(rr_audio_gate_t *g, float open_db, float close_db, float attack_ms, float release_ms, float hang_ms) {
   if (!g) {
      return;
   }
   g->threshold_open_db = bounded(open_db, -120.f, 20.f);
   g->threshold_close_db = bounded(close_db, -120.f, g->threshold_open_db);
   g->attack_ms = bounded(attack_ms, 0.f, 5000.f);
   g->release_ms = bounded(release_ms, 0.f, 5000.f);
   g->hang_ms = bounded(hang_ms, 0.f, 10000.f);
   g->meter_coeff = coefficient(10.f, g->sample_rate);
   g->attack_coeff = coefficient(g->attack_ms, g->sample_rate);
   g->release_coeff = coefficient(g->release_ms, g->sample_rate);
}
void rr_audio_squelch_set(rr_audio_gate_t *g, float open_level, float close_level) {
   if (!g) {
      return;
   }
   /* External control is represented as normalized linear level but uses
    * the same gate envelope and thresholds as the RMS noise gate. */
   float on = bounded(open_level, 0.00001f, 1.f);
   float off = bounded(close_level, 0.00001f, on);
   g->threshold_open_db = dbfs(on);
   g->threshold_close_db = dbfs(off);
}
/* One state transition per PCM frame. Noise gate and externally controlled
 * squelch intentionally share this envelope, hysteresis and hang timer. */
static float gate_frame(rr_audio_gate_t *g, const float *sample, float control) {
   float peak = 0.f;
   for (unsigned ch = 0; ch < g->channels; ch++) {
      float v = sample[ch];
      peak = fmaxf(peak, fabsf(isfinite(v) ? v : 0.f));
   }
   float signal = control >= 0.f ? bounded(control, 0.f, 1.f) : peak;
   g->energy += (signal - g->energy) * g->meter_coeff;
   float measured = dbfs(g->energy);
   unsigned maxhang = (unsigned)(g->hang_ms * .001f * g->sample_rate);
   if (measured >= g->threshold_open_db) {
      g->open = true;
      g->hang_frames = maxhang;
   } else if (g->open && measured >= g->threshold_close_db) {
      g->hang_frames = maxhang;
   } else if (g->hang_frames) {
      g->hang_frames--;
   } else {
      g->open = false;
   }
   float target = g->open ? 1.f : 0.f;
   g->gain += (target - g->gain) * (g->open ? g->attack_coeff : g->release_coeff);
   g->gain = bounded(g->gain, 0.f, 1.f);
   return g->gain;
}
float rr_audio_gate_process(rr_audio_gate_t *g, const float *in, float *out, size_t frames, float control) {
   if (!g || !in || !out || !g->sample_rate || (g->channels != 1 && g->channels != 2)) {
      return 0.f;
   }
   for (size_t f = 0; f < frames; f++) {
      size_t base = f * g->channels;
      float gain = gate_frame(g, in + base, control);
      for (unsigned ch = 0; ch < g->channels; ch++) {
         float v = in[base + ch];
         out[base + ch] = (isfinite(v) ? v : 0.f) * gain;
      }
   }
   return g->gain;
}
void rr_audio_switch_init(rr_audio_switch_t *sw, unsigned rate, unsigned channels) {
   if (!sw) {
      return;
   }
   memset(sw, 0, sizeof(*sw));
   sw->sample_rate = rate;
   sw->channels = channels;
   rr_audio_switch_set(sw, .6f, .4f, 5.f);
}
void rr_audio_switch_set(rr_audio_switch_t *sw, float on, float off, float fade_ms) {
   if (!sw) {
      return;
   }
   sw->on_threshold = bounded(on, 0.f, 1.f);
   sw->off_threshold = bounded(off, 0.f, sw->on_threshold);
   sw->crossfade_ms = bounded(fade_ms, 0.f, 1000.f);
}
void rr_audio_switch_process(rr_audio_switch_t *sw, const float *a, const float *b, float *out, size_t frames, float select) {
   if (!sw || !a || !b || !out || !sw->sample_rate || (sw->channels != 1 && sw->channels != 2)) {
      return;
   }
   select = bounded(select, 0.f, 1.f);
   if (select >= sw->on_threshold) {
      sw->select_b = true;
   } else if (select <= sw->off_threshold) {
      sw->select_b = false;
   }
   float change = sw->crossfade_ms > 0.f ? fminf(1.f, 1000.f / (sw->crossfade_ms * sw->sample_rate)) : 1.f;
   for (size_t f = 0; f < frames; f++) {
      float target = sw->select_b ? 1.f : 0.f;
      sw->blend += bounded(target - sw->blend, -change, change);
      for (unsigned ch = 0; ch < sw->channels; ch++) {
         size_t k = f * sw->channels + ch;
         float av = isfinite(a[k]) ? a[k] : 0.f;
         float bv = isfinite(b[k]) ? b[k] : 0.f;
         out[k] = av * (1.f - sw->blend) + bv * sw->blend;
      }
   }
}
/* Independent low-level, gently colored noise source. A first-order LP
 * softens harsh white noise while a slow high-pass removes DC buildup.
 * All state is per instance, so different soundboards/mixers do not correlate. */
static uint32_t comfort_next(rr_comfort_noise_t *noise) {
   uint32_t x = noise->rng;
   x ^= x << 13;
   x ^= x >> 17;
   x ^= x << 5;
   noise->rng = x;
   return x;
}
void rr_comfort_noise_init(rr_comfort_noise_t *noise, unsigned rate, unsigned channels, uint32_t seed) {
   if (!noise) {
      return;
   }
   memset(noise, 0, sizeof(*noise));
   noise->sample_rate = rate;
   noise->channels = channels;
   noise->rng = seed ? seed : 0x5ec8f159u;
   rr_comfort_noise_set(noise, -48.f, 80.f);
}
void rr_comfort_noise_set(rr_comfort_noise_t *noise, float level_db, float fade_ms) {
   if (!noise) {
      return;
   }
   /* Prevent an accidentally loud noise bed: comfort noise is limited to
    * -18 dBFS even when driven from a script or patched control. */
   noise->level_db = bounded(level_db, -100.f, -18.f);
   noise->fade_ms = bounded(fade_ms, 0.f, 5000.f);
}
void rr_comfort_noise_process(rr_comfort_noise_t *noise, float *out, size_t frames, bool enabled) {
   if (!noise || !out || !noise->sample_rate || (noise->channels != 1 && noise->channels != 2)) {
      return;
   }
   float step = coefficient(noise->fade_ms, noise->sample_rate);
   float amplitude = powf(10.f, noise->level_db / 20.f);
   for (size_t i = 0; i < frames; i++) {
      noise->gain += ((enabled ? 1.f : 0.f) - noise->gain) * step;
      /* Fade gain is already bounded by a first order envelope. */
      noise->gain = bounded(noise->gain, 0.f, 1.f);
      /* One shaped frame is reused for both channels and all fanouts. */
      float white = (float)((comfort_next(noise) >> 8) * (1.0 / 8388608.0) - 1.0);
      noise->lowpass[0] += .18f * (white - noise->lowpass[0]);
      noise->dc[0] += .002f * (noise->lowpass[0] - noise->dc[0]);
      for (unsigned ch = 0; ch < noise->channels; ch++) {
         out[i * noise->channels + ch] = (noise->lowpass[0] - noise->dc[0]) * amplitude * noise->gain;
      }
   }
}
void rr_audio_squelch_comfort(rr_comfort_noise_t *noise, const rr_audio_gate_t *gate, float *pcm, size_t frames, bool enabled) {
   if (!noise || !gate || !pcm || noise->channels != gate->channels || noise->sample_rate != gate->sample_rate) {
      return;
   }
   float step = coefficient(noise->fade_ms, noise->sample_rate);
   float amplitude = powf(10.f, noise->level_db / 20.f);
   for (size_t i = 0; i < frames; i++) {
      /* External enabled flag allows a standalone comfort-noise source.
       * For the squelch blend, the detector's open state controls it. */
      float target = (enabled && !gate->open) ? 1.f : 0.f;
      noise->gain += (target - noise->gain) * step;
      noise->gain = bounded(noise->gain, 0.f, 1.f);
      /* One shaped frame is reused for both channels and all fanouts. */
      float white = (float)((comfort_next(noise) >> 8) * (1.0 / 8388608.0) - 1.0);
      noise->lowpass[0] += .18f * (white - noise->lowpass[0]);
      noise->dc[0] += .002f * (noise->lowpass[0] - noise->dc[0]);
      for (unsigned ch = 0; ch < noise->channels; ch++) {
         const float audible = (enabled && !gate->open) ? noise->gain : 0.f;
         pcm[i * noise->channels + ch] += (noise->lowpass[0] - noise->dc[0]) * amplitude * audible;
      }
   }
}

void rr_audio_inline_gate_init(rr_audio_inline_gate_t *block, unsigned rate, unsigned channels, uint32_t seed) {
   if (!block) {
      return;
   }
   memset(block, 0, sizeof(*block));
   rr_audio_gate_init(&block->gate, rate, channels);
   rr_comfort_noise_init(&block->noise, rate, channels, seed);
   /* Preserve -48 dBFS for fixed noise; adaptive level has its own cap. */
   block->comfort_max_db = -18.f;
   /* Opt-in: traditional silence unless the operator enables CNG. */
   block->comfort_enabled = false;
   block->comfort_adaptive = true;
   block->comfort_below_db = 15.f;
}
void rr_audio_inline_gate_set_adaptive(rr_audio_inline_gate_t *block, bool enabled, float below_db) {
   if (!block) {
      return;
   }
   block->comfort_adaptive = enabled;
   block->comfort_below_db = bounded(below_db, 3.f, 36.f);
}
void rr_audio_inline_gate_set_max_level(rr_audio_inline_gate_t *block, float max_db) {
   if (!block) {
      return;
   }
   block->comfort_max_db = bounded(max_db, -100.f, -18.f);
}
float rr_audio_inline_gate_recent_db(const rr_audio_inline_gate_t *block) {
   if (!block || !block->recent_valid) {
      return -120.f;
   }
   return dbfs(sqrtf(block->recent_power));
}
void rr_audio_inline_gate_process(rr_audio_inline_gate_t *block, const float *in, float *out, size_t frames, float control) {
   if (!block || !in || !out || !block->gate.sample_rate || (block->gate.channels != 1 && block->gate.channels != 2) ||
       block->gate.sample_rate != block->noise.sample_rate || block->gate.channels != block->noise.channels) {
      return;
   }
   rr_audio_gate_t *g = &block->gate;
   rr_comfort_noise_t *noise = &block->noise;
   const float fade = coefficient(noise->fade_ms, noise->sample_rate);
   /* The noise generator is low-pass shaped; approximately 0.218 RMS
    * for a unity-amplitude white-noise source. Calibrate requested CNG
    * RMS accordingly, but always honor the configured safety ceiling. */
   const float cap = powf(10.f, (block->comfort_adaptive ? block->comfort_max_db : noise->level_db) / 20.f);
   const float tracking = coefficient(1200.f, g->sample_rate);
   for (size_t f = 0; f < frames; f++) {
      size_t base = f * g->channels;
      float gain = gate_frame(g, in + base, control);
      /* Only learn from actual audio while the gate is decisively open.
       * Freeze the held value across the closed/silent interval; otherwise
       * the CNG floor would fall continuously toward absolute silence. */
      if (g->open && gain > .98f) {
         float power = 0.f;
         for (unsigned ch = 0; ch < g->channels; ch++) {
            float s = bounded(in[base + ch], -1.f, 1.f);
            power += s * s;
         }
         power /= (float)g->channels;
         if (power > 1e-7f) {
            if (!block->recent_valid) {
               block->recent_power = power;
               block->recent_valid = true;
            } else {
               block->recent_power += tracking * (power - block->recent_power);
            }
         }
      }
      float amplitude = cap;
      if (block->comfort_adaptive && !block->recent_valid) {
         /* Avoid the safety ceiling becoming a loud startup noise bed:
          * there is no prior audio to establish a listening level yet. */
         amplitude = fminf(cap, powf(10.f, -48.f / 20.f));
      }
      if (block->comfort_adaptive && block->recent_valid) {
         float wanted = sqrtf(block->recent_power) * powf(10.f, -block->comfort_below_db / 20.f) / .218f;
         amplitude = fminf(cap, wanted);
      }
      /* Do not inject the comfort-noise bed into a fresh speech/talker
       * signal while the detector is still opening its smoothed envelope.
       * Its fade gain may decay internally, but valid incoming audio
       * must not contain a leftover noise tail. */
      float level = control >= 0.f ? bounded(control, 0.f, 1.f) : 0.f;
      if (control < 0.f) {
         for (unsigned ch = 0; ch < g->channels; ch++)
            level = fmaxf(level, fabsf(isfinite(in[base + ch]) ? in[base + ch] : 0.f));
      }
      const bool incoming_signal = dbfs(level) >= g->threshold_open_db;
      const bool cng_closed = block->comfort_enabled && !g->open && !incoming_signal;
      float target = cng_closed ? (1.f - gain) : 0.f;
      noise->gain += (target - noise->gain) * fade;
      noise->gain = bounded(noise->gain, 0.f, 1.f);
      /* Linked stereo uses the same generated bed for left and right. */
      float white = (float)((comfort_next(noise) >> 8) * (1.0 / 8388608.0) - 1.0);
      noise->lowpass[0] += .18f * (white - noise->lowpass[0]);
      noise->dc[0] += .002f * (noise->lowpass[0] - noise->dc[0]);
      for (unsigned ch = 0; ch < g->channels; ch++) {
         float input = in[base + ch];
         float bed = cng_closed ? (noise->lowpass[0] - noise->dc[0]) * amplitude * noise->gain : 0.f;
         out[base + ch] = (isfinite(input) ? input : 0.f) * gain + bed;
      }
   }
}

void rr_audio_limiter_init(rr_audio_limiter_t *limiter, unsigned rate, unsigned channels) {
   if (!limiter) {
      return;
   }
   memset(limiter, 0, sizeof(*limiter));
   limiter->sample_rate = rate;
   limiter->channels = channels;
   limiter->gain = 1.f;
   rr_audio_limiter_set(limiter, RR_AUDIO_LIMITER, -1.f, 80.f);
}
void rr_audio_limiter_set(rr_audio_limiter_t *limiter, rr_audio_limit_mode_t mode, float ceiling_db, float release_ms) {
   if (!limiter) {
      return;
   }
   limiter->mode = (mode == RR_AUDIO_CLIP_HARD || mode == RR_AUDIO_CLIP_SOFT) ? mode : RR_AUDIO_LIMITER;
   limiter->ceiling_db = bounded(ceiling_db, -40.f, 0.f);
   limiter->release_ms = bounded(release_ms, 0.f, 5000.f);
}
void rr_audio_limiter_process(rr_audio_limiter_t *limiter, const float *input, float *output, size_t frames) {
   if (!limiter || !input || !output || !limiter->sample_rate || (limiter->channels != 1 && limiter->channels != 2)) {
      return;
   }
   float ceiling = powf(10.f, limiter->ceiling_db / 20.f);
   float release = coefficient(limiter->release_ms, limiter->sample_rate);
   for (size_t f = 0; f < frames; f++) {
      size_t base = f * limiter->channels;
      float peak = 0.f;
      for (unsigned ch = 0; ch < limiter->channels; ch++) {
         float v = input[base + ch];
         peak = fmaxf(peak, fabsf(isfinite(v) ? v : 0.f));
      }
      if (limiter->mode == RR_AUDIO_LIMITER) {
         float needed = peak > ceiling ? ceiling / peak : 1.f;
         if (needed < limiter->gain) {
            limiter->gain = needed; /* Instant sample-peak attack. */
         } else {
            limiter->gain += (needed - limiter->gain) * release;
         }
      }
      for (unsigned ch = 0; ch < limiter->channels; ch++) {
         float v = input[base + ch];
         v = isfinite(v) ? v : 0.f;
         if (limiter->mode == RR_AUDIO_LIMITER) {
            output[base + ch] = v * limiter->gain;
         } else if (limiter->mode == RR_AUDIO_CLIP_HARD) {
            output[base + ch] = bounded(v, -ceiling, ceiling);
         } else {
            /* Continuous knee, normalized so the asymptotic peak is
             * exactly the selected ceiling, with no out-of-range PCM. */
            output[base + ch] = ceiling * tanhf(v / ceiling);
         }
      }
   }
}

void rr_speech_detector_init(rr_speech_detector_t *vad, unsigned rate) {
   if (!vad) {
      return;
   }
   memset(vad, 0, sizeof(*vad));
   vad->sample_rate = rate;
   /* Hold speech long enough for the patchbay's 250 ms status sampling. */
   vad->hang_ms = 450.f;
}
float rr_speech_detector_process(rr_speech_detector_t *vad, const float *mono, size_t frames) {
   if (!vad || !mono || !vad->sample_rate || !frames) {
      return 0.f;
   }
   double power = 0.;
   size_t crossings = 0;
   float last = 0.f;
   for (size_t i = 0; i < frames; i++) {
      float v = bounded(mono[i], -1.f, 1.f);
      power += (double)v * v;
      if (i && ((v > 0.f) != (last > 0.f))) {
         crossings++;
      }
      last = v;
   }
   float rms = sqrtf((float)(power / frames));
   /* Quiet AM/SSB speech may be around -45 to -55 dBFS. The former
    * -55 dBFS floor and narrow ZCR window frequently reported NO SPEECH
    * despite an audible QSO. Bias toward low-level voiced speech, while
    * suppressing broadband hiss with excessive zero-crossing rates.
    * This remains a heuristic, not a calibrated VAD probability. */
   float energy = bounded((dbfs(rms) + 70.f) / 42.f, 0.f, 1.f);
   float zcr = (float)crossings / (float)frames;
   float speech_band = bounded((zcr - .004f) / .045f, 0.f, 1.f) * bounded((.33f - zcr) / .15f, 0.f, 1.f);
   float estimate = energy * (.20f + .80f * speech_band);
   float weight = bounded((float)frames / (vad->sample_rate * .08f), 0.f, 1.f);
   if (estimate > vad->score) {
      vad->score += weight * (estimate - vad->score);
      vad->hang_frames = (unsigned)(vad->hang_ms * .001f * vad->sample_rate);
   } else if (vad->hang_frames > frames) {
      vad->hang_frames -= (unsigned)frames;
   } else {
      vad->hang_frames = 0;
      vad->score += weight * .5f * (estimate - vad->score);
   }
   vad->score = bounded(vad->score, 0.f, 1.f);
   return vad->score;
}
rr_speech_level_t rr_speech_level(float score) {
   score = bounded(score, 0.f, 1.f);
   if (score < .2f) {
      return RR_SPEECH_NONE;
   }
   if (score < .5f) {
      return RR_SPEECH_MAYBE;
   }
   if (score < .65f) {
      return RR_SPEECH_PROBABLY;
   }
   if (score < .85f) {
      return RR_SPEECH_YES;
   }
   return RR_SPEECH_DEFINITELY;
}
const char *rr_speech_level_name(rr_speech_level_t level) {
   switch (level) {
      case RR_SPEECH_NONE:
         return "Not Speech";
      case RR_SPEECH_MAYBE:
         return "Maybe Speech";
      case RR_SPEECH_PROBABLY:
         return "Probably Speech";
      case RR_SPEECH_YES:
         return "Speech";
      case RR_SPEECH_DEFINITELY:
         return "Definitely Speech";
      default:
         return "Unknown";
   }
}

/* Spectral acquisition every 20 ms (16 kHz mono, Hann window).
 * Six independent tracks with separate CW and continuous-carrier tails.
 * Retain inactive tracks for 120s: two familiar-pitch windows reacquire
 * immediately, without retaining the old notch indefinitely. */
#define AN_RATE 16000u
#define AN_WIN 320u
#define AN_HISTORY_WINDOWS 6000u
static void autonotch_coeff(rr_audio_notch_track_t *t,float hz) {
   const float omega=6.283185307179586f*hz/(float)AN_RATE;
   const float cs=cosf(omega),alpha=sinf(omega)/90.f,inv=1.f/(1.f+alpha);
   t->b0=inv;t->b1=-2.f*cs*inv;t->b2=inv;
   t->a1=-2.f*cs*inv;t->a2=(1.f-alpha)*inv;
   t->z1=t->z2=0.f;
   t->hz=hz;
}
void rr_audio_autonotch_init(rr_audio_autonotch_t *n) {
   if (!n) return;
   memset(n,0,sizeof(*n));
   n->cw_enabled=true;
   n->carrier_enabled=true;
   n->cw_tail_ms=n->hold_ms=8000.f;
   n->carrier_tail_ms=45000.f;
   n->cw_detect_ms=60.f; /* minimum tone element after a second CW burst */
   n->carrier_detect_ms=400.f;
   n->max_cw=4;
   n->max_carriers=2;
}
static void autonotch_seen(rr_audio_autonotch_t *n,float hz,bool strong,float peak_power) {
   rr_audio_notch_track_t *t=NULL;
   for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
      rr_audio_notch_track_t *v=&n->tracks[i];
      if(v->hz>0.f && v->age_windows<AN_HISTORY_WINDOWS &&
         fabsf(v->hz-hz)<=16.f) { t=v;break; }
   }
   if(!t) {
      for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
         rr_audio_notch_track_t *v=&n->tracks[i];
         if(v->hz==0.f || v->age_windows>=AN_HISTORY_WINDOWS) {t=v;break;}
      }
   }
   if(!t) return; /* Never evict a live notch to acquire another pitch. */
   const bool remembered=t->hz>0.f && t->age_windows>2 &&
                          t->age_windows<AN_HISTORY_WINDOWS && !t->hold_frames;
   if(!t->hz || fabsf(t->hz-hz)>16.f || t->age_windows>=AN_HISTORY_WINDOWS) {
      memset(t,0,sizeof(*t));
      autonotch_coeff(t,hz);
   }
   /* Do not retune an active IIR without resetting its state. */
   if(remembered) t->history_reacquire=true;
   t->observed=true;
   t->age_windows=0;
   t->peak_power=peak_power;
   if(t->off_windows>=2) t->on_windows=0;
   t->off_windows=0;
   if(t->on_windows<10000) t->on_windows++;
   if(t->on_windows==3 && t->bursts<255) t->bursts++;
   if(strong) {
      if(t->steady_windows<10000) t->steady_windows++;
   } else if(t->steady_windows) {
      t->steady_windows--;
   }
   unsigned mode=0;
   const unsigned cw_windows=(unsigned)ceilf(bounded(n->cw_detect_ms,40.f,2000.f)/20.f);
   const unsigned carrier_windows=(unsigned)ceilf(bounded(n->carrier_detect_ms,100.f,10000.f)/20.f);
   if(n->cw_enabled && t->bursts>=2 && t->on_windows>=cw_windows) mode=1;
   if(n->carrier_enabled && strong && t->steady_windows>=carrier_windows) mode=2;
   /* Remembered notch needs two consecutive windows at the same pitch,
    * not a single random spectral peak. */
   if(!mode && t->history_reacquire && t->on_windows>=2) {
      if(t->mode==1 && n->cw_enabled) mode=1;
      if(t->mode==2 && n->carrier_enabled) mode=2;
   }
   if(!mode && t->hold_frames) {
      if(t->mode==1 && n->cw_enabled) mode=1;
      if(t->mode==2 && n->carrier_enabled) mode=2;
   }
   /* Both limits count only currently held tracks, not remembered/idle
    * candidates; a CW track switching to steady-carrier mode also releases
    * its former quota. Limits do not change the global six-slot ceiling. */
   if(mode) {
      const unsigned limit=mode==1 ? n->max_cw : n->max_carriers;
      unsigned occupied=0;
      for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
         const rr_audio_notch_track_t *other=&n->tracks[i];
         if(other!=t && other->hold_frames && other->mode==mode)
            occupied++;
      }
      if(occupied>=limit) mode=0;
   }
   if(mode) {
      t->history_reacquire=false;
      t->mode=mode;
      const float tail=mode==1 ? n->cw_tail_ms : n->carrier_tail_ms;
      t->hold_frames=(unsigned)(16.f*bounded(tail,100.f,120000.f));
   }
}
static void autonotch_detect(rr_audio_autonotch_t *n) {
   float powers[61]={0.f};
   float total=0.f;
   float weighted[AN_WIN];
   for(unsigned i=0;i<AN_WIN;i++)
      weighted[i]=n->window[i]*(.5f-.5f*cosf(6.283185307179586f*i/(AN_WIN-1)));
   for(unsigned bin=7;bin<=60;bin++) {
      const float coeff=2.f*cosf(6.283185307179586f*bin/AN_WIN);
      float q0=0.f,q1=0.f,q2=0.f;
      for(unsigned i=0;i<AN_WIN;i++) {
         q0=weighted[i]+coeff*q1-q2;q2=q1;q1=q0;
      }
      powers[bin]=fmaxf(0.f,q1*q1+q2*q2-coeff*q1*q2);
      total+=powers[bin];
   }
   for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
      rr_audio_notch_track_t *t=&n->tracks[i];
      t->observed=false;
      if(t->hz>0.f && t->age_windows<AN_HISTORY_WINDOWS) t->age_windows++;
   }
   /* Local maxima allow several simultaneous carriers. Adjacent Goertzel
    * bins are one spectral lobe, never separate notches. */
   if(total>.00001f) {
      for(unsigned bin=7;bin<=60;bin++) {
         const float peak=powers[bin];
         const float left=bin>7 ? powers[bin-1] : 0.f;
         const float right=bin<60 ? powers[bin+1] : 0.f;
         if(peak<=left || peak<right || peak<.07f*total || peak<.001f)
            continue;
         const float main=peak+left+right;
         const float background=fmaxf(0.f,total-main);
         if(main<.18f*total || peak<.16f*background) continue;
         float offset=0.f;
         if(bin>7 && bin<60) {
            const float curvature=left-2.f*peak+right;
            if(fabsf(curvature)>1e-6f)
               offset=bounded(.5f*(left-right)/curvature,-.5f,.5f);
         }
         float hz=50.f*(bin+offset);
         /* Refuse nearly coincident duplicate peaks. */
         bool duplicate=false;
         for(unsigned j=0;j<RR_AUDIO_AUTONOTCH_TRACKS;j++) {
            rr_audio_notch_track_t *t=&n->tracks[j];
            if(t->observed && fabsf(t->hz-hz)<45.f) duplicate=true;
         }
         if(duplicate) continue;
         const bool strong=main>.35f*total && peak>.24f*total;
         autonotch_seen(n,hz,strong,peak);
      }
   }
   /* Shrinking either quota in Properties/RustyScript applies within the
    * next 20ms window. Release the weakest excess tracks, retaining their
    * frequency history for quick reacquisition if capacity returns. */
   for(unsigned mode=1;mode<=2;mode++) {
      const unsigned limit=mode==1 ? n->max_cw : n->max_carriers;
      unsigned count=0;
      for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++)
         if(n->tracks[i].mode==mode && n->tracks[i].hold_frames) count++;
      while(count>limit) {
         rr_audio_notch_track_t *weakest=NULL;
         for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
            rr_audio_notch_track_t *candidate=&n->tracks[i];
            if(candidate->mode!=mode || !candidate->hold_frames) continue;
            if(!weakest || candidate->peak_power<weakest->peak_power)
               weakest=candidate;
         }
         if(!weakest) break;
         weakest->hold_frames=0;
         count--;
      }
   }
   n->active_count=0;
   n->frequency_hz=0.f;
   n->hold_frames=0;
   n->blend=0.f;
   n->cadence_bursts=0;
   for(unsigned i=0;i<RR_AUDIO_AUTONOTCH_TRACKS;i++) {
      rr_audio_notch_track_t *t=&n->tracks[i];
      if(!t->observed) {
         if(t->off_windows<10000) t->off_windows++;
         if(t->off_windows>=2) t->on_windows=0;
         if(t->off_windows>75) t->bursts=0;
         if(t->steady_windows) t->steady_windows--;
      }
      if(t->hold_frames && ((t->mode==1 && n->cw_enabled) ||
                            (t->mode==2 && n->carrier_enabled))) {
         n->active_count++;
         if(t->hold_frames>n->hold_frames) {
            n->hold_frames=t->hold_frames;
            n->frequency_hz=t->hz;
            n->blend=t->blend;
         }
      }
      if(t->bursts>n->cadence_bursts) n->cadence_bursts=t->bursts;
      if(t->mode==1 && !n->cw_enabled) t->hold_frames=0;
      if(t->mode==2 && !n->carrier_enabled) t->hold_frames=0;
   }
   n->candidate_hz=n->frequency_hz;
   n->steady_hz=n->frequency_hz;
}
void rr_audio_autonotch_process(rr_audio_autonotch_t *n,const float *in,float *out,
                                size_t frames,float reduction_db) {
   if(!n || !in || !out) return;
   const float depth=bounded(reduction_db,0.f,60.f);
   const float dry=powf(10.f,-depth/20.f);
   for(size_t i=0;i<frames;i++) {
      const float input=isfinite(in[i]) ? bounded(in[i],-1.f,1.f) : 0.f;
      n->window[n->window_count++]=input;
      if(n->window_count==AN_WIN) {
         autonotch_detect(n);
         n->window_count=0;
      }
      float filtered=input;
      for(unsigned j=0;j<RR_AUDIO_AUTONOTCH_TRACKS;j++) {
         rr_audio_notch_track_t *t=&n->tracks[j];
         if(t->hz<=0.f) continue;
         if(t->hold_frames) t->hold_frames--;
         const bool enabled=(t->mode==1 ? n->cw_enabled : n->carrier_enabled);
         const float target=t->hold_frames && enabled && depth>0.f ? 1.f:0.f;
         t->blend+=(target-t->blend)*(target>t->blend ? .00623f:.00178f);
         if(t->blend<.00001f) continue;
         const float notch=t->b0*filtered+t->z1;
         t->z1=t->b1*filtered-t->a1*notch+t->z2;
         t->z2=t->b2*filtered-t->a2*notch;
         filtered+=t->blend*(1.f-dry)*(notch-filtered);
      }
      out[i]=bounded(filtered,-1.f,1.f);
   }
   /* Legacy status for existing scripts/inspector clients. */
   n->active_count=0;n->hold_frames=0;n->blend=0.f;n->frequency_hz=0.f;
   float strongest_power=-1.f;
   for(unsigned j=0;j<RR_AUDIO_AUTONOTCH_TRACKS;j++) {
      const rr_audio_notch_track_t *t=&n->tracks[j];
      if(t->hold_frames && t->blend>.5f) {
         n->active_count++;
         if(t->peak_power>strongest_power) {
            strongest_power=t->peak_power;
            n->blend=t->blend;n->frequency_hz=t->hz;
         }
         if(t->hold_frames>n->hold_frames) n->hold_frames=t->hold_frames;
      }
   }
}
