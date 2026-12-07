#include <rrclient/gtk.status-log.h>
#include <sys/stat.h>
#include "gtk.toolbar-icons.h"
#include <rrclient/config.layers.h>
#include <rrclient/database.h>
#include <rrclient/identity.store.h>
#include <rrclient/media.direct.h>
#include <rrclient/gtk/gtk.serverpick.h>
//
// rrclient/gtk/gtk.serveredit.c: Server editor
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrclient/gtk/gtk.core.h>
#include "gtk.floating-panel.h"

extern GtkWidget *main_window, *main_notebook;
static RRFloatPanel *server_editor_panel;
static char *server_editor_default_network;
static GtkWidget *server_editor_frame;

static void server_editor_frame_destroyed(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   server_editor_frame = NULL;
   g_clear_pointer(&server_editor_default_network, g_free);
}

static void server_editor_close(gpointer unused) {
   (void)unused;
   RRFloatPanel *panel = server_editor_panel;
   server_editor_panel = NULL;
   server_editor_frame = NULL;

   if (panel) {
      rr_floating_panel_destroy(panel);
   }
}

extern dict *cfg;

typedef rr_url_transport_t server_proto_t;

typedef struct serverlist {
   char *name; // friendly name
   char *host; // host from URL
   int port;   // parsed port
   char *user; // optional user
   char *pass; // optional pass
   server_proto_t proto;
   struct serverlist *next;
} serverlist_t;

bool server_parse_url(const char *url, char *host, int *port, char *user, char *pass, server_proto_t *proto) {
   rr_server_url_t parsed;

   if (!rr_server_url_parse(url, &parsed) || strlen(parsed.host) >= 256) {
      return false;
   }
   snprintf(host, 256, "%s", parsed.host);
   *port = parsed.port;
   *proto = parsed.transport;
   user[0] = pass[0] = '\0';

   return true;
}

serverlist_t *serverlist_add(const char *name, const char *url) {
   serverlist_t *sp = malloc(sizeof(serverlist_t));

   if (!sp) {
      return NULL;
   }
   memset(sp, 0, sizeof(*sp));

   char host[256];
   int port = -1;
   char user[HTTP_USER_LEN];
   char pass[HTTP_PASS_LEN];
   server_proto_t proto;

   if (!server_parse_url(url, host, &port, user, pass, &proto)) {
      free(sp);

      return NULL;
   }
   sp->name = strdup(name ? name : "");
   sp->host = strdup(host);
   sp->port = port;
   sp->user = strdup(user);
   sp->pass = strdup(pass);
   sp->proto = proto;
   sp->next = NULL;

   if (!sp->name || !sp->host || !sp->user || !sp->pass) {
      free(sp->name);
      free(sp->host);
      free(sp->user);
      free(sp->pass);
      free(sp);

      return NULL;
   }

   return sp;
}

void serverlist_free(serverlist_t *sp) {
   if (!sp) {
      return;
   }
   free(sp->name);
   free(sp->host);
   free(sp->user);
   free(sp->pass);
   free(sp);
}

// --- lookup helpers ---

serverlist_t *serverlist_find_by_name(serverlist_t *head, const char *name) {
   for (serverlist_t *sp = head; sp; sp = sp->next) {
      if (strcmp(sp->name, name) == 0) {
         return sp;
      }
   }

   return NULL;
}

serverlist_t *serverlist_find_by_url(serverlist_t *head, const char *url) {
   char host[256], user[HTTP_USER_LEN], pass[HTTP_PASS_LEN];
   int port = -1;
   server_proto_t proto;

   if (!server_parse_url(url, host, &port, user, pass, &proto)) {
      return NULL;
   }

   for (serverlist_t *sp = head; sp; sp = sp->next) {
      if (sp->port == port && sp->proto == proto && strcmp(sp->host, host) == 0 && strcmp(sp->user, user) == 0 && strcmp(sp->pass, pass) == 0) {
         return sp;
      }
   }

   return NULL;
}

