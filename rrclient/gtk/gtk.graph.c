// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include "gtk.graph.h"
#include <pango/pangocairo.h>
#include <librustyui/shape.h>
#include <librustyui/patchbay.style.h>
#include <librustyscript/signal.gate.h>
#include <librustyaxe/config.h>
#include "gtk.wire-sag.h"
#include <math.h>
#include <string.h>

GtkWidget *rr_gtk_graph_toolbar_new(void) {
   GtkWidget *tools = gtk_flow_box_new();
   gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(tools), GTK_SELECTION_NONE);
   gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(tools), 1);
   gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(tools), 30);
   gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(tools), 1);
   gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(tools), 2);
   gtk_widget_set_hexpand(tools, TRUE);
   return tools;
}
void rr_gtk_graph_annotation_toolbar(GtkFlowBox *flow, const GdkRGBA *color, double width, GCallback tool_changed, GCallback color_changed,
                                     GCallback width_changed, GPtrArray *children) {
   static const char *labels[] = {"↖ Select", "✎ Pencil", "─ Divider", "□ Box", "T Note", "▣ Section", "⌫ Eraser"};
   static const char *names[] = {"Select", "Pencil", "Divider", "Box", "Note", "Section", "Eraser"};
   GSList *group = NULL;
   for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
      GtkWidget *button = gtk_radio_button_new_with_label(group, labels[i]);
      group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(button));
      gtk_widget_set_tooltip_text(button, names[i]);
      gtk_widget_set_size_request(button, -1, 28);
      g_object_set_data(G_OBJECT(button), "mark-tool", GINT_TO_POINTER(i));
      if (tool_changed) {
         g_signal_connect(button, "toggled", tool_changed, NULL);
      }
      gtk_flow_box_insert(flow, button, -1);
      if (children) {
         g_ptr_array_add(children, gtk_widget_get_parent(button));
      }
      if (!i) {
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), TRUE);
      }
   }
   GtkWidget *paint = gtk_color_button_new_with_rgba(color);
   gtk_widget_set_tooltip_text(paint, "Color for new or selected shapes");
   if (color_changed) {
      g_signal_connect(paint, "color-set", color_changed, NULL);
   }
   gtk_flow_box_insert(flow, paint, -1);
   if (children) {
      g_ptr_array_add(children, gtk_widget_get_parent(paint));
   }
   GtkWidget *stroke = gtk_spin_button_new_with_range(.5, 30., .5);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(stroke), width);
   gtk_widget_set_tooltip_text(stroke, "Stroke width for new or selected shapes");
   if (width_changed) {
      g_signal_connect(stroke, "value-changed", width_changed, NULL);
   }
   gtk_flow_box_insert(flow, stroke, -1);
   if (children) {
      g_ptr_array_add(children, gtk_widget_get_parent(stroke));
   }
}
GtkWidget *rr_gtk_graph_annotations_menu(GtkWidget *parent, GCallback activate, gpointer user) {
   GtkWidget *menu = rr_gtk_graph_menu_category(parent, "Annotations");
   static const char *labels[] = {"Select / Move", "Pencil", "Divider", "Box", "Text Note", "Section", "Eraser", "Color…", "Stroke Width…"};
   for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
      if (i == 7) {
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      }
      GtkWidget *item = rr_gtk_graph_menu_item(menu, labels[i], activate, user);
      g_object_set_data(G_OBJECT(item), "mark-tool-action", GINT_TO_POINTER(i + 1));
   }
   return menu;
}
GtkWidget *rr_gtk_graph_menu_category(GtkWidget *parent, const char *label) {
   GtkWidget *item = gtk_menu_item_new_with_label(label);
   GtkWidget *submenu = gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), submenu);
   gtk_menu_shell_append(GTK_MENU_SHELL(parent), item);
   return submenu;
}
GtkWidget *rr_gtk_graph_menu_item(GtkWidget *parent, const char *label, GCallback callback, gpointer user) {
   GtkWidget *item = gtk_menu_item_new_with_label(label);
   if (callback) {
      g_signal_connect(item, "activate", callback, user);
   }
   gtk_menu_shell_append(GTK_MENU_SHELL(parent), item);
   return item;
}
static double graph_wire_sag;
static gboolean graph_rackbay_enabled;
/* Changes affect paint only; socket positions and hitboxes stay the same.
 * Read effective config on the GTK thread at the start of each repaint. */
static gboolean graph_hybrid_enabled(void) {
   const char *style = cfg ? cfg_get("ui.gtk.patchbay.block-style") : NULL;
   return !style || g_strcmp0(style, "classic") != 0;
}
static double graph_decoration_strength(void) {
   const char *level = cfg ? cfg_get("ui.gtk.patchbay.block-decoration") : NULL;
   if (level && !g_strcmp0(level, "none")) {
      return 0.;
   }
   if (level && !g_strcmp0(level, "subtle")) {
      return .45;
   }
   if (level && !g_strcmp0(level, "high")) {
      return 1.5;
   }
   return 1.;
}
static char *graph_rackbay_label_font;
static GdkRGBA graph_rackbay_tape = {.red = .94, .green = .92, .blue = .80, .alpha = 1.};
static GdkRGBA graph_rackbay_ink = {.red = .09, .green = .13, .blue = .17, .alpha = 1.};
void rr_gtk_graph_set_rackbay_label_theme(const char *font, const char *tape_hex, const char *ink_hex) {
   if (!font || !*font || strlen(font) > 160 || !g_utf8_validate(font, -1, NULL)) {
      font = "Sans Bold 9";
   }
   if (g_strcmp0(font, graph_rackbay_label_font)) {
      g_free(graph_rackbay_label_font);
      graph_rackbay_label_font = g_strdup(font);
   }
   GdkRGBA rgba;
   if (tape_hex && gdk_rgba_parse(&rgba, tape_hex)) {
      graph_rackbay_tape = rgba;
   }
   if (ink_hex && gdk_rgba_parse(&rgba, ink_hex)) {
      graph_rackbay_ink = rgba;
   }
}
void rr_gtk_graph_set_rackbay_style(gboolean enabled) {
   graph_rackbay_enabled = !!enabled;
}
gboolean rr_gtk_graph_rackbay_style(void) {
   return graph_rackbay_enabled;
}
/* Decorative equipment rails and screw heads. Never move or cover sockets:
 * the wire/port hit geometry is unchanged in Rackbay view. */
/* Hardware-like faceplate.  Draw only: socket coordinates are owned by
 * the graph and must not move with paint or cosmetic cable routing. */
/* RackBay module titles are printed as compact label-maker strips. Pango
 * handles UTF-8, font fallback and Emoji better than cairo_show_text. */
static void graph_rackbay_title(cairo_t *cr, double x, double y, const char *title) {
   cairo_save(cr);
   const double left = x + 19., top = y + 10., width = RR_GTK_GRAPH_NODE_W - 38.;
   cairo_set_source_rgba(cr, graph_rackbay_tape.red, graph_rackbay_tape.green, graph_rackbay_tape.blue, graph_rackbay_tape.alpha);
   cairo_rectangle(cr, left, top, width, 25.);
   cairo_fill(cr);
   cairo_set_source_rgba(cr, .02, .03, .05, .22);
   cairo_rectangle(cr, left + 1., top + 24., width - 2., 2.);
   cairo_fill(cr);
   PangoLayout *layout = pango_cairo_create_layout(cr);
   PangoFontDescription *font = pango_font_description_from_string(graph_rackbay_label_font ? graph_rackbay_label_font : "Sans Bold 9");
   pango_layout_set_font_description(layout, font);
   pango_layout_set_width(layout, (int)((width - 10.) * PANGO_SCALE));
   pango_layout_set_height(layout, (int)(23. * PANGO_SCALE));
   pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_text(layout, title ? title : "Module", -1);
   cairo_set_source_rgba(cr, graph_rackbay_ink.red, graph_rackbay_ink.green, graph_rackbay_ink.blue, graph_rackbay_ink.alpha);
   cairo_move_to(cr, left + 5., top + 3.);
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   cairo_restore(cr);
}
/* The tall six-notch face has a sloped crown. Its long two-line
 * description cannot fit on the regular y+10 tape: the silhouette clips
 * the top and the second line. Use a compact, single-line label below
 * the crown and above the first socket strip. */
static void graph_rackbay_notch_title(cairo_t *cr, double x, double y) {
   cairo_save(cr);
   /* Fit entirely within the flat center of the sloped top, not its angled shoulders. */
   const double left = x + 43., top = y + 29., width = RR_GTK_GRAPH_NODE_W - 86.;
   cairo_rectangle(cr, left, top, width, 19.);
   cairo_set_source_rgba(cr, graph_rackbay_tape.red, graph_rackbay_tape.green, graph_rackbay_tape.blue, graph_rackbay_tape.alpha);
   cairo_fill(cr);
   PangoLayout *layout = pango_cairo_create_layout(cr);
   PangoFontDescription *font = pango_font_description_from_string("Sans Bold 8");
   pango_layout_set_font_description(layout, font);
   pango_layout_set_single_paragraph_mode(layout, TRUE);
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_width(layout, (int)((width - 8.) * PANGO_SCALE));
   pango_layout_set_text(layout, "Beep Buster", -1);
   cairo_set_source_rgba(cr, graph_rackbay_ink.red, graph_rackbay_ink.green, graph_rackbay_ink.blue, graph_rackbay_ink.alpha);
   cairo_move_to(cr, left + 4., top + 2.);
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   cairo_restore(cr);
}
static void graph_rackbay_hardware(cairo_t *cr, double x, double y, double width, double height) {
   cairo_save(cr);
   /* Engraved inset panel / mounting lip. */
   cairo_set_source_rgba(cr, .01, .015, .02, .32);
   cairo_rectangle(cr, x + 3., y + 4., width - 6., height - 8.);
   cairo_set_line_width(cr, 1.);
   cairo_stroke(cr);
   cairo_set_source_rgba(cr, .95, .97, .98, .18);
   cairo_move_to(cr, x + 5., y + 5.);
   cairo_line_to(cr, x + width - 5., y + 5.);
   cairo_stroke(cr);
   for (guint i = 0; i < 4; i++) {
      double sx = x + (i & 1 ? width - 9. : 9.);
      double sy = y + (i & 2 ? height - 9. : 9.);
      cairo_arc(cr, sx, sy, 3.8, 0, 2. * G_PI);
      cairo_set_source_rgb(cr, .09, .11, .13);
      cairo_fill_preserve(cr);
      cairo_set_source_rgba(cr, .80, .83, .85, .91);
      cairo_set_line_width(cr, 1.2);
      cairo_stroke(cr);
      cairo_move_to(cr, sx - 2., sy - 1.);
      cairo_line_to(cr, sx + 2., sy + 1.);
      cairo_set_source_rgba(cr, .12, .13, .15, .9);
      cairo_set_line_width(cr, 1.1);
      cairo_stroke(cr);
   }
   /* VCV-style narrow top title band, lower instrument/control surface. */
   cairo_set_source_rgba(cr, .02, .025, .035, .20);
   cairo_rectangle(cr, x + 15., y + 8., width - 30., 31.);
   cairo_fill(cr);
   cairo_set_source_rgba(cr, .11, .12, .14, .33);
   cairo_rectangle(cr, x + 17., y + 42., width - 34., height - 57.);
   cairo_fill(cr);
   cairo_set_source_rgba(cr, .92, .93, .94, .35);
   cairo_rectangle(cr, x + 17., y + 40., width - 34., 1.);
   cairo_fill(cr);
   cairo_restore(cr);
}

void rr_gtk_graph_set_wire_sag(double sag) {
   graph_wire_sag = isfinite(sag) ? CLAMP(sag, 0., 240.) : 0.;
}
double rr_gtk_graph_wire_sag(void) {
   return graph_wire_sag;
}

/* Forward declaration: the shared filled/hollow pin primitive is below. */
static void pin(cairo_t *cr, double x, double y, gboolean bypass, gboolean input);

/* Geometry lives in RustyUI; Cairo is only a path consumer. */
static rrui_shape_t shared_shape(rr_gtk_graph_shape_t shape) {
   switch (shape) {
      case RR_GTK_GRAPH_SHAPE_AND:
         return RRUI_SHAPE_AND;
      case RR_GTK_GRAPH_SHAPE_NAND:
         return RRUI_SHAPE_NAND;
      case RR_GTK_GRAPH_SHAPE_OR:
         return RRUI_SHAPE_OR;
      case RR_GTK_GRAPH_SHAPE_NOR:
         return RRUI_SHAPE_NOR;
      case RR_GTK_GRAPH_SHAPE_XOR:
         return RRUI_SHAPE_XOR;
      case RR_GTK_GRAPH_SHAPE_XNOR:
         return RRUI_SHAPE_XNOR;
      case RR_GTK_GRAPH_SHAPE_NOT:
         return RRUI_SHAPE_NOT;
      case RR_GTK_GRAPH_SHAPE_THRESHOLD:
         return RRUI_SHAPE_THRESHOLD;
      case RR_GTK_GRAPH_SHAPE_UTILITY:
         return RRUI_SHAPE_UTILITY;
      case RR_GTK_GRAPH_SHAPE_CAPSULE:
         return RRUI_SHAPE_CAPSULE;
      case RR_GTK_GRAPH_SHAPE_MODEM:
         return RRUI_SHAPE_MODEM;
      default:
         return RRUI_SHAPE_RECT;
   }
}
static void cairo_path_command(const rrui_path_command_t *p, void *user) {
   cairo_t *cr = user;
   switch (p->kind) {
      case RRUI_PATH_MOVE:
         cairo_move_to(cr, p->x1, p->y1);
         break;
      case RRUI_PATH_LINE:
         cairo_line_to(cr, p->x1, p->y1);
         break;
      case RRUI_PATH_CUBIC:
         cairo_curve_to(cr, p->x1, p->y1, p->x2, p->y2, p->x3, p->y3);
         break;
      case RRUI_PATH_ARC:
         cairo_save(cr);
         cairo_translate(cr, p->x1, p->y1);
         cairo_scale(cr, p->x2, p->y2);
         cairo_arc(cr, 0, 0, 1, p->x3, p->y3);
         cairo_restore(cr);
         break;
      case RRUI_PATH_CLOSE:
         cairo_close_path(cr);
         break;
   }
}
void rr_gtk_graph_shape_path(cairo_t *cr, rr_gtk_graph_shape_t shape, double x, double y, double width, double height) {
   if (!cr) {
      return;
   }
   cairo_new_path(cr);
   rrui_shape_path(shared_shape(shape), (rrui_shape_bounds_t){x, y, width, height}, false, cairo_path_command, cr);
}
static void graph_shape_decoration(cairo_t *cr, rr_gtk_graph_shape_t shape, double x, double y, double w, double h) {
   cairo_new_path(cr);
   if (rrui_shape_path(shared_shape(shape), (rrui_shape_bounds_t){x, y, w, h}, true, cairo_path_command, cr)) {
      cairo_stroke(cr);
   }
}

