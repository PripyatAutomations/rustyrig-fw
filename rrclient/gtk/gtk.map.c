#include <rrclient/gtk.status-log.h>
// SPDX-License-Identifier: GPL-2.0-only
/* Offline plate-carree world map. Geometry comes from optional Natural Earth
 * SpatiaLite packages; the geographic graticule works without map data. */
#include "gtk.map.h"
#include "gtk.receiver-directory.h"
#include <gio/gio.h>
#include <rrclient/map.store.h>
#include <rrclient/receiver.directory.h>
#include <rrclient/receiver.sources.h>
#include <rrclient/receiver.favorite-groups.h>
#include <rrclient/receiver.connect.h>
#include <rrclient/local.bridge.h>
#include <rrclient/local.modem.h>
#include <rrclient/modem.callsign.h>
#include <rrclient/database.h>
#include <rrclient/vfo.snapshot.h>
#include <librustyaxe/core.h>
#include <librustyaxe/json.h>
#include <librrprotocol/rrprotocol.h>
#include <librustyaxe/event-bus.h>
#include <cairo.h>
#include <glib.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
   char uuid[40], grid[9], name[128];
   double lat, lon;
   GdkRGBA color;
} MapUserMarker;
typedef struct {
   GtkWidget *page, *canvas, *decodes_view;
   GtkWidget *decodes_paned, *decodes_panel, *decodes_toggle;
   gboolean decodes_visible, decodes_positioned;
   gint decodes_width;
   gboolean initialized;
   rr_map_store_t store;
   char dataset_issue[2][256];
   GtkWidget *dataset_notice, *dataset_label;
   gboolean dataset_installing;
   char dataset_progress[256];
   sqlite3 *data[2];
   gboolean enabled[2], grid, cq_only, hide_unlocated, aprs_positions, aprs_trails;
   gboolean sdr_receivers, modem_decodes;
   gboolean legend_visible;
   guint legend_corner;     /* 0=TL, 1=TR, 2=BL, 3=BR */
   GPtrArray *user_markers; /* Persisted in client.db, never session spot DB. */
   rr_receiver_directory_snapshot_row_t *receivers;
   size_t receiver_count;
   rr_event_token_t receiver_token, receiver_sources_token;
   guint receiver_refresh, receiver_status_tick, receiver_sources_mask;
   rr_event_token_t receiver_catalog_token;
   guint aging_tick, locator_tick, retention_tick;
   guint decode_refresh_source;
   gboolean decode_dirty;
   rr_event_token_t locator_token;
   gboolean center_pending, manual_pan, follow_rig;
   double center_lat, center_lon;
   gdouble zoom, pan_x, pan_y, render_offset_x;
   double label_scale; /* User preference, independent of geographic zoom. */
   guint label_size_save_source;
   gboolean dragging;
   gdouble drag_x, drag_y;
   rr_event_token_t token;
   struct {
      GdkRGBA water, land, border, text, grid, grid_text, trail, aprs, spot, aprs_text, spot_text;
   } palette;
} MapView;
static MapView map_view;
#define MAP_USER_MARKERS_KEY "map.user-markers.v1"
#define MAP_LEGEND_SETTINGS_KEY "map.legend.v1"
#define MAP_LABEL_SIZE_KEY "map.labels.size-percent"
#define MAP_LABEL_MIN 75
#define MAP_LABEL_MAX 250
static double map_label_font(const MapView *v, double points) {
   return points * CLAMP(v->label_scale, .75, 2.50);
}
static gboolean map_label_size_save(gpointer data) {
   MapView *v = data;
   v->label_size_save_source = 0;
   unsigned percent = (unsigned)CLAMP(lround(v->label_scale * 100.), MAP_LABEL_MIN, MAP_LABEL_MAX);
   char text[12];
   g_snprintf(text, sizeof(text), "%u", percent);
   (void)rrclient_database_setting_set(MAP_LABEL_SIZE_KEY, text);
   return G_SOURCE_REMOVE;
}
static void map_label_size_changed(GtkRange *range, gpointer data) {
   MapView *v = data;
   unsigned percent = (unsigned)CLAMP(lround(gtk_range_get_value(range)), MAP_LABEL_MIN, MAP_LABEL_MAX);
   if (fabs(v->label_scale - percent / 100.) < .001) return;
   v->label_scale = percent / 100.;
   if (v->label_size_save_source) g_source_remove(v->label_size_save_source);
   v->label_size_save_source = g_timeout_add(250, map_label_size_save, v);
   if (v->canvas) gtk_widget_queue_draw(v->canvas);
}
#define MAP_USER_MARKER_LIMIT 512
static void map_user_markers_save(void) {
   MapView *v = &map_view;
   if (!v->user_markers) {
      return;
   }
   GKeyFile *key = g_key_file_new();
   for (guint i = 0; i < v->user_markers->len; i++) {
      const MapUserMarker *m = g_ptr_array_index(v->user_markers, i);
      g_key_file_set_string(key, m->uuid, "grid", m->grid);
      g_key_file_set_string(key, m->uuid, "name", m->name);
      g_key_file_set_double(key, m->uuid, "lat", m->lat);
      g_key_file_set_double(key, m->uuid, "lon", m->lon);
      char *color = gdk_rgba_to_string(&m->color);
      g_key_file_set_string(key, m->uuid, "color", color);
      g_free(color);
   }
   char *data = g_key_file_to_data(key, NULL, NULL);
   if (data) {
      rrclient_database_setting_set(MAP_USER_MARKERS_KEY, data);
   }
   g_free(data);
   g_key_file_unref(key);
}
static void map_user_markers_load(void) {
   MapView *v = &map_view;
   if (v->user_markers) {
      return;
   }
   v->user_markers = g_ptr_array_new_with_free_func(g_free);
   char *data = rrclient_database_setting_get(MAP_USER_MARKERS_KEY);
   GKeyFile *key = g_key_file_new();
   if (data && g_key_file_load_from_data(key, data, -1, G_KEY_FILE_NONE, NULL)) {
      gsize count = 0;
      gchar **groups = g_key_file_get_groups(key, &count);
      for (gsize i = 0; i < count && v->user_markers->len < MAP_USER_MARKER_LIMIT; i++) {
         MapUserMarker *m = g_new0(MapUserMarker, 1);
         char *grid = g_key_file_get_string(key, groups[i], "grid", NULL);
         char *name = g_key_file_get_string(key, groups[i], "name", NULL);
         char *color = g_key_file_get_string(key, groups[i], "color", NULL);
         rr_map_bounds_t bounds;
         if (grid && strlen(grid) < sizeof(m->grid) && rr_map_grid_bounds(grid, &bounds) && g_uuid_string_is_valid(groups[i])) {
            g_strlcpy(m->uuid, groups[i], sizeof(m->uuid));
            g_strlcpy(m->grid, grid, sizeof(m->grid));
            g_strlcpy(m->name, name && *name ? name : grid, sizeof(m->name));
            m->lat = bounds.lat;
            m->lon = bounds.lon;
            if (!color || !gdk_rgba_parse(&m->color, color)) {
               gdk_rgba_parse(&m->color, "#ffcc44");
            }
            g_ptr_array_add(v->user_markers, m);
         } else {
            g_free(m);
         }
         g_free(grid);
         g_free(name);
         g_free(color);
      }
      g_strfreev(groups);
   }
   g_key_file_unref(key);
   g_free(data);
}
static MapUserMarker *map_user_marker_find(const char *uuid) {
   if (!uuid || !map_view.user_markers) {
      return NULL;
   }
   for (guint i = 0; i < map_view.user_markers->len; i++) {
      MapUserMarker *m = g_ptr_array_index(map_view.user_markers, i);
      if (!strcmp(m->uuid, uuid)) {
         return m;
      }
   }
   return NULL;
}
static gboolean map_user_marker_add(const char *grid, rr_map_bounds_t *out) {
   rr_map_bounds_t bounds;
   if (!rr_map_grid_bounds(grid, &bounds)) {
      return FALSE;
   }
   if (!map_view.user_markers) {
      map_user_markers_load();
   }
   /* A second lookup recenters the existing marker instead of silently
    * stacking visually identical pins. Rename remains independent of grid. */
   for (guint i = 0; i < map_view.user_markers->len; i++) {
      MapUserMarker *existing = g_ptr_array_index(map_view.user_markers, i);
      if (g_ascii_strcasecmp(existing->grid, grid)) {
         continue;
      }
      if (out) {
         *out = bounds;
      }
      map_view.center_lat = bounds.lat;
      map_view.center_lon = bounds.lon;
      map_view.center_pending = TRUE;
      map_view.manual_pan = FALSE;
      map_view.zoom = MAX(map_view.zoom, 3.);
      if (map_view.canvas) {
         gtk_widget_queue_draw(map_view.canvas);
      }
      return TRUE;
   }
   if (map_view.user_markers->len >= MAP_USER_MARKER_LIMIT) {
      return FALSE;
   }
   MapUserMarker *m = g_new0(MapUserMarker, 1);
   char *uuid = g_uuid_string_random();
   g_strlcpy(m->uuid, uuid, sizeof(m->uuid));
   g_free(uuid);
   g_strlcpy(m->grid, grid, sizeof(m->grid));
   for (char *p = m->grid; *p; p++) {
      *p = g_ascii_toupper(*p);
   }
   g_strlcpy(m->name, m->grid, sizeof(m->name));
   m->lat = bounds.lat;
   m->lon = bounds.lon;
   gdk_rgba_parse(&m->color, "#ffcc44");
   g_ptr_array_add(map_view.user_markers, m);
   map_user_markers_save();
   if (out) {
      *out = bounds;
   }
   map_view.center_lat = bounds.lat;
   map_view.center_lon = bounds.lon;
   map_view.center_pending = TRUE;
   map_view.manual_pan = FALSE;
   map_view.zoom = MAX(map_view.zoom, 3.);
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
   return TRUE;
}

/* Keep map colors coherent with GTK (including user-customized themes).
 * GtkSettings alone is insufficient: XFCE themes may be dark even when
 * gtk-application-prefer-dark-theme is false. Use the actual text color and
 * theme background; the theme preference is a useful fallback. */
static GdkRGBA map_mix(GdkRGBA a, GdkRGBA b, double t) {
   GdkRGBA c = {a.red * (1. - t) + b.red * t, a.green * (1. - t) + b.green * t, a.blue * (1. - t) + b.blue * t, 1.};
   return c;
}
static GdkRGBA map_rgb(double r, double g, double b) {
   GdkRGBA c = {r, g, b, 1.};
   return c;
}
static double map_luma(GdkRGBA c) {
   return .2126 * c.red + .7152 * c.green + .0722 * c.blue;
}
static void map_palette_refresh(GtkWidget *canvas) {
   MapView *v = &map_view;
   GtkStyleContext *style = gtk_widget_get_style_context(canvas);
   GdkRGBA bg = {0}, fg = {0};
   GdkRGBA *theme_bg = NULL;
   gtk_style_context_get(style, GTK_STATE_FLAG_NORMAL, "background-color", &theme_bg, NULL);
   if (theme_bg) {
      bg = *theme_bg;
      gdk_rgba_free(theme_bg);
   }
   gtk_style_context_get_color(style, GTK_STATE_FLAG_NORMAL, &fg);
   GtkSettings *settings = gtk_widget_get_settings(canvas);
   gboolean prefer_dark = FALSE;
   if (settings) {
      g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer_dark, NULL);
   }
   /* A dark GTK foreground reliably identifies dark themes when the
    * widget itself supplies no opaque background. */
   gboolean dark = prefer_dark || (map_luma(fg) > .55 && (bg.alpha < .1 || map_luma(bg) < .55));
   GdkRGBA base = (bg.alpha > .1) ? bg : (dark ? map_rgb(.13, .15, .18) : map_rgb(.94, .95, .96));
   GdkRGBA ink = (fg.alpha > .1) ? fg : (dark ? map_rgb(.85, .87, .89) : map_rgb(.14, .18, .22));
   if (dark && map_luma(base) > .45) {
      base = map_rgb(.13, .15, .18);
   }
   if (!dark && map_luma(base) < .55) {
      base = map_rgb(.94, .95, .96);
   }
   v->palette.water = map_mix(base, dark ? map_rgb(.07, .16, .23) : map_rgb(.70, .83, .92), dark ? .50 : .72);
   v->palette.land = map_mix(base, dark ? map_rgb(.28, .34, .32) : map_rgb(.77, .79, .70), dark ? .72 : .82);
   v->palette.border = map_mix(v->palette.land, ink, dark ? .36 : .50);
   v->palette.text = map_mix(ink, v->palette.land, dark ? .10 : .20);
   v->palette.grid = map_mix(v->palette.water, ink, dark ? .30 : .28);
   v->palette.grid_text = map_mix(ink, v->palette.water, dark ? .15 : .35);
   v->palette.trail = dark ? map_rgb(.43, .70, .89) : map_rgb(.09, .37, .61);
   v->palette.aprs = dark ? map_rgb(.47, .77, .96) : map_rgb(.05, .42, .72);
   v->palette.spot = dark ? map_rgb(.99, .62, .41) : map_rgb(.86, .20, .13);
   v->palette.aprs_text = map_mix(v->palette.aprs, ink, .45);
   v->palette.spot_text = map_mix(v->palette.spot, ink, .55);
   /* Blank means automatic GTK-derived color. Invalid values are ignored,
    * without changing the stored preference. Named themes use these same
    * theme.* config keys, so selecting a theme switches palettes too. */
   const char *mode = dark ? "dark" : "light";
   const struct {
      const char *name;
      GdkRGBA *color;
   } overrides[] = {{"water", &v->palette.water}, {"land", &v->palette.land},           {"border", &v->palette.border}, {"text", &v->palette.text},
                    {"grid", &v->palette.grid},   {"grid_text", &v->palette.grid_text}, {"aprs", &v->palette.aprs},     {"spot", &v->palette.spot}};
   for (unsigned i = 0; i < G_N_ELEMENTS(overrides); i++) {
      char key[64];
      g_snprintf(key, sizeof(key), "theme.map.%s.%s", mode, overrides[i].name);
      const char *value = cfg_get(key);
      GdkRGBA chosen;
      if (value && *value && gdk_rgba_parse(&chosen, value)) {
         *overrides[i].color = chosen;
      }
   }
   v->palette.aprs_text = map_mix(v->palette.aprs, ink, .45);
   v->palette.spot_text = map_mix(v->palette.spot, ink, .55);
}
static void map_source(cairo_t *cr, GdkRGBA color, double alpha) {
   cairo_set_source_rgba(cr, color.red, color.green, color.blue, color.alpha * alpha);
}
/* The band determines color; decoder mode determines geometry. Keep them
 * orthogonal so FT8/APRS/PSK on the same band use the same color. Use the
 * exact RF dial when available; a missing frequency is genuinely unknown. */
typedef enum { MAP_SHAPE_CIRCLE, MAP_SHAPE_SQUARE, MAP_SHAPE_STAR, MAP_SHAPE_TRIANGLE, MAP_SHAPE_DIAMOND, MAP_SHAPE_HEXAGON } MapShape;
typedef struct {
   const char *band, *hex;
} MapBandColor;
static const MapBandColor map_band_colors[] = {{"2200m", "#8D7FB0"}, {"630m", "#A17B48"}, {"160m", "#B15F70"}, {"80m", "#C67A35"}, {"60m", "#B8A13B"},
                                               {"40m", "#48A653"},   {"30m", "#39A899"},  {"20m", "#248DCD"},  {"17m", "#626DCC"}, {"15m", "#9A64C8"},
                                               {"12m", "#C15FAF"},   {"10m", "#D65B6A"},  {"6m", "#27A7AF"},   {"2m", "#69A53B"},  {"1.25m", "#BC9040"},
                                               {"70cm", "#BB6B35"},  {"33cm", "#8C89C9"}, {"23cm", "#7E9A55"}};
