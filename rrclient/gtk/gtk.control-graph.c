#include <pango/pangocairo.h>
// SPDX-License-Identifier: GPL-2.0-only
/* GTK-only view/controller for the bounded, generic boolean control graph.
 * No GTK gesture ever transmits PTT. The physical TX sink must separately
 * enforce authorization, interlocks and loss-of-signal release. */
#include "gtk.control-graph.h"
#include <rrclient/logic.model.h>
#include <rrclient/audio.h>
#include <rrclient/local.modem.h>
#include <rrclient/audio.blocks.h>
#include <rrclient/database.h>
#include <rrclient/gtk/gtk.graph.h>
#include "gtk.wire-sag.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern void rr_gtk_routing_append_context_actions(GtkWidget *menu, const char *id);
static rr_logic_source_position_cb source_position;
static rr_logic_sink_attach_cb sink_attach;
static gpointer callback_user;
static const char *logic_gate_face_name(rr_gate_kind_t kind) {
   return kind == RR_GATE_NOT ? "INVERTER" : rr_gate_kind_name(kind);
}
static const char *logic_gate_choice_name(rr_gate_kind_t kind) {
   return kind == RR_GATE_NOT ? "INVERTER (NOT)" : rr_gate_kind_name(kind);
}
static gint drag_block = -1, drag_wire = -1, resize_note = -1;
static uint32_t active_logic_page = 1;
static gboolean logic_on_page(const char *id) {
   return rr_logic_page_of(id) == active_logic_page;
}

static double resize_origin_w, resize_origin_h, resize_start_x, resize_start_y;
static double connection_snap_radius = 16.;
void rr_logic_canvas_set_snap_distance(double radius) {
   connection_snap_radius = CLAMP(radius, 6., 80.);
}

static rr_logic_canvas_selected_cb selected_cb;
static gpointer selected_user;
static gboolean reverse_drag;
static char reverse_to[RR_CONTROL_NAME_LEN];
static unsigned reverse_pin;
static double drag_dx, drag_dy, mouse_x, mouse_y;
static double logic_block_width(const gate_view_t *b);
static double logic_block_height(const gate_view_t *b);
static char drag_from[RR_CONTROL_NAME_LEN];
static gboolean place_pending;
static double place_x, place_y;
static char last_created[RR_CONTROL_NAME_LEN];
void rr_logic_canvas_place_next(double x, double y) {
   place_pending = TRUE;
   place_x = CLAMP(x, 0., 100000.);
   place_y = CLAMP(y, 0., 100000.);
}
const char *rr_logic_canvas_last_created(void) {
   return last_created;
}
static void placement(gate_view_t *b) {
   if (!place_pending) {
      return;
   }
   b->x = CLAMP(place_x - logic_block_width(b) / 2., 0., 100000.);
   b->y = CLAMP(place_y - logic_block_height(b) / 2., 0., 100000.);
   place_pending = FALSE;
}
/* Sign labels and fonts are user-editable. Measure their actual Pango
 * width (not byte count) once per style, then share it with drawing,
 * hit-testing, page bounds and drag selection. */
typedef struct {
   double width, height;
} logic_sign_dimensions_t;
static GHashTable *sign_dimensions_cache;
/* Cache both dimensions: signs expand horizontally for long labels and
 * vertically for large user-selected fonts. All painting and picking uses
 * the same measured geometry, never a magic 216x152 hitbox. */
