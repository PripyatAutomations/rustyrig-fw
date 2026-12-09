//
// rrserver/backend.c: Abstraction to allow implementing new pluggable backends
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <math.h>
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/objects.h>
#include <rrserver/globalstate.h>
#include <rrserver/backend.h>
#include <rrserver/backend.worker.h>
#include <rrserver/rig.compat.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/rig.properties.h>
#include <rrserver/rig.registry.h>
#include <rrserver/rig.rooms.h>
#include <rrserver/media.h>
#include <librrprotocol/ws.mediachan.h>
#ifdef USE_SQLITE
#include <rrserver/database.h>
#endif

extern struct GlobalState rig;

static const char *bool2str(bool value) {
   return value ? "true" : "false";
}

static const char *rr_vfo_name(rr_vfo_t vfo) {
   return (vfo >= VFO_A && vfo < MAX_VFOS) ? vfo_name(vfo) : "-";
}

static rr_server_rig_t *rr_default_radio(void) {
   return rr_rig_registry_default(rig.rigs);
}

static rr_backend_t *rr_default_backend(void) {
   rr_server_rig_t *radio = rr_default_radio();

   return radio ? rr_server_rig_backend(radio) : NULL;
}

static rr_server_vfo_t *rr_radio_vfo(rr_server_rig_t *radio, rr_vfo_t native_index) {
   if (!radio || native_index < VFO_A || native_index >= MAX_VFOS) {
      return NULL;
   }
   char alias[2] = {(char)('A' + native_index), '\0'};

   return rr_server_vfo_find_alias(radio, alias);
}

static rr_server_vfo_t *rr_default_vfo(rr_vfo_t native_index) {
   return rr_radio_vfo(rr_default_radio(), native_index);
}

bool rr_backend_vfo_supported(rr_server_rig_t *radio, rr_server_vfo_t *vfo) {
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;

   if (!vfo || rr_server_vfo_owner(vfo) != radio || !backend || !backend->type || !backend->type->api) {
      return false;
   }

   return rr_backend_api(backend)->vfo_supported ? rr_backend_api(backend)->vfo_supported(backend, vfo) : true;
}

static bool rr_cat_compat_vfo_supported(rr_server_rig_t *radio, rr_vfo_t vfo, void *user) {
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   return object && rr_backend_vfo_supported(radio, object);
}

static bool rr_cat_compat_ptt_get(rr_server_rig_t *radio, rr_vfo_t vfo, void *user) {
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   if (!backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->ptt_get || !object) {
      return false;
   }

   return rr_backend_api(backend)->ptt_get(backend, object);
}

static int rr_cat_compat_widths_get(rr_server_rig_t *radio, rr_vfo_t vfo, int *widths, int max, void *user) {
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   if (!backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->widths_get || !object) {
      return 0;
   }

   return rr_backend_api(backend)->widths_get(backend, object, widths, max);
}

static rrconn_t *rr_cat_compat_talker_get(rr_server_rig_t *radio, void *user) {
   return whos_talking();
}

static char *rr_runtime_uuid(const char *identity_namespace, const char *alias) {
#ifdef USE_SQLITE

   if (masterdb) {
      char *stored = db_rig_uuid_get_or_create(masterdb, identity_namespace, alias);

      if (rr_object_uuid_valid(stored)) {
         return stored;
      }
      free(stored);
   }
#endif
   Log(LOG_CRIT, "backend", "Cannot persist identity for %s/%s", identity_namespace, alias);

   return NULL;
}

static char *rr_runtime_vfo_uuid(const char *rig_uuid, const char *config_id) {
#ifdef USE_SQLITE

   if (masterdb) {
      char *stored = db_vfo_uuid_get_or_create(masterdb, rig_uuid, config_id);

      if (rr_object_uuid_valid(stored)) {
         return stored;
      }
      free(stored);
   }
#endif
   Log(LOG_CRIT, "backend", "Cannot persist VFO identity for %s/%s", rig_uuid, config_id);

   return NULL;
}

static bool rr_token_seen(char **tokens, size_t before, const char *token) {
   for (size_t i = 0; i < before; i++) {
      if (tokens[i] && strcmp(tokens[i], token) == 0) {
         return true;
      }
   }

   return false;
}

