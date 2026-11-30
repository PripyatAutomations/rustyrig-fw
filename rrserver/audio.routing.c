// SPDX-License-Identifier: GPL-2.0-only
/* Server-owned, headless per-rig PCM routing policy and snapshot.
 * No GUI pointers or PTT authority are reachable through this graph. */
#include "audio.routing.h"
#include <glib.h>
#include <string.h>
#include <stdint.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
#include <rrserver/database.h>
#endif

/* The admin thread swaps a validated document under one lock. PCM threads
 * borrow only a small value snapshot, never a pointer into the document.
 * No graph allocations, SQL or GTK in a PCM callback. */
static GMutex route_lock;
static rr_audio_route_document_t *route_doc;
static rr_audio_route_state_t route_default_state(void) {
   return (rr_audio_route_state_t){
      .remote_rx=true,.serial_rx=true,.capture_to_rx=true,.tx_playback=true,
      .talkback_to_codec=true,
      .remote_gain_percent=100,.serial_gain_percent=100
   };
}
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
   rr_audio_route_document_t *doc=g_new0(rr_audio_route_document_t,1);
   bool valid=rr_audio_route_document_parse(text,doc,error,error_size);
   if(valid && out) { *out=doc->defaults; }
   g_free(doc);
   return valid && out;
}
bool rrserver_audio_routing_document_validate(const char *text,
                                                char *error,size_t error_size) {
   rr_audio_route_document_t *doc=g_new0(rr_audio_route_document_t,1);
   bool valid=rr_audio_route_document_parse(text,doc,error,error_size);
   if(valid) {
      for(unsigned i=0;i<=doc->rig_count;i++) {
         const rr_audio_route_state_t *state=i?
            &doc->rigs[i-1].state:&doc->defaults;
         rr_audio_graph_t *graph=rr_audio_route_fabric_create(state);
         rr_audio_route_matrix_t execute;
         if(!graph || !rr_audio_route_compile_matrix(state,&execute)) {
            valid=false;
         }
         if(graph) { rr_audio_graph_free(graph); }
         if(!valid) { break; }
      }
      for(unsigned i=0;i<doc->modem_count && valid;i++) {
         const rr_audio_route_modem_t *modem=&doc->modems[i];
         rr_audio_route_state_t state=rr_audio_route_document_state(
            doc,modem->rig_uuid);
         state.aux_to_transport=modem->network;
         state.aux_to_playback=modem->playback;
         rr_audio_graph_t *graph=rr_audio_route_fabric_create(&state);
         /* Validate the per-worker source path as an executable graph. */
         rr_audio_route_matrix_t matrix;
         valid=graph && rr_audio_route_compile_matrix(&state,&matrix);
         if(graph) { rr_audio_graph_free(graph); }
      }
      if(!valid && error && error_size) {
         g_strlcpy(error,"Unsupported PCM direction, feedback or clock path",error_size);
      }
   }
   g_free(doc);
   return valid;
}
bool rrserver_audio_routing_apply(const char *text) {
   if(!rrserver_audio_routing_document_validate(text,NULL,0)) { return false; }
   rr_audio_route_document_t *next=g_new0(rr_audio_route_document_t,1);
   if(!rr_audio_route_document_parse(text,next,NULL,0)) {
      g_free(next);
      return false;
   }
   g_mutex_lock(&route_lock);
   rr_audio_route_document_t *old=route_doc;
   route_doc=next;
   g_mutex_unlock(&route_lock);
   g_free(old);
   return true;
}
rrserver_audio_route_t rrserver_audio_routing_current_rig(const char *uuid) {
   g_mutex_lock(&route_lock);
   rrserver_audio_route_t current=route_doc?
      rr_audio_route_document_state(route_doc,uuid):route_default_state();
   g_mutex_unlock(&route_lock);
   return current;
}
bool rrserver_audio_routing_plan_rig(const char *uuid,
                                     rr_audio_route_matrix_t *out) {
   if(!out) { return false; }
   rrserver_audio_route_t state=rrserver_audio_routing_current_rig(uuid);
   return rr_audio_route_compile_matrix(&state,out);
}
bool rrserver_audio_routing_plan_modem(const char *uuid,
                                       const char *name,
                                       rr_audio_route_matrix_t *out) {
   if(!out || !uuid || !name) { return false; }
   g_mutex_lock(&route_lock);
   rrserver_audio_route_t state=route_doc?
      rr_audio_route_document_state(route_doc,uuid):route_default_state();
   if(route_doc) {
      rr_audio_route_document_modem_state(route_doc,uuid,name,
                                          &state.aux_to_transport,
                                          &state.aux_to_playback);
   }
   g_mutex_unlock(&route_lock);
   return rr_audio_route_compile_matrix(&state,out);
}
rrserver_audio_route_t rrserver_audio_routing_current(void) {
   return rrserver_audio_routing_current_rig(NULL);
}
char *rrserver_audio_routing_snapshot(void) {
   rr_audio_route_document_t *copy=g_new0(rr_audio_route_document_t,1);
   g_mutex_lock(&route_lock);
   if(route_doc) { *copy=*route_doc; }
   else { rr_audio_route_document_init(copy); }
   g_mutex_unlock(&route_lock);
   char *text=rr_audio_route_document_format(copy);
   g_free(copy);
   return text;
}

