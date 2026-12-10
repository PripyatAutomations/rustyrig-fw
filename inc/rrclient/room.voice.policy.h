// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_ROOM_VOICE_POLICY_H
#define RR_ROOM_VOICE_POLICY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* Room voice is deliberately disjoint from radio/SDR audio. Eligibility is
 * checked on the server even when the client suppresses the block. */
static inline bool rr_room_voice_eligible(const char *room, bool has_vfos) {
   if (!room || (room[0] != '#' && room[0] != '&') ||
       !room[1] || has_vfos || strlen(room) >= 128) {
      return false;
   }
   for (const char *p = room; *p; ++p) {
      if (!strncasecmp(p, "-rig", 4) || !strncasecmp(p, "-sdr", 4)) {
         return false;
      }
   }
   if (!strncasecmp(room, "#sdr-", 5)) {
      return false;
   }
   return true;
}

/* Stable graph identity, including the server profile, to avoid collisions
 * when multiple connected servers have a room with the same human name. */
static inline bool rr_room_voice_node_id(char out[64], const char *profile,
                                         const char *room) {
   if (!out || !profile || !room || !*room) {
      return false;
   }
   uint64_t hash = UINT64_C(14695981039346656037);
   for (const unsigned char *p = (const unsigned char *)profile; *p; ++p) {
      hash = (hash ^ *p) * UINT64_C(1099511628211);
   }
   hash = (hash ^ 0) * UINT64_C(1099511628211);
   for (const unsigned char *p = (const unsigned char *)room; *p; ++p) {
      unsigned char folded = *p >= 'A' && *p <= 'Z' ? *p + ('a' - 'A') : *p;
      hash = (hash ^ folded) * UINT64_C(1099511628211);
   }
   return snprintf(out, 64, "room.voice.%016llx",
                   (unsigned long long)hash) > 0;
}
#endif