static GdkRGBA map_band_color(const MapView *v, guint64 frequency) {
   const char *band = rr_modem_callsign_band(frequency);
   if (band) {
      for (guint i = 0; i < G_N_ELEMENTS(map_band_colors); i++) {
         if (!strcmp(band, map_band_colors[i].band)) {
            GdkRGBA color;
            if (gdk_rgba_parse(&color, map_band_colors[i].hex)) {
               return color;
            }
         }
      }
   }
   return v->palette.spot; /* Unknown bands use the configured spot color. */
}
static MapShape map_mode_shape(const char *mode) {
   if (!mode) {
      return MAP_SHAPE_HEXAGON;
   }
   if (!g_ascii_strcasecmp(mode, "ft8") || !g_ascii_strcasecmp(mode, "ft4")) {
      return MAP_SHAPE_CIRCLE;
   }
   if (!g_ascii_strcasecmp(mode, "aprs")) {
      return MAP_SHAPE_STAR;
   }
   if (g_str_has_prefix(mode, "PSK") || g_str_has_prefix(mode, "psk") || !g_ascii_strcasecmp(mode, "bpsk31") || !g_ascii_strcasecmp(mode, "qpsk31")) {
      return MAP_SHAPE_SQUARE;
   }
   if (!g_ascii_strcasecmp(mode, "olivia")) {
      return MAP_SHAPE_TRIANGLE;
   }
   if (!g_ascii_strcasecmp(mode, "wefax") || !g_ascii_strcasecmp(mode, "sstv")) {
      return MAP_SHAPE_DIAMOND;
   }
   return MAP_SHAPE_HEXAGON;
}
static void map_marker(cairo_t *cr, MapShape shape, double x, double y, double radius) {
   if (shape == MAP_SHAPE_CIRCLE) {
      cairo_arc(cr, x, y, radius, 0, 2 * M_PI);
   } else if (shape == MAP_SHAPE_SQUARE) {
      cairo_rectangle(cr, x - radius, y - radius, 2 * radius, 2 * radius);
   } else {
      int points = shape == MAP_SHAPE_STAR ? 10 : shape == MAP_SHAPE_TRIANGLE ? 3 : shape == MAP_SHAPE_DIAMOND ? 4 : 6;
      for (int n = 0; n < points; n++) {
         double angle = -M_PI / 2 + 2 * M_PI * n / points;
         double r = shape == MAP_SHAPE_STAR && n % 2 ? radius * .48 : radius;
         /* A diamond starts at top; square remains axis aligned. */
         double px = x + r * cos(angle), py = y + r * sin(angle);
         if (!n) {
            cairo_move_to(cr, px, py);
         } else {
            cairo_line_to(cr, px, py);
         }
      }
      cairo_close_path(cr);
   }
   cairo_fill(cr);
}
static void map_theme_changed(GtkWidget *widget, gpointer unused) {
   (void)unused;
   map_palette_refresh(widget);
   gtk_widget_queue_draw(widget);
}
void rr_gtk_map_theme_refresh(void) {
   if (map_view.canvas && GTK_IS_WIDGET(map_view.canvas)) {
      map_theme_changed(map_view.canvas, NULL);
   }
}
static void map_settings_changed(GtkSettings *settings, GParamSpec *pspec, gpointer canvas) {
   (void)settings;
   (void)pspec;
   if (GTK_IS_WIDGET(canvas)) {
      map_theme_changed(GTK_WIDGET(canvas), NULL);
   }
}

