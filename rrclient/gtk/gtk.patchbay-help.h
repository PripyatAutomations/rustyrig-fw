// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_GTK_PATCHBAY_HELP_H
#define RRCLIENT_GTK_PATCHBAY_HELP_H
#include <gtk/gtk.h>
#include <librustyui/patchbay.legend.h>
#include "gtk.graph.h"

/* GTK adapter for the shared RustyUI patchbay style and legend. */
typedef struct {
   int mode;
   unsigned kind;
   gboolean output;
} rr_gtk_help_sample_t;

static gboolean rr_gtk_help_sample_draw(GtkWidget *widget, cairo_t *cr, gpointer user) {
   (void)widget;
   rr_gtk_help_sample_t *v = user;
   cairo_save(cr);
   cairo_scale(cr, 78. / 118., 28. / 40.);
   if (v->mode == 0) {
      rr_gtk_graph_shape_t shape = RR_GTK_GRAPH_SHAPE_RECT;
      switch (rrui_patch_shape_legend[v->kind].shape) {
         case RRUI_SHAPE_AND:
            shape = RR_GTK_GRAPH_SHAPE_AND;
            break;
         case RRUI_SHAPE_THRESHOLD:
            shape = RR_GTK_GRAPH_SHAPE_THRESHOLD;
            break;
         case RRUI_SHAPE_UTILITY:
            shape = RR_GTK_GRAPH_SHAPE_UTILITY;
            break;
         case RRUI_SHAPE_CAPSULE:
            shape = RR_GTK_GRAPH_SHAPE_CAPSULE;
            break;
         case RRUI_SHAPE_MODEM:
            shape = RR_GTK_GRAPH_SHAPE_MODEM;
            break;
         default:
            break;
      }
      cairo_set_source_rgb(cr, .12, .24, .35);
      rr_gtk_graph_shape_path(cr, shape, 5., 5., 108., 30.);
      cairo_fill_preserve(cr);
      cairo_set_source_rgba(cr, .3, .82, 1., .18);
      cairo_set_line_width(cr, 6.);
      cairo_stroke_preserve(cr);
      cairo_set_source_rgb(cr, .56, .85, 1.);
      cairo_set_line_width(cr, 1.4);
      cairo_stroke(cr);
   } else {
      rrui_patch_rgb_t tint = rrui_patch_signal_rgb(rrui_patch_signal_legend[v->kind].signal);
      if (v->mode == 1) {
         rrui_patch_rgb_t dir = rrui_patch_direction_rgb(v->output);
         cairo_set_source_rgb(cr, dir.r, dir.g, dir.b);
         cairo_rectangle(cr, 6., 5., 106., 29.);
         cairo_fill(cr);
         cairo_set_source_rgb(cr, tint.r, tint.g, tint.b);
         cairo_rectangle(cr, 10., 9., 31., 21.);
         cairo_fill(cr);
         cairo_set_source_rgb(cr, 1., 1., 1.);
         cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
         cairo_set_font_size(cr, 13.);
         cairo_move_to(cr, 12., 24.);
         cairo_show_text(cr, v->output ? ">>>" : "<<<");
      } else {
         cairo_set_line_width(cr, 3.);
         cairo_set_source_rgb(cr, tint.r, tint.g, tint.b);
         cairo_move_to(cr, 8., 20.);
         cairo_curve_to(cr, 40., 20., 70., 20., 106., 20.);
         cairo_stroke(cr);
         cairo_move_to(cr, 106., 20.);
         cairo_line_to(cr, 96., 15.);
         cairo_line_to(cr, 96., 25.);
         cairo_close_path(cr);
         cairo_fill(cr);
      }
   }
   cairo_restore(cr);
   return FALSE;
}
static void rr_gtk_help_sample_destroy(gpointer data, GClosure *closure) {
   (void)closure;
   g_free(data);
}
static GtkWidget *rr_gtk_help_row(int mode, unsigned kind, gboolean output, const char *label) {
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *sample = gtk_drawing_area_new();
   gtk_widget_set_size_request(sample, 78, 28);
   rr_gtk_help_sample_t *v = g_new0(rr_gtk_help_sample_t, 1);
   *v = (rr_gtk_help_sample_t){mode, kind, output};
   g_signal_connect_data(sample, "draw", G_CALLBACK(rr_gtk_help_sample_draw), v, rr_gtk_help_sample_destroy, 0);
   gtk_box_pack_start(GTK_BOX(row), sample, FALSE, FALSE, 0);
   GtkWidget *text = gtk_label_new(label);
   gtk_label_set_xalign(GTK_LABEL(text), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(text), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(text), 28);
   gtk_box_pack_start(GTK_BOX(row), text, TRUE, TRUE, 0);
   return row;
}
static GtkWidget *rr_gtk_help_section(GtkWidget *column, const char *title) {
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_style_context_add_class(gtk_widget_get_style_context(box), "rr-patchhelp-card");
   GtkWidget *heading = gtk_label_new(title);
   gtk_label_set_xalign(GTK_LABEL(heading), 0.);
   gtk_style_context_add_class(gtk_widget_get_style_context(heading), "rr-patchhelp-heading");
   gtk_box_pack_start(GTK_BOX(box), heading, FALSE, FALSE, 3);
   gtk_box_pack_start(GTK_BOX(column), box, FALSE, FALSE, 3);
   return box;
}
static GtkWidget *rr_gtk_patchbay_help_build(void) {
   /* The outer panel supplies scrolling; a nested viewport hides the
    * legend's full natural requisition from the panel manager. */
   GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_style_context_add_class(gtk_widget_get_style_context(outer), "rr-help-compact");
   gtk_container_set_border_width(GTK_CONTAINER(outer), 6);
   GtkWidget *intro = gtk_label_new("Shape = block kind  •  tinted strip = I/O direction  •  pin and cable color = signal type");
   gtk_label_set_xalign(GTK_LABEL(intro), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
   gtk_box_pack_start(GTK_BOX(outer), intro, FALSE, FALSE, 4);
   gtk_label_set_max_width_chars(GTK_LABEL(intro), 70);
   /* Two columns when space permits, one on narrow viewports. */
   GtkWidget *columns = gtk_flow_box_new();
   gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(columns), GTK_SELECTION_NONE);
   gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(columns), 1);
   gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(columns), 2);
   gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(columns), 4);
   gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(columns), 3);
   gtk_box_pack_start(GTK_BOX(outer), columns, FALSE, FALSE, 0);
   GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   gtk_container_add(GTK_CONTAINER(columns), left);
   gtk_container_add(GTK_CONTAINER(columns), right);
   GtkWidget *shapes = rr_gtk_help_section(left, "BLOCK SHAPES");
   for (unsigned i = 0; i < RRUI_PATCH_SHAPE_LEGEND_COUNT; i++) {
      gchar *label = g_strdup_printf("%s — %s", rrui_patch_shape_legend[i].name, rrui_patch_shape_legend[i].examples);
      gtk_box_pack_start(GTK_BOX(shapes), rr_gtk_help_row(0, i, FALSE, label), FALSE, FALSE, 0);
      g_free(label);
   }
   GtkWidget *ports = rr_gtk_help_section(right, "TYPED PINS AND DIRECTION");
   gtk_box_pack_start(GTK_BOX(ports), rr_gtk_help_row(1, 0, FALSE, "Input ««« — receiving strip (teal)"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(ports), rr_gtk_help_row(1, 0, TRUE, "Output »»» — sending strip (blue)"), FALSE, FALSE, 0);
   for (unsigned i = 1; i < RRUI_PATCH_SIGNAL_LEGEND_COUNT; i++) {
      gtk_box_pack_start(GTK_BOX(ports), rr_gtk_help_row(1, i, i % 2 == 0, rrui_patch_signal_legend[i].name), FALSE, FALSE, 0);
   }
   GtkWidget *cables = rr_gtk_help_section(left, "CABLE COLORS");
   for (unsigned i = 0; i < RRUI_PATCH_SIGNAL_LEGEND_COUNT; i++) {
      gtk_box_pack_start(GTK_BOX(cables), rr_gtk_help_row(2, i, TRUE, rrui_patch_signal_legend[i].name), FALSE, FALSE, 0);
   }
   GtkWidget *actions = rr_gtk_help_section(right, "PATCHBAY QUICK HELP");
   GtkWidget *label = gtk_label_new("Drag output → input to connect. Double-click a wire or pin to disconnect.\n"
                                    "Click to select, Ctrl/Shift-click for groups. Right-click → Send to Page.\n"
                                    "Different pages connect through paired trunks, not hidden cables.\n"
                                    "Alt+? toggles context help; Escape closes it.");
   gtk_label_set_xalign(GTK_LABEL(label), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(label), 38);
   gtk_box_pack_start(GTK_BOX(actions), label, FALSE, FALSE, 5);
   return outer;
}
static void rr_gtk_patchbay_help_css_install(void) {
   static gboolean installed;
   if (installed) {
      return;
   }
   GdkScreen *screen = gdk_screen_get_default();
   if (!screen) {
      return;
   }
   installed = TRUE;
   GtkCssProvider *css = gtk_css_provider_new();
   gtk_css_provider_load_from_data(css,
                                   ".rr-patchhelp-card {background-color:rgba(17,34,50,.95);"
                                   "border:1px solid #3979ac;border-radius:6px;padding:5px;"
                                   "box-shadow:0 0 9px rgba(40,165,240,.25);}"
                                   ".rr-patchhelp-heading {color:#a5e4ff;font-size:11px;font-weight:700;}"
                                   ".rr-help-compact label {font-size:10px;}",
                                   -1, NULL);
   gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_unref(css);
}
#endif
