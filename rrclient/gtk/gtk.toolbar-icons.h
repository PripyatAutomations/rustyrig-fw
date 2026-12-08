// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_TOOLBAR_ICONS_H
#define RR_GTK_TOOLBAR_ICONS_H
#include <gtk/gtk.h>
#include <string.h>
typedef struct {
   const char *name, *svg;
} rr_icon_asset;
static const rr_icon_asset rr_icon_assets[] = {
   {"connect",
    "<path d=\"M9 15l6-6M8 17l-1 1a4 4 0 0 1-6-6l5-5a4 4 0 0 1 6 0M12 17a4 4 0 0 0 6 0l5-5a4 4 0 0 0-6-6l-1 1\" transform=\"translate(1 1) scale(.91)\"/>"},
   {"globe", "<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M3 12h18M12 3c-3 3-4.5 6-4.5 9s1.5 6 4.5 9M12 3c3 3 4.5 6 4.5 9s-1.5 6-4.5 9M5 7h14M5 17h14\"/>"},
   {"key", "<rect x=\"3\" y=\"10\" width=\"13\" height=\"11\" rx=\"2\"/><path d=\"M6 10V7a4 4 0 0 1 8 0v3M9.5 15v2\"/>"},
   {"network",
    "<circle cx=\"12\" cy=\"4\" r=\"2\"/><circle cx=\"4\" cy=\"19\" r=\"2\"/><circle cx=\"20\" cy=\"19\" r=\"2\"/><path d=\"M12 6v6M12 12l-8 5M12 12l8 5\"/>"},
   {"chevron-down", "<path d=\"m5 9 7 7 7-7\"/>"},
   {"zoom-in", "<circle cx=\"10\" cy=\"10\" r=\"7\"/><path d=\"m15 15 6 6M10 6v8M6 10h8\"/>"},
   {"zoom-out", "<circle cx=\"10\" cy=\"10\" r=\"7\"/><path d=\"m15 15 6 6M6 10h8\"/>"},
   {"save", "<path d=\"M4 3h14l3 3v15H3V3zM7 3v7h10V3M7 21v-8h10v8M14 3v5\"/>"},
   {"refresh", "<path d=\"M20 8a8 8 0 1 0 1 6M20 3v6h-6\"/>"},
   {"database", "<ellipse cx=\"12\" cy=\"5\" rx=\"9\" ry=\"3\"/><path d=\"M3 5v14c0 4 18 4 18 0V5M3 12c0 4 18 4 18 0\"/>"},
   {"backup", "<rect x=\"3\" y=\"4\" width=\"18\" height=\"17\" rx=\"2\"/><path d=\"M12 7v9m-4-4 4 4 4-4M7 19h10\"/>"},
   {"open", "<path d=\"M3 7V4h7l2 3h9v12H3zM3 19l4-9h15l-4 9z\"/>"},
   {"list", "<path d=\"M9 5h12M9 12h12M9 19h12M4 5h1M4 12h1M4 19h1\"/>"},
   /* Channel memory bank: numbered presets with frequency rows. */
   {"channels",
    "<rect x=\"2\" y=\"3\" width=\"20\" height=\"18\" rx=\"2\"/><path d=\"M9 3v18M12 8h7M12 12h5M12 17h7\"/>"
    "<path d=\"M4.5 8h2M4.5 12h2M4.5 17h2\"/>"},
   {"radio",
    "<path d=\"M3 13v-1a9 9 0 0 1 18 0v1M3 13h2a2 2 0 0 1 2 2v3a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2v-3a2 2 0 0 1 1-2M21 13h-2a2 2 0 0 0-2 2v3a2 2 0 0 0 2 2h1a2 2 0 "
    "0 0 2-2v-3a2 2 0 0 0-1-2\"/><rect x=\"10\" y=\"15\" width=\"4\" height=\"7\" rx=\"1\"/><path d=\"M12 15V7M9 10l3-3 3 3M9 5a5 5 0 0 1 6 0\"/>"},
   {"directory", "<circle cx=\"8\" cy=\"14\" r=\"5\"/><path d=\"m12 18 4 4M12 6a8 8 0 0 1 7 7M13 2a12 12 0 0 1 10 10\"/>"},
   {"panels", "<rect x=\"3\" y=\"3\" width=\"7\" height=\"7\" rx=\"1\"/><rect x=\"14\" y=\"3\" width=\"7\" height=\"7\" rx=\"1\"/><rect x=\"3\" y=\"14\" "
              "width=\"7\" height=\"7\" rx=\"1\"/><rect x=\"14\" y=\"14\" width=\"7\" height=\"7\" rx=\"1\"/>"},
   {"settings", "<path d=\"M3 5h3m5 0h10M3 12h11m5 0h2M3 19h5m5 0h8\"/><circle cx=\"8.5\" cy=\"5\" r=\"2.5\"/><circle cx=\"16.5\" cy=\"12\" r=\"2.5\"/><circle "
                "cx=\"10.5\" cy=\"19\" r=\"2.5\"/>"},
   {"favorites", "<path d=\"M4 22V3c7-5 9 5 16 0v12c-7 5-9-5-16 0\"/>"},
   {"notifications", "<path d=\"M4 17h16l-2-4V9a6 6 0 0 0-12 0v4zM10 21h4\"/>"},
   {"pending", "<path fill=\"black\" stroke=\"none\" d=\"M3 18h18l-2-5V9a7 7 0 0 0-14 0v4zM9 20h6a3 3 0 0 1-6 0\"/>"},
   {"explorer", "<path d=\"M2 12h5l3-9 4 18 3-9h5\"/>"},
   {"fullscreen", "<path d=\"M3 9V3h6M15 3h6v6M21 15v6h-6M9 21H3v-6M3 3l6 6m12-6-6 6m6 12-6-6M3 21l6-6\"/>"},
   {"help", "<path d=\"M12 5C9 2 5 2 2 3v16c4-1 7 0 10 2 3-2 6-3 10-2V3c-3-1-7-1-10 2v16\"/>"},
   {"disconnect", "<path d=\"M8 2v6m8-6v6M5 8h14v3a7 7 0 0 1-7 7v4M5 11a7 7 0 0 0 7 7\"/>"},
   {"recordings", "<circle cx=\"12\" cy=\"12\" r=\"9\"/><circle cx=\"12\" cy=\"12\" r=\"4.5\" fill=\"black\"/>"},
   /* A big eight-legged spider beneath a descending sneaker. */
   {"script-debugger",
    "<g stroke-width=\"1.35\">"
    "<path d=\"M3 1.5h6v2l6 1.5q5-.1 6 2.5V9H3zM3 7h17M11 3.9l-1.5 1m4-0.4-1.5 1\"/>"
    "<path d=\"M9 13 5 11.5 2 13M8 15.5 4 14.5 1.5 17M7.5 18 4 18.5 2 21M9 20 6 21.5 5.5 23"
    "M15 13 19 11.5 22 13M16 15.5 20 14.5 22.5 17M16.5 18 20 18.5 22 21M15 20 18 21.5 18.5 23\"/>"
    "<ellipse cx=\"12\" cy=\"18\" rx=\"4.6\" ry=\"4.4\"/><ellipse cx=\"12\" cy=\"12.9\" rx=\"3.1\" ry=\"2.7\"/>"
    "<circle cx=\"10.8\" cy=\"12.5\" r=\".55\" fill=\"black\" stroke=\"none\"/>"
    "<circle cx=\"13.2\" cy=\"12.5\" r=\".55\" fill=\"black\" stroke=\"none\"/>"
    "<path d=\"M11.4 14q.6-.7 1.2 0\"/></g>"},
   /* Recorded actions (List Checks). */
   {"macro-recorder", "<path d=\"M11 6h10M11 12h10M11 18h10M3 6l2 2 4-4M3 12l2 2 4-4M3 18l2 2 4-4\"/>"},
   {"scripts", "<path d=\"M8 5l-6 7 6 7m8-14 6 7-6 7M14 3l-4 18\"/>"},
   {"routing", "<rect x=\"2\" y=\"9\" width=\"6\" height=\"6\" rx=\"1\"/><rect x=\"16\" y=\"2\" width=\"6\" height=\"7\" rx=\"1\"/><rect x=\"16\" y=\"15\" "
               "width=\"6\" height=\"7\" rx=\"1\"/><path d=\"M8 12h3q2 0 2-3V8q0-2 3-2M8 12h3q2 0 2 3v2q0 2 3 2\"/><path fill=\"black\" stroke=\"none\" "
               "d=\"M18 4v3l3-1.5zM18 17v3l3-1.5z\"/>"},
   {"admin", "<path d=\"M12 2l9 4v6c0 5-5 8-9 10-4-2-9-5-9-10V6zM8 12l3 3 5-6\"/>"},
   {"volume", "<path d=\"M3 9h4l5-5v16l-5-5H3zM16 8a6 6 0 0 1 0 8m3-11a10 10 0 0 1 0 14\"/>"},
   {"minimize", "<path d=\"M5 18h14\"/>"},
   {"close", "<path d=\"M5 5l14 14M19 5L5 19\"/>"},
   {"rollup", "<path d=\"M5 15l7-7 7 7\"/>"},
   {"rolldown", "<path d=\"M5 9l7 7 7-7\"/>"},
   {"menu", "<circle cx=\"5\" cy=\"12\" r=\"1.5\" fill=\"black\"/><circle cx=\"12\" cy=\"12\" r=\"1.5\" fill=\"black\"/><circle cx=\"19\" cy=\"12\" r=\"1.5\" "
            "fill=\"black\"/>"},
};
/* Render SVG alpha in the current theme foreground, including state changes. */
static gboolean rr_icon_draw(GtkWidget *w, cairo_t *cr, gpointer data) {
   (void)data;
   const char *name = g_object_get_data(G_OBJECT(w), "rr-icon-name"), *body = NULL;
   if (!name) {
      return FALSE;
   }
   for (guint i = 0; i < G_N_ELEMENTS(rr_icon_assets); i++) {
      if (!strcmp(name, rr_icon_assets[i].name)) {
         body = rr_icon_assets[i].svg;
         break;
      }
   }
   /* Use a bundled generic glyph if a caller supplies an unknown asset. */
   if (!body) {
      body = "<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v6M12 17v.5\"/>";
   }
   int width = gtk_widget_get_allocated_width(w), height = gtk_widget_get_allocated_height(w);
   int size = MIN(width, height), scale = MAX(1, gtk_widget_get_scale_factor(w));
   if (size < 1) {
      return FALSE;
   }
   int pixels = MIN(size * scale, 512);
   char *svg = g_strdup_printf("<svg xmlns='http://www.w3.org/2000/svg' width='%d' height='%d' viewBox='0 0 24 24'><g fill='none' stroke='black' "
                               "stroke-width='1.9' stroke-linecap='round' stroke-linejoin='round'>%s</g></svg>",
                               pixels, pixels, body);
   GdkPixbufLoader *loader = gdk_pixbuf_loader_new_with_type("svg", NULL);
   if (loader) {
      gboolean ok = gdk_pixbuf_loader_write(loader, (const guchar *)svg, strlen(svg), NULL);
      gboolean closed = gdk_pixbuf_loader_close(loader, NULL);
      GdkPixbuf *pix = ok && closed ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
      if (pix) {
         GdkRGBA color;
         gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &color);
         cairo_save(cr);
         cairo_translate(cr, (width - size) / 2., (height - size) / 2.);
         cairo_scale(cr, (double)size / pixels, (double)size / pixels);
         gdk_cairo_set_source_pixbuf(cr, pix, 0, 0);
         cairo_pattern_t *mask = cairo_pattern_reference(cairo_get_source(cr));
         gdk_cairo_set_source_rgba(cr, &color);
         cairo_mask(cr, mask);
         cairo_pattern_destroy(mask);
         cairo_restore(cr);
      }
      g_object_unref(loader);
   }
   g_free(svg);
   return FALSE;
}
static inline GtkWidget *rr_icon_new(const char *name) {
   GtkWidget *w = gtk_drawing_area_new();
   gtk_widget_set_size_request(w, 20, 20);
   g_object_set_data_full(G_OBJECT(w), "rr-icon-name", g_strdup(name), g_free);
   g_signal_connect(w, "draw", G_CALLBACK(rr_icon_draw), NULL);
   return w;
}
static inline void rr_icon_set(GtkWidget *w, const char *name) {
   if (!w) {
      return;
   }
   g_object_set_data_full(G_OBJECT(w), "rr-icon-name", g_strdup(name), g_free);
   gtk_widget_queue_draw(w);
}
static inline GtkWidget *rr_icon_button(const char *name) {
   GtkWidget *button = gtk_button_new();
   GtkWidget *image = rr_icon_new(name);
   gtk_button_set_image(GTK_BUTTON(button), image);
   gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
   return button;
}
#endif
