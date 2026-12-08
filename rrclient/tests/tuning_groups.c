/* SPDX-License-Identifier: GPL-2.0-only */
#include <rrclient/tuning.groups.h>
#include <assert.h>
#include <string.h>
int main(void) {
   const char *a = "7b6feef1-83fa-4eb8-9473-2377923c8b7d";
   const char *b = "34c86eb9-e96f-46cf-8ed3-dc109396aac4";
   GKeyFile *file = g_key_file_new();
   g_key_file_set_string(file, a, "name", "Before");
   g_key_file_set_string(file, a, "target", "server\n#rig0\nA\n7b6feef1-83fa-4eb8-9473-2377923c8b7d");
   g_key_file_set_string(file, b, "name", "Other");
   g_key_file_set_string(file, "members", "rig-vfo-instance-1", a);
   g_key_file_set_string(file, "members", "rf-spectrum-instance-2", a);
   g_key_file_set_string(file, "members", "af-spectrum-instance-3", a);
   g_key_file_set_string(file, "members", "rig-vfo-instance-4", b);
   g_key_file_set_string(file, a, "name", "After");
   gsize size;
   char *serialized = g_key_file_to_data(file, &size, NULL);
   g_key_file_unref(file);
   file = g_key_file_new();
   assert(g_key_file_load_from_data(file, serialized, size, G_KEY_FILE_NONE, NULL));
   g_free(serialized);
   char *target = g_key_file_get_string(file, a, "target", NULL);
   assert(target && strstr(target, "#rig0\nA\n"));
   g_free(target);
   char *member = g_key_file_get_string(file, "members", "rf-spectrum-instance-2", NULL);
   assert(member && !strcmp(member, a));
   g_free(member);
   rr_tuning_group_delete(file, a);
   assert(!g_key_file_has_group(file, a));
   assert(!g_key_file_has_key(file, "members", "rig-vfo-instance-1", NULL));
   assert(!g_key_file_has_key(file, "members", "rf-spectrum-instance-2", NULL));
   assert(!g_key_file_has_key(file, "members", "af-spectrum-instance-3", NULL));
   assert(g_key_file_has_group(file, b));
   assert(g_key_file_has_key(file, "members", "rig-vfo-instance-4", NULL));
   g_key_file_unref(file);
   return 0;
}
