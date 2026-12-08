//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Thread-owned 20 ms PCM mixer; no GTK main-context or GStreamer calls. The sink callback must own its output endpoint independently of GTK and fwdsp's process
 * registry. */
#include <rrclient/audio.engine.h>
#include <string.h>
#include <math.h>
/* A channel edge is a topological connection, not an implicit speaker
 * downmix. Keep this routine headless so rrclient and rrserver share it. */
bool rr_audio_channels_mix_s16(int16_t *output, size_t frames, unsigned sink_channels, const rr_audio_channel_edge_t *edges, size_t edge_count) {
   if (!output || !sink_channels || sink_channels > RR_AUDIO_MAX_DEVICE_CHANNELS || (edge_count && !edges) ||
       frames > SIZE_MAX / (sink_channels * sizeof(int16_t))) {
      return false;
   }
   for (size_t e = 0; e < edge_count; e++) {
      const rr_audio_channel_edge_t *edge = &edges[e];
      if (!edge->pcm || (edge->source_channels != 1 && edge->source_channels != 2) || edge->source_channel >= edge->source_channels ||
          edge->sink_channel >= sink_channels || edge->gain_percent > 200 || (frames && edge->pcm == output)) {
         return false;
      }
   }
   memset(output, 0, frames * sink_channels * sizeof(int16_t));
   /* Accumulate and clip only once, so fan-in is independent of edge order.
    * Saturating on each edge would distort otherwise-cancelling sources. */
   for (size_t f = 0; f < frames; f++) {
      for (unsigned ch = 0; ch < sink_channels; ch++) {
         int64_t sum = 0;
         for (size_t e = 0; e < edge_count; e++) {
            const rr_audio_channel_edge_t *edge = &edges[e];
            if (edge->sink_channel == ch) {
               sum += (int64_t)edge->pcm[f * edge->source_channels + edge->source_channel] * (int64_t)edge->gain_percent;
            }
         }
         int64_t rounded = sum >= 0 ? (sum + 50) / 100 : (sum - 50) / 100;
         output[f * sink_channels + ch] = (int16_t)CLAMP(rounded, INT16_MIN, INT16_MAX);
      }
   }
   return true;
}
bool rr_audio_channels_capture_lane_s16(int16_t *output, const int16_t *stereo, size_t frames, unsigned channel) {
   if (!output || !stereo || channel > 1 || frames > SIZE_MAX / (2u * sizeof(int16_t)) || output == stereo) {
      return false;
   }
   for (size_t i = 0; i < frames; i++) {
      const int16_t sample = stereo[i * 2u + channel];
      output[i * 2u] = sample;
      output[i * 2u + 1u] = sample;
   }
   return true;
}
#define AUDIO_RATE 16000u
#define AUDIO_BLOCK 320u
#define AUDIO_MAX_RATE 48000u
#define AUDIO_MAX_BLOCK (AUDIO_MAX_RATE / 50u)
#define AUDIO_CAPACITY 12000u /* 240ms at 48k, stereo interleaved */
#define PCM_FIR_TAPS 32u
#define PCM_FIR_PHASES 256u
#define PCM_HISTORY 64u
#define AUDIO_PERIOD_US 20000
/* Buffer 80 ms before startup/recovery, with a 240 ms queue ceiling. This absorbs bursty decoder output without depending on GTK scheduling. */
/* Allow up to 240 ms of bursty decoded PCM before dropping the oldest samples. The fixed 160 ms ceiling was discarding bursts that arrived shortly after
 * underflow, forcing unnecessary further rebuffering. */
#define AUDIO_FADE_IN 64u
typedef struct {
   rr_audio_osc_config_t config;
   double phase; /* Cycles, shared by I and Q; never reset on parameter change. */
} oscillator_t;
typedef struct stream {
   struct stream *next;
   char *id;
   char route;
   rr_pcm_stream_format_t source_format;
   int16_t samples[AUDIO_CAPACITY * 2]; /* interleaved L/R, count is frames */
   float history[PCM_HISTORY * 2];      /* producer-side resampler source history */
   float *fir;                          /* 256 phases x 32 taps, allocated on registration */
   uint64_t received;
   uint64_t dropped_frames, starvation_events;
   double source_position;
   size_t head, count;
   bool primed, ever_primed, starved, finishing;
   unsigned fade_in;
   double input_gain[2];
   double input_db[2];
} stream_t;
struct rr_audio_engine {
   GMutex lock;
   uint32_t sample_rate_hz;
   size_t block_frames;
   GThread *thread;
   bool running;
   bool idle_output; /* device sinks require a continuous silent PCM clock */
   stream_t *streams;
   oscillator_t oscillators[RR_AUDIO_OSC_MAX];
   rr_audio_output_fn output;
   void *user;
   rr_audio_output_fn pre_gain_tap;
   void *pre_gain_user;
   rr_audio_engine_stats_t stats;
   int gain[2];
   double mix_gain[2], sink_gain[2];
   double mix_db[2], sink_db[2];
};
static stream_t *find_stream(rr_audio_engine_t *e, const char *id) {
   for (stream_t *s = e->streams; s; s = s->next) {
      if (!strcmp(s->id, id)) {
         return s;
      }
   }

   return NULL;
}

