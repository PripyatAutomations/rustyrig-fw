// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDR_SLICE_H
#define RRSDR_SLICE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct rrsdr_slice rrsdr_slice;
#define RRSDR_INPUT_RATE 2400000u
#define RRSDR_AUDIO_RATE 16000u
/* Each slice owns its DSP state; input is shared immutable unsigned IQ8. */
rrsdr_slice *rrsdr_slice_create(int64_t offset_hz, const char *mode);
void rrsdr_slice_destroy(rrsdr_slice *s);
bool rrsdr_slice_tune(rrsdr_slice *s, int64_t offset_hz, const char *mode);
/* Output capacity must be at least ceil(complex_count/150)+1. */
size_t rrsdr_slice_process(rrsdr_slice *s, const uint8_t *iq, size_t complex_count, int16_t *pcm, size_t capacity);
#endif
