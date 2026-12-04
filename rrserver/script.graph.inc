/* SPDX-License-Identifier: GPL-2.0-only
 * Server-owned, read-only RustyScript PCM topology inspection.
 * Every query snapshots one existing rig's executable routing policy;
 * no graph pointer, backend worker, media buffer or TX right escapes. */
static void rrserver_script_graph_put(rrs_value_t *dict,const char *key,
                                      rrs_value_t *value) {
   if(!value)return;
   rrs_dict_put(dict,key,value);
   rrs_value_free(value);
}
static rrs_value_t *rrserver_script_graph_node(const rr_ag_view_node_t *node,
   const char *rig_uuid,const char *site,unsigned depth) {
   rrs_value_t *v=rrs_dictionary();
   if(!v)return NULL;
   const char *types[]={"source","processor","mixer","sink"};
   rrserver_script_graph_put(v,"id",rrs_string(node->id));
   rrserver_script_graph_put(v,"type",rrs_string(
      (unsigned)node->type<G_N_ELEMENTS(types)?types[node->type]:"unknown"));
   rrserver_script_graph_put(v,"rate_hz",rrs_integer(node->rate_hz));
   rrserver_script_graph_put(v,"rig_uuid",rrs_string(rig_uuid));
   rrserver_script_graph_put(v,"site_id",rrs_string(site?site:""));
   rrserver_script_graph_put(v,"site_id_source",rrs_string("server-local-registry"));
   rrserver_script_graph_put(v,"depth",rrs_integer(depth));
   rrserver_script_graph_put(v,"read_only",rrs_boolean(TRUE));
   rrserver_script_graph_put(v,"physical_source_verified",rrs_boolean(FALSE));
   return v;
}
static rrs_value_t *rrserver_script_graph_edge(const rr_audio_graph_snapshot_t *g,
   const rr_ag_view_link_t *edge) {
   if(edge->src>=g->node_count || edge->dst>=g->node_count)return NULL;
   rrs_value_t *v=rrs_dictionary();
   if(!v)return NULL;
   rrserver_script_graph_put(v,"from",rrs_string(g->nodes[edge->src].id));
   rrserver_script_graph_put(v,"to",rrs_string(g->nodes[edge->dst].id));
   rrserver_script_graph_put(v,"signal_family",rrs_string(
      edge->kind==RR_AG_NORMAL || edge->kind==RR_AG_BYPASS?"pcm":
      edge->kind==RR_AG_CONTROL?"control":
      edge->kind==RR_AG_NUMBER?"number":"unknown"));
   rrserver_script_graph_put(v,"link_role",rrs_string(
      edge->kind==RR_AG_BYPASS?"bypass":"normal"));
   rrserver_script_graph_put(v,"source_channels",rrs_integer(edge->src_channels));
   rrserver_script_graph_put(v,"destination_channels",rrs_integer(edge->dst_channels));
   rrserver_script_graph_put(v,"control_pin",rrs_integer(edge->control_pin));
   return v;
}
static rrs_value_t *rrserver_script_graph(rrs_vm_t *vm,int argc,
   const rrs_value_t *const args[],void *data) {
   const unsigned op=GPOINTER_TO_UINT(data);
   if(argc<1 || argc>3 || rrs_value_type(args[0])!=RRS_STRING ||
      !*rrs_value_string(args[0]) || strlen(rrs_value_string(args[0]))>=64 ||
      ((op==1 || op==2) && argc!=1) ||
      (op>=3 && (argc<2 || rrs_value_type(args[1])!=RRS_STRING ||
                  !*rrs_value_string(args[1]))) ||
      (op>=3 && argc==3 &&
       (rrs_value_type(args[2])!=RRS_INT ||
        rrs_value_int(args[2])<1 ||
        rrs_value_int(args[2])>(op==3?3:32)))) {
      rrs_vm_raise(vm,"routing.server.graph.nodes/links(rig_uuid), origins/upstream/downstream(rig_uuid, id[, mask_or_depth])");
      return NULL;
   }
   const char *uuid=rrs_value_string(args[0]);
   /* A UUID from the routing document alone is not proof that the
    * physical rig exists. The authoritative local rig registry gates it. */
   if(!rig.rigs || !rr_rig_registry_find_uuid(rig.rigs,uuid))
      return rrs_null();
   rr_audio_graph_snapshot_t *g=g_new0(rr_audio_graph_snapshot_t,1);
   if(!g)return NULL;
   if(!rrserver_audio_routing_graph_snapshot_rig(uuid,g)) {
      g_free(g);
      rrs_vm_raise(vm,"Server PCM graph unavailable for requested rig");
      return NULL;
   }
   const char *site=rr_rig_registry_node(rig.rigs);
   rrs_value_t *out=NULL;
   if(op==1 || op==2 || op==4 || op==5) {
      out=rrs_array();
      if(!out){g_free(g);return NULL;}
      if(op==1 || op==2) {
         unsigned count=op==1?g->node_count:g->link_count;
         for(unsigned i=0;i<count;i++) {
            rrs_value_t *v=op==1?
               rrserver_script_graph_node(&g->nodes[i],uuid,site,0):
               rrserver_script_graph_edge(g,&g->links[i]);
            if(!v || !rrs_array_append(out,v)) {
               rrs_value_free(v);rrs_value_free(out);g_free(g);return NULL;
            }
            rrs_value_free(v);
         }
      } else {
         rr_ag_trace_visit_t visits[RR_AUDIO_GRAPH_MAX_NODES];
         unsigned max_depth=argc==3?(unsigned)rrs_value_int(args[2]):32u;
         size_t n=rr_audio_graph_snapshot_walk(g,
            rrs_value_string(args[1]),op==4,max_depth,
            (1u<<RR_AG_NORMAL)|(1u<<RR_AG_BYPASS),
            visits,G_N_ELEMENTS(visits));
         for(size_t i=0;i<n;i++) {
            rrs_value_t *v=rrserver_script_graph_node(
               &g->nodes[visits[i].node],uuid,site,visits[i].depth);
            if(!v || !rrs_array_append(out,v)) {
               rrs_value_free(v);rrs_value_free(out);g_free(g);return NULL;
            }
            rrs_value_free(v);
         }
      }
   } else if(op==3) {
      rr_ag_origins_t origins={0};
      unsigned mask=argc==3?(unsigned)rrs_value_int(args[2]):3u;
      if(!rr_audio_graph_snapshot_origins(g,rrs_value_string(args[1]),
                                          mask,&origins)) {
         g_free(g);return rrs_null();
      }
      out=rrs_dictionary();
      rrs_value_t *sources=rrs_array();
      if(!out || !sources) {
         rrs_value_free(out);rrs_value_free(sources);g_free(g);return NULL;
      }
      for(unsigned i=0;i<origins.candidate_count;i++) {
         rrs_value_t *v=rrserver_script_graph_node(
            &g->nodes[origins.nodes[i]],uuid,site,0);
         if(!v || !rrs_array_append(sources,v)) {
            rrs_value_free(v);rrs_value_free(sources);
            rrs_value_free(out);g_free(g);return NULL;
         }
         rrs_value_free(v);
      }
      rrserver_script_graph_put(out,"rig_uuid",rrs_string(uuid));
      rrserver_script_graph_put(out,"site_id",rrs_string(site?site:""));
      rrserver_script_graph_put(out,"domain",rrs_string("server-rig-pcm"));
      rrserver_script_graph_put(out,"requested",rrs_string(rrs_value_string(args[1])));
      rrserver_script_graph_put(out,"channel_mask",rrs_integer(mask));
      rrserver_script_graph_put(out,"status",rrs_string(
         origins.status==RR_AG_ORIGIN_SINGLE_CANDIDATE?"single_candidate":
         origins.status==RR_AG_ORIGIN_AMBIGUOUS?
         "ambiguous_multiple_sources":"unknown"));
      rrserver_script_graph_put(out,"sources",sources);
      rrserver_script_graph_put(out,"candidate_count",rrs_integer(origins.candidate_count));
      rrserver_script_graph_put(out,"visited_nodes",rrs_integer(origins.visited_nodes));
      rrserver_script_graph_put(out,"unresolved_boundary",rrs_boolean(origins.unresolved_boundary));
      rrserver_script_graph_put(out,"physical_source_verified",rrs_boolean(FALSE));
      rrserver_script_graph_put(out,"ptt_authorized",rrs_boolean(FALSE));
   }
   g_free(g);
   return out;
}
static bool rrserver_script_register_graph(rrs_vm_t *vm) {
   return rrs_vm_register_native(vm,"routing.server.graph.nodes",
      rrserver_script_graph,GINT_TO_POINTER(1)) &&
      rrs_vm_register_native(vm,"routing.server.graph.links",
      rrserver_script_graph,GINT_TO_POINTER(2)) &&
      rrs_vm_register_native(vm,"routing.server.graph.origins",
      rrserver_script_graph,GINT_TO_POINTER(3)) &&
      rrs_vm_register_native(vm,"routing.server.graph.upstream",
      rrserver_script_graph,GINT_TO_POINTER(4)) &&
      rrs_vm_register_native(vm,"routing.server.graph.downstream",
      rrserver_script_graph,GINT_TO_POINTER(5));
}
