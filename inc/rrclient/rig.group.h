// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RIG_GROUP_H
#define RRCLIENT_RIG_GROUP_H
#include <glib.h>
#include <stddef.h>
/* Visual rig-group properties are local to one server profile. The UUID
 * remains authoritative; script names are only aliases, never rig IDs. */
typedef struct {
   char uuid[64];
   char name[64];           /* [a-z_][a-z0-9_]*, unique per profile */
   char label[256];         /* free-form display title */
   char description[4096];  /* free-form displayed annotation */
} rr_rig_group_info_t;
char *rr_rig_group_normalize(const char *text);
gboolean rr_rig_group_load(const char *profile, const char *uuid,
                           rr_rig_group_info_t *out);
gboolean rr_rig_group_save(const char *profile, const rr_rig_group_info_t *info,
                           char *problem, size_t problem_size);
/* Each array element is an owned rr_rig_group_info_t*. Free with
 * g_ptr_array_unref(). Only explicitly configured groups are returned. */
GPtrArray *rr_rig_group_list(const char *profile);
#endif
