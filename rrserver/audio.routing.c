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
/* The gain blocks have a single input/output each. Rig RX can fan out to
 * both; input pins cannot accept arbitrary producer identities yet. */
static const rrserver_audio_port_descriptor_t ports[]={
   {"rig.rx","rig-capture","OUT","PCM",RR_SRV_PORT_PCM,true,2,0,false,0,0,0,false},
   {"gain.remote","gain","IN","PCM",RR_SRV_PORT_PCM,false,1,0,false,0,0,0,false},
   {"gain.remote","gain","OUT","PCM",RR_SRV_PORT_PCM,true,1,0,false,0,0,0,false},
   {"gain.remote","gain","GAIN","percent",RR_SRV_PORT_NUMBER,false,1,0,true,0,200,0,true},
   {"gain.serial","gain","IN","PCM",RR_SRV_PORT_PCM,false,1,0,false,0,0,0,false},
   {"gain.serial","gain","OUT","PCM",RR_SRV_PORT_PCM,true,1,0,false,0,0,0,false},
   {"gain.serial","gain","GAIN","percent",RR_SRV_PORT_NUMBER,false,1,0,true,0,200,0,true},
   {"remote.rx","encoder-output","IN","PCM",RR_SRV_PORT_PCM,false,1,0,false,0,0,0,false},
   {"serial.rx","decoder-input","IN","PCM",RR_SRV_PORT_PCM,false,1,0,false,0,0,0,false}
};
unsigned rrserver_audio_routing_port_count(void) {
   return (unsigned)G_N_ELEMENTS(ports);
}
bool rrserver_audio_routing_port_at(unsigned index,
                                    rrserver_audio_port_descriptor_t *out) {
   if(!out || index>=G_N_ELEMENTS(ports)) { return false; }
   *out=ports[index];
   const gint flags=g_atomic_int_get(&route_flags);
   if(!strcmp(out->block_id,"gain.remote") &&
      !strcmp(out->pin_id,"GAIN")) {
      out->current=(unsigned)(flags>>2)&255u;
   } else if(!strcmp(out->block_id,"gain.serial") &&
      !strcmp(out->pin_id,"GAIN")) {
      out->current=(unsigned)(flags>>10)&255u;
   }
   return true;
}
static const char initial[]=
   "[audio-routing]\n"
   "version=2\n"
   "rig_rx_remote_rx=true\n"
   "rig_rx_serial_rx=true\n"
   "remote_gain_percent=100\n"
   "serial_gain_percent=100\n";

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
   if(count!=3 && count!=5) {
      if(error && error_size) {
         g_strlcpy(error,"Expected version, two RX cables and optional gain blocks",error_size);
      }
      g_strfreev(keys);
      goto done;
   }
   for(gsize i=0;i<count;i++) {
      if(strcmp(keys[i],"version") &&
         strcmp(keys[i],"rig_rx_remote_rx") &&
         strcmp(keys[i],"rig_rx_serial_rx") &&
         strcmp(keys[i],"remote_gain_percent") &&
         strcmp(keys[i],"serial_gain_percent")) {
         if(error && error_size) {
            g_snprintf(error,error_size,"Unsupported cable: %s",keys[i]);
         }
         g_strfreev(keys);
         goto done;
      }
   }
   g_strfreev(keys);
   gint version=g_key_file_get_integer(file,"audio-routing","version",&e);
   if(e || (version!=1 && version!=2)) {
      g_clear_error(&e);
      if(error && error_size) {
         g_strlcpy(error,"Unsupported audio routing version",error_size);
      }
      goto done;
   }
   if((version==1 && count!=3) || (version==2 && count!=5)) {
      if(error && error_size) {
         g_strlcpy(error,"Version and graph properties do not match",error_size);
      }
      goto done;
   }
   rrserver_audio_route_t parsed={
      .remote_gain_percent=100,.serial_gain_percent=100
   };
   if(version==2) {
      gint remote=g_key_file_get_integer(file,"audio-routing",
                                          "remote_gain_percent",&e);
      if(e) { g_clear_error(&e);goto done; }
      gint serial=g_key_file_get_integer(file,"audio-routing",
                                          "serial_gain_percent",&e);
      if(e || remote<0 || remote>200 || serial<0 || serial>200) {
         g_clear_error(&e);
         if(error && error_size) {
            g_strlcpy(error,"Gain must be 0..200 percent",error_size);
         }
         goto done;
      }
      parsed.remote_gain_percent=(unsigned)remote;
      parsed.serial_gain_percent=(unsigned)serial;
   }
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

/* There is one scratch buffer per PCM callback thread. No static shared PCM
 * buffer, and both branches can be processed without overwriting source. */
static void scratch_free(gpointer ptr) {
   if(ptr) { g_byte_array_unref(ptr); }
}
static GPrivate scratch=G_PRIVATE_INIT(scratch_free);
const void *rrserver_audio_routing_process(const void *pcm,size_t bytes,
                                           unsigned gain_percent) {
   if(!pcm || gain_percent>200 || (bytes&1u)) { return NULL; }
   if(gain_percent==100 || !bytes) { return pcm; }
   GByteArray *buffer=g_private_get(&scratch);
   if(!buffer) {
      buffer=g_byte_array_new();
      g_private_set(&scratch,buffer);
   }
   if(!buffer) { return NULL; }
   g_byte_array_set_size(buffer,bytes);
   const int16_t *src=pcm;
   int16_t *dst=(int16_t *)buffer->data;
   for(size_t i=0;i<bytes/sizeof(int16_t);i++) {
      int32_t value=(int32_t)src[i]*(int32_t)gain_percent/100;
      dst[i]=(int16_t)CLAMP(value,-32768,32767);
   }
   return buffer->data;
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
