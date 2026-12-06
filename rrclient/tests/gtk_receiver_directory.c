// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include <assert.h>
#include <glib.h>
static const char *test_db;
static char *test_preferences_path(void) {
   return g_strconcat(test_db, ".preferences", NULL);
}
#define RR_DIRECTORY_TEST_PREFERENCES_PATH test_preferences_path
#include <rrclient/receiver.directory.c>
/* Standalone tests run their core scheduler on GLib's default context. */
GMainContext *rrclient_core_context(void) {
   return g_main_context_default();
}

/* Mimic persistent client settings in the browser-only fixture. */
static char *connected_preference_test;
char *rrclient_database_setting_get(const char *key) {
   return !strcmp(key, "receiver-directory.connected-expanded") && connected_preference_test ? g_strdup(connected_preference_test) : NULL;
}
bool rrclient_database_setting_set(const char *key, const char *value) {
   if (strcmp(key, "receiver-directory.connected-expanded")) {
      return false;
   }
   g_free(connected_preference_test);
   connected_preference_test = g_strdup(value);
   return true;
}
#include <rrclient/gtk/gtk.receiver-directory.c>
time_t now = 1792080000;

static unsigned connects;
static unsigned local_connects;
static void local_bridge_request(const rr_event_message_t *message, void *unused) {
   (void)unused;
   assert(message && message->payload && message->length == sizeof(rrclient_local_bridge_lifecycle_request_t));
   const rrclient_local_bridge_lifecycle_request_t *req = message->payload;
   assert(!strcmp(req->url, "http://a.invalid:8073"));
   assert(!strcmp(req->driver, "kiwi") && !req->disconnect);
   ++local_connects;
}

/* Browser-only fixture: remote connections and local bridge operations are
 * absent; the directory parser, filtering and persistence remain real. */
GtkWidget *main_window, *main_notebook;
void rrclient_receiver_catalog_init(void) {
}
void rrclient_receiver_catalog_shutdown(void) {
}
bool rrclient_local_bridge_ui_connected(const char *url) {
   (void)url;
   return false;
}
bool rrclient_local_bridge_ui_connecting(const char *url) {
   (void)url;
   return false;
}
bool rrclient_local_bridge_ui_reconnecting(const char *url) {
   (void)url;
   return false;
}
static gboolean test_cluster_sdr;
static gboolean test_cluster_room;
static unsigned room_join_requests, room_part_requests;
static char joined_profile[128], joined_room[128];
void gtk_resources_foreach_sdr_room(GtkCatalogSdrRoomVisit visit, void *user) {
   if (test_cluster_room && visit) {
      visit("localhost", "#sdr-7d07e92c", "N0CALL Radio Server", user);
   }
}
void gtk_resources_foreach_sdr_device(GtkCatalogSdrVisit visit, void *user) {
   if (test_cluster_sdr && visit) {
      visit("localhost", "rtl0", "0000TEST", "RTL2832", "11111111-1111-4111-8111-111111111111", "N0CALL Radio Server", user);
   }
}
void gtk_resources_ensure_sdr_inventory(void) {
}
void gtk_local_sdr_dialog_show(void) {
}
bool rrclient_sdr_local_running(void) {
   return false;
}
const char *rrclient_sdr_local_serial(void) {
   return "0000TEST";
}
bool rrclient_receiver_is_connected(const char *url) {
   (void)url;
   return false;
}
bool rrclient_receiver_is_connected_any(const char *url) {
   (void)url;
   return false;
}
bool rrclient_receiver_disconnect(const char *url) {
   (void)url;
   return false;
}
rrconn_t *rrclient_connection_find(const char *profile) {
   (void)profile;
   return NULL;
}
bool gtk_admin_command_event(GtkWidget *status, const char *profile, const char *command, const char *tail, const char *target, dict *fields) {
   (void)status;
   (void)profile;
   (void)command;
   (void)tail;
   (void)target;
   (void)fields;
   return false;
}
bool rrclient_room_request_join_on_server(const char *profile, const char *room) {
   assert(!strcmp(profile, "localhost"));
   assert(!strcmp(room, "#sdr-7d07e92c"));
   g_strlcpy(joined_profile, profile, sizeof(joined_profile));
   g_strlcpy(joined_room, room, sizeof(joined_room));
   ++room_join_requests;
   return true;
}
bool rrclient_room_request_part_on_server(const char *profile, const char *room) {
   assert(!strcmp(profile, "localhost"));
   assert(!strcmp(room, "#sdr-7d07e92c"));
   ++room_part_requests;
   return true;
}
rrconn_t *rrclient_active_connection(void) {
   return NULL;
}
const char *rrclient_connection_name(const rrconn_t *connection) {
   (void)connection;
   return NULL;
}
int rrclient_connection_state(const char *profile) {
   (void)profile;
   return 0;
}
void gtk_chat_room_add(const char *room) {
   (void)room;
}
void gtk_chat_room_vfos_changed(const char *room) {
   (void)room;
}
const char *rrclient_room_iter(unsigned int index) {
   (void)index;
   return NULL;
}
bool rrclient_room_is_joined(const char *room) {
   (void)room;
   return false;
}
bool rrclient_room_is_joined_on_server(const char *profile, const char *room) {
   (void)profile;
   (void)room;
   return false;
}
bool ws_room_name_valid(const char *room) {
   return room && (room[0] == '#' || room[0] == '&') && room[1] && strlen(room) < 128;
}
bool rr_module_token_add(rr_event_token_t token) {
   return token != NULL;
}