typedef struct {
   char *profile;
   GtkWidget *profile_entry, *certificate, *network, *proxy;
   bool creating;
   GtkWidget *fields[5];
   char *initial[5];
   GtkWidget *error, *direct, *auto_connect, *tls_hostname, *tls_tofu, *node_name;
   bool initial_direct, initial_auto_connect, initial_tls_hostname, initial_tls_tofu;
} GtkServerEditor;

static void editor_refresh_certificates(GtkServerEditor *editor) {
   if (!editor || !editor->certificate) {
      return;
   }
   char *selected = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->certificate)));

   if (!selected && editor->profile) {
      selected = g_strdup(get_server_property(editor->profile, "client.identity.path"));
   }
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(editor->certificate));
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->certificate), "", "No certificate");
   gchar *dir = g_build_filename(g_get_user_config_dir(), "rustyrig", "identity", NULL);
   GDir *folder = g_dir_open(dir, 0, NULL);
   const char *filename;

   if (folder) {
      while ((filename = g_dir_read_name(folder))) {
         if (!g_str_has_suffix(filename, ".pem")) {
            continue;
         }
         gchar *path = g_build_filename(dir, filename, NULL);
         /* Match the identity manager's human-readable key labels while retaining the full path as the persisted combo-box ID. */
         gchar *label = rrclient_identity_display_name(path);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->certificate), path, label);
         g_free(label);
         g_free(path);
      }
      g_dir_close(folder);
   }
   g_free(dir);

   if (!selected || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->certificate), selected)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(editor->certificate), 0);
   }
   g_free(selected);
}

static void server_editor_manage_keys(GtkButton *button, gpointer data) {
   (void)button;
   rrclient_gtk_open_key_manager();
   editor_refresh_certificates(data);
}

static void editor_refresh_networks(GtkServerEditor *editor) {
   if (!editor || !editor->network) {
      return;
   }
   gchar *previous = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(editor->network));
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(editor->network));
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->network), "", "Ungrouped");
   int rank = 0;
   const char *key;
   char *value;
   while ((rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (!g_str_has_prefix(key, "network:") || !g_str_has_suffix(key, ".servers")) {
         continue;
      }
      gsize length = strlen(key) - strlen("network:") - strlen(".servers");
      gchar *group = g_strndup(key + strlen("network:"), length);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->network), group, group);

      if (!previous && !editor->creating && editor->profile) {
         gchar **members = g_strsplit_set(value ? value : "", ", \t\r\n", -1);

         for (gsize i = 0; members[i]; i++) {
            if (!strcmp(members[i], editor->profile)) {
               previous = g_strdup(group);
               break;
            }
         }

         g_strfreev(members);
      }
      g_free(group);
   }

   if (!previous || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->network), !strcmp(previous, "Ungrouped") ? "" : previous)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(editor->network), 0);
   }
   g_free(previous);
}

void gtk_server_editor_refresh_networks(void) {
   if (server_editor_frame) {
      GtkServerEditor *editor = g_object_get_data(G_OBJECT(server_editor_frame), "rr-server-editor");
      editor_refresh_networks(editor);
   }
}

static void proxy_add_option(const char *name, const char *url, void *data) {
   GtkComboBoxText *combo = GTK_COMBO_BOX_TEXT(data);
   gtk_combo_box_text_append(combo, url, name);
}