gboolean rr_gtk_graph_shape_contains(rr_gtk_graph_shape_t shape, double local_x, double local_y) {
   if (local_x < 0 || local_y < 0 || local_x > RR_GTK_GRAPH_NODE_W || local_y > RR_GTK_GRAPH_NODE_H) {
      return FALSE;
   }
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_shape_path(cr, shape, 0, 0, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
   gboolean hit = cairo_in_fill(cr, local_x, local_y);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
   return hit;
}

const rr_gtk_graph_port_t *rr_gtk_graph_threshold_ports(guint *count) {
   static const rr_gtk_graph_port_t ports[] = {{"VALUE", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, 0, RR_GTK_GRAPH_PORT_Y(20), FALSE},
                                               {"MIN", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, 0, RR_GTK_GRAPH_PORT_Y(38), FALSE},
                                               {"MAX", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, 0, RR_GTK_GRAPH_PORT_Y(56), FALSE},
                                               {"SIGNAL", RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE, 0, RR_GTK_GRAPH_PORT_Y(74), FALSE},
                                               {"INVERT", RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE, 0, RR_GTK_GRAPH_PORT_Y(92), FALSE},
                                               {"OUT", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_PORT_Y(42), FALSE},
                                               {"TRUE", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_PORT_Y(80), FALSE}};
   if (count) {
      *count = G_N_ELEMENTS(ports);
   }
   return ports;
}

const rr_gtk_graph_port_t *rr_gtk_graph_soundboard_ports(guint *count) {
   /* Utility silhouette has a vertical wall at 9%..91% of width
    * between 23%..77% of height. Match sockets to that real wall,
    * not the outer rectangular bounds (which made pins float). */
   static const rr_gtk_graph_port_t ports[] = {{"SELECT", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), RR_GTK_GRAPH_PORT_Y(54.), FALSE},
                                               {"TRIGGER", RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE, (RR_GTK_GRAPH_NODE_W * .09), RR_GTK_GRAPH_PORT_Y(77.), FALSE},
                                               {"L", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), RR_GTK_GRAPH_PORT_Y(54.), FALSE},
                                               {"R", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), RR_GTK_GRAPH_PORT_Y(77.), FALSE}};
   if (count) {
      *count = G_N_ELEMENTS(ports);
   }
   return ports;
}

/* One typed socket catalog for paint, drag, snapping and wire picking.
 * Utility silhouettes have their vertical walls inset by 9 percent. */
