/* Read-only core-owned PCM graph view for RustyScript.
 * The client audio core publishes a bounded value-copy snapshot. Scripts
 * never hold GTK pointers, live DSP memory, or a permission to wire PTT. */
static GMutex script_pcm_graph_lock;
static rr_audio_graph_snapshot_t script_pcm_graph_snapshot;
static gboolean script_pcm_graph_ready;
static rr_event_token_t script_pcm_graph_token;
static void script_pcm_graph_received(const rr_event_message_t *message,void *user) {
   (void)user;
   if(!message || !message->payload ||
      message->length!=sizeof(script_pcm_graph_snapshot))return;
   const rr_audio_graph_snapshot_t *src=message->payload;
   if(src->node_count>RR_AUDIO_GRAPH_MAX_NODES ||
      src->link_count>RR_AUDIO_GRAPH_MAX_LINKS)return;
   g_mutex_lock(&script_pcm_graph_lock);
   memcpy(&script_pcm_graph_snapshot,src,sizeof(*src));
   script_pcm_graph_ready=TRUE;
   g_mutex_unlock(&script_pcm_graph_lock);
}
static void script_graph_put(rrs_value_t *obj,const char *key,
                             rrs_value_t *value) {
   if(!value)return;
   rrs_dict_put(obj,key,value);
   rrs_value_free(value);
}
static rrs_value_t *script_graph_node(const rr_ag_view_node_t *n,
                                      unsigned depth) {
   rrs_value_t *v=rrs_dictionary();
   if(!v)return NULL;
   static const char *types[]={"source","processor","mixer","sink"};
   static const char *health[]={"stopped","starting","healthy","failed"};
   script_graph_put(v,"id",rrs_string(n->id));
   script_graph_put(v,"type",rrs_string((unsigned)n->type<4?types[n->type]:"unknown"));
   script_graph_put(v,"health",rrs_string((unsigned)n->health<4?health[n->health]:"unknown"));
   script_graph_put(v,"identity",rrs_string(n->rig));
   script_graph_put(v,"rate_hz",rrs_integer(n->rate_hz));
   script_graph_put(v,"channels",rrs_integer(n->channels));
   script_graph_put(v,"pcm_output",rrs_boolean(n->pcm_output));
   script_graph_put(v,"read_only",rrs_boolean(n->read_only));
   script_graph_put(v,"depth",rrs_integer(depth));
   /* A display identity isn't proof of a specific upstream site or grid. */
   script_graph_put(v,"site_verified",rrs_boolean(FALSE));
   return v;
}
static rrs_value_t *script_graph_link(
   const rr_audio_graph_snapshot_t *snap,const rr_ag_view_link_t *edge) {
   if(edge->src>=snap->node_count || edge->dst>=snap->node_count)return NULL;
   rrs_value_t *item=rrs_dictionary();
   if(!item)return NULL;
   script_graph_put(item,"from",rrs_string(snap->nodes[edge->src].id));
   script_graph_put(item,"to",rrs_string(snap->nodes[edge->dst].id));
   script_graph_put(item,"type",rrs_string(
      edge->kind==RR_AG_NORMAL?"pcm":
      edge->kind==RR_AG_BYPASS?"bypass":
      edge->kind==RR_AG_CONTROL?"control":
      edge->kind==RR_AG_NUMBER?"number":"unknown"));
   script_graph_put(item,"source_channels",rrs_integer(edge->src_channels));
   script_graph_put(item,"destination_channels",rrs_integer(edge->dst_channels));
   script_graph_put(item,"control_pin",rrs_integer(edge->control_pin));
   return item;
}
static rrs_value_t *native_routing_graph(rrs_vm_t *vm,int argc,
      const rrs_value_t *const args[],void *userdata) {
   unsigned op=GPOINTER_TO_UINT(userdata);
   if(op==1) {
      if(argc) {rrs_vm_raise(vm,"routing.graph.ready()");return NULL;}
      g_mutex_lock(&script_pcm_graph_lock);
      gboolean ready=script_pcm_graph_ready;
      g_mutex_unlock(&script_pcm_graph_lock);
      return rrs_boolean(ready);
   }
   if((op==2 || op==3) && argc) {
      rrs_vm_raise(vm,"routing.graph.nodes()/links() take no arguments");
      return NULL;
   }
   if(op>=4 && (argc<1 || argc>2 ||
      rrs_value_type(args[0])!=RRS_STRING || !*rrs_value_string(args[0]))) {
      rrs_vm_raise(vm,op<=5?
         "routing.graph.upstream/downstream(id[, max_depth])":
         "routing.graph.incoming/outgoing(id[, channel_mask])");
      return NULL;
   }
   unsigned max_depth=RR_AUDIO_GRAPH_MAX_NODES;
   unsigned channel_mask=RR_AG_CHANNEL_STEREO;
   if(op>=4 && argc==2) {
      if(rrs_value_type(args[1])!=RRS_INT ||
         rrs_value_int(args[1])<1 ||
         rrs_value_int(args[1])>(op<=5?32:3)) {
         rrs_vm_raise(vm,op<=5?
            "Graph trace max_depth must be 1..32":
            "PCM channel_mask must be 1 (L), 2 (R) or 3 (stereo)");
         return NULL;
      }
      if(op<=5)max_depth=(unsigned)rrs_value_int(args[1]);
      else channel_mask=(unsigned)rrs_value_int(args[1]);
   }
   rr_audio_graph_snapshot_t *snap=g_new0(rr_audio_graph_snapshot_t,1);
   if(!snap)return NULL;
   g_mutex_lock(&script_pcm_graph_lock);
   gboolean ready=script_pcm_graph_ready;
   if(ready)memcpy(snap,&script_pcm_graph_snapshot,sizeof(*snap));
   g_mutex_unlock(&script_pcm_graph_lock);
   if(!ready) {
      g_free(snap);
      rrs_vm_raise(vm,"Graph snapshot not received yet; use routing.graph.ready()");
      return NULL;
   }
   rrs_value_t *list=rrs_array();
   if(!list){g_free(snap);return NULL;}
   if(op==2) {
      for(guint i=0;i<snap->node_count;i++) {
         rrs_value_t *node=script_graph_node(&snap->nodes[i],0);
         if(!node || !rrs_array_append(list,node)) {
            rrs_value_free(node);rrs_value_free(list);g_free(snap);return NULL;
         }
         rrs_value_free(node);
      }
   } else if(op==3 || op==6 || op==7) {
      /* Direct, direction-specific pin inspection is a safe building
       * block for provenance tracing. Do not invent cross-process edges. */
      const char *id=op>=6?rrs_value_string(args[0]):NULL;
      gboolean found=op==3;
      for(guint i=0;i<snap->link_count;i++) {
         const rr_ag_view_link_t *edge=&snap->links[i];
         if(edge->src>=snap->node_count || edge->dst>=snap->node_count)continue;
         if(op==6) {
            if(strcmp(snap->nodes[edge->dst].id,id))continue;
            found=TRUE;
            unsigned mask=edge->dst_channels?edge->dst_channels:edge->channels;
            if((mask&channel_mask)==0)continue;
         } else if(op==7) {
            if(strcmp(snap->nodes[edge->src].id,id))continue;
            found=TRUE;
            unsigned mask=edge->src_channels?edge->src_channels:edge->channels;
            if((mask&channel_mask)==0)continue;
         }
         rrs_value_t *item=script_graph_link(snap,edge);
         if(!item || !rrs_array_append(list,item)) {
            rrs_value_free(item);rrs_value_free(list);g_free(snap);return NULL;
         }
         rrs_value_free(item);
      }
      /* Unknown node IDs yield an empty direct-link list consistently.
       * They must never be interpreted as an authoritative remote source. */
      (void)found;
   } else {
      /* Shared validated core walk, identical to the provenance collector.
       * Numeric/PTT/control edges remain out of an ordinary PCM trace. */
      rr_ag_trace_visit_t visits[RR_AUDIO_GRAPH_MAX_NODES];
      size_t n=rr_audio_graph_snapshot_walk(snap,
         rrs_value_string(args[0]),op==4,max_depth,
         (1u<<RR_AG_NORMAL)|(1u<<RR_AG_BYPASS),
         visits,G_N_ELEMENTS(visits));
      for(size_t i=0;i<n;i++) {
         const rr_ag_trace_visit_t *item=&visits[i];
         rrs_value_t *node=script_graph_node(&snap->nodes[item->node],
            item->depth);
         if(!node || !rrs_array_append(list,node)) {
            rrs_value_free(node);rrs_value_free(list);g_free(snap);return NULL;
         }
         rrs_value_free(node);
      }
   }
   g_free(snap);
   return list;
}