typedef struct {
   const uint8_t *p;
   size_t len, pos;
} Reader;
static gboolean read_u32(Reader *r, gboolean little, uint32_t *out) {
   if (r->len - r->pos < 4) {
      return FALSE;
   }
   const uint8_t *p = r->p + r->pos;
   r->pos += 4;
   *out = little ? ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24)
                 : ((uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24);
   return TRUE;
}
static gboolean read_double(Reader *r, gboolean little, double *out) {
   if (r->len - r->pos < 8) {
      return FALSE;
   }
   uint64_t v = 0;
   for (unsigned i = 0; i < 8; i++) {
      unsigned j = little ? 7 - i : i;
      v = (v << 8) | r->p[r->pos + j];
   }
   r->pos += 8;
   memcpy(out, &v, sizeof(v));
   return isfinite(*out);
}
static void project(MapView *v, double lon, double lat, int w, int h, double *x, double *y) {
   *x = ((lon + 180.) / 360. - .5) * w * v->zoom + w / 2. + v->pan_x;
   *y = (.5 - (lat + 90.) / 180.) * h * v->zoom + h / 2. + v->pan_y;
}
static gboolean geometry(Reader *r, cairo_t *cr, MapView *v, int w, int h, unsigned depth) {
   if (depth > 8 || r->pos >= r->len) {
      return FALSE;
   }
   unsigned endian = r->p[r->pos++];
   if (endian > 1) {
      return FALSE;
   }
   uint32_t type = 0, count = 0;
   if (!read_u32(r, endian == 1, &type)) {
      return FALSE;
   }
   /* Imported Natural Earth geometries are two-dimensional WKB. */
   if (type == 1) {
      double lon, lat, x, y;
      if (!read_double(r, endian == 1, &lon) || !read_double(r, endian == 1, &lat)) {
         return FALSE;
      }
      project(v, lon, lat, w, h, &x, &y);
      cairo_move_to(cr, x, y);
      cairo_arc(cr, x, y, 1.5, 0, 2 * M_PI);
      return TRUE;
   }
   if (type == 2 || type == 3) {
      uint32_t rings = 1;
      if (type == 3 && !read_u32(r, endian == 1, &rings)) {
         return FALSE;
      }
      if (rings > 200000) {
         return FALSE;
      }
      for (uint32_t j = 0; j < rings; j++) {
         if (!read_u32(r, endian == 1, &count) || count > 1000000) {
            return FALSE;
         }
         for (uint32_t i = 0; i < count; i++) {
            double lon, lat, x, y;
            if (!read_double(r, endian == 1, &lon) || !read_double(r, endian == 1, &lat)) {
               return FALSE;
            }
            project(v, lon, lat, w, h, &x, &y);
            if (!i) {
               cairo_move_to(cr, x, y);
            } else {
               cairo_line_to(cr, x, y);
            }
         }
         if (type == 3) {
            cairo_close_path(cr);
         }
      }
      return TRUE;
   }
   if (type == 4 || type == 5 || type == 6 || type == 7) {
      if (!read_u32(r, endian == 1, &count) || count > 200000) {
         return FALSE;
      }
      for (uint32_t i = 0; i < count; i++) {
         if (!geometry(r, cr, v, w, h, depth + 1)) {
            return FALSE;
         }
      }
      return TRUE;
   }
   return FALSE;
}
static void draw_layer(MapView *v, cairo_t *cr, int w, int h, int index, const char *kind) {
   if (!v->enabled[index] || !v->data[index]) {
      return;
   }
   char sql[150];
   g_snprintf(sql, sizeof(sql), "SELECT AsBinary(geometry) FROM ne%d_%s", index ? 50 : 110, kind);
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(v->data[index], sql, -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   while (sqlite3_step(q) == SQLITE_ROW) {
      const void *blob = sqlite3_column_blob(q, 0);
      int n = sqlite3_column_bytes(q, 0);
      if (!blob || n <= 0) {
         continue;
      }
      Reader reader = {(const uint8_t *)blob, (size_t)n, 0};
      cairo_new_path(cr);
      if (!geometry(&reader, cr, v, w, h, 0)) {
         continue;
      }
      if (!strcmp(kind, "land")) {
         map_source(cr, v->palette.land, 1.);
         cairo_fill(cr);
      } else {
         map_source(cr, v->palette.border, index ? .72 : .40);
         cairo_set_line_width(cr, index ? .6 : .45);
         cairo_stroke(cr);
      }
   }
   sqlite3_finalize(q);
}
/* Display the globally important cities first. At high zoom admit a few
 * smaller local cities, but never permit label rectangles to overlap. */
typedef struct {
   double x0, y0, x1, y1;
} MapLabelRect;
static void draw_places(MapView *v, cairo_t *cr, int w, int h, int index) {
   if (!v->enabled[index] || !v->data[index]) {
      return;
   }
   /* No city text at world scale. Reveal population centers gradually;
    * viewport area limits labels on small panels. */
   if (v->zoom < 2.) {
      return;
   }
   const guint budget = v->zoom >= 8. ? 65u : v->zoom >= 4. ? 35u : 14u;
   const guint max_labels = MIN(budget, (guint)MAX(4, (w * h) / 22000));
   MapLabelRect occupied[65];
   guint count = 0;
   map_source(cr, v->palette.text, .95);
   cairo_set_font_size(cr, map_label_font(v, 10.));
   for (unsigned pass = 0; pass < (v->zoom >= 8. ? 2u : 1u) && count < max_labels; pass++) {
      char sql[512];
      if (pass == 0) {
         /* Population (not scalerank) determines the global top 50.
          * National capitals are always eligible as well. */
         g_snprintf(sql, sizeof(sql),
                    "SELECT name,AsBinary(geometry) FROM ne%d_places "
                    "WHERE rowid IN (SELECT rowid FROM ne%d_places "
                    "ORDER BY pop_max DESC LIMIT %u) "
                    "OR (featurecla='Admin-0 capital' AND pop_max>=500000) "
                    "ORDER BY pop_max DESC LIMIT 350",
                    index ? 50 : 110, index ? 50 : 110, v->zoom >= 4. ? 100u : 25u);
      } else {
         /* Local detail is useful only when zoomed far in. */
         g_snprintf(sql, sizeof(sql),
                    "SELECT name,AsBinary(geometry) FROM ne%d_places "
                    "WHERE scalerank<=%u ORDER BY pop_max DESC LIMIT 1800",
                    index ? 50 : 110, v->zoom >= 12. ? 7u : 5u);
      }
      sqlite3_stmt *q = NULL;
      if (sqlite3_prepare_v2(v->data[index], sql, -1, &q, NULL) != SQLITE_OK) {
         continue;
      }
      while (sqlite3_step(q) == SQLITE_ROW && count < max_labels) {
         const char *name = (const char *)sqlite3_column_text(q, 0);
         const uint8_t *p = sqlite3_column_blob(q, 1);
         int n = sqlite3_column_bytes(q, 1);
         if (!name || !*name || !p || n < 21 || p[0] > 1) {
            continue;
         }
         Reader r = {p, (size_t)n, 1};
         uint32_t type;
         if (!read_u32(&r, p[0] == 1, &type) || type != 1) {
            continue;
         }
         double lon, lat, x, y;
         if (!read_double(&r, p[0] == 1, &lon) || !read_double(&r, p[0] == 1, &lat)) {
            continue;
         }
         project(v, lon, lat, w, h, &x, &y);
         cairo_text_extents_t ext;
         cairo_text_extents(cr, name, &ext);
         MapLabelRect box = {x + 3., y - ext.height - 3., x + 7. + ext.width, y + 3.};
         if (box.x0 + v->render_offset_x < 1 || box.y0 < 1 || box.x1 + v->render_offset_x >= w - 1 || box.y1 >= h - 1) {
            continue;
         }
         gboolean overlap = FALSE;
         for (guint j = 0; j < count; j++) {
            MapLabelRect *prev = &occupied[j];
            if (box.x0 < prev->x1 + 5 && box.x1 + 5 > prev->x0 && box.y0 < prev->y1 + 3 && box.y1 + 3 > prev->y0) {
               overlap = TRUE;
               break;
            }
         }
         if (overlap) {
            continue;
         }
         occupied[count++] = box;
         cairo_move_to(cr, x + 3, y);
         cairo_show_text(cr, name);
      }
      sqlite3_finalize(q);
   }
}
static void draw_countries(MapView *v, cairo_t *cr, int w, int h, int index) {
   if (!v->enabled[index] || !v->data[index] || v->zoom >= 4.) {
      return;
   }
   char sql[256];
   g_snprintf(sql, sizeof(sql),
              "SELECT name, X(ST_PointOnSurface(geometry)), Y(ST_PointOnSurface(geometry)) "
              "FROM ne%d_countries WHERE labelrank<=%u ORDER BY labelrank LIMIT 150",
              index ? 50 : 110, v->zoom >= 2. ? 4u : 2u);
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(v->data[index], sql, -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   map_source(cr, v->palette.text, .90);
   cairo_set_font_size(cr, map_label_font(v, v->zoom >= 2. ? 11. : 10.));
   guint count = 0;
   guint limit = MIN(v->zoom >= 2. ? 35u : 18u, (guint)MAX(4, (w * h) / 35000));
   MapLabelRect occupied[35];
   while (sqlite3_step(q) == SQLITE_ROW && count < limit) {
      const char *name = (const char *)sqlite3_column_text(q, 0);
      if (!name || sqlite3_column_type(q, 1) == SQLITE_NULL || sqlite3_column_type(q, 2) == SQLITE_NULL) {
         continue;
      }
      double x, y;
      project(v, sqlite3_column_double(q, 1), sqlite3_column_double(q, 2), w, h, &x, &y);
      cairo_text_extents_t ext;
      cairo_text_extents(cr, name, &ext);
      MapLabelRect box = {x, y - ext.height - 3., x + ext.width + 4., y + 4.};
      if (box.x0 + v->render_offset_x < 2 || box.y0 < 2 || box.x1 + v->render_offset_x >= w - 2 || box.y1 >= h - 2) {
         continue;
      }
      gboolean overlap = FALSE;
      for (guint j = 0; j < count; j++) {
         if (box.x0 < occupied[j].x1 + 12 && box.x1 + 12 > occupied[j].x0 && box.y0 < occupied[j].y1 + 6 && box.y1 + 6 > occupied[j].y0) {
            overlap = TRUE;
            break;
         }
      }
      if (overlap) {
         continue;
      }
      occupied[count++] = box;
      cairo_move_to(cr, x, y);
      cairo_show_text(cr, name);
   }
   sqlite3_finalize(q);
}
/* All geometry is rendered in the same continuous longitude coordinate.
 * The caller paints adjacent 360-degree copies when the viewport straddles
 * the antimeridian; data and marker coordinates remain canonical. */
static void map_draw_receivers(MapView *v, cairo_t *cr, int w, int h);
static void draw_world(MapView *v, cairo_t *cr, int w, int h) {
   draw_layer(v, cr, w, h, 0, "land");
   draw_layer(v, cr, w, h, 1, "land");
   if (v->grid) {
      double step = v->zoom >= 4 ? 2. : 20.;
      map_source(cr, v->palette.grid, .34);
      cairo_set_line_width(cr, .5);
      for (double lon = -180.; lon <= 180.; lon += step) {
         double x, y0, y1;
         project(v, lon, -90., w, h, &x, &y0);
         project(v, lon, 90., w, h, &x, &y1);
         cairo_move_to(cr, x, y0);
         cairo_line_to(cr, x, y1);
      }
      for (double lat = -90.; lat <= 90.; lat += step / 2.) {
         double x0, x1, y;
         project(v, -180., lat, w, h, &x0, &y);
         project(v, 180., lat, w, h, &x1, &y);
         cairo_move_to(cr, x0, y);
         cairo_line_to(cr, x1, y);
      }
      cairo_stroke(cr);
      /* Label visible Maidenhead cells only when there is space to read
       * them. Use their geometric centers, not a callsign position. */
      double lon_step = step, lat_step = step / 2.;
      if (w * v->zoom * lon_step / 360. >= 42. * v->label_scale &&
          h * v->zoom * lat_step / 180. >= 18. * v->label_scale) {
         map_source(cr, v->palette.grid_text, .66);
         cairo_set_font_size(cr, map_label_font(v, 9.));
         unsigned labels = 0;
         for (unsigned row = 0; row < (unsigned)(180. / lat_step) && labels < 180; row++) {
            for (unsigned col = 0; col < (unsigned)(360. / lon_step) && labels < 180; col++) {
               double lon = -180. + (col + .5) * lon_step;
               double lat = -90. + (row + .5) * lat_step, x, y;
               project(v, lon, lat, w, h, &x, &y);
               if (x + v->render_offset_x < 8 || x + v->render_offset_x > w - 42 || y < 12 || y > h - 4) {
                  continue;
               }
               unsigned f_lon = (unsigned)(col * lon_step / 20.);
               unsigned f_lat = (unsigned)(row * lat_step / 10.);
               char grid_name[5] = {(char)('A' + f_lon), (char)('A' + f_lat), 0, 0, 0};
               if (step == 2.) {
                  grid_name[2] = (char)('0' + (col % 10));
                  grid_name[3] = (char)('0' + (row % 10));
               }
               cairo_move_to(cr, x - 10, y);
               cairo_show_text(cr, grid_name);
               labels++;
            }
         }
      }
   }
   draw_layer(v, cr, w, h, 0, "countries");
   draw_layer(v, cr, w, h, 1, "countries");
   /* Admin-1 polygons are optional map-package content. At useful zoom
    * levels they add familiar state/province borders without network I/O. */
   if (v->zoom >= 2.) {
      if (v->enabled[1] && v->data[1]) {
         draw_layer(v, cr, w, h, 1, "admin1");
      } else {
         draw_layer(v, cr, w, h, 0, "admin1");
      }
   }
   /* Prefer detailed names at larger zoom, without stacking both
    * editions' identical labels over each other. */
   unsigned label_scale = v->zoom >= 2. && v->enabled[1] && v->data[1] ? 1 : (v->enabled[0] && v->data[0] ? 0 : 1);
   draw_countries(v, cr, w, h, label_scale);
   draw_places(v, cr, w, h, label_scale);
   map_draw_receivers(v, cr, w, h);
   /* Draw reported APRS station trails underneath current markers.
    * A bounded recent history prevents pathological map queries and
    * never connects different callsigns or wraps across the globe. */
   if (v->store.spots && v->aprs_positions && v->aprs_trails && !v->cq_only) {
      sqlite3_stmt *track = NULL;
      const char *sql = "SELECT callsign,lat,lon,received_at FROM ("
                        " SELECT callsign,lat,lon,received_at,"
                        " ROW_NUMBER() OVER (PARTITION BY callsign ORDER BY received_at DESC,id DESC) AS seq"
                        " FROM spots WHERE mode='aprs' AND grid='' AND received_at>=?1"
                        ") WHERE seq<=80 ORDER BY callsign,received_at ASC";
      if (sqlite3_prepare_v2(v->store.spots, sql, -1, &track, NULL) == SQLITE_OK) {
         sqlite3_bind_int64(track, 1, (sqlite3_int64)time(NULL) - 86400);
         char previous[40] = "";
         double old_lon = 0, old_lat = 0;
         int64_t old_when = 0;
         map_source(cr, v->palette.trail, .48);
         cairo_set_line_width(cr, 1.5);
         while (sqlite3_step(track) == SQLITE_ROW) {
            const char *call = (const char *)sqlite3_column_text(track, 0);
            if (!call || strlen(call) >= sizeof(previous)) {
               continue;
            }
            double lat = sqlite3_column_double(track, 1);
            double lon = sqlite3_column_double(track, 2);
            int64_t when = sqlite3_column_int64(track, 3);
            if (!isfinite(lat) || !isfinite(lon)) {
               continue;
            }
            if (!strcmp(previous, call) && when >= old_when && when - old_when <= 7200 && fabs(lon - old_lon) < 180. && fabs(lat - old_lat) < 20.) {
               double x0, y0, x1, y1;
               project(v, old_lon, old_lat, w, h, &x0, &y0);
               project(v, lon, lat, w, h, &x1, &y1);
               cairo_move_to(cr, x0, y0);
               cairo_line_to(cr, x1, y1);
            }
            g_strlcpy(previous, call, sizeof(previous));
            old_lon = lon;
            old_lat = lat;
            old_when = when;
         }
         cairo_stroke(cr);
      }
      sqlite3_finalize(track);
   }
   if (v->store.spots) {
      sqlite3_stmt *q = NULL;
      /* APRS carries real lat/lon with no grid; select the latest per
       * station and retain the distinct Maidenhead grid spots. */
      const char *sql = v->cq_only ? "SELECT lon,lat,callsign,grid,received_at,mode,message,snr,frequency_hz FROM spots "
                                     "WHERE is_cq=1 "
                                     "ORDER BY received_at DESC LIMIT 700"
                                   : "SELECT lon,lat,callsign,grid,received_at,mode,message,snr,frequency_hz FROM spots "
                                     "ORDER BY received_at DESC LIMIT 700";
      GHashTable *aprs_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
      unsigned plotted = 0, shown_labels = 0;
      MapLabelRect labels[45];
      const int64_t now = (int64_t)time(NULL);
      if (sqlite3_prepare_v2(v->store.spots, sql, -1, &q, NULL) == SQLITE_OK) {
         while (sqlite3_step(q) == SQLITE_ROW && plotted < 300) {
            const char *mode = (const char *)sqlite3_column_text(q, 5);
            const char *call = (const char *)sqlite3_column_text(q, 2);
            const gboolean aprs = mode && !g_ascii_strcasecmp(mode, "aprs") && sqlite3_column_bytes(q, 3) == 0;
            if (!aprs && !v->modem_decodes) {
               continue;
            }
            if (aprs && (!v->aprs_positions || !call || g_hash_table_contains(aprs_seen, call))) {
               continue;
            }
            if (aprs) {
               g_hash_table_add(aprs_seen, g_strdup(call));
            }
            double lon = sqlite3_column_double(q, 0), lat = sqlite3_column_double(q, 1), x, y;
            project(v, lon, lat, w, h, &x, &y);
            if (x + v->render_offset_x < 0 || x + v->render_offset_x > w || y < 0 || y > h) {
               continue;
            }
            plotted++;
            int64_t received = sqlite3_column_int64(q, 4);
            double age = (double)MAX((int64_t)0, now - received);
            /* Keep marker/label sizes constant: aging changes opacity only.
             * 12-hour e-fold; old history stays faintly visible. */
            double opacity = .13 + .87 * exp(-age / (12. * 3600.));
            guint64 frequency = (guint64)sqlite3_column_int64(q, 8);
            GdkRGBA marker_color = map_band_color(v, frequency);
            MapShape marker_shape = map_mode_shape(mode);
            map_source(cr, marker_color, opacity);
            /* Keep the star visibly distinct at normal map scale. */
            map_marker(cr, marker_shape, x, y, marker_shape == MAP_SHAPE_STAR ? 5.5 : 4.0);
            /* Small PSKReporter-style badges only at useful zoom, bounded
             * by both viewport area and collision checks. Decoder sync_score
             * is deliberately NOT used as SNR. */
            if (v->zoom >= 2. && call && *call && shown_labels < 45u) {
               int64_t minutes = (int64_t)(age / 60.);
               char text[100];
               if (sqlite3_column_type(q, 7) != SQLITE_NULL) {
                  g_snprintf(text, sizeof(text), "%s %+.0fdB %" G_GINT64_FORMAT "m", call, sqlite3_column_double(q, 7), minutes);
               } else {
                  g_snprintf(text, sizeof(text), "%s %" G_GINT64_FORMAT "m", call, minutes);
               }
               cairo_set_font_size(cr, map_label_font(v, 9.));
               cairo_text_extents_t ext;
               cairo_text_extents(cr, text, &ext);
               double left = x + 5., top = y - ext.height - 7., width = ext.x_advance + 8., height = ext.height + 8.;
               MapLabelRect bounds = {left + v->render_offset_x, top, left + v->render_offset_x + width, top + height};
               if (bounds.x0 >= 2 && bounds.x1 < w - 2 && bounds.y0 >= 2 && bounds.y1 < h - 2) {
                  gboolean clash = FALSE;
                  for (unsigned j = 0; j < shown_labels; j++) {
                     if (bounds.x0 < labels[j].x1 + 4 && bounds.x1 + 4 > labels[j].x0 && bounds.y0 < labels[j].y1 + 3 && bounds.y1 + 3 > labels[j].y0) {
                        clash = TRUE;
                        break;
                     }
                  }
                  if (!clash) {
                     labels[shown_labels++] = bounds;
                     map_source(cr, v->palette.land, .86 * opacity);
                     cairo_rectangle(cr, left, top, width, height);
                     cairo_fill(cr);
                     map_source(cr, aprs ? v->palette.aprs_text : v->palette.spot_text, opacity);
                     cairo_move_to(cr, left + 4, top + 4. - ext.y_bearing);
                     cairo_show_text(cr, text);
                  }
               }
            }
         }
      }
      sqlite3_finalize(q);
      g_hash_table_destroy(aprs_seen);
   }
}

/* Never read the core-owned receiver directory from the GTK thread.
 * Reuse the same immutable event snapshot as the directory browser. */
static void map_receiver_request(void) {
   rr_event_message_t request = {.name = "client.receiver.snapshot.request"};
   event_emit_message(&request);
}
static gboolean map_receiver_status_tick(gpointer unused) {
   (void)unused;
   if (map_view.canvas && gtk_widget_get_mapped(map_view.canvas) && map_view.sdr_receivers) {
      gtk_widget_queue_draw(map_view.canvas);
   }
   return G_SOURCE_CONTINUE;
}
static gboolean map_receiver_refresh(gpointer unused) {
   (void)unused;
   map_receiver_request();
   return G_SOURCE_CONTINUE;
}
static void map_receiver_snapshot(const rr_event_message_t *msg, void *unused) {
   (void)unused;
   if (!msg || !msg->payload || msg->length < sizeof(rr_receiver_directory_snapshot_header_t)) {
      return;
   }
   rr_receiver_directory_snapshot_header_t header;
   memcpy(&header, msg->payload, sizeof(header));
   /* The 10k-row cap also bounds byte multiplication for this fixed
    * receiver row type; comparing uint32_t count with SIZE_MAX on 64-bit
    * is provably false and fails -Werror=type-limits. */
   if (header.count > 10000 || msg->length != sizeof(header) + (size_t)header.count * sizeof(rr_receiver_directory_snapshot_row_t)) {
      return;
   }
   rr_receiver_directory_snapshot_row_t *rows = NULL;
   if (header.count) {
      rows = g_malloc((size_t)header.count * sizeof(*rows));
      memcpy(rows, (const guint8 *)msg->payload + sizeof(header), (size_t)header.count * sizeof(*rows));
   }
   g_free(map_view.receivers);
   map_view.receivers = rows;
   map_view.receiver_count = header.count;
   if (map_view.canvas && map_view.sdr_receivers) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
/* Draw a tiny outlined antenna tower rather than another decoder spot. */
static void map_receiver_tower(cairo_t *cr, double x, double y) {
   cairo_save(cr);
   cairo_set_line_width(cr, 1.25);
   cairo_set_source_rgba(cr, .04, .08, .12, .86);
   cairo_rectangle(cr, x - 6.5, y - 10.5, 13, 17);
   cairo_fill(cr);
   cairo_set_source_rgb(cr, .94, .79, .29);
   cairo_move_to(cr, x, y - 8);
   cairo_line_to(cr, x - 5, y + 5);
   cairo_move_to(cr, x, y - 8);
   cairo_line_to(cr, x + 5, y + 5);
   cairo_move_to(cr, x - 4, y + 2);
   cairo_line_to(cr, x + 4, y + 2);
   cairo_move_to(cr, x - 3, y - 2);
   cairo_line_to(cr, x + 3, y - 2);
   cairo_move_to(cr, x - 6, y + 5.5);
   cairo_line_to(cr, x + 6, y + 5.5);
   cairo_stroke(cr);
   cairo_arc(cr, x, y - 9, 1.75, 0, 2 * M_PI);
   cairo_fill(cr);
   cairo_restore(cr);
}
static gboolean map_receiver_visible(const rr_receiver_directory_snapshot_row_t *r) {
   return r && !r->deleted && r->grid[0] && r->url[0] && rr_sdr_source_visible(r->driver, r->catalog, r->manual, map_view.receiver_sources_mask);
}
static void map_draw_receivers(MapView *v, cairo_t *cr, int w, int h) {
   if (!v->sdr_receivers) {
      return;
   }
   for (size_t i = 0; i < v->receiver_count; i++) {
      const rr_receiver_directory_snapshot_row_t *r = &v->receivers[i];
      if (!map_receiver_visible(r)) {
         continue;
      }
      rr_map_bounds_t bounds;
      if (!rr_map_grid_bounds(r->grid, &bounds)) {
         continue;
      }
      double x, y;
      project(v, bounds.lon, bounds.lat, w, h, &x, &y);
      if (x + v->render_offset_x < -8 || x + v->render_offset_x > w + 8 || y < -12 || y > h + 8) {
         continue;
      }
      gboolean connected = rrclient_local_bridge_ui_connected(r->url) || rrclient_receiver_is_connected_any(r->url);
      gboolean connecting = !connected && rrclient_local_bridge_ui_connecting(r->url);
      if (connected || connecting) {
         /* A translucent status background keeps the tower recognizable. */
         cairo_save(cr);
         if (connected) {
            cairo_set_source_rgba(cr, .14, .78, .28, .68);
         } else {
            cairo_set_source_rgba(cr, 1., .82, .12, .75);
         }
         cairo_arc(cr, x, y - 3., 12., 0., 2 * M_PI);
         cairo_fill(cr);
         cairo_restore(cr);
      }
      map_receiver_tower(cr, x, y);
   }
}
static void map_receiver_catalog_changed(const rr_event_message_t *msg, void *unused) {
   (void)msg;
   (void)unused;
   map_receiver_request();
}
static void map_receiver_sources_changed(const rr_event_message_t *msg, void *unused) {
   (void)msg;
   (void)unused;
   map_view.receiver_sources_mask = rr_sdr_sources_load();
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
static void map_modem_decodes_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   map_view.modem_decodes = gtk_toggle_button_get_active(toggle);
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
static void map_receiver_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   map_view.sdr_receivers = gtk_toggle_button_get_active(toggle);
   if (map_view.sdr_receivers) {
      map_receiver_request();
   }
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}

/* Normalize translation instead of allowing indefinite horizontal drift.
 * At zoom >= 1 a single world is at least one viewport wide; at most
 * two adjacent copies can be visible at any instant. */
/* User markers are deliberately overlaid after the map's wrapped world
 * copies, so each location is painted in each visible geographic tile. */
static void map_user_markers_draw(MapView *v, cairo_t *cr, int width, int height) {
   if (!v->user_markers) {
      return;
   }
   double period = width * v->zoom;
   for (guint i = 0; i < v->user_markers->len; i++) {
      const MapUserMarker *m = g_ptr_array_index(v->user_markers, i);
      double x, y;
      project(v, m->lon, m->lat, width, height, &x, &y);
      for (int copy = -1; copy <= 1; copy++) {
         double px = x + copy * period;
         if (px < -110. || px > width + 110. || y < -16. || y > height + 16.) {
            continue;
         }
         cairo_save(cr);
         map_source(cr, m->color, .20);
         cairo_arc(cr, px, y, 11., 0., 2 * M_PI);
         cairo_fill(cr);
         map_source(cr, m->color, .98);
         cairo_set_line_width(cr, 2.);
         cairo_move_to(cr, px, y - 10.);
         cairo_line_to(cr, px + 7., y);
         cairo_line_to(cr, px, y + 10.);
         cairo_line_to(cr, px - 7., y);
         cairo_close_path(cr);
         cairo_fill_preserve(cr);
         cairo_set_source_rgba(cr, 0., 0., 0., .73);
         cairo_set_line_width(cr, 1.);
         cairo_stroke(cr);
         cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
         cairo_set_font_size(cr, map_label_font(v, 11.));
         char *caption = NULL;
         if (g_utf8_strlen(m->name, -1) > 28) {
            char *prefix = g_utf8_substring(m->name, 0, 27);
            caption = g_strconcat(prefix, "…", NULL);
            g_free(prefix);
         } else {
            caption = g_strdup(m->name);
         }
         cairo_text_extents_t ext;
         cairo_text_extents(cr, caption, &ext);
         double label_x = px - ext.x_bearing + 12.;
         if (label_x + ext.width > width - 3.) {
            label_x = px - ext.x_bearing - ext.width - 14.;
         }
         double label_y = y + 4.;
         cairo_set_source_rgba(cr, 0., 0., 0., .75);
         cairo_rectangle(cr, label_x + ext.x_bearing - 3., label_y + ext.y_bearing - 3., ext.width + 6., ext.height + 6.);
         cairo_fill(cr);
         cairo_set_source_rgba(cr, 1., 1., 1., .98);
         cairo_move_to(cr, label_x, label_y);
         cairo_show_text(cr, caption);
         g_free(caption);
         cairo_restore(cr);
      }
   }
}
static MapUserMarker *map_user_marker_at(GtkWidget *widget, double px, double py) {
   MapView *v = &map_view;
   if (!v->user_markers) {
      return NULL;
   }
   int width = gtk_widget_get_allocated_width(widget);
   int height = gtk_widget_get_allocated_height(widget);
   if (width <= 0 || height <= 0) {
      return NULL;
   }
   double period = width * v->zoom, nearest = 13. * 13.;
   MapUserMarker *found = NULL;
   for (guint i = 0; i < v->user_markers->len; i++) {
      MapUserMarker *m = g_ptr_array_index(v->user_markers, i);
      double x, y;
      project(v, m->lon, m->lat, width, height, &x, &y);
      double dx = period > 0. ? remainder(px - x, period) : px - x;
      double dy = py - y, dist = dx * dx + dy * dy;
      if (dist < nearest) {
         nearest = dist;
         found = m;
      }
   }
   return found;
}
static gboolean map_user_marker_tooltip(GtkWidget *widget, gint x, gint y, gboolean keyboard, GtkTooltip *tooltip, gpointer unused) {
   (void)unused;
   if (keyboard) {
      return FALSE;
   }
   MapUserMarker *m = map_user_marker_at(widget, (double)x, (double)y);
   if (!m) {
      return FALSE;
   }
   char *body = g_strdup_printf("%s (%s)\nCenter: %.6f°, %.6f°\n"
                                "Approximate Maidenhead square center",
                                m->name, m->grid, m->lat, m->lon);
   gtk_tooltip_set_text(tooltip, body);
   g_free(body);
   return TRUE;
}
static void map_user_marker_rename(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *uuid = g_object_get_data(G_OBJECT(item), "map-marker-id");
   MapUserMarker *m = map_user_marker_find(uuid);
   if (!m) {
      return;
   }
   GtkWidget *parent = map_view.page ? gtk_widget_get_toplevel(map_view.page) : NULL;
   GtkWidget *dlg =
      gtk_dialog_new_with_buttons("Rename marker", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 127);
   gtk_entry_set_text(GTK_ENTRY(entry), m->name);
   gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), entry, FALSE, FALSE, 0);
   gtk_widget_show_all(dlg);
   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      char *text = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
      g_strstrip(text);
      if (*text && g_utf8_validate(text, -1, NULL)) {
         g_strlcpy(m->name, text, sizeof(m->name));
         map_user_markers_save();
         if (map_view.canvas) {
            gtk_widget_queue_draw(map_view.canvas);
         }
      }
      g_free(text);
   }
   gtk_widget_destroy(dlg);
}
static void map_user_marker_delete(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *uuid = g_object_get_data(G_OBJECT(item), "map-marker-id");
   if (!uuid || !map_view.user_markers) {
      return;
   }
   for (guint i = 0; i < map_view.user_markers->len; i++) {
      MapUserMarker *m = g_ptr_array_index(map_view.user_markers, i);
      if (strcmp(m->uuid, uuid)) {
         continue;
      }
      g_ptr_array_remove_index(map_view.user_markers, i);
      map_user_markers_save();
      if (map_view.canvas) {
         gtk_widget_queue_draw(map_view.canvas);
      }
      return;
   }
}
static void map_user_marker_color(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *uuid = g_object_get_data(G_OBJECT(item), "map-marker-id");
   MapUserMarker *m = map_user_marker_find(uuid);
   if (!m) {
      return;
   }
   GtkWidget *parent = map_view.page ? gtk_widget_get_toplevel(map_view.page) : NULL;
   GtkWidget *dlg = gtk_color_chooser_dialog_new("Marker color", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL);
   gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dlg), &m->color);
   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
      gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dlg), &m->color);
      map_user_markers_save();
      if (map_view.canvas) {
         gtk_widget_queue_draw(map_view.canvas);
      }
   }
   gtk_widget_destroy(dlg);
}
static gboolean map_user_marker_context(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;
   if (event->button != GDK_BUTTON_SECONDARY) {
      return FALSE;
   }
   MapUserMarker *m = map_user_marker_at(widget, event->x, event->y);
   if (!m) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   const struct {
      const char *name;
      GCallback callback;
   } actions[] = {
      {"Rename", G_CALLBACK(map_user_marker_rename)}, {"Delete", G_CALLBACK(map_user_marker_delete)}, {"Change Color", G_CALLBACK(map_user_marker_color)}};
   for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
      GtkWidget *action = gtk_menu_item_new_with_label(actions[i].name);
      g_object_set_data_full(G_OBJECT(action), "map-marker-id", g_strdup(m->uuid), g_free);
      g_signal_connect(action, "activate", actions[i].callback, NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), action);
   }
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}
/* Equirectangular map: horizontal distance is measured along the latitude
 * passing through the viewport center. Keep the scale outside world tiling. */
