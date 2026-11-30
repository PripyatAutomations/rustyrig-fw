// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned execution policy for RX PCM edges. No GUI pointers, TX
 * authority, or PTT signals are reachable through this graph. */
#include "audio.routing.h"
#include <glib.h>
#include <string.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
#include <rrserver/database.h>
#endif

/* One atomic snapshot prevents the PCM callback from observing half an edit. */
static gint route_flags=3;
enum { ROUTE_REMOTE=1, ROUTE_SERIAL=2 };
static const char initial[]=
   "[audio-routing]\n"
   "version=1\n"
   "rig_rx_remote_rx=true\n"
   "rig_rx_serial_rx=true\n";

const char *rrserver_audio_routing_default(void) {
   return initial;
}

static bool route_boolean(GKeyFile *file,const char *key,bool *result,
                          char *error,size_t error_size) {
   GError *e=NULL;
   gboolean value=g_key_file_get_boolean(file,"audio-routing",key,&e);
   if(e) {
      if(error && error_size) {
         g_snprintf(error,error_size,"%s: %s",key,e->message);
      }
      g_error_free(e);
      return false;
   }
   *result=value;
   return true;
}

bool rrserver_audio_routing_parse(const char *text,rrserver_audio_route_t *out,
                                  char *error,size_t error_size) {
   if(error && error_size) { error[0]=0; }
   if(!text || !out || strlen(text)>4096) { return false; }
   GKeyFile *file=g_key_file_new();
   if(!file) { return false; }
   GError *e=NULL;
   bool ok=false;
   if(!g_key_file_load_from_data(file,text,-1,G_KEY_FILE_NONE,&e)) {
      if(error && error_size) {
         g_strlcpy(error,e?e->message:"Invalid audio graph",error_size);
      }
      g_clear_error(&e);
      goto done;
   }
   gchar **groups=g_key_file_get_groups(file,NULL);
   if(g_strv_length(groups)!=1 ||
      strcmp(groups[0],"audio-routing")) {
      if(error && error_size) {
         g_strlcpy(error,"Only the audio-routing graph is supported",error_size);
      }
      g_strfreev(groups);
      goto done;
   }
   g_strfreev(groups);
   gsize count=0;
   gchar **keys=g_key_file_get_keys(file,"audio-routing",&count,&e);
   if(e) { g_clear_error(&e);goto done; }
   if(count!=3) {
      if(error && error_size) {
         g_strlcpy(error,"Expected exactly version and two RX cables",error_size);
      }
      g_strfreev(keys);
      goto done;
   }
   for(gsize i=0;i<count;i++) {
      if(strcmp(keys[i],"version") &&
         strcmp(keys[i],"rig_rx_remote_rx") &&
         strcmp(keys[i],"rig_rx_serial_rx")) {
         if(error && error_size) {
            g_snprintf(error,error_size,"Unsupported cable: %s",keys[i]);
         }
         g_strfreev(keys);
         goto done;
      }
   }
   g_strfreev(keys);
   gint version=g_key_file_get_integer(file,"audio-routing","version",&e);
   if(e || version!=1) {
      g_clear_error(&e);
      if(error && error_size) {
         g_strlcpy(error,"Unsupported audio routing version",error_size);
      }
      goto done;
   }
   rrserver_audio_route_t parsed;
   if(!route_boolean(file,"rig_rx_remote_rx",&parsed.remote_rx,error,error_size) ||
      !route_boolean(file,"rig_rx_serial_rx",&parsed.serial_rx,error,error_size)) {
      goto done;
   }
   *out=parsed;
   ok=true;
done:
   g_key_file_free(file);
   return ok;
}

bool rrserver_audio_routing_apply(const char *text) {
   rrserver_audio_route_t result;
   if(!rrserver_audio_routing_parse(text,&result,NULL,0)) { return false; }
   g_atomic_int_set(&route_flags,(result.remote_rx?ROUTE_REMOTE:0) |
      (result.serial_rx?ROUTE_SERIAL:0));
   return true;
}

rrserver_audio_route_t rrserver_audio_routing_current(void) {
   const gint flags=g_atomic_int_get(&route_flags);
   return (rrserver_audio_route_t){
      .remote_rx=(flags&ROUTE_REMOTE)!=0,
      .serial_rx=(flags&ROUTE_SERIAL)!=0
   };
}

void rrserver_audio_routing_load(void) {
#ifdef USE_SQLITE
   if(!masterdb) { return; }
   sqlite3_stmt *statement=NULL;
   if(sqlite3_prepare_v2(masterdb,
      "SELECT snapshot FROM server_routing_graphs WHERE name='audio'",
      -1,&statement,NULL)!=SQLITE_OK) {
      sqlite3_finalize(statement);
      return;
   }
   if(sqlite3_step(statement)==SQLITE_ROW) {
      const char *value=(const char *)sqlite3_column_text(statement,0);
      if(value) { rrserver_audio_routing_apply(value); }
   }
   sqlite3_finalize(statement);
#endif
}