/* All per-stream state lives under e->lock; the output callback runs only after the lock is released. Never wait on fwdsp or GTK under this lock. */
static void tick(rr_audio_engine_t *e, int16_t *stereo, bool *active) {
   const size_t block = e->block_frames;
   /* Analysis/recording take raw routed PCM before per-port trims and master gain. Only the speaker mix consumes input gain adjustments. */
   int32_t raw_accum[AUDIO_MAX_BLOCK * 2] = {0};
   int32_t accum[AUDIO_MAX_BLOCK * 2] = {0};
   *active = false;
   g_mutex_lock(&e->lock);

   for (stream_t *s = e->streams; s; s = s->next) {
      if (s->route == 'M') {
         s->count = s->head = 0;
         s->primed = s->ever_primed = s->starved = false;
         continue;
      }
      /* Registration alone is not audio activity. In particular, an idle
       * rig with a stream but no PCM must not invoke its encoder sink. */
      if (!s->primed && s->finishing && s->count) {
         s->primed = true; /* EOF must not require another 80 ms of input. */
      }

      if (!s->primed) {
         /* Require an 80 ms cushion both at start and after starvation. The old 20 ms recovery threshold immediately exhausted on bursty PCM arrivals, causing
          * repeating short silences even with an on-time mixer clock. */
         size_t threshold = 4u * block;

         if (s->count < threshold) {
            /* Don't mislabel a receiver's initial startup as a dropout. Count subsequent silence separately from the audio clock. */
            if (s->ever_primed) {
               e->stats.underrun_blocks++;
               e->stats.rebuffer_blocks++;

               if (!s->starved) {
                  e->stats.starvation_events++;
                  s->starvation_events++;
               }
               s->starved = true;
            } else {
               e->stats.startup_blocks++;
            }
            continue;
         }
         s->primed = s->ever_primed = true;
         s->starved = false;
         s->fade_in = AUDIO_FADE_IN;
      }

      size_t take = MIN(s->count, block);
      if (take > 0) {
         *active = true;
      }

      if (take < block && !s->finishing) {
         e->stats.underrun_blocks++;

         if (!s->starved) {
            e->stats.starvation_events++;
            s->starvation_events++;
         }
         s->starved = true;
         s->primed = false; /* Refill before resuming, rather than sputtering. */
      }

      for (size_t i = 0; i < take; i++) {
         size_t index = 2 * ((s->head + i) % AUDIO_CAPACITY);
         int32_t left_sample = s->samples[index];
         int32_t right_sample = s->samples[index + 1];
         int32_t fade = AUDIO_FADE_IN;

         if (s->fade_in) {
            fade = AUDIO_FADE_IN - s->fade_in;
            s->fade_in--;
         }

         if (take < block && take > 1 && i >= take - MIN(take, AUDIO_FADE_IN)) {
            fade = fade * (int32_t)(take - i - 1) / (int32_t)MIN(take, AUDIO_FADE_IN);
         }
         left_sample = left_sample * fade / (int32_t)AUDIO_FADE_IN;
         right_sample = right_sample * fade / (int32_t)AUDIO_FADE_IN;

         if (s->route != 'R') {
            raw_accum[2 * i] += left_sample;
            accum[2 * i] += (int32_t)(left_sample * s->input_gain[0]);
         }

         if (s->route != 'L') {
            raw_accum[2 * i + 1] += right_sample;
            accum[2 * i + 1] += (int32_t)(right_sample * s->input_gain[1]);
         }
      }

      s->head = (s->head + take) % AUDIO_CAPACITY;
      s->count -= take;

      if (!s->count && s->finishing) {
         s->primed = false;
      }
   }

   e->stats.blocks++;
   int left = e->gain[0], right = e->gain[1];
   double mix_gain[2] = {e->mix_gain[0], e->mix_gain[1]};
   double sink_gain[2] = {e->sink_gain[0], e->sink_gain[1]};
   rr_audio_output_fn tap = e->pre_gain_tap;
   void *tap_user = e->pre_gain_user;
   g_mutex_unlock(&e->lock);

   /* Analysis and recording must never inherit input trims or RX listening gain. Clip the raw sum for taps, and independently gain the speaker mix. The tap
    * runs outside the engine lock like the speaker callback. */
   int16_t before_gain[AUDIO_MAX_BLOCK * 2];

   for (size_t i = 0; i < block * 2; i++) {
      before_gain[i] = (int16_t)CLAMP(raw_accum[i], INT16_MIN, INT16_MAX);
   }

   if (*active && tap) {
      tap(before_gain, block, tap_user);
   }

   for (size_t i = 0; i < block * 2; i++) {
      /* Mixer output trim and sink input trim are independent and do not affect the pre-listening-gain recording/analysis tap. */
      double port_gain = mix_gain[i & 1] * sink_gain[i & 1];
      double scaled = (double)accum[i] * port_gain * ((i & 1) ? right : left) / 100.;
      stereo[i] = (int16_t)CLAMP(scaled, INT16_MIN, INT16_MAX);
   }
}