static void map_draw_scale(MapView *v, cairo_t *cr, int w, int h) {
   if (w < 130 || h < 75 || v->zoom <= 0.) {
      return;
   }
   double latitude = CLAMP(180. * v->pan_y / (h * v->zoom), -89.9, 89.9);
   double km_per_pixel = 40075.017 * cos(latitude * M_PI / 180.) / (w * v->zoom);
   if (!isfinite(km_per_pixel) || km_per_pixel <= 0.) {
      return;
   }
   const double available = MIN(150., MAX(50., w * .25));
   double target = available * km_per_pixel;
   double magnitude = pow(10., floor(log10(target)));
   double nice = target / magnitude >= 5. ? 5. : target / magnitude >= 2. ? 2. : 1.;
   double km = nice * magnitude;
   double pixels = km / km_per_pixel;
   if (!isfinite(pixels) || pixels < 1.) {
      return;
   }
   char label[64];
   if (km >= 1.) {
      g_snprintf(label, sizeof(label), "%.0f km", km);
   } else {
      g_snprintf(label, sizeof(label), "%.0f m", km * 1000.);
   }
   cairo_save(cr);
   /* Keep the scale clear of a legend snapped to the bottom-left. */
   const double x = (v->legend_visible && v->legend_corner == 2 && w >= 490) ? 270. : 17., base = h - 19.;
   cairo_set_source_rgba(cr, 0., 0., 0., .68);
   cairo_rectangle(cr, x - 8., base - 32., pixels + 25., 43.);
   cairo_fill(cr);
   cairo_set_source_rgb(cr, 1., 1., 1.);
   cairo_set_line_width(cr, 2.);
   cairo_move_to(cr, x, base - 8.);
   cairo_line_to(cr, x, base);
   cairo_line_to(cr, x + pixels, base);
   cairo_line_to(cr, x + pixels, base - 8.);
   cairo_stroke(cr);
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
   cairo_set_font_size(cr, map_label_font(v, 12.));
   cairo_move_to(cr, x, base - 15.);
   cairo_show_text(cr, label);
   cairo_restore(cr);
}
/* Overlay legend stays on the map, outside repeated world tiles. */
static void map_draw_legend(MapView *v, cairo_t *cr, int w, int h) {
   if (!v->legend_visible || w < 260 || h < 280) {
      return;
   }
   const double width = 244., height = 258., margin = 12.;
   const double x = (v->legend_corner & 1) ? w - width - margin : margin;
   const double y = (v->legend_corner & 2) ? h - height - margin : margin;
   cairo_save(cr);
   cairo_set_source_rgba(cr, 0.07, 0.09, 0.12, 0.87);
   cairo_rectangle(cr, x, y, width, height);
   cairo_fill(cr);
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
   cairo_set_font_size(cr, 13.);
   cairo_set_source_rgb(cr, 1., 1., 1.);
   cairo_move_to(cr, x + 11., y + 21.);
   cairo_show_text(cr, "Map legend");
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
   cairo_set_font_size(cr, 11.);
   for (guint i = 0; i < G_N_ELEMENTS(map_band_colors); i++) {
      double px = x + 12. + (i / 9) * 82., py = y + 41. + (i % 9) * 17.;
      GdkRGBA color;
      if (gdk_rgba_parse(&color, map_band_colors[i].hex)) {
         cairo_set_source_rgba(cr, color.red, color.green, color.blue, 1.);
      }
      cairo_arc(cr, px + 5., py - 4., 4., 0, 2 * M_PI);
      cairo_fill(cr);
      cairo_set_source_rgb(cr, 1., 1., 1.);
      cairo_move_to(cr, px + 14., py);
      cairo_show_text(cr, map_band_colors[i].band);
   }
   static const char *symbols[] = {"● FT8/FT4", "■ PSK", "★ APRS", "▲ Olivia", "◆ WEFAX/SSTV", "⬢ Other"};
   cairo_set_font_size(cr, 10.);
   for (unsigned i = 0; i < G_N_ELEMENTS(symbols); i++) {
      cairo_move_to(cr, x + 12. + (i / 3) * 119., y + 204. + (i % 3) * 16.);
      cairo_show_text(cr, symbols[i]);
   }
   cairo_restore(cr);
}
static gboolean draw(GtkWidget *widget, cairo_t *cr, gpointer unused) {
   (void)unused;
   MapView *v = &map_view;
   int w = gtk_widget_get_allocated_width(widget);
   int h = gtk_widget_get_allocated_height(widget);
   if (w <= 0 || h <= 0) {
      return FALSE;
   }
   /* Read the current GTK style at draw time as well; changing themes while
    * the map tab is hidden must still update on the next exposure. */
   map_palette_refresh(widget);
   const double period = w * v->zoom;
   if (v->center_pending) {
      v->pan_x = -v->center_lon / 360. * period;
      v->pan_y = v->center_lat / 180. * h * v->zoom;
      v->center_pending = FALSE;
   }
   if (period > 0.) {
      v->pan_x = remainder(v->pan_x, period);
   }
   map_source(cr, v->palette.water, 1.);
   cairo_paint(cr);
   cairo_save(cr);
   cairo_rectangle(cr, 0, 0, w, h);
   cairo_clip(cr);
   /* Do not render the many offscreen tiles at large zoom levels. */
   for (int offset = -1; offset <= 1; offset++) {
      double origin = (1. - v->zoom) * w / 2. + v->pan_x + offset * period;
      if (origin >= w || origin + period <= 0) {
         continue;
      }
      cairo_save(cr);
      cairo_translate(cr, offset * period, 0.);
      v->render_offset_x = offset * period;
      draw_world(v, cr, w, h);
      cairo_restore(cr);
   }
   map_user_markers_draw(v, cr, w, h);
   cairo_restore(cr);
   map_draw_scale(v, cr, w, h);
   map_draw_legend(v, cr, w, h);
   return FALSE;
}
/* Session-only decoded spots are pruned on the GTK-owned connection:
 * there is no persistent spots file and no separate writer connection. */
static void map_decodes_refresh(MapView *v);
static gboolean retention_schedule(gpointer unused) {
   (void)unused;
   if (map_view.store.spots) {
      rr_map_store_prune(&map_view.store, (int64_t)time(NULL));
   }
   return G_SOURCE_CONTINUE;
}
static gboolean age_redraw(gpointer unused) {
   (void)unused;
   if (map_view.canvas && gtk_widget_get_mapped(map_view.canvas)) {
      gtk_widget_queue_draw(map_view.canvas);
   }
   if (map_view.decodes_view && gtk_widget_get_mapped(map_view.decodes_view)) {
      map_decodes_refresh(&map_view);
   }
   return G_SOURCE_CONTINUE;
}
static void aprs_trails_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   map_view.aprs_trails = gtk_toggle_button_get_active(button);
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
static void aprs_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   map_view.aprs_positions = gtk_toggle_button_get_active(button);
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
static void cq_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   map_view.cq_only = gtk_toggle_button_get_active(button);
   map_decodes_refresh(&map_view);
   if (map_view.canvas) {
      gtk_widget_queue_draw(map_view.canvas);
   }
}
static void hide_unlocated_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   map_view.hide_unlocated = gtk_toggle_button_get_active(button);
   map_decodes_refresh(&map_view);
}
static void log_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   rr_map_set_log_all_decodes(&map_view.store, gtk_toggle_button_get_active(button));
}
static void toggled(GtkToggleButton *button, gpointer data) {
   unsigned which = GPOINTER_TO_UINT(data);
   if (which < 2) {
      map_view.enabled[which] = gtk_toggle_button_get_active(button);
   } else {
      map_view.grid = gtk_toggle_button_get_active(button);
   }
   gtk_widget_queue_draw(map_view.canvas);
}
static gboolean map_zoom_at(GtkWidget *widget, double x, double y, double factor) {
   MapView *v = &map_view;
   int w = gtk_widget_get_allocated_width(widget);
   int h = gtk_widget_get_allocated_height(widget);
   if (w <= 0 || h <= 0 || !isfinite(x) || !isfinite(y) || !isfinite(factor) || factor <= 0.) {
      return FALSE;
   }
   if (v->center_pending) {
      v->pan_x = -v->center_lon / 360. * w * v->zoom;
      v->pan_y = v->center_lat / 180. * h * v->zoom;
      v->center_pending = FALSE;
   }
   double old_zoom = v->zoom;
   double new_zoom = CLAMP(old_zoom * factor, 1., 16.);
   v->manual_pan = TRUE;
   if (new_zoom == old_zoom) {
      return TRUE;
   }
   double ratio = new_zoom / old_zoom;
   v->pan_x = x - w / 2. - (x - w / 2. - v->pan_x) * ratio;
   v->pan_y = y - h / 2. - (y - h / 2. - v->pan_y) * ratio;
   v->zoom = new_zoom;
   v->pan_x = remainder(v->pan_x, w * v->zoom);
   gtk_widget_queue_draw(widget);
   return TRUE;
}
static void map_zoom_button_clicked(GtkButton *button, gpointer user) {
   MapView *v = user;
   if (!v->canvas) {
      return;
   }
   int w = gtk_widget_get_allocated_width(v->canvas);
   int h = gtk_widget_get_allocated_height(v->canvas);
   (void)map_zoom_at(v->canvas, w / 2., h / 2., GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "map-zoom-in")) ? 1.25 : 1. / 1.25);
}
static gboolean scroll_event(GtkWidget *widget, GdkEventScroll *event, gpointer unused) {
   (void)unused;
   double factor;
   switch (event->direction) {
      case GDK_SCROLL_UP:
         factor = 1.25;
         break;
      case GDK_SCROLL_DOWN:
         factor = 1. / 1.25;
         break;
      case GDK_SCROLL_SMOOTH: {
         double dx = 0., dy = 0.;
         if (!gdk_event_get_scroll_deltas((GdkEvent *)event, &dx, &dy) || !isfinite(dy) || dy == 0.) {
            return FALSE;
         }
         factor = pow(1.25, -dy);
         break;
      }
      default:
         return FALSE;
   }
   return map_zoom_at(widget, event->x, event->y, factor);
}
static gboolean press(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)widget;
   (void)unused;
   if (event->button != 1) {
      return FALSE;
   }
   map_view.dragging = TRUE;
   map_view.manual_pan = TRUE;
   map_view.drag_x = event->x;
   map_view.drag_y = event->y;
   return TRUE;
}
static gboolean motion(GtkWidget *widget, GdkEventMotion *event, gpointer unused) {
   (void)unused;
   if (!map_view.dragging) {
      return FALSE;
   }
   map_view.pan_x += event->x - map_view.drag_x;
   int width = gtk_widget_get_allocated_width(widget);
   if (width > 0 && map_view.zoom > 0.) {
      map_view.pan_x = remainder(map_view.pan_x, width * map_view.zoom);
   }
   map_view.pan_y += event->y - map_view.drag_y;
   map_view.drag_x = event->x;
   map_view.drag_y = event->y;
   gtk_widget_queue_draw(widget);
   return TRUE;
}
static gboolean release(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)widget;
   (void)unused;
   if (event->button != 1) {
      return FALSE;
   }
   map_view.dragging = FALSE;
   return TRUE;
}

static void map_receiver_connect(GtkMenuItem *item, gpointer user) {
   (void)user;
   const char *url = g_object_get_data(G_OBJECT(item), "rr-sdr-url");
   const char *driver = g_object_get_data(G_OBJECT(item), "rr-sdr-driver");
   gtk_receiver_directory_connect(url, driver, FALSE);
}

typedef struct {
   char action;
   char value[1024], state[128];
   char favorite;
} MapReceiverMutation;