const rr_gtk_graph_port_t *rr_gtk_graph_utility_ports(char kind, guint *count) {
   static const rr_gtk_graph_port_t basic[] = {{"IN", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                               {"CTRL", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                               {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE}},
                                    speech[] = {{"IN", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                                {"THRESHOLD", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                                {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE},
                                                {"COS", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 108., FALSE}},
                                    autonotch[] = {{"IN", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                                   {"REDUCE dB", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                                   {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE},
                                                   {"NOTCH ACTIVE", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 108., FALSE}},
                                    simple[] = {{"IN", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                                {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE}},
                                    noise[] = {{"ENABLE", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                               {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE}},
                                    mux[] = {{"A", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 52., FALSE},
                                             {"B", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 80., FALSE},
                                             {"SELECT", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                             {"OUT", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE}},
                                    mixer[] = {{"L", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                               {"R", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                               {"L", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE},
                                               {"R", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 108., FALSE}},
                                    listener[] = {{"L", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                                  {"R", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                                  {"L", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE},
                                                  {"R", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 108., FALSE}},
                                    demux[] = {{"IN", RR_GTK_GRAPH_SIGNAL_AUDIO, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 60., FALSE},
                                               {"SELECT", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, (RR_GTK_GRAPH_NODE_W * .09), 108., FALSE},
                                               {"A", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 60., FALSE},
                                               {"B", RR_GTK_GRAPH_SIGNAL_AUDIO, TRUE, (RR_GTK_GRAPH_NODE_W * .91), 108., FALSE}};
   const rr_gtk_graph_port_t *p = basic;
   guint n = G_N_ELEMENTS(basic);
   switch (kind) {
      case 'F':
         p = autonotch;
         n = G_N_ELEMENTS(autonotch);
         break;
      case 'V':
         p = speech;
         n = G_N_ELEMENTS(speech);
         break;
      case 'L':
         p = simple;
         n = G_N_ELEMENTS(simple);
         break;
      case 'N':
         p = noise;
         n = G_N_ELEMENTS(noise);
         break;
      case 'M':
         p = simple;
         n = G_N_ELEMENTS(simple);
         break;
      case 'R':
         p = simple;
         n = G_N_ELEMENTS(simple);
         break;
      case 'T':
         p = mixer;
         n = G_N_ELEMENTS(mixer);
         break;
      case 'E':
         p = listener;
         n = G_N_ELEMENTS(listener);
         break;
      case 'P':
         p = simple;
         n = G_N_ELEMENTS(simple);
         break;
      case 'W':
         p = mux;
         n = G_N_ELEMENTS(mux);
         break;
      case 'D':
         p = demux;
         n = G_N_ELEMENTS(demux);
         break;
      default:
         break;
   }
   if (count) {
      *count = n;
   }
   return p;
}
const rr_gtk_graph_port_t *rr_gtk_graph_find_port(const rr_gtk_graph_port_t *ports, guint count, gboolean output, rr_gtk_graph_signal_t signal,
                                                  unsigned ordinal) {
   if (!ports) {
      return NULL;
   }
   for (guint i = 0; i < count; i++) {
      if (!ports[i].disabled && ports[i].output == output && ports[i].signal == signal) {
         if (!ordinal) {
            return &ports[i];
         }
         ordinal--;
      }
   }
   return NULL;
}
/* One adapter for trunk presentation in local and server graph views.
 * No local GTK route state: both views consume the same RustyUI snapshot. */
gboolean rr_gtk_graph_trunk_node(const rrui_trunk_block_t *trunk, rr_gtk_graph_node_t *node, rr_gtk_graph_port_t *ports, guint capacity) {
   if (!trunk || !node || !ports || !trunk->count || trunk->count > capacity || trunk->count > RRS_PATCH_MAX_PORTS) {
      return FALSE;
   }
   *node = (rr_gtk_graph_node_t){0};
   node->x = trunk->x;
   node->y = trunk->y;
   node->title = trunk->is_a ? "Trunk A" : "Trunk B";
   node->subtitle = trunk->peer;
   node->shape = RR_GTK_GRAPH_SHAPE_RECT;
   node->ports = ports;
   node->port_count = (guint)trunk->count;
   node->trunk_rows = (guint)trunk->count;
   for (guint i = 0; i < trunk->count; i++) {
      const rrui_trunk_pin_t *p = &trunk->pins[i];
      rr_gtk_graph_signal_t signal = RR_GTK_GRAPH_SIGNAL_NUMBER;
      switch (p->type) {
         case RR_SIGNAL_PCM:
            signal = RR_GTK_GRAPH_SIGNAL_AUDIO;
            break;
         case RR_SIGNAL_BOOL:
            signal = RR_GTK_GRAPH_SIGNAL_BOOLEAN;
            break;
         case RR_SIGNAL_NUMBER:
            signal = RR_GTK_GRAPH_SIGNAL_NUMBER;
            break;
         case RR_SIGNAL_SERIAL:
            signal = RR_GTK_GRAPH_SIGNAL_SERIAL;
            break;
         case RR_SIGNAL_SPECTRUM:
            signal = RR_GTK_GRAPH_SIGNAL_SPECTRUM;
            break;
         case RR_SIGNAL_STRING:
            signal = RR_GTK_GRAPH_SIGNAL_TEXT;
            break;
         case RR_SIGNAL_IQ:
            signal = RR_GTK_GRAPH_SIGNAL_IQ;
            break;
         default:
            break;
      }
      ports[i] = (rr_gtk_graph_port_t){
         .name = p->label, .signal = signal, .output = p->direction == RRS_PATCH_OUTPUT, .x = p->x, .y = p->y, .unbound = p->spare, .role = p->role};
   }
   return TRUE;
}
void rr_gtk_graph_typed_port_draw(cairo_t *cr, double x, double y, rr_gtk_graph_signal_t signal, gboolean output) {
   if (!cr) {
      return;
   }
   cairo_save(cr);
   switch (signal) {
      case RR_GTK_GRAPH_SIGNAL_BOOLEAN:
         cairo_set_source_rgb(cr, .96, .20, .20);
         break;
      case RR_GTK_GRAPH_SIGNAL_NUMBER:
         cairo_set_source_rgb(cr, .29, .84, .46);
         break;
      case RR_GTK_GRAPH_SIGNAL_IQ:
         cairo_set_source_rgb(cr, .80, .52, .98);
         break;
      default:
         cairo_set_source_rgb(cr, .34, .78, .93);
         break;
   }
   pin(cr, x, y, FALSE, !output);
   cairo_restore(cr);
}

static void graph_node_body_path(cairo_t *cr, const rr_gtk_graph_node_t *n);
/* Toolkit-neutral geometry lives in librustyui; this is the only
 * Cairo adapter for the triple chevron glyph. Called by named and gain
 * ports, including the foreground socket redraw. */
static void graph_connector_chevrons(cairo_t *cr, double x, double y, gboolean output, gboolean right_edge, double opacity) {
   cairo_save(cr);
   cairo_set_source_rgba(cr, .98, .99, 1., opacity);
   cairo_set_line_width(cr, 1.35);
   cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
   cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
   for (unsigned i = 0; i < 3; i++) {
      double pts[6];
      rrui_patch_connector_chevron_points(x, y, output, right_edge, i, pts);
      cairo_move_to(cr, pts[0], pts[1]);
      cairo_line_to(cr, pts[2], pts[3]);
      cairo_line_to(cr, pts[4], pts[5]);
   }
   cairo_stroke(cr);
   cairo_restore(cr);
}
/* RustyRig socket tabs: the actual connection point stays at the original
 * coordinates, but the legible label belongs to the port, not the cable.
 * Color is inherited from the existing signal classes. */
static void graph_port_tab_ex(cairo_t *cr, const rr_gtk_graph_port_t *p, double ox, double oy, gboolean full_height, const rr_gtk_graph_node_t *face) {
   if (!p || !p->name) {
      return;
   }
   /* Keep the stable socket identifier "NOTCH ACTIVE" for scripts and
    * hit-testing, but shorten its display caption inside the 72px inset
    * utility tab. The full name remains in the port catalog and tooltip. */
   const char *caption = !strcmp(p->name, "NOTCH ACTIVE") ? "ACTIVE" : p->name;
   if (p->unbound) {
      /* A neutral and usable spare, not a misleading fixed-direction
       * chevron or a disabled hit target. */
      cairo_save(cr);
      cairo_set_source_rgba(cr, .52, .56, .61, .9);
      cairo_set_line_width(cr, 1.6);
      cairo_arc(cr, ox + p->x, oy + p->y, 6., 0., 2. * G_PI);
      cairo_stroke(cr);
      cairo_restore(cr);
      return;
   }
   rrui_patch_signal_t type = RRUI_PATCH_AUDIO_L;
   if (p->disabled) {
      type = RRUI_PATCH_DISABLED;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_NUMBER) {
      type = RRUI_PATCH_NUMBER;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_IQ) {
      type = RRUI_PATCH_IQ;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN) {
      type = (p->role == RR_SIGNAL_ROLE_COS || !strcmp(p->name, "COS")) ? RRUI_PATCH_COS : RRUI_PATCH_PTT;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_SERIAL) {
      type = RRUI_PATCH_SERIAL;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_SPECTRUM) {
      type = RRUI_PATCH_SPECTRUM;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_TEXT) {
      type = RRUI_PATCH_TEXT;
   } else if (p->signal == RR_GTK_GRAPH_SIGNAL_AUDIO && 
              (p->name[0] == 'R' || !strcmp(p->name, "FR") || !strcmp(p->name, "SR"))) {
      /* Physical speaker channel names are FL/FR, RL/RR, SL/SR.
       * FR and SR are right channels too, not generic cyan audio. */
      type = RRUI_PATCH_AUDIO_R;
   }
   rrui_patch_rgb_t color = rrui_patch_signal_rgb(type);
   double r = color.r, g = color.g, b = color.b;
   if (graph_rackbay_enabled) {
      /* Rackbay jacks remain exactly at the patchbay's original pin
       * coordinates. Colored metal sockets replace rectangular tabs;
       * cables plug into the dark center, just as in VCV Rack. */
      double x = ox + p->x, y = oy + p->y;
      cairo_save(cr);
      cairo_arc(cr, x, y, 8., 0, 2. * G_PI);
      cairo_set_source_rgb(cr, .065, .08, .1);
      cairo_fill_preserve(cr);
      cairo_set_source_rgb(cr, .53, .6, .65);
      cairo_set_line_width(cr, 1.8);
      cairo_stroke(cr);
      cairo_arc(cr, x, y, 5.6, 0, 2. * G_PI);
      cairo_set_source_rgba(cr, r, g, b, p->disabled ? .18 : .94);
      cairo_set_line_width(cr, 2.3);
      cairo_stroke(cr);
      cairo_arc(cr, x, y, 2.8, 0, 2. * G_PI);
      cairo_set_source_rgb(cr, .015, .022, .03);
      cairo_fill(cr);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 8.);
      cairo_text_extents_t ext;
      cairo_text_extents(cr, caption, &ext);
      cairo_set_source_rgba(cr, .91, .94, .96, p->disabled ? .5 : .93);
      cairo_move_to(cr, p->output ? x - 12. - ext.x_advance : x + 12., y + 3.);
      cairo_show_text(cr, caption);
      cairo_restore(cr);
      return;
   }
   cairo_save(cr);
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
   cairo_set_font_size(cr, 8.);
   cairo_text_extents_t ext;
   cairo_text_extents(cr, p->name, &ext);
   /* Width, text lane and socket mating geometry live in librustyui.
    * Both Client Routing and SrvRouting use this single implementation. */
   const gboolean inset = p->x > 1. && p->x < RR_GTK_GRAPH_NODE_W - 1.;
   rrui_patch_port_layout_t tab = rrui_patch_face_port_layout(ox + p->x, oy + p->y, ext.x_advance, type, p->output, inset, full_height);
   /* Only the chevron glyph projects beyond the connection edge.
    * Leave the colored tab, its label, and the electrical endpoint fixed. */
   double x = tab.bounds.x, y = tab.bounds.y;
   double w = tab.bounds.w, h = tab.bounds.h;
   /* Shaped utility sockets are inset from an angled silhouette.
    * Clip only their colored backing and caption, never the chevron:
    * the glyph alone is allowed to project past the connection point. */
   cairo_save(cr);
   if (face) {
      /* Clip the colored band and its caption to the exact block face. */
      graph_node_body_path(cr, face);
      cairo_clip(cr);
   } else if (inset) {
      rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, ox, oy, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
      cairo_clip(cr);
   }
   cairo_rectangle(cr, x, y, w, h);
   cairo_set_source_rgba(cr, r, g, b, p->disabled ? .13 : .24);
   cairo_set_line_width(cr, 4.);
   cairo_stroke(cr);
   cairo_rectangle(cr, x, y, w, h);
   cairo_set_source_rgba(cr, r, g, b, p->disabled ? .12 : .58);
   cairo_fill_preserve(cr);
   cairo_set_source_rgba(cr, r, g, b, p->disabled ? .36 : .94);
   cairo_set_line_width(cr, 1.);
   cairo_stroke(cr);
   /* Direction is shown by triple-chevron sockets while signal type is
    * always represented by the colored backing. Ellipsize long names. */
   cairo_set_source_rgba(cr, .98, .99, 1., p->disabled ? .48 : .98);
   PangoLayout *layout = pango_cairo_create_layout(cr);
   /* Larger, antialiased labels that actually use their colored sockets.
    * Full-height ports can wrap to two lines; crowded 19px utility rows
    * remain one line, so adjacent pins can never overlap. */
   const gboolean wrap = h >= 30.;
   PangoFontDescription *font = pango_font_description_from_string("Sans Bold 10");
   pango_layout_set_font_description(layout, font);
   pango_layout_set_width(layout, (int)(tab.label_width * PANGO_SCALE));
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_single_paragraph_mode(layout, !wrap);
   if (wrap) {
      pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
      pango_layout_set_height(layout, -2);
   }
   pango_layout_set_text(layout, caption, -1);
   int text_width = 0, text_height = 0;
   pango_layout_get_pixel_size(layout, &text_width, &text_height);
   cairo_move_to(cr, tab.label_x, y + MAX(1., (h - text_height) * .5));
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   cairo_restore(cr); /* end colored body/label clip */
   /* Connector symbols are distinct from connected-wire endpoints. */
   graph_connector_chevrons(cr, ox + p->x, oy + p->y, p->output, p->x >= RR_GTK_GRAPH_NODE_W * .5, p->disabled ? .48 : .98);
   /* No vertical | cap: an actual cable gets a single source/dest
    * arrow in the foreground wire pass. Unconnected tabs keep >>>/<<<. */
   cairo_restore(cr);
}

static void graph_port_tab(cairo_t *cr, const rr_gtk_graph_port_t *p, double ox, double oy) {
   graph_port_tab_ex(cr, p, ox, oy, FALSE, NULL);
}
static void graph_port_tab_node(cairo_t *cr, const rr_gtk_graph_port_t *p, const rr_gtk_graph_node_t *node) {
   graph_port_tab_ex(cr, p, node->x, node->y, FALSE, node);
}

/* All normal rectangular PCM strips are tall, except when another port
 * on the same side is too close to fit. This is independent of whether
 * the graph originates from rrclient or rrserver. */
static gboolean graph_port_full_height(const rr_gtk_graph_node_t *node, guint index) {
   if (!node || node->shape != RR_GTK_GRAPH_SHAPE_RECT || !node->ports || index >= node->port_count) {
      return FALSE;
   }
   const rr_gtk_graph_port_t *p = &node->ports[index];
   for (guint i = 0; i < node->port_count; i++) {
      if (i == index || node->ports[i].disabled) {
         continue;
      }
      const rr_gtk_graph_port_t *other = &node->ports[i];
      if (other->output == p->output && fabs(other->y - p->y) < 34.) {
         return FALSE;
      }
   }
   return TRUE;
}
void rr_gtk_graph_named_port_draw(cairo_t *cr, double x, double y, rr_gtk_graph_signal_t signal, gboolean output, const char *name) {
   if (!cr || !name) {
      return;
   }
   /* Reuse the same faceplate, label lanes and chevrons as graph nodes.
    * Translate the logical utility socket to the caller's exact endpoint. */
   const double px = RR_GTK_GRAPH_NODE_W * (output ? .91 : .09);
   rr_gtk_graph_port_t port = {.name = name, .signal = signal, .output = output, .x = px, .y = RR_GTK_GRAPH_PORT_Y(55), .disabled = FALSE};
   graph_port_tab(cr, &port, x - px, y - port.y);
}

/* A filled circle sends audio; a hollow, heavy ring receives it. Keep this shared between the horizontal Routing and vertical editor. */
static void pin(cairo_t *cr, double x, double y, gboolean bypass, gboolean input) {
   if (bypass) {
      cairo_set_source_rgb(cr, .96, .65, .27);
   }
   if (graph_rackbay_enabled) {
      /* Any implicit PCM/PTT/numeric pin gets the same recessed connector
       * treatment as explicit named ports. The socket CENTER is unchanged. */
      double r = 0., g = 0., b = 0., a = 0.;
      cairo_save(cr);
      cairo_pattern_t *source = cairo_pattern_reference(cairo_get_source(cr));
      if (cairo_pattern_get_type(source) == CAIRO_PATTERN_TYPE_SOLID) {
         cairo_pattern_get_rgba(source, &r, &g, &b, &a);
      } else {
         r = .4;
         g = .8;
         b = .95;
      }
      cairo_arc(cr, x, y, 8., 0., 2. * G_PI);
      cairo_set_source_rgb(cr, .08, .10, .12);
      cairo_fill_preserve(cr);
      cairo_set_source_rgb(cr, .57, .63, .69);
      cairo_set_line_width(cr, 1.8);
      cairo_stroke(cr);
      cairo_arc(cr, x, y, 5.4, 0., 2. * G_PI);
      cairo_set_source_rgba(cr, r, g, b, .96);
      cairo_set_line_width(cr, 2.1);
      cairo_stroke(cr);
      cairo_arc(cr, x, y, 3.1, 0., 2. * G_PI);
      cairo_set_source_rgb(cr, .012, .020, .028);
      cairo_fill(cr);
      if (!input) {
         cairo_arc(cr, x, y, 1.1, 0., 2. * G_PI);
         cairo_set_source_rgb(cr, r, g, b);
         cairo_fill(cr);
      }
      cairo_pattern_destroy(source);
      cairo_restore(cr);
      return;
   }
   /* Flat terminal instead of a circle; hit-testing stays at (x,y). */
   cairo_rectangle(cr, x - 1.5, y - 4., 3., 8.);
   cairo_fill(cr);
}

static void graph_arrow(cairo_t *cr, double x, double y, double dx, double dy, double size) {
   double length = hypot(dx, dy);

   if (length < 0.001) {
      return;
   }
   dx /= length;
   dy /= length;
   cairo_new_path(cr);
   cairo_move_to(cr, x, y);
   cairo_line_to(cr, x - size * dx - .52 * size * dy, y - size * dy + .52 * size * dx);
   cairo_line_to(cr, x - size * dx + .52 * size * dy, y - size * dy - .52 * size * dx);
   cairo_close_path(cr);
   cairo_fill(cr);
}

static double pin_y(const rr_gtk_graph_node_t *n, rr_gtk_graph_pin_t channel, gboolean bypass) {
   if (bypass) {
      return n->y + RR_GTK_GRAPH_NODE_H - 13.;
   }

   if (n->stereo_pins) {
      if (channel == RR_GTK_GRAPH_PIN_RIGHT) {
         return n->y + RR_GTK_GRAPH_PIN_R_Y;
      }

      return n->y + RR_GTK_GRAPH_PIN_L_Y;
   }

   return n->y + RR_GTK_GRAPH_PIN_MONO_Y;
}

/* The vertical pipeline editor uses the same mated-chevron geometry,
 * rotated 90 degrees so the cable enters the receiving top socket. */
static void graph_mating_chevrons_down(cairo_t *cr, double x, double y) {
   cairo_save(cr);
   cairo_set_line_width(cr, 2.);
   cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
   for (unsigned i = 0; i < 3; i++) {
      double p[6];
      rrui_patch_chevron_points(y, x, 1, i, p);
      cairo_move_to(cr, p[1], p[0]);
      cairo_line_to(cr, p[3], p[2]);
      cairo_line_to(cr, p[5], p[4]);
   }
   cairo_stroke(cr);
   cairo_restore(cr);
}
/* Place top/bottom port labels outside their blocks, consistently to
 * the LEFT of the pin rather than centered inside the block silhouette. */
static void graph_vertical_pin_label(cairo_t *cr, const char *label, double x, double y, gboolean bottom) {
   cairo_save(cr);
   cairo_set_source_rgb(cr, .85, .89, .93);
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
   cairo_set_font_size(cr, 9.);
   cairo_text_extents_t ext;
   cairo_text_extents(cr, label, &ext);
   cairo_move_to(cr, x - ext.width - ext.x_bearing - 11., bottom ? y + 16. : y - 9.);
   cairo_show_text(cr, label);
   cairo_restore(cr);
}

/* Keep the existing audio-routing canvas unchanged. The pipeline editor uses these same nodes and line colors with vertical port placement. */
void rr_gtk_graph_draw_vertical(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges) {
   if ((!nodes && n_nodes) || (!edges && n_edges)) {
      return;
   }
   /* Draw the vertical edges first, then the same block primitives through a translated/rotated node drawing pass. */
   cairo_set_line_width(cr, 2.);

   for (guint i = 0; i < n_edges; i++) {
      const rr_gtk_graph_edge_t *e = &edges[i];

      if (e->from >= n_nodes || e->to >= n_nodes) {
         continue;
      }
      const rr_gtk_graph_node_t *a = &nodes[e->from], *b = &nodes[e->to];
      if (a->hidden || b->hidden) {
         continue;
      }
      const double sx = a->x + RR_GTK_GRAPH_NODE_W / 2.;
      const double sy = a->y + RR_GTK_GRAPH_NODE_H;
      const double dx = b->x + RR_GTK_GRAPH_NODE_W / 2.;
      const double dy = b->y;

      if (e->kind == RR_GTK_GRAPH_COS) {
         cairo_set_source_rgb(cr, 1., .87, .13);
         cairo_set_dash(cr, NULL, 0, 0);
      } else if (e->kind == RR_GTK_GRAPH_CONTROL) {
         cairo_set_source_rgb(cr, .96, .20, .20);
         cairo_set_dash(cr, NULL, 0, 0);
      } else if (e->kind == RR_GTK_GRAPH_BYPASS) {
         cairo_set_source_rgb(cr, .96, .65, .27);
         const double dash[] = {6, 5};
         cairo_set_dash(cr, dash, 2, 0);
      } else {
         cairo_set_source_rgb(cr, .34, .78, .93);
         cairo_set_dash(cr, NULL, 0, 0);
      }
      cairo_move_to(cr, sx, sy);
      cairo_curve_to(cr, sx, (sy + dy) / 2., dx, (sy + dy) / 2., dx, dy);
      cairo_stroke(cr);
      cairo_set_dash(cr, NULL, 0, 0);
      if (graph_rackbay_enabled) {
         graph_arrow(cr, dx, dy, 0, 1, 8);
      } else {
         graph_mating_chevrons_down(cr, dx, dy);
      }
   }

   cairo_set_dash(cr, NULL, 0, 0);

   /* Shared block dimensions, palette and type hierarchy with the audio graph; port dots move to the top and bottom on this canvas. */
   for (guint i = 0; i < n_nodes; i++) {
      const rr_gtk_graph_node_t *n = &nodes[i];
      if (n->hidden) {
         continue;
      }
      cairo_set_source_rgb(cr,
                           n->stale      ? .23
                           : n->failed   ? .40
                           : n->selected ? .20
                                         : .15,
                           n->stale      ? .24
                           : n->failed   ? .18
                           : n->selected ? .38
                                         : .25,
                           n->stale      ? .26
                           : n->failed   ? .18
                           : n->selected ? .56
                                         : .34);
      rr_gtk_graph_shape_path(cr, n->shape, n->x, n->y, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
      cairo_fill_preserve(cr);
      cairo_set_source_rgb(cr, n->selected ? .62 : .53, n->selected ? .81 : .65, n->selected ? 1. : .75);
      cairo_set_line_width(cr, n->selected ? 2.8 : 1.3);
      cairo_stroke(cr);
      if (n->shape != RR_GTK_GRAPH_SHAPE_RECT) {
         cairo_set_source_rgb(cr, .53, .65, .75);
         graph_shape_decoration(cr, n->shape, n->x, n->y, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
      }
      cairo_set_source_rgb(cr, 1., 1., 1.);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 12);
      cairo_move_to(cr, n->x + 10, n->y + 28);
      cairo_show_text(cr, n->title ? n->title : "Node");
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, 10);
      cairo_move_to(cr, n->x + 10, n->y + 48);
      cairo_show_text(cr, n->subtitle ? n->subtitle : "");

      if (n->detail && *n->detail) {
         cairo_set_font_size(cr, 9);
         cairo_move_to(cr, n->x + 10, n->y + 66);
         cairo_show_text(cr, n->detail);
      }

      if (n->shape != RR_GTK_GRAPH_SHAPE_RECT) {
         for (guint p = 0; n->ports && p < n->port_count && p < 64; ++p) {
            const rr_gtk_graph_port_t *port = &n->ports[p];
            if (port->x < 0 || port->x > RR_GTK_GRAPH_NODE_W || port->y < 0 || port->y > RR_GTK_GRAPH_NODE_H) {
               continue;
            }
            if (graph_rackbay_enabled) {
               graph_port_tab_node(cr, port, n);
            } else {
               cairo_save(cr);
               graph_node_body_path(cr, n);
               cairo_clip(cr);
               graph_port_tab_node(cr, port, n);
               cairo_restore(cr);
            }
         }
         continue;
      }
      if (n->cos_input) {
         cairo_set_source_rgb(cr, 1., .87, .13);
         pin(cr, n->x + RR_GTK_GRAPH_NODE_W - 12., n->y, FALSE, TRUE);
         graph_vertical_pin_label(cr, "COS", n->x + RR_GTK_GRAPH_NODE_W - 12., n->y, FALSE);
      }

      if (n->cos_pin) {
         cairo_set_source_rgb(cr, 1., .87, .13);
         pin(cr, n->x + RR_GTK_GRAPH_NODE_W - 12., n->y + RR_GTK_GRAPH_NODE_H, FALSE, FALSE);
         graph_vertical_pin_label(cr, "COS", n->x + RR_GTK_GRAPH_NODE_W - 12., n->y + RR_GTK_GRAPH_NODE_H, TRUE);
      }
      cairo_set_source_rgb(cr, .30, .77, .92);

      if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
         pin(cr, n->x + RR_GTK_GRAPH_NODE_W / 2., n->y, FALSE, TRUE);
         graph_vertical_pin_label(cr, "IN", n->x + RR_GTK_GRAPH_NODE_W / 2., n->y, FALSE);
      }

      if (n->io != RR_GTK_GRAPH_IO_SINK) {
         pin(cr, n->x + RR_GTK_GRAPH_NODE_W / 2., n->y + RR_GTK_GRAPH_NODE_H, FALSE, FALSE);
         graph_vertical_pin_label(cr, "OUT", n->x + RR_GTK_GRAPH_NODE_W / 2., n->y + RR_GTK_GRAPH_NODE_H, TRUE);
      }
   }
}

gboolean rr_gtk_graph_hit(const rr_gtk_graph_node_t *nodes, guint count, double x, double y, double radius, rr_gtk_graph_hit_t *hit) {
   if (!nodes || !hit || radius < 0.) {
      return FALSE;
   }
   for (guint n = count; n > 0; n--) {
      const guint i = n - 1;
      const rr_gtk_graph_node_t *node = &nodes[i];
      if (node->hidden || !node->ports) {
         continue;
      }
      for (guint p = 0; p < node->port_count; p++) {
         const rr_gtk_graph_port_t *port = &node->ports[p];
         if (port->disabled) {
            continue;
         }
         if (hypot(node->x + port->x - x, node->y + port->y - y) <= radius) {
            *hit = (rr_gtk_graph_hit_t){.node = i, .port = p, .on_port = TRUE};
            return TRUE;
         }
      }
   }
   for (guint n = count; n > 0; n--) {
      guint i = n - 1;
      const rr_gtk_graph_node_t *node = &nodes[i];
      if (!node->hidden) {
         const double height = rr_gtk_graph_node_height(node);
         if (x >= node->x && x <= node->x + RR_GTK_GRAPH_NODE_W && y >= node->y && y <= node->y + height) {
            cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
            cairo_t *cr = cairo_create(surface);
            graph_node_body_path(cr, node);
            const gboolean inside = cairo_in_fill(cr, x, y);
            cairo_destroy(cr);
            cairo_surface_destroy(surface);
            if (inside) {
               *hit = (rr_gtk_graph_hit_t){.node = i};
               return TRUE;
            }
         }
      }
   }
   return FALSE;
}
/* Keep long captions inside their blocks, never across neighboring sockets.
 * Full metadata remains accessible to the caller for tooltips/details. */
static void graph_node_caption(cairo_t *cr, const char *text, double text_x, double baseline, double node_x) {
   const char *value = text ? text : "";
   const double left = MAX(text_x, node_x + 5.);
   const double right = node_x + RR_GTK_GRAPH_NODE_W - 6.;
   if (right <= left || !*value) {
      return;
   }
   cairo_save(cr);
   cairo_rectangle(cr, node_x + 5., baseline - 15., RR_GTK_GRAPH_NODE_W - 10., 19.);
   cairo_clip(cr);
   cairo_matrix_t matrix;
   cairo_get_font_matrix(cr, &matrix);
   double size = hypot(matrix.xx, matrix.yx);
   if (!isfinite(size) || size < 5. || size > 40.) {
      size = 10.;
   }
   /* Pango supplies proper UTF-8 shaping, font fallback and readable
    * ellipses; Cairo's toy text API clipped glyphs at random positions. */
   PangoLayout *layout = pango_cairo_create_layout(cr);
   PangoFontDescription *font = pango_font_description_new();
   pango_font_description_set_family(font, "Sans");
   pango_font_description_set_weight(font, size >= 11. ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
   pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
   pango_layout_set_font_description(layout, font);
   pango_layout_set_width(layout, (int)((right - left) * PANGO_SCALE));
   pango_layout_set_height(layout, -1);
   pango_layout_set_single_paragraph_mode(layout, TRUE);
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_text(layout, value, -1);
   int lw = 0, lh = 0;
   pango_layout_get_pixel_size(layout, &lw, &lh);
   cairo_move_to(cr, left, baseline - MIN((double)lh, 17.) + 2.);
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   cairo_restore(cr);
}
static gboolean graph_highlight_paint;
/* Wire-end markers are drawn in a separate foreground pass. */
/* Single cable painter shared by the local and remote render order. */
static void graph_draw_edges(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges) {
   cairo_set_line_width(cr, graph_highlight_paint ? 8. : 2.);
   for (guint i = 0; i < n_edges; i++) {
      const rr_gtk_graph_edge_t *e = &edges[i];

      if (e->from >= n_nodes || e->to >= n_nodes) {
         continue;
      }
      const rr_gtk_graph_node_t *a = &nodes[e->from], *b = &nodes[e->to];
      if (a->hidden || b->hidden) {
         continue;
      }
      if (e->trunk_pair) {
         /* Only SrvRouting adds these when both ends occupy one page.
          * The connection denotes a shared trunk, not a PCM signal or
          * an executable wire, and deliberately has no pin markers. */
         cairo_save(cr);
         cairo_set_source_rgba(cr, .70, .78, .86, graph_highlight_paint ? .35 : .85);
         cairo_set_line_width(cr, graph_highlight_paint ? 12. : 5.);
         const double sx = a->x + RR_GTK_GRAPH_NODE_W * .5;
         const double sy = a->y + rr_gtk_graph_node_height(a) * .5;
         const double ex = b->x + RR_GTK_GRAPH_NODE_W * .5;
         const double ey = b->y + rr_gtk_graph_node_height(b) * .5;
         cairo_move_to(cr, sx, sy);
         cairo_curve_to(cr, (sx + ex) * .5, sy, (sx + ex) * .5, ey, ex, ey);
         cairo_stroke(cr);
         cairo_restore(cr);
         continue;
      }
      const gboolean inactive = a->failed || a->stale || b->failed || b->stale;
      gboolean bypass = e->kind == RR_GTK_GRAPH_BYPASS;
      gboolean control = e->kind == RR_GTK_GRAPH_CONTROL;
      gboolean cos = e->kind == RR_GTK_GRAPH_COS;
      gboolean number = e->kind == RR_GTK_GRAPH_NUMBER;
      double from_y = number ? a->y + RR_GTK_GRAPH_PIN_MONO_Y : cos ? a->y + 14 : control ? a->y + RR_GTK_GRAPH_NODE_H - 16 : pin_y(a, e->src_pin, bypass);
      double to_y =
         number    ? b->y + (b->ports && b->port_count && b->ports[0].signal == RR_GTK_GRAPH_SIGNAL_NUMBER ? b->ports[0].y : 55. + 19. * MIN(e->control_pin, 2))
         : cos     ? b->y + 14
         : control ? b->y + RR_GTK_GRAPH_NODE_H - 16
                   : pin_y(b, e->dst_pin, bypass);

      if (number) {
         cairo_set_source_rgb(cr, .29, .84, .46);
         cairo_set_dash(cr, NULL, 0, 0);
      } else if (cos) {
         cairo_set_source_rgb(cr, 1., .87, .13);
         cairo_set_dash(cr, NULL, 0, 0);
      } else if (control) {
         cairo_set_source_rgb(cr, .96, .20, .20);
         cairo_set_dash(cr, NULL, 0, 0);
      } else if (bypass) {
         cairo_set_source_rgb(cr, .96, .65, .27);
         const double dash[] = {6, 5};
         cairo_set_dash(cr, dash, 2, 0);
      } else {
         /* Use distinct colors even where the two paths run in parallel. */
         if (e->src_pin == RR_GTK_GRAPH_PIN_RIGHT || e->dst_pin == RR_GTK_GRAPH_PIN_RIGHT) {
            cairo_set_source_rgb(cr, .73, .48, 1.0);
         } else {
            cairo_set_source_rgb(cr, .34, .78, .93);
         }
         cairo_set_dash(cr, NULL, 0, 0);
      }
      rr_gtk_graph_signal_t signal = number ? RR_GTK_GRAPH_SIGNAL_NUMBER : (control || cos) ? RR_GTK_GRAPH_SIGNAL_BOOLEAN : RR_GTK_GRAPH_SIGNAL_AUDIO;
      const rr_gtk_graph_port_t *ap =
         rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, signal, !number && !control && !cos && e->src_pin == RR_GTK_GRAPH_PIN_RIGHT);
      const rr_gtk_graph_port_t *bp =
         rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, signal, number ? e->control_pin : (!control && !cos && e->dst_pin == RR_GTK_GRAPH_PIN_RIGHT));
      /* A Speech Detector COS is Boolean, while a Squelch/CNG CONTROL
       * input accepts numeric 0/1. The graph stores that legitimate
       * conversion as a NUMBER edge. Resolve each socket independently
       * instead of drawing from the generic block wall (which makes a
       * perfectly valid cable look disconnected). */
      if (number && !ap) {
         ap = rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, RR_GTK_GRAPH_SIGNAL_BOOLEAN, 0);
      }
      if (e->exact_ports || e->exact_from || e->exact_to) {
         if (e->exact_ports || e->exact_from) {
            if (!a->ports || e->from_port >= a->port_count) {
               continue;
            }
            ap = &a->ports[e->from_port];
         }
         if (e->exact_ports || e->exact_to) {
            if (!b->ports || e->to_port >= b->port_count) {
               continue;
            }
            bp = &b->ports[e->to_port];
         }
         /* Physical pin direction, disable state and type remain strict
          * even when only one of the ends has an explicit socket index. */
         if ((ap && (ap->disabled || !ap->output)) || (bp && (bp->disabled || bp->output)) || (ap && bp && ap->signal != bp->signal)) {
            continue;
         }
      }
      if (e->exact_ports || e->exact_from || e->exact_to) {
         const rr_gtk_graph_port_t *typed = e->exact_from ? ap : e->exact_to ? bp : ap;
         if (!typed) {
            continue;
         }
         /* Explicit CAT/IQ/PCM cables use their actual signal color,
          * independent of the legacy edge category. */
         switch (typed->signal) {
            case RR_GTK_GRAPH_SIGNAL_NUMBER:
               cairo_set_source_rgb(cr, .29, .84, .46);
               break;
            case RR_GTK_GRAPH_SIGNAL_IQ:
               cairo_set_source_rgb(cr, .80, .52, .98);
               break;
            case RR_GTK_GRAPH_SIGNAL_BOOLEAN:
               if ((ap && ap->role == RR_SIGNAL_ROLE_COS) || (bp && bp->role == RR_SIGNAL_ROLE_COS)) {
                  cairo_set_source_rgb(cr, 1., .87, .13);
               } else {
                  cairo_set_source_rgb(cr, .96, .20, .20);
               }
               break;
            case RR_GTK_GRAPH_SIGNAL_SERIAL:
               cairo_set_source_rgb(cr, .98, .64, .32);
               break;
            case RR_GTK_GRAPH_SIGNAL_SPECTRUM:
               cairo_set_source_rgb(cr, .71, .51, .96);
               break;
            case RR_GTK_GRAPH_SIGNAL_TEXT:
               cairo_set_source_rgb(cr, .70, .83, .86);
               break;
            default:
               break;
         }
      }
      if (!ap && signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
         ap = rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, signal, 0);
      }
      if (!bp && number) {
         bp = rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, RR_GTK_GRAPH_SIGNAL_NUMBER, 0);
      }
      if (!bp && signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
         bp = rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, signal, 0);
      }
      /* Halo pass only: the normal signal-colored centerline is painted
       * immediately afterwards, restoring the original cable colors.
       * Alpha remains translucent so neighboring wires show through. */
      if (inactive) {
         /* Keep remembered topology visible but unmistakably not live. */
         const double inactive_dashes[] = {8., 6.};
         cairo_set_dash(cr, inactive_dashes, 2, 0.);
         cairo_set_source_rgba(cr, 1., .27, .32, graph_highlight_paint ? .35 : .82);
      } else if (graph_highlight_paint) {
         cairo_set_dash(cr, NULL, 0, 0);
         cairo_set_source_rgba(cr, .55, .78, 1., .50);
      }
      cairo_set_line_width(cr, graph_highlight_paint ? 8. : 2.);
      if (ap) {
         from_y = a->y + ap->y;
      }
      if (bp) {
         to_y = b->y + bp->y;
      }
      const double sx = a->x + (ap ? ap->x : RR_GTK_GRAPH_NODE_W);
      /* The endpoint and socket share one authoritative coordinate.
       * The socket is repainted over the cable/arrow in foreground mode;
       * an artificial 6-9px gap made connected wires look unplugged. */
      double ex;
      rrui_patch_wire_mate(b->x, 0., bp ? bp->x : 0., 0., &ex, NULL);
      double start, end, cx, cy0, cy1;
      /* Put the cable ends under their single arrows, without pale socket stubs. */
      const gboolean source_right = !ap || ap->x >= RR_GTK_GRAPH_NODE_W * .5;
      const gboolean target_right = bp && bp->x >= RR_GTK_GRAPH_NODE_W * .5;
      const double wire_sx = sx + (source_right ? 6. : -6.);
      const double wire_ex = ex + (target_right ? 6. : -6.);
      rr_patchbay_wire_stem_controls(wire_sx, from_y, wire_ex, to_y, graph_wire_sag, &start, &end, &cx, &cy0, &cy1);
      cairo_move_to(cr, wire_sx, from_y);
      cairo_line_to(cr, start, from_y);
      cairo_curve_to(cr, cx, cy0, cx, cy1, end, to_y);
      cairo_line_to(cr, wire_ex, to_y);
      if (!graph_highlight_paint) {
         /* Single offset cable shadow: inexpensive, and retains the
          * original signal colour in the unmodified core stroke. */
         cairo_path_t *cable = cairo_copy_path(cr);
         if (cable) {
            cairo_save(cr);
            cairo_translate(cr, 1.5, 2.5);
            cairo_new_path(cr);
            cairo_append_path(cr, cable);
            cairo_set_dash(cr, NULL, 0, 0);
            cairo_set_line_width(cr, 4.);
            cairo_set_source_rgba(cr, 0., 0., 0., .36);
            cairo_stroke(cr);
            cairo_restore(cr);
            cairo_new_path(cr);
            cairo_append_path(cr, cable);
            cairo_path_destroy(cable);
         }
      }
      cairo_stroke(cr);
   }

   cairo_set_dash(cr, NULL, 0, 0);
}
/* A single terminal glyph belongs to the wire destination, never the
 * colored tab. Direction follows the cable's actual approach; a reverse
 * mate denotes a bidirectional connection and gets a circular endpoint.
 * The tip protrudes one third of its width beyond the pin coordinate. */
static void graph_wire_end_marker(cairo_t *cr, double x, double y, gboolean receiving_on_right_edge, gboolean bidirectional) {
   cairo_save(cr);
   cairo_set_dash(cr, NULL, 0, 0);
   cairo_set_line_width(cr, 1.8);
   if (bidirectional) {
      cairo_arc(cr, x + (receiving_on_right_edge ? 5. : -5.), y, 3., 0., 2. * G_PI);
      cairo_stroke(cr);
   } else {
      double pts[6];
      rrui_patch_wire_endpoint_points(x, y, receiving_on_right_edge, pts);
      cairo_move_to(cr, pts[0], pts[1]);
      cairo_line_to(cr, pts[2], pts[3]);
      cairo_line_to(cr, pts[4], pts[5]);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
static void graph_wire_source_marker(cairo_t *cr, double x, double y, gboolean source_on_right_edge, gboolean bidirectional) {
   cairo_save(cr);
   cairo_set_dash(cr, NULL, 0, 0);
   cairo_set_line_width(cr, 1.8);
   if (bidirectional) {
      cairo_arc(cr, x + (source_on_right_edge ? 7. : -7.), y, 3., 0., 2. * G_PI);
      cairo_stroke(cr);
   } else {
      double pts[6];
      rrui_patch_wire_source_points(x, y, source_on_right_edge, pts);
      cairo_move_to(cr, pts[0], pts[1]);
      cairo_line_to(cr, pts[2], pts[3]);
      cairo_line_to(cr, pts[4], pts[5]);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
/* Paint one destination marker per connected wire after socket facings.
 * This also prevents markers from appearing on unconnected inputs. */
static void graph_draw_wire_markers(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint node_count, const rr_gtk_graph_edge_t *edges, guint edge_count) {
   for (guint i = 0; i < edge_count; i++) {
      const rr_gtk_graph_edge_t *e = &edges[i];
      if (e->from >= node_count || e->to >= node_count) {
         continue;
      }
      const rr_gtk_graph_node_t *a = &nodes[e->from], *b = &nodes[e->to];
      if (a->hidden || b->hidden || e->trunk_pair ||
          a->stale || b->stale || a->failed || b->failed) {
         /* A dead cable does not get a live-looking destination arrow. */
         continue;
      }
      gboolean number = e->kind == RR_GTK_GRAPH_NUMBER;
      gboolean control = e->kind == RR_GTK_GRAPH_CONTROL;
      gboolean cos = e->kind == RR_GTK_GRAPH_COS;
      gboolean bypass = e->kind == RR_GTK_GRAPH_BYPASS;
      rr_gtk_graph_signal_t signal = number ? RR_GTK_GRAPH_SIGNAL_NUMBER : (control || cos) ? RR_GTK_GRAPH_SIGNAL_BOOLEAN : RR_GTK_GRAPH_SIGNAL_AUDIO;
      const rr_gtk_graph_port_t *ap =
         rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, signal, !number && !control && !cos && e->src_pin == RR_GTK_GRAPH_PIN_RIGHT);
      const rr_gtk_graph_port_t *bp =
         rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, signal, number ? e->control_pin : (!control && !cos && e->dst_pin == RR_GTK_GRAPH_PIN_RIGHT));
      if (number && !ap) {
         ap = rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, RR_GTK_GRAPH_SIGNAL_BOOLEAN, 0);
      }
      if (e->exact_ports) {
         if (!a->ports || !b->ports || e->from_port >= a->port_count || e->to_port >= b->port_count) {
            continue;
         }
         ap = &a->ports[e->from_port];
         bp = &b->ports[e->to_port];
         if (ap->disabled || bp->disabled || !ap->output || bp->output || ap->signal != bp->signal) {
            continue;
         }
      }
      if (!ap && signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
         ap = rr_gtk_graph_find_port(a->ports, a->port_count, TRUE, signal, 0);
      }
      if (!bp && number) {
         bp = rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, RR_GTK_GRAPH_SIGNAL_NUMBER, 0);
      }
      if (!bp && signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
         bp = rr_gtk_graph_find_port(b->ports, b->port_count, FALSE, signal, 0);
      }
      double ex = b->x + (bp ? bp->x : 0.);
      double ey =
         bp        ? b->y + bp->y
         : number  ? b->y + (b->ports && b->port_count && b->ports[0].signal == RR_GTK_GRAPH_SIGNAL_NUMBER ? b->ports[0].y : 55. + 19. * MIN(e->control_pin, 2))
         : cos     ? b->y + 14.
         : control ? b->y + RR_GTK_GRAPH_NODE_H - 16.
                   : pin_y(b, e->dst_pin, bypass);
      gboolean receiving_on_right_edge = bp && bp->x > RR_GTK_GRAPH_NODE_W * .5;
      gboolean bidirectional = FALSE;
      for (guint j = 0; j < edge_count; j++) {
         const rr_gtk_graph_edge_t *reverse = &edges[j];
         if (reverse->from == e->to && reverse->to == e->from && reverse->kind == e->kind &&
             (!e->exact_ports || !reverse->exact_ports || (reverse->from_port == e->to_port && reverse->to_port == e->from_port))) {
            bidirectional = TRUE;
            break;
         }
      }
      if (e->kind == RR_GTK_GRAPH_NUMBER) {
         cairo_set_source_rgb(cr, .29, .84, .46);
      } else if (e->kind == RR_GTK_GRAPH_COS) {
         cairo_set_source_rgb(cr, 1., .87, .13);
      } else if (e->kind == RR_GTK_GRAPH_CONTROL) {
         cairo_set_source_rgb(cr, .96, .20, .20);
      } else if (bypass) {
         cairo_set_source_rgb(cr, .96, .65, .27);
      } else if (e->src_pin == RR_GTK_GRAPH_PIN_RIGHT || e->dst_pin == RR_GTK_GRAPH_PIN_RIGHT) {
         cairo_set_source_rgb(cr, .73, .48, 1.);
      } else {
         cairo_set_source_rgb(cr, .34, .78, .93);
      }
      if (e->exact_ports && ap) {
         if (ap->signal == RR_GTK_GRAPH_SIGNAL_NUMBER) {
            cairo_set_source_rgb(cr, .29, .84, .46);
         } else if (ap->signal == RR_GTK_GRAPH_SIGNAL_IQ) {
            cairo_set_source_rgb(cr, .80, .52, .98);
         } else if (ap->signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN) {
            cairo_set_source_rgb(cr, .96, .20, .20);
         }
      }
      const double sx = a->x + (ap ? ap->x : RR_GTK_GRAPH_NODE_W);
      const double sy = ap        ? a->y + ap->y
                        : number  ? a->y + RR_GTK_GRAPH_PIN_MONO_Y
                        : cos     ? a->y + 14.
                        : control ? a->y + rr_gtk_graph_node_height(a) - 16.
                                  : pin_y(a, e->src_pin, bypass);
      graph_wire_source_marker(cr, sx, sy, !ap || ap->x >= RR_GTK_GRAPH_NODE_W * .5, bidirectional);
      graph_wire_end_marker(cr, ex, ey, receiving_on_right_edge, bidirectional);
   }
}
static void graph_redraw_sockets(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes) {
   /* Foreground wires may cross a block, but socket rings remain readable
    * and the cable never visually paints over its destination terminal. */
   for (guint i = 0; i < n_nodes; i++) {
      const rr_gtk_graph_node_t *n = &nodes[i];
      if (n->hidden) {
         continue;
      }
      if (n->ports && n->port_count) {
         for (guint j = 0; j < n->port_count && j < 64; j++) {
            const rr_gtk_graph_port_t *p = &n->ports[j];
            if (p->x < 0 || p->x > RR_GTK_GRAPH_NODE_W || p->y < 0 || p->y > rr_gtk_graph_node_height(n)) {
               continue;
            }
            if (!graph_rackbay_enabled) {
               /* Redraw the matching socket face over the cable,
                * using the same height as the initial node pass. */
               graph_port_tab_ex(cr, p, n->x, n->y, graph_port_full_height(n, j), n);
               continue;
            }
            if (p->signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && !g_strcmp0(p->name, "COS")) {
               cairo_set_source_rgb(cr, 1., .87, .13);
               pin(cr, n->x + p->x, n->y + p->y, FALSE, !p->output);
            } else if (p->signal == RR_GTK_GRAPH_SIGNAL_AUDIO && (p->name && (p->name[0] == 'R' || !strcmp(p->name, "FR") || !strcmp(p->name, "SR")))) {
               cairo_set_source_rgb(cr, .73, .48, 1.);
               pin(cr, n->x + p->x, n->y + p->y, FALSE, !p->output);
            } else {
               rr_gtk_graph_typed_port_draw(cr, n->x + p->x, n->y + p->y, p->signal, p->output);
            }
         }
      } else if (!n->ports_only) {
         if (!graph_rackbay_enabled && !n->gain_pins && !(n->title && (g_str_has_prefix(n->title, "control.") || g_str_has_prefix(n->title, "osc.")))) {
            const unsigned channels = n->stereo_pins ? 2u : 1u;
            for (unsigned channel = 0; channel < channels; channel++) {
               const double yy = pin_y(n, channels == 2 ? (channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT) : RR_GTK_GRAPH_PIN_DEFAULT, FALSE) - n->y;
               if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
                  rr_gtk_graph_port_t port = {
                     .name = channels == 2 ? (channel ? "R IN" : "L IN") : "IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = yy};
                  graph_port_tab_node(cr, &port, n);
               }
               if (n->io != RR_GTK_GRAPH_IO_SINK) {
                  rr_gtk_graph_port_t port = {.name = channels == 2 ? (channel ? "R OUT" : "L OUT") : "OUT",
                                              .signal = RR_GTK_GRAPH_SIGNAL_AUDIO,
                                              .output = TRUE,
                                              .x = RR_GTK_GRAPH_NODE_W,
                                              .y = yy};
                  graph_port_tab_node(cr, &port, n);
               }
            }
            continue;
         }
         /* Match the channels painted in the node pass. Previously the
          * foreground socket pass drew ONE mono marker onto stereo nodes,
          * so L/R sockets appeared to lose their chevrons after wiring. */
         const unsigned channels = n->stereo_pins ? 2u : 1u;
         for (unsigned channel = 0; channel < channels; channel++) {
            const rr_gtk_graph_pin_t side = channels == 1 ? RR_GTK_GRAPH_PIN_DEFAULT : (channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT);
            const double py = pin_y(n, side, FALSE);
            const rrui_patch_rgb_t color = rrui_patch_signal_rgb(channel ? RRUI_PATCH_AUDIO_R : RRUI_PATCH_AUDIO_L);
            if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
               cairo_set_source_rgb(cr, color.r, color.g, color.b);
               pin(cr, n->x, py, FALSE, TRUE);
               if (!graph_rackbay_enabled && n->gain_pins) {
                  graph_connector_chevrons(cr, n->x, py, FALSE, FALSE, .98);
               }
            }
            if (n->io != RR_GTK_GRAPH_IO_SINK) {
               cairo_set_source_rgb(cr, color.r, color.g, color.b);
               pin(cr, n->x + RR_GTK_GRAPH_NODE_W, py, FALSE, FALSE);
               if (!graph_rackbay_enabled && n->gain_pins) {
                  graph_connector_chevrons(cr, n->x + RR_GTK_GRAPH_NODE_W, py, TRUE, TRUE, .98);
               }
            }
         }
      }
   }
}
/* Script-controlled face layout; no DSP operations or mutable values here.
 * The four-by-two grid deliberately stays clear of the left/right sockets. */
static void graph_rackbay_controls(cairo_t *cr, const rr_gtk_graph_node_t *n) {
   if (!n->rack_controls || !n->rack_control_count) {
      return;
   }
   cairo_save(cr);
   cairo_rectangle(cr, n->x + 12., n->y + 47., RR_GTK_GRAPH_NODE_W - 24., 59.);
   cairo_clip(cr);
   const guint count = MIN(n->rack_control_count, 8u);
   for (guint i = 0; i < count; i++) {
      const rr_gtk_rack_control_t *c = &n->rack_controls[i];
      const double cx = n->x + 27. + (i % 4) * 35.;
      const double cy = n->y + 61. + (i / 4) * 29.;
      cairo_set_line_width(cr, 1.5);
      cairo_set_source_rgb(cr, c->bound ? .84 : .43, c->bound ? .91 : .48, c->bound ? .95 : .52);
      double fraction = c->bound && c->maximum > c->minimum ? CLAMP((c->value - c->minimum) / (c->maximum - c->minimum), 0., 1.) : 0.;
      switch (c->kind) {
         case RR_GTK_RACK_KNOB: {
            /* Functional position indicator, with a dark engraved body. */
            cairo_arc(cr, cx, cy, 9., 0., 2. * G_PI);
            cairo_set_source_rgb(cr, .085, .10, .12);
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, .61, .67, .72);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
            double angle = 2.35 + 4.73 * fraction;
            cairo_move_to(cr, cx, cy);
            cairo_line_to(cr, cx + 6. * cos(angle), cy + 6. * sin(angle));
            cairo_set_source_rgb(cr, c->bound ? .23 : .43, c->bound ? .78 : .48, c->bound ? .96 : .52);
            cairo_set_line_width(cr, 2.);
            cairo_stroke(cr);
            break;
         }
         case RR_GTK_RACK_SLIDER:
         case RR_GTK_RACK_METER:
            cairo_rectangle(cr, cx - 10., cy - 7., 20., 7.);
            cairo_stroke(cr);
            if (c->bound) {
               cairo_rectangle(cr, cx - 9., cy - 6., 18. * fraction, 5.);
               cairo_set_source_rgb(cr, .25, .78, .93);
               cairo_fill(cr);
            }
            if (c->kind == RR_GTK_RACK_SLIDER) {
               cairo_move_to(cr, cx - 9. + 18. * fraction, cy - 9.);
               cairo_line_to(cr, cx - 9. + 18. * fraction, cy + 2.);
               cairo_set_source_rgb(cr, .95, .96, .97);
               cairo_stroke(cr);
            }
            break;
         case RR_GTK_RACK_SWITCH:
            cairo_rectangle(cr, cx - 6., cy - 7., 12., 12.);
            cairo_stroke(cr);
            cairo_move_to(cr, cx, cy - 6.);
            cairo_line_to(cr, cx, cy + ((c->bound && fraction >= .5) ? 2. : -2.));
            cairo_stroke(cr);
            break;
         case RR_GTK_RACK_LED:
            cairo_arc(cr, cx, cy, 5., 0., 2. * G_PI);
            if (c->bound && fraction >= .5) {
               cairo_set_source_rgb(cr, .30, .91, .37);
               cairo_fill(cr);
            } else {
               cairo_stroke(cr);
            }
            break;
         case RR_GTK_RACK_TEXT: {
            char value[32];
            if (c->bound) {
               g_snprintf(value, sizeof(value), "%.0f", c->value);
            } else {
               g_strlcpy(value, "--", sizeof(value));
            }
            cairo_move_to(cr, cx - 7., cy + 3.);
            cairo_show_text(cr, value);
            break;
         }
      }
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, 7.);
      if (c->label) {
         cairo_text_extents_t ex;
         cairo_text_extents(cr, c->label, &ex);
         cairo_move_to(cr, cx - ex.width / 2., cy + 12.);
         cairo_show_text(cr, c->label);
      }
   }
   if (n->rack_control_count > count) {
      cairo_set_font_size(cr, 7.);
      cairo_move_to(cr, n->x + RR_GTK_GRAPH_NODE_W - 22., n->y + 105.);
      cairo_show_text(cr, "+");
   }
   cairo_restore(cr);
}
/* The same kind-specific outline is used for fill, I/O clipping,
 * glow, and hit silhouettes. In particular, fwdsp capsules must not
 * become rectangular when Hybrid lighting is enabled. */
static void graph_node_body_path(cairo_t *cr, const rr_gtk_graph_node_t *n) {
   cairo_new_path(cr);
   if (graph_rackbay_enabled) {
      cairo_rectangle(cr, n->x, n->y, RR_GTK_GRAPH_NODE_W, rr_gtk_graph_node_height(n));
   } else if (n->shape != RR_GTK_GRAPH_SHAPE_RECT) {
      rr_gtk_graph_shape_path(cr, n->shape, n->x, n->y, RR_GTK_GRAPH_NODE_W, rr_gtk_graph_node_height(n));
   } else if (n->fwdsp) {
      rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_CAPSULE, n->x, n->y, RR_GTK_GRAPH_NODE_W, rr_gtk_graph_node_height(n));
   } else {
      cairo_rectangle(cr, n->x, n->y, RR_GTK_GRAPH_NODE_W, rr_gtk_graph_node_height(n));
   }
}
/* Stereo PCM blocks have gain controls above the label row.
 * Give the sockets a type-colored backing without overwriting the dynamic
 * dB readouts painted by the routing view. */
static void graph_pin_backing(cairo_t *cr, double x, double y, rrui_patch_signal_t type, gboolean output, gboolean compact, const rr_gtk_graph_node_t *face) {
   if (graph_rackbay_enabled) {
      return;
   }
   rrui_patch_rgb_t rgb = rrui_patch_signal_rgb(type);
   double w = compact ? 28. : 105., h = compact ? 21. : 34.;
   /* Pin centers are on the OUTER edge of the faceplate. All of the
    * chevrons and slider furniture are inset; cables mate at x, not at
    * an imaginary point in the middle of the colored socket label. */
   double left = output ? x - w : x;
   cairo_save(cr);
   cairo_save(cr);
   if (face) {
      graph_node_body_path(cr,face);
      cairo_clip(cr);
   }
   cairo_rectangle(cr, left, y - h * .5, w, h);
   cairo_pattern_t *finish = cairo_pattern_create_linear(left, y - h * .5, left, y + h * .5);
   cairo_pattern_add_color_stop_rgba(finish, 0., rgb.r, rgb.g, rgb.b, .30);
   cairo_pattern_add_color_stop_rgba(finish, .48, rgb.r, rgb.g, rgb.b, .60);
   cairo_pattern_add_color_stop_rgba(finish, 1., rgb.r * .64, rgb.g * .64, rgb.b * .64, .53);
   cairo_set_source(cr, finish);
   cairo_fill_preserve(cr);
   cairo_pattern_destroy(finish);
   cairo_set_source_rgba(cr, rgb.r, rgb.g, rgb.b, .92);
   cairo_set_line_width(cr, 1.);
   cairo_stroke(cr);
   if (!compact) {
      /* Inset caption below the rail. The gain readback is painted by the
       * routing view alongside this caption; no text crosses the wirehead. */
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 9.);
      cairo_set_source_rgba(cr, .98, .99, 1., .94);
      const char *name = type == RRUI_PATCH_AUDIO_R ? (output ? "R OUT" : "R IN") : (output ? "L OUT" : "L IN");
      cairo_move_to(cr, output ? x - w + 9. : x + 23., y + 11.);
      cairo_show_text(cr, name);
   }
   cairo_restore(cr); /* colored surface and caption clipped to the block */
   /* Chevron tips remain visible outside the faceplate silhouette. */
   graph_connector_chevrons(cr, x, y, output, output, .98);
   cairo_restore(cr);
}
static void graph_draw_internal(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges,
                                gboolean foreground) {
   if ((!nodes && n_nodes) || (!edges && n_edges)) {
      return;
   }
   /* The same graph may be drawn in either one pass or as part of a
    * composite editor. Cables belong BEHIND faceplates in both cases:
    * foreground drawing must not put a wire across status text/LEDs. */
   graph_draw_edges(cr, nodes, n_nodes, edges, n_edges);
   const gboolean hybrid = graph_hybrid_enabled();
   const double decoration = graph_decoration_strength();
   cairo_set_dash(cr, NULL, 0, 0);

   /* Paint the primary face before any supplemental ports, regardless of snapshot order. */
   for (unsigned pass = 0; pass < 2; pass++) {
      for (guint i = 0; i < n_nodes; i++) {
         const rr_gtk_graph_node_t *n = &nodes[i];
         const double node_h = rr_gtk_graph_node_height(n);
         if (n->hidden || (!!n->ports_only) != (pass == 1)) {
            continue;
         }
         if (!n->ports_only) {
            /* Faceplates sit just above the cable plane. Offset silhouettes
             * supply depth without a blur surface or extra allocations. */
            cairo_save(cr);
            cairo_translate(cr, 2.5, 4.);
            graph_node_body_path(cr, n);
            cairo_set_source_rgba(cr, .01, .02, .04, .30);
            cairo_fill(cr);
            cairo_restore(cr);
            cairo_save(cr);
            cairo_translate(cr, 1., 2.);
            graph_node_body_path(cr, n);
            cairo_set_source_rgba(cr, .01, .02, .04, .24);
            cairo_set_line_width(cr, 5.);
            cairo_stroke(cr);
            cairo_restore(cr);
            cairo_set_source_rgb(cr,
                                 n->stale      ? .23
                                 : n->failed   ? .40
                                 : n->selected ? .20
                                               : .15,
                                 n->stale      ? .24
                                 : n->failed   ? .18
                                 : n->selected ? .38
                                               : .25,
                                 n->stale      ? .26
                                 : n->failed   ? .18
                                 : n->selected ? .56
                                               : .34);

            graph_node_body_path(cr, n);
            if (graph_rackbay_enabled) {
               cairo_pattern_t *face = cairo_pattern_create_linear(n->x, n->y, n->x + RR_GTK_GRAPH_NODE_W, n->y);
               /* The script-defined finish affects paint only, never pin types. */
               static const double palette[4][3] = {
                  {.25, .27, .29}, /* dark anodized slate */
                  {.79, .80, .79}, /* brushed silver */
                  {.59, .40, .28}, /* warm copper */
                  {.27, .40, .57}  /* blue enamel */
               };
               const double *base = palette[MIN((guint)n->rack_finish, 3u)];
               for (unsigned k = 0; k < 5; k++) {
                  const double positions[] = {0., .13, .5, .87, 1.};
                  const double shading[] = {.55, 1.08, .91, 1.18, .55};
                  cairo_pattern_add_color_stop_rgb(face, positions[k], MIN(1., base[0] * shading[k]), MIN(1., base[1] * shading[k]),
                                                   MIN(1., base[2] * shading[k]));
               }
               cairo_set_source(cr, face);
               cairo_pattern_destroy(face);
            }
            if (!graph_rackbay_enabled && hybrid && decoration > 0. && !n->failed && !n->stale) {
               /* Soft enamel face, a bevel rather than a glow outside the
                * geometry; Cairo keeps every effect inside the shape. */
               cairo_pattern_t *enamel = cairo_pattern_create_linear(n->x, n->y, n->x, n->y + node_h);
               cairo_pattern_add_color_stop_rgb(enamel, 0., .18, .30, .42);
               cairo_pattern_add_color_stop_rgb(enamel, .35, .11, .21, .31);
               cairo_pattern_add_color_stop_rgb(enamel, 1., .08, .17, .26);
               cairo_set_source(cr, enamel);
               cairo_pattern_destroy(enamel);
            }
            cairo_fill_preserve(cr);
            /* An offline/stale resource stays in the patchbay for wiring,
             * repositioning and removal. Red is a status outline, not a
             * hit-test/port-disable flag. Selection remains visible. */
            cairo_set_source_rgb(cr, n->stale ? .90 : n->failed ? .95 : .53, n->stale ? .20 : n->failed ? .32 : .65, n->stale ? .24 : n->failed ? .28 : .75);
            cairo_set_line_width(cr, n->stale ? (n->selected ? 3.4 : 2.4) : (n->selected ? 2.8 : 1.3));
            cairo_stroke(cr);
            if (!graph_rackbay_enabled && !n->ports_only) {
               /* Keep all illumination INSIDE the original silhouette. */
               cairo_save(cr);
               graph_node_body_path(cr, n);
               cairo_clip(cr);
               cairo_set_source_rgba(cr, .25, .77, 1., MIN(.65, decoration * (n->selected ? .32 : .11)));
               cairo_set_line_width(cr, n->selected ? 9. : 5.);
               graph_node_body_path(cr, n);
               cairo_stroke(cr);
               cairo_restore(cr);
               /* The silhouette still identifies the block kind. Two subdued
                * directional I/O strips live INSIDE its original shape. */
               cairo_save(cr);
               graph_node_body_path(cr, n);
               cairo_clip(cr);
               rrui_patch_rgb_t in = rrui_patch_direction_rgb(false);
               rrui_patch_rgb_t out = rrui_patch_direction_rgb(true);
               rrui_patch_rect_t left = rrui_patch_io_band(n->x, n->y, RR_GTK_GRAPH_NODE_W, node_h, false);
               rrui_patch_rect_t right = rrui_patch_io_band(n->x, n->y, RR_GTK_GRAPH_NODE_W, node_h, true);
               cairo_set_source_rgba(cr, in.r, in.g, in.b, .46);
               cairo_rectangle(cr, left.x, left.y, left.w, left.h);
               cairo_fill(cr);
               cairo_set_source_rgba(cr, out.r, out.g, out.b, .50);
               cairo_rectangle(cr, right.x, right.y, right.w, right.h);
               cairo_fill(cr);
               cairo_restore(cr);
               cairo_save(cr);
               graph_node_body_path(cr, n);
               cairo_clip(cr);
               cairo_set_source_rgba(cr, .30, .83, 1., MIN(.38, decoration * (n->selected ? .20 : .07)));
               cairo_set_line_width(cr, n->selected ? 7. : 4.);
               graph_node_body_path(cr, n);
               cairo_stroke(cr);
               cairo_restore(cr);
            }
            if (graph_rackbay_enabled) {
               graph_rackbay_hardware(cr, n->x, n->y, RR_GTK_GRAPH_NODE_W, node_h);
            }
            if (!graph_rackbay_enabled && hybrid && decoration > 0.) {
               cairo_save(cr);
               graph_node_body_path(cr, n);
               cairo_clip(cr);
               cairo_pattern_t *shine = cairo_pattern_create_linear(n->x, n->y, n->x, n->y + 34.);
               cairo_pattern_add_color_stop_rgba(shine, 0., 1., 1., 1., MIN(.22, .12 * decoration));
               cairo_pattern_add_color_stop_rgba(shine, 1., 1., 1., 1., 0.);
               cairo_rectangle(cr, n->x, n->y, RR_GTK_GRAPH_NODE_W, 34.);
               cairo_set_source(cr, shine);
               cairo_fill(cr);
               cairo_pattern_destroy(shine);
               cairo_restore(cr);
            }
            if (!graph_rackbay_enabled && n->shape != RR_GTK_GRAPH_SHAPE_RECT) {
               graph_shape_decoration(cr, n->shape, n->x, n->y, RR_GTK_GRAPH_NODE_W, node_h);
            }
            /* Keep headings, stats and subtitles inside the block silhouette. */
            cairo_save(cr);
            graph_node_body_path(cr, n);
            cairo_clip(cr);
            if (graph_rackbay_enabled && n->rack_finish == 1) {
               cairo_set_source_rgb(cr, .10, .12, .14);
            } else {
               cairo_set_source_rgb(cr, n->stale ? .66 : 1., n->stale ? .68 : 1., n->stale ? .70 : 1.);
            }
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 12);
            const char *title = n->title ? n->title : "Node";
            const char *newline = strchr(title, '\n');
            if (graph_rackbay_enabled) {
               if (n->notch_status) graph_rackbay_notch_title(cr, n->x, n->y);
               else graph_rackbay_title(cr, n->x, n->y, title);
            } else if (n->shape != RR_GTK_GRAPH_SHAPE_RECT && newline) {
               /* Status and percentage get independent non-port rows. The
                * upper ports span roughly y=44..71 and lower ports y=94..123:
                * status goes into the header, percentage between those rows.
                * The previous y=65/93 layout painted both OVER pin labels. */
               char *first = g_strndup(title, (gsize)(newline - title));
               const char *second = newline + 1;
               const char *third = strchr(second, '\n');
               char *state = third ? g_strndup(second, (gsize)(third - second)) : NULL;
               cairo_text_extents_t ext;
               cairo_text_extents(cr, first, &ext);
               double center = n->x + RR_GTK_GRAPH_NODE_W * .54;
               /* Inset header from the sloped upper wall, including speech and
                * squelch modules. Extra VAD status uses its own second line. */
               graph_node_caption(cr, first, center - ext.width / 2., n->y + 33., n->x);
               if (third) {
                  cairo_set_font_size(cr, 10.);
                  cairo_text_extents(cr, state, &ext);
                  graph_node_caption(cr, state, center - ext.width / 2., n->y + 49., n->x);
                  second = third + 1;
               }
               cairo_set_font_size(cr, 11.);
               cairo_text_extents(cr, second, &ext);
               /* Percentage / COS is on the clear center line, not a port row. */
               cairo_save(cr);
               cairo_rectangle(cr, n->x + 23., n->y + 76., RR_GTK_GRAPH_NODE_W - 46., 17.);
               cairo_clip(cr);
               graph_node_caption(cr, second, center - ext.width / 2., n->y + 88., n->x);
               cairo_restore(cr);
               cairo_set_font_size(cr, 12.);
               g_free(state);
               g_free(first);
            } else {
               if (n->shape != RR_GTK_GRAPH_SHAPE_RECT && !graph_rackbay_enabled) {
                  /* Named ports occupy the center row of shaped modules. Keep
                   * the module title in its own header row, not across sockets. */
                  if (n->ports && n->port_count) {
                     /* Utility shapes have a sloping upper-left corner.
                      * Place the heading inside the upper face, away from
                      * the angled wall and the first socket row. */
                     cairo_move_to(cr, n->x + 43., n->y + 34.);
                  } else {
                     cairo_text_extents_t ext;
                     cairo_text_extents(cr, title, &ext);
                     cairo_move_to(cr, n->x + RR_GTK_GRAPH_NODE_W * .54 - ext.width / 2., n->y + node_h * .50);
                  }
               } else {
                  /* LV2 parameters occupy the upper edge. Reserve that lane
                   * for their labels; move the processor's own heading down. */
                  gboolean lv2 = n->title && g_str_has_prefix(n->title, "proc.lv2.");
                  cairo_move_to(cr, n->x + (graph_rackbay_enabled ? 20. : 10.), n->y + (lv2 ? 51. : 23.));
               }
               double caption_x, caption_y;
               cairo_get_current_point(cr, &caption_x, &caption_y);
               graph_node_caption(cr, title, caption_x, caption_y, n->x);
            }
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 10);
            if (n->shape == RR_GTK_GRAPH_SHAPE_RECT) {
               if (graph_rackbay_enabled) {
                  gboolean light = n->rack_finish == 1;
                  cairo_set_source_rgb(cr, light ? .15 : .82, light ? .16 : .86, light ? .17 : .89);
                  cairo_set_font_size(cr, 8.5);
                  graph_node_caption(cr, n->subtitle, n->x + 21, n->y + 36, n->x);
               } else {
                  graph_node_caption(cr, n->subtitle, n->x + 10, n->y + (n->title && g_str_has_prefix(n->title, "proc.lv2.") ? 65. : 39.), n->x);
               }
            }

            if (graph_rackbay_enabled) {
               graph_rackbay_controls(cr, n);
            }
            if (n->notch_status) {
               /* Six visible rows below the terminal strips, with each track's
                * actual DSP state. IDLE slots retain recent pitch history. */
               cairo_save(cr);
               cairo_rectangle(cr, n->x + 22., n->y + 132., RR_GTK_GRAPH_NODE_W - 44., 82.);
               cairo_clip(cr);
               cairo_set_source_rgba(cr, .02, .07, .11, .45);
               cairo_paint(cr);
               cairo_set_font_size(cr, 8.);
               char status[96];
               g_snprintf(status, sizeof(status), "NOTCHES  %u / 6", n->notch_count);
               cairo_set_source_rgb(cr, .87, .92, .96);
               graph_node_caption(cr, status, n->x + 31., n->y + 146., n->x);
               for (guint i = 0; i < 6; i++) {
                  const double y = n->y + 161. + i * 10.;
                  const gboolean active = n->notch_tracks[i].active;
                  const guint mode = n->notch_tracks[i].mode;
                  const char *kind = mode == 1 ? "CW" : mode == 2 ? "CAR" : "--";
                  const char *state = active ? (n->notch_tracks[i].observed ? "ON" : "HOLD") :
                        n->notch_tracks[i].hz > 0. ? "MEM" : "FREE";
                  cairo_set_source_rgb(cr, active ? .98 : .35, active ? .18 : .38, active ? .16 : .40);
                  cairo_arc(cr, n->x + 33., y - 3., 2.8, 0, 2. * G_PI);
                  cairo_fill(cr);
                  if (n->notch_tracks[i].hz > 0.)
                     g_snprintf(status, sizeof(status), "%u %-3s %4.0f Hz %-4s",
                                i + 1, kind, n->notch_tracks[i].hz, state);
                  else
                     g_snprintf(status, sizeof(status), "%u ---  ---- Hz FREE", i + 1);
                  cairo_set_source_rgb(cr, .86, .9, .93);
                  graph_node_caption(cr, status, n->x + 44., y, n->x);
               }
               cairo_restore(cr);
            }

            if (n->shape == RR_GTK_GRAPH_SHAPE_RECT && !n->notch_status && n->detail && *n->detail && !(n->title && g_str_has_prefix(n->title, "proc.lv2."))) {
               cairo_set_font_size(cr, 9);
               /* Explicit pins use the middle of the block. Keep the description
                * below those labels rather than painting over real connections. */
               graph_node_caption(cr, n->detail, n->x + 10, n->y + ((n->ports && n->port_count) ? 88. : 52.), n->x);
            }

            cairo_restore(cr);
         }
         if (n->title && !strncmp(n->title, "osc.", 4)) {
            const char *names[] = {"FREQ", "LEVEL", "WAVE"};
            for (unsigned p = 0; p < 3; p++) {
               rr_gtk_graph_port_t port = {.name = names[p], .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = FALSE, .x = 0., .y = 55. + 19. * p};
               graph_port_tab_node(cr, &port, n);
            }
         } else if (n->title && !strncmp(n->title, "control.", 8)) {
            rr_gtk_graph_port_t port = {
               .name = "VALUE", .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = RR_GTK_GRAPH_PIN_MONO_Y};
            graph_port_tab_node(cr, &port, n);
         }
         if (n->cos_input) {
            const double px = n->x, py = n->y + 14.;
            graph_pin_backing(cr, px, py, RRUI_PATCH_COS, FALSE, TRUE, n);
            cairo_set_source_rgb(cr, 1., .87, .13);
            pin(cr, px, py, FALSE, TRUE);
         }
         if (n->cos_pin) {
            const double px = n->x + RR_GTK_GRAPH_NODE_W, py = n->y + 14.;
            graph_pin_backing(cr, px, py, RRUI_PATCH_COS, TRUE, TRUE, n);
            cairo_set_source_rgb(cr, 1., .87, .13);
            pin(cr, px, py, FALSE, FALSE);
         }
         if (n->ptt_pin) {
            rr_gtk_graph_port_t port = {.name = "PTT", .signal = RR_GTK_GRAPH_SIGNAL_BOOLEAN, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = node_h - 16.};
            graph_port_tab_node(cr, &port, n);
         }

         if (n->fwdsp) {
            cairo_set_source_rgb(cr, .98, .77, .43);
            cairo_set_font_size(cr, 9);
            cairo_move_to(cr, n->x + RR_GTK_GRAPH_NODE_W - 44., n->y + node_h - 7.);
            cairo_show_text(cr, "fwdsp");
         }
         cairo_set_font_size(cr, 10);

         if (n->shape != RR_GTK_GRAPH_SHAPE_RECT || (n->ports && n->port_count)) {
            /* Rectangular DSP/PCM blocks also own explicit named ports.
             * Never replace those with fabricated default mono sockets. */
            for (guint p = 0; n->ports && p < n->port_count && p < 64; ++p) {
               const rr_gtk_graph_port_t *port = &n->ports[p];
               if (port->x < 0 || port->x > RR_GTK_GRAPH_NODE_W || port->y < 0 || port->y > node_h) {
                  continue;
               }
               /* Both local and server PCM faceplates use full-height
                * strips when enough room exists. Crowded control lanes
                * retain the compact size, without overlapping rows. */
               graph_port_tab_ex(cr, port, n->x, n->y, graph_port_full_height(n, p), n);
            }
            continue;
         }

         if (n->title && !strncmp(n->title, "control.", 8)) {
            continue; /* Numeric source has no PCM L/R ports. */
         }
         if (n->stereo_pins) {
            for (unsigned channel = 0; channel < 2; channel++) {
               rr_gtk_graph_pin_t side = channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT;
               double py = pin_y(n, side, FALSE);
               rrui_patch_signal_t type = channel ? RRUI_PATCH_AUDIO_R : RRUI_PATCH_AUDIO_L;
               if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
                  if (n->gain_pins) {
                     graph_pin_backing(cr, n->x, py, type, FALSE, FALSE, n);
                     cairo_set_source_rgb(cr, channel ? .73 : .34, channel ? .48 : .78, channel ? 1. : .93);
                     pin(cr, n->x, py, FALSE, TRUE);
                  } else {
                     rr_gtk_graph_port_t port = {
                        .name = channel ? "R IN" : "L IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = py - n->y};
                     graph_port_tab_node(cr, &port, n);
                  }
               }
               if (n->io != RR_GTK_GRAPH_IO_SINK) {
                  if (n->gain_pins) {
                     graph_pin_backing(cr, n->x + RR_GTK_GRAPH_NODE_W, py, type, TRUE, FALSE, n);
                     cairo_set_source_rgb(cr, channel ? .73 : .34, channel ? .48 : .78, channel ? 1. : .93);
                     pin(cr, n->x + RR_GTK_GRAPH_NODE_W, py, FALSE, FALSE);
                  } else {
                     rr_gtk_graph_port_t port = {.name =
                                                    n->title && !strncmp(n->title, "osc.", 4) ? (channel ? "Q OUT" : "I OUT") : (channel ? "R OUT" : "L OUT"),
                                                 .signal = RR_GTK_GRAPH_SIGNAL_AUDIO,
                                                 .output = TRUE,
                                                 .x = RR_GTK_GRAPH_NODE_W,
                                                 .y = py - n->y};
                     graph_port_tab_node(cr, &port, n);
                  }
               }
            }
         } else {
            double py = pin_y(n, RR_GTK_GRAPH_PIN_DEFAULT, FALSE);
            gboolean lv2 = n->title && !strncmp(n->title, "proc.lv2.", 9);
            if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
               rr_gtk_graph_port_t port = {.name = lv2 ? "MONO IN" : "IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = py - n->y};
               graph_port_tab_node(cr, &port, n);
            }
            if (n->io != RR_GTK_GRAPH_IO_SINK) {
               rr_gtk_graph_port_t port = {
                  .name = lv2 ? "MONO OUT" : "OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = py - n->y};
               graph_port_tab_node(cr, &port, n);
            }
         }

         if (n->ptt_input) {
            rr_gtk_graph_port_t port = {.name = "PTT", .signal = RR_GTK_GRAPH_SIGNAL_BOOLEAN, .output = FALSE, .x = 0., .y = node_h - 16.};
            graph_port_tab_node(cr, &port, n);
         }

         if (n->bypass_pins) {
            if (n->io != RR_GTK_GRAPH_IO_SOURCE) {
               double y = pin_y(n, RR_GTK_GRAPH_PIN_DEFAULT, TRUE);
               graph_pin_backing(cr, n->x, y, RRUI_PATCH_BYPASS, FALSE, TRUE, n);
               pin(cr, n->x, y, TRUE, TRUE);
            }
            if (n->io != RR_GTK_GRAPH_IO_SINK) {
               double y = pin_y(n, RR_GTK_GRAPH_PIN_DEFAULT, TRUE);
               graph_pin_backing(cr, n->x + RR_GTK_GRAPH_NODE_W, y, RRUI_PATCH_BYPASS, TRUE, TRUE, n);
               pin(cr, n->x + RR_GTK_GRAPH_NODE_W, y, TRUE, FALSE);
            }
            cairo_set_source_rgb(cr, .96, .65, .27);
            cairo_set_font_size(cr, 8);
            cairo_move_to(cr, n->x + 10, n->y + 102);
            cairo_show_text(cr, "BYPASS");
         }
      }
   }
   if (foreground) {
      graph_redraw_sockets(cr, nodes, n_nodes);
      graph_draw_wire_markers(cr, nodes, n_nodes, edges, n_edges);
   }
}
/* Draw only the requested hops with the same socket/curve code used by
 * normal wires. A separate overlay ensures unselected paths are unchanged. */
