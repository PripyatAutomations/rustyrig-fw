//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_LINK_H
#define RRSERVER_LINK_H
#include <stdbool.h>
#include <stddef.h>
#include <librustyaxe/core.h>
typedef void (*rr_link_health_fn)(const char *subject, const char *site, bool online, unsigned flaps, unsigned auth_errors, long long rtt_ms,
                                  long long avg_rtt_ms, long long max_rtt_ms, unsigned samples, unsigned high_streak, bool latency_degraded, void *context);
void rrserver_links_health_foreach(rr_link_health_fn emit, void *context);
/* Read-only persisted link diagnostics, empty when unavailable. */
void rrserver_links_cause_counts(const char *subject, char *out, size_t capacity);
void rrserver_links_recent_events(const char *subject, char *out, size_t capacity);
bool rrserver_peer_config_init(void);
bool rrserver_links_init(void);
/* Native socket ownership transfers to the transport; pin lookup is read-only. */
struct rr_transport;
void *rrserver_links_native_open(struct rr_transport *transport);
bool rrserver_links_native_pin(const uint8_t pin[32]);
void rrserver_links_native_stopping(void);
void rrserver_links_poll(void);
/* Authenticated direct-neighbor clock estimate; true only when per-peer compensation is enabled and within its bound. */
bool rrserver_links_clock_offset(const char *node, long long *offset_seconds);
void rrserver_links_fini(void);
const char *rrserver_links_node(void);
/* Station label from authenticated live topology, not a self-supplied user directory. */
const char *rrserver_links_site_name(const char *node);
/* Shared forwarding interface for tree and future mesh routing. Returns the authenticated direct next-hop UUID, not a socket or arbitrary catalog URL. All
 * application/relay callers use this API, never a topology-specific router. NULL means unreachable (or local destination). */
const char *rrserver_links_route(const char *node);
/* Human-facing label: site [uuid] when known, UUID otherwise. Never use this string in protocol fields, keys or identity comparisons. */
const char *rrserver_links_format_node(const char *node, char *buffer, size_t capacity);
bool rrserver_links_send(const char *node, dict *message);
void rrserver_links_broadcast(dict *message);
typedef void (*rr_link_neighbor_fn)(const char *uuid, void *context);
void rrserver_links_each_neighbor(rr_link_neighbor_fn cb, void *context);
/* Gracefully depart after a signed self-revocation is saved and forwarded. */
void rrserver_links_depart_revoked(const char *uuid, const char *ingress);
#endif
