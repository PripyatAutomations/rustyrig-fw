// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Exercise the real GTK selectors against an isolated subscribed-stream catalog.
#include <assert.h>
#include "gtk_test_events.h"
#include <rrclient/gtk/gtk.audio-routing.c>
GtkWidget *main_window, *main_notebook, *rx_vol_slider, *rx_rig_vol_slider;
void gtk_help_context_refresh(void) { /* Test has no help window. */
}
void gtk_server_routing_auto_highlight_sync(gboolean enabled) {
   (void)enabled;
}

GtkWidget *create_volbox(void) {
   return gtk_label_new("Volume");
}

bool audio_set_rx_volume(int percent) {
   return true;
}

bool audio_set_rx_channel_volume(unsigned channel, int percent) {
   return true;
}

GtkWidget *gtk_tabs_panel_restore_add(GtkNotebook *notebook, const char *title, GCallback callback, gpointer data) {
   return NULL;
}

void gtk_tabs_panel_restore_remove(GtkWidget *tab) {
}

static struct rrclient_rx_stream catalog[4];
static size_t catalog_count;
static unsigned writes, shows;
size_t audio_rx_streams(struct rrclient_rx_stream *streams, size_t capacity) {
   if (streams) {
      memcpy(streams, catalog, MIN(capacity, catalog_count) * sizeof(*streams));
   }

   return catalog_count;
}

bool audio_set_rx_stream_route(const char *id, char output) {
   for (size_t i = 0; i < catalog_count; i++) {
      if (!strcmp(catalog[i].id, id)) {
         if (catalog[i].output != output) {
            catalog[i].output = output;
            writes++;
            event_emit("client.audio.route.changed", NULL, NULL);
         }

         return true;
      }
   }

   return false;
}

static void flush(void) {
   while (g_main_context_pending(NULL)) {
      g_main_context_iteration(NULL, false);
   }
}

static void catalog_changed(void) {
   event_emit("client.audio.streams.changed", NULL, NULL);
   flush();
}

/* Audio Routing now uses a compact floating Volume widget plus a separate
 * graph page. The old ear_combo/split-receiver selector UI was removed. */