static void proxy_editor_clicked(GtkButton *button, gpointer data) {
   (void)button;
   GtkServerEditor *editor = data;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Proxies", NULL, GTK_DIALOG_MODAL, "_Close", GTK_RESPONSE_CLOSE, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_box_pack_start(GTK_BOX(area), grid, TRUE, TRUE, 0);
   GtkWidget *name = gtk_entry_new(), *url = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Proxy name");
   gtk_entry_set_placeholder_text(GTK_ENTRY(url), "socks5://host:port");
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Name"), 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), name, 1, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("URL"), 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), url, 1, 1, 1, 1);
   GtkWidget *save = gtk_dialog_add_button(GTK_DIALOG(dialog), "Save proxy", 1);
   GtkWidget *remove = gtk_dialog_add_button(GTK_DIALOG(dialog), "Delete proxy", 2);
   (void)save;
   (void)remove;
   GtkWidget *status = gtk_label_new("");
   rr_gtk_status_watch(status,"gtk.serveredit.proxy",LOG_INFO);
   gtk_grid_attach(GTK_GRID(grid), status, 0, 3, 2, 1);
   /* Dialog actions use response IDs, keeping editing modal and explicit. */

   gtk_widget_show_all(dialog);
   while (true) {
      gint response = gtk_dialog_run(GTK_DIALOG(dialog));

      if (response == GTK_RESPONSE_CLOSE || response == GTK_RESPONSE_DELETE_EVENT) {
         break;
      }
      const char *n = gtk_entry_get_text(GTK_ENTRY(name));
      const char *u = gtk_entry_get_text(GTK_ENTRY(url));

      if (!*n || (response != 2 && !*u)) {
         gtk_label_set_text(GTK_LABEL(status), "Enter a name and proxy URL.");
         continue;
      }
      bool ok = response == 2 ? rrclient_database_proxy_delete(n) : rrclient_database_proxy_set(n, u);
      gtk_label_set_text(GTK_LABEL(status), ok ? "Saved." : "Database update failed.");

      if (ok) {
         gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(editor->proxy));
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->proxy), "", "None");
         rrclient_database_proxy_foreach(proxy_add_option, editor->proxy);
         gtk_combo_box_set_active(GTK_COMBO_BOX(editor->proxy), 0);
      }
   }
   gtk_widget_destroy(dialog);
}

static const char *editor_keys[] = {"server.url", "server.user", "server.pass", "server.proxy", "autojoin"};

/* Existing profiles may still contain the old editor's separate rig list. */
static char *server_editor_rooms(const char *rooms, const char *rig_rooms) {
   gchar *combined = g_strjoin(" ", rooms ? rooms : "", rig_rooms ? rig_rooms : "", NULL);
   gchar **tokens = g_strsplit_set(combined, ", \t\r\n", -1);
   GString *result = g_string_new("");
   GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

   for (unsigned i = 0; tokens[i]; i++) {
      if (!*tokens[i]) {
         continue;
      }
      char *key = g_ascii_strdown(tokens[i], -1);

      if (g_hash_table_contains(seen, key)) {
         g_free(key);
         continue;
      }
      g_hash_table_add(seen, key);

      if (result->len) {
         g_string_append_c(result, ' ');
      }
      g_string_append(result, tokens[i]);
   }

   g_hash_table_destroy(seen);
   g_strfreev(tokens);
   g_free(combined);

   return g_string_free(result, FALSE);
}

static void server_editor_free(gpointer data) {
   GtkServerEditor *editor = data;

   for (unsigned i = 0; i < G_N_ELEMENTS(editor_keys); i++) {
      g_free(editor->initial[i]);
   }

   g_free(editor->profile);
   g_free(editor);
}

static gboolean server_editor_escape(GtkWidget *widget, GdkEventKey *event, gpointer unused) {
   (void)widget;
   (void)unused;

   if (event->keyval != GDK_KEY_Escape) {
      return FALSE;
   }
   server_editor_close(NULL);

   return TRUE;
}

