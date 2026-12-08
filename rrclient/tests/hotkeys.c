// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <string.h>
#include <rrclient/hotkeys.h>
#include <rrclient/database.h>
#include <librustyaxe/event-bus.h>

static GHashTable *saved;
char *rrclient_database_setting_get(const char *key) {
   return g_strdup(g_hash_table_lookup(saved,key));
}
bool rrclient_database_setting_set(const char *key,const char *value) {
   g_hash_table_replace(saved,g_strdup(key),g_strdup(value));return true;
}
bool rrclient_database_setting_delete(const char *key) {
   g_hash_table_remove(saved,key);return true;
}
static const char *last;
static bool action(const char *id,void *input,void *data) {
   (void)id;(void)input;last=data;return true;
}
int main(void) {
   saved=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
   assert(rr_hotkey_register("test.global","Global","&Z","",NULL,action,"global"));
   assert(rr_hotkey_register("test.scoped","Scoped","&Z","^main/Map$",NULL,action,"map"));
   char *key=rr_hotkey_sequence("z",false,true,false,false);
   assert(!strcmp(key,"&Z"));
   assert(rr_hotkey_dispatch(key,"main","main/Map",NULL)&&!strcmp(last,"map"));
   assert(rr_hotkey_dispatch(key,"main","main/Chat",NULL)&&!strcmp(last,"global"));
   assert(rr_hotkey_set("test.scoped","^X;F2","^main/Map$"));
   assert(!rr_hotkey_set("test.scoped","^X","["));
   assert(rr_hotkey_dispatch(key,"main","main/Map",NULL)&&!strcmp(last,"global"));
   assert(rr_hotkey_unregister("test.scoped",NULL));
   assert(rr_hotkey_register("test.scoped","Scoped","&Z","^main/Map$",NULL,action,"map"));
   assert(rr_hotkey_dispatch("^X","main","main/Map",NULL)&&!strcmp(last,"map"));
   assert(rr_hotkey_reset("test.scoped"));
   assert(rr_hotkey_dispatch(key,"main","main/Map",NULL)&&!strcmp(last,"map"));
   assert(rr_hotkey_set("test.scoped","","^main/Map$"));
   assert(rr_hotkey_dispatch(key,"main","main/Map",NULL)&&!strcmp(last,"global"));
   GPtrArray *list=rr_hotkey_list("main","main/Chat");
   assert(list->len==1);g_ptr_array_unref(list);
   assert(rr_hotkey_register("test.script","Script","F8","","owner",NULL,NULL));
   rr_hotkey_unregister_owner("owner");
   assert(!rr_hotkey_dispatch("F8","main",NULL,NULL));
   g_free(key);
   g_hash_table_unref(saved);
   return 0;
}
