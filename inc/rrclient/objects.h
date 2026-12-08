//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_CLIENT_OBJECTS_H
#define RR_CLIENT_OBJECTS_H
#include <librrprotocol/objects.h>
/* Frontends may claim a resource view; common commands retain text fallback. */
#define RRCLIENT_RESOURCE_VIEW_EVENT "client.resources.show"
typedef struct {
   char kind[16], request[48], profile[128];
   bool online;
} rrclient_resource_view_t;
typedef struct rr_object_cache rr_object_cache_t;
rr_object_cache_t *rr_object_cache_new(void);
void rr_object_cache_free(rr_object_cache_t *cache);
bool rr_object_cache_apply(rr_object_cache_t *cache, dict *message);
bool rr_object_cache_ready(const rr_object_cache_t *cache);
size_t rr_object_cache_count(const rr_object_cache_t *cache);
// Returned dictionaries are borrowed until the next apply/free.
const dict *rr_object_cache_object(rr_object_cache_t *, const char *uuid);
const dict *rr_object_cache_property(rr_object_cache_t *, const char *uuid, const char *name, bool descriptor);
typedef void (*rr_object_cache_dump_fn)(const char *line, void *user);
void rr_object_cache_dump(rr_object_cache_t *, rr_object_cache_dump_fn, void *);
const dict *rr_object_cache_ref_iter(rr_object_cache_t *, int index, char *reference, size_t capacity);
const dict *rrclient_object_ref_iter(int index, char *reference, size_t capacity);
bool rr_object_cache_dump_selected(rr_object_cache_t *, const char *reference, rr_object_cache_dump_fn, void *);
bool rr_object_cache_dump_context(rr_object_cache_t *, const char *reference, const char *room, rr_object_cache_dump_fn, void *);
bool rr_object_cache_in_context(rr_object_cache_t *, const char *uuid, const char *room);
void rrclient_objects_register_events(void);
/* Core owner only: an active negotiated inventory subscription. */
bool rrclient_inventory_watch_active(rrconn_t *conn);
const char *rrclient_objects_subscription(void);
bool rrclient_object_dump_selected(const char *reference, rr_object_cache_dump_fn emit, void *user);
bool cmd_rig(int argc, char **args);
bool cmd_gps(int argc, char **args);
bool cmd_object(int argc, char **args);
const dict *rrclient_object_descriptor(const char *uuid);
const dict *rrclient_object_property(const char *uuid, const char *name);
const dict *rr_object_cache_find_alias(rr_object_cache_t *, const char *type, const char *owner, const char *alias);
const dict *rrclient_object_find_alias(const char *type, const char *owner, const char *alias);
#endif