static bool rr_configure_vfos(rr_server_rig_t *radio, const char *alias) {
   const char *configured = rr_rig_config_get(alias, "vfos");

   if (!configured || !*configured) {
      Log(LOG_CRIT, "core", "Rig %s has no configured VFOs", alias);

      return true;
   }
   char **tokens = g_strsplit_set(configured, " ,\t\r\n", -1);

   if (!tokens) {
      return true;
   }

   size_t added = 0;
   bool failed = false;

   for (size_t i = 0; tokens[i]; i++) {
      if (!*tokens[i]) {
         continue;
      }

      if (strlen(tokens[i]) != 1 || !isalpha((unsigned char)tokens[i][0]) || rr_token_seen(tokens, i, tokens[i])) {
         Log(LOG_CRIT, "core", "Rig %s has invalid or duplicate VFO alias %s", alias, tokens[i]);
         failed = true;
         break;
      }
      tokens[i][0] = (char)toupper((unsigned char)tokens[i][0]);
      char key[80];
      snprintf(key, sizeof(key), "vfo.%s.config-id", tokens[i]);
      const char *config_id = rr_rig_config_get(alias, key);
      snprintf(key, sizeof(key), "vfo.%s.title", tokens[i]);
      const char *title = rr_rig_config_get(alias, key);
      char *uuid = rr_runtime_vfo_uuid(rr_server_rig_id(radio), config_id ? config_id : tokens[i]);
      rr_server_vfo_t *vfo = rr_server_vfo_find_alias(radio, tokens[i]);
      const bool reused = vfo != NULL;
      if (!vfo)
         vfo = uuid ? rr_server_vfo_add(radio, uuid, tokens[i], title ? title : tokens[i], RR_VFO_PERSISTENT) : NULL;
      free(uuid);

      if (!vfo || (rr_server_rig_backend(radio) && !rr_backend_vfo_supported(radio, vfo)) || (!reused && rr_rig_define_vfo_properties(radio, tokens[i][0]))) {
         Log(LOG_CRIT, "core", "Unable to instantiate VFO %s for rig %s", tokens[i], alias);
         failed = true;
         break;
      }
      added++;
      Log(LOG_INFO, "backend", "rig %s: VFO %s (%s), native %s, persistent", alias, rr_server_vfo_alias(vfo), rr_server_vfo_id(vfo),
          rr_server_vfo_native_id(vfo));
   }

   g_strfreev(tokens);

   return failed || added == 0;
}

static void rr_backend_publish_worker(rr_backend_t *, rr_server_vfo_t *, rr_vfo_data_t *);
static bool rr_backend_start_one(rr_server_rig_t *radio, void *unused) {
   (void)unused;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   if (alias && !rr_rig_config_get_bool(alias, "enabled", true)) {
      rr_rig_set_halted(radio, true);
      Log(LOG_INFO, "backend", "Rig %s disabled (enabled=false): backend worker not started", alias);
      return false;
   }
   return rr_backend_worker_start(rr_server_rig_backend(radio), rr_backend_publish_worker);
}

static void rr_backend_shutdown_request(const char *event, const char *data, rrconn_t *client, void *unused) {
   dict *d = json2dict(data);
   int code = dict_get_int(d, "backend.shutdown-code", 100);
   dict_free(d);
   shutdown_rig(code);
}

