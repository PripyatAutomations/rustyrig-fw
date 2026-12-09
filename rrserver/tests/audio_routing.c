// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <librustyaxe/logger.h>
/* Standalone headless routing test does not link the full logging runtime.
 * Production Log() lives in librustyaxe and is unchanged. */
void Log(logpriority_t priority, const char *subsys, const char *fmt, ...) {
   (void)priority;
   (void)subsys;
   (void)fmt;
}

#include "../audio.routing.h"

static void selected_device_inventory(void) {
   char *card_a = rr_audio_route_card_profile_key("alsa_card.usb-Test_Sound_Card");
   char *card_a2 = rr_audio_route_card_profile_key("alsa_card.usb-Test_Sound_Card");
   char *card_b = rr_audio_route_card_profile_key("alsa_card.pci-0000_00_1f.3");
   assert(card_a && card_a2 && card_b);
   assert(!strcmp(card_a, card_a2) && strcmp(card_a, card_b));
   assert(g_str_has_prefix(card_a, "audio.card-profile."));
   assert(!rr_audio_route_card_profile_key(""));
#ifndef USE_SQLITE
   bool selected = true;
   char mode[256] = "stale";
   assert(!rrserver_audio_card_get("alsa_card.usb-Test_Sound_Card", &selected, mode, sizeof(mode)));
   assert(!selected && !mode[0]);
   assert(!rrserver_audio_card_set("alsa_card.usb-Test_Sound_Card", true, "output:analog-stereo"));
   assert(!rrserver_audio_card_profile_setting(card_a));
#endif
   g_free(card_a);
   g_free(card_a2);
   g_free(card_b);
   /* One primary speaker and two secondary speakers still means three
    * visible physical endpoints; the duplicate is never a fourth. */
   GPtrArray *items = rr_audio_route_devices_collect("src.tone;mic.usb;src.tone", "speaker.a;speaker.b;speaker.c;speaker.b", "src.tone", "speaker.a");
   assert(items && items->len == 5);
   unsigned primary = 0, capture = 0, playback = 0;
   for (guint i = 0; i < items->len; i++) {
      const rr_audio_route_device_selection_t *ep = g_ptr_array_index(items, i);
      if (ep->primary) {
         primary++;
      }
      if (ep->capture) {
         capture++;
      } else {
         playback++;
      }
   }
   assert(primary == 2 && capture == 2 && playback == 3);
   g_ptr_array_unref(items);

   /* No 16- or 32-device ceiling: the inventory is allocated to fit the
    * user's selections, with the same semantics on server and client. */
   GString *names = g_string_new("");
   for (unsigned i = 0; i < 48; i++) {
      if (i) {
         g_string_append_c(names, ';');
      }
      g_string_append_printf(names, "speaker.%u", i);
   }
   items = rr_audio_route_devices_collect(NULL, names->str, NULL, "speaker.0");
   assert(items && items->len == 48);
   for (guint i = 0; i < items->len; i++) {
      const rr_audio_route_device_selection_t *ep = g_ptr_array_index(items, i);
      gchar *expected = g_strdup_printf("speaker.%u", i);
      assert(!strcmp(ep->name, expected));
      assert(ep->primary == (i == 0));
      g_free(expected);
   }
   g_ptr_array_unref(items);
   g_string_free(names, TRUE);
}
static void new_rig_default_chain_test(void) {
   const char *a = "8debe6b4-1b35-4101-904d-2e4e853d760b";
   const char *b = "c4135633-b71a-4f48-aaf2-62b824c39100";
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_t *parsed = g_new0(rr_audio_route_document_t, 1);
   assert(doc && parsed);
   rr_audio_route_document_init(doc);
   unsigned page1 = 0, page2 = 0;
   assert(rr_audio_route_document_provision_rig(doc, a, "rig1", &page1));
   assert(page1 == 1 && doc->rig_count == 1 && doc->page_count == 1);
   assert(doc->page_block_count == 0); /* Page 1 is the implicit default. */
   assert(doc->rigs[0].state.ptt_control_enabled);
   assert(doc->rigs[0].state.capture_to_rx && doc->rigs[0].state.remote_rx);
   assert(doc->rigs[0].state.tx_playback && doc->rigs[0].state.serial_rx);
   for (unsigned i = 0; i < RR_AUDIO_ROUTE_RIG_BLOCKS; i++)
      assert(doc->rigs[0].placed[i]);
   assert(rr_audio_route_page_of(doc, "rig1.backend") == page1);
   double backend_x = doc->rigs[0].x[0];
   assert(rr_audio_route_document_provision_rig(doc, a, "rig1", &page2));
   assert(page2 == page1 && doc->rig_count == 1 && doc->page_count == 1);
   assert(!rr_audio_route_document_provision_rig(doc, b, "illegal!alias", NULL));
   assert(doc->rig_count == 1 && doc->page_count == 1);
   assert(rr_audio_route_document_provision_rig(doc, b, "rig2", &page2));
   assert(page2 == 1 && doc->rig_count == 2 && doc->page_count == 1);
   assert(doc->rigs[0].x[0] == backend_x);
   assert(doc->rigs[1].y[0] > doc->rigs[0].y[0]);
   assert(rr_audio_route_page_of(doc, "rig2.control.ptt") == page2);
   g_strlcpy(doc->rigs[0].source_endpoint,"src.pink",sizeof(doc->rigs[0].source_endpoint));
   g_strlcpy(doc->rigs[0].sink_endpoint,"sink.null",sizeof(doc->rigs[0].sink_endpoint));
   g_strlcpy(doc->rigs[1].source_endpoint,"none",sizeof(doc->rigs[1].source_endpoint));
   assert(rr_audio_route_page_move(doc,"rig1.src.pink",page1));
   assert(rr_audio_route_page_move(doc,"rig1.sink.null",page1));
   char *snapshot = rr_audio_route_document_format(doc);
   assert(snapshot);
   assert(rr_audio_route_document_parse(snapshot, parsed, NULL, 0));
   assert(parsed->rig_count == 2 && parsed->page_count == 1);
   assert(!strcmp(parsed->rigs[0].source_endpoint,"src.pink"));
   assert(!strcmp(parsed->rigs[0].sink_endpoint,"sink.null"));
   assert(!strcmp(parsed->rigs[1].source_endpoint,"none"));
   assert(rr_audio_route_page_of(parsed,"rig1.src.pink")==page1);
   assert(rr_audio_route_page_of(parsed,"rig1.sink.null")==page1);
   assert(rr_audio_route_page_of(parsed, "rig2.backend") == page2);
   rr_audio_graph_t *combined = rr_audio_route_document_pcm_graph(parsed, 48000);
   assert(combined && rr_audio_graph_node_count(combined) == 20);
   assert(rr_audio_graph_link_count(combined) > 0);
   rr_audio_graph_free(combined);
   g_free(snapshot);
   g_free(parsed);
   g_free(doc);
}