static logic_sign_dimensions_t logic_sign_size(const gate_view_t *b) {
   const logic_sign_dimensions_t base = {RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H};
   if (!b || !b->sign || b->note) {
      return base;
   }
   if (!sign_dimensions_cache) {
      sign_dimensions_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   char *key = g_strdup_printf("%s\037%s\037%s", b->font, b->label, b->off_label);
   logic_sign_dimensions_t *cached = g_hash_table_lookup(sign_dimensions_cache, key);
   if (cached) {
      logic_sign_dimensions_t size = *cached;
      g_free(key);
      return size;
   }
   PangoContext *context = pango_font_map_create_context(pango_cairo_font_map_get_default());
   PangoLayout *layout = pango_layout_new(context);
   PangoFontDescription *font = pango_font_description_from_string(b->font);
   pango_layout_set_font_description(layout, font);
   pango_layout_set_single_paragraph_mode(layout, TRUE);
   pango_layout_set_text(layout, b->label, -1);
   int measured_w = 0, measured_h = 0;
   pango_layout_get_pixel_size(layout, &measured_w, &measured_h);
   if (b->off_label[0]) {
      pango_layout_set_text(layout, b->off_label, -1);
      int off_w = 0, off_h = 0;
      pango_layout_get_pixel_size(layout, &off_w, &off_h);
      measured_w = MAX(measured_w, off_w);
      measured_h = MAX(measured_h, off_h);
   }
   logic_sign_dimensions_t size = {CLAMP((double)measured_w + 72., (double)RR_GTK_GRAPH_NODE_W, 1600.),
                                   CLAMP(((double)measured_h + 46.) / .67, (double)RR_GTK_GRAPH_NODE_H, 800.)};
   pango_font_description_free(font);
   g_object_unref(layout);
   g_object_unref(context);
   if (g_hash_table_size(sign_dimensions_cache) > 256) {
      g_hash_table_remove_all(sign_dimensions_cache);
   }
   logic_sign_dimensions_t *saved = g_new(logic_sign_dimensions_t, 1);
   *saved = size;
   g_hash_table_insert(sign_dimensions_cache, key, saved);
   return size;
}
static double logic_sign_width(const gate_view_t *b) {
   return logic_sign_size(b).width;
}
static double logic_sign_height(const gate_view_t *b) {
   return logic_sign_size(b).height;
}
static double logic_block_width(const gate_view_t *b) {
   return b->note ? b->width : b->sign ? logic_sign_width(b) : RR_GTK_GRAPH_NODE_W;
}
static double logic_block_height(const gate_view_t *b) {
   return b->note ? b->height : b->sign ? logic_sign_height(b) : RR_GTK_GRAPH_NODE_H;
}
/* These positions follow the actual Cairo gate silhouettes rather than
 * the containing layout cell. For OR-family gates the recessed input
 * boundary curves as Y changes. Inverter outputs follow their bubble. */
static double input_x(const gate_view_t *b, unsigned pin) {
   if (b->sign) {
      return b->x + logic_sign_width(b) * .09;
   }
   if (b->constant) {
      return b->x;
   }
   const gboolean curved = b->kind == RR_GATE_OR || b->kind == RR_GATE_XOR || b->kind == RR_GATE_NOR || b->kind == RR_GATE_XNOR;
   double fraction = .22;
   if (curved) {
      /* OR/XOR's left edge is a cubic Bezier from (23%,100%) to
       * (23%,0%), with both control points at (43%,50%). Invert
       * y(t) numerically so every pin center sits on that edge. */
      double py = b->inputs == 1 ? 56. : 20. + 72. * pin / (b->inputs - 1);
      double target = CLAMP(py / RR_GTK_GRAPH_NODE_H, 0., 1.);
      double lo = 0., hi = 1.;
      for (unsigned i = 0; i < 24; i++) {
         double t = (lo + hi) * .5;
         double y = 1. - 3. * t * t + 2. * t * t * t;
         if (y > target) {
            lo = t;
         } else {
            hi = t;
         }
      }
      double t = (lo + hi) * .5;
      fraction = .23 + .60 * t * (1. - t);
   } else if (b->kind == RR_GATE_NOT) {
      fraction = .24;
   }
   return b->x + RR_GTK_GRAPH_NODE_W * fraction;
}
static double output_x(const gate_view_t *b) {
   double fraction = .76;
   if (b->constant) {
      fraction = .91;
   } else {
      switch (b->kind) {
         case RR_GATE_AND:
            fraction = .48 + (RR_GTK_GRAPH_NODE_H * .40) / RR_GTK_GRAPH_NODE_W;
            break;
         case RR_GATE_NAND:
            fraction = .78 + 5.8 / RR_GTK_GRAPH_NODE_W;
            break;
         case RR_GATE_OR:
         case RR_GATE_XOR:
            fraction = .86;
            break;
         case RR_GATE_NOR:
         case RR_GATE_XNOR:
            fraction = .90 + 5.8 / RR_GTK_GRAPH_NODE_W;
            break;
         case RR_GATE_NOT:
            fraction = .84 + 5.8 / RR_GTK_GRAPH_NODE_W;
            break;
         default:
            break;
      }
   }
   return b->x + RR_GTK_GRAPH_NODE_W * fraction;
}

uint32_t rr_logic_canvas_get_page(void) {
   return active_logic_page;
}
void rr_logic_canvas_set_page(uint32_t page) {
   gboolean found = FALSE;
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      rr_page_info_t info;
      if (rr_logic_page_at(i, &info) && info.id == page) {
         found = TRUE;
         break;
      }
   }
   if (!found) {
      return;
   }
   active_logic_page = page;
   drag_block = drag_wire = resize_note = -1;
   if (GTK_IS_WIDGET(callback_user)) {
      gtk_widget_queue_draw(GTK_WIDGET(callback_user));
   }
}
static void changed(void) {
   if (GTK_IS_WIDGET(callback_user)) {
      gtk_widget_queue_draw(GTK_WIDGET(callback_user));
   }
}
static void save_model(void) {
   rr_logic_save();
   changed();
}
static gboolean connect_one(const char *src, const char *dst, unsigned pin, gboolean save) {
   gboolean ok = rr_logic_connect(src, dst, pin, save);
   if (ok) {
      changed();
   }
   return ok;
}
static gboolean remove_wire_index(unsigned i) {
   gboolean ok = rr_logic_disconnect_index(i);
   if (ok) {
      changed();
   }
   return ok;
}
static rr_gtk_graph_shape_t shape_for(rr_gate_kind_t kind) {
   switch (kind) {
      case RR_GATE_AND:
         return RR_GTK_GRAPH_SHAPE_AND;
      case RR_GATE_NAND:
         return RR_GTK_GRAPH_SHAPE_NAND;
      case RR_GATE_OR:
         return RR_GTK_GRAPH_SHAPE_OR;
      case RR_GATE_NOR:
         return RR_GTK_GRAPH_SHAPE_NOR;
      case RR_GATE_XOR:
         return RR_GTK_GRAPH_SHAPE_XOR;
      case RR_GATE_XNOR:
         return RR_GTK_GRAPH_SHAPE_XNOR;
      case RR_GATE_NOT:
         return RR_GTK_GRAPH_SHAPE_NOT;
      default:
         return RR_GTK_GRAPH_SHAPE_RECT;
   }
}
static double pin_y(const gate_view_t *b, unsigned pin) {
   if (b->sign) {
      return b->y + logic_sign_height(b) * .73;
   }
   return b->y + (b->inputs == 1 ? 56. : 20. + (72. * pin / (b->inputs - 1)));
}
static gboolean pin_hit(double x, double y, gate_view_t **target, unsigned *pin) {
   double best = connection_snap_radius;
   gboolean found = FALSE;
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      for (unsigned p = 0; p < b->inputs; p++) {
         double d = hypot(x - input_x(b, p), y - pin_y(b, p));
         if (d < best) {
            best = d;
            *target = b;
            *pin = p;
            found = TRUE;
         }
      }
   }
   return found;
}
static gboolean solar_pin_name(const gate_view_t *b, unsigned pin, char id[RR_CONTROL_NAME_LEN]) {
   if (!b || !b->timer || b->timer_mode < 4 || pin > 2) {
      return FALSE;
   }
   if (pin == 0) {
      g_strlcpy(id, b->id, RR_CONTROL_NAME_LEN);
   } else {
      g_snprintf(id, RR_CONTROL_NAME_LEN, "%s.%s", b->id, pin == 1 ? "dusk" : "dawn");
   }
   return TRUE;
}
static gboolean solar_pin_lookup(const char *id, const gate_view_t **out, unsigned *pin) {
   if (!id) {
      return FALSE;
   }
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      const gate_view_t *b = &rr_logic_blocks[i];
      if (!b->timer || b->timer_mode < 4) {
         continue;
      }
      char candidate[RR_CONTROL_NAME_LEN];
      for (unsigned j = 0; j < 3; j++) {
         if (solar_pin_name(b, j, candidate) && !strcmp(candidate, id)) {
            *out = b;
            *pin = j;
            return TRUE;
         }
      }
   }
   return FALSE;
}
static double solar_pin_y(const gate_view_t *b, unsigned pin) {
   return b->y + (pin == 0 ? 56. : pin == 1 ? 28. : 84.);
}
static gboolean output_hit(double x, double y, char out[RR_CONTROL_NAME_LEN]) {
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      if (b->timer && b->timer_mode >= 4) {
         for (unsigned pin = 0; pin < 3; pin++) {
            if (hypot(x - output_x(b), y - solar_pin_y(b, pin)) < connection_snap_radius) {
               solar_pin_name(b, pin, out);
               return TRUE;
            }
         }
      } else if (!b->sign && hypot(x - output_x(b), y - b->y - 56.) < connection_snap_radius) {
         g_strlcpy(out, b->id, RR_CONTROL_NAME_LEN);
         return TRUE;
      }
   }
   if (source_position) {
      const char *local = RRCLIENT_ROUTING_PTT_LOCAL;
      double sx, sy;
      if (source_position(local, &sx, &sy, callback_user) && hypot(x - sx, y - sy) < connection_snap_radius) {
         g_strlcpy(out, local, RR_CONTROL_NAME_LEN);
         return TRUE;
      }
      for (unsigned i = 1; i <= RR_LOCAL_MODEM_MAX; i++) {
         char id[64];
         g_snprintf(id, sizeof(id), "modem%u.ptt", i);
         if (source_position(id, &sx, &sy, callback_user) && hypot(x - sx, y - sy) < 15.) {
            g_strlcpy(out, id, RR_CONTROL_NAME_LEN);
            return TRUE;
         }
      }
      for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
         rr_audio_utility_info_t info;
         if (!rr_audio_utility_get(i, &info) || info.kind != 'V') {
            continue;
         }
         char id[64];
         g_snprintf(id, sizeof(id), "proc.utility.%u", i);
         if (source_position(id, &sx, &sy, callback_user) && hypot(x - sx, y - sy) < connection_snap_radius) {
            g_strlcpy(out, id, RR_CONTROL_NAME_LEN);
            return TRUE;
         }
      }
   }
   return FALSE;
}
gboolean rr_logic_canvas_output_at(double x, double y, char *id, size_t capacity) {
   if (!id || capacity == 0) {
      return FALSE;
   }
   id[0] = 0;
   char source[RR_CONTROL_NAME_LEN];
   if (!output_hit(x, y, source)) {
      return FALSE;
   }
   g_strlcpy(id, source, capacity);
   return TRUE;
}
static void logic_timer_redraw(void *user) {
   (void)user;
   changed();
}
void rr_logic_canvas_init(rr_logic_source_position_cb position, rr_logic_sink_attach_cb attach, gpointer user) {
   source_position = position;
   sink_attach = attach;
   callback_user = user;
   rr_logic_model_init();
   rr_logic_timer_set_notify(logic_timer_redraw, NULL);
}
gboolean rr_logic_canvas_output_position(const char *name, double *x, double *y) {
   if (!name || !x || !y) {
      return FALSE;
   }
   const gate_view_t *solar = NULL;
   unsigned pin = 0;
   if (solar_pin_lookup(name, &solar, &pin)) {
      if (!logic_on_page(solar->id)) {
         return FALSE;
      }
      *x = output_x(solar);
      *y = solar_pin_y(solar, pin);
      return TRUE;
   }
   gate_view_t *b = rr_logic_find(name);
   if (!b || b->sign || !logic_on_page(name)) {
      return FALSE;
   }
   *x = output_x(b);
   *y = b->y + 56.;
   return TRUE;
}
gboolean rr_logic_canvas_output(const char *name, bool *valid, bool *high) {
   return rr_logic_output(name, valid, high);
}
void rr_logic_canvas_signal(const char *name, bool valid, bool high) {
   rr_logic_signal(name, valid, high);
   changed();
}
void rr_logic_canvas_reset_sources(void) {
   rr_logic_reset_sources();
   changed();
}
void rr_logic_canvas_bounds(double *width, double *height) {
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      *width = MAX(*width, b->x + logic_block_width(b) + 45.);
      *height = MAX(*height, b->y + logic_block_height(b) + 45.);
   }
}
/* LEDs are separate from connectors: rim for legibility, green HIGH,
 * red LOW, muted gray for missing/unresolved values. Draw inside the gate. */
static void logic_status_light(cairo_t *cr, double x, double y, gboolean valid, gboolean high) {
   cairo_save(cr);
   cairo_new_path(cr);
   cairo_arc(cr, x, y, 5.5, 0, 2 * G_PI);
   cairo_set_source_rgb(cr, .09, .12, .14);
   cairo_fill_preserve(cr);
   cairo_set_source_rgb(cr, .62, .68, .72);
   cairo_set_line_width(cr, 1.1);
   cairo_stroke(cr);
   cairo_new_path(cr);
   cairo_arc(cr, x, y, 3.8, 0, 2 * G_PI);
   if (!valid) {
      cairo_set_source_rgb(cr, .40, .43, .47);
   } else if (high) {
      cairo_set_source_rgb(cr, .25, .91, .38);
   } else {
      cairo_set_source_rgb(cr, .91, .25, .27);
   }
   cairo_fill(cr);
   cairo_restore(cr);
}
/* Original, plain-paper annotation motif: warm face, small folded
 * corner, thin shadow and a diagonal resize grip; no branded artwork. */
