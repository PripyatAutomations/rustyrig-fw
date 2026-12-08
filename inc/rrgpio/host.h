// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRGPIO_HOST_H
#define RRGPIO_HOST_H
#include <rrgpio/provider.h>
#include <stdbool.h>
#include <stddef.h>
/* A host receives this table from a loadable provider. No libgpiod symbols
 * appear in the client/server executable. All operations are host-local. */
typedef struct {
   unsigned abi;
   bool (*chip)(unsigned, rrgpio_chip_info *);
   bool (*line)(const char *, unsigned, rrgpio_line_info *);
   rrgpio_line *(*claim)(const char *, unsigned, bool, bool, bool, const char *);
   int (*read)(const rrgpio_line *);
   bool (*write)(rrgpio_line *, bool);
   bool (*release)(rrgpio_line *);
   void (*destroy)(rrgpio_line *);
} rrgpio_host_driver;
bool rrgpio_host_register(const rrgpio_host_driver *);
void rrgpio_host_unregister(const rrgpio_host_driver *);
bool rrgpio_host_available(void);
bool rrgpio_host_chip(unsigned index, rrgpio_chip_info *);
bool rrgpio_host_line(const char *path, unsigned offset, rrgpio_line_info *);
/* The legacy server hardware registry retains deferred ownership: a mapping
 * is only claimed when its worker acquires the device. */
rrgpio_line *rrgpio_host_claim_line(const char *chip, unsigned offset, bool output,
                                   bool active_low, bool safe, const char *consumer);
int rrgpio_host_read_line(const rrgpio_line *);
bool rrgpio_host_write_line(rrgpio_line *, bool);
bool rrgpio_host_release_line(rrgpio_line *);
void rrgpio_host_destroy_line(rrgpio_line *);
/* Explicit configuration only (never used by gpio.get/set).
 * IDs are local to the process; the remote protocol must authorize them
 * separately and must not forward physical device paths from clients. */
bool rrgpio_host_configure(const char *id, const char *chip, unsigned offset,
                           bool output, bool active_low, bool safe);
bool rrgpio_host_remove(const char *id);
int rrgpio_host_get(const char *id); /* -1 for failure/unavailable */
bool rrgpio_host_set(const char *id, bool value);
size_t rrgpio_host_count(void);
const char *rrgpio_host_id(size_t index);
void rrgpio_host_close(void);
#endif
