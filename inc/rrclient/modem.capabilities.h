// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_MODEM_CAPABILITIES_H
#define RRCLIENT_MODEM_CAPABILITIES_H
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* Small, explicit modem worker registry shared by the core and the TUI.
 * A mode is RX-only unless RR_MODEM_CAP_TX_AUDIO is individually granted.
 * The TX bit describes an available experimental client waveform encoder,
 * not PTT authority: the audio/PTT graph and rig permission gates remain
 * mandatory and independent of this descriptor.
 *
 * This is an inventory/policy allowlist, never a user-loaded executable
 * path or arbitrary command arguments. Any future TX addition must be
 * reviewed alongside fd5 waveform generation and RF/PTT safety tests.
 */
enum {
   RR_MODEM_CAP_RX = 1u << 0,
   RR_MODEM_CAP_TX_AUDIO = 1u << 1,
   RR_MODEM_CAP_NATIVE_PCM = 1u << 2, /* FD4 accepts 44.1/48k as well as 16k */
   RR_MODEM_CAP_RASTER = 1u << 3      /* FD1 emits image events, not OCR text */
};
typedef struct {
   const char *engine;
   const char *executable;
   unsigned capabilities;
} rr_modem_descriptor_t;

static const rr_modem_descriptor_t rr_modem_descriptors[] = {{"psk", "rrmodem-psk", RR_MODEM_CAP_RX | RR_MODEM_CAP_TX_AUDIO},
                                                             {"olivia", "rrmodem-olivia", RR_MODEM_CAP_RX | RR_MODEM_CAP_TX_AUDIO},
                                                             {"ft8", "rrmodem-ft8", RR_MODEM_CAP_RX},
                                                             {"ft4", "rrmodem-ft4", RR_MODEM_CAP_RX},
                                                             {"wspr", "rrmodem-wspr", RR_MODEM_CAP_RX},
                                                             {"sstv", "rrmodem-sstv", RR_MODEM_CAP_RX | RR_MODEM_CAP_RASTER},
                                                             {"wefax", "rrmodem-wefax", RR_MODEM_CAP_RX | RR_MODEM_CAP_RASTER},
                                                             {"aprs", "rrmodem-aprs", RR_MODEM_CAP_RX},
                                                             {"multimon", "rrmodem-multimon", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"rtty", "rrmodem-rtty", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"hell", "rrmodem-hell", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM | RR_MODEM_CAP_RASTER},
                                                             {"mfsk", "rrmodem-mfsk", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"navtex", "rrmodem-navtex", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"contestia", "rrmodem-contestia", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"domino", "rrmodem-domino", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"amtor", "rrmodem-navtex", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"thor", "rrmodem-thor", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"cw", "rrmodem-cw", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"time", "rrmodem-time", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"throb", "rrmodem-throb", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"ifkp", "rrmodem-ifkp", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"fsq", "rrmodem-fsq", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"rsid", "rrmodem-rsid", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM},
                                                             {"pi4", "rrmodem-pi4", RR_MODEM_CAP_RX | RR_MODEM_CAP_NATIVE_PCM}};
static inline size_t rr_modem_descriptor_count(void) {
   return sizeof(rr_modem_descriptors) / sizeof(rr_modem_descriptors[0]);
}
static inline const rr_modem_descriptor_t *rr_modem_descriptor_at(size_t i) {
   return i < rr_modem_descriptor_count() ? &rr_modem_descriptors[i] : NULL;
}
static inline const rr_modem_descriptor_t *rr_modem_descriptor_find(const char *engine) {
   if (!engine || !*engine) {
      return NULL;
   }
   for (size_t i = 0; i < rr_modem_descriptor_count(); i++) {
      const rr_modem_descriptor_t *d = rr_modem_descriptor_at(i);
      if (!strcmp(d->engine, engine)) {
         return d;
      }
   }
   return NULL;
}
static inline bool rr_modem_has_cap(const char *engine, unsigned capability) {
   const rr_modem_descriptor_t *d = rr_modem_descriptor_find(engine);
   return d && (d->capabilities & capability) == capability;
}
#endif
