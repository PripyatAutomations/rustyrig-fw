// rrserver/objects.c: Server authority for UUID discovery, subscriptions, and property
// controls.
//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include <glib.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/objects.h>
#include <librrprotocol/wire.h>
#include <rrserver/backend.worker.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.registry.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/objects.h>
#include <rrserver/relay.h>
#include <rrserver/media.h>
#include <rrserver/bridge.manager.h>
#include <librrprotocol/server.events.h>
#include <rrserver/rig.rooms.h>
#include <rrserver/bridge.access.h>
#include <rrserver/discovery.h>
#include <rrserver/performance.h>
#include <libfwdspmgr/fwdsp-mgr.h>
#include "audio.routing.h"
#include <rrserver/gps.h>
#include <rrserver/database.h>
#include <rrserver/platform.controls.h>
#include <librrprotocol/auth.h>
#include <librrprotocol/ws.mediachan.h>
#include <librustyaxe/transport.h>
#include <librustyaxe/json.h>
#include <rustyrig/inventory.delta.h>

extern struct GlobalState rig;

typedef struct subscriber {
   rrconn_t *client;
   GPtrArray *pending;
   unsigned cursor;
   GPtrArray *frames;
   guint frame_cursor;
   bool relay_queued;
   char *request;
   struct subscriber *next;
} subscriber_t;

typedef struct object_send {
   rrconn_t *client;
   const char *request;
   rr_server_rig_t *radio;
   rr_server_vfo_t *vfo;
   GPtrArray *frames;
} object_send_t;

static subscriber_t *subscribers;

/* Inventory requests may contain hundreds of entries. Build synchronously, deliver asynchronously, preserving each row until accepted by transport. */
typedef struct inventory_delivery {
   rrconn_t *client;
   GPtrArray *frames;
   guint cursor;
   bool watch;
   struct inventory_delivery *next;
} inventory_delivery_t;
static inventory_delivery_t *inventory_deliveries;
static inventory_delivery_t *inventory_collecting;
typedef struct inventory_watch {
   rrconn_t *client;
   char request[65];
   GPtrArray *rows;
   uint64_t revision;
   bool dirty;
   struct inventory_watch *next;
} inventory_watch_t;
static inventory_watch_t *inventory_watches;
static void inventory_watch_flush(void);
static void inventory_watch_mark_dirty(void) {
   for (inventory_watch_t *w = inventory_watches; w; w = w->next) {
      w->dirty = true;
   }
}
static void inventory_watch_close(rrconn_t *client) {
   inventory_watch_t **p = &inventory_watches;
   while (*p) {
      inventory_watch_t *w = *p;
      if (w->client == client) {
         *p = w->next;
         g_ptr_array_unref(w->rows);
         g_free(w);
      } else {
         p = &w->next;
      }
   }
   inventory_delivery_t **link = &inventory_deliveries;
   while (*link) {
      inventory_delivery_t *d = *link;
      if (d->client == client && d->watch) {
         *link = d->next;
         g_ptr_array_unref(d->frames);
         g_free(d);
      } else {
         link = &d->next;
      }
   }
}

void rrserver_inventory_send(rrconn_t *client, dict *d) {
   if (!d) {
      return;
   }

   if (inventory_collecting && inventory_collecting->client == client) {
      g_ptr_array_add(inventory_collecting->frames, d);

      return;
   }
   ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   dict_free(d);
}

static void inventory_delivery_free(inventory_delivery_t *delivery) {
   g_ptr_array_free(delivery->frames, TRUE);
   g_free(delivery);
}

static void inventory_delivery_close(rrconn_t *client) {
   inventory_delivery_t **next = &inventory_deliveries;
   while (*next) {
      inventory_delivery_t *delivery = *next;

      if (delivery->client == client) {
         *next = delivery->next;
         inventory_delivery_free(delivery);
      } else {
         next = &delivery->next;
      }
   }
}

static char *epoch;
static uint64_t sequence;

static dict *message(const char *family, const char *cmd, const char *request) {
   if (!epoch) {
      epoch = g_uuid_string_random();
   }

   if (!epoch) {
      return NULL;
   }
   dict *d = dict_new();

   if (!d) {
      return NULL;
   }

   dict_add(d, "msg.type", family);
   dict_add(d, !strcmp(family, "object") ? "object.cmd" : "property.cmd", cmd);
   dict_add(d, "stream.epoch", epoch);
   rr_object_seq_put(d, "stream.seq", sequence);

   if (request) {
      dict_add(d, "request.id", request);
   }

   return d;
}

static void send_message(rrconn_t *client, dict *d) {
   if (!d) {
      return;
   }

   if (client) {
      ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   } else {
      rr_server_publish_t publish = {.message = d};
      event_emit_binary(RR_SERVER_PUBLISH_EVENT, NULL, &publish, sizeof(publish));

      for (subscriber_t *s = subscribers; s; s = s->next) {
         if (s->client->authenticated) {
            ws_send_dict(NULL, s->client, d, WEBSOCKET_OP_TEXT);
         }
      }
   }
   dict_free(d);
}

/* Snapshot frames remain owned by the subscriber until the transport accepts them. */
static void object_emit(object_send_t *ctx, dict *d) {
   if (ctx->frames) {
      if (d) {
         g_ptr_array_add(ctx->frames, d);
      }
   } else {
      send_message(ctx->client, d);
   }
}

static bool resolve(const char *uuid, object_send_t *ctx) {
   ctx->radio = rr_rig_registry_find_uuid(rig.rigs, uuid);
   ctx->vfo = rr_rig_registry_find_vfo_uuid(rig.rigs, uuid);

   if (ctx->vfo) {
      ctx->radio = rr_server_vfo_owner(ctx->vfo);
   }

   return ctx->radio != NULL;
}

static const char *target(object_send_t *ctx) {
   return ctx->vfo ? rr_server_vfo_id(ctx->vfo) : rr_server_rig_id(ctx->radio);
}

static bool property_read(object_send_t *ctx, const char *name, rr_property_snapshot_t *s) {
   return ctx->vfo ? rr_vfo_property_read(ctx->vfo, name, s) : rr_rig_property_read(ctx->radio, name, s);
}

static void send_state(object_send_t *ctx, const char *name, const char *cmd) {
   rr_property_snapshot_t s;
   rr_property_descriptor_t p;
   bool described = ctx->vfo ? rr_vfo_property_describe(ctx->vfo, name, &p) : rr_rig_property_describe(ctx->radio, name, &p);

   if (!described || !p.readable) {
      return;
   }

   if (!property_read(ctx, name, &s)) {
      return;
   }
   dict *d = message("property", cmd, ctx->request);

   if (!d) {
      return;
   }
   dict_add(d, "target", target(ctx));
   dict_add(d, "property.name", name);
   dict_add(d, "property.type", rr_object_type_name(s.value_type));
   dict_add_bool(d, "property.observed", s.observed);
   dict_add_bool(d, "property.known", s.known);
   dict_add_bool(d, "property.available", s.available && rr_server_rig_backend(ctx->radio) != NULL);
   rr_object_seq_put(d, "property.version", s.version);

   if (s.known && !rr_object_value_put(d, "property.value", s.value_type, &s.value)) {
      dict_free(d);

      return;
   }
   object_emit(ctx, d);
}

static bool send_property(const rr_property_descriptor_t *p, void *user) {
   object_send_t *ctx = user;
   const char *type = rr_object_type_name(p->type);

   if (!type) {
      return false;
   }
   dict *d = message("property", "descriptor", ctx->request);

   if (!d) {
      return true;
   }
   dict_add(d, "target", target(ctx));
   dict_add(d, "property.name", p->name);
   dict_add(d, "property.type", type);
   dict_add_bool(d, "property.readable", p->readable);
   dict_add_bool(d, "property.writable", p->writable && rr_server_rig_backend(ctx->radio) != NULL);

   if (p->unit) {
      dict_add(d, "property.unit", p->unit);
   }

   if (p->has_min) {
      rr_object_value_put(d, "property.minimum", p->type, &p->minimum);
   }

   if (p->has_max) {
      rr_object_value_put(d, "property.maximum", p->type, &p->maximum);
   }

   if (p->has_step) {
      rr_object_value_put(d, "property.step", p->type, &p->step);
   }

   if (p->enum_values) {
      dict_add(d, "property.enum", p->enum_values);
   }
   object_emit(ctx, d);

   if (p->readable) {
      send_state(ctx, p->name, "state");
   }

   return false;
}

typedef struct {
   rrconn_t *client;
   const char *request;
   GPtrArray *frames;
} node_control_context_t;

/* Platform knobs belong to the persistent node, not an invented rig. */
static void send_node_control_state_to(rrconn_t *client, const char *request, const rr_platform_control_state_t *state, const char *command,
                                       GPtrArray *frames) {
   dict *d = message("property", command, request);

   if (!d) {
      return;
   }
   dict_add(d, "target", rr_rig_registry_node(rig.rigs));
   dict_add(d, "property.name", state->name);
   dict_add(d, "property.type", "integer");
   dict_add_int(d, "property.value", state->current);
   dict_add_bool(d, "property.observed", true);
   dict_add_bool(d, "property.known", true);
   dict_add_bool(d, "property.available", true);
   rr_object_seq_put(d, "property.version", sequence);

   if (frames) {
      g_ptr_array_add(frames, d);
   } else {
      send_message(client, d);
   }
}

static void send_node_control_state(rrconn_t *client, const char *request, const rr_platform_control_state_t *state, const char *command) {
   send_node_control_state_to(client, request, state, command, NULL);
}

/* Publish updates from every command surface, not only property.set. */
void rrserver_objects_platform_changed(const rr_platform_control_state_t *state) {
   if (!state || !rr_rig_registry_node(rig.rigs)) {
      return;
   }
   sequence++;
   send_node_control_state(NULL, NULL, state, "changed");
}