static void map_favorite_group_choices(GtkComboBoxText *combo, const char *select) {
   gtk_combo_box_text_remove_all(combo);
   gtk_combo_box_text_append(combo, "", "Favorites (no group)");
   GPtrArray *groups = rr_receiver_favorite_groups();
   for (guint i = 0; i < groups->len; i++) {
      const char *name = g_ptr_array_index(groups, i);
      gtk_combo_box_text_append(combo, name, name);
   }
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), select ? select : "");
   if (gtk_combo_box_get_active(GTK_COMBO_BOX(combo)) < 0) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
   }
   g_ptr_array_unref(groups);
}
static char *map_favorite_group_prompt(GtkWindow *owner, const char *title, const char *initial) {
   GtkWidget *dlg = gtk_dialog_new_with_buttons(title, owner, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_OK",
                                                GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 80);
   if (initial) {
      gtk_entry_set_text(GTK_ENTRY(entry), initial);
   }
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Favorites group name");
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   gtk_container_set_border_width(GTK_CONTAINER(area), 10);
   gtk_box_pack_start(GTK_BOX(area), entry, TRUE, TRUE, 2);
   gtk_widget_show_all(dlg);
   char *name = NULL;
   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
   }
   if (name) {
      g_strstrip(name);
   }
   gtk_widget_destroy(dlg);
   return name;
}
static void map_favorite_group_error(GtkWindow *owner, const char *message) {
   GtkWidget *dlg = gtk_message_dialog_new(owner, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE, "%s", message);
   gtk_dialog_run(GTK_DIALOG(dlg));
   gtk_widget_destroy(dlg);
}
static void map_receiver_favorite(GtkMenuItem *item, gpointer user) {
   (void)user;
   const char *url = g_object_get_data(G_OBJECT(item), "rr-sdr-url");
   if (!url || !*url || strlen(url) >= sizeof(((MapReceiverMutation *)0)->value)) {
      return;
   }
   gchar *url_owned = g_strdup(url);
   url = url_owned;
   gboolean adding = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "rr-favorite")) != 0;
   if (adding) {
      extern GtkWidget *main_window;
      GtkWindow *owner = GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL;
      GtkWidget *dialog = gtk_dialog_new_with_buttons("Organize SDR Favorite", owner, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                                      GTK_RESPONSE_CANCEL, "_Add to Favorites", GTK_RESPONSE_ACCEPT, NULL);
      enum { GROUP_NEW = 101, GROUP_RENAME, GROUP_DELETE };
      gtk_dialog_add_button(GTK_DIALOG(dialog), "_New Group", GROUP_NEW);
      gtk_dialog_add_button(GTK_DIALOG(dialog), "_Rename Group", GROUP_RENAME);
      gtk_dialog_add_button(GTK_DIALOG(dialog), "_Delete Group", GROUP_DELETE);
      GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      gtk_container_set_border_width(GTK_CONTAINER(area), 12);
      GtkWidget *text = gtk_label_new("Choose a Favorites group for this SDR:");
      gtk_label_set_xalign(GTK_LABEL(text), 0.);
      gtk_box_pack_start(GTK_BOX(area), text, FALSE, FALSE, 4);
      GtkWidget *combo = gtk_combo_box_text_new();
      char *existing = rr_receiver_favorite_group_of(url);
      map_favorite_group_choices(GTK_COMBO_BOX_TEXT(combo), existing);
      g_free(existing);
      gtk_box_pack_start(GTK_BOX(area), combo, FALSE, FALSE, 4);
      gtk_widget_show_all(dialog);
      for (;;) {
         int action = gtk_dialog_run(GTK_DIALOG(dialog));
         if (action == GTK_RESPONSE_CANCEL || action == GTK_RESPONSE_DELETE_EVENT) {
            break;
         }
         const char *selected = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
         if (action == GROUP_NEW) {
            char *name = map_favorite_group_prompt(owner, "New Favorites Group", NULL);
            if (name && *name) {
               if (rr_receiver_favorite_group_create(name)) {
                  map_favorite_group_choices(GTK_COMBO_BOX_TEXT(combo), name);
                  event_emit("client.receiver-directory.changed", NULL, NULL);
               } else {
                  map_favorite_group_error(owner, "Unable to create group. Check for duplicates or invalid names.");
               }
            }
            g_free(name);
         } else if (action == GROUP_RENAME) {
            if (!selected || !*selected) {
               map_favorite_group_error(owner, "Select a custom group to rename.");
               continue;
            }
            char *old = g_strdup(selected);
            char *name = map_favorite_group_prompt(owner, "Rename Favorites Group", old);
            if (name && *name) {
               if (rr_receiver_favorite_group_rename(old, name)) {
                  map_favorite_group_choices(GTK_COMBO_BOX_TEXT(combo), name);
                  event_emit("client.receiver-directory.changed", NULL, NULL);
               } else {
                  map_favorite_group_error(owner, "Unable to rename group. Check for duplicates or invalid names.");
               }
            }
            g_free(old);
            g_free(name);
         } else if (action == GROUP_DELETE) {
            if (!selected || !*selected) {
               map_favorite_group_error(owner, "Select a custom group to delete.");
               continue;
            }
            char *old = g_strdup(selected);
            GtkWidget *confirm = gtk_message_dialog_new(owner, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                                        "Delete Favorites group '%s'?", old);
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm), "Its receivers remain favorites and move to the default group.");
            gtk_dialog_add_buttons(GTK_DIALOG(confirm), "_Cancel", GTK_RESPONSE_CANCEL, "_Delete", GTK_RESPONSE_ACCEPT, NULL);
            gboolean accepted = gtk_dialog_run(GTK_DIALOG(confirm)) == GTK_RESPONSE_ACCEPT;
            gtk_widget_destroy(confirm);
            if (accepted) {
               if (rr_receiver_favorite_group_delete(old)) {
                  map_favorite_group_choices(GTK_COMBO_BOX_TEXT(combo), NULL);
                  event_emit("client.receiver-directory.changed", NULL, NULL);
               } else {
                  map_favorite_group_error(owner, "Could not delete group.");
               }
            }
            g_free(old);
         } else if (action == GTK_RESPONSE_ACCEPT) {
            char *group = g_strdup(selected ? selected : "");
            if (!rr_receiver_favorite_group_assign(url, group)) {
               map_favorite_group_error(owner, "Unable to save receiver's Favorites group.");
               g_free(group);
               continue;
            }
            g_free(group);
            MapReceiverMutation req = {.action = 'F', .favorite = 1};
            g_strlcpy(req.value, url, sizeof(req.value));
            rr_event_message_t msg = {.name = "client.receiver.directory.mutate", .payload = &req, .length = sizeof(req)};
            event_emit_message(&msg);
            map_receiver_request();
            break;
         }
      }
      gtk_widget_destroy(dialog);
      g_free(url_owned);
      return;
   }
   MapReceiverMutation req = {.action = 'F', .favorite = 0};
   g_strlcpy(req.value, url, sizeof(req.value));
   rr_event_message_t msg = {.name = "client.receiver.directory.mutate", .payload = &req, .length = sizeof(req)};
   event_emit_message(&msg);
   map_receiver_request();
   g_free(url_owned);
}
static void map_receiver_disconnect(GtkMenuItem *item, gpointer user) {
   (void)user;
   const char *url = g_object_get_data(G_OBJECT(item), "rr-sdr-url");
   const char *driver = g_object_get_data(G_OBJECT(item), "rr-sdr-driver");
   if (!url || !*url) {
      return;
   }
   if (rrclient_local_bridge_ui_connected(url) || rrclient_local_bridge_ui_connecting(url)) {
      rrclient_local_bridge_lifecycle_request_t req = {0};
      if (strlen(url) >= sizeof(req.url)) {
         return;
      }
      g_strlcpy(req.url, url, sizeof(req.url));
      g_strlcpy(req.driver, driver && *driver ? driver : "kiwi", sizeof(req.driver));
      req.disconnect = TRUE;
      rr_event_message_t msg = {.name = RRCLIENT_LOCAL_BRIDGE_LIFECYCLE_REQUEST, .payload = &req, .length = sizeof(req)};
      event_emit_message(&msg);
   } else {
      /* Remote connections are owned by core; do not mutate connection
       * state directly from the GTK map event callback. */
      if (strlen(url) >= 1024) {
         return;
      }
      char request[1024] = {0};
      g_strlcpy(request, url, sizeof(request));
      rr_event_message_t msg = {.name = "client.receiver.disconnect.request", .payload = request, .length = sizeof(request)};
      event_emit_message(&msg);
   }
}

static gboolean map_receiver_context(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;
   MapView *v = &map_view;
   if (event->button != 3 || !v->sdr_receivers || !v->receivers) {
      return FALSE;
   }
   int w = gtk_widget_get_allocated_width(widget);
   int h = gtk_widget_get_allocated_height(widget);
   if (w <= 0 || h <= 0) {
      return FALSE;
   }
   double nearest = 12. * 12.;
   const rr_receiver_directory_snapshot_row_t *found = NULL;
   for (size_t i = 0; i < v->receiver_count; i++) {
      const rr_receiver_directory_snapshot_row_t *r = &v->receivers[i];
      if (r->deleted || !r->url[0] || !r->grid[0]) {
         continue;
      }
      rr_map_bounds_t bounds;
      if (!rr_map_grid_bounds(r->grid, &bounds)) {
         continue;
      }
      double x, y;
      project(v, bounds.lon, bounds.lat, w, h, &x, &y);
      double dx = x - event->x, dy = y - event->y;
      double period = w * v->zoom;
      if (period > 0) {
         dx = remainder(dx, period);
      }
      double distance = dx * dx + dy * dy;
      if (distance < nearest) {
         nearest = distance;
         found = r;
      }
   }
   if (!found) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   char *label = g_strdup_printf("%s (%s)", found->name[0] ? found->name : "SDR receiver", found->grid);
   GtkWidget *heading = gtk_menu_item_new_with_label(label);
   gtk_widget_set_sensitive(heading, FALSE);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), heading);
   g_free(label);
   gboolean local = rrclient_local_bridge_ui_connected(found->url);
   gboolean remote = rrclient_receiver_is_connected_any(found->url);
   gboolean connecting = rrclient_local_bridge_ui_connecting(found->url);
   GtkWidget *connect = gtk_menu_item_new_with_label(local || remote ? "Disconnect" : connecting ? "Cancel Connection" : "Connect");
   g_object_set_data_full(G_OBJECT(connect), "rr-sdr-url", g_strdup(found->url), g_free);
   g_object_set_data_full(G_OBJECT(connect), "rr-sdr-driver", g_strdup(found->driver), g_free);
   if (local || remote || connecting) {
      g_signal_connect(connect, "activate", G_CALLBACK(map_receiver_disconnect), NULL);
   } else {
      /* Apply the same explicit retry policy as the directory Connect button. */
      receiver_directory_entry_t entry = {.driver = found->driver, .catalog = (char *)found->catalog,
         .url = (char *)found->url, .ext_api = found->ext_api, .manual = found->manual,
         .flagged = found->flagged, .deleted = found->deleted, .local_state = (char *)found->local_state};
      gtk_widget_set_sensitive(connect, receiver_directory_entry_can_retry(&entry) &&
                               !rrclient_local_bridge_ui_failed(found->url));
      g_signal_connect(connect, "activate", G_CALLBACK(map_receiver_connect), NULL);
   }
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), connect);
   GtkWidget *favorite = gtk_menu_item_new_with_label(found->favorite ? "Remove from Favorites" : "Add to Favorites");
   g_object_set_data_full(G_OBJECT(favorite), "rr-sdr-url", g_strdup(found->url), g_free);
   g_object_set_data(G_OBJECT(favorite), "rr-favorite", GINT_TO_POINTER(found->favorite ? 0 : 1));
   g_signal_connect(favorite, "activate", G_CALLBACK(map_receiver_favorite), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), favorite);
   gtk_widget_show_all(menu);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}

/* Right-click a decoded marker for its provenance and precision.
 * Grid positions remain approximate; packet coordinates are reported fixes.
 * No external geolocation or callsign database is consulted. */
static gboolean map_spot_details(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;
   if (event->button != 3 || !map_view.store.spots) {
      return FALSE;
   }
   sqlite3_stmt *q = NULL;
   if (sqlite3_prepare_v2(map_view.store.spots,
                          "SELECT callsign,grid,lat,lon,mode,message,received_at,frequency_hz,source "
                          "FROM spots ORDER BY received_at DESC LIMIT 700",
                          -1, &q, NULL) != SQLITE_OK) {
      return FALSE;
   }
   int w = gtk_widget_get_allocated_width(widget);
   int h = gtk_widget_get_allocated_height(widget);
   double nearest = 14. * 14.;
   char *details = NULL;
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *call = (const char *)sqlite3_column_text(q, 0);
      const char *grid = (const char *)sqlite3_column_text(q, 1);
      const char *mode = (const char *)sqlite3_column_text(q, 4);
      if (!call || !mode) {
         continue;
      }
      gboolean aprs = !g_ascii_strcasecmp(mode, "aprs") && (!grid || !*grid);
      if (aprs && !map_view.aprs_positions) {
         continue;
      }
      if (!aprs && !map_view.modem_decodes) {
         continue;
      }
      if (map_view.cq_only) {
         const char *msg = (const char *)sqlite3_column_text(q, 5);
         if (!rr_map_message_is_cq(msg)) {
            continue;
         }
      }
      double lat = sqlite3_column_double(q, 2);
      double lon = sqlite3_column_double(q, 3);
      double x, y;
      project(&map_view, lon, lat, w, h, &x, &y);
      /* Choose the nearest periodic copy, matching the rendered map. */
      double period = w * map_view.zoom;
      double dx = x - event->x, dy = y - event->y;
      if (period > 0.) {
         dx = remainder(dx, period);
      }
      double dist = dx * dx + dy * dy;
      if (dist >= nearest) {
         continue;
      }
      nearest = dist;
      int64_t received = sqlite3_column_int64(q, 6);
      GDateTime *dt = g_date_time_new_from_unix_utc(received);
      char *when = dt ? g_date_time_format(dt, "%Y-%m-%d %H:%M UTC") : g_strdup("Unknown time");
      const char *msg = (const char *)sqlite3_column_text(q, 5);
      char *excerpt = g_strndup(msg ? msg : "", 300);
      gint64 frequency = sqlite3_column_int64(q, 7);
      g_free(details);
      details = g_strdup_printf("%s (%s)\n%s\n"
                                "Latitude %.5f, longitude %.5f\n"
                                "%s\nFrequency: %.6f MHz\nHeard: %s\nSource: %s\n\n%s",
                                call, mode, aprs ? "APRS reported packet coordinates" : "Approximate Maidenhead grid center", lat, lon,
                                aprs            ? "Packet position (not independently verified)"
                                : grid && *grid ? grid
                                                : "Grid unavailable",
                                (double)frequency / 1000000., when, sqlite3_column_text(q, 8) ? (const char *)sqlite3_column_text(q, 8) : "Unknown", excerpt);
      g_free(excerpt);
      g_free(when);
      if (dt) {
         g_date_time_unref(dt);
      }
   }
   sqlite3_finalize(q);
   if (!details) {
      return FALSE;
   }
   extern GtkWidget *main_window;
   GtkWidget *dlg = gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                           GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", details);
   gtk_window_set_title(GTK_WINDOW(dlg), "Decoded station position");
   gtk_dialog_run(GTK_DIALOG(dlg));
   gtk_widget_destroy(dlg);
   g_free(details);
   return TRUE;
}
static gboolean valid_call(const char *call) {
   if (!call || strlen(call) < 3 || strlen(call) > 24) {
      return FALSE;
   }
   gboolean letter = FALSE, digit = FALSE;
   for (const char *p = call; *p; p++) {
      if (g_ascii_isalpha(*p)) {
         letter = TRUE;
      } else if (g_ascii_isdigit(*p)) {
         digit = TRUE;
      } else if (*p != '/') {
         return FALSE;
      }
   }
   return letter && digit;
}
/* All successful text decodes appear in the map's compact recent feed.
 * Only explicitly located spots get geographical markers. Neither callsign
 * prefixes nor the receiving rig's grid are a transmitter's position. */
static void map_decodes_refresh(MapView *v) {
   if (!v->decodes_view || !v->store.spots) {
      return;
   }
   sqlite3_stmt *q = NULL;
   const char *sql = "SELECT message,engine,received_at,located,snr FROM observations "
                     "WHERE (?1=0 OR is_cq=1) AND (?2=0 OR located=1) "
                     "ORDER BY received_at DESC,id DESC LIMIT 80";
   if (sqlite3_prepare_v2(v->store.spots, sql, -1, &q, NULL) != SQLITE_OK) {
      return;
   }
   sqlite3_bind_int(q, 1, v->cq_only ? 1 : 0);
   sqlite3_bind_int(q, 2, v->hide_unlocated ? 1 : 0);
   GString *lines = g_string_new("");
   int64_t now = (int64_t)time(NULL);
   unsigned count = 0;
   while (sqlite3_step(q) == SQLITE_ROW) {
      const char *message = (const char *)sqlite3_column_text(q, 0);
      const char *engine = (const char *)sqlite3_column_text(q, 1);
      int64_t age = MAX((int64_t)0, now - sqlite3_column_int64(q, 2)) / 60;
      gboolean located = sqlite3_column_int(q, 3) != 0;
      if (sqlite3_column_type(q, 4) != SQLITE_NULL) {
         g_string_append_printf(lines, "%3" G_GINT64_FORMAT "m %+3.0f dB %s%s  %s\n", age, sqlite3_column_double(q, 4), located ? "● " : "○ ",
                                engine ? engine : "", message ? message : "");
      } else {
         g_string_append_printf(lines, "%3" G_GINT64_FORMAT "m   -- dB %s%s  %s\n", age, located ? "● " : "○ ", engine ? engine : "", message ? message : "");
      }
      count++;
   }
   if (!count) {
      g_string_append(lines, v->hide_unlocated ? "No located decodes match these filters." : "No decodes match these filters.");
   }
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(v->decodes_view));
   gtk_text_buffer_set_text(buffer, lines->str, -1);
   g_string_free(lines, TRUE);
   sqlite3_finalize(q);
}
/* Decoder data is recorded immediately, but GTK text layout and map
 * re-rendering are batched to at most ~8 Hz. Hidden map tabs do no UI
 * work; the next map event flushes the latest session state. */
