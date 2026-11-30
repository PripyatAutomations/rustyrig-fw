// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned execution policy for RX PCM edges. No GUI pointers, TX
 * authority, or PTT signals are reachable through this graph. */
#include "audio.routing.h"
#include <glib.h>
#include <string.h>
#include <stdint.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
#include <rrserver/database.h>
#endif

/* One atomic word lets PCM callbacks see a consistent pair of routes and
 * gains. No lock, heap activity or database access in the control lookup. */
static gint route_flags=3|(100<<2)|(100<<10);
enum { ROUTE_REMOTE=1, ROUTE_SERIAL=2 };
unsigned rrserver_audio_routing_port_count(void) {
   return rr_audio_route_port_count();
}
bool rrserver_audio_routing_port_at(unsigned index,
                                    rrserver_audio_port_descriptor_t *out) {
   rrserver_audio_route_t state=rrserver_audio_routing_current();
   return rr_audio_route_port_at(index,&state,out);
}
const char *rrserver_audio_routing_default(void) {
   return rr_audio_route_default();
}
bool rrserver_audio_routing_parse(const char *text,rrserver_audio_route_t *out,
                                  char *error,size_t error_size) {
   return rr_audio_route_parse(text,out,error,error_size);
}
bool rrserver_audio_routing_apply(const char *text) {
   rrserver_audio_route_t result;
   if(!rrserver_audio_routing_parse(text,&result,NULL,0)) { return false; }
   g_atomic_int_set(&route_flags,(result.remote_rx?ROUTE_REMOTE:0) |
      (result.serial_rx?ROUTE_SERIAL:0) |
      ((gint)result.remote_gain_percent<<2) |
      ((gint)result.serial_gain_percent<<10));
   return true;
}

rrserver_audio_route_t rrserver_audio_routing_current(void) {
   const gint flags=g_atomic_int_get(&route_flags);
   return (rrserver_audio_route_t){
      .remote_rx=(flags&ROUTE_REMOTE)!=0,
      .serial_rx=(flags&ROUTE_SERIAL)!=0,
      .remote_gain_percent=(unsigned)(flags>>2)&255u,
      .serial_gain_percent=(unsigned)(flags>>10)&255u
   };
}

const void *rrserver_audio_routing_process(const void *pcm,size_t bytes,
                                           unsigned gain_percent) {
   return rr_audio_route_pcm_gain(pcm,bytes,gain_percent);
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
