// SPDX-License-Identifier: GPL-2.0-only
#include "../fmdx.sweep.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
   rr_bridge_spectrum_row r = {0};
   const char *csv = "87500=10, 88000=12.5, 88500=90, 89000=15, 89500=11, ";
   assert(rr_fmdx_sweep_row(csv, &r));
   assert(rr_bridge_spectrum_valid(&r));
   assert(r.low_hz == 87500000 && r.high_hz == 89500000);
   assert(r.power[512] > r.power[0]);
   assert(r.power[512] > r.power[1023]);
   assert(!rr_fmdx_sweep_row("87500=4", &r));
   assert(!rr_fmdx_sweep_row("88000=1, 87500=2", &r));
   assert(!rr_fmdx_sweep_row("87500=1, 87500=2", &r));
   assert(!rr_fmdx_sweep_row("0=1, 90000=2", &r));
   assert(!rr_fmdx_sweep_row("87500=nan, 89000=5", &r));
   assert(!rr_fmdx_sweep_row("87500=1, 89000=inf", &r));
   assert(!rr_fmdx_sweep_row("87500=1, 89000=2; rm -rf /", &r));
   assert(rr_fmdx_sweep_row("87500=-50,89000=-50", &r));
   /* Spectrum Graph also supports lower bands with suitable firmware. */
   assert(rr_fmdx_sweep_row("150=18,200=29,260=11", &r));
   assert(r.low_hz == 150000 && r.high_hz == 260000);
   assert(rr_fmdx_sweep_row("7000=2,7100=12,7200=3", &r));
   assert(r.low_hz == 7000000 && r.high_hz == 7200000);
   puts("PASS: passive FM-DX RF band scan conversion, bounds, corrupted rows");
   return 0;
}
