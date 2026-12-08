#include <rrclient/gtk.status-log.h>
// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include "gtk.tree-style.h"
// GTK presentation only; directory fetching, validation and persistence are common.

#include <gtk/gtk.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/database.h>
#include <rrclient/map.store.h>
#include <sqlite3.h>
#include <rrclient/receiver.sources.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/receiver.failover.h>
#include <rrclient/directory.sources.edit.h>
#include <rrclient/receiver.favorite-groups.h>
#include <rrclient/local.bridge.h>
#include <rrclient/sdr.local.h>
#include <rrclient/connman.h>
#include <rrclient/cmd.h>
#include <rrclient/rooms.h>
#include <rrclient/ui.h>
#include <librrprotocol/rrprotocol.h>
#include <librustyaxe/core.h>
#include "gtk.receiver-directory.h"
#include "gtk.profile.h"
#include "gtk.directory-sources.h"
#include "gtk.chat.h"
#include "gtk.catalog.h"
#include "gtk.admin.command.h"
#include <librustyaxe/event-bus.h>

/* Special rows never enter the upstream receiver connect/failover path. */
#define DIRECTORY_CLUSTER_ROOM_INDEX (G_MAXUINT - 3)
enum {
   COL_INDEX,
   COL_NAME,
   COL_LOCATION,
   COL_COUNTRY,
   COL_CONTINENT,
   COL_USERS,
   COL_API,
   COL_STATE,
   COL_URL,
   COL_TYPE,
   COL_CONNECTED_COLOR,
   COL_GROUP,
   COL_PROFILE,
   COL_COUNT
};
/* Count visible leaf receivers at arbitrary geography depth (including
 * subdivisions), not merely the immediate children of a country. */
static gint directory_leaf_count(GtkTreeModel *model, GtkTreeIter *parent) {
   GtkTreeIter child;
   gint total = 0;
   for (gboolean valid = gtk_tree_model_iter_children(model, &child, parent); valid; valid = gtk_tree_model_iter_next(model, &child)) {
      guint index = G_MAXUINT;
      gtk_tree_model_get(model, &child, COL_INDEX, &index, -1);
      total += index == G_MAXUINT ? directory_leaf_count(model, &child) : 1;
   }
   return total;
}
/* Theme-relative alternating row backgrounds, including sorted/filtered lists. */
static void rr_list_zebra_cell(GtkTreeViewColumn *column, GtkCellRenderer *cell, GtkTreeModel *model, GtkTreeIter *iter, gpointer unused) {
   (void)unused;
   GtkWidget *view = g_object_get_data(G_OBJECT(column), "rr-zebra-view");
   GtkTreePath *path = gtk_tree_model_get_path(model, iter);
   int *index = path ? gtk_tree_path_get_indices(path) : NULL;
   /* Alternate siblings at every depth, not just top-level root rows. */
   int depth = path ? gtk_tree_path_get_depth(path) : 0;
   gboolean odd = index && depth > 0 && (index[depth - 1] & 1);
   gboolean selected = view && path && gtk_tree_selection_path_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), path);
   guint row_index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &row_index, -1);
   /* Category/folder headings have no SDR index. Keep their shading
    * independent of sibling positions and expansion/collapse state. */
   gboolean header = row_index == G_MAXUINT;
   g_object_set(cell, "weight", header ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, NULL);

   char *connected_color = NULL;
   gtk_tree_model_get(model, iter, COL_CONNECTED_COLOR, &connected_color, -1);
   gboolean connected = connected_color && !strcmp(connected_color, "connected");
   gboolean missing = connected_color && !strcmp(connected_color, "missing");
   gboolean pending = connected_color && !strcmp(connected_color, "pending");
   gboolean failed = connected_color && !strcmp(connected_color, "failed");
   g_free(connected_color);

   if ((header || connected || missing || pending || failed || odd) && !selected && view) {
      GtkStyleContext *style = gtk_widget_get_style_context(view);
      GdkRGBA base, ink, shade;
      gtk_style_context_get_background_color(style, GTK_STATE_FLAG_NORMAL, &base);
      gtk_style_context_get_color(style, GTK_STATE_FLAG_NORMAL, &ink);
      /* Headers use one stable theme-derived background, never zebra
       * striping or receiver availability colors. Selection still wins. */
      shade.red = header      ? base.red * 0.76 + ink.red * 0.24
                  : missing   ? 0.78
                  : failed    ? 0.86
                  : pending   ? 0.94
                  : connected ? base.red * 0.82 + 0.10
                              : base.red * 0.915 + ink.red * 0.085;
      shade.green = header      ? base.green * 0.76 + ink.green * 0.24
                    : missing   ? 0.39
                    : failed    ? 0.24
                    : pending   ? 0.82
                    : connected ? base.green * 0.82 + 0.18
                                : base.green * 0.915 + ink.green * 0.085;
      shade.blue = header      ? base.blue * 0.76 + ink.blue * 0.24
                   : missing   ? 0.10
                   : failed    ? 0.24
                   : pending   ? 0.26
                   : connected ? base.blue * 0.82 + 0.10
                               : base.blue * 0.915 + ink.blue * 0.085;
      shade.alpha = 1.0;
      g_object_set(cell, "cell-background-rgba", &shade, "cell-background-set", TRUE, NULL);
   } else {
      g_object_set(cell, "cell-background-set", FALSE, NULL);
   }

   /* Country totals are presentation data, not stored roster totals.
    * Count children of the filtered/sorted model so search, availability,
    * favorites and connection filters all affect the displayed number. */
   if (g_object_get_data(G_OBJECT(column), "rr-country-count")) {
      guint row = 0;
      char *kind = NULL, *label_text = NULL;
      gtk_tree_model_get(model, iter, COL_INDEX, &row, COL_GROUP, &kind, COL_LOCATION, &label_text, -1);
      if (row == G_MAXUINT && kind && (!strcmp(kind, "3") || !strcmp(kind, "4") || !strcmp(kind, "6"))) {
         gint matches = directory_leaf_count(model, iter);
         char *label = g_strdup_printf("%s (%d)", label_text ? label_text : "", matches);
         g_object_set(cell, "text", label, NULL);
         g_free(label);
      }
      g_free(kind);
      g_free(label_text);
   }
   /* Every favorite receiver is now a child of a named folder, including
    * Ungrouped. Do not fake a tree indentation with cell padding: GTK's
    * expander gutter is determined by real parentage. */
   if (g_object_get_data(G_OBJECT(column), "rr-favorites-align")) {
      g_object_set(cell, "xpad", 8, NULL);
   }
   if (path) {
      gtk_tree_path_free(path);
   }
}

extern GtkWidget *main_window, *main_notebook;
static GtkWidget *directory_page, *search_entry, *show_unavailable, *show_web_only, *connected_only, *favorites_only, *directory_tree;
static GtkWidget *directory_status, *directory_details, *refresh_button, *url_button;
static guint directory_sources_mask = RR_SDR_SOURCE_ALL;
static gboolean show_unreachable_pref;
static guint unreachable_expiry_source;
/* GTK_SELECTION_MULTIPLE does not support get_selected(); use the
 * first selected row for legacy single-target actions and preserve all
 * selected paths for explicit group/failover commands. */
static gboolean directory_primary_iter(GtkTreeModel **model, GtkTreeIter *iter) {
   if (!directory_tree) {
      return FALSE;
   }
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree));
   GList *rows = gtk_tree_selection_get_selected_rows(selection, model);
   if (!rows) {
      return FALSE;
   }
   gboolean ok = *model && gtk_tree_model_get_iter(*model, iter, (GtkTreePath *)rows->data);
   g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
   return ok;
}

typedef struct {
   char *profile, *serial, *slice, *room;
} ClusterSdrSession;
static GHashTable *cluster_sessions;
/* Catalog-verified owner UUID, keyed by connection profile and USB serial. */
static GHashTable *cluster_owners;
static GtkWidget *cluster_slice_combo, *cluster_slice_kind, *cluster_slice_frequency, *cluster_slice_mode;
static gboolean cluster_slice_prefilled;
static char *cluster_slice_profile, *cluster_slice_serial;
static void cluster_session_free(gpointer data) {
   ClusterSdrSession *s = data;
   if (!s) {
      return;
   }
   g_free(s->profile);
   g_free(s->serial);
   g_free(s->slice);
   g_free(s->room);
   g_free(s);
}
static char *cluster_session_key(const char *profile, const char *serial) {
   return g_strdup_printf("%s\x1f%s", profile ? profile : "", serial ? serial : "");
}
static ClusterSdrSession *cluster_session_find(const char *profile, const char *serial) {
   if (!cluster_sessions || !profile || !serial) {
      return NULL;
   }
   char *key = cluster_session_key(profile, serial);
   ClusterSdrSession *s = g_hash_table_lookup(cluster_sessions, key);
   g_free(key);
   return s;
}
static gboolean cluster_session_joined(const char *profile, const char *serial) {
   ClusterSdrSession *s = cluster_session_find(profile, serial);
   return s && s->room && rrclient_room_is_joined_on_server(profile, s->room) && rrclient_connection_state(profile) > 0;
}

/* Local USB discovery is intentionally *only* in gtk_local_sdr_dialog_show:
 * it checks an authenticated on-machine rrserver before invoking rrsdr --list.
 * The Directory itself never enumerates or loads RTL-SDR hardware. */
extern void gtk_local_sdr_dialog_show(void);
static GtkWidget *connect_button, *favorite_button, *cluster_tune_button;
static GtkWidget *download_status, *download_spinner;
static GtkTreeStore *directory_store;
static GtkTreeModelFilter *directory_filter;
static rr_event_token_t directory_token, show_token, connection_token, failure_token, local_vfo_token;
static char *receiver_failure;
extern bool rr_module_token_add(rr_event_token_t token);
/* GTK owns these copies. They can never be invalidated by a core refresh. */
static rr_receiver_directory_snapshot_row_t *snapshot_rows;
static receiver_directory_entry_t *snapshot_entries;
static size_t snapshot_count;
/* Cached tree topology. In-place metadata refresh is safe only while both
 * roster/group ownership and connected-row duplication are unchanged. */
static guint8 *directory_connection_layout;
/* Sorting affects receiver siblings only: special roots and continents stay pinned/alphabetical. */
static gint directory_leaf_sort_column = COL_LOCATION;
static gboolean directory_leaf_sort_descending;
static gboolean directory_restoring_expansion;
/* Auto-expand the new Ungrouped folder once; afterwards preserve an
 * operator's collapse/expand state across snapshot rebuilds. */
static gboolean directory_ungrouped_initialized;
/* Explicit bulk navigation must not invoke the one-branch accordion rule. */
static gboolean directory_bulk_expansion;
/* Stable label paths, not row numbers: refresh/sorting may rebuild the tree. */
static GHashTable *directory_bulk_roots;
static char *directory_row_key(GtkTreeModel *model, GtkTreeIter *iter) {
   GPtrArray *labels = g_ptr_array_new_with_free_func(g_free);
   GtkTreeIter current = *iter, parent;
   do {
      char *label = NULL;
      gtk_tree_model_get(model, &current, COL_LOCATION, &label, -1);
      g_ptr_array_add(labels, label ? label : g_strdup(""));
      if (!gtk_tree_model_iter_parent(model, &parent, &current)) {
         break;
      }
      current = parent;
   } while (TRUE);
   GString *key = g_string_new(NULL);
   for (gint i = (gint)labels->len - 1; i >= 0; i--) {
      if (key->len) {
         g_string_append_c(key, '\x1f');
      }
      g_string_append(key, g_ptr_array_index(labels, i));
   }
   g_ptr_array_unref(labels);
   return g_string_free(key, FALSE);
}
static gboolean directory_key_within(const char *key, const char *ancestor) {
   gsize len = strlen(ancestor);
   return !strncmp(key, ancestor, len) && (!key[len] || key[len] == '\x1f');
}
static gboolean directory_bulk_protected(const char *key) {
   if (!directory_bulk_roots || !key) {
      return FALSE;
   }
   GHashTableIter iter;
   gpointer entry;
   g_hash_table_iter_init(&iter, directory_bulk_roots);
   while (g_hash_table_iter_next(&iter, &entry, NULL)) {
      if (directory_key_within(key, entry) || directory_key_within(entry, key)) {
         return TRUE;
      }
   }
   return FALSE;
}
static void directory_bulk_forget(const char *key) {
   if (!directory_bulk_roots || !key) {
      return;
   }
   GHashTableIter iter;
   gpointer entry;
   g_hash_table_iter_init(&iter, directory_bulk_roots);
   while (g_hash_table_iter_next(&iter, &entry, NULL)) {
      if (directory_key_within(entry, key)) {
         g_hash_table_iter_remove(&iter);
      }
   }
}
static void directory_bulk_parent_closed(GtkTreeView *tree, GtkTreeIter *iter, GtkTreePath *path, gpointer unused) {
   (void)path;
   (void)unused;
   if (directory_restoring_expansion || directory_bulk_expansion) {
      return;
   }
   char *key = directory_row_key(gtk_tree_view_get_model(tree), iter);
   directory_bulk_forget(key);
   g_free(key);
}

static size_t directory_connection_layout_count;
static gboolean directory_update_rows_in_place(gboolean refilter, gboolean selected_changed);
static char snapshot_status[512], snapshot_info[1024];

static void directory_status_tooltip(GObject *object, GParamSpec *pspec, gpointer unused) {
   (void)pspec;
   (void)unused;
   /* Preserve provider/cache diagnostics on hover without repeating the
    * Kiwi mirror URL in every visible status update and INFO log. */
   const char *status = gtk_label_get_text(GTK_LABEL(object));
   char *details = snapshot_info[0] ? g_strdup_printf("%s\n%s", status, snapshot_info) : g_strdup(status);
   gtk_widget_set_tooltip_text(GTK_WIDGET(object), details);
   g_free(details);
}
static char snapshot_error[512], snapshot_source[1024];
static gboolean snapshot_busy;
/* Disable repeated manual requests before the core has acknowledged the first. */
static gboolean refresh_request_pending;
static void directory_download_wait(void);
static void directory_download_finished(void);
static guint snapshot_timeout_source;
static gboolean snapshot_pending, snapshot_dirty;
/* Optimistic visual state for disconnect requests. The transport/bridge remains authoritative, and failures restore the previous row. */
static GHashTable *disconnect_pending;
/* Only one geographic branch at each depth: opening a country closes
 * neighboring countries, opening a state closes neighboring states. Pinned
 * Connected/Favorites and the operator's manually chosen visibility remain
 * independent. */
static void directory_accordion(GtkTreeView *tree, GtkTreeIter *iter, GtkTreePath *path, gpointer unused) {
   (void)unused;
   if (directory_restoring_expansion || directory_bulk_expansion) {
      return;
   }
   GtkTreeModel *model = gtk_tree_view_get_model(tree);
   char *opened_key = directory_row_key(model, iter);
   gboolean protected = directory_bulk_protected(opened_key);
   g_free(opened_key);
   if (protected) {
      return;
   }
   char *kind = NULL;
   guint row_index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_GROUP, &kind, COL_INDEX, &row_index, -1);
   gboolean geographic = row_index == G_MAXUINT && kind && (!strcmp(kind, "3") || !strcmp(kind, "4") || !strcmp(kind, "5") || !strcmp(kind, "6"));
   g_free(kind);
   if (!geographic) {
      return;
   }
   GtkTreePath *parent = gtk_tree_path_copy(path);
   gboolean has_parent = gtk_tree_path_up(parent);
   GtkTreeIter parent_iter, sibling;
   gboolean valid = has_parent ? (gtk_tree_model_get_iter(model, &parent_iter, parent) && gtk_tree_model_iter_children(model, &sibling, &parent_iter))
                               : gtk_tree_model_get_iter_first(model, &sibling);
   for (; valid; valid = gtk_tree_model_iter_next(model, &sibling)) {
      GtkTreePath *other = gtk_tree_model_get_path(model, &sibling);
      char *other_kind = NULL;
      guint other_index = G_MAXUINT;
      gtk_tree_model_get(model, &sibling, COL_GROUP, &other_kind, COL_INDEX, &other_index, -1);
      gboolean sibling_geographic = other_index == G_MAXUINT && other_kind &&
                                    (!strcmp(other_kind, "3") || !strcmp(other_kind, "4") || !strcmp(other_kind, "5") || !strcmp(other_kind, "6"));
      if (sibling_geographic && gtk_tree_path_compare(path, other) != 0 && gtk_tree_view_row_expanded(tree, other)) {
         char *other_key = directory_row_key(model, &sibling);
         if (!directory_bulk_protected(other_key)) {
            gtk_tree_view_collapse_row(tree, other);
         }
         g_free(other_key);
      }
      g_free(other_kind);
      gtk_tree_path_free(other);
   }
   gtk_tree_path_free(parent);
}
/* Expansion keys include the full path of labels, rather than GTK's
 * transient row indices; this also handles nested state/province groups. */
static char *directory_expansion_key(const char *prefix, const char *name) {
   return prefix ? g_strdup_printf("%s\x1f%s", prefix, name ? name : "") : g_strdup(name ? name : "");
}
static void directory_expansion_walk(GtkTreeModel *model, GtkTreeIter *parent, const char *prefix, GHashTable *expanded, gboolean restore) {
   GtkTreeIter iter;
   for (gboolean valid = gtk_tree_model_iter_children(model, &iter, parent); valid; valid = gtk_tree_model_iter_next(model, &iter)) {
      char *name = NULL, *kind = NULL;
      gtk_tree_model_get(model, &iter, COL_LOCATION, &name, COL_GROUP, &kind, -1);
      /* Group membership, not its numeric kind, determines whether a row
       * can be expanded. Country headers also use kind "5", while ordinary
       * leaf receivers never have children. */
      if (gtk_tree_model_iter_has_child(model, &iter)) {
         char *key = directory_expansion_key(prefix, name);
         GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
         if (restore) {
            if (g_hash_table_contains(expanded, key)) {
               gtk_tree_view_expand_row(GTK_TREE_VIEW(directory_tree), path, FALSE);
            }
         } else if (gtk_tree_view_row_expanded(GTK_TREE_VIEW(directory_tree), path)) {
            g_hash_table_add(expanded, g_strdup(key));
         }
         if (gtk_tree_model_iter_has_child(model, &iter)) {
            directory_expansion_walk(model, &iter, key, expanded, restore);
         }
         gtk_tree_path_free(path);
         g_free(key);
      }
      g_free(kind);
      g_free(name);
   }
}
/* Find a selected receiver at any depth without forcibly opening a closed
 * geographic branch. Subdivision grouping adds a fourth tree level. */
static gboolean directory_restore_selection(GtkTreeModel *model, GtkTreeIter *parent, const char *url) {
   GtkTreeIter iter;
   for (gboolean valid = gtk_tree_model_iter_children(model, &iter, parent); valid; valid = gtk_tree_model_iter_next(model, &iter)) {
      char *candidate = NULL;
      gtk_tree_model_get(model, &iter, COL_URL, &candidate, -1);
      gboolean match = candidate && !strcmp(candidate, url);
      g_free(candidate);
      if (match) {
         GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
         gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), path);
         gtk_tree_path_free(path);
         return TRUE;
      }
      GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
      gboolean open = gtk_tree_view_row_expanded(GTK_TREE_VIEW(directory_tree), path);
      gtk_tree_path_free(path);
      if (open && directory_restore_selection(model, &iter, url)) {
         return TRUE;
      }
   }
   return FALSE;
}
static void populate(void);
/* Connected is an operator-controlled navigation section, not a view
 * whose expansion should reset whenever connection state changes. */
static void directory_connected_expansion(GtkTreeView *view, GtkTreeIter *iter, GtkTreePath *path, gpointer user) {
   (void)path;
   if (directory_restoring_expansion) {
      return;
   }
   char *kind = NULL;
   gtk_tree_model_get(gtk_tree_view_get_model(view), iter, COL_GROUP, &kind, -1);
   if (kind && !strcmp(kind, "0")) {
      rrclient_database_setting_set("receiver-directory.connected-expanded", GPOINTER_TO_INT(user) ? "1" : "0");
   }
   g_free(kind);
}

static gboolean directory_disconnecting(const char *url) {
   return url && disconnect_pending && g_hash_table_contains(disconnect_pending, url);
}

static gboolean directory_pending_local(const char *url) {
   return !directory_disconnecting(url) && rrclient_local_bridge_ui_connecting(url);
}
static gboolean directory_connected_local(const char *url) {
   return !directory_disconnecting(url) && rrclient_local_bridge_ui_connected(url);
}

static gboolean directory_connected_remote(const char *url) {
   return !directory_disconnecting(url) && rrclient_receiver_is_connected_any(url);
}

static void directory_disconnect_pending(const char *url) {
   if (!url || !*url) {
      return;
   }

   if (!disconnect_pending) {
      disconnect_pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   g_hash_table_add(disconnect_pending, g_strdup(url));

   if (directory_page && directory_store) {
      populate();
   }
}

static void directory_disconnect_clear(void) {
   if (!disconnect_pending || !g_hash_table_size(disconnect_pending)) {
      return;
   }
   g_hash_table_remove_all(disconnect_pending);

   if (directory_page && directory_store) {
      populate();
   }
}

/* Local bridge teardown is asynchronous and has no server release ACK. Retry a bounded number of times before restoring the real backend state. */
typedef struct {
   char *url;
   unsigned attempts;
} DirectoryDisconnectWatch;
static gboolean directory_disconnect_watch(gpointer user) {
   DirectoryDisconnectWatch *watch = user;

   if (!directory_disconnecting(watch->url)) {
      g_free(watch->url);
      g_free(watch);

      return G_SOURCE_REMOVE;
   }

   if (!rrclient_local_bridge_ui_connected(watch->url) || ++watch->attempts >= 20) {
      g_hash_table_remove(disconnect_pending, watch->url);

      if (directory_page && directory_store) {
         populate();
      }
      g_free(watch->url);
      g_free(watch);

      return G_SOURCE_REMOVE;
   }

   return G_SOURCE_CONTINUE;
}

static const receiver_directory_entry_t *snapshot_receiver(size_t index) {
   return index < snapshot_count ? &snapshot_entries[index] : NULL;
}

static gboolean snapshot_timeout(gpointer unused) {
   (void)unused;
   snapshot_timeout_source = 0;

   if (snapshot_pending) {
      snapshot_pending = FALSE;

      if (download_status) {
         gtk_spinner_stop(GTK_SPINNER(download_spinner));
         gtk_widget_hide(download_status);
      }

      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "SDR directory update is taking too long. Keeping the last snapshot; try Refresh later.");
      }
   }

   return G_SOURCE_REMOVE;
}

static void snapshot_request(void) {
   if (snapshot_pending) {
      snapshot_dirty = TRUE;

      return;
   } /* Coalesce rapid changes. */
   snapshot_pending = TRUE;

   if (directory_status && !snapshot_count) {
      gtk_label_set_text(GTK_LABEL(directory_status), "Loading SDR directory snapshot…");
   }

   if (snapshot_timeout_source) {
      g_source_remove(snapshot_timeout_source);
   }
   snapshot_timeout_source = g_timeout_add_seconds(5, snapshot_timeout, NULL);
   rr_event_message_t request = {.name = "client.receiver.snapshot.request"};
   event_emit_message(&request);
}

static void snapshot_received(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message->payload || message->length < sizeof(rr_receiver_directory_snapshot_header_t)) {
      return;
   }
   rr_receiver_directory_snapshot_header_t header;
   memcpy(&header, message->payload, sizeof(header));

   if (header.count > 10000 || message->length - sizeof(header) != (size_t)header.count * sizeof(rr_receiver_directory_snapshot_row_t) ||
       !memchr(header.status, 0, sizeof(header.status)) || !memchr(header.info, 0, sizeof(header.info)) || !memchr(header.error, 0, sizeof(header.error)) ||
       !memchr(header.source, 0, sizeof(header.source)) || header.busy > 1) {
      return;
   }
   rr_receiver_directory_snapshot_row_t *rows = g_memdup2((const char *)message->payload + sizeof(header), (size_t)header.count * sizeof(*rows));
   receiver_directory_entry_t *entries = g_new0(receiver_directory_entry_t, header.count);

   for (size_t i = 0; i < header.count; ++i) {
      rr_receiver_directory_snapshot_row_t *r = &rows[i];
      receiver_directory_entry_t *e = &entries[i];
#define VIEW_FIELD(name) e->name = r->name
      VIEW_FIELD(driver);
      VIEW_FIELD(catalog);
      VIEW_FIELD(url);
      VIEW_FIELD(name);
      VIEW_FIELD(description);
      VIEW_FIELD(location);
      VIEW_FIELD(country);
      VIEW_FIELD(contact);
      VIEW_FIELD(antenna);
      VIEW_FIELD(hardware);
      VIEW_FIELD(grid);
      VIEW_FIELD(profile);
      VIEW_FIELD(profile_summary);
      e->profile_count = r->profile_count;
      VIEW_FIELD(properties);
      VIEW_FIELD(local_reason);
#undef VIEW_FIELD
      /* The policy distinguishes unknown (NULL) from a reported failure. A fixed-size snapshot encodes NULL as an empty string. Restore NULL here or
       * Availability incorrectly hides most cached receivers. */
      e->local_state = r->local_state[0] ? r->local_state : NULL;
      e->users = r->users;
      e->users_max = r->users_max;
      e->ext_api = r->ext_api;
      e->offline = r->offline;
      e->flagged = r->flagged;
      e->deleted = r->deleted;
      e->favorite = r->favorite;
      e->missing_upstream = r->missing_upstream;
      e->manual = r->manual;
      e->last_seen = r->last_seen;
      e->learned_at = r->learned_at;
      e->state_updated = r->state_updated;
      e->last_connected = r->last_connected;
      e->low_hz = r->low_hz;
      e->high_hz = r->high_hz;
   }

   gboolean needs_refilter = FALSE;
   gboolean selected_changed = FALSE;
   gboolean same_layout =
      directory_store && directory_page && directory_connection_layout_count == header.count && snapshot_count == header.count && directory_connection_layout;
   for (size_t i = 0; same_layout && i < header.count; ++i) {
      if (g_strcmp0(snapshot_rows[i].url, rows[i].url) || g_strcmp0(snapshot_rows[i].country, rows[i].country)) {
         same_layout = FALSE;
      } else {
         if ((favorites_only && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(favorites_only)) && snapshot_entries[i].favorite != entries[i].favorite) ||
             (show_unavailable && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(show_unavailable)) &&
              receiver_directory_entry_listed_available(&snapshot_entries[i]) != receiver_directory_entry_listed_available(&entries[i]))) {
            needs_refilter = TRUE;
         }
         guint8 connected = (directory_connected_local(rows[i].url) ? 1 : 0) | (directory_connected_remote(rows[i].url) ? 2 : 0) |
                            (directory_pending_local(rows[i].url) ? 4 : 0);
         if (directory_connection_layout[i] != connected) {
            same_layout = FALSE;
         }
         if (snapshot_entries[i].favorite != entries[i].favorite) {
            needs_refilter = TRUE;
         }
         if (snapshot_entries[i].last_connected != entries[i].last_connected) {
            same_layout = FALSE;
         }
      }
   }
   if (same_layout) {
      GtkTreeModel *selected_model = NULL;
      GtkTreeIter selected_iter;
      if (directory_primary_iter(&selected_model, &selected_iter)) {
         guint selected_index = G_MAXUINT;
         gtk_tree_model_get(selected_model, &selected_iter, COL_INDEX, &selected_index, -1);
         if (selected_index < header.count) {
            selected_changed = memcmp(&snapshot_rows[selected_index], &rows[selected_index], sizeof(*rows)) != 0;
         }
      }
   }
   g_free(snapshot_entries);
   g_free(snapshot_rows);
   snapshot_rows = rows;
   snapshot_entries = entries;
   snapshot_count = header.count;
   g_strlcpy(snapshot_status, header.status, sizeof(snapshot_status));
   g_strlcpy(snapshot_info, header.info, sizeof(snapshot_info));
   g_strlcpy(snapshot_error, header.error, sizeof(snapshot_error));
   g_strlcpy(snapshot_source, header.source, sizeof(snapshot_source));
   snapshot_busy = header.busy != 0;
   refresh_request_pending = FALSE; /* Core processed the refresh event before this snapshot. */
   snapshot_pending = FALSE;

   if (snapshot_timeout_source) {
      g_source_remove(snapshot_timeout_source);
      snapshot_timeout_source = 0;
   }

   if (directory_page && directory_store) {
      if (!same_layout || !directory_update_rows_in_place(needs_refilter, selected_changed)) {
         populate();
      } else {
         gtk_label_set_text(GTK_LABEL(directory_status), receiver_failure ? receiver_failure : snapshot_status);
         gtk_widget_set_sensitive(refresh_button, !snapshot_busy && !refresh_request_pending);
      }
   }

   if (snapshot_busy) {
      directory_download_wait();
   } else {
      directory_download_finished();
   }

   if (snapshot_dirty) {
      snapshot_dirty = FALSE;
      snapshot_request(); /* A change arrived while the previous copy was in flight. */
   }
}