bool rrclient_receiver_connect(const char *url, bool save) {
   assert(!strcmp(url, "http://a.invalid:8073") && !save);
   connects++;

   return true;
}

const char *cfg_get(const char *key) {
   return !strcmp(key, "receiver-directory.cache") ? test_db : "";
}
int cfg_get_int(const char *key, int fallback) {
   return !strcmp(key, "sdr.directory.recents") ? 10 : fallback;
}

void Log(logpriority_t priority, const char *subsystem, const char *format, ...) {
}

/* Deliver a real value-only directory snapshot through the two event domains,
 * as the production core does. No live HTTP/receiver transport is started. */
static void dispatch_immediately(event_dispatch_fn_t callback, void *arg, void *user) {
   (void)user;
   callback(arg);
}

static void directory_snapshot_reply(const rr_event_message_t *request, void *unused) {
   (void)request;
   (void)unused;
   size_t count = receiver_directory_count();
   size_t length = sizeof(rr_receiver_directory_snapshot_header_t) + count * sizeof(rr_receiver_directory_snapshot_row_t);
   guint8 *payload = g_malloc0(length);
   rr_receiver_directory_snapshot_header_t *header = (void *)payload;
   header->count = (uint32_t)count;
   rr_receiver_directory_snapshot_row_t *rows = (void *)(payload + sizeof(*header));
   for (size_t i = 0; i < count; ++i) {
      const receiver_directory_entry_t *src = receiver_directory_receiver(i);
      rr_receiver_directory_snapshot_row_t *dst = &rows[i];
#define COPY(name) g_strlcpy(dst->name, src->name ? src->name : "", sizeof(dst->name))
      COPY(driver);
      COPY(url);
      COPY(name);
      COPY(description);
      COPY(location);
      COPY(country);
      COPY(contact);
      COPY(antenna);
      COPY(hardware);
      COPY(grid);
      COPY(properties);
      COPY(local_state);
      COPY(local_reason);
#undef COPY
      dst->users = src->users;
      dst->users_max = src->users_max;
      dst->ext_api = src->ext_api;
      dst->offline = src->offline;
      dst->flagged = src->flagged;
      dst->deleted = src->deleted;
      dst->favorite = src->favorite;
      dst->last_seen = src->last_seen;
      dst->learned_at = src->learned_at;
      dst->state_updated = src->state_updated;
      dst->last_connected = src->last_connected;
      dst->low_hz = src->low_hz;
      dst->high_hz = src->high_hz;
   }
   rr_event_message_t response = {.name = "client.ui.receiver.snapshot", .payload = payload, .length = length};
   event_emit_message(&response);
   g_free(payload);
}

