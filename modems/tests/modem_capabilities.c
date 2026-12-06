// SPDX-License-Identifier: GPL-2.0-only
/* Dependency-free modem inventory/policy smoke test. TX remains default-deny. */
#include <assert.h>
#include <string.h>
#include <rrclient/modem.capabilities.h>

int main(void) {
   assert(rr_modem_descriptor_count() == 24);
   for (size_t i = 0; i < rr_modem_descriptor_count(); i++) {
      const rr_modem_descriptor_t *d = rr_modem_descriptor_at(i);
      assert(d && d->engine && *d->engine && d->executable);
      assert(rr_modem_has_cap(d->engine, RR_MODEM_CAP_RX));
      assert(rr_modem_descriptor_find(d->engine) == d);
      for (size_t j = 0; j < i; j++) {
         const rr_modem_descriptor_t *other = rr_modem_descriptor_at(j);
         assert(strcmp(d->engine, other->engine));
         /* Multiple on-air protocols may intentionally share one worker,
          * but only the explicitly reviewed NAVTEX/AMTOR-B CCIR476 pair. */
         if (!strcmp(d->executable, other->executable)) {
            assert((!strcmp(d->engine, "amtor") && !strcmp(other->engine, "navtex")) || (!strcmp(d->engine, "navtex") && !strcmp(other->engine, "amtor")));
         }
      }
   }
   assert(!rr_modem_descriptor_at(rr_modem_descriptor_count()));
   assert(!rr_modem_descriptor_find(NULL));
   assert(!rr_modem_descriptor_find("unknown"));

   /* Only previously implemented, separately PTT-gated client TX workers
    * remain permitted. The new RX decoders MUST NOT gain this flag. */
   for (size_t i = 0; i < rr_modem_descriptor_count(); i++) {
      const rr_modem_descriptor_t *d = rr_modem_descriptor_at(i);
      int tx = rr_modem_has_cap(d->engine, RR_MODEM_CAP_TX_AUDIO);
      assert(tx == (!strcmp(d->engine, "psk") || !strcmp(d->engine, "olivia")));
   }
   assert(rr_modem_has_cap("hell", RR_MODEM_CAP_RASTER));
   assert(rr_modem_has_cap("hell", RR_MODEM_CAP_NATIVE_PCM));
   assert(rr_modem_has_cap("wefax", RR_MODEM_CAP_RASTER));
   assert(rr_modem_has_cap("sstv", RR_MODEM_CAP_RASTER));
   assert(!rr_modem_has_cap("rtty", RR_MODEM_CAP_RASTER));
   assert(rr_modem_has_cap("rtty", RR_MODEM_CAP_NATIVE_PCM));
   assert(rr_modem_has_cap("multimon", RR_MODEM_CAP_NATIVE_PCM));
   assert(rr_modem_has_cap("mfsk", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("mfsk", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("navtex", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("navtex", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("contestia", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("contestia", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("contestia", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("domino", RR_MODEM_CAP_NATIVE_PCM));
   assert(rr_modem_has_cap("domino", RR_MODEM_CAP_RX));
   assert(!rr_modem_has_cap("domino", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("amtor", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("amtor", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("amtor", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("ifkp", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("ifkp", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("ifkp", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("pi4", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("pi4", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("pi4", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("rsid", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("rsid", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("rsid", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("fsq", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("fsq", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("fsq", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("throb", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("throb", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("throb", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("cw", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("cw", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("cw", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("thor", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("thor", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("thor", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("time", RR_MODEM_CAP_RX));
   assert(rr_modem_has_cap("time", RR_MODEM_CAP_NATIVE_PCM));
   assert(!rr_modem_has_cap("time", RR_MODEM_CAP_TX_AUDIO));
   assert(!rr_modem_has_cap("ft8", RR_MODEM_CAP_NATIVE_PCM));
   assert(rr_modem_has_cap("ft4", RR_MODEM_CAP_RX));
   assert(!rr_modem_has_cap("ft4", RR_MODEM_CAP_TX_AUDIO));
   assert(rr_modem_has_cap("wspr", RR_MODEM_CAP_RX));
   assert(!rr_modem_has_cap("wspr", RR_MODEM_CAP_TX_AUDIO));
   assert(!rr_modem_has_cap("wspr", RR_MODEM_CAP_NATIVE_PCM));
   return 0;
}