/* Normalize published subdivision abbreviations and Natural Earth names
 * to one consistent tree label. Keep the raw catalog location untouched.
 * Known aliases are matched only against explicit comma-separated fields. */
typedef struct {
   const char *code, *name;
} DirectorySubdivision;
static const DirectorySubdivision us_subdivisions[] = {{"AL", "Alabama"},        {"AK", "Alaska"},         {"AZ", "Arizona"},
                                                       {"AR", "Arkansas"},       {"CA", "California"},     {"CO", "Colorado"},
                                                       {"CT", "Connecticut"},    {"DE", "Delaware"},       {"DC", "District of Columbia"},
                                                       {"FL", "Florida"},        {"GA", "Georgia"},        {"HI", "Hawaii"},
                                                       {"ID", "Idaho"},          {"IL", "Illinois"},       {"IN", "Indiana"},
                                                       {"IA", "Iowa"},           {"KS", "Kansas"},         {"KY", "Kentucky"},
                                                       {"LA", "Louisiana"},      {"ME", "Maine"},          {"MD", "Maryland"},
                                                       {"MA", "Massachusetts"},  {"MI", "Michigan"},       {"MN", "Minnesota"},
                                                       {"MS", "Mississippi"},    {"MO", "Missouri"},       {"MT", "Montana"},
                                                       {"NE", "Nebraska"},       {"NV", "Nevada"},         {"NH", "New Hampshire"},
                                                       {"NJ", "New Jersey"},     {"NM", "New Mexico"},     {"NY", "New York"},
                                                       {"NC", "North Carolina"}, {"ND", "North Dakota"},   {"OH", "Ohio"},
                                                       {"OK", "Oklahoma"},       {"OR", "Oregon"},         {"PA", "Pennsylvania"},
                                                       {"RI", "Rhode Island"},   {"SC", "South Carolina"}, {"SD", "South Dakota"},
                                                       {"TN", "Tennessee"},      {"TX", "Texas"},          {"UT", "Utah"},
                                                       {"VT", "Vermont"},        {"VA", "Virginia"},       {"WA", "Washington"},
                                                       {"WV", "West Virginia"},  {"WI", "Wisconsin"},      {"WY", "Wyoming"},
                                                       {"PR", "Puerto Rico"},    {"GU", "Guam"},           {"VI", "U.S. Virgin Islands"}};
static const DirectorySubdivision ca_subdivisions[] = {
   {"AB", "Alberta"},     {"BC", "British Columbia"},      {"MB", "Manitoba"}, {"NB", "New Brunswick"}, {"NL", "Newfoundland and Labrador"},
   {"NS", "Nova Scotia"}, {"NT", "Northwest Territories"}, {"NU", "Nunavut"},  {"ON", "Ontario"},       {"PE", "Prince Edward Island"},
   {"QC", "Quebec"},      {"SK", "Saskatchewan"},          {"YT", "Yukon"}};
static const DirectorySubdivision au_subdivisions[] = {{"ACT", "Australian Capital Territory"},
                                                       {"NSW", "New South Wales"},
                                                       {"NT", "Northern Territory"},
                                                       {"QLD", "Queensland"},
                                                       {"SA", "South Australia"},
                                                       {"TAS", "Tasmania"},
                                                       {"VIC", "Victoria"},
                                                       {"WA", "Western Australia"}};
static const char *directory_subdivision_name(const char *country, const char *piece) {
   if (!country || !piece) {
      return NULL;
   }
   const DirectorySubdivision *items = NULL;
   guint count = 0;
   if (!g_ascii_strcasecmp(country, "United States") || !g_ascii_strcasecmp(country, "United States of America") || !g_ascii_strcasecmp(country, "USA") ||
       !g_ascii_strcasecmp(country, "US")) {
      items = us_subdivisions;
      count = G_N_ELEMENTS(us_subdivisions);
   } else if (!g_ascii_strcasecmp(country, "Canada")) {
      items = ca_subdivisions;
      count = G_N_ELEMENTS(ca_subdivisions);
   } else if (!g_ascii_strcasecmp(country, "Australia")) {
      items = au_subdivisions;
      count = G_N_ELEMENTS(au_subdivisions);
   }
   if (!items) {
      return NULL;
   }
   for (guint i = 0; i < count; i++) {
      if (!g_ascii_strcasecmp(piece, items[i].code) || !g_ascii_strcasecmp(piece, items[i].name)) {
         return items[i].name;
      }
   }
   return NULL;
}
/* Trust explicitly delimited state fields; never infer from city words. */
static char *directory_region(const char *country, const char *location) {
   if (!location || !*location) {
      return NULL;
   }
   char *clean = g_strdup(location);
   for (char *p = clean; *p; p++) {
      if (*p == ';' || *p == '|') {
         *p = ',';
      }
   }
   char **parts = g_strsplit(clean, ",", -1);
   char *region = NULL;
   /* A standalone two-letter state code is unambiguous; standalone full
    * names like Washington and New York may also refer to cities. */
   if (!parts[1]) {
      const char *piece = g_strstrip(parts[0]);
      if (strlen(piece) == 2) {
         const char *name = directory_subdivision_name(country, piece);
         if (name) {
            region = g_strdup(name);
         }
      }
   }
   for (guint i = 1; parts[i] && !region; i++) {
      const char *name = directory_subdivision_name(country, g_strstrip(parts[i]));
      if (name) {
         region = g_strdup(name);
      }
   }
   g_strfreev(parts);
   g_free(clean);
   return region;
}
static char *regional_sort_key(const char *country, const char *location) {
   char **parts = g_strsplit(location ? location : "", ",", -1);
   guint n = g_strv_length(parts);
   const char *region = NULL;
   for (guint i = 1; i < n; i++) {
      region = directory_subdivision_name(country, g_strstrip(parts[i]));
      if (region) {
         break;
      }
   }
   char *city = n ? g_utf8_casefold(g_strstrip(parts[0]), -1) : g_strdup("");
   char *key = g_strdup_printf("%s|%s", region ? region : "~~", city);
   g_free(city);
   g_strfreev(parts);
   return key;
}

/* Presentation-only country grouping: leave catalog/cached metadata intact. */
static const char *directory_canonical_country(const char *country) {
   if (!country) {
      return "Unknown";
   }
   if (!g_ascii_strcasecmp(country, "United States") || !g_ascii_strcasecmp(country, "United States of America") || !g_ascii_strcasecmp(country, "USA") ||
       !g_ascii_strcasecmp(country, "U.S.A.") || !g_ascii_strcasecmp(country, "US") || !g_ascii_strcasecmp(country, "U.S.")) {
      return "United States";
   }
   return country;
}

/* Offline-only continent lookup: no HTTP, GeoIP or server dependency.
 * Receiver catalog country labels are not always ISO codes, so recognize
 * common published names/aliases and safely group unfamiliar names as Unknown. */
static const char *directory_continent(const char *country) {
   if (!country || !*country) {
      return "Unknown";
   }
   static const struct {
      const char *name, *countries;
   } regions[] = {
      {"Africa", "|algeria|angola|benin|botswana|british indian ocean territory|burkina faso|burundi|cameroon|cape verde|cabo verde|central african "
                 "republic|chad|comoros|congo|democratic republic of the congo|dr congo|djibouti|egypt|equatorial "
                 "guinea|eritrea|eswatini|ethiopia|gabon|gambia|ghana|guinea|guinea-bissau|ivory coast|côte "
                 "d'ivoire|kenya|lesotho|liberia|libya|madagascar|malawi|mali|mauritania|mauritius|mayotte|morocco|mozambique|namibia|niger|nigeria|republic "
                 "of the congo|rwanda|réunion|reunion|saint helena|senegal|seychelles|sierra leone|somalia|south africa|south sudan|sudan|swaziland|são tomé "
                 "and príncipe|sao tome and principe|tanzania|togo|tunisia|uganda|western sahara|zambia|zimbabwe|"},
      {"Asia",
       "|afghanistan|armenia|azerbaijan|bahrain|bangladesh|bhutan|brunei|cambodia|china|east timor|timor-leste|georgia|hong "
       "kong|india|indonesia|iran|iraq|israel|japan|jordan|kazakhstan|kuwait|kyrgyzstan|laos|lebanon|macau|macao|malaysia|maldives|mongolia|myanmar|burma|"
       "nepal|north korea|oman|pakistan|palestine|philippines|qatar|saudi arabia|singapore|south korea|korea, republic of|korea, democratic people's republic "
       "of|sri lanka|syria|taiwan|tajikistan|thailand|turkey|türkiye|turkiye|turkmenistan|united arab emirates|uzbekistan|vietnam|viet nam|yemen|"},
      {"Europe", "|albania|andorra|austria|belarus|belgium|bosnia and herzegovina|bulgaria|croatia|cyprus|czech republic|czechia|denmark|estonia|faroe "
                 "islands|finland|france|germany|gibraltar|greece|guernsey|hungary|iceland|ireland|isle of "
                 "man|italy|jersey|kosovo|latvia|liechtenstein|lithuania|luxembourg|malta|moldova|monaco|montenegro|netherlands|north "
                 "macedonia|norway|poland|portugal|republic of macedonia|romania|russia|russian federation|san marino|serbia|slovakia|slovenia|spain|svalbard "
                 "and jan mayen|sweden|switzerland|ukraine|united kingdom|uk|great britain|vatican city|holy see|"},
      {"North America",
       "|anguilla|antigua and barbuda|aruba|bahamas|barbados|belize|bermuda|bonaire|canada|cayman islands|costa rica|cuba|curaçao|curacao|dominica|dominican "
       "republic|el salvador|greenland|grenada|guadeloupe|guatemala|haiti|honduras|jamaica|martinique|mexico|montserrat|nicaragua|panama|puerto rico|saint "
       "barthélemy|saint kitts and nevis|saint lucia|saint martin|saint pierre and miquelon|saint vincent and the grenadines|sint maarten|the bahamas|trinidad "
       "and tobago|turks and caicos islands|united states|united states of america|usa|us|u.s.a.|virgin islands|british virgin islands|u.s. virgin islands|"},
      {"Oceania", "|american samoa|australia|christmas island|cocos (keeling) islands|cook islands|federated states of micronesia|micronesia|fiji|french "
                  "polynesia|guam|kiribati|marshall islands|nauru|new caledonia|new zealand|niue|norfolk island|northern mariana islands|palau|papua new "
                  "guinea|pitcairn islands|samoa|solomon islands|tokelau|tonga|tuvalu|vanuatu|wallis and futuna|"},
      {"South America",
       "|argentina|bolivia|brazil|brasil|chile|colombia|ecuador|falkland islands|french guiana|guyana|paraguay|peru|south georgia|suriname|uruguay|venezuela|"},
      {"Antarctica", "|antarctica|bouvet island|french southern territories|french southern and antarctic lands|heard island and mcdonald islands|south "
                     "georgia and the south sandwich islands|"},
   };
   char *fold = g_utf8_casefold(country, -1);
   char *token = g_strdup_printf("|%s|", fold);
   const char *found = "Unknown";
   for (guint i = 0; i < G_N_ELEMENTS(regions); i++) {
      if (strstr(regions[i].countries, token)) {
         found = regions[i].name;
         break;
      }
   }
   g_free(token);
   g_free(fold);
   return found;
}

/* Opportunistic, entirely offline country recovery for missing catalog
 * metadata. A Maidenhead locator describes an AREA, not a GPS fix. Only
 * assign a country if its Natural Earth polygon encloses the entire grid
 * rectangle; border/coastal grids remain unclassified. The installed
 * optional map package supplies country polygons and may supply admin1. */
static sqlite3 *directory_geo_db;
static sqlite3_stmt *directory_geo_query;
static sqlite3 *directory_admin1_db;
static sqlite3_stmt *directory_admin1_query;
static GHashTable *directory_admin1_cache;
static gboolean directory_admin1_attempted;
static void directory_admin1_init(void) {
   if (directory_admin1_attempted) {
      return;
   }
   directory_admin1_attempted = TRUE;
   const char *override = g_getenv("RR_MAPDATA_DIR");
   char *user_dir = g_build_filename(g_get_user_data_dir(), "rustyrig", "maps", NULL);
   const char *directories[] = {override, "/usr/share/rustyrig/maps", user_dir};
   for (unsigned i = 0; i < 2; i++) {
      unsigned scale = i ? 110 : 50;
      for (unsigned j = 0; j < G_N_ELEMENTS(directories); j++) {
         if (!directories[j] || !*directories[j]) {
            continue;
         }
         char *path = g_strdup_printf("%s/%um.sqlite3", directories[j], scale);
         sqlite3 *db = NULL;
         int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
         g_free(path);
         if (rc != SQLITE_OK) {
            if (db) {
               sqlite3_close(db);
            }
            continue;
         }
         sqlite3_enable_load_extension(db, 1);
         rc = sqlite3_load_extension(db, "mod_spatialite", NULL, NULL);
         sqlite3_enable_load_extension(db, 0);
         if (rc != SQLITE_OK) {
            sqlite3_close(db);
            continue;
         }
         char *sql = g_strdup_printf("SELECT name,postal,admin FROM ne%u_admin1 WHERE "
                                     "MbrContains(geometry,MakePoint((?1+?3)/2,(?2+?4)/2,4326)) "
                                     "AND ST_Contains(geometry,MakePoint((?1+?3)/2,(?2+?4)/2,4326)) LIMIT 2",
                                     scale);
         sqlite3_stmt *q = NULL;
         rc = sqlite3_prepare_v2(db, sql, -1, &q, NULL);
         g_free(sql);
         if (rc == SQLITE_OK) {
            directory_admin1_db = db;
            directory_admin1_query = q;
            directory_admin1_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            g_free(user_dir);
            return;
         }
         sqlite3_finalize(q);
         sqlite3_close(db);
      }
   }
   g_free(user_dir);
}
/* Maidenhead locator gives an area: the center point is a best-effort
 * subdivision estimate, unlike exact full-cell containment. */
static gboolean directory_admin1_country_matches(const char *catalog, const char *polygon) {
   if (!catalog || !polygon) {
      return FALSE;
   }
   if (!g_ascii_strcasecmp(catalog, polygon)) {
      return TRUE;
   }
   const char *us[] = {"United States", "United States of America", "USA", "US", NULL};
   gboolean a = FALSE, b = FALSE;
   for (unsigned i = 0; us[i]; i++) {
      if (!g_ascii_strcasecmp(catalog, us[i])) {
         a = TRUE;
      }
      if (!g_ascii_strcasecmp(polygon, us[i])) {
         b = TRUE;
      }
   }
   if (a && b) {
      return TRUE;
   }
   return !g_ascii_strcasecmp(catalog, "Australia") && !g_ascii_strcasecmp(polygon, "Australia");
}
static const char *directory_admin1_region(const char *grid, const char *country) {
   rr_map_bounds_t bounds;
   if (!country || !grid || strlen(grid) < 4 || !rr_map_grid_bounds(grid, &bounds)) {
      return NULL;
   }
   directory_admin1_init();
   if (!directory_admin1_query) {
      return NULL;
   }
   char *key = g_strdup_printf("%s\x1f%s", grid, country);
   const char *cached = g_hash_table_lookup(directory_admin1_cache, key);
   if (cached) {
      g_free(key);
      return *cached ? cached : NULL;
   }
   sqlite3_stmt *q = directory_admin1_query;
   sqlite3_reset(q);
   sqlite3_clear_bindings(q);
   sqlite3_bind_double(q, 1, bounds.west);
   sqlite3_bind_double(q, 2, bounds.south);
   sqlite3_bind_double(q, 3, bounds.east);
   sqlite3_bind_double(q, 4, bounds.north);
   char *region = NULL;
   if (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      const char *postal = (const char *)sqlite3_column_text(q, 1);
      const char *admin = (const char *)sqlite3_column_text(q, 2);
      if (directory_admin1_country_matches(country, admin)) {
         /* Keep familiar province/state abbreviations for the existing
          * US/CA/AU tree, but spell out subdivisions elsewhere. */
         const char *normalized = directory_subdivision_name(country, postal ? postal : "");
         if (!normalized && name) {
            normalized = directory_subdivision_name(country, name);
         }
         if (normalized) {
            region = g_strdup(normalized);
         } else if (name && *name) {
            region = g_strdup(name);
         }
      }
      /* More than one containing polygon is not a reliable classification. */
      if (sqlite3_step(q) == SQLITE_ROW) {
         g_clear_pointer(&region, g_free);
      }
   }
   sqlite3_reset(q);
   g_hash_table_insert(directory_admin1_cache, key, region ? region : g_strdup(""));
   return region;
}

static GHashTable *directory_geo_cache;
static gboolean directory_geo_attempted;
static void directory_geo_init(void) {
   if (directory_geo_attempted) {
      return;
   }
   directory_geo_attempted = TRUE;
   const char *override = g_getenv("RR_MAPDATA_DIR");
   char *user_dir = g_build_filename(g_get_user_data_dir(), "rustyrig", "maps", NULL);
   const char *directories[] = {override, "/usr/share/rustyrig/maps", user_dir};
   for (unsigned i = 0; i < 2; i++) {
      unsigned scale = i ? 110 : 50;
      for (unsigned j = 0; j < G_N_ELEMENTS(directories); j++) {
         if (!directories[j] || !*directories[j]) {
            continue;
         }
         char *path = g_strdup_printf("%s/%um.sqlite3", directories[j], scale);
         sqlite3 *db = NULL;
         int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
         g_free(path);
         if (rc != SQLITE_OK) {
            if (db) {
               sqlite3_close(db);
            }
            continue;
         }
         sqlite3_enable_load_extension(db, 1);
         rc = sqlite3_load_extension(db, "mod_spatialite", NULL, NULL);
         sqlite3_enable_load_extension(db, 0);
         if (rc != SQLITE_OK) {
            sqlite3_close(db);
            continue;
         }
         char *sql = g_strdup_printf("SELECT name FROM ne%u_countries WHERE "
                                     "MbrContains(geometry,BuildMbr(?1,?2,?3,?4,4326)) "
                                     "AND ST_Contains(geometry,BuildMbr(?1,?2,?3,?4,4326)) LIMIT 2",
                                     scale);
         sqlite3_stmt *q = NULL;
         rc = sqlite3_prepare_v2(db, sql, -1, &q, NULL);
         g_free(sql);
         if (rc == SQLITE_OK) {
            directory_geo_db = db;
            directory_geo_query = q;
            directory_geo_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            g_free(user_dir);
            return;
         }
         sqlite3_finalize(q);
         sqlite3_close(db);
      }
   }
   g_free(user_dir);
}
static const char *directory_geo_country(const char *grid) {
   if (!grid || strlen(grid) < 4) {
      return NULL;
   }
   rr_map_bounds_t bounds;
   if (!rr_map_grid_bounds(grid, &bounds)) {
      return NULL;
   }
   directory_geo_init();
   if (!directory_geo_query) {
      return NULL;
   }
   char *key = g_ascii_strup(grid, -1);
   const char *cached = g_hash_table_lookup(directory_geo_cache, key);
   if (cached) {
      g_free(key);
      return *cached ? cached : NULL;
   }
   sqlite3_stmt *q = directory_geo_query;
   sqlite3_reset(q);
   sqlite3_clear_bindings(q);
   sqlite3_bind_double(q, 1, bounds.west);
   sqlite3_bind_double(q, 2, bounds.south);
   sqlite3_bind_double(q, 3, bounds.east);
   sqlite3_bind_double(q, 4, bounds.north);
   char *country = NULL;
   if (sqlite3_step(q) == SQLITE_ROW) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      if (name && *name) {
         country = g_strdup(name);
      }
      /* Ambiguous matches must stay Unknown. */
      if (sqlite3_step(q) == SQLITE_ROW) {
         g_clear_pointer(&country, g_free);
      }
   }
   sqlite3_reset(q);
   g_hash_table_insert(directory_geo_cache, key, country ? country : g_strdup(""));
   return country;
}
static void directory_geo_shutdown(void) {
   if (directory_admin1_query) {
      sqlite3_finalize(directory_admin1_query);
   }
   directory_admin1_query = NULL;
   if (directory_admin1_db) {
      sqlite3_close(directory_admin1_db);
   }
   directory_admin1_db = NULL;
   g_clear_pointer(&directory_admin1_cache, g_hash_table_unref);
   directory_admin1_attempted = FALSE;
   if (directory_geo_query) {
      sqlite3_finalize(directory_geo_query);
   }
   directory_geo_query = NULL;
   if (directory_geo_db) {
      sqlite3_close(directory_geo_db);
   }
   directory_geo_db = NULL;
   g_clear_pointer(&directory_geo_cache, g_hash_table_unref);
   directory_geo_attempted = FALSE;
}

/* Child rows are sorted within their country by location, then receiver name and URL. For US/CA/AU, keep the established state/province-first ordering; other
 * countries previously fell back to receiver name only. */
static gint country_compare(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b, gpointer unused) {
   (void)unused;
   char *ac = NULL, *bc = NULL, *al = NULL, *bl = NULL;
   char *an = NULL, *bn = NULL, *au = NULL, *bu = NULL;
   gtk_tree_model_get(model, a, COL_COUNTRY, &ac, COL_LOCATION, &al, COL_NAME, &an, COL_URL, &au, -1);
   gtk_tree_model_get(model, b, COL_COUNTRY, &bc, COL_LOCATION, &bl, COL_NAME, &bn, COL_URL, &bu, -1);
   gint result = g_utf8_collate(ac ? ac : "", bc ? bc : "");

   if (!result) {
      if (ac && (!g_ascii_strcasecmp(ac, "United States") || !g_ascii_strcasecmp(ac, "Canada") || !g_ascii_strcasecmp(ac, "Australia"))) {
         char *ak = regional_sort_key(ac, al), *bk = regional_sort_key(bc, bl);
         result = g_utf8_collate(ak, bk);
         g_free(ak);
         g_free(bk);
      } else {
         /* Unpublished locations go last, rather than before real cities. */
         bool a_missing = !al || !*al, b_missing = !bl || !*bl;

         if (a_missing != b_missing) {
            result = a_missing ? 1 : -1;
         } else {
            result = g_utf8_collate(al ? al : "", bl ? bl : "");
         }
      }
   }

   if (!result) {
      result = g_utf8_collate(an ? an : "", bn ? bn : "");
   }

   if (!result) {
      result = g_strcmp0(au, bu);
   }

   g_free(ac);
   g_free(bc);
   g_free(al);
   g_free(bl);
   g_free(an);
   g_free(bn);
   g_free(au);
   g_free(bu);

   return result;
}

/* Root order is fixed regardless of column clicks: Connected, Favorites,
 * then alphabetized continents. Countries are alphabetic within a continent.
 * Column sort applies only to receiver siblings, never to their ancestors. */
static gint group_compare(GtkTreeModel *model, GtkTreeIter *a, GtkTreeIter *b, gpointer unused) {
   (void)unused;
   guint ai = G_MAXUINT, bi = G_MAXUINT;
   char *ak = NULL, *bk = NULL, *al = NULL, *bl = NULL;
   gtk_tree_model_get(model, a, COL_INDEX, &ai, COL_GROUP, &ak, COL_LOCATION, &al, -1);
   gtk_tree_model_get(model, b, COL_INDEX, &bi, COL_GROUP, &bk, COL_LOCATION, &bl, -1);
   double ar = ak ? g_ascii_strtod(ak, NULL) : 99., br = bk ? g_ascii_strtod(bk, NULL) : 99.;
   gint result = 0;
   if (ai == G_MAXUINT && bi == G_MAXUINT) {
      result = ar != br ? (ar < br ? -1 : 1) : g_utf8_collate(al ? al : "", bl ? bl : "");
   } else if (ai != G_MAXUINT && bi != G_MAXUINT) {
      GtkTreeIter pa, pb;
      if (gtk_tree_model_iter_parent(model, &pa, a) && gtk_tree_model_iter_parent(model, &pb, b)) {
         char *ka = NULL, *kb = NULL;
         gtk_tree_model_get(model, &pa, COL_GROUP, &ka, -1);
         gtk_tree_model_get(model, &pb, COL_GROUP, &kb, -1);
         if (!g_strcmp0(ka, "1.8") && !g_strcmp0(kb, "1.8")) {
            long long ta = ai < snapshot_count ? snapshot_entries[ai].last_connected : 0, tb = bi < snapshot_count ? snapshot_entries[bi].last_connected : 0;
            result = ta == tb ? g_strcmp0(al, bl) : ta > tb ? -1 : 1;
            g_free(ka);
            g_free(kb);
            g_free(ak);
            g_free(bk);
            g_free(al);
            g_free(bl);
            return result;
         }
         g_free(ka);
         g_free(kb);
      }
      if (directory_leaf_sort_column == COL_LOCATION || directory_leaf_sort_column == COL_COUNTRY) {
         result = country_compare(model, a, b, NULL);
      } else {
         char *av = NULL, *bv = NULL;
         gtk_tree_model_get(model, a, directory_leaf_sort_column, &av, -1);
         gtk_tree_model_get(model, b, directory_leaf_sort_column, &bv, -1);
         result = g_utf8_collate(av ? av : "", bv ? bv : "");
         g_free(av);
         g_free(bv);
         if (!result) {
            result = country_compare(model, a, b, NULL);
         }
      }
      if (directory_leaf_sort_descending) {
         result = -result;
      }
   } else {
      result = ai == G_MAXUINT ? -1 : 1;
   }
   g_free(ak);
   g_free(bk);
   g_free(al);
   g_free(bl);
   return result;
}
static void directory_sort_clicked(GtkTreeViewColumn *column, gpointer sorted) {
   int field = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(column), "rr-sort-field"));
   if (directory_leaf_sort_column == field) {
      directory_leaf_sort_descending = !directory_leaf_sort_descending;
   } else {
      directory_leaf_sort_column = field;
      directory_leaf_sort_descending = FALSE;
   }
   gtk_tree_sortable_sort_column_changed(GTK_TREE_SORTABLE(sorted));
}