bool rr_backend_init(void) {
   rr_backend_register_builtin_types();
   char *configured_rigs = rr_rig_config_instances();

   if (!configured_rigs || !*configured_rigs) {
      g_free(configured_rigs);
      Log(LOG_CRIT, "core", "No rig.instances setting in config");

      return true;
   }

   rig.rigs = rr_rig_registry_new();

   if (!rig.rigs) {
      return true;
   }
   /* Rig UUID namespaces follow the station identity. The server/node UUID remains independently persisted under @server/@node. */
   const char *identity_namespace = cfg_get("station.name");

   if (!identity_namespace || !*identity_namespace) {
      Log(LOG_CRIT, "backend", "station.name is required for stable rig identity");

      return true;
   }
   /* Node UUID belongs to this database, not the station display name. Renaming a station must not create a new server identity on the wire. */
   char *node_uuid = rr_runtime_uuid("@server", "@node");

   if (!node_uuid || rr_rig_registry_set_node(rig.rigs, node_uuid)) {
      free(node_uuid);
      rr_backend_fini();

      return true;
   }
   free(node_uuid);

   char **aliases = g_strsplit_set(configured_rigs, " ,\t\r\n", -1);

   if (!aliases) {
      rr_backend_fini();

      return true;
   }
   size_t created = 0;
   bool failed = false;

   for (size_t i = 0; aliases[i]; i++) {
      const char *alias = aliases[i];

      if (!*alias) {
         continue;
      }

      if (!rr_rig_config_alias_valid(alias) || rr_token_seen(aliases, i, alias)) {
         Log(LOG_CRIT, "core", "Invalid or duplicate rig alias %s", alias);
         failed = true;
         break;
      }
      const bool enabled = rr_rig_config_get_bool(alias, "enabled", true);
      const char *backend_name = rr_rig_config_get(alias, "backend");
      const rr_backend_type_t *type = enabled ? rr_backend_type_find(backend_name) : NULL;

      if (enabled && !type && backend_name && !strcasecmp(backend_name, "hamlib-legacy")) {
         if (!rr_load_module("rrserver-hamlib")) {
            Log(LOG_CRIT, "backend", "Rig %s requires the explicitly loaded hamlib-legacy module; install rustyrig-server-hamlib and check path.modules",
                alias);
         }
         type = rr_backend_type_find(backend_name);
      }

      if (enabled && (!backend_name || !type)) {
         char config_key[256];
         snprintf(config_key, sizeof(config_key), "rig:%s.backend", alias);
         Log(LOG_CRIT, "core",
             "Rig '%s' selects invalid backend '%s' (expected setting '%s'; rig.instances='%s'; effective rig list='%s')",
             alias, backend_name ? backend_name : "(missing)", config_key,
             cfg_get("rig.instances") ? cfg_get("rig.instances") : "(unset)", configured_rigs);
         failed = true;
         break;
      }
      const char *name = rr_rig_config_get(alias, "name");

      if (!name || !*name) {
         name = alias;
      }

      char *uuid = rr_runtime_uuid(identity_namespace, alias);
      rr_server_rig_t *radio = uuid ? rr_rig_registry_add(rig.rigs, uuid, alias, name, type) : NULL;
      free(uuid);

      if (!radio || rr_configure_vfos(radio, alias)) {
         Log(LOG_CRIT, "core", "Unable to instantiate %s rig %s", enabled ? type->name : "disabled", alias);
         failed = true;
         break;
      }
      Log(LOG_INFO, "core", "Runtime rig %s (%s): %s", rr_server_rig_id(radio), alias, enabled ? type->name : "disabled; no backend constructed");
      created++;
   }

   g_strfreev(aliases);

   if (failed || created == 0) {
      rr_backend_fini();

      return true;
   }

   const char *default_alias = cfg_get("rig.default");
   rr_server_rig_t *radio = NULL;

   if (default_alias && *default_alias) {
      radio = rr_rig_registry_find_alias(rig.rigs, default_alias);

      if (!radio) {
         Log(LOG_CRIT, "core", "rig.default references unknown rig %s", default_alias);
         rr_backend_fini();

         return true;
      }
   } else if (created == 1) {
      char **single = g_strsplit_set(configured_rigs, " ,\t\r\n", -1);

      for (size_t i = 0; single && single[i]; i++) {
         if (*single[i]) {
            radio = rr_rig_registry_find_alias(rig.rigs, single[i]);
            break;
         }
      }

      g_strfreev(single);
   } else {
      Log(LOG_CRIT, "core", "Multiple rigs require an explicit rig.default");
      rr_backend_fini();

      return true;
   }

   if (!radio || rr_rig_registry_set_default(rig.rigs, radio)) {
      rr_backend_fini();

      return true;
   }

   rr_backend_t *default_backend = rr_server_rig_backend(radio);

   if (default_backend && default_backend->type->uses_property_state) {
      rr_cat_compat_ops_t ops = {
         .vfo_supported = rr_cat_compat_vfo_supported,
         .ptt_get = rr_cat_compat_ptt_get,
         .widths_get = rr_cat_compat_widths_get,
         .talker_get = rr_cat_compat_talker_get,
      };
      rig.default_cat = rr_cat_compat_new(radio, &ops);

      if (!rig.default_cat) {
         rr_backend_fini();

         return true;
      }
   }

   event_on("backend.shutdown.request", rr_backend_shutdown_request, NULL);

   if (rr_rig_registry_foreach(rig.rigs, rr_backend_start_one, NULL)) {
      rr_backend_fini();

      return true;
   }

   Log(LOG_INFO, "core", "Default rig is %s (%s)", rr_server_rig_id(radio), rr_rig_registry_alias(rig.rigs, radio));
   g_free(configured_rigs);

   return false;
}

/* No process restart is needed to register a NEW rig after Add Rig has
 * committed the backend settings and the shared routing document. The
 * existing startup path performs these exact same steps for each alias.
 * Execute only on the admin/control loop, never from an audio callback. */
bool rr_backend_add_rig_live(const char *alias) {
   if (!rr_rig_config_alias_valid(alias) || !rig.rigs ||
       rr_rig_registry_find_alias(rig.rigs, alias) || whos_talking()) {
      Log(LOG_WARN,"backend","Hot-add rig rejected: alias=%s reason=%s",
          alias ? alias : "(null)",
          !rr_rig_config_alias_valid(alias) ? "invalid alias" :
          !rig.rigs ? "rig registry unavailable" :
          rr_rig_registry_find_alias(rig.rigs,alias) ? "alias already exists" : "transmitter busy");
      return false;
   }
   if (!rr_rig_config_refresh_alias(alias)) {
      Log(LOG_WARN, "backend", "Hot-add %s: cannot read committed backend settings", alias);
      return false;
   }
   if (!rr_rig_config_get_bool(alias, "enabled", true)) {
      Log(LOG_WARN, "backend", "Hot-add %s rejected: enabled=false", alias);
      return false;
   }
   const char *backend_name = rr_rig_config_get(alias, "backend");
   const rr_backend_type_t *type = rr_backend_type_find(backend_name);
   /* Legacy Hamlib is an explicitly loaded module, not automatically
    * enabled by a remote request. Respect module policy during hot-add. */
   if (!type && backend_name && !strcmp(backend_name, "hamlib-legacy")) {
      (void)rr_load_module("rrserver-hamlib");
      type = rr_backend_type_find(backend_name);
   }
   if (!type) {
      Log(LOG_WARN, "backend", "Hot-add %s: backend type %s unavailable", alias, backend_name ? backend_name : "(unset)");
      return false;
   }
   const char *station = cfg_get("station.name");
   char *uuid = station && *station ? rr_runtime_uuid(station, alias) : NULL;
   if (!uuid) {
      Log(LOG_WARN,"backend","Hot-add %s: station UUID unavailable (check station.name)",alias);
      return false;
   }
   const char *display_name = rr_rig_config_get(alias, "name");
   if (!display_name || !*display_name) display_name = alias;
   rr_server_rig_t *radio = rr_rig_registry_add(rig.rigs, uuid, alias, display_name, type);
   if (!radio) {
      Log(LOG_WARN, "backend", "Hot-add %s: registry registration rejected", alias);
      free(uuid);
      return false;
   }
   /* Fail closed until the VFO namespace, room authorization and worker
    * are all constructed. Never attach a half-configured keyable rig. */
   rr_rig_set_halted(radio, true);
   bool failed = rr_configure_vfos(radio, alias) ||
                 rrserver_rig_room_add(radio) ||
                 rr_backend_worker_start(rr_server_rig_backend(radio), rr_backend_publish_worker);
   if (failed) {
      Log(LOG_WARN, "backend", "Hot-add %s: initialization failed, removing incomplete rig", alias);
      (void)rr_rig_registry_remove(rig.rigs, uuid);
   } else {
      rr_rig_set_halted(radio, false);
      Log(LOG_AUDIT, "backend", "Hot-added rig %s (%s) without restarting other rigs", alias, uuid);
   }
   free(uuid);
   return !failed;
}