static void drain_directory(void) {
   for (unsigned tries = 0; tries < 1000; ++tries) {
      while (g_main_context_pending(NULL)) {
         g_main_context_iteration(NULL, FALSE);
      }
      if (directory_filter && !snapshot_pending && snapshot_count == receiver_directory_count()) {
         return;
      }
      g_usleep(1000);
   }
   assert(!"GTK receiver directory snapshot did not arrive");
}

static gboolean select_receiver_row(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer user) {
   (void)user;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   if (index != 0) {
      return FALSE;
   }
   gtk_tree_view_expand_to_path(GTK_TREE_VIEW(directory_tree), path);
   gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree)), path);
   return TRUE;
}

/* Count only normal continent/country leaves, not Connected/Favorites copies. */
static gboolean count_receiver_leaf(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer data) {
   (void)path;
   guint index = G_MAXUINT;
   gtk_tree_model_get(model, iter, COL_INDEX, &index, -1);
   if (index >= snapshot_count) {
      return FALSE;
   }
   GtkTreeIter parent;
   char *group = NULL;
   if (gtk_tree_model_iter_parent(model, &parent, iter)) {
      gtk_tree_model_get(model, &parent, COL_GROUP, &group, -1);
   }
   if (!g_strcmp0(group, "4")) {
      ++*(unsigned *)data;
   }
   g_free(group);
   return FALSE;
}
static int visible_count(void) {
   unsigned count = 0;
   gtk_tree_model_foreach(GTK_TREE_MODEL(directory_filter), count_receiver_leaf, &count);
   return (int)count;
}
static int favorite_visible_count(void) {
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter group;
   if (!gtk_tree_model_get_iter_first(model, &group) || !gtk_tree_model_iter_next(model, &group)) {
      return -1;
   }
   char *kind = NULL;
   gtk_tree_model_get(model, &group, COL_GROUP, &kind, -1);
   assert(kind && !strcmp(kind, "1"));
   g_free(kind);
   return gtk_tree_model_iter_n_children(model, &group);
}
/* Verify filtered counts on the Continent / Country hierarchy. */
static void assert_country_matches(unsigned expected) {
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter continent;
   unsigned continents = 0, countries = 0;
   for (gboolean valid = gtk_tree_model_get_iter_first(model, &continent); valid; valid = gtk_tree_model_iter_next(model, &continent)) {
      char *kind = NULL, *region = NULL;
      gtk_tree_model_get(model, &continent, COL_GROUP, &kind, COL_LOCATION, &region, -1);
      if (g_strcmp0(kind, "3")) {
         g_free(kind);
         g_free(region);
         continue;
      }
      continents++;
      assert(!g_strcmp0(region, "Unknown"));
      GtkTreeIter country;
      for (gboolean sub = gtk_tree_model_iter_children(model, &country, &continent); sub; sub = gtk_tree_model_iter_next(model, &country)) {
         countries++;
         assert(gtk_tree_model_iter_n_children(model, &country) == (gint)expected);
         GtkTreeViewColumn *column = gtk_tree_view_get_column(GTK_TREE_VIEW(directory_tree), 1);
         GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(column));
         assert(cells && GTK_IS_CELL_RENDERER(cells->data));
         GtkCellRenderer *renderer = cells->data;
         rr_list_zebra_cell(column, renderer, model, &country, NULL);
         char *shown = NULL;
         g_object_get(renderer, "text", &shown, NULL);
         char *wanted = g_strdup_printf("Unknown (%u)", expected);
         assert(!g_strcmp0(shown, wanted));
         g_free(shown);
         g_free(wanted);
         g_list_free(cells);
      }
      g_free(kind);
      g_free(region);
   }
   assert(continents == (expected ? 1u : 0u));
   assert(countries == (expected ? 1u : 0u));
}

