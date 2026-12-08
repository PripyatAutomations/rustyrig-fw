// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_SOUNDBOARD_H
#define RRCLIENT_SOUNDBOARD_H
#include <stdbool.h>
#include <stdint.h>
#include <librustyaxe/core.h>
#define RR_SOUNDBOARD_MAX 8
#define RR_SOUNDBOARD_PADS 64
#define RR_SOUNDBOARD_EVENT "client.audio.soundboard.request"
/* Requests always cross to the client core. Board/pad slots are 1-based.
 * Numeric input selects a pad (1..columns*rows); TRIGGER plays selected.
 * X stops one board, or every board when board=0. P with pad=0 plays
 * the currently selected pad. No action can arm PTT or create an implicit TX connection. */
typedef struct {
   char action; /* A add, D delete, S size, F file, P play, N select, T trigger, X stop,
                 * R route, B bind numeric selector, U unbind, V voice limit */
   uint8_t board, pad, columns, rows;
   double selector;
   bool trigger;
   char route; /* L,R,S,M: default M (unpatched) */
   char path[2048];
   char source[64];           /* B/U: control.* numeric source; C/W: mixer ID */
   uint8_t port, destination; /* C/W: source and destination audio pin */
   uint8_t voice_limit;      /* V: max overlapping voices on this board, 1..32 */
} rr_soundboard_request_t;
typedef struct {
   uint8_t board, columns, rows, selected;
   char route;
   bool playing;
   uint8_t voice_limit; /* Persisted per board; defaults to 16 */
   uint8_t mixer_mask[2][3]; /* source L/R, RX/HQ/TX, destination mask */
   char numeric_source[64];
} rr_soundboard_info_t;
void rr_soundboard_request(const rr_soundboard_request_t *request);
void rr_soundboard_init(void);
void rr_soundboard_shutdown(void);
bool rr_soundboard_get(unsigned board, rr_soundboard_info_t *info);
void rr_soundboard_numeric_source_changed(const char *source, double value);
#endif
