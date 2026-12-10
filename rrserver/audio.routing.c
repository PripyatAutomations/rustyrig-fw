// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned, headless per-rig PCM routing policy and snapshot.
 * No GUI pointers or PTT authority are reachable through this graph. */
/* Normal server builds generate build_config.h with USE_SQLITE.
 * The standalone, SQLite-free routing unit test intentionally does not. */
#if !defined(RR_AUDIO_ROUTING_STANDALONE_TEST) && __has_include("build_config.h")
#include "build_config.h"
#endif
#include "audio.routing.h"
#include <librustyaxe/core.h>
#include <glib.h>
#include <string.h>
#include <stdint.h>
#ifndef RR_AUDIO_ROUTING_STANDALONE_TEST
/* The optional room-voice host adds one instantiated mixer per ordinary
 * room without altering rig document revision or the reusable model. */
extern void rrserver_room_voice_graph_append(rr_audio_graph_t *graph)
   __attribute__((weak));
#include <rrserver/rig.registry.h>
#include <rrserver/rig.properties.h>
#include <rrserver/globalstate.h>
extern struct GlobalState rig;
#endif
#ifdef USE_SQLITE
#include <sqlite3.h>
#include <rrserver/database.h>
#include <rrserver/cfg.rig.h>
#endif

/* The admin thread swaps a validated document under one lock. PCM threads
 * borrow only a small value snapshot, never a pointer into the document.
 * No graph allocations, SQL or GTK in a PCM callback. */
