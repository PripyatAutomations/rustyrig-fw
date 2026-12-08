// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_PANEL_DOCK_PUSH_H
#define RR_GTK_PANEL_DOCK_PUSH_H
/* Geometry-only selection for the floating-panel push-to-dock gesture.
 * Edge order matches RR_DOCK_LEFT, RIGHT, TOP, BOTTOM. Never use the
 * clamped panel position or the pointer's dock-region hit test here.
 * The latter excludes precisely the overshoot needed at workspace edges. */
static inline int rr_panel_dock_push_edge(int x, int y,
                                          int min_x, int min_y,
                                          int max_x, int max_y,
                                          int threshold) {
   const int push[4] = {min_x - x, x - max_x, min_y - y, y - max_y};
   int best = -1;
   int deepest = threshold > 0 ? threshold - 1 : 0;
   for (int edge = 0; edge < 4; edge++) {
      if (push[edge] > deepest) {
         best = edge;
         deepest = push[edge];
      }
   }
   return best;
}
#endif