static void virtual_sound_devices_test(void) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_t *loaded = g_new0(rr_audio_route_document_t, 1);
   assert(doc && loaded);
   rr_audio_route_document_init(doc);
   unsigned s0 = 999, s1 = 999, c0 = 999, c1 = 999;
   assert(rr_audio_route_document_add_virtual_sound(doc, "rrserver", &s0, &c0));
   assert(s0 == 0 && c0 == 0 && doc->capture_count == 1 && doc->sink_count == 1);
   assert(doc->captures[0].virtual_slot == 1);
   assert(!strcmp(doc->captures[0].name, "pulse:rrserver-dsp0-tx.monitor"));
   assert(!strcmp(doc->sinks[0].name, "pulse:rrserver-dsp0-rx-internal"));
   assert(rr_audio_route_document_add_virtual_sound(doc, "rrserver", &s1, &c1));
   assert(s1 == 1 && c1 == 1 && doc->captures[1].virtual_slot == 2);
   assert(!rr_audio_route_document_add_virtual_sound(doc, "untrusted/peer", NULL, NULL));
   char *snap = rr_audio_route_document_format(doc);
   assert(snap && strstr(snap, "virtual_slot=1") && strstr(snap, "virtual_slot=2"));
   assert(rr_audio_route_document_parse(snap, loaded, NULL, 0));
   assert(loaded->captures[0].virtual_slot == 1);
   assert(loaded->captures[1].virtual_slot == 2);
   assert(!strcmp(loaded->sinks[1].name, "pulse:rrserver-dsp1-rx-internal"));
   /* Any inconsistent name or slot must fail before a server tries
    * to create a Pulse module controlled by that persisted graph. */
   loaded->captures[0].virtual_slot = 999;
   assert(!rr_audio_route_document_format(loaded));
   loaded->captures[0].virtual_slot = 1;
   loaded->captures[1].virtual_slot = 1;
   assert(!rr_audio_route_document_format(loaded));
   g_free(snap);
   g_free(loaded);
   g_free(doc);
}
static void one_server_graph_test(void) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   assert(doc);
   rr_audio_route_document_init(doc);
   const char *a = "8debe6b4-1b35-4101-904d-2e4e853d760b";
   const char *b = "c4135633-b71a-4f48-aaf2-62b824c39100";
   rr_audio_route_rig_t *first = rr_audio_route_document_ensure(doc, a);
   rr_audio_route_rig_t *second = rr_audio_route_document_ensure(doc, b);
   assert(first && second);
   second->state.remote_rx = false;
   rr_audio_graph_t *graph = rr_audio_route_document_pcm_graph(doc, 48000);
   assert(graph);
   rr_audio_graph_snapshot_t *view = g_new0(rr_audio_graph_snapshot_t, 1);
   assert(view && rr_audio_graph_snapshot(graph, view));
   assert(view->node_count == 20);
   bool has_first = false, has_second = false, cross_rig = false;
   for (unsigned i = 0; i < view->node_count; i++) {
      if (g_str_has_prefix(view->nodes[i].id, a))
         has_first = true;
      if (g_str_has_prefix(view->nodes[i].id, b))
         has_second = true;
   }
   for (unsigned i = 0; i < view->link_count; i++) {
      const char *src = view->nodes[view->links[i].src].id;
      const char *dst = view->nodes[view->links[i].dst].id;
      if (g_str_has_prefix(src, a) && g_str_has_prefix(dst, b))
         cross_rig = true;
   }
   assert(has_first && has_second && !cross_rig);
   unsigned page = 0;
   assert(rr_audio_route_page_add(doc, "Test chains", "Layout does not change PCM", &page));
   assert(rr_audio_route_page_move(doc, "rig0.rx", page));
   rr_audio_graph_t *same_graph = rr_audio_route_document_pcm_graph(doc, 48000);
   assert(same_graph && rr_audio_graph_node_count(same_graph) == rr_audio_graph_node_count(graph));
   assert(rr_audio_graph_link_count(same_graph) == rr_audio_graph_link_count(graph));
   /* Server's public aggregate snapshot must come from its saved document,
    * not an unrelated per-rig GTK display graph. */
   char *saved = rr_audio_route_document_format(doc);
   assert(saved && rrserver_audio_routing_apply(saved));
   rr_audio_graph_snapshot_t *published = g_new0(rr_audio_graph_snapshot_t, 1);
   assert(published && rrserver_audio_routing_graph_snapshot_all(published));
   assert(published->node_count == 20);
   assert(published->link_count == rr_audio_graph_link_count(graph));
   g_free(published);
   g_free(saved);
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
   rr_audio_graph_free(graph);
   rr_audio_graph_free(same_graph);
   g_free(view);
   g_free(doc);
}

