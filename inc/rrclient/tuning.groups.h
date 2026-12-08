/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RRCLIENT_TUNING_GROUPS_H
#define RRCLIENT_TUNING_GROUPS_H
#include <glib.h>
/* A group is named by UUID, not its label. Remove every membership,
 * including members whose windows are not currently instantiated.
 * The caller persists the updated keyfile as one SQLite setting. */
static inline void rr_tuning_group_delete(GKeyFile *file, const char *id) {
   if (!file || !id || !g_uuid_string_is_valid(id)) return;
   gsize count = 0;
   char **members = g_key_file_get_keys(file, "members", &count, NULL);
   for (gsize i = 0; members && i < count; i++) {
      char *group = g_key_file_get_string(file, "members", members[i], NULL);
      if (!g_strcmp0(group, id)) g_key_file_remove_key(file, "members", members[i], NULL);
      g_free(group);
   }
   g_strfreev(members);
   g_key_file_remove_group(file, id, NULL);
}
#endif