/* Read-only candidate origins, never a claim of verified RF provenance.
 * The channel mask constrains the final hop into the requested node;
 * channel transformations upstream can still introduce other sources.
 * A mix, bypass, or hidden remote segment makes a single result only
 * a candidate, not an authoritative site identity. */
static rrs_value_t *native_routing_graph_origins(rrs_vm_t *vm,int argc,
   const rrs_value_t *const args[],void *unused) {
   (void)unused;
   if(argc<1 || argc>2 || rrs_value_type(args[0])!=RRS_STRING ||
      !*rrs_value_string(args[0]) ||
      (argc==2 && (rrs_value_type(args[1])!=RRS_INT ||
                   rrs_value_int(args[1])<1 || rrs_value_int(args[1])>3))) {
      rrs_vm_raise(vm,"routing.graph.origins(id[, channel_mask]): mask 1=L, 2=R, 3=both");
      return NULL;
   }
   const char *id=rrs_value_string(args[0]);
   unsigned mask=argc==2?(unsigned)rrs_value_int(args[1]):3u;
   rr_audio_graph_snapshot_t *snap=g_new0(rr_audio_graph_snapshot_t,1);
   if(!snap)return NULL;
   g_mutex_lock(&script_pcm_graph_lock);
   gboolean ready=script_pcm_graph_ready;
   if(ready)memcpy(snap,&script_pcm_graph_snapshot,sizeof(*snap));
   g_mutex_unlock(&script_pcm_graph_lock);
   if(!ready || snap->node_count>RR_AUDIO_GRAPH_MAX_NODES ||
      snap->link_count>RR_AUDIO_GRAPH_MAX_LINKS) {
      g_free(snap);
      rrs_vm_raise(vm,"Graph snapshot not received yet; use routing.graph.ready()");
      return NULL;
   }
   unsigned first=snap->node_count;
   for(unsigned i=0;i<snap->node_count;i++)
      if(!strcmp(snap->nodes[i].id,id)) {first=i;break;}
   if(first==snap->node_count) {g_free(snap);return rrs_null();}
   /* Exactly one finite graph snapshot, copied under the core mutex.
    * Ignore numeric and Boolean control arcs for audio provenance. */
   gboolean seen[RR_AUDIO_GRAPH_MAX_NODES]={0};
   unsigned queue[RR_AUDIO_GRAPH_MAX_NODES],head=0,tail=0;
   queue[tail++]=first;seen[first]=TRUE;
   gboolean truncated=FALSE;
   while(head<tail) {
      unsigned at=queue[head++];
      for(unsigned e=0;e<snap->link_count;e++) {
         const rr_ag_view_link_t *link=&snap->links[e];
         if((link->kind!=RR_AG_NORMAL && link->kind!=RR_AG_BYPASS) ||
            link->dst!=at || link->src>=snap->node_count)continue;
         /* Restrict only the selected node's input pins. Upstream mixing
          * and stereo transformations require conservative traversal. */
         if(at==first) {
            unsigned dest=link->dst_channels?link->dst_channels:link->channels;
            if(!(dest&mask))continue;
         }
         if(seen[link->src])continue;
         if(tail>=G_N_ELEMENTS(queue)) {truncated=TRUE;continue;}
         seen[link->src]=TRUE;queue[tail++]=link->src;
      }
   }
   rrs_value_t *out=rrs_dictionary(),*sources=rrs_array();
   if(!out || !sources) {
      rrs_value_free(out);rrs_value_free(sources);g_free(snap);return NULL;
   }
   unsigned candidates=0;
   gboolean unresolved_boundary=FALSE;
   for(unsigned i=0;i<snap->node_count;i++) {
      if(!seen[i])continue;
      gboolean incoming=FALSE;
      for(unsigned e=0;e<snap->link_count;e++) {
         const rr_ag_view_link_t *link=&snap->links[e];
         if(link->dst!=i || link->src>=snap->node_count ||
            (link->kind!=RR_AG_NORMAL && link->kind!=RR_AG_BYPASS))continue;
         if(i==first) {
            unsigned dest=link->dst_channels?link->dst_channels:link->channels;
            if(!(dest&mask))continue;
         }
         incoming=TRUE;break;
      }
      if(incoming)continue;
      /* An unconnected sink/processor is not a radio source. Return its
       * boundary for diagnostics but never report it as a single source. */
      if(snap->nodes[i].type!=RR_AG_SOURCE)unresolved_boundary=TRUE;
      /* Terminal producer means no further PCM arc is in this snapshot;
       * it need not be a physical radio. */
      rrs_value_t *node=script_graph_node(&snap->nodes[i],0);
      if(!node || !rrs_array_append(sources,node)) {
         rrs_value_free(node);rrs_value_free(sources);
         rrs_value_free(out);g_free(snap);return NULL;
      }
      rrs_value_free(node);candidates++;
   }
   script_graph_put(out,"requested",rrs_string(id));
   script_graph_put(out,"channel_mask",rrs_integer(mask));
   script_graph_put(out,"domain",rrs_string("local-pcm-snapshot"));
   script_graph_put(out,"status",rrs_string(
      truncated || unresolved_boundary?"unknown":
      candidates>1?"ambiguous_multiple_sources":
      candidates==1?"single_candidate":"unknown"));
   script_graph_put(out,"sources",sources);
   script_graph_put(out,"candidate_count",rrs_integer(candidates));
   script_graph_put(out,"visited_nodes",rrs_integer(tail));
   script_graph_put(out,"truncated",rrs_boolean(truncated));
   script_graph_put(out,"site_verified",rrs_boolean(FALSE));
   script_graph_put(out,"complete",rrs_boolean(FALSE));
   script_graph_put(out,"ptt_authorized",rrs_boolean(FALSE));
   g_free(snap);
   return out;
}
