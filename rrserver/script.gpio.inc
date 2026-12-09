/* SPDX-License-Identifier: GPL-2.0-only
 * Server-local GPIO script natives. Scripts only address configured blocks
 * and cannot claim kernel paths or bypass the hardware ownership registry.
 * All writes are serialized by the server GPIO worker. */
static rrs_value_t *rrserver_script_gpio(rrs_vm_t *vm,int argc,
   const rrs_value_t *const argv[],void *user) {
   unsigned op=GPOINTER_TO_UINT(user);
   if (op==1 && argc==0) {
      rrs_value_t *list=rrs_array();
      if (!list) return NULL;
      for (size_t i=0;i<rr_gpio_blocks_count();i++) {
         const char *id=rr_gpio_blocks_name(i);
         rrs_value_t *item=id?rrs_string(id):NULL;
         if (!item || !rrs_array_append(list,item)) {
            rrs_value_free(item);rrs_value_free(list);return NULL;
         }
         rrs_value_free(item);
      }
      return list;
   }
   if (((op==2 && argc==1) || (op==3 && argc==2)) &&
       rrs_value_type(argv[0])==RRS_STRING &&
       (op!=3 || rrs_value_type(argv[1])==RRS_BOOL)) {
      const char *id=rrs_value_string(argv[0]);
      if (op==2) {
         int observed=rr_gpio_blocks_get(id);
         return observed<0?rrs_null():rrs_boolean(observed!=0);
      }
      bool ok=rr_gpio_blocks_set(id,rrs_value_bool(argv[1]));
      if (!ok) Log(LOG_WARN,"hardware.gpio","RustyScript GPIO output %s rejected: %s",id,strerror(errno));
      return rrs_boolean(ok);
   }
   rrs_vm_raise(vm,"gpio.list(), gpio.get(block_id), gpio.set(block_id,bool); server configured blocks only");
   return NULL;
}
static bool rrserver_script_register_gpio(rrs_vm_t *vm) {
   return rrs_vm_register_native(vm,"gpio.list",rrserver_script_gpio,GINT_TO_POINTER(1)) &&
          rrs_vm_register_native(vm,"gpio.get",rrserver_script_gpio,GINT_TO_POINTER(2)) &&
          rrs_vm_register_native(vm,"gpio.set",rrserver_script_gpio,GINT_TO_POINTER(3));
}

