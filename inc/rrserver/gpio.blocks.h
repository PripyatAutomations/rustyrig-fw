// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_GPIO_BLOCKS_H
#define RRSERVER_GPIO_BLOCKS_H
#include <stdbool.h>
#include <stddef.h>
#include <sqlite3.h>
#include <rrserver/hardware.h>

/* A GPIO control block is a server-owned, configured exclusive line.
 * UI-only discovery never claims a device. Script/wire operations address
 * the block id, not a kernel GPIO path or arbitrary line number. */
typedef struct {
   const char *id, *chip, *owner, *source, *device_class;
   unsigned offset;
   double x, y; /* server-owned patchbay location */
   bool output, active_low, safe, online, observed, fault;
   int value; /* logical 0/1 when observed, otherwise -1 */
} rr_gpio_block_info_t;
typedef void (*rr_gpio_block_visitor_t)(const rr_gpio_block_info_t *, void *);
bool rr_gpio_blocks_restore(sqlite3 *database, rr_hardware_t *hardware);
bool rr_gpio_blocks_add(sqlite3 *database, rr_hardware_t *hardware,
                        const char *name, const char *chip, const char *device_class, unsigned offset,
                        bool output, bool active_low, bool safe);
bool rr_gpio_blocks_remove(sqlite3 *database, rr_hardware_t *hardware, const char *name);
bool rr_gpio_blocks_move(sqlite3 *database,const char *name,double x,double y);
void rr_gpio_blocks_foreach(rr_hardware_t *hardware, rr_gpio_block_visitor_t visitor, void *user);
size_t rr_gpio_blocks_count(void);
const char *rr_gpio_blocks_name(size_t index);
int rr_gpio_blocks_get(const char *name); /* cached state, -1 if unknown */
bool rr_gpio_blocks_set(const char *name, bool active); /* queued to GPIO worker */
typedef void (*rr_gpio_link_visitor_t)(const char *source, unsigned source_pin,
                                       const char *target, void *user);
bool rr_gpio_blocks_link(sqlite3 *database,const char *source,unsigned source_pin,
                         const char *target);
bool rr_gpio_blocks_unlink(sqlite3 *database,const char *source,const char *target);
void rr_gpio_blocks_links_foreach(rr_gpio_link_visitor_t visitor,void *user);
void rr_gpio_blocks_shutdown(void);
#endif
