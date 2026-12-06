// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_MODEMS_RTTY_ITA2_H
#define RR_MODEMS_RTTY_ITA2_H
#include <stdbool.h>
#include <ctype.h>

/* ITA2 US-teleprinter 5-bit letters/figures alphabet.
 * Immutable protocol layer shared between RX and a possible future
 * independently gated TX encoder. LSB-first bit order is on air.
 * This header does not emit samples, key PTT, or access a rig.
 */
#define RR_ITA2_FIGURES_SHIFT 27u
#define RR_ITA2_LETTERS_SHIFT 31u
#define RR_ITA2_BITS 5u

static const char rr_ita2_letters[32] = {0,   'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
                                         'T', 'Z', 'L',  'W', 'H', 'Y', 'P', 'Q', 'O',  'B', 'G', 0,   'M', 'X', 'V', 0};
static const char rr_ita2_figures[32] = {0,   '3', '\n', '-', ' ', '\'', '8', '7', '\r', '$', '4', 0, ',', '!', ':', '(',
                                         '5', '"', ')',  '2', '#', '6',  '0', '1', '9',  '?', '&', 0, '.', '/', ';', 0};

static inline char rr_ita2_decode(unsigned code, bool figures) {
   if (code >= 32 || code == RR_ITA2_FIGURES_SHIFT || code == RR_ITA2_LETTERS_SHIFT) {
      return 0;
   }
   return figures ? rr_ita2_figures[code] : rr_ita2_letters[code];
}
static inline bool rr_ita2_find_char(char ch, bool figures, unsigned *code) {
   if (!code) {
      return false;
   }
   unsigned char c = (unsigned char)ch;
   if (c >= 'a' && c <= 'z') {
      c = (unsigned char)toupper(c);
   }
   const char *table = figures ? rr_ita2_figures : rr_ita2_letters;
   for (unsigned i = 1; i < 32; i++) {
      if (i == RR_ITA2_FIGURES_SHIFT || i == RR_ITA2_LETTERS_SHIFT) {
         continue;
      }
      if (table[i] && (unsigned char)table[i] == c) {
         *code = i;
         return true;
      }
   }
   return false;
}
/* A future TX encoder calls this for each source character, sends any
 * nonzero shift first, then the returned five LSB-first data bits. */
static inline bool rr_ita2_encode(char ch, bool *figures, unsigned *code, unsigned *shift) {
   if (!figures || !code || !shift) {
      return false;
   }
   *shift = 0;
   if (rr_ita2_find_char(ch, *figures, code)) {
      return true;
   }
   bool other = !*figures;
   if (!rr_ita2_find_char(ch, other, code)) {
      return false;
   }
   *figures = other;
   *shift = other ? RR_ITA2_FIGURES_SHIFT : RR_ITA2_LETTERS_SHIFT;
   return true;
}
#endif
