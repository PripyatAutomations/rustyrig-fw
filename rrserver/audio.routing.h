// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_AUDIO_ROUTING_H
#define RRSERVER_AUDIO_ROUTING_H
#include <stdbool.h>
#include <stddef.h>

/* A server-owned, per-station RX graph. The current backend exposes two
 * actual processing sinks: remote listener encoding and serial decoding.
 * No TX/PTT edge can be represented in this revision. */
typedef struct {
   bool remote_rx;
   bool serial_rx;
} rrserver_audio_route_t;

/* Validated, canonical, bounded textual snapshot, shared by server admin
 * protocol and the GTK editor. An invalid snapshot cannot alter live state. */
const char *rrserver_audio_routing_default(void);
bool rrserver_audio_routing_parse(const char *text,rrserver_audio_route_t *out,
                                  char *error,size_t error_size);
bool rrserver_audio_routing_apply(const char *text);
rrserver_audio_route_t rrserver_audio_routing_current(void);
void rrserver_audio_routing_load(void);
#endif
