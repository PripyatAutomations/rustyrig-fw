// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#include "../gtk/gtk.floating-panel.c"

GtkWidget *gtk_tabs_panel_restore_add(GtkNotebook *notebook, const char *title, GCallback callback, gpointer user_data) {
   (void)notebook;
   (void)title;
   (void)callback;
   (void)user_data;

   return NULL;
}

void gtk_tabs_panel_restore_remove(GtkWidget *tab) {
   (void)tab;
}

static void drain_events(void) {
   while (gtk_events_pending()) {
      gtk_main_iteration();
   }
}

int main(int argc, char **argv) {
   gtk_init(&argc, &argv);
   GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
   GtkWidget *overlay = gtk_overlay_new();
   GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   GtkWidget *upper = gtk_label_new("Toolbar");
   GtkWidget *tabs = gtk_notebook_new();
   GtkWidget *lower = gtk_label_new("Tab strip");
   gtk_widget_set_size_request(upper, -1, 40);
   gtk_widget_set_size_request(lower, -1, 50);
   gtk_window_set_default_size(GTK_WINDOW(window), 1000, 800);
   gtk_box_pack_start(GTK_BOX(content), upper, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(content), tabs, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(content), lower, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(overlay), content);
   gtk_container_add(GTK_CONTAINER(window), overlay);
   gtk_widget_show_all(window);
   drain_events();
   rr_floating_panel_set_reserved_widgets(GTK_OVERLAY(overlay), upper, NULL, lower, RR_FLOATING_PANEL_SCROLLBAR_INSET);

   RRFloatPanel *first = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "first", "First panel");
   RRFloatPanel *second = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "second", "Second panel");
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(first)), gtk_label_new("First panel body"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(second)), gtk_label_new("Second panel body"), FALSE, FALSE, 0);
   rr_floating_panel_show(first);
   rr_floating_panel_show(second);
   drain_events();

   GtkWidget *first_frame = rr_floating_panel_widget(first);
   GtkWidget *second_frame = rr_floating_panel_widget(second);
   int first_x = gtk_widget_get_margin_start(first_frame);
   int first_y = gtk_widget_get_margin_top(first_frame);
   int second_x = gtk_widget_get_margin_start(second_frame);
   int second_y = gtk_widget_get_margin_top(second_frame);
   int first_width = gtk_widget_get_allocated_width(first_frame);
   int first_height = gtk_widget_get_allocated_height(first_frame);
   int second_width = gtk_widget_get_allocated_width(second_frame);
   int second_height = gtk_widget_get_allocated_height(second_frame);
   g_assert_cmpint(first_width, >, 0);
   g_assert_cmpint(first_height, >, 0);
   g_assert_cmpint(second_width, >, 0);
   g_assert_cmpint(second_height, >, 0);

   /* Test the actual drag target without requiring the mouse to enter
    * an often-unreachable narrow dock hit-zone. */
   RRChatDocks geometry_docks = {0};
   geometry_docks.root = overlay;
   int min_x, min_y, max_x, max_y;
   panel_hard_bounds(first, first_width, first_height, &min_x, &min_y, &max_x, &max_y);
   first->start_x = first->start_y = 0;
   first->drag_x = first->drag_y = 0;
   g_assert_cmpint(panel_drag_dock_target(first, &geometry_docks, 150, min_y - DOCK_PUSH_DISTANCE), ==, RR_DOCK_TOP);
   g_assert_cmpint(panel_drag_dock_target(first, &geometry_docks, 150, max_y + DOCK_PUSH_DISTANCE), ==, RR_DOCK_BOTTOM);
   g_assert_cmpint(panel_drag_dock_target(first, &geometry_docks, min_x - DOCK_PUSH_DISTANCE, 180), ==, RR_DOCK_LEFT);
   g_assert_cmpint(panel_drag_dock_target(first, &geometry_docks, max_x + DOCK_PUSH_DISTANCE, 180), ==, RR_DOCK_RIGHT);
   g_assert_cmpint(panel_drag_dock_target(first, &geometry_docks, 150, min_y), ==, -1);

   /* A modal may be hidden without destruction (or closed through its
    * default response path). Neither its input grab nor its full-window
    * scrim may survive, including after a later parent show_all(). */
   RRFloatPanel *modal = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "test-modal", "Modal prompt");
   rr_floating_panel_set_modal(modal, TRUE);
   rr_floating_panel_show(modal);
   drain_events();
   g_assert_true(modal->modal_grabbed);
   g_assert_true(gtk_grab_get_current() == modal->frame);
   g_assert_true(gtk_widget_get_visible(modal->scrim));
   g_assert_true(gtk_widget_get_no_show_all(modal->scrim));
   rr_floating_panel_hide(modal);
   drain_events();
   g_assert_false(modal->modal_grabbed);
   g_assert_null(gtk_grab_get_current());
   g_assert_false(gtk_widget_get_visible(modal->frame));
   g_assert_false(gtk_widget_get_visible(modal->scrim));
   gtk_widget_show_all(overlay);
   drain_events();
   g_assert_false(gtk_widget_get_visible(modal->frame));
   g_assert_false(gtk_widget_get_visible(modal->scrim));
   g_assert_null(gtk_grab_get_current());
   rr_floating_panel_show(modal);
   drain_events();
   g_assert_true(modal->modal_grabbed);
   g_assert_true(gtk_grab_get_current() == modal->frame);
   /* Simulate an external dialog owner bypassing the floating-panel API:
    * the watchdog must clean up a still-visible scrim on the next tick. */
   gtk_widget_hide(modal->frame);
   drain_events();
   rr_floating_panels_repair_modal_input();
   g_assert_false(modal->modal_grabbed);
   g_assert_false(gtk_widget_get_visible(modal->scrim));
   g_assert_null(gtk_grab_get_current());
   rr_floating_panel_show(modal);
   drain_events();
   g_assert_true(modal->modal_grabbed);
   rr_floating_panel_destroy(modal);
   drain_events();
   g_assert_null(gtk_grab_get_current());

   /* Reordering a panel on a captured pointer press must be deferred until
    * event dispatch completes. Repeated presses coalesce and destroying a
    * pending panel must not dereference freed RRFloatPanel state. */
   panel_raise_gesture(NULL, 1, 0., 0., first);
   panel_raise_gesture(NULL, 2, 0., 0., first);
   g_assert_nonnull(g_object_get_data(G_OBJECT(first_frame), "rr-panel-raise-pending"));
   drain_events();
   g_assert_null(g_object_get_data(G_OBJECT(first_frame), "rr-panel-raise-pending"));
   RRFloatPanel *pending = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "pending-raise", "Pending raise");
   rr_floating_panel_show(pending);
   panel_raise_gesture(NULL, 1, 0., 0., pending);
   rr_floating_panel_destroy(pending);
   drain_events();

   int upper_y = 0, upper_height = gtk_widget_get_allocated_height(upper);
   int lower_y = 0;
   g_assert_true(gtk_widget_translate_coordinates(upper, overlay, 0, 0, NULL, &upper_y));
   g_assert_true(gtk_widget_translate_coordinates(lower, overlay, 0, 0, NULL, &lower_y));
   int overlay_width = gtk_widget_get_allocated_width(overlay);
   int overlay_height = gtk_widget_get_allocated_height(overlay);
   g_assert_cmpint(first_y, >=, upper_y + upper_height + PANEL_GAP);
   g_assert_cmpint(second_y, >=, upper_y + upper_height + PANEL_GAP);
   g_assert_cmpint(first_x + first_width, <=, overlay_width - RR_FLOATING_PANEL_SCROLLBAR_INSET - PANEL_GAP);
   g_assert_cmpint(second_x + second_width, <=, overlay_width - RR_FLOATING_PANEL_SCROLLBAR_INSET - PANEL_GAP);
   g_assert_cmpint(first_y + first_height, <=, lower_y - PANEL_GAP);
   g_assert_cmpint(second_y + second_height, <=, lower_y - PANEL_GAP);
   g_assert_cmpint(overlay_height, >, lower_y);
   g_assert_true(first_x + first_width <= second_x || second_x + second_width <= first_x || first_y + first_height <= second_y ||
                 second_y + second_height <= first_y);

   /* Resizing snaps to a neighboring edge when their projections overlap,
    * and Shift disables the magnetic guide. */
   first->snapped_x = FALSE;
   first->snap_disabled = FALSE;
   gint neighbor_edge = gtk_widget_get_margin_start(second_frame);
   gint neighbor_top = gtk_widget_get_margin_top(second_frame);
   g_assert_cmpint(panel_resize_snap(first, overlay, neighbor_edge + 5, neighbor_top, second_height, TRUE, overlay_width), ==, neighbor_edge);
   first->snap_disabled = TRUE;
   g_assert_cmpint(panel_resize_snap(first, overlay, neighbor_edge + 5, neighbor_top, second_height, TRUE, overlay_width), ==, neighbor_edge + 5);
   first->snap_disabled = FALSE;
   first->snapped_x = FALSE;

   /* Transient hiding is not minimizing: preserve the set of panels that were visible, even when manual and tab reasons overlap. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   g_assert_false(gtk_widget_get_visible(first_frame));
   g_assert_false(gtk_widget_get_visible(second_frame));
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_MANUAL, TRUE);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   g_assert_false(gtk_widget_get_visible(first_frame));
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_MANUAL, FALSE);
   g_assert_true(gtk_widget_get_visible(first_frame));
   g_assert_true(gtk_widget_get_visible(second_frame));

   /* A panel already explicitly hidden before switching to Status/Log must remain hidden when we leave those pages. */
   rr_floating_panel_hide(second);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   g_assert_true(gtk_widget_get_visible(first_frame));
   g_assert_false(gtk_widget_get_visible(second_frame));
   rr_floating_panel_show(second);
   drain_events();

   /* Server Picker-style explicit open overrides Status/Log auto-hide for that panel only, without revealing any others. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   rr_floating_panel_present(first);
   g_assert_true(gtk_widget_get_visible(first_frame));
   g_assert_false(gtk_widget_get_visible(second_frame));
   rr_floating_panel_hide(first);
   g_assert_false(gtk_widget_get_visible(first_frame));
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   g_assert_false(gtk_widget_get_visible(first_frame));
   rr_floating_panel_show(first);
   drain_events();

   /* An explicit close while auto-hidden must cancel restoration. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   rr_floating_panel_hide(second);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   g_assert_false(gtk_widget_get_visible(second_frame));
   rr_floating_panel_show(second);
   drain_events();

   /* Newly opened windows while on Status/Log stay hidden until leaving. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   RRFloatPanel *new_panel = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "transient-new", "Transient");
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(new_panel)), gtk_label_new("New panel"), FALSE, FALSE, 0);
   rr_floating_panel_show(new_panel);
   g_assert_false(gtk_widget_get_visible(rr_floating_panel_widget(new_panel)));
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   g_assert_true(gtk_widget_get_visible(rr_floating_panel_widget(new_panel)));
   rr_floating_panel_destroy(new_panel);

   /* Compact indicators retain natural geometry even after zoom and a
    * container transition; a dock must never turn them resizable. */
   RRFloatPanel *compact = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "compact-sizing-test", "ON AIR");
   GtkWidget *compact_canvas = gtk_drawing_area_new();
   gtk_widget_set_size_request(compact_canvas, 95, 42);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(compact)), compact_canvas, FALSE, FALSE, 0);
   rr_floating_panel_set_content_sized(compact);
   rr_floating_panel_show(compact);
   drain_events();
   g_assert_false(compact->resizable);
   g_assert_cmpint(gtk_scrolled_window_get_min_content_width(GTK_SCROLLED_WINDOW(compact->content_scroller)), ==, -1);
   g_assert_cmpint(gtk_scrolled_window_get_min_content_height(GTK_SCROLLED_WINDOW(compact->content_scroller)), ==, -1);
   g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(compact->menu_shrinkwrap)));
   /* The same popover setting is available on ordinary floating panels,
    * and leaving shrinkwrap must restore resize handles and manual sizing. */
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(compact->menu_shrinkwrap), FALSE);
   drain_events();
   g_assert_true(compact->resizable);
   g_assert_false(compact->content_sized);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(compact->menu_shrinkwrap), TRUE);
   drain_events();
   g_assert_true(compact->content_sized);
   g_assert_false(compact->resizable);
   gint natural_width = gtk_widget_get_allocated_width(compact->frame);
   gint natural_height = gtk_widget_get_allocated_height(compact->frame);
   compact->zoom = 25;
   panel_zoom_apply(compact, 0, natural_width, natural_height);
   drain_events();
   gint requested_width, requested_height;
   gtk_widget_get_size_request(compact->frame, &requested_width, &requested_height);
   g_assert_cmpint(requested_width, ==, -1);
   g_assert_cmpint(requested_height, ==, -1);
   g_assert_cmpint(gtk_widget_get_allocated_width(compact->frame), >, natural_width);
   g_assert_cmpint(gtk_widget_get_allocated_height(compact->frame), >, natural_height);
   /* Persist the operator's choice, then recreate with the original
    * compact default. The explicit manual sizing choice must survive. */
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(compact->menu_shrinkwrap), FALSE);
   rr_floating_panel_set_dimensions(compact, 320, 200);
   drain_events();
   rr_floating_panel_destroy(compact);
   compact = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "compact-sizing-test", "ON AIR");
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(compact)), gtk_label_new("Small"), FALSE, FALSE, 0);
   rr_floating_panel_set_content_sized(compact);
   rr_floating_panel_show(compact);
   drain_events();
   g_assert_true(compact->resizable);
   g_assert_false(compact->content_sized);
   g_assert_cmpint(gtk_scrolled_window_get_min_content_width(GTK_SCROLLED_WINDOW(compact->content_scroller)), ==, 160);
   rr_floating_panel_destroy(compact);

   /* Auto-fit exposes resize grips while following natural geometry. */
   RRFloatPanel *auto_fit = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "auto-fit-test", "Auto fit");
   GtkWidget *auto_content = gtk_drawing_area_new();
   gtk_widget_set_size_request(auto_content, 240, 180);
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(auto_fit)), auto_content, FALSE, FALSE, 0);
   rr_floating_panel_set_auto_fit(auto_fit);
   rr_floating_panel_show(auto_fit);
   drain_events();
   g_assert_true(auto_fit->resizable && auto_fit->content_sized);
   g_assert_cmpint(gtk_widget_get_allocated_height(auto_fit->frame), >=, 180);
   gtk_widget_set_size_request(auto_content, 240, 260);
   drain_events();
   g_assert_cmpint(gtk_widget_get_allocated_height(auto_fit->frame), >=, 260);
   GdkEventButton resize_event = {.type = GDK_BUTTON_PRESS, .button = GDK_BUTTON_PRIMARY};
   g_assert_true(panel_resize_press(auto_fit->resize_targets[0], &resize_event, auto_fit));
   g_assert_true(auto_fit->resizable && !auto_fit->content_sized);
   auto_fit->resizing = FALSE;
   rr_floating_panel_destroy(auto_fit);

   /* Roll-up hides the complete body and releases its height request.
    * Roll-down restores the expanded dimensions. */
   gtk_widget_set_size_request(first_frame, 300, 260);
   drain_events();
   gint expanded_h = gtk_widget_get_allocated_height(first_frame);
   panel_roll(NULL, first);
   drain_events();
   g_assert_true(first->rolled);
   g_assert_false(gtk_widget_get_visible(first->scale_wrapper));
   g_assert_cmpint(gtk_widget_get_allocated_height(first_frame), <, expanded_h);
   panel_roll(NULL, first);
   drain_events();
   g_assert_false(first->rolled);
   g_assert_true(gtk_widget_get_visible(first->scale_wrapper));
   g_assert_cmpint(gtk_widget_get_allocated_height(first_frame), >=, expanded_h);

   /* A utility must stay in the overlay, never become a dock child. */
   RRFloatPanel *utility = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "utility-float-only", "File Editor");
   rr_floating_panel_set_floating_only(utility);
   g_assert_true(utility->floating_only);
   g_assert_true(utility->pinned);
   g_assert_cmpint(utility->dock_edge, ==, -1);
   g_assert_true(gtk_widget_get_parent(utility->frame) == overlay);
   rr_floating_panel_destroy(utility);

   /* New/Edit Server uses an explicit present, even when the picker remains temporarily masked. Only the requested editor may show. */
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, TRUE);
   RRFloatPanel *editor_panel = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "serveredit", "New Server");
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(editor_panel)), gtk_label_new("Server editor"), FALSE, FALSE, 0);
   rr_floating_panel_present(editor_panel);
   g_assert_true(gtk_widget_get_visible(rr_floating_panel_widget(editor_panel)));
   g_assert_false(gtk_widget_get_visible(first_frame));
   g_assert_false(gtk_widget_get_visible(second_frame));
   rr_floating_panel_destroy(editor_panel);
   rr_floating_panels_set_hidden(RR_FLOATING_HIDE_TAB, FALSE);
   drain_events();

   int neighbor_x = 600;
   gtk_widget_set_margin_start(second_frame, neighbor_x);
   gtk_widget_set_margin_top(second_frame, first_y);
   drain_events();
   int actual_neighbor_x, actual_neighbor_y;
   gtk_widget_translate_coordinates(second_frame, overlay, 0, 0, &actual_neighbor_x, &actual_neighbor_y);
   first_width = gtk_widget_get_allocated_width(first_frame);
   int snapped_x = actual_neighbor_x - first_width;
   GdkEventButton press = {0};
   press.button = GDK_BUTTON_PRIMARY;
   press.x_root = 100;
   press.y_root = 100;
   drag_press(NULL, &press, first);
   GdkEventMotion motion = {0};
   motion.x_root = 100 + snapped_x + 5 - first_x;
   motion.y_root = 100;
   drag_move(NULL, &motion, first);
   g_assert_cmpint(gtk_widget_get_margin_start(first_frame), ==, snapped_x);

   press.state = GDK_SHIFT_MASK;
   drag_press(NULL, &press, first);
   motion.x_root = 105;
   motion.state = GDK_SHIFT_MASK;
   drag_move(NULL, &motion, first);
   g_assert_cmpint(gtk_widget_get_margin_start(first_frame), ==, snapped_x + 5);
   motion.x_root = 5000;
   motion.y_root = 5000;
   drag_move(NULL, &motion, first);
   g_assert_cmpint(gtk_widget_get_margin_start(first_frame), ==,
                   overlay_width - gtk_widget_get_allocated_width(first_frame) - RR_FLOATING_PANEL_SCROLLBAR_INSET - PANEL_GAP);
   g_assert_cmpint(gtk_widget_get_margin_top(first_frame), ==, lower_y - gtk_widget_get_allocated_height(first_frame) - PANEL_GAP);

   GdkEventButton release = {0};
   release.button = GDK_BUTTON_PRIMARY;
   release.x_root = motion.x_root;
   release.y_root = motion.y_root;
   drag_release(NULL, &release, first);
   press.x_root = motion.x_root;
   press.y_root = motion.y_root;
   drag_press(NULL, &press, first);
   motion.x_root = press.x_root + 300 - gtk_widget_get_margin_start(first_frame);
   motion.y_root = press.y_root + 200 - gtk_widget_get_margin_top(first_frame);
   drag_move(NULL, &motion, first);
   release.x_root = motion.x_root;
   release.y_root = motion.y_root;
   drag_release(NULL, &release, first);
   int saved_x = gtk_widget_get_margin_start(first_frame);
   int saved_y = gtk_widget_get_margin_top(first_frame);
   g_assert_cmpint(saved_x, ==, 300);
   g_assert_cmpint(saved_y, ==, 200);
   rr_floating_panel_destroy(first);
   rr_floating_panel_destroy(second);
   first = rr_floating_panel_new(GTK_OVERLAY(overlay), GTK_NOTEBOOK(tabs), "first", "First panel");
   gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(first)), gtk_label_new("First panel body"), FALSE, FALSE, 0);
   rr_floating_panel_show(first);
   drain_events();
   first_frame = rr_floating_panel_widget(first);
   g_assert_cmpint(gtk_widget_get_margin_start(first_frame), ==, saved_x);
   g_assert_cmpint(gtk_widget_get_margin_top(first_frame), ==, saved_y);
   rr_floating_panel_destroy(first);
   gtk_widget_destroy(window);

   return 0;
}
