// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include <gtk/gtk.h>
#include <rrclient/cmd.help.h>
#include <rrclient/gtk/gtk.help.h>
#include <rrclient/gtk/gtk.core.h>
#include "gtk.floating-panel.h"
#include "gtk.patchbay-help.h"
#include "gtk.audio-routing.h"

extern GtkWidget *main_window;
extern GtkWidget *main_notebook;
static RRFloatPanel *help_panel;
/* General command reference is a separate window, never the Alt+? overlay. */
static GtkWidget *help_general_window;
static GtkTextBuffer *help_general_buffer;
static GtkTextBuffer *help_buffer;
static GtkWidget *help_stack;
static gboolean help_context_mode = TRUE;
static GtkWidget *help_topic_title, *help_topic_intro;
static GtkWidget *help_context_title, *help_context_intro;

/* Each ordinary tab gets its own short context header. Long-form
 * reference remains below for discovery, even when a section has no
 * dedicated provider yet. */
static void help_general_context_update(void) {
   if (!GTK_IS_NOTEBOOK(main_notebook) || !GTK_IS_LABEL(help_topic_title)) {
      return;
   }
   GtkNotebook *book = GTK_NOTEBOOK(main_notebook);
   GtkWidget *page = gtk_notebook_get_nth_page(book, gtk_notebook_get_current_page(book));
   const char *tab = page ? gtk_notebook_get_tab_label_text(book, page) : NULL;
   if (!tab || !*tab) {
      tab = "RustyRig";
   }
   const char *description = "Commands, navigation and common actions are listed below.";
   if (g_strrstr(tab, "Log")) {
      description = "Filter log levels in Settings; export all or selected lines as CSV. Watch stalls and timing warnings for regression reports.";
   } else if (g_strrstr(tab, "Receiver") || g_strrstr(tab, "SDR")) {
      description = "Browse receiver types, favorites and availability; right-click for connection actions and directory controls.";
   } else if (g_strrstr(tab, "Terminal")) {
      description = "Send raw CAT, GPS or modem input to the selected terminal. Check the active port before transmitting.";
   } else if (g_strrstr(tab, "Map")) {
      description = "Explore spots and grid squares. Filter by mode, band and CQ status; use zoom to control displayed detail.";
   } else if (g_strrstr(tab, "Chat")) {
      description = "Join rooms, read station activity, send messages and use slash commands shown below.";
   } else if (g_strrstr(tab, "Config")) {
      description = "Review client settings and the current profile before applying changes.";
   } else if (g_strrstr(tab, "Admin")) {
      description = "Server actions require permission. Select the authenticated server and review changes before saving.";
   } else if (g_strrstr(tab, "Status")) {
      description = "Monitor active connections, stream state and receiver health. Open Routing for patchbay control.";
   }
   char *heading = g_strdup_printf("%s — Context Help", tab);
   gtk_label_set_text(GTK_LABEL(help_topic_title), heading);
   gtk_label_set_text(GTK_LABEL(help_topic_intro), description);
   if (GTK_IS_LABEL(help_context_title)) {
      gtk_label_set_text(GTK_LABEL(help_context_title), heading);
   }
   if (GTK_IS_LABEL(help_context_intro)) {
      gtk_label_set_text(GTK_LABEL(help_context_intro), description);
   }
   g_free(heading);
}
/* Keep modeless help tied to the page the user is actually viewing. */
void gtk_help_context_refresh(void) {
   if (!help_stack || !gtk_help_is_open()) {
      return;
   }
   help_general_context_update();
   gtk_stack_set_visible_child_name(GTK_STACK(help_stack), help_context_mode ? (gtk_audio_graph_patchbay_active() ? "patchbay" : "context") : "general");
}
static void help_main_page_changed(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer unused) {
   (void)notebook;
   (void)page;
   (void)index;
   (void)unused;
   gtk_help_context_refresh();
}

