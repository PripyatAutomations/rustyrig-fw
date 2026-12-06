#include <rrclient/connection.state.h>
//
// rrclient/webcam.c: client-side webcam (v4l2) video source
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// Do not pay money this, except donations to the project, if you wish to.
// The software is not for sale. It is freely available, always.
//
// SPDX-License-Identifier: GPL-2.0-only
//
// When client.role is set to video-source in the config, we announce that
// role in the initial HELLO (PARITY: librrprotocol/ws.auth.c ws_send_hello),
// register as a media source after auth, grab frames from a v4l2 device
// (webcam.device) and push them as TX-direction SUBSYS_VIDEO binframes on
// the video media channel the server provisions.
//
// PARITY: librrprotocol/cli.main.c (video source frame routing)
#include <string.h>
#include <glib.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <librustyaxe/core.h>
#include <librustyaxe/transport.h>
#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/ws.mediachan.h>

#include <libfwdspmgr/fwdsp-mgr.h>
#include <rrclient/connman.h>

/* Video belongs to its initiating profile rather than the foreground tab. */
static char webcam_profile[128];
static rrconn_t *webcam_target(void) {
   rrconn_t *c = webcam_profile[0] ? rrclient_connection_find(webcam_profile) : NULL;

   return c && c->authenticated && c->is_ws ? c : NULL;
}

extern time_t now;

// GStreamer never links into rrclient: frame capture runs in a fwdsp
// subprocess which hands us frames via the fwdsp.frame.<codec> event.
static int webcam_fwdsp_chan = -1;
static uint32_t webcam_seq = 0;
static bool webcam_active = false;

// Register as a media source and make sure the video channel exists: a
// subscribe without a known uuid asks the server to create the channel for
// the given routing quadruple (PARITY: librrprotocol/ws.mediachan.c)
static void webcam_register_source(void) {
   rrconn_t *client = webcam_target();

   if (!client) {
      return;
   }
   media_send_source(client, NULL);

   // Ask the server to create/confirm the video channel we will feed
   dict *d = dict_new();

   if (d) {
      dict_add(d, "msg.type", "media");
      dict_add(d, "media.cmd", "subscribe");
      dict_add_ulong(d, "media.subsys", RR_BINFRAME_SUBSYS_VIDEO);
      dict_add_ulong(d, "media.dir", RR_BINFRAME_DIR_TX);
      dict_add_ulong(d, "media.vfo", RR_BINFRAME_VFO_NA);
      dict_add_ulong(d, "media.rig", RR_BINFRAME_RIG_NA);
      dict_add(d, "media.codec", "jpeg");
      dict_add(d, "media.descr", "Webcam video");
      dict_add_ulong(d, "media.ts", now);
      ws_send_dict(NULL, client, d, WEBSOCKET_OP_TEXT);
      dict_free(d);
   }
}

// Push one frame to the video channel as a TX-direction binframe; the
// server validates our source flag and fans it out to subscribers (PARITY:
// librrprotocol/cli.main.c - video source frame routing)
static void webcam_push_frame(const uint8_t *data, size_t len) {
   rrconn_t *client = webcam_target();

   if (!rrclient_connection_can_send_binary(client) || !data || len == 0 || len > RR_BINFRAME_MAX_PAYLOAD) {
      return;
   }
   const char codec[4] = {'j', 'p', 'e', 'g'};
   uint8_t *frame = NULL;
   int flen = rr_binframe_frame(&frame, RR_BINFRAME_SUBSYS_VIDEO, codec, RR_BINFRAME_DIR_TX, RR_BINFRAME_VFO_NA, RR_BINFRAME_RIG_NA, RR_BINFRAME_STREAM_NONE,
                                ++webcam_seq, mono_us(), data, len);

   if (flen < 0) {
      return;
   }

   if (rr_transport_queued_bytes(client->native_transport) > 262144 ||
       rr_transport_send_binary_message(client->native_transport, frame, (size_t)flen) != RR_TRANSPORT_OK) {
      /* Video is realtime: drop this frame instead of extending latency. */
      Log(LOG_DEBUG, "webcam", "Dropping video frame under transport pressure");
   }
   free(frame);
}

// Called via event_on_binary() when the fwdsp subprocess emits a captured frame
static void webcam_frame_cb(const char *event, const void *data, size_t len, rrconn_t *cptr, void *user) {
   if (!data || len == 0) {
      return;
   }
   webcam_push_frame((const uint8_t *)data, len);
}

// Start grabbing frames (called after auth when we're a video source)
void webcam_client_start(void) {
   if (!webcam_profile[0]) {
      rrconn_t *current = rrclient_connection_context();
      const char *name = current ? rrclient_connection_name(current) : NULL;

      if (name) {
         g_strlcpy(webcam_profile, name, sizeof(webcam_profile));
      }
   }
   rrconn_t *client = webcam_target();

   if (webcam_active || !client) {
      return;
   }
   const char *device = cfg_get("webcam.device");

   if (!device || device[0] == '\0') {
      device = "/dev/video0";
   }
   // Spawn the fwdsp capture subprocess; the pipeline itself (v4l2src ->
   // jpegenc) is defined in the fwdsp config, gstreamer lives entirely in
   // the subprocess. Frames arrive via the event bus.
   char event_name[32];

   snprintf(event_name, sizeof(event_name), "fwdsp.frame.%.4s", "jpeg");
   event_on_binary(event_name, webcam_frame_cb, NULL);
   webcam_fwdsp_chan = fwdsp_video_start("jpeg", true);

   if (webcam_fwdsp_chan < 0) {
      Log(LOG_CRIT, "webcam", "Failed to start fwdsp video pipeline for %s (device %s)", "jpeg", device);

      return;
   }
   webcam_active = true;
   webcam_register_source();
   Log(LOG_INFO, "webcam", "Client webcam capture started via fwdsp on %s", device);
}

void webcam_client_stop(void) {
   webcam_profile[0] = 0;

   if (webcam_fwdsp_chan < 0) {
      return;
   }
   fwdsp_codec_stop("jpeg", true);
   webcam_fwdsp_chan = -1;
   webcam_active = false;
}

// Event: auth state changed; when we're configured as a video source, start
// the capture once we're authorized
static void webcam_conn_event(const char *event, const char *data, rrconn_t *cptr, void *user) {
   if (!event) {
      return;
   }

   if (strcasecmp(event, "authorized") == 0) {
      const char *role = cfg_get("client.role");

      if (role && strcasecmp(role, "video-source") == 0 && cptr && !webcam_active) {
         const char *name = rrclient_connection_name(cptr);

         if (name) {
            g_strlcpy(webcam_profile, name, sizeof(webcam_profile));
         }
         webcam_client_start();
      }
   } else if (strcasecmp(event, "disconnected") == 0) {
      const char *name = cptr ? rrclient_connection_name(cptr) : NULL;

      if (name && !strcmp(name, webcam_profile)) {
         webcam_client_stop();
      }
   }
}

void webcam_client_register_events(void) {
   event_on("authorized", webcam_conn_event, NULL);
   event_on("disconnected", webcam_conn_event, NULL);
}
