// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Exercise the shared command handlers without GTK, a server, or audio hardware.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "rrclient/cmd.h"
// Headless test: the frontend ops table is compiled in but never registered.
#include "rrclient/frontend.c"
#include "rrclient/media.c"

static rrconn_t connection;
rrconn_t *rrclient_active_connection(void) {
   return &connection;
}

rrconn_t *rrclient_connection_context(void) {
   return &connection;
}

/* The native room helper recognizes a rig base and any named subroom,
 * but never a sibling rig or a similarly prefixed unrelated room. */
bool ws_room_same_rig(const char *room, const char *base) {
   if (!room || !base) {
      return false;
   }
   const char *rig = strrchr(base, '-');
   if (!rig || strncasecmp(rig, "-rig", 4) || rig[4] < '0' || rig[4] > '9') {
      return false;
   }
   for (const char *p = rig + 4; *p; ++p) {
      if (*p < '0' || *p > '9') {
         return false;
      }
   }
   size_t n = strlen(base);
   return !strncasecmp(room, base, n) && (!room[n] || (room[n] == '.' && room[n + 1]));
}

size_t rr_gps_nmea_rmc(int32_t latitude, int32_t longitude, uint8_t flags, time_t utc, char *out, size_t capacity) {
   return rr_nmea_rmc(latitude, longitude, flags, utc, out, capacity);
}

/* No network transport in this headless command/codec fixture. */
bool media_send_list(rrconn_t *cptr) {
   (void)cptr;
   return false;
}

bool dying, restarting;
enum GuiMode ui_mode = UI_MODE_NONE;
time_t now;
tui_window_t *tui_active_window(void) {
   return NULL;
}

bool rrclient_room_offline(const char *room) {
   return false;
}

static dict *description_rig, *description_station;
const dict *rrclient_object_descriptor(const char *uuid) {
   return !strcmp(uuid, "describe-rig") ? description_rig : !strcmp(uuid, "describe-station") ? description_station : NULL;
}

static const char *active_window = "commands";
static const char *expected_window;
const char *ui_active_window_name(void) {
   return active_window;
}

rrconn_t *ws_conn = &connection;
static unsigned selected, subscribed, unsubscribed;
static char last_uuid[64], last_codec[5], local_codec[2][5], output[8192];
static bool fail_send;
static unsigned gps_delivered;
static bool gps_raw;
static char gps_text[512];
static char gps_control_room[128];
void event_emit_dict(const char *event, rrconn_t *client, dict *data) {
   if (strcmp(event, "serial.gps.output")) {
      return;
   }
   gps_delivered++;
   gps_raw = dict_get_bool(data, "gps.raw", false);
   snprintf(gps_control_room, sizeof(gps_control_room), "%s", dict_get(data, "gps.control-room", ""));
   snprintf(gps_text, sizeof(gps_text), "%s", dict_get(data, "gps.nmea", ""));
   assert(!strcmp(dict_get(data, "gps.source", ""), "rig0"));
}

void Log(logpriority_t level, const char *subsys, const char *fmt, ...) {
}

bool ui_print(const char *window, const char *fmt, ...) {
   assert(window && !strcmp(window, expected_window ? expected_window : active_window));
   va_list ap;
   va_start(ap, fmt);
   size_t used = strlen(output);
   vsnprintf(output + used, sizeof(output) - used, fmt, ap);
   va_end(ap);

   return false;
}

static bool selected_context = true;
static unsigned codec_widget_updates;
bool rrclient_context_is_selected(void) {
   return selected_context;
}

static void codec_widget_updated(bool tx, const char *codec) {
   codec_widget_updates++;
}

static char test_active_vfo = 'A';
static bool test_join_sdr;
bool rrclient_room_is_joined(const char *room) {
   return test_join_sdr && !strcmp(room, "#sdr-12345678");
}

uint32_t rrclient_room_vfo_mask(const char *room) {
   return strstr(room, "-rig") ? 1 : 0;
}

void vfo_state_set_active(const char *vfo) {
   test_active_vfo = vfo[0];
}

char vfo_state_get_active(void) {
   return test_active_vfo;
}

