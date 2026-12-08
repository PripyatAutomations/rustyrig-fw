/* SPDX-License-Identifier: GPL-2.0-only */
#include <librustyaxe/core.h>
#include <rrclient/ui.layout.h>
#include <glib.h>
#include <sys/stat.h>
#include <string.h>
#include <errno.h>

static GPtrArray *layout_directories(void) {
   GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);
   g_ptr_array_add(dirs, g_build_filename(g_get_user_config_dir(), "rustyrig", "scripts", "client", "ui", NULL));
   g_ptr_array_add(dirs, g_strdup("/etc/rustyrig/scripts/client/ui"));
   g_ptr_array_add(dirs, g_strdup("/usr/share/rustyrig/scripts/client/ui"));
   return dirs;
}

static gint layout_name_compare(gconstpointer a, gconstpointer b) {
   return strcmp(*(const char *const *)a, *(const char *const *)b);
}

GPtrArray *rrclient_ui_layout_discover(const char *prefix) {
   GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
   if (!prefix || !*prefix || strchr(prefix, '/') || strchr(prefix, '\\')) {
      return names;
   }
   GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
   GPtrArray *dirs = layout_directories();
   for (guint i = 0; i < dirs->len; i++) {
      GDir *dir = g_dir_open(g_ptr_array_index(dirs, i), 0, NULL);
      if (!dir) {
         continue;
      }
      const char *name;
      while ((name = g_dir_read_name(dir))) {
         if (!g_str_has_prefix(name, prefix) || !g_str_has_suffix(name, ".rrs") ||
             strlen(name) > 255 || g_hash_table_contains(seen, name)) {
            continue;
         }
         char *copy = g_strdup(name);
         g_ptr_array_add(names, copy);
         g_hash_table_add(seen, copy);
      }
      g_dir_close(dir);
   }
   g_ptr_array_unref(dirs);
   g_hash_table_unref(seen);
   g_ptr_array_sort(names, layout_name_compare);
   return names;
}

rrui_form_t *rrclient_ui_layout_load_backend(const char *file, rrui_backend_t backend, rrui_kind_t root,
   const rrclient_ui_required_t *required, size_t count, rrui_action_fn action) {
   if (!file || !*file || strchr(file, '/') || strchr(file, '\\')) {
      return NULL;
   }
   GPtrArray *dirs = layout_directories();
   char *paths[3];
   for (guint i = 0; i < dirs->len; i++) {
      paths[i] = g_build_filename(g_ptr_array_index(dirs, i), file, NULL);
   }
   g_ptr_array_unref(dirs);
   rrui_form_t *out = NULL;
   for (size_t i = 0; i < G_N_ELEMENTS(paths) && !out; i++) {
      struct stat st;
      if (stat(paths[i], &st)) {
         if (errno != ENOENT && errno != ENOTDIR) {
            Log(LOG_WARN, "ui.layout", "Cannot access %s", paths[i]);
         }
         continue;
      }
      if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 65536) {
         Log(LOG_WARN, "ui.layout", "Rejected nonregular or oversized layout %s", paths[i]);
         continue;
      }
      char *source = NULL;
      gsize length = 0;
      if (!g_file_get_contents(paths[i], &source, &length, NULL)) {
         Log(LOG_WARN, "ui.layout", "Cannot read %s", paths[i]);
         continue;
      }
      rrui_layout_t *l = rrui_layout_new(backend);
      const char *reason = "Invalid layout source";
      if (length <= 65536 && strlen(source) == length) {
         if (rrui_layout_load(l, source)) {
            const rrui_widget_t *first = rrui_layout_at(l, 0);
            bool ok = first && first->kind == root && !*first->parent && first->visible;
            reason = "Incorrect root or required widget missing, hidden or invalid";
            for (size_t j = 1; j < rrui_layout_count(l); j++) {
               if (!*rrui_layout_at(l, j)->parent) {
                  ok = false;
               }
            }
            for (size_t j = 0; j < count; j++) {
               const rrui_widget_t *w = rrui_layout_find(l, required[j].id);
               if (!w || w->kind != required[j].kind || (required[j].masked && !w->masked)) {
                  ok = false;
               }
            }
            if (ok) {
               out = rrui_form_new(l, action, NULL);
            }
         } else {
            reason = rrui_layout_error(l);
         }
      }
      if (out) {
         Log(LOG_INFO, "ui.layout", "Loaded %s", paths[i]);
      } else {
         Log(LOG_WARN, "ui.layout", "Rejected %s: %s; trying next location", paths[i], reason);
      }
      rrui_layout_free(l);
      g_free(source);
   }
   for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) {
      g_free(paths[i]);
   }
   if (!out) {
      Log(LOG_WARN, "ui.layout", "No usable layout for %s", file);
   }
   return out;
}

rrui_form_t *rrclient_ui_layout_load(const char *file, rrui_kind_t root, const rrclient_ui_required_t *required,
   size_t count, rrui_action_fn action) {
   return rrclient_ui_layout_load_backend(file, RRUI_TUI, root, required, count, action);
}
