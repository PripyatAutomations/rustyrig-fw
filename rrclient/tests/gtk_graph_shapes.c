// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <gtk/gtk.h>
#include <rrclient/gtk/gtk.graph.h>
#include <librustyui/gtk.patchbay.owner.h>
#include <librustyui/gtk.patchbay.wire-info.h>

static void check_shape(rr_gtk_graph_shape_t shape) {
   assert(rr_gtk_graph_shape_contains(shape, RR_GTK_GRAPH_NODE_W * .5, RR_GTK_GRAPH_NODE_H * .5));
   assert(!rr_gtk_graph_shape_contains(shape, -2, 20));
   assert(!rr_gtk_graph_shape_contains(shape, RR_GTK_GRAPH_NODE_W + 2, 20));
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 150);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_node_t node = {.x = 10, .y = 10, .title = "TEST", .shape = shape, .io = RR_GTK_GRAPH_IO_SOURCE};
   rr_gtk_graph_draw(cr, &node, 1, NULL, 0);
   rr_gtk_graph_draw_vertical(cr, &node, 1, NULL, 0);
   rr_gtk_graph_typed_port_draw(cr, 10, 20, RR_GTK_GRAPH_SIGNAL_BOOLEAN, FALSE);
   rr_gtk_graph_typed_port_draw(cr, 180, 20, RR_GTK_GRAPH_SIGNAL_NUMBER, TRUE);
   assert(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
}
static void check_hidden_nodes(void) {
   /* Hidden source and incident wire must not paint, visible sink must. */
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 440, 170);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_node_t nodes[2] = {{.x = 10, .y = 10, .title = "HIDDEN", .hidden = TRUE, .io = RR_GTK_GRAPH_IO_SOURCE},
                                   {.x = 250, .y = 10, .title = "VISIBLE", .io = RR_GTK_GRAPH_IO_SINK}};
   rr_gtk_graph_edge_t edge = {.from = 0, .to = 1, .kind = RR_GTK_GRAPH_NORMAL};
   rr_gtk_graph_draw(cr, nodes, 2, &edge, 1);
   assert(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
   cairo_surface_flush(surface);
   const unsigned char *pixels = cairo_image_surface_get_data(surface);
   int stride = cairo_image_surface_get_stride(surface);
   /* Only inspect alpha. Pixel (195,78) is on the horizontal hidden wire. */
   assert(pixels[30 * stride + 30 * 4 + 3] == 0);
   assert(pixels[78 * stride + 195 * 4 + 3] == 0);
   assert(pixels[30 * stride + 270 * 4 + 3] != 0);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
}
static unsigned cable_gap_pixels(cairo_surface_t *surface) {
   cairo_surface_flush(surface);
   unsigned count = 0;
   const unsigned char *pixels = cairo_image_surface_get_data(surface);
   const int stride = cairo_image_surface_get_stride(surface);
   for (int y = 60; y < 105; y++) {
      for (int x = 202; x < 246; x++) {
         if (pixels[y * stride + x * 4 + 3]) {
            count++;
         }
      }
   }
   return count;
}
/* A cable through another block must stay behind that block even when
 * highlighted. This guards against cables crossing the CW-notch readout. */
