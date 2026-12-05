/* SPDX-License-Identifier: GPL-2.0-only
 * RustyScript client capability discovery. Pre-public, explicitly
 * experimental: these names advertise callable client APIs, not support
 * for an installed optional DSP backend, live hardware or TX privileges. */
static const char *const script_api_capabilities[]={
   "routing.voltmeter.create",
   "routing.voltmeter.bind",
   "routing.voltmeter.get",
   "routing.voltmeter.remove",
   "routing.voltmeter.list",
   "routing.annotation.list",
   "routing.annotation.get",
   "routing.annotation.create",
   "routing.annotation.update",
   "routing.annotation.move",
   "routing.annotation.remove",
   "routing.annotation.editor_active",
   "routing.graph.ready",
   "routing.graph.nodes",
   "routing.graph.links",
   "routing.graph.upstream",
   "routing.graph.downstream",
   "routing.graph.incoming",
   "routing.graph.outgoing",
   "routing.graph.origins",
   "routing.trace",
   "rackbay.module",
   "rackbay.control",
   "rackbay.modules",
   "rackbay.get",
   "ui.add",
   "ui.set",
   "ui.val",
   "ui.font",
   "ui.text_style",
   "ui.wrap",
   "rackbay.midi.note"
};
static rrs_value_t *native_script_api(rrs_vm_t *vm,int argc,
   const rrs_value_t *const argv[],void *user) {
   unsigned op=GPOINTER_TO_UINT(user);
   if(op==1 && argc==0)return rrs_string("0.1-experimental");
   if(op==2 && argc==0) {
      rrs_value_t *list=rrs_array();
      if(!list)return NULL;
      for(guint i=0;i<G_N_ELEMENTS(script_api_capabilities);i++) {
         rrs_value_t *item=rrs_string(script_api_capabilities[i]);
         if(!item || !rrs_array_append(list,item)) {
            rrs_value_free(item);rrs_value_free(list);
            return NULL;
         }
         rrs_value_free(item);
      }
      return list;
   }
   if(op==3 && argc==1 && rrs_value_type(argv[0])==RRS_STRING) {
      const char *name=rrs_value_string(argv[0]);
      for(guint i=0;i<G_N_ELEMENTS(script_api_capabilities);i++)
         if(!strcmp(name,script_api_capabilities[i]))
            return rrs_boolean(TRUE);
      return rrs_boolean(FALSE);
   }
   rrs_vm_raise(vm,"api.version(), api.capabilities(), api.supports(name)");
   return NULL;
}
