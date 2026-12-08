// SPDX-License-Identifier: GPL-2.0-only
/* Standalone geometry regression: cc -std=c11 -Wall -Wextra -Werror
 * rrclient/tests/panel_dock_push.c -o /tmp/panel_dock_push && /tmp/panel_dock_push */
#include <assert.h>
#include <stdio.h>
#include "../gtk/gtk.panel-dock-push.h"

enum { LEFT = 0, RIGHT = 1, TOP = 2, BOTTOM = 3 };
static int target(int x, int y) {
   return rr_panel_dock_push_edge(x, y, 12, 68, 780, 480, 4);
}
int main(void) {
   assert(target(120, 170) == -1);
   assert(target(12, 170) == -1); /* merely touching an edge doesn't dock */
   assert(target(9, 170) == -1);
   assert(target(8, 170) == LEFT);
   assert(target(784, 170) == RIGHT);
   assert(target(120, 64) == TOP);
   assert(target(120, 484) == BOTTOM);
   assert(target(9, 65) == -1);
   assert(target(4, 48) == TOP); /* corner: deepest push wins */
   assert(target(789, 471) == RIGHT);
   assert(target(120, 68) == -1); /* a panel initially near top stays floating */
   assert(rr_panel_dock_push_edge(120, 67, 12, 68, 780, 480, 0) == TOP);
   assert(rr_panel_dock_push_edge(120, 68, 12, 68, 780, 480, 0) == -1);
   puts("PASS: floating panels dock on push past all four edges");
   return 0;
}
