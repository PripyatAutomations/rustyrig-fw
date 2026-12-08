// SPDX-License-Identifier: GPL-2.0-only
/* Small, GTK-free 16-kHz soundboard voice mixer. This is presentation PCM,
 * not a new audio route or a PTT source. The owner runs it on the core loop;
 * assigned pad clips are immutable, reference-counted GBytes. */
#ifndef RRCLIENT_SOUNDBOARD_MIX_H
#define RRCLIENT_SOUNDBOARD_MIX_H
#include <glib.h>
#include <stdint.h>
#include <string.h>

#define RR_SOUNDBOARD_VOICES_MAX 32u
#define RR_SOUNDBOARD_VOICES_DEFAULT 16u
#define RR_SOUNDBOARD_VOICE_FADE 160u /* 10 ms at 16 kHz */
typedef struct {
   GBytes *pcm;
   guint64 frames, cursor, order;
   unsigned channels, pad;
   gint16 last_l, last_r, tail_l, tail_r;
   unsigned tail_frames;
} rr_soundboard_voice_t;
typedef struct {
   rr_soundboard_voice_t voice[RR_SOUNDBOARD_VOICES_MAX];
   guint64 sequence;
   unsigned limit;
} rr_soundboard_voices_t;

static inline unsigned rr_soundboard_voices_limit(const rr_soundboard_voices_t *m) {
   return m && m->limit ? CLAMP(m->limit, 1u, RR_SOUNDBOARD_VOICES_MAX) : RR_SOUNDBOARD_VOICES_DEFAULT;
}
static inline void rr_soundboard_voices_clear(rr_soundboard_voices_t *m) {
   if (!m) return;
   for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++) {
      g_clear_pointer(&m->voice[i].pcm, g_bytes_unref);
      memset(&m->voice[i], 0, sizeof(m->voice[i]));
   }
}
static inline unsigned rr_soundboard_voices_count(const rr_soundboard_voices_t *m) {
   unsigned n = 0;
   if (m) for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
      n += m->voice[i].pcm != NULL;
   return n;
}
static inline gboolean rr_soundboard_voices_active(const rr_soundboard_voices_t *m) {
   if (!m) return FALSE;
   for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
      if (m->voice[i].pcm || m->voice[i].tail_frames) return TRUE;
   return FALSE;
}
static inline void rr_soundboard_voices_stop_pad(rr_soundboard_voices_t *m, unsigned pad) {
   if (!m) return;
   for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++) {
      rr_soundboard_voice_t *v = &m->voice[i];
      if (!v->pcm || (pad && v->pad != pad)) continue;
      v->tail_l = v->last_l;
      v->tail_r = v->last_r;
      v->tail_frames = RR_SOUNDBOARD_VOICE_FADE;
      g_clear_pointer(&v->pcm, g_bytes_unref);
   }
}
/* Lowering a running board's voice cap gracefully retires its oldest
 * voices; the remaining 10ms tails are mixed with current output. */