static void server_editor_save(GtkButton *button, gpointer data) {
   (void)button;
   GtkWidget *window = GTK_WIDGET(data);
   GtkServerEditor *editor = g_object_get_data(G_OBJECT(window), "rr-server-editor");
   char *normalized = rrclient_database_normalize_url(gtk_entry_get_text(GTK_ENTRY(editor->fields[0])));
   gtk_entry_set_text(GTK_ENTRY(editor->fields[0]), normalized);
   g_free(normalized);
   const char *profile = editor->creating ? gtk_entry_get_text(GTK_ENTRY(editor->profile_entry)) : editor->profile;

   if (!profile || !*profile || strspn(profile, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != strlen(profile)) {
      gtk_label_set_text(GTK_LABEL(editor->error), "Enter a profile name using letters, digits, _ or -.");

      return;
   }

   if (!cfg) {
      gtk_label_set_text(GTK_LABEL(editor->error), "Client configuration is not loaded.");

      return;
   }

   if (editor->creating) {
      char *key = g_strdup_printf("server:%s.server.url", profile);
      bool exists = dict_get(cfg, key, NULL) != NULL;
      g_free(key);

      if (exists) {
         gtk_label_set_text(GTK_LABEL(editor->error), "A server with that name already exists.");

         return;
      }
   }
   rr_server_url_t endpoint;

   if (!rr_server_url_parse(gtk_entry_get_text(GTK_ENTRY(editor->fields[0])), &endpoint)) {
      gtk_label_set_text(GTK_LABEL(editor->error), "Enter a valid WS, WSS, IRC or IRCS URL.");

      return;
   }
   char *rooms = server_editor_rooms(gtk_entry_get_text(GTK_ENTRY(editor->fields[4])), NULL);
   gtk_entry_set_text(GTK_ENTRY(editor->fields[4]), rooms);
   g_free(rooms);
   bool rooms_changed = strcmp(gtk_entry_get_text(GTK_ENTRY(editor->fields[4])), editor->initial[4]) != 0;
   const char *node_name = gtk_entry_get_text(GTK_ENTRY(editor->node_name));

   if (*node_name) {
      const char *dot = strchr(node_name, '.');

      if (!dot || dot == node_name || !dot[1] || strlen(node_name) >= 254 || node_name[strlen(node_name) - 1] == '.' ||
          strspn(node_name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(node_name)) {
         gtk_label_set_text(GTK_LABEL(editor->error), "Node Name must be station.domain (e.g. dsmiia00.ham.example.net).");

         return;
      }
   }
   bool node_changed =
      !editor->creating &&
      g_ascii_strcasecmp(node_name, get_server_property(profile, "server.node-name") ? get_server_property(profile, "server.node-name") : "") != 0;
   bool ignore_hostname = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(editor->tls_hostname));
   bool tofu = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(editor->tls_tofu));

   for (unsigned i = 0; i < G_N_ELEMENTS(editor_keys); ++i) {
      const char *value = i == 3 ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->proxy)) : gtk_entry_get_text(GTK_ENTRY(editor->fields[i]));

      if (!value) {
         value = "";
      }

      if (editor->creating || strcmp(value, editor->initial[i])) {
         char key[640];
         snprintf(key, sizeof(key), "server:%s.%s", profile, editor_keys[i]);

         if (!rrclient_database_server_set(profile, editor_keys[i], value)) {
            char *message = g_strdup_printf("Unable to save %s to SQLite. See Client Log for details.", editor_keys[i]);
            gtk_label_set_text(GTK_LABEL(editor->error), message);
            g_free(message);

            return;
         }
      }
   }

   if (editor->creating || node_changed) {
      if (!rrclient_database_server_set(profile, "server.node-name", node_name)) {
         gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save expected node identity.");

         return;
      }
   }
   bool auto_connect = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(editor->auto_connect));
   if (editor->creating || auto_connect != editor->initial_auto_connect) {
      if (!rrclient_database_server_set(profile, "server.auto-connect", auto_connect ? "true" : "false")) {
         gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save Auto-Connect preference.");
         return;
      }
   }
   bool direct = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(editor->direct));

   if (editor->creating ? direct : direct != editor->initial_direct) {
      char key[640];
      snprintf(key, sizeof(key), "server:%s.media.direct.prefer", profile);

      if (!rrclient_database_server_set(profile, "media.direct.prefer", direct ? "true" : "false")) {
         return;
      }
      rrclient_direct_apply_preferences();
   }

   if (editor->creating || ignore_hostname != editor->initial_tls_hostname) {
      if (!rrclient_database_server_set(profile, "server.tls-ignore-hostname", ignore_hostname ? "true" : "false")) {
         gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save TLS hostname preference.");

         return;
      }
   }

   if (editor->creating || tofu != editor->initial_tls_tofu) {
      if (!rrclient_database_server_set(profile, "server.tls-trust-on-first-use", tofu ? "true" : "false")) {
         gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save self-signed trust policy.");

         return;
      }
   }
   /* Never erase a pinned identity simply because its IP/URL or hostname preference changed. An actual key change must go through the explicit fingerprint
    * approval flow, rather than silently disabling protection. */

   if (rooms_changed && !editor->creating) {
      char key[640];
      snprintf(key, sizeof(key), "server:%s.autojoin.rig", profile);

      if (!rrclient_database_server_set(profile, "autojoin.rig", "")) {
         return;
      }
   }
   const char *identity = gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->certificate));

   if (!rrclient_database_server_set(profile, "client.identity.path", identity ? identity : "")) {
      gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save certificate selection.");

      return;
   }
   const char *network = gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->network));

   if (!rrclient_database_server_move(profile, network ? network : "")) {
      gtk_label_set_text(GTK_LABEL(editor->error), "Unable to save network membership.");

      return;
   }
   gtk_server_picker_reload();
   server_editor_close(NULL);
}