static gpointer audio_thread(gpointer data) {
   rr_audio_engine_t *e = data;
   gint64 deadline = g_get_monotonic_time() + AUDIO_PERIOD_US;

   for (;;) {
      gint64 now = g_get_monotonic_time();

      if (now < deadline) {
         g_usleep((gulong)(deadline - now));
      }
      now = g_get_monotonic_time();
      g_mutex_lock(&e->lock);
      bool running = e->running;
      bool idle_output = e->idle_output;

      if (now - deadline >= 5000) {
         e->stats.late_ticks++;
         e->stats.max_late_us = MAX(e->stats.max_late_us, (uint64_t)(now - deadline));
      }
      uint64_t elapsed = now > deadline ? (uint64_t)(now - deadline) / AUDIO_PERIOD_US : 0;
      e->stats.skipped_blocks += elapsed;
      g_mutex_unlock(&e->lock);

      if (!running) {
         break;
      }
      deadline += (elapsed + 1) * AUDIO_PERIOD_US;
      int16_t pcm[AUDIO_MAX_BLOCK * 2];
      bool active;
      tick(e, pcm, &active);

      if ((active || idle_output) && e->output) {
         e->output(pcm, e->block_frames, e->user);
      }
   }

   return NULL;
}

rr_audio_engine_t *rr_audio_engine_new_rate(uint32_t rate, rr_audio_output_fn fn, void *user) {
   /* This engine's output rate is immutable. Additional source rates must be converted before entering its bounded input queues. */
   if (rate != 16000u && rate != 44100u && rate != 48000u) {
      return NULL;
   }
   rr_audio_engine_t *e = g_new0(rr_audio_engine_t, 1);
   g_mutex_init(&e->lock);
   e->sample_rate_hz = rate;
   e->block_frames = rate / 50u; /* 20 ms at either supported clock */
   e->gain[0] = e->gain[1] = 100;
   e->mix_gain[0] = e->mix_gain[1] = 1.;
   e->sink_gain[0] = e->sink_gain[1] = 1.;
   e->output = fn;
   e->user = user;

   return e;
}

rr_audio_engine_t *rr_audio_engine_new(rr_audio_output_fn fn, void *user) {
   return rr_audio_engine_new_rate(AUDIO_RATE, fn, user);
}

uint32_t rr_audio_engine_sample_rate(const rr_audio_engine_t *e) {
   return e ? e->sample_rate_hz : 0;
}

void rr_audio_engine_set_idle_output(rr_audio_engine_t *e, bool enabled) {
   if (!e) {
      return;
   }
   g_mutex_lock(&e->lock);
   e->idle_output = enabled;
   g_mutex_unlock(&e->lock);
}
void rr_audio_engine_set_pre_gain_tap(rr_audio_engine_t *e, rr_audio_output_fn tap, void *user) {
   if (!e) {
      return;
   }
   g_mutex_lock(&e->lock);
   e->pre_gain_tap = tap;
   e->pre_gain_user = user;
   g_mutex_unlock(&e->lock);
}