static void live_per_rig_routes(void) {
   const char *first = "8debe6b4-1b35-4101-904d-2e4e853d760b";
   const char *second = "c4135633-b71a-4f48-aaf2-62b824c39100";
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(doc);
   /* Auto-routing provisions a complete RX chain for any new slice,
    * including one introduced after a different slice was edited. */
   for (unsigned edge = 0; edge < 3; edge++) {
      assert(rr_audio_route_document_sdr_edge(doc, "sdr0.slice0", edge));
   }
   /* Independent SDR slice patchbay rows persist all four positions and
    * all three executable RX cable states; unrelated slices are unchanged. */
   rr_audio_route_sdr_t *sdr0 = rr_audio_route_document_sdr(doc, "sdr0.slice0", true);
   rr_audio_route_sdr_t *sdr1 = rr_audio_route_document_sdr(doc, "sdr0.slice1", true);
   assert(sdr0 && sdr1 && sdr0 != sdr1);
   for (unsigned edge = 0; edge < 3; edge++) {
      assert(sdr0->edges[edge] && sdr1->edges[edge]);
   }
   sdr0->edges[1] = false;
   g_strlcpy(sdr0->frequency_source_rig, "a1234567-1234-1234-1234-123456789abc", sizeof(sdr0->frequency_source_rig));
   sdr0->placed[0] = true;
   sdr0->x[0] = 155.;
   sdr0->y[0] = 731.;
   sdr0->placed[2] = true;
   sdr0->x[2] = 640.;
   sdr0->y[2] = 822.;
   sdr1->edges[2] = false;
   assert(!rr_audio_route_document_sdr_edge(doc, "sdr0.slice0", 1));
   assert(rr_audio_route_document_sdr_edge(doc, "sdr0.slice1", 1));
   char *sdr_snapshot = rr_audio_route_document_format(doc);
   assert(sdr_snapshot);
   rr_audio_route_document_t *sdr_restored = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(sdr_snapshot, sdr_restored, NULL, 0));
   rr_audio_route_sdr_t *sdr0_again = rr_audio_route_document_sdr(sdr_restored, "sdr0.slice0", false);
   rr_audio_route_sdr_t *sdr1_again = rr_audio_route_document_sdr(sdr_restored, "sdr0.slice1", false);
   assert(sdr0_again && sdr1_again);
   assert(!sdr0_again->edges[1] && sdr0_again->edges[0] && sdr0_again->edges[2]);
   assert(!strcmp(sdr0_again->frequency_source_rig, "a1234567-1234-1234-1234-123456789abc"));
   assert(!sdr1_again->frequency_source_rig[0]);
   assert(sdr0_again->placed[0] && sdr0_again->x[0] == 155. && sdr0_again->y[0] == 731.);
   assert(sdr0_again->placed[2] && sdr0_again->x[2] == 640. && sdr0_again->y[2] == 822.);
   assert(!sdr1_again->edges[2] && sdr1_again->edges[1]);
   /* A third, newly configured slice inherits the default chain while
    * explicit cable disconnects on earlier slices remain untouched. */
   rr_audio_route_sdr_t *fresh = rr_audio_route_document_sdr(sdr_restored, "sdr0.slice2", true);
   assert(fresh);
   for (unsigned edge = 0; edge < 3; edge++) {
      assert(fresh->edges[edge]);
   }
   assert(!rr_audio_route_document_sdr_edge(sdr_restored, "sdr0.slice0", 1));
   assert(!rr_audio_route_document_sdr_edge(sdr_restored, "sdr0.slice1", 2));
   g_free(sdr_restored);
   g_free(sdr_snapshot);
   /* HEAD is the only supported deployment: one strict v5 graph schema.
    * Old snapshots fail cleanly instead of carrying a migration parser. */
   char schema_error[256] = {0};
   rr_audio_route_document_t *defaults = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(rrserver_audio_routing_default(), defaults, schema_error, sizeof(schema_error)));
   assert(defaults->defaults.remote_rx && defaults->defaults.tx_playback);
   /* File-only deployment must use the exact strict runtime v6 parser. */
   gchar *file_snapshot = NULL;
   assert(g_file_get_contents("config/examples/server-audio-routing-v6.ini", &file_snapshot, NULL, NULL));
   assert(rr_audio_route_document_parse(file_snapshot, defaults, schema_error, sizeof(schema_error)));
   assert(defaults->defaults.capture_to_rx && defaults->defaults.tx_playback);
   g_free(file_snapshot);
   char *prior = g_strdup(rrserver_audio_routing_default());
   char *version = strstr(prior, "version=6");
   assert(version);
   memcpy(version + 8, "4", 1);
   assert(!rr_audio_route_document_parse(prior, defaults, schema_error, sizeof(schema_error)));
   g_free(prior);
   g_free(defaults);
   rr_audio_route_rig_t *rig = rr_audio_route_document_ensure(doc, first);
   assert(rig);
   rig->capture_channel = 2; /* right channel of shared stereo capture */
   rig->state.capture_to_rx = false;
   rig->state.remote_rx = false;
   rig->state.serial_rx = true;
   rig->state.tx_playback = false;
   rig->state.talkback_to_codec = false;
   rig->state.talkback_to_serial = true;
   rig->state.capture_monitor = true;
   rig->state.aux_to_playback = true;
   rr_audio_route_modem_t *worker = rr_audio_route_document_modem(doc, first, "test-fwdsp", true);
   assert(worker);
   worker->network = false;
   worker->playback = true;
   worker->hq_input = false; /* native APRS9600 graph cable disabled */
   worker->placed = true;
   worker->x = 1500.25;
   worker->y = 492.75;
   rig->state.serial_gain_percent = 145;
   snprintf(rig->capture_device, sizeof(rig->capture_device), "alsa_input.rig0");
   snprintf(rig->playback_device, sizeof(rig->playback_device), "alsa_output.rig0");
   rig->playback_channels = 6;
   rig->playback_left_channel = 4;
   rig->playback_right_channel = 5;
   /* Physical speaker is a graph-owned endpoint, not a rig property.
    * Two wires from the same HQ mixer may reach independent sink lanes. */
   doc->sink_count = 1;
   rr_audio_route_sink_node_t *sink = &doc->sinks[0];
   g_strlcpy(sink->name, "alsa_output.shared_51", sizeof(sink->name));
   sink->sample_rate_hz = 48000;
   sink->channels = 6;
   sink->x = 1250.;
   sink->y = 360.;
   doc->sink_edge_count = 2;
   for (unsigned i = 0; i < 2; i++) {
      rr_audio_route_sink_edge_t *edge = &doc->sink_edges[i];
      g_strlcpy(edge->rig_uuid, first, sizeof(edge->rig_uuid));
      edge->source_channel = i;
      edge->sink_index = 0;
      edge->sink_channel = i ? 5 : 4;
      edge->gain_percent = 100;
   }
   /* Independent physical microphone feeds rig HQ mixer channel by cable;
    * no implicit PTT, modem or TX connection. */
   doc->capture_count = 1;
   rr_audio_route_capture_node_t *mic = &doc->captures[0];
   g_strlcpy(mic->name, "alsa:hw:2,0", sizeof(mic->name));
   mic->sample_rate_hz = 48000;
   mic->channels = 2;
   mic->sink_ref = 1; /* One card block exposes both capture and playback. */
   mic->x = 80.;
   mic->y = 720.;
   doc->capture_edge_count = 2;
   for (unsigned i = 0; i < 2; i++) {
      rr_audio_route_capture_edge_t *edge = &doc->capture_edges[i];
      edge->capture_index = 0;
      edge->source_channel = i;
      edge->target_channel = i;
      edge->gain_percent = 100;
      g_strlcpy(edge->rig_uuid, first, sizeof(edge->rig_uuid));
   }
   rig->placed[0] = true;
   rig->x[0] = 271.5;
   rig->y[0] = 116.25;
   char *text = rr_audio_route_document_format(doc);
   assert(text && strstr(text, "version=6"));
   rr_audio_route_document_t *parsed = g_new0(rr_audio_route_document_t, 1);
   char error[256];
   assert(rr_audio_route_document_parse(text, parsed, error, sizeof(error)));
   assert(parsed->rig_count == 1);
   assert(!parsed->rigs[0].state.talkback_to_codec);
   assert(parsed->rigs[0].state.talkback_to_serial);
   assert(parsed->rigs[0].state.capture_monitor);
   assert(parsed->rigs[0].state.aux_to_playback);
   assert(parsed->defaults.playback_to_device);
   assert(parsed->rigs[0].state.playback_to_device);
   assert(strstr(text, "playback_to_device=true"));
   parsed->rigs[0].state.playback_to_device = false;
   char *disconnected = rr_audio_route_document_format(parsed);
   assert(disconnected && strstr(disconnected, "playback_to_device=false"));
   rr_audio_route_document_t *disconnected_doc = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(disconnected, disconnected_doc, error, sizeof(error)));
   assert(!disconnected_doc->rigs[0].state.playback_to_device);
   g_free(disconnected_doc);
   g_free(disconnected);
   parsed->rigs[0].state.playback_to_device = true;
   assert(parsed->modem_count == 1);
   assert(!strcmp(parsed->modems[0].name, "test-fwdsp"));
   assert(!parsed->modems[0].network && parsed->modems[0].playback);
   assert(parsed->modems[0].placed && parsed->modems[0].x == 1500.25 && parsed->modems[0].y == 492.75);
   assert(rrserver_audio_routing_needs_engine(text));
   /* v5 snapshots without coordinates still parse. A layout-only worker
    * inherits current routing even after the rig's routes change. */
   rr_audio_route_modem_t *layout = rr_audio_route_document_modem(parsed, first, "sdr.rtl0", true);
   assert(layout);
   layout->inherit_routing = true;
   layout->placed = true;
   layout->x = 1730.5;
   layout->y = 650.25;
   char *position_snapshot = rr_audio_route_document_format(parsed);
   assert(position_snapshot && strstr(position_snapshot, "inherit_routing=true"));
   rr_audio_route_document_t *position_parsed = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(position_snapshot, position_parsed, error, sizeof(error)));
   rr_audio_route_modem_t *roundtrip = rr_audio_route_document_modem(position_parsed, first, "sdr.rtl0", false);
   assert(roundtrip && roundtrip->placed && roundtrip->inherit_routing && roundtrip->x == 1730.5 && roundtrip->y == 650.25);
   bool network = false, playback = false;
   position_parsed->rigs[0].state.aux_to_transport = false;
   position_parsed->rigs[0].state.aux_to_playback = false;
   rr_audio_route_document_modem_state(position_parsed, first, "sdr.rtl0", &network, &playback);
   assert(!network && !playback);
   rr_audio_route_document_modem_state(position_parsed, first, "test-fwdsp", &network, &playback);
   assert(!network && playback);
   assert(!rr_audio_route_document_modem_hq_input(position_parsed, first, "test-fwdsp"));
   assert(rr_audio_route_document_modem_hq_input(position_parsed, first, "nonexistent-worker"));
   roundtrip->x = 100001.;
   assert(rr_audio_route_document_format(position_parsed) == NULL);
   roundtrip->x = 1730.5;
   char *missing_y = g_strdup(position_snapshot);
   char *pos_group = strstr(missing_y, "inherit_routing=true");
   assert(pos_group);
   char *ykey = strstr(pos_group, "y=");
   assert(ykey);
   char *next_line = strchr(ykey, '\n');
   assert(next_line);
   memmove(ykey, next_line + 1, strlen(next_line + 1) + 1);
   assert(!rr_audio_route_document_parse(missing_y, position_parsed, error, sizeof(error)));
   g_free(missing_y);
   g_free(position_parsed);
   g_free(position_snapshot);
   assert(parsed->rigs[0].placed[0] && parsed->rigs[0].x[0] == 271.5);
   assert(!strcmp(parsed->rigs[0].capture_device, "alsa_input.rig0"));
   assert(parsed->rigs[0].capture_channel == 2);
   assert(strstr(text, "capture_channel=1"));
   assert(rrserver_audio_routing_capture_channel(first) == -1);
   assert(!strcmp(parsed->rigs[0].playback_device, "alsa_output.rig0"));
   assert(parsed->rigs[0].playback_channels == 6 && parsed->rigs[0].playback_left_channel == 4 && parsed->rigs[0].playback_right_channel == 5);
   assert(parsed->capture_count == 1 && parsed->capture_edge_count == 2);
   assert(parsed->captures[0].sink_ref == 1); /* single bidirectional block */
   assert(!strcmp(parsed->captures[0].name, "alsa:hw:2,0"));
   assert(parsed->captures[0].channels == 2);
   assert(parsed->capture_edges[1].source_channel == 1 && parsed->capture_edges[1].target_channel == 1);
   assert(parsed->sink_count == 1 && parsed->sink_edge_count == 2);
   assert(!strcmp(parsed->sinks[0].name, "alsa_output.shared_51"));
   assert(parsed->sinks[0].channels == 6 && parsed->sinks[0].sample_rate_hz == 48000);
   assert(parsed->sink_edges[0].sink_channel == 4 && parsed->sink_edges[1].sink_channel == 5);
   /* Old v5 snapshots with speaker-only nodes should gain one output-only
    * unified sound-card node without losing any existing PCM sink cables. */
   rr_audio_route_document_t *old_speaker = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(old_speaker);
   old_speaker->sink_count = old_speaker->sink_edge_count = 1;
   old_speaker->sinks[0] = doc->sinks[0];
   old_speaker->sink_edges[0] = doc->sink_edges[0];
   char *old_speaker_text = rr_audio_route_document_format(old_speaker);
   assert(old_speaker_text && !strstr(old_speaker_text, "[capture.0]"));
   rr_audio_route_document_t *upgraded = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(old_speaker_text, upgraded, error, sizeof(error)));
   assert(upgraded->capture_count == 1 && upgraded->sink_count == 1 && upgraded->sink_edge_count == 1 && upgraded->captures[0].sink_ref == 1 &&
          upgraded->captures[0].channels == 0 && !upgraded->captures[0].name[0] && upgraded->sink_edges[0].sink_index == 0);
   char *upgraded_text = rr_audio_route_document_format(upgraded);
   assert(upgraded_text);
   rr_audio_route_document_t *upgraded_twice = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(upgraded_text, upgraded_twice, error, sizeof(error)));
   assert(upgraded_twice->capture_count == 1 && upgraded_twice->sink_edge_count == 1);
   g_free(upgraded_twice);
   g_free(upgraded_text);
   g_free(upgraded);
   g_free(old_speaker_text);
   g_free(old_speaker);
   /* Standalone input-only cards also roundtrip without a dummy speaker. */
   rr_audio_route_document_t *mic_only = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(mic_only);
   mic_only->capture_count = mic_only->capture_edge_count = 1;
   mic_only->captures[0] = doc->captures[0];
   mic_only->captures[0].sink_ref = 0;
   mic_only->capture_edges[0] = doc->capture_edges[0];
   char *mic_only_text = rr_audio_route_document_format(mic_only);
   assert(mic_only_text);
   rr_audio_route_document_t *mic_only_parsed = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(mic_only_text, mic_only_parsed, error, sizeof(error)));
   assert(mic_only_parsed->capture_count == 1 && !mic_only_parsed->captures[0].sink_ref && mic_only_parsed->captures[0].channels == 2);
   g_free(mic_only_parsed);
   g_free(mic_only_text);
   g_free(mic_only);
   assert(rrserver_audio_routing_devices_changed(text));
   assert(rrserver_audio_routing_apply(text));
   assert(rrserver_audio_routing_has_physical_cards());
   /* A configured but disconnected sound card still makes the graph the
    * owner of hardware. No implicit physical path is created for a rig. */
   rr_audio_route_document_t *unwired = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(text, unwired, NULL, 0));
   unwired->capture_edge_count = unwired->sink_edge_count = 0;
   char *unwired_text = rr_audio_route_document_format(unwired);
   assert(unwired_text && rrserver_audio_routing_apply(unwired_text));
   assert(rrserver_audio_routing_has_physical_cards());
   /* Device-selection metadata remains saved when cables are removed;
    * the graph owns the devices but the edge sets themselves stay empty. */
   assert(unwired->capture_edge_count == 0 && unwired->sink_edge_count == 0);
   char endpoint_name[256];
   assert(rrserver_audio_routing_device_for_rig(first, true, endpoint_name, sizeof(endpoint_name)));
   assert(rrserver_audio_routing_device_for_rig(first, false, endpoint_name, sizeof(endpoint_name)));
   g_free(unwired_text);
   g_free(unwired);
   assert(rrserver_audio_routing_apply(text));
   /* An authorized PTT edge may only inhibit TX. Disconnecting the
    * control cable must be reflected in the running per-rig policy. */
   assert(rrserver_audio_routing_ptt_allowed(first));
   assert(!rrserver_audio_routing_ptt_allowed(NULL));
   parsed->rigs[0].state.ptt_control_enabled = false;
   char *ptt_disconnected = rr_audio_route_document_format(parsed);
   assert(ptt_disconnected);
   assert(rrserver_audio_routing_ptt_changed(ptt_disconnected));
   assert(rrserver_audio_routing_apply(ptt_disconnected));
   assert(!rrserver_audio_routing_ptt_allowed(first));
   assert(rrserver_audio_routing_ptt_allowed(second));
   assert(!rrserver_audio_routing_ptt_changed(ptt_disconnected));
   parsed->rigs[0].state.ptt_control_enabled = true;
   assert(rrserver_audio_routing_ptt_changed(text));
   assert(rrserver_audio_routing_apply(text));
   assert(rrserver_audio_routing_ptt_allowed(first));
   g_free(ptt_disconnected);
   assert(rrserver_audio_routing_capture_channel(first) == 1);
   assert(!rrserver_audio_routing_devices_changed(text));
   parsed->rigs[0].capture_channel = 1;
   char *left_capture = rr_audio_route_document_format(parsed);
   assert(left_capture && rrserver_audio_routing_devices_changed(left_capture));
   g_free(left_capture);
   parsed->rigs[0].capture_channel = 2;
   parsed->rigs[0].capture_channel = 3;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->rigs[0].capture_channel = 2;
   char *invalid_capture = g_strdup(text);
   char *capture_key = strstr(invalid_capture, "capture_channel=1");
   assert(capture_key);
   capture_key[strlen("capture_channel=")] = '2';
   assert(!rr_audio_route_document_parse(invalid_capture, parsed, error, sizeof(error)));
   g_free(invalid_capture);
   unsigned channels = 0, left = 0, right = 0;
   assert(rrserver_audio_routing_playback_layout(first, &channels, &left, &right));
   assert(channels == 6 && left == 4 && right == 5);
   assert(!rrserver_audio_routing_playback_layout(second, &channels, &left, &right));
   parsed->rigs[0].playback_right_channel = 3;
   char *changed_layout = rr_audio_route_document_format(parsed);
   assert(changed_layout);
   assert(rrserver_audio_routing_devices_changed(changed_layout));
   g_free(changed_layout);
   parsed->rigs[0].playback_right_channel = 5;
   parsed->sink_edges[0].sink_channel = 6;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->sink_edges[0].sink_channel = 4;
   parsed->sink_edges[1].source_channel = 0;
   parsed->sink_edges[1].sink_channel = 4;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->sink_edges[1].source_channel = 1;
   parsed->sink_edges[1].sink_channel = 5;
   parsed->capture_edges[0].source_channel = 2;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->capture_edges[0].source_channel = 0;
   parsed->capture_edges[0].gain_percent = 201;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->capture_edges[0].gain_percent = 100;
   parsed->capture_edges[1].target_channel = 0;
   parsed->capture_edges[1].source_channel = 0;
   assert(rr_audio_route_document_format(parsed) == NULL); /* duplicate cable */
   parsed->capture_edges[1].target_channel = 1;
   parsed->capture_edges[1].source_channel = 1;
   parsed->captures[0].channels = 3;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->captures[0].channels = 2;
   parsed->captures[0].sink_ref = 2;
   assert(rr_audio_route_document_format(parsed) == NULL);
   parsed->captures[0].sink_ref = 1;
   parsed->captures[0].x = 95.; /* layout does not reopen a device */
   char *mic_moved = rr_audio_route_document_format(parsed);
   assert(mic_moved && !rrserver_audio_routing_devices_changed(mic_moved));
   g_free(mic_moved);
   parsed->captures[0].x = 80.;
   parsed->capture_edges[1].gain_percent = 80;
   char *mic_gain = rr_audio_route_document_format(parsed);
   assert(mic_gain && rrserver_audio_routing_devices_changed(mic_gain));
   g_free(mic_gain);
   parsed->capture_edges[1].gain_percent = 100;
   char chosen[256];
   assert(rrserver_audio_routing_device_for_rig(first, true, chosen, sizeof(chosen)));
   assert(!strcmp(chosen, "alsa_input.rig0"));
   assert(rrserver_audio_routing_device_for_rig(first, false, chosen, sizeof(chosen)));
   assert(!strcmp(chosen, "alsa_output.rig0"));
   assert(!rrserver_audio_routing_device_for_rig(second, true, chosen, sizeof(chosen)));
   rrserver_audio_route_t actual = rrserver_audio_routing_current_rig(first);
   /* A graph-owned microphone cable enables its RX PCM leg even if the
    * obsolete rig-owned capture flag is disabled. Other route flags,
    * especially TX/PTT, remain unchanged. */
   assert(actual.capture_to_rx && !actual.remote_rx && actual.serial_rx);
   assert(!actual.tx_playback && actual.serial_gain_percent == 145);
   assert(!actual.talkback_to_codec && actual.talkback_to_serial);
   assert(actual.capture_monitor && actual.aux_to_playback);
   rr_audio_route_matrix_t playback_routes;
   assert(rrserver_audio_routing_plan_rig(first, &playback_routes));
   assert(rr_audio_route_matrix_connected(&playback_routes, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_PLAYBACK));
   assert(rrserver_audio_routing_plan_modem(first, "test-fwdsp", &playback_routes));
   assert(!rr_audio_route_matrix_connected(&playback_routes, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_TRANSPORT));
   assert(rr_audio_route_matrix_connected(&playback_routes, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_PLAYBACK));
   assert(rrserver_audio_routing_plan_modem(first, "other-worker", &playback_routes));
   actual = rrserver_audio_routing_current_rig(second);
   assert(actual.capture_to_rx && actual.remote_rx && actual.tx_playback);
   assert(!actual.aux_to_playback);
   char *snapshot = rrserver_audio_routing_snapshot();
   assert(snapshot && strstr(snapshot, first));
   g_free(snapshot);
   /* A per-worker network feedback loop must fail the same validation
    * as a rig-wide loop, without replacing the last known good graph. */
   parsed->modems[0].network = true;
   char *worker_cycle = rr_audio_route_document_format(parsed);
   assert(worker_cycle);
   assert(!rrserver_audio_routing_document_validate(worker_cycle, error, sizeof(error)));
   assert(!rrserver_audio_routing_apply(worker_cycle));
   g_free(worker_cycle);
   parsed->modems[0].network = false;
   /* Unknown or dangerous edge keys must not be accepted or take effect. */
   char *invalid = g_strconcat(text, "\n[rig.", second, "]\nrig.rx -> rig.tx=true\n", NULL);
   assert(!rrserver_audio_routing_document_validate(invalid, error, sizeof(error)));
   assert(!rrserver_audio_routing_apply(invalid));
   g_free(invalid);
   actual = rrserver_audio_routing_current_rig(first);
   assert(!actual.tx_playback);
   invalid = g_strdup(text);
   char *field = strstr(invalid, "serial_gain_percent=145");
   assert(field);
   memcpy(field + 20, "999", 3);
   assert(!rr_audio_route_document_parse(invalid, parsed, error, sizeof(error)));
   g_free(invalid);
   snprintf(rig->capture_device, sizeof(rig->capture_device), "none");
   assert(rr_audio_route_document_format(doc) == NULL);
   snprintf(rig->capture_device, sizeof(rig->capture_device), "alsa_input.rig0");
   rig->playback_right_channel = 6;
   assert(rr_audio_route_document_format(doc) == NULL);
   rig->playback_right_channel = 5;
   invalid = g_strconcat(text, "playback_left_channel=99\n", NULL);
   assert(!rr_audio_route_document_parse(invalid, parsed, error, sizeof(error)));
   g_free(invalid);
   g_free(text);
   g_free(parsed);
   g_free(doc);
   /* Two rig backends can route their observed VFOs without exposing PTT.
    * A frequency/mode cycle is invalid and cannot be persisted. */
   rr_audio_route_document_t *controls = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(controls);
   rr_audio_route_rig_t *rig_a = rr_audio_route_document_ensure(controls, first);
   rr_audio_route_rig_t *rig_b = rr_audio_route_document_ensure(controls, second);
   assert(rig_a && rig_b);
   g_strlcpy(rig_b->frequency_source_rig, first, sizeof(rig_b->frequency_source_rig));
   g_strlcpy(rig_b->mode_source_rig, first, sizeof(rig_b->mode_source_rig));
   char *wires = rr_audio_route_document_format(controls);
   assert(wires);
   rr_audio_route_document_t *reloaded = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(wires, reloaded, NULL, 0));
   rr_audio_route_rig_t *read_b = NULL;
   for (unsigned i = 0; i < reloaded->rig_count; i++) {
      if (!strcmp(reloaded->rigs[i].uuid, second)) {
         read_b = &reloaded->rigs[i];
         break;
      }
   }
   assert(read_b && !strcmp(read_b->frequency_source_rig, first) && !strcmp(read_b->mode_source_rig, first));
   g_strlcpy(rig_a->frequency_source_rig, second, sizeof(rig_a->frequency_source_rig));
   assert(!rr_audio_route_document_format(controls));
   g_strlcpy(rig_a->frequency_source_rig, "", sizeof(rig_a->frequency_source_rig));
   g_strlcpy(rig_a->mode_source_rig, second, sizeof(rig_a->mode_source_rig));
   assert(!rr_audio_route_document_format(controls));
   g_free(wires);
   g_free(reloaded);
   g_free(controls);
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
}
static void server_page_roundtrip(void) {
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_t *copy = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(doc);
   assert(doc->page_count == 1 && rr_audio_route_page_of(doc, "radio.rx") == 1);
   unsigned page = 0;
   assert(rr_audio_route_page_add(doc, "SDR", "Receiver processing", &page));
   assert(page == 2);
   assert(rr_audio_route_page_update(doc, page, "DSP", "Remote RX"));
   assert(rr_audio_route_page_move(doc, "radio.rx", page));
   assert(rr_audio_route_page_of(doc, "radio.rx") == page);
   assert(!rr_audio_route_page_move(doc, "radio.rx", 99));
   unsigned trunk = 0;
   assert(rr_audio_route_trunk_add(doc, page, 120., 220., &trunk));
   assert(trunk == 0 && doc->trunk_count == 1);
   assert(rr_audio_route_trunk_set_label(doc, trunk, "CAT control to rig"));
   assert(!rr_audio_route_trunk_set_label(doc, trunk, "bad\nlabel"));
   assert(!strcmp(doc->trunks[trunk].label, "CAT control to rig"));
   assert(doc->trunks[trunk].page[0] == page && doc->trunks[trunk].page[1] == page);
   assert(rr_audio_route_trunk_move(doc, trunk, 1, 1));
   assert(doc->trunks[trunk].page[0] == page && doc->trunks[trunk].page[1] == 1);
   assert(!rr_audio_route_trunk_move(doc, trunk, 1, 999));
   doc->trunks[trunk].circuits = 1;
   doc->trunks[trunk].channel[0].type = 3;
   doc->trunks[trunk].channel[0].direction = 1;
   strcpy(doc->trunks[trunk].channel[0].source, "radio.rx");
   doc->trunks[trunk].channel[0].source_pin = 1;
   char *snapshot = rr_audio_route_document_format(doc);
   assert(snapshot);
   char error[256];
   assert(rr_audio_route_document_parse(snapshot, copy, error, sizeof(error)));
   /* Cross-page trunks must pass both the editor parser and the real
    * rrserver APPLY validator, without changing PCM execution. */
   assert(rrserver_audio_routing_document_validate(snapshot, error, sizeof(error)));
   assert(copy->page_count == 2 && copy->next_page_id == 3);
   assert(!strcmp(copy->pages[1].title, "DSP"));
   assert(rr_audio_route_page_of(copy, "radio.rx") == page);
   assert(copy->trunk_count == 1 && copy->trunks[0].page[0] == page && copy->trunks[0].page[1] == 1);
   assert(!strcmp(copy->trunks[0].label, "CAT control to rig"));
   /* Legacy v5 trunks predate editable labels. */
   GKeyFile *legacy = g_key_file_new();
   assert(g_key_file_load_from_data(legacy, snapshot, -1, G_KEY_FILE_NONE, NULL));
   assert(g_key_file_remove_key(legacy, "trunk.0", "label", NULL));
   char *legacy_text = g_key_file_to_data(legacy, NULL, NULL);
   assert(legacy_text);
   rr_audio_route_document_t *legacy_doc = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(legacy_text, legacy_doc, error, sizeof(error)));
   assert(legacy_doc->trunk_count == 1 && !legacy_doc->trunks[0].label[0]);
   g_free(legacy_doc);
   g_free(legacy_text);
   g_key_file_unref(legacy);
   assert(!rr_audio_route_page_remove(copy, page, false));
   assert(!rr_audio_route_page_remove(copy, page, true)); /* other end is on Page 1 */
   assert(copy->page_count == 2 && copy->trunk_count == 1);
   assert(copy->trunks[0].circuits == 1 && !strcmp(copy->trunks[0].channel[0].source, "radio.rx"));
   /* An imported page-crossing physical cable cannot bypass trunks. */
   copy->trunks[0].page[0] = 1;
   char *bad_trunk = rr_audio_route_document_format(copy);
   assert(bad_trunk);
   rr_audio_route_document_t *invalid = g_new0(rr_audio_route_document_t, 1);
   assert(!rr_audio_route_document_parse(bad_trunk, invalid, error, sizeof(error)));
   assert(strstr(error, "trunk 0 circuit 0") && strstr(error, "radio.rx"));
   g_free(invalid);
   g_free(bad_trunk);
   copy->trunks[0].page[0] = page;
   assert(rr_audio_route_trunk_remove(copy, 0));
   assert(copy->trunk_count == 0);
   g_free(snapshot);
   assert(rr_audio_route_page_move(copy, "radio.rx", 1));
   assert(rr_audio_route_page_of(copy, "radio.rx") == 1);
   assert(rr_audio_route_page_remove(copy, page, false));
   assert(copy->page_count == 1);
   unsigned second_page = 0;
   assert(rr_audio_route_page_add(copy, "Delete test", "", &second_page));
   assert(rr_audio_route_page_move(copy, "rig0.backend", second_page));
   assert(!rr_audio_route_page_remove(copy, second_page, true)); /* protected rig */
   assert(copy->page_count == 2);
   assert(!rr_audio_route_page_add(copy, "bad\nname", "", &page));
   g_free(copy);
   g_free(doc);

   rr_audio_route_document_t *cards = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(cards);
   unsigned removable_page=0, virtual_slot=0, capture_index=0;
   assert(rr_audio_route_page_add(cards, "Temporary hardware", "", &removable_page));
   assert(rr_audio_route_document_add_virtual_sound(cards, "rrserver",
                                                      &virtual_slot, &capture_index));
   char card_id[128];
   g_snprintf(card_id, sizeof(card_id), "virtual:rrserver-dsp%u",
              cards->captures[capture_index].virtual_slot - 1u);
   assert(rr_audio_route_page_move(cards, card_id, removable_page));
   assert(!rr_audio_route_page_remove(cards, removable_page, false));
   assert(cards->capture_count == 1);
   assert(rr_audio_route_page_remove(cards, removable_page, true));
   assert(cards->page_count == 1 && cards->capture_count == 0 && cards->sink_count == 0);
   g_free(cards);
}
static void rig_delete_graph_test(void) {
   const char *a = "8debe6b4-1b35-4101-904d-2e4e853d760b";
   const char *b = "c4135633-b71a-4f48-aaf2-62b824c39100";
   rr_audio_route_document_t *doc = g_new0(rr_audio_route_document_t, 1);
   rr_audio_route_document_init(doc);
   assert(rr_audio_route_document_provision_rig(doc, a, "rig0", NULL));
   assert(rr_audio_route_document_provision_rig(doc, b, "rig1", NULL));
   g_strlcpy(doc->rigs[1].frequency_source_rig, a,
             sizeof(doc->rigs[1].frequency_source_rig));
   doc->capture_count = 1;
   g_strlcpy(doc->captures[0].name, "shared.microphone",
             sizeof(doc->captures[0].name));
   doc->captures[0].channels = 2;
   doc->captures[0].sample_rate_hz = 48000;
   doc->capture_edge_count = 2;
   for (unsigned i = 0; i < 2; i++) {
      doc->capture_edges[i].capture_index = 0;
      doc->capture_edges[i].gain_percent = 100;
      g_strlcpy(doc->capture_edges[i].rig_uuid, i ? b : a,
                sizeof(doc->capture_edges[i].rig_uuid));
   }
   doc->modem_count = 2;
   g_strlcpy(doc->modems[0].rig_uuid, a, sizeof(doc->modems[0].rig_uuid));
   g_strlcpy(doc->modems[0].name, "cw", sizeof(doc->modems[0].name));
   g_strlcpy(doc->modems[1].rig_uuid, b, sizeof(doc->modems[1].rig_uuid));
   g_strlcpy(doc->modems[1].name, "ft8", sizeof(doc->modems[1].name));
   assert(rr_audio_route_page_move(doc, "rig0.backend", 1));
   /* Deleting one owner must sever its circuits without destroying a
    * shared trunk or a different owner's connection to that trunk. */
   unsigned trunk = 0;
   assert(rr_audio_route_trunk_add(doc, 1, 140., 220., &trunk));
   doc->trunks[trunk].circuits = 2;
   doc->trunks[trunk].channel[0].type = 3;
   doc->trunks[trunk].channel[0].direction = 1;
   g_strlcpy(doc->trunks[trunk].channel[0].source, "rig0.src.rx",
             sizeof(doc->trunks[trunk].channel[0].source));
   doc->trunks[trunk].channel[0].source_pin = 1;
   doc->trunks[trunk].channel[1].type = 3;
   doc->trunks[trunk].channel[1].direction = 1;
   g_strlcpy(doc->trunks[trunk].channel[1].source, "rig1.src.rx",
             sizeof(doc->trunks[trunk].channel[1].source));
   doc->trunks[trunk].channel[1].source_pin = 1;
   assert(rr_audio_route_document_remove_rig(doc, a, "rig0"));
   assert(doc->trunk_count == 1 && doc->trunks[trunk].circuits == 2);
   assert(doc->trunks[trunk].channel[0].type == 3);
   assert(doc->trunks[trunk].channel[0].direction == 1);
   assert(!doc->trunks[trunk].channel[0].source[0]);
   assert(!strcmp(doc->trunks[trunk].channel[1].source, "rig1.src.rx"));
   assert(doc->rig_count == 1 && !strcmp(doc->rigs[0].uuid, b));
   assert(!doc->rigs[0].frequency_source_rig[0]);
   assert(doc->capture_count == 1 && doc->capture_edge_count == 1);
   assert(!strcmp(doc->capture_edges[0].rig_uuid, b));
   assert(doc->modem_count == 1 && !strcmp(doc->modems[0].rig_uuid, b));
   assert(!rr_audio_route_document_remove_rig(doc, a, "rig0"));
   char *text = rr_audio_route_document_format(doc);
   assert(text);
   rr_audio_route_document_t *parsed = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(text, parsed, NULL, 0));
   assert(parsed->rig_count == 1 && parsed->capture_count == 1);
   g_free(parsed);
   g_free(text);
   g_free(doc);
}
int main(void) {
   virtual_sound_devices_test();
   new_rig_default_chain_test();
   rig_delete_graph_test();
   one_server_graph_test();
   const char *first = "8debe6b4-1b35-4101-904d-2e4e853d760b";
   selected_device_inventory();
   server_page_roundtrip();
   live_per_rig_routes();
   rrserver_audio_route_t state;
   char error[256];
   assert(rrserver_audio_routing_parse(rrserver_audio_routing_default(), &state, error, sizeof(error)));
   assert(state.remote_rx && state.serial_rx);
   assert(state.capture_to_rx && state.tx_playback);
   assert(state.talkback_to_codec && !state.talkback_to_serial);
   assert(!state.capture_monitor);
   assert(state.remote_gain_percent == 100 && state.serial_gain_percent == 100);
   /* PCM is never reinterpreted as serial bytes. This optional sink
    * feeds only the virtual modem's existing audio input worker. */
   rr_audio_route_matrix_t matrix;
   assert(rr_audio_route_compile_matrix(&state, &matrix));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_TRANSPORT));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_MODEM_AUDIO));
   assert(!rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_MODEM_AUDIO));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_TRANSPORT));
   rr_audio_graph_t *fabric = rr_audio_route_fabric_create_rate(&state, 44100);
   assert(fabric && rr_audio_graph_node_count(fabric) == 10);
   /* A modem's PCM OUT is simply another audio producer. It begins
    * disconnected: a worker's output must never implicitly bypass a PTT
    * gate or feed itself. The graph supports normal tee/fan-out. */
   unsigned initial_links = rr_audio_graph_link_count(fabric);
   assert(rr_audio_graph_add_link(fabric, "aux.pcm.out", "transport.pcm.in", RR_AG_NORMAL));
   assert(rr_audio_graph_add_link(fabric, "aux.pcm.out", "playback.mix.16", RR_AG_NORMAL));
   assert(rr_audio_graph_link_count(fabric) == initial_links + 2);
   assert(!rr_audio_graph_add_link(fabric, "playback.mix.16", "aux.pcm.out", RR_AG_NORMAL));
   rr_audio_graph_free(fabric);
   assert(!rr_audio_route_fabric_create_rate(&state, 32000));
   /* The 16k modem source may feed HQ playback with one SRC. */
   state.aux_to_playback = true;
   assert(rr_audio_route_compile_matrix(&state, &matrix));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_PLAYBACK));
   fabric = rr_audio_route_fabric_create_rate(&state, 44100);
   assert(fabric);
   rr_audio_graph_snapshot_t *playback_view = g_new0(rr_audio_graph_snapshot_t, 1);
   assert(rr_audio_graph_snapshot(fabric, playback_view));
   bool found_aux = false, found_converter = false;
   for (unsigned i = 0; i < playback_view->link_count; i++) {
      const char *src = playback_view->nodes[playback_view->links[i].src].id;
      const char *dst = playback_view->nodes[playback_view->links[i].dst].id;
      if (!strcmp(src, "aux.pcm.out") && !strcmp(dst, "playback.mix.16")) {
         found_aux = true;
      }
      if (!strcmp(src, "playback.mix.16") && !strcmp(dst, "playback.src.hq")) {
         found_converter = true;
      }
   }
   assert(found_aux && found_converter);
   g_free(playback_view);
   rr_audio_graph_free(fabric);
   state.aux_to_playback = false;
   state.talkback_to_serial = true;
   state.capture_monitor = true;
   assert(rr_audio_route_compile_matrix(&state, &matrix));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_TRANSPORT, RR_AUDIO_ROUTE_SINK_MODEM_AUDIO));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_CAPTURE, RR_AUDIO_ROUTE_SINK_PLAYBACK));
   fabric = rr_audio_route_fabric_create_rate(&state, 48000);
   assert(fabric);
   rr_audio_graph_free(fabric);
   state.talkback_to_serial = false;
   state.capture_monitor = false;
   state.aux_to_transport = true;
   assert(rr_audio_route_compile_matrix(&state, &matrix));
   assert(rr_audio_route_matrix_connected(&matrix, RR_AUDIO_ROUTE_SOURCE_AUX_PCM, RR_AUDIO_ROUTE_SINK_TRANSPORT));
   fabric = rr_audio_route_fabric_create_rate(&state, 48000);
   assert(fabric);
   rr_audio_graph_free(fabric);
   state.talkback_to_serial = true;
   assert(!rr_audio_route_compile_matrix(&state, &matrix));
   assert(!rr_audio_route_fabric_create_rate(&state, 48000));
   state.talkback_to_serial = false;
   state.aux_to_transport = false;
   rr_audio_route_topology_t graph;
   assert(rr_audio_route_topology(&state, &graph));
   assert(graph.node_count == 5 && graph.edge_count == 4);
   rr_audio_route_execution_t execution = {0};
   assert(rr_audio_route_compile_execution(&state, &execution));
   assert(execution.remote_rx && execution.serial_rx);
   assert(execution.remote_gain_percent == 100);
   assert(execution.serial_gain_percent == 100);

   rr_audio_graph_t *validated = rr_audio_route_graph_create(&state);
   assert(validated);
   assert(rr_audio_graph_node_count(validated) == 5);
   assert(rr_audio_graph_link_count(validated) == 4);
   rr_audio_graph_snapshot_t *validated_view = g_new0(rr_audio_graph_snapshot_t, 1);
   assert(rr_audio_graph_snapshot(validated, validated_view));
   for (unsigned i = 0; i < validated_view->node_count; i++) {
      assert(validated_view->nodes[i].rate_hz == 16000);
      assert(!validated_view->nodes[i].resampling);
   }
   g_free(validated_view);
   rr_audio_graph_free(validated);
   assert(!strcmp(graph.nodes[0].id, "rig.rx"));
   assert(graph.edges[0].src == 0 && graph.edges[0].dst == 1);
   assert(graph.edges[2].src == 0 && graph.edges[2].dst == 3);
   /* Rig blocks have stable, shared, typed port descriptors. Their
    * presence never grants physical PTT or TX authority. */
   assert(rr_audio_route_rig_control_port_count() == 6);
   /* PCM belongs to independent codec and audio device blocks. */
   assert(rr_audio_route_rig_port_count(true, true) == 10);
   assert(rr_audio_route_rig_port_count(true, false) == 8);
   assert(rr_audio_route_rig_port_count(false, false) == 6);
   rr_audio_route_port_descriptor_t rig_port;
   assert(rr_audio_route_rig_port_at("rig-uuid", 0, true, true, &rig_port));
   assert(!strcmp(rig_port.block_id, "rig-uuid"));
   assert(!strcmp(rig_port.pin_id, "PTT"));
   assert(rig_port.signal == RR_AUDIO_ROUTE_PORT_BOOLEAN && !rig_port.output);
   assert(rr_audio_route_rig_port_at("rig-uuid", 1, true, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "COS") && rig_port.output);
   assert(rr_audio_route_rig_port_at("rig-uuid", 4, true, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "VFO_OUT") && rig_port.output && rig_port.signal == RR_AUDIO_ROUTE_PORT_NUMBER);
   assert(rr_audio_route_rig_port_at("rig-uuid", 5, true, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "MODE_OUT") && rig_port.output && rig_port.signal == RR_AUDIO_ROUTE_PORT_NUMBER);
   assert(rr_audio_route_rig_port_at("rig-uuid", 6, true, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "RX_PCM") && rig_port.output);
   assert(rr_audio_route_rig_port_at_rate("rig-uuid", 7, true, true, 44100, &rig_port));
   assert(!strcmp(rig_port.pin_id, "RX_HQ") && rig_port.output && rig_port.rate_hz == 44100);
   assert(rr_audio_route_rig_port_at("rig-uuid", 8, true, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "TX_PCM") && !rig_port.output && rig_port.rate_hz == 16000);
   assert(rr_audio_route_rig_port_at_rate("rig-uuid", 9, true, true, 48000, &rig_port));
   assert(!strcmp(rig_port.pin_id, "TX_HQ") && !rig_port.output && rig_port.rate_hz == 48000);
   assert(rr_audio_route_rig_port_at("rig-uuid", 6, false, true, &rig_port));
   assert(!strcmp(rig_port.pin_id, "TX_PCM"));
   assert(!rr_audio_route_rig_port_at_rate("rig-uuid", 7, true, true, 32000, &rig_port));
   assert(!rr_audio_route_rig_port_at("rig-uuid", 6, false, false, &rig_port));
   assert(!rr_audio_route_rig_port_at("", 0, true, true, &rig_port));
   /* One fan-out/fan-in PCM endpoint pair per rig; the worker manager
    * remains rrserver's existing subscriber-aware fwdsp codec hub. */
   char transport_id[128];
   rr_audio_route_port_descriptor_t transport_port;
   assert(rr_audio_route_transport_id("rig-uuid", transport_id, sizeof(transport_id)));
   assert(!strcmp(transport_id, "rig-uuid.transport"));
   assert(rr_audio_route_transport_port_at(transport_id, false, &transport_port));
   assert(!strcmp(transport_port.kind, "fwdsp-transport"));
   assert(!strcmp(transport_port.pin_id, "PCM_IN") && !transport_port.output);
   assert(rr_audio_route_transport_port_at(transport_id, true, &transport_port));
   assert(!strcmp(transport_port.pin_id, "PCM_OUT") && transport_port.output);
   assert(transport_port.multiplicity == RR_AUDIO_ROUTE_FANOUT_UNLIMITED);
   char codec_id[128];
   assert(rr_audio_route_codec_id("rig-uuid", true, codec_id, sizeof(codec_id)));
   assert(!strcmp(codec_id, "rig-uuid.tx.codec"));
   assert(rr_audio_route_codec_id("rig-uuid", false, codec_id, sizeof(codec_id)));
   assert(!strcmp(codec_id, "rig-uuid.rx.codec"));
   assert(!rr_audio_route_codec_id("", true, codec_id, sizeof(codec_id)));
   assert(!rr_audio_route_codec_id("rig-uuid", true, codec_id, 8));
   char device_id[128];
   rr_audio_route_port_descriptor_t device_port;
   assert(rr_audio_route_device_id("rig-uuid", true, device_id, sizeof(device_id)));
   assert(!strcmp(device_id, "device.rig-uuid.capture"));
   assert(rr_audio_route_device_port_at(device_id, true, 48000, &device_port));
   assert(!strcmp(device_port.kind, "audio-device-capture"));
   assert(!strcmp(device_port.pin_id, "PCM_OUT") && device_port.output);
   assert(device_port.rate_hz == 48000);
   assert(device_port.multiplicity == RR_AUDIO_ROUTE_FANOUT_UNLIMITED);
   assert(rr_audio_route_device_id("rig-uuid", false, device_id, sizeof(device_id)));
   assert(!strcmp(device_id, "device.rig-uuid.playback"));
   assert(rr_audio_route_device_port_at(device_id, false, 44100, &device_port));
   assert(!strcmp(device_port.pin_id, "PCM_IN") && !device_port.output);
   assert(device_port.rate_hz == 44100);
   assert(!rr_audio_route_device_port_at(device_id, false, 32000, &device_port));
   assert(!rr_audio_route_device_id("rig-uuid", true, device_id, 6));
   assert(!rr_audio_route_device_id("", false, device_id, sizeof(device_id)));
   rr_audio_route_port_descriptor_t generic_pcm;
   assert(rr_audio_route_pcm_endpoint_port("modem.ttyMODEM0", 16000, false, &generic_pcm));
   assert(!strcmp(generic_pcm.kind, "audio-endpoint"));
   assert(!strcmp(generic_pcm.pin_id, "PCM_IN"));
   assert(!generic_pcm.output && generic_pcm.rate_hz == 16000);
   assert(rr_audio_route_pcm_endpoint_port("modem.ttyMODEM0", 16000, true, &generic_pcm));
   assert(!strcmp(generic_pcm.pin_id, "PCM_OUT"));
   assert(generic_pcm.output && generic_pcm.multiplicity == RR_AUDIO_ROUTE_FANOUT_UNLIMITED);
   assert(!rr_audio_route_pcm_endpoint_port("modem.ttyMODEM0", 12345, false, &generic_pcm));
   rr_audio_route_port_descriptor_t codec;
   assert(rr_audio_route_codec_port_at("rig-uuid.tx.codec", true, &codec));
   assert(!strcmp(codec.block_id, "rig-uuid.tx.codec"));
   assert(!strcmp(codec.kind, "codec-encoder-fanout"));
   assert(!strcmp(codec.pin_id, "PCM_IN") && !codec.output);
   assert(codec.rate_hz == 16000 && codec.signal == RR_AUDIO_ROUTE_PORT_PCM);
   assert(rr_audio_route_codec_port_at("rig-uuid.rx.codec", false, &codec));
   assert(!strcmp(codec.kind, "codec-decoder-fanin"));
   assert(!strcmp(codec.pin_id, "PCM_OUT") && codec.output);
   assert(codec.rate_hz == 16000 && codec.signal == RR_AUDIO_ROUTE_PORT_PCM);
   assert(codec.multiplicity == RR_AUDIO_ROUTE_FANOUT_UNLIMITED);
   assert(!rr_audio_route_codec_port_at("", true, &codec));
   assert(!rr_audio_route_codec_port_at(NULL, false, &codec));
   assert(rrserver_audio_routing_port_count() == 9);
   rrserver_audio_port_descriptor_t port;
   assert(rrserver_audio_routing_port_at(0, &port));
   assert(!strcmp(port.block_id, "rig.rx") && port.output && port.signal == RR_SRV_PORT_PCM && port.multiplicity == 2);
   assert(rrserver_audio_routing_port_at(3, &port));
   assert(!strcmp(port.block_id, "gain.remote") && !strcmp(port.pin_id, "GAIN") && port.has_range && port.minimum == 0 && port.maximum == 200);
   assert(!rrserver_audio_routing_port_at(9, &port));
   rr_audio_route_document_t *fixture = g_new0(rr_audio_route_document_t, 1);
   assert(rr_audio_route_document_parse(rrserver_audio_routing_default(), fixture, error, sizeof(error)));
   fixture->defaults.remote_rx = false;
   fixture->defaults.serial_rx = true;
   char *custom = rr_audio_route_document_format(fixture);
   assert(custom && rrserver_audio_routing_apply(custom));
   g_free(custom);
   state = rrserver_audio_routing_current();
   assert(!state.remote_rx && state.serial_rx);
   assert(rr_audio_route_topology(&state, &graph));
   assert(graph.edge_count == 2 && graph.edges[0].dst == 3);
   assert(rr_audio_route_compile_execution(&state, &execution));
   assert(!execution.remote_rx && execution.serial_rx);
   assert(execution.remote_gain_percent == 100);

   validated = rr_audio_route_graph_create(&state);
   assert(validated && rr_audio_graph_link_count(validated) == 2);
   rr_audio_graph_free(validated);
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=1\nrig_rx_remote_rx=true\n"
                                        "rig_rx_serial_rx=true\nrig.rx -> rig.tx=true\n"));
   state = rrserver_audio_routing_current();
   assert(!state.remote_rx && state.serial_rx);
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=2\n"
                                        "rig_rx_remote_rx=true\nrig_rx_serial_rx=true\n"));
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=1\n"
                                        "rig_rx_remote_rx=true\nrig_rx_serial_rx=maybe\n"));
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
   rr_audio_route_document_init(fixture);
   fixture->defaults.remote_gain_percent = 50;
   fixture->defaults.serial_gain_percent = 200;
   char *attenuated = rr_audio_route_document_format(fixture);
   assert(attenuated && rrserver_audio_routing_apply(attenuated));
   g_free(attenuated);
   state = rrserver_audio_routing_current();
   assert(state.remote_gain_percent == 50 && state.serial_gain_percent == 200);
   assert(rr_audio_route_topology(&state, &graph));
   assert(graph.nodes[1].gain_percent == 50 && graph.nodes[3].gain_percent == 200);
   assert(rr_audio_route_compile_execution(&state, &execution));
   assert(execution.remote_rx && execution.serial_rx);
   assert(execution.remote_gain_percent == 50 && execution.serial_gain_percent == 200);

   assert(rrserver_audio_routing_port_at(3, &port));
   assert(port.current_valid && port.current == 50);
   assert(rrserver_audio_routing_port_at(6, &port));
   assert(port.current_valid && port.current == 200);
   int16_t pcm[] = {10000, -10000, 30000, -30000};
   const int16_t *low = rrserver_audio_routing_process(pcm, sizeof(pcm), 50);
   assert(low && low != pcm && low[0] == 5000 && low[1] == -5000);
   const int16_t *high = rrserver_audio_routing_process(pcm, sizeof(pcm), 200);
   assert(high && high[0] == 20000 && high[1] == -20000);
   assert(high[2] == 32767 && high[3] == -32768);
   assert(pcm[0] == 10000 && pcm[2] == 30000);
   assert(rrserver_audio_routing_process(pcm, sizeof(pcm), 100) == pcm);
   assert(!rrserver_audio_routing_apply("[audio-routing]\nversion=2\n"
                                        "rig_rx_remote_rx=true\nrig_rx_serial_rx=true\n"
                                        "remote_gain_percent=201\nserial_gain_percent=100\n"));
   assert(rrserver_audio_routing_current().remote_gain_percent == 50);
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
   const char *legacy = "[audio-routing]\nversion=1\n"
                        "rig_rx_remote_rx=true\nrig_rx_serial_rx=false\n";
   assert(!rrserver_audio_routing_apply(legacy));
   assert(rrserver_audio_routing_apply(rrserver_audio_routing_default()));
   assert(!rrserver_audio_routing_has_physical_cards());
