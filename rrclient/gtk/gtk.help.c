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
static GtkTextBuffer *help_buffer;
static GtkWidget *help_stack;


/* Keep modeless help tied to the page the user is actually viewing. */
void gtk_help_context_refresh(void) {
   if(!help_stack || !gtk_help_is_open())return;
   gtk_stack_set_visible_child_name(GTK_STACK(help_stack),
      gtk_audio_graph_patchbay_active()?"patchbay":"general");
}
static void help_main_page_changed(GtkNotebook *notebook,GtkWidget *page,
                                    guint index,gpointer unused) {
   (void)notebook;(void)page;(void)index;(void)unused;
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
   if (gtk_help_is_open()) {
      gtk_help_hide();
   } else {
      gtk_help_show();
   }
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
      gtk_widget_set_size_request(rr_floating_panel_body(help_panel), 800, 500);
      rr_gtk_patchbay_help_css_install();
      g_signal_connect_after(main_notebook,"switch-page",
         G_CALLBACK(help_main_page_changed),NULL);
      help_stack=gtk_stack_new();
      gtk_stack_set_transition_type(GTK_STACK(help_stack),GTK_STACK_TRANSITION_TYPE_CROSSFADE);
      gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(help_panel)),help_stack,TRUE,TRUE,0);
      gtk_stack_add_named(GTK_STACK(help_stack),rr_gtk_patchbay_help_build(),"patchbay");
      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
      GtkWidget *view = gtk_text_view_new();
      gtk_widget_set_name(view, "help-view");
      gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
      gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 12);
      gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 12);
      help_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
      gtk_text_buffer_create_tag(help_buffer, "help-font", "family", "Monospace", NULL);
      gtk_container_add(GTK_CONTAINER(scroll), view);
      gtk_stack_add_named(GTK_STACK(help_stack),scroll,"general");
   }
   /* Choose help for the current UI context, without a second help window. */
   if(help_stack)gtk_stack_set_visible_child_name(GTK_STACK(help_stack),
      gtk_audio_graph_patchbay_active()?"patchbay":"general");
   /* Refresh content/privileges on every open, without writing help into chat. */
   gtk_text_buffer_set_text(help_buffer, "", 0);
   rrclient_help_render(help_line, help_buffer);
   GtkTextIter start, end;
   gtk_text_buffer_get_bounds(help_buffer, &start, &end);
   gtk_text_buffer_apply_tag_by_name(help_buffer, "help-font", &start, &end);
   rr_floating_panel_restore(help_panel);
   rr_floating_panel_show(help_panel);
}

void gtk_help_shutdown(void) {
   if (help_panel) {
      rr_floating_panel_destroy(help_panel);
      help_panel = NULL;
   }
   help_buffer = NULL;
   help_stack = NULL;
}