/* Highlight only the free cable plane. Exclude actual faceplate shapes,
 * not oversized rectangles: curved/capsule silhouettes and their sockets
 * retain a clean illuminated connection without painting over text/LEDs. */
static void graph_highlight_clip_outside_nodes(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes) {
   double x0, y0, x1, y1;
   cairo_clip_extents(cr, &x0, &y0, &x1, &y1);
   if (!isfinite(x0) || !isfinite(x1) || !isfinite(y0) || !isfinite(y1) || x0 >= x1 || y0 >= y1)
      return;
   cairo_new_path(cr);
   cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
   cairo_rectangle(cr, x0 - 1., y0 - 1., x1 - x0 + 2., y1 - y0 + 2.);
   for (guint i = 0; i < n_nodes; i++) {
      const rr_gtk_graph_node_t *n = &nodes[i];
      if (!n->hidden && !n->ports_only) {
         /* graph_node_body_path starts a fresh Cairo path. Preserve the
          * accumulated even-odd clip before appending this silhouette. */
         cairo_path_t *accumulated = cairo_copy_path(cr);
         graph_node_body_path(cr, n);
         cairo_path_t *shape = cairo_copy_path(cr);
         cairo_new_path(cr);
         if (accumulated) cairo_append_path(cr, accumulated);
         if (shape) cairo_append_path(cr, shape);
         if (accumulated) cairo_path_destroy(accumulated);
         if (shape) cairo_path_destroy(shape);
      }
   }
   cairo_clip(cr);
   cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
}
void rr_gtk_graph_draw_highlight(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges) {
   if (!cr || !nodes || !edges || !n_edges) {
      return;
   }
   cairo_save(cr);
   /* The halo is painted first, with a thicker, translucent stroke.
    * Repainting just the selected cable cores in their original colors
    * avoids obscuring audio/channel/CAT/PTT/COS signal identity. */
   cairo_save(cr);
   graph_highlight_clip_outside_nodes(cr, nodes, n_nodes);
   graph_highlight_paint = TRUE;
   graph_draw_edges(cr, nodes, n_nodes, edges, n_edges);
   graph_highlight_paint = FALSE;
   graph_draw_edges(cr, nodes, n_nodes, edges, n_edges);
   cairo_restore(cr);
   graph_redraw_sockets(cr, nodes, n_nodes);
   graph_draw_wire_markers(cr, nodes, n_nodes, edges, n_edges);
   cairo_restore(cr);
}
void rr_gtk_graph_draw(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges) {
   graph_draw_internal(cr, nodes, n_nodes, edges, n_edges, FALSE);
}
void rr_gtk_graph_draw_cables(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint count, const rr_gtk_graph_edge_t *edges, guint edge_count) {
   if (!cr || !nodes || !edges) {
      return;
   }
   graph_draw_edges(cr, nodes, count, edges, edge_count);
}
void rr_gtk_graph_draw_foreground(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges) {
   graph_draw_internal(cr, nodes, n_nodes, edges, n_edges, TRUE);
}

