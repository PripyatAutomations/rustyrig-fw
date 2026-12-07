// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_RECEIVER_FAVORITE_GROUPS_H
#define RRCLIENT_RECEIVER_FAVORITE_GROUPS_H
#include <glib.h>
#include <stdbool.h>
/* Local operator organization, independent of upstream/rrserver metadata. */
GPtrArray *rr_receiver_favorite_groups(void);         /* char* names, free with g_ptr_array_unref */
char *rr_receiver_favorite_group_of(const char *url); /* caller g_free */
bool rr_receiver_favorite_group_create(const char *name);
bool rr_receiver_favorite_group_delete(const char *name);
/* Rename a group and update all existing receiver memberships atomically. */
bool rr_receiver_favorite_group_rename(const char *old_name, const char *new_name);
bool rr_receiver_favorite_group_assign(const char *url, const char *name);
/* Independent User SDR folders: only manually entered receivers are shown. */
GPtrArray *rr_receiver_user_groups(void);
char *rr_receiver_user_group_of(const char *url);
bool rr_receiver_user_group_create(const char *name);
bool rr_receiver_user_group_delete(const char *name);
bool rr_receiver_user_group_assign(const char *url, const char *name);
#endif
