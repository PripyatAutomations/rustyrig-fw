// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef RR_DOMINO_VARICODE_H
#define RR_DOMINO_VARICODE_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
/* The 128 ASCII code triples from fldigi src/dominoex/dominovar.cxx,
 * copyright 2001-2003 Tomi Manninen (OH2BNS), GPL-3.0-or-later.
 * Protocol alphabet; kept ONLY in the standalone GPL-3+ rrmodem-domino
 * executable. Never copy or link this table into GPL-2-only components.
 * Triple: primary 0..7; optional continuation 8..15; zero unused.
 * Source: https://github.com/w1hkj/fldigi/blob/master/src/dominoex/dominovar.cxx
 */
#define RR_DOMINO_TONES 18u
#define RR_DOMINO_IFK_OFFSET 2u
typedef struct {uint8_t n[3];} rr_domino_code_t;
static const rr_domino_code_t rr_domino_ascii[128]={
  {{1,15,9}},{{1,15,10}},{{1,15,11}},{{1,15,12}},{{1,15,13}},{{1,15,14}},{{1,15,15}},{{2,8,8}},
  {{2,12,0}},{{2,8,9}},{{2,8,10}},{{2,8,11}},{{2,8,12}},{{2,13,0}},{{2,8,13}},{{2,8,14}},
  {{2,8,15}},{{2,9,8}},{{2,9,9}},{{2,9,10}},{{2,9,11}},{{2,9,12}},{{2,9,13}},{{2,9,14}},
  {{2,9,15}},{{2,10,8}},{{2,10,9}},{{2,10,10}},{{2,10,11}},{{2,10,12}},{{2,10,13}},{{2,10,14}},
  {{0,0,0}},{{7,11,0}},{{0,8,14}},{{0,10,11}},{{0,9,10}},{{0,9,9}},{{0,8,15}},{{7,10,0}},
  {{0,8,12}},{{0,8,11}},{{0,9,13}},{{0,8,8}},{{2,11,0}},{{7,14,0}},{{7,13,0}},{{0,8,9}},
  {{3,15,0}},{{4,10,0}},{{4,15,0}},{{5,9,0}},{{6,8,0}},{{5,12,0}},{{5,14,0}},{{6,12,0}},
  {{6,11,0}},{{6,14,0}},{{0,8,10}},{{0,8,13}},{{0,10,8}},{{7,15,0}},{{0,9,15}},{{7,12,0}},
  {{0,9,8}},{{3,9,0}},{{4,14,0}},{{3,12,0}},{{3,14,0}},{{3,8,0}},{{4,12,0}},{{5,8,0}},
  {{5,10,0}},{{3,10,0}},{{7,8,0}},{{6,10,0}},{{4,11,0}},{{4,8,0}},{{4,13,0}},{{3,11,0}},
  {{4,9,0}},{{6,15,0}},{{3,13,0}},{{2,15,0}},{{2,14,0}},{{5,11,0}},{{6,13,0}},{{5,13,0}},
  {{5,15,0}},{{6,9,0}},{{7,9,0}},{{0,10,14}},{{0,10,9}},{{0,10,15}},{{0,10,10}},{{0,9,12}},
  {{0,9,11}},{{4,0,0}},{{1,11,0}},{{0,12,0}},{{0,11,0}},{{1,0,0}},{{0,15,0}},{{1,9,0}},
  {{0,10,0}},{{5,0,0}},{{2,10,0}},{{1,14,0}},{{0,9,0}},{{0,14,0}},{{6,0,0}},{{3,0,0}},
  {{1,8,0}},{{2,8,0}},{{7,0,0}},{{0,8,0}},{{2,0,0}},{{0,13,0}},{{1,13,0}},{{1,12,0}},
  {{1,15,0}},{{1,10,0}},{{2,9,0}},{{0,10,12}},{{0,9,14}},{{0,10,13}},{{0,11,8}},{{2,10,15}},
};
static inline unsigned rr_domino_encode(unsigned previous,unsigned nibble) {
   return (previous+RR_DOMINO_IFK_OFFSET+(nibble&15u))%RR_DOMINO_TONES;
}
static inline int rr_domino_step(unsigned previous,unsigned tone) {
   unsigned d=(tone+RR_DOMINO_TONES-previous)%RR_DOMINO_TONES;
   return d>=RR_DOMINO_IFK_OFFSET?(int)(d-RR_DOMINO_IFK_OFFSET):-1;
}
static inline int rr_domino_varidec(const uint8_t *n,unsigned count) {
   if(!n||count<1||count>3||n[0]>=8)return -1;
   if(count>=2 && n[1]<8)return -1;
   if(count>=3 && n[2]<8)return -1;
   for(unsigned ch=0;ch<128;ch++) {
      const rr_domino_code_t *entry=&rr_domino_ascii[ch];
      unsigned length=1+(entry->n[1]>=8)+(entry->n[2]>=8);
      if(length!=count)continue;
      bool equal=true;
      for(unsigned i=0;i<count;i++)
         if(n[i]!=entry->n[i]){equal=false;break;}
      if(equal)return (int)ch;
   }
   return -1;
}
#endif