/* Remove an explicitly retired rig without leaving live media endpoints. */
#ifdef USE_SQLITE
static bool backend_remove_vfo_binding(rr_server_vfo_t *vfo, void *unused) {
   (void)unused;
   return !db_room_detach_vfo_and_prune(masterdb, rr_server_vfo_id(vfo));
}
#endif
bool rr_backend_remove_rig_live(const char *alias) {
   if (!alias || !*alias || !rig.rigs || whos_talking()) {
      return false;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_alias(rig.rigs, alias);
   if (!radio) {
      return false;
   }
   char uuid[64];
   g_strlcpy(uuid, rr_server_rig_id(radio), sizeof(uuid));
   rr_rig_set_halted(radio, true);
   if (whos_talking()) {
      return false;
   }
   if (rig.ptt_rig == radio) {
      rig.ptt_rig = NULL;
   }
   if (rr_rig_registry_default(rig.rigs) == radio) {
      rr_cat_compat_free(rig.default_cat);
      rig.default_cat = NULL;
      if (rr_rig_registry_set_default(rig.rigs, NULL)) {
         return false;
      }
   }
   rrserver_media_audio_detach_rig(radio);
#ifdef USE_SQLITE
   if (rr_server_vfo_foreach(radio, backend_remove_vfo_binding, NULL)) {
      Log(LOG_WARN, "backend", "Rig %s: some room VFO bindings could not be retired", alias);
   }
#endif
   for (unsigned i = 0; i < MAX_MEDIA_CHANNELS; i++) {
      if (media_channels[i].uuid[0] && !strcmp(media_channels[i].rig_uuid, uuid)) {
         char channel[64];
         g_strlcpy(channel, media_channels[i].uuid, sizeof(channel));
         media_send_chan_removed_all(&media_channels[i]);
         media_chan_remove(channel);
      }
   }
   if (rr_rig_registry_remove(rig.rigs, uuid)) {
      Log(LOG_CRIT, "backend", "Rig %s: registry removal failed after media detach", alias);
      return false;
   }
   Log(LOG_AUDIT, "backend", "Removed rig %s (%s), VFOs, backend and media channels", alias, uuid);
   return true;
}
/* Validate VFO topology before committing an edited backend, never
 * while physical hardware is stopped halfway through reconfiguration. */
bool rr_backend_vfo_spec_valid(const char *vfos) {
   if (!vfos || !*vfos)
      return false;
   char **tokens = g_strsplit_set(vfos, " ,\t\r\n", -1);
   unsigned mask = 0;
   bool ok = true;
   for (unsigned i = 0; tokens && tokens[i]; i++) {
      if (!*tokens[i])
         continue;
      if (strlen(tokens[i]) != 1 || !isalpha((unsigned char)tokens[i][0])) {
         ok = false;
         break;
      }
      unsigned bit = (unsigned)(toupper((unsigned char)tokens[i][0]) - 'A');
      if (bit >= 26u || (mask & (1u << bit))) {
         ok = false;
         break;
      }
      mask |= 1u << bit;
   }
   if (!mask)
      ok = false;
   g_strfreev(tokens);
   return ok;
}
typedef struct {
   const char *wanted;
   GPtrArray *remove;
} backend_vfo_reconcile_t;
static bool backend_vfo_mark_removed(rr_server_vfo_t *vfo, void *user) {
   backend_vfo_reconcile_t *ctx = user;
   if (rr_server_vfo_lifecycle(vfo) != RR_VFO_PERSISTENT)
      return false;
   const char *alias = rr_server_vfo_alias(vfo);
   const char *spec = ctx->wanted;
   bool found = false;
   for (const char *p = spec; p && *p; p++)
      if (alias && alias[0] && !alias[1] && toupper((unsigned char)*p) == toupper((unsigned char)alias[0]))
         found = true;
   if (!found)
      g_ptr_array_add(ctx->remove, g_strdup(rr_server_vfo_id(vfo)));
   return false;
}

/* All backend implementations share this control-loop lifecycle: halt PTT,
 * stop that worker, release that rig's backend instance, reload config and
 * replace it without removing the rig from the server-wide graph or room.
 * VFOs whose alias/UUID remain the same retain their property objects. */
static bool backend_publish_vfo_schema(rr_server_vfo_t *vfo, void *unused) {
   (void)unused;
   event_emit("object.model.schema", NULL, rr_server_vfo_id(vfo));
   return false;
}
static void backend_publish_rig_schema(rr_server_rig_t *radio) {
   event_emit("object.model.schema", NULL, rr_server_rig_id(radio));
   rr_server_vfo_foreach(radio, backend_publish_vfo_schema, NULL);
}

bool rr_backend_reconfigure_rig_live(const char *alias) {
   if (!alias || !*alias || !rig.rigs) {
      Log(LOG_WARN,"backend","Live rig reload rejected: alias/registry missing");
      return false;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_alias(rig.rigs, alias);
   if (!radio || whos_talking()) {
      Log(LOG_WARN,"backend","Live rig reload rejected: rig=%s reason=%s",alias,
          !radio ? "rig not registered" : "transmitter in use");
      return false;
   }
   Log(LOG_INFO,"backend","Live rig reload starting: rig=%s; TX halted until backend and room are ready",alias);
   rr_rig_set_halted(radio, true);
   /* Closing the race with new PTT requests makes hardware release fail
    * closed, while other rig workers keep processing their own jobs. */
   if (whos_talking()) {
      rr_rig_set_halted(radio, false);
      Log(LOG_WARN,"backend","Live rig reload cancelled: rig=%s transmitter became busy before hardware release",alias);
      return false;
   }
   rr_backend_t *old = rr_server_rig_backend(radio);
   if (old)
      rr_backend_instance_free(old); /* serializes key-up before unbinding */
   if (!rr_rig_config_refresh_alias(alias)) {
      Log(LOG_CRIT, "backend", "Rig %s: reload could not refresh saved configuration; TX stays halted", alias);
      return false;
   }
   if (!rr_rig_config_get_bool(alias, "enabled", true)) {
      /* Preserve the rig UUID and patchbay topology as disabled placeholders,
       * but do not create a backend or start any worker. */
      if (rrserver_rig_room_refresh_capabilities(radio))
         Log(LOG_WARN, "backend", "Rig %s: disabled but room capability refresh failed", alias);
      backend_publish_rig_schema(radio);
      Log(LOG_AUDIT, "backend", "Rig %s disabled live: backend stopped, PTT inhibited; graph retained", alias);
      return true;
   }
   const char *name = rr_rig_config_get(alias, "backend");
   const char *vfos = rr_rig_config_get(alias, "vfos");
   if (!rr_backend_vfo_spec_valid(vfos)) {
      Log(LOG_CRIT, "backend", "Rig %s: invalid replacement VFO topology; TX stays halted", alias);
      return false;
   }
   const rr_backend_type_t *type = rr_backend_type_find(name);
   if (!type && name && !strcmp(name, "hamlib-legacy")) {
      (void)rr_load_module("rrserver-hamlib");
      type = rr_backend_type_find(name);
   }
   if (!type) {
      Log(LOG_CRIT, "backend", "Rig %s: requested backend %s not installed/registered; TX stays halted", alias, name ? name : "(missing)");
      return false;
   }
   backend_vfo_reconcile_t ctx = {.wanted = vfos, .remove = g_ptr_array_new_with_free_func(g_free)};
   if (!ctx.remove) {
      Log(LOG_CRIT,"backend","Rig %s: cannot allocate VFO reconciliation list; TX stays halted",alias);
      return false;
   }
   (void)rr_server_vfo_foreach(radio, backend_vfo_mark_removed, &ctx);
   for (unsigned i = 0; i < ctx.remove->len; i++)
      (void)rr_server_vfo_remove(radio, g_ptr_array_index(ctx.remove, i));
   g_ptr_array_free(ctx.remove, TRUE);
   rr_backend_t *replacement = rr_backend_instance_new(type, radio, alias);
   if (!replacement) {
      Log(LOG_CRIT, "backend", "Rig %s: new backend create failed; TX stays halted", alias);
      return false;
   }
   if (radio == rr_default_radio() && type->uses_property_state && !rig.default_cat) {
      rr_cat_compat_ops_t ops = {.vfo_supported = rr_cat_compat_vfo_supported, .ptt_get = rr_cat_compat_ptt_get,
         .widths_get = rr_cat_compat_widths_get, .talker_get = rr_cat_compat_talker_get};
      rig.default_cat = rr_cat_compat_new(radio, &ops);
      if (!rig.default_cat) { rr_backend_instance_free(replacement); return false; }
   }
   if (rr_configure_vfos(radio, alias) ||
       rrserver_rig_room_add(radio) ||
       rr_backend_worker_start(replacement, rr_backend_publish_worker)) {
      Log(LOG_CRIT, "backend", "Rig %s: replacement VFO/room/worker initialization failed; TX stays halted", alias);
      rr_backend_instance_free(replacement);
      return false;
   }
   const char *display_name = rr_rig_config_get(alias, "name");
   if (display_name && *display_name && !rr_server_rig_set_name(radio, display_name))
      Log(LOG_WARN, "backend", "Rig %s: display name update failed", alias);
   rr_rig_set_halted(radio, false);
   backend_publish_rig_schema(radio);
   Log(LOG_AUDIT, "backend", "Rig %s: backend %s reloaded in place; rig UUID, room and PCM graph preserved", alias, type->name);
   return true;
}

/* Existing Hamlib instances keep their stable rig/VFO identities and
 * media graph. Only their serialized backend worker and rrhamlib child are
 * recycled. Halt the rig first: key-down requests are rejected while the
 * worker queue drains and physical PTT is released. */
bool rr_backend_restart_hamlib(const char *alias) {
   if (!alias || !*alias || !rig.rigs) {
      Log(LOG_WARN,"backend","Hamlib restart rejected: rig alias or registry missing");
      return false;
   }
   rr_server_rig_t *radio = rr_rig_registry_find_alias(rig.rigs, alias);
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   if (!backend || !backend->type || !backend->type->name || strcmp(backend->type->name, "hamlib") || !backend->worker || rr_rig_halted(radio)) {
      Log(LOG_WARN,"backend","Hamlib restart rejected: rig=%s reason=%s",alias,
          !backend ? "backend missing" : !backend->type || !backend->type->name ? "backend type missing" :
          strcmp(backend->type->name,"hamlib") ? "backend is not hamlib" :
          !backend->worker ? "worker missing" : "rig already halted");
      return false;
   }
   Log(LOG_INFO,"backend","Hamlib worker restart starting: rig=%s; TX halted during replacement",alias);
   rr_rig_set_halted(radio, true);
   /* Close the race between the admin's initial idle check and a new
    * talker arriving: never tear down hardware with active PTT intent. */
   if (whos_talking()) {
      rr_rig_set_halted(radio, false);
      Log(LOG_WARN,"backend","Hamlib restart cancelled: rig=%s transmitter became busy before worker stopped",alias);
      return false;
   }
   rr_backend_worker_stop(backend);
   if (!rr_rig_config_refresh_alias(alias)) {
      Log(LOG_CRIT, "backend", "Rig %s: backend config refresh failed; TX remains halted", alias);
      return false;
   }
   /* worker_stop() destroys worker->io.data and clears backend->data.
    * A fresh instance must run create() again BEFORE worker_start()
    * snapshots backend into its new worker. Without this step the
    * replacement Hamlib worker has a NULL proxy and never reconnects. */
   if (!backend->type->api->create || backend->type->api->create(backend)) {
      Log(LOG_CRIT, "backend", "Rig %s: Hamlib instance recreation failed; TX remains halted", alias);
      return false;
   }
   if (rr_backend_worker_start(backend, rr_backend_publish_worker)) {
      if (backend->type->api->destroy) {
         backend->type->api->destroy(backend);
      }
      Log(LOG_CRIT, "backend", "Rig %s: Hamlib worker restart failed; TX remains halted", alias);
      return false;
   }
   /* Independent RX tuning and room VFO masks are also per-rig options.
    * Refresh their live room ownership when the backend settings change. */
   if (rrserver_rig_room_add(radio)) {
      Log(LOG_CRIT, "backend", "Rig %s: room/VFO map refresh failed; TX remains halted", alias);
      return false;
   }
   const char *display_name = rr_rig_config_get(alias, "name");
   if (display_name && *display_name && !rr_server_rig_set_name(radio, display_name))
      Log(LOG_WARN, "backend", "Rig %s: display name update failed", alias);
   rr_rig_set_halted(radio, false);
   Log(LOG_AUDIT, "backend", "Rig %s: isolated Hamlib worker recreated from updated config; PTT lease reset", alias);
   return true;
}
bool rr_backend_fini(void) {
   event_off("backend.shutdown.request", rr_backend_shutdown_request, NULL);
   rig.ptt_rig = NULL;
   rr_cat_compat_free(rig.default_cat);
   rig.default_cat = NULL;
   rr_rig_registry_free(rig.rigs);
   rig.rigs = NULL;

   return false;
}

bool rr_be_set_ptt(rrconn_t *cptr, rr_vfo_t vfo, bool state) {
   if (!cptr || !cptr->user) {
      Log(LOG_CRIT, "rig", "Got be_set_ptt without a user!");

      return true;
   }

   rr_backend_t *backend = rr_default_backend();

   if (!backend || !rr_backend_api(backend)->ptt_set) {
      return true;
   }
   Log(LOG_AUDIT, "rf", "PTT set to %s by user %s", bool2str(state), cptr->chatname);

   return rr_ptt_apply(vfo, state);
}

rr_backend_t *rr_backend_for_ptt(void) {
   rr_server_rig_t *radio = rig.ptt_rig ? rig.ptt_rig : rr_default_radio();

   return radio ? rr_server_rig_backend(radio) : NULL;
}

bool rr_ptt_apply(rr_vfo_t vfo, bool state) {
   rr_server_rig_t *radio = rig.ptt_rig ? rig.ptt_rig : rr_default_radio();
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   if ((state && rr_rig_halted(radio)) || !backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->ptt_set || !object) {
      return true;
   }

   if (rr_backend_api(backend)->ptt_set(backend, object, state)) {
      Log(LOG_WARN, "rig", "Setting PTT for VFO %s to %s failed.", rr_vfo_name(vfo), bool2str(state));

      return true;
   }

   if (state) {
      backend->active_vfo = vfo;

      if (radio == rr_default_radio()) {
         active_vfo = vfo;
      }
   }

   return false;
}

bool rr_be_get_ptt(rrconn_t *cptr, rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   if (!cptr || !backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->ptt_get || !object) {
      return false;
   }

   return rr_backend_api(backend)->ptt_get(backend, object);
}

bool rr_freq_set(rr_vfo_t vfo, int freq) {
   rr_server_rig_t *radio = rr_default_radio();
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   if (rr_rig_halted(radio) || !object || !backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->freq_set) {
      return true;
   }

   bool failed;

   if (backend->type->uses_property_state) {
      rr_control_request_t request = {
         .rig = radio,
         .vfo = object,
         .property = RR_PROP_VFO_FREQUENCY,
         .value_type = VAL_LONG,
         .value.l = freq,
         .source = "default.rigctl",
      };
      rr_control_result_t result = rr_rig_control(&request);
      failed = result != RR_CONTROL_OK && result != RR_CONTROL_PENDING;
   } else {
      failed = rr_backend_api(backend)->freq_set(backend, object, freq);
   }

   if (failed) {
      Log(LOG_WARN, "rig", "Setting freq for VFO %s to %d failed.", rr_vfo_name(vfo), freq);

      return true;
   }

   if (!backend->worker && !backend->type->event_driven) {
      vfos[vfo].freq = freq;
   }

   return false;
}

float rr_freq_get(rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->freq_get || !object) ? 0 : rr_backend_api(backend)->freq_get(backend, object);
}

float rr_get_power(rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->power_get || !object) ? 0 : rr_backend_api(backend)->power_get(backend, object);
}