static const char *api_policy(const receiver_directory_entry_t *r) {
   return r->ext_api < 0 ? "Unknown policy" : r->ext_api == 0 ? "Web only" : r->users_max > r->ext_api ? "API limited" : "API allowed";
}

static const char *receiver_state(const receiver_directory_entry_t *r) {
   if (r->missing_upstream && r->favorite) {
      return "Warning: removed upstream (favorite retained)";
   }
   if (r->local_state && strcmp(r->local_state, "unknown")) {
      return r->local_state;
   }

   if (r->deleted) {
      return "Missing from directory";
   }

   return r->flagged ? "Directory flagged" : r->offline ? "Reported offline" : "Not tested";
}

static const receiver_directory_entry_t *selected_receiver(void) {
   if (!directory_tree) {
      return NULL;
   }
   GtkTreeModel *model = NULL;
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree));
   GList *paths = gtk_tree_selection_get_selected_rows(selection, &model);
   if (!paths) {
      return NULL;
   }
   GtkTreeIter iter;
   gboolean valid = model && gtk_tree_model_get_iter(model, &iter, paths->data);
   g_list_free_full(paths, (GDestroyNotify)gtk_tree_path_free);
   if (!valid) {
      return NULL;
   }
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
   return index < snapshot_count ? snapshot_receiver(index) : NULL;
}

static char *observation_time(long long stamp) {
   GDateTime *date = stamp > 0 ? g_date_time_new_from_unix_local(stamp) : NULL;
   char *text = date ? g_date_time_format(date, "%Y-%m-%d %H:%M:%S %Z") : g_strdup("Not yet observed");

   if (date) {
      g_date_time_unref(date);
   }

   return text;
}

static void selection_changed(GtkTreeSelection *selection, gpointer unused) {
   (void)selection;
   (void)unused;
   const receiver_directory_entry_t *r = selected_receiver();

   if (favorite_button) {
      gtk_widget_set_sensitive(favorite_button, r != NULL);
      gtk_button_set_label(GTK_BUTTON(favorite_button), r && r->favorite ? "Remove from favorites" : "Add to favorites");
   }
   gtk_widget_set_sensitive(url_button, r != NULL);
   gboolean cluster = FALSE, local_device = FALSE, cluster_room = FALSE;
   gboolean room_joined = FALSE;
   if (!r && directory_tree) {
      GtkTreeIter selected;
      GtkTreeModel *selected_model = NULL;
      if (directory_primary_iter(&selected_model, &selected)) {
         guint kind_index = G_MAXUINT;
         gtk_tree_model_get(selected_model, &selected, COL_INDEX, &kind_index, -1);
         cluster = kind_index == G_MAXUINT - 1;
         local_device = kind_index == G_MAXUINT - 2;
         cluster_room = kind_index == DIRECTORY_CLUSTER_ROOM_INDEX;
         if (cluster_room) {
            char *room = NULL;
            gtk_tree_model_get(selected_model, &selected, COL_URL, &room, -1);
            room_joined = room && rrclient_room_is_joined(room);
            g_free(room);
         }
      }
   }
   gboolean cluster_joined = FALSE;
   if (cluster) {
      GtkTreeIter iter;
      GtkTreeModel *model = NULL;
      if (directory_primary_iter(&model, &iter)) {
         char *profile = NULL, *serial = NULL;
         gtk_tree_model_get(model, &iter, COL_PROFILE, &profile, COL_URL, &serial, -1);
         cluster_joined = cluster_session_joined(profile, serial);
         g_free(profile);
         g_free(serial);
      }
   }
   bool pending = r && directory_disconnecting(r->url);
   bool connecting = r && !pending && rrclient_local_bridge_ui_connecting(r->url);
   bool connected = r && !pending && (directory_connected_local(r->url) || directory_connected_remote(r->url));
   gtk_button_set_label(GTK_BUTTON(connect_button), local_device   ? (rrclient_sdr_local_running() ? "Disconnect" : "Connect")
                                                    : cluster_room ? (room_joined ? "Disconnect" : "Connect")
                                                    : cluster      ? (cluster_joined ? "Disconnect" : "Connect")
                                                    : pending      ? "Disconnecting…"
                                                    : connected    ? "Disconnect"
                                                    : connecting   ? "Cancel Connection"
                                                                   : "Connect");
   gtk_widget_set_sensitive(connect_button,
                            local_device || cluster || cluster_room ||
                            (r && !pending && (connected || connecting ||
                             (!rrclient_local_bridge_ui_failed(r->url) &&
                              receiver_directory_entry_can_retry(r)))));
   gtk_widget_set_tooltip_text(connect_button, r && !g_strcmp0(r->driver, "spyserver")
                                                  ? (r->manual ? "Connect using the experimental native SpyServer IQ bridge."
                                                               : "Public listing only: this entry has no published API permission.")
                                                  : "Connect to an available supported SDR");
   if (cluster_tune_button) {
      gtk_widget_set_visible(cluster_tune_button, cluster_joined);
   }
   if (cluster_room && directory_details) {
      GtkTreeModel *model = NULL;
      GtkTreeIter item;
      if (directory_primary_iter(&model, &item)) {
         char *room = NULL, *profile = NULL;
         gtk_tree_model_get(model, &item, COL_URL, &room, COL_PROFILE, &profile, -1);
         char *info = g_strdup_printf("Cluster SDR listening room: %s\nOwning connection: %s\n"
                                      "Connect joins the existing server room for normal RX media "
                                      "subscription; it does not create an upstream receiver bridge "
                                      "or allocate another slice.",
                                      room ? room : "", profile ? profile : "");
         gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(directory_details)), info, -1);
         g_free(info);
         g_free(room);
         g_free(profile);
         return;
      }
   }

   /* Physical rrsdr devices are catalog hardware, not public Kiwi
    * endpoints. Show the identifying metadata without pretending that a
    * physical dongle is already a tunable stream. */
   if (!r) {
      GtkTreeModel *model = NULL;
      GtkTreeIter item;
      if (directory_primary_iter(&model, &item)) {
         guint index = G_MAXUINT;
         gtk_tree_model_get(model, &item, COL_INDEX, &index, -1);
         if (index == G_MAXUINT - 1) {
            char *name = NULL, *details = NULL, *serial = NULL;
            gtk_tree_model_get(model, &item, COL_NAME, &name, COL_LOCATION, &details, COL_URL, &serial, -1);
            char *info = g_strdup_printf("Cluster RTL-SDR hardware: %s\n%s\nSerial: %s\n"
                                         "Use Connect to allocate or attach to a receiver slice. "
                                         "Existing #sdr-* listening rooms appear as separate rows "
                                         "under Cluster SDRs and can be joined directly.",
                                         name ? name : "", details ? details : "", serial ? serial : "");
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(directory_details)), info, -1);
            g_free(info);
            g_free(name);
            g_free(details);
            g_free(serial);
            return;
         }
      }
   }
   GDateTime *date = r && r->state_updated > 0 ? g_date_time_new_from_unix_local(r->state_updated) : NULL;
   char *stamp = date ? g_date_time_format(date, "%Y-%m-%d %H:%M:%S %Z") : g_strdup("No local report");
   char *coverage = r && r->profile_count > 0 ? g_strdup("See separate hardware profiles below")
                    : r && r->high_hz         ? g_strdup_printf("%" G_GUINT64_FORMAT " – %" G_GUINT64_FORMAT " Hz", r->low_hz, r->high_hz)
                                              : g_strdup("Not published");
   char *allowance = r && r->ext_api >= 0 ? g_strdup_printf("%d channels", r->ext_api) : g_strdup("not published");
   char *seen = observation_time(r ? r->last_seen : 0), *learned = observation_time(r ? r->learned_at : 0);
   char *last_connected = r && r->last_connected ? observation_time(r->last_connected) : g_strdup("Never");
   const char *backend_note = r && !g_strcmp0(r->driver, "spyserver")
                                 ? (r->manual ? "Connection support: experimental native SpyServer IQ/FFT bridge (not live-verified)."
                                              : "Connection support: public metadata only. Explicitly add the endpoint to connect.")
                                 : "";
   char *text =
      r ? g_strdup_printf("%s\nURL: %s\nLocation: %s  Country: %s  Grid: %s\nContact: %s\n"
                          "Antenna: %s\nHardware / limits: %s\nUsers (published): %d / %d\nExternal API: %s (%s)\n"
                          "Coverage hint: %s\nProfiles (%d independent hardware passbands):\n%s\n"
                          "Selected profile: %s\nStatus: %s\nLocal report: %s — %s\nLast seen: %s\n"
                          "Last connected: %s\nLive metadata learned: %s\n%s\n\nPublished properties:\n%s",
                          r->name, r->url, r->location, *r->country ? r->country : "Not published", r->grid, *r->contact ? r->contact : "Not published",
                          r->antenna, r->hardware, r->users, r->users_max, api_policy(r), allowance, coverage, r->profile_count,
                          r->profile_summary ? r->profile_summary : "Not published", r->profile && *r->profile ? r->profile : "Default", receiver_state(r),
                          r->local_reason ? r->local_reason : "None", stamp, seen, last_connected, learned, backend_note, r->properties)
        : g_strdup("Select a receiver to view its published details.\nBrowsing does not contact receivers.");

   if (date) {
      g_date_time_unref(date);
   }
   g_free(stamp);
   g_free(coverage);
   g_free(allowance);
   g_free(last_connected);
   g_free(seen);
   g_free(learned);
   gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(directory_details)), text, -1);
   g_free(text);
}

static gboolean visible_receiver(GtkTreeModel *model, GtkTreeIter *iter, gpointer unused);
static void connect_clicked(GtkButton *button, gpointer save);
static void directory_failover_start(gboolean random_order, gboolean all_visible);
static void directory_failover_cancel(void);
static void random_receiver_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   directory_failover_start(TRUE, TRUE);
}
static gboolean visible_receiver(GtkTreeModel *model, GtkTreeIter *iter, gpointer unused) {
   (void)unused;
   guint index;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);

   if (index == G_MAXUINT - 2) {
      const char *query = gtk_entry_get_text(GTK_ENTRY(search_entry));
      if (!*query) {
         return TRUE;
      }
      char *name = NULL, *location = NULL;
      gtk_tree_model_get(model, iter, COL_NAME, &name, COL_LOCATION, &location, -1);
      char *haystack = g_strdup_printf("%s %s", name ? name : "", location ? location : "");
      char *fold = g_utf8_casefold(haystack, -1);
      char *needle = g_utf8_casefold(query, -1);
      gboolean match = strstr(fold, needle) != NULL;
      g_free(name);
      g_free(location);
      g_free(haystack);
      g_free(fold);
      g_free(needle);
      return match;
   }
   if (index == DIRECTORY_CLUSTER_ROOM_INDEX) {
      if (!(directory_sources_mask & RR_SDR_SOURCE_CLUSTER)) {
         return FALSE;
      }
      GtkTreeIter parent;
      gboolean in_connected = FALSE;
      if (gtk_tree_model_iter_parent(model, &parent, iter)) {
         char *group = NULL;
         gtk_tree_model_get(model, &parent, COL_GROUP, &group, -1);
         in_connected = !g_strcmp0(group, "0");
         g_free(group);
      }
      char *room = NULL, *profile = NULL, *label = NULL;
      gtk_tree_model_get(model, iter, COL_URL, &room, COL_PROFILE, &profile, COL_NAME, &label, -1);
      gboolean joined = room && rrclient_room_is_joined(room);
      gboolean visible = (!in_connected || joined) && (!connected_only || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(connected_only)) || joined);
      if (favorites_only && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(favorites_only))) {
         visible = FALSE;
      }
      if (visible && search_entry) {
         const char *query = gtk_entry_get_text(GTK_ENTRY(search_entry));
         if (query && *query) {
            char *haystack = g_strdup_printf("%s %s %s", label ? label : "", room ? room : "", profile ? profile : "");
            char *fold = g_utf8_casefold(haystack, -1);
            char *needle = g_utf8_casefold(query, -1);
            visible = strstr(fold, needle) != NULL;
            g_free(needle);
            g_free(fold);
            g_free(haystack);
         }
      }
      g_free(label);
      g_free(room);
      g_free(profile);
      return visible;
   }
   if (index == G_MAXUINT - 1) {
      if (!(directory_sources_mask & RR_SDR_SOURCE_CLUSTER)) {
         return FALSE;
      }
      const char *query = gtk_entry_get_text(GTK_ENTRY(search_entry));
      if (!*query) {
         return TRUE;
      }
      char *name = NULL, *location = NULL;
      gtk_tree_model_get(model, iter, COL_NAME, &name, COL_LOCATION, &location, -1);
      char *haystack = g_strdup_printf("%s %s", name ? name : "", location ? location : "");
      char *fold = g_utf8_casefold(haystack, -1);
      char *needle = g_utf8_casefold(query, -1);
      gboolean match = strstr(fold, needle) != NULL;
      g_free(name);
      g_free(location);
      g_free(haystack);
      g_free(fold);
      g_free(needle);
      return match;
   }
   if (index == G_MAXUINT) {
      /* Connected/Favorites are permanent navigation roots even when empty.
       * Everything else must have a visible descendant after filtering. */
      char *kind = NULL;
      gtk_tree_model_get(model, iter, COL_GROUP, &kind, -1);
      gboolean pinned = kind && (!strcmp(kind, "0") || !strcmp(kind, "1") || !strcmp(kind, "1.5") || !strcmp(kind, "1.9") || !strcmp(kind, "1.91"));
      g_free(kind);
      if (pinned) {
         return TRUE;
      }
      GtkTreeIter child;

      if (!gtk_tree_model_iter_children(model, &child, iter)) {
         return FALSE;
      }
      do {
         if (visible_receiver(model, &child, unused)) {
            return TRUE;
         }
      } while (gtk_tree_model_iter_next(model, &child));
      return FALSE;
   }
   const receiver_directory_entry_t *r = snapshot_receiver(index);

   if (!r) {
      return FALSE;
   }
   /* Connected SDRs must not disappear because a provider was disabled,
    * a stale catalog entry became unavailable, or a filter changed.
    * Connection state is authoritative for this navigation branch. */
   gboolean favorite_branch = FALSE, connected_branch = FALSE, user_branch = FALSE;
   GtkTreeIter parent;
   if (gtk_tree_model_iter_parent(model, &parent, iter)) {
      char *kind = NULL;
      gtk_tree_model_get(model, &parent, COL_GROUP, &kind, -1);
      favorite_branch = kind && (!strcmp(kind, "1") || !strcmp(kind, "1.5") || !strcmp(kind, "1.6"));
      connected_branch = kind && !strcmp(kind, "0");
      user_branch = kind && (!strcmp(kind, "1.9") || !strcmp(kind, "1.91") || !strcmp(kind, "1.92"));
      g_free(kind);
      if (favorite_branch && !r->favorite) return FALSE;
   }
   if (user_branch && !r->manual) return FALSE;
   if (!show_unreachable_pref && rrclient_local_bridge_ui_failed(r->url) &&
       !directory_connected_local(r->url) && !directory_connected_remote(r->url) &&
       !directory_pending_local(r->url)) return FALSE;
   if (connected_branch)
      return directory_connected_local(r->url) || directory_connected_remote(r->url) ||
             directory_pending_local(r->url);
   if (receiver_directory_entry_web_only(r) &&
       (!show_web_only || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(show_web_only)))) return FALSE;
   if (!user_branch && !rr_sdr_source_visible(r->driver, r->catalog, r->manual, directory_sources_mask)) return FALSE;
   if (!favorite_branch && !user_branch && !receiver_directory_entry_web_only(r) && show_unavailable &&
       !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(show_unavailable)) &&
       !(show_unreachable_pref && rrclient_local_bridge_ui_failed(r->url)) &&
       !receiver_directory_entry_listed_available(r)) return FALSE;
   if (connected_only && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(connected_only)) && !directory_connected_local(r->url) &&
       !directory_connected_remote(r->url) && !directory_pending_local(r->url)) {
      return FALSE;
   }

   if (!user_branch && favorites_only && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(favorites_only)) && !r->favorite) {
      return FALSE;
   }
   const char *query = gtk_entry_get_text(GTK_ENTRY(search_entry));

   if (!*query) {
      return TRUE;
   }
   char *needle = g_utf8_casefold(query, -1);
   char *haystack = g_strdup_printf("%s %s %s %s %s %s %s", r->name, r->location, r->country, r->url, r->grid, r->contact, r->hardware);
   char *folded = g_utf8_casefold(haystack, -1);
   bool visible = strstr(folded, needle) != NULL;
   g_free(needle);
   g_free(haystack);
   g_free(folded);

   return visible;
}

static void directory_source_editor_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   rr_gtk_directory_sources_edit(GTK_WINDOW(main_window));
   /* Source configuration changes never force network refresh. A later
    * explicit update uses newly configured URLs; current rows remain. */
   if (directory_status) {
      gtk_label_set_text(GTK_LABEL(directory_status), "Directory sources saved locally. Use Update Directory to fetch "
                                                      "new feeds, or configure the selected rrserver's source authority.");
   }
}
static void directory_source_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   guint flag = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(toggle), "source-flag"));
   if (gtk_toggle_button_get_active(toggle)) {
      directory_sources_mask |= flag;
   } else {
      directory_sources_mask &= ~flag;
   }
   rr_sdr_sources_save(directory_sources_mask);
   event_emit("client.receiver.sources.changed", NULL, NULL);
   if (directory_filter) {
      gtk_tree_model_filter_refilter(directory_filter);
   }
}

static void directory_web_only_changed(GtkToggleButton *button, gpointer unused);
static GtkWidget *directory_source_menu(void) {
   GtkWidget *button = gtk_menu_button_new();
   gtk_button_set_label(GTK_BUTTON(button), "Directories");
   gtk_widget_set_tooltip_text(button, "Choose which cached SDR directories are shown");
   GtkWidget *popover = gtk_popover_new(button);
   GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(list), 10);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroll, -1, 340);
   GtkWidget *source_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   for (guint i = 0; i < G_N_ELEMENTS(rr_sdr_source_options); i++) {
      const rr_sdr_source_option_t *source = &rr_sdr_source_options[i];
      GtkWidget *check = gtk_check_button_new_with_label(source->label);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), (directory_sources_mask & source->flag) != 0);
      g_object_set_data(G_OBJECT(check), "source-flag", GUINT_TO_POINTER(source->flag));
      g_signal_connect(check, "toggled", G_CALLBACK(directory_source_toggled), NULL);
      gtk_box_pack_start(GTK_BOX(source_list), check, FALSE, FALSE, 0);
   }
   gtk_container_add(GTK_CONTAINER(scroll), source_list);
   gtk_box_pack_start(GTK_BOX(list), scroll, TRUE, TRUE, 0);
   GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
   gtk_box_pack_start(GTK_BOX(list), separator, FALSE, FALSE, 4);
   show_web_only = gtk_check_button_new_with_label("Show Web-only");
   gtk_widget_set_tooltip_text(show_web_only,
      "Show browser-only receivers, including KiwiSDRs with external API disabled. "
      "Hidden entries remain cached and available in Favorites.");
   char *web_only_pref = rrclient_database_setting_get("receiver-directory.show-web-only");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(show_web_only), web_only_pref && !strcmp(web_only_pref, "1"));
   g_free(web_only_pref);
   g_signal_connect(show_web_only, "toggled", G_CALLBACK(directory_web_only_changed), NULL);
   gtk_box_pack_start(GTK_BOX(list), show_web_only, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(popover), list);
   gtk_widget_show_all(list);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
   return button;
}

static void directory_web_only_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   rrclient_database_setting_set("receiver-directory.show-web-only",
                                  gtk_toggle_button_get_active(button) ? "1" : "0");
   if (directory_filter) gtk_tree_model_filter_refilter(directory_filter);
}
static void filter_changed(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   gtk_tree_model_filter_refilter(directory_filter);
}

/* Only successful connections enter the persistent MRU list. */
static guint directory_recent_limit(void) {
   return (guint)CLAMP(cfg_get_int("sdr.directory.recents", 10), 0, 100);
}
static guint directory_recent_rank(size_t index) {
   if (index >= snapshot_count || snapshot_entries[index].last_connected <= 0) {
      return G_MAXUINT;
   }
   const receiver_directory_entry_t *r = &snapshot_entries[index];
   guint rank = 0;
   for (size_t j = 0; j < snapshot_count; j++) {
      const receiver_directory_entry_t *other = &snapshot_entries[j];
      if (other->last_connected > r->last_connected ||
          (other->last_connected == r->last_connected && other->last_connected > 0 && g_strcmp0(other->url, r->url) < 0)) {
         ++rank;
      }
   }
   return rank;
}
/* In-place metadata updates must traverse all levels of the tree. A
 * favorite or connected copy lives directly under its special group while
 * normal receivers live under Continent / Country. */
typedef struct {
   guint seen;
   gboolean valid;
} DirectoryUpdateWalk;
static gboolean directory_update_row(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer data) {
   (void)path;
   DirectoryUpdateWalk *walk = data;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   /* All synthetic catalog rows are refreshed by their inventory signal,
    * not by the public-receiver snapshot's in-place update pass. */
   if (index >= snapshot_count) {
      return FALSE;
   }
   const receiver_directory_entry_t *r = snapshot_receiver(index);
   if (!r) {
      walk->valid = FALSE;
      return TRUE;
   }
   walk->seen++;
   gboolean local = directory_connected_local(r->url);
   gboolean remote = directory_connected_remote(r->url);
   gboolean pending = directory_pending_local(r->url);
   gboolean failed = !local && !remote && !pending && rrclient_local_bridge_ui_failed(r->url);
   char *name = g_strdup_printf("[%s] %s", rr_sdr_platform_label(r->driver), *r->name ? r->name : r->url);
   char users[32];
   g_snprintf(users, sizeof(users), "%d / %d", r->users, r->users_max);
   const char *values[] = {name,
                           r->location,
                           r->country,
                           directory_continent(r->country),
                           users,
                           api_policy(r),
                           local                                           ? "Local"
                           : remote                                        ? "Connected (server)"
                           : rrclient_local_bridge_ui_reconnecting(r->url) ? "Pending reconnect…"
                           : rrclient_local_bridge_ui_connecting(r->url)   ? "Pending connection…"
                           : failed                                         ? "UNREACHABLE"
                                                                           : receiver_state(r),
                           r->url,
                           rr_sdr_platform_label(r->driver),
                           r->favorite && r->missing_upstream ? "missing"
                           : local || remote                  ? "connected"
                           : pending                          ? "pending"
                           : failed                           ? "failed"
                                                              : NULL};
   const gint columns[] = {COL_NAME, COL_LOCATION, COL_COUNTRY, COL_CONTINENT, COL_USERS, COL_API, COL_STATE, COL_URL, COL_TYPE, COL_CONNECTED_COLOR};
   for (guint j = 0; j < G_N_ELEMENTS(columns); ++j) {
      char *previous = NULL;
      gtk_tree_model_get(model, iter, columns[j], &previous, -1);
      if (g_strcmp0(previous, values[j])) {
         gtk_tree_store_set(directory_store, iter, columns[j], values[j], -1);
      }
      g_free(previous);
   }
   g_free(name);
   return FALSE;
}
/* Changes to favorites/marks update cells in place without collapsing
 * continents/countries or disrupting the current cursor. */
static gboolean directory_update_rows_in_place(gboolean refilter, gboolean selected_changed) {
   if (!directory_store || !directory_connection_layout || directory_connection_layout_count != snapshot_count) {
      return FALSE;
   }
   DirectoryUpdateWalk walk = {.valid = TRUE};
   gtk_tree_model_foreach(GTK_TREE_MODEL(directory_store), directory_update_row, &walk);
   guint expected = 0;
   for (size_t i = 0; i < snapshot_count; ++i) {
      expected += 1 + (directory_connection_layout[i] != 0) + (snapshot_entries[i].favorite != 0) + (directory_recent_rank(i) < directory_recent_limit());
   }
   if (!walk.valid || walk.seen != expected) {
      return FALSE;
   }
   if (refilter) {
      gtk_tree_model_filter_refilter(directory_filter);
   }
   if (selected_changed || refilter) {
      selection_changed(NULL, NULL);
   }
   return TRUE;
}
typedef struct {
   GtkTreeIter root, connected;
   GHashTable *seen;
   guint count;
} ClusterSdrBuild;
/* A server-owned SDR room is already an allocated RX stream. Expose its
 * exact server-announced room rather than trying to reconnect its hardware
 * URL or guessing a #sdr hash. The profile is the authenticated join route. */
