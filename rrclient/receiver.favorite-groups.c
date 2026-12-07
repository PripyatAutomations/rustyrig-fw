// SPDX-License-Identifier: GPL-2.0-only
/* User-managed Favorites folders are local preferences, not directory
 * metadata, and survive every provider refresh and server disconnect. */
#include <rrclient/receiver.favorite-groups.h>
#include <glib/gstdio.h>
#include <string.h>

static char *file_path(void) {
   const char *override = g_getenv("RR_SDR_FAVORITES_PATH");
   if (override && g_path_is_absolute(override)) {
      return g_strdup(override);
   }
   return g_build_filename(g_get_user_config_dir(), "rustyrig", "sdr-favorite-groups.ini", NULL);
}
static gboolean valid_name(const char *name) {
   if (!name || !*name || strlen(name) > 80 || !g_utf8_validate(name, -1, NULL)) {
      return FALSE;
   }
   for (const char *p = name; *p; p++) {
      if ((unsigned char)*p < 32 || (unsigned char)*p == 127) {
         return FALSE;
      }
   }
   return TRUE;
}
static GKeyFile *load(void) {
   GKeyFile *key = g_key_file_new();
   char *path = file_path();
   (void)g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, NULL);
   g_free(path);
   return key;
}
static gboolean persist(GKeyFile *key) {
   char *path = file_path(), *dir = g_path_get_dirname(path);
   gboolean ok = g_mkdir_with_parents(dir, 0700) == 0;
   if (ok) {
      gsize n = 0;
      char *body = g_key_file_to_data(key, &n, NULL);
      ok = body && g_file_set_contents(path, body, (gssize)n, NULL);
      if (ok) {
         g_chmod(path, 0600);
      }
      g_free(body);
   }
   g_free(dir);
   g_free(path);
   return ok;
}
GPtrArray *rr_receiver_favorite_groups(void) {
   GKeyFile *key = load();
   GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
   gsize n = 0;
   char **values = g_key_file_get_string_list(key, "favorites", "groups", &n, NULL);
   for (gsize i = 0; values && i < n; i++) {
      if (!valid_name(values[i])) {
         continue;
      }
      gboolean exists = FALSE;
      for (guint j = 0; j < names->len; j++) {
         if (!g_strcmp0(values[i], g_ptr_array_index(names, j))) {
            exists = TRUE;
         }
      }
      if (!exists) {
         g_ptr_array_add(names, g_strdup(values[i]));
      }
   }
   g_strfreev(values);
   g_key_file_unref(key);
   return names;
}
static gboolean contains(GPtrArray *names, const char *name) {
   for (guint i = 0; i < names->len; i++) {
      if (!g_strcmp0(g_ptr_array_index(names, i), name)) {
         return TRUE;
      }
   }
   return FALSE;
}
char *rr_receiver_favorite_group_of(const char *url) {
   if (!url || !*url || strlen(url) > 2048) {
      return NULL;
   }
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
   GKeyFile *key = load();
   char *name = g_key_file_get_string(key, "members", hash, NULL);
   if (name) {
      GPtrArray *groups = rr_receiver_favorite_groups();
      if (!contains(groups, name)) {
         g_clear_pointer(&name, g_free);
      }
      g_ptr_array_unref(groups);
   }
   g_key_file_unref(key);
   g_free(hash);
   return name;
}
bool rr_receiver_favorite_group_create(const char *name) {
   if (!valid_name(name)) {
      return false;
   }
   GPtrArray *names = rr_receiver_favorite_groups();
   if (contains(names, name) || names->len >= 64) {
      g_ptr_array_unref(names);
      return false;
   }
   g_ptr_array_add(names, g_strdup(name));
   GKeyFile *key = load();
   const char **values = g_new(const char *, names->len);
   for (guint i = 0; i < names->len; i++) {
      values[i] = g_ptr_array_index(names, i);
   }
   g_key_file_set_string_list(key, "favorites", "groups", values, names->len);
   bool ok = persist(key);
   g_free(values);
   g_key_file_unref(key);
   g_ptr_array_unref(names);
   return ok;
}
bool rr_receiver_favorite_group_delete(const char *name) {
   if (!valid_name(name)) {
      return false;
   }
   GPtrArray *names = rr_receiver_favorite_groups();
   if (!contains(names, name)) {
      g_ptr_array_unref(names);
      return false;
   }
   GPtrArray *keep = g_ptr_array_new_with_free_func(g_free);
   for (guint i = 0; i < names->len; i++) {
      const char *item = g_ptr_array_index(names, i);
      if (strcmp(item, name)) {
         g_ptr_array_add(keep, g_strdup(item));
      }
   }
   GKeyFile *key = load();
   const char **values = g_new0(const char *, keep->len ? keep->len : 1);
   for (guint i = 0; i < keep->len; i++) {
      values[i] = g_ptr_array_index(keep, i);
   }
   g_key_file_set_string_list(key, "favorites", "groups", values, keep->len);
   gsize n = 0;
   char **members = g_key_file_get_keys(key, "members", &n, NULL);
   for (gsize i = 0; members && i < n; i++) {
      char *current = g_key_file_get_string(key, "members", members[i], NULL);
      if (!g_strcmp0(current, name)) {
         g_key_file_remove_key(key, "members", members[i], NULL);
      }
      g_free(current);
   }
   g_strfreev(members);
   bool ok = persist(key);
   g_free(values);
   g_key_file_unref(key);
   g_ptr_array_unref(keep);
   g_ptr_array_unref(names);
   return ok;
}
bool rr_receiver_favorite_group_rename(const char *old_name, const char *new_name) {
   if (!valid_name(old_name) || !valid_name(new_name)) {
      return false;
   }
   if (!strcmp(old_name, new_name)) {
      return true;
   }
   GPtrArray *names = rr_receiver_favorite_groups();
   if (!contains(names, old_name) || contains(names, new_name)) {
      g_ptr_array_unref(names);
      return false;
   }
   for (guint i = 0; i < names->len; i++) {
      char *old = g_ptr_array_index(names, i);
      if (!strcmp(old, old_name)) {
         g_ptr_array_index(names, i) = g_strdup(new_name);
         g_free(old);
         break;
      }
   }
   GKeyFile *key = load();
   const char **values = g_new(const char *, names->len);
   for (guint i = 0; i < names->len; i++) {
      values[i] = g_ptr_array_index(names, i);
   }
   g_key_file_set_string_list(key, "favorites", "groups", values, names->len);
   gsize count = 0;
   char **members = g_key_file_get_keys(key, "members", &count, NULL);
   for (gsize i = 0; members && i < count; i++) {
      char *current = g_key_file_get_string(key, "members", members[i], NULL);
      if (!g_strcmp0(current, old_name)) {
         g_key_file_set_string(key, "members", members[i], new_name);
      }
      g_free(current);
   }
   bool ok = persist(key);
   g_strfreev(members);
   g_free(values);
   g_key_file_unref(key);
   g_ptr_array_unref(names);
   return ok;
}
bool rr_receiver_favorite_group_assign(const char *url, const char *name) {
   if (!url || !*url || strlen(url) > 2048 || (name && *name && !valid_name(name))) {
      return false;
   }
   if (name && *name) {
      GPtrArray *names = rr_receiver_favorite_groups();
      bool exists = contains(names, name);
      g_ptr_array_unref(names);
      if (!exists) {
         return false;
      }
   }
   GKeyFile *key = load();
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
   if (name && *name) {
      g_key_file_set_string(key, "members", hash, name);
   } else {
      g_key_file_remove_key(key, "members", hash, NULL);
   }
   bool ok = persist(key);
   g_key_file_unref(key);
   g_free(hash);
   return ok;
}

