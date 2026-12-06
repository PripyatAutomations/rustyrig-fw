// SPDX-License-Identifier: GPL-2.0-only
/* Strict on-air MFSK16 protocol constants, independent of any audio I/O. */
#include <assert.h>
#include <stdint.h>
#include "../mfsk/mfsk16-protocol.h"

int main(void) {
   for (unsigned i = 0; i < 16; i++) {
      assert(rr_mfsk_gray_decode(rr_mfsk_gray_encode(i)) == i);
      for (unsigned j = 0; j < i; j++) {
         assert(rr_mfsk_gray_encode(i) != rr_mfsk_gray_encode(j));
      }
   }
   assert(RR_MFSK16_TONES == 16u);
   assert(RR_MFSK16_SYMBOL_BITS == 4u);
   assert(RR_MFSK16_INTERLEAVE_DEPTH == 10u);
   assert(RR_MFSK16_CONV_K == 7u);
   assert(RR_MFSK16_POLY1 == 0x6du && RR_MFSK16_POLY2 == 0x4fu);
   for (unsigned ch = 32; ch < 127; ch++) {
      const rr_mfsk_varicode_t c = rr_mfsk_codes[ch];
      assert(c.length >= 3 && c.length <= 16);
      assert((c.bits & 3u) == 0u);
      assert(c.bits & (1u << (c.length - 1u)));
      assert(rr_mfsk_varidec(c.bits) == (int)ch);
      for (unsigned earlier = 32; earlier < ch; earlier++) {
         assert(c.bits != rr_mfsk_codes[earlier].bits);
      }
   }
   assert(rr_mfsk_codes[' '].bits == 4);
   assert(rr_mfsk_codes['C'].bits == 0xd4);
   assert(rr_mfsk_codes['Q'].bits == 0x1b0);
   assert(rr_mfsk_varidec(0xffff) == -1);
   return 0;
}