static inline void rr_soundboard_voices_set_limit(rr_soundboard_voices_t *m, unsigned limit) {
   if (!m) return;
   m->limit = CLAMP(limit, 1u, RR_SOUNDBOARD_VOICES_MAX);
   while (rr_soundboard_voices_count(m) > m->limit) {
      rr_soundboard_voice_t *old = NULL;
      for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
         if (m->voice[i].pcm && (!old || m->voice[i].order < old->order))
            old = &m->voice[i];
      if (!old) break;
      old->tail_l = old->last_l;
      old->tail_r = old->last_r;
      old->tail_frames = RR_SOUNDBOARD_VOICE_FADE;
      g_clear_pointer(&old->pcm, g_bytes_unref);
   }
}
static inline gboolean rr_soundboard_voices_start(rr_soundboard_voices_t *m,
                                                   unsigned pad, GBytes *pcm,
                                                   unsigned channels, guint64 frames) {
   if (!m || !pad || !pcm || (channels != 1 && channels != 2) || !frames ||
       frames > G_MAXSIZE / (channels * sizeof(gint16)) ||
       g_bytes_get_size(pcm) < frames * channels * sizeof(gint16))
      return FALSE;
   unsigned chosen = RR_SOUNDBOARD_VOICES_MAX;
   unsigned active = rr_soundboard_voices_count(m);
   guint64 oldest = G_MAXUINT64;
   if (active < rr_soundboard_voices_limit(m)) {
      for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
         if (!m->voice[i].pcm && !m->voice[i].tail_frames) {
            chosen = i;
            break;
         }
   }
   if (chosen == RR_SOUNDBOARD_VOICES_MAX) {
      /* Full polyphony: retire the oldest voice; fade its last sample
       * under the new voice's attack, never leave a hard edge. */
      for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
         if (m->voice[i].pcm && m->voice[i].order < oldest) {
            chosen = i;
            oldest = m->voice[i].order;
         }
      /* A slot containing only a fading tail is reusable as a last resort. */
      if (chosen == RR_SOUNDBOARD_VOICES_MAX) {
         for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++)
            if (!m->voice[i].pcm) {
               chosen = i;
               break;
            }
      }
   }
   if (chosen == RR_SOUNDBOARD_VOICES_MAX) return FALSE;
   rr_soundboard_voice_t *v = &m->voice[chosen];
   gint16 tail_l = v->pcm ? v->last_l : v->tail_l;
   gint16 tail_r = v->pcm ? v->last_r : v->tail_r;
   g_clear_pointer(&v->pcm, g_bytes_unref);
   memset(v, 0, sizeof(*v));
   if (tail_l || tail_r) {
      v->tail_l = tail_l;
      v->tail_r = tail_r;
      v->tail_frames = RR_SOUNDBOARD_VOICE_FADE;
   }
   v->pcm = g_bytes_ref(pcm);
   v->frames = frames;
   v->channels = channels;
   v->pad = pad;
   v->order = ++m->sequence;
   return TRUE;
}
static inline gint16 rr_soundboard_limit_sample(gint64 n) {
   /* Exact unity at ordinary levels, progressively soft-limit summed
    * voices above 28k, rather than wrapping signed 16-bit on overlap. */
   const gint64 x = n < 0 ? -n : n;
   const gint64 peak = x <= 28000 ? x : 28000 + 4767 * (x - 28000) / (4767 + x - 28000);
   return (gint16)(n < 0 ? -peak : peak);
}
static inline gint16 rr_soundboard_read_s16le(const guint8 *bytes) {
   guint16 sample;
   memcpy(&sample, bytes, sizeof(sample));
   return (gint16)GUINT16_FROM_LE(sample);
}
static inline gboolean rr_soundboard_voices_mix(rr_soundboard_voices_t *m, gint16 *out_l,
                                                  gint16 *out_r, unsigned frames,
                                                  gboolean right_connected) {
   if (!m || !out_l || !out_r || frames > 320) return FALSE;
   memset(out_l, 0, frames * sizeof(*out_l));
   memset(out_r, 0, frames * sizeof(*out_r));
   if (!rr_soundboard_voices_active(m)) return FALSE;
   for (unsigned f = 0; f < frames; f++) {
      gint64 lsum = 0, rsum = 0;
      for (unsigned i = 0; i < RR_SOUNDBOARD_VOICES_MAX; i++) {
         rr_soundboard_voice_t *v = &m->voice[i];
         if (v->pcm && v->cursor < v->frames) {
            const guint8 *raw = g_bytes_get_data(v->pcm, NULL);
            const guint8 *s = raw + v->cursor * v->channels * sizeof(gint16);
            const gint32 l = rr_soundboard_read_s16le(s);
            const gint32 r = v->channels == 2 ? rr_soundboard_read_s16le(s + 2) : 0;
            const gint32 mono = v->channels == 2 && !right_connected ? (l + r) / 2 : l;
            const guint64 remaining = v->frames - 1 - v->cursor;
            const guint64 fade = MIN((guint64)RR_SOUNDBOARD_VOICE_FADE,
                                       MIN(v->cursor, remaining));
            v->last_l = (gint16)(mono * (gint32)fade / RR_SOUNDBOARD_VOICE_FADE);
            v->last_r = (gint16)(r * (gint32)fade / RR_SOUNDBOARD_VOICE_FADE);
            lsum += v->last_l;
            rsum += v->last_r;
            v->cursor++;
            if (v->cursor == v->frames) g_clear_pointer(&v->pcm, g_bytes_unref);
         }
         if (v->tail_frames) {
            lsum += (gint32)v->tail_l * (gint32)v->tail_frames / RR_SOUNDBOARD_VOICE_FADE;
            rsum += (gint32)v->tail_r * (gint32)v->tail_frames / RR_SOUNDBOARD_VOICE_FADE;
            v->tail_frames--;
         }
      }
      out_l[f] = rr_soundboard_limit_sample(lsum);
      out_r[f] = rr_soundboard_limit_sample(rsum);
   }
   return TRUE;
}
#endif