static void help_line(const char *line, void *data) {
   GtkTextBuffer *buffer = data;
   char *markup = gtk_colorize_string(line);
   GtkTextIter end;
   gtk_text_buffer_get_end_iter(buffer, &end);

   if (markup) {
      gtk_text_buffer_insert_markup(buffer, &end, markup, -1);
      g_free(markup);
   }
   gtk_text_buffer_insert(buffer, &end, "\n", 1);
}

gboolean gtk_help_is_open(void) {
   return help_panel && gtk_widget_get_visible(rr_floating_panel_widget(help_panel));
}

void gtk_help_hide(void) {
   if (help_panel) {
      rr_floating_panel_hide(help_panel);
   }
}

void gtk_help_toggle(void) {
   help_context_mode = TRUE;
   if (gtk_help_is_open()) {
      gtk_help_hide();
   } else {
      gtk_help_show();
   }
}

static void help_general_closed(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   help_general_window = NULL;
   help_general_buffer = NULL;
}
void gtk_help_show_general(void) {
   if (!help_general_window) {
      help_general_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
      gtk_window_set_title(GTK_WINDOW(help_general_window), "RustyRig — Command Reference");
      gtk_window_set_resizable(GTK_WINDOW(help_general_window), TRUE);
      gtk_window_set_default_size(GTK_WINDOW(help_general_window), 650, 560);
      if (GTK_IS_WINDOW(main_window)) {
         gtk_window_set_transient_for(GTK_WINDOW(help_general_window), GTK_WINDOW(main_window));
      }
      g_signal_connect(help_general_window, "destroy", G_CALLBACK(help_general_closed), NULL);
      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
      GtkWidget *view = gtk_text_view_new();
      gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
      gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 8);
      gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 8);
      help_general_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
      gtk_text_buffer_create_tag(help_general_buffer, "help-font", "family", "Monospace", NULL);
      gtk_container_add(GTK_CONTAINER(scroll), view);
      gtk_container_add(GTK_CONTAINER(help_general_window), scroll);
   }
   gtk_text_buffer_set_text(help_general_buffer, "", 0);
   rrclient_help_render(help_line, help_general_buffer);
   GtkTextIter begin, end;
   gtk_text_buffer_get_bounds(help_general_buffer, &begin, &end);
   gtk_text_buffer_apply_tag_by_name(help_general_buffer, "help-font", &begin, &end);
   gtk_widget_show_all(help_general_window);
   gtk_window_present(GTK_WINDOW(help_general_window));
}