const char *media_get_common_codecs(void) {
   return "pc16 g722 mu16 mu08 opus opuT";
}

const char *media_get_preferred_codec(void) {
   return "pc16";
}

void audio_sync_rx_channels(const struct rrclient_rx_audio *channels, size_t count) {
   local_codec[0][0] = 0;

   for (size_t i = 0; i < count; i++) {
      snprintf(local_codec[0], sizeof(local_codec[0]), "%s", channels[i].codec);
   }
}

bool audio_switch_codec(const char *codec, bool tx) {
   snprintf(local_codec[tx], sizeof(local_codec[tx]), "%s", codec);

   return false;
}

void audio_stop_codec(bool tx) {
   local_codec[tx][0] = 0;
}

void event_emit(const char *event, rrconn_t *cptr, const char *data) {
}

bool media_send_codec_select(rrconn_t *cptr, const char *codec, const char *uuid) {
   assert(strcmp(codec, "none") != 0);

   if (fail_send) {
      return false;
   }
   selected++;
   snprintf(last_uuid, sizeof(last_uuid), "%s", uuid);
   snprintf(last_codec, sizeof(last_codec), "%s", codec);

   return true;
}

static rr_media_transport_t last_transport;
bool rrclient_direct_set_mode(rrconn_t *client, const char *uuid, rr_media_transport_t mode) {
   last_transport = mode;

   return true;
}

bool media_send_subscribe(rrconn_t *cptr, const char *uuid) {
   subscribed++;
   snprintf(last_uuid, sizeof(last_uuid), "%s", uuid);

   return !fail_send;
}

bool media_send_unsubscribe(rrconn_t *cptr, const char *uuid) {
   unsubscribed++;

   return !fail_send;
}

const char *rrclient_connection_name(const rrconn_t *client) {
   (void)client;

   return "test";
}

static bool direct_preference = true;
bool rrclient_direct_preferred(const char *profile) {
   (void)profile;

   return direct_preference;
}

bool rrclient_direct_set_preference(rrconn_t *client, bool enabled) {
   (void)client;
   direct_preference = enabled;

   return true;
}

static void announce(const char *uuid, const char *codec, int vfo) {
   dict *d = dict_new();
   dict_add(d, "media.chan-uuid", uuid);
   dict_add(d, "media.codec", codec);
   dict_add_int(d, "media.subsys", RR_BINFRAME_SUBSYS_AUDIO);
   dict_add_int(d, "media.dir", RR_BINFRAME_DIR_RX);
   dict_add_int(d, "media.vfo", vfo);
   rrclient_media_available(d, ws_conn);
   dict_free(d);
}

static dict *shared_vfo_object;
const dict *rrclient_object_find_alias(const char *type, const char *owner, const char *alias) {
   return !strcmp(type, "vfo") && !strcmp(owner, "shared-rig") && !strcmp(alias, "B") ? shared_vfo_object : NULL;
}