static const char *route_device(const rr_audio_route_document_t *doc,
                                const char *uuid,bool capture) {
   if(!doc || !uuid) { return ""; }
   for(unsigned i=0;i<doc->rig_count;i++) {
      const rr_audio_route_rig_t *rig=&doc->rigs[i];
      if(!g_ascii_strcasecmp(rig->uuid,uuid)) {
         return capture?rig->capture_device:rig->playback_device;
      }
   }
   return "";
}
bool rrserver_audio_routing_device_for_rig(const char *uuid,bool capture,
                                            char *out,size_t capacity) {
   if(!out || !capacity) { return false; }
   out[0]=0;
   g_mutex_lock(&route_lock);
   const char *device=route_device(route_doc,uuid,capture);
   bool selected=*device && strlen(device)<capacity;
   if(selected) { g_strlcpy(out,device,capacity); }
   g_mutex_unlock(&route_lock);
   return selected;
}
bool rrserver_audio_routing_needs_engine(const char *snapshot) {
   if(!snapshot) { return false; }
   rr_audio_route_document_t *document=g_new0(rr_audio_route_document_t,1);
   bool valid=rr_audio_route_document_parse(snapshot,document,NULL,0);
   bool needed=false;
   if(valid) {
      needed=document->defaults.aux_to_playback;
      for(unsigned i=0;i<document->rig_count && !needed;i++) {
         needed=document->rigs[i].state.aux_to_playback;
      }
      for(unsigned i=0;i<document->modem_count && !needed;i++) {
         needed=document->modems[i].playback;
      }
   }
   g_free(document);
   return needed;
}
bool rrserver_audio_routing_devices_changed(const char *snapshot) {
   if(!snapshot) { return false; }
   rr_audio_route_document_t *next=g_new0(rr_audio_route_document_t,1);
   bool valid=rr_audio_route_document_parse(snapshot,next,NULL,0);
   bool changed=false;
   if(valid) {
      g_mutex_lock(&route_lock);
      if(route_doc) {
         for(unsigned i=0;i<route_doc->rig_count && !changed;i++) {
            const char *uuid=route_doc->rigs[i].uuid;
            for(unsigned direction=0;direction<2;direction++) {
               if(strcmp(route_device(route_doc,uuid,direction==0),
                         route_device(next,uuid,direction==0))) {
                  changed=true;
                  break;
               }
            }
         }
      }
      for(unsigned i=0;i<next->rig_count && !changed;i++) {
         const char *uuid=next->rigs[i].uuid;
         for(unsigned direction=0;direction<2;direction++) {
            if(strcmp(route_device(route_doc,uuid,direction==0),
                      route_device(next,uuid,direction==0))) {
               changed=true;
               break;
            }
         }
      }
      g_mutex_unlock(&route_lock);
   }
   g_free(next);
   return valid && changed;
}
const void *rrserver_audio_routing_process(const void *pcm,size_t bytes,
                                           unsigned gain_percent) {
   return rr_audio_route_pcm_gain(pcm,bytes,gain_percent);
}
rrserver_audio_load_result_t rrserver_audio_routing_load(bool automatic) {
   /* First boot uses the configured auto-plumb policy. Do not persist
    * generated defaults: a human edit becomes authoritative only on Save. */
   const char *defaults=rr_audio_route_default();
   rr_audio_route_document_t *initial=g_new0(rr_audio_route_document_t,1);
   if(!rr_audio_route_document_parse(defaults,initial,NULL,0)) {
      g_free(initial);
      return RR_SRV_AUDIO_ROUTE_INVALID;
   }
   if(!automatic) {
      initial->defaults.remote_rx=false;
      initial->defaults.serial_rx=false;
      initial->defaults.capture_to_rx=false;
      initial->defaults.tx_playback=false;
      initial->defaults.talkback_to_codec=false;
      initial->defaults.talkback_to_serial=false;
      initial->defaults.capture_monitor=false;
   }
   char *snapshot=rr_audio_route_document_format(initial);
   g_free(initial);
   if(!snapshot) { return RR_SRV_AUDIO_ROUTE_INVALID; }
   bool applied=rrserver_audio_routing_apply(snapshot);
   g_free(snapshot);
   if(!applied) { return RR_SRV_AUDIO_ROUTE_INVALID; }
#ifdef USE_SQLITE
   if(!masterdb) { return RR_SRV_AUDIO_ROUTE_DB_ERROR; }
   if(sqlite3_exec(masterdb,
      "CREATE TABLE IF NOT EXISTS server_routing_graphs("
      "name TEXT PRIMARY KEY, revision INTEGER NOT NULL,"
      "snapshot TEXT NOT NULL, updated_by TEXT NOT NULL,"
      "updated_at INTEGER NOT NULL)",NULL,NULL,NULL)!=SQLITE_OK) {
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   sqlite3_stmt *statement=NULL;
   if(sqlite3_prepare_v2(masterdb,
      "SELECT snapshot FROM server_routing_graphs WHERE name='audio'",
      -1,&statement,NULL)!=SQLITE_OK) {
      sqlite3_finalize(statement);
      return RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   int step=sqlite3_step(statement);
   rrserver_audio_load_result_t result=RR_SRV_AUDIO_ROUTE_DEFAULT;
   if(step==SQLITE_ROW) {
      const char *value=(const char *)sqlite3_column_text(statement,0);
      result=value && rrserver_audio_routing_apply(value)?
         RR_SRV_AUDIO_ROUTE_SAVED:RR_SRV_AUDIO_ROUTE_INVALID;
   } else if(step!=SQLITE_DONE) {
      result=RR_SRV_AUDIO_ROUTE_DB_ERROR;
   }
   sqlite3_finalize(statement);
   return result;
#else
   return RR_SRV_AUDIO_ROUTE_DEFAULT;
#endif
}