static GMutex route_lock;
static rr_audio_route_document_t *route_doc;
typedef struct {
   bool selected;
   char profile[256];
} rr_server_card_selection_t;
static GHashTable *server_cards, *server_card_profiles;
static GPrivate server_profile_return = G_PRIVATE_INIT(g_free);
static bool server_card_name_valid(const char *value) {
   if (!value || !*value || strlen(value) > 255 || !g_utf8_validate(value, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
static bool server_profile_valid(const char *value) {
   if (!value || strlen(value) > 255 || !g_utf8_validate(value, -1, NULL)) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   return true;
}
#ifdef USE_SQLITE
static void server_card_cache_set(const char *card, bool enabled, const char *profile) {
   if (!server_cards) {
      server_cards = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      server_card_profiles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   rr_server_card_selection_t *entry = g_new0(rr_server_card_selection_t, 1);
   entry->selected = enabled;
   g_strlcpy(entry->profile, profile, sizeof(entry->profile));
   g_hash_table_replace(server_cards, g_strdup(card), entry);
   char *key = rr_audio_route_card_profile_key(card);
   if (key) {
      if (enabled && *profile) {
         g_hash_table_replace(server_card_profiles, key, g_strdup(profile));
      } else {
         g_hash_table_remove(server_card_profiles, key);
         g_free(key);
      }
   }
}
#endif
bool rrserver_audio_card_get(const char *card, bool *selected, char *profile, size_t capacity) {
   if (selected) {
      *selected = false;
   }
   if (profile && capacity) {
      profile[0] = 0;
   }
   if (!server_card_name_valid(card)) {
      return false;
   }
   g_mutex_lock(&route_lock);
   const rr_server_card_selection_t *entry = server_cards ? g_hash_table_lookup(server_cards, card) : NULL;
   if (entry) {
      if (selected) {
         *selected = entry->selected;
      }
      if (profile && capacity) {
         g_strlcpy(profile, entry->profile, capacity);
      }
   }
   g_mutex_unlock(&route_lock);
   return entry != NULL;
}
typedef struct {
   char name[256], profile[256];
   bool selected;
} rr_server_card_copy_t;
void rrserver_audio_card_foreach(rrserver_audio_card_visit_fn visit, void *userdata) {
   if (!visit) {
      return;
   }
   GPtrArray *copy = g_ptr_array_new_with_free_func(g_free);
   g_mutex_lock(&route_lock);
   if (server_cards) {
      GHashTableIter iter;
      gpointer name, raw;
      g_hash_table_iter_init(&iter, server_cards);
      while (g_hash_table_iter_next(&iter, &name, &raw)) {
         const rr_server_card_selection_t *entry = raw;
         rr_server_card_copy_t *item = g_new0(rr_server_card_copy_t, 1);
         g_strlcpy(item->name, name, sizeof(item->name));
         g_strlcpy(item->profile, entry->profile, sizeof(item->profile));
         item->selected = entry->selected;
         g_ptr_array_add(copy, item);
      }
   }
   g_mutex_unlock(&route_lock);
   /* Catalog assembly may call other subsystems: never hold route_lock
    * across arbitrary callbacks or network descriptor creation. */
   for (guint i = 0; i < copy->len; i++) {
      const rr_server_card_copy_t *item = g_ptr_array_index(copy, i);
      visit(item->name, item->selected, item->profile, userdata);
   }
   g_ptr_array_unref(copy);
}
const char *rrserver_audio_card_profile_setting(const char *key) {
   if (!key) {
      return NULL;
   }
   g_mutex_lock(&route_lock);
   const char *stored = server_card_profiles ? g_hash_table_lookup(server_card_profiles, key) : NULL;
   /* The shared Pulse scan consumes this outside the mutex, so return a
    * per-thread copy rather than an entry that an admin could replace. */
   g_private_replace(&server_profile_return, stored ? g_strdup(stored) : NULL);
   const char *value = g_private_get(&server_profile_return);
   g_mutex_unlock(&route_lock);
   return value;
}
bool rrserver_audio_card_set(const char *card, bool enabled, const char *profile) {
   if (!server_card_name_valid(card) || !server_profile_valid(profile)) {
#ifdef USE_SQLITE
      Log(LOG_WARN, "audio.device", "Rejecting invalid physical card configuration (card length=%zu, profile length=%zu)", card ? strlen(card) : 0u,
          profile ? strlen(profile) : 0u);
#endif
      return false;
   }
#ifdef USE_SQLITE
   sqlite3 *configdb = rr_server_config_db();
   if (!configdb) {
      Log(LOG_WARN, "audio.device", "Cannot save physical soundcard configuration: configuration database unavailable");
      return false;
   }
   sqlite3_stmt *statement = NULL;
   if (sqlite3_prepare_v2(configdb,
                          "INSERT INTO server_audio_cards(card_name,selected,profile) "
                          "VALUES(?1,?2,?3) ON CONFLICT(card_name) "
                          "DO UPDATE SET selected=excluded.selected,"
                          "profile=excluded.profile",
                          -1, &statement, NULL) != SQLITE_OK) {
      Log(LOG_WARN, "audio.device", "Physical card SQLite prepare failed: %s", sqlite3_errmsg(configdb));
      sqlite3_finalize(statement);
      return false;
   }
   sqlite3_bind_text(statement, 1, card, -1, SQLITE_TRANSIENT);
   sqlite3_bind_int(statement, 2, enabled ? 1 : 0);
   sqlite3_bind_text(statement, 3, profile, -1, SQLITE_TRANSIENT);
   bool saved = sqlite3_step(statement) == SQLITE_DONE;
   if (!saved) {
      Log(LOG_WARN, "audio.device", "Physical card SQLite write failed: %s", sqlite3_errmsg(configdb));
   }
   sqlite3_finalize(statement);
   if (saved) {
      g_mutex_lock(&route_lock);
      server_card_cache_set(card, enabled, profile);
      g_mutex_unlock(&route_lock);
   }
   return saved;
#else
   (void)enabled;
   return false;
#endif
}
static rr_audio_route_state_t route_default_state(void) {
   return (rr_audio_route_state_t){.remote_rx = true,
                                   .serial_rx = true,
                                   .capture_to_rx = true,
                                   .tx_playback = true,
                                   .playback_to_device = true,
                                   .modem_input_enabled = true,
                                   .ptt_control_enabled = true,
                                   .talkback_to_codec = true,
                                   .remote_gain_percent = 100,
                                   .serial_gain_percent = 100};
}
unsigned rrserver_audio_routing_port_count(void) {
   return rr_audio_route_port_count();
}
bool rrserver_audio_routing_port_at(unsigned index, rrserver_audio_port_descriptor_t *out) {
   rrserver_audio_route_t state = rrserver_audio_routing_current();
   return rr_audio_route_port_at(index, &state, out);
}
const char *rrserver_audio_routing_default(void) {
   return rr_audio_route_default();
}
bool rrserver_audio_routing_parse(const char *text, rrserver_audio_route_t *out, char *error, size_t error_size) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   bool valid = rr_audio_route_document_parse(text, doc, error, error_size);
   if (valid && out) {
      *out = doc->defaults;
   }
   g_free(doc);
   return valid && out;
}
bool rrserver_audio_routing_document_validate(const char *text, char *error, size_t error_size) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   bool valid = rr_audio_route_document_parse(text, doc, error, error_size);
   if (valid) {
      /* A remote editor may never cause rrserver to instantiate a
       * rrclient-owned virtual namespace or arbitrary Pulse modules.
       * Validate the host scope before accepting the document. */
      for (unsigned i = 0; i < doc->capture_count; i++) {
         const rr_audio_route_capture_node_t *card = &doc->captures[i];
         if (card->virtual_slot &&
             !g_str_has_prefix(card->name, "pulse:rrserver-dsp")) {
            valid = false;
            if (error && error_size)
               g_strlcpy(error, "Virtual sound devices in SrvRouting must belong to rrserver", error_size);
            break;
         }
      }
   }
   if (valid) {
      /* Validate the real shared host topology when it fits the bounded
       * graph snapshot. A large historical rig inventory retains per-rig
       * validation until the executable host graph grows its capacity. */
      if (doc->rig_count && doc->rig_count <= RR_AUDIO_GRAPH_MAX_NODES / 10u) {
         rr_audio_graph_t *combined = rr_audio_route_document_pcm_graph(doc, 48000);
         valid = combined != NULL;
         rr_audio_graph_free(combined);
      }
      for (unsigned i = 0; valid && i <= doc->rig_count; i++) {
         const rr_audio_route_state_t *state = i ? &doc->rigs[i - 1].state : &doc->defaults;
         rr_audio_graph_t *graph = rr_audio_route_fabric_create(state);
         rr_audio_route_matrix_t execute;
         if (!graph || !rr_audio_route_compile_matrix(state, &execute)) {
            valid = false;
         }
         if (graph) {
            rr_audio_graph_free(graph);
         }
         if (!valid) {
            break;
         }
      }
      for (unsigned i = 0; i < doc->modem_count && valid; i++) {
         const rr_audio_route_modem_t *modem = &doc->modems[i];
         rr_audio_route_state_t state = rr_audio_route_document_state(doc, modem->rig_uuid);
         rr_audio_route_document_modem_state(doc, modem->rig_uuid, modem->name, &state.aux_to_transport, &state.aux_to_playback);
         rr_audio_graph_t *graph = rr_audio_route_fabric_create(&state);
         /* Validate the per-worker source path as an executable graph. */
         rr_audio_route_matrix_t matrix;
         valid = graph && rr_audio_route_compile_matrix(&state, &matrix);
         if (graph) {
            rr_audio_graph_free(graph);
         }
      }
      if (!valid && error && error_size) {
         g_strlcpy(error, "Unsupported PCM direction, feedback or clock path", error_size);
      }
   }
   g_free(doc);
   return valid;
}
bool rrserver_audio_routing_apply(const char *text) {
   if (!rrserver_audio_routing_document_validate(text, NULL, 0)) {
      return false;
   }
   rr_audio_route_document_t *next = g_new0(rr_audio_route_document_t, 1);
   if (!rr_audio_route_document_parse(text, next, NULL, 0)) {
      g_free(next);
      return false;
   }
   g_mutex_lock(&route_lock);
   rr_audio_route_document_t *old = route_doc;
   route_doc = next;
   g_mutex_unlock(&route_lock);
   g_free(old);
   return true;
}
rrserver_audio_route_t rrserver_audio_routing_current_rig(const char *uuid) {
   g_mutex_lock(&route_lock);
   rrserver_audio_route_t current = route_doc ? rr_audio_route_document_state(route_doc, uuid) : route_default_state();
   /* Physical card cables are authoritative over retired rig-owned device
    * flags. Enable the corresponding PCM input/output only for rigs whose
    * graph actually contains a cable. No PTT state is changed. */
   if (route_doc && uuid) {
      for (unsigned i = 0; i < route_doc->capture_edge_count; i++) {
         if (!g_ascii_strcasecmp(route_doc->capture_edges[i].rig_uuid, uuid)) {
            current.capture_to_rx = true;
         }
      }
      for (unsigned i = 0; i < route_doc->sink_edge_count; i++) {
         if (!g_ascii_strcasecmp(route_doc->sink_edges[i].rig_uuid, uuid)) {
            current.playback_to_device = true;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   return current;
}
bool rrserver_audio_routing_modem_hq_input(const char *rig_uuid, const char *worker_name) {
   if (!rig_uuid || !worker_name) {
      return false;
   }
   g_mutex_lock(&route_lock);
   bool enabled = rr_audio_route_document_modem_hq_input(route_doc, rig_uuid, worker_name);
   g_mutex_unlock(&route_lock);
   return enabled;
}
/* A graph cannot assert PTT. It may only inhibit a request which already
 * passed through the server's authorized talker, quota and interlock path. */
bool rrserver_audio_routing_ptt_allowed(const char *uuid) {
   return uuid && *uuid && rrserver_audio_routing_current_rig(uuid).ptt_control_enabled;
}
bool rrserver_audio_routing_ptt_changed(const char *snapshot) {
   if (!snapshot) {
      return false;
   }
   rr_audio_route_document_t *next = g_new0(rr_audio_route_document_t, 1);
   if (!rr_audio_route_document_parse(snapshot, next, NULL, 0)) {
      g_free(next);
      return false;
   }
   bool changed = false;
   g_mutex_lock(&route_lock);
   const bool old_default = route_doc ? route_doc->defaults.ptt_control_enabled : true;
   if (old_default != next->defaults.ptt_control_enabled) {
      changed = true;
   }
   if (!changed) {
      for (unsigned i = 0; i < next->rig_count && !changed; i++) {
         const rr_audio_route_rig_t *entry = &next->rigs[i];
         const bool old = route_doc ? rr_audio_route_document_state(route_doc, entry->uuid).ptt_control_enabled : true;
         if (old != entry->state.ptt_control_enabled) {
            changed = true;
         }
      }
      for (unsigned i = 0; route_doc && i < route_doc->rig_count && !changed; i++) {
         const rr_audio_route_rig_t *entry = &route_doc->rigs[i];
         const bool now = rr_audio_route_document_state(next, entry->uuid).ptt_control_enabled;
         if (now != entry->state.ptt_control_enabled) {
            changed = true;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   g_free(next);
   return changed;
}

bool rrserver_audio_routing_plan_rig(const char *uuid, rr_audio_route_matrix_t *out) {
   if (!out) {
      return false;
   }
   rrserver_audio_route_t state = rrserver_audio_routing_current_rig(uuid);
   return rr_audio_route_compile_matrix(&state, out);
}
bool rrserver_audio_routing_plan_modem(const char *uuid, const char *name, rr_audio_route_matrix_t *out) {
   if (!out || !uuid || !name) {
      return false;
   }
   g_mutex_lock(&route_lock);
   rrserver_audio_route_t state = route_doc ? rr_audio_route_document_state(route_doc, uuid) : route_default_state();
   if (route_doc) {
      rr_audio_route_document_modem_state(route_doc, uuid, name, &state.aux_to_transport, &state.aux_to_playback);
   }
   g_mutex_unlock(&route_lock);
   return rr_audio_route_compile_matrix(&state, out);
}
rrserver_audio_route_t rrserver_audio_routing_current(void) {
   return rrserver_audio_routing_current_rig(NULL);
}
size_t rrserver_audio_routing_control_links(rrserver_vfo_control_link_t *out, size_t capacity) {
   size_t count = 0;
   g_mutex_lock(&route_lock);
   for (unsigned i = 0; route_doc && i < route_doc->rig_count; i++) {
      const rr_audio_route_rig_t *rig = &route_doc->rigs[i];
      for (unsigned mode = 0; mode < 2; mode++) {
         const char *source = mode ? rig->mode_source_rig : rig->frequency_source_rig;
         if (!*source) {
            continue;
         }
         if (out && count < capacity) {
            rrserver_vfo_control_link_t *link = &out[count];
            memset(link, 0, sizeof(*link));
            g_strlcpy(link->source_rig, source, sizeof(link->source_rig));
            g_strlcpy(link->destination_rig, rig->uuid, sizeof(link->destination_rig));
            link->mode = mode != 0;
         }
         count++;
      }
   }
   g_mutex_unlock(&route_lock);
   return count;
}
bool rrserver_audio_routing_sdr_mode_source(const char *slice, char *uuid, size_t capacity) {
   if (uuid && capacity) {
      uuid[0] = 0;
   }
   if (!slice || !uuid || !capacity) {
      return false;
   }
   bool present = false;
   g_mutex_lock(&route_lock);
   if (route_doc) {
      for (unsigned i = 0; i < route_doc->sdr_count; i++) {
         const rr_audio_route_sdr_t *entry = &route_doc->sdrs[i];
         if (!strcmp(entry->name, slice) && entry->mode_source_rig[0]) {
            g_strlcpy(uuid, entry->mode_source_rig, capacity);
            present = true;
            break;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   return present;
}
bool rrserver_audio_routing_sdr_frequency_source(const char *slice, char *uuid, size_t capacity) {
   if (uuid && capacity) {
      uuid[0] = 0;
   }
   if (!slice || !uuid || !capacity) {
      return false;
   }
   bool present = false;
   g_mutex_lock(&route_lock);
   if (route_doc) {
      for (unsigned i = 0; i < route_doc->sdr_count; i++) {
         const rr_audio_route_sdr_t *entry = &route_doc->sdrs[i];
         if (!strcmp(entry->name, slice) && entry->frequency_source_rig[0]) {
            g_strlcpy(uuid, entry->frequency_source_rig, capacity);
            present = true;
            break;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   return present;
}
bool rrserver_audio_routing_sdr_edge(const char *slice, unsigned edge) {
   if (!slice || edge >= 3) {
      return false;
   }
   g_mutex_lock(&route_lock);
   bool enabled = rr_audio_route_document_sdr_edge(route_doc, slice, edge);
   g_mutex_unlock(&route_lock);
   return enabled;
}
void rrserver_audio_routing_script_status(const char *rig_uuid, const char *source, bool *network, bool *playback) {
   if (network) {
      *network = false;
   }
   if (playback) {
      *playback = false;
   }
   if (!rig_uuid || !source || !g_str_has_prefix(source, "rrs.")) {
      return;
   }
   g_mutex_lock(&route_lock);
   for (unsigned i = 0; route_doc && i < route_doc->modem_count; i++) {
      const rr_audio_route_modem_t *m = &route_doc->modems[i];
      if (!g_ascii_strcasecmp(m->rig_uuid, rig_uuid) && !strcmp(m->name, source) && !m->inherit_routing) {
         if (network) {
            *network = m->network;
         }
         if (playback) {
            *playback = m->playback;
         }
         break;
      }
   }
   g_mutex_unlock(&route_lock);
}
void rrserver_audio_routing_script_routes(const char *source, rrserver_script_pcm_route_visit_fn visit, void *user) {
   if (!source || !g_str_has_prefix(source, "rrs.") || !visit || strlen(source) >= 96) {
      return;
   }
   /* Copy under the routing lock, then invoke the caller without it.
    * Only EXACT explicitly configured auxiliary source entries qualify.
    * Inherited/default modem routing must never activate a script. */
   char rigs[RR_AUDIO_ROUTE_MAX_MODEMS][64] = {{0}};
   unsigned count = 0;
   g_mutex_lock(&route_lock);
   for (unsigned i = 0; route_doc && i < route_doc->modem_count; i++) {
      const rr_audio_route_modem_t *m = &route_doc->modems[i];
      if (strcmp(m->name, source) || m->inherit_routing || (!m->network && !m->playback)) {
         continue;
      }
      if (count < RR_AUDIO_ROUTE_MAX_MODEMS) {
         g_strlcpy(rigs[count++], m->rig_uuid, sizeof(rigs[0]));
      }
   }
   g_mutex_unlock(&route_lock);
   for (unsigned i = 0; i < count; i++) {
      visit(rigs[i], user);
   }
}
bool rrserver_audio_routing_has_physical_cards(void) {
   g_mutex_lock(&route_lock);
   const bool present = route_doc && (route_doc->capture_count || route_doc->sink_count);
   g_mutex_unlock(&route_lock);
   return present;
}
bool rrserver_audio_routing_sink_snapshot(rr_audio_route_document_t *out) {
   if (!out) {
      return false;
   }
   g_mutex_lock(&route_lock);
   if (route_doc) {
      *out = *route_doc;
   } else {
      rr_audio_route_document_init(out);
   }
   g_mutex_unlock(&route_lock);
   return true;
}
/* Construct the same headless, executable PCM fabric used by the server
 * validator. Make a routing-policy copy under the short route lock, then
 * build and walk the snapshot without holding the lock. No live DSP objects
 * or PTT state are exposed. The caller must validate a rig UUID first. */
#ifndef RR_AUDIO_ROUTING_STANDALONE_TEST
static bool graph_snapshot_add_rig(rr_server_rig_t *radio, void *user) {
   rr_audio_route_document_t *document = user;
   const char *uuid = rr_server_rig_id(radio);
   /* An unconfigured rig inherits the document defaults. A graph snapshot
    * does not register or modify a live backend or grant PTT permissions. */
   return !uuid || !rr_audio_route_document_ensure(document, uuid);
}
#endif
bool rrserver_audio_routing_graph_snapshot_all(rr_audio_graph_snapshot_t *out) {
   if (!out)
      return false;
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   if (!document)
      return false;
   g_mutex_lock(&route_lock);
   if (route_doc)
      *document = *route_doc;
   else
      rr_audio_route_document_init(document);
   g_mutex_unlock(&route_lock);
   bool ok = true;
#ifndef RR_AUDIO_ROUTING_STANDALONE_TEST
   if (rig.rigs)
      ok = !rr_rig_registry_foreach(rig.rigs, graph_snapshot_add_rig, document);
#endif
   rr_audio_graph_t *graph = ok ? rr_audio_route_document_pcm_graph(document, 48000) : NULL;
#ifndef RR_AUDIO_ROUTING_STANDALONE_TEST
   if (graph && rrserver_room_voice_graph_append) {
      rrserver_room_voice_graph_append(graph);
   }
#endif
   ok = graph && rr_audio_graph_snapshot(graph, out);
   rr_audio_graph_free(graph);
   g_free(document);
   return ok;
}
bool rrserver_audio_routing_graph_snapshot_rig(const char *rig_uuid, rr_audio_graph_snapshot_t *out) {
   if (!rig_uuid || !*rig_uuid || strlen(rig_uuid) >= 64 || !out) {
      return false;
   }
   rr_audio_route_state_t state;
   g_mutex_lock(&route_lock);
   state = route_doc ? rr_audio_route_document_state(route_doc, rig_uuid) : route_default_state();
   g_mutex_unlock(&route_lock);
   rr_audio_graph_t *graph = rr_audio_route_fabric_create(&state);
   if (!graph) {
      return false;
   }
   bool ok = rr_audio_graph_snapshot(graph, out);
   rr_audio_graph_free(graph);
   return ok;
}
bool rrserver_audio_routing_graph_origins_rig(const char *rig_uuid, const char *endpoint, unsigned channel_mask, rr_ag_origins_t *out) {
   if (!out || !endpoint || !*endpoint) {
      return false;
   }
   rr_audio_graph_snapshot_t *snap = g_new0(rr_audio_graph_snapshot_t, 1);
   if (!snap) {
      return false;
   }
   bool ok = rrserver_audio_routing_graph_snapshot_rig(rig_uuid, snap) && rr_audio_graph_snapshot_origins(snap, endpoint, channel_mask, out);
   g_free(snap);
   return ok;
}

char *rrserver_audio_routing_snapshot(void) {
   rr_audio_route_document_t *copy = g_new0(rr_audio_route_document_t, 1);
   g_mutex_lock(&route_lock);
   if (route_doc) {
      *copy = *route_doc;
   } else {
      rr_audio_route_document_init(copy);
   }
   g_mutex_unlock(&route_lock);
   char *text = rr_audio_route_document_format(copy);
   g_free(copy);
   return text;
}

static const char *route_device(const rr_audio_route_document_t *doc, const char *uuid, bool capture) {
   if (!doc || !uuid) {
      return "";
   }
   for (unsigned i = 0; i < doc->rig_count; i++) {
      const rr_audio_route_rig_t *rig = &doc->rigs[i];
      if (!g_ascii_strcasecmp(rig->uuid, uuid)) {
         return capture ? rig->capture_device : rig->playback_device;
      }
   }
   return "";
}
int rrserver_audio_routing_capture_channel(const char *uuid) {
   int channel = -1;
   g_mutex_lock(&route_lock);
   if (route_doc && uuid) {
      for (unsigned i = 0; i < route_doc->rig_count; i++) {
         const rr_audio_route_rig_t *rig = &route_doc->rigs[i];
         if (!g_ascii_strcasecmp(rig->uuid, uuid)) {
            if (rig->capture_channel) {
               channel = (int)rig->capture_channel - 1;
            }
            break;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   return channel;
}
bool rrserver_audio_routing_endpoint_for_rig(const char *uuid, bool sink, char *out, size_t capacity) {
   if (!out || !capacity) return false;
   out[0]=0;
   bool found=false;
   g_mutex_lock(&route_lock);
   if (route_doc && uuid) {
      for (unsigned i=0;i<route_doc->rig_count;++i) {
         const rr_audio_route_rig_t *rig=&route_doc->rigs[i];
         if (g_ascii_strcasecmp(rig->uuid,uuid)) continue;
         const char *name=sink ? rig->sink_endpoint : rig->source_endpoint;
         found=*name && strlen(name)<capacity;
         if (found) g_strlcpy(out,name,capacity);
         break;
      }
   }
   g_mutex_unlock(&route_lock);
   return found;
}
bool rrserver_audio_routing_device_for_rig(const char *uuid, bool capture, char *out, size_t capacity) {
   if (!out || !capacity) {
      return false;
   }
   out[0] = 0;
   g_mutex_lock(&route_lock);
   const char *device = route_device(route_doc, uuid, capture);
   bool selected = *device && strlen(device) < capacity;
   if (selected) {
      g_strlcpy(out, device, capacity);
   }
   g_mutex_unlock(&route_lock);
   return selected;
}
bool rrserver_audio_routing_playback_layout(const char *uuid, unsigned *channels, unsigned *left, unsigned *right) {
   if (channels) {
      *channels = 0;
   }
   if (left) {
      *left = 0;
   }
   if (right) {
      *right = 1;
   }
   if (!uuid) {
      return false;
   }
   bool found = false;
   g_mutex_lock(&route_lock);
   if (route_doc) {
      for (unsigned i = 0; i < route_doc->rig_count; i++) {
         const rr_audio_route_rig_t *rig = &route_doc->rigs[i];
         if (!g_ascii_strcasecmp(rig->uuid, uuid) && rig->playback_channels) {
            if (channels) {
               *channels = rig->playback_channels;
            }
            if (left) {
               *left = rig->playback_left_channel;
            }
            if (right) {
               *right = rig->playback_right_channel;
            }
            found = true;
            break;
         }
      }
   }
   g_mutex_unlock(&route_lock);
   return found;
}
bool rrserver_audio_routing_needs_engine(const char *snapshot) {
   if (!snapshot) {
      return false;
   }
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   bool valid = rr_audio_route_document_parse(snapshot, document, NULL, 0);
   bool needed = false;
   if (valid) {
      needed = document->defaults.aux_to_playback;
      for (unsigned i = 0; i < document->rig_count && !needed; i++) {
         needed = document->rigs[i].state.aux_to_playback;
      }
      for (unsigned i = 0; i < document->modem_count && !needed; i++) {
         const rr_audio_route_modem_t *worker = &document->modems[i];
         bool network = false, playback = false;
         rr_audio_route_document_modem_state(document, worker->rig_uuid, worker->name, &network, &playback);
         needed = playback;
      }
   }
   g_free(document);
   return needed;
}
static const rr_audio_route_rig_t *route_rig(const rr_audio_route_document_t *document, const char *uuid) {
   if (!document || !uuid) {
      return NULL;
   }
   for (unsigned i = 0; i < document->rig_count; i++) {
      if (!g_ascii_strcasecmp(document->rigs[i].uuid, uuid)) {
         return &document->rigs[i];
      }
   }
   return NULL;
}
static bool route_speaker_layout_differs(const rr_audio_route_document_t *before, const rr_audio_route_document_t *after, const char *uuid) {
   const rr_audio_route_rig_t *a = route_rig(before, uuid);
   const rr_audio_route_rig_t *b = route_rig(after, uuid);
   unsigned ac = a ? a->playback_channels : 0, bc = b ? b->playback_channels : 0;
   return ac != bc || (ac && (a->playback_left_channel != b->playback_left_channel || a->playback_right_channel != b->playback_right_channel));
}
bool rrserver_audio_routing_devices_changed(const char *snapshot) {
   if (!snapshot) {
      return false;
   }
   rr_audio_route_document_t *next = g_new0(rr_audio_route_document_t, 1);
   bool valid = rr_audio_route_document_parse(snapshot, next, NULL, 0);
   bool changed = false;
   if (valid) {
      g_mutex_lock(&route_lock);
      /* A graph-owned sink is a physical endpoint. Detect additions,
       * deletions and layout/rate changes as device reconfiguration;
       * dragging a node is only a visual edit. */
      const unsigned old_count = route_doc ? route_doc->sink_count : 0;
      if (old_count != next->sink_count) {
         changed = true;
      } else {
         for (unsigned i = 0; i < next->sink_count; i++) {
            const rr_audio_route_sink_node_t *before = &route_doc->sinks[i];
            const rr_audio_route_sink_node_t *after = &next->sinks[i];
            if (strcmp(before->name, after->name) || before->sample_rate_hz != after->sample_rate_hz || before->channels != after->channels) {
               changed = true;
               break;
            }
         }
      }
      const unsigned previous_edges = route_doc ? route_doc->sink_edge_count : 0;
      if (!changed && previous_edges != next->sink_edge_count) {
         changed = true;
      }
      for (unsigned i = 0; !changed && i < next->sink_edge_count; i++) {
         const rr_audio_route_sink_edge_t *before = &route_doc->sink_edges[i];
         const rr_audio_route_sink_edge_t *after = &next->sink_edges[i];
         if (g_ascii_strcasecmp(before->rig_uuid, after->rig_uuid) || before->source_channel != after->source_channel ||
             before->sink_index != after->sink_index || before->sink_channel != after->sink_channel || before->gain_percent != after->gain_percent) {
            changed = true;
         }
      }
      /* Independent capture cards share the same native endpoint reload
       * lifetime as graph-owned playback. Position edits are purely visual. */
      const unsigned previous_caps = route_doc ? route_doc->capture_count : 0;
      const unsigned previous_cap_edges = route_doc ? route_doc->capture_edge_count : 0;
      if (previous_caps != next->capture_count || previous_cap_edges != next->capture_edge_count) {
         changed = true;
      }
      for (unsigned i = 0; !changed && i < next->capture_count; i++) {
         const rr_audio_route_capture_node_t *a = &route_doc->captures[i];
         const rr_audio_route_capture_node_t *b = &next->captures[i];
         if (strcmp(a->name, b->name) || a->sample_rate_hz != b->sample_rate_hz || a->channels != b->channels) {
            changed = true;
         }
      }
      for (unsigned i = 0; !changed && i < next->capture_edge_count; i++) {
         const rr_audio_route_capture_edge_t *a = &route_doc->capture_edges[i];
         const rr_audio_route_capture_edge_t *b = &next->capture_edges[i];
         if (a->capture_index != b->capture_index || a->source_channel != b->source_channel || g_ascii_strcasecmp(a->rig_uuid, b->rig_uuid) ||
             a->target_channel != b->target_channel || a->gain_percent != b->gain_percent) {
            changed = true;
         }
      }
      if (route_doc) {
         for (unsigned i = 0; i < route_doc->rig_count && !changed; i++) {
            const char *uuid = route_doc->rigs[i].uuid;
            const rr_audio_route_rig_t *before = route_rig(route_doc, uuid);
            const rr_audio_route_rig_t *after = route_rig(next, uuid);
            if ((before ? before->capture_channel : 0) != (after ? after->capture_channel : 0)) {
               changed = true;
               break;
            }
            if (route_speaker_layout_differs(route_doc, next, uuid)) {
               changed = true;
               break;
            }
            for (unsigned direction = 0; direction < 2; direction++) {
               if (strcmp(route_device(route_doc, uuid, direction == 0), route_device(next, uuid, direction == 0))) {
                  changed = true;
                  break;
               }
            }
         }
      }
      for (unsigned i = 0; i < next->rig_count && !changed; i++) {
         const char *uuid = next->rigs[i].uuid;
         const rr_audio_route_rig_t *before = route_rig(route_doc, uuid);
         const rr_audio_route_rig_t *after = route_rig(next, uuid);
         if ((before ? before->capture_channel : 0) != (after ? after->capture_channel : 0)) {
            changed = true;
            break;
         }
         if (route_speaker_layout_differs(route_doc, next, uuid)) {
            changed = true;
            break;
         }
         for (unsigned direction = 0; direction < 2; direction++) {
            if (strcmp(route_device(route_doc, uuid, direction == 0), route_device(next, uuid, direction == 0))) {
               changed = true;
               break;
            }
         }
      }
      g_mutex_unlock(&route_lock);
   }
   g_free(next);
   return valid && changed;
}
const void *rrserver_audio_routing_process(const void *pcm, size_t bytes, unsigned gain_percent) {
   return rr_audio_route_pcm_gain(pcm, bytes, gain_percent);
}
bool rrserver_audio_routing_import_save(const char *snapshot) {
#ifdef USE_SQLITE
   if (!snapshot || !rrserver_audio_routing_document_validate(snapshot,NULL,0)) {
      Log(LOG_WARN,"routing","Cannot import SrvRouting graph: empty or invalid snapshot");
      return false;
   }
   sqlite3 *db=rr_server_config_db();
   if (!db || sqlite3_exec(db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK) {
      Log(LOG_WARN,"routing","Cannot import SrvRouting graph: configuration database unavailable or transaction refused%s%s",
          db ? ": " : "",db ? sqlite3_errmsg(db) : "");
      return false;
   }
   sqlite3_stmt *st=NULL;
   bool ok=sqlite3_prepare_v2(db,
      "INSERT OR IGNORE INTO server_routing_graphs(name,revision,snapshot,updated_by,updated_at)"
      " VALUES('audio',1,?1,'config-import',strftime('%s','now'))",-1,&st,NULL)==SQLITE_OK;
   if (ok) {
      sqlite3_bind_text(st,1,snapshot,-1,SQLITE_TRANSIENT);
      ok=sqlite3_step(st)==SQLITE_DONE && sqlite3_changes(db)==1;
   }
   sqlite3_finalize(st);
   if (ok) ok=sqlite3_exec(db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
   if (!ok) {
      Log(LOG_WARN,"routing","SrvRouting graph import not saved: %s",sqlite3_errmsg(db));
      sqlite3_exec(db,"ROLLBACK",NULL,NULL,NULL);
   } else Log(LOG_INFO,"routing","Imported initial SrvRouting snapshot into configuration database");
   return ok;
#else
   (void)snapshot;
   return false;
#endif
}
rrserver_audio_load_result_t rrserver_audio_routing_load(bool automatic) {
   /* First boot uses the configured auto-plumb policy. Do not persist
    * generated defaults: a human edit becomes authoritative only on Save. */
   const char *defaults = rr_audio_route_default();
   rr_audio_route_document_t *initial = g_new0(rr_audio_route_document_t, 1);
   if (!rr_audio_route_document_parse(defaults, initial, NULL, 0)) {
      Log(LOG_CRIT,"routing","Builtin default SrvRouting graph failed to parse; audio routing unavailable");
      g_free(initial);
      return RR_SRV_AUDIO_ROUTE_INVALID;
   }
   if (!automatic) {
      initial->defaults.remote_rx = false;
      initial->defaults.serial_rx = false;
      initial->defaults.capture_to_rx = false;
      initial->defaults.tx_playback = false;
      initial->defaults.talkback_to_codec = false;
      initial->defaults.talkback_to_serial = false;
      initial->defaults.capture_monitor = false;
   }
   char *snapshot = rr_audio_route_document_format(initial);
   g_free(initial);
   if (!snapshot) {
      Log(LOG_CRIT,"routing","Cannot serialize default SrvRouting graph; audio routing unavailable");
      return RR_SRV_AUDIO_ROUTE_INVALID;
   }
   bool applied = rrserver_audio_routing_apply(snapshot);
   g_free(snapshot);
   if (!applied) {
      Log(LOG_CRIT,"routing","Cannot apply default SrvRouting graph; audio routing unavailable");
      return RR_SRV_AUDIO_ROUTE_INVALID;
   }
   /* File snapshots are evaluated before any optional SQLite revision.
    * In file-only mode they are authoritative; with dynamic config a saved
    * admin graph may override them. No write-back into the source file. */
#ifndef RR_AUDIO_ROUTING_STANDALONE_TEST
   const char *file_path = cfg_get("audio.routing.file");
   if (file_path && *file_path) {
      gchar *contents = NULL;
      gsize size = 0;
      GError *file_error=NULL;
      const bool read_ok = g_file_get_contents(file_path, &contents, &size, &file_error);
      bool valid = read_ok && size > 0 && rrserver_audio_routing_apply(contents);
      if (!valid) Log(LOG_WARN,"routing","SrvRouting file '%s' rejected: %s",
                      file_path,file_error ? file_error->message :
                      !read_ok ? "read failed" : !size ? "file is empty" : "invalid or inapplicable graph");
      g_clear_error(&file_error);
      g_free(contents);
      if (!valid) {
         return RR_SRV_AUDIO_ROUTE_INVALID;
      }
   }
#endif
#ifdef USE_SQLITE
   /* The selected configuration SQLite handle is persistent in UI-first
    * mode and in-memory when core.dynamic-config=false. Either way the
    * file graph has already initialized the effective runtime state. */
   sqlite3 *configdb = rr_server_config_db();
   if (!configdb) {
      Log(LOG_WARN,"routing","SrvRouting configuration database unavailable; defaults active");
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   if (sqlite3_exec(configdb,
                    "CREATE TABLE IF NOT EXISTS server_routing_graphs("
                    "name TEXT PRIMARY KEY, revision INTEGER NOT NULL,"
                    "snapshot TEXT NOT NULL, updated_by TEXT NOT NULL,"
                    "updated_at INTEGER NOT NULL)",
                    NULL, NULL, NULL) != SQLITE_OK) {
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   if (sqlite3_exec(configdb,
                    "CREATE TABLE IF NOT EXISTS server_audio_cards("
                    "card_name TEXT PRIMARY KEY, selected INTEGER NOT NULL,"
                    "profile TEXT NOT NULL)",
                    NULL, NULL, NULL) != SQLITE_OK) {
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   sqlite3_stmt *card_query = NULL;
   if (sqlite3_prepare_v2(configdb, "SELECT card_name,selected,profile FROM server_audio_cards", -1, &card_query, NULL) != SQLITE_OK) {
      sqlite3_finalize(card_query);
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   int card_step;
   while ((card_step = sqlite3_step(card_query)) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(card_query, 0);
      bool enabled = sqlite3_column_int(card_query, 1) != 0;
      const char *profile = (const char *)sqlite3_column_text(card_query, 2);
      if (server_card_name_valid(name) && server_profile_valid(profile)) {
         g_mutex_lock(&route_lock);
         server_card_cache_set(name, enabled, profile);
         g_mutex_unlock(&route_lock);
      }
   }
   sqlite3_finalize(card_query);
   if (card_step != SQLITE_DONE) {
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   sqlite3_stmt *statement = NULL;
   if (sqlite3_prepare_v2(configdb, "SELECT snapshot FROM server_routing_graphs WHERE name='audio'", -1, &statement, NULL) != SQLITE_OK) {
      sqlite3_finalize(statement);
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   int step = sqlite3_step(statement);
   rrserver_audio_load_result_t result = RR_SRV_AUDIO_ROUTE_DEFAULT;
   if (step == SQLITE_ROW) {
      Log(LOG_INFO,"routing","Loading saved SrvRouting graph from configuration database");
      char *value = g_strdup((const char *)sqlite3_column_text(statement, 0));
      sqlite3_finalize(statement);
      statement = NULL; /* Release the SELECT before any schema-reset UPDATE. */
      result = value && rrserver_audio_routing_apply(value) ? RR_SRV_AUDIO_ROUTE_SAVED : RR_SRV_AUDIO_ROUTE_INVALID;
      if (result == RR_SRV_AUDIO_ROUTE_INVALID && value) {
         rr_audio_route_document_t *diagnostic=g_new0(rr_audio_route_document_t,1);
         char reason[256]={0};
         (void)rr_audio_route_document_parse(value,diagnostic,reason,sizeof(reason));
         Log(LOG_WARN,"routing","Saved SrvRouting graph rejected on startup: %s; runtime is using defaults; stored v5 document retained",
             reason[0]?reason:"runtime audio route validation failed");
         g_free(diagnostic);
         /* HEAD-only development: old snapshots are reset, not migrated.
          * Invalid v5 documents are left in SQLite for investigation. */
         GKeyFile *stored = g_key_file_new();
         GError *error = NULL;
         int version = 0;
         if (g_key_file_load_from_data(stored, value, -1, G_KEY_FILE_NONE, &error)) {
            version = g_key_file_get_integer(stored, "audio-routing", "version", NULL);
         }
         g_clear_error(&error);
         g_key_file_unref(stored);
         if (version > 0 && version < 5) {
            char *reset = rrserver_audio_routing_snapshot();
            sqlite3_stmt *update = NULL;
            if (reset && sqlite3_prepare_v2(configdb,
                                            "UPDATE server_routing_graphs SET snapshot=?1,"
                                            "revision=revision+1,updated_by='v5-schema-reset',"
                                            "updated_at=strftime('%s','now') WHERE name='audio'",
                                            -1, &update, NULL) == SQLITE_OK) {
               sqlite3_bind_text(update, 1, reset, -1, SQLITE_TRANSIENT);
               if (sqlite3_step(update) == SQLITE_DONE && sqlite3_changes(configdb) == 1) {
                  Log(LOG_WARN, "routing",
                      "Reset obsolete v%d PCM graph to v5 defaults "
                      "(development schema; no migration)",
                      version);
                  result = RR_SRV_AUDIO_ROUTE_DEFAULT;
               }
            }
            sqlite3_finalize(update);
            g_free(reset);
         }
      }
      g_free(value);
   } else if (step != SQLITE_DONE) {
      Log(LOG_WARN,"routing","Cannot read saved SrvRouting graph: %s",sqlite3_errmsg(configdb));
      result = RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   sqlite3_finalize(statement);
   if (result == RR_SRV_AUDIO_ROUTE_DEFAULT)
      Log(LOG_INFO,"routing","SrvRouting initialized with default graph (auto-plumb=%s)",automatic ? "enabled" : "disabled");
   else if (result == RR_SRV_AUDIO_ROUTE_SAVED)
      Log(LOG_INFO,"routing","SrvRouting saved graph applied successfully");
   return result;
#else
   return RR_SRV_AUDIO_ROUTE_DEFAULT;
#endif
}
