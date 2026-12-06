// SPDX-License-Identifier: GPL-2.0-only
#include "gtk.confirm.h"
#include <string.h>

gboolean rr_gtk_confirm_operation(GtkWindow *parent, const rrui_confirm_spec_t *spec) {
   if (!rrui_confirm_valid(spec)) {
      return FALSE;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons(spec->title, parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
                                                   "_Confirm", GTK_RESPONSE_OK, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *heading = gtk_label_new(NULL);
   char *escaped = g_markup_escape_text(spec->summary, -1);
   char *markup = g_strdup_printf("<b>%s</b>", escaped);
   gtk_label_set_markup(GTK_LABEL(heading), markup);
   g_free(escaped);
   g_free(markup);
   gtk_label_set_xalign(GTK_LABEL(heading), 0.);
   gtk_box_pack_start(GTK_BOX(area), heading, FALSE, FALSE, 6);
   GtkWidget *impact = gtk_label_new(spec->impact);
   gtk_label_set_line_wrap(GTK_LABEL(impact), TRUE);
   gtk_label_set_xalign(GTK_LABEL(impact), 0.);
   gtk_box_pack_start(GTK_BOX(area), impact, FALSE, FALSE, 4);
   char *meta = g_strdup_printf("Target: %s\nRequired role: %s", spec->target, spec->required_role);
   GtkWidget *details = gtk_label_new(meta);
   g_free(meta);
   gtk_label_set_xalign(GTK_LABEL(details), 0.);
   gtk_box_pack_start(GTK_BOX(area), details, FALSE, FALSE, 4);
   GtkWidget *entry = NULL;
   if (spec->confirmation) {
      char *challenge = g_strdup_printf("Type %s to confirm:", spec->confirmation);
      GtkWidget *label = gtk_label_new(challenge);
      g_free(challenge);
      gtk_label_set_xalign(GTK_LABEL(label), 0.);
      gtk_box_pack_start(GTK_BOX(area), label, FALSE, FALSE, 4);
      entry = gtk_entry_new();
      gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
      gtk_box_pack_start(GTK_BOX(area), entry, FALSE, FALSE, 4);
   }
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
   gtk_widget_show_all(dialog);
   const gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
   const char *typed = entry ? gtk_entry_get_text(GTK_ENTRY(entry)) : NULL;
   gboolean result = rrui_confirm_response(spec, accepted, typed);
   gtk_widget_destroy(dialog);
   return result;
}
