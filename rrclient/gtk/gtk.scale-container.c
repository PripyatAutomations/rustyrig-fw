// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
/* Native-widget, per-panel zoom. Unlike a Cairo surface this keeps controls and their event windows interactive at every scale. */
#include <math.h>
#include <string.h>
#include "gtk.scale-container.h"
#include "gtk.core.h"

typedef struct {
   GtkWidget *content;
   GtkCssProvider *css;
   double scale;
} RRScaleContainer;

static void rr_scale_widget(GtkWidget *widget, double scale, GtkCssProvider *css) {
   /* Custom Cairo canvases maintain their own visual and pointer-coordinate transforms; scaling their size request again would apply zoom twice. */
   if (g_object_get_data(G_OBJECT(widget), "rr-scale-exempt")) {
      return;
   }
   /* Track the actual provider, not a boolean: a widget can be reparented to another floating panel with a different zoom. */
   GtkCssProvider *prior = g_object_get_data(G_OBJECT(widget), "rr-scale-styled");

   if (css && prior != css) {
      if (prior) {
         gtk_style_context_remove_provider(gtk_widget_get_style_context(widget), GTK_STYLE_PROVIDER(prior));
      }
      gtk_style_context_add_provider(gtk_widget_get_style_context(widget), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
      g_object_set_data_full(G_OBJECT(widget), "rr-scale-styled", g_object_ref(css), g_object_unref);
   }
   if (GTK_IS_CONTAINER(widget)) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(widget));

      for (GList *i = children; i; i = i->next) {
         rr_scale_widget(GTK_WIDGET(i->data), scale, css);
      }

      g_list_free(children);
   }
}

static void rr_scale_install(GtkWidget *widget, GtkWidget *wrapper);
static void rr_scale_child_added(GtkContainer *container, GtkWidget *child, gpointer user) {
   (void)container;
   GtkWidget *wrapper = GTK_WIDGET(user);
   RRScaleContainer *ctx = g_object_get_data(G_OBJECT(wrapper), "rr-scale-context");

   if (!ctx) {
      return;
   }

   if (ctx->scale != 1.0) {
      rr_scale_widget(child, ctx->scale, ctx->css);
      gtk_ui_zoom_widget_tree(child);
   }
   rr_scale_install(child, wrapper);
}

static void rr_scale_install(GtkWidget *widget, GtkWidget *wrapper) {
   if (!GTK_IS_CONTAINER(widget)) {
      return;
   }

   /* Use a weak object-bound signal connection so a reparented child cannot call into freed zoom state after its former panel closes. */
   if (g_object_get_data(G_OBJECT(widget), "rr-scale-observed") != wrapper) {
      g_object_set_data(G_OBJECT(widget), "rr-scale-observed", wrapper);
      g_signal_connect_object(widget, "add", G_CALLBACK(rr_scale_child_added), G_OBJECT(wrapper), 0);
   }
   GList *children = gtk_container_get_children(GTK_CONTAINER(widget));

   for (GList *i = children; i; i = i->next) {
      rr_scale_install(GTK_WIDGET(i->data), wrapper);
   }

   g_list_free(children);
}

static void rr_scale_dispose(gpointer data) {
   RRScaleContainer *ctx = data;
   g_clear_object(&ctx->css);
   g_free(ctx);
}

GtkWidget *rr_scale_container_new(GtkWidget *content) {
   g_return_val_if_fail(GTK_IS_WIDGET(content), NULL);
   GtkWidget *wrapper = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   RRScaleContainer *ctx = g_new0(RRScaleContainer, 1);
   ctx->content = content;
   ctx->scale = 1.0;
   g_object_set_data(G_OBJECT(wrapper), "rr-local-geometry-scale", &ctx->scale);
   ctx->css = gtk_css_provider_new();
   gtk_style_context_add_class(gtk_widget_get_style_context(wrapper), "rr-scale-container");
   gtk_style_context_add_provider(gtk_widget_get_style_context(wrapper), GTK_STYLE_PROVIDER(ctx->css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_set_data_full(G_OBJECT(wrapper), "rr-scale-context", ctx, rr_scale_dispose);
   gtk_box_pack_start(GTK_BOX(wrapper), content, TRUE, TRUE, 0);

   return wrapper;
}

void rr_scale_container_set_zoom(GtkWidget *wrapper, double scale) {
   RRScaleContainer *ctx = g_object_get_data(G_OBJECT(wrapper), "rr-scale-context");

   if (!ctx) {
      return;
   }
   ctx->scale = CLAMP(scale, .10, 3.0);
   char css[240];
   /* Use the inherited desktop font as our baseline. A hard-coded 13px
    * font made floating controls microscopic on HiDPI/4K displays and
    * cancelled the user's GTK font DPI and global UI zoom. em is relative
    * to the parent font; only the panel-local zoom changes that ratio. */
   g_snprintf(css, sizeof(css),
              ".rr-scale-container { font-size: %.3fem; } "
              ".rr-scale-container button, .rr-scale-container entry, "
              ".rr-scale-container combobox { min-height: %.2fem; padding: %.2fem; }",
              ctx->scale, 1.55, .31);
   gtk_css_provider_load_from_data(ctx->css, css, -1, NULL);
   rr_scale_widget(ctx->content, ctx->scale, ctx->css);
   gtk_ui_zoom_widget_tree(ctx->content);
   rr_scale_install(ctx->content, wrapper);
   gtk_widget_queue_resize(wrapper);
}
