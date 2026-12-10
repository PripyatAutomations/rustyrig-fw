// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_ROOM_VOICE_CODEC_H
#define RR_ROOM_VOICE_CODEC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The room bus negotiates ONE codec; encoded packets are relayed without
 * decode/re-encode when DSP is bypassed. Only native codecs actually
 * implemented by the room-voice sender/receiver may be advertised. */
typedef struct {
   const char *id;
   unsigned kbps;   /* nominal mono payload requirement, not link overhead */
   unsigned quality;/* explicit policy, not lexicographic string order */
} rr_room_voice_codec_t;

/* The legacy PCM room path is retired. Return true only after native
 * compressed TX + RX with framing and setup handling are integrated.
 * Core code must not advertise codecs it cannot execute. */
static inline bool rr_room_voice_transport_ready(void) {
   return false;
}

static const rr_room_voice_codec_t rr_room_voice_codecs[] = {
   /* Room voice MUST be compressed on the wire. Highest subjective speech
    * quality first; only negotiate implementations with working TX AND RX. */
   {"opus", 32, 100},
   {"aacv", 32, 80},
   {"oggv", 48, 70}
};

static inline bool rr_room_voice_codec_has(const char *list, const char *id) {
   if (!list || !id || strlen(id) != 4) {
      return false;
   }
   for (const char *p = list; *p;) {
      while (*p == ' ' || *p == '\t') {
         ++p;
      }
      const char *start = p;
      while (*p && *p != ' ' && *p != '\t') {
         ++p;
      }
      if ((size_t)(p - start) == 4 && !memcmp(start, id, 4)) {
         return true;
      }
   }
   return false;
}

/* 0 = unspecified; the caller must supply an independently enforced
 * conservative limit rather than assuming the user's bandwidth is huge.
 * Clients can advertise only codecs whose encode AND decode paths work. */
static inline const rr_room_voice_codec_t *rr_room_voice_choose(
    const char *server_codecs, const char *const *client_lists,
    const unsigned *budgets_kbps, size_t count) {
   const rr_room_voice_codec_t *best = NULL;
   for (unsigned c = 0; c < sizeof(rr_room_voice_codecs) /
                              sizeof(rr_room_voice_codecs[0]); c++) {
      const rr_room_voice_codec_t *candidate = &rr_room_voice_codecs[c];
      if (!rr_room_voice_codec_has(server_codecs, candidate->id)) {
         continue;
      }
      bool common = true;
      for (size_t i = 0; i < count; i++) {
         /* Protocol overhead and jitter margin: bitrate must stay under
          * 80% of the declared budget. Zero budget means unconstrained. */
         if (!rr_room_voice_codec_has(client_lists[i], candidate->id) ||
             (budgets_kbps && budgets_kbps[i] &&
              candidate->kbps * 5 > budgets_kbps[i] * 4)) {
            common = false;
            break;
         }
      }
      if (common && (!best || candidate->quality > best->quality)) {
         best = candidate;
      }
   }
   return best;
}
#endif
