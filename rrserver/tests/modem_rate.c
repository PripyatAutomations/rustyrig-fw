// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <rrserver/modem.rate.h>
int main(void) {
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-aprs 9600 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-aprs 9600 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-aprs 1200")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-aprs 9600 16000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-multimon DTMF 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-multimon POCSAG 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-multimon FLEX 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-multimon DTMF")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-multimon DTMF 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-multimon 48000")==0);
   assert(rr_modem_hq_rate_from_command("badrrmodem-multimon DTMF 48000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-rtty 45 2125 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "rrmodem-rtty 75-850R 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-rtty 45 2125 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rtty 45 2125")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rtty 45 NaN 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rtty 45 2125 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("badrrmodem-rtty 45 2125 48000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-hell 980 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-hell 1200 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-hell 980 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-hell 980")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-hell NaN 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-hell 980 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("badrrmodem-hell 980 48000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-mfsk MFSK16 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "rrmodem-mfsk MFSK16R 2100 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK16 1500 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK16 1500")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk BAD 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK16 NaN 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK16 1500 48000 x")==0);
   assert(rr_modem_hq_rate_from_command("badrrmodem-mfsk MFSK16 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-navtex SITOR-B 1615 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex SITOR-BR 1700 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex SITOR-B 1615 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex BAD 1615 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex SITOR-B NaN 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex SITOR-B 1615 48000 x")==0);
   assert(rr_modem_hq_rate_from_command("badrrmodem-navtex SITOR-B 1615 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK32 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK32R 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK64 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK64R 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK33 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-mfsk MFSK64X 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-domino DOMINOEX5 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX11 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-thor THOR16 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 800 44100 250")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 800 48000 400")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 800 16000 250")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 550 48000 400")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 800 48000 200")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 12 800 48000 250 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-pi4 OZ7IGY 800 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-pi4 OZ7IGY 800 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-pi4 OZ7IGY 800 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-pi4 oz7igy 800 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-pi4 OZ7IGY 0 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-pi4 OZ7IGY 800 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rsid 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-rsid 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-rsid 1500 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rsid 0 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-rsid 1500 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-ifkp IFKP05 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("/usr/libexec/rustyrig/modems/rrmodem-ifkp IFKP2 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-fsq FSQ3 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-fsq FSQ45 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-fsq FSQ6 1500 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-fsq FSQ8 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-ifkp IFKP9 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-ifkp IFKP1 1500 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-contestia 8 250 48000")==48000);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-contestia 16 500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-contestia 8 250 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-contestia 3 250 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-contestia 8 300 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-contestia 8 250 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-throb THROB2 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-throb THROBX4R 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-throb THROB1 1500 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-throb THROBX5 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-throb THROB2X 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-throb THROB2 1500 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 20 700 48000")==48000);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-cw 15 650 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 20 700 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 0 700 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 61 700 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 20 200 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-cw 20 700 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-thor THOR11R 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-thor THOR4 1500 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-thor THOR32 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-thor THOR16X 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-thor THOR16 1500 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX16R 1500 44100")==44100);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX22R 1500 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX8 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX16X 1500 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-domino DOMINOEX16 1500 48000 extra")==0);
   assert(rr_modem_hq_rate_from_command(
      "rrmodem-navtex AMTOR-B 1615 44100")==44100);
   assert(rr_modem_hq_rate_from_command(
      "/usr/libexec/rustyrig/modems/rrmodem-navtex AMTOR-BR 1615 48000")==48000);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex AMTOR-B 1615 16000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex AMTOR-A 1615 48000")==0);
   assert(rr_modem_hq_rate_from_command("rrmodem-navtex AMTOR-BX 1615 48000")==0);
   assert(rr_modem_hq_rate_from_command(NULL)==0);
   return 0;
}