int main(int argc, char **argv) {
   gtk_test_events_init();
   gtk_init(&argc, &argv);
   main_window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
   GtkWidget *overlay = gtk_overlay_new();
   main_notebook = gtk_notebook_new();
   gtk_container_add(GTK_CONTAINER(overlay), main_notebook);
   gtk_container_add(GTK_CONTAINER(main_window), overlay);
   gtk_widget_show_all(main_window);

   gtk_audio_routing_init();
   flush();
   /* The stable worker is named "time", but the picker must expose both
    * radio stations; CHU uses a different over-the-air time format. */
   const rr_modem_descriptor_t *wwv = rr_modem_descriptor_find("time");
   const routing_modem_preset_t *wwv_modes = routing_modem_preset("time");
   assert(wwv && !strcmp(wwv->executable, "rrmodem-time"));
   assert((wwv->capabilities & RR_MODEM_CAP_RX) && !(wwv->capabilities & RR_MODEM_CAP_TX_AUDIO));
   assert(wwv_modes && !strcmp(wwv_modes->modes, "WWV|WWVH"));
   assert(routing_panel && routing_window && GTK_IS_WIDGET(routing_window));
   assert(!gtk_widget_get_visible(routing_window));
   assert(split_rx && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(split_rx)));
   assert(ear_volume[0] && ear_volume[1]);
   assert(show_token && snapshot_token && graph_token && routes_token);

   /* A mono source can terminate at L, R or the center Y socket. Test
    * the actual routing geometry, not a hardcoded screen coordinate. */
   const double yl=RR_GTK_GRAPH_PIN_L_Y,yr=RR_GTK_GRAPH_PIN_R_Y;
   assert(routing_mono_stereo_drop(yl)==0);
   assert(routing_mono_stereo_drop((yl+yr)*.5)==2);
   assert(routing_mono_stereo_drop(yr)==1);
   assert(routing_stereo_drop_y(2)==(yl+yr)*.5);
   /* Full editor hit tests: source -> Y input and Y input -> source
    * must both resolve to the same paired L+R destination. */
   rr_audio_graph_snapshot_t *before_y=graph_snapshot;
   rr_audio_graph_snapshot_t *yv=g_new0(rr_audio_graph_snapshot_t,1);
   yv->node_count=2;
   g_strlcpy(yv->nodes[0].id,"test.mono",sizeof(yv->nodes[0].id));
   yv->nodes[0].type=RR_AG_SOURCE;
   yv->nodes[0].health=RR_AG_HEALTHY;
   yv->nodes[0].channels=1;
   yv->nodes[0].rate_hz=16000;
   yv->nodes[0].downstream_rate_hz=16000;
   yv->nodes[0].pcm_output=TRUE;
   g_strlcpy(yv->nodes[1].id,"rx.mix",sizeof(yv->nodes[1].id));
   yv->nodes[1].type=RR_AG_MIXER;
   yv->nodes[1].health=RR_AG_HEALTHY;
   yv->nodes[1].channels=2;
   graph_snapshot=yv;
   graph_missing_since[0]=graph_missing_since[1]=0;
   routing_position_t *mono_pos=routing_position("test.mono");
   routing_position_t *mixer_pos=routing_position("rx.mix");
   mono_pos->x=20;mono_pos->y=25;
   mixer_pos->x=360;mixer_pos->y=25;
   const double middle=mixer_pos->y+routing_stereo_drop_y(2);
   gint hit_node=0,hit_channel=-1;
   gboolean input=FALSE;
   assert(graph_port_at(mixer_pos->x,middle,&hit_node,&hit_channel,&input));
   assert(hit_node==-2 && hit_channel==2 && input);
   double sx=0,sy=0;gint resolved=-1;
   graph_drag_source=0;graph_drag_channel=0;graph_drag_mixer=FALSE;
   assert(routing_drag_target(mixer_pos->x,middle,&resolved,&sx,&sy));
   assert(resolved==0 && graph_drag_dest_channel==2 && sy==middle);
   graph_drag_source=-2;graph_drag_channel=2;graph_drag_mixer=TRUE;
   assert(routing_drag_target(mono_pos->x+RR_GTK_GRAPH_NODE_W,
                              mono_pos->y+RR_GTK_GRAPH_PIN_MONO_Y,
                              &resolved,&sx,&sy));
   assert(resolved==0 && graph_drag_dest_channel==2);
   /* A saved RX endpoint remains patchable while its producer is absent.
    * These routes are blueprint-only, never live PCM operations. */
   g_strlcpy(yv->nodes[0].id, "saved.rx.1234567890abcdef", sizeof(yv->nodes[0].id));
   routing_position_t *saved_pos = routing_position(yv->nodes[0].id);
   saved_pos->x = mono_pos->x;
   saved_pos->y = mono_pos->y;
   yv->nodes[0].health = RR_AG_STOPPED;
   yv->nodes[0].read_only = TRUE;
   graph_missing_since[0] = g_get_monotonic_time();
   routing_show_inactive_blocks = TRUE;
   assert(routing_offline_source(0));
   assert(graph_port_at(mono_pos->x + RR_GTK_GRAPH_NODE_W,
                        mono_pos->y + RR_GTK_GRAPH_PIN_L_Y, &hit_node, &hit_channel, &input));
   assert(hit_node == 0 && hit_channel == 0 && !input);
   graph_drag_source = 0;
   graph_drag_channel = 0;
   graph_drag_mixer = FALSE;
   assert(routing_drag_target(mixer_pos->x, mixer_pos->y + RR_GTK_GRAPH_PIN_L_Y,
                              &resolved, &sx, &sy));
   assert(resolved == 0);
   graph_set_channel(0, 0, TRUE);
   assert(yv->link_count == 1 && yv->links[0].src == 0 && yv->links[0].dst == 1);
   assert(yv->links[0].dst_channels == RR_AG_CHANNEL_LEFT);
   graph_set_channel(0, 1, TRUE);
   assert(yv->link_count == 1 && yv->links[0].dst_channels == RR_AG_CHANNEL_STEREO);
   assert(routing_disconnect_link(0, 0));
   assert(yv->link_count == 1 && yv->links[0].dst_channels == RR_AG_CHANNEL_RIGHT);
   assert(routing_disconnect_link(0, 1));
   assert(yv->link_count == 0);
   graph_missing_since[0] = 0;
   graph_drag_source=graph_drag_channel=-1;graph_drag_mixer=FALSE;
   graph_snapshot=before_y;
   g_free(yv);
   /* A stopped block is still part of the editor's saved view. Hiding
    * inactive blocks must affect visibility only, not the graph itself. */
   rr_audio_graph_snapshot_t *saved_view = graph_snapshot;
   rr_audio_graph_snapshot_t *inactive_view = g_new0(rr_audio_graph_snapshot_t, 1);
   inactive_view->node_count = 1;
   g_strlcpy(inactive_view->nodes[0].id, "test.inactive.audio", sizeof(inactive_view->nodes[0].id));
   inactive_view->nodes[0].type = RR_AG_SOURCE;
   inactive_view->nodes[0].health = RR_AG_STOPPED;
   graph_snapshot = inactive_view;
   gint64 previous_missing = graph_missing_since[0];
   graph_missing_since[0] = g_get_monotonic_time() - (60 * G_USEC_PER_SEC);
   routing_show_inactive_blocks = TRUE;
   assert(routing_pcm_node_visible(&graph_snapshot->nodes[0]));
   routing_show_inactive_blocks = FALSE;
   assert(!routing_pcm_node_visible(&graph_snapshot->nodes[0]));
   /* Hidden blocks still reserve their exact location for later restarts. */
   assert(routing_pcm_node_reserved(&graph_snapshot->nodes[0]));
   routing_show_inactive_blocks = TRUE;
   /* Explicit Delete can retire an offline placeholder and its intended
    * cables, but must refuse to delete a live worker via the view model. */
   inactive_view->node_count = 2;
   rr_ag_view_node_t *live = &inactive_view->nodes[1];
   g_strlcpy(live->id, "test.running.audio", sizeof(live->id));
   live->type = RR_AG_SOURCE;
   live->health = RR_AG_HEALTHY;
   inactive_view->link_count = 1;
   inactive_view->links[0].src = 0;
   inactive_view->links[0].dst = 1;
   inactive_view->links[0].kind = RR_AG_NORMAL;
   graph_missing_since[1] = 0;
   assert(!routing_forget_inactive_block("test.running.audio"));
   assert(routing_forget_inactive_block("test.inactive.audio"));
   assert(graph_snapshot->node_count == 1 && graph_snapshot->link_count == 0);
   assert(!strcmp(graph_snapshot->nodes[0].id, "test.running.audio"));
   g_free(graph_snapshot);
   graph_missing_since[0] = previous_missing;
   graph_snapshot = saved_view;


   /* A wire is requested by stable endpoint identity, not by a process-local
    * client-rx index. Reconnect, refresh, and deletion must not duplicate or
    * resurrect that request. */
   GPtrArray *prior_intents = routing_wire_intents;
   routing_wire_intents = NULL;
   rr_audio_graph_snapshot_t *intent_graph = g_new0(rr_audio_graph_snapshot_t, 1);
   intent_graph->node_count = 2;
   g_strlcpy(intent_graph->nodes[0].id, "client-rx-12", sizeof(intent_graph->nodes[0].id));
   g_strlcpy(intent_graph->nodes[0].stream_profile, "rplywv00", sizeof(intent_graph->nodes[0].stream_profile));
   g_strlcpy(intent_graph->nodes[0].stream_room, "#rig0", sizeof(intent_graph->nodes[0].stream_room));
   g_strlcpy(intent_graph->nodes[1].id, "rx.mix", sizeof(intent_graph->nodes[1].id));
   intent_graph->links[0] = (rr_ag_view_link_t){.src = 0, .dst = 1,
      .kind = RR_AG_NORMAL, .src_channels = 1, .dst_channels = 1, .channels = 1};
   intent_graph->link_count = 1;
   routing_intent_add(intent_graph, &intent_graph->links[0]);
   assert(routing_wire_intents && routing_wire_intents->len == 1);
   GKeyFile *wire_file = g_key_file_new();
   routing_intents_save(wire_file);
   g_ptr_array_set_size(routing_wire_intents, 0);
   routing_intents_restore(wire_file, intent_graph);
   assert(routing_wire_intents->len == 1);
   g_key_file_unref(wire_file);
   g_strlcpy(intent_graph->nodes[0].id, "client-rx-83", sizeof(intent_graph->nodes[0].id));
   intent_graph->link_count = 0;
   rr_audio_graph_snapshot_t *wire_runtime = g_new0(rr_audio_graph_snapshot_t, 1);
   wire_runtime->node_count = 2;
   memcpy(wire_runtime->nodes, intent_graph->nodes, 2 * sizeof(intent_graph->nodes[0]));
   routing_intents_merge(intent_graph, wire_runtime);
   assert(intent_graph->link_count == 1);
   assert(((routing_wire_intent_t *)g_ptr_array_index(routing_wire_intents, 0))->pending);
   routing_intents_merge(intent_graph, wire_runtime);
   assert(intent_graph->link_count == 1);
   assert(((routing_wire_intent_t *)g_ptr_array_index(routing_wire_intents, 0))->pending);
   wire_runtime->links[0] = intent_graph->links[0];
   wire_runtime->link_count = 1;
   routing_intents_merge(intent_graph, wire_runtime);
   assert(!((routing_wire_intent_t *)g_ptr_array_index(routing_wire_intents, 0))->pending);
   routing_intent_remove(intent_graph, &intent_graph->links[0]);
   assert(routing_wire_intents->len == 0);
   intent_graph->link_count = 0;
   wire_runtime->link_count = 0;
   routing_intents_merge(intent_graph, wire_runtime);
   assert(intent_graph->link_count == 0);
   g_free(wire_runtime);
   g_free(intent_graph);
   g_ptr_array_unref(routing_wire_intents);
   routing_wire_intents = prior_intents;

   /* An unknown plugin kind has no bespoke GTK type case: the typed
    * descriptor controls its named socket order, payload and direction. */
   rr_audio_graph_snapshot_t *prior_plugin_view = graph_snapshot;
   rr_audio_graph_snapshot_t *plugin_view = g_new0(rr_audio_graph_snapshot_t, 1);
   plugin_view->node_count = 2;
   g_strlcpy(plugin_view->nodes[0].id, "plugin.generator", sizeof(plugin_view->nodes[0].id));
   g_strlcpy(plugin_view->nodes[1].id, "plugin.receiver", sizeof(plugin_view->nodes[1].id));
   plugin_view->typed_port_count = 5;
   plugin_view->typed_ports[0] = (rr_ag_view_port_t){
      .node = 0, .socket_id = 71, .signal_type = RR_SIGNAL_IQ, .output = TRUE};
   g_strlcpy(plugin_view->typed_ports[0].label, "IQ", sizeof(plugin_view->typed_ports[0].label));
   plugin_view->typed_ports[1] = (rr_ag_view_port_t){
      .node = 0, .socket_id = 72, .signal_type = RR_SIGNAL_BOOL, .output = TRUE};
   plugin_view->typed_ports[2] = (rr_ag_view_port_t){
      .node = 0, .socket_id = 73, .signal_type = RR_SIGNAL_REAL, .output = TRUE};
   g_strlcpy(plugin_view->typed_ports[2].label, "I", sizeof(plugin_view->typed_ports[2].label));
   plugin_view->typed_ports[3] = (rr_ag_view_port_t){
      .node = 0, .socket_id = 74, .signal_type = RR_SIGNAL_REAL, .output = TRUE};
   g_strlcpy(plugin_view->typed_ports[3].label, "Q", sizeof(plugin_view->typed_ports[3].label));
   plugin_view->typed_ports[4] = (rr_ag_view_port_t){
      .node = 1, .socket_id = 499, .signal_type = RR_SIGNAL_IQ, .output = FALSE};
   graph_snapshot = plugin_view;
   guint count = 0;
   const rr_gtk_graph_port_t *plugin_ports = routing_plugin_descriptors(&plugin_view->nodes[0], &count);
   assert(plugin_ports && count == 4 && plugin_ports[0].output);
   assert(plugin_ports[0].signal == RR_GTK_GRAPH_SIGNAL_IQ &&
          !strcmp(plugin_ports[0].name, "IQ"));
   assert(plugin_ports[1].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN);
   assert(plugin_ports[2].signal == RR_GTK_GRAPH_SIGNAL_REAL &&
          plugin_ports[2].color_variant == RR_GTK_GRAPH_PORT_COLOR_I);
   assert(plugin_ports[3].signal == RR_GTK_GRAPH_SIGNAL_REAL &&
          plugin_ports[3].color_variant == RR_GTK_GRAPH_PORT_COLOR_Q);
   assert(routing_plugin_signal(RR_SIGNAL_REAL) == RR_GTK_GRAPH_SIGNAL_REAL);
   assert(routing_plugin_ordinal_signal(0, 0, FALSE) == RR_SIGNAL_IQ);
   assert(routing_plugin_ordinal_signal(0, 1, FALSE) == RR_SIGNAL_BOOL);
   assert(routing_plugin_ordinal_signal(0, 2, FALSE) == RR_SIGNAL_REAL);
   assert(routing_plugin_ordinal_signal(0, 3, FALSE) == RR_SIGNAL_REAL);
   assert(routing_plugin_ordinal_signal(1, 0, TRUE) == RR_SIGNAL_IQ);
   assert(routing_plugin_socket_position(0, 71) == 0);
   assert(routing_plugin_socket_position(0, 72) == 1);
   assert(routing_plugin_socket_position(0, 73) == 2);
   assert(routing_plugin_socket_position(0, 74) == 3);
   assert(routing_plugin_socket_position(1, 499) == 0);
   assert(routing_plugin_socket_position(1, 71) == -1);
   routing_position_t *pgen = routing_position("plugin.generator");
   routing_position_t *psink = routing_position("plugin.receiver");
   pgen->x = 100.;
   pgen->y = 100.;
   psink->x = 500.;
   psink->y = 100.;
   graph_missing_since[0] = graph_missing_since[1] = 0;
   routing_show_inactive_blocks = TRUE;
   gint found_node = -1, found_pin = -1;
   gboolean found_input = TRUE;
   assert(graph_port_at(pgen->x + plugin_ports[0].x,
                        pgen->y + plugin_ports[0].y,
                        &found_node, &found_pin, &found_input));
   assert(found_node == 0 && found_pin == 0 && !found_input);
   assert(graph_port_at(psink->x + RR_GTK_GRAPH_NODE_W * .09,
                        psink->y + 55.,
                        &found_node, &found_pin, &found_input));
   assert(found_node == -2 && found_pin == 0 && found_input);
   graph_snapshot = prior_plugin_view;
   g_free(plugin_view);

   /* Reentrant initialization must not create a second panel or event hooks. */
   GtkWidget *first_panel = routing_window;
   gtk_audio_routing_init();
   assert(routing_window == first_panel);

   gtk_volume_toggle();
   flush();
   assert(gtk_widget_get_visible(routing_window));
   gtk_volume_toggle();
   flush();
   assert(!gtk_widget_get_visible(routing_window));

   catalog[0] = (struct rrclient_rx_stream){.id = "rx1", .server = "first", .room = "#rig0", .uuid = "uuid1", .codec = "pc16", .output = 'S'};
   catalog_count = 1;
   unsigned before = writes;
   event_emit("client.audio.route.changed", NULL, NULL);
   flush();
   assert(writes == before);

   gtk_audio_routing_shutdown();
   assert(!routing_panel && !routing_window && !routing_watchdog_source);
   assert(!show_token && !snapshot_token && !graph_token && !routes_token);
   gtk_widget_destroy(main_window);
   main_window = main_notebook = NULL;
   puts("PASS: Routing volume panel init, toggle, event refresh and shutdown");
   return 0;
}