static void check_wire_face_occlusion(void) {
   rr_gtk_graph_node_t nodes[3] = {
      {.x = 10., .y = 20., .title = "SOURCE", .io = RR_GTK_GRAPH_IO_SOURCE},
      {.x = 258., .y = 20., .title = "MONITOR", .io = RR_GTK_GRAPH_IO_BOTH},
      {.x = 510., .y = 20., .title = "SINK", .io = RR_GTK_GRAPH_IO_SINK}
   };
   rr_gtk_graph_edge_t edge = {.from = 0, .to = 2, .kind = RR_GTK_GRAPH_NORMAL};
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 745, 220);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_draw_foreground(cr, nodes, 3, &edge, 1);
   cairo_surface_flush(surface);
   int stride = cairo_image_surface_get_stride(surface);
   unsigned char saved[4];
   memcpy(saved, cairo_image_surface_get_data(surface) + 118 * stride + 350 * 4, sizeof(saved));
   rr_gtk_graph_draw_highlight(cr, nodes, 3, &edge, 1);
   cairo_surface_flush(surface);
   assert(!memcmp(saved, cairo_image_surface_get_data(surface) + 118 * stride + 350 * 4, sizeof(saved)));
   assert(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
}
static void check_explicit_control_wires(void) {
   /* CAT frequency/mode connections use numbered ports, not audio pins.
    * The span between blocks must actually be painted. */
   const rr_gtk_graph_port_t source_ports[] = {{.name = "FREQ OUT", .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 60.}};
   const rr_gtk_graph_port_t dest_ports[] = {{.name = "FREQ IN", .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = FALSE, .x = 0., .y = 60.}};
   rr_gtk_graph_node_t nodes[2] = {{.x = 10., .y = 20., .title = "rig0.backend", .shape = RR_GTK_GRAPH_SHAPE_RECT, .ports = source_ports, .port_count = 1},
                                   {.x = 280., .y = 20., .title = "rig1.backend", .shape = RR_GTK_GRAPH_SHAPE_RECT, .ports = dest_ports, .port_count = 1}};
   rr_gtk_graph_edge_t edge = {.from = 0, .to = 1, .kind = RR_GTK_GRAPH_CONTROL, .exact_ports = TRUE, .from_port = 0, .to_port = 0};
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 470, 170);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_draw(cr, nodes, 2, NULL, 0);
   assert(cable_gap_pixels(surface) == 0);
   rr_gtk_graph_draw(cr, nodes, 2, &edge, 1);
   assert(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
   assert(cable_gap_pixels(surface) > 0);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
}
static void check_rig_group_islands(void) {
   rr_gtk_graph_node_t nodes[4] = {
      {.x=10., .y=10., .title="rig0.backend"},
      {.x=258., .y=10., .title="rig0.audio"},
      {.x=950., .y=10., .title="orphan.sound"},
      {.x=1200., .y=10., .title="rig1.backend"}
   };
   guint owners[4] = {1,1,1,2}, parts[4] = {0};
   rrui_gtk_patch_owner_components(nodes, owners, 4, parts, 48.);
   assert(parts[0] == parts[1]);
   assert(parts[2] != parts[0]);
   assert(parts[3] != parts[2]);
   nodes[2].x=505.;
   rrui_gtk_patch_owner_components(nodes, owners, 4, parts, 48.);
   assert(parts[0] == parts[1] && parts[1] == parts[2]);
   /* A different rig never joins an overlapping cluster. */
   nodes[3].x=520.;
   rrui_gtk_patch_owner_components(nodes, owners, 4, parts, 48.);
   assert(parts[3] != parts[2]);
}
int main(void) {
   assert(!strcmp(rrui_gtk_wire_type(3),"AUDIO"));
   GString *wire_lines=g_string_new(NULL);
   rrui_gtk_wire_line(wire_lines,10,"AUDIO","rx.mix","rx16.resample");
   assert(strstr(wire_lines->str,"10  AUDIO")!=NULL);
   assert(strstr(wire_lines->str,"rx.mix  /  rx16.resample")!=NULL);
   g_string_free(wire_lines,TRUE);
   check_rig_group_islands();
   /* Rackbay dimensions and vertical mounting follow the same shared
    * layout contract in Routing and SrvRouting. */
   rr_gtk_graph_node_t regular = {.title = "Stereo Listener"};
   rr_gtk_graph_node_t trunk = {.title = "Trunk", .trunk_rows = 3};
   assert(rr_gtk_graph_node_height(&regular) == RR_GTK_GRAPH_COMPACT_H);
   rr_gtk_graph_set_rackbay_style(TRUE);
   assert(rr_gtk_graph_node_height(&regular) == 160.);
   assert(fmod(rr_gtk_graph_node_height(&trunk), RRUI_GTK_RACK_UNIT_H) == 0.);
   assert(rrui_gtk_rack_snap_y(95., 64.) == 104.);
   cairo_surface_t *rack_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 500, 500);
   cairo_t *rack_cr = cairo_create(rack_surface);
   rr_gtk_graph_rack_rails(rack_cr, 500., 500., 64.);
   assert(cairo_status(rack_cr) == CAIRO_STATUS_SUCCESS);
   cairo_destroy(rack_cr);
   cairo_surface_destroy(rack_surface);
   rr_gtk_graph_set_rackbay_style(FALSE);
   check_wire_face_occlusion();
   check_explicit_control_wires();
   check_hidden_nodes();
   for (unsigned shape = RR_GTK_GRAPH_SHAPE_RECT; shape <= RR_GTK_GRAPH_SHAPE_UTILITY; shape++) {
      check_shape((rr_gtk_graph_shape_t)shape);
   }
   assert(rr_gtk_graph_shape_contains(RR_GTK_GRAPH_SHAPE_RECT, 2, 2));
   assert(!rr_gtk_graph_shape_contains(RR_GTK_GRAPH_SHAPE_THRESHOLD, 2, 2));
   assert(!rr_gtk_graph_shape_contains(RR_GTK_GRAPH_SHAPE_AND, 2, 2));
   /* Disabled sockets are visible, grey, and not connectable.
    * The same port catalog is shared by local and server routing views. */
   rr_gtk_graph_port_t grey[2] = {{.name = "PCM_9600_IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0, .y = 85, .disabled = TRUE},
                                  {.name = "PCM_9600_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = 160, .y = 85, .disabled = TRUE}};
   rr_gtk_graph_node_t grey_node = {.x = 10, .y = 10, .title = "APRS", .ports = grey, .port_count = 2};
   rr_gtk_graph_hit_t hit = {0};
   assert(!rr_gtk_graph_find_port(grey, 2, FALSE, RR_GTK_GRAPH_SIGNAL_AUDIO, 0));
   assert(!rr_gtk_graph_find_port(grey, 2, TRUE, RR_GTK_GRAPH_SIGNAL_AUDIO, 0));
   assert(rr_gtk_graph_hit(&grey_node, 1, 10, 95, 4, &hit));
   assert(!hit.on_port);
   grey[0].disabled = FALSE;
   assert(rr_gtk_graph_find_port(grey, 2, FALSE, RR_GTK_GRAPH_SIGNAL_AUDIO, 0) == &grey[0]);
   assert(rr_gtk_graph_hit(&grey_node, 1, 10, 95, 4, &hit));
   assert(hit.on_port && hit.port == 0);
   guint ports_count = 0;
   const rr_gtk_graph_port_t *ports = rr_gtk_graph_threshold_ports(&ports_count);
   assert(ports && ports_count == 7);
   assert(!g_strcmp0(ports[4].name, "INVERT"));
   assert(ports[4].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && !ports[4].output);
   assert(!g_strcmp0(ports[6].name, "TRUE"));
   assert(ports[6].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && ports[6].output);
   /* Soundboard sockets must share a drawing/hit-test coordinate source,
    * remain inside the utility silhouette, and retain their signal types. */
   guint notch_count = 0;
   const rr_gtk_graph_port_t *notch = rr_gtk_graph_utility_ports('F', &notch_count);
   assert(notch && notch_count == 4);
   assert(notch[0].signal == RR_GTK_GRAPH_SIGNAL_AUDIO && !notch[0].output);
   assert(notch[1].signal == RR_GTK_GRAPH_SIGNAL_NUMBER && !notch[1].output);
   assert(notch[2].signal == RR_GTK_GRAPH_SIGNAL_AUDIO && notch[2].output);
   assert(notch[3].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && notch[3].output);
   assert(!g_strcmp0(notch[3].name, "NOTCH ACTIVE"));
   rr_gtk_graph_node_t notch_node = {.x = 10., .y = 10., .title = "Auto-notch / CW Filter",
                                      .shape = RR_GTK_GRAPH_SHAPE_UTILITY,
                                      .notch_status = TRUE, .notch_active = TRUE,
                                      .notch_center_hz = 680., .notch_width_hz = 24.,
                                      .ports = notch, .port_count = notch_count};
   assert(rr_gtk_graph_node_height(&notch_node) == 284.);
   assert(rr_gtk_graph_node_height(&(rr_gtk_graph_node_t){.title = "Stereo Listener"}) == RR_GTK_GRAPH_COMPACT_H);
   cairo_surface_t *notch_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 250, 310);
   cairo_t *notch_cr = cairo_create(notch_surface);
   rr_gtk_graph_draw_foreground(notch_cr, &notch_node, 1, NULL, 0);
   assert(cairo_status(notch_cr) == CAIRO_STATUS_SUCCESS);
   cairo_destroy(notch_cr);
   cairo_surface_destroy(notch_surface);
   for (guint i = 0; i < notch_count; i++) {
      assert(rr_gtk_graph_shape_contains(RR_GTK_GRAPH_SHAPE_UTILITY, notch[i].x, notch[i].y));
   }
   guint soundboard_count = 0;
   const rr_gtk_graph_port_t *soundboard = rr_gtk_graph_soundboard_ports(&soundboard_count);
   assert(soundboard && soundboard_count == 4);
   assert(!g_strcmp0(soundboard[0].name, "SELECT") && soundboard[0].signal == RR_GTK_GRAPH_SIGNAL_NUMBER && !soundboard[0].output);
   assert(!g_strcmp0(soundboard[1].name, "TRIGGER") && soundboard[1].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && !soundboard[1].output);
   assert(!g_strcmp0(soundboard[2].name, "L") && soundboard[2].signal == RR_GTK_GRAPH_SIGNAL_AUDIO && soundboard[2].output);
   assert(!g_strcmp0(soundboard[3].name, "R") && soundboard[3].signal == RR_GTK_GRAPH_SIGNAL_AUDIO && soundboard[3].output);
   for (guint i = 0; i < soundboard_count; i++) {
      assert(soundboard[i].x > 0 && soundboard[i].x < RR_GTK_GRAPH_NODE_W);
      assert(soundboard[i].y > 0 && soundboard[i].y < RR_GTK_GRAPH_NODE_H);
      assert(rr_gtk_graph_shape_contains(RR_GTK_GRAPH_SHAPE_UTILITY, soundboard[i].x, soundboard[i].y));
   }
   cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 220, 150);
   cairo_t *cr = cairo_create(surface);
   rr_gtk_graph_node_t threshold = {.x = 20, .y = 15, .title = "THRESHOLD", .shape = RR_GTK_GRAPH_SHAPE_THRESHOLD, .ports = ports, .port_count = ports_count};
   rr_gtk_graph_draw(cr, &threshold, 1, NULL, 0);
   assert(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
   cairo_destroy(cr);
   cairo_surface_destroy(surface);
   puts("GTK graph utility silhouettes and soundboard typed pin geometry passed");
   return 0;
}