static bool send_node_control(const rr_platform_control_state_t *state, void *user) {
   node_control_context_t *ctx = user;
   dict *d = message("property", "descriptor", ctx->request);

   if (!d) {
      return false;
   }
   dict_add(d, "target", rr_rig_registry_node(rig.rigs));
   dict_add(d, "property.name", state->name);
   dict_add(d, "property.type", "integer");
   dict_add_bool(d, "property.readable", true);
   dict_add_bool(d, "property.writable", state->writable);
   dict_add(d, "property.unit", state->unit);
   dict_add_int(d, "property.minimum", state->minimum);
   dict_add_int(d, "property.maximum", state->maximum);
   dict_add_int(d, "property.step", state->step);

   if (ctx->frames) {
      g_ptr_array_add(ctx->frames, d);
   } else {
      send_message(ctx->client, d);
   }
   send_node_control_state_to(ctx->client, ctx->request, state, "state", ctx->frames);

   return false;
}

/* A persistent disabled rig has no live backend instance. Preserve the
 * configured type for discovery and the editor without invoking hardware. */
static const char *object_backend_name(rr_server_rig_t *radio) {
   const rr_backend_t *backend = rr_server_rig_backend(radio);
   if (backend && backend->type && backend->type->name)
      return backend->type->name;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   const char *configured = alias ? rr_rig_config_get(alias, "backend") : NULL;
   return configured && *configured ? configured : "unknown";
}

static void send_object(object_send_t *ctx, const char *cmd) {
   dict *d = message("object", cmd, ctx->request);

   if (!d) {
      return;
   }
   dict_add(d, "object.uuid", target(ctx));
   dict_add(d, "object.type", ctx->vfo ? "vfo" : "rig");
   dict_add(d, "object.owner", ctx->vfo ? rr_server_rig_id(ctx->radio) : rr_rig_registry_node(rig.rigs));
   dict_add(d, "object.alias", ctx->vfo ? rr_server_vfo_alias(ctx->vfo) : rr_rig_registry_public_alias(rig.rigs, ctx->radio));
   dict_add(d, "object.room", rr_rig_registry_room(rig.rigs, ctx->radio));
   dict_add(d, "object.name", ctx->vfo ? rr_server_vfo_alias(ctx->vfo) : rr_server_rig_name(ctx->radio));
   dict_add(d, "object.lifecycle", ctx->vfo && rr_server_vfo_lifecycle(ctx->vfo) == RR_VFO_EPHEMERAL ? "ephemeral" : "persistent");

   dict_add_bool(d, "object.enabled", rr_server_rig_backend(ctx->radio) != NULL);
   if (!ctx->vfo) {
      dict_add(d, "object.backend", object_backend_name(ctx->radio));
   }
   object_emit(ctx, d);

   if (ctx->vfo) {
      rr_vfo_property_foreach(ctx->vfo, send_property, ctx);
   } else {
      rr_rig_property_foreach(ctx->radio, send_property, ctx);
   }
}

static bool collect_vfo(rr_server_vfo_t *vfo, void *user) {
   g_ptr_array_add(user, g_strdup(rr_server_vfo_id(vfo)));

   return false;
}

static bool collect_rig(rr_server_rig_t *radio, void *user) {
   g_ptr_array_add(user, g_strdup(rr_server_rig_id(radio)));

   return rr_server_vfo_foreach(radio, collect_vfo, user);
}

/* Native wslay caps queued frames at 256, before the byte high-water mark. Bound each pump to 12 frames and leave ample room for other traffic. */
#define OBJECT_SNAPSHOT_FRAMES_PER_POLL 12
#define OBJECT_SNAPSHOT_QUEUE_HWM 32768
/* Execute only owner-saved, acyclic typed scalar control wires.
 * A control source is an observed VFO-A property; the destination is
 * another rig's backend worker. The graph never directly asserts PTT. */
