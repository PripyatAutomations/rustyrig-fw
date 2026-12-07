// SPDX-License-Identifier: GPL-2.0-only
/* Standalone in-memory settings stub tests the real rig-group model.
 * No network, rig, GTK or SQLite is needed to verify persistence semantics. */
#include <rrclient/rig.group.h>
#include <glib.h>
#include <stdbool.h>
#include <string.h>

static GHashTable *settings;
char *rrclient_database_setting_get(const char *key) {
   const char *saved=g_hash_table_lookup(settings,key);
   return saved?g_strdup(saved):NULL;
}
bool rrclient_database_setting_set(const char *key,const char *value) {
   g_hash_table_replace(settings,g_strdup(key),g_strdup(value));
   return true;
}
int main(void) {
   settings=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
   char *name=rr_rig_group_normalize("Rig 0. Main / RX!");
   g_assert_cmpstr(name,==,"rig_0_main_rx");
   g_free(name);
   name=rr_rig_group_normalize("123..A");
   g_assert_cmpstr(name,==,"rig_123_a");
   g_free(name);
   name=rr_rig_group_normalize("Hi!! ** There");
   g_assert_cmpstr(name,==,"hi_there");
   g_free(name);

   rr_rig_group_info_t item={0};
   g_strlcpy(item.uuid,"rig-uuid-one",sizeof(item.uuid));
   g_strlcpy(item.name,"rig_0_main_rx",sizeof(item.name));
   g_strlcpy(item.label,"Rig 0 · Main RX!",sizeof(item.label));
   g_strlcpy(item.description,"All characters allowed: / . + & ? :\nSecond line Ω",sizeof(item.description));
   char error[160]={0};
   g_assert_true(rr_rig_group_save("remote-server",&item,error,sizeof(error)));
   rr_rig_group_info_t loaded={0};
   g_assert_true(rr_rig_group_load("remote-server","rig-uuid-one",&loaded));
   g_assert_cmpstr(loaded.label,==,item.label);
   g_assert_cmpstr(loaded.description,==,item.description);
   g_assert_false(rr_rig_group_load("other-server","rig-uuid-one",&loaded));

   rr_rig_group_info_t collision={0};
   g_strlcpy(collision.uuid,"rig-uuid-two",sizeof(collision.uuid));
   g_strlcpy(collision.name,item.name,sizeof(collision.name));
   g_strlcpy(collision.label,"Different rig",sizeof(collision.label));
   g_assert_false(rr_rig_group_save("remote-server",&collision,error,sizeof(error)));
   g_assert_nonnull(strstr(error,"already uses"));

   g_strlcpy(collision.name,"rig_1",sizeof(collision.name));
   g_assert_true(rr_rig_group_save("remote-server",&collision,error,sizeof(error)));
   GPtrArray *groups=rr_rig_group_list("remote-server");
   g_assert_cmpuint(groups->len,==,2);
   g_ptr_array_unref(groups);
   groups=rr_rig_group_list("other-server");
   g_assert_cmpuint(groups->len,==,0);
   g_ptr_array_unref(groups);

   g_strlcpy(collision.name,"bad.name",sizeof(collision.name));
   g_assert_false(rr_rig_group_save("remote-server",&collision,error,sizeof(error)));
   g_hash_table_destroy(settings);
   return 0;
}