int main(void) {
   media_ready = true;
   known_chans[0] = (struct rr_client_media_chan){.uuid = "rx-a", .subsystem = 1, .direction = 0, .vfo = 0, .codec = "pc16", .subscribed = true};
   known_chans[1] = (struct rr_client_media_chan){.uuid = "rx-b", .subsystem = 1, .direction = 0, .vfo = 1, .codec = "mu16", .subscribed = true};
   known_chans[2] = (struct rr_client_media_chan){.uuid = "tx-a", .subsystem = 1, .direction = 1, .vfo = 0, .codec = "pc16", .subscribed = true};
   known_chans[3] = (struct rr_client_media_chan){.uuid = "video", .subsystem = 2, .direction = 0, .codec = "jpeg", .subscribed = true};
   known_chans[4] = (struct rr_client_media_chan){.uuid = "rx-c", .subsystem = 1, .direction = 0, .vfo = 2, .codec = "pc16"};
   char *list[] = {"rxcodec", "LIST"};
   assert(!cmd_rxcodec(2, list));
   assert(strstr(output, "NONE pc16 g722") && strstr(output, "rx-a") && !strstr(output, "tx-a"));
   char *bad[] = {"rxcodec", "xxxx"};
   assert(cmd_rxcodec(2, bad) && selected == 0);
   // The GTK picker uses this same entry point. Display placeholders must
   // never become codec-select requests, while its "none" ID unsubscribes.
   assert(rrclient_media_select_codec(ws_conn, false, "----"));
   assert(selected == 0 && unsubscribed == 0);
   snprintf(known_chans[1].name, sizeof(known_chans[1].name), "rig0.vfo_b.rx");
   assert(rrclient_media_chan_lookup("RIG0.VFO_B.RX") == &known_chans[1]);
   char *set[] = {"rxcodec", "G722", "rig0.vfo_b.rx"};
   assert(!cmd_rxcodec(3, set));
   assert(selected == 1 && !strcmp(last_uuid, "rx-b") && !strcmp(last_codec, "g722"));
   assert(!strcmp(known_chans[1].codec, "mu16")); // wait for the server
   announce("rx-b", "g722", 1);
   char *wrong[] = {"txcodec", "pc16", "rx-a"};
   assert(cmd_txcodec(3, wrong) && selected == 1);
   char *unused[] = {"rxcodec", "pc16", "rx-c"};
   assert(cmd_rxcodec(3, unused) && selected == 1);
   test_active_vfo = 'B';
   char *off_one[] = {"rxcodec", "NONE", "#1"};
   assert(!cmd_rxcodec(3, off_one));
   assert(unsubscribed == 1 && known_chans[0].disabled);
   assert(!strcmp(local_codec[0], "g722")); // preserve the other subscription
   char *off[] = {"rxcodec", "none"};
   assert(!cmd_rxcodec(2, off));
   assert(unsubscribed == 2 && !local_codec[0][0] && !local_codec[1][0]);
   test_active_vfo = 'A';
   const struct rr_client_media_chan *target = rrclient_media_codec_target_channel(false);
   assert(target && !strcmp(target->uuid, "rx-a"));
   assert(known_chans[3].subscribed); // video unaffected
   announce("rx-a", "pc16", 0);       // an announcement cannot undo NONE
   assert(known_chans[0].disabled && !local_codec[0][0] && subscribed == 0);
   dict *d = dict_new();
   dict_add(d, "media.chan-uuid", "rx-a");
   rrclient_media_subscribed(d, ws_conn, false); // late subscribe confirmation
   dict_free(d);
   assert(known_chans[0].disabled && !known_chans[0].subscribed);
   char *on[] = {"rxcodec", "mu08", "rx-a"};
   assert(!cmd_rxcodec(3, on) && selected == 2 && subscribed == 0);
   announce("rx-a", "pc16", 0); // stale codec is not a confirmation
   assert(known_chans[0].disabled && subscribed == 0);
   announce("rx-a", "mu08", 0);
   assert(!known_chans[0].disabled && subscribed == 1 && !strcmp(local_codec[0], "mu08"));
   assert(known_chans[1].disabled); // targeted re-enable does not enable B
   char *tx[] = {"txcodec", "g722"};
   assert(!cmd_txcodec(2, tx) && !strcmp(last_uuid, "tx-a"));
   fail_send = true;
   char *off_tx[] = {"txcodec", "NONE"};
   assert(cmd_txcodec(2, off_tx) && known_chans[2].subscribed);
   fail_send = false;
   assert(rrclient_media_chan_lookup("#2bad") == NULL);
   assert(rrclient_media_chan_lookup("0") == NULL);
   rrclient_handle_media_conn("disconnected", NULL, ws_conn, NULL);
   assert(!local_codec[0][0] && !local_codec[1][0] && !direction_disabled[0]);
   assert(cmd_txcodec(2, tx));
   media_ready = true;
   known_chans[0] = (struct rr_client_media_chan){.uuid = "rx-tone", .subsystem = 1, .direction = 0, .subscribed = true};
   char *tone[] = {"rxcodec", "oput"};
   assert(!cmd_rxcodec(2, tone));
   assert(!strcmp(last_codec, "opuT"));
   // Lobby-only channel announcements do not auto-subscribe either rig.
   memset(known_chans, 0, sizeof(known_chans));
   memset(direction_disabled, 0, sizeof(direction_disabled));
   media_room[0] = '\0';
   media_ready = true;
   test_active_vfo = 'A';
   fail_send = false;
   unsigned before = subscribed;
   dict *room_channel = dict_new();
   dict_add(room_channel, "media.chan-uuid", "room-rx");
   dict_add_int(room_channel, "media.subsys", RR_BINFRAME_SUBSYS_AUDIO);
   dict_add_int(room_channel, "media.dir", RR_BINFRAME_DIR_RX);
   dict_add_int(room_channel, "media.vfo", 0);
   dict_add(room_channel, "media.codec", "pc16");
   dict_add(room_channel, "media.room", "#radio");
   dict_add_bool(room_channel, "media.joined", false);
   rrclient_media_available(room_channel, ws_conn);
   assert(subscribed == before);
   rrclient_media_room_joined("#radio");
   dict_add_bool(room_channel, "media.joined", true);
   rrclient_media_available(room_channel, ws_conn);
   assert(subscribed == before + 1);
   assert(rrclient_media_current_channel(false));
   rrclient_media_room_parted("#radio");
   assert(!rrclient_media_current_channel(false));
   assert(!known_chans[0].subscribed);
   dict_free(room_channel);
   // Switching rig tabs retains RX/TX subscriptions, including delayed ACKs.
   memset(known_chans, 0, sizeof(known_chans));

   for (int i = 0; i < 4; i++) {
      struct rr_client_media_chan *channel = &known_chans[i];
      snprintf(channel->uuid, sizeof(channel->uuid), "persistent-%d", i);
      snprintf(channel->room, sizeof(channel->room), "#rig%d", i / 2);
      snprintf(channel->codec, sizeof(channel->codec), "pc16");
      channel->subsystem = 1;
      channel->direction = i % 2;
      channel->vfo = 0;
      channel->joined = channel->automatic = channel->subscribed = true;
   }

   before = subscribed;
   unsigned before_unsub = unsubscribed;
   snprintf(media_room, sizeof(media_room), "#rig0");
   rrclient_media_room_selected("#rig1");
   assert(subscribed == before && unsubscribed == before_unsub);
   dict *ack = dict_new();
   dict_add(ack, "media.chan-uuid", "persistent-0");
   dict_add_int(ack, "media.stream", 10);
   rrclient_media_subscribed(ack, ws_conn, false);
   dict_free(ack);
   assert(known_chans[0].subscribed && known_chans[0].stream_valid && unsubscribed == before_unsub);
   rrclient_media_room_selected("#rig0");
   assert(subscribed == before && unsubscribed == before_unsub);
   rrclient_media_room_parted("#rig1");
   assert(known_chans[0].subscribed && known_chans[1].subscribed);
   assert(!known_chans[2].subscribed && !known_chans[3].subscribed && unsubscribed == before_unsub + 2);
   puts("PASS: rig tab switches preserve RX/TX transport and delayed subscription acknowledgements; PART releases media");
   // /webcam SHOW auto-subscribes only when exactly one RX video channel exists.
   memset(known_chans, 0, sizeof(known_chans));
   unsigned before_video = subscribed;
   assert(!rrclient_media_subscribe_single_video() && subscribed == before_video);
   known_chans[0] = (struct rr_client_media_chan){.uuid = "video-one", .subsystem = RR_BINFRAME_SUBSYS_VIDEO, .direction = RR_BINFRAME_DIR_RX};
   assert(rrclient_media_subscribe_single_video());
   assert(subscribed == before_video + 1 && !strcmp(last_uuid, "video-one"));
   known_chans[0].subscribed = true;
   assert(rrclient_media_subscribe_single_video() && subscribed == before_video + 1);
   known_chans[1] = (struct rr_client_media_chan){.uuid = "video-two", .subsystem = RR_BINFRAME_SUBSYS_VIDEO, .direction = RR_BINFRAME_DIR_RX};
   known_chans[0].subscribed = false;
   assert(!rrclient_media_subscribe_single_video() && subscribed == before_video + 1);
   /* SDR GPSP must subscribe before an autogenerated room's VFO mask is available. No grid-backed GPS channel should be requested for an unjoined room. */
   memset(known_chans, 0, sizeof(known_chans));
   known_chans[0] = (struct rr_client_media_chan){.uuid = "sdr-gps",
                                                  .name = "rig42.gps.rx",
                                                  .codec = "gpsp",
                                                  .subsystem = RR_BINFRAME_SUBSYS_MODEM,
                                                  .direction = RR_BINFRAME_DIR_RX,
                                                  .vfo = RR_BINFRAME_VFO_NA,
                                                  .joined = true,
                                                  .room = "#sdr-12345678",
                                                  .control_room = "#sdr-12345678",
                                                  .rig_uuid = "receiver-rig-uuid"};
   assert(!gps_wanted(&known_chans[0]));
   test_join_sdr = true;
   assert(gps_wanted(&known_chans[0]));
   known_chans[0].rig_uuid[0] = '\0';
   assert(!gps_wanted(&known_chans[0]));
   test_join_sdr = false;
   // Active GPS switches subscriptions with the rig; pinned output stays subscribed.
   memset(known_chans, 0, sizeof(known_chans));
   snprintf(media_room, sizeof(media_room), "#site-rig0");
   known_chans[0] = (struct rr_client_media_chan){.uuid = "gps0",
                                                  .name = "rig0.gps.rx",
                                                  .codec = "gpsp",
                                                  .subsystem = 4,
                                                  .direction = 0,
                                                  .vfo = 255,
                                                  .rig = 0,
                                                  .joined = true,
                                                  .room = "#site-rig0",
                                                  .control_room = "#site-rig0"};
   known_chans[1] = (struct rr_client_media_chan){.uuid = "gps1",
                                                  .name = "rig1.gps.rx",
                                                  .codec = "gpsp",
                                                  .subsystem = 4,
                                                  .direction = 0,
                                                  .vfo = 255,
                                                  .rig = 1,
                                                  .joined = true,
                                                  .room = "#site-rig1",
                                                  .control_room = "#site-rig1"};
   known_chans[2] = (struct rr_client_media_chan){.uuid = "station-gps",
                                                  .name = "station.gps.rx",
                                                  .codec = "gpsp",
                                                  .subsystem = 4,
                                                  .direction = 0,
                                                  .vfo = 255,
                                                  .rig = 255,
                                                  .joined = true,
                                                  .room = "#site",
                                                  .control_room = "#site"};
   known_chans[3] = (struct rr_client_media_chan){.uuid = "nmea0",
                                                  .name = "rig0.nmea.rx",
                                                  .codec = "nmea",
                                                  .subsystem = 4,
                                                  .direction = 0,
                                                  .vfo = 255,
                                                  .rig = 0,
                                                  .joined = true,
                                                  .room = "#site-rig0",
                                                  .control_room = "#site-rig0"};
   gps_outputs_changed(NULL, "active rig1", NULL, NULL);
   assert(!known_chans[3].subscribed);
   assert(known_chans[0].subscribed && known_chans[1].subscribed && !known_chans[2].subscribed);
   snprintf(media_room, sizeof(media_room), "#site-rig1");
   rrclient_handle_media_vfo(NULL, NULL, NULL, NULL);
   assert(!known_chans[0].subscribed && known_chans[1].subscribed);
   snprintf(media_room, sizeof(media_room), "#site-rig0");
   rrclient_handle_media_vfo(NULL, NULL, NULL, NULL);
   assert(known_chans[0].subscribed && known_chans[1].subscribed);
   dict *gps_ack = dict_new();
   dict_add(gps_ack, "media.chan-uuid", "gps0");
   dict_add_int(gps_ack, "media.stream", 7);
   dict_add(gps_ack, "media.codec", "gpsp");
   rrclient_media_subscribed(gps_ack, ws_conn, false);
   dict_free(gps_ack);
   assert(known_chans[0].stream_valid && known_chans[0].stream == 7);
   uint8_t *frame = NULL;
   uint8_t position[9] = {22, 185, 45, 135, 207, 220, 44, 79, 3};
   int length = rr_binframe_frame(&frame, 4, "gpsp", 0, 255, 0, 7, 1, 0, position, sizeof(position));
   assert(length > 0);
   gps_frame(NULL, frame, length, ws_conn, NULL);
   free(frame);
   assert(gps_delivered == 1 && !gps_raw && rr_nmea_valid(gps_text));
   assert(!strcmp(gps_control_room, "#site-rig0"));
   assert(strstr(gps_text, ",A,3807.407402,N,08045.925926,W,"));
   gps_outputs_changed(NULL, "nmea:active", NULL, NULL);
   assert(known_chans[3].subscribed && !known_chans[0].subscribed && !known_chans[1].subscribed);
   known_chans[3].stream_valid = true;
   known_chans[3].stream = 8;
   length = rr_binframe_frame(&frame, 4, "nmea", 0, 255, 0, 8, 2, 0, (const uint8_t *)"$GPGLL*50", 9);
   assert(length > 0);
   gps_frame(NULL, frame, length, ws_conn, NULL);
   free(frame);
   assert(gps_delivered == 2 && gps_raw && !strcmp(gps_text, "$GPGLL*50"));
   length = rr_binframe_frame(&frame, 4, "nmea", 0, 255, 0, 8, 3, 0, (const uint8_t *)"$GPGLL*00", 9);
   assert(length > 0);
   gps_frame(NULL, frame, length, ws_conn, NULL);
   free(frame);
   assert(gps_delivered == 2);
   gps_outputs_changed(NULL, "", NULL, NULL);
   assert(!known_chans[3].subscribed);
   assert(!known_chans[0].subscribed && !known_chans[1].subscribed);
   assert(rrclient_media_chan_lookup("RIG0.GPS.RX") == &known_chans[0]);
   assert(rrclient_media_chan_lookup("#1junk") == NULL);
   char *by_name[] = {"media", "subscribe", "rig0.nmea.rx"};
   assert(!cmd_media(3, by_name) && !strcmp(last_uuid, "nmea0"));
   unsigned before_sub = subscribed;
   char *bad_name[] = {"media", "subscribe", "missing.gps.rx"};
   assert(cmd_media(3, bad_name) && subscribed == before_sub);
   known_chans[4] = known_chans[3];
   snprintf(known_chans[4].uuid, sizeof(known_chans[4].uuid), "other-nmea");
   assert(!rrclient_media_chan_lookup("rig0.nmea.rx"));
   assert(cmd_media(3, by_name) && subscribed == before_sub);
   assert(rrclient_media_chan_lookup("nmea0") == &known_chans[3]);
   memset(known_chans, 0, sizeof(known_chans));
   known_chans[0] = (struct rr_client_media_chan){.uuid = "one", .room = "#alpha-rig1", .subsystem = 1, .subscribed = true};
   known_chans[1] = (struct rr_client_media_chan){.uuid = "ten", .room = "#alpha-rig10", .subsystem = 1, .subscribed = true};
   known_chans[2] = (struct rr_client_media_chan){.uuid = "other", .room = "#beta-rig1", .subsystem = 1, .subscribed = true};
   char *direct[] = {"media", "sub", "-direct", "one"};
   char *proxy[] = {"media", "subscribe", "one", "-proxy"};
   char *conflict[] = {"media", "sub", "-direct", "-proxy", "one"};
   assert(!cmd_media(4, direct) && last_transport == RR_MEDIA_DIRECT);
   assert(!cmd_media(4, proxy) && last_transport == RR_MEDIA_PROXY);
   before_sub = subscribed;
   assert(cmd_media(5, conflict) && subscribed == before_sub);
   char *toggle[] = {"media", "direct", "off"};
   assert(!cmd_media(3, toggle) && !direct_preference);
   toggle[2] = "on";
   assert(!cmd_media(3, toggle) && direct_preference);
   toggle[2] = "invalid";
   assert(cmd_media(3, toggle) && direct_preference);
   char *media_list[] = {"media"};
   active_window = "#alpha-rig1.rx";
   output[0] = 0;
   assert(!cmd_media(1, media_list));
   assert(strstr(output, "uuid=one") && !strstr(output, "uuid=ten") && !strstr(output, "uuid=other"));
   output[0] = 0;
   assert(!cmd_rxcodec(2, list));
   assert(strstr(output, "[one]") && !strstr(output, "[ten]") && !strstr(output, "[other]"));
   active_window = "#alpha";
   output[0] = 0;
   assert(!cmd_media(1, media_list));
   assert(strstr(output, "uuid=one") && strstr(output, "uuid=ten") && !strstr(output, "uuid=other"));
   active_window = "status";
   output[0] = 0;
   assert(!cmd_media(1, media_list));
   assert(strstr(output, "uuid=one") && strstr(output, "uuid=ten") && strstr(output, "uuid=other"));
   memset(known_chans, 0, sizeof(known_chans));
   media_ready = true;
   test_active_vfo = 'A';
   announce("rx-shared", "mu08", RR_BINFRAME_VFO_NA);
   known_chans[0].subscribed = true;
   known_chans[0].automatic = true;
   assert(!strcmp(media_current_channel(false)->uuid, "rx-shared"));
   unsigned before_shared = unsubscribed;
   test_active_vfo = 'B';
   rrclient_handle_media_vfo(NULL, NULL, ws_conn, NULL);
   assert(unsubscribed == before_shared);
   assert(!strcmp(media_current_channel(false)->uuid, "rx-shared"));
   assert(!strcmp(media_codec_target_channel(false)->uuid, "rx-shared"));
   strcpy(known_chans[0].rig_uuid, "shared-rig");
   strcpy(known_chans[0].control_room, "#site-rig0");
   shared_vfo_object = dict_new();
   dict_add(shared_vfo_object, "object.uuid", "shared-vfo-b");
   assert(!strcmp(rrclient_media_vfo_uuid("#site-rig0", 'B'), "shared-vfo-b"));
   assert(!rrclient_media_vfo_uuid("#site-rig1", 'B'));
   dict_free(shared_vfo_object);
   shared_vfo_object = NULL;
   description_rig = dict_new();
   description_station = dict_new();
   dict_add(description_rig, "object.alias", "rig0");
   dict_add(description_rig, "object.owner", "describe-station");
   dict_add(description_station, "object.alias", "testsite");
   known_chans[0] = (struct rr_client_media_chan){.uuid = "describe",
                                                  .name = "rig0.vfo_a.rx",
                                                  .rig_uuid = "describe-rig",
                                                  .vfo = 0,
                                                  .direction = 0,
                                                  .subsystem = RR_BINFRAME_SUBSYS_AUDIO,
                                                  .codec = "pc16",
                                                  .subscribed = true,
                                                  .joined = true,
                                                  .room = "#testsite-rig0"};
   media_ready = true;
   char description[512];
   rrclient_media_description("describe", description, sizeof(description));
   assert(strstr(description, "testsite.rig0.vfo-a.rx") && strstr(description, "codec=pc16") && strstr(description, "uuid=describe"));
   snprintf(known_chans[0].rig_uuid, sizeof(known_chans[0].rig_uuid), "%s", "uncached-rig");
   rrclient_media_description("describe", description, sizeof(description));
   assert(strstr(description, "testsite.rig0.vfo-a.rx"));
   snprintf(known_chans[0].name, sizeof(known_chans[0].name), "%s", "rig0.gps.rx");
   rrclient_media_description("describe", description, sizeof(description));
   assert(strstr(description, "testsite.rig0.gps.rx"));
   snprintf(known_chans[0].name, sizeof(known_chans[0].name), "%s", "rig0.vfo_a.rx");
   char *codec_request[] = {"rxcodec", "opuT", "describe"};
   active_window = "status";
   expected_window = "#testsite-rig0";
   output[0] = 0;
   fail_send = false;
   assert(!cmd_rxcodec(3, codec_request));
   assert(strstr(output, "Requested RX codec opuT") && strstr(output, "testsite.rig0.vfo-a.rx"));
   dict *fallback_notice = dict_new();
   dict_add(fallback_notice, "media.chan-uuid", "describe");
   dict_add(fallback_notice, "media.room", "#testsite-rig0");
   dict_add(fallback_notice, "media.status", "unavailable: server supplied no RTP endpoint");
   dict_add(fallback_notice, "media.transport", "direct RTP");
   dict_add(fallback_notice, "media.fallback", "proxy RTP");
   output[0] = 0;
   media_transport_print(fallback_notice);
   assert(strstr(output, "direct RTP unavailable: server supplied no RTP endpoint; falling back to proxy RTP"));
   assert(!strstr(output, "falling back via direct RTP"));
   dict_free(fallback_notice);
   expected_window = NULL;
   dict_free(description_rig);
   dict_free(description_station);
   description_rig = description_station = NULL;
   // Background connection metadata must not overwrite the shared VFO widget.
   static const rr_frontend_ops_t spy = {.codec_set_active = codec_widget_updated};
   registered_ops = &spy;
   selected_context = false;
   memset(known_chans, 0, sizeof(known_chans));
   known_chans[0] = (struct rr_client_media_chan){.uuid = "background", .subsystem = 1, .direction = 0, .vfo = 0, .codec = "pc16", .subscribed = true};
   test_active_vfo = 'A';
   media_room[0] = 0;
   announce("background", "opus", 0);
   dict *background_ack = dict_new();
   dict_add(background_ack, "media.chan-uuid", "background");
   dict_add(background_ack, "media.codec", "opus");
   dict_add_int(background_ack, "media.stream", 12);
   rrclient_media_subscribed(background_ack, ws_conn, false);
   dict_free(background_ack);
   assert(codec_widget_updates == 0);
   assert(!strcmp(rrclient_media_current_codec(false), "opus"));
   registered_ops = NULL;
   selected_context = true;
   known_chans[1] = (struct rr_client_media_chan){.uuid = "sdr-stream-0",
                                                  .name = "sdr0.slice0.transport.rx",
                                                  .subsystem = RR_BINFRAME_SUBSYS_AUDIO,
                                                  .direction = RR_BINFRAME_DIR_RX,
                                                  .rig = RR_BINFRAME_RIG_NA,
                                                  .vfo = 0,
                                                  .sdr_name = "sdr0.slice0",
                                                  .sdr_mode = "NFM",
                                                  .sdr_center_hz = 145700000,
                                                  .sdr_frequency_hz = 145800000,
                                                  .control_room = "#sdr-aabbccdd",
                                                  .room = "#sdr-aabbccdd",
                                                  .joined = true};
   known_chans[2] = (struct rr_client_media_chan){.uuid = "sdr-stream-1",
                                                  .name = "sdr0.slice1.transport.rx",
                                                  .subsystem = RR_BINFRAME_SUBSYS_AUDIO,
                                                  .direction = RR_BINFRAME_DIR_RX,
                                                  .rig = RR_BINFRAME_RIG_NA,
                                                  .vfo = 1,
                                                  .sdr_name = "sdr0.slice1",
                                                  .sdr_mode = "AM",
                                                  .sdr_center_hz = 145700000,
                                                  .sdr_frequency_hz = 145900000,
                                                  .control_room = "#sdr-bbccddee",
                                                  .room = "#sdr-bbccddee",
                                                  .joined = true};
   char slice[64];
   uint32_t frequency = 0, center = 0;
   const char *mode = NULL;
   assert(rrclient_media_sdr_vfo("#sdr-aabbccdd", slice, sizeof(slice), &frequency, &center, &mode));
   assert(!strcmp(slice, "sdr0.slice0") && frequency == 145800000 && center == 145700000 && !strcmp(mode, "NFM"));
   assert(rrclient_media_sdr_vfo("#sdr-bbccddee", slice, sizeof(slice), &frequency, &center, &mode));
   assert(!strcmp(slice, "sdr0.slice1") && frequency == 145900000 && !strcmp(mode, "AM"));
   assert(!rrclient_media_sdr_vfo("#testsite-rig0", slice, sizeof(slice), NULL, NULL, NULL));
   known_chans[1].joined = false;
   assert(!rrclient_media_sdr_vfo("#sdr-aabbccdd", slice, sizeof(slice), NULL, NULL, NULL));
   puts("PASS: SDR per-room VFO readback isolation and joined-room scoping");
   puts("PASS: background codec observations update their cache without repainting selected VFO codecs");
   puts("PASS: codec commands, UUID targeting, NONE, room subscriptions and active/pinned rig GPS");

   return 0;
}