typedef struct {
   char source[64];
   uint64_t version;
   gint64 attempt_us;
} rr_control_wire_state_t;
static GHashTable *control_wire_states;
static void rrserver_control_routing_poll(void) {
   const size_t max_links = RR_AUDIO_ROUTE_MAX_RIGS * 2u;
   rrserver_vfo_control_link_t *links = g_new0(rrserver_vfo_control_link_t, max_links);
   size_t count = rrserver_audio_routing_control_links(links, max_links);
   count = MIN(count, max_links);
   if (!control_wire_states) {
      control_wire_states = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   gint64 now_us = g_get_monotonic_time();
   for (size_t i = 0; i < count; i++) {
      const rrserver_vfo_control_link_t *link = &links[i];
      rr_server_rig_t *source = rr_rig_registry_find_uuid(rig.rigs, link->source_rig);
      rr_server_rig_t *target = rr_rig_registry_find_uuid(rig.rigs, link->destination_rig);
      if (!source || !target || source == target || !rr_server_rig_backend(source) || !rr_server_rig_backend(target)) {
         continue;
      }
      rr_server_vfo_t *out = rr_server_vfo_find_alias(source, "A");
      rr_server_vfo_t *in = rr_server_vfo_find_alias(target, "A");
      const char *property = link->mode ? RR_PROP_VFO_MODE : RR_PROP_VFO_FREQUENCY;
      rr_property_snapshot_t observed = {0};
      if (!out || !in || !rr_vfo_property_read(out, property, &observed) || !observed.known || !observed.available ||
          (link->mode && (!observed.value.s || observed.value_type != VAL_STR)) || (!link->mode && observed.value_type != VAL_LONG)) {
         continue;
      }
      rr_property_snapshot_t current = {0};
      if (rr_vfo_property_read(in, property, &current) && current.known && current.available && current.value_type == observed.value_type) {
         if ((link->mode && current.value.s && !strcmp(current.value.s, observed.value.s)) || (!link->mode && current.value.l == observed.value.l)) {
            continue;
         }
      }
      char key[96];
      g_snprintf(key, sizeof(key), "%s/%s", link->destination_rig, property);
      rr_control_wire_state_t *last = g_hash_table_lookup(control_wire_states, key);
      if (last && !strcmp(last->source, link->source_rig) && last->version == observed.version && now_us - last->attempt_us < 2 * G_USEC_PER_SEC) {
         continue;
      }
      rr_control_request_t request = {
         .rig = target, .vfo = in, .property = property, .value_type = observed.value_type, .value = observed.value, .source = "routing.patchbay"};
      rr_control_result_t result = rr_rig_control(&request);
      if (result == RR_CONTROL_OK || result == RR_CONTROL_PENDING) {
         if (!last) {
            last = g_new0(rr_control_wire_state_t, 1);
            g_hash_table_insert(control_wire_states, g_strdup(key), last);
         }
         g_strlcpy(last->source, link->source_rig, sizeof(last->source));
         last->version = observed.version;
         last->attempt_us = now_us;
      }
   }
   g_free(links);
}
void rrserver_objects_poll(void) {
   rrserver_control_routing_poll();
   inventory_watch_flush();
   for (subscriber_t *s = subscribers; s; s = s->next) {
      if (!s->pending || !s->frames || !s->client->authenticated) {
         continue;
      }

      for (unsigned sent = 0; sent < OBJECT_SNAPSHOT_FRAMES_PER_POLL;) {
         if (s->frame_cursor >= s->frames->len) {
            g_ptr_array_set_size(s->frames, 0);
            s->frame_cursor = 0;

            if (s->cursor < s->pending->len) {
               const char *uuid = g_ptr_array_index(s->pending, s->cursor);
               object_send_t ctx = {.client = s->client, .request = s->request, .frames = s->frames};

               if (resolve(uuid, &ctx)) {
                  send_object(&ctx, "descriptor");
               }
               s->cursor++;
            } else if (!s->relay_queued) {
               rrserver_relay_objects_collect(s->frames, s->request);

               for (guint i = 0; i < s->frames->len; i++) {
                  dict *d = g_ptr_array_index(s->frames, i);

                  if (!epoch) {
                     epoch = g_uuid_string_random();
                  }

                  if (epoch) {
                     dict_add(d, "stream.epoch", epoch);
                  }
                  rr_object_seq_put(d, "stream.seq", ++sequence);
               }

               dict *end = message("object", "end", s->request);

               if (!end) {
                  /* Do not mark a truncated snapshot complete on allocation failure. */
                  g_ptr_array_set_size(s->frames, 0);
                  break;
               }
               g_ptr_array_add(s->frames, end);
               s->relay_queued = true;
            } else {
               g_ptr_array_free(s->pending, TRUE);
               s->pending = NULL;
               g_ptr_array_free(s->frames, TRUE);
               s->frames = NULL;
               free(s->request);
               s->request = NULL;
               break;
            }

            if (!s->frames->len) {
               continue;
            }
         }

         if (!s->client->native_transport || rr_transport_state(s->client->native_transport) != RR_TRANSPORT_OPEN) {
            break;
         }

         if (rr_transport_queued_bytes(s->client->native_transport) >= OBJECT_SNAPSHOT_QUEUE_HWM) {
            break;
         }
         dict *d = g_ptr_array_index(s->frames, s->frame_cursor);

         if (!ws_send_dict(NULL, s->client, d, WEBSOCKET_OP_TEXT)) {
            /* Backpressure is retryable, an invalid wire frame is not.
             * Never advertise a truncated snapshot as complete or spam
             * the same invalid descriptor on every server poll. */
            char *encoded = rr_wire_encode_peer(d, s->client);
            if (encoded) {
               free(encoded);
               break;
            }
            Log(LOG_WARN, "objects", "Aborting catalog snapshot %s: frame cannot be serialized", s->request ? s->request : "(unknown)");
            g_clear_pointer(&s->pending, g_ptr_array_unref);
            g_clear_pointer(&s->frames, g_ptr_array_unref);
            free(s->request);
            s->request = NULL;
            rr_transport_close(s->client->native_transport);
            return; /* Close callbacks may remove the subscriber. */
         }
         s->frame_cursor++;
         sent++;
      }
   }

   inventory_delivery_t **next = &inventory_deliveries;
   while (*next) {
      inventory_delivery_t *delivery = *next;
      unsigned sent = 0;
      while (delivery->cursor < delivery->frames->len && sent < OBJECT_SNAPSHOT_FRAMES_PER_POLL) {
         rrconn_t *client = delivery->client;

         if (!client->authenticated || !client->native_transport || rr_transport_state(client->native_transport) != RR_TRANSPORT_OPEN ||
             rr_transport_queued_bytes(client->native_transport) >= OBJECT_SNAPSHOT_QUEUE_HWM) {
            break;
         }
         dict *frame = g_ptr_array_index(delivery->frames, delivery->cursor);

         if (!ws_send_dict(NULL, client, frame, WEBSOCKET_OP_TEXT)) {
            char *encoded = rr_wire_encode_peer(frame, client);
            if (encoded) {
               free(encoded);
               break;
            }
            Log(LOG_WARN, "objects", "Aborting inventory: invalid outgoing frame");
            rr_transport_close(client->native_transport);
            return; /* Close may remove the delivery and watch. */
         }
         delivery->cursor++;
         sent++;
      }

      if (delivery->cursor == delivery->frames->len) {
         *next = delivery->next;
         inventory_delivery_free(delivery);
      } else {
         next = &delivery->next;
      }
   }
}

static void result(rrconn_t *client, const char *family, const char *id, const char *code) {
   dict *d = message(family, "result", id);

   if (!d) {
      return;
   }
   dict_add(d, "result.code", code);
   send_message(client, d);
}

typedef struct pending_control {
   struct pending_control *next;
   rrconn_t *client;
   char *id;
} pending_control_t;
static pending_control_t *pending_controls;
static void object_control_completed(rr_control_result_t status, void *user) {
   pending_control_t *pending = user;
   pending_control_t **link = &pending_controls;
   while (*link && *link != pending) {
      link = &(*link)->next;
   }

   if (*link) {
      *link = pending->next;
   }

   if (pending->client && !dying) {
      result(pending->client, "property", pending->id, status == RR_CONTROL_OK ? "ok" : "backend-failure");
   }
   free(pending->id);
   free(pending);
}

static void rr_object_close_client(const char *event, const char *data, rrconn_t *client, void *user) {
   if (event && !strcmp(event, RR_OBJECT_CLOSE_EVENT)) {
      for (pending_control_t *pending = pending_controls; pending; pending = pending->next) {
         if (pending->client == client) {
            pending->client = NULL;
         }
      }
   }
   if (event && !strcmp(event, RR_OBJECT_CLOSE_EVENT)) {
      inventory_watch_close(client);
      inventory_delivery_close(client);
   }
   subscriber_t **link = &subscribers;
   while (*link) {
      subscriber_t *s = *link;

      if (s->client == client) {
         *link = s->next;

         if (s->pending) {
            g_ptr_array_free(s->pending, true);
         }

         if (s->frames) {
            g_ptr_array_free(s->frames, TRUE);
         }
         free(s->request);
         free(s);
      } else {
         link = &s->next;
      }
   }
}

static void inventory_media(object_send_t *ctx, const char *owner, unsigned depth) {
   for (unsigned i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      struct rr_mediachan *ch = &media_channels[i];

      if (!ch->uuid[0]) {
         continue;
      }
      const char *parent = rr_inventory_media_parent(ch, rig.rigs, "");

      if (strcmp(parent, owner ? owner : "")) {
         continue;
      }
      dict *row = rr_inventory_row(ctx->request, depth, "media", ch->name, ch->uuid);

      if (!row) {
         continue;
      }
      dict_add(row, "inventory.room", ch->room);
      dict_add(row, "inventory.codec", ch->codec);
      dict_add(row, "inventory.direction", ch->direction == RR_BINFRAME_DIR_TX ? "TX" : "RX");
      dict_add_uint(row, "inventory.subsystem", ch->subsystem);
      bool joined = media_client_in_channel_room(ctx->client, ch);
      bool subscribed = chan_id_in_array(ch->direction == RR_BINFRAME_DIR_TX ? ctx->client->tx_channels : ctx->client->rx_channels,
                                         ch->direction == RR_BINFRAME_DIR_TX ? MAX_TX_CHANNELS : MAX_RX_CHANNELS, i + 1);
      dict_add(row, "inventory.state", subscribed ? "subscribed" : joined ? "available" : "join-room-first");
      dict_add(row, "inventory.action", "/media subscribe|unsubscribe <uuid>");
      rr_inventory_send(ctx->client, row);
   }
}

static bool inventory_vfo(rr_server_vfo_t *vfo, void *user) {
   object_send_t *ctx = user;
   dict *row = rr_inventory_row(ctx->request, 2, "vfo", rr_server_vfo_alias(vfo), rr_server_vfo_id(vfo));
   rr_property_snapshot_t state;

   if (row && rr_vfo_property_read(vfo, "frequency", &state) && state.known) {
      char frequency[48];
      snprintf(frequency, sizeof(frequency), "%ld Hz", state.value.l);
      dict_add(row, "inventory.frequency", frequency);
   }

   if (row) {
      dict_add(row, "inventory.parent", rr_server_rig_id(rr_server_vfo_owner(vfo)));
   }
   rr_inventory_send(ctx->client, row);
   inventory_media(ctx, rr_server_vfo_id(vfo), 3);

   return false;
}

/* Local five-minute samples belong to this server, not to any linked peer. Reuse the server-owned sampler and adapt its rows to native inventory. */
static void inventory_local_performance(dict *sample, void *user) {
   object_send_t *ctx = user;
   const char *name = dict_get(sample, "inventory.name", "");
   dict *row = rr_inventory_row(ctx->request, 1, "performance-stat", name, NULL);

   if (row) {
      dict_add(row, "inventory.parent", rr_rig_registry_node(rig.rigs));
      dict_add(row, "inventory.description", dict_get(sample, "inventory.description", ""));
      dict_add(row, "inventory.state", dict_get(sample, "inventory.state", "Unavailable"));
      dict_add(row, "inventory.access", "read-only");
      rr_inventory_send(ctx->client, row);
   }
   dict_free(sample);
}

static void inventory_services(object_send_t *ctx, const char *scope, unsigned depth) {
   dict *d = dict_new();

   if (!d) {
      return;
   }
   dict_add(d, "request.id", ctx->request);
   dict_add(d, "inventory.scope", scope);
   rr_server_rig_t *owner = rr_rig_registry_find_alias(rig.rigs, scope);
   dict_add(d, "inventory.parent", owner ? rr_server_rig_id(owner) : !strcmp(scope, "station") ? rr_rig_registry_node(rig.rigs) : "");
   dict_add_uint(d, "inventory.depth", depth);
   event_emit_dict(RR_INVENTORY_EVENT, ctx->client, d);
   dict_free(d);
}

/* A VFO may appear in several rooms; the room binding is an inventory appearance, not a second VFO object or a second physical rig. */
static void inventory_room_vfos(object_send_t *ctx, const char *room, const char *room_id) {
#ifdef USE_SQLITE
   char *list = db_room_vfo_list(masterdb, room), *save = NULL;

   for (char *id = list ? strtok_r(list, " \t\r\n", &save) : NULL; id; id = strtok_r(NULL, " \t\r\n", &save)) {
      rr_server_vfo_t *vfo = rr_rig_registry_find_vfo_uuid(rig.rigs, id);

      if (!vfo) {
         continue;
      }
      rr_server_rig_t *owner = rr_server_vfo_owner(vfo);
      const char *alias = rr_server_vfo_alias(vfo);
      dict *row = rr_inventory_row(ctx->request, 2, "vfo", alias ? alias : id, id);

      if (!row) {
         continue;
      }
      dict_add(row, "inventory.parent", room_id);
      dict_add(row, "inventory.room", room);
      char provenance[256];
      snprintf(provenance, sizeof(provenance), "Site: %s / %s: %s / Room: %s / VFO: %s / UUID: %s", cfg_get("station.name"),
               rrserver_bridge_rig(owner) ? "SDR" : "Rig", rr_rig_registry_alias(rig.rigs, owner), room, alias ? alias : "A", id);
      dict_add(row, "inventory.description", provenance);
      rr_property_snapshot_t value;

      if (rr_vfo_property_read(vfo, "frequency", &value) && value.known) {
         char number[48];
         snprintf(number, sizeof(number), "%ld Hz", value.value.l);
         dict_add(row, "inventory.frequency", number);
      }
      GString *details = g_string_new(provenance);

      if (rr_vfo_property_read(vfo, "mode", &value) && value.known && value.value.s) {
         g_string_append_printf(details, " / Mode: %s", value.value.s);
      }

      if (rr_vfo_property_read(vfo, "width", &value) && value.known) {
         g_string_append_printf(details, " / Width: %ld Hz", value.value.l);
      }
      dict_add(row, "inventory.description", details->str);
      g_string_free(details, TRUE);
      rr_inventory_send(ctx->client, row);
   }

   free(list);
#else
   (void)ctx;
   (void)room;
   (void)room_id;
#endif
}

static void inventory_rooms(object_send_t *ctx, const char *base) {
#ifdef USE_SQLITE

   /* Resource Explorer must include the local station lobby even when no client has explicitly listed or joined it yet. */
   if (!base && !db_room_ensure(masterdb, ws_site_room(), false, 0, "server")) {
      Log(LOG_WARN, "inventory", "Unable to ensure station lobby %s: %s", ws_site_room(), sqlite3_errmsg(masterdb));
   }
   char *rooms = db_room_list(masterdb), *save = NULL;

   for (char *room = rooms ? strtok_r(rooms, " ", &save) : NULL; room; room = strtok_r(NULL, " ", &save)) {
      /* A transient #sdr room without its receiver is a stale tombstone,
       * not something the Cluster SDR chooser can successfully JOIN. */
      if (!g_ascii_strncasecmp(room, "#sdr-", 5) && !rrserver_media_sdr_room_active(room) && !rrserver_bridge_for_sdr_room(room)) {
         continue;
      }
      if (base ? !ws_room_same_rig(room, base) : ws_room_rig_namespace(room)) {
         continue;
      }
      char *room_id = db_room_uuid(masterdb, room);

      if (!room_id) {
         continue;
      }
      dict *row = rr_inventory_row(ctx->request, base ? 2 : 1, "room", room, room_id);

      if (row) {
         dict_add(row, "inventory.state", ws_client_in_room(ctx->client, room) ? "joined" : "available");
         dict_add(row, "inventory.service", !strncasecmp(room, "#sdr-", 5) ? "RX-only" : base ? (!strcasecmp(room, base) ? "TX-control" : "RX-only") : "chat");
         dict_add(row, "inventory.action", "/join|part <room>");
         rr_inventory_send(ctx->client, row);
         inventory_room_vfos(ctx, room, room_id);
      }
      free(room_id);
   }

   free(rooms);
#endif
}

typedef struct rig_control_inventory {
   object_send_t *ctx;
   rr_server_rig_t *radio;
} rig_control_inventory_t;

static bool inventory_rig_control(const rr_property_descriptor_t *d, void *user) {
   rig_control_inventory_t *r = user;

   const char *label = NULL;

   if (!strcmp(d->name, "display.contrast")) {
      label = "LCD Contrast";
   } else if (!strcmp(d->name, "display.key-backlight")) {
      label = "Key Backlight";
   } else if (!strcmp(d->name, RR_PROP_DISPLAY_BRIGHTNESS)) {
      label = "Display Brightness";
   } else if (!strcmp(d->name, "display.tx-indicator")) {
      label = "TX/BUSY Indicator";
   } else if (!strcmp(d->name, RR_PROP_SPEAKER_VOLUME)) {
      label = "Speaker Volume";
   } else if (!strcmp(d->name, "receiver.rf-gain")) {
      label = "RF Gain";
   } else if (!strcmp(d->name, "receiver.attenuator")) {
      label = "RF Attenuator";
   } else if (!strcmp(d->name, "receiver.noise-blanker")) {
      label = "Noise Blanker";
   } else if (!strcmp(d->name, "receiver.noise-blanker-level")) {
      label = "Noise Blanker Level";
   } else if (!strcmp(d->name, "receiver.noise-reduction")) {
      label = "Noise Reduction";
   } else if (!strcmp(d->name, "receiver.noise-reduction-level")) {
      label = "Noise Reduction Level";
   } else if (!strcmp(d->name, "transmit.mic-gain")) {
      label = "Mic Gain";
   } else if (!strcmp(d->name, "transmit.power")) {
      label = "RF Output Power";
   } else if (!strcmp(d->name, "receiver.squelch")) {
      label = "Squelch";
   } else if (!strcmp(d->name, "meter.signal")) {
      label = "Signal Strength";
   } else if (!strcmp(d->name, "receiver.ipo")) {
      label = "IPO / Preamp";
   } else if (!strcmp(d->name, "receiver.auto-notch")) {
      label = "Auto Notch";
   } else if (!strcmp(d->name, "receiver.narrow")) {
      label = "Narrow Filter";
   } else if (!strcmp(d->name, "receiver.agc")) {
      label = "AGC";
   } else if (!strcmp(d->name, "cw.keyer")) {
      label = "CW Keyer";
   } else if (!strcmp(d->name, "cw.speed")) {
      label = "CW Speed";
   } else if (!strcmp(d->name, "cw.pitch")) {
      label = "CW Pitch";
   } else if (!strcmp(d->name, "cw.break-in")) {
      label = "CW Break-in";
   } else if (!strcmp(d->name, "transmit.monitor-level")) {
      label = "TX Monitor Level";
   } else if (!strcmp(d->name, "transmit.processor-level")) {
      label = "Speech Processor Level";
   } else if (!strcmp(d->name, "transmit.vox")) {
      label = "VOX";
   } else if (!strcmp(d->name, "transmit.vox-gain")) {
      label = "VOX Gain";
   } else if (!strcmp(d->name, "panel.dial-lock")) {
      label = "Dial Lock";
   }

   if (!label) {
      return false;
   }
   dict *row = rr_inventory_row(r->ctx->request, 2, "rig-control", label, NULL);

   if (!row) {
      return false;
   }
   dict_add(row, "inventory.parent", rr_server_rig_id(r->radio));
   dict_add(row, "inventory.service", d->name);
   dict_add(row, "inventory.access", d->writable ? "read/write" : "read-only");
   dict_add(row, "inventory.description", "Rig property");
   rr_inventory_send(r->ctx->client, row);

   return false;
}

typedef struct rig_menu_inventory {
   object_send_t *ctx;
   const char *parent;
   const char *model;
} rig_menu_inventory_t;
static void inventory_rig_menu_item(const char *id, const char *label, void *user) {
   rig_menu_inventory_t *menu = user;
   char name[128], group_id[200];

   if (strlen(id) != 4 || id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9' || id[2] < '0' || id[2] > '9' || id[3] < '0' || id[3] > '9') {
      return;
   }
   unsigned group = (unsigned)(id[0] - '0') * 10 + (unsigned)(id[1] - '0');
   static const char *ft891_groups[] = {"AGC",      "DISPLAY",  "DVS",    "KEYER", "GENERAL", "MODE AM",  "MODE CW", "MODE DAT", "MODE FM",
                                        "MODE RTY", "MODE SSB", "RX DSP", "SCOPE", "TUNING",  "TX AUDIO", "TX GNRL", "RESET",    "VERSION"};

   if (!strcmp(menu->model, "FT-891") && group >= 1 && group <= sizeof(ft891_groups) / sizeof(ft891_groups[0])) {
      snprintf(group_id, sizeof(group_id), "%s.%02u", menu->parent, group);

      /* Inventory entries arrive in menu order, so only publish a section once. */
      if (!strcmp(id + 2, "01")) {
         char heading[128];
         snprintf(heading, sizeof(heading), "%02u %s", group, ft891_groups[group - 1]);
         dict *section = rr_inventory_row(menu->ctx->request, 3, "rig-menu-group", heading, group_id);

         if (section) {
            dict_add(section, "inventory.parent", menu->parent);
            rr_inventory_send(menu->ctx->client, section);
         }
      }
   } else {
      snprintf(group_id, sizeof(group_id), "%s", menu->parent);
   }
   snprintf(name, sizeof(name), "%c%c-%c%c %s", id[0], id[1], id[2], id[3], label);
   dict *row = rr_inventory_row(menu->ctx->request, !strcmp(group_id, menu->parent) ? 3 : 4, "rig-menu-item", name, NULL);

   if (!row) {
      return;
   }
   dict_add(row, "inventory.parent", group_id);
   dict_add(row, "inventory.service", id);
   dict_add(row, "inventory.access", "read-only");
   dict_add(row, "inventory.description", "CAT menu; double-click to read its current value");
   rr_inventory_send(menu->ctx->client, row);
}

static bool inventory_rig(rr_server_rig_t *radio, void *user) {
   object_send_t *ctx = user;
   const char *alias = rr_rig_registry_public_alias(rig.rigs, radio);
   dict *row = rr_inventory_row(ctx->request, 1, "rig", alias, rr_server_rig_id(radio));

   if (row) {
      rrserver_gps_inventory_position(row, alias);
      rr_backend_t *backend = rr_server_rig_backend(radio);
      dict_add(row, "inventory.backend", object_backend_name(radio));
      dict_add(row, "inventory.parent", rr_rig_registry_node(rig.rigs));

      if (backend && backend->type && backend->type->api && backend->type->api->manufacturer) {
         const char *manufacturer = backend->type->api->manufacturer(backend);

         if (manufacturer && *manufacturer) {
            dict_add(row, "inventory.manufacturer", manufacturer);
         }
      }

      if (backend && backend->type && backend->type->api && backend->type->api->model_name) {
         const char *model = backend->type->api->model_name(backend);

         if (model && *model) {
            dict_add(row, "inventory.model", model);
         }
      }
      dict_add(row, "inventory.room", rr_rig_registry_room(rig.rigs, radio));
      dict_add(row, "inventory.state", !backend ? "disabled" : radio == rr_rig_registry_default(rig.rigs) ? "default" : "available");
      dict_add(row, "inventory.action", "/join <room>");
   }
   rr_inventory_send(ctx->client, row);
   rig_control_inventory_t controls = {.ctx = ctx, .radio = radio};
   rr_rig_property_foreach(radio, inventory_rig_control, &controls);
   /* Generic backend-supplied menu catalog: does not touch the hardware. */
   rr_backend_t *menu_backend = rr_server_rig_backend(radio);

   if (menu_backend && menu_backend->type->api->menu_foreach) {
      const char *model = menu_backend->type->api->model_name ? menu_backend->type->api->model_name(menu_backend) : NULL;

      if (model && strcmp(model, "Unknown Yaesu")) {
         char menu_id[160];
         snprintf(menu_id, sizeof(menu_id), "%s.menu", rr_server_rig_id(radio));
         dict *menu_row = rr_inventory_row(ctx->request, 2, "rig-menu", "MENU", menu_id);

         if (menu_row) {
            dict_add(menu_row, "inventory.parent", rr_server_rig_id(radio));
            dict_add(menu_row, "inventory.description", model);
            rr_inventory_send(ctx->client, menu_row);
         }
         rig_menu_inventory_t menu_ctx = {.ctx = ctx, .parent = menu_id, .model = model};
         menu_backend->type->api->menu_foreach(menu_backend, inventory_rig_menu_item, &menu_ctx);
      }
   }
   inventory_rooms(ctx, rr_rig_registry_room(rig.rigs, radio));
   char cat[80];
   snprintf(cat, sizeof(cat), "%s.cat", alias);
   row = rr_inventory_row(ctx->request, 2, "cat", cat, NULL);

   if (row) {
      dict_add(row, "inventory.room", rr_rig_registry_room(rig.rigs, radio));
      dict_add(row, "inventory.action", "/sercom attach <local-name> <rig-alias>.cat");
   }
   rr_inventory_send(ctx->client, row);
   rr_server_vfo_foreach(radio, inventory_vfo, ctx);
   inventory_media(ctx, rr_server_rig_id(radio), 2);
   inventory_services(ctx, alias, 2);

   return false;
}

/* Advertise platform controls as children of their owning node in Explorer. */
static bool inventory_node_control(const rr_platform_control_state_t *state, void *user) {
   object_send_t *ctx = user;
   dict *row = rr_inventory_row(ctx->request, 1, "control", state->label, NULL);

   if (!row) {
      return false;
   }
   dict_add(row, "inventory.service", state->name);
   dict_add(row, "inventory.parent", rr_rig_registry_node(rig.rigs));
   dict_add(row, "inventory.description", state->name);
   dict_add(row, "inventory.access", state->writable ? "read/write" : "read-only");
   rr_inventory_send(ctx->client, row);

   return false;
}

/* Published as ordinary read-only inventory. The client is not allowed to
 * infer hidden server devices or obtain edit authority from these rows. */
typedef struct {
   object_send_t *ctx;
   const char *graph_id;
} rr_audio_inventory_rig_ctx_t;
static void inventory_audio_descriptor_pin(rr_audio_inventory_rig_ctx_t *ctx, const char *parent, const rr_audio_route_port_descriptor_t *port) {
   char label[110];
   g_snprintf(label, sizeof(label), "%s (%s %s)", port->pin_id, port->output ? "out" : "in",
              port->signal == RR_AUDIO_ROUTE_PORT_PCM       ? "PCM"
              : port->signal == RR_AUDIO_ROUTE_PORT_BOOLEAN ? "Boolean"
                                                            : "Numeric");
   dict *pin = rr_inventory_row(ctx->ctx->request, 3, "audio-pin", label, NULL);
   if (!pin) {
      return;
   }
   dict_add(pin, "inventory.parent", parent);
   dict_add(pin, "inventory.access", "read-only");
   dict_add(pin, "inventory.service", port->pin_id);
   char description[120];
   if (port->signal == RR_AUDIO_ROUTE_PORT_PCM) {
      g_snprintf(description, sizeof(description), "PCM %u Hz; processing and hardware authorization remain server-owned", port->rate_hz);
   } else {
      g_strlcpy(description, "Control capability; PTT arbitration is enforced separately", sizeof(description));
   }
   dict_add(pin, "inventory.description", description);
   rr_inventory_send(ctx->ctx->client, pin);
}
static void inventory_audio_endpoint(rr_audio_inventory_rig_ctx_t *ctx, const rr_audio_route_port_descriptor_t *port, const char *label, const char *state) {
   char block_id[384];
   g_snprintf(block_id, sizeof(block_id), "%s:%s", ctx->graph_id, port->block_id);
   dict *block = rr_inventory_row(ctx->ctx->request, 2, "audio-block", label, block_id);
   if (block) {
      dict_add(block, "inventory.parent", ctx->graph_id);
      dict_add(block, "inventory.service", port->block_id);
      dict_add(block, "inventory.access", "read-only");
      dict_add(block, "inventory.state", state);
      dict_add(block, "inventory.description", port->kind);
      rr_inventory_send(ctx->ctx->client, block);
   }
   inventory_audio_descriptor_pin(ctx, block_id, port);
}
static bool inventory_audio_rig(rr_server_rig_t *radio, void *userdata) {
   rr_audio_inventory_rig_ctx_t *ctx = userdata;
   const char *uuid = rr_server_rig_id(radio);
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   if (!uuid || !*uuid || !alias) {
      return false;
   }
   const char *rx = rr_rig_config_get(alias, "audio.source");
   const char *tx = rr_rig_config_get(alias, "audio.sink");
   /* Inventory reflects graph-owned devices even when a legacy rig
    * endpoint was explicitly disabled. No physical audio is activated by
    * exposing these descriptive ports. */
   char graph_capture[256], graph_playback[256];
   bool rx_enabled = rrserver_audio_routing_device_for_rig(uuid, true, graph_capture, sizeof(graph_capture)) ||
                     !rx || g_ascii_strcasecmp(rx, "none") != 0;
   bool tx_enabled = rrserver_audio_routing_device_for_rig(uuid, false, graph_playback, sizeof(graph_playback)) ||
                     !tx || g_ascii_strcasecmp(tx, "none") != 0;
   int configured = rr_rig_config_get_int(alias, "audio.rate", cfg_get_int("audio.device-rate", 48000));
   unsigned rate = (configured == 44100 || configured == 48000) ? (unsigned)configured : 48000u;
   char block_id[384], title[128];
   g_snprintf(block_id, sizeof(block_id), "%s:rig:%s", ctx->graph_id, uuid);
   g_snprintf(title, sizeof(title), "Rig %s", alias);
   dict *block = rr_inventory_row(ctx->ctx->request, 2, "audio-block", title, block_id);
   if (block) {
      dict_add(block, "inventory.parent", ctx->graph_id);
      dict_add(block, "inventory.service", uuid);
      dict_add(block, "inventory.access", "read-only");
      dict_add(block, "inventory.state", "registered");
      dict_add(block, "inventory.description", "Server-owned rig endpoint; control pins are descriptive, not wired");
      rr_inventory_send(ctx->ctx->client, block);
   }
   for (unsigned i = 0; i < rr_audio_route_rig_control_port_count(); i++) {
      rr_audio_route_port_descriptor_t port;
      if (rr_audio_route_rig_port_at_rate(uuid, i, rx_enabled, tx_enabled, rate, &port)) {
         inventory_audio_descriptor_pin(ctx, block_id, &port);
      }
   }
   for (unsigned codec = 0; codec < 2; codec++) {
      const bool encode = codec == 0;
      char codec_id[128], label[128];
      rr_audio_route_port_descriptor_t port;
      if (!rr_audio_route_codec_id(uuid, encode, codec_id, sizeof(codec_id)) || !rr_audio_route_codec_port_at(codec_id, encode, &port)) {
         continue;
      }
      g_snprintf(label, sizeof(label), "%s %s", alias, encode ? "fwdsp encoder fan-out" : "fwdsp decoder input");
      inventory_audio_endpoint(ctx, &port, label, "registered");
   }
   for (unsigned device = 0; device < 2; device++) {
      const bool capture = device == 0;
      char device_id[128], label[128];
      rr_audio_route_port_descriptor_t port;
      if (!rr_audio_route_device_id(uuid, capture, device_id, sizeof(device_id)) || !rr_audio_route_device_port_at(device_id, capture, rate, &port)) {
         continue;
      }
      g_snprintf(label, sizeof(label), "%s audio %s", alias, capture ? "capture" : "playback");
      inventory_audio_endpoint(ctx, &port, label, (capture ? rx_enabled : tx_enabled) ? "configured" : "disabled");
   }
   return false;
}
static void inventory_audio_patchbay(object_send_t *ctx) {
   const char *site = rr_rig_registry_node(rig.rigs);
   if (!site || !*site) {
      return;
   }
   char graph_id[256];
   g_snprintf(graph_id, sizeof(graph_id), "%s:audio-routing", site);
   dict *graph = rr_inventory_row(ctx->request, 1, "audio-graph", "Server Audio Routing", graph_id);
   if (graph) {
      dict_add(graph, "inventory.parent", site);
      dict_add(graph, "inventory.access", "read-only");
      dict_add(graph, "inventory.description", "Server routing inventory; editing requires owner or superadmin");
      rr_inventory_send(ctx->client, graph);
   }
   rr_audio_inventory_rig_ctx_t rigs = {.ctx = ctx, .graph_id = graph_id};
   rr_rig_registry_foreach(rig.rigs, inventory_audio_rig, &rigs);
   rrserver_audio_route_t state = rrserver_audio_routing_current();
   rr_audio_route_topology_t topology;
   if (!rr_audio_route_topology(&state, &topology)) {
      return;
   }
   for (unsigned i = 0; i < topology.node_count; i++) {
      const rr_audio_route_node_t *block_state = &topology.nodes[i];
      bool enabled = block_state->source;
      for (unsigned e = 0; e < topology.edge_count; e++) {
         if (topology.edges[e].src == i || topology.edges[e].dst == i) {
            enabled = true;
            break;
         }
      }
      char block_id[320];
      g_snprintf(block_id, sizeof(block_id), "%s:%s", graph_id, block_state->id);
      dict *block = rr_inventory_row(ctx->request, 2, "audio-block", block_state->label, block_id);
      if (!block) {
         continue;
      }
      dict_add(block, "inventory.parent", graph_id);
      dict_add(block, "inventory.service", block_state->id);
      dict_add(block, "inventory.access", "read-only");
      dict_add(block, "inventory.state", enabled ? "connected" : "disconnected");
      char description[120];
      g_snprintf(description, sizeof(description), "RX PCM; gain %u%%; state is maintained on rrserver", block_state->gain_percent);
      dict_add(block, "inventory.description", description);
      rr_inventory_send(ctx->client, block);
      for (unsigned p = 0; p < rrserver_audio_routing_port_count(); p++) {
         rrserver_audio_port_descriptor_t descriptor;
         if (!rrserver_audio_routing_port_at(p, &descriptor) || strcmp(descriptor.block_id, block_state->id)) {
            continue;
         }
         char name[128];
         g_snprintf(name, sizeof(name), "%s (%s %s)", descriptor.pin_id, descriptor.output ? "out" : "in",
                    descriptor.signal == RR_SRV_PORT_PCM       ? "PCM"
                    : descriptor.signal == RR_SRV_PORT_BOOLEAN ? "Boolean"
                                                               : "Numeric");
         dict *pin = rr_inventory_row(ctx->request, 3, "audio-pin", name, NULL);
         if (!pin) {
            continue;
         }
         dict_add(pin, "inventory.parent", block_id);
         dict_add(pin, "inventory.access", "read-only");
         dict_add(pin, "inventory.service", descriptor.pin_id);
         g_snprintf(description, sizeof(description), "%s; fanout %u; %s", descriptor.unit, descriptor.multiplicity,
                    descriptor.current_valid ? "live value available" : "not sampled");
         dict_add(pin, "inventory.description", description);
         rr_inventory_send(ctx->client, pin);
      }
   }
   /* Cables are derived from the same executable graph as the GTK canvas.
    * Publish their stable endpoints, not a second hard-coded route list. */
   for (unsigned e = 0; e < topology.edge_count; e++) {
      const rr_audio_route_edge_t *edge = &topology.edges[e];
      if (edge->src >= topology.node_count || edge->dst >= topology.node_count) {
         continue;
      }
      const char *source = topology.nodes[edge->src].id;
      const char *sink = topology.nodes[edge->dst].id;
      char name[180];
      g_snprintf(name, sizeof(name), "%s.OUT → %s.IN", source, sink);
      dict *wire = rr_inventory_row(ctx->request, 2, "audio-cable", name, NULL);
      if (!wire) {
         continue;
      }
      dict_add(wire, "inventory.parent", graph_id);
      dict_add(wire, "inventory.access", "read-only");
      dict_add(wire, "inventory.service", "PCM");
      dict_add(wire, "inventory.state", "connected");
      dict_add(wire, "inventory.description", "Live server-owned RX PCM cable");
      rr_inventory_send(ctx->client, wire);
   }
}
static void inventory_pipeline_workers(object_send_t *ctx) {
   const char *site = rr_rig_registry_node(rig.rigs);
   if (!site || !*site) {
      return;
   }
   fwdsp_worker_stats_t workers[128];
   size_t count = fwdsp_stats_snapshot(workers, G_N_ELEMENTS(workers));
   char folder[256];
   g_snprintf(folder, sizeof(folder), "%s:pipelines", site);
   dict *group = rr_inventory_row(ctx->request, 1, "pipeline-group", "Server Pipelines", folder);
   if (group) {
      dict_add(group, "inventory.parent", site);
      dict_add(group, "inventory.access", "read-only");
      dict_add(group, "inventory.description", "Running server fwdsp processors; inventory does not start workers");
      rr_inventory_send(ctx->client, group);
   }
   for (size_t i = 0; i < MIN(count, G_N_ELEMENTS(workers)); i++) {
      dict *row = rr_inventory_row(ctx->request, 2, "pipeline", workers[i].name, NULL);
      if (!row) {
         continue;
      }
      dict_add(row, "inventory.parent", folder);
      dict_add(row, "inventory.access", "read-only");
      dict_add(row, "inventory.state", "running");
      char details[256];
      g_snprintf(details, sizeof(details), "PID %d; RX %llu bytes; TX %llu bytes; %llu warnings; %llu errors", workers[i].pid,
                 (unsigned long long)workers[i].counters.input_bytes, (unsigned long long)workers[i].counters.output_bytes,
                 (unsigned long long)workers[i].counters.warnings, (unsigned long long)workers[i].counters.errors);
      dict_add(row, "inventory.description", details);
      rr_inventory_send(ctx->client, row);
   }
}
static inventory_delivery_t *inventory_collect(rrconn_t *client, const char *id) {
   inventory_delivery_t *delivery = g_new0(inventory_delivery_t, 1);
   delivery->client = client;
   delivery->frames = g_ptr_array_new_with_free_func((GDestroyNotify)dict_free);
   inventory_collecting = delivery;
   object_send_t ctx = {.client = client, .request = id};
   dict *row = rr_inventory_row(id, 0, "site", cfg_get("station.name"), rr_rig_registry_node(rig.rigs));

   if (row) {
      rrserver_gps_inventory_position(row, "station");
      dict_add(row, "inventory.room", ws_site_room());
      dict_add(row, "inventory.domain", cfg_get("domain"));
      dict_add(row, "inventory.description", cfg_get("station.description"));
      dict_add(row, "inventory.location", cfg_get("station.location"));
   }
   rr_inventory_send(client, row);
   rrserver_platform_control_foreach(inventory_node_control, &ctx);
   inventory_rooms(&ctx, NULL);
   inventory_services(&ctx, "station", 1);
   inventory_audio_patchbay(&ctx);
   inventory_pipeline_workers(&ctx);
   rrserver_performance_collect(inventory_local_performance, &ctx);
   inventory_media(&ctx, "", 1);
   rr_rig_registry_foreach(rig.rigs, inventory_rig, &ctx);
   rrserver_relay_inventory(client, id);
   dict *end = message("object", "inventory-end", id);

   if (end) {
      rr_inventory_send(client, end);
   }
   inventory_collecting = NULL;

   if (!end) {
      inventory_delivery_free(delivery);
      return NULL;
   }
   return delivery;
}
static void inventory(rrconn_t *client, const char *id) {
   inventory_delivery_t *d = inventory_collect(client, id);
   if (d) {
      d->next = inventory_deliveries;
      inventory_deliveries = d;
   }
}

/* A watch has its own revision and transport queue, independent of the
 * object/property subscription. Build the SAME permission-filtered inventory
 * for this client; compare locally, never send unchanged rows. */
typedef struct {
   inventory_watch_t *watch;
   inventory_delivery_t *delivery;
   uint64_t revision, ordinal;
} inventory_patch_t;
static dict *inventory_patch_frame(inventory_patch_t *patch, const char *cmd) {
   dict *d = message("object", cmd, patch->watch->request);
   if (d) {
      dict_del(d, "stream.epoch");
      rr_object_seq_put(d, "stream.seq", ++patch->ordinal);
      rr_object_seq_put(d, "inventory.revision", patch->revision);
   }
   return d;
}
static gboolean inventory_patch_emit(guint index, const char *row, void *user) {
   inventory_patch_t *patch = user;
   dict *d = row ? json2dict(row) : inventory_patch_frame(patch, "inventory-remove");
   if (!d) {
      return FALSE;
   }
   if (row) {
      dict_add(d, "request.id", patch->watch->request);
      rr_object_seq_put(d, "stream.seq", ++patch->ordinal);
      rr_object_seq_put(d, "inventory.revision", patch->revision);
   }
   dict_add_uint(d, "inventory.index", index);
   g_ptr_array_add(patch->delivery->frames, d);
   return TRUE;
}
static GPtrArray *inventory_watch_rows(inventory_watch_t *w) {
   inventory_delivery_t *snapshot = inventory_collect(w->client, w->request);
   if (!snapshot) {
      return NULL;
   }
   GPtrArray *rows = g_ptr_array_new_with_free_func(free);
   size_t bytes = 0;
   bool ok = snapshot->frames->len && snapshot->frames->len <= RR_INVENTORY_ROWS_MAX + 1;
   for (guint i = 0; ok && i + 1 < snapshot->frames->len; i++) {
      dict *d = g_ptr_array_index(snapshot->frames, i);
      dict_del(d, "request.id");
      dict_del(d, "stream.epoch");
      dict_del(d, "stream.seq");
      dict_del(d, "msg.ts");
      /* Compare what this negotiated peer can actually receive. This also
       * checks serialization before publishing a batch. */
      char *wire = rr_wire_encode_peer(d, w->client);
      dict *visible = wire ? rr_wire_decode(wire) : NULL;
      free(wire);
      char *row = visible ? dict2json(visible) : NULL;
      dict_free(visible);
      if (!row || strlen(row) + 1 > RR_INVENTORY_BYTES_MAX - bytes) {
         free(row);
         ok = false;
         break;
      }
      bytes += strlen(row) + 1;
      g_ptr_array_add(rows, row);
   }
   inventory_delivery_free(snapshot);
   if (!ok) {
      g_ptr_array_unref(rows);
      return NULL;
   }
   return rows;
}
static bool inventory_watch_update(inventory_watch_t *w) {
   GPtrArray *rows = inventory_watch_rows(w);
   if (!rows || w->revision == UINT64_MAX) {
      g_clear_pointer(&rows, g_ptr_array_unref);
      return false;
   }
   inventory_delivery_t *d = g_new0(inventory_delivery_t, 1);
   d->client = w->client;
   d->watch = true;
   d->frames = g_ptr_array_new_with_free_func((GDestroyNotify)dict_free);
   inventory_patch_t patch = {.watch = w, .delivery = d, .revision = w->revision + 1};
   dict *begin = inventory_patch_frame(&patch, "inventory-begin");
   if (!begin) {
      goto fail;
   }
   rr_object_seq_put(begin, "inventory.base", w->revision);
   dict_add_uint(begin, "inventory.count", rows->len);
   g_ptr_array_add(d->frames, begin);
   if (!rr_inventory_diff(w->rows, rows, inventory_patch_emit, &patch)) {
      goto fail;
   }
   if (w->revision && d->frames->len == 1) {
      /* Entirely unchanged: no begin, end or keepalive on the wire. */
      inventory_delivery_free(d);
      g_ptr_array_unref(rows);
      return true;
   }
   dict *end = inventory_patch_frame(&patch, "inventory-end");
   if (!end) {
      goto fail;
   }
   dict_add_uint(end, "inventory.count", rows->len);
   g_ptr_array_add(d->frames, end);
   /* Do not schedule another batch until this one drains. TCP order plus
    * the explicit base/revision and ordinal checks guard the receiver. */
   g_ptr_array_unref(w->rows);
   w->rows = rows;
   w->revision = patch.revision;
   d->next = inventory_deliveries;
   inventory_deliveries = d;
   return true;
fail:
   inventory_delivery_free(d);
   g_ptr_array_unref(rows);
   return false;
}
/* Only reconcile when a producer invalidates inventory. The existing poll
 * pumps queued output; it does not periodically scan the catalog. */
static void inventory_watch_flush(void) {
   for (inventory_watch_t *w = inventory_watches; w; w = w->next) {
      if (!w->client->authenticated || !w->dirty) {
         continue;
      }
      bool pending = false;
      for (inventory_delivery_t *d = inventory_deliveries; d; d = d->next) {
         if (d->client == w->client && d->watch) {
            pending = true;
            break;
         }
      }
      if (pending) {
         continue;
      }
      w->dirty = false;
      if (!inventory_watch_update(w)) {
         rrconn_t *client = w->client;
         result(client, "object", w->request, "inventory-watch-failed");
         inventory_watch_close(client);
      }
      break;
   }
}
static void inventory_watch_start(rrconn_t *client, const char *id) {
   inventory_watch_close(client);
   inventory_watch_t *w = g_new0(inventory_watch_t, 1);
   w->client = client;
   g_strlcpy(w->request, id, sizeof(w->request));
   w->rows = g_ptr_array_new_with_free_func(free);
   w->dirty = true;
   w->next = inventory_watches;
   inventory_watches = w;
   /* Initial snapshot is sent by the transport pump. */
}

static void rr_object_request(const char *event, const char *data, rrconn_t *client, void *user) {
   if (!client || !client->authenticated || !data) {
      return;
   }

   if (!epoch) {
      epoch = g_uuid_string_random();
   }
   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   const char *family = dict_get(d, "msg.type", "");
   const char *id = dict_get(d, "request.id", NULL);
   const char *code = "invalid-request";

   if (dict_get_type(d, "request.id") != VAL_STR || !id || !*id || strlen(id) > 64) {
      goto done;
   }

   if (!strcmp(family, "object")) {
      const char *cmd = dict_get(d, "object.cmd", "");

      if (!strcmp(cmd, "inventory-watch")) {
         if (!(rr_wire_peer_features(client) & RR_WIRE_FEATURE_INVENTORY_DELTA)) {
            code = "unsupported";
            goto done;
         }
         inventory_watch_start(client, id);
         dict_free(d);
         return;
      } else if (!strcmp(cmd, "inventory")) {
         inventory(client, id);
         dict_free(d);

         return;
      } else if (!strcmp(cmd, "unsubscribe")) {
         rr_object_close_client(NULL, NULL, client, NULL);
         code = "ok";
      } else if (!strcmp(cmd, "snapshot")) {
         if (!rr_rig_registry_node(rig.rigs)) {
            code = "unavailable";
            goto done;
         }

         if (rr_rig_registry_count(rig.rigs) > 128) {
            code = "too-large";
            goto done;
         }
         rr_object_close_client(NULL, NULL, client, NULL);
         subscriber_t *s = calloc(1, sizeof(*s));

         if (!s) {
            code = "unavailable";
            goto done;
         }
         s->client = client;
         s->next = subscribers;
         subscribers = s;
         s->request = strdup(id);
         s->pending = g_ptr_array_new_with_free_func(g_free);
         s->frames = g_ptr_array_new_with_free_func((GDestroyNotify)dict_free);

         if (!s->request || !s->pending || !s->frames) {
            rr_object_close_client(NULL, NULL, client, NULL);
            code = "unavailable";
            goto done;
         }
         rr_rig_registry_foreach(rig.rigs, collect_rig, s->pending);

         if (s->pending->len >= 4096) {
            rr_object_close_client(NULL, NULL, client, NULL);
            code = "too-large";
            goto done;
         }
         dict *begin = message("object", "begin", id);

         if (begin) {
            g_ptr_array_add(s->frames, begin);
         }
         dict *node = message("object", "descriptor", id);

         if (!node) {
            rr_object_close_client(NULL, NULL, client, NULL);
            code = "unavailable";
            goto done;
         }
         dict_add(node, "object.uuid", rr_rig_registry_node(rig.rigs));
         dict_add(node, "object.type", "node");
         dict_add(node, "object.capabilities", rrserver_local_node_capabilities());
         dict_add(node, "object.room", ws_site_room());
         dict_add(node, "object.alias", cfg_get("station.name"));
         dict_add(node, "object.description", cfg_get("station.description"));
         dict_add(node, "object.location", cfg_get("station.location"));
         dict_add(node, "object.lifecycle", "persistent");
         g_ptr_array_add(s->frames, node);
         node_control_context_t controls = {.client = client, .request = id, .frames = s->frames};
         rrserver_platform_control_foreach(send_node_control, &controls);
         dict_free(d);

         return;
      }
   } else if (!strcmp(family, "property") && !strcmp(dict_get(d, "property.cmd", ""), "menu-set")) {
      const char *uuid = dict_get(d, "target", NULL);
      const char *name = dict_get(d, "property.name", NULL);
      const char *value = dict_get(d, "property.value", NULL);

      if (!client->user || !has_priv(client->user->uid, "admin|owner")) {
         code = "forbidden";
         goto done;
      }

      if (!uuid || !rr_object_uuid_valid(uuid) || !name || strncmp(name, "menu.", 5) || strlen(name) != 9 || !value || strlen(value) > 8) {
         goto done;
      }
      object_send_t ctx = {0};

      if (!resolve(uuid, &ctx) || ctx.vfo) {
         code = "unknown-object";
         goto done;
      }
      rr_backend_t *backend = rr_server_rig_backend(ctx.radio);

      if (!backend || !backend->type->api->menu_write || !backend->worker) {
         code = "unsupported";
         goto done;
      }
      rr_server_vfo_t *vfo = rr_server_vfo_find_alias(ctx.radio, "A");

      if (!vfo) {
         code = "unavailable";
         goto done;
      }
      char encoded[32];
      snprintf(encoded, sizeof(encoded), "%s:%s", name + 5, value);
      dict_value_t command = {.s = encoded};
      code = rr_backend_worker_submit(backend, vfo, RR_BACKEND_MENU_WRITE, command, NULL, NULL) ? "busy" : "ok";
   } else if (!strcmp(family, "property") && !strcmp(dict_get(d, "property.cmd", ""), "read")) {
      const char *uuid = dict_get(d, "target", NULL);
      const char *name = dict_get(d, "property.name", NULL);

      if (!uuid || !name || strncmp(name, "menu.", 5) || strlen(name) != 9 || !rr_object_uuid_valid(uuid)) {
         goto done;
      }
      object_send_t ctx = {0};

      if (!resolve(uuid, &ctx) || ctx.vfo) {
         code = "unknown-object";
         goto done;
      }
      rr_backend_t *backend = rr_server_rig_backend(ctx.radio);
      rr_property_descriptor_t descriptor;

      if (!backend || !backend->type || !backend->type->api || !rr_rig_property_describe(ctx.radio, name, &descriptor) ||
           !descriptor.readable || descriptor.type != VAL_STR || !backend->type->api->menu_read) {
         code = "unsupported";
         goto done;
      }

      if (!backend->worker) {
         code = "unavailable";
         goto done;
      }
      rr_server_vfo_t *vfo = rr_server_vfo_find_alias(ctx.radio, "A");

      if (!vfo) {
         code = "unavailable";
         goto done;
      }
      dict_value_t value = {.s = (char *)(name + 5)};
      code = rr_backend_worker_submit(backend, vfo, RR_BACKEND_MENU_READ, value, NULL, NULL) ? "busy" : "ok";
   } else if (!strcmp(family, "property") && !strcmp(dict_get(d, "property.cmd", ""), "set")) {
      const char *uuid = dict_get(d, "target", NULL);
      const char *name = dict_get(d, "property.name", NULL);

      if (!rr_object_uuid_valid(uuid) || !rr_object_name_valid(name)) {
         goto done;
      }
      object_send_t ctx = {0};

      /* A node property may be writable without corresponding to any rig. Keep system controls owner/admin-only until scoped site privileges are included in
       * the unified authorization layer. */
      if (rr_rig_registry_node(rig.rigs) && !strcmp(uuid, rr_rig_registry_node(rig.rigs))) {
         if (!client->user || !has_priv(client->user->uid, "admin|owner")) {
            code = "forbidden";
            goto done;
         }
         rr_platform_control_state_t current;

         if (!rrserver_platform_control_get(name, &current)) {
            code = "unknown-property";
            goto done;
         }

         if (!current.writable) {
            code = "read-only";
            goto done;
         }
         dict_value_t value;

         if (!rr_object_value_get(d, "property.value", VAL_INT, &value)) {
            code = "invalid-value";
            goto done;
         }
         rr_platform_control_state_t updated;

         if (!rrserver_platform_control_set(name, value.i, &updated)) {
            code = "invalid-value";
            goto done;
         }
         rrserver_objects_platform_changed(&updated);
#ifdef USE_SQLITE
         db_add_audit_event(masterdb, client->chatname, "platform.control", name);
#endif
         code = "ok";
         goto done;
      }

      if (!resolve(uuid, &ctx)) {
         code = "unknown-object";
         goto done;
      }

      if (!rr_server_rig_backend(ctx.radio)) {
         code = "unavailable";
         goto done;
      }

      if (!ctx.vfo && !strncmp(name, "vfo.", 4)) {
         code = "unknown-property";
         goto done;
      }
      rr_property_descriptor_t schema;
      bool found = ctx.vfo ? rr_vfo_property_describe(ctx.vfo, name, &schema) : rr_rig_property_describe(ctx.radio, name, &schema);

      if (!found) {
         code = "unknown-property";
         goto done;
      }

      if (!schema.writable) {
         code = "read-only";
         goto done;
      }

      if (!client->user || client->user->is_muted || !has_priv(client->user->uid, "admin|owner|tx|noob")) {
         code = "forbidden";
         goto done;
      }
      const char *room = dict_get(d, "request.room", NULL);
      bool allowed = false;
      const char *base = rr_rig_registry_room(rig.rigs, ctx.radio);
      const bool tuning = ctx.vfo && !strcmp(name, RR_PROP_VFO_FREQUENCY);
      /* Non-operating rig controls belong to the hardware, not a TX room. Keep VFO tuning, PTT, TX routing and transmitter settings scoped. The existing
       * authenticated privilege check above still applies. */
      const bool room_independent = !ctx.vfo && (!strcmp(name, RR_PROP_SPEAKER_VOLUME) || !strncmp(name, "display.", 8) || !strncmp(name, "receiver.", 9));

      if (room_independent) {
         allowed = true;
      } else if (room) {
         allowed = ctx.vfo ? ws_client_in_room(client, room) : (base && !strcasecmp(base, room) && ws_room_control_allowed(client, room, false));
      } else {
         room = base;
         allowed = base && ws_client_in_room(client, base);
      }

#ifdef USE_SQLITE

      if (allowed && ctx.vfo) {
         char *controller = db_room_vfo_controller(masterdb, rr_server_vfo_id(ctx.vfo));

         if (!controller || !room || strcasecmp(controller, room)) {
            allowed = false;
         }
         free(controller);
      }
#endif

      if (allowed && ctx.vfo) {
         /* A user-created room never gains TX authority by hosting a VFO. For frequency changes, the backend's independent-RX permission remains relevant on
          * legacy rig subrooms. */
         if (!base || strcasecmp(base, room)) {
            /* A bridge is RX-only.  Its first attached room can tune, without requiring a rig-numbered room or TX control. */
            allowed = tuning && rrserver_bridge_rig(ctx.radio) && rrserver_bridge_can_use(client) && ws_client_in_room(client, room);
         } else {
            allowed = ws_room_control_allowed(client, room, tuning);
         }
      }

      if (!allowed) {
         code = "forbidden-room";
         goto done;
      }
      rr_control_request_t control = {
         .rig = ctx.radio, .vfo = ctx.vfo, .property = name, .value_type = schema.type, .source = "property.set", .context = client};

      if (!rr_object_value_get(d, "property.value", schema.type, &control.value)) {
         code = "invalid-value";
         goto done;
      }
      bool releasing = !strcmp(name, RR_PROP_PTT) && !control.value.i && client->is_ptt;

      if (!room_independent && !releasing &&
          !ws_supervision_allowed(client, room ? room : rr_rig_registry_room(rig.rigs, ctx.radio), !strcmp(name, RR_PROP_PTT) && control.value.i)) {
         code = "supervision-required";
         goto done;
      }
      rr_property_snapshot_t state;

      if (property_read(&ctx, name, &state) && state.observed && !state.available) {
         code = "unavailable";
         goto done;
      }

      pending_control_t *pending = calloc(1, sizeof(*pending));

      if (!pending || !(pending->id = strdup(id ? id : ""))) {
         free(pending);
         code = "backend-failure";
         goto done;
      }
      pending->client = client;
      pending->next = pending_controls;
      pending_controls = pending;
      control.complete = object_control_completed;
      control.complete_user = pending;
      rr_control_result_t status = rr_rig_control(&control);

      if (status == RR_CONTROL_PENDING) {
         dict_free(d);

         return;
      }
      pending_controls = pending->next;
      free(pending->id);
      free(pending);

      switch (status) {
         case RR_CONTROL_OK: {
            code = "ok";
            break;
         }
         case RR_CONTROL_NOT_FOUND: {
            code = "unknown-property";
            break;
         }
         case RR_CONTROL_READ_ONLY: {
            code = "read-only";
            break;
         }
         case RR_CONTROL_INVALID:
         case RR_CONTROL_TYPE_MISMATCH: {
            code = "invalid-value";
            break;
         }
         case RR_CONTROL_UNSUPPORTED: {
            code = "unsupported";
            break;
         }
         default: {
            code = "backend-failure";
            break;
         }
      }
   }
done:
   result(client, !strcmp(family, "property") ? "property" : "object", id, code);
   dict_free(d);
}

static void rr_object_changed(const char *event, const char *data, rrconn_t *client, void *user) {
   if (!data) {
      return;
   }
   sequence++;
   inventory_watch_mark_dirty();

   dict *d = json2dict(data);

   if (!d) {
      return;
   }
   object_send_t ctx = {0};
   const char *name = dict_get(d, "property.name", NULL);

   if (name && resolve(dict_get(d, "target.id", NULL), &ctx)) {
      send_state(&ctx, name, "changed");
   }
   dict_free(d);
}

/* Producers without a model lifecycle event can explicitly invalidate the
 * inventory, instead of relying on recurring scans. */
static void rr_inventory_changed(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)client;
   (void)user;
   inventory_watch_mark_dirty();
}

