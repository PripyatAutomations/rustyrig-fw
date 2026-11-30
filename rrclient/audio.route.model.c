// SPDX-License-Identifier: GPL-2.0-only
/* Shared PCM routing model. No server database or GTK dependencies.
 * The server owns live state; the client only validates/describes copies. */
#include <rrclient/audio.route.model.h>
#include <glib.h>
#include <stdint.h>
#include <string.h>

/* The gain blocks have a single input/output each. Rig RX can fan out to
 * both; input pins cannot accept arbitrary producer identities yet. */
static const rr_audio_route_port_descriptor_t ports[]={
   {"rig.rx","rig-capture","OUT","PCM",RR_AUDIO_ROUTE_PORT_PCM,true,2,0,false,0,0,0,false},
   {"gain.remote","gain","IN","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,0,false,0,0,0,false},
   {"gain.remote","gain","OUT","PCM",RR_AUDIO_ROUTE_PORT_PCM,true,1,0,false,0,0,0,false},
   {"gain.remote","gain","GAIN","percent",RR_AUDIO_ROUTE_PORT_NUMBER,false,1,0,true,0,200,0,true},
   {"gain.serial","gain","IN","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,0,false,0,0,0,false},
   {"gain.serial","gain","OUT","PCM",RR_AUDIO_ROUTE_PORT_PCM,true,1,0,false,0,0,0,false},
   {"gain.serial","gain","GAIN","percent",RR_AUDIO_ROUTE_PORT_NUMBER,false,1,0,true,0,200,0,true},
   {"remote.rx","encoder-output","IN","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,0,false,0,0,0,false},
   {"serial.rx","decoder-input","IN","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,0,false,0,0,0,false}
};
/* Rig descriptors are shared by server, client and future script bindings.
 * No server hardware state, PTT authority or GUI linkage is stored here. */
/* The fwdsp codec manager already owns negotiation and per-channel fan-out.
 * These endpoint pins are an inventory/control-plane view of that existing
 * execution path, not a second codec graph or a physical sound device. */
bool rr_audio_route_codec_id(const char *rig_uuid,bool encode,
                             char *out,size_t capacity) {
   if(!rig_uuid || !*rig_uuid || !out || !capacity ||
      strchr(rig_uuid,'.')) { return false; }
   int n=g_snprintf(out,capacity,"%s.%s.codec",rig_uuid,encode?"tx":"rx");
   return n>0 && (size_t)n<capacity;
}
bool rr_audio_route_codec_port_at(const char *block_id,bool encode,
                                  rr_audio_route_port_descriptor_t *out) {
   if(!block_id || !*block_id || !out) { return false; }
   *out=(rr_audio_route_port_descriptor_t){
      .block_id=block_id,
      .kind=encode?"codec-encoder-fanout":"codec-decoder-fanin",
      .pin_id=encode?"PCM_IN":"PCM_OUT",
      .unit="PCM",
      .signal=RR_AUDIO_ROUTE_PORT_PCM,
      .output=!encode,
      .multiplicity=encode?1u:RR_AUDIO_ROUTE_FANOUT_UNLIMITED,
      .rate_hz=16000
   };
   return true;
}
bool rr_audio_route_device_id(const char *rig_uuid,bool capture,
                              char *out,size_t capacity) {
   if(!rig_uuid || !*rig_uuid || !out || !capacity ||
      strchr(rig_uuid,'.')) { return false; }
   int written=g_snprintf(out,capacity,"device.%s.%s",
                          rig_uuid,capture?"capture":"playback");
   return written>0 && (size_t)written<capacity;
}
bool rr_audio_route_device_port_at(const char *block_id,bool capture,
                                   unsigned rate_hz,
                                   rr_audio_route_port_descriptor_t *out) {
   if(!block_id || !*block_id || !out ||
      (rate_hz && rate_hz!=44100 && rate_hz!=48000)) { return false; }
   *out=(rr_audio_route_port_descriptor_t){
      .block_id=block_id,
      .kind=capture?"audio-device-capture":"audio-device-playback",
      .pin_id=capture?"PCM_OUT":"PCM_IN",
      .unit="PCM",
      .signal=RR_AUDIO_ROUTE_PORT_PCM,
      .output=capture,
      .multiplicity=capture?RR_AUDIO_ROUTE_FANOUT_UNLIMITED:1u,
      .rate_hz=rate_hz
   };
   return true;
}
unsigned rr_audio_route_rig_control_port_count(void) {
   return 4u;
}
unsigned rr_audio_route_rig_port_count(bool has_rx,bool has_tx) {
   return 4u+(has_rx?2u:0u)+(has_tx?2u:0u);
}
bool rr_audio_route_rig_port_at_rate(const char *rig_id,unsigned index,
                                     bool has_rx,bool has_tx,unsigned hq_rate,
                                     rr_audio_route_port_descriptor_t *out) {
   if(!rig_id || !*rig_id || !out) { return false; }
   static const rr_audio_route_port_descriptor_t capability[]={
      {NULL,"rig","PTT","bool",RR_AUDIO_ROUTE_PORT_BOOLEAN,false,1,0,
         true,0,1,0,false},
      {NULL,"rig","COS","bool",RR_AUDIO_ROUTE_PORT_BOOLEAN,true,1,0,
         true,0,1,0,false},
      {NULL,"rig","FREQ","Hz",RR_AUDIO_ROUTE_PORT_NUMBER,false,1,0,
         true,0,6000000000.,0,false},
      {NULL,"rig","MODE","mode",RR_AUDIO_ROUTE_PORT_NUMBER,false,1,0,
         false,0,0,0,false},
      {NULL,"rig","RX_PCM","PCM",RR_AUDIO_ROUTE_PORT_PCM,true,1,16000,
         false,0,0,0,false},
      {NULL,"rig","RX_HQ","PCM",RR_AUDIO_ROUTE_PORT_PCM,true,1,0,
         false,0,0,0,false},
      {NULL,"rig","TX_PCM","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,16000,
         false,0,0,0,false},
      {NULL,"rig","TX_HQ","PCM",RR_AUDIO_ROUTE_PORT_PCM,false,1,0,
         false,0,0,0,false}
   };
   unsigned pick=index;
   if(index>=4) {
      if(has_rx && index<6) { pick=index; }
      else if(has_tx && index>=4+(has_rx?2u:0u) &&
              index<6+(has_rx?2u:0u)) {
         pick=6+index-(4+(has_rx?2u:0u));
      } else { return false; }
   }
   if(pick>=G_N_ELEMENTS(capability)) { return false; }
   *out=capability[pick];
   if(pick==5 || pick==7) {
      if(hq_rate && hq_rate!=44100 && hq_rate!=48000) { return false; }
      out->rate_hz=hq_rate;
   }
   out->block_id=rig_id;
   return true;
}
bool rr_audio_route_rig_port_at(const char *rig_id,unsigned index,
                                bool has_rx,bool has_tx,
                                rr_audio_route_port_descriptor_t *out) {
   return rr_audio_route_rig_port_at_rate(rig_id,index,has_rx,has_tx,0,out);
}
bool rr_audio_route_topology(const rr_audio_route_state_t *state,
                             rr_audio_route_topology_t *out) {
   if(!state || !out || state->remote_gain_percent>200 ||
      state->serial_gain_percent>200) { return false; }
   *out=(rr_audio_route_topology_t){
      .node_count=RR_AUDIO_ROUTE_MAX_NODES,
      .nodes={
         {"rig.rx","Rig RX capture","rig-capture",true,false,100},
         {"gain.remote","Remote RX gain","gain",false,false,state->remote_gain_percent},
         {"remote.rx","Remote RX encoder","encoder-output",false,true,100},
         {"gain.serial","Serial RX gain","gain",false,false,state->serial_gain_percent},
         {"serial.rx","Serial RX decoder","decoder-input",false,true,100}
      }
   };
   if(state->remote_rx) {
      out->edges[out->edge_count++]=(rr_audio_route_edge_t){0,1};
      out->edges[out->edge_count++]=(rr_audio_route_edge_t){1,2};
   }
   if(state->serial_rx) {
      out->edges[out->edge_count++]=(rr_audio_route_edge_t){0,3};
      out->edges[out->edge_count++]=(rr_audio_route_edge_t){3,4};
   }
   return true;
}
/* Compile executable RX sink paths from the same topology the
 * editor renders and rr_audio_graph validates. The first execution stage
 * supports an optional gain processor between rig RX and each sink. */
bool rr_audio_route_compile_execution(const rr_audio_route_state_t *state,
                                       rr_audio_route_execution_t *out) {
   if(!state || !out) { return false; }
   rr_audio_route_topology_t graph;
   if(!rr_audio_route_topology(state,&graph)) { return false; }
   rr_audio_route_execution_t result={0};
   const char *sinks[]={"remote.rx","serial.rx"};
   for(unsigned sink=0;sink<G_N_ELEMENTS(sinks);sink++) {
      unsigned sink_index=graph.node_count;
      for(unsigned i=0;i<graph.node_count;i++) {
         if(!strcmp(graph.nodes[i].id,sinks[sink])) {
            sink_index=i;
            break;
         }
      }
      if(sink_index==graph.node_count) { return false; }
      for(unsigned e=0;e<graph.edge_count;e++) {
         if(graph.edges[e].dst!=sink_index) { continue; }
         unsigned gain_index=graph.edges[e].src;
         if(gain_index>=graph.node_count ||
            strcmp(graph.nodes[gain_index].kind,"gain")) { return false; }
         bool fed=false;
         for(unsigned j=0;j<graph.edge_count;j++) {
            if(graph.edges[j].src==0 && graph.edges[j].dst==gain_index) {
               fed=true;
               break;
            }
         }
         if(!fed) { return false; }
         if(sink==0) {
            result.remote_rx=true;
            result.remote_gain_percent=graph.nodes[gain_index].gain_percent;
         } else {
            result.serial_rx=true;
            result.serial_gain_percent=graph.nodes[gain_index].gain_percent;
         }
      }
   }
   /* Preserve gain settings on disconnected branches for later reconnection. */
   if(!result.remote_rx) { result.remote_gain_percent=state->remote_gain_percent; }
   if(!result.serial_rx) { result.serial_gain_percent=state->serial_gain_percent; }
   *out=result;
   return true;
}
rr_audio_graph_t *rr_audio_route_graph_create(const rr_audio_route_state_t *state) {
   rr_audio_route_topology_t topology;
   if(!rr_audio_route_topology(state,&topology)) { return NULL; }
   rr_audio_graph_t *graph=rr_audio_graph_new();
   if(!graph) { return NULL; }
   for(unsigned i=0;i<topology.node_count;i++) {
      rr_ag_node_type_t type=topology.nodes[i].source?RR_AG_SOURCE:
         topology.nodes[i].sink?RR_AG_SINK:RR_AG_PROCESSOR;
      if(!rr_audio_graph_add_node(graph,topology.nodes[i].id,type) ||
         !rr_audio_graph_set_pcm_rates(graph,topology.nodes[i].id,
            type==RR_AG_SOURCE?0u:16000u,
            type==RR_AG_SINK?0u:16000u)) {
         rr_audio_graph_free(graph);
         return NULL;
      }
   }
   for(unsigned i=0;i<topology.edge_count;i++) {
      const rr_audio_route_edge_t *edge=&topology.edges[i];
      if(edge->src>=topology.node_count || edge->dst>=topology.node_count ||
         !rr_audio_graph_add_channel_link(graph,
            topology.nodes[edge->src].id,
            topology.nodes[edge->dst].id,
            RR_AG_NORMAL,RR_AG_CHANNEL_LEFT)) {
         rr_audio_graph_free(graph);
         return NULL;
      }
   }
   return graph;
}
unsigned rr_audio_route_port_count(void) {
   return (unsigned)G_N_ELEMENTS(ports);
}
bool rr_audio_route_port_at(unsigned index,const rr_audio_route_state_t *state,
                                    rr_audio_route_port_descriptor_t *out) {
   if(!state || !out || index>=G_N_ELEMENTS(ports)) { return false; }
   *out=ports[index];
   if(!strcmp(out->block_id,"gain.remote") &&
      !strcmp(out->pin_id,"GAIN")) {
      out->current=state->remote_gain_percent;
   } else if(!strcmp(out->block_id,"gain.serial") &&
      !strcmp(out->pin_id,"GAIN")) {
      out->current=state->serial_gain_percent;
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

const char *rr_audio_route_default(void) {
   return initial;
}

bool rr_audio_route_format(const rr_audio_route_state_t *state,
                           char *out,size_t capacity) {
   if(!state || !out || !capacity ||
      state->remote_gain_percent>200 || state->serial_gain_percent>200) {
      return false;
   }
   char scratch[256];
   int written=g_snprintf(scratch,sizeof(scratch),
      "[audio-routing]\nversion=2\n"
      "rig_rx_remote_rx=%s\nrig_rx_serial_rx=%s\n"
      "remote_gain_percent=%u\nserial_gain_percent=%u\n",
      state->remote_rx?"true":"false",
      state->serial_rx?"true":"false",
      state->remote_gain_percent,state->serial_gain_percent);
   if(written<0 || (size_t)written>=sizeof(scratch) ||
      (size_t)written>=capacity) { return false; }
   memcpy(out,scratch,(size_t)written+1);
   return true;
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

bool rr_audio_route_parse(const char *text,rr_audio_route_state_t *out,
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
   rr_audio_route_state_t parsed={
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


/* There is one scratch buffer per PCM callback thread. No static shared PCM
 * buffer, and both branches can be processed without overwriting source. */
static void scratch_free(gpointer ptr) {
   if(ptr) { g_byte_array_unref(ptr); }
}
static GPrivate scratch=G_PRIVATE_INIT(scratch_free);
const void *rr_audio_route_pcm_gain(const void *pcm,size_t bytes,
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

