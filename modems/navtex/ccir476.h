// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_NAVTEX_CCIR476_H
#define RR_NAVTEX_CCIR476_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
/* Maritime SITOR-B / NAVTEX CCIR 476 (ITU-R M.625):
 * 100 baud, 170 Hz shift, 7-bit 4-of-7 alphabet.
 * Values are the published CCIR 476 character codes; LSB is sent first.
 * These protocol mappings may be used later by an independently reviewed
 * TX encoder; this header does not implement PTT or audio transmission.
 */
#define RR_NAVTEX_BAUD 100u
#define RR_NAVTEX_SHIFT_HZ 170u
#define RR_NAVTEX_MARK_HZ 1615u
#define RR_NAVTEX_SPACE_HZ 1785u
#define RR_NAVTEX_ALPHA 0x0fu
#define RR_NAVTEX_REP 0x66u
#define RR_NAVTEX_BETA 0x33u
#define RR_NAVTEX_FIGS 0x36u
#define RR_NAVTEX_LTRS 0x5au
#define RR_NAVTEX_SPACE 0x5cu
#define RR_NAVTEX_DIVERSITY_SLOTS 5u

static inline bool rr_ccir476_valid(unsigned code) {
   if (code >= 128) {
      return false;
   }
   unsigned n = 0;
   for (unsigned j = 0; j < 7; j++) {
      n += (code >> j) & 1u;
   }
   return n == 4;
}
/* Explicit mapping from the international CCIR 476 code table. */
typedef struct {
   uint8_t code;
   char letters;
   char figures;
} rr_ccir476_symbol_t;
static const rr_ccir476_symbol_t rr_ccir476_alphabet[] = {
   {0x17, 'J', '\''}, {0x1b, 'F', '!'}, {0x1d, 'C', ':'}, {0x1e, 'K', '('},   {0x27, 'W', '2'},           {0x2b, 'Y', '6'},
   {0x2d, 'P', '0'},  {0x2e, 'Q', '1'}, {0x35, 'G', '&'}, {0x39, 'M', '.'},   {0x3a, 'X', '/'},           {0x3c, 'V', ';'},
   {0x47, 'A', '-'},  {0x4b, 'S', 0},   {0x4d, 'I', '8'}, {0x4e, 'U', '7'},   {0x53, 'D', '$'},           {0x55, 'R', '4'},
   {0x56, 'E', '3'},  {0x59, 'N', ','}, {0x63, 'Z', '"'}, {0x65, 'L', ')'},   {0x69, 'H', '#'},           {0x6c, '\n', '\n'},
   {0x71, 'O', '9'},  {0x72, 'B', '?'}, {0x74, 'T', '5'}, {0x78, '\r', '\r'}, {RR_NAVTEX_SPACE, ' ', ' '}};
static inline char rr_ccir476_decode(unsigned code, bool figures) {
   if (!rr_ccir476_valid(code)) {
      return 0;
   }
   for (size_t i = 0; i < sizeof(rr_ccir476_alphabet) / sizeof(rr_ccir476_alphabet[0]); i++) {
      if (rr_ccir476_alphabet[i].code == code) {
         return figures ? rr_ccir476_alphabet[i].figures : rr_ccir476_alphabet[i].letters;
      }
   }
   return 0;
}
static inline bool rr_ccir476_encode(char c, bool figures, uint8_t *result) {
   if (!result) {
      return false;
   }
   for (size_t i = 0; i < sizeof(rr_ccir476_alphabet) / sizeof(rr_ccir476_alphabet[0]); i++) {
      if ((figures ? rr_ccir476_alphabet[i].figures : rr_ccir476_alphabet[i].letters) == c && c) {
         *result = rr_ccir476_alphabet[i].code;
         return true;
      }
   }
   return false;
}
#endif