/* Metadata changes must update cells in place, not destroy/reinsert the
 * receiver rows (which would reset the cursor, selection and scroll state). */
static void count_deleted_row(GtkTreeModel *model, GtkTreePath *path, gpointer user) {
   (void)model;
   (void)path;
   ++*(unsigned *)user;
}
static void assert_in_place_edit(const char *url, gboolean favorite) {
   GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter iter;
   assert(gtk_tree_selection_get_selected(selection, NULL, &iter));
   GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
   GtkTreeRowReference *ref = gtk_tree_row_reference_new(model, path);
   assert(ref);
   gtk_tree_path_free(path);
   unsigned deleted = 0;
   gulong handler = g_signal_connect(directory_store, "row-deleted", G_CALLBACK(count_deleted_row), &deleted);
   gtk_widget_grab_focus(directory_tree);
   assert(gtk_widget_has_focus(directory_tree));
   if (favorite) {
      assert(receiver_directory_set_favorite(url, TRUE));
   } else {
      assert(receiver_directory_set_state(url, "good", "Verified by operator"));
   }
   drain_directory();
   assert(!deleted);
   assert(gtk_tree_row_reference_valid(ref));
   GtkTreePath *new_path = gtk_tree_row_reference_get_path(ref);
   assert(new_path && gtk_tree_selection_path_is_selected(selection, new_path));
   assert(gtk_widget_has_focus(directory_tree));
   gtk_tree_path_free(new_path);
   gtk_tree_row_reference_free(ref);
   g_signal_handler_disconnect(directory_store, handler);
}