void gtk_help_show(void) {
   if (!help_panel) {
      GtkWidget *root = main_window ? gtk_bin_get_child(GTK_BIN(main_window)) : NULL;

      if (!GTK_IS_OVERLAY(root) || !GTK_IS_NOTEBOOK(main_notebook)) {
         return;
      }
      help_panel = rr_floating_panel_new(GTK_OVERLAY(root), GTK_NOTEBOOK(main_notebook), "client-help", "RustyRig Help");

      if (!help_panel) {
         return;
      }
      /* A readable initial viewport, not a permanent size constraint.
       * Resize at any edge; the shared panel manager saves geometry and
       * lets the user choose shrinkwrap from its menu if preferred. */
      rr_floating_panel_set_resizable(help_panel, TRUE);
      rr_floating_panel_set_default_dimensions(help_panel, 420, 260);
      rr_floating_panel_enable_maximize(help_panel, TRUE);
      /* Keep context help independent of docks hidden by page policies. */
      rr_floating_panel_set_floating_only(help_panel);
      rr_floating_panel_set_initial_bottom_right(help_panel, 12, 48);
      rr_gtk_patchbay_help_css_install();
      g_signal_connect_after(main_notebook, "switch-page", G_CALLBACK(help_main_page_changed), NULL);
      help_stack = gtk_stack_new();
      /* GTK Stack is homogeneous by default and otherwise sizes this small
       * context panel to the largest *hidden* help page (the full legend or
       * command reference). Follow the currently visible content instead. */
      gtk_stack_set_hhomogeneous(GTK_STACK(help_stack), FALSE);
      gtk_stack_set_vhomogeneous(GTK_STACK(help_stack), FALSE);
      gtk_style_context_add_class(gtk_widget_get_style_context(help_stack), "rr-help-compact");
      gtk_stack_set_transition_type(GTK_STACK(help_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
      gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(help_panel)), help_stack, TRUE, TRUE, 0);
      gtk_stack_add_named(GTK_STACK(help_stack), rr_gtk_patchbay_help_build(), "patchbay");
      GtkWidget *context = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
      gtk_container_set_border_width(GTK_CONTAINER(context), 7);
      GtkWidget *context_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
      gtk_style_context_add_class(gtk_widget_get_style_context(context_card), "rr-patchhelp-card");
      help_context_title = gtk_label_new("Context Help");
      gtk_label_set_xalign(GTK_LABEL(help_context_title), 0.);
      gtk_style_context_add_class(gtk_widget_get_style_context(help_context_title), "rr-patchhelp-heading");
      help_context_intro = gtk_label_new(NULL);
      gtk_label_set_xalign(GTK_LABEL(help_context_intro), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(help_context_intro), TRUE);
      gtk_box_pack_start(GTK_BOX(context_card), help_context_title, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(context_card), help_context_intro, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(context), context_card, FALSE, FALSE, 0);
      GtkWidget *hint = gtk_label_new("Alt+? toggles this contextual panel. F1 or /help opens the general reference.");
      gtk_label_set_xalign(GTK_LABEL(hint), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
      gtk_box_pack_start(GTK_BOX(context), hint, FALSE, FALSE, 0);
      gtk_stack_add_named(GTK_STACK(help_stack), context, "context");

      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
      gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 270);
      gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 140);
      GtkWidget *view = gtk_text_view_new();
      gtk_widget_set_name(view, "help-view");
      gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
      gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 6);
      gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 6);
      help_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
      gtk_text_buffer_create_tag(help_buffer, "help-font", "family", "Monospace", NULL);
      GtkWidget *generic = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
      gtk_container_set_border_width(GTK_CONTAINER(generic), 7);
      help_topic_title = gtk_label_new("RustyRig Help");
      gtk_label_set_xalign(GTK_LABEL(help_topic_title), 0.);
      gtk_style_context_add_class(gtk_widget_get_style_context(help_topic_title), "rr-patchhelp-heading");
      help_topic_intro = gtk_label_new(NULL);
      gtk_label_set_xalign(GTK_LABEL(help_topic_intro), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(help_topic_intro), TRUE);
      GtkWidget *intro_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
      gtk_style_context_add_class(gtk_widget_get_style_context(intro_card), "rr-patchhelp-card");
      gtk_box_pack_start(GTK_BOX(intro_card), help_topic_title, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(intro_card), help_topic_intro, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(generic), intro_card, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(generic), view, TRUE, TRUE, 0);
      gtk_container_add(GTK_CONTAINER(scroll), generic);
      gtk_stack_add_named(GTK_STACK(help_stack), scroll, "general");
   }
   /* Choose help for the current UI context, without a second help window. */
   if (help_stack) {
      gtk_stack_set_visible_child_name(GTK_STACK(help_stack), help_context_mode ? (gtk_audio_graph_patchbay_active() ? "patchbay" : "context") : "general");
   }
   help_general_context_update();
   /* Refresh content/privileges on every open, without writing help into chat. */
   gtk_text_buffer_set_text(help_buffer, "", 0);
   rrclient_help_render(help_line, help_buffer);
   GtkTextIter start, end;
   gtk_text_buffer_get_bounds(help_buffer, &start, &end);
   gtk_text_buffer_apply_tag_by_name(help_buffer, "help-font", &start, &end);
   /* Explicit help requests must remain visible on uncluttered tabs. */
   rr_floating_panel_present(help_panel);
}

void gtk_help_shutdown(void) {
   if (help_general_window) {
      gtk_widget_destroy(help_general_window);
   }
   if (help_panel) {
      rr_floating_panel_destroy(help_panel);
      help_panel = NULL;
   }
   help_buffer = NULL;
   help_stack = NULL;
   help_topic_title = help_topic_intro = NULL;
   help_context_title = help_context_intro = NULL;
}