static gboolean map_decode_flush(gpointer user) {
   MapView *v = user;
   v->decode_refresh_source = 0;
   if (!v->decode_dirty || !v->page || !gtk_widget_get_mapped(v->page)) {
      return G_SOURCE_REMOVE;
   }
   v->decode_dirty = FALSE;
   if (v->decodes_view) {
      map_decodes_refresh(v);
   }
   if (v->canvas) {
      gtk_widget_queue_draw(v->canvas);
   }
   return G_SOURCE_REMOVE;
}
static void map_decode_schedule(MapView *v) {
   v->decode_dirty = TRUE;
   if (!v->page || !gtk_widget_get_mapped(v->page) || v->decode_refresh_source) {
      return;
   }
   v->decode_refresh_source = g_timeout_add(125, map_decode_flush, v);
}
static void map_decode_page_mapped(GtkWidget *widget, gpointer user) {
   (void)widget;
   MapView *v = user;
   if (v->decode_dirty) {
      map_decode_schedule(v);
   }
}
static void decoded(const rr_event_message_t *event, void *unused) {
   (void)unused;
   if (!event || !event->payload || event->length != sizeof(rr_local_modem_decode_t)) {
      return;
   }
   const rr_local_modem_decode_t *d = event->payload;
   if (!g_ascii_strcasecmp(d->engine, "sstv") || !g_ascii_strcasecmp(d->engine, "wefax") || !g_ascii_strcasecmp(d->engine, "hell")) {
      return;
   }
   int64_t timestamp = (int64_t)time(NULL);
   char *plain = NULL;
   double snr = 0.;
   gboolean has_snr = FALSE;
   if (d->line[0] == '{') {
      dict *record = json2dict(d->line);
      if (!record) {
         return;
      }
      const char *type = dict_get(record, "type", "");
      const char *text = dict_get(record, "text", NULL);
      if (text && *text && (g_ascii_strcasecmp(d->engine, "ft8") || !strcmp(type, "ft8.decode"))) {
         plain = g_strdup(text);
      }
      if (dict_get_type(record, "snr") != VAL_END && dict_get_type(record, "snr") != VAL_NULL) {
         if (dict_get_type(record, "snr") == VAL_STR) {
            const char *raw = dict_get(record, "snr", "");
            char *tail = NULL;
            snr = g_ascii_strtod(raw, &tail);
            has_snr = tail && tail != raw && !*tail && isfinite(snr);
         } else {
            snr = dict_get_double(record, "snr", 0.);
            has_snr = isfinite(snr);
         }
      }
      dict_free(record);
   } else if (*d->line) {
      plain = g_strdup(d->line);
   }
   if (!plain || !*plain) {
      g_free(plain);
      return;
   }
   /* Full worker envelopes remain opt-in; the map feed stores only text. */
   rr_map_decode_add(&map_view.store, d->source, d->engine, d->frequency_hz, d->line, timestamp);
   gboolean located = FALSE;
   if (!g_ascii_strcasecmp(d->engine, "aprs")) {
      located = rr_map_aprs_position_add(&map_view.store, d->source, d->frequency_hz, plain, timestamp);
      if (located && has_snr) {
         rr_map_spot_set_latest_snr(&map_view.store, snr);
      }
   } else if (g_ascii_strcasecmp(d->engine, "multimon") && g_ascii_strcasecmp(d->engine, "navtex")) {
      /* Utility/pager text is an unlocated decode, never an amateur
       * callsign+Maidenhead pair guessed from arbitrary message bodies. */
      gchar **tokens = g_strsplit_set(plain, " \t\r\n", 0);
      for (int i = 1; tokens[i]; i++) {
         rr_map_bounds_t bounds;
         if (strlen(tokens[i]) < 4 || !rr_map_grid_bounds(tokens[i], &bounds) || !valid_call(tokens[i - 1])) {
            continue;
         }
         located = rr_map_spot_add(&map_view.store, d->source, d->engine, tokens[i - 1], tokens[i], d->frequency_hz, plain, timestamp);
         if (located && has_snr) {
            rr_map_spot_set_latest_snr(&map_view.store, snr);
         }
         break;
      }
      g_strfreev(tokens);
   }
   rr_map_observation_add(&map_view.store, d->source, d->engine, d->frequency_hz, plain, timestamp, located, has_snr ? &snr : NULL);
   g_free(plain);
   map_decode_schedule(&map_view);
}

/* The Maidenhead center is an approximate station location, not an exact fix.
 * Saved fixed station grids take precedence over a remote rig's locator. */
static gboolean map_center_grid(MapView *v, const char *grid, gboolean force) {
   rr_map_bounds_t bounds;
   if (!rr_map_grid_bounds(grid, &bounds)) {
      return FALSE;
   }
   if (v->manual_pan && !force) {
      return FALSE;
   }
   v->center_lon = bounds.lon;
   v->center_lat = bounds.lat;
   v->center_pending = TRUE;
   if (v->canvas) {
      gtk_widget_queue_draw(v->canvas);
   }
   return TRUE;
}
static void map_locator_snapshot(const char *event, const void *data, size_t size, rrconn_t *conn, void *unused) {
   (void)event;
   (void)conn;
   (void)unused;
   MapView *v = &map_view;
   if (!v->follow_rig || !data || size != sizeof(rrclient_locator_snapshot_t)) {
      return;
   }
   const rrclient_locator_snapshot_t *snap = data;
   if (!snap->online || !memchr(snap->grid, 0, sizeof(snap->grid))) {
      return;
   }
   map_center_grid(v, snap->grid, FALSE);
}
static gboolean map_locator_request(gpointer unused) {
   (void)unused;
   if (map_view.follow_rig) {
      event_emit(RRCLIENT_LOCATOR_REQUEST_EVENT, NULL, NULL);
   }
   return G_SOURCE_CONTINUE;
}
static void map_station_reload(MapView *v) {
   char *grid = rrclient_database_setting_get("station.gridsquare");
   const char *configured = grid ? grid : cfg_get("site:gridsquare");
   v->follow_rig = !configured || !*configured;
   v->manual_pan = FALSE;
   if (v->follow_rig) {
      event_emit(RRCLIENT_LOCATOR_REQUEST_EVENT, NULL, NULL);
   } else {
      map_center_grid(v, configured, TRUE);
   }
   g_free(grid);
}
/* First-run prompt happens only once. An empty grid explicitly enables
 * follow-active-rig, while N0CALL represents no amateur callsign. */
static void station_setup_dialog(gboolean first_run) {
   if (first_run) {
      char *complete = rrclient_database_setting_get("station.setup.complete");
      gboolean done = complete && !strcmp(complete, "1");
      g_free(complete);
      if (done) {
         return;
      }
   }
   extern GtkWidget *main_window;
   GtkWindow *parent = GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL;
   GtkWidget *dlg = gtk_dialog_new_with_buttons(first_run ? "Station details" : "Edit station details", parent,
                                                GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *form = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(form), 14);
   gtk_grid_set_row_spacing(GTK_GRID(form), 9);
   gtk_grid_set_column_spacing(GTK_GRID(form), 10);
   GtkWidget *intro = gtk_label_new("Enter your callsign, or N0CALL if you have none.\n"
                                    "Leave the grid square blank for mobile operation: the map will follow\n"
                                    "the active rig's reported location when available.");
   gtk_label_set_xalign(GTK_LABEL(intro), 0);
   gtk_grid_attach(GTK_GRID(form), intro, 0, 0, 2, 1);
   GtkWidget *call = gtk_entry_new(), *grid = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(call), 32);
   gtk_entry_set_max_length(GTK_ENTRY(grid), 8);
   gtk_entry_set_placeholder_text(GTK_ENTRY(call), "N0CALL");
   gtk_entry_set_placeholder_text(GTK_ENTRY(grid), "e.g. EN31eo (optional)");
   char *saved_call = rrclient_database_setting_get("station.callsign");
   char *prior_call = rrclient_database_setting_get("modem.my_callsign");
   char *saved_grid = rrclient_database_setting_get("station.gridsquare");
   gtk_entry_set_text(GTK_ENTRY(call), saved_call && *saved_call ? saved_call : prior_call && *prior_call ? prior_call : "N0CALL");
   const char *prior = saved_grid ? saved_grid : cfg_get("site:gridsquare");
   if (prior) {
      gtk_entry_set_text(GTK_ENTRY(grid), prior);
   }
   g_free(saved_call);
   g_free(prior_call);
   g_free(saved_grid);
   gtk_grid_attach(GTK_GRID(form), gtk_label_new("Callsign"), 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(form), call, 1, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(form), gtk_label_new("Grid square"), 0, 2, 1, 1);
   gtk_grid_attach(GTK_GRID(form), grid, 1, 2, 1, 1);
   gtk_box_pack_start(GTK_BOX(area), form, TRUE, TRUE, 0);
   gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
   gtk_widget_show_all(dlg);
   for (;;) {
      if (gtk_dialog_run(GTK_DIALOG(dlg)) != GTK_RESPONSE_ACCEPT) {
         break;
      }
      const char *c = gtk_entry_get_text(GTK_ENTRY(call));
      const char *g = gtk_entry_get_text(GTK_ENTRY(grid));
      rr_map_bounds_t bounds;
      gboolean valid_call = *c && strlen(c) <= 32;
      for (const unsigned char *p = (const unsigned char *)c; valid_call && *p; p++) {
         if (!g_ascii_isalnum(*p) && *p != '/') {
            valid_call = FALSE;
         }
      }
      if (!valid_call || (*g && !rr_map_grid_bounds(g, &bounds))) {
         GtkWidget *error = gtk_message_dialog_new(GTK_WINDOW(dlg), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                   "Enter a callsign (N0CALL for none) and a valid 2/4/6/8-character "
                                                   "Maidenhead grid, or leave the grid empty for mobile.");
         gtk_dialog_run(GTK_DIALOG(error));
         gtk_widget_destroy(error);
         continue;
      }
      char *normalized = g_ascii_strup(c, -1);
      char *grid_upper = g_ascii_strup(g, -1);
      rrclient_database_setting_set("station.callsign", normalized);
      rrclient_database_setting_set("station.gridsquare", grid_upper);
      rrclient_database_setting_set("station.setup.complete", "1");
      rrclient_database_setting_set("modem.my_callsign", strcmp(normalized, "N0CALL") ? normalized : "");
      map_station_reload(&map_view);
      g_free(normalized);
      g_free(grid_upper);
      break;
   }
   gtk_widget_destroy(dlg);
}
void rr_gtk_map_station_setup_prompt(void) {
   station_setup_dialog(TRUE);
}
/* Retention limits apply to the in-memory session history only. */
static void map_history_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!map_view.store.spots) {
      return;
   }
   rr_map_retention_t policy;
   if (!rr_map_retention_get(&map_view.store, &policy)) {
      return;
   }
   extern GtkWidget *main_window;
   GtkWidget *dlg =
      gtk_dialog_new_with_buttons("Map history retention", GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 9);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
   const char *labels[] = {"Located spots kept (days)", "Raw decodes kept (days)", "Maximum located spots", "Maximum raw decodes"};
   unsigned values[] = {policy.spots_days, policy.raw_days, policy.spots_max_rows, policy.raw_max_rows};
   GtkWidget *spins[4];
   for (unsigned i = 0; i < 4; i++) {
      GtkWidget *label = gtk_label_new(labels[i]);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      spins[i] = gtk_spin_button_new_with_range(i < 2 ? 1 : 100, i < 2 ? 3650 : 500000, i < 2 ? 1 : 100);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spins[i]), values[i]);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), spins[i], 1, i, 1, 1);
   }
   GtkWidget *note = gtk_label_new("Raw logging stays opt-in. Retention runs periodically in the "
                                   "background; this does not transmit or upload station data.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_label_set_xalign(GTK_LABEL(note), 0);
   gtk_grid_attach(GTK_GRID(grid), note, 0, 4, 2, 1);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), grid, TRUE, TRUE, 0);
   gtk_widget_show_all(dlg);
   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      rr_map_retention_t changed = {0};
      changed.spots_days = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spins[0]));
      changed.raw_days = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spins[1]));
      changed.spots_max_rows = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spins[2]));
      changed.raw_max_rows = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spins[3]));
      if (rr_map_retention_set(&map_view.store, &changed)) {
         retention_schedule(NULL);
      }
   }
   gtk_widget_destroy(dlg);
}
void rr_gtk_map_station_settings_show(void) {
   station_setup_dialog(FALSE);
}
/* Resolution order: explicit test/operator override, per-user install,
 * machine-wide install. A broken higher-priority file must not mask a valid
 * shared dataset. Each SQLite handle owns its path independently. */
static gboolean open_dataset_file(MapView *v, unsigned i, const char *path) {
   if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
      return FALSE;
   }
   sqlite3 *db = NULL;
   if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
      g_snprintf(v->dataset_issue[i], sizeof(v->dataset_issue[i]), "%um map cannot be opened: %s", i ? 50u : 110u, path);
      if (db) {
         sqlite3_close(db);
      }
      return FALSE;
   }
   sqlite3_enable_load_extension(db, 1);
   char *error = NULL;
   int rc = sqlite3_load_extension(db, "mod_spatialite", NULL, &error);
   sqlite3_enable_load_extension(db, 0);
   if (rc != SQLITE_OK) {
      g_snprintf(v->dataset_issue[i], sizeof(v->dataset_issue[i]), "%um map exists, but SpatiaLite could not load: %.140s", i ? 50u : 110u,
                 error ? error : sqlite3_errmsg(db));
      sqlite3_free(error);
      sqlite3_close(db);
      return FALSE;
   }
   sqlite3_free(error);
   const char *layers[] = {"land", "countries", "places"};
   for (unsigned j = 0; j < G_N_ELEMENTS(layers); j++) {
      char sql[160];
      g_snprintf(sql, sizeof(sql), "SELECT AsBinary(geometry) FROM ne%u_%s LIMIT 1", i ? 50u : 110u, layers[j]);
      sqlite3_stmt *q = NULL;
      rc = sqlite3_prepare_v2(db, sql, -1, &q, NULL);
      if (rc == SQLITE_OK) {
         rc = sqlite3_step(q);
      }
      if (rc != SQLITE_ROW || !q || sqlite3_column_bytes(q, 0) <= 0) {
         g_snprintf(v->dataset_issue[i], sizeof(v->dataset_issue[i]), "%um map has a missing/empty %s layer: %.130s", i ? 50u : 110u, layers[j],
                    rc == SQLITE_ROW ? "invalid geometry" : sqlite3_errmsg(db));
         sqlite3_finalize(q);
         sqlite3_close(db);
         return FALSE;
      }
      sqlite3_finalize(q);
   }
   v->data[i] = db;
   v->dataset_issue[i][0] = 0;
   return TRUE;
}
static void open_dataset(MapView *v, unsigned i) {
   v->dataset_issue[i][0] = 0;
   if (v->data[i]) {
      sqlite3_close(v->data[i]);
      v->data[i] = NULL;
   }
   const char *override = g_getenv("RR_MAPDATA_DIR");
   char *user_dir = g_build_filename(g_get_user_data_dir(), "rustyrig", "maps", NULL);
   const char *locations[] = {override, "/usr/share/rustyrig/maps", user_dir};
   gboolean found = FALSE;
   for (unsigned j = 0; j < G_N_ELEMENTS(locations); j++) {
      if (!locations[j] || !*locations[j]) {
         continue;
      }
      char *path = g_strdup_printf("%s/%um.sqlite3", locations[j], i ? 50u : 110u);
      if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
         found = TRUE;
      }
      if (open_dataset_file(v, i, path)) {
         g_message("map: using %um Natural Earth database: %s", i ? 50u : 110u, path);
         g_free(path);
         break;
      }
      g_free(path);
   }
   if (!v->data[i]) {
      if (!v->dataset_issue[i][0]) {
         g_snprintf(v->dataset_issue[i], sizeof(v->dataset_issue[i]), "%um Natural Earth map not installed (checked user and system maps)", i ? 50u : 110u);
      }
      g_message("map: %s%s", v->dataset_issue[i], found ? "; try Repair maps" : "; use Install maps");
   }
   g_free(user_dir);
}
static void map_dataset_status_refresh(MapView *v) {
   if (!v->dataset_notice || !v->dataset_label) {
      return;
   }
   if (v->dataset_progress[0]) {
      gtk_label_set_text(GTK_LABEL(v->dataset_label), v->dataset_progress);
      gtk_widget_show_all(v->dataset_notice);
      return;
   }
   if (v->data[0] && v->data[1]) {
      gtk_widget_hide(v->dataset_notice);
      return;
   }
   char *message = g_strdup_printf("%s\n%s\n%s",
                                   !v->data[0] && !v->data[1] ? "No offline basemap: only the Maidenhead grid and decoder spots are available."
                                                              : "Partial offline map: one optional Natural Earth scale is unavailable.",
                                   v->data[0] ? "110m basemap: ready" : v->dataset_issue[0], v->data[1] ? "50m detail: ready" : v->dataset_issue[1]);
   gtk_label_set_text(GTK_LABEL(v->dataset_label), message);
   gtk_widget_show_all(v->dataset_notice);
   g_free(message);
}
static void map_dataset_recheck(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   MapView *v = &map_view;
   v->dataset_progress[0] = 0;
   for (unsigned i = 0; i < 2; i++) {
      if (v->data[i]) {
         sqlite3_close(v->data[i]);
         v->data[i] = NULL;
      }
      open_dataset(v, i);
   }
   map_dataset_status_refresh(v);
   if (v->canvas) {
      gtk_widget_queue_draw(v->canvas);
   }
}
/* Never run a privileged helper as the unprivileged client process.
 * pkexec invokes only the fixed, packaged mapdata-fetch path, not a shell.
 * Per-user installs use XDG_DATA_HOME and need no credentials. */