bool rr_backend_power_set_rig(rr_server_rig_t *radio, rr_server_vfo_t *object, float power) {
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;

   if (rr_rig_halted(radio) || !isfinite(power) || power <= 0 || !object || rr_server_vfo_owner(object) != radio || !backend || !backend->type ||
       !backend->type->api || !rr_backend_api(backend)->power_set) {
      return true;
   }

   return rr_backend_api(backend)->power_set(backend, object, power);
}

bool rr_set_power(rr_vfo_t vfo, float power) {
   rr_server_rig_t *radio = rr_rig_registry_default(rig.rigs);

   return rr_backend_power_set_rig(radio, rr_default_vfo(vfo), power);
}

uint16_t rr_get_width(rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->width_get || !object) ? 0 : rr_backend_api(backend)->width_get(backend, object);
}

bool rr_set_width(rr_vfo_t vfo, const char *width) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   if (rr_rig_halted(rr_default_radio()) || !backend || !rr_backend_api(backend)->width_set || !object) {
      return true;
   }

   bool failed = rr_backend_api(backend)->width_set(backend, object, width);

   if (!backend->worker && !failed && vfo >= VFO_A && vfo < MAX_VFOS) {
      uint16_t result = rr_backend_api(backend)->width_get ? rr_backend_api(backend)->width_get(backend, object) : 0;

      if (!result && width) {
         const char *p = width;
         while (*p == ' ' || *p == '\t') {
            p++;
         }
         result = (uint16_t)atol(p);
      }

      if (result) {
         vfos[vfo].width = result;
      }
   }

   return failed;
}

