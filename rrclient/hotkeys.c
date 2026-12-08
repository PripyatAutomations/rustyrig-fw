// SPDX-License-Identifier: GPL-2.0-only
#include <rrclient/hotkeys.h>
#include <rrclient/database.h>
#include <librustyaxe/event-bus.h>
#include <string.h>

typedef struct {
   rr_hotkey_info_t info;
   GRegex *regex;
   gchar **bindings;
   rr_hotkey_handler_t handler;
   void *data;
} binding_t;
static GMutex mutex;
static GPtrArray *registry;
static char *active_context, *active_alternate;
static bool valid_id(const char *id) {
   return id && *id && strlen(id) <= 127 &&
          strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == strlen(id);
}
static char *key_name(const char *key) {
   if (!key || !*key || strlen(key) > 64 || !g_utf8_validate(key, -1, NULL)) return NULL;
   const struct { const char *from, *to; } aliases[] = {
      {"Enter","Return"}, {"Esc","Escape"}, {"ISO_Left_Tab","Tab"},
      {"PageUp","Page_Up"}, {"PageDown","Page_Down"}, {"Prior","Page_Up"},
      {"Next","Page_Down"}, {"Backspace","BackSpace"}, {" ","space"},
      {"?","question"}, {"/","slash"}, {"+","plus"}, {"-","minus"}, {"=","equal"},
      {",","comma"}, {".","period"}, {";","semicolon"}, {"_","underscore"},
      {"&","ampersand"}, {"^","asciicircum"}, {"@","at"}
   };
   if (g_ascii_strncasecmp(key, "KP_", 3) == 0) {
      key += 3;
      if (!g_ascii_strcasecmp(key, "Add")) key = "plus";
      else if (!g_ascii_strcasecmp(key, "Subtract")) key = "minus";
   }
   for (unsigned i=0; i<G_N_ELEMENTS(aliases); i++)
      if (!g_ascii_strcasecmp(key, aliases[i].from)) { key=aliases[i].to; break; }
   if (!*key || strpbrk(key, " \t\r\n;")) return NULL;
   return g_utf8_strup(key, -1);
}
char *rr_hotkey_sequence(const char *key, bool shift, bool alt, bool ctrl, bool super) {
   char *name=key_name(key);
   if (!name) return NULL;
   char *out=g_strdup_printf("%s%s%s%s%s", shift?"_":"", alt?"&":"", ctrl?"^":"", super?"@":"", name);
   g_free(name);
   return out;
}
static gchar **parse_keys(const char *keys, char **canonical) {
   if (!keys || strlen(keys)>1024 || strpbrk(keys,"\r\n")) return NULL;
   gchar **parts=g_strsplit(keys,";",-1);
   GPtrArray *list=g_ptr_array_new_with_free_func(g_free);
   bool ok=true;
   for (unsigned i=0; parts[i]; i++) {
      const char *p=g_strstrip(parts[i]);
      if (!*p) { if (*keys) ok=false; continue; }
      bool shift=false,alt=false,ctrl=false,super=false;
      while (*p=='_' || *p=='&' || *p=='^' || *p=='@') {
         if (*p=='_') shift=true;
         else if (*p=='&') alt=true;
         else if (*p=='^') ctrl=true;
         else super=true;
         p++;
      }
      char *seq=rr_hotkey_sequence(p,shift,alt,ctrl,super);
      if (!seq) { ok=false; break; }
      if (!g_ptr_array_find_with_equal_func(list,seq,g_str_equal,NULL)) g_ptr_array_add(list,seq);
      else g_free(seq);
   }
   g_strfreev(parts);
   if (!ok) { g_ptr_array_unref(list); return NULL; }
   g_ptr_array_add(list,NULL);
   gchar **out=(gchar **)g_ptr_array_free(list,FALSE);
   *canonical=g_strjoinv(";",out);
   return out;
}
static bool compile(const char *keys,const char *windows,gchar ***bindings,char **normalized,GRegex **regex) {
   if (!windows || strlen(windows)>1024 || strpbrk(windows,"\r\n")) return false;
   *bindings=parse_keys(keys,normalized);
   if (!*bindings) return false;
   *regex=*windows?g_regex_new(windows,G_REGEX_OPTIMIZE,0,NULL):NULL;
   if (*windows && !*regex) { g_strfreev(*bindings); g_free(*normalized); return false; }
   return true;
}
static void info_clear(rr_hotkey_info_t *i) {
   g_free(i->id); g_free(i->label); g_free(i->keys); g_free(i->windows);
   g_free(i->default_keys); g_free(i->default_windows); g_free(i->owner);
}
static void info_free(gpointer p) { info_clear(p); g_free(p); }
static void binding_free(gpointer p) {
   binding_t *b=p; info_clear(&b->info); g_strfreev(b->bindings);
   if (b->regex) g_regex_unref(b->regex);
   g_free(b);
}
static binding_t *find(const char *id) {
   if (!registry || !id) return NULL;
   for (unsigned i=0;i<registry->len;i++) {
      binding_t *b=g_ptr_array_index(registry,i);
      if (!strcmp(b->info.id,id)) return b;
   }
   return NULL;
}
static char *db_key(const char *id) { return g_strdup_printf("hotkeys.v1.%s",id); }
static bool apply(binding_t *b,const char *keys,const char *windows,bool persist,bool reset) {
   gchar **bindings; char *normalized; GRegex *regex;
   if (!compile(keys,windows,&bindings,&normalized,&regex)) return false;
   if (persist) {
      char *key=db_key(b->info.id);
      char *value=g_strdup_printf("%s\n%s",normalized,windows);
      bool ok=reset?rrclient_database_setting_delete(key):rrclient_database_setting_set(key,value);
      g_free(key); g_free(value);
      if (!ok) { g_strfreev(bindings); g_free(normalized); if(regex)g_regex_unref(regex); return false; }
   }
   char *scope=g_strdup(windows);
   g_free(b->info.keys); g_free(b->info.windows); g_strfreev(b->bindings);
   if(b->regex)g_regex_unref(b->regex);
   b->info.keys=normalized; b->info.windows=scope; b->bindings=bindings; b->regex=regex;
   return true;
}
bool rr_hotkey_register(const char *id,const char *label,const char *keys,const char *windows,const char *owner,
                        rr_hotkey_handler_t handler,void *data) {
   if (!valid_id(id)||!label||!*label||(!handler&&(!owner||!*owner))) return false;
   g_mutex_lock(&mutex);
   if (find(id)) { g_mutex_unlock(&mutex); return false; }
   binding_t *b=g_new0(binding_t,1);
   b->info.id=g_strdup(id); b->info.label=g_strdup(label); b->info.owner=g_strdup(owner);
   b->handler=handler; b->data=data;
   if (!apply(b,keys,windows,false,false)) { binding_free(b);g_mutex_unlock(&mutex);return false; }
   b->info.default_keys=g_strdup(b->info.keys); b->info.default_windows=g_strdup(windows);
   char *key=db_key(id), *saved=rrclient_database_setting_get(key);
   if (saved) {
      char *nl=strchr(saved,'\n');
      if (nl) { *nl=0; (void)apply(b,saved,nl+1,false,false); }
   }
   g_free(saved);g_free(key);
   if (!registry) registry=g_ptr_array_new_with_free_func(binding_free);
   g_ptr_array_add(registry,b);
   g_mutex_unlock(&mutex); return true;
}
bool rr_hotkey_unregister(const char *id,const char *owner) {
   g_mutex_lock(&mutex);
   binding_t *b=find(id);
   bool ok=b && !g_strcmp0(b->info.owner,owner) && g_ptr_array_remove(registry,b);
   g_mutex_unlock(&mutex);return ok;
}
void rr_hotkey_unregister_owner(const char *owner) {
   if (!owner||!*owner) return;
   g_mutex_lock(&mutex);
   for (unsigned i=registry?registry->len:0;i>0;i--) {
      binding_t *b=g_ptr_array_index(registry,i-1);
      if (!g_strcmp0(b->info.owner,owner)) g_ptr_array_remove_index(registry,i-1);
   }
   g_mutex_unlock(&mutex);
}
bool rr_hotkey_set(const char *id,const char *keys,const char *windows) {
   g_mutex_lock(&mutex); binding_t *b=find(id);
   bool ok=b&&apply(b,keys,windows,true,false);g_mutex_unlock(&mutex);return ok;
}
bool rr_hotkey_reset(const char *id) {
   g_mutex_lock(&mutex); binding_t *b=find(id);
   bool ok=b&&apply(b,b->info.default_keys,b->info.default_windows,true,true);
   g_mutex_unlock(&mutex);return ok;
}
static bool matches(binding_t *b,const char *context,const char *alt) {
   return !b->regex||(context&&g_regex_match(b->regex,context,0,NULL))||(alt&&g_regex_match(b->regex,alt,0,NULL));
}
static bool has_key(binding_t *b,const char *seq) {
   for (unsigned i=0;b->bindings[i];i++) if (!strcmp(b->bindings[i],seq)) return true;
   return false;
}
void rr_hotkey_context(const char *context,const char *alternate) {
   g_mutex_lock(&mutex);
   if (g_strcmp0(active_context,context)) {g_free(active_context);active_context=g_strdup(context);}
   if (g_strcmp0(active_alternate,alternate)) {g_free(active_alternate);active_alternate=g_strdup(alternate);}
   g_mutex_unlock(&mutex);
}
char *rr_hotkey_active_context(void) {
   g_mutex_lock(&mutex);char *out=g_strdup(active_alternate?active_alternate:active_context?active_context:"");
   g_mutex_unlock(&mutex);return out;
}
bool rr_hotkey_dispatch(const char *seq,const char *context,const char *alternate,void *input) {
   if (!seq) return false;
   rr_hotkey_context(context,alternate);
   g_mutex_lock(&mutex);
   binding_t *selected=NULL;
   for (unsigned pass=0;pass<2&&!selected;pass++) {
      for (unsigned i=0;registry&&i<registry->len;i++) {
         binding_t *b=g_ptr_array_index(registry,i);
         if (!!b->regex != (pass==0)||!matches(b,context,alternate)||!has_key(b,seq)) continue;
         selected=b;break;
      }
   }
   if (!selected) {g_mutex_unlock(&mutex);return false;}
   rr_hotkey_handler_t handler=selected->handler;void *data=selected->data;
   char *id=g_strdup(selected->info.id),*owner=g_strdup(selected->info.owner);
   g_mutex_unlock(&mutex);
   bool handled=true;
   if (handler) handled=handler(id,input,data);
   else {
      dict *event=dict_new();
      if (event) {
         dict_add(event,"owner",owner);dict_add(event,"id",id);
         dict_add(event,"key",seq);dict_add(event,"window",alternate?alternate:context?context:"");
         event_emit_dict("hotkey.action",NULL,event);dict_free(event);
      }
   }
   g_free(id);g_free(owner);return handled;
}
GPtrArray *rr_hotkey_list(const char *context,const char *alternate) {
   GPtrArray *out=g_ptr_array_new_with_free_func(info_free);
   g_mutex_lock(&mutex);
   for (unsigned i=0;registry&&i<registry->len;i++) {
      binding_t *b=g_ptr_array_index(registry,i);
      if (context&&!matches(b,context,alternate)) continue;
      rr_hotkey_info_t *v=g_new0(rr_hotkey_info_t,1);
      v->id=g_strdup(b->info.id);v->label=g_strdup(b->info.label);
      v->keys=g_strdup(b->info.keys);v->windows=g_strdup(b->info.windows);
      v->default_keys=g_strdup(b->info.default_keys);v->default_windows=g_strdup(b->info.default_windows);
      v->owner=g_strdup(b->info.owner);
      for(unsigned j=0;j<registry->len&&!v->conflict;j++) {
         binding_t *other=g_ptr_array_index(registry,j);
         if(other==b|| (b->regex&&other->regex&&strcmp(b->info.windows,other->info.windows)))continue;
         for(unsigned k=0;b->bindings[k];k++)if(has_key(other,b->bindings[k])){v->conflict=true;break;}
      }
      g_ptr_array_add(out,v);
   }
   g_mutex_unlock(&mutex);return out;
}
