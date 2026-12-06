// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_DIRECTORY_SOURCES_EDIT_H
#define RRCLIENT_DIRECTORY_SOURCES_EDIT_H
#include <glib.h>
#include <stdbool.h>
typedef struct {
   char *id, *name, *provider, *url, *group;
   int priority;
   bool enabled;
} rr_directory_source_t;
GPtrArray *rr_directory_sources_load(void);
bool rr_directory_sources_save(const GPtrArray *sources);
char *rr_directory_source_url(const char *provider, const char *fallback);
rr_directory_source_t *rr_directory_source_clone(const rr_directory_source_t *source);
void rr_directory_source_free(gpointer data);
bool rr_directory_source_validate(const rr_directory_source_t *source);
/* auto is resolved conservatively; unknown websites are never fetched as feeds. */
const char *rr_directory_source_detect(const char *url, const char *body);
const char *rr_directory_source_provider(const rr_directory_source_t *source);
int rr_directory_source_priority(const char *provider);
#endif