static void draw_note(cairo_t *cr, const gate_view_t *b) {
   double x = b->x, y = b->y, w = b->width > 0 ? b->width : 220.;
   double h = b->height > 0 ? b->height : 160., fold = 17.;
   cairo_save(cr);
   cairo_set_source_rgba(cr, 0., 0., 0., .23);
   cairo_rectangle(cr, x + 4., y + 5., w, h);
   cairo_fill(cr);
   cairo_new_path(cr);
   cairo_move_to(cr, x, y);
   cairo_line_to(cr, x + w - fold, y);
   cairo_line_to(cr, x + w, y + fold);
   cairo_line_to(cr, x + w, y + h);
   cairo_line_to(cr, x, y + h);
   cairo_close_path(cr);
   uint32_t rgb = b->off_bg;
   double r = ((rgb >> 16) & 255) / 255., g = ((rgb >> 8) & 255) / 255., bl = (rgb & 255) / 255.;
   cairo_set_source_rgb(cr, r, g, bl);
   cairo_fill_preserve(cr);
   cairo_set_line_width(cr, 1.1);
   cairo_set_source_rgba(cr, .31, .27, .16, .52);
   cairo_stroke(cr);
   cairo_new_path(cr);
   cairo_move_to(cr, x + w - fold, y);
   cairo_line_to(cr, x + w - fold, y + fold);
   cairo_line_to(cr, x + w, y + fold);
   cairo_close_path(cr);
   cairo_set_source_rgb(cr, r * .88, g * .88, bl * .84);
   cairo_fill_preserve(cr);
   cairo_set_source_rgba(cr, .38, .32, .20, .45);
   cairo_stroke(cr);
   cairo_set_source_rgba(cr, .36, .30, .17, .18);
   cairo_set_line_width(cr, .8);
   cairo_move_to(cr, x + 10., y + 35.);
   cairo_line_to(cr, x + w - 10., y + 35.);
   cairo_stroke(cr);
   PangoLayout *layout = pango_cairo_create_layout(cr);
   PangoFontDescription *font = pango_font_description_from_string(b->font);
   pango_layout_set_font_description(layout, font);
   pango_layout_set_text(layout, b->label, -1);
   pango_layout_set_width(layout, (int)((w - 24.) * PANGO_SCALE));
   pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_height(layout, (int)((h - 56.) * PANGO_SCALE));
   cairo_set_source_rgb(cr, ((b->off_fg >> 16) & 255) / 255., ((b->off_fg >> 8) & 255) / 255., (b->off_fg & 255) / 255.);
   cairo_move_to(cr, x + 12., y + 44.);
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   /* Bottom-right corner is also the draggable size affordance. */
   cairo_set_source_rgba(cr, .35, .30, .19, .60);
   cairo_set_line_width(cr, 1.);
   for (unsigned i = 0; i < 3; i++) {
      double d = 5. + i * 5.;
      cairo_move_to(cr, x + w - d, y + h - 3.);
      cairo_line_to(cr, x + w - 3., y + h - d);
   }
   cairo_stroke(cr);
   if (selected_cb && selected_cb(b->id, selected_user)) {
      cairo_set_source_rgba(cr, .20, .55, .93, .90);
      cairo_set_line_width(cr, 2.);
      cairo_rectangle(cr, x - 3., y - 3., w + 6., h + 6.);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
/* Highlight direct boolean hops from the selected graph roots, using
 * precisely the same pin positions and sag as ordinary logic cables. */
void rr_logic_canvas_highlight_wires(cairo_t *cr, GHashTable *roots) {
   if (!cr || !roots || !rr_logic_model) {
      return;
   }
   cairo_save(cr);
   cairo_set_source_rgba(cr, .9, 1., .12, .98);
   cairo_set_line_width(cr, 5.);
   cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      const wire_view_t *wire = &rr_logic_wires[i];
      if (!g_hash_table_contains(roots, wire->from) && !g_hash_table_contains(roots, wire->to)) {
         continue;
      }
      if (!logic_on_page(wire->from) || !logic_on_page(wire->to)) {
         continue;
      }
      gate_view_t *dest = rr_logic_find(wire->to);
      if (!dest || wire->pin >= dest->inputs) {
         continue;
      }
      double sx, sy;
      if (!rr_logic_canvas_output_position(wire->from, &sx, &sy) && (!source_position || !source_position(wire->from, &sx, &sy, callback_user))) {
         continue;
      }
      double dx = input_x(dest, wire->pin), dy = pin_y(dest, wire->pin);
      double start, end, cx, cy0, cy1;
      rr_patchbay_wire_stem_controls(sx, sy, dx, dy, rr_gtk_graph_wire_sag(), &start, &end, &cx, &cy0, &cy1);
      cairo_move_to(cr, sx, sy);
      cairo_line_to(cr, start, sy);
      cairo_curve_to(cr, cx, cy0, cx, cy1, end, dy);
      cairo_line_to(cr, dx, dy);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
/* ON AIR and generic text indicators share one auto-sized sign face.
 * The input is at the lower left straight edge of its utility silhouette,
 * never a floating circular jack outside the sign. */
static void logic_draw_sign(cairo_t *cr, const gate_view_t *b, gboolean valid, gboolean high) {
   const double w = logic_sign_width(b), h = logic_sign_height(b);
   const double x = b->x, y = b->y;
   cairo_save(cr);
   cairo_save(cr);
   cairo_translate(cr, 2.5, 4.);
   rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, x, y, w, h);
   cairo_set_source_rgba(cr, 0., 0., 0., .32);
   cairo_fill(cr);
   cairo_restore(cr);
   rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, x, y, w, h);
   cairo_set_source_rgb(cr, .12, .20, .29);
   cairo_fill_preserve(cr);
   cairo_set_source_rgb(cr, .51, .66, .76);
   cairo_set_line_width(cr, 1.5);
   cairo_stroke(cr);
   cairo_save(cr);
   rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, x, y, w, h);
   cairo_clip(cr);
   cairo_set_source_rgba(cr, .04, .55, .45, .35);
   cairo_rectangle(cr, x, y + h * .66, w * .50, h * .34);
   cairo_fill(cr);
   cairo_set_source_rgba(cr, .07, .31, .76, .28);
   cairo_rectangle(cr, x + w * .50, y + h * .66, w * .50, h * .34);
   cairo_fill(cr);
   cairo_restore(cr);

   /* Stable, centered header above the input row. Custom sign text lives
    * in the roomy middle band, with the exact selected font and colors. */
   PangoLayout *heading = pango_cairo_create_layout(cr);
   PangoFontDescription *heading_font = pango_font_description_from_string("Sans Bold 10");
   pango_layout_set_font_description(heading, heading_font);
   pango_layout_set_text(heading, !g_ascii_strcasecmp(b->label, "ON AIR") ? "ON AIR" : "TEXT INDICATOR", -1);
   pango_layout_set_alignment(heading, PANGO_ALIGN_CENTER);
   pango_layout_set_width(heading, (int)((w - 30.) * PANGO_SCALE));
   cairo_set_source_rgb(cr, .92, .96, .99);
   cairo_move_to(cr, x + 15., y + 10.);
   pango_cairo_show_layout(cr, heading);
   pango_font_description_free(heading_font);
   g_object_unref(heading);

   uint32_t bg = valid && high ? b->color : b->off_bg;
   uint32_t fg = valid && high ? b->on_fg : b->off_fg;
   cairo_set_source_rgb(cr, ((bg >> 16) & 255) / 255., ((bg >> 8) & 255) / 255., (bg & 255) / 255.);
   cairo_rectangle(cr, x + 24., y + 38., w - 48., h * .67 - 38.);
   cairo_fill_preserve(cr);
   if (b->border) {
      cairo_set_source_rgb(cr, .52, .61, .68);
      cairo_set_line_width(cr, 1.);
      cairo_stroke(cr);
   } else {
      cairo_new_path(cr);
   }
   PangoLayout *layout = pango_cairo_create_layout(cr);
   PangoFontDescription *font = pango_font_description_from_string(b->font);
   pango_layout_set_font_description(layout, font);
   pango_layout_set_single_paragraph_mode(layout, TRUE);
   pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
   pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
   pango_layout_set_width(layout, (int)((w - 60.) * PANGO_SCALE));
   pango_layout_set_text(layout, (!valid || !high) && b->off_label[0] ? b->off_label : b->label, -1);
   int tw = 0, th = 0;
   pango_layout_get_pixel_size(layout, &tw, &th);
   cairo_set_source_rgb(cr, ((fg >> 16) & 255) / 255., ((fg >> 8) & 255) / 255., (fg & 255) / 255.);
   cairo_move_to(cr, x + 30., y + (38. + h * .67) * .5 - th * .5);
   pango_cairo_show_layout(cr, layout);
   pango_font_description_free(font);
   g_object_unref(layout);
   rr_gtk_graph_named_port_draw(cr, input_x(b, 0), pin_y(b, 0), RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE, "PTT INPUT");
   logic_status_light(cr, x + w - 24., pin_y(b, 0), valid, high);
   if (selected_cb && selected_cb(b->id, selected_user)) {
      cairo_set_source_rgba(cr, .25, .75, 1., .85);
      rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, x - 2., y - 2., w + 4., h + 4.);
      cairo_set_line_width(cr, 2.);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
void rr_logic_canvas_draw(cairo_t *cr) {
   if (!rr_logic_model) {
      return;
   }
   cairo_save(cr);
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      wire_view_t *w = &rr_logic_wires[i];
      if (!logic_on_page(w->from) || !logic_on_page(w->to)) {
         continue;
      }
      gate_view_t *dest = rr_logic_find(w->to);
      if (!dest || w->pin >= dest->inputs) {
         continue;
      }
      double sx, sy;
      if (!rr_logic_canvas_output_position(w->from, &sx, &sy) && (!source_position || !source_position(w->from, &sx, &sy, callback_user))) {
         continue;
      }
      double dx = input_x(dest, w->pin), dy = pin_y(dest, w->pin);
      double start, end, mx, cy0, cy1;
      rr_patchbay_wire_stem_controls(sx, sy, dx, dy, rr_gtk_graph_wire_sag(), &start, &end, &mx, &cy0, &cy1);
      cairo_new_path(cr);
      cairo_set_source_rgb(cr, .96, .20, .20);
      cairo_set_line_width(cr, 2.3);
      cairo_move_to(cr, sx, sy);
      cairo_line_to(cr, start, sy);
      cairo_curve_to(cr, mx, cy0, mx, cy1, end, dy);
      cairo_line_to(cr, dx, dy);
      cairo_path_t *wire_path = cairo_copy_path(cr);
      if (wire_path) {
         cairo_save(cr);
         cairo_translate(cr, 1.5, 2.5);
         cairo_new_path(cr);
         cairo_append_path(cr, wire_path);
         cairo_set_line_width(cr, 4.);
         cairo_set_source_rgba(cr, 0., 0., 0., .36);
         cairo_stroke(cr);
         cairo_restore(cr);
         cairo_new_path(cr);
         cairo_append_path(cr, wire_path);
         cairo_path_destroy(wire_path);
      }
      cairo_stroke(cr);
   }
   if (drag_wire >= 0) {
      double sx = mouse_x, sy = mouse_y, dx = mouse_x, dy = mouse_y;
      if (reverse_drag) {
         gate_view_t *dest = rr_logic_find(reverse_to);
         if (!dest) {
            goto skip_preview;
         }
         dx = input_x(dest, reverse_pin);
         dy = pin_y(dest, reverse_pin);
      } else if (!rr_logic_canvas_output_position(drag_from, &sx, &sy) && (!source_position || !source_position(drag_from, &sx, &sy, callback_user))) {
         goto skip_preview;
      }
      cairo_new_path(cr);
      cairo_set_source_rgb(cr, .96, .20, .20);
      cairo_set_line_width(cr, 2.);
      const double dash[] = {5., 4.};
      cairo_set_dash(cr, dash, 2, 0.);
      cairo_move_to(cr, sx, sy);
      double start, end, mx, cy0, cy1;
      rr_patchbay_wire_stem_controls(sx, sy, dx, dy, rr_gtk_graph_wire_sag(), &start, &end, &mx, &cy0, &cy1);
      cairo_line_to(cr, start, sy);
      cairo_curve_to(cr, mx, cy0, mx, cy1, end, dy);
      cairo_line_to(cr, dx, dy);
      cairo_stroke(cr);
      cairo_set_dash(cr, NULL, 0, 0);
   }
skip_preview:;
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      if (b->note) {
         draw_note(cr, b);
         continue;
      }
      bool valid = false, high = false;
      if (b->sign) {
         rr_logic_sign_state(b->id, &valid, &high);
         logic_draw_sign(cr, b, valid, high);
         continue;
      }
      rr_logic_output(b->id, &valid, &high);
      rr_gtk_graph_port_t ports[35];
      char names[32][8];
      for (unsigned j = 0; j < b->inputs; j++) {
         char port[16];
         rr_control_graph_port_name(false, j, port, sizeof(port));
         g_strlcpy(names[j], port + 3, sizeof(names[j]));
         for (char *p = names[j]; *p; p++) {
            *p = g_ascii_toupper(*p);
         }
         ports[j] = (rr_gtk_graph_port_t){names[j], RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE, input_x(b, j) - b->x, pin_y(b, j) - b->y, FALSE};
      }
      ports[b->inputs] = (rr_gtk_graph_port_t){"OUT", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, output_x(b) - b->x, 56., FALSE};
      if (b->timer && b->timer_mode >= 4) {
         ports[b->inputs + 1] = (rr_gtk_graph_port_t){"DUSK", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, output_x(b) - b->x, 28., FALSE};
         ports[b->inputs + 2] = (rr_gtk_graph_port_t){"DAWN", RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, output_x(b) - b->x, 84., FALSE};
      }
      rr_gtk_graph_node_t view = {.x = b->x,
                                  .y = b->y,
                                  .title = b->sign       ? b->label
                                           : b->timer    ? (b->timer_mode == 0   ? "Timer: Duration"
                                                            : b->timer_mode == 1 ? "Timer: Delay"
                                                            : b->timer_mode == 2 ? "Timer: Repeat"
                                                            : b->timer_mode == 3 ? "Timer: Daily"
                                                                                 : "Solar Timer")
                                           : b->constant ? (b->level ? "TRUE" : "FALSE")
                                                         : logic_gate_face_name(b->kind),
                                  .shape = (b->constant || b->sign) ? RR_GTK_GRAPH_SHAPE_UTILITY : shape_for(b->kind),
                                  .ports = ports,
                                  .port_count = b->note ? 0 : b->inputs + (b->sign ? 0 : (b->timer && b->timer_mode >= 4 ? 3 : 1)),
                                  .io = RR_GTK_GRAPH_IO_BOTH,
                                  .selected = selected_cb && selected_cb(b->id, selected_user)};
      rr_gtk_graph_draw(cr, &view, 1, NULL, 0);
      cairo_set_source_rgb(cr, .96, .20, .20);
      cairo_set_font_size(cr, 10.);
      for (unsigned j = 0; j < (b->note ? 0 : b->inputs); j++) {
         double px = input_x(b, j), py = pin_y(b, j);
         /* The shared named port already paints its label. Don't
          * draw a duplicate outside the block where it clips or collides
          * with a neighboring block. Keep the live input-status LED. */
         gboolean connected = FALSE, fresh = TRUE, level = FALSE;
         for (unsigned w = 0; w < rr_logic_wire_count; w++) {
            if (strcmp(rr_logic_wires[w].to, b->id) || rr_logic_wires[w].pin != j) {
               continue;
            }
            bool valid_input = FALSE, high_input = FALSE;
            connected = TRUE;
            if (!rr_control_graph_output(rr_logic_model, rr_logic_wires[w].from, &valid_input, &high_input) || !valid_input) {
               fresh = FALSE;
            }
            if (valid_input && high_input) {
               level = TRUE;
            }
         }
         logic_status_light(cr, px + 12., py, connected && fresh, level);
         cairo_set_source_rgb(cr, .95, .95, .95);
      }
      cairo_set_source_rgb(cr, .94, .94, .94);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 9.);
      if (b->sign) {
         uint32_t bg = valid && high ? b->color : b->off_bg, fg = valid && high ? b->on_fg : b->off_fg;
         double x = b->x + 26., y = b->y + 36., width = RR_GTK_GRAPH_NODE_W - 48., height = 40.;
         cairo_save(cr);
         cairo_rectangle(cr, x, y, width, height);
         cairo_clip(cr);
         cairo_set_source_rgb(cr, ((bg >> 16) & 255) / 255., ((bg >> 8) & 255) / 255., (bg & 255) / 255.);
         cairo_paint(cr);
         PangoLayout *layout = pango_cairo_create_layout(cr);
         PangoFontDescription *font = pango_font_description_from_string(b->font);
         pango_layout_set_font_description(layout, font);
         pango_layout_set_text(layout, b->label, -1);
         pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
         pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
         pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
         int tw, th;
         pango_layout_get_pixel_size(layout, &tw, &th);
         cairo_set_source_rgb(cr, ((fg >> 16) & 255) / 255., ((fg >> 8) & 255) / 255., (fg & 255) / 255.);
         cairo_move_to(cr, x, y + (height - th) / 2.);
         pango_cairo_show_layout(cr, layout);
         if (b->border) {
            cairo_set_line_width(cr, 1.5);
            cairo_rectangle(cr, x + 1., y + 1., width - 2., height - 2.);
            cairo_stroke(cr);
         }
         pango_font_description_free(font);
         g_object_unref(layout);
         cairo_restore(cr);
         continue;
      }
      if (b->timer && b->timer_mode >= 4) {
         const char *names[] = {"OUT", "DUSK", "DAWN"};
         for (unsigned pin = 0; pin < 3; pin++) {
            char id[RR_CONTROL_NAME_LEN];
            solar_pin_name(b, pin, id);
            bool v = false, h = false;
            rr_logic_output(id, &v, &h);
            double y = solar_pin_y(b, pin);
            cairo_move_to(cr, output_x(b) - 53., y - 11.);
            cairo_show_text(cr, names[pin]);
            logic_status_light(cr, output_x(b) - 13., y, v, h);
         }
      } else {
         cairo_move_to(cr, output_x(b) - 41., b->y + 43.);
         cairo_show_text(cr, "OUT");
         logic_status_light(cr, output_x(b) - 13., b->y + 56., valid, high);
      }
   }
   cairo_restore(cr);
}
static void remove_wire(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *from = g_object_get_data(G_OBJECT(item), "from");
   const char *to = g_object_get_data(G_OBJECT(item), "to");
   unsigned pin = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "pin"));
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      if (!strcmp(rr_logic_wires[i].from, from) && !strcmp(rr_logic_wires[i].to, to) && rr_logic_wires[i].pin == pin) {
         remove_wire_index(i);
         break;
      }
   }
}
void rr_logic_canvas_set_selected_cb(rr_logic_canvas_selected_cb cb, gpointer user) {
   selected_cb = cb;
   selected_user = user;
}
void rr_logic_canvas_foreach_block(rr_logic_canvas_block_cb cb, gpointer user) {
   if (!cb) {
      return;
   }
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      if (logic_on_page(rr_logic_blocks[i].id)) {
         cb(rr_logic_blocks[i].id, rr_logic_blocks[i].x, rr_logic_blocks[i].y, logic_block_width(&rr_logic_blocks[i]), logic_block_height(&rr_logic_blocks[i]),
            user);
      }
   }
}
const char *rr_logic_canvas_hit_block(double x, double y) {
   for (int i = (int)rr_logic_block_count - 1; i >= 0; i--) {
      const gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      if (x >= b->x && x <= b->x + logic_block_width(b) && y >= b->y && y <= b->y + logic_block_height(b)) {
         return b->id;
      }
   }
   return NULL;
}
gboolean rr_logic_canvas_pin_at(double x, double y) {
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      const gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      if (b->timer && b->timer_mode >= 4) {
         for (unsigned j = 0; j < 3; j++) {
            if (hypot(x - output_x(b), y - solar_pin_y(b, j)) < connection_snap_radius) {
               return TRUE;
            }
         }
      } else if (!b->sign && hypot(x - output_x(b), y - b->y - 56.) < connection_snap_radius) {
         return TRUE;
      }
      for (unsigned pin = 0; pin < (b->note ? 0 : b->inputs); pin++) {
         if (hypot(x - input_x(b, pin), y - pin_y(b, pin)) < connection_snap_radius) {
            return TRUE;
         }
      }
   }
   return FALSE;
}
gboolean rr_logic_canvas_move_block(const char *id, double x, double y) {
   for (unsigned i = 0; i < rr_logic_block_count; i++) {
      if (!strcmp(rr_logic_blocks[i].id, id)) {
         rr_logic_blocks[i].x = x;
         rr_logic_blocks[i].y = y;
         return TRUE;
      }
   }
   return FALSE;
}
void rr_logic_canvas_save_positions(void) {
   save_model();
}
gboolean rr_logic_canvas_remove_block(const char *id) {
   if (!rr_logic_remove(id)) {
      return FALSE;
   }
   drag_block = drag_wire = -1;
   changed();
   return TRUE;
}
static void properties(gate_view_t *b, GtkWidget *parent) {
   if (b->timer) {
      GtkWidget *dialog = gtk_dialog_new_with_buttons(
         "Timer block", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
         "_Remove", GTK_RESPONSE_REJECT, "_Stop", GTK_RESPONSE_NO, "_Start", GTK_RESPONSE_YES, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
      GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      gtk_container_set_border_width(GTK_CONTAINER(box), 12);
      GtkWidget *mode = gtk_combo_box_text_new();
      const char *labels[] = {"Duration (HIGH until timeout)", "Delay (one-shot pulse)", "Repeat (periodic pulse)", "Daily (local wall-clock pulse)",
                              "Solar Timer (OUT / DUSK / DAWN)"};
      for (unsigned i = 0; i < G_N_ELEMENTS(labels); i++) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(mode), labels[i]);
      }
      gtk_combo_box_set_active(GTK_COMBO_BOX(mode), MIN(b->timer_mode, 4u));
      gtk_box_pack_start(GTK_BOX(box), mode, FALSE, FALSE, 4);
      GtkWidget *times = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      GtkWidget *fields[4];
      const char *names[] = {"Days", "Hours", "Minutes", "Seconds"};
      const double maximum[] = {14., 23., 59., 59.9};
      guint milliseconds = b->timer_ms;
      double values[] = {milliseconds / 86400000u, (milliseconds / 3600000u) % 24u, (milliseconds / 60000u) % 60u, (milliseconds % 60000u) / 1000.};
      for (unsigned i = 0; i < 4; i++) {
         GtkWidget *part = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
         fields[i] = gtk_spin_button_new_with_range(0, maximum[i], i == 3 ? .1 : 1.);
         if (i == 3) {
            gtk_spin_button_set_digits(GTK_SPIN_BUTTON(fields[i]), 1);
         }
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(fields[i]), values[i]);
         gtk_box_pack_start(GTK_BOX(part), gtk_label_new(names[i]), FALSE, FALSE, 2);
         gtk_box_pack_start(GTK_BOX(part), fields[i], FALSE, FALSE, 2);
         gtk_box_pack_start(GTK_BOX(times), part, FALSE, FALSE, 2);
      }
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Interval (days / hours / minutes / seconds)"), FALSE, FALSE, 4);
      gtk_box_pack_start(GTK_BOX(box), times, FALSE, FALSE, 4);
      GtkWidget *daily = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
      GtkWidget *clock[3];
      const char *clocknames[] = {"Hour", "Minute", "Second"};
      unsigned sod = b->timer_seconds_of_day;
      const unsigned clockvalues[] = {sod / 3600u, (sod / 60u) % 60u, sod % 60u};
      for (unsigned i = 0; i < 3; i++) {
         clock[i] = gtk_spin_button_new_with_range(0, i == 0 ? 23 : 59, 1);
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(clock[i]), clockvalues[i]);
         gtk_box_pack_start(GTK_BOX(daily), gtk_label_new(clocknames[i]), FALSE, FALSE, 2);
         gtk_box_pack_start(GTK_BOX(daily), clock[i], FALSE, FALSE, 2);
      }
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Daily time (host local time)"), FALSE, FALSE, 4);
      gtk_box_pack_start(GTK_BOX(box), daily, FALSE, FALSE, 4);
      GtkWidget *solar_threshold = gtk_combo_box_text_new();
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(solar_threshold), "Civil twilight (sun -6 degrees)");
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(solar_threshold), "RF greyline (sun -3 degrees)");
      gtk_combo_box_set_active(GTK_COMBO_BOX(solar_threshold), b->timer_on_event >= 2 ? 1 : 0);
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Solar threshold"), FALSE, FALSE, 4);
      gtk_box_pack_start(GTK_BOX(box), solar_threshold, FALSE, FALSE, 4);
      GtkWidget *solar_offsets[2];
      for (unsigned edge = 0; edge < 2; edge++) {
         GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
         gtk_box_pack_start(GTK_BOX(row), gtk_label_new(edge == 0 ? "DUSK pulse / OUT goes HIGH" : "DAWN pulse / OUT goes LOW"), FALSE, FALSE, 4);
         solar_offsets[edge] = gtk_spin_button_new_with_range(-1440., 1440., 1.);
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(solar_offsets[edge]), (edge == 0 ? b->timer_on_offset_seconds : b->timer_off_offset_seconds) / 60.);
         gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Offset (min)"), FALSE, FALSE, 4);
         gtk_box_pack_start(GTK_BOX(row), solar_offsets[edge], FALSE, FALSE, 4);
         gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 4);
      }
      GtkWidget *location = gtk_check_button_new_with_label("Enable solar schedule at this location");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(location), b->timer_location_set);
      gtk_box_pack_start(GTK_BOX(box), location, FALSE, FALSE, 4);
      GtkWidget *coordinates = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
      GtkWidget *latitude = gtk_spin_button_new_with_range(-90., 90., .0001);
      GtkWidget *longitude = gtk_spin_button_new_with_range(-180., 180., .0001);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(latitude), 4);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(longitude), 4);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(latitude), b->timer_latitude);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(longitude), b->timer_longitude);
      gtk_box_pack_start(GTK_BOX(coordinates), gtk_label_new("Latitude"), FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(coordinates), latitude, FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(coordinates), gtk_label_new("Longitude"), FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(coordinates), longitude, FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(box), coordinates, FALSE, FALSE, 4);
      gtk_widget_show_all(dialog);
      gint response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (response == GTK_RESPONSE_REJECT) {
         rr_logic_canvas_remove_block(b->id);
      } else if (response == GTK_RESPONSE_NO) {
         rr_logic_timer_stop(b->id);
         changed();
      } else if (response == GTK_RESPONSE_ACCEPT || response == GTK_RESPONSE_YES) {
         guint which = (guint)gtk_combo_box_get_active(GTK_COMBO_BOX(mode));
         if (which == 4) {
            which = 5; /* Unified Solar Timer, dusk ON by default. */
         }
         double total = 0.;
         const double factors[] = {86400000., 3600000., 60000., 1000.};
         for (unsigned i = 0; i < 4; i++) {
            total += gtk_spin_button_get_value(GTK_SPIN_BUTTON(fields[i])) * factors[i];
         }
         unsigned seconds = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(clock[0])) * 3600u +
                            (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(clock[1])) * 60u +
                            (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(clock[2]));
         gboolean greyline = gtk_combo_box_get_active(GTK_COMBO_BOX(solar_threshold)) == 1;
         gboolean pair_ok = rr_logic_timer_solar_pair(b->id, greyline ? 2u : 0u, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(solar_offsets[0])) * 60,
                                                      greyline ? 3u : 1u, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(solar_offsets[1])) * 60);
         gboolean solar_ok =
            rr_logic_timer_solar_configure(b->id, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(location)),
                                           gtk_spin_button_get_value(GTK_SPIN_BUTTON(latitude)), gtk_spin_button_get_value(GTK_SPIN_BUTTON(longitude)), 0);
         if (total >= 100. && total <= 1209600000. && solar_ok && pair_ok && rr_logic_timer_configure(b->id, which, (guint)total, seconds)) {
            changed();
         } else {
            GtkWidget *warning = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                                                        GTK_BUTTONS_OK, "Timer interval must be between 0.1 seconds and 14 days.");
            gtk_dialog_run(GTK_DIALOG(warning));
            gtk_widget_destroy(warning);
         }
      }
      gtk_widget_destroy(dialog);
      return;
   }
   if (b->note) {
      GtkWidget *dialog =
         gtk_dialog_new_with_buttons("Note properties", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                     "_Cancel", GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_REJECT, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
      GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      gtk_container_set_border_width(GTK_CONTAINER(box), 10);
      GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
      gtk_widget_set_size_request(scroll, 380, 170);
      GtkWidget *editor = gtk_text_view_new();
      gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor), GTK_WRAP_WORD_CHAR);
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), b->label, -1);
      gtk_container_add(GTK_CONTAINER(scroll), editor);
      gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 5);
      GtkWidget *sizes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
      GtkWidget *width = gtk_spin_button_new_with_range(120., 1200., 10.);
      GtkWidget *height = gtk_spin_button_new_with_range(90., 900., 10.);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), b->width);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(height), b->height);
      gtk_box_pack_start(GTK_BOX(sizes), gtk_label_new("Width"), FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(sizes), width, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(sizes), gtk_label_new("Height"), FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(sizes), height, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(box), sizes, FALSE, FALSE, 4);
      GtkWidget *tint = gtk_color_button_new();
      GdkRGBA initial = {((b->off_bg >> 16) & 255) / 255., ((b->off_bg >> 8) & 255) / 255., (b->off_bg & 255) / 255., 1.};
      gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(tint), &initial);
      gtk_box_pack_start(GTK_BOX(box), tint, FALSE, FALSE, 4);
      gtk_widget_show_all(dialog);
      int response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (response == GTK_RESPONSE_REJECT) {
         char id[RR_CONTROL_NAME_LEN];
         g_strlcpy(id, b->id, sizeof(id));
         rr_logic_canvas_remove_block(id);
      } else if (response == GTK_RESPONSE_ACCEPT) {
         GtkTextIter start, end;
         GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
         gtk_text_buffer_get_bounds(buffer, &start, &end);
         gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
         if (strlen(text) < sizeof(b->label) && rr_logic_note_set_text(b->id, text)) {
            rr_logic_note_resize(b->id, gtk_spin_button_get_value(GTK_SPIN_BUTTON(width)), gtk_spin_button_get_value(GTK_SPIN_BUTTON(height)));
            GdkRGBA rgba;
            gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(tint), &rgba);
            b->off_bg = ((uint32_t)lround(rgba.red * 255.) << 16) | ((uint32_t)lround(rgba.green * 255.) << 8) | (uint32_t)lround(rgba.blue * 255.);
            rr_logic_save();
            changed();
         } else {
            GtkWidget *warning = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
                                                        GTK_BUTTONS_OK, "Note text must be valid UTF-8 and no more than 1023 bytes.");
            gtk_dialog_run(GTK_DIALOG(warning));
            gtk_widget_destroy(warning);
         }
         g_free(text);
      }
      gtk_widget_destroy(dialog);
      return;
   }
   if (b->sign) {
      GtkWidget *dialog = gtk_dialog_new_with_buttons("Sign properties", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL, "_Cancel",
                                                      GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_REJECT, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
      GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      GtkWidget *entry = gtk_entry_new(), *off_entry = gtk_entry_new(), *font = gtk_font_button_new();
      gtk_entry_set_max_length(GTK_ENTRY(entry), 63);
      gtk_entry_set_max_length(GTK_ENTRY(off_entry), 63);
      gtk_entry_set_text(GTK_ENTRY(entry), b->label);
      gtk_entry_set_text(GTK_ENTRY(off_entry), b->off_label);
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("ON text (Boolean HIGH)"), FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(box), gtk_label_new("OFF text (Boolean LOW; blank repeats ON text)"), FALSE, FALSE, 2);
      gtk_box_pack_start(GTK_BOX(box), off_entry, FALSE, FALSE, 2);
      gtk_font_chooser_set_font(GTK_FONT_CHOOSER(font), b->font);
      const char *labels[] = {"ON foreground", "ON background", "OFF foreground", "OFF background"};
      uint32_t colors[] = {b->on_fg, b->color, b->off_fg, b->off_bg};
      GtkWidget *buttons[4];
      for (unsigned i = 0; i < G_N_ELEMENTS(buttons); i++) {
         GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
         buttons[i] = gtk_color_button_new();
         GdkRGBA rgb = {((colors[i] >> 16) & 255) / 255., ((colors[i] >> 8) & 255) / 255., (colors[i] & 255) / 255., 1.};
         gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(buttons[i]), &rgb);
         gtk_box_pack_start(GTK_BOX(row), gtk_label_new(labels[i]), TRUE, TRUE, 0);
         gtk_box_pack_end(GTK_BOX(row), buttons[i], FALSE, FALSE, 0);
         gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 2);
      }
      gtk_box_pack_start(GTK_BOX(box), font, FALSE, FALSE, 5);
      GtkWidget *border = gtk_check_button_new_with_label("Sign border");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(border), b->border);
      gtk_box_pack_start(GTK_BOX(box), border, FALSE, FALSE, 5);
      gtk_widget_show_all(dialog);
      int result = gtk_dialog_run(GTK_DIALOG(dialog));
      if (result == GTK_RESPONSE_ACCEPT) {
         for (unsigned i = 0; i < G_N_ELEMENTS(buttons); i++) {
            GdkRGBA rgb;
            gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(buttons[i]), &rgb);
            colors[i] = ((uint32_t)lround(rgb.red * 255.) << 16) | ((uint32_t)lround(rgb.green * 255.) << 8) | (uint32_t)lround(rgb.blue * 255.);
         }
         char *selected = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(font));
         if (rr_logic_sign_style(b->id, gtk_entry_get_text(GTK_ENTRY(entry)), colors[0], colors[1], colors[2], colors[3], selected,
                             gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(border))))
            rr_logic_sign_texts(b->id, gtk_entry_get_text(GTK_ENTRY(entry)), gtk_entry_get_text(GTK_ENTRY(off_entry)));
         g_free(selected);
         changed();
      } else if (result == GTK_RESPONSE_REJECT) {
         rr_logic_canvas_remove_block(b->id);
      }
      gtk_widget_destroy(dialog);
      return;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons(b->constant ? "Boolean constant properties" : "Gate properties",
                                                   GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                   "_Cancel", GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_REJECT, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(box), 12);
   GtkWidget *kind = gtk_combo_box_text_new();
   for (unsigned i = 0; i <= RR_GATE_XNOR; i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(kind), logic_gate_choice_name((rr_gate_kind_t)i));
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(kind), b->constant ? -1 : b->kind);
   gtk_widget_set_sensitive(kind, !b->constant);
   GtkWidget *spin = gtk_spin_button_new_with_range(1, 32, 1);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), b->constant ? 1 : b->inputs);
   gtk_widget_set_sensitive(spin, !b->constant);
   gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Logic function"), FALSE, FALSE, 4);
   gtk_box_pack_start(GTK_BOX(box), kind, FALSE, FALSE, 4);
   gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Number of input pins"), FALSE, FALSE, 4);
   gtk_box_pack_start(GTK_BOX(box), spin, FALSE, FALSE, 4);
   GtkWidget *note =
      gtk_label_new(b->constant ? "This block provides a permanent boolean level, independent of PTT.\nIts output may feed multiple gates."
                                : "Wires sharing one input are ORed.\nMissing/stale inputs force output low.\nChanging inputs cannot silently remove wires.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 6);
   gtk_widget_show_all(dialog);
   gint result = gtk_dialog_run(GTK_DIALOG(dialog));
   if (result == GTK_RESPONSE_REJECT) {
      char id[RR_CONTROL_NAME_LEN];
      g_strlcpy(id, b->id, sizeof(id));
      rr_logic_canvas_remove_block(id);
   } else if (result == GTK_RESPONSE_ACCEPT && !b->constant) {
      rr_gate_kind_t type = (rr_gate_kind_t)gtk_combo_box_get_active(GTK_COMBO_BOX(kind));
      unsigned n = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin));
      if (rr_logic_configure(b->id, type, n)) {
         changed();
      } else {
         GtkWidget *error = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
                                                   "Invalid gate configuration or a connected input would be removed.");
         gtk_dialog_run(GTK_DIALOG(error));
         gtk_widget_destroy(error);
      }
   }
   gtk_widget_destroy(dialog);
}
static void wire_menu(GtkWidget *menu, const wire_view_t *w, unsigned index);
static double wire_distance(double x, double y, const wire_view_t *w) {
   gate_view_t *dst = rr_logic_find(w->to);
   if (!dst || w->pin >= dst->inputs) {
      return G_MAXDOUBLE;
   }
   double sx = 0, sy = 0;
   if (!rr_logic_canvas_output_position(w->from, &sx, &sy) && (!source_position || !source_position(w->from, &sx, &sy, callback_user))) {
      return G_MAXDOUBLE;
   }
   const double dx = input_x(dst, w->pin), dy = pin_y(dst, w->pin);
   double best = G_MAXDOUBLE, last_x = sx, last_y = sy;
   for (unsigned step = 1; step <= 32; step++) {
      double t = step / 32., px, py;
      rr_patchbay_wire_point(sx, sy, dx, dy, rr_gtk_graph_wire_sag(), t, &px, &py);
      double vx = px - last_x, vy = py - last_y;
      double seg = vx * vx + vy * vy;
      double k = seg > 0 ? CLAMP(((x - last_x) * vx + (y - last_y) * vy) / seg, 0., 1.) : 0.;
      best = MIN(best, hypot(x - last_x - k * vx, y - last_y - k * vy));
      last_x = px;
      last_y = py;
   }
   return best;
}
/* A double-click on a wire disconnects THAT wire. On a pin, a single
 * connection disconnects immediately; multiple connections open a chooser.
 * This is separate from left-button drag and never keys a transmitter. */