static void directory_add_cluster_room(const char *profile, const char *room, const char *site_name, void *user) {
   ClusterSdrBuild *build = user;
   if (!profile || !*profile || !room || !g_str_has_prefix(room, "#sdr-")) {
      return;
   }
   char *key = g_strdup_printf("room:%s:%s", profile, room);
   if (g_hash_table_contains(build->seen, key)) {
      g_free(key);
      return;
   }
   g_hash_table_add(build->seen, key);
   const gboolean joined = rrclient_room_is_joined_on_server(profile, room);
   char *label = g_strdup_printf("%s · %s", site_name && *site_name ? site_name : profile, room);
   GtkTreeIter item;
   gtk_tree_store_append(directory_store, &item, &build->root);
   gtk_tree_store_set(directory_store, &item, COL_INDEX, DIRECTORY_CLUSTER_ROOM_INDEX, COL_NAME, label, COL_LOCATION, room, COL_COUNTRY, "Cluster", COL_TYPE,
                      "SDR Room", COL_URL, room, COL_PROFILE, profile, COL_STATE, joined ? "Connected" : "Available", COL_CONNECTED_COLOR,
                      joined ? "connected" : NULL, COL_GROUP, "5", -1);
   if (joined) {
      GtkTreeIter connected;
      gtk_tree_store_append(directory_store, &connected, &build->connected);
      gtk_tree_store_set(directory_store, &connected, COL_INDEX, DIRECTORY_CLUSTER_ROOM_INDEX, COL_NAME, label, COL_LOCATION, room, COL_COUNTRY, "Cluster",
                         COL_TYPE, "SDR Room", COL_URL, room, COL_PROFILE, profile, COL_STATE, "Connected", COL_CONNECTED_COLOR, "connected", COL_GROUP, "5",
                         -1);
   }
   ++build->count;
   g_free(label);
}
static void directory_add_cluster_sdr(const char *profile, const char *name, const char *serial, const char *model, const char *identity, const char *site_name,
                                      void *user) {
   ClusterSdrBuild *build = user;
   char *key = g_strdup_printf("%s:%s", identity && *identity ? identity : profile, serial);
   if (g_hash_table_contains(build->seen, key)) {
      g_free(key);
      return;
   }
   if (identity && g_uuid_string_is_valid(identity)) {
      if (!cluster_owners) {
         cluster_owners = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
      }
      char *session_key = cluster_session_key(profile, serial);
      g_hash_table_replace(cluster_owners, session_key, g_strdup(identity));
   }
   g_hash_table_add(build->seen, key);
   char *label = g_strdup_printf("%s · %s", site_name && *site_name ? site_name : profile && *profile ? profile : "rrserver", name && *name ? name : serial);
   char *details = g_strdup_printf("Serial: %s · Model: %s", serial, model ? model : "");
   GtkTreeIter iter;
   gtk_tree_store_append(directory_store, &iter, &build->root);
   gboolean joined = cluster_session_joined(profile, serial);
   gtk_tree_store_set(directory_store, &iter, COL_INDEX, G_MAXUINT - 1, COL_NAME, label, COL_LOCATION, details, COL_COUNTRY, "Cluster", COL_TYPE, "RTL-SDR",
                      COL_URL, serial, COL_PROFILE, profile, COL_STATE, joined ? "Connected to slice" : "Available for slice request", COL_GROUP, "5", -1);
   if (joined) {
      GtkTreeIter connected;
      gtk_tree_store_append(directory_store, &connected, &build->connected);
      gtk_tree_store_set(directory_store, &connected, COL_INDEX, G_MAXUINT - 1, COL_NAME, label, COL_LOCATION, details, COL_COUNTRY, "Cluster", COL_TYPE,
                         "RTL-SDR", COL_URL, serial, COL_PROFILE, profile, COL_STATE, "Connected to slice", COL_GROUP, "5", -1);
   }
   build->count++;
   g_free(label);
   g_free(details);
}
/* Rebuilding the sorted/filter tree can reset GTK's viewport during a
 * periodic refresh. Restore after its new row heights are allocated. */
typedef struct {
   GtkWidget *tree;
   double value;
} DirectoryViewportRestore;
static gboolean directory_restore_viewport_idle(gpointer ptr) {
   DirectoryViewportRestore *restore = ptr;
   if (GTK_IS_TREE_VIEW(restore->tree)) {
      GtkAdjustment *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(restore->tree));
      if (adjustment) {
         double end = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);
         gtk_adjustment_set_value(adjustment, CLAMP(restore->value, gtk_adjustment_get_lower(adjustment), MAX(gtk_adjustment_get_lower(adjustment), end)));
      }
   }
   g_object_unref(restore->tree);
   g_free(restore);
   return G_SOURCE_REMOVE;
}
static void populate(void) {
   if (!directory_page) {
      return;
   }
   gint64 started = rr_gtk_profile_enabled() ? g_get_monotonic_time() : 0;
   GtkAdjustment *scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(directory_tree));
   double scroll_position = scroll ? gtk_adjustment_get_value(scroll) : 0.;
   GtkTreeModel *old_model;
   GtkTreeIter old_iter;
   char *url = NULL;

   if (directory_primary_iter(&old_model, &old_iter)) {
      gtk_tree_model_get(old_model, &old_iter, COL_URL, &url, -1);
   }
   GtkTreeModel *previous_model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GHashTable *expanded = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   GtkTreeIter previous;
   gboolean had_groups = gtk_tree_model_get_iter_first(previous_model, &previous);
   directory_expansion_walk(previous_model, NULL, NULL, expanded, FALSE);
   /* Mutating GtkTreeStore implicitly collapses rows. That is not an
    * operator collapse and must not change Connected expansion prefs. */
   directory_restoring_expansion = TRUE;
   /* GtkTreeModelSort atop GtkTreeModelFilter cannot safely be switched to UNSORTED during a live rebuild: GTK can assert in fill_sort_data() while
    * selection/filter callbacks are running. Keep sort columns stable. */
   gtk_tree_store_clear(directory_store);
   size_t count = snapshot_count;
   g_free(directory_connection_layout);
   directory_connection_layout = g_new0(guint8, count);
   directory_connection_layout_count = count;
   GHashTable *groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   GHashTable *subdivisions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   GHashTable *continents = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   GtkTreeIter connected_group, favorite_group, ungrouped_group, user_group, user_ungrouped;
   GtkTreeIter recent_group, local_group, cluster_group;
   gtk_tree_store_append(directory_store, &connected_group, NULL);
   gtk_tree_store_set(directory_store, &connected_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Connected SDRs", COL_GROUP, "0", -1);
   gtk_tree_store_append(directory_store, &favorite_group, NULL);
   gtk_tree_store_set(directory_store, &favorite_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Favorites", COL_GROUP, "1", -1);
   gtk_tree_store_append(directory_store, &user_group, NULL);
   gtk_tree_store_set(directory_store, &user_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "User SDRs", COL_GROUP, "1.9", -1);
   GPtrArray *custom_user_groups = rr_receiver_user_groups();
   GHashTable *user_nodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   for (guint g = 0; g < custom_user_groups->len; ++g) {
      const char *name = g_ptr_array_index(custom_user_groups, g);
      GtkTreeIter *node = g_new0(GtkTreeIter, 1);
      gtk_tree_store_append(directory_store, node, &user_group);
      gtk_tree_store_set(directory_store, node, COL_INDEX, G_MAXUINT, COL_LOCATION, name, COL_GROUP, "1.91", -1);
      g_hash_table_insert(user_nodes, g_strdup(name), node);
   }
   gtk_tree_store_append(directory_store, &user_ungrouped, &user_group);
   gtk_tree_store_set(directory_store, &user_ungrouped, COL_INDEX, G_MAXUINT, COL_LOCATION, "Ungrouped", COL_GROUP, "1.92", -1);
   GPtrArray *custom_favorite_groups = rr_receiver_favorite_groups();
   GHashTable *favorite_group_nodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   for (guint g = 0; g < custom_favorite_groups->len; g++) {
      const char *name = g_ptr_array_index(custom_favorite_groups, g);
      GtkTreeIter *node = g_new0(GtkTreeIter, 1);
      gtk_tree_store_append(directory_store, node, &favorite_group);
      gtk_tree_store_set(directory_store, node, COL_INDEX, G_MAXUINT, COL_LOCATION, name, COL_GROUP, "1.5", -1);
      g_hash_table_insert(favorite_group_nodes, g_strdup(name), node);
   }
   /* Actual tree folder, not an alignment workaround. Create it in the
    * presentation only if at least one favorite has no matching group. */
   gboolean has_ungrouped = FALSE;
   for (size_t i = 0; i < count && !has_ungrouped; i++) {
      const receiver_directory_entry_t *entry = snapshot_receiver(i);
      if (!entry || !entry->favorite) {
         continue;
      }
      char *folder = rr_receiver_favorite_group_of(entry->url);
      has_ungrouped = !folder || !g_hash_table_contains(favorite_group_nodes, folder);
      g_free(folder);
   }
   if (has_ungrouped) {
      gtk_tree_store_append(directory_store, &ungrouped_group, &favorite_group);
      gtk_tree_store_set(directory_store, &ungrouped_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Ungrouped", COL_GROUP, "1.6", -1);
   }
   gtk_tree_store_append(directory_store, &recent_group, NULL);
   gtk_tree_store_set(directory_store, &recent_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Recent SDRs", COL_GROUP, "1.8", -1);
   /* USB inventory is local discovery only; it never steals the owner
    * from rrserver. Empty Local and Cluster groups are hidden. */
   gtk_tree_store_append(directory_store, &local_group, NULL);
   gtk_tree_store_set(directory_store, &local_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Local SDRs", COL_GROUP, "2", -1);
   /* Show a local client SDR only while it actually owns a worker.
    * Discovery/listing happens exclusively from the Local SDR button. */
   if (rrclient_sdr_local_running()) {
      const char *serial = rrclient_sdr_local_serial();
      GtkTreeIter item;
      gtk_tree_store_append(directory_store, &item, &local_group);
      gtk_tree_store_set(directory_store, &item, COL_INDEX, G_MAXUINT - 2, COL_NAME, serial, COL_LOCATION, "Client-owned RTL-SDR", COL_COUNTRY, "Local",
                         COL_TYPE, "RTL-SDR", COL_URL, serial, COL_STATE, "Connected locally", COL_GROUP, "5", -1);
   }
   /* Do not retain owner UUIDs from a removed USB device or an offline
    * server: every action must be backed by the current signed inventory. */
   if (cluster_owners) {
      g_hash_table_remove_all(cluster_owners);
   }
   /* Cluster hardware comes from authenticated resource inventory, including
    * the directly connected rrserver and linked nodes. */
   gtk_tree_store_append(directory_store, &cluster_group, NULL);
   gtk_tree_store_set(directory_store, &cluster_group, COL_INDEX, G_MAXUINT, COL_LOCATION, "Cluster SDRs", COL_GROUP, "3", -1);
   ClusterSdrBuild hardware = {.root = cluster_group, .connected = connected_group, .seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL)};
   /* First-class room rows are directly joinable using Resource Explorer's
    * authenticated room path. Hardware rows remain available for requesting
    * a new or shared slice when there is no room to join. */
   gtk_resources_foreach_sdr_room(directory_add_cluster_room, &hardware);
   gtk_resources_foreach_sdr_device(directory_add_cluster_sdr, &hardware);
   g_hash_table_destroy(hardware.seen);
   for (size_t i = 0; i < count; i++) {
      const receiver_directory_entry_t *r = snapshot_receiver(i);

      if (!r) {
         continue;
      }
      const char *country = r->country && *r->country ? r->country : "Unknown";
      if (!r->country || !*r->country || !g_ascii_strcasecmp(r->country, "Unknown") || !g_ascii_strcasecmp(r->country, "Not published")) {
         const char *geo = directory_geo_country(r->grid);
         if (geo && *geo) {
            country = geo;
         }
      }
      country = directory_canonical_country(country);
      const char *continent = directory_continent(country);
      GtkTreeIter *continent_iter = g_hash_table_lookup(continents, continent);
      if (!continent_iter) {
         continent_iter = g_new0(GtkTreeIter, 1);
         gtk_tree_store_append(directory_store, continent_iter, NULL);
         gtk_tree_store_set(directory_store, continent_iter, COL_INDEX, G_MAXUINT, COL_LOCATION, continent, COL_CONTINENT, continent, COL_GROUP, "4", -1);
         g_hash_table_insert(continents, g_strdup(continent), continent_iter);
      }
      /* An unknown country within the Unknown continent is the same
       * classification: don't display a redundant Unknown → Unknown row. */
      gboolean direct_unknown = !strcmp(continent, "Unknown") && !strcmp(country, "Unknown");
      GtkTreeIter *parent = continent_iter;
      if (!direct_unknown) {
         char *group_key = g_strdup_printf("%s\x1f%s", continent, country);
         parent = g_hash_table_lookup(groups, group_key);
         if (!parent) {
            parent = g_new0(GtkTreeIter, 1);
            gtk_tree_store_append(directory_store, parent, continent_iter);
            gtk_tree_store_set(directory_store, parent, COL_INDEX, G_MAXUINT, COL_LOCATION, country, COL_COUNTRY, country, COL_CONTINENT, continent, COL_GROUP,
                               "5", -1);
            g_hash_table_insert(groups, group_key, parent);
         } else {
            g_free(group_key);
         }
      }
      char *region = directory_region(country, r->location);
      if (!region && !direct_unknown) {
         const char *mapped = directory_admin1_region(r->grid, country);
         if (mapped) {
            region = g_strdup(mapped);
         }
      }
      /* Unknown states stay visible together instead of as loose US leaves. */
      if (!region && (!g_ascii_strcasecmp(country, "United States") || !g_ascii_strcasecmp(country, "Canada") || !g_ascii_strcasecmp(country, "Australia"))) {
         region = g_strdup("State / province unknown");
      }
      if (region && !direct_unknown) {
         char *key = g_strdup_printf("%s\x1f%s\x1f%s", continent, country, region);
         GtkTreeIter *sub = g_hash_table_lookup(subdivisions, key);
         if (!sub) {
            sub = g_new0(GtkTreeIter, 1);
            gtk_tree_store_append(directory_store, sub, parent);
            gtk_tree_store_set(directory_store, sub, COL_INDEX, G_MAXUINT, COL_LOCATION, region, COL_COUNTRY, country, COL_CONTINENT, continent, COL_GROUP, "6",
                               -1);
            g_hash_table_insert(subdivisions, key, sub);
         } else {
            g_free(key);
         }
         parent = sub;
      }
      g_free(region);
      bool local = directory_connected_local(r->url);
      bool remote = directory_connected_remote(r->url);
      bool pending = directory_pending_local(r->url);
      bool failed = !local && !remote && !pending && rrclient_local_bridge_ui_failed(r->url);
      directory_connection_layout[i] = (local ? 1 : 0) | (remote ? 2 : 0) | (pending ? 4 : 0);
      char users[32];
      g_snprintf(users, sizeof(users), "%d / %d", r->users, r->users_max);
      char *display_name = g_strdup_printf("[%s] %s", rr_sdr_platform_label(r->driver), *r->name ? r->name : r->url);

      /* The same favorite may be filed into a user-created folder.
       * Public catalog updates never modify this local membership. */
      GtkTreeIter *favorite_parent = has_ungrouped ? &ungrouped_group : &favorite_group;
      if (r->favorite) {
         char *folder = rr_receiver_favorite_group_of(r->url);
         GtkTreeIter *custom = folder ? g_hash_table_lookup(favorite_group_nodes, folder) : NULL;
         if (custom) {
            favorite_parent = custom;
         }
         g_free(folder);
      }
      char *user_folder = r->manual ? rr_receiver_user_group_of(r->url) : NULL;
      GtkTreeIter *user_parent = user_folder ? g_hash_table_lookup(user_nodes, user_folder) : NULL;
      if (!user_parent) user_parent = &user_ungrouped;
      for (unsigned copy = 0; copy < 5; copy++) {
         if ((copy == 0 && !r->favorite) || (copy == 1 && !(local || remote || pending)) ||
             (copy == 2 && directory_recent_rank(i) >= directory_recent_limit()) ||
             (copy == 3 && !r->manual) || (copy == 4 && r->manual)) {
            continue;
         }
         GtkTreeIter iter;
         GtkTreeIter *group = copy == 0 ? favorite_parent : copy == 1 ? &connected_group :
            copy == 2 ? &recent_group : copy == 3 ? user_parent : parent;
         gtk_tree_store_append(directory_store, &iter, group);
         gtk_tree_store_set(directory_store, &iter, COL_INDEX, (guint)i, COL_NAME, display_name, COL_LOCATION, r->location, COL_COUNTRY, country, COL_USERS,
                            users, COL_API, api_policy(r), COL_STATE,
                            local                                           ? "Local"
                            : remote                                        ? "Connected (server)"
                            : rrclient_local_bridge_ui_reconnecting(r->url) ? "Pending reconnect…"
                            : rrclient_local_bridge_ui_connecting(r->url)   ? "Pending connection…"
                            : failed                                         ? "UNREACHABLE"
                                                                            : receiver_state(r),
                            COL_CONNECTED_COLOR,
                            r->favorite && r->missing_upstream ? "missing"
                                                               : (local || remote ? "connected"
                                                                  : pending       ? "pending"
                                                                  : failed        ? "failed"
                                                                                  : NULL),
                            COL_URL, r->url, COL_CONTINENT, continent, COL_TYPE, rr_sdr_platform_label(r->driver), COL_GROUP, "5", -1);
      }
      g_free(user_folder);
      g_free(display_name);
   }

   g_hash_table_destroy(groups);
   g_hash_table_destroy(subdivisions);
   g_hash_table_destroy(continents);
   g_hash_table_destroy(favorite_group_nodes);
   g_ptr_array_unref(custom_favorite_groups);
   g_hash_table_destroy(user_nodes);
   g_ptr_array_unref(custom_user_groups);
   /* Restore special groups and any explicitly expanded continents/countries.
    * Opening the directory does not expand geographic groups automatically. */
   GtkTreeModel *view = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   char *connected_preference = rrclient_database_setting_get("receiver-directory.connected-expanded");
   gboolean connected_open = connected_preference ? strcmp(connected_preference, "0") != 0 : !had_groups;
   g_free(connected_preference);
   /* Replay every saved geographic depth; Connected is special because its
    * state is persisted independently, including across restarts. */
   directory_expansion_walk(view, NULL, NULL, expanded, TRUE);
   /* The first creation of Ungrouped should reveal its contents without
    * overriding later manual collapses on every periodic refresh. */
   if (has_ungrouped && !directory_ungrouped_initialized) {
      GtkTreePath *ungrouped_path = gtk_tree_model_get_path(GTK_TREE_MODEL(directory_store), &ungrouped_group);
      GtkTreePath *filtered_path = gtk_tree_model_filter_convert_child_path_to_path(directory_filter, ungrouped_path);
      if (filtered_path) {
         GtkTreePath *sorted_path = gtk_tree_model_sort_convert_child_path_to_path(GTK_TREE_MODEL_SORT(view), filtered_path);
         if (sorted_path) {
            gtk_tree_view_expand_to_path(GTK_TREE_VIEW(directory_tree), sorted_path);
            gtk_tree_path_free(sorted_path);
            directory_ungrouped_initialized = TRUE;
         }
         gtk_tree_path_free(filtered_path);
      }
      gtk_tree_path_free(ungrouped_path);
   }
   GtkTreeIter top;
   for (gboolean valid = gtk_tree_model_get_iter_first(view, &top); valid; valid = gtk_tree_model_iter_next(view, &top)) {
      char *name = NULL;
      gtk_tree_model_get(view, &top, COL_LOCATION, &name, -1);
      if (name && ((!strcmp(name, "Connected SDRs") && connected_open) || (!had_groups && (!strcmp(name, "Favorites") || !strcmp(name, "Recent SDRs") || !strcmp(name, "User SDRs"))))) {
         GtkTreePath *path = gtk_tree_model_get_path(view, &top);
         gtk_tree_view_expand_row(GTK_TREE_VIEW(directory_tree), path, FALSE);
         gtk_tree_path_free(path);
      } else if (name && !strcmp(name, "Connected SDRs")) {
         GtkTreePath *path = gtk_tree_model_get_path(view, &top);
         gtk_tree_view_collapse_row(GTK_TREE_VIEW(directory_tree), path);
         gtk_tree_path_free(path);
      }
      g_free(name);
   }
   directory_restoring_expansion = FALSE;
   g_hash_table_destroy(expanded);

   gtk_label_set_text(GTK_LABEL(directory_status), receiver_failure ? receiver_failure : snapshot_status);
   gtk_widget_set_sensitive(refresh_button, !snapshot_busy && !refresh_request_pending);
   /* Restore selected SDR through country/state/province descendants. */
   if (url) {
      directory_restore_selection(view, NULL, url);
   }

   g_free(url);
   selection_changed(NULL, NULL);
   if (scroll) {
      DirectoryViewportRestore *restore = g_new0(DirectoryViewportRestore, 1);
      restore->tree = g_object_ref(directory_tree);
      restore->value = scroll_position;
      g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, directory_restore_viewport_idle, restore, NULL);
   }
   if (started) {
      rr_gtk_profile_slow("sdr-directory.populate", started);
   }
}

/* Inline, nonmodal loading state: users can see the tab immediately. */
static void directory_download_wait(void) {
   if (!directory_page || !download_status) {
      return;
   }
   bool busy = snapshot_busy;
   gtk_widget_set_visible(download_status, busy);

   if (!busy) {
      return;
   }
   char *message = g_strdup(snapshot_status[0] ? snapshot_status : "Fetching SDR directory…");
   GtkWidget *label = g_object_get_data(G_OBJECT(download_status), "download-label");
   gtk_label_set_text(GTK_LABEL(label), message);
   gtk_spinner_start(GTK_SPINNER(download_spinner));
   g_free(message);
}

static void directory_download_finished(void) {
   if (!directory_page || snapshot_busy) {
      return;
   }

   if (download_status) {
      gtk_spinner_stop(GTK_SPINNER(download_spinner));
      gtk_widget_hide(download_status);
   }
   const char *reason = snapshot_error;

   if (reason && *reason) {
      char *message = g_strdup_printf("Directory refresh failed: %s. Cached receivers remain available.", reason);
      gtk_label_set_text(GTK_LABEL(directory_status), message);
      g_free(message);
   }
}

static gboolean directory_start_refresh(gpointer force_request) {
   char force = GPOINTER_TO_INT(force_request) != 0;
   rr_event_message_t request = {.name = "client.receiver.refresh.request", .payload = &force, .length = 1};
   event_emit_message(&request);
   snapshot_request();

   return G_SOURCE_REMOVE;
}

static void directory_refresh_with_wait(gboolean force) {
   if (force && (refresh_request_pending || snapshot_busy)) {
      return;
   }
   if (force) {
      refresh_request_pending = TRUE;
      if (refresh_button) {
         gtk_widget_set_sensitive(refresh_button, FALSE);
         gtk_widget_set_tooltip_text(refresh_button, "Directory update in progress; button becomes available when finished");
      }
   }
   g_clear_pointer(&receiver_failure, g_free);

   /* Only show the download spinner once the cache policy actually starts an HTTP request. Reopening a cached directory must not impersonate a network
    * download. Yield once so the tab can paint before refresh. */
   if (download_status) {
      gtk_spinner_stop(GTK_SPINNER(download_spinner));
      gtk_widget_hide(download_status);
   }
   g_idle_add(directory_start_refresh, GINT_TO_POINTER(force));
}

static void directory_changed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   snapshot_request();
}
/* Unlike receiver metadata changes, resource catalog changes alter the
 * Cluster SDRs topology even if the public receiver snapshot is identical. */
static void directory_catalog_changed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   if (!directory_page) {
      return;
   }
   directory_connection_layout_count = 0;
   snapshot_request();
}

static void refresh_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   /* Public/catalog Refresh must not enumerate local USB dongles.
    * Local discovery occurs only from the Local SDR button/dialog. */
   /* Do not enumerate local USB from a directory refresh. */
   directory_connection_layout_count = 0;
   gtk_resources_ensure_sdr_inventory();
   /* The explicit button bypasses the disk deadline. Passive periodic checks
    * are the only HTTP traffic limited to once per provider per 24 hours. */
   directory_refresh_with_wait(TRUE);
}

typedef struct {
   char action; /* I import, F favorite, S mark */
   char value[1024], state[128];
   char favorite;
} ReceiverDirectoryMutation;

static void directory_mutate(char action, const char *value, const char *state, bool favorite) {
   ReceiverDirectoryMutation req = {0};

   if (!value || strlen(value) >= sizeof(req.value) || (state && strlen(state) >= sizeof(req.state))) {
      return;
   }
   req.action = action;
   g_strlcpy(req.value, value, sizeof(req.value));

   if (state) {
      g_strlcpy(req.state, state, sizeof(req.state));
   }
   req.favorite =
      (action == 'E' || action == 'J') ? (favorite ? RR_SETTINGS_FAVORITES | RR_SETTINGS_FAVORITE_GROUPS : RR_SETTINGS_FAVORITES) : (favorite ? 1 : 0);
   rr_event_message_t event = {.name = "client.receiver.directory.mutate", .payload = &req, .length = sizeof(req)};
   event_emit_message(&event);
}

static void favorites_transfer_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   enum { FAVORITES_EXPORT = 1, FAVORITES_IMPORT = 2 };
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("SDR Favorites — Import / Export", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                  GTK_RESPONSE_CANCEL, "_Export…", FAVORITES_EXPORT, "_Import…", FAVORITES_IMPORT, NULL);
   GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(content), 12);
   GtkWidget *hint = gtk_label_new("Export favorites to a portable JSON file, or merge favorites from one. "
                                   "Existing favorites are preserved when importing.");
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_label_set_xalign(GTK_LABEL(hint), 0.);
   gtk_box_pack_start(GTK_BOX(content), hint, FALSE, FALSE, 6);
   GtkWidget *groups = gtk_check_button_new_with_label("Include Favorites folders and group assignments");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(groups), TRUE);
   gtk_box_pack_start(GTK_BOX(content), groups, FALSE, FALSE, 6);
   gtk_widget_show_all(dialog);
   gint response = gtk_dialog_run(GTK_DIALOG(dialog));
   gboolean with_groups = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(groups));
   gtk_widget_destroy(dialog);
   if (response != FAVORITES_EXPORT && response != FAVORITES_IMPORT) {
      return;
   }
   gboolean importing = response == FAVORITES_IMPORT;
   GtkWidget *chooser = gtk_file_chooser_dialog_new(importing ? "Import Favorites JSON" : "Export Favorites JSON", GTK_WINDOW(main_window),
                                                    importing ? GTK_FILE_CHOOSER_ACTION_OPEN : GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL,
                                                    importing ? "_Import" : "_Export", GTK_RESPONSE_ACCEPT, NULL);
   if (!importing) {
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), "rustyrig-favorites.json");
      gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
   }
   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
      if (path && strlen(path) < 1024) {
         directory_mutate(importing ? 'J' : 'E', path, NULL, with_groups);
         if (directory_status) {
            gtk_label_set_text(GTK_LABEL(directory_status), "Favorites JSON transfer requested…");
         }
      } else if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Favorites path is too long.");
      }
      g_free(path);
   }
   gtk_widget_destroy(chooser);
}
static void favorites_transfer_feedback(const char *event, const char *payload, rrconn_t *conn, void *user) {
   (void)event;
   (void)conn;
   (void)user;
   if (directory_status && payload) {
      gtk_label_set_text(GTK_LABEL(directory_status), payload);
   }
}
static void import_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   GtkWidget *chooser = gtk_file_chooser_dialog_new("Import receiver directory JSON", GTK_WINDOW(main_window), GTK_FILE_CHOOSER_ACTION_OPEN, "Cancel",
                                                    GTK_RESPONSE_CANCEL, "Import", GTK_RESPONSE_ACCEPT, NULL);

   if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
      char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
      directory_mutate('I', path, NULL, false);
      g_free(path);
   }
   gtk_widget_destroy(chooser);
}