static void rr_object_lifecycle(const char *event, const char *uuid, rrconn_t *client, void *user) {
   sequence++;
   inventory_watch_mark_dirty();

   if (!subscribers || !uuid) {
      return;
   }

   if (!strcmp(event, "object.model.removed")) {
      dict *d = message("object", "removed", NULL);

      if (d) {
         dict_add(d, "object.uuid", uuid);
      }
      send_message(NULL, d);
   } else {
      object_send_t ctx = {0};

      if (resolve(uuid, &ctx)) {
         send_object(&ctx, !strcmp(event, "object.model.added") ? "added" : "descriptor");
      }
   }
}

void rrserver_objects_register_events(void) {
   event_on(RR_OBJECT_REQUEST_EVENT, rr_object_request, NULL);
   event_on(RR_OBJECT_CLOSE_EVENT, rr_object_close_client, NULL);
   event_on(RR_PROPERTY_CHANGED_EVENT, rr_object_changed, NULL);
   event_on("object.model.added", rr_object_lifecycle, NULL);
   event_on("object.model.removed", rr_object_lifecycle, NULL);
   event_on("object.model.schema", rr_object_lifecycle, NULL);
   event_on("inventory.changed", rr_inventory_changed, NULL);
}

void rrserver_objects_fini(void) {
   while (inventory_watches) {
      inventory_watch_close(inventory_watches->client);
   }
   while (inventory_deliveries) {
      inventory_delivery_t *delivery = inventory_deliveries;
      inventory_deliveries = delivery->next;
      inventory_delivery_free(delivery);
   }

   for (pending_control_t *pending = pending_controls; pending; pending = pending->next) {
      pending->client = NULL;
   }

   while (subscribers) {
      rr_object_close_client(NULL, NULL, subscribers->client, NULL);
   }
   g_free(epoch);
   epoch = NULL;
   sequence = 0;
}