gboolean rr_logic_canvas_disconnect_at(double x, double y, GdkEventButton *event) {
   if (!rr_logic_model || !event || event->button != GDK_BUTTON_PRIMARY || event->type != GDK_2BUTTON_PRESS) {
      return FALSE;
   }
   /* A preceding BUTTON_PRESS may have armed a drag; a double-click
    * disconnect must never be followed by a stale wire release. */
   drag_wire = drag_block = -1;
   reverse_drag = FALSE;
   gate_view_t *pin_block = NULL;
   unsigned pin = 0;
   gboolean input = pin_hit(x, y, &pin_block, &pin);
   char out[RR_CONTROL_NAME_LEN] = {0};
   gboolean output = !input && output_hit(x, y, out);
   if (!input && !output) {
      for (unsigned i = 0; i < rr_logic_wire_count; i++) {
         if (wire_distance(x, y, &rr_logic_wires[i]) <= 7.) {
            return remove_wire_index(i);
         }
      }
      return FALSE;
   }
   unsigned indexes[MAX_UI_WIRES], count = 0;
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      if ((input && !strcmp(rr_logic_wires[i].to, pin_block->id) && rr_logic_wires[i].pin == pin) || (output && !strcmp(rr_logic_wires[i].from, out))) {
         indexes[count++] = i;
      }
   }
   if (count == 1) {
      return remove_wire_index(indexes[0]);
   }
   if (count > 1) {
      GtkWidget *menu = gtk_menu_new();
      for (unsigned j = 0; j < count; j++) {
         wire_menu(menu, &rr_logic_wires[indexes[j]], indexes[j]);
      }
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   }
   return TRUE;
}
static void wire_menu(GtkWidget *menu, const wire_view_t *w, unsigned index) {
   char port[16];
   rr_control_graph_port_name(false, w->pin, port, sizeof(port));
   gchar *label = g_strdup_printf("Disconnect %s.out_a → %s.%s", w->from, w->to, port);
   GtkWidget *entry = gtk_menu_item_new_with_label(label);
   g_free(label);
   g_object_set_data_full(G_OBJECT(entry), "from", g_strdup(w->from), g_free);
   g_object_set_data_full(G_OBJECT(entry), "to", g_strdup(w->to), g_free);
   g_object_set_data(G_OBJECT(entry), "pin", GUINT_TO_POINTER(w->pin));
   g_object_set_data(G_OBJECT(entry), "index", GUINT_TO_POINTER(index));
   g_signal_connect(entry, "activate", G_CALLBACK(remove_wire), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
}
static void properties_menu_activate(GtkMenuItem *item, gpointer parent) {
   gate_view_t *b = rr_logic_find(g_object_get_data(G_OBJECT(item), "id"));
   if (b) {
      properties(b, GTK_WIDGET(parent));
   }
}
static void move_page_activate(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rr-block-id");
   uint32_t page = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rr-page"));
   if (!id || !rr_logic_page_move(id, page)) {
      GtkWidget *top = GTK_IS_WIDGET(callback_user) ? gtk_widget_get_toplevel(GTK_WIDGET(callback_user)) : NULL;
      GtkWidget *dialog =
         gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING,
                                GTK_BUTTONS_OK, "Cannot move connected block between pages. Disconnect its wires or connect via a trunk.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   } else {
      changed();
   }
}
static void add_move_page_menu(GtkWidget *menu, const char *id) {
   GtkWidget *parent = gtk_menu_item_new_with_label("Move to Page");
   GtkWidget *pages = gtk_menu_new();
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      rr_page_info_t p;
      if (!rr_logic_page_at(i, &p)) {
         continue;
      }
      char *label = p.name[0] ? g_strdup_printf("Page %u — %s", p.id, p.name) : g_strdup_printf("Page %u", p.id);
      GtkWidget *item = gtk_menu_item_new_with_label(label);
      g_free(label);
      if (p.description[0]) {
         gtk_widget_set_tooltip_text(item, p.description);
      }
      gtk_widget_set_sensitive(item, p.id != rr_logic_page_of(id));
      g_object_set_data_full(G_OBJECT(item), "rr-block-id", g_strdup(id), g_free);
      g_object_set_data(G_OBJECT(item), "rr-page", GUINT_TO_POINTER(p.id));
      g_signal_connect(item, "activate", G_CALLBACK(move_page_activate), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(pages), item);
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(parent), pages);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), parent);
}
gboolean rr_logic_canvas_note_grip_at(double x, double y) {
   for (int i = (int)rr_logic_block_count - 1; i >= 0; i--) {
      const gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      if (!b->note) {
         continue;
      }
      if (x >= b->x + b->width - 22. && x <= b->x + b->width + 4. && y >= b->y + b->height - 22. && y <= b->y + b->height + 4.) {
         return TRUE;
      }
   }
   return FALSE;
}
gboolean rr_logic_canvas_press(double x, double y, GdkEventButton *event) {
   if (!rr_logic_model || !event) {
      return FALSE;
   }
   for (int i = (int)rr_logic_block_count - 1; i >= 0; i--) {
      gate_view_t *b = &rr_logic_blocks[i];
      if (!logic_on_page(b->id)) {
         continue;
      }
      double bw = logic_block_width(b);
      double bh = logic_block_height(b);
      if (x < b->x - 14 || x > b->x + bw + 14 || y < b->y - 14 || y > b->y + bh + 14) {
         continue;
      }
      if (event->button == GDK_BUTTON_SECONDARY && x >= b->x && y >= b->y && x <= b->x + bw && y <= b->y + bh) {
         GtkWidget *menu = gtk_menu_new(), *edit = gtk_menu_item_new_with_label("Properties…");
         g_object_set_data_full(G_OBJECT(edit), "id", g_strdup(b->id), g_free);
         g_signal_connect(edit, "activate", G_CALLBACK(properties_menu_activate),
                          GTK_IS_WIDGET(callback_user) ? gtk_widget_get_toplevel(GTK_WIDGET(callback_user)) : NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), edit);
         add_move_page_menu(menu, b->id);
         for (unsigned w = 0; w < rr_logic_wire_count; w++) {
            if (!strcmp(rr_logic_wires[w].to, b->id) || !strcmp(rr_logic_wires[w].from, b->id)) {
               wire_menu(menu, &rr_logic_wires[w], w);
            }
         }
         rr_gtk_routing_append_context_actions(menu, b->id);
         g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
         gtk_widget_show_all(menu);
         gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
         return TRUE;
      }
      if (b->note && event->button == GDK_BUTTON_PRIMARY && event->type == GDK_2BUTTON_PRESS && x >= b->x && y >= b->y && x <= b->x + bw && y <= b->y + bh) {
         drag_block = resize_note = -1;
         GtkWidget *parent = GTK_IS_WIDGET(callback_user) ? gtk_widget_get_toplevel(GTK_WIDGET(callback_user)) : NULL;
         properties(b, parent);
         return TRUE;
      }
      if (event->button != GDK_BUTTON_PRIMARY || event->type != GDK_BUTTON_PRESS) {
         continue;
      }
      if (b->note && x >= b->x + bw - 22. && x <= b->x + bw + 4. && y >= b->y + bh - 22. && y <= b->y + bh + 4.) {
         resize_note = i;
         resize_origin_w = bw;
         resize_origin_h = bh;
         resize_start_x = x;
         resize_start_y = y;
         return TRUE;
      }
      if (b->note && x >= b->x && x <= b->x + bw && y >= b->y && y <= b->y + bh) {
         drag_block = i;
         drag_dx = x - b->x;
         drag_dy = y - b->y;
         return TRUE;
      }
      if (!b->sign && hypot(x - output_x(b), y - b->y - 56.) < connection_snap_radius) {
         drag_wire = i;
         reverse_drag = FALSE;
         g_strlcpy(drag_from, b->id, sizeof(drag_from));
         mouse_x = x;
         mouse_y = y;
         return TRUE;
      }
      for (unsigned pin = 0; pin < (b->note ? 0 : b->inputs); pin++) {
         if (hypot(x - input_x(b, pin), y - pin_y(b, pin)) < connection_snap_radius) {
            drag_wire = i;
            reverse_drag = TRUE;
            reverse_pin = pin;
            g_strlcpy(reverse_to, b->id, sizeof(reverse_to));
            mouse_x = x;
            mouse_y = y;
            return TRUE;
         }
      }
      if (x >= b->x && y >= b->y &&
          (b->sign ? (x <= b->x + bw && y <= b->y + bh)
                   : rr_gtk_graph_shape_contains(b->constant ? RR_GTK_GRAPH_SHAPE_UTILITY : shape_for(b->kind), x - b->x, y - b->y))) {
         drag_block = i;
         drag_dx = x - b->x;
         drag_dy = y - b->y;
         return TRUE;
      }
   }
   return FALSE;
}
gboolean rr_logic_canvas_motion(double x, double y, guint modifiers) {
   if (resize_note >= 0) {
      gate_view_t *b = &rr_logic_blocks[resize_note];
      double w = CLAMP(resize_origin_w + x - resize_start_x, 120., 1200.);
      double h = CLAMP(resize_origin_h + y - resize_start_y, 90., 900.);
      if (modifiers & GDK_CONTROL_MASK) {
         w = round(w / 20.) * 20.;
         h = round(h / 20.) * 20.;
      }
      b->width = w;
      b->height = h;
      changed();
      return TRUE;
   }
   if (drag_block >= 0) {
      gate_view_t *b = &rr_logic_blocks[drag_block];
      b->x = CLAMP(x - drag_dx, 0., 100000.);
      b->y = CLAMP(y - drag_dy, 0., 100000.);
      if (modifiers & GDK_CONTROL_MASK) {
         b->x = round(b->x / 20.) * 20.;
         b->y = round(b->y / 20.) * 20.;
      }
      changed();
      return TRUE;
   }
   if (drag_wire >= 0) {
      mouse_x = x;
      mouse_y = y;
      changed();
      return TRUE;
   }
   return FALSE;
}
gboolean rr_logic_canvas_connect_source(const char *src, double x, double y) {
   gate_view_t *dest = NULL;
   unsigned pin = 0;
   if (!rr_logic_model || !src || !pin_hit(x, y, &dest, &pin)) {
      return FALSE;
   }
   return connect_one(src, dest->id, pin, TRUE);
}
gboolean rr_logic_canvas_release(double x, double y, gboolean at_onair) {
   if (resize_note >= 0) {
      resize_note = -1;
      save_model();
      return TRUE;
   }
   if (drag_block >= 0) {
      drag_block = -1;
      save_model();
      return TRUE;
   }
   if (drag_wire >= 0) {
      char from[RR_CONTROL_NAME_LEN] = {0};
      if (reverse_drag) {
         if (output_hit(x, y, from)) {
            connect_one(from, reverse_to, reverse_pin, TRUE);
         }
      } else {
         g_strlcpy(from, drag_from, sizeof(from));
         if (!rr_logic_canvas_connect_source(from, x, y) && at_onair && sink_attach) {
            sink_attach(from, callback_user);
         }
      }
      reverse_drag = FALSE;
      drag_wire = -1;
      changed();
      return TRUE;
   }
   return FALSE;
}
/* Clone only blocks with a real constructor. Timer settings can be copied
 * safely because the constructor creates an independent scheduler source;
 * external devices cannot be cloned as ordinary graph instances. */
