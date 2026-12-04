/* routing.trace(from, to) is a read-only directed path search.
 * Domains remain distinct: a control wire cannot magically create an
 * audio or PTT route. Bounded DFS enumerates at most 16 simple paths. */
#define RR_SCRIPT_TRACE_LIMIT 16u
#define RR_SCRIPT_TRACE_HOPS 32u
static const char *script_trace_kind(rr_ag_link_type_t kind) {
   switch(kind) {
   case RR_AG_NORMAL:return "pcm";
   case RR_AG_BYPASS:return "pcm-bypass";
   case RR_AG_CONTROL:return "control";
   case RR_AG_NUMBER:return "number";
   default:return "unknown";
   }
}
static void script_trace_append_str(rrs_value_t *array,const char *str) {
   rrs_value_t *v=rrs_string(str);
   if(v) {rrs_array_append(array,v);rrs_value_free(v);}
}
typedef struct {
   const rr_audio_graph_snapshot_t *graph;
   unsigned origin,destination;
   gboolean visited[RR_AUDIO_GRAPH_MAX_NODES];
   unsigned nodes[RR_SCRIPT_TRACE_HOPS+1],links[RR_SCRIPT_TRACE_HOPS];
   rrs_value_t *paths;
   unsigned count;
} script_trace_pcm_t;
static void script_trace_pcm_record(script_trace_pcm_t *t,unsigned hops) {
   rrs_value_t *path=rrs_dictionary(),*nodes=rrs_array(),*edges=rrs_array();
   if(!path || !nodes || !edges)goto fail;
   for(unsigned k=0;k<=hops;k++)
      script_trace_append_str(nodes,t->graph->nodes[t->nodes[k]].id);
   for(unsigned k=0;k<hops;k++) {
      const rr_ag_view_link_t *link=&t->graph->links[t->links[k]];
      rrs_value_t *edge=rrs_dictionary();
      if(!edge)goto fail;
      script_graph_put(edge,"from",rrs_string(t->graph->nodes[link->src].id));
      script_graph_put(edge,"to",rrs_string(t->graph->nodes[link->dst].id));
      script_graph_put(edge,"signal",rrs_string(script_trace_kind(link->kind)));
      script_graph_put(edge,"signal_family",rrs_string(
         link->kind==RR_AG_NORMAL || link->kind==RR_AG_BYPASS?"pcm":
         link->kind==RR_AG_CONTROL?"control":
         link->kind==RR_AG_NUMBER?"number":"unknown"));
      script_graph_put(edge,"link_role",rrs_string(
         link->kind==RR_AG_BYPASS?"bypass":"normal"));
      script_graph_put(edge,"source_channels",rrs_integer(link->src_channels));
      script_graph_put(edge,"destination_channels",rrs_integer(link->dst_channels));
      script_graph_put(edge,"control_pin",rrs_integer(link->control_pin));
      rrs_array_append(edges,edge);rrs_value_free(edge);
   }
   script_graph_put(path,"domain",rrs_string("pcm-graph"));
   script_graph_put(path,"from",rrs_string(t->graph->nodes[t->origin].id));
   script_graph_put(path,"to",rrs_string(t->graph->nodes[t->destination].id));
   script_graph_put(path,"hops",rrs_integer(hops));
   script_graph_put(path,"nodes",nodes);nodes=NULL;
   script_graph_put(path,"edges",edges);edges=NULL;
   script_graph_put(path,"verified",rrs_boolean(TRUE));
   /* This represents topology only; wiring does not confer TX/PTT rights. */
   script_graph_put(path,"ptt_authorized",rrs_boolean(FALSE));
   rrs_array_append(t->paths,path);t->count++;
fail:
   rrs_value_free(nodes);rrs_value_free(edges);rrs_value_free(path);
}
static void script_trace_pcm_walk(script_trace_pcm_t *t,unsigned at,
                                   unsigned depth) {
   if(t->count>=RR_SCRIPT_TRACE_LIMIT)return;
   t->nodes[depth]=at;
   if(at==t->destination) {script_trace_pcm_record(t,depth);return;}
   if(depth>=RR_SCRIPT_TRACE_HOPS)return;
   for(unsigned i=0;i<t->graph->link_count && t->count<RR_SCRIPT_TRACE_LIMIT;i++) {
      const rr_ag_view_link_t *link=&t->graph->links[i];
      if(link->src!=at || link->dst>=t->graph->node_count ||
         t->visited[link->dst])continue;
      t->visited[link->dst]=TRUE;t->links[depth]=i;
      script_trace_pcm_walk(t,link->dst,depth+1);
      t->visited[link->dst]=FALSE;
   }
}
static void script_trace_pcm(rrs_value_t *paths,const char *src,const char *dst,
                             const rr_audio_graph_snapshot_t *snap) {
   gint from=-1,to=-1;
   for(guint i=0;i<snap->node_count;i++) {
      if(!strcmp(snap->nodes[i].id,src))from=(gint)i;
      if(!strcmp(snap->nodes[i].id,dst))to=(gint)i;
   }
   if(from<0 || to<0)return;
   script_trace_pcm_t ctx={.graph=snap,.origin=(unsigned)from,
      .destination=(unsigned)to,.paths=paths};
   ctx.visited[from]=TRUE;
   script_trace_pcm_walk(&ctx,(unsigned)from,0);
}
typedef struct {
   const char *source_requested,*target_requested;
   unsigned source,target;
   gboolean visited[MAX_UI_GATES];
   unsigned nodes[RR_SCRIPT_TRACE_HOPS+1],wires[RR_SCRIPT_TRACE_HOPS];
   rrs_value_t *paths;
   unsigned count;
} script_trace_logic_t;
static gboolean script_trace_logic_parent(const char *id,
                                           char out[RR_CONTROL_NAME_LEN]) {
   if(!id || strlen(id)>=RR_CONTROL_NAME_LEN)return FALSE;
   g_strlcpy(out,id,RR_CONTROL_NAME_LEN);
   char *suffix=strrchr(out,'.');
   if(suffix && (!strcmp(suffix,".dusk") || !strcmp(suffix,".dawn")))
      *suffix=0;
   return TRUE;
}
static void script_trace_logic_record(script_trace_logic_t *t,unsigned hops) {
   rrs_value_t *path=rrs_dictionary(),*nodes=rrs_array(),*edges=rrs_array();
   if(!path || !nodes || !edges)goto fail;
   for(unsigned i=0;i<=hops;i++)
      script_trace_append_str(nodes,rr_logic_blocks[t->nodes[i]].id);
   for(unsigned i=0;i<hops;i++) {
      const wire_view_t *w=&rr_logic_wires[t->wires[i]];
      rrs_value_t *edge=rrs_dictionary();
      if(!edge)goto fail;
      script_graph_put(edge,"from",rrs_string(w->from));
      script_graph_put(edge,"to",rrs_string(w->to));
      script_graph_put(edge,"signal",rrs_string("boolean"));
      script_graph_put(edge,"signal_family",rrs_string("boolean"));
      script_graph_put(edge,"link_role",rrs_string("normal"));
      char pin[16];
      if(rr_control_graph_port_name(FALSE,w->pin,pin,sizeof(pin)))
         script_graph_put(edge,"to_pin",rrs_string(pin));
      rrs_array_append(edges,edge);rrs_value_free(edge);
   }
   script_graph_put(path,"domain",rrs_string("control-graph"));
   script_graph_put(path,"from",rrs_string(t->source_requested));
   script_graph_put(path,"to",rrs_string(t->target_requested));
   script_graph_put(path,"hops",rrs_integer(hops));
   script_graph_put(path,"nodes",nodes);nodes=NULL;
   script_graph_put(path,"edges",edges);edges=NULL;
   script_graph_put(path,"verified",rrs_boolean(TRUE));
   script_graph_put(path,"ptt_authorized",rrs_boolean(FALSE));
   rrs_array_append(t->paths,path);t->count++;
fail:
   rrs_value_free(nodes);rrs_value_free(edges);rrs_value_free(path);
}
static void script_trace_logic_walk(script_trace_logic_t *t,unsigned at,
                                     unsigned depth) {
   if(t->count>=RR_SCRIPT_TRACE_LIMIT)return;
   t->nodes[depth]=at;
   if(at==t->target) {script_trace_logic_record(t,depth);return;}
   if(depth>=RR_SCRIPT_TRACE_HOPS)return;
   for(unsigned i=0;i<rr_logic_wire_count && t->count<RR_SCRIPT_TRACE_LIMIT;i++) {
      const wire_view_t *wire=&rr_logic_wires[i];
      char parent[RR_CONTROL_NAME_LEN];
      if(!script_trace_logic_parent(wire->from,parent) ||
         strcmp(parent,rr_logic_blocks[at].id))continue;
      /* A source such as timer.3.dusk requests only that output. */
      if(depth==0 && strcmp(t->source_requested,rr_logic_blocks[at].id) &&
         strcmp(t->source_requested,wire->from))continue;
      for(unsigned next=0;next<rr_logic_block_count;next++) {
         if(strcmp(rr_logic_blocks[next].id,wire->to) || t->visited[next])
            continue;
         t->visited[next]=TRUE;t->wires[depth]=i;
         script_trace_logic_walk(t,next,depth+1);
         t->visited[next]=FALSE;
      }
   }
}
static void script_trace_logic(rrs_value_t *paths,const char *src,
                                const char *dst) {
   char from_parent[RR_CONTROL_NAME_LEN],to_parent[RR_CONTROL_NAME_LEN];
   if(!script_trace_logic_parent(src,from_parent) ||
      !script_trace_logic_parent(dst,to_parent))return;
   gint from=-1,to=-1;
   for(unsigned i=0;i<rr_logic_block_count;i++) {
      if(!strcmp(rr_logic_blocks[i].id,from_parent))from=(gint)i;
      if(!strcmp(rr_logic_blocks[i].id,to_parent))to=(gint)i;
   }
   if(from<0 || to<0)return;
   script_trace_logic_t ctx={.source_requested=src,.target_requested=dst,
      .source=(unsigned)from,.target=(unsigned)to,.paths=paths};
   ctx.visited[from]=TRUE;
   script_trace_logic_walk(&ctx,(unsigned)from,0);
}
static rrs_value_t *native_routing_trace(rrs_vm_t *vm,int argc,
   const rrs_value_t *const args[],void *unused) {
   (void)unused;
   if(argc!=2 || rrs_value_type(args[0])!=RRS_STRING ||
      rrs_value_type(args[1])!=RRS_STRING ||
      !*rrs_value_string(args[0]) || !*rrs_value_string(args[1])) {
      rrs_vm_raise(vm,"routing.trace(from_block, to_block): expected 2 IDs");
      return NULL;
   }
   const char *from=rrs_value_string(args[0]),*to=rrs_value_string(args[1]);
   rrs_value_t *list=rrs_array();
   if(!list)return NULL;
   /* Existing control topology can be examined even before PCM arrives. */
   rr_logic_model_init();
   script_trace_logic(list,from,to);
   rr_audio_graph_snapshot_t *snapshot=g_new0(rr_audio_graph_snapshot_t,1);
   if(snapshot) {
      g_mutex_lock(&script_pcm_graph_lock);
      gboolean ready=script_pcm_graph_ready;
      if(ready)memcpy(snapshot,&script_pcm_graph_snapshot,sizeof(*snapshot));
      g_mutex_unlock(&script_pcm_graph_lock);
      if(ready && snapshot->node_count<=RR_AUDIO_GRAPH_MAX_NODES &&
         snapshot->link_count<=RR_AUDIO_GRAPH_MAX_LINKS)
         script_trace_pcm(list,from,to,snapshot);
      g_free(snapshot);
   }
   return list;
}