int rr_widths_get(rr_vfo_t vfo, int *widths, int max) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->widths_get || !object) ? 0 : rr_backend_api(backend)->widths_get(backend, object, widths, max);
}

rr_mode_t rr_get_mode(rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->mode_get || !object) ? MODE_NONE : rr_backend_api(backend)->mode_get(backend, object);
}

const char *rr_get_mode_str(rr_vfo_t vfo) {
   rr_backend_t *backend = rr_default_backend();
   rr_server_vfo_t *object = rr_default_vfo(vfo);

   return (!backend || !rr_backend_api(backend)->mode_get_str || !object) ? vfo_mode_name(MODE_NONE) : rr_backend_api(backend)->mode_get_str(backend, object);
}

bool rr_set_mode(rr_vfo_t vfo, rr_mode_t mode) {
   rr_server_rig_t *radio = rr_default_radio();
   rr_backend_t *backend = radio ? rr_server_rig_backend(radio) : NULL;
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   if (rr_rig_halted(radio) || !object || !backend || !rr_backend_api(backend)->mode_set) {
      return true;
   }

   bool failed;

   if (backend->type->uses_property_state) {
      rr_control_request_t request = {
         .rig = radio,
         .vfo = object,
         .property = RR_PROP_VFO_MODE,
         .value_type = VAL_STR,
         .value.s = vfo_mode_name(mode),
         .source = "default.rigctl",
      };
      rr_control_result_t result = rr_rig_control(&request);
      failed = result != RR_CONTROL_OK && result != RR_CONTROL_PENDING;
   } else {
      failed = rr_backend_api(backend)->mode_set(backend, object, mode);
   }

   if (!backend->worker && !backend->type->event_driven && !failed) {
      vfos[vfo].mode = mode;
   }

   return failed;
}