/* User SDR folders live beside Favorites, but do not share its membership.
 * A station can independently belong to a Favorites group and a User SDR
 * group. Hash URL keys so arbitrary endpoint strings never become INI keys. */
GPtrArray *rr_receiver_user_groups(void) {
   GKeyFile *key = load();
   GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
   gsize n = 0;
   char **items = g_key_file_get_string_list(key, "user-sdrs", "groups", &n, NULL);
   for (gsize i = 0; items && i < n; ++i)
      if (valid_name(items[i]) && !contains(names, items[i]))
         g_ptr_array_add(names, g_strdup(items[i]));
   g_strfreev(items);
   g_key_file_unref(key);
   return names;
}
char *rr_receiver_user_group_of(const char *url) {
   if (!url || !*url || strlen(url) > 2048) return NULL;
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
   GKeyFile *key = load();
   char *name = g_key_file_get_string(key, "user-members", hash, NULL);
   GPtrArray *groups = rr_receiver_user_groups();
   if (name && !contains(groups, name)) g_clear_pointer(&name, g_free);
   g_ptr_array_unref(groups);
   g_key_file_unref(key);
   g_free(hash);
   return name;
}
bool rr_receiver_user_group_create(const char *name) {
   if (!valid_name(name)) return false;
   GPtrArray *groups = rr_receiver_user_groups();
   if (contains(groups, name) || groups->len >= 64) {
      g_ptr_array_unref(groups);
      return false;
   }
   g_ptr_array_add(groups, g_strdup(name));
   const char **names = g_new(const char *, groups->len);
   for (guint i = 0; i < groups->len; ++i) names[i] = g_ptr_array_index(groups, i);
   GKeyFile *key = load();
   g_key_file_set_string_list(key, "user-sdrs", "groups", names, groups->len);
   bool ok = persist(key);
   g_key_file_unref(key);
   g_free(names);
   g_ptr_array_unref(groups);
   return ok;
}
bool rr_receiver_user_group_delete(const char *name) {
   if (!valid_name(name)) return false;
   GPtrArray *groups = rr_receiver_user_groups();
   if (!contains(groups, name)) { g_ptr_array_unref(groups); return false; }
   GPtrArray *keep = g_ptr_array_new_with_free_func(g_free);
   for (guint i = 0; i < groups->len; ++i) {
      const char *item = g_ptr_array_index(groups, i);
      if (strcmp(item, name)) g_ptr_array_add(keep, g_strdup(item));
   }
   const char **names = g_new0(const char *, keep->len ? keep->len : 1);
   for (guint i = 0; i < keep->len; ++i) names[i] = g_ptr_array_index(keep, i);
   GKeyFile *key = load();
   g_key_file_set_string_list(key, "user-sdrs", "groups", names, keep->len);
   gsize n = 0;
   char **members = g_key_file_get_keys(key, "user-members", &n, NULL);
   for (gsize i = 0; members && i < n; ++i) {
      char *old = g_key_file_get_string(key, "user-members", members[i], NULL);
      if (!g_strcmp0(old, name)) g_key_file_remove_key(key, "user-members", members[i], NULL);
      g_free(old);
   }
   g_strfreev(members);
   bool ok = persist(key);
   g_key_file_unref(key);
   g_free(names);
   g_ptr_array_unref(keep);
   g_ptr_array_unref(groups);
   return ok;
}
bool rr_receiver_user_group_assign(const char *url, const char *name) {
   if (!url || !*url || strlen(url) > 2048 || (name && *name && !valid_name(name))) return false;
   if (name && *name) {
      GPtrArray *groups = rr_receiver_user_groups();
      bool found = contains(groups, name);
      g_ptr_array_unref(groups);
      if (!found) return false;
   }
   GKeyFile *key = load();
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
   if (name && *name) g_key_file_set_string(key, "user-members", hash, name);
   else g_key_file_remove_key(key, "user-members", hash, NULL);
   bool ok = persist(key);
   g_key_file_unref(key);
   g_free(hash);
   return ok;
}