/* One deterministic graph arranger for the client and server patchbays.
 * Edges set horizontal flow, and disconnected pipelines occupy separate
 * vertical bands. Do not co-locate 216x152 blocks or squeeze out wire aisles.
 * Cycles are left at the nearest reachable layer (Kahn fallback). */
void rr_gtk_graph_auto_layout(rr_gtk_graph_node_t *nodes, guint count, const rr_gtk_graph_edge_t *edges, guint edge_count, double column_gap, double row_gap) {
   if (!nodes || !count) {
      return;
   }
   const double sx = RR_GTK_GRAPH_NODE_W + MAX(90., column_gap);
   double tallest = RR_GTK_GRAPH_NODE_H;
   for (guint i = 0; i < count; i++) {
      if (!nodes[i].hidden)
         tallest = MAX(tallest, rr_gtk_graph_node_height(&nodes[i]));
   }
   const double sy = tallest + MAX(76., row_gap);
   guint *parent = g_new(guint, count);
   guint *degree = g_new0(guint, count);
   guint *level = g_new0(guint, count);
   guint *queue = g_new(guint, count);
   gboolean *visited = g_new0(gboolean, count);
   guint *rank = g_new0(guint, count);
   for (guint i = 0; i < count; i++) {
      parent[i] = i;
   }
   /* Component membership ignores link direction; hidden legacy rig
    * hardware does not introduce invisible obstacles. */
   for (guint e = 0; edges && e < edge_count; e++) {
      guint a = edges[e].from, b = edges[e].to;
      if (a >= count || b >= count || a == b || nodes[a].hidden || nodes[b].hidden) {
         continue;
      }
      while (parent[a] != a) {
         a = parent[a] = parent[parent[a]];
      }
      while (parent[b] != b) {
         b = parent[b] = parent[parent[b]];
      }
      if (a != b) {
         parent[b] = a;
      }
      degree[edges[e].to]++;
   }
   /* Longest path through acyclic parts, choosing the first available
    * layer for any cycles instead of looping forever on feedback links. */
   guint head = 0, tail = 0;
   for (guint i = 0; i < count; i++) {
      if (!nodes[i].hidden && !degree[i]) {
         queue[tail++] = i;
      }
   }
   while (head < tail) {
      guint from = queue[head++];
      if (visited[from]) {
         continue;
      }
      visited[from] = TRUE;
      for (guint e = 0; edges && e < edge_count; e++) {
         if (edges[e].from != from || edges[e].to >= count || nodes[edges[e].to].hidden) {
            continue;
         }
         guint to = edges[e].to;
         level[to] = MAX(level[to], level[from] + 1);
         if (degree[to] && !--degree[to]) {
            queue[tail++] = to;
         }
      }
   }
   /* Remaining strongly connected nodes use stable insertion order.
    * Their connections are still drawn; they cannot inflate depth. */
   for (guint i = 0; i < count; i++) {
      if (!nodes[i].hidden && !visited[i]) {
         level[i] = 0;
         visited[i] = TRUE;
      }
   }
   double next_y = 38.;
   for (guint seed = 0; seed < count; seed++) {
      if (nodes[seed].hidden) {
         continue;
      }
      guint root = seed;
      while (parent[root] != root) {
         root = parent[root] = parent[parent[root]];
      }
      if (root != seed) {
         continue;
      }
      guint max_level = 0;
      for (guint i = 0; i < count; i++) {
         if (nodes[i].hidden) {
            continue;
         }
         guint r = i;
         while (parent[r] != r) {
            r = parent[r] = parent[parent[r]];
         }
         if (r == seed) {
            max_level = MAX(max_level, MIN(level[i], count - 1));
         }
      }
      memset(rank, 0, sizeof(*rank) * count);
      guint max_rows = 0;
      for (guint i = 0; i < count; i++) {
         if (nodes[i].hidden) {
            continue;
         }
         guint r = i;
         while (parent[r] != r) {
            r = parent[r] = parent[parent[r]];
         }
         if (r != seed) {
            continue;
         }
         const guint layer = MIN(level[i], count - 1);
         const guint row = rank[layer]++;
         nodes[i].x = 38. + layer * sx;
         nodes[i].y = next_y + row * sy;
         max_rows = MAX(max_rows, row + 1);
      }
      next_y += MAX(1u, max_rows) * sy + MAX(85., row_gap);
   }
   g_free(parent);
   g_free(degree);
   g_free(level);
   g_free(queue);
   g_free(visited);
   g_free(rank);
}

