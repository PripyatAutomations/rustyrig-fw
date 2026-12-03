// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDR_WATERFALL_H
#define RRSDR_WATERFALL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* One hardware-wide FFT shared by all virtual slices. The display center
 * is the physical tuner center, not any slice's DDC frequency. */
#define RRSDR_WF_BINS 1024u
#define RRSDR_WF_RECORD_SIZE (11u + RRSDR_WF_BINS)
typedef struct rrsdr_waterfall rrsdr_waterfall;
/* Work is performed on the owner's IQ-consumer thread, never USB callback. */
rrsdr_waterfall *rrsdr_waterfall_new(uint32_t center_hz,uint32_t rate_hz);
void rrsdr_waterfall_free(rrsdr_waterfall *wf);
/* Returns true only when a new complete spectrum record is available.
 * Emits at most ten rows per second at the configured sample rate. */
bool rrsdr_waterfall_feed(rrsdr_waterfall *wf,const uint8_t *iq,
                          size_t complex_samples,uint8_t *record,
                          size_t capacity);
#endif
