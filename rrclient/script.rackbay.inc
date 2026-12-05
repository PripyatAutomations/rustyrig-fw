/* Rackbay appearance definitions are client-owned, deliberately inert
 * metadata. Only the typed property adapter can eventually make a
 * visual control interactive; this never edits the live PCM/PTT graph. */
#define RR_RACKBAY_REGISTRY_KEY "rackbay.modules.v1"
static gboolean rackbay_safe_name(const char *s,gsize max) {
   if(!s || !*s || strlen(s)>=max)return FALSE;
   for(const unsigned char *p=(const unsigned char *)s;*p;p++)
      if(!g_ascii_isalnum(*p) && *p!='-' && *p!='_' && *p!='.')
         return FALSE;
   return TRUE;
}
static GKeyFile *rackbay_registry_load(void) {
   GKeyFile *key=g_key_file_new();
   gchar *raw=rrclient_database_setting_get(RR_RACKBAY_REGISTRY_KEY);
   if(raw)g_key_file_load_from_data(key,raw,-1,G_KEY_FILE_NONE,NULL);
   g_free(raw);
   return key;
}
static gboolean rackbay_registry_save(GKeyFile *key) {
   gchar *raw=g_key_file_to_data(key,NULL,NULL);
   gboolean ok=raw!=NULL;
   if(ok)rrclient_database_setting_set(RR_RACKBAY_REGISTRY_KEY,raw);
   g_free(raw);
   if(ok)event_emit("client.rackbay.updated",NULL,NULL);
   return ok;
}
static void rackbay_put(rrs_value_t *object,const char *key,rrs_value_t *value) {
   if(value) {rrs_dict_put(object,key,value);rrs_value_free(value);}
}
static rrs_value_t *native_rackbay(rrs_vm_t *vm,int argc,
   const rrs_value_t *const argv[],void *userdata) {
   unsigned op=GPOINTER_TO_UINT(userdata);
   if(op==1) {
      if(argc!=3 || rrs_value_type(argv[0])!=RRS_STRING ||
         rrs_value_type(argv[1])!=RRS_STRING ||
         rrs_value_type(argv[2])!=RRS_STRING) {
         rrs_vm_raise(vm,"rackbay.module(selector, title, finish)");
         return NULL;
      }
      const char *selector=rrs_value_string(argv[0]);
      const char *title=rrs_value_string(argv[1]);
      const char *finish=rrs_value_string(argv[2]);
      if(!rackbay_safe_name(selector,64) || !title || !*title ||
         strlen(title)>80 ||
         (strcmp(finish,"slate") && strcmp(finish,"silver") &&
          strcmp(finish,"copper") && strcmp(finish,"blue"))) {
         rrs_vm_raise(vm,"Rackbay selector/title/finish invalid");
         return NULL;
      }
      GKeyFile *key=rackbay_registry_load();
      gchar *group=g_strconcat("module.",selector,NULL);
      g_key_file_set_string(key,group,"title",title);
      g_key_file_set_string(key,group,"finish",finish);
      gboolean ok=rackbay_registry_save(key);
      g_free(group);g_key_file_unref(key);
      return rrs_boolean(ok);
   }
   if(op==2) {
      /* Define a typed *visual* control, without implying a write permission.
       * A future core property schema must bind this key to an actual value. */
      if(argc!=6 || rrs_value_type(argv[0])!=RRS_STRING ||
         rrs_value_type(argv[1])!=RRS_STRING ||
         rrs_value_type(argv[2])!=RRS_STRING ||
         rrs_value_type(argv[3])!=RRS_STRING) {
         rrs_vm_raise(vm,"rackbay.control(selector, property, kind, label, min, max)");
         return NULL;
      }
      const char *selector=rrs_value_string(argv[0]);
      const char *property=rrs_value_string(argv[1]);
      const char *kind=rrs_value_string(argv[2]);
      const char *label=rrs_value_string(argv[3]);
      double min=0,max=0;
      if(!rackbay_safe_name(selector,64) || !rackbay_safe_name(property,48) ||
         !label || strlen(label)>64 ||
         (strcmp(kind,"knob") && strcmp(kind,"slider") &&
          strcmp(kind,"meter") && strcmp(kind,"switch") &&
          strcmp(kind,"led") && strcmp(kind,"text")) ||
         !native_routing_number(argv[4],&min) ||
         !native_routing_number(argv[5],&max) ||
         min>=max || fabs(min)>1e9 || fabs(max)>1e9) {
         rrs_vm_raise(vm,"Invalid rackbay control descriptor");
         return NULL;
      }
      GKeyFile *key=rackbay_registry_load();
      gchar *group=g_strconcat("module.",selector,NULL);
      /* A control cannot create its own implicit placeholder module. */
      if(!g_key_file_has_key(key,group,"title",NULL)) {
         g_free(group);g_key_file_unref(key);
         rrs_vm_raise(vm,"Define rackbay.module() before its controls");
         return NULL;
      }
      gsize count=0;
      gchar **keys=g_key_file_get_string_list(key,group,"controls",&count,NULL);
      gboolean found=FALSE;
      for(gsize i=0;i<count;i++)
         if(!strcmp(property,keys[i])){found=TRUE;break;}
      if(!found && count>=24) {
         g_strfreev(keys);g_free(group);g_key_file_unref(key);
         rrs_vm_raise(vm,"Rackbay module maximum 24 controls");
         return NULL;
      }
      if(!found) {
         gchar **more=g_new0(gchar *,count+2);
         for(gsize i=0;i<count;i++)more[i]=g_strdup(keys[i]);
         more[count]=g_strdup(property);
         g_key_file_set_string_list(key,group,"controls",
            (const gchar *const *)more,count+1);
         g_strfreev(more);
      }
      gchar *name=g_strconcat("control.",property,".kind",NULL);
      g_key_file_set_string(key,group,name,kind);g_free(name);
      name=g_strconcat("control.",property,".label",NULL);
      g_key_file_set_string(key,group,name,label);g_free(name);
      name=g_strconcat("control.",property,".min",NULL);
      g_key_file_set_double(key,group,name,min);g_free(name);
      name=g_strconcat("control.",property,".max",NULL);
      g_key_file_set_double(key,group,name,max);g_free(name);
      gboolean ok=rackbay_registry_save(key);
      g_strfreev(keys);g_free(group);g_key_file_unref(key);
      return rrs_boolean(ok);
   }
   if(op==3 || op==4) {
      if((op==3 && argc) || (op==4 &&
         (argc!=1 || rrs_value_type(argv[0])!=RRS_STRING))) {
         rrs_vm_raise(vm,op==3?"rackbay.modules()":"rackbay.get(selector)");
         return NULL;
      }
      GKeyFile *key=rackbay_registry_load();
      rrs_value_t *out=op==3?rrs_array():rrs_null();
      if(op==3) {
         gsize count=0;
         gchar **groups=g_key_file_get_groups(key,&count);
         for(gsize i=0;i<count;i++)
            if(g_str_has_prefix(groups[i],"module.")) {
               rrs_value_t *value=rrs_string(groups[i]+7);
               if(value) {rrs_array_append(out,value);rrs_value_free(value);}
            }
         g_strfreev(groups);
      } else {
         const char *selector=rrs_value_string(argv[0]);
         if(rackbay_safe_name(selector,64)) {
            gchar *group=g_strconcat("module.",selector,NULL);
            if(g_key_file_has_group(key,group)) {
               rrs_value_free(out);out=rrs_dictionary();
               gchar *title=g_key_file_get_string(key,group,"title",NULL);
               gchar *finish=g_key_file_get_string(key,group,"finish",NULL);
               rackbay_put(out,"selector",rrs_string(selector));
               rackbay_put(out,"title",rrs_string(title?title:""));
               rackbay_put(out,"finish",rrs_string(finish?finish:"slate"));
               gsize n=0;
               gchar **controls=g_key_file_get_string_list(key,group,"controls",&n,NULL);
               rrs_value_t *array=rrs_array();
               for(gsize i=0;controls && i<n;i++) {
                  rrs_value_t *desc=rrs_dictionary();
                  gchar *prop=g_strconcat("control.",controls[i],".kind",NULL);
                  gchar *kind=g_key_file_get_string(key,group,prop,NULL);
                  g_free(prop);
                  rackbay_put(desc,"property",rrs_string(controls[i]));
                  rackbay_put(desc,"kind",rrs_string(kind?kind:"unknown"));
                  rrs_array_append(array,desc);rrs_value_free(desc);
                  g_free(kind);
               }
               rackbay_put(out,"controls",array);
               g_strfreev(controls);g_free(title);g_free(finish);
            }
            g_free(group);
         }
      }
      g_key_file_unref(key);
      return out;
   }
   rrs_vm_raise(vm,"Unsupported Rackbay operation");
   return NULL;
}