int main(int argc, char **argv) {
   assert(argc == 2);
   test_db = argv[1];
   event_init();
   assert(event_domain_register("core", dispatch_immediately, NULL));
   assert(event_domain_register("gtk", dispatch_immediately, NULL));
   assert(event_on_message_domain_token("client.receiver.snapshot.request", directory_snapshot_reply, NULL, "core"));
   assert(event_on_message_domain_token(RRCLIENT_LOCAL_BRIDGE_LIFECYCLE_REQUEST, local_bridge_request, NULL, "core"));
   gtk_init(&argc, &argv);
   main_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
   main_notebook = gtk_notebook_new();
   gtk_container_add(GTK_CONTAINER(main_window), main_notebook);
   gtk_widget_show_all(main_window);
   g_unsetenv("RRCLIENT_RECEIVER_DIRECTORY_URL");
   const char *data = "{\"schema\":1,\"receivers\":["
                      "{\"url\":\"http://a.invalid:8073/\",\"name\":\"<b>Receiver "
                      "A</b>\",\"loc\":\"North\",\"contact\":\"sysop@example.invalid\",\"ext_api\":2,\"bands\":[10000,30000000]},"
                      "{\"url\":\"http://b.invalid:8073/\",\"name\":\"Receiver B\",\"loc\":\"South\",\"ext_api\":4},"
                      "{\"url\":\"http://limited.invalid/\",\"name\":\"API Limited\",\"ext_api\":1,\"users_max\":4},"
                      "{\"url\":\"http://web.invalid/\",\"ext_api\":0},"
                      "{\"url\":\"http://unknown.invalid/\"},"
                      "{\"url\":\"http://offline.invalid/\",\"ext_api\":4,\"offline\":true}]}";
   char *path = g_strconcat(test_db, ".json", NULL);
   assert(g_file_set_contents(path, data, -1, NULL));
   assert(receiver_directory_import(path));
   gtk_receiver_directory_init();
   event_emit("client.receiver-directory.show", NULL, NULL);
   drain_directory();
   assert(directory_page && visible_count() == 3 && !receiver_directory_busy());
   assert(!strcmp(directory_continent("Argentina"), "South America"));
   assert(!strcmp(directory_continent("Canada"), "North America"));
   /* Different catalog spellings must share one geographic group key. */
   /* Preserve full names and a safe unlabeled fallback for incomplete
    * US directory records; standalone city words must not imply states. */
   char *state = directory_region("United States", "Ripley, WV, USA");
   assert(state && !strcmp(state, "West Virginia"));
   g_free(state);
   state = directory_region("United States", "Portland; OR; United States");
   assert(state && !strcmp(state, "Oregon"));
   g_free(state);
   state = directory_region("United States", "WV");
   assert(state && !strcmp(state, "West Virginia"));
   g_free(state);
   assert(!directory_region("United States", "Washington"));
   assert(!directory_region("United States", "New York"));
   assert(!directory_region("United States", "Somewhere"));
   assert(!directory_region("United States", "Portland"));
   assert(!strcmp(directory_canonical_country("United States"), "United States"));
   assert(!strcmp(directory_canonical_country("United States of America"), "United States"));
   assert(!strcmp(directory_canonical_country("usa"), "United States"));
   assert(!strcmp(directory_canonical_country("US"), "United States"));
   assert(!strcmp(directory_canonical_country("U.S.A."), "United States"));
   assert(!strcmp(directory_canonical_country("Canada"), "Canada"));
   assert(!strcmp(directory_canonical_country("United Kingdom"), "United Kingdom"));
   assert(!strcmp(directory_continent("Japan"), "Asia"));
   assert(!strcmp(directory_continent("Australia"), "Oceania"));
   assert(!strcmp(directory_continent("Germany"), "Europe"));
   assert(!strcmp(directory_continent("South Africa"), "Africa"));
   assert(!strcmp(directory_continent("Not a real country"), "Unknown"));
   /* Connected/Favorites stay pinned and visible while geographic groups
    * are collapsed on first display. */
   GtkTreeModel *initial_model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter first_group;
   assert(gtk_tree_model_get_iter_first(initial_model, &first_group));
   char *first_name = NULL;
   gtk_tree_model_get(initial_model, &first_group, COL_LOCATION, &first_name, -1);
   assert(!g_strcmp0(first_name, "Connected SDRs"));
   g_free(first_name);
   assert(gtk_tree_model_iter_next(initial_model, &first_group));
   gtk_tree_model_get(initial_model, &first_group, COL_LOCATION, &first_name, -1);
   assert(!g_strcmp0(first_name, "Favorites"));
   g_free(first_name);
   assert(gtk_tree_model_iter_next(initial_model, &first_group));
   GtkTreePath *first_path = gtk_tree_model_get_path(initial_model, &first_group);
   assert(!gtk_tree_view_row_expanded(GTK_TREE_VIEW(directory_tree), first_path));
   gtk_tree_path_free(first_path);
   /* Walk all levels of the sorted/filtered model and select receiver #0.
    * Group headings have COL_INDEX=G_MAXUINT; URLs are canonicalized. */
   GtkTreeModel *view_model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   gtk_tree_model_foreach(view_model, select_receiver_row, NULL);
   const receiver_directory_entry_t *chosen = selected_receiver();
   assert(chosen && !strcmp(chosen->name, "<b>Receiver A</b>"));
   assert(gtk_widget_get_sensitive(favorite_button) && gtk_widget_get_sensitive(connect_button));
   assert_in_place_edit("http://a.invalid:8073/", TRUE);
   /* Favorites is a separate top-level group, above every country.
    * Its child is filtered in without tearing down the country row. */
   GtkTreeModel *favorite_model = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter favorite_parent;
   assert(gtk_tree_model_get_iter_first(favorite_model, &favorite_parent));
   char *favorite_name = NULL;
   gtk_tree_model_get(favorite_model, &favorite_parent, COL_LOCATION, &favorite_name, -1);
   assert(!g_strcmp0(favorite_name, "Connected SDRs"));
   g_free(favorite_name);
   assert(gtk_tree_model_iter_next(favorite_model, &favorite_parent));
   gtk_tree_model_get(favorite_model, &favorite_parent, COL_LOCATION, &favorite_name, -1);
   assert(!g_strcmp0(favorite_name, "Favorites"));
   g_free(favorite_name);
   assert(gtk_tree_model_iter_n_children(favorite_model, &favorite_parent) == 1);
   GtkTreeIter ungrouped;
   assert(gtk_tree_model_iter_children(favorite_model, &ungrouped, &favorite_parent));
   char *ungrouped_name = NULL, *ungrouped_kind = NULL;
   gtk_tree_model_get(favorite_model, &ungrouped, COL_LOCATION, &ungrouped_name, COL_GROUP, &ungrouped_kind, -1);
   assert(!g_strcmp0(ungrouped_name, "Ungrouped"));
   assert(!g_strcmp0(ungrouped_kind, "1.6"));
   g_free(ungrouped_name);
   g_free(ungrouped_kind);
   assert(gtk_tree_model_iter_n_children(favorite_model, &ungrouped) == 1);
   GtkTreeIter bare_favorite;
   assert(gtk_tree_model_iter_children(favorite_model, &bare_favorite, &ungrouped));
   char *favorite_url = NULL;
   gtk_tree_model_get(favorite_model, &bare_favorite, COL_URL, &favorite_url, -1);
   assert(!g_strcmp0(favorite_url, "http://a.invalid:8073"));
   g_free(favorite_url);
   GtkTreePath *ungrouped_path = gtk_tree_model_get_path(favorite_model, &ungrouped);
   assert(gtk_tree_view_row_expanded(GTK_TREE_VIEW(directory_tree), ungrouped_path));
   gtk_tree_path_free(ungrouped_path);
   /* Named groups are siblings of Ungrouped, never parents of loose
    * favorites. Filter and sort must preserve that tree depth. */
   assert(rr_receiver_favorite_group_create("DX"));
   populate();
   /* populate() rebuilds the GtkTreeStore; refresh iterators before use. */
   assert(gtk_tree_model_get_iter_first(favorite_model, &favorite_parent));
   assert(gtk_tree_model_iter_next(favorite_model, &favorite_parent));
   assert(gtk_tree_model_iter_n_children(favorite_model, &favorite_parent) == 2);
   assert(gtk_tree_model_iter_children(favorite_model, &ungrouped, &favorite_parent));
   assert(gtk_tree_model_iter_next(favorite_model, &ungrouped));
   gtk_tree_model_get(favorite_model, &ungrouped, COL_LOCATION, &ungrouped_name, -1);
   assert(!g_strcmp0(ungrouped_name, "Ungrouped"));
   g_free(ungrouped_name);
   assert(gtk_tree_model_iter_n_children(favorite_model, &ungrouped) == 1);
   assert(rr_receiver_favorite_group_delete("DX"));
   populate();
   assert(gtk_tree_model_get_iter_first(favorite_model, &favorite_parent));
   assert(gtk_tree_model_iter_next(favorite_model, &favorite_parent));
   assert(gtk_tree_model_iter_n_children(favorite_model, &favorite_parent) == 1);
   /* Sorting by a leaf field must not move Favorites below a continent
    * or reverse the pinned top-level hierarchy. */
   GtkTreeViewColumn *by_name = gtk_tree_view_get_column(GTK_TREE_VIEW(directory_tree), 3);
   gtk_tree_view_column_clicked(by_name);
   gtk_tree_view_column_clicked(by_name);
   GtkTreeIter top_after_sort;
   assert(gtk_tree_model_get_iter_first(favorite_model, &top_after_sort));
   char *first_after_sort = NULL;
   gtk_tree_model_get(favorite_model, &top_after_sort, COL_LOCATION, &first_after_sort, -1);
   assert(!g_strcmp0(first_after_sort, "Connected SDRs"));
   g_free(first_after_sort);
   assert(selected_receiver() && selected_receiver()->favorite);
   assert(!strcmp(gtk_button_get_label(GTK_BUTTON(favorite_button)), "Remove from favorites"));
   assert_in_place_edit("http://a.invalid:8073/", FALSE);
   assert(selected_receiver() && !strcmp(selected_receiver()->local_state, "good"));
   connect_clicked(NULL, NULL);
   assert(local_connects == 1 && connects == 0);
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(directory_details));
   GtkTextIter first, last;
   gtk_text_buffer_get_bounds(buffer, &first, &last);
   char *text = gtk_text_buffer_get_text(buffer, &first, &last, FALSE);
   assert(strstr(text, "<b>Receiver A</b>") && strstr(text, "sysop@example.invalid") && strstr(text, "30000000"));
   g_free(text);
   assert(receiver_directory_set_state("http://a.invalid:8073/", "unreachable", "Test failure"));
   drain_directory();
   assert(visible_count() == 2);
   assert(favorite_visible_count() == 1); /* Still in Favorites. */
   assert(receiver_directory_set_state("http://a.invalid:8073/", "restricted", "Operator restriction"));
   drain_directory();
   assert(visible_count() == 2);
   assert(favorite_visible_count() == 1); /* A local restriction must not hide a favorite. */
   assert(receiver_directory_set_state("http://a.invalid:8073/", "unknown", "Cleared"));
   drain_directory();
   assert(visible_count() == 3);
   /* Unchecked retains API-limited receivers but hides offline, web-only,
    * unknown-policy and marked entries. Checked shows all for inspection. */
   assert(!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(show_unavailable)));
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(show_unavailable), TRUE);
   assert(visible_count() == 6);
   assert_country_matches(6);
   assert(favorite_visible_count() == 1);
   gtk_entry_set_text(GTK_ENTRY(search_entry), "south");
   filter_changed(NULL, NULL);
   assert(visible_count() == 1);
   assert_country_matches(1);
   gtk_entry_set_text(GTK_ENTRY(search_entry), "sysop@example.invalid");
   filter_changed(NULL, NULL);
   assert(visible_count() == 1);
   gtk_entry_set_text(GTK_ENTRY(search_entry), "no-such-receiver-987");
   filter_changed(NULL, NULL);
   assert(visible_count() == 0);
   assert_country_matches(0);
   gtk_entry_set_text(GTK_ENTRY(search_entry), "");
   filter_changed(NULL, NULL);
   assert(visible_count() == 6);
   assert_country_matches(6);
   // Local and cluster USB devices occupy fixed slots above continents.
   // The server's advertised name, not its localhost connection profile,
   // must be displayed while requests still route through localhost.
   test_cluster_sdr = TRUE;
   test_cluster_room = TRUE;
   if (!local_sdr_devices) {
      local_sdr_devices = g_ptr_array_new_with_free_func(local_sdr_device_free);
   }
   LocalSdrDevice *usb = g_new0(LocalSdrDevice, 1);
   usb->serial = g_strdup("0000TEST");
   usb->model = g_strdup("RTL2832");
   g_ptr_array_add(local_sdr_devices, usb);
   directory_connection_layout_count = 0;
   populate();
   GtkTreeModel *ordered = gtk_tree_view_get_model(GTK_TREE_VIEW(directory_tree));
   GtkTreeIter top;
   assert(gtk_tree_model_get_iter_first(ordered, &top));
   assert(gtk_tree_model_iter_next(ordered, &top)); /* Favorites */
   /* Only a successful connection should populate Recent SDRs. */
   assert(receiver_directory_record_connection("http://a.invalid:8073/"));
   drain_directory();
   assert(gtk_tree_model_get_iter_first(ordered, &top));
   assert(gtk_tree_model_iter_next(ordered, &top)); /* Favorites */
   assert(gtk_tree_model_iter_next(ordered, &top)); /* Recent SDRs */
   char *recent_title = NULL;
   gtk_tree_model_get(ordered, &top, COL_LOCATION, &recent_title, -1);
   assert(!g_strcmp0(recent_title, "Recent SDRs"));
   g_free(recent_title);
   GtkTreeIter recent_entry;
   assert(gtk_tree_model_iter_children(ordered, &recent_entry, &top));
   char *recent_url = NULL;
   gtk_tree_model_get(ordered, &recent_entry, COL_URL, &recent_url, -1);
   assert(!g_strcmp0(recent_url, "http://a.invalid:8073"));
   g_free(recent_url);
   assert(gtk_tree_model_iter_next(ordered, &top)); /* Local SDRs */
   char *title = NULL;
   gtk_tree_model_get(ordered, &top, COL_LOCATION, &title, -1);
   assert(!g_strcmp0(title, "Local SDRs"));
   g_free(title);
   assert(gtk_tree_model_iter_next(ordered, &top)); /* Cluster SDRs */
   gtk_tree_model_get(ordered, &top, COL_LOCATION, &title, -1);
   assert(!g_strcmp0(title, "Cluster SDRs"));
   g_free(title);
   GtkTreeIter room_row;
   assert(gtk_tree_model_iter_children(ordered, &room_row, &top));
   guint room_kind = G_MAXUINT;
   char *advertised_room = NULL, *advertised_profile = NULL;
   gtk_tree_model_get(ordered, &room_row, COL_INDEX, &room_kind, COL_URL, &advertised_room, COL_PROFILE, &advertised_profile, -1);
   assert(room_kind == DIRECTORY_CLUSTER_ROOM_INDEX);
   assert(!g_strcmp0(advertised_room, "#sdr-7d07e92c"));
   assert(!g_strcmp0(advertised_profile, "localhost"));
   GtkTreeSelection *room_selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(directory_tree));
   gtk_tree_selection_unselect_all(room_selection);
   gtk_tree_selection_select_iter(room_selection, &room_row);
   connect_clicked(NULL, NULL);
   assert(room_join_requests == 1 && room_part_requests == 0);
   assert(!strcmp(joined_profile, "localhost"));
   assert(!strcmp(joined_room, "#sdr-7d07e92c"));
   assert(local_connects == 1 && connects == 0);
   g_free(advertised_room);
   g_free(advertised_profile);
   GtkTreeIter hardware = room_row;
   assert(gtk_tree_model_iter_next(ordered, &hardware));
   char *label = NULL, *route = NULL;
   gtk_tree_model_get(ordered, &hardware, COL_NAME, &label, COL_PROFILE, &route, -1);
   assert(strstr(label, "N0CALL Radio Server"));
   assert(!g_strcmp0(route, "localhost"));
   g_free(label);
   g_free(route);
   test_cluster_sdr = FALSE;
   test_cluster_room = FALSE;
   // No URL configured: repeated opening/filtering causes zero fetches.
   event_emit("client.receiver-directory.show", NULL, NULL);
   assert(!receiver_directory_busy());
   gtk_receiver_directory_shutdown();
   assert(!directory_page);
   receiver_directory_shutdown();
   char *preferences_file = test_preferences_path();
   g_unlink(preferences_file);
   g_free(preferences_file);
   event_emit("client.receiver-directory.show", NULL, NULL);
   assert(!directory_page);
   event_shutdown();
   g_unlink(path);
   g_free(path);
   puts("PASS: GTK directory filters policy/offline/local failures, searches metadata, displays literal details and tears down cleanly");
}
