//
// rrserver/timer.clocktick.c: Periodic (1hz) timer
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <libfwdspmgr/fwdsp-mgr.h>

#include <librrprotocol/rrprotocol.h>
#include <librrprotocol/wire.h>
#include <rrserver/faults.h>
#include <rrserver/ptt.h>
#include <rrserver/thermal.h>
#include <rrserver/backend.h>
#include <rrserver/media.h>
#include <rrserver/supervision.h>
#include <rrserver/performance.h>
#include <rrserver/relay.h>

extern struct timespec loop_start; // main.c
extern struct timespec mono_now;
extern int cfg_backend_announce_interval; // main.c: how many times to skip
// announcing unless diff

// This is the hardware limit, not reconfigurable
const time_t cfg_rig_hard_tot = RF_TALK_TIMEOUT;
static time_t be_poll_last = 0;
static int clock_expire_http_iter = 0;
static int clock_expire_fwdsp_iter = 0;
static rr_vfo_data_t last_vfo_state[MAX_VFOS];

void timer_profile_dump_fn(void *arg) {
   (void)arg;
#ifdef USE_PROFILING
   event_profile_dump();
   rr_wire_profile_dump();
   rr_relay_catalog_profile_dump();
#endif
   rrserver_performance_log_health();
}

void timer_performance_sample_fn(void *arg) {
   (void)arg;
   /* Keep the five-minute inventory and per-rig audio summaries independent
    * of the fifteen-minute profile/cluster-health reporting cadence. */
   rrserver_performance_sample();
   rrserver_media_log_audio_health();
}

// Here we do the things that aren't terribly time sensitive, with about a 1hz interval
void timer_clock_tick_fn(void *arg) {
   now = time(NULL);

   // Drain persistent callsign helper startup output without blocking media.
   ws_callsign_lookup_poll();

   rrserver_media_recording_tick();
   rrserver_supervision_tick();

   // Check thermals
   if (are_we_on_fire()) {
      rr_ptt_set_all_off_reason("thermal");
      rr_ptt_set_blocked(true);
      Log(LOG_CRIT, "core", "Radio is on fire?! Halted TX!");
   }

   // Has the TOT expired?
   if (global_tot_time > 0 && global_tot_time <= now) {
      rrconn_t *talker = whos_talking();
      Log(LOG_AUDIT, "ptt", "TOT (rig.tot: %d) expired, halting TX!", cfg_get_int("rig.tot", 300));
      // rr_ptt_set_all_off() also clears the talker's is_ptt/ptt_vfo, so
      // whos_talking() doesn't keep returning them after TOT.
      rr_ptt_set_all_off_reason("timeout");
      global_tot_time = 0;
      char msgbuf[HTTP_WS_MAX_MSG + 1];
      prepare_msg(msgbuf, sizeof(msgbuf), "TOT expired, halting TX! PTT User: %s", (talker ? talker->chatname : "**UNKNOWN***"));
      send_global_alert("***SERVER***", msgbuf);

      // Tell clients TX was halted by TOT so they can flag it in their UI.
      // NOTE: sent AFTER rr_ptt_set_all_off() so the confirmed cat.state.ptt
      // echo doesn't overwrite the client's TOT warning state.
      dict *tot_msg = dict_new();
      dict_add(tot_msg, "msg.type", "ptt.tot-expired");
      dict_add_int(tot_msg, "ptt.tot.secs", cfg_get_int("rig.tot", 300));
      dict_add_ulong(tot_msg, "msg.ts", now);

      if (talker) {
         dict_add(tot_msg, "ptt.tot.user", talker->chatname);

         if (talker->ptt_vfo >= 0 && talker->ptt_vfo < MAX_VFOS) {
            rr_vfo_t vfo = talker->ptt_vfo;
            dict_add(tot_msg, "ptt.tot.vfo", vfo_name(vfo));
            dict_add_long(tot_msg, "ptt.tot.freq", vfos[vfo].freq);
            dict_add(tot_msg, "ptt.tot.mode", vfo_mode_name(rr_get_mode(vfo)));
            dict_add_int(tot_msg, "ptt.tot.width", rr_get_width(vfo));
         }
      }
      ws_broadcast_dict(NULL, tot_msg, WEBSOCKET_OP_TEXT);
      dict_free(tot_msg);
   }
   // Send pings, drop dead connections, etc

   // Only expire fwdsp sessions every 10 seconds
   if (clock_expire_fwdsp_iter >= 30) {
      // deal with timed out en/decoders
      fwdsp_sweep_expired();
      clock_expire_fwdsp_iter = 0;
   } else {
      clock_expire_fwdsp_iter++;
   }

   // Only expire http sessions every third seconds
   if (clock_expire_http_iter >= 30) {
      http_expire_sessions();
      clock_expire_http_iter = 0;
   } else {
      clock_expire_http_iter++;
   }

   bool force_send_state = false;

   // Should we send rig state announcements?
   if ((be_poll_last + cfg_backend_announce_interval) <= now) {
      // Yes, we must send it
      force_send_state = true;
   }

   // save the vfo state for the next check
   for (int i = 0; i < MAX_VFOS; i++) {
      last_vfo_state[i] = vfos[i];
   }

   //   if (force_send_state || vfo_diff(vfos[i], last_vfo_state[i])) {
   if (force_send_state) {
      // send a cat.state message
      // Update the last polled time
      be_poll_last = now;
   }
}