static void copy_clicked(GtkButton *button, gpointer config);
static void connect_clicked(GtkButton *button, gpointer save);
static void favorite_clicked(GtkButton *button, gpointer unused);
static void directory_favorite_group_create(GtkMenuItem *item, gpointer unused) {
   (void)item;
   (void)unused;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("New Favorites group", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Create", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Group name");
   gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry, TRUE, TRUE, 4);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *name = gtk_entry_get_text(GTK_ENTRY(entry));
      if (rr_receiver_favorite_group_create(name)) {
         populate();
      } else if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Unable to create Favorites group; check its name or duplicates.");
      }
   }
   gtk_widget_destroy(dialog);
}
static void directory_favorite_group_delete(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *name = g_object_get_data(G_OBJECT(item), "favorite-group");
   if (!name || !*name) {
      return;
   }
   GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                           "Delete Favorites group '%s'?", name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg), "Receivers remain favorited; only their folder membership is cleared.");
   gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL, "_Delete Group", GTK_RESPONSE_ACCEPT, NULL);
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dlg);
   if (confirmed && rr_receiver_favorite_group_delete(name)) {
      populate();
   }
}
static void directory_favorite_group_move(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *group = g_object_get_data(G_OBJECT(item), "favorite-group");
   const char *target_url = g_object_get_data(G_OBJECT(item), "favorite-url");
   if (!directory_tree) {
      return;
   }
   if (target_url && *target_url) {
      if (rr_receiver_favorite_group_assign(target_url, group)) {
         const receiver_directory_entry_t *one = NULL;
         for (size_t i = 0; i < snapshot_count; i++) {
            const receiver_directory_entry_t *candidate = snapshot_receiver(i);
            if (candidate && !g_strcmp0(candidate->url, target_url)) {
               one = candidate;
               break;
            }
         }
         if (one && !one->favorite) {
            directory_mutate('F', target_url, "", true);
         }
         populate();
      }
      return;
   }
   GtkTreeModel *model = NULL;
   GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), &model);
   gboolean changed = FALSE;
   GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
   for (GList *r = rows; r; r = r->next) {
      GtkTreeIter iter;
      if (!gtk_tree_model_get_iter(model, &iter, r->data)) {
         continue;
      }
      guint index = G_MAXUINT;
      gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
      const receiver_directory_entry_t *receiver = snapshot_receiver(index);
      if (!receiver || !receiver->url || g_hash_table_contains(seen, receiver->url)) {
         continue;
      }
      g_hash_table_add(seen, (gpointer)receiver->url);
      if (rr_receiver_favorite_group_assign(receiver->url, group)) {
         changed = TRUE;
         if (!receiver->favorite) {
            directory_mutate('F', receiver->url, "", true);
         }
      }
   }
   g_hash_table_unref(seen);
   g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
   if (changed) {
      populate();
   }
}
static void directory_user_group_create(GtkMenuItem *item, gpointer unused) {
   (void)item;(void)unused;
   GtkWidget *dlg = gtk_dialog_new_with_buttons("New User SDR group", GTK_WINDOW(main_window),
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
      "_Create", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Group name");
   gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), entry, TRUE, TRUE, 4);
   gtk_widget_show_all(dlg);
   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      if (rr_receiver_user_group_create(gtk_entry_get_text(GTK_ENTRY(entry)))) populate();
      else if (directory_status)
         gtk_label_set_text(GTK_LABEL(directory_status), "Invalid or duplicate User SDR group name.");
   }
   gtk_widget_destroy(dlg);
}
static void directory_user_group_delete(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *name = g_object_get_data(G_OBJECT(item), "user-group");
   if (!name || !*name) return;
   GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(main_window),
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Delete User SDR group '%s'?", name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dlg),
      "The receivers remain in User SDRs / Ungrouped. Only the folder is deleted.");
   gtk_dialog_add_buttons(GTK_DIALOG(dlg), "_Cancel", GTK_RESPONSE_CANCEL,
                          "_Delete Group", GTK_RESPONSE_ACCEPT, NULL);
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dlg);
   if (confirmed && rr_receiver_user_group_delete(name)) populate();
}
static void directory_user_group_move(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *url = g_object_get_data(G_OBJECT(item), "user-url");
   const char *folder = g_object_get_data(G_OBJECT(item), "user-group");
   if (url && rr_receiver_user_group_assign(url, folder)) populate();
}
static void add_sdr_clicked(GtkButton *button, gpointer unused);
static void receiver_local_lifecycle(const char *url, const char *driver, gboolean disconnect);
static void directory_menu_command(GtkMenuItem *item, gpointer user) {
   (void)item;
   const char *command = user;

   if (!strcmp(command, "connect")) {
      connect_clicked(NULL, NULL);
   } else if (!strcmp(command, "favorite")) {
      favorite_clicked(NULL, NULL);
   } else if (!strcmp(command, "copy-url")) {
      copy_clicked(NULL, NULL);
   } else if (!strcmp(command, "try-kiwi")) {
      const receiver_directory_entry_t *r = selected_receiver();
      if (r && r->url && r->driver && !strcmp(r->driver,"sdrlist") &&
          ((r->description && (g_strrstr(r->description,"Web-888") || g_strrstr(r->description,"PhantomSDR"))) ||
           (r->name && g_strrstr(r->name,"PhantomSDR")))) {
         Log(LOG_INFO,"receiver.directory","Operator requested native Kiwi-compatible receive: %s",r->url);
         gtk_chat_room_add("&local-sdr");
         receiver_local_lifecycle(r->url,"kiwi",FALSE);
         if (directory_status)
            gtk_label_set_text(GTK_LABEL(directory_status),
               "Attempting optional Kiwi-compatible audio + waterfall on the existing port. The operator must enable this service.");
      }
   } else if (!strcmp(command, "open-browser")) {
      const receiver_directory_entry_t *r = selected_receiver();
      if (r && r->url && (g_str_has_prefix(r->url, "https://") || g_str_has_prefix(r->url, "http://"))) {
         Log(LOG_INFO, "receiver.directory",
             "Operator opening web browser for receiver comparison: driver=%s receiver=%s url=%s (browser audio is independent of RustyRig bridge)",
             r->driver ? r->driver : "unknown", r->name ? r->name : "unnamed", r->url);
         GError *error = NULL;
         if (!gtk_show_uri_on_window(GTK_WINDOW(main_window), r->url, GDK_CURRENT_TIME, &error)) {
            Log(LOG_WARN, "receiver.directory", "Unable to open receiver URL %s: %s", r->url,
                error ? error->message : "unknown error");
            g_clear_error(&error);
         }
      }
   } else if (!strcmp(command, "sequential")) {
      directory_failover_start(FALSE, FALSE);
   } else if (!strcmp(command, "random")) {
      directory_failover_start(TRUE, FALSE);
   } else if (!strcmp(command, "cancel-attempts")) {
      directory_failover_cancel();
   } else if (!strcmp(command, "refresh")) {
      snapshot_request(); /* Never fetch on a context-menu view refresh. */
   } else if (g_str_has_prefix(command, "mark:")) {
      const receiver_directory_entry_t *r = selected_receiver();

      if (r) {
         directory_mutate('S', r->url, command + 5, false);
      }
   }
}

/* Keep navigation consistent with the GTK tree expander arrows. */
static gboolean directory_tree_key_press(GtkWidget *widget, GdkEventKey *event, gpointer unused) {
   (void)unused;

   if (event->keyval != GDK_KEY_Left && event->keyval != GDK_KEY_KP_Left && event->keyval != GDK_KEY_Right && event->keyval != GDK_KEY_KP_Right) {
      return FALSE;
   }
   GtkTreeView *tree = GTK_TREE_VIEW(widget);
   GtkTreeModel *model = NULL;
   GtkTreeIter iter;

   if (!directory_primary_iter(&model, &iter)) {
      return FALSE;
   }
   GtkTreePath *path = gtk_tree_model_get_path(model, &iter);

   if (!path) {
      return FALSE;
   }
   gboolean right = event->keyval == GDK_KEY_Right || event->keyval == GDK_KEY_KP_Right;

   if (right) {
      if (gtk_tree_model_iter_has_child(model, &iter)) {
         gtk_tree_view_expand_row(tree, path, FALSE);
      } else {
         gtk_tree_path_free(path);

         return FALSE;
      }
   } else {
      if (gtk_tree_view_row_expanded(tree, path)) {
         gtk_tree_view_collapse_row(tree, path);
      } else if (gtk_tree_path_up(path)) {
         gtk_tree_view_set_cursor(tree, path, NULL, FALSE);
      }
   }
   gtk_tree_path_free(path);

   return TRUE;
}

/* Expand the selected branch recursively, or collapse only its children
 * while leaving the selected group visible. Never affect other roots. */
static void directory_children_action(GtkMenuItem *item, gpointer user) {
   gboolean expand = GPOINTER_TO_INT(user) != 0;
   GtkTreePath *path = g_object_get_data(G_OBJECT(item), "directory-branch");
   if (!path || !GTK_IS_TREE_VIEW(directory_tree)) {
      return;
   }
   GtkTreeView *tree = GTK_TREE_VIEW(directory_tree);
   GtkTreeModel *model = gtk_tree_view_get_model(tree);
   GtkTreeIter parent, child;
   if (!model || !gtk_tree_model_get_iter(model, &parent, path) || !gtk_tree_model_iter_has_child(model, &parent)) {
      return;
   }
   char *key = directory_row_key(model, &parent);
   if (!directory_bulk_roots) {
      directory_bulk_roots = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   if (expand) {
      g_hash_table_add(directory_bulk_roots, g_strdup(key));
   } else {
      directory_bulk_forget(key);
   }
   directory_bulk_expansion = TRUE;
   if (expand) {
      gtk_tree_view_expand_row(tree, path, TRUE);
   } else {
      gboolean valid = gtk_tree_model_iter_children(model, &child, &parent);
      while (valid) {
         GtkTreePath *child_path = gtk_tree_model_get_path(model, &child);
         gtk_tree_view_collapse_row(tree, child_path);
         gtk_tree_path_free(child_path);
         valid = gtk_tree_model_iter_next(model, &child);
      }
   }
   directory_bulk_expansion = FALSE;
   g_free(key);
}
static void directory_append_children_actions(GtkWidget *menu, GtkTreePath *path) {
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter iter;
   if (!path || !model || !gtk_tree_model_get_iter(model, &iter, path) || !gtk_tree_model_iter_has_child(model, &iter)) {
      return;
   }
   GtkWidget *separator = gtk_separator_menu_item_new();
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), separator);
   const char *labels[] = {"Expand Children", "Collapse Children"};
   for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
      GtkWidget *action = gtk_menu_item_new_with_label(labels[i]);
      g_object_set_data_full(G_OBJECT(action), "directory-branch", gtk_tree_path_copy(path), (GDestroyNotify)gtk_tree_path_free);
      g_signal_connect(action, "activate", G_CALLBACK(directory_children_action), GINT_TO_POINTER(i == 0));
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), action);
   }
}
static gboolean directory_context_menu(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)user;

   if (event->type != GDK_BUTTON_PRESS || event->button != 3) {
      return FALSE;
   }
   GtkTreePath *path = NULL;

   if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), (gint)event->x, (gint)event->y, &path, NULL, NULL, NULL)) {
      return FALSE;
   }
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(widget));
   if (!gtk_tree_selection_path_is_selected(selection, path)) {
      gtk_tree_selection_unselect_all(selection);
      gtk_tree_selection_select_path(selection, path);
   }
   const receiver_directory_entry_t *r = selected_receiver();
   GtkTreeModel *row_model = gtk_tree_view_get_model(GTK_TREE_VIEW(widget));
   GtkTreeIter row_iter;
   guint row_index = G_MAXUINT;
   char *row_group = NULL;
   if (row_model && gtk_tree_model_get_iter(row_model, &row_iter, path)) {
      gtk_tree_model_get(row_model, &row_iter, COL_INDEX, &row_index, COL_GROUP, &row_group, -1);
   }
   gboolean hardware_or_room = row_index == G_MAXUINT - 2 || row_index == G_MAXUINT - 1 || row_index == DIRECTORY_CLUSTER_ROOM_INDEX;
   gboolean local_or_cluster_group = row_index == G_MAXUINT && (!g_strcmp0(row_group, "2") || !g_strcmp0(row_group, "3"));
   g_free(row_group);
   if (hardware_or_room) {
      /* A single-target room/device action must target the right-clicked
       * row, not the first item in a previous multi-selection. */
      gtk_tree_selection_unselect_all(selection);
      gtk_tree_selection_select_path(selection, path);
      GtkWidget *menu = gtk_menu_new();
      gboolean connected = FALSE;
      if (row_index == DIRECTORY_CLUSTER_ROOM_INDEX) {
         char *room = NULL;
         gtk_tree_model_get(row_model, &row_iter, COL_URL, &room, -1);
         connected = room && rrclient_room_is_joined(room);
         g_free(room);
      } else if (row_index == G_MAXUINT - 1) {
         char *profile = NULL, *serial = NULL;
         gtk_tree_model_get(row_model, &row_iter, COL_PROFILE, &profile, COL_URL, &serial, -1);
         connected = cluster_session_joined(profile, serial);
         g_free(profile);
         g_free(serial);
      } else {
         connected = rrclient_sdr_local_running();
      }
      GtkWidget *action = gtk_menu_item_new_with_label(connected ? "Disconnect" : "Connect");
      g_signal_connect(action, "activate", G_CALLBACK(directory_menu_command), (gpointer) "connect");
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), action);
      gtk_tree_path_free(path);
      gtk_widget_show_all(menu);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
      return TRUE;
   }
   if (!r) {
      GtkWidget *menu = gtk_menu_new();
      directory_append_children_actions(menu, path);
      gtk_tree_path_free(path);
      GtkTreeModel *model = NULL;
      GtkTreeIter selected;
      if (directory_primary_iter(&model, &selected)) {
         char *kind = NULL, *name = NULL;
         gtk_tree_model_get(model, &selected, COL_GROUP, &kind, COL_LOCATION, &name, -1);
         if (!g_strcmp0(kind, "1")) {
            GtkWidget *create = gtk_menu_item_new_with_label("New Favorites Group…");
            g_signal_connect(create, "activate", G_CALLBACK(directory_favorite_group_create), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), create);
         } else if (!g_strcmp0(kind, "1.9")) {
            GtkWidget *create = gtk_menu_item_new_with_label("New User SDR Group…");
            g_signal_connect(create, "activate", G_CALLBACK(directory_user_group_create), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), create);
            GtkWidget *add = gtk_menu_item_new_with_label("Add SDR…");
            g_signal_connect(add, "activate", G_CALLBACK(add_sdr_clicked), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
         } else if (!g_strcmp0(kind, "1.91")) {
            GtkWidget *remove = gtk_menu_item_new_with_label("Delete User SDR Group…");
            g_object_set_data_full(G_OBJECT(remove), "user-group", g_strdup(name), g_free);
            g_signal_connect(remove, "activate", G_CALLBACK(directory_user_group_delete), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
         } else if (!g_strcmp0(kind, "1.5")) {
            GtkWidget *remove = gtk_menu_item_new_with_label("Delete Favorites Group…");
            g_object_set_data_full(G_OBJECT(remove), "favorite-group", g_strdup(name), g_free);
            g_signal_connect(remove, "activate", G_CALLBACK(directory_favorite_group_delete), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
         }
         g_free(kind);
         g_free(name);
      }
      if (local_or_cluster_group) {
         /* A physical SDR or an existing server room isn't a public URL
          * candidate; there is no meaningful random/sequential fallback. */
         gtk_widget_show_all(menu);
         g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
         gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
         return TRUE;
      }
      const char *labels[] = {"Connect Sequential", "Connect Random", "Cancel Connection Attempts"};
      const char *actions[] = {"sequential", "random", "cancel-attempts"};
      for (unsigned i = 0; i < G_N_ELEMENTS(labels); i++) {
         GtkWidget *item = gtk_menu_item_new_with_label(labels[i]);
         g_signal_connect(item, "activate", G_CALLBACK(directory_menu_command), (gpointer)actions[i]);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
      }
      gtk_widget_show_all(menu);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
      return TRUE;
   }
   GtkWidget *menu = gtk_menu_new();
   directory_append_children_actions(menu, path);
   gtk_tree_path_free(path);
   const char *labels[] = {rrclient_receiver_is_connected(r->url) || rrclient_local_bridge_ui_connected(r->url) ? "Disconnect"
                           : rrclient_local_bridge_ui_connecting(r->url)                                        ? "Cancel Connection"
                                                                                                                : "Connect",
                           r->favorite ? "Remove from favorites" : "Add to favorites", "Copy URL", "Refresh list"};
   const char *actions[] = {"connect", "favorite", "copy-url", "refresh"};
   const gboolean kiwi_candidate = r->driver && r->url &&
      (!strcmp(r->driver, "ubersdr") ||
       (!strcmp(r->driver, "sdrlist") &&
        ((r->description && (g_strrstr(r->description, "Web-888") || g_strrstr(r->description, "PhantomSDR"))) ||
         (r->name && g_strrstr(r->name, "PhantomSDR")))));
   GtkWidget *kiwi_compat = NULL;
   if (kiwi_candidate) {
      GUri *uri = g_uri_parse(r->url, G_URI_FLAGS_NONE, NULL);
      const char *host = uri ? g_uri_get_host(uri) : NULL;
      if (host && *host && !strcmp(r->driver,"sdrlist")) {
         GtkWidget *try_kiwi=gtk_menu_item_new_with_label("Connect using Kiwi-compatible audio + waterfall (if enabled)");
         g_signal_connect(try_kiwi,"activate",G_CALLBACK(directory_menu_command),(gpointer)"try-kiwi");
         gtk_menu_shell_append(GTK_MENU_SHELL(menu),try_kiwi);
      }
      if (host && *host && !strcmp(r->driver,"ubersdr")) {
         /* UberSDR's optional Kiwi emulation is a separate endpoint.
          * Do not assume it is enabled, or connect without operator action. */
         /* Web-888 and PhantomSDR Kiwi emulation normally uses the public
          * receiver's own port; UberSDR exposes it on the optional 8073 port. */
         char *target = g_strdup(r->url);
         kiwi_compat = gtk_menu_item_new_with_label("Add Kiwi-compatible connection (operator-enabled)…");
         g_object_set_data_full(G_OBJECT(kiwi_compat), "kiwi-compatible-url", target, g_free);
         g_object_set_data_full(G_OBJECT(kiwi_compat), "kiwi-compatible-name",
                                g_strdup(r->name ? r->name : "SDR"), g_free);
         g_signal_connect(kiwi_compat, "activate", G_CALLBACK(add_sdr_clicked), NULL);
      }
      if (uri) g_uri_unref(uri);
   }
   /* Connection is the primary action. Offer the actual receiver's web
    * interface immediately below it for side-by-side bridge troubleshooting. */
   GtkWidget *connect = gtk_menu_item_new_with_label(labels[0]);
   gtk_widget_set_sensitive(connect,
                            (receiver_directory_entry_accessible(r) &&
                             !rrclient_local_bridge_ui_failed(r->url)) ||
                            rrclient_receiver_is_connected(r->url) ||
                            rrclient_local_bridge_ui_connected(r->url) ||
                            rrclient_local_bridge_ui_connecting(r->url));
   g_signal_connect(connect, "activate", G_CALLBACK(directory_menu_command), (gpointer)"connect");
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), connect);
   if (r->url && (g_str_has_prefix(r->url, "http://") || g_str_has_prefix(r->url, "https://"))) {
      GtkWidget *web = gtk_menu_item_new_with_label("Open in Browser");
      gtk_widget_set_tooltip_text(web, "Open this same SDR's web interface to compare its audio with RustyRig.");
      g_signal_connect(web, "activate", G_CALLBACK(directory_menu_command), (gpointer)"open-browser");
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), web);
   }
   for (unsigned i = 1; i < G_N_ELEMENTS(labels); i++) {
      GtkWidget *item = gtk_menu_item_new_with_label(labels[i]);
      g_signal_connect(item, "activate", G_CALLBACK(directory_menu_command), (gpointer)actions[i]);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }

   if (r->manual) {
      GtkWidget *user_move = gtk_menu_item_new_with_label("Move to User SDR Group");
      GtkWidget *folders = gtk_menu_new();
      GtkWidget *ungrouped = gtk_menu_item_new_with_label("Ungrouped");
      g_object_set_data_full(G_OBJECT(ungrouped), "user-url", g_strdup(r->url), g_free);
      g_signal_connect(ungrouped, "activate", G_CALLBACK(directory_user_group_move), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(folders), ungrouped);
      GPtrArray *names = rr_receiver_user_groups();
      for (guint i = 0; i < names->len; ++i) {
         const char *group = g_ptr_array_index(names, i);
         GtkWidget *choice = gtk_menu_item_new_with_label(group);
         g_object_set_data_full(G_OBJECT(choice), "user-group", g_strdup(group), g_free);
         g_object_set_data_full(G_OBJECT(choice), "user-url", g_strdup(r->url), g_free);
         g_signal_connect(choice, "activate", G_CALLBACK(directory_user_group_move), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(folders), choice);
      }
      g_ptr_array_unref(names);
      gtk_menu_item_set_submenu(GTK_MENU_ITEM(user_move), folders);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), user_move);
   }
   GtkWidget *mark = gtk_menu_item_new_with_label("Mark");
   GtkWidget *submenu = gtk_menu_new();
   const char *marks[] = {"Unreachable", "Restricted", "Good", "Clear Mark"};
   const char *states[] = {"mark:unreachable", "mark:restricted", "mark:good", "mark:unknown"};

   for (unsigned i = 0; i < G_N_ELEMENTS(marks); i++) {
      GtkWidget *item = gtk_menu_item_new_with_label(marks[i]);
      g_signal_connect(item, "activate", G_CALLBACK(directory_menu_command), (gpointer)states[i]);
      gtk_menu_shell_append(GTK_MENU_SHELL(submenu), item);
   }

   gtk_menu_item_set_submenu(GTK_MENU_ITEM(mark), submenu);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), mark);
   GtkWidget *move = gtk_menu_item_new_with_label("Move to Favorites Group");
   GtkWidget *folders = gtk_menu_new();
   GPtrArray *names = rr_receiver_favorite_groups();
   GtkWidget *ungrouped = gtk_menu_item_new_with_label("Ungrouped Favorites");
   g_object_set_data_full(G_OBJECT(ungrouped), "favorite-url", g_strdup(r->url), g_free);
   g_signal_connect(ungrouped, "activate", G_CALLBACK(directory_favorite_group_move), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(folders), ungrouped);
   for (guint i = 0; i < names->len; i++) {
      const char *name = g_ptr_array_index(names, i);
      GtkWidget *one = gtk_menu_item_new_with_label(name);
      g_object_set_data_full(G_OBJECT(one), "favorite-group", g_strdup(name), g_free);
      g_signal_connect(one, "activate", G_CALLBACK(directory_favorite_group_move), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(folders), one);
   }
   g_ptr_array_unref(names);
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(move), folders);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), move);
   GtkWidget *sequential = gtk_menu_item_new_with_label("Connect Sequential");
   GtkWidget *random = gtk_menu_item_new_with_label("Connect Random");
   GtkWidget *cancel = gtk_menu_item_new_with_label("Cancel Connection Attempts");
   g_signal_connect(sequential, "activate", G_CALLBACK(directory_menu_command), (gpointer) "sequential");
   g_signal_connect(random, "activate", G_CALLBACK(directory_menu_command), (gpointer) "random");
   g_signal_connect(cancel, "activate", G_CALLBACK(directory_menu_command), (gpointer) "cancel-attempts");
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), sequential);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), random);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), cancel);
   if (kiwi_compat) {
      /* Optional protocol emulation is an advanced fallback, not a primary action. */
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), kiwi_compat);
   }
   gtk_widget_show_all(menu);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

static gboolean proxy_server_online(void) {
   rrconn_t *connection = rrclient_active_connection();
   const char *profile = rrclient_connection_name(connection);

   return connection && connection->is_ws && connection->authenticated && profile && rrclient_connection_state(profile) == 1;
}

/* rrserver bridge mode is a routing choice, not a SOCKS tunnel.
 * Saved independently of the two actual SOCKS proxy selections. */
static gboolean directory_rrbridge_enabled(void) {
   char *saved=rrclient_database_setting_get("receiver-directory.bridge.rrprotocol");
   gboolean active=saved && !strcmp(saved,"true");
   g_free(saved);
   return active;
}

/* Thread boundary: GTK must not run the receiver connection state machine. */
static void receiver_connect_request(const char *url, gboolean save, const char *room, gboolean autogenerated) {
   typedef struct {
      char url[1024], room[256];
      char save, autogenerated;
   } ReceiverConnectRequest;
   ReceiverConnectRequest req = {0};

   if (!url || strlen(url) >= sizeof(req.url) || (room && strlen(room) >= sizeof(req.room))) {
      return;
   }
   g_strlcpy(req.url, url, sizeof(req.url));

   if (room) {
      g_strlcpy(req.room, room, sizeof(req.room));
   }
   req.save = save != FALSE;
   req.autogenerated = autogenerated != FALSE;
   rr_event_message_t message = {.name = "client.receiver.connect.request", .payload = &req, .length = sizeof(req)};
   event_emit_message(&message);
}

/* The bridge IPC/PCM owner is the core thread. Never start or tear down its child process from GTK's event loop. The event bus copies this payload. */
static void receiver_local_lifecycle(const char *url, const char *driver, gboolean disconnect) {
   rrclient_local_bridge_lifecycle_request_t req = {0};

   if (!url || strlen(url) >= sizeof(req.url)) {
      return;
   }
   g_strlcpy(req.url, url, sizeof(req.url));
   g_strlcpy(req.driver, driver && *driver ? driver : "kiwi", sizeof(req.driver));
   req.disconnect = disconnect != FALSE;
   rr_event_message_t event = {.name = RRCLIENT_LOCAL_BRIDGE_LIFECYCLE_REQUEST, .payload = &req, .length = sizeof(req)};
   event_emit_message(&event);
}

/* Group/selection failover uses the *existing* receiver connection path.
 * Only room JOIN confirmation or a live local bridge counts as success.
 * Timeouts/cancellation are bounded; no speculative parallel connections. */
