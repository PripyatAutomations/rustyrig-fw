//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Server-owned configuration of site and rig rooms.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/rig.registry.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.rooms.h>
#include <rrserver/backend.h>
#include <rrserver/database.h>

extern struct GlobalState rig;

struct room_context {
   const char *room;
   uint32_t mask;
   rr_server_rig_t *radio;
};

struct lookup_room_context {
   const char *room;
   rr_server_rig_t *radio;
};

static bool collect_vfo(rr_server_vfo_t *vfo, void *user) {
   struct room_context *ctx = user;
   /* Runtime capability is authoritative; leave persistent configured VFOs
    * intact for the next CAT session, but hide unsupported ones in the room. */
   if (!rr_backend_vfo_supported(ctx->radio,vfo)) return false;
   rr_vfo_t index;

   if (rr_server_vfo_native_index(vfo, &index) && index >= 0 && index < 32) {
      ctx->mask |= UINT32_C(1) << index;
   }
#ifdef USE_SQLITE

   if (!db_room_vfo_add(masterdb, ctx->room, rr_server_vfo_id(vfo))) {
      return true;
   }
#endif

   return false;
}

static bool room_duplicate(rr_server_rig_t *radio, void *user) {
   struct room_context *ctx = user;

   if (radio == ctx->radio) {
      return false;
   }

   char generated[128];
   const char *room = rr_rig_registry_room(rig.rigs, radio);

   if (!room) {
      snprintf(generated, sizeof(generated), "%s-%s", ws_site_room(), rr_rig_registry_public_alias(rig.rigs, radio));
      room = generated;
   }

   return room && !strcasecmp(room, ctx->room);
}

static bool configure_room(rr_server_rig_t *radio, void *user) {
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   char *configured = rr_rig_config_get_exp(alias, "room");
   char generated[128];
   int len = snprintf(generated, sizeof(generated), "%s-%s", ws_site_room(), rr_rig_registry_public_alias(rig.rigs, radio));
   const char *room = configured && *configured ? configured : generated;
   struct room_context ctx = {.room = room, .radio = radio};

   if ((!configured && (len < 0 || (size_t)len >= sizeof(generated))) || !ws_room_rig_base(room) || !ws_room_rig_namespace(room) ||
       strcasecmp(room, generated) || !strcasecmp(room, ws_site_room()) || rr_rig_registry_foreach(rig.rigs, room_duplicate, &ctx)) {
      Log(LOG_CRIT, "cfg.rig", "Invalid or duplicate room %s for rig %s", room, alias);
      free(configured);

      return true;
   }
   bool failed = rr_rig_registry_set_room(rig.rigs, radio, room);

#ifdef USE_SQLITE

   if (!failed) {
      failed = !db_room_restore(masterdb, room, "server") || !db_room_ensure(masterdb, room, true, 0, "server") || !db_room_vfos_clear(masterdb, room);
   }
#endif

   if (!failed) {
      failed = rr_server_vfo_foreach(radio, collect_vfo, &ctx);
   }

   if (!failed) {
      failed = !ws_room_set_vfo_mask(room, ctx.mask);
   }
   uint32_t tuning_mask = rr_rig_config_get_bool(alias, "rx-independent-tuning", false) ? ctx.mask : 0;
   char *independent = rr_rig_config_get_exp(alias, "rx-independent-vfos");

   if (independent) {
      tuning_mask = 0;
      char *save = NULL;

      for (char *id = strtok_r(independent, ", \t", &save); id; id = strtok_r(NULL, ", \t", &save)) {
         char native[2] = {(char)toupper((unsigned char)id[0]), 0};
         rr_server_vfo_t *vfo = !id[1] ? rr_server_vfo_find_alias(radio, native) : NULL;
         rr_vfo_t index;

         if (!vfo || !rr_server_vfo_native_index(vfo, &index) || index < 0 || index >= 32) {
            Log(LOG_CRIT, "cfg.rig", "Unknown independent RX VFO %s for rig %s", id, alias);
            failed = true;
            break;
         }
         if (rr_backend_vfo_supported(radio,vfo))
            tuning_mask |= UINT32_C(1) << index;
      }
   }
   free(independent);

   if (!failed) {
      failed = !ws_room_set_rx_tuning_mask(room, tuning_mask);
   }
#ifdef USE_SQLITE

   if (!failed) {
      failed = !db_room_ensure(masterdb, room, true, ctx.mask, "server");
   }
#endif

   if (!failed && radio == rr_rig_registry_default(rig.rigs)) {
      ws_set_authoritative_room(room);
      ws_set_authoritative_vfo_mask(ctx.mask);
   }

   if (!failed) {
      Log(LOG_INFO, "rig.rooms", "Rig %s (configuration %s) uses room %s", rr_rig_registry_public_alias(rig.rigs, radio), alias, room);
      event_emit("inventory.changed", NULL, NULL);
   }
   free(configured);

   return failed;
}

