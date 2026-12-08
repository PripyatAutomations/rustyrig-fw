/* Exercise executable wizard pages against the real RustyScript VM.
 * No server, GTK window or radio hardware is required.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <librustyscript/runtime.h>
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static rrs_value_t *state;
static unsigned controls;

static void put(rrs_value_t *dict, const char *key, rrs_value_t *value) {
   assert(dict && value && rrs_dict_put(dict, key, value));
   rrs_value_free(value);
}

static rrs_value_t *mock(rrs_vm_t *vm, int argc,
                         const rrs_value_t *const args[], void *userdata) {
   (void)vm;
   const char *op = userdata;
   if (!strcmp(op, "get")) {
      assert(argc == 1);
      const rrs_value_t *value = rrs_value_field(state, rrs_value_string(args[0]));
      return value ? rrs_value_copy(value) : rrs_null();
   }
   if (!strcmp(op, "set")) {
      assert(argc == 2);
      assert(rrs_dict_put(state, rrs_value_string(args[0]), args[1]));
      return rrs_boolean(true);
   }
   if (!strcmp(op, "attach")) return rrs_boolean(true);
   if (!strcmp(op, "cards")) return rrs_array();
   if (!strcmp(op, "count")) {
      assert(argc == 1 && rrs_value_type(args[0]) == RRS_ARRAY);
      return rrs_integer(rrs_array_length(args[0]));
   }
   if (!strcmp(op, "at")) {
      assert(argc == 2 && rrs_value_type(args[0]) == RRS_ARRAY);
      int64_t i = rrs_value_int(args[1]);
      const rrs_value_t *v = i >= 0 && (uint64_t)i < rrs_array_length(args[0])
         ? rrs_array_get(args[0], (size_t)i) : NULL;
      return v ? rrs_value_copy(v) : rrs_null();
   }
   if (!strcmp(op, "str")) {
      char tmp[64];
      snprintf(tmp, sizeof(tmp), "%lld", (long long)rrs_value_int(args[0]));
      return rrs_string(tmp);
   }
   if (!strcmp(op, "add")) controls++;
   if (!strcmp(op, "create")) {
      controls++;
      /* Factory ID is argument 2 for ui.widget.create and argument 1 for
       * row/column/button/entry, window ID is argument 0. */
      int id = argc >= 4 ? 2 : argc >= 2 ? 1 : 0;
      const char *identifier = rrs_value_string(args[id]);
      assert(identifier && *identifier);
      return rrs_widget(identifier);
   }
   if (!strcmp(op, "widget_get")) {
      assert(argc == 1);
      return rrs_widget(rrs_value_string(args[0]));
   }
   return rrs_boolean(true);
}

static void register_mock(rrs_vm_t *vm) {
   static char get[]="get", set[]="set", attach[]="attach";
   static char cards[]="cards", count[]="count", at[]="at";
   static char str[]="str", add[]="add", generic[]="generic";
   static char create[]="create", widget_get[]="widget_get";
   struct { const char *name; char *kind; } natives[] = {
      {"state.get",get}, {"state.set",set},
      {"ui.wizard.attach",attach}, {"ui.wizard.count",count},
      {"ui.wizard.at",at}, {"server.config.audio.cards",cards},
      {"ui.add",add}, {"ui.pack",generic}, {"ui.wrap",generic}, {"ui.set",generic},
      {"ui.widget.create",create}, {"ui.widget.get",widget_get},
      {"ui.window.create",create}, {"ui.column.create",create},
      {"ui.row.create",create}, {"ui.button.create",create}, {"ui.entry.create",create},
      {"ui.show",generic}, {"ui.hide",generic},
      {"ui.destroy",generic}, {"ui.text_style",generic},
      {"ui.val",generic}, {"string.str",str}, {"log.info",generic},
      {"log.warn",generic}, {"timer.after",generic},
      {"timer.cancel",generic}
   };
   for (size_t i=0; i<sizeof(natives)/sizeof(natives[0]); i++)
      assert(rrs_vm_register_native(vm,natives[i].name,mock,natives[i].kind));
}

static char *read_source(const char *path) {
   FILE *f=fopen(path,"rb");
   assert(f);
   assert(fseek(f,0,SEEK_END)==0);
   long n=ftell(f);
   assert(n>0 && n<1024*1024 && fseek(f,0,SEEK_SET)==0);
   char *source=malloc((size_t)n+1);
   assert(source);
   assert(fread(source,1,(size_t)n,f)==(size_t)n);
   source[n]=0;
   fclose(f);
   return source;
}

int main(int argc,char **argv) {
   assert(argc==2);
   state=rrs_dictionary();
   assert(state);
   put(state,"wz.page.root",rrs_string("test_page"));
   put(state,"wz.graph",rrs_string(""));
   put(state,"wz.graphvalid",rrs_boolean(true));
   put(state,"wz.active",rrs_boolean(true));
   put(state,"wz.pending",rrs_string(""));
   put(state,"wz.profile",rrs_string("test"));
   put(state,"wz.rig.count",rrs_integer(0));
   put(state,"wz.setting.count",rrs_integer(0));
   put(state,"wz.user.count",rrs_integer(0));
   put(state,"wz.device.count",rrs_integer(0));
   rrs_value_t *catalog=rrs_dictionary();
   put(catalog,"station",rrs_string("test station"));
   put(catalog,"rig_count",rrs_integer(0));
   put(catalog,"sound_device_count",rrs_integer(0));
   put(catalog,"max_rigs",rrs_integer(4));
   put(catalog,"persistent",rrs_boolean(true));
   put(catalog,"users_writable",rrs_boolean(true));
   put(state,"wz.catalog",catalog);

   rrs_vm_t *vm=rrs_vm_new();
   assert(vm);
   char *source=read_source(argv[1]);
   if (!rrs_vm_load(vm,source)) {
      fprintf(stderr,"%s parse: %s\n",argv[1],rrs_vm_error(vm));
      return 1;
   }
   free(source);
   register_mock(vm);
   if (!rrs_vm_invoke(vm,RRSCRIPT_EVENT,"script.init",NULL)) {
      fprintf(stderr,"%s init: %s\n",argv[1],rrs_vm_error(vm));
      return 1;
   }
   assert(controls>0);
   if (strstr(argv[1],"-server-rigs.rrs")) {
      rrs_value_t *ev=rrs_dictionary();
      put(ev,"id",rrs_string("wz_rigs_add"));
      if (!rrs_vm_invoke(vm,RRSCRIPT_EVENT,"ui.click",ev)) {
         fprintf(stderr,"%s Add Rig: %s\n",argv[1],rrs_vm_error(vm));
         return 1;
      }
      rrs_value_free(ev);
      const rrs_value_t *n=rrs_value_field(state,"wz.rig.count");
      assert(n && rrs_value_int(n)==1);
   }
   printf("PASS executable wizard page: %s (%u controls)\n",argv[1],controls);
   rrs_vm_free(vm);
   rrs_value_free(state);
   return 0;
}