static rr_failover_plan_t *directory_attempt_plan;
static char *directory_attempt_current;
static gint64 directory_attempt_started;
static gboolean directory_attempt_proxy, directory_attempt_rejected;
static guint directory_attempt_timer;
static void directory_failover_cancel(void) {
   if (directory_attempt_timer) {
      g_source_remove(directory_attempt_timer);
      directory_attempt_timer = 0;
   }
   if (directory_attempt_current && !directory_attempt_proxy && rrclient_local_bridge_ui_connecting(directory_attempt_current)) {
      receiver_local_lifecycle(directory_attempt_current, NULL, TRUE);
   }
   g_clear_pointer(&directory_attempt_current, g_free);
   rr_failover_plan_free(directory_attempt_plan);
   directory_attempt_plan = NULL;
   directory_attempt_rejected = FALSE;
}
static gboolean directory_failover_step(gpointer unused) {
   (void)unused;
   if (!directory_attempt_plan) {
      directory_attempt_timer = 0;
      return G_SOURCE_REMOVE;
   }
   if (directory_attempt_current) {
      gboolean online =
         directory_attempt_proxy ? rrclient_receiver_is_connected(directory_attempt_current) : rrclient_local_bridge_ui_connected(directory_attempt_current);
      if (online) {
         char *notice = g_strdup_printf("Connected to %s; remaining candidates cancelled.", directory_attempt_current);
         if (directory_status) {
            gtk_label_set_text(GTK_LABEL(directory_status), notice);
         }
         g_free(notice);
         g_clear_pointer(&directory_attempt_current, g_free);
         rr_failover_plan_free(directory_attempt_plan);
         directory_attempt_plan = NULL;
         directory_attempt_timer = 0;
         return G_SOURCE_REMOVE;
      }
      gint64 elapsed = g_get_monotonic_time() - directory_attempt_started;
      gboolean pending_local = !directory_attempt_proxy && rrclient_local_bridge_ui_connecting(directory_attempt_current);
      if (!directory_attempt_rejected && elapsed < 20000000 && (directory_attempt_proxy || pending_local || elapsed < 3000000)) {
         return G_SOURCE_CONTINUE;
      }
      if (pending_local) {
         receiver_local_lifecycle(directory_attempt_current, NULL, TRUE);
      }
      g_clear_pointer(&directory_attempt_current, g_free);
      directory_attempt_rejected = FALSE;
   }
   const char *url = NULL;
   while ((url = rr_failover_plan_next(directory_attempt_plan))) {
      const receiver_directory_entry_t *r = NULL;
      for (size_t i = 0; i < snapshot_count; i++) {
         const receiver_directory_entry_t *entry = snapshot_receiver(i);
         if (entry && entry->url && !strcmp(entry->url, url)) {
            r = entry;
            break;
         }
      }
      if (!r || !receiver_directory_entry_accessible(r)) {
         continue;
      }
      if (directory_attempt_proxy ? rrclient_receiver_is_connected(url) : rrclient_local_bridge_ui_connected(url)) {
         if (directory_status) {
            gtk_label_set_text(GTK_LABEL(directory_status), "One of the selected SDRs is already connected.");
         }
         rr_failover_plan_free(directory_attempt_plan);
         directory_attempt_plan = NULL;
         directory_attempt_timer = 0;
         return G_SOURCE_REMOVE;
      }
      directory_attempt_current = g_strdup(url);
      directory_attempt_started = g_get_monotonic_time();
      char *msg = g_strdup_printf("Trying SDR %s…", url);
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), msg);
      }
      g_free(msg);
      if (directory_attempt_proxy) {
         receiver_connect_request(url, FALSE, NULL, TRUE);
      } else {
         gtk_chat_room_add("&local-sdr");
         receiver_local_lifecycle(url, r->driver, FALSE);
      }
      return G_SOURCE_CONTINUE;
   }
   if (directory_status) {
      gtk_label_set_text(GTK_LABEL(directory_status), "No candidate connected. All eligible SDRs have been tried.");
   }
   g_clear_pointer(&directory_attempt_current, g_free);
   rr_failover_plan_free(directory_attempt_plan);
   directory_attempt_plan = NULL;
   directory_attempt_timer = 0;
   return G_SOURCE_REMOVE;
}
static void directory_failover_collect(GtkTreeModel *model, GtkTreeIter *iter, GPtrArray *sources, unsigned depth) {
   if (depth > 12 || !directory_attempt_plan) {
      return;
   }
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   if (index < snapshot_count) {
      const receiver_directory_entry_t *r = snapshot_receiver(index);
      if (!r || !r->url || !receiver_directory_entry_accessible(r)) {
         return;
      }
      int priority = -1001;
      for (guint i = 0; i < sources->len; i++) {
         rr_directory_source_t *entry = g_ptr_array_index(sources, i);
         if (entry->enabled && !g_strcmp0(rr_directory_source_provider(entry), r->driver) && entry->priority > priority) {
            priority = entry->priority;
         }
      }
      rr_failover_plan_add(directory_attempt_plan, r->url, priority == -1001 ? 0 : priority);
   } else if (index == G_MAXUINT) {
      GtkTreeIter child;
      for (gboolean valid = gtk_tree_model_iter_children(model, &child, iter); valid; valid = gtk_tree_model_iter_next(model, &child)) {
         directory_failover_collect(model, &child, sources, depth + 1);
      }
   }
}
static void directory_failover_start(gboolean random_order, gboolean all_visible) {
   if (!directory_tree) {
      return;
   }
   directory_failover_cancel();
   directory_attempt_proxy = directory_rrbridge_enabled();
   if (directory_attempt_proxy && !proxy_server_online()) {
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "A connected rrserver is required for proxy SDR group connections.");
      }
      return;
   }
   directory_attempt_plan = rr_failover_plan_new();
   GPtrArray *sources = rr_directory_sources_load();
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GList *paths = all_visible ? NULL : gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), &model);
   if (paths) {
      for (GList *p = paths; p; p = p->next) {
         GtkTreeIter iter;
         if (gtk_tree_model_get_iter(model, &iter, p->data)) {
            directory_failover_collect(model, &iter, sources, 0);
         }
      }
      g_list_free_full(paths, (GDestroyNotify)gtk_tree_path_free);
   } else {
      GtkTreeIter iter;
      for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid; valid = gtk_tree_model_iter_next(model, &iter)) {
         directory_failover_collect(model, &iter, sources, 0);
      }
   }
   g_ptr_array_unref(sources);
   if (!rr_failover_plan_count(directory_attempt_plan)) {
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "No accessible SDR candidates match this group or selection.");
      }
      directory_failover_cancel();
      return;
   }
   rr_failover_plan_start(directory_attempt_plan, random_order);
   directory_attempt_timer = g_timeout_add(400, directory_failover_step, NULL);
   directory_failover_step(NULL);
}

/* A hardware row is not a public URL. Allocate a new server-side
 * receiver slice or attach to an existing one through the authenticated
 * SDR protocol; the server alone owns USB, permissions and media channels. */
static gboolean directory_selected_cluster(char **profile, char **serial) {
   *profile = NULL;
   *serial = NULL;
   GtkTreeIter iter;
   GtkTreeModel *model = NULL;
   if (!directory_primary_iter(&model, &iter)) {
      return FALSE;
   }
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
   if (index != G_MAXUINT - 1) {
      return FALSE;
   }
   gtk_tree_model_get(model, &iter, COL_PROFILE, profile, COL_URL, serial, -1);
   if (!*profile || !**profile || !*serial || !**serial) {
      g_clear_pointer(profile, g_free);
      g_clear_pointer(serial, g_free);
      return FALSE;
   }
   return TRUE;
}
/* Keep the relay destination as a separate protocol field; do not treat an
 * untrusted USB serial, room name or display label as an owner identity. */
static gboolean directory_cluster_command(const char *profile, const char *serial, const char *command, const char *payload) {
   char *key = cluster_session_key(profile, serial);
   const char *owner = cluster_owners ? g_hash_table_lookup(cluster_owners, key) : NULL;
   g_free(key);
   if (!owner || !g_uuid_string_is_valid(owner)) {
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "SDR hardware owner not present in the verified catalog.");
      }
      return FALSE;
   }
   dict *fields = dict_new();
   if (!fields) {
      return FALSE;
   }
   dict_add(fields, "sdr.owner", owner);
   gboolean sent = gtk_admin_command_event(directory_status, profile, command, payload, NULL, fields);
   dict_free(fields);
   return sent;
}
static void directory_request_cluster_slice(void) {
   char *profile = NULL, *serial = NULL;
   if (!directory_selected_cluster(&profile, &serial)) {
      return;
   }
   ClusterSdrSession *existing = cluster_session_find(profile, serial);
   if (existing && cluster_session_joined(profile, serial)) {
      if (!rrclient_room_request_part_on_server(profile, existing->room)) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Unable to send slice disconnect through the selected server.");
      } else {
         char *key = cluster_session_key(profile, serial);
         g_hash_table_remove(cluster_sessions, key);
         g_free(key);
         if (directory_page) {
            populate();
         }
      }
      goto done;
   }
   rrconn_t *server = rrclient_connection_find(profile);
   if (!server || !server->is_ws || !server->authenticated || rrclient_connection_state(profile) <= 0) {
      gtk_label_set_text(GTK_LABEL(directory_status), "Connect to a RustyRig server advertising this SDR first.");
      goto done;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Connect Cluster RTL-SDR", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                   "_Cancel", GTK_RESPONSE_CANCEL, "_Request Slice", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
   GtkWidget *kind = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kind), "new", "Request independent slice (separate VFO/stream)");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kind), "reuse", "Listen to an existing slice (shared VFO)");
   gtk_combo_box_set_active(GTK_COMBO_BOX(kind), 0);
   GtkWidget *freq = gtk_spin_button_new_with_range(1, 4293, 0.001);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(freq), 6);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(freq), 100.0);
   GtkWidget *mode = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "NFM", "NFM");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "AM", "AM");
   gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
   GtkWidget *server_label = gtk_label_new(profile);
   GtkWidget *serial_label = gtk_label_new(serial);
   GtkWidget *slice_entry = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(slice_entry, "Select an existing slice advertised by the owning server");
   cluster_slice_combo = slice_entry;
   cluster_slice_kind = kind;
   cluster_slice_frequency = freq;
   cluster_slice_mode = mode;
   cluster_slice_prefilled = FALSE;
   g_free(cluster_slice_profile);
   g_free(cluster_slice_serial);
   cluster_slice_profile = g_strdup(profile);
   cluster_slice_serial = g_strdup(serial);
   const char *labels[] = {"Server", "USB serial", "Connection", "Existing slice", "Frequency (MHz)", "Mode"};
   GtkWidget *fields[] = {server_label, serial_label, kind, slice_entry, freq, mode};
   for (int i = 0; i < 6; i++) {
      GtkWidget *label = gtk_label_new(labels[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }
   GtkWidget *hint = gtk_label_new("The owning server checks permissions and hardware availability. "
                                   "A new slice gets its own RX mixer, codec and network transport. "
                                   "An existing slice shares its current frequency.");
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_grid_attach(GTK_GRID(grid), hint, 0, 6, 2, 1);
   gtk_box_pack_start(GTK_BOX(box), grid, TRUE, TRUE, 0);
   gtk_widget_show_all(dialog);
   if (!directory_cluster_command(profile, serial, "sdr-slices-list", serial)) {
      gtk_label_set_text(GTK_LABEL(directory_status), "Unable to list existing slices on this receiver.");
   }
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      gboolean reuse = !g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(kind)), "reuse");
      const char *requested = gtk_combo_box_get_active_id(GTK_COMBO_BOX(slice_entry));
      if (reuse && (!requested || !*requested)) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Select an available existing slice, or request a new one.");
         goto close_dialog;
      }
      GKeyFile *file = g_key_file_new();
      g_key_file_set_string(file, "sdr", "serial", serial);
      if (reuse) {
         g_key_file_set_string(file, "sdr", "slice", requested);
      }
      gchar *hz = g_strdup_printf("%.0f", gtk_spin_button_get_value(GTK_SPIN_BUTTON(freq)) * 1000000.0);
      g_key_file_set_string(file, "sdr", "frequency", hz);
      g_key_file_set_string(file, "sdr", "mode", gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode)));
      g_key_file_set_boolean(file, "sdr", "reuse", reuse);
      gchar *payload = g_key_file_to_data(file, NULL, NULL);
      if (!directory_cluster_command(profile, serial, "sdr-request-slice", payload)) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Unable to send slice request through the selected server.");
      } else {
         gtk_label_set_text(GTK_LABEL(directory_status), "Waiting for server slice allocation and room authorization…");
      }
      g_free(payload);
      g_free(hz);
      g_key_file_unref(file);
   }
close_dialog:
   cluster_slice_combo = NULL;
   cluster_slice_kind = cluster_slice_frequency = cluster_slice_mode = NULL;
   g_clear_pointer(&cluster_slice_profile, g_free);
   g_clear_pointer(&cluster_slice_serial, g_free);
   gtk_widget_destroy(dialog);
done:
   g_free(profile);
   g_free(serial);
}
static void directory_tune_cluster_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   char *profile = NULL, *serial = NULL;
   if (!directory_selected_cluster(&profile, &serial)) {
      return;
   }
   ClusterSdrSession *session = cluster_session_find(profile, serial);
   if (!session || !cluster_session_joined(profile, serial)) {
      goto done;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Tune Cluster SDR Slice", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                   "_Cancel", GTK_RESPONSE_CANCEL, "_Tune", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
   GtkWidget *freq = gtk_spin_button_new_with_range(1, 4200, 0.001);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(freq), 3);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(freq), 100.);
   GtkWidget *mode = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "NFM", "NFM");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "AM", "AM");
   gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
   GtkWidget *name = gtk_label_new(session->slice);
   GtkWidget *labels[] = {gtk_label_new("Slice"), gtk_label_new("Frequency (MHz)"), gtk_label_new("Mode")};
   GtkWidget *entries[] = {name, freq, mode};
   for (guint i = 0; i < 3; i++) {
      gtk_widget_set_halign(labels[i], GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(grid), labels[i], 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), entries[i], 1, i, 1, 1);
   }
   gtk_box_pack_start(GTK_BOX(box), grid, TRUE, TRUE, 0);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GKeyFile *file = g_key_file_new();
      g_key_file_set_string(file, "sdr", "name", session->slice);
      char *hz = g_strdup_printf("%.0f", gtk_spin_button_get_value(GTK_SPIN_BUTTON(freq)) * 1000000.);
      g_key_file_set_string(file, "sdr", "frequency", hz);
      g_key_file_set_string(file, "sdr", "mode", gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode)));
      char *payload = g_key_file_to_data(file, NULL, NULL);
      if (!directory_cluster_command(profile, serial, "sdr-tune", payload)) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Could not send tuning request.");
      } else {
         gtk_label_set_text(GTK_LABEL(directory_status), "Tuning requested; awaiting the SDR worker acknowledgement.");
      }
      g_free(hz);
      g_free(payload);
      g_key_file_unref(file);
   }
   gtk_widget_destroy(dialog);
done:
   g_free(profile);
   g_free(serial);
}
/* Shared public receiver action: both the directory and map use this path.
 * Own the URL and driver across the nested room dialog, where snapshots may refresh. */
static void receiver_connect_selected(const char *url, const char *driver, gboolean save) {
   if (!save && (rrclient_local_bridge_ui_connected(url) || rrclient_local_bridge_ui_connecting(url))) {
      receiver_local_lifecycle(url, NULL, TRUE);
      directory_disconnect_pending(url);
      DirectoryDisconnectWatch *watch = g_new0(DirectoryDisconnectWatch, 1);
      watch->url = g_strdup(url);
      g_timeout_add(250, directory_disconnect_watch, watch);

      return;
   }
   if (save && !proxy_server_online()) {
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Remote SDR connection requires an online rrserver");
      } else {
         Log(LOG_WARN, "gtk.receiver-directory", "Remote SDR connection requires an online rrserver");
      }

      return;
   }

   if (!save && !directory_rrbridge_enabled()) {
      /* Create the destination before the bridge emits its connecting message. */
      gtk_chat_room_add("&local-sdr");

      receiver_local_lifecycle(url, driver, FALSE);
      if (directory_page && directory_tree) {
         selection_changed(NULL, NULL);
      }

      return;
   }

   if (!save && rrclient_receiver_is_connected(url)) {
      if (rrclient_receiver_disconnect(url)) {
         directory_disconnect_pending(url);
      }

      return;
   }

   if (!proxy_server_online()) {
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Proxy rrbridge requires an online rrserver");
      } else {
         Log(LOG_WARN, "gtk.receiver-directory", "Proxy rrbridge requires an online rrserver");
      }

      return;
   }

   if (save) {
      receiver_connect_request(url, TRUE, NULL, FALSE);

      return;
   }

   GtkWidget *dialog = gtk_dialog_new_with_buttons("Choose SDR room", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Connect", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *hint = gtk_label_new("Create a listening room, or attach the receiver to one you've joined.");
   gtk_box_pack_start(GTK_BOX(area), hint, FALSE, FALSE, 8);
   GtkWidget *choose = gtk_combo_box_text_new();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(choose), "Create new room");
   unsigned count = 0;

   for (unsigned i = 0;; i++) {
      const char *room = rrclient_room_iter(i);

      if (!room) {
         break;
      }

      if (ws_room_name_valid(room)) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(choose), room);
         count++;
      }
   }

   /* Prefer a joined, existing SDR room so new receivers share its VFOs. Keep "Create new room" available explicitly at index zero. */
   int preferred = 0;

   for (unsigned i = 0;; i++) {
      const char *room = rrclient_room_iter(i);

      if (!room) {
         break;
      }

      if (g_str_has_prefix(room, "#sdr-") && rrclient_room_is_joined(room)) {
         for (int n = 1; n <= (int)count; n++) {
            gtk_combo_box_set_active(GTK_COMBO_BOX(choose), n);
            char *candidate = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(choose));
            gboolean match = candidate && !g_strcmp0(candidate, room);
            g_free(candidate);

            if (match) {
               preferred = n;
               break;
            }
         }

         if (preferred) {
            break;
         }
      }
   }

   gtk_combo_box_set_active(GTK_COMBO_BOX(choose), preferred);
   gtk_box_pack_start(GTK_BOX(area), choose, FALSE, FALSE, 4);
   GtkWidget *hint_room = gtk_label_new("Create new room on connection");
   gtk_label_set_xalign(GTK_LABEL(hint_room), 0);
   gtk_box_pack_start(GTK_BOX(area), hint_room, FALSE, FALSE, 4);
   gtk_widget_show_all(dialog);

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      int selected = gtk_combo_box_get_active(GTK_COMBO_BOX(choose));
      char *existing = selected > 0 ? gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(choose)) : NULL;
      const char *room = existing ? existing : NULL;

      if (selected == 0 || (room && ws_room_name_valid(room))) {
         receiver_connect_request(url, FALSE, room, selected == 0);
      } else {
         if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), "Invalid existing room name.");
      } else {
         Log(LOG_WARN, "gtk.receiver-directory", "Invalid existing room name.");
      }
      }
      g_free(existing);
   }
   gtk_widget_destroy(dialog);
}

void gtk_receiver_directory_connect(const char *url, const char *driver, gboolean save) {
   if (!url || !*url || !driver || !*driver) {
      return;
   }
   char *owned_url = g_strdup(url);
   char *owned_driver = g_strdup(driver);
   receiver_connect_selected(owned_url, owned_driver, save);
   g_free(owned_driver);
   g_free(owned_url);
}

static void connect_clicked(GtkButton *button, gpointer save) {
   (void)button;
   const receiver_directory_entry_t *r = selected_receiver();

   if (!r) {
      GtkTreeModel *model = NULL;
      GtkTreeIter iter;
      guint index = G_MAXUINT;
      if (directory_primary_iter(&model, &iter)) {
         gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
      }
      if (index == G_MAXUINT - 2) {
         /* A local USB receiver is opened by rrsdr, never by rrbridge.
          * Its local room is UI-local and has no remote JOIN target. */
         gtk_local_sdr_dialog_show();
         if (rrclient_sdr_local_running()) {
            gtk_chat_room_add("&local-sdr");
         }
         selection_changed(NULL, NULL);
      } else if (index == G_MAXUINT - 1) {
         directory_request_cluster_slice();
      } else if (index == DIRECTORY_CLUSTER_ROOM_INDEX) {
         char *profile = NULL, *room = NULL;
         gtk_tree_model_get(model, &iter, COL_PROFILE, &profile, COL_URL, &room, -1);
         if (profile && *profile && room && g_str_has_prefix(room, "#sdr-")) {
            gboolean joined = rrclient_room_is_joined_on_server(profile, room);
            gboolean ok = joined ? rrclient_room_request_part_on_server(profile, room) : rrclient_room_request_join_on_server(profile, room);
            if (directory_status) {
               char *message = ok ? g_strdup_printf(joined ? "Leaving %s on %s…" : "Joining %s on %s…", room, profile)
                                  : g_strdup_printf("Unable to %s %s on %s; check server access.", joined ? "leave" : "join", room, profile);
               gtk_label_set_text(GTK_LABEL(directory_status), message);
               g_free(message);
            }
         }
         g_free(profile);
         g_free(room);
      }
      return;
   }

   gtk_receiver_directory_connect(r->url, r->driver, GPOINTER_TO_INT(save));
}

static void receiver_failed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)connection;
   (void)unused;
   g_free(receiver_failure);
   receiver_failure = g_strdup(data && *data ? data : "SDR receiver connection failed.");
   if (directory_attempt_plan && directory_attempt_current) {
      /* During explicit group failover, a rejected candidate is an
       * expected step, not a modal dialog interrupting the workflow. */
      directory_attempt_rejected = TRUE;
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), receiver_failure);
      }
      return;
   }

   if (directory_status) {
      gtk_label_set_text(GTK_LABEL(directory_status), receiver_failure);
   }
   directory_disconnect_clear();
   GtkWidget *dialog = gtk_message_dialog_new(NULL, GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", receiver_failure);
   gtk_window_set_title(GTK_WINDOW(dialog), "SDR connection failed");
   g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
   gtk_widget_show(dialog);
}

static void connection_status(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)connection;
   (void)unused;

   if (!directory_page) {
      return;
   }

   if (data) {
      gtk_label_set_text(GTK_LABEL(directory_status), data);

      /* Acknowledgement or rejection ends the optimistic disconnect state. In either case rebuild from the core's actual connection table. */
      if (strstr(data, "SDR disconnected:") || strstr(data, "SDR receiver was already removed") || strstr(data, "SDR server rejected disconnect") ||
          strstr(data, "SDR request transport failed") || strstr(data, "SDR timeout:")) {
         directory_disconnect_clear();
      }
   }
   snapshot_request(); /* Refresh the immutable GUI copy. */
}

static void copy_clicked(GtkButton *button, gpointer config) {
   (void)button;
   const receiver_directory_entry_t *r = selected_receiver();

   if (!r) {
      return;
   }
   char *text = config ? receiver_directory_bridge_config(r) : g_strdup(r->url);

   if (text) {
      gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text, -1);
   }
   g_free(text);
}

static void favorite_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   const receiver_directory_entry_t *r = selected_receiver();

   if (r) {
      directory_mutate('F', r->url, NULL, !r->favorite);
   }
}

/* Keep DND identity independent of row paths: sort/filter/updates can move
 * a receiver between drag start and drop. The in-process target is its URL. */
/* GtkTargetEntry.target is gchar * (not const gchar *). Use writable
 * static storage rather than discarding the qualifier from a literal. */
static gchar directory_drag_target_name[] = "application/x-rustyrig-sdr-url";
static GtkTargetEntry directory_drag_targets[] = {{directory_drag_target_name, GTK_TARGET_SAME_APP, 0}};
/* Resolve the drag source by the pressed row, not by multi-selection. */
static char *directory_drag_pressed_url;
static gboolean directory_drag_press(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;
   if (event->button != 1) {
      return FALSE;
   }
   g_clear_pointer(&directory_drag_pressed_url, g_free);
   GtkTreePath *path = NULL;
   if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), (gint)event->x, (gint)event->y, &path, NULL, NULL, NULL)) {
      GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(widget));
      GtkTreeIter iter;
      if (gtk_tree_model_get_iter(model, &iter, path)) {
         guint index = G_MAXUINT;
         gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
         const receiver_directory_entry_t *r = snapshot_receiver(index);
         if (r && r->url) {
            directory_drag_pressed_url = g_strdup(r->url);
         }
      }
      gtk_tree_path_free(path);
   }
   return FALSE;
}
static void directory_drag_begin(GtkWidget *widget, GdkDragContext *context, gpointer unused) {
   (void)widget;
   (void)unused;
   const receiver_directory_entry_t *r = selected_receiver();
   if (directory_drag_pressed_url && *directory_drag_pressed_url) {
      g_object_set_data_full(G_OBJECT(context), "rr-sdr-url", g_strdup(directory_drag_pressed_url), g_free);
   } else if (r && r->url && *r->url) {
      g_object_set_data_full(G_OBJECT(context), "rr-sdr-url", g_strdup(r->url), g_free);
   } else {
      char *profile = NULL, *serial = NULL;
      if (directory_selected_cluster(&profile, &serial)) {
         char *identity = g_strdup_printf("cluster:\t%s\t%s", profile, serial);
         g_object_set_data_full(G_OBJECT(context), "rr-sdr-url", identity, g_free);
      }
      g_free(profile);
      g_free(serial);
   }
}
static void directory_drag_data_get(GtkWidget *widget, GdkDragContext *context, GtkSelectionData *data, guint info, guint time, gpointer unused) {
   (void)widget;
   (void)context;
   (void)info;
   (void)time;
   (void)unused;
   const char *url = g_object_get_data(G_OBJECT(context), "rr-sdr-url");
   if (url) {
      gtk_selection_data_set(data, gdk_atom_intern_static_string("application/x-rustyrig-sdr-url"), 8, (const guchar *)url, (gint)strlen(url));
   }
}
/* Accept drops on the Favorites root, custom folders, and receivers
 * inside those folders. Resolve through the view model (sort/filter safe). */