// PARITY: rrclient/objects.c and rustyrig-www/js/webui.objects.js consume one
// connection-local stream. Owner property versions remain per target/property.
void rrserver_objects_remote(rrconn_t *client, dict *d) {
   /* Relayed catalog objects are not necessarily in the local model registry. */
   const char *cmd = d ? dict_get(d, "object.cmd", "") : "";
   if (!client && (!strcmp(cmd, "added") || !strcmp(cmd, "removed") || !strcmp(cmd, "descriptor"))) {
      inventory_watch_mark_dirty();
   }
   if (!epoch) {
      epoch = g_uuid_string_random();
   }
   dict_add(d, "stream.epoch", epoch);
   rr_object_seq_put(d, "stream.seq", ++sequence);

   if (client) {
      ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
   } else {
      for (subscriber_t *s = subscribers; s; s = s->next) {
         if (s->client->authenticated) {
            ws_send_dict(NULL, s->client, d, WEBSOCKET_OP_TEXT);
         }
      }
   }
}

void rrserver_objects_room_state(rrconn_t *client, const char *room) {
   object_send_t ctx = {.client = client};
   ctx.radio = rrserver_rig_for_room(room);

   if (!ctx.radio || !ws_room_vfo_mask(room)) {
      return;
   }
   rr_rig_property_foreach(ctx.radio, send_property, &ctx);
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);

   if (!ids) {
      return;
   }
   rr_server_vfo_foreach(ctx.radio, collect_vfo, ids);

   for (unsigned i = 0; i < ids->len; i++) {
      rr_vfo_t index;

      if (resolve(g_ptr_array_index(ids, i), &ctx) && rr_server_vfo_native_index(ctx.vfo, &index) && index >= 0 && index < 32 &&
          (ws_room_vfo_mask(room) & (UINT32_C(1) << index))) {
         rr_vfo_property_foreach(ctx.vfo, send_property, &ctx);
      }
   }

   g_ptr_array_free(ids, true);
}