/* Geometric shove, without touching graph wiring or persistent positions.
 * Candidate boxes are private until all collisions and bounds are solved.
 * Propagation is directional: only unselected neighbors move. */
gboolean rr_gtk_graph_shove(rr_gtk_graph_shove_box_t *boxes, guint count, double dx, double dy, double gap, double limit_x, double limit_y) {
   if (!boxes || !count || count > 4096 || !isfinite(dx) || !isfinite(dy) || !isfinite(gap) || gap < 0. || !isfinite(limit_x) || !isfinite(limit_y) ||
       limit_x <= 0. || limit_y <= 0.) {
      return FALSE;
   }
   rr_gtk_graph_shove_box_t *work = g_memdup2(boxes, sizeof(*boxes) * count);
   guint8 *pending = g_new0(guint8, count);
   guint *queue = g_new(guint, count * count);
   guint head = 0, tail = 0;
   gboolean valid = TRUE;
   /* Chosen dominant direction remains stable throughout a drag. This
    * prevents alternating pushes and makes chained boxes move predictably. */
   gboolean horizontal = fabs(dx) >= fabs(dy);
   double sign = horizontal ? (dx < 0. ? -1. : 1.) : (dy < 0. ? -1. : 1.);
   for (guint i = 0; i < count; i++) {
      if (work[i].hidden) {
         continue;
      }
      if (!isfinite(work[i].x) || !isfinite(work[i].y) || !isfinite(work[i].w) || !isfinite(work[i].h) || work[i].w <= 0. || work[i].h <= 0.) {
         valid = FALSE;
         break;
      }
      if (work[i].selected) {
         work[i].x += dx;
         work[i].y += dy;
         queue[tail++] = i;
         pending[i] = 1;
      }
   }
   guint steps = 0;
   while (valid && head < tail) {
      if (++steps > count * count) {
         valid = FALSE;
         break;
      }
      guint i = queue[head++];
      pending[i] = 0;
      const rr_gtk_graph_shove_box_t a = work[i];
      if (a.x < 0. || a.y < 0. || a.x + a.w > limit_x || a.y + a.h > limit_y) {
         valid = FALSE;
         break;
      }
      for (guint j = 0; j < count; j++) {
         rr_gtk_graph_shove_box_t *b = &work[j];
         if (i == j || b->hidden) {
            continue;
         }
         /* A selected group is rigid; selected-to-selected overlap is
          * preexisting geometry, not a reason to move either member. */
         if (a.selected && b->selected) {
            continue;
         }
         if (a.x >= b->x + b->w || a.x + a.w <= b->x || a.y >= b->y + b->h || a.y + a.h <= b->y) {
            continue;
         }
         if (b->selected) {
            valid = FALSE;
            break;
         }
         /* Move every obstructing neighbor by the same incremental
          * displacement, preserving the space between consecutive blocks.
          * Never teleport a neighbor to the far side of the dragged one. */
         double coord = horizontal ? b->x + dx : b->y + dy;
         const double clear = horizontal ? (sign > 0. ? a.x + a.w + gap : a.x - b->w - gap) : (sign > 0. ? a.y + a.h + gap : a.y - b->h - gap);
         if (horizontal) {
            if (sign > 0.) {
               coord = MAX(coord, clear);
            } else {
               coord = MIN(coord, clear);
            }
            if (sign > 0. && coord <= b->x) {
               continue;
            }
            if (sign < 0. && coord >= b->x) {
               continue;
            }
            b->x = coord;
         } else {
            if (sign > 0.) {
               coord = MAX(coord, clear);
            } else {
               coord = MIN(coord, clear);
            }
            if (sign > 0. && coord <= b->y) {
               continue;
            }
            if (sign < 0. && coord >= b->y) {
               continue;
            }
            b->y = coord;
         }
         /* A node can be queued more than once as another branch of a
          * shove reaches it; keep queue bounded with a pending set. */
         if (!pending[j]) {
            if (tail >= count * count) {
               valid = FALSE;
               break;
            }
            queue[tail++] = j;
            pending[j] = 1;
         }
      }
   }
   if (valid) {
      for (guint i = 0; i < count; i++) {
         const rr_gtk_graph_shove_box_t *b = &work[i];
         if (!b->hidden && (b->x < 0. || b->y < 0. || b->x + b->w > limit_x || b->y + b->h > limit_y)) {
            valid = FALSE;
            break;
         }
      }
   }
   if (valid) {
      memcpy(boxes, work, sizeof(*boxes) * count);
   }
   g_free(work);
   g_free(pending);
   g_free(queue);
   return valid;
}