#ifdef USE_SQLITE
static bool restore_rx_rooms(void) {
   sqlite3_stmt *statement = NULL;

   if (sqlite3_prepare_v2(masterdb, "SELECT name FROM rooms WHERE deleted=0;", -1, &statement, NULL) != SQLITE_OK) {
      return true;
   }
   bool failed = false;
   int status;
   while ((status = sqlite3_step(statement)) == SQLITE_ROW && !failed) {
      const char *room = (const char *)sqlite3_column_text(statement, 0);

      if (rrserver_rig_room_configured(room)) {
         continue;
      }
      rr_server_rig_t *radio = rrserver_rig_for_room(room);
      uint32_t mask = 0;
      bool any = false;
      char *bindings = db_room_vfo_list(masterdb, room), *save = NULL;

      for (char *id = bindings ? strtok_r(bindings, " \t\r\n", &save) : NULL; id; id = strtok_r(NULL, " \t\r\n", &save)) {
         rr_server_vfo_t *vfo = rr_rig_registry_find_vfo_uuid(rig.rigs, id);

         if (!vfo) {
            if (!db_room_vfo_remove(masterdb, room, id)) {
               failed = true;
            }
            continue;
         }
         any = true;
         rr_vfo_t index;

         /* The native mask is legacy, scoped only to the room's native rig. Foreign VFOs remain UUID bindings, never colliding on A/B bits. */
         if (radio && rr_server_vfo_owner(vfo) == radio && rr_server_vfo_native_index(vfo, &index) && index >= 0 && index < 32) {
            mask |= UINT32_C(1) << index;
         }
      }

      free(bindings);

      if (!db_room_ensure(masterdb, room, any, mask, "server")) {
         failed = true;
      }

      if (ws_room_rig_namespace(room) && !ws_room_set_vfo_mask(room, mask)) {
         failed = true;
      }
   }

   if (status != SQLITE_DONE && !failed) {
      failed = true;
   }
   sqlite3_finalize(statement);

   return failed;
}

#endif

/* Caller-selected room for temporary RX-only receivers. This intentionally does not impose the legacy site-rigN namespace on foreign SDR VFOs. */
bool rrserver_rig_room_add_named(rr_server_rig_t *radio, const char *room) {
   if (!room || !*room) {
      return configure_room(radio, NULL);
   }
   /* #sdr-XXXXXXXX rooms are external receiver identities, not station namespaces. The restricted form is intentionally not a general escape hatch for
    * arbitrary dashed room names. */
   bool sdr_room = room && strlen(room) == 13 && !strncasecmp(room, "#sdr-", 5);

   for (const char *p = sdr_room ? room + 5 : ""; *p; p++) {
      if (!isxdigit((unsigned char)*p)) {
         sdr_room = false;
         break;
      }
   }

   if (!radio || !ws_room_name_valid(room) || (ws_room_station_scoped(room) && !sdr_room)) {
      return true;
   }
   struct room_context ctx = {.room = room, .radio = radio};

   if (rr_rig_registry_foreach(rig.rigs, room_duplicate, &ctx)) {
      return true;
   }

   if (rr_rig_registry_set_room(rig.rigs, radio, room)) {
      return true;
   }
#ifdef USE_SQLITE

   if (!db_room_ensure(masterdb, room, true, 0, "server")) {
      return true;
   }
#endif

   if (rr_server_vfo_foreach(radio, collect_vfo, &ctx)) {
      return true;
   }

   event_emit("inventory.changed", NULL, NULL);
   return false;
}

bool rrserver_rig_room_add(rr_server_rig_t *radio) {
   return configure_room(radio, NULL);
}

/* A live Hamlib capability probe must never re-provision the room, erase
 * unrelated VFO bindings, or touch PCM routing. Change only the affected
 * rig's bindings and availability masks on the main server thread. */