#ifndef USE_SQLITE
   /* Autoplumb only applies when there is no saved database snapshot. */
   assert(rrserver_audio_routing_load(false) == RR_SRV_AUDIO_ROUTE_DEFAULT);
   rrserver_audio_route_t first_boot = rrserver_audio_routing_current();
   assert(!first_boot.remote_rx && !first_boot.serial_rx);
   assert(!first_boot.capture_to_rx && !first_boot.tx_playback);
   assert(rrserver_audio_routing_load(true) == RR_SRV_AUDIO_ROUTE_DEFAULT);
   first_boot = rrserver_audio_routing_current();
   assert(first_boot.remote_rx && first_boot.serial_rx);
   assert(first_boot.capture_to_rx && first_boot.tx_playback);
#endif
   /* Server-side graph traversal must use the live revisioned routing
    * document, not the GTK drawing model or arbitrary guessed cables. */
   rr_audio_graph_snapshot_t *live_graph = g_new0(rr_audio_graph_snapshot_t, 1);
   assert(live_graph);
   assert(rrserver_audio_routing_graph_snapshot_rig(first, live_graph));
   assert(live_graph->node_count > 0 && live_graph->link_count > 0);
   rr_ag_origins_t live_origins = {0};
   assert(rrserver_audio_routing_graph_origins_rig(first, "transport.pcm.in", RR_AG_CHANNEL_STEREO, &live_origins));
   assert(live_origins.candidate_count >= 2);
   assert(live_origins.status == RR_AG_ORIGIN_AMBIGUOUS);
   assert(!rrserver_audio_routing_graph_origins_rig(first, "missing.endpoint", RR_AG_CHANNEL_STEREO, &live_origins));
   assert(!rrserver_audio_routing_graph_origins_rig(first, "transport.pcm.in", 0, &live_origins));
   assert(!rrserver_audio_routing_graph_snapshot_rig("", live_graph));
   g_free(live_graph);
   rr_audio_route_document_init(fixture);
   fixture->defaults.remote_gain_percent = 201;
   assert(rr_audio_route_document_format(fixture) == NULL);
   g_free(fixture);
   puts("PASS: server PCM fabric, 44.1/48k clocks, virtual-modem audio and duplex fwdsp transport");
   return 0;
}
