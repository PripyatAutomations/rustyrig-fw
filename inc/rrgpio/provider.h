// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRGPIO_PROVIDER_H
#define RRGPIO_PROVIDER_H
#include <stdbool.h>
#include <stddef.h>
#include <rrgpio/line.h>

/* Versioned, process-local GPIO provider ABI; not an authenticated wire API.
 * Client and server hosts must authorize and serialize writes separately.
 * All numbers are chip-relative offsets, never physical header pin numbers. */
#define RRGPIO_PROVIDER_ABI 1u
#define RRGPIO_PATH_MAX 256u
#define RRGPIO_NAME_MAX 128u
typedef struct {
   char path[RRGPIO_PATH_MAX];
   char name[RRGPIO_NAME_MAX];
   char label[RRGPIO_NAME_MAX];
   unsigned lines;
} rrgpio_chip_info;
typedef struct {
   unsigned offset;
   char name[RRGPIO_NAME_MAX];
   char consumer[RRGPIO_NAME_MAX];
   bool used;
   bool active_low;
} rrgpio_line_info;

/* Returns false for inaccessible chips/offsets, never claims a line.
 * Index enumerates available /dev/gpiochip* entries, including busy chips.
 * Caller must refresh between unplug/replug and revalidate before claiming. */
unsigned rrgpio_provider_abi(void);
bool rrgpio_provider_chip(unsigned index, rrgpio_chip_info *out);
bool rrgpio_provider_line(const char *chip_path, unsigned offset, rrgpio_line_info *out);

/* Process-local lease API. No network commands or script access are implied. */
rrgpio_line *rrgpio_provider_claim(const char *chip, unsigned offset, bool output,
                                   bool active_low, bool safe, const char *consumer);
#endif