static void rr_be_merge_default_poll(rr_vfo_t vfo, rr_vfo_data_t *fresh) {
   rr_vfo_data_t *current = &vfos[vfo];

   if (fresh->freq > 0) {
      current->freq = fresh->freq;
   }

   if (fresh->mode != MODE_NONE) {
      current->mode = fresh->mode;
   }

   if (fresh->width > 0) {
      current->width = fresh->width;
   }
   current->power = fresh->power;
   current->type = fresh->type;
   current->id = vfo;
}

static void rr_backend_publish_worker(rr_backend_t *backend, rr_server_vfo_t *vfo, rr_vfo_data_t *fresh) {
   rr_vfo_t index;

   if (backend->owner == rr_default_radio() && rr_server_vfo_native_index(vfo, &index)) {
      rr_cat_compat_prepare_poll(rig.default_cat, index);
      rr_be_merge_default_poll(index, fresh);

      if (backend->type->uses_property_state && rig.default_cat) {
         rr_cat_compat_publish(rig.default_cat, index, rr_backend_config_get_int(backend, "state-interval", 15));
      }
   }
}

static bool rr_backend_drain_one(rr_server_rig_t *radio, void *unused) {
   rr_backend_worker_drain(rr_server_rig_backend(radio));

   return false;
}

void rr_backend_drain_all(void) {
   rr_rig_registry_foreach(rig.rigs, rr_backend_drain_one, NULL);
}