void gtk_server_editor_set_default_network(const char *network) {
   g_free(server_editor_default_network);
   server_editor_default_network = g_strdup(network);
}

gboolean gtk_server_editor_is_open(void) {
   return server_editor_panel != NULL;
}

GtkWidget *gtk_show_server_editor(const char *profile) {
   if (server_editor_panel) {
      GtkServerEditor *current = server_editor_frame ? g_object_get_data(G_OBJECT(server_editor_frame), "rr-server-editor") : NULL;

      if (current && g_strcmp0(current->profile, profile) == 0) {
         rr_floating_panel_present(server_editor_panel);

         return server_editor_frame;
      }
      server_editor_close(NULL);
   }
   GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;

   if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
      return NULL;
   }
   server_editor_panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "serveredit", profile ? "Edit Server" : "New Server");

   if (!server_editor_panel) {
      return NULL;
   }
   rr_floating_panel_set_floating_only(server_editor_panel);
   rr_floating_panel_set_close_callback(server_editor_panel, server_editor_close, NULL);
   GtkWidget *window = rr_floating_panel_widget(server_editor_panel);
   server_editor_frame = window;
   g_signal_connect(window, "key-press-event", G_CALLBACK(server_editor_escape), NULL);
   g_signal_connect(window, "destroy", G_CALLBACK(server_editor_frame_destroyed), NULL);
   GtkServerEditor *editor = g_new0(GtkServerEditor, 1);
   editor->profile = g_strdup(profile);
   editor->creating = profile == NULL;
   g_object_set_data_full(G_OBJECT(window), "rr-server-editor", editor, server_editor_free);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(server_editor_panel)), grid, TRUE, TRUE, 0);
   editor->profile_entry = gtk_entry_new();
   gtk_entry_set_text(GTK_ENTRY(editor->profile_entry), profile ? profile : "");
   gtk_widget_set_sensitive(editor->profile_entry, editor->creating);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Profile name"), 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), editor->profile_entry, 1, 0, 1, 1);
   const char *labels[] = {"URL", "Username", "Password", "Proxy", "Rooms"};

   for (unsigned i = 0; i < G_N_ELEMENTS(editor_keys); i++) {
      const char *value = (profile ? get_server_property(profile, editor_keys[i]) : NULL);
      editor->initial[i] = i == 4 ? server_editor_rooms(value, profile ? get_server_property(profile, "autojoin.rig") : NULL) : g_strdup(value ? value : "");
      editor->fields[i] = gtk_entry_new();
      gtk_entry_set_text(GTK_ENTRY(editor->fields[i]), editor->initial[i]);
      gtk_entry_set_width_chars(GTK_ENTRY(editor->fields[i]), 48);
      gtk_entry_set_visibility(GTK_ENTRY(editor->fields[i]), i != 2);

      if (i == 0) {
         gtk_widget_set_tooltip_text(editor->fields[i], "RustyRig server: wss://server:4420/ws/\n"
                                                        "IRC server: irc://server:port or ircs://server:port");
      }

      if (i == 4) {
         gtk_entry_set_placeholder_text(GTK_ENTRY(editor->fields[i]), "#lobby #station-rig0 #hamradio");
         gtk_widget_set_tooltip_text(editor->fields[i], "Rooms to join, separated by spaces.");
      }
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new(labels[i]), 0, i + 1, 1, 1);

      if (i == 3) {
         editor->proxy = gtk_combo_box_text_new();
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->proxy), "", "None");
         rrclient_database_proxy_foreach(proxy_add_option, editor->proxy);

         if (!editor->initial[i][0] || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->proxy), editor->initial[i])) {
            gtk_combo_box_set_active(GTK_COMBO_BOX(editor->proxy), 0);
         }
         GtkWidget *proxy_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
         gtk_box_pack_start(GTK_BOX(proxy_row), editor->proxy, TRUE, TRUE, 0);
         GtkWidget *proxies = gtk_button_new_with_label("Proxies");
         g_signal_connect(proxies, "clicked", G_CALLBACK(proxy_editor_clicked), editor);
         gtk_box_pack_start(GTK_BOX(proxy_row), proxies, FALSE, FALSE, 0);
         gtk_grid_attach(GTK_GRID(grid), proxy_row, 1, i + 1, 1, 1);
      } else {
         gtk_grid_attach(GTK_GRID(grid), editor->fields[i], 1, i + 1, 1, 1);
      }
   }

   editor->certificate = gtk_combo_box_text_new();
   editor_refresh_certificates(editor);
   GtkWidget *certificate_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(certificate_row), editor->certificate, TRUE, TRUE, 0);
   GtkWidget *manage_keys = gtk_button_new_with_label("Manage Keys");
   gtk_button_set_image(GTK_BUTTON(manage_keys), rr_icon_new("key"));
   gtk_button_set_always_show_image(GTK_BUTTON(manage_keys), TRUE);
   g_signal_connect(manage_keys, "clicked", G_CALLBACK(server_editor_manage_keys), editor);
   gtk_box_pack_start(GTK_BOX(certificate_row), manage_keys, FALSE, FALSE, 0);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Certificate"), 0, 6, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), certificate_row, 1, 6, 1, 1);
   editor->network = gtk_combo_box_text_new();
   editor_refresh_networks(editor);

   if (!profile && server_editor_default_network) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->network), server_editor_default_network);
   }
   g_clear_pointer(&server_editor_default_network, g_free);
   GtkWidget *network_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_box_pack_start(GTK_BOX(network_row), editor->network, TRUE, TRUE, 0);
   GtkWidget *networks = gtk_button_new_with_label("Networks");
   gtk_button_set_image(GTK_BUTTON(networks), rr_icon_new("network"));
   gtk_button_set_always_show_image(GTK_BUTTON(networks), TRUE);
   g_signal_connect(networks, "clicked", G_CALLBACK(gtk_server_picker_edit_network), NULL);
   gtk_box_pack_start(GTK_BOX(network_row), networks, FALSE, FALSE, 0);
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Network"), 0, 7, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), network_row, 1, 7, 1, 1);
   editor->initial_direct = profile ? rrclient_direct_preferred(profile) : false;
   editor->direct = gtk_check_button_new_with_label("Prefer direct RTP audio");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(editor->direct), editor->initial_direct);
   gtk_widget_set_tooltip_text(editor->direct, "If checked, try direct RTP audio, then RTP to the nearest server (proxy-rtp), before trying proxy-media. "
                                               "Unchecked tries proxy-media first. This is less desirable but can avoid firewall issues.");
   gtk_grid_attach(GTK_GRID(grid), editor->direct, 0, 8, 2, 1);
   const char *auto_value = profile ? get_server_property(profile, "server.auto-connect") : NULL;
   editor->initial_auto_connect = auto_value && (!g_ascii_strcasecmp(auto_value, "true") || !g_ascii_strcasecmp(auto_value, "yes") || !strcmp(auto_value, "1"));
   editor->auto_connect = gtk_check_button_new_with_label("Auto-Connect on startup");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(editor->auto_connect), editor->initial_auto_connect);
   gtk_widget_set_tooltip_text(editor->auto_connect, "Automatically connect to this server on client startup. "
                                                     "Does not skip certificate trust, authentication, or transmit permissions.");
   gtk_grid_attach(GTK_GRID(grid), editor->auto_connect, 0, 9, 2, 1);
   editor->node_name = gtk_entry_new();
   const char *existing_node = profile ? get_server_property(profile, "server.node-name") : NULL;
   gtk_entry_set_text(GTK_ENTRY(editor->node_name), existing_node ? existing_node : "");
   gtk_entry_set_placeholder_text(GTK_ENTRY(editor->node_name), "dsmiia00.ham.example.net");
   gtk_widget_set_tooltip_text(
      editor->node_name, "Expected station and domain identity. Used for TLS certificate name matching and verified against the station's announced identity.");
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Node Name"), 0, 10, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), editor->node_name, 1, 10, 1, 1);
   const char *hostname_value = profile ? get_server_property(profile, "server.tls-ignore-hostname") : NULL;
   editor->initial_tls_hostname = !profile || (hostname_value && (!g_ascii_strcasecmp(hostname_value, "true") || !strcmp(hostname_value, "1")));
   editor->tls_hostname = gtk_check_button_new_with_label("Ignore TLS hostname");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(editor->tls_hostname), editor->initial_tls_hostname);
   gtk_widget_set_tooltip_text(editor->tls_hostname,
                               "Use the expected Node Name as the certificate DNS name instead of the URL dial hostname/IP. "
                               "Does not disable TLS certificate trust checks or change the saved SPKI public-key pin. "
                               "If Node Name is not configured yet, RustyRig can learn it after approved trust and an authenticated station announcement.");
   gtk_grid_attach(GTK_GRID(grid), editor->tls_hostname, 0, 11, 2, 1);
   const char *tofu_value = profile ? get_server_property(profile, "server.tls-trust-on-first-use") : NULL;
   editor->initial_tls_tofu = !profile || (tofu_value && (!g_ascii_strcasecmp(tofu_value, "true") || !strcmp(tofu_value, "1")));
   editor->tls_tofu = gtk_check_button_new_with_label("Allow self-signed certificates");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(editor->tls_tofu), editor->initial_tls_tofu);
   gtk_widget_set_tooltip_text(editor->tls_tofu, "Separately permit trust-on-first-use for self-signed certificates; "
                                                 "the first public key must be approved before any credentials are sent. "
                                                 "Normal trusted-CA connections are verified and pinned automatically.");
   gtk_grid_attach(GTK_GRID(grid), editor->tls_tofu, 0, 12, 2, 1);
   editor->error = gtk_label_new("");
   rr_gtk_status_watch(editor->error,"gtk.serveredit",LOG_INFO);
   gtk_grid_attach(GTK_GRID(grid), editor->error, 0, 13, 2, 1);
   GtkWidget *save = gtk_button_new_with_label("Save");
   GtkWidget *cancel = gtk_button_new_with_label("Cancel");
   gtk_grid_attach(GTK_GRID(grid), cancel, 0, 14, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), save, 1, 14, 1, 1);
   g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(server_editor_close), NULL);
   g_signal_connect(save, "clicked", G_CALLBACK(server_editor_save), window);
   /* A direct New/Edit action must be visible even when the Status/Log page auto-hides other floating panels. Do not clear that mask. */
   rr_floating_panel_present(server_editor_panel);

   return window;
}

GtkWidget *server_edit_create(serverlist_t *sp) {
   return sp ? gtk_show_server_editor(sp->name) : NULL;
}