static gboolean directory_drop_destination(GtkTreeModel *model, GtkTreeIter *row, gboolean *favorite, gboolean *connect, char **group) {
   *favorite = FALSE;
   *connect = FALSE;
   if (group) {
      *group = NULL;
   }
   GtkTreeIter iter = *row;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, &iter, COL_INDEX, &index, -1);
   if (index != G_MAXUINT) {
      GtkTreeIter parent;
      if (!gtk_tree_model_iter_parent(model, &parent, &iter)) {
         return FALSE;
      }
      iter = parent;
   }
   char *kind = NULL;
   gtk_tree_model_get(model, &iter, COL_INDEX, &index, COL_GROUP, &kind, -1);
   if (index == G_MAXUINT) {
      *favorite = !g_strcmp0(kind, "1") || !g_strcmp0(kind, "1.5") || !g_strcmp0(kind, "1.6");
      *connect = !g_strcmp0(kind, "0");
      if (group && *favorite && !g_strcmp0(kind, "1.5")) {
         gtk_tree_model_get(model, &iter, COL_LOCATION, group, -1);
      }
   }
   g_free(kind);
   return *favorite || *connect;
}
static gboolean directory_drag_motion(GtkWidget *widget, GdkDragContext *context, gint x, gint y, guint time, gpointer unused) {
   (void)unused;
   g_signal_stop_emission_by_name(widget, "drag-motion");
   GtkTreePath *path = NULL;
   gboolean accepted = FALSE;
   if (gtk_drag_dest_find_target(widget, context, NULL) == GDK_NONE) {
      gdk_drag_status(context, 0, time);
      return TRUE;
   }
   if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), x, y, &path, NULL, NULL, NULL)) {
      GtkTreeIter iter;
      GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(widget));
      if (gtk_tree_model_get_iter(model, &iter, path)) {
         gboolean favorite = FALSE, connect = FALSE;
         accepted = directory_drop_destination(model, &iter, &favorite, &connect, NULL);
      }
      gtk_tree_path_free(path);
   }
   gdk_drag_status(context, accepted ? GDK_ACTION_COPY : 0, time);
   return TRUE;
}
/* GtkTreeView's row-reorder destination does not handle our URL target. */
static gboolean directory_drag_drop(GtkWidget *widget, GdkDragContext *context, gint x, gint y, guint time, gpointer unused) {
   (void)unused;
   g_signal_stop_emission_by_name(widget, "drag-drop");
   GtkTreePath *path = NULL;
   gboolean accepted = FALSE;
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(widget));
   GtkTreeIter iter;
   if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), x, y, &path, NULL, NULL, NULL) && gtk_tree_model_get_iter(model, &iter, path)) {
      gboolean favorite = FALSE, connect = FALSE;
      accepted = directory_drop_destination(model, &iter, &favorite, &connect, NULL);
   }
   if (path) {
      gtk_tree_path_free(path);
   }
   GdkAtom atom = gtk_drag_dest_find_target(widget, context, NULL);
   if (!accepted || atom == GDK_NONE) {
      return FALSE;
   }
   gtk_drag_get_data(widget, context, atom, time);
   return TRUE;
}
typedef struct {
   const char *url;
   GtkTreeIter row;
   gboolean found;
} DirectoryDropFind;
static gboolean directory_drop_find(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer user) {
   (void)path;
   DirectoryDropFind *find = user;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   const receiver_directory_entry_t *r = snapshot_receiver(index);
   if (r && !g_strcmp0(r->url, find->url)) {
      find->row = *iter;
      find->found = TRUE;
      return TRUE;
   }
   return FALSE;
}
typedef struct {
   const char *profile, *serial;
   GtkTreeIter row;
   gboolean found;
} DirectoryClusterFind;
static gboolean directory_cluster_find(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer userdata) {
   (void)path;
   DirectoryClusterFind *find = userdata;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   if (index != G_MAXUINT - 1) {
      return FALSE;
   }
   char *profile = NULL, *serial = NULL;
   gtk_tree_model_get(model, iter, COL_PROFILE, &profile, COL_URL, &serial, -1);
   gboolean same = !g_strcmp0(profile, find->profile) && !g_strcmp0(serial, find->serial);
   g_free(profile);
   g_free(serial);
   if (same) {
      find->row = *iter;
      find->found = TRUE;
      return TRUE;
   }
   return FALSE;
}
static void directory_drag_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y, GtkSelectionData *data, guint info, guint time,
                                    gpointer unused) {
   (void)info;
   (void)unused;
   g_signal_stop_emission_by_name(widget, "drag-data-received");
   gboolean success = FALSE;
   GtkTreePath *dest = NULL;
   const guchar *bytes = gtk_selection_data_get_data(data);
   gint len = gtk_selection_data_get_length(data);
   if (!bytes || len <= 0 || len > 2048 || memchr(bytes, 0, (size_t)len)) {
      goto finished;
   }
   if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), x, y, &dest, NULL, NULL, NULL)) {
      goto finished;
   }
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(widget));
   GtkTreeIter target;
   if (!gtk_tree_model_get_iter(model, &target, dest)) {
      goto finished;
   }
   gboolean favorite = FALSE, connect = FALSE;
   char *group = NULL;
   if (!directory_drop_destination(model, &target, &favorite, &connect, &group)) {
      g_free(group);
      goto finished;
   }
   char *url = g_strndup((const char *)bytes, (gsize)len);
   if (connect && g_str_has_prefix(url, "cluster:\t")) {
      char **parts = g_strsplit(url + 9, "\t", 2);
      if (parts[0] && *parts[0] && parts[1] && *parts[1]) {
         DirectoryClusterFind choice = {.profile = parts[0], .serial = parts[1]};
         gtk_tree_model_foreach(model, directory_cluster_find, &choice);
         if (choice.found) {
            gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(widget)), &choice.row);
            connect_clicked(NULL, NULL);
            success = TRUE;
         }
      }
      g_strfreev(parts);
      g_free(url);
      goto finished;
   }
   DirectoryDropFind find = {.url = url};
   gtk_tree_model_foreach(model, directory_drop_find, &find);
   const receiver_directory_entry_t *receiver = NULL;
   if (find.found) {
      guint receiver_index = G_MAXUINT;
      gtk_tree_model_get(model, &find.row, COL_INDEX, &receiver_index, -1);
      receiver = snapshot_receiver(receiver_index);
   }
   if (receiver && favorite) {
      if (rr_receiver_favorite_group_assign(url, group)) {
         if (!receiver->favorite) {
            directory_mutate('F', url, NULL, true);
         }
         populate();
         if (directory_status) {
            char *notice = group ? g_strdup_printf("Moved SDR into Favorites / %s", group) : g_strdup("Added SDR to Favorites");
            gtk_label_set_text(GTK_LABEL(directory_status), notice);
            g_free(notice);
         }
         success = TRUE;
      }
   } else if (receiver && connect) {
      if (!directory_connected_local(url) && !directory_connected_remote(url) && !rrclient_local_bridge_ui_connecting(url) && !directory_disconnecting(url) &&
          receiver_directory_entry_accessible(receiver)) {
         /* Preserve normal proxy/room dialog, authorization, and lifecycle
          * behavior rather than opening a bypass via drag-and-drop. */
         gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(widget)), &find.row);
         connect_clicked(NULL, NULL);
         success = TRUE;
      }
   }
   g_free(group);
   g_free(url);
finished:
   if (dest) {
      gtk_tree_path_free(dest);
   }
   gtk_drag_finish(context, success, FALSE, time);
}
static gboolean directory_populate_idle(gpointer unused) {
   (void)unused;

   if (directory_page && directory_store) {
      /* Opening the directory never invokes rrsdr. */
      directory_connection_layout_count = 0;
      snapshot_request();
   }

   return G_SOURCE_REMOVE;
}

/* Keep manual endpoint choices tied to the actual native rrbridge drivers.
 * No browser-only or metadata-only "SDR type" can be accidentally saved
 * as a demodulating backend. */
typedef struct {
   const char *id, *label, *sample;
   gboolean is_iq, has_profile, has_kiwi_auth;
} RRManualBackend;
static const RRManualBackend receiver_backends[] = {
   {"kiwi", "KiwiSDR / Web-888 / PhantomSDR+ compatibility", "http://receiver.example:8073", FALSE, FALSE, TRUE},
   {"openwebrx", "OpenWebRX / OpenWebRX+", "https://receiver.example:8073", FALSE, TRUE, FALSE},
   {"fmdx", "FM-DX Webserver (MP3)", "https://fm.example:8080", FALSE, FALSE, FALSE},
   {"novasdr", "NovaSDR (Opus/ADPCM)", "https://nova.example:8080", FALSE, FALSE, FALSE},
   {"ubersdr", "UberSDR (Opus)", "https://uber.example", FALSE, FALSE, FALSE},
   {"rtl_tcp", "rtl_tcp (I/Q)", "rtl_tcp://receiver.example:1234", TRUE, FALSE, FALSE},
   {"spyserver", "SpyServer (I/Q)", "spyserver://receiver.example:5555", TRUE, FALSE, FALSE}
};
typedef struct {
   GtkWidget *backend, *url, *profile, *username, *password, *info;
} RRManualBackendForm;
static void receiver_backend_changed(GtkComboBox *combo, gpointer data) {
   RRManualBackendForm *form=data;
   const char *selected=gtk_combo_box_get_active_id(combo);
   const RRManualBackend *backend=NULL;
   for (unsigned i=0;i<G_N_ELEMENTS(receiver_backends);++i)
      if (!g_strcmp0(receiver_backends[i].id,selected)) { backend=&receiver_backends[i];break; }
   if (!backend) return;
   gtk_entry_set_placeholder_text(GTK_ENTRY(form->url),backend->sample);
   gtk_widget_set_sensitive(form->profile,backend->has_profile);
   gtk_widget_set_sensitive(form->username,backend->has_kiwi_auth);
   gtk_widget_set_sensitive(form->password,backend->has_kiwi_auth);
   if (!backend->has_profile) gtk_entry_set_text(GTK_ENTRY(form->profile),"");
   if (!backend->has_kiwi_auth) {
      gtk_entry_set_text(GTK_ENTRY(form->username),"");
      gtk_entry_set_text(GTK_ENTRY(form->password),"");
   }
   gtk_label_set_text(GTK_LABEL(form->info),backend->is_iq ?
      "I/Q backend: receiver samples enter the SDR DSP pipeline. Receiver availability and rate depend on the server." :
      backend->has_profile ? "OpenWebRX: select the receiver profile for the station. This is RX-only." :
      backend->has_kiwi_auth ? "Kiwi-compatible backend: optional identifier and session password, if permitted by the station operator." :
      "Native receive-audio backend: decoded PCM is available for Routing, recording and DSP.");
}
static void receiver_type_changed(GtkComboBox *combo, gpointer data) {
   RRManualBackendForm *form=data;
   const char *kind=gtk_combo_box_get_active_id(combo);
   const gboolean iq=kind && !strcmp(kind,"iq");
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(form->backend));
   for (unsigned i=0;i<G_N_ELEMENTS(receiver_backends);++i)
      if (receiver_backends[i].is_iq==iq)
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form->backend),
            receiver_backends[i].id,receiver_backends[i].label);
   gtk_combo_box_set_active(GTK_COMBO_BOX(form->backend),0);
}
static void add_sdr_clicked(GtkButton *button, gpointer unused) {
   (void)unused;
   const char *compat_url = button ? g_object_get_data(G_OBJECT(button), "kiwi-compatible-url") : NULL;
   const char *compat_name = button ? g_object_get_data(G_OBJECT(button), "kiwi-compatible-name") : NULL;
   GtkWidget *parent = directory_page ? gtk_widget_get_toplevel(directory_page) : main_window;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Add SDR", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                  GTK_RESPONSE_CANCEL, "_Add SDR", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 7);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);
   GtkWidget *url = gtk_entry_new(), *name = gtk_entry_new();
   GtkWidget *username = gtk_entry_new(), *password = gtk_entry_new();
   GtkWidget *profile_entry = gtk_entry_new();
   GtkWidget *user_folder = gtk_combo_box_text_new_with_entry();
   GtkWidget *folder_entry = gtk_bin_get_child(GTK_BIN(user_folder));
   gtk_entry_set_placeholder_text(GTK_ENTRY(folder_entry), "Ungrouped, existing or new subgroup");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(user_folder), "");
   GPtrArray *user_folders = rr_receiver_user_groups();
   for (guint i = 0; i < user_folders->len; ++i)
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(user_folder), g_ptr_array_index(user_folders, i));
   g_ptr_array_unref(user_folders);
   gtk_combo_box_set_active(GTK_COMBO_BOX(user_folder), 0);
   GtkWidget *type = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(type),"audio","Demodulated receive audio");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(type),"iq","Raw network I/Q");
   GtkWidget *driver = gtk_combo_box_text_new();
   /* Backend options are populated from the selected SDR type below. */
   gtk_entry_set_placeholder_text(GTK_ENTRY(profile_entry), "Optional SDR ID|profile ID");
   GtkWidget *proxy = gtk_combo_box_text_new();
   GtkWidget *server = gtk_combo_box_text_new();
   GtkWidget *connect = gtk_check_button_new_with_label("Connect after adding");
   gtk_entry_set_placeholder_text(GTK_ENTRY(url), "http://receiver.example:8073");
   if (compat_url) gtk_entry_set_text(GTK_ENTRY(url), compat_url);
   if (compat_name) {
      char *label = g_strdup_printf("%s (Kiwi-compatible)", compat_name);
      gtk_entry_set_text(GTK_ENTRY(name), label);
      g_free(label);
   }
   gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Optional receiver name");
   gtk_entry_set_placeholder_text(GTK_ENTRY(username), "Optional display/identifier");
   gtk_entry_set_visibility(GTK_ENTRY(password), FALSE);
   gtk_entry_set_input_purpose(GTK_ENTRY(password), GTK_INPUT_PURPOSE_PASSWORD);
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(proxy), "local", "Local rrbridge");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(proxy), "remote", "Proxy via connected rrserver");
   gtk_combo_box_set_active(GTK_COMBO_BOX(proxy), directory_rrbridge_enabled() ? 1 : 0);
   const char *selected_profile = rrclient_selected_server();
   for (unsigned i = 0;; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      rrconn_t *connection = rrclient_connection_find(profile);
      if (!connection || !connection->is_ws || !connection->authenticated || rrclient_connection_state(profile) != 1) {
         continue;
      }
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(server), profile, profile);
   }
   if (!selected_profile || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(server), selected_profile)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(server), 0);
   }
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(connect), TRUE);
   GtkWidget *fields[] = {type, driver, url, name, user_folder, profile_entry, username, password, proxy, server, connect};
   const char *labels[] = {"SDR type", "Available backend", "Receiver URL", "Name", "User SDR group", "OpenWebRX profile", "Kiwi identifier", "Kiwi password", "Bridge", "rrserver proxy", ""};
   for (unsigned i = 0; i < G_N_ELEMENTS(fields); i++) {
      if (*labels[i]) {
         GtkWidget *label = gtk_label_new(labels[i]);
         gtk_widget_set_halign(label, GTK_ALIGN_END);
         gtk_grid_attach(GTK_GRID(grid), label, 0, (gint)i, 1, 1);
      }
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, (gint)i, 1, 1);
   }
   GtkWidget *notice = gtk_label_new("OpenWebRX uses the selected SDR profile; tuning stays inside its bandwidth.\n"
                                     "Kiwi credentials require a local bridge and are session-only.\n"
                                     "rtl_tcp://host:1234 and spyserver://host:5555 use shared IQ decoding.\n"
                                     "Public SpyServer listing is metadata-only; add a receiver manually to connect.\n"
                                     "UberSDR supports native listen-only Opus via the public instances directory.");
   rr_gtk_status_watch(notice,"gtk.receiver-add",LOG_INFO);
   RRManualBackendForm backend_form = {.backend=driver, .url=url, .profile=profile_entry,
      .username=username, .password=password, .info=notice};
   g_signal_connect(driver,"changed",G_CALLBACK(receiver_backend_changed),&backend_form);
   g_signal_connect(type,"changed",G_CALLBACK(receiver_type_changed),&backend_form);
   gtk_combo_box_set_active(GTK_COMBO_BOX(type),0);
   if (compat_url) {
      gtk_label_set_text(GTK_LABEL(notice),
         "Kiwi-compatible access must be enabled by the receiver operator. "
         "PhantomSDR-Plus uses the site's own port; UberSDR may require a separate operator-enabled port. "
         "Confirm that external clients are permitted. This creates a separate Kiwi entry.");
   }
   gtk_label_set_xalign(GTK_LABEL(notice), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   gtk_label_set_line_wrap_mode(GTK_LABEL(notice), PANGO_WRAP_WORD_CHAR);
   gtk_label_set_max_width_chars(GTK_LABEL(notice), 56);
   gtk_widget_set_hexpand(notice, TRUE);
   gtk_grid_attach(GTK_GRID(grid), notice, 0, 11, 2, 1);
   gtk_widget_show_all(dialog);
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      rr_receiver_manual_add_t req = {0};
      const char *entered = gtk_entry_get_text(GTK_ENTRY(url));
      const char *driver_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(driver));
      const char *requested_profile = gtk_entry_get_text(GTK_ENTRY(profile_entry));
      const char *selected = gtk_combo_box_get_active_id(GTK_COMBO_BOX(proxy));
      char *parse_url = g_str_has_prefix(entered, "rtl_tcp://") ? g_strconcat("rtl-tcp://", entered + 10, NULL) : NULL;
      GUri *parsed = g_uri_parse(parse_url ? parse_url : entered, G_URI_FLAGS_NONE, NULL);
      g_free(parse_url);
      gboolean native = driver_id && !strcmp(driver_id, "rtl_tcp");
      gboolean spy = driver_id && !strcmp(driver_id, "spyserver");
      gboolean valid = parsed && g_uri_get_host(parsed) && *g_uri_get_host(parsed) && !g_uri_get_userinfo(parsed) &&
                       (native ? !g_ascii_strcasecmp(g_uri_get_scheme(parsed), "rtl-tcp")
                        : spy  ? !g_ascii_strcasecmp(g_uri_get_scheme(parsed), "spyserver")
                               : (!g_ascii_strcasecmp(g_uri_get_scheme(parsed), "http") || !g_ascii_strcasecmp(g_uri_get_scheme(parsed), "https")));
      if (parsed) {
         g_uri_unref(parsed);
      }
      if (!valid || strlen(entered) >= sizeof(req.url) || strlen(gtk_entry_get_text(GTK_ENTRY(name))) >= sizeof(req.name) ||
          strlen(gtk_entry_get_text(GTK_ENTRY(username))) >= sizeof(req.username) || strlen(gtk_entry_get_text(GTK_ENTRY(password))) >= sizeof(req.password) ||
          strlen(requested_profile) >= sizeof(req.profile)) {
         gtk_label_set_text(GTK_LABEL(notice), "Enter a valid protocol URL (rtl_tcp:// for rtl_tcp) and shorter field values.");
         continue;
      }
      g_strlcpy(req.driver, driver_id ? driver_id : "kiwi", sizeof(req.driver));
      g_strlcpy(req.profile, requested_profile, sizeof(req.profile));
      if ((!strcmp(req.driver, "openwebrx") || !strcmp(req.driver, "rtl_tcp") || !strcmp(req.driver, "spyserver") || !strcmp(req.driver, "fmdx") || !strcmp(req.driver, "novasdr") || !strcmp(req.driver, "ubersdr")) &&
          (*gtk_entry_get_text(GTK_ENTRY(username)) || *gtk_entry_get_text(GTK_ENTRY(password)))) {
         gtk_label_set_text(GTK_LABEL(notice), "This protocol does not use Kiwi credentials. Leave those fields blank.");
         continue;
      }
      if (strcmp(req.driver, "openwebrx") && *requested_profile) {
         gtk_label_set_text(GTK_LABEL(notice), "SDR profile applies only to OpenWebRX.");
         continue;
      }
      req.proxy = selected && !strcmp(selected, "remote");
      const char *profile = gtk_combo_box_get_active_id(GTK_COMBO_BOX(server));
      if (req.proxy && !profile) {
         gtk_label_set_text(GTK_LABEL(notice), "No authenticated rrserver available.");
         continue;
      }
      if (profile) {
         g_strlcpy(req.proxy_profile, profile, sizeof(req.proxy_profile));
      }
      const char *folder = gtk_entry_get_text(GTK_ENTRY(folder_entry));
      if (strlen(folder) >= sizeof(req.user_group)) {
         gtk_label_set_text(GTK_LABEL(notice), "User SDR group name must be 80 bytes or fewer.");
         continue;
      }
      g_strlcpy(req.user_group, folder, sizeof(req.user_group));
      req.connect = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(connect));
      if (req.proxy && (!profile || rrclient_connection_state(profile) != 1)) {
         gtk_label_set_text(GTK_LABEL(notice), "Choose an authenticated online rrserver proxy.");
         continue;
      }
      if (req.proxy && *gtk_entry_get_text(GTK_ENTRY(password))) {
         gtk_label_set_text(GTK_LABEL(notice), "Proxy credential forwarding isn't supported yet. Choose Local rrbridge.");
         continue;
      }
      g_strlcpy(req.url, entered, sizeof(req.url));
      g_strlcpy(req.name, gtk_entry_get_text(GTK_ENTRY(name)), sizeof(req.name));
      g_strlcpy(req.username, gtk_entry_get_text(GTK_ENTRY(username)), sizeof(req.username));
      g_strlcpy(req.password, gtk_entry_get_text(GTK_ENTRY(password)), sizeof(req.password));
      if (req.connect && !req.proxy) {
         gtk_chat_room_add("&local-sdr");
      }
      event_emit_message(&(rr_event_message_t){.name = RR_RECEIVER_MANUAL_ADD_EVENT, .payload = &req, .length = sizeof(req)});
      memset(&req, 0, sizeof(req));
      gtk_label_set_text(GTK_LABEL(directory_status), "Adding SDR to User SDRs; receiver and subgroup will be saved locally.");
      break;
   }
   gtk_widget_destroy(dialog);
}

/* Shared saved SOCKS proxy profiles are also used by the server picker.
 * SDR download and SDR connection selection are independent preferences. */
static void directory_proxy_option(const char *name, const char *url, void *userdata) {
   GtkComboBoxText *combo=userdata;
   if (name && *name && url && *url)
      gtk_combo_box_text_append(combo,name,name);
}
static void directory_proxy_fill(GtkComboBoxText *combo, const char *key) {
   gtk_combo_box_text_remove_all(combo);
   gtk_combo_box_text_append(combo,"@none","Direct (no proxy)");
   rrclient_database_proxy_foreach(directory_proxy_option,combo);
   char *saved=rrclient_database_setting_get(key);
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),saved && *saved ? saved : "@none"))
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),"@none");
   g_free(saved);
}
static void directory_proxy_edit_selected(GtkComboBox *combo,gpointer data) {
   GtkWidget **fields=data;
   const char *name=gtk_combo_box_get_active_id(combo);
   if (!name || !strcmp(name,"@none")) return;
   char *url=rrclient_database_proxy_url(name);
   gtk_entry_set_text(GTK_ENTRY(fields[0]),name);
   gtk_entry_set_text(GTK_ENTRY(fields[1]),url ? url : "");
   g_free(url);
}
static void directory_proxy_edit(GtkButton *button,gpointer unused) {
   (void)button;(void)unused;
   GtkWidget *dialog=gtk_dialog_new_with_buttons("Edit Proxies",GTK_WINDOW(main_window),
       GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,"_Close",GTK_RESPONSE_CLOSE,
       "_Delete",GTK_RESPONSE_REJECT,"_Save",GTK_RESPONSE_ACCEPT,NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog),460,-1);
   GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(area),10);
   gtk_box_set_spacing(GTK_BOX(area),7);
   GtkWidget *list=gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(list),"@none","New proxy");
   rrclient_database_proxy_foreach(directory_proxy_option,GTK_COMBO_BOX_TEXT(list));
   gtk_combo_box_set_active(GTK_COMBO_BOX(list),0);
   GtkWidget *name=gtk_entry_new(),*url=gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(name),"Proxy name");
   gtk_entry_set_placeholder_text(GTK_ENTRY(url),"socks5h://proxy.example:1080");
   gtk_box_pack_start(GTK_BOX(area),list,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(area),name,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(area),url,FALSE,FALSE,0);
   GtkWidget *fields[]={name,url};
   g_signal_connect(list,"changed",G_CALLBACK(directory_proxy_edit_selected),fields);
   GtkWidget *hint=gtk_label_new("SOCKS5 or SOCKS5H. SOCKS5H resolves receiver names through the proxy.");
   gtk_label_set_line_wrap(GTK_LABEL(hint),TRUE);
   gtk_label_set_xalign(GTK_LABEL(hint),0.);
   gtk_box_pack_start(GTK_BOX(area),hint,FALSE,FALSE,0);
   GtkWidget *notice=gtk_label_new("");
   rr_gtk_status_watch(notice,"gtk.sdr-proxy",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(notice),0.);
   gtk_box_pack_start(GTK_BOX(area),notice,FALSE,FALSE,0);
   gtk_widget_show_all(dialog);
   for (;;) {
      gint response=gtk_dialog_run(GTK_DIALOG(dialog));
      if (response==GTK_RESPONSE_CLOSE || response==GTK_RESPONSE_DELETE_EVENT) break;
      const char *key=gtk_entry_get_text(GTK_ENTRY(name));
      const char *value=gtk_entry_get_text(GTK_ENTRY(url));
      if (response==GTK_RESPONSE_ACCEPT) {
         if (!*key || strlen(key)>127 || !strcmp(key,"@none") ||
             !*value || strlen(value)>512 ||
             (strncmp(value,"socks5://",9) && strncmp(value,"socks5h://",10)) ||
             strpbrk(key,"\r\n") || strpbrk(value,"\r\n")) {
            gtk_label_set_text(GTK_LABEL(notice),"Enter a name and a valid SOCKS5/SOCKS5H URL.");
            continue;
         }
         if (!rrclient_database_proxy_set(key,value)) {
            gtk_label_set_text(GTK_LABEL(notice),"Unable to save proxy.");
            continue;
         }
      } else if (response==GTK_RESPONSE_REJECT) {
         const char *selected=gtk_combo_box_get_active_id(GTK_COMBO_BOX(list));
         if (!selected || !strcmp(selected,"@none")) {
            gtk_label_set_text(GTK_LABEL(notice),"Select a saved proxy to delete.");
            continue;
         }
         if (!rrclient_database_proxy_delete(selected)) {
            gtk_label_set_text(GTK_LABEL(notice),"Unable to delete proxy.");
            continue;
         }
      } else continue;
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(list));
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(list),"@none","New proxy");
      rrclient_database_proxy_foreach(directory_proxy_option,GTK_COMBO_BOX_TEXT(list));
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(list),"@none");
      gtk_label_set_text(GTK_LABEL(notice),"Saved.");
   }
   gtk_widget_destroy(dialog);
}
static void directory_proxy_settings_edit(GtkButton *button,gpointer opaque) {
   GtkWidget **selectors=opaque;
   char *update=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(selectors[0])));
   char *connect=g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(selectors[1])));
   directory_proxy_edit(button,NULL);
   directory_proxy_fill(GTK_COMBO_BOX_TEXT(selectors[0]),"receiver-directory.proxy.updates");
   directory_proxy_fill(GTK_COMBO_BOX_TEXT(selectors[1]),"receiver-directory.proxy.connections");
   if (update) gtk_combo_box_set_active_id(GTK_COMBO_BOX(selectors[0]),update);
   if (connect) gtk_combo_box_set_active_id(GTK_COMBO_BOX(selectors[1]),connect);
   g_free(update);
   g_free(connect);
}
static void directory_proxy_settings(GtkButton *button,gpointer unused) {
   (void)button;(void)unused;
   GtkWidget *dialog=gtk_dialog_new_with_buttons("SDR Directory Settings",GTK_WINDOW(main_window),
       GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,"_Cancel",GTK_RESPONSE_CANCEL,
       "_Save",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(area),12);
   gtk_box_set_spacing(GTK_BOX(area),8);
   GtkWidget *unreachable=gtk_check_button_new_with_label("Show unreachable?");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(unreachable),show_unreachable_pref);
   gtk_widget_set_tooltip_text(unreachable,
       "Show SDRs whose connection retries failed. They appear red and "
       "cannot be reconnected for one hour after the failure.");
   gtk_box_pack_start(GTK_BOX(area),unreachable,FALSE,FALSE,0);
   GtkWidget *rrbridge=gtk_check_button_new_with_label("Proxy rrbridge via connected rrserver");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(rrbridge),directory_rrbridge_enabled());
   gtk_widget_set_tooltip_text(rrbridge,
       "Use the existing rrprotocol connection to the selected rrserver. "
       "The rrserver runs rrbridge and relays SDR audio over rrprotocol. "
       "This does NOT send rrbridge or its SDR stream through a SOCKS proxy; "
       "the SOCKS selections below are separate and affect local connections only.");
   gtk_box_pack_start(GTK_BOX(area),rrbridge,FALSE,FALSE,0);
   GtkWidget *rrbridge_note=gtk_label_new(
       "Uses rrprotocol to your connected rrserver (NOT the SOCKS proxy).");
   gtk_label_set_xalign(GTK_LABEL(rrbridge_note),0.);
   gtk_box_pack_start(GTK_BOX(area),rrbridge_note,FALSE,FALSE,0);
   GtkWidget *updates=gtk_combo_box_text_new(),*connections=gtk_combo_box_text_new();
   GtkWidget *label=gtk_label_new("Directory updates (HTTP)");
   gtk_label_set_xalign(GTK_LABEL(label),0.);
   gtk_box_pack_start(GTK_BOX(area),label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(area),updates,FALSE,FALSE,0);
   label=gtk_label_new("SDR connections (Kiwi / OpenWebRX)");
   gtk_label_set_xalign(GTK_LABEL(label),0.);
   gtk_box_pack_start(GTK_BOX(area),label,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(area),connections,FALSE,FALSE,0);
   const char *update_key="receiver-directory.proxy.updates";
   const char *connect_key="receiver-directory.proxy.connections";
   directory_proxy_fill(GTK_COMBO_BOX_TEXT(updates),update_key);
   directory_proxy_fill(GTK_COMBO_BOX_TEXT(connections),connect_key);
   GtkWidget *edit=gtk_button_new_with_label("Edit Proxies…");
   GtkWidget *selectors[]={updates,connections};
   g_signal_connect(edit,"clicked",G_CALLBACK(directory_proxy_settings_edit),selectors);
   gtk_box_pack_start(GTK_BOX(area),edit,FALSE,FALSE,0);
   GtkWidget *help=gtk_label_new("Connection proxy applies to local Kiwi/OpenWebRX rrbridge streams, "
       "not server-side SDR streams or direct SpyServer/RTL-TCP connections.");
   gtk_label_set_xalign(GTK_LABEL(help),0.);
   gtk_label_set_line_wrap(GTK_LABEL(help),TRUE);
   gtk_box_pack_start(GTK_BOX(area),help,FALSE,FALSE,0);
   gtk_widget_show_all(dialog);
   for (;;) {
      gint response=gtk_dialog_run(GTK_DIALOG(dialog));
      if (response==GTK_RESPONSE_ACCEPT) {
         const char *updates_id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(updates));
         const char *connect_id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(connections));
         rrclient_database_setting_set(update_key,updates_id ? updates_id : "@none");
         rrclient_database_setting_set(connect_key,connect_id ? connect_id : "@none");
         rrclient_database_setting_set("receiver-directory.bridge.rrprotocol",
             gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rrbridge)) ? "true" : "false");
         gboolean changed = show_unreachable_pref != gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(unreachable));
         show_unreachable_pref=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(unreachable));
         rrclient_database_setting_set("receiver-directory.show-unreachable",show_unreachable_pref?"1":"0");
         if (changed && directory_filter) gtk_tree_model_filter_refilter(directory_filter);
      }
      break;
   }
   gtk_widget_destroy(dialog);
}
/* Refresh only when a receiver's one-hour cooldown actually expires.
 * This keeps an idle directory responsive even with thousands of entries. */