bool rr_audio_engine_start(rr_audio_engine_t *e) {
   if (!e) {
      return false;
   }
   g_mutex_lock(&e->lock);

   if (e->thread) {
      g_mutex_unlock(&e->lock);

      return true;
   }
   e->running = true;
   e->thread = g_thread_try_new("rr-audio", audio_thread, e, NULL);

   if (!e->thread) {
      e->running = false;
   }
   bool ok = e->thread != NULL;
   g_mutex_unlock(&e->lock);

   return ok;
}

void rr_audio_engine_stop(rr_audio_engine_t *e) {
   if (!e) {
      return;
   }
   g_mutex_lock(&e->lock);
   e->running = false;
   GThread *thread = e->thread;
   e->thread = NULL;
   g_mutex_unlock(&e->lock);

   if (thread) {
      g_thread_join(thread);
   }
}

void rr_audio_engine_free(rr_audio_engine_t *e) {
   if (!e) {
      return;
   }
   rr_audio_engine_stop(e);
   stream_t *s = e->streams;
   while (s) {
      stream_t *next = s->next;
      g_free(s->id);
      g_free(s->fir);
      g_free(s);
      s = next;
   }
   g_mutex_clear(&e->lock);
   g_free(e);
}

bool rr_audio_engine_osc_set(rr_audio_engine_t *e, unsigned slot, const rr_audio_osc_config_t *cfg) {
   if (!e || !cfg || slot < 1 || slot > RR_AUDIO_OSC_MAX) {
      return false;
   }
   /* Deleting a generator may supply a zeroed configuration. */
   if (cfg->active && (!isfinite(cfg->frequency_hz) || cfg->frequency_hz < 0. || cfg->frequency_hz >= 48000. * .45 || !isfinite(cfg->level_db) ||
                       cfg->level_db < -90. || cfg->level_db > 0. || cfg->waveform > 3 || !strchr("MIQS", cfg->route) || !cfg->route)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   e->oscillators[slot - 1].config = *cfg;
   if (!cfg->active) {
      e->oscillators[slot - 1].phase = 0.;
   }
   g_mutex_unlock(&e->lock);
   return true;
}
/* Pull-based oscillator source: no implicit playback, TX or PTT. A consumer
 * chooses when/how many frames to request and where to connect the I/Q pins.
 * Returning interleaved I,Q allows independent downstream audio connections.
 */
/* Generate a time interval from an immutable starting phase.  Multiple
 * sinks share the same oscillator timeline, never duplicate its advancement. */
static void osc_render_samples(const rr_audio_osc_config_t *cfg, double phase, uint32_t rate, int16_t *iq, size_t frames) {
   const double step = cfg->frequency_hz / (double)rate;
   const double amplitude = 32767. * pow(10., cfg->level_db / 20.);
   for (size_t j = 0; j < frames; j++) {
      double qphase = phase + .25;
      if (qphase >= 1.) {
         qphase -= 1.;
      }
      double in, quad;
      switch (cfg->waveform) {
         case 1:
            in = phase < .5 ? 1. : -1.;
            quad = qphase < .5 ? 1. : -1.;
            break;
         case 2:
            in = 1. - 4. * fabs(phase - .5);
            quad = 1. - 4. * fabs(qphase - .5);
            break;
         case 3:
            in = 2. * phase - 1.;
            quad = 2. * qphase - 1.;
            break;
         default:
            in = sin(2. * G_PI * phase);
            quad = sin(2. * G_PI * qphase);
            break;
      }
      iq[2 * j] = (int16_t)lrint(amplitude * in);
      iq[2 * j + 1] = (int16_t)lrint(amplitude * quad);
      phase += step;
      if (phase >= 1.) {
         phase -= floor(phase);
      }
   }
}
bool rr_audio_engine_osc_render_rate(rr_audio_engine_t *e, unsigned slot, uint32_t rate_hz, int16_t *iq, size_t frames) {
   if (!e || !iq || !frames || frames > 4096 || slot < 1 || slot > RR_AUDIO_OSC_MAX || (rate_hz != 16000 && rate_hz != 44100 && rate_hz != 48000)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   oscillator_t *osc = &e->oscillators[slot - 1];
   const rr_audio_osc_config_t cfg = osc->config;
   if (!cfg.active || cfg.frequency_hz >= rate_hz * .45) {
      g_mutex_unlock(&e->lock);
      return false;
   }
   osc_render_samples(&cfg, osc->phase, rate_hz, iq, frames);
   osc->phase = fmod(osc->phase + cfg.frequency_hz * ((double)frames / (double)rate_hz), 1.);
   g_mutex_unlock(&e->lock);
   return true;
}
/* One 20-ms phase interval for both 16k and HQ destinations. */
bool rr_audio_engine_osc_render_dual(rr_audio_engine_t *e, unsigned slot, int16_t *low, int16_t *high, uint32_t high_rate) {
   if (!e || slot < 1 || slot > RR_AUDIO_OSC_MAX || (!low && !high) || (high && high_rate != 44100 && high_rate != 48000)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   oscillator_t *osc = &e->oscillators[slot - 1];
   const rr_audio_osc_config_t cfg = osc->config;
   if (!cfg.active || (low && cfg.frequency_hz >= 16000. * .45) || (high && cfg.frequency_hz >= high_rate * .45)) {
      g_mutex_unlock(&e->lock);
      return false;
   }
   const double phase = osc->phase;
   if (low) {
      osc_render_samples(&cfg, phase, 16000, low, 320);
   }
   if (high) {
      osc_render_samples(&cfg, phase, high_rate, high, high_rate / 50);
   }
   osc->phase = fmod(phase + cfg.frequency_hz * .020, 1.);
   g_mutex_unlock(&e->lock);
   return true;
}
bool rr_audio_engine_osc_render(rr_audio_engine_t *e, unsigned slot, int16_t *iq, size_t frames) {
   return e && rr_audio_engine_osc_render_rate(e, slot, e->sample_rate_hz, iq, frames);
}

bool rr_audio_engine_osc_get(rr_audio_engine_t *e, unsigned slot, rr_audio_osc_config_t *cfg) {
   if (!e || !cfg || slot < 1 || slot > RR_AUDIO_OSC_MAX) {
      return false;
   }
   g_mutex_lock(&e->lock);
   *cfg = e->oscillators[slot - 1].config;
   g_mutex_unlock(&e->lock);
   return true;
}

bool rr_pcm_stream_format_valid(const rr_pcm_stream_format_t *format) {
   return format && format->sample_rate_hz >= 8000 && format->sample_rate_hz <= 192000 && (format->channels == 1 || format->channels == 2) &&
          (format->format == RR_PCM_S16LE || format->format == RR_PCM_F32LE);
}

bool rr_audio_engine_add_stream_format(rr_audio_engine_t *e, const char *id, const rr_pcm_stream_format_t *format) {
   if (!e || !id || !*id || !rr_pcm_stream_format_valid(format)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);
   bool present = s != NULL;

   if (present) {
      if (s->source_format.sample_rate_hz != format->sample_rate_hz || s->source_format.channels != format->channels ||
          s->source_format.format != format->format) {
         g_mutex_unlock(&e->lock);

         return false;
      }
   } else {
      s = g_new0(stream_t, 1);
      s->id = g_strdup(id);
      s->source_format = *format;

      if (format->sample_rate_hz != e->sample_rate_hz) {
         s->fir = g_new(float, PCM_FIR_PHASES *PCM_FIR_TAPS);
         /* Hann-windowed 32-tap bandlimited converter; for downsampling lower the cutoff before decimation to prevent aliases. The coefficients are calculated
          * ONCE per source, not by the mixer. */
         const double pi = G_PI;
         const double ratio = (double)e->sample_rate_hz / format->sample_rate_hz;
         const double cutoff = 0.47 * MIN(1., ratio);

         for (unsigned phase = 0; phase < PCM_FIR_PHASES; phase++) {
            double fraction = (double)phase / PCM_FIR_PHASES;
            double total = 0.;

            for (unsigned tap = 0; tap < PCM_FIR_TAPS; tap++) {
               double x = (double)tap - 15. - fraction;
               double window = 0.5 + 0.5 * cos(pi * x / 16.);

               if (fabs(x) > 16.) {
                  window = 0.;
               }
               double sinc = fabs(x) < 1e-10 ? 2. * cutoff : sin(2. * pi * cutoff * x) / (pi * x);
               double value = sinc * window;
               s->fir[phase * PCM_FIR_TAPS + tap] = (float)value;
               total += value;
            }

            if (fabs(total) < 1e-10) {
               total = 1.;
            }

            for (unsigned tap = 0; tap < PCM_FIR_TAPS; tap++) {
               s->fir[phase * PCM_FIR_TAPS + tap] /= (float)total;
            }
         }
      }
      s->route = 'S';
      s->input_gain[0] = s->input_gain[1] = 1.0;
      s->next = e->streams;
      e->streams = s;
   }
   g_mutex_unlock(&e->lock);

   return true;
}

bool rr_audio_engine_add_stream(rr_audio_engine_t *e, const char *id) {
   if (!e) {
      return false;
   }
   const rr_pcm_stream_format_t native = {e->sample_rate_hz, 1, RR_PCM_S16LE};

   return rr_audio_engine_add_stream_format(e, id, &native);
}

bool rr_audio_engine_stream_format(rr_audio_engine_t *e, const char *id, rr_pcm_stream_format_t *format) {
   if (!e || !id || !format) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s) {
      *format = s->source_format;
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

bool rr_audio_engine_stream_status(rr_audio_engine_t *e, const char *id, rr_audio_stream_status_t *status) {
   if (!e || !id || !status) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s) {
      *status = (rr_audio_stream_status_t){.source = s->source_format,
                                           .mixer_rate_hz = e->sample_rate_hz,
                                           .queued_frames = s->count,
                                           .dropped_frames = s->dropped_frames,
                                           .starvation_events = s->starvation_events,
                                           .resampling = s->fir != NULL,
                                           .route = s->route};
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

void rr_audio_engine_remove_stream(rr_audio_engine_t *e, const char *id) {
   if (!e || !id) {
      return;
   }
   g_mutex_lock(&e->lock);
   stream_t **slot = &e->streams;
   while (*slot) {
      if (!strcmp((*slot)->id, id)) {
         stream_t *s = *slot;
         *slot = s->next;
         g_free(s->id);
         g_free(s->fir);
         g_free(s);
         break;
      }
      slot = &(*slot)->next;
   }
   g_mutex_unlock(&e->lock);
}

/* The queue is in the immutable output-clock domain. All work here is performed by the PRODUCER, never inside tick() or the output callback. */
static void enqueue_stereo(rr_audio_engine_t *e, stream_t *s, float l, float r) {
   size_t max = 12u * e->block_frames;

   if (s->count == max) {
      s->head = (s->head + 1) % AUDIO_CAPACITY;
      s->count--;
      e->stats.overflow_samples++;
      s->dropped_frames++;
   }
   size_t index = (s->head + s->count) % AUDIO_CAPACITY;
   s->samples[2 * index] = (int16_t)CLAMP(l, (float)INT16_MIN, (float)INT16_MAX);
   s->samples[2 * index + 1] = (int16_t)CLAMP(r, (float)INT16_MIN, (float)INT16_MAX);
   s->count++;
   e->stats.max_queued_samples = MAX(e->stats.max_queued_samples, s->count);
}

static void converter_feed(rr_audio_engine_t *e, stream_t *s, float l, float r) {
   uint64_t n = s->received++;
   size_t h = 2 * (n % PCM_HISTORY);
   s->history[h] = l;
   s->history[h + 1] = r;
   double step = (double)s->source_format.sample_rate_hz / e->sample_rate_hz;
   /* 16 source frames of lookahead for the symmetric FIR. */
   while (s->source_position + 16. <= (double)n + 1e-9) {
      uint64_t center = (uint64_t)s->source_position;
      double fraction = s->source_position - (double)center;
      unsigned phase = MIN(PCM_FIR_PHASES - 1, (unsigned)(fraction * PCM_FIR_PHASES + .5));
      const float *weights = s->fir + phase * PCM_FIR_TAPS;
      double mixed_l = 0., mixed_r = 0.;

      for (unsigned tap = 0; tap < PCM_FIR_TAPS; tap++) {
         int64_t at = (int64_t)center + (int64_t)tap - 15;

         if (at < 0 || (uint64_t)at >= s->received) {
            continue;
         }
         size_t pos = 2 * ((uint64_t)at % PCM_HISTORY);
         mixed_l += weights[tap] * s->history[pos];
         mixed_r += weights[tap] * s->history[pos + 1];
      }

      enqueue_stereo(e, s, (float)mixed_l, (float)mixed_r);
      s->source_position += step;
   }
}

static void converter_reset(stream_t *s) {
   memset(s->history, 0, sizeof(s->history));
   s->received = 0;
   s->source_position = 0.;
}

bool rr_audio_engine_push_pcm(rr_audio_engine_t *e, const char *id, const void *interleaved, size_t frames) {
   if (!e || !id || !interleaved || !frames) {
      return false;
   }

   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   /* No routed output: intentionally discard producer PCM, not an overrun.
    * Avoid filling a queue that nobody consumes or charging drop counters. */
   if (s && s->route == 'M') {
      g_mutex_unlock(&e->lock);
      return false;
   }
   if (!s || s->finishing) {
      g_mutex_unlock(&e->lock);

      return false;
   }
   rr_pcm_stream_format_t format = s->source_format;
   const size_t stride = (size_t)format.channels * (format.format == RR_PCM_S16LE ? sizeof(int16_t) : sizeof(float));
   if (!stride || frames > SIZE_MAX / stride) {
      g_mutex_unlock(&e->lock);
      return false;
   }
   e->stats.push_calls++;
   e->stats.pushed_samples += frames;
   e->stats.max_push_samples = MAX(e->stats.max_push_samples, frames);
   /* Converting minutes of PCM under the mixer lock is wasted work: the
    * output queue only retains 240 ms. Skip the oldest producer frames
    * before FIR processing, just as the legacy native PCM push does. */
   size_t source_limit = 12u * ((size_t)format.sample_rate_hz / 50u);
   if (frames > source_limit) {
      size_t skipped = frames - source_limit;
      uint64_t lost = (uint64_t)skipped / format.sample_rate_hz * e->sample_rate_hz +
                      ((uint64_t)skipped % format.sample_rate_hz) * e->sample_rate_hz / format.sample_rate_hz;
      /* Replacing the queue discards both the skipped incoming history
       * and any frames that were buffered before this burst. Count both. */
      uint64_t discarded = (uint64_t)s->count;
      e->stats.overflow_samples += lost + discarded;
      s->dropped_frames += lost + discarded;
      s->head = s->count = 0;
      s->primed = s->ever_primed = s->starved = false;
      s->fade_in = 0;
      converter_reset(s);
      interleaved = (const guint8 *)interleaved + skipped * stride;
      frames = source_limit;
   }

   for (size_t i = 0; i < frames; i++) {
      float l, r;

      if (format.format == RR_PCM_S16LE) {
         const int16_t *pcm = interleaved;
         l = pcm[i * format.channels];
         r = format.channels == 2 ? pcm[i * 2 + 1] : l;
      } else {
         const float *pcm = interleaved;
         l = CLAMP(isfinite(pcm[i * format.channels]) ? pcm[i * format.channels] * 32768.f : 0.f, -32768.f, 32767.f);
         r = format.channels == 2 ? CLAMP(isfinite(pcm[i * 2 + 1]) ? pcm[i * 2 + 1] * 32768.f : 0.f, -32768.f, 32767.f) : l;
      }

      if (s->fir) {
         converter_feed(e, s, l, r);
      } else {
         enqueue_stereo(e, s, l, r);
      }
   }

   g_mutex_unlock(&e->lock);

   return true;
}

bool rr_audio_engine_push(rr_audio_engine_t *e, const char *id, const int16_t *pcm, size_t count) {
   if (!e || !id || !pcm || !count) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   /* An unpatched output is idle, not congested or losing audio. */
   if (s && s->route == 'M') {
      g_mutex_unlock(&e->lock);
      return false;
   }
   if (!s || s->source_format.format != RR_PCM_S16LE || s->source_format.channels != 1 || s->fir || s->finishing) {
      g_mutex_unlock(&e->lock);

      return false;
   }
   e->stats.push_calls++;
   e->stats.pushed_samples += count;
   e->stats.max_push_samples = MAX(e->stats.max_push_samples, count);
   /* Skip the part of a burst that cannot survive the queue ceiling. */
   size_t max = 12u * e->block_frames;

   if (count > max) {
      e->stats.overflow_samples += count - max;
      pcm += count - max;
      count = max;
   }

   for (size_t i = 0; i < count; i++) {
      enqueue_stereo(e, s, pcm[i], pcm[i]);
   }

   g_mutex_unlock(&e->lock);

   return true;
}

bool rr_audio_engine_route(rr_audio_engine_t *e, const char *id, char route) {
   if (!e || !id || !strchr("LRSM", route)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   /* Routing a stream to the same destination is a no-op. Previously
    * it flushed live PCM/FIR state and sounded like a reconnect whenever
    * an unrelated graph edit redundantly reapplied the saved route. */
   if (s && s->route != route) {
      s->route = route;
      s->count = s->head = 0;
      s->primed = s->ever_primed = s->starved = false;
      s->fade_in = 0;
      converter_reset(s);
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

void rr_audio_engine_stats(rr_audio_engine_t *e, rr_audio_engine_stats_t *out, bool reset) {
   if (!e || !out) {
      return;
   }
   g_mutex_lock(&e->lock);
   *out = e->stats;

   if (reset) {
      memset(&e->stats, 0, sizeof(e->stats));
   }
   g_mutex_unlock(&e->lock);
}

void rr_audio_engine_finish_stream(rr_audio_engine_t *e, const char *id) {
   if (!e || !id) {
      return;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s && !s->finishing) {
      /* Drain the FIR's 16-frame lookahead with silence. Preserve finite playback's actual tail instead of losing the final millisecond. */
      if (s->fir) {
         for (unsigned i = 0; i < 16; i++) {
            converter_feed(e, s, 0.f, 0.f);
         }
      }
      s->finishing = true;
   }
   g_mutex_unlock(&e->lock);
}

size_t rr_audio_engine_pending(rr_audio_engine_t *e, const char *id) {
   if (!e || !id) {
      return 0;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);
   size_t queued = s ? s->count : 0;
   g_mutex_unlock(&e->lock);

   return queued;
}

bool rr_audio_engine_input_gain(rr_audio_engine_t *e, const char *id, unsigned channel, double db) {
   if (!e || !id || channel >= 2 || !isfinite(db) || db < -60 || db > 12) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s) {
      s->input_db[channel] = db;
      s->input_gain[channel] = pow(10.0, db / 20.0);
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

double rr_audio_engine_input_gain_get(rr_audio_engine_t *e, const char *id, unsigned channel) {
   if (!e || !id || channel >= 2) {
      return 0.0;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);
   double db = s ? s->input_db[channel] : 0.0;
   g_mutex_unlock(&e->lock);

   return db;
}

bool rr_audio_engine_route_preserve(rr_audio_engine_t *e, const char *id, char route) {
   if (!e || !id || !strchr("LRSM", route)) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s) {
      s->route = route;
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

bool rr_audio_engine_reset_stream(rr_audio_engine_t *e, const char *id) {
   if (!e || !id) {
      return false;
   }
   g_mutex_lock(&e->lock);
   stream_t *s = find_stream(e, id);

   if (s) {
      s->finishing = s->primed = s->ever_primed = s->starved = false;
      s->head = s->count = s->fade_in = 0;
      converter_reset(s);
   }
   g_mutex_unlock(&e->lock);

   return s != NULL;
}

void rr_audio_engine_gains(rr_audio_engine_t *e, int left_percent, int right_percent) {
   if (!e) {
      return;
   }
   g_mutex_lock(&e->lock);
   e->gain[0] = CLAMP(left_percent, 0, 200);
   e->gain[1] = CLAMP(right_percent, 0, 200);
   g_mutex_unlock(&e->lock);
}
void rr_audio_engine_gain(rr_audio_engine_t *e, unsigned channel, int percent) {
   if (!e || channel > 1) {
      return;
   }
   g_mutex_lock(&e->lock);
   /* Server route gains allow 0..200%; retain the same range in the shared mixer. */
   e->gain[channel] = CLAMP(percent, 0, 200);
   g_mutex_unlock(&e->lock);
}

bool rr_audio_engine_port_gain(rr_audio_engine_t *e, bool sink_input, unsigned channel, double db) {
   if (!e || channel > 1 || !isfinite(db) || db < -60 || db > 12) {
      return false;
   }
   g_mutex_lock(&e->lock);
   double *values = sink_input ? e->sink_gain : e->mix_gain;
   double *decibels = sink_input ? e->sink_db : e->mix_db;
   decibels[channel] = db;
   values[channel] = pow(10.0, db / 20.0);
   g_mutex_unlock(&e->lock);

   return true;
}

double rr_audio_engine_port_gain_get(rr_audio_engine_t *e, bool sink_input, unsigned channel) {
   if (!e || channel > 1) {
      return 0.;
   }
   g_mutex_lock(&e->lock);
   double db = (sink_input ? e->sink_db : e->mix_db)[channel];
   g_mutex_unlock(&e->lock);

   return db;
}