bool rr_backend_poll_rig(rr_server_rig_t *radio, rr_server_vfo_t *vfo) {
   rr_vfo_t native_index = VFO_NONE;

   if (!radio || !vfo || rr_server_vfo_owner(vfo) != radio || !rr_server_vfo_native_index(vfo, &native_index)) {
      return true;
   }

   rr_backend_t *backend = rr_server_rig_backend(radio);

   if (!backend || !backend->type || !backend->type->api || !rr_backend_api(backend)->poll_state) {
      return true;
   }

   if (backend->worker) {
      if (radio == rr_default_radio()) {
         backend->active_vfo = active_vfo;
      }

      return rr_backend_worker_submit(backend, vfo, RR_BACKEND_POLL, (dict_value_t){0}, NULL, NULL);
   }

   if (radio == rr_default_radio()) {
      backend->active_vfo = active_vfo;
      rr_cat_compat_prepare_poll(rig.default_cat, native_index);
   }

   rr_vfo_data_t *fresh = rr_backend_api(backend)->poll_state(backend, vfo);

   if (!fresh) {
      return true;
   }

   if (radio == rr_default_radio()) {
      rr_be_merge_default_poll(native_index, fresh);

      if (backend->type->uses_property_state && rig.default_cat) {
         rr_cat_compat_publish(rig.default_cat, native_index, rr_backend_config_get_int(backend, "state-interval", 15));
      }
   }
   free(fresh);

   return false;
}

typedef struct rr_poll_vfo_context {
   rr_server_rig_t *radio;
   bool failed;
} rr_poll_vfo_context_t;

static bool rr_backend_poll_vfo(rr_server_vfo_t *vfo, void *user) {
   rr_poll_vfo_context_t *context = user;

   if (!rr_backend_vfo_supported(context->radio, vfo)) {
      return false;
   }

   if (rr_backend_poll_rig(context->radio, vfo)) {
      context->failed = true;
   }

   return false;
}

static bool rr_backend_poll_one(rr_server_rig_t *radio, void *user) {
   rr_poll_vfo_context_t context = {.radio = radio};
   rr_server_vfo_foreach(radio, rr_backend_poll_vfo, &context);

   return context.failed;
}

bool rr_backend_poll_all(void) {
   return rr_rig_registry_foreach(rig.rigs, rr_backend_poll_one, NULL);
}

bool rr_be_poll(rr_vfo_t vfo) {
   rr_server_rig_t *radio = rr_default_radio();

   return rr_backend_poll_rig(radio, rr_radio_vfo(radio, vfo));
}

bool rr_be_vfo_supported(rr_vfo_t vfo) {
   rr_server_rig_t *radio = rr_default_radio();
   rr_server_vfo_t *object = rr_radio_vfo(radio, vfo);

   return object && rr_backend_vfo_supported(radio, object);
}

bool rr_cat_state_send(rrconn_t *cptr) {
   rr_server_rig_t *default_rig = rr_default_radio();
   rr_backend_t *backend = default_rig ? rr_server_rig_backend(default_rig) : NULL;

   if (!backend || !backend->type->uses_property_state || !rig.default_cat) {
      return true;
   }

   return rr_cat_compat_send_state(rig.default_cat, cptr);
}