static gboolean directory_unreachable_tick(gpointer unused) {
   (void)unused;
   if (rrclient_local_bridge_ui_expire_failures()) {
      Log(LOG_INFO,"gtk.receiver-directory","SDR unreachable cooldown expired; entries available again");
      if (directory_page && directory_store) populate();
   }
   return G_SOURCE_CONTINUE;
}
static gboolean directory_finish_show(gpointer unused) {
   (void)unused;

   if (!directory_page || !main_notebook) {
      return G_SOURCE_REMOVE;
   }
   GtkWidget *loading = g_object_get_data(G_OBJECT(directory_page), "initial-loading");

   if (loading) {
      gtk_widget_destroy(loading);
   }
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(box), 10);
   gtk_box_pack_start(GTK_BOX(directory_page), box, TRUE, TRUE, 0);
   download_status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
   download_spinner = gtk_spinner_new();
   GtkWidget *download_label = gtk_label_new("");
   gtk_label_set_xalign(GTK_LABEL(download_label), 0);
   gtk_label_set_single_line_mode(GTK_LABEL(download_label), TRUE);
   gtk_label_set_ellipsize(GTK_LABEL(download_label), PANGO_ELLIPSIZE_END);
   gtk_box_pack_start(GTK_BOX(download_status), download_spinner, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(download_status), download_label, TRUE, TRUE, 0);
   g_object_set_data(G_OBJECT(download_status), "download-label", download_label);
   gtk_box_pack_start(GTK_BOX(box), download_status, FALSE, FALSE, 4);
   search_entry = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(search_entry), "Filter name, location, host, grid, contact or hardware…");
   gtk_box_pack_start(GTK_BOX(box), search_entry, FALSE, FALSE, 0);
   GtkWidget *filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
   gtk_box_pack_start(GTK_BOX(box), filters, FALSE, FALSE, 0);
   directory_sources_mask = rr_sdr_sources_load();
   char *unreachable_setting=rrclient_database_setting_get("receiver-directory.show-unreachable");
   show_unreachable_pref=unreachable_setting && !strcmp(unreachable_setting,"1");
   g_free(unreachable_setting);
   gtk_box_pack_start(GTK_BOX(filters), directory_source_menu(), FALSE, FALSE, 0);
   GtkWidget *proxy_settings=gtk_button_new_from_icon_name("preferences-system-symbolic",GTK_ICON_SIZE_BUTTON);
   gtk_widget_set_tooltip_text(proxy_settings,"SDR Directory Settings: visibility, network and proxies");
   gtk_box_pack_start(GTK_BOX(filters),proxy_settings,FALSE,FALSE,0);
   g_signal_connect(proxy_settings,"clicked",G_CALLBACK(directory_proxy_settings),NULL);
   GtkWidget *source_edit = gtk_button_new_with_label("Edit Directories…");
   gtk_widget_set_tooltip_text(source_edit, "Configure source URLs, automatic or explicit type, grouping and priority");
   gtk_box_pack_start(GTK_BOX(filters), source_edit, FALSE, FALSE, 0);
   g_signal_connect(source_edit, "clicked", G_CALLBACK(directory_source_editor_clicked), NULL);
   show_unavailable = gtk_check_button_new_with_label("Show unavailable");
   gtk_widget_set_tooltip_text(show_unavailable, "Unchecked: hide unavailable receivers in the directory, except in Favorites (including custom folders). "
                                                 "Check to inspect all entries, including their reasons.");
   connected_only = gtk_check_button_new_with_label("Connected?");
   gtk_widget_set_tooltip_text(connected_only, "Show only receivers currently connected locally or through an online rrserver.");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(show_unavailable), FALSE);
   gtk_box_pack_start(GTK_BOX(filters), show_unavailable, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(filters), connected_only, FALSE, FALSE, 0);
   favorites_only = gtk_check_button_new_with_label("Favorites only");
   gtk_box_pack_start(GTK_BOX(filters), favorites_only, FALSE, FALSE, 0);
   GtkWidget *random = gtk_button_new_with_label("Random SDR");
   gtk_widget_set_tooltip_text(random, "Connect to a random accessible receiver matching the current filters");
   gtk_box_pack_start(GTK_BOX(filters), random, FALSE, FALSE, 0);
   g_signal_connect(random, "clicked", G_CALLBACK(random_receiver_clicked), NULL);
   directory_store = gtk_tree_store_new(COL_COUNT, G_TYPE_UINT, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
   directory_filter = GTK_TREE_MODEL_FILTER(gtk_tree_model_filter_new(GTK_TREE_MODEL(directory_store), NULL));
   gtk_tree_model_filter_set_visible_func(directory_filter, visible_receiver, NULL, NULL);
   GtkTreeModel *sorted = gtk_tree_model_sort_new_with_model(GTK_TREE_MODEL(directory_filter));
   directory_tree = gtk_tree_view_new_with_model(sorted);
   gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), GTK_SELECTION_MULTIPLE);
   rr_gtk_tree_style(directory_tree);
   gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(sorted), COL_GROUP, group_compare, NULL, NULL);
   gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(sorted), COL_GROUP, GTK_SORT_ASCENDING);
   g_object_unref(sorted);
   const char *titles[] = {"Type", "Location", "Country", "Receiver", "Users", "API Policy", "Status", "URL"};
   const int fields[] = {COL_TYPE, COL_LOCATION, COL_COUNTRY, COL_NAME, COL_USERS, COL_API, COL_STATE, COL_URL};
   const int widths[] = {65, 120, 75, 235, 65, 105, 110, 160};

   for (unsigned i = 0; i < G_N_ELEMENTS(titles); i++) {
      int field = fields[i];
      GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
      g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, "xpad", 8, "ypad", 3, NULL);
      GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(titles[i], renderer, "text", field, NULL);

      gtk_tree_view_column_set_resizable(column, TRUE);
      gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_FIXED);
      gtk_tree_view_column_set_fixed_width(column, widths[i]);
      gtk_tree_view_column_set_min_width(column, 55);
      /* Text-heavy columns share surplus width as the directory grows. */
      gtk_tree_view_column_set_expand(column, field == COL_LOCATION || field == COL_NAME || field == COL_URL);
      g_object_set_data(G_OBJECT(column), "rr-zebra-view", directory_tree);
      if (field == COL_TYPE) {
         g_object_set_data(G_OBJECT(column), "rr-favorites-align", GINT_TO_POINTER(1));
      }
      if (field == COL_LOCATION) {
         g_object_set_data(G_OBJECT(column), "rr-country-count", GINT_TO_POINTER(1));
      }
      gtk_tree_view_column_set_cell_data_func(column, renderer, rr_list_zebra_cell, NULL, NULL);
      /* Do not set GtkTreeViewColumn's native sort ID: DESCENDING would
       * reverse the root categories. Sort the leaf comparator only. */
      gtk_tree_view_column_set_clickable(column, TRUE);
      g_object_set_data(G_OBJECT(column), "rr-sort-field", GINT_TO_POINTER(field));
      g_signal_connect(column, "clicked", G_CALLBACK(directory_sort_clicked), sorted);
      gtk_tree_view_append_column(GTK_TREE_VIEW(directory_tree), column);
   }

   /* Hierarchy order is determined by the sorted child model. */
   GtkWidget *panes = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
   gtk_box_pack_start(GTK_BOX(box), panes, TRUE, TRUE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_container_add(GTK_CONTAINER(scroll), directory_tree);
   gtk_paned_pack1(GTK_PANED(panes), scroll, TRUE, FALSE);
   directory_details = gtk_text_view_new();
   gtk_text_view_set_editable(GTK_TEXT_VIEW(directory_details), FALSE);
   gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(directory_details), FALSE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(directory_details), GTK_WRAP_WORD_CHAR);
   scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_container_add(GTK_CONTAINER(scroll), directory_details);
   gtk_paned_pack2(GTK_PANED(panes), scroll, TRUE, FALSE);
   gtk_paned_set_position(GTK_PANED(panes), 280);
   directory_status = gtk_label_new("");
   rr_gtk_status_watch(directory_status,"gtk.receiver-directory",LOG_INFO);
   gtk_label_set_single_line_mode(GTK_LABEL(directory_status), TRUE);
   gtk_label_set_ellipsize(GTK_LABEL(directory_status), PANGO_ELLIPSIZE_END);
   gtk_label_set_max_width_chars(GTK_LABEL(directory_status), 110);
   g_signal_connect(directory_status, "notify::label", G_CALLBACK(directory_status_tooltip), NULL);
   gtk_label_set_xalign(GTK_LABEL(directory_status), 0);
   gtk_box_pack_start(GTK_BOX(box), directory_status, FALSE, FALSE, 0);
   GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 0);
   GtkWidget *add_sdr = gtk_button_new_with_label("Add SDR…");
   gtk_box_pack_start(GTK_BOX(buttons), add_sdr, FALSE, FALSE, 0);
   g_signal_connect(add_sdr, "clicked", G_CALLBACK(add_sdr_clicked), NULL);
   connect_button = gtk_button_new_with_label("Connect");
   favorite_button = gtk_button_new_with_label("Add to favorites");
   gtk_widget_set_tooltip_text(connect_button, "Connect to the SDR using the selected local or rrserver bridge policy");
   gtk_box_pack_start(GTK_BOX(buttons), connect_button, FALSE, FALSE, 0);
   cluster_tune_button = gtk_button_new_with_label("Tune Slice…");
   gtk_widget_set_no_show_all(cluster_tune_button, TRUE);
   gtk_box_pack_start(GTK_BOX(buttons), cluster_tune_button, FALSE, FALSE, 0);
   g_signal_connect(cluster_tune_button, "clicked", G_CALLBACK(directory_tune_cluster_clicked), NULL);
   gtk_box_pack_start(GTK_BOX(buttons), favorite_button, FALSE, FALSE, 0);
   GtkWidget *new_favorite_group = gtk_button_new_with_label("New Favorites Group…");
   gtk_widget_set_tooltip_text(new_favorite_group, "Create a folder under Favorites; drag SDRs onto the folder to organize them");
   gtk_box_pack_start(GTK_BOX(buttons), new_favorite_group, FALSE, FALSE, 0);
   g_signal_connect(new_favorite_group, "clicked", G_CALLBACK(directory_favorite_group_create), NULL);
   GtkWidget *favorites_io = gtk_button_new_with_label("Favorites Import/Export…");
   gtk_widget_set_tooltip_text(favorites_io, "Import or export SDR favorites as JSON, optionally including folders");
   gtk_box_pack_start(GTK_BOX(buttons), favorites_io, FALSE, FALSE, 0);
   g_signal_connect(favorites_io, "clicked", G_CALLBACK(favorites_transfer_clicked), NULL);
   g_signal_connect(connect_button, "clicked", G_CALLBACK(connect_clicked), NULL);
   g_signal_connect(favorite_button, "clicked", G_CALLBACK(favorite_clicked), NULL);
   GtkWidget *import = gtk_button_new_with_label("Import JSON…");
   url_button = gtk_button_new_with_label("Copy URL");
   refresh_button = gtk_button_new_with_label("Update Directory (Network)");
   gtk_widget_set_tooltip_text(refresh_button, "Explicitly request fresh SDR catalog data from a connected server, or fetch an HTTPS directory without a "
                                               "server. Normal view refresh never uses the network.");
   gtk_box_pack_start(GTK_BOX(buttons), import, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(buttons), url_button, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(buttons), refresh_button, FALSE, FALSE, 0);
   g_signal_connect(refresh_button, "clicked", G_CALLBACK(refresh_clicked), NULL);
   g_signal_connect(import, "clicked", G_CALLBACK(import_clicked), NULL);
   g_signal_connect(url_button, "clicked", G_CALLBACK(copy_clicked), NULL);
   g_signal_connect(search_entry, "search-changed", G_CALLBACK(filter_changed), NULL);
   g_signal_connect(show_unavailable, "toggled", G_CALLBACK(filter_changed), NULL);
   g_signal_connect(connected_only, "toggled", G_CALLBACK(filter_changed), NULL);
   g_signal_connect(favorites_only, "toggled", G_CALLBACK(filter_changed), NULL);
   g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), "changed", G_CALLBACK(selection_changed), NULL);
   /* Drag a receiver to Favorites or Connected SDRs. Neither operation
    * mutates hierarchy or alters sorting; both act on the source URL. */
   g_signal_connect(directory_tree, "button-press-event", G_CALLBACK(directory_drag_press), NULL);
   gtk_drag_source_set(directory_tree, GDK_BUTTON1_MASK, directory_drag_targets, G_N_ELEMENTS(directory_drag_targets), GDK_ACTION_COPY);
   gtk_drag_dest_set(directory_tree, 0, directory_drag_targets, G_N_ELEMENTS(directory_drag_targets), GDK_ACTION_COPY);
   g_signal_connect(directory_tree, "drag-begin", G_CALLBACK(directory_drag_begin), NULL);
   g_signal_connect(directory_tree, "drag-data-get", G_CALLBACK(directory_drag_data_get), NULL);
   g_signal_connect(directory_tree, "drag-motion", G_CALLBACK(directory_drag_motion), NULL);
   g_signal_connect(directory_tree, "drag-drop", G_CALLBACK(directory_drag_drop), NULL);
   g_signal_connect(directory_tree, "drag-data-received", G_CALLBACK(directory_drag_received), NULL);
   g_signal_connect(directory_tree, "button-press-event", G_CALLBACK(directory_context_menu), NULL);
   g_signal_connect(directory_tree, "key-press-event", G_CALLBACK(directory_tree_key_press), NULL);
   g_signal_connect(directory_tree, "row-expanded", G_CALLBACK(directory_accordion), NULL);
   g_signal_connect(directory_tree, "row-expanded", G_CALLBACK(directory_connected_expansion), GINT_TO_POINTER(1));
   g_signal_connect(directory_tree, "row-collapsed", G_CALLBACK(directory_connected_expansion), GINT_TO_POINTER(0));
   g_signal_connect(directory_tree, "row-collapsed", G_CALLBACK(directory_bulk_parent_closed), NULL);
   /* Don't block the first paint on cached directory population. */
   gtk_widget_show_all(directory_page);
   gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), directory_page));
   /* Paint cached rows immediately, then request a non-forced refresh.
    * The core enforces each provider's TTL and backs off failed feeds. This
    * also populates uncached providers in standalone/offline-from-rrserver mode. */
   snapshot_request();
   directory_refresh_with_wait(FALSE);
   g_timeout_add(60, directory_populate_idle, NULL);
   if (!unreachable_expiry_source)
      unreachable_expiry_source=g_timeout_add_seconds(15,directory_unreachable_tick,NULL);

   /* Keep loading visible until asynchronous directory fetch completes. */
   return G_SOURCE_REMOVE;
}

static void show_directory(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;

   if (!main_notebook) {
      return;
   }

   if (directory_page) {
         int index = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), directory_page);

      if (index >= 0) {
         gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), index);
      }

      gtk_resources_ensure_sdr_inventory();
      /* Local USB discovery does not open the device or access the network. */
      g_idle_add(directory_populate_idle, NULL);
      return;
   }
   directory_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   /* This tool is always available from the Remote SDRs top-bar button. Keep its notebook page for full-size content but omit the tab-strip entry and regular
    * numbered/Ctrl-Tab navigation. */
   g_object_set_data(G_OBJECT(directory_page), "rr-tab-hidden", GINT_TO_POINTER(1));
   g_object_set_data(G_OBJECT(directory_page), "rr-main-zoom", GINT_TO_POINTER(1));
   GtkWidget *directory_label = gtk_label_new("SDR Directory");
   gtk_widget_set_no_show_all(directory_label, TRUE);
   gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), directory_page, directory_label);
   gtk_widget_hide(directory_label);
   gtk_widget_show_all(directory_page);
   gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), directory_page));
   GtkWidget *loading = gtk_label_new("Loading SDR Directory…");
   gtk_box_pack_start(GTK_BOX(directory_page), loading, FALSE, FALSE, 12);
   gtk_widget_show(loading);
   g_object_set_data(G_OBJECT(directory_page), "initial-loading", loading);
   gtk_resources_ensure_sdr_inventory();
   g_idle_add(directory_finish_show, NULL);
}

static void local_vfo_changed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   /* The bridge can become ready after the tab was selected. Re-evaluate VFO visibility using the same room path as an rrserver announcement. */
   gtk_chat_room_vfos_changed("&local-sdr");
}

/* The SDR protocol ACK carries the authoritative room. Joining it
 * activates the existing media.available RX subscription machinery; do not
 * open a separate audio channel from the GTK directory. */
gboolean gtk_receiver_directory_sdr_result(const char *table, const char *action, dict *row, const char *profile) {
   if (!g_strcmp0(table, "cluster-sdr-slices")) {
      if (!cluster_slice_combo || !row || g_strcmp0(profile, cluster_slice_profile) || g_strcmp0(dict_get(row, "serial", ""), cluster_slice_serial)) {
         return TRUE;
      }
      if (!g_strcmp0(action, "begin")) {
         gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(cluster_slice_combo));
      } else if (!g_strcmp0(action, "row")) {
         const char *slice = dict_get(row, "slice", "");
         const char *freq = dict_get(row, "frequency", "");
         const char *mode = dict_get(row, "mode", "");
         if (*slice) {
            const gboolean available = !g_strcmp0(dict_get(row, "online", "false"), "true") && !g_strcmp0(dict_get(row, "connected", "false"), "true");
            double center = g_ascii_strtod(dict_get(row, "center", ""), NULL) / 1000000.0;
            if (center >= 1.0 && cluster_slice_frequency) {
               gtk_spin_button_set_range(GTK_SPIN_BUTTON(cluster_slice_frequency), MAX(1., center - 1.), center + 1.);
            }
            if (!available) return TRUE; /* Never offer a dead slice as reusable. */
            if (!cluster_slice_prefilled) {
               /* A configured server SDR may be centered at 146.520 MHz,
                * not the old arbitrary 100 MHz default. Reuse its real
                * slice by default; a newly allocated slice must stay
                * inside the existing hardware center +/-1 MHz. */
               cluster_slice_prefilled = TRUE;
               if (cluster_slice_kind) {
                  gtk_combo_box_set_active_id(GTK_COMBO_BOX(cluster_slice_kind), "reuse");
               }
               if (cluster_slice_frequency) {
                  gtk_spin_button_set_value(GTK_SPIN_BUTTON(cluster_slice_frequency), g_ascii_strtod(freq, NULL) / 1000000.0);
               }
               if (cluster_slice_mode && (!strcmp(mode, "AM") || !strcmp(mode, "NFM"))) {
                  gtk_combo_box_set_active_id(GTK_COMBO_BOX(cluster_slice_mode), mode);
               }
            }
            char *label = g_strdup_printf("%s · %.6f MHz · %s · %s", slice, g_ascii_strtod(freq, NULL) / 1000000.0, mode,
               !g_strcmp0(dict_get(row, "occupied", "false"), "true") ? "In Use (shared)" : "Available");
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(cluster_slice_combo), slice, label);
            g_free(label);
            if (gtk_combo_box_get_active(GTK_COMBO_BOX(cluster_slice_combo)) < 0) {
               gtk_combo_box_set_active(GTK_COMBO_BOX(cluster_slice_combo), 0);
            }
         }
      }
      return TRUE;
   }
   if (g_strcmp0(table, "cluster-sdr-slice")) {
      return FALSE;
   }
   if (!g_strcmp0(action, "error")) {
      const char *reason = row ? dict_get(row, "message", "Slice request denied") : "Slice request denied";
      Log(LOG_WARN, "receiver.cluster", "Slice request on %s failed: %s", profile ? profile : "(unknown)", reason);
      if (directory_status) {
         gtk_label_set_text(GTK_LABEL(directory_status), reason);
      }
   } else if (!g_strcmp0(action, "allocated") && row) {
      const char *room = dict_get(row, "room", "");
      const char *slice = dict_get(row, "slice", "");
      if (!*room || !rrclient_room_request_join_on_server(profile, room)) {
         if (*room) rrclient_room_request_part_on_server(profile, room);
         if (directory_status) {
            gtk_label_set_text(GTK_LABEL(directory_status), "Slice allocated, but its room JOIN could not be requested.");
         }
      } else {
         if (!cluster_sessions) {
            cluster_sessions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, cluster_session_free);
         }
         ClusterSdrSession *session = g_new0(ClusterSdrSession, 1);
         session->profile = g_strdup(profile);
         session->serial = g_strdup(dict_get(row, "serial", ""));
         session->slice = g_strdup(slice);
         session->room = g_strdup(room);
         char *key = cluster_session_key(profile, session->serial);
         g_hash_table_replace(cluster_sessions, key, session);
         if (directory_page && directory_store) {
            /* JOIN confirmation changes whether this hardware has a
             * Connected SDRs copy; don't use metadata-only refilter. */
            directory_connection_layout_count = 0;
            populate();
         }
         char *message = g_strdup_printf("Slice %s allocated on %s; joining %s for RX audio.", slice, profile, room);
         if (directory_status) {
            gtk_label_set_text(GTK_LABEL(directory_status), message);
         }
         g_free(message);
      }
   }
   return TRUE;
}
void gtk_receiver_directory_init(void) {
   rr_event_token_t snapshot_event = event_on_message_domain_token("client.ui.receiver.snapshot", snapshot_received, NULL, "gtk");

   if (snapshot_event) {
      rr_module_token_add(snapshot_event);
   }

   connection_token = event_on_domain_token("client.receiver-directory.connection", connection_status, NULL, "gtk");
   local_vfo_token = event_on_domain_token("client.local-bridge.vfo", local_vfo_changed, NULL, "gtk");
   /* Reconcile local bridge disconnects on their lifecycle update as well. */
   directory_token = event_on_domain_token("client.receiver-directory.changed", directory_changed, NULL, "gtk");
   /* A newly applied Explorer catalog only rebuilds our cached projection.
    * Neither this event nor the rebuild pulls any SDR data over the network. */
   rr_event_token_t catalog_token = event_on_domain_token("client.resources.inventory-updated", directory_catalog_changed, NULL, "gtk");
   if (catalog_token) {
      rr_module_token_add(catalog_token);
   }
   /* Room JOIN/PART confirmation updates Connected SDRs from local state.
    * This does not ask the server to refresh its public receiver catalog. */
   const char *room_events[] = {"client.room.joined", "part", "room.deleted", "disconnected"};
   for (guint i = 0; i < G_N_ELEMENTS(room_events); i++) {
      rr_event_token_t token = event_on_domain_token(room_events[i], directory_catalog_changed, NULL, "gtk");
      if (token) {
         rr_module_token_add(token);
      }
   }
   show_token = event_on_domain_token("client.receiver-directory.show", show_directory, NULL, "gtk");
   failure_token = event_on_domain_token("client.receiver-directory.failed", receiver_failed, NULL, "gtk");
   rr_event_token_t transfer_token = event_on_domain_token("client.receiver-directory.favorites-transfer", favorites_transfer_feedback, NULL, "gtk");
   if (transfer_token) {
      rr_module_token_add(transfer_token);
   }
}

void gtk_receiver_directory_shutdown(void) {
   directory_failover_cancel();
   if (unreachable_expiry_source) {
      g_source_remove(unreachable_expiry_source);
      unreachable_expiry_source=0;
   }
   if (snapshot_timeout_source) {
      g_source_remove(snapshot_timeout_source);
      snapshot_timeout_source = 0;
   }
   snapshot_pending = snapshot_dirty = FALSE;
   refresh_request_pending = snapshot_busy = FALSE;
   g_clear_pointer(&snapshot_rows, g_free);
   g_clear_pointer(&snapshot_entries, g_free);
   snapshot_count = 0;
   g_clear_pointer(&directory_connection_layout, g_free);
   directory_connection_layout_count = 0;
   directory_geo_shutdown();

   if (local_vfo_token) {
      event_off_token(local_vfo_token);
   }
   local_vfo_token = 0;

   if (connection_token) {
      event_off_token(connection_token);
   }
   connection_token = NULL;

   if (directory_token) {
      event_off_token(directory_token);
   }

   if (show_token) {
      event_off_token(show_token);
   }

   if (failure_token) {
      event_off_token(failure_token);
   }
   failure_token = 0;
   g_clear_pointer(&receiver_failure, g_free);
   directory_token = show_token = 0;

   download_status = download_spinner = NULL;
   cluster_tune_button = NULL;

   if (directory_page) {
      gtk_widget_destroy(directory_page);
   }
   directory_page = NULL;
   g_clear_object(&directory_filter);
   g_clear_object(&directory_store);
}