static void map_dataset_install_launch(gboolean system);
static void map_dataset_install_complete(GObject *object, GAsyncResult *result, gpointer user_data) {
   gboolean system = GPOINTER_TO_INT(user_data);
   GSubprocess *process = G_SUBPROCESS(object);
   char *output = NULL, *errors = NULL;
   GError *error = NULL;
   gboolean communicated = g_subprocess_communicate_utf8_finish(process, result, &output, &errors, &error);
   gboolean ok = communicated && g_subprocess_get_successful(process);
   MapView *v = &map_view;
   v->dataset_installing = FALSE;
   if (ok) {
      g_strlcpy(v->dataset_progress, system ? "System map download complete; rechecking datasets…" : "User map download complete; rechecking datasets…",
                sizeof(v->dataset_progress));
      for (unsigned i = 0; i < 2; i++) {
         open_dataset(v, i);
      }
      if (v->data[0] && v->data[1]) {
         g_strlcpy(v->dataset_progress, system ? "System maps installed successfully." : "Personal maps installed successfully.", sizeof(v->dataset_progress));
      } else {
         g_strlcpy(v->dataset_progress, "Download finished, but some map layers failed validation. Check the client log.", sizeof(v->dataset_progress));
      }
      map_dataset_status_refresh(v);
      if (v->canvas) {
         gtk_widget_queue_draw(v->canvas);
      }
   } else {
      g_warning("map: %s install failed: %s%s%s", system ? "system" : "user", error ? error->message : "helper exited unsuccessfully", errors ? " — " : "",
                errors ? errors : "");
      g_snprintf(v->dataset_progress, sizeof(v->dataset_progress), "%s map install failed: %.175s", system ? "System" : "Personal",
                 error               ? error->message
                 : errors && *errors ? errors
                                     : "download or import failed");
      map_dataset_status_refresh(v);
      if (system && v->page) {
         extern GtkWidget *main_window;
         GtkWidget *prompt =
            gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO,
                                   "System map installation was not completed. Install a personal copy "
                                   "in your home directory instead? (No administrator privileges required.)");
         gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(prompt), "%s",
                                                  errors && *errors ? errors
                                                  : error           ? error->message
                                                                    : "Authorization was declined or unavailable.");
         gboolean fallback = gtk_dialog_run(GTK_DIALOG(prompt)) == GTK_RESPONSE_YES;
         gtk_widget_destroy(prompt);
         if (fallback) {
            map_dataset_install_launch(FALSE);
         }
      }
   }
   g_clear_error(&error);
   g_free(output);
   g_free(errors);
}
static void map_dataset_install_launch(gboolean system) {
   MapView *v = &map_view;
   if (v->dataset_installing) {
      return;
   }
   const char *helper = "/usr/lib/rustyrig/mapdata-fetch";
   if (!g_file_test(helper, G_FILE_TEST_IS_EXECUTABLE)) {
      g_strlcpy(v->dataset_progress, "The map downloader is not installed. Install/reinstall rustyrig-common.", sizeof(v->dataset_progress));
      map_dataset_status_refresh(v);
      return;
   }
   gchar *user_dir = NULL;
   if (system && !g_find_program_in_path("pkexec")) {
      g_strlcpy(v->dataset_progress,
                "Graphical system authorization (pkexec) is unavailable. "
                "Choose Personal install or install system maps from a terminal.",
                sizeof(v->dataset_progress));
      map_dataset_status_refresh(v);
      return;
   }
   GSubprocessLauncher *launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
   if (!system) {
      user_dir = g_build_filename(g_get_user_data_dir(), "rustyrig", "maps", NULL);
      g_subprocess_launcher_setenv(launcher, "RR_MAPDATA_DIR", user_dir, TRUE);
   }
   const char *system_argv[] = {"pkexec", helper, "--force", "110", "50", NULL};
   const char *user_argv[] = {helper, "--force", "110", "50", NULL};
   GError *error = NULL;
   GSubprocess *process = g_subprocess_launcher_spawnv(launcher, system ? system_argv : user_argv, &error);
   g_object_unref(launcher);
   g_free(user_dir);
   if (!process) {
      g_snprintf(v->dataset_progress, sizeof(v->dataset_progress), "Could not start %s map installer: %.170s", system ? "system" : "personal",
                 error ? error->message : "unknown error");
      g_warning("map: %s", v->dataset_progress);
      map_dataset_status_refresh(v);
      g_clear_error(&error);
      return;
   }
   v->dataset_installing = TRUE;
   g_strlcpy(v->dataset_progress,
             system ? "Installing shared Natural Earth maps (authorization may be requested)…" : "Installing Natural Earth maps into your home directory…",
             sizeof(v->dataset_progress));
   map_dataset_status_refresh(v);
   g_subprocess_communicate_utf8_async(process, NULL, NULL, map_dataset_install_complete, GINT_TO_POINTER(system));
   g_object_unref(process);
}
static void map_dataset_install_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   MapView *v = &map_view;
   if (v->dataset_installing) {
      return;
   }
   extern GtkWidget *main_window;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
                                              GTK_BUTTONS_NONE, "Download Natural Earth map data?");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "Install both offline map scales (110m and 50m). A system install "
                                                                        "uses PolicyKit authorization; a personal install writes to your home directory.");
   gtk_dialog_add_button(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL);
   gtk_dialog_add_button(GTK_DIALOG(dialog), "_Personal install", GTK_RESPONSE_NO);
   gtk_dialog_add_button(GTK_DIALOG(dialog), "_System install", GTK_RESPONSE_YES);
   gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_YES);
   gint answer = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   if (answer == GTK_RESPONSE_YES && !g_find_program_in_path("pkexec")) {
      GtkWidget *fallback =
         gtk_message_dialog_new(GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO,
                                "Graphical administrator authorization is unavailable. "
                                "Install maps under your user account instead?");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(fallback), "This requires no root access, sudo membership or system configuration.");
      answer = gtk_dialog_run(GTK_DIALOG(fallback)) == GTK_RESPONSE_YES ? GTK_RESPONSE_NO : GTK_RESPONSE_CANCEL;
      gtk_widget_destroy(fallback);
   }
   if (answer == GTK_RESPONSE_YES || answer == GTK_RESPONSE_NO) {
      map_dataset_install_launch(answer == GTK_RESPONSE_YES);
   }
}
static void map_dataset_help(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   extern GtkWidget *main_window;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Install or repair offline maps", GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CLOSE, "_Copy commands", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *instructions = gtk_label_new("Natural Earth map data is optional and downloaded by the administrator, "
                                           "not by rrclient. Run ONE of these in a terminal:\n\n"
                                           "sudo dpkg-reconfigure rustyrig-common\n\n"
                                           "Or install both scales directly:\n"
                                           "sudo /usr/lib/rustyrig/mapdata-fetch 110 50\n\n"
                                           "If a dataset is incomplete, repair it with:\n"
                                           "sudo /usr/lib/rustyrig/mapdata-fetch --force 110 50\n\n"
                                           "If SpatiaLite is missing, install libsqlite3-mod-spatialite. "
                                           "Then click Recheck map data here; restarting RustyRig is unnecessary.");
   gtk_label_set_line_wrap(GTK_LABEL(instructions), TRUE);
   gtk_label_set_xalign(GTK_LABEL(instructions), 0);
   gtk_widget_set_margin_start(instructions, 12);
   gtk_widget_set_margin_end(instructions, 12);
   gtk_widget_set_margin_top(instructions, 10);
   gtk_widget_set_margin_bottom(instructions, 10);
   gtk_box_pack_start(GTK_BOX(body), instructions, TRUE, TRUE, 0);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
      gtk_clipboard_set_text(clipboard, "sudo /usr/lib/rustyrig/mapdata-fetch 110 50", -1);
      gtk_clipboard_store(clipboard);
   }
   gtk_widget_destroy(dialog);
}
void rr_gtk_map_init(void) {
   MapView *v = &map_view;
   if (v->initialized) {
      return;
   }
   v->initialized = TRUE;
   v->enabled[0] = v->enabled[1] = v->grid = TRUE;
   v->aprs_positions = TRUE;
   v->aprs_trails = TRUE;
   v->sdr_receivers = TRUE;
   v->modem_decodes = TRUE;
   v->legend_visible = FALSE;
   v->legend_corner = 1;
   v->label_scale = 1.;
   char *label_setting = rrclient_database_setting_get(MAP_LABEL_SIZE_KEY);
   if (label_setting) {
      char *end = NULL;
      long percent = strtol(label_setting, &end, 10);
      if (end != label_setting && !*end && percent >= MAP_LABEL_MIN && percent <= MAP_LABEL_MAX)
         v->label_scale = percent / 100.;
      g_free(label_setting);
   }
   char *legend_settings = rrclient_database_setting_get(MAP_LEGEND_SETTINGS_KEY);
   if (legend_settings) {
      unsigned shown = 0, corner = 1;
      if (sscanf(legend_settings, "%u %u", &shown, &corner) == 2 && corner < 4) {
         v->legend_visible = shown != 0;
         v->legend_corner = corner;
      }
      g_free(legend_settings);
   }
   v->decodes_visible = TRUE;
   v->decodes_width = 295;
   v->receiver_sources_mask = rr_sdr_sources_load();
   v->hide_unlocated = TRUE;
   v->zoom = 1.;
   map_user_markers_load();
   rr_map_store_open(&v->store, NULL);
   if (v->store.spots) {
      retention_schedule(NULL);
      v->retention_tick = g_timeout_add_seconds(3600, retention_schedule, NULL);
   }
   open_dataset(v, 0);
   open_dataset(v, 1);
   v->token = event_on_message_domain_token(RR_LOCAL_MODEM_DECODE, decoded, NULL, "gtk");
   v->receiver_token = event_on_message_domain_token("client.ui.receiver.snapshot", map_receiver_snapshot, NULL, "gtk");
   v->receiver_catalog_token = event_on_message_domain_token("client.receiver-directory.changed", map_receiver_catalog_changed, NULL, "gtk");
   v->receiver_sources_token = event_on_message_domain_token("client.receiver.sources.changed", map_receiver_sources_changed, NULL, "gtk");
   v->receiver_refresh = g_timeout_add_seconds(120, map_receiver_refresh, NULL);
   /* Connection state changes are not necessarily directory catalog changes. */
   v->receiver_status_tick = g_timeout_add_seconds(1, map_receiver_status_tick, NULL);
   map_receiver_request();
   v->locator_token = event_on_binary_domain_token(RRCLIENT_LOCATOR_SNAPSHOT_EVENT, map_locator_snapshot, NULL, "gtk");
   v->locator_tick = g_timeout_add_seconds(15, map_locator_request, NULL);
   v->aging_tick = g_timeout_add_seconds(60, age_redraw, NULL);
   map_station_reload(v);
}
static void map_page_destroyed(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   if (map_view.decode_refresh_source) {
      g_source_remove(map_view.decode_refresh_source);
      map_view.decode_refresh_source = 0;
   }
   map_view.page = NULL;
   map_view.canvas = NULL;
   map_view.decodes_view = NULL;
   map_view.decodes_paned = NULL;
   map_view.decodes_panel = NULL;
   map_view.decodes_toggle = NULL;
   map_view.decodes_positioned = FALSE;
   map_view.dataset_notice = NULL;
   map_view.dataset_label = NULL;
   map_view.dragging = FALSE;
}
/* A locator is an area. Show a nearby populated place and only confirmed
 * enclosing administrative divisions, never claim a precise city fix. */
static void map_lookup_grid_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   extern GtkWidget *main_window;
   GtkWidget *dlg =
      gtk_dialog_new_with_buttons("Look up Maidenhead grid", GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL,
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CLOSE, "_Look up", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 8);
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "e.g. FN31pr");
   char *grid = rrclient_database_setting_get("station.gridsquare");
   if (grid) {
      gtk_entry_set_text(GTK_ENTRY(entry), grid);
   }
   g_free(grid);
   GtkWidget *result = gtk_label_new("Enter a 2, 4, 6, or 8-character grid square, then press Look up.");
   rr_gtk_status_watch(result,"gtk.map.grid-lookup",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(result), 0);
   gtk_label_set_line_wrap(GTK_LABEL(result), TRUE);
   gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 8);
   gtk_box_pack_start(GTK_BOX(box), result, FALSE, FALSE, 8);
   gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
   gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
   gtk_widget_show_all(dlg);
   while (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      const char *grid = gtk_entry_get_text(GTK_ENTRY(entry));
      rr_map_bounds_t bounds;
      if (!rr_map_grid_bounds(grid, &bounds)) {
         gtk_label_set_text(GTK_LABEL(result), "Enter a valid 2, 4, 6, or 8-character Maidenhead grid.");
         continue;
      }
      /* A valid grid does not require either optional Natural Earth dataset.
       * Offline place lookup is supplemental, never a marker prerequisite. */
      rr_map_grid_place_t place = {0};
      (void)rr_map_grid_place_lookup(grid, &place);
      char distance[48] = "";
      if (place.place[0]) {
         g_snprintf(distance, sizeof(distance), " (%.0f km)", place.place_distance_km);
      }
      char *details = g_strdup_printf("Nearest mapped place: %s%s\nState/province: %s\nCountry: %s\n"
                                      "(Grid location and place distance are approximate.)",
                                      place.place[0] ? place.place : "Unavailable", distance, place.region[0] ? place.region : "Uncertain",
                                      place.country[0] ? place.country : "Uncertain");
      gtk_label_set_text(GTK_LABEL(result), details);
      g_free(details);
      rr_map_bounds_t center;
      if (map_user_marker_add(gtk_entry_get_text(GTK_ENTRY(entry)), &center)) {
         char *summary = g_strdup_printf("%s\nMarker saved: %s at %.6f°, %.6f° (grid center).", gtk_label_get_text(GTK_LABEL(result)),
                                         gtk_entry_get_text(GTK_ENTRY(entry)), center.lat, center.lon);
         gtk_label_set_text(GTK_LABEL(result), summary);
         g_free(summary);
      } else {
         char *summary = g_strdup_printf("%s\nUnable to save marker. Check grid format or marker limit.", gtk_label_get_text(GTK_LABEL(result)));
         gtk_label_set_text(GTK_LABEL(result), summary);
         g_free(summary);
      }
   }
   gtk_widget_destroy(dlg);
}
static void map_legend_save(MapView *v) {
   char data[24];
   g_snprintf(data, sizeof(data), "%u %u", v->legend_visible ? 1u : 0u, v->legend_corner);
   (void)rrclient_database_setting_set(MAP_LEGEND_SETTINGS_KEY, data);
}
static void map_legend_toggled(GtkToggleButton *toggle, gpointer user) {
   MapView *v = user;
   v->legend_visible = gtk_toggle_button_get_active(toggle);
   map_legend_save(v);
   if (v->canvas) {
      gtk_widget_queue_draw(v->canvas);
   }
}
static void map_legend_corner_changed(GtkComboBox *combo, gpointer user) {
   MapView *v = user;
   gint corner = gtk_combo_box_get_active(combo);
   if (corner < 0 || corner > 3) {
      return;
   }
   v->legend_corner = (guint)corner;
   map_legend_save(v);
   if (v->canvas) {
      gtk_widget_queue_draw(v->canvas);
   }
}

