// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDR_OWNER_H
#define RRSDR_OWNER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RRSDR_MAX_SLICES 8
typedef struct rrsdr_owner rrsdr_owner;
typedef void (*rrsdr_pcm_fn)(void *user, unsigned slot, const int16_t *pcm, size_t frames);
rrsdr_owner *rrsdr_owner_create(uint32_t center, rrsdr_pcm_fn output, void *user);
bool rrsdr_owner_add(rrsdr_owner *o, unsigned slot, uint32_t hz, const char *mode);
bool rrsdr_owner_tune(rrsdr_owner *o, unsigned slot, uint32_t hz, const char *mode);
void rrsdr_owner_remove(rrsdr_owner *o, unsigned slot);
void rrsdr_owner_feed(rrsdr_owner *o, const uint8_t *iq, size_t count);
void rrsdr_owner_destroy(rrsdr_owner *o);
#endif
