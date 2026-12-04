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
      rrs_vm_raise(vm,"routing.graph.upstream/downstream(id[, max_depth])");
      return NULL;
   }
   unsigned max_depth=RR_AUDIO_GRAPH_MAX_NODES;
   if(op>=4 && argc==2) {
      if(rrs_value_type(args[1])!=RRS_INT ||
         rrs_value_int(args[1])<1 || rrs_value_int(args[1])>32) {
         rrs_vm_raise(vm,"Graph trace max_depth must be 1..32");
         return NULL;
      }
      max_depth=(unsigned)rrs_value_int(args[1]);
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
   } else if(op==3) {
      for(guint i=0;i<snap->link_count;i++) {
         const rr_ag_view_link_t *edge=&snap->links[i];
         if(edge->src>=snap->node_count || edge->dst>=snap->node_count)continue;
         rrs_value_t *item=rrs_dictionary();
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
         if(!rrs_array_append(list,item)) {
            rrs_value_free(item);rrs_value_free(list);g_free(snap);return NULL;
         }
         rrs_value_free(item);
      }
   } else {
      /* Breadth first graph traversal; visited[] prevents duplicates and
       * guarantees termination even if a broken snapshot contained cycles.
       * Include the starting node at depth 0 for predictable composition. */
      guint queue[RR_AUDIO_GRAPH_MAX_NODES],depth[RR_AUDIO_GRAPH_MAX_NODES];
      gboolean seen[RR_AUDIO_GRAPH_MAX_NODES]={0};
      guint head=0,tail=0;
      gint start=-1;
      for(guint i=0;i<snap->node_count;i++)
         if(!strcmp(snap->nodes[i].id,rrs_value_string(args[0]))) {
            start=(gint)i;break;
         }
      if(start<0) {
         g_free(snap);
         return list; /* Unknown node yields no fabricated provenance. */
      }
      queue[tail]=(guint)start;depth[tail++]=0;seen[start]=TRUE;
      while(head<tail) {
         guint idx=queue[head],dist=depth[head];head++;
         rrs_value_t *node=script_graph_node(&snap->nodes[idx],dist);
         if(!node || !rrs_array_append(list,node)) {
            rrs_value_free(node);rrs_value_free(list);g_free(snap);return NULL;
         }
         rrs_value_free(node);
         if(dist>=max_depth)continue;
         for(guint e=0;e<snap->link_count;e++) {
            const rr_ag_view_link_t *link=&snap->links[e];
            /* Traverse actual PCM channels only, never PTT or numeric
             * control signals, unless a separate API explicitly requests. */
            if(link->kind!=RR_AG_NORMAL && link->kind!=RR_AG_BYPASS)continue;
            guint from=op==4?link->dst:link->src;
            guint to=op==4?link->src:link->dst;
            if(from!=idx || to>=snap->node_count || seen[to])continue;
            seen[to]=TRUE;queue[tail]=to;depth[tail++]=dist+1;
         }
      }
   }
   g_free(snap);
   return list;
}
