// SPDX-License-Identifier: GPL-2.0-only
/* Native ITA2 codec table test: shared by RTTY RX and a possible future TX. */
#include <assert.h>
#include <string.h>
#include "../rtty/ita2.h"

int main(void) {
   bool figures = false;
   unsigned code = 0, shift = 0;
   const char *text = "CQ 599 DE K1ABC";
   char output[80] = {0};
   size_t n = 0;
   unsigned shifts = 0;
   for (const char *p = text; *p; p++) {
      assert(rr_ita2_encode(*p, &figures, &code, &shift));
      assert(code < 32 && code != 27 && code != 31);
      if (shift) {
         assert(shift == (figures ? RR_ITA2_FIGURES_SHIFT : RR_ITA2_LETTERS_SHIFT));
         shifts++;
      }
      output[n++] = rr_ita2_decode(code, figures);
   }
   assert(shifts >= 3);
   assert(!strcmp(output, text));
   assert(rr_ita2_decode(RR_ITA2_LETTERS_SHIFT, false) == 0);
   assert(rr_ita2_decode(RR_ITA2_FIGURES_SHIFT, true) == 0);
   assert(rr_ita2_decode(32, false) == 0);
   assert(!rr_ita2_encode('{', &figures, &code, &shift));
   assert(!rr_ita2_find_char('A', false, NULL));
   assert(rr_ita2_find_char('a', false, &code) && code == 3);
   return 0;
}