typedef struct {
   rr_server_rig_t *radio;
   const char *room;
   uint32_t mask;
} runtime_vfo_refresh_t;
static bool runtime_vfo_refresh(rr_server_vfo_t *vfo,void *data) {
   runtime_vfo_refresh_t *ctx=data;
   rr_vfo_t index;
   if (!rr_server_vfo_native_index(vfo,&index) || index<0 || index>=32) return false;
   bool available=rr_backend_vfo_supported(ctx->radio,vfo);
   if (available) ctx->mask|=UINT32_C(1)<<index;
#ifdef USE_SQLITE
   if (!(available ? db_room_vfo_add(masterdb,ctx->room,rr_server_vfo_id(vfo)) :
                      db_room_vfo_remove(masterdb,ctx->room,rr_server_vfo_id(vfo))))
      return true;
#endif
   return false;
}
bool rrserver_rig_room_refresh_capabilities(rr_server_rig_t *radio) {
   if (!radio || !rig.rigs) return true;
   const char *room=rr_rig_registry_room(rig.rigs,radio);
   if (!room || !*room) return true;
   runtime_vfo_refresh_t ctx={.radio=radio,.room=room};
   if (rr_server_vfo_foreach(radio,runtime_vfo_refresh,&ctx)) return true;
   const char *alias=rr_rig_registry_alias(rig.rigs,radio);
   uint32_t tuning_mask=rr_rig_config_get_bool(alias,"rx-independent-tuning",false) ? ctx.mask : 0;
   char *independent=rr_rig_config_get_exp(alias,"rx-independent-vfos");
   if (independent) {
      tuning_mask=0;
      char *save=NULL;
      for (char *id=strtok_r(independent,", \t",&save);id;id=strtok_r(NULL,", \t",&save)) {
         char native[2]={(char)toupper((unsigned char)id[0]),0};
         rr_server_vfo_t *vfo=!id[1]?rr_server_vfo_find_alias(radio,native):NULL;
         rr_vfo_t index;
         if (vfo && rr_server_vfo_native_index(vfo,&index) &&
             index>=0 && index<32 && rr_backend_vfo_supported(radio,vfo))
            tuning_mask|=UINT32_C(1)<<index;
      }
   }
   free(independent);
   bool ok=ws_room_set_vfo_mask(room,ctx.mask) &&
           ws_room_set_rx_tuning_mask(room,tuning_mask);
#ifdef USE_SQLITE
   ok=ok && db_room_ensure(masterdb,room,true,ctx.mask,"server");
#endif
   if (ok && radio==rr_rig_registry_default(rig.rigs))
      ws_set_authoritative_vfo_mask(ctx.mask);
   if (ok) {
      Log(LOG_INFO,"rig.rooms","Rig %s runtime VFO capability mask=0x%x RX tunable=0x%x (room %s)",
          alias?alias:"(unknown)",ctx.mask,tuning_mask,room);
      event_emit("inventory.changed", NULL, NULL);
   }
   return !ok;
}

#ifdef USE_SQLITE
/* Old temporary bridges left station-rigN bootstrap rooms in SQLite. Keep only rooms claimed by an actual rig on this startup. */
static bool prune_unclaimed_rig_rooms(void) {
   char *listing = db_room_list(masterdb), *save = NULL;

   if (!listing) {
      return true;
   }
   const char *site = ws_site_room();
   size_t prefix_len = strlen(site);
   bool ok = true;

   for (char *name = strtok_r(listing, " \t\r\n", &save); name; name = strtok_r(NULL, " \t\r\n", &save)) {
      if (strlen(name) <= prefix_len + 4 || strncasecmp(name, site, prefix_len) || strncmp(name + prefix_len, "-rig", 4)) {
         continue;
      }
      const char *digits = name + prefix_len + 4;

      if (!*digits) {
         continue;
      }
      bool numeric = true;

      for (const char *p = digits; *p; p++) {
         if (*p < '0' || *p > '9') {
            numeric = false;
            break;
         }
      }

      if (!numeric || rrserver_rig_for_room(name)) {
         continue;
      }
      Log(LOG_INFO, "rig.rooms", "Retiring orphaned bootstrap room %s", name);

      if (!db_room_delete(masterdb, name, "server", true, true)) {
         ok = false;
      }
   }

   free(listing);

   return ok;
}

#endif

bool rrserver_rig_rooms_init(void) {
   if (!rig.rigs || !ws_room_name_valid(ws_site_room())) {
      return true;
   }
#ifdef USE_SQLITE

   if (sqlite3_exec(masterdb, "BEGIN;", NULL, NULL, NULL) != SQLITE_OK) {
      return true;
   }
   bool failed = !db_room_prune_autogenerated(masterdb) || !db_room_restore(masterdb, ws_site_room(), "server") ||
                 !db_room_ensure(masterdb, ws_site_room(), false, 0, "server") || !db_room_vfos_clear(masterdb, ws_site_room());
#else
   bool failed = false;
#endif

   if (!failed) {
      failed = !ws_room_set_vfo_mask(ws_site_room(), 0) || rr_rig_registry_foreach(rig.rigs, configure_room, NULL);
   }
#ifdef USE_SQLITE

   if (!failed) {
      failed = !prune_unclaimed_rig_rooms();
   }

   if (!failed) {
      failed = restore_rx_rooms();
   }

   if (sqlite3_exec(masterdb, failed ? "ROLLBACK;" : "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
      failed = true;
   }
#endif

   return failed;
}

static bool matches_room(rr_server_rig_t *radio, void *user) {
   const char *room = rr_rig_registry_room(rig.rigs, radio);

   return room && !strcasecmp(room, user);
}

bool rrserver_rig_room_configured(const char *room) {
   return room && rig.rigs && rr_rig_registry_foreach(rig.rigs, matches_room, (void *)room);
}

static bool find_room_rig(rr_server_rig_t *radio, void *data) {
   struct lookup_room_context *ctx = data;
   const char *base = rr_rig_registry_room(rig.rigs, radio);

   if (base && ws_room_same_rig(ctx->room, base)) {
      ctx->radio = radio;

      return true;
   }

   return false;
}

rr_server_rig_t *rrserver_rig_for_room(const char *room) {
   struct lookup_room_context ctx = {.room = room};

   if (room && rig.rigs) {
      rr_rig_registry_foreach(rig.rigs, find_room_rig, &ctx);
   }

   return ctx.radio;
}