/* Toolkit-independent MIDI message producer for RustyScript instruments.
 * Emits only the local virtual MIDI event; it never opens an external
 * MIDI device, sends CAT commands or manipulates PTT. A dedicated RackBay
 * MIDI routing endpoint will subscribe to this same event contract. */
static rrs_value_t *native_rackbay_midi(rrs_vm_t *vm,int argc,
      const rrs_value_t *const argv[],void *unused) {
   (void)unused;
   if(argc!=4 ||
      rrs_value_type(argv[0])!=RRS_INT ||
      rrs_value_type(argv[1])!=RRS_INT ||
      rrs_value_type(argv[2])!=RRS_INT ||
      rrs_value_type(argv[3])!=RRS_INT) {
      rrs_vm_raise(vm,"rackbay.midi.note(note, on, velocity, channel): integer args");
      return NULL;
   }
   gint64 note=rrs_value_int(argv[0]),on=rrs_value_int(argv[1]);
   gint64 velocity=rrs_value_int(argv[2]),channel=rrs_value_int(argv[3]);
   if(note<0||note>127 || (on!=0 && on!=1) ||
      velocity<0||velocity>127 || channel<1||channel>16) {
      rrs_vm_raise(vm,"MIDI note 0..127, on 0/1, velocity 0..127, channel 1..16");
      return NULL;
   }
   dict *event=dict_new();
   dict_add_uint(event,"status",(on?0x90u:0x80u)+(unsigned)channel-1);
   dict_add_uint(event,"note",(unsigned)note);
   dict_add_uint(event,"velocity",on?(unsigned)velocity:0u);
   dict_add_uint(event,"channel",(unsigned)channel);
   dict_add(event,"source","rustyscript");
   char owner[32]={0};
   if(script_gui_owner(owner,vm))dict_add(event,"owner",owner);
   dict_add_uint(event,"time_ms",(guint)(g_get_monotonic_time()/1000));
   event_emit_dict("client.rackbay.midi",NULL,event);
   dict_free(event);
   return rrs_boolean(TRUE);
}