gboolean rr_logic_canvas_can_duplicate(const char *id) {
   const gate_view_t *src = id ? rr_logic_find(id) : NULL;
   return src && rr_logic_block_count < MAX_UI_GATES && rr_logic_page_of(id) == active_logic_page;
}
gboolean rr_logic_canvas_duplicate(const char *id) {
   if (!rr_logic_canvas_can_duplicate(id)) {
      return FALSE;
   }
   const gate_view_t copy = *rr_logic_find(id);
   gate_view_t *dst = NULL;
   if (copy.note) {
      dst = rr_logic_add_note(copy.label);
   } else if (copy.sign) {
      dst = rr_logic_add_sign(copy.label, copy.color);
   } else if (copy.timer) {
      dst = rr_logic_add_timer(copy.timer_mode, copy.timer_ms, copy.timer_seconds_of_day);
   } else {
      dst = rr_logic_add(copy.kind, copy.inputs, copy.constant, copy.level);
   }
   if (!dst) {
      return FALSE;
   }
   /* Preserve user-authored appearance, not ID, wires, runtime sources,
    * timers or connections. New instances always have their own identity. */
   dst->x = CLAMP(copy.x + 32., 0., 100000.);
   dst->y = CLAMP(copy.y + 32., 0., 100000.);
   if (copy.sign) {
      if (copy.note) {
         /* Note text can exceed the 63-char sign label limit. Copy its
          * face properties directly; the newly allocated ID is retained. */
         rr_logic_note_resize(dst->id, copy.width, copy.height);
         g_strlcpy(dst->label, copy.label, sizeof(dst->label));
         g_strlcpy(dst->font, copy.font, sizeof(dst->font));
         dst->color = copy.color;
         dst->on_fg = copy.on_fg;
         dst->off_fg = copy.off_fg;
         dst->off_bg = copy.off_bg;
         dst->border = copy.border;
      } else {
         rr_logic_sign_style(dst->id, copy.label, copy.on_fg, copy.color, copy.off_fg, copy.off_bg, copy.font, copy.border);
      }
   }
   if (copy.timer) {
      rr_logic_timer_solar_edge(dst->id, copy.timer_solar_dawn);
      rr_logic_timer_solar_pair(dst->id, copy.timer_on_event, copy.timer_on_offset_seconds, copy.timer_off_event, copy.timer_off_offset_seconds);
      rr_logic_timer_solar_configure(dst->id, copy.timer_location_set, copy.timer_latitude, copy.timer_longitude, copy.timer_offset_seconds);
      /* Scheduler starts independently through rr_logic_add_timer.
       * Never copy its timer_source, signal state or observed timestamps. */
   }
   uint32_t page = rr_logic_page_of(copy.id);
   if (page && !rr_logic_page_move(dst->id, page)) {
      rr_logic_remove(dst->id);
      return FALSE;
   }
   g_strlcpy(last_created, dst->id, sizeof(last_created));
   save_model();
   return TRUE;
}
void rr_logic_canvas_add_kind(unsigned kind) {
   last_created[0] = 0;
   if (kind > (unsigned)RR_GATE_XNOR) {
      place_pending = FALSE;
      return;
   }
   gate_view_t *b = rr_logic_add((rr_gate_kind_t)kind, kind == RR_GATE_NOT ? 1 : 2, false, false);
   if (!b) {
      place_pending = FALSE;
      return;
   }
   placement(b);
   g_strlcpy(last_created, b->id, sizeof(last_created));
   save_model();
}
void rr_logic_canvas_add(GtkWidget *parent) {
   last_created[0] = 0;
   if (!rr_logic_model || rr_logic_block_count >= MAX_UI_GATES) {
      place_pending = FALSE;
      return;
   }
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Add logic gate", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *combo = gtk_combo_box_text_new();
   for (unsigned i = 0; i <= RR_GATE_XNOR; i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), logic_gate_choice_name((rr_gate_kind_t)i));
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(combo), RR_GATE_AND);
   gtk_container_set_border_width(GTK_CONTAINER(box), 12);
   gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Gate type"), FALSE, FALSE, 5);
   gtk_box_pack_start(GTK_BOX(box), combo, FALSE, FALSE, 5);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      rr_logic_canvas_add_kind((unsigned)gtk_combo_box_get_active(GTK_COMBO_BOX(combo)));
   }
   gtk_widget_destroy(dialog);
   place_pending = FALSE;
}

