//
// rrclient/connman.h
//      This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if     !defined(__rrclient_connman_h)
#define __rrclient_connman_h
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#if     defined(USE_GTK)
#include <gtk/gtk.h>
#endif // defined(USE_GTK)
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>

/* Profile names come from server URLs, not optional login usernames. */
static inline bool rrclient_server_profile_name(const char *key, char *name, size_t capacity) {
   if (!key || strncmp(key, "server:", 7)) {
      return false;
   }
   size_t length = strlen(key);

   if (length <= 18 || strcmp(key + length - 11, ".server.url") || length - 18 >= capacity) {
      return false;
   }
   memcpy(name, key + 7, length - 18);
   name[length - 18] = '\0';

   return true;
}

/* All WebSocket transport bytes (all profiles; may include binary media).
 * text_rx counts WS TEXT payload bytes only, excluding protocol framing. */
extern void rrclient_ws_bytes(uint64_t *rx, uint64_t *tx, uint64_t *text_rx);
/* Connection selection and iteration use configuration section names. */
/* Optional when a component is linked alone by a unit test. */
extern bool rrclient_context_is_selected(void) __attribute__((weak));
static inline bool rrclient_present_context(void) {
   return !rrclient_context_is_selected || rrclient_context_is_selected();
}

extern const char *rrclient_selected_server(void);
/* Cumulative transport bytes for one configured profile (IRC or WebSocket). */
extern bool rrclient_connection_traffic(const char *name, uint64_t *rx, uint64_t *tx);
extern void rrclient_connection_count_traffic(const rrconn_t *connection, uint64_t rx, uint64_t tx);
extern const char *rrclient_connection_name(const rrconn_t *connection);
/* Run a synchronous callback in a connection's context without changing the selected server. NULL means no connection. Used by transports polled outside
 * Mongoose callbacks. */
extern void rrclient_connection_dispatch(rrconn_t *connection, void (*callback) (void *), void *data);
/* Core-thread current server context, distinct from GTK selected input tab. */
rrconn_t *rrclient_connection_context(void);
extern rrconn_t *rrclient_connection_find(const char *name);
/* Borrowed profile endpoint URL, retained across transport failures/retries. */
extern const char *rrclient_connection_url(const char *name);
extern void rrclient_connection_set_identity(rrconn_t *connection, const char *domain, const char *server_uuid);
extern bool rrclient_connection_expected_node_matches(rrconn_t *connection, const char *station, const char *domain);
/* Learn a missing expected node identity only from authenticated, cert-matching server identity. */
extern void rrclient_connection_learn_expected_node(rrconn_t *connection, const char *station, const char *domain, const char *server_uuid);
/* Persist an initially CA-verified key only after authenticated node identity. */
extern void rrclient_connection_pin_verified_identity(rrconn_t *connection, const char *station, const char *domain, const char *server_uuid);
extern const char *rrclient_connection_domain(const rrconn_t *connection);
extern const char *rrclient_connection_server_uuid(const rrconn_t *connection);
extern const char *rrclient_connection_iter(unsigned index);
/* 0 offline, -1 connecting/retrying, 1 online. */
extern int rrclient_connection_state(const char *name);
extern bool rrclient_connection_select(const char *name);
extern bool rrclient_connection_cycle(void);
extern bool rrclient_connection_cycle_reverse(void);
extern bool rrclient_connection_cycle_status(bool status_active);
extern const char *rrclient_window_name(const char *room);
extern const char *rrclient_window_find_for_connection(const rrconn_t *connection, const char *room);
extern void rrclient_server_status_window(const char *room);
extern const char *rrclient_window_room(const char *window);
extern rrconn_t *rrclient_connection_for_window(const char *window);
extern bool rrclient_window_is_shared(const char *window);
extern bool rrclient_window_is_status(const char *window);
extern const char *rrclient_window_server(const char *window);
extern void rrclient_connection_select_window(const char *window);

// Connected sessions
extern char active_server[512];
extern rr_connection_t *active_connections;
extern bool disconnect_server(const char *server);
extern bool rrclient_connect_url(const char *profile, const char *url);
/* NULL inherits configured settings; a nonempty override is mandatory on retries. */
extern bool rrclient_connect_url_proxy(const char *profile, const char *url, const char *proxy);
extern bool connect_server(const char *server);
extern rrconn_t *ws_tx_conn;
extern const char *get_server_property(const char *server, const char *prop);
extern bool connect_or_disconnect(const char *server);
extern bool rrclient_irc_nick_submit(const char *profile, const char *nick);
extern void connman_register_events(void);
extern void connman_shutdown(void);
extern void rrclient_quit_servers(const char *reason);
extern void rrclient_flush_quit(void);
extern void rrclient_poll_events_reconnect(void);

extern bool config_network_cb(const char *path, int line, const char *section, const char *buf);

#endif // !defined(__rrclient_connman_h)
