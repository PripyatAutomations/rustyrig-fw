// SPDX-License-Identifier: GPL-2.0-only
/* The same arranger is used by SrvRouting (and available to Routing).
 * Does not require a display or a running rrserver. */
#include <assert.h>
#include <math.h>
#include <rrclient/gtk/gtk.graph.h>

static void separated(const rr_gtk_graph_node_t *n, unsigned count) {
   for (unsigned i = 0; i < count; i++) {
      if (n[i].hidden) {
         continue;
      }
      assert(isfinite(n[i].x) && isfinite(n[i].y));
      assert(n[i].x >= 0. && n[i].y >= 0.);
      for (unsigned j = 0; j < i; j++) {
         if (n[j].hidden) {
            continue;
         }
         const double horizontal = fabs(n[i].x - n[j].x);
         const double vertical = fabs(n[i].y - n[j].y);
         /* Every pair leaves substantial free space for patch wires. */
         assert(horizontal >= RR_GTK_GRAPH_NODE_W + 90. || vertical >= RR_GTK_GRAPH_NODE_H + 76.);
      }
   }
}
int main(void) {
   /* Ordinary PCM faceplates remain compact; LV2 and the stereo
    * A/B selector reserve room for extra bottom/side controls. */
   rr_gtk_graph_node_t compact = {.title = "rx.mix"};
   rr_gtk_graph_node_t lv2 = {.title = "proc.lv2.2"};
   rr_gtk_graph_node_t selector = {.title = "A/B Switch"};
   assert(rr_gtk_graph_node_height(&compact) == RR_GTK_GRAPH_COMPACT_H);
   assert(rr_gtk_graph_node_height(&lv2) == RR_GTK_GRAPH_NODE_H);
   assert(rr_gtk_graph_node_height(&selector) == RR_GTK_GRAPH_NODE_H);
   rr_gtk_graph_node_t nodes[10] = {0};
   const rr_gtk_graph_edge_t edges[] = {
      {.from = 0, .to = 1}, {.from = 1, .to = 2}, {.from = 0, .to = 3}, {.from = 3, .to = 4},
      {.from = 5, .to = 6}, {.from = 6, .to = 7}, {.from = 8, .to = 9}, {.from = 9, .to = 8} /* feedback cycle */
   };
   rr_gtk_graph_auto_layout(nodes, 10, edges, G_N_ELEMENTS(edges), 125., 96.);
   separated(nodes, G_N_ELEMENTS(nodes));
   assert(nodes[0].x < nodes[1].x);
   assert(nodes[1].x < nodes[2].x);
   assert(nodes[0].x < nodes[3].x);
   assert(nodes[3].x < nodes[4].x);
   assert(nodes[5].x < nodes[6].x);
   assert(nodes[6].x < nodes[7].x);
   assert(nodes[5].y > nodes[0].y);
   nodes[9].hidden = TRUE;
   rr_gtk_graph_auto_layout(nodes, 10, edges, G_N_ELEMENTS(edges), 125., 96.);
   separated(nodes, G_N_ELEMENTS(nodes));
   /* A pushed row translates as a chain, without collapsing the spaces
    * between the obstructing blocks. */
   rr_gtk_graph_shove_box_t chain[3] = {
      {.x = 0., .y = 0., .w = 100., .h = 80., .selected = TRUE}, {.x = 104., .y = 0., .w = 100., .h = 80.}, {.x = 218., .y = 0., .w = 100., .h = 80.}};
   assert(rr_gtk_graph_shove(chain, 3, 20., 0., 0., 1000., 1000.));
   assert(chain[0].x == 20.);
   assert(chain[1].x == 124.);
   assert(chain[2].x == 238.);
   /* A failed chain must be transactional: no partial positions. */
   assert(!rr_gtk_graph_shove(chain, 3, -300., 0., 0., 1000., 1000.));
   assert(chain[0].x == 20. && chain[1].x == 124. && chain[2].x == 238.);
   return 0;
}