/* Static boolean blocks are ordinary source nodes, no extra input wires or
 * special PTT privileges. Instances persist independently. */
void rr_logic_canvas_add_note(void) {
   last_created[0] = 0;
   gate_view_t *b = rr_logic_add_note("Double-click to edit note");
   if (!b) {
      place_pending = FALSE;
      return;
   }
   placement(b);
   g_strlcpy(last_created, b->id, sizeof(last_created));
   save_model();
}
void rr_logic_canvas_add_sign(void) {
   last_created[0] = 0;
   gate_view_t *b = rr_logic_add_sign("ON AIR", 0xcc0000);
   if (!b) {
      place_pending = FALSE;
      return;
   }
   placement(b);
   g_strlcpy(last_created, b->id, sizeof(last_created));
   save_model();
}
void rr_logic_canvas_add_text(void) {
   last_created[0] = 0;
   GtkWidget *parent = GTK_IS_WIDGET(callback_user) ? gtk_widget_get_toplevel(GTK_WIDGET(callback_user)) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("New text indicator", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new(), *off = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 63);
   gtk_entry_set_max_length(GTK_ENTRY(off), 63);
   gtk_entry_set_text(GTK_ENTRY(entry), "ON");
   gtk_entry_set_text(GTK_ENTRY(off), "OFF");
   gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
   GtkWidget *fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_container_set_border_width(GTK_CONTAINER(fields), 10);
   gtk_box_pack_start(GTK_BOX(fields), gtk_label_new("Boolean HIGH text"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(fields), entry, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(fields), gtk_label_new("Boolean LOW text"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(fields), off, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), fields);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *label = gtk_entry_get_text(GTK_ENTRY(entry));
      if (label && *label) {
         gate_view_t *b = rr_logic_add_sign(label, 0x26784d);
         if (b) {
            rr_logic_sign_texts(b->id, label, gtk_entry_get_text(GTK_ENTRY(off)));
            placement(b);
            g_strlcpy(last_created, b->id, sizeof(last_created));
            save_model();
         }
      }
   }
   /* Cancelling a text-indicator dialog must not leave a stale one-shot
    * insertion point for whatever block the user adds next. */
   place_pending = FALSE;
   gtk_widget_destroy(dialog);
}
void rr_logic_canvas_add_timer(unsigned mode) {
   last_created[0] = 0;
   gate_view_t *b = rr_logic_add_timer(mode, 1000u, 12u * 3600u);
   if (!b) {
      place_pending = FALSE;
      return;
   }
   placement(b);
   g_strlcpy(last_created, b->id, sizeof(last_created));
   save_model();
   /* A new Solar Timer needs a location and independent offsets; open its
    * existing properties editor immediately instead of leaving it inert. */
   if (mode >= 4) {
      properties(b, GTK_IS_WIDGET(callback_user) ? GTK_WIDGET(callback_user) : NULL);
   }
}
void rr_logic_canvas_add_constant(gboolean high) {
   last_created[0] = 0;
   gate_view_t *b = rr_logic_add(RR_GATE_AND, 0, true, high);
   if (!b) {
      place_pending = FALSE;
      return;
   }
   placement(b);
   g_strlcpy(last_created, b->id, sizeof(last_created));
   save_model();
}
gchar *rr_logic_canvas_export(void) {
   return rr_logic_export();
}
gboolean rr_logic_canvas_import(const char *serialized) {
   gboolean ok = rr_logic_import(serialized);
   drag_block = drag_wire = -1;
   changed();
   return ok;
}