/* Preserve the visible feed width across hide/show and map page recreation. */
static void map_decodes_splitter_positioned(GObject *object, GParamSpec *pspec, gpointer user) {
   (void)pspec;
   MapView *v = user;
   if (!v->decodes_positioned || !v->decodes_visible) {
      return;
   }
   gint width = gtk_widget_get_allocated_width(GTK_WIDGET(object));
   gint panel = width - gtk_paned_get_position(GTK_PANED(object));
   if (width > 100 && panel >= 120) {
      v->decodes_width = panel;
   }
}
static void map_decodes_splitter_allocate(GtkWidget *widget, GdkRectangle *allocation, gpointer user) {
   MapView *v = user;
   if (v->decodes_positioned || !v->decodes_visible || allocation->width < 150) {
      return;
   }
   v->decodes_positioned = TRUE;
   gtk_paned_set_position(GTK_PANED(widget), MAX(1, allocation->width - MIN(v->decodes_width, allocation->width - 1)));
}
static void map_decodes_set_visible(MapView *v, gboolean visible) {
   v->decodes_visible = visible;
   if (v->decodes_panel) {
      if (visible) {
         gtk_widget_show(v->decodes_panel);
         v->decodes_positioned = FALSE;
         /* Restore the previous width after the pane has been allocated. */
         gtk_widget_queue_resize(v->decodes_paned);
      } else {
         gtk_widget_hide(v->decodes_panel);
      }
   }
   if (v->decodes_toggle) {
      gtk_button_set_label(GTK_BUTTON(v->decodes_toggle), visible ? "Hide Decodes" : "Show Decodes");
   }
}
static void map_decodes_toggle_clicked(GtkButton *button, gpointer user) {
   (void)button;
   MapView *v = user;
   map_decodes_set_visible(v, !v->decodes_visible);
}
void rr_gtk_map_show(void) {
   MapView *v = &map_view;
   rr_gtk_map_init();
   extern GtkWidget *main_notebook;
   if (!GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   if (v->page) {
      int index = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), v->page);
      if (index >= 0) {
         gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), index);
         return;
      }
      /* The main notebook was recreated; never reuse a page belonging to it. */
      v->page = NULL;
      v->canvas = NULL;
   }
   v->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   v->dataset_notice = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   v->dataset_label = gtk_label_new(NULL);
   gtk_label_set_xalign(GTK_LABEL(v->dataset_label), 0);
   gtk_label_set_line_wrap(GTK_LABEL(v->dataset_label), TRUE);
   gtk_widget_set_hexpand(v->dataset_label, TRUE);
   gtk_box_pack_start(GTK_BOX(v->dataset_notice), v->dataset_label, TRUE, TRUE, 4);
   GtkWidget *install = gtk_button_new_with_label("Install/Repair maps");
   gtk_widget_set_tooltip_text(install, "Download both Natural Earth scales system-wide or to your home directory");
   g_signal_connect(install, "clicked", G_CALLBACK(map_dataset_install_clicked), NULL);
   gtk_box_pack_end(GTK_BOX(v->dataset_notice), install, FALSE, FALSE, 2);
   GtkWidget *help = gtk_button_new_with_label("How to fix");
   g_signal_connect(help, "clicked", G_CALLBACK(map_dataset_help), NULL);
   gtk_box_pack_end(GTK_BOX(v->dataset_notice), help, FALSE, FALSE, 2);
   GtkWidget *retry = gtk_button_new_with_label("Recheck map data");
   g_signal_connect(retry, "clicked", G_CALLBACK(map_dataset_recheck), NULL);
   gtk_box_pack_end(GTK_BOX(v->dataset_notice), retry, FALSE, FALSE, 2);
   gtk_box_pack_start(GTK_BOX(v->page), v->dataset_notice, FALSE, FALSE, 2);
   g_object_set_data(G_OBJECT(v->page), "rr-tab-hidden", GINT_TO_POINTER(1));
   g_object_set_data(G_OBJECT(v->page), "rr-main-zoom", GINT_TO_POINTER(1));
   g_signal_connect(v->page, "destroy", G_CALLBACK(map_page_destroyed), NULL);
   GtkWidget *options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   gtk_container_set_border_width(GTK_CONTAINER(options), 3);
   GtkWidget *lookup = gtk_button_new_with_label("Place Marker");
   gtk_widget_set_tooltip_text(lookup, "Drop a persistent marker at the Maidenhead grid center and view nearby place details");
   g_signal_connect(lookup, "clicked", G_CALLBACK(map_lookup_grid_clicked), NULL);
   gtk_box_pack_start(GTK_BOX(options), lookup, FALSE, FALSE, 1);
   GtkWidget *history = gtk_button_new_with_label("History");
   gtk_widget_set_tooltip_text(history, "Configure retention of session-only APRS and decoder history");
   g_signal_connect(history, "clicked", G_CALLBACK(map_history_clicked), NULL);
   gtk_box_pack_start(GTK_BOX(options), history, FALSE, FALSE, 1);
   GtkWidget *install_options = gtk_button_new_with_label("Map Data");
   g_signal_connect(install_options, "clicked", G_CALLBACK(map_dataset_install_clicked), NULL);
   gtk_box_pack_start(GTK_BOX(options), install_options, FALSE, FALSE, 1);
   /* Compact center-anchored zoom buttons; wheel zoom remains pointer-anchored. */
   GtkWidget *zoom_out = gtk_button_new_with_label("−");
   gtk_widget_set_tooltip_text(zoom_out, "Zoom out");
   g_signal_connect(zoom_out, "clicked", G_CALLBACK(map_zoom_button_clicked), v);
   gtk_box_pack_start(GTK_BOX(options), zoom_out, FALSE, FALSE, 0);
   GtkWidget *zoom_in = gtk_button_new_with_label("+");
   g_object_set_data(G_OBJECT(zoom_in), "map-zoom-in", GINT_TO_POINTER(1));
   gtk_widget_set_tooltip_text(zoom_in, "Zoom in");
   g_signal_connect(zoom_in, "clicked", G_CALLBACK(map_zoom_button_clicked), v);
   gtk_box_pack_start(GTK_BOX(options), zoom_in, FALSE, FALSE, 0);

   GtkWidget *filters_button = gtk_menu_button_new();
   GtkWidget *filters_label = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   GtkWidget *filters_gear = gtk_image_new_from_icon_name("emblem-system-symbolic", GTK_ICON_SIZE_BUTTON);
   GtkWidget *filters_text = gtk_label_new("Layers & Filters");
   gtk_box_pack_start(GTK_BOX(filters_label), filters_gear, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(filters_label), filters_text, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(filters_button), filters_label);
   gtk_widget_show_all(filters_label);
   gtk_widget_set_tooltip_text(filters_button, "Show and hide map layers, receiver overlays and decode filters");
   GtkWidget *filters_popover = gtk_popover_new(filters_button);
   GtkWidget *filters_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_container_set_border_width(GTK_CONTAINER(filters_box), 10);
   const char *labels[] = {"110m basemap", "50m detail", "Maidenhead grid"};
   for (unsigned i = 0; i < 3; i++) {
      GtkWidget *cb = gtk_check_button_new_with_label(labels[i]);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), i < 2 ? v->enabled[i] : v->grid);
      g_signal_connect(cb, "toggled", G_CALLBACK(toggled), GUINT_TO_POINTER(i));
      gtk_box_pack_start(GTK_BOX(filters_box), cb, FALSE, FALSE, 0);
   }
   GtkWidget *font_label = gtk_label_new("Map label size");
   gtk_widget_set_halign(font_label, GTK_ALIGN_START);
   gtk_box_pack_start(GTK_BOX(filters_box), font_label, FALSE, FALSE, 0);
   GtkWidget *font_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, MAP_LABEL_MIN, MAP_LABEL_MAX, 5);
   gtk_scale_set_digits(GTK_SCALE(font_slider), 0);
   gtk_scale_set_value_pos(GTK_SCALE(font_slider), GTK_POS_RIGHT);
   gtk_range_set_value(GTK_RANGE(font_slider), round(v->label_scale * 100.));
   gtk_widget_set_size_request(font_slider, 220, -1);
   gtk_widget_set_tooltip_text(font_slider, "Scale all map labels without changing geographic zoom (75–250%). Saved per client.");
   g_signal_connect(font_slider, "value-changed", G_CALLBACK(map_label_size_changed), v);
   gtk_box_pack_start(GTK_BOX(filters_box), font_slider, FALSE, FALSE, 0);
   GtkWidget *divider1 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
   gtk_box_pack_start(GTK_BOX(filters_box), divider1, FALSE, FALSE, 3);
   GtkWidget *aprs = gtk_check_button_new_with_label("APRS positions");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(aprs), v->aprs_positions);
   gtk_widget_set_tooltip_text(aprs, "Plot APRS packet coordinates as stars colored by RF band");
   g_signal_connect(aprs, "toggled", G_CALLBACK(aprs_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), aprs, FALSE, FALSE, 0);
   GtkWidget *modem = gtk_check_button_new_with_label("Modem Decodes");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(modem), v->modem_decodes);
   gtk_widget_set_tooltip_text(modem, "Show decoded modem station markers; APRS positions have their own toggle");
   g_signal_connect(modem, "toggled", G_CALLBACK(map_modem_decodes_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), modem, FALSE, FALSE, 0);
   GtkWidget *sdr = gtk_check_button_new_with_label("SDR receivers");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sdr), v->sdr_receivers);
   gtk_widget_set_tooltip_text(sdr, "Show SDR receivers at approximate Maidenhead grid centers");
   g_signal_connect(sdr, "toggled", G_CALLBACK(map_receiver_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), sdr, FALSE, FALSE, 0);
   GtkWidget *trails = gtk_check_button_new_with_label("APRS trails");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(trails), v->aprs_trails);
   gtk_widget_set_tooltip_text(trails, "Connect recent APRS positions from the same station");
   g_signal_connect(trails, "toggled", G_CALLBACK(aprs_trails_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), trails, FALSE, FALSE, 0);
   GtkWidget *divider2 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
   gtk_box_pack_start(GTK_BOX(filters_box), divider2, FALSE, FALSE, 3);
   GtkWidget *cq = gtk_check_button_new_with_label("CQ Only");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cq), v->cq_only);
   gtk_widget_set_tooltip_text(cq, "Filter both map markers and recent decodes to CQ calls");
   g_signal_connect(cq, "toggled", G_CALLBACK(cq_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), cq, FALSE, FALSE, 0);
   GtkWidget *hide = gtk_check_button_new_with_label("Hide unlocated");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(hide), v->hide_unlocated);
   gtk_widget_set_tooltip_text(hide, "Hide decodes without an explicit grid or APRS position");
   g_signal_connect(hide, "toggled", G_CALLBACK(hide_unlocated_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), hide, FALSE, FALSE, 0);
   GtkWidget *log = gtk_check_button_new_with_label("Log all decodes");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(log), rr_map_log_all_decodes(&v->store));
   gtk_widget_set_tooltip_text(log, "Full decode log for this session only (not persisted)");
   g_signal_connect(log, "toggled", G_CALLBACK(log_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(filters_box), log, FALSE, FALSE, 0);
   GtkWidget *legend_divider = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
   gtk_box_pack_start(GTK_BOX(filters_box), legend_divider, FALSE, FALSE, 3);
   GtkWidget *legend_toggle = gtk_check_button_new_with_label("Show map legend");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(legend_toggle), v->legend_visible);
   gtk_widget_set_tooltip_text(legend_toggle, "Draw the RF-band color and decode-shape legend over the map");
   g_signal_connect(legend_toggle, "toggled", G_CALLBACK(map_legend_toggled), v);
   gtk_box_pack_start(GTK_BOX(filters_box), legend_toggle, FALSE, FALSE, 0);
   GtkWidget *corner_label = gtk_label_new("Legend corner");
   gtk_label_set_xalign(GTK_LABEL(corner_label), 0.);
   gtk_box_pack_start(GTK_BOX(filters_box), corner_label, FALSE, FALSE, 0);
   GtkWidget *corner = gtk_combo_box_text_new();
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(corner), "Top left");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(corner), "Top right");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(corner), "Bottom left");
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(corner), "Bottom right");
   gtk_combo_box_set_active(GTK_COMBO_BOX(corner), (gint)v->legend_corner);
   g_signal_connect(corner, "changed", G_CALLBACK(map_legend_corner_changed), v);
   gtk_box_pack_start(GTK_BOX(filters_box), corner, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(filters_popover), filters_box);
   gtk_widget_show_all(filters_box);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(filters_button), filters_popover);
   gtk_box_pack_end(GTK_BOX(options), filters_button, FALSE, FALSE, 1);
   v->decodes_toggle = gtk_button_new_with_label(v->decodes_visible ? "Hide Decodes" : "Show Decodes");
   gtk_widget_set_tooltip_text(v->decodes_toggle, "Show or hide the resizable recent-decodes sidebar");
   g_signal_connect(v->decodes_toggle, "clicked", G_CALLBACK(map_decodes_toggle_clicked), v);
   gtk_box_pack_end(GTK_BOX(options), v->decodes_toggle, FALSE, FALSE, 1);
   /* The map has its own action row; don't let its natural width force
    * a half-width client window wider than the desktop layout permits. */
   GtkWidget *options_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(options_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(options_scroll), 1);
   gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(options_scroll), FALSE);
   gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(options_scroll), TRUE);
   gtk_widget_set_hexpand(options_scroll, TRUE);
   gtk_container_add(GTK_CONTAINER(options_scroll), options);
   gtk_box_pack_start(GTK_BOX(v->page), options_scroll, FALSE, FALSE, 0);
   v->canvas = gtk_drawing_area_new();
   gtk_widget_set_hexpand(v->canvas, TRUE);
   gtk_widget_set_vexpand(v->canvas, TRUE);
   gtk_widget_set_size_request(v->canvas, 1, 1);
   gtk_widget_add_events(v->canvas, GDK_SCROLL_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
   g_signal_connect(v->canvas, "draw", G_CALLBACK(draw), NULL);
   g_signal_connect(v->canvas, "style-updated", G_CALLBACK(map_theme_changed), NULL);
   GtkSettings *map_settings = gtk_widget_get_settings(v->canvas);
   if (map_settings) {
      g_signal_connect_object(map_settings, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(map_settings_changed), v->canvas, 0);
   }
   g_signal_connect(v->canvas, "scroll-event", G_CALLBACK(scroll_event), NULL);
   gtk_widget_set_has_tooltip(v->canvas, TRUE);
   g_signal_connect(v->canvas, "query-tooltip", G_CALLBACK(map_user_marker_tooltip), NULL);
   g_signal_connect(v->canvas, "button-press-event", G_CALLBACK(map_user_marker_context), NULL);
   g_signal_connect(v->canvas, "button-press-event", G_CALLBACK(map_receiver_context), NULL);
   g_signal_connect(v->canvas, "button-press-event", G_CALLBACK(press), NULL);
   g_signal_connect(v->canvas, "button-press-event", G_CALLBACK(map_spot_details), NULL);
   g_signal_connect(v->canvas, "button-release-event", G_CALLBACK(release), NULL);
   g_signal_connect(v->canvas, "motion-notify-event", G_CALLBACK(motion), NULL);
   v->decodes_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
   v->decodes_positioned = FALSE;
   gtk_widget_set_hexpand(v->decodes_paned, TRUE);
   gtk_widget_set_vexpand(v->decodes_paned, TRUE);
   gtk_paned_pack1(GTK_PANED(v->decodes_paned), v->canvas, TRUE, FALSE);
   GtkWidget *feed = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
   v->decodes_panel = feed;
   gtk_widget_set_size_request(feed, 120, -1);
   GtkWidget *feed_title = gtk_label_new("Recent decodes · ● located  ○ unlocated");
   gtk_label_set_xalign(GTK_LABEL(feed_title), 0.);
   gtk_box_pack_start(GTK_BOX(feed), feed_title, FALSE, FALSE, 2);
   GtkWidget *feed_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(feed_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   v->decodes_view = gtk_text_view_new();
   gtk_text_view_set_editable(GTK_TEXT_VIEW(v->decodes_view), FALSE);
   gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(v->decodes_view), FALSE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v->decodes_view), GTK_WRAP_WORD_CHAR);
   gtk_text_view_set_monospace(GTK_TEXT_VIEW(v->decodes_view), TRUE);
   gtk_widget_set_tooltip_text(v->decodes_view, "Last 80 decodes matching the selected CQ and location filters. "
                                                "Age is in minutes; SNR is only shown when measured by the decoder.");
   gtk_container_add(GTK_CONTAINER(feed_scroll), v->decodes_view);
   gtk_box_pack_start(GTK_BOX(feed), feed_scroll, TRUE, TRUE, 0);
   gtk_paned_pack2(GTK_PANED(v->decodes_paned), feed, FALSE, FALSE);
   g_signal_connect(v->decodes_paned, "size-allocate", G_CALLBACK(map_decodes_splitter_allocate), v);
   g_signal_connect(v->decodes_paned, "notify::position", G_CALLBACK(map_decodes_splitter_positioned), v);
   gtk_box_pack_start(GTK_BOX(v->page), v->decodes_paned, TRUE, TRUE, 0);
   g_signal_connect(v->page, "map", G_CALLBACK(map_decode_page_mapped), v);
   map_decodes_refresh(v);
   v->decode_dirty = FALSE;
   GtkWidget *label = gtk_label_new("Map");
   gtk_notebook_append_page(GTK_NOTEBOOK(main_notebook), v->page, label);
   gtk_widget_set_no_show_all(label, TRUE);
   gtk_widget_hide(label);
   gtk_widget_show_all(v->page);
   if (!v->decodes_visible) {
      gtk_widget_hide(v->decodes_panel);
   }
   map_dataset_status_refresh(v);
   gtk_widget_hide(label);
   gtk_notebook_set_current_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), v->page));
}
void rr_gtk_map_shutdown(void) {
   MapView *v = &map_view;
   if (v->label_size_save_source) {
      g_source_remove(v->label_size_save_source);
      map_label_size_save(v);
   }
   if (v->token) {
      event_off_token(v->token);
   }
   if (v->decode_refresh_source) {
      g_source_remove(v->decode_refresh_source);
   }
   if (v->aging_tick) {
      g_source_remove(v->aging_tick);
   }
   if (v->retention_tick) {
      g_source_remove(v->retention_tick);
   }
   if (v->locator_tick) {
      g_source_remove(v->locator_tick);
   }
   if (v->locator_token) {
      event_off_token(v->locator_token);
   }
   if (v->receiver_token) {
      event_off_token(v->receiver_token);
   }
   if (v->receiver_sources_token) {
      event_off_token(v->receiver_sources_token);
   }
   if (v->receiver_catalog_token) {
      event_off_token(v->receiver_catalog_token);
   }
   if (v->receiver_refresh) {
      g_source_remove(v->receiver_refresh);
   }
   if (v->receiver_status_tick) {
      g_source_remove(v->receiver_status_tick);
   }
   g_free(v->receivers);
   if (v->page) {
      gtk_widget_destroy(v->page);
   }
   for (unsigned i = 0; i < 2; i++) {
      if (v->data[i]) {
         sqlite3_close(v->data[i]);
      }
   }
   rr_map_store_close(&v->store);
   g_clear_pointer(&v->user_markers, g_ptr_array_unref);
   memset(v, 0, sizeof(*v));
}
