// SPDX-License-Identifier: GPL-2.0-only
/* Persistent utility DSP blocks, single core-thread owner. No GTK or TX.
 * Each block has an independently routable, initially muted PCM output. */
#include <rrclient/audio.blocks.h>
#include <rrclient/spectrum.af.h>
#include <rrclient/audio.processors.h>
#include <rrclient/audio.h>
#include <rrclient/audio.engine.h>
#include <rrclient/logic.model.h>
#include <rrclient/rrclient.h>
#include <rrclient/database.h>
#include <librustyaxe/event-bus.h>
#include <glib.h>
#include <math.h>
#include <string.h>
#include <stdio.h>

typedef struct {
   rr_audio_utility_info_t info;
   rr_audio_inline_gate_t gate;
   rr_audio_limiter_t limiter;
   rr_audio_autonotch_t notch;
   rr_audio_switch_t sw;
   rr_speech_detector_t vad;
   rr_comfort_noise_t noise;
   rr_audio_engine_t *mixer;
   bool mixer_running;
   gint64 last_mix_input_us;
   GMutex mix_lock;
   int16_t mix_pcm[2][960];
   size_t mix_frames;
   char mix_sources[RR_AUDIO_MIX_INPUT_MAX][64];
   unsigned char mix_masks[RR_AUDIO_MIX_INPUT_MAX];
   bool mix_checked[RR_AUDIO_MIX_INPUT_MAX];
   bool mix_ready;
   float other[320];
   bool other_valid;
   bool control_missing_reported;
   gint64 other_updated_us;
   gint64 speech_updated_us;
   gint64 notch_updated_us;
} utility_t;
static utility_t utilities[RR_AUDIO_UTILITY_MAX];
static rr_event_token_t utility_token;
static GSource *noise_timer;
static unsigned recursion_depth;
static bool utility_restoring;
unsigned rr_audio_utility_port_mask(char kind) {
   switch (kind) {
      case RR_UTILITY_AF_VIEW:
         return RR_UTILITY_IN_A;
      case RR_UTILITY_VFO_VIEW:
      case RR_UTILITY_RF_VIEW:
         return 0;
      case 'G':
      case 'S':
      case 'C':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A | RR_UTILITY_CONTROL;
      case 'L':
      case 'R':
      case 'M':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A;
      case 'P':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A;
      case 'F':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A | RR_UTILITY_CONTROL | RR_UTILITY_COS;
      case 'E':
         return RR_UTILITY_IN_A | RR_UTILITY_IN_B | RR_UTILITY_OUT_A | RR_UTILITY_OUT_B;
      case 'V':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A | RR_UTILITY_THRESHOLD | RR_UTILITY_COS | RR_UTILITY_VALUE;
      case 'N':
         return RR_UTILITY_OUT_A | RR_UTILITY_CONTROL;
      case 'W':
         return RR_UTILITY_IN_A | RR_UTILITY_IN_B | RR_UTILITY_OUT_A | RR_UTILITY_CONTROL;
      case 'D':
         return RR_UTILITY_IN_A | RR_UTILITY_OUT_A | RR_UTILITY_OUT_B | RR_UTILITY_CONTROL;
      case 'T':
         return RR_UTILITY_IN_A | RR_UTILITY_IN_B | RR_UTILITY_OUT_A | RR_UTILITY_OUT_B;
      default:
         return 0;
   }
}
/* Descriptors are built from the same kind masks used to validate
 * connection requests; the UI must not guess a block's pin semantics. */
size_t rr_audio_utility_describe(unsigned slot, rr_audio_utility_port_t *out, size_t capacity) {
   if (!out || !capacity || !slot || slot > RR_AUDIO_UTILITY_MAX || !utilities[slot - 1].info.active) {
      return 0;
   }
   const utility_t *u = &utilities[slot - 1];
   unsigned mask = rr_audio_utility_port_mask(u->info.kind);
   static const struct {
      unsigned bit;
      const char *name;
      rr_utility_signal_t signal;
      bool output;
      const char *unit;
      bool range;
      double low, high;
   } pins[] = {{RR_UTILITY_IN_A, "IN_L", RR_UTILITY_PCM, false, "PCM", false, 0, 0},
               {RR_UTILITY_IN_B, "IN_R", RR_UTILITY_PCM, false, "PCM", false, 0, 0},
               {RR_UTILITY_OUT_A, "OUT_L", RR_UTILITY_PCM, true, "PCM", false, 0, 0},
               {RR_UTILITY_OUT_B, "OUT_R", RR_UTILITY_PCM, true, "PCM", false, 0, 0},
               {RR_UTILITY_CONTROL, "CONTROL", RR_UTILITY_NUMBER, false, "normalized", true, 0, 1},
               {RR_UTILITY_THRESHOLD, "THRESHOLD", RR_UTILITY_NUMBER, false, "normalized", true, 0, 1},
               {RR_UTILITY_COS, "COS", RR_UTILITY_BOOLEAN, true, "bool", true, 0, 1},
               {RR_UTILITY_VALUE, "VALUE", RR_UTILITY_NUMBER, true, "normalized", true, 0, 1}};
   size_t total = 0;
   for (size_t i = 0; i < G_N_ELEMENTS(pins); i++) {
      if (!(mask & pins[i].bit)) {
         continue;
      }
      if (total < capacity) {
         rr_audio_utility_port_t *p = &out[total];
         *p = (rr_audio_utility_port_t){0};
         g_strlcpy(p->name, u->info.kind == 'F' && pins[i].bit == RR_UTILITY_CONTROL ? "REDUCTION_DB" : u->info.kind == 'F' && pins[i].bit == RR_UTILITY_COS ? "NOTCH ACTIVE" : pins[i].name, sizeof(p->name));
         p->port_id = pins[i].bit;
         p->signal = pins[i].signal;
         p->output = pins[i].output;
         p->multiplicity = pins[i].bit == RR_UTILITY_IN_A || pins[i].bit == RR_UTILITY_IN_B
                              ? ((u->info.kind == 'M' || u->info.kind == 'T' || u->info.kind == 'E' || u->info.kind == 'P') ? RR_AUDIO_MIX_INPUT_MAX : 1u)
                              : 1u;
         g_strlcpy(p->unit, u->info.kind == 'F' && pins[i].bit == RR_UTILITY_CONTROL ? "dB" : pins[i].unit, sizeof(p->unit));
         p->has_range = pins[i].range;
         p->minimum = pins[i].low;
         p->maximum = u->info.kind == 'F' && pins[i].bit == RR_UTILITY_CONTROL ? 60. : pins[i].high;
         p->rate_hz = p->signal == RR_UTILITY_PCM ? u->info.rate_hz : 0;
         if (pins[i].bit == RR_UTILITY_COS || pins[i].bit == RR_UTILITY_VALUE) {
            p->valid = u->info.kind == 'F' ? true : u->speech_updated_us > 0;
            p->current = u->info.kind == 'F' ? (u->info.notch_active ? 1. : 0.) : pins[i].bit == RR_UTILITY_COS ? (u->info.speech_detected ? 1. : 0.) : u->info.score;
         } else if (pins[i].bit == RR_UTILITY_THRESHOLD) {
            p->valid = true;
            p->current = u->info.threshold;
         } else if (pins[i].bit == RR_UTILITY_CONTROL) {
            /* The Auto-notch pin reports its saved dB setting until a
             * valid numeric wire overrides it. Other utility controls
             * continue to require actual live values. */
            double number = 0.;
            if (u->info.control[0] && audio_numeric_source_value(u->info.control, &number) && isfinite(number)) {
               p->valid = true;
               p->current = CLAMP(number, 0., u->info.kind == 'F' ? 60. : 1.);
            } else if (u->info.kind == 'F' && !u->info.control[0]) {
               p->valid = true;
               p->current = u->info.reduction_db;
            }
         }
      }
      total++;
   }
   return MIN(total, capacity);
}
/* Property schema is shared by every front end. Invalid or disconnected
 * block IDs cannot leak stale settings from a reused utility slot. */
size_t rr_audio_utility_properties(unsigned slot, rr_audio_utility_property_t *out, size_t capacity) {
   rr_audio_utility_info_t info;
   if (!out || !capacity || !rr_audio_utility_get(slot, &info)) return 0;
   size_t count = 0;
#define PROP(key, title, units, val, lo, hi, increment, editable, check) do { \
   if (count < capacity) out[count] = (rr_audio_utility_property_t){ \
      .name=(key), .label=(title), .unit=(units), .value=(val), \
      .minimum=(lo), .maximum=(hi), .step=(increment), \
      .writable=(editable), .boolean=(check) }; \
   count++; \
} while (0)
   PROP("rate_hz", "PCM sample rate", "Hz", info.rate_hz, 16000, 48000, 1, false, false);
   PROP("muted_pcm", "Output muted", "", info.muted_pcm, 0, 1, 1, true, true);
   switch (info.kind) {
      case 'F':
         PROP("reduction_db", "Tone suppression", "dB", info.reduction_db, 0, 60, 1, true, false);
         PROP("notch_cw_enabled", "Suppress CW", "", info.notch_cw_enabled, 0, 1, 1, true, true);
         PROP("notch_carrier_enabled", "Suppress steady carriers", "", info.notch_carrier_enabled, 0, 1, 1, true, true);
         PROP("notch_cw_detect_ms", "CW detection window", "ms", info.notch_cw_detect_ms, 40, 2000, 20, true, false);
         PROP("notch_carrier_detect_ms", "Carrier detection window", "ms", info.notch_carrier_detect_ms, 100, 10000, 100, true, false);
         PROP("notch_max_cw", "Maximum CW notches", "", info.notch_max_cw, 0, 4, 1, true, false);
         PROP("notch_max_carriers", "Maximum carrier notches", "", info.notch_max_carriers, 0, 2, 1, true, false);
         PROP("notch_cw_tail_ms", "CW decay / hold", "ms", info.notch_cw_tail_ms, 100, 30000, 500, true, false);
         PROP("notch_carrier_tail_ms", "Carrier decay / hold", "ms", info.notch_carrier_tail_ms, 1000, 120000, 1000, true, false);
         PROP("notch_count", "Active notches", "", info.notch_count, 0, RR_AUDIO_AUTONOTCH_TRACKS, 1, false, false);
         PROP("notch_hz", "Detected carrier", "Hz", info.notch_hz, 0, 8000, 1, false, false);
         PROP("notch_width_hz", "Notch width (-3 dB)", "Hz", info.notch_width_hz, 0, 8000, .1, false, false);
         PROP("notch_active", "Notch active", "", info.notch_active, 0, 1, 1, false, true);
         /* Live read-only bank status, also available to the GTK inspector. */
         static const char *hz_keys[RR_AUDIO_AUTONOTCH_TRACKS] =
            {"notch_1_hz","notch_2_hz","notch_3_hz","notch_4_hz","notch_5_hz","notch_6_hz"};
         static const char *hz_labels[RR_AUDIO_AUTONOTCH_TRACKS] =
            {"Notch 1 frequency","Notch 2 frequency","Notch 3 frequency","Notch 4 frequency","Notch 5 frequency","Notch 6 frequency"};
         static const char *mode_keys[RR_AUDIO_AUTONOTCH_TRACKS] =
            {"notch_1_mode","notch_2_mode","notch_3_mode","notch_4_mode","notch_5_mode","notch_6_mode"};
         static const char *hold_keys[RR_AUDIO_AUTONOTCH_TRACKS] =
            {"notch_1_hold_ms","notch_2_hold_ms","notch_3_hold_ms","notch_4_hold_ms","notch_5_hold_ms","notch_6_hold_ms"};
         static const char *active_keys[RR_AUDIO_AUTONOTCH_TRACKS] =
            {"notch_1_active","notch_2_active","notch_3_active","notch_4_active","notch_5_active","notch_6_active"};
         for (unsigned i = 0; i < RR_AUDIO_AUTONOTCH_TRACKS; i++) {
            PROP(hz_keys[i], hz_labels[i], "Hz", info.notch_tracks[i].hz, 0, 8000, 1, false, false);
            PROP(mode_keys[i], "Track mode (1=CW 2=carrier)", "", info.notch_tracks[i].mode, 0, 2, 1, false, false);
            PROP(hold_keys[i], "Track hold remaining", "ms", info.notch_tracks[i].hold_ms, 0, 120000, 1, false, false);
            PROP(active_keys[i], "Track active", "", info.notch_tracks[i].active, 0, 1, 1, false, true);
         }
         break;
      case 'G':
      case 'S':
      case 'V':
         PROP("threshold", "Threshold", info.kind == 'G' ? "dBFS" : "normalized",
              info.threshold, info.kind == 'G' ? -80 : 0, info.kind == 'G' ? 0 : 1, .05, true, false);
         if (info.kind == 'V') break;
         PROP("offset", "Adaptive margin", "dB", info.offset, 3, 36, 1, true, false);
         PROP("adaptive", "Adaptive tracking", "", info.adaptive, 0, 1, 1, true, true);
         PROP("comfort", "Comfort noise", "", info.comfort, 0, 1, 1, true, true);
         break;
      case 'L':
         PROP("ceiling", "Peak ceiling", "dBFS", info.threshold, -40, 0, 1, true, false);
         PROP("mode", "Limiter mode", "", info.limiter_mode, 0, 2, 1, true, false);
         break;
      case 'N':
      case 'C':
         PROP("level", "Noise level", "dBFS", info.value, -100, -18, 1, true, false);
         break;
      case 'W':
      case 'D':
         PROP("select", "Selected path", "normalized", info.value, 0, 1, .05, true, false);
         break;
      default:
         break;
   }
#undef PROP
   return MIN(count, capacity);
}
static gboolean valid_kind(char kind) {
   return kind != 0 && strchr("GSLVNWCDMTREPFHUX", kind) != NULL;
}
static void util_key(char *out, size_t size, unsigned slot, const char *name) {
   g_snprintf(out, size, "audio.utility.%u.%s", slot, name);
}
static void util_save(unsigned slot, const char *name, const char *value) {
   char key[96];
   util_key(key, sizeof(key), slot, name);
   rrclient_database_setting_set(key, value);
}
static void util_save_num(unsigned slot, const char *name, float value) {
   char number[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(number, sizeof(number), "%.4f", value);
   util_save(slot, name, number);
}
static void util_id(unsigned slot, char *id, size_t size) {
   g_snprintf(id, size, "proc.utility.%u", slot);
}
static float constrain(float x, float lo, float hi) {
   return isfinite(x) ? CLAMP(x, lo, hi) : lo;
}
static void util_init_slot(unsigned slot, char kind) {
   utility_t *u = &utilities[slot - 1];
   memset(u, 0, sizeof(*u));
   u->info.active = true;
   u->info.kind = kind;
   u->info.rate_hz = 16000;
   u->info.route = 'M';
   u->info.route_b = 'M';
   u->info.threshold = kind == 'V' ? .5f : kind == 'S' ? .6f : kind == 'L' ? -1.f : -36.f;
   u->info.offset = 15.f;
   u->info.value = (kind == 'W' || kind == 'D') ? 0.f : -48.f;
   u->info.adaptive = true;
   u->info.reduction_db = 30.f;
   rr_audio_autonotch_init(&u->notch);
   u->info.notch_hold_ms = u->notch.cw_tail_ms;
   u->info.notch_cw_enabled = true;
   u->info.notch_carrier_enabled = true;
   u->info.notch_cw_tail_ms = u->notch.cw_tail_ms;
   u->info.notch_carrier_tail_ms = u->notch.carrier_tail_ms;
   u->info.notch_cw_detect_ms = u->notch.cw_detect_ms;
   u->info.notch_carrier_detect_ms = u->notch.carrier_detect_ms;
   u->info.notch_max_cw = u->notch.max_cw;
   u->info.notch_max_carriers = u->notch.max_carriers;
   u->info.auto_follow = (kind == 'E');
   rr_audio_inline_gate_init(&u->gate, 16000, 1, 0xbed00000u + slot * 109u);
   if (kind == 'S') {
      rr_audio_squelch_set(&u->gate.gate, .6f, .4f);
   }
   if (kind == 'C') {
      u->info.comfort = true;
      u->info.adaptive = false;
      u->gate.comfort_enabled = true;
      rr_audio_inline_gate_set_adaptive(&u->gate, false, 15.f);
      rr_comfort_noise_set(&u->gate.noise, -48.f, 80.f);
   }
   rr_audio_limiter_init(&u->limiter, 16000, 1);
   rr_audio_switch_init(&u->sw, 16000, 1);
   rr_speech_detector_init(&u->vad, 16000);
   rr_comfort_noise_init(&u->noise, 16000, 1, 0xface0000u + slot * 17u);
}
static bool util_reaches(unsigned current, unsigned target, unsigned depth) {
   if (current == target) {
      return true;
   }
   if (depth > RR_AUDIO_UTILITY_MAX) {
      return true;
   }
   char id[64], second[64];
   util_id(current, id, sizeof(id));
   g_snprintf(second, sizeof(second), "proc.utility.%u.B", current);
   for (unsigned s = 1; s <= RR_AUDIO_UTILITY_MAX; s++) {
      const utility_t *u = &utilities[s - 1];
      if (!u->info.active) {
         continue;
      }
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (u->mix_masks[j] && (!strcmp(u->mix_sources[j], id) || !strcmp(u->mix_sources[j], second))) {
            if (util_reaches(s, target, depth + 1)) {
               return true;
            }
         }
      }
      if (!strcmp(u->info.source_a, id) || !strcmp(u->info.source_b, id) || !strcmp(u->info.source_a, second) || !strcmp(u->info.source_b, second)) {
         if (util_reaches(s, target, depth + 1)) {
            return true;
         }
      }
   }
   return false;
}
/* The engine callback runs on its own clock. Hand off bounded PCM to
 * the core timer; never enter graph routing from the mixer thread. */
static void util_mix_output(const int16_t *pcm, size_t frames, void *user) {
   utility_t *u = user;
   g_mutex_lock(&u->mix_lock);
   size_t n = MIN(frames, (size_t)960);
   for (size_t i = 0; i < n; i++) {
      u->mix_pcm[0][i] = pcm[2 * i];
      u->mix_pcm[1][i] = pcm[2 * i + 1];
   }
   u->mix_frames = n;
   u->mix_ready = true;
   g_mutex_unlock(&u->mix_lock);
}
static void util_mix_close(utility_t *u) {
   if (!u->mixer) {
      return;
   }
   rr_audio_engine_free(u->mixer);
   u->mixer = NULL;
   g_mutex_clear(&u->mix_lock);
}
static int util_listener_index(const utility_t *u, const char *id) {
   if (!u || !id || !*id) {
      return -1;
   }
   for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
      if (u->mix_masks[i] && !strcmp(u->mix_sources[i], id)) {
         return (int)i;
      }
   }
   return -1;
}
static bool util_listener_has(const utility_t *u, const char *id) {
   return id && (!*id || util_listener_index(u, id) >= 0);
}
static void util_listener_flush(utility_t *u) {
   if (!u || !u->mixer) {
      return;
   }
   for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
      if (u->mix_masks[i]) {
         rr_audio_engine_remove_stream(u->mixer, u->mix_sources[i]);
      }
   }
}
static bool util_listener_choose(utility_t *u, const char *id) {
   if (!u || (u->info.kind != 'E' && u->info.kind != 'P') || !util_listener_has(u, id)) {
      return false;
   }
   if (!strcmp(u->info.selected_source, id)) {
      return false;
   }
   util_listener_flush(u);
   g_strlcpy(u->info.selected_source, id, sizeof(u->info.selected_source));
   event_emit("client.audio.route.changed", NULL, NULL);
   return true;
}
static void util_listener_save_checked(unsigned slot, utility_t *u, unsigned index) {
   if (utility_restoring || !u || index >= RR_AUDIO_MIX_INPUT_MAX) {
      return;
   }
   char name[32], value[80];
   g_snprintf(name, sizeof(name), "enabled.%u", index);
   if (!u->mix_masks[index]) {
      util_save(slot, name, "");
   } else {
      g_snprintf(value, sizeof(value), "%u:%s", u->mix_checked[index] ? 1u : 0u, u->mix_sources[index]);
      util_save(slot, name, value);
   }
}
static void util_listener_autofollow(void) {
   static gint64 last_scan_us;
   gint64 now = g_get_monotonic_time();
   if (now - last_scan_us < 200000) {
      return;
   }
   last_scan_us = now;
   bool enabled = false;
   for (unsigned i = 0; i < RR_AUDIO_UTILITY_MAX; i++) {
      const utility_t *u = &utilities[i];
      if (!u->info.active || u->info.kind != 'E' || !u->info.auto_follow) {
         continue;
      }
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (u->mix_masks[j]) {
            enabled = true;
            break;
         }
      }
      if (enabled) {
         break;
      }
   }
   /* An autoloaded but unconnected listener must not inventory every
    * receiver continuously. There is no selection to update yet. */
   if (!enabled) {
      return;
   }
   struct rrclient_rx_stream streams[128] = {0};
   size_t count = MIN(audio_rx_streams(streams, G_N_ELEMENTS(streams)), G_N_ELEMENTS(streams));
   const char *active = "";
   for (size_t i = 0; i < count; i++) {
      if (streams[i].active_rx) {
         active = streams[i].id;
         break;
      }
   }
   for (unsigned i = 0; i < RR_AUDIO_UTILITY_MAX; i++) {
      utility_t *u = &utilities[i];
      if (!u->info.active || u->info.kind != 'E' || !u->info.auto_follow) {
         continue;
      }
      util_listener_choose(u, util_listener_has(u, active) ? active : "");
   }
}
static guint64 utility_graph_edit_revision;
static void util_apply(const rr_audio_utility_request_t *r) {
   if (!r) {
      return;
   }
   /* B = clone a utility's CONFIGURATION as an independent instance.
    * The core thread validates and allocates it atomically. Never copy
    * source_a/source_b/control, mixer memberships, output routes or timers. */
   if (r->action == 'B') {
      unsigned source_slot = 0;
      char tail = 0;
      if (sscanf(r->source, "proc.utility.%u%c", &source_slot, &tail) != 1 || !source_slot || source_slot > RR_AUDIO_UTILITY_MAX ||
          !utilities[source_slot - 1].info.active) {
         return;
      }
      unsigned destination = r->slot;
      if (!destination) {
         for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
            if (!utilities[i - 1].info.active) {
               destination = i;
               break;
            }
         }
      }
      if (!destination || destination > RR_AUDIO_UTILITY_MAX || utilities[destination - 1].info.active) {
         return;
      }
      rr_audio_utility_info_t original = utilities[source_slot - 1].info;
      rr_audio_utility_request_t child = {
         .action = 'A', .slot = destination, .kind = original.kind, .value = original.rate_auto ? 0.f : (float)original.rate_hz};
      util_apply(&child);
      if (!utilities[destination - 1].info.active) {
         return;
      }
      /* Parameter updates all go through the normal validated setter so
       * DSP state and persistence match; none can create a connection. */
      rr_audio_utility_request_t prop = {.action = 'P', .slot = destination};
#define CLONE_PROP(name, val)                                                                                                                                  \
   do {                                                                                                                                                        \
      g_strlcpy(prop.property, (name), sizeof(prop.property));                                                                                                 \
      prop.value = (float)(val);                                                                                                                               \
      util_apply(&prop);                                                                                                                                       \
   } while (0)
      if (original.kind == 'F') {
         CLONE_PROP("reduction_db", original.reduction_db);
         CLONE_PROP("notch_cw_enabled", original.notch_cw_enabled);
         CLONE_PROP("notch_carrier_enabled", original.notch_carrier_enabled);
         CLONE_PROP("notch_cw_detect_ms", original.notch_cw_detect_ms);
         CLONE_PROP("notch_carrier_detect_ms", original.notch_carrier_detect_ms);
         CLONE_PROP("notch_max_cw", original.notch_max_cw);
         CLONE_PROP("notch_max_carriers", original.notch_max_carriers);
         CLONE_PROP("notch_cw_tail_ms", original.notch_cw_tail_ms);
         CLONE_PROP("notch_carrier_tail_ms", original.notch_carrier_tail_ms);
      } else if (original.kind == 'L') {
         CLONE_PROP("ceiling", original.threshold);
         CLONE_PROP("mode", original.limiter_mode);
      } else if (original.kind == 'N' || original.kind == 'C') {
         CLONE_PROP("level", original.value);
      } else if (original.kind == 'W' || original.kind == 'D') {
         CLONE_PROP("select", original.value);
      } else {
         CLONE_PROP("threshold", original.threshold);
      }
      CLONE_PROP("offset", original.offset);
      CLONE_PROP("adaptive", original.adaptive);
      CLONE_PROP("comfort", original.comfort);
#undef CLONE_PROP
      if (original.muted_pcm) {
         util_apply(&(rr_audio_utility_request_t){.action = 'U', .slot = destination, .value = 1.f});
      }
      if (original.kind == 'E' && !original.auto_follow) {
         util_apply(&(rr_audio_utility_request_t){.action = 'F', .slot = destination, .value = 0.f});
      }
      return;
   }
   gint64 edit_started = g_get_monotonic_time();
   unsigned slot = r->slot;
   if (r->action == 'A' && slot == 0) {
      for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
         if (!utilities[i - 1].info.active) {
            slot = i;
            break;
         }
      }
   }
   if (!slot || slot > RR_AUDIO_UTILITY_MAX) {
      return;
   }
   utility_t *u = &utilities[slot - 1];
   /* The core owns endpoint resolution, including queued create->wire.
    * No display string is involved. Adapt to existing DSP wiring actions
    * until all source endpoints have their own typed socket IDs. */
   rr_audio_utility_request_t resolved;
   if (r->action == 'W') {
      if (!u->info.active || !memchr(r->source, 0, sizeof(r->source)) ||
          !(rr_audio_utility_port_mask(u->info.kind) & r->port_id) ||
          (r->value != 0.f && r->value != 1.f)) {
         return;
      }
      resolved = *r;
      switch (r->port_id) {
         case RR_UTILITY_IN_A: resolved.action = 'I'; break;
         case RR_UTILITY_IN_B: resolved.action = 'J'; break;
         case RR_UTILITY_CONTROL:
         case RR_UTILITY_THRESHOLD: resolved.action = 'C'; break;
         default: return;
      }
      if (r->value == 1.f) {
         if (!r->source[0]) {
            return;
         }
      } else if (u->mixer && resolved.action != 'C') {
         if (!r->source[0]) {
            return;
         }
         resolved.action = resolved.action == 'I' ? 'X' : 'Y';
      } else {
         const char *current = resolved.action == 'I' ? u->info.source_a :
                               resolved.action == 'J' ? u->info.source_b : u->info.control;
         if (r->source[0] && strcmp(current, r->source)) {
            return;
         }
         resolved.source[0] = 0;
      }
      r = &resolved;
   }
   char id[64];
   util_id(slot, id, sizeof(id));
   if (r->action == 'A') {
      if (!valid_kind(r->kind) || u->info.active) {
         return;
      }
      unsigned rate = 16000;
      bool auto_rate = r->kind == 'R' && r->value == 0.f;
      if (auto_rate) {
         rate = audio_hq_rate_hz();
      } else if ((r->kind == 'M' || r->kind == 'T' || r->kind == 'R' || r->kind == 'E' || r->kind == 'P') && (r->value == 44100.f || r->value == 48000.f)) {
         rate = (unsigned)r->value;
      }
      if (!rate || (r->kind == 'R' && rate != 16000 && rate != audio_hq_rate_hz())) {
         /* A hidden second SRC from this output into the playback bus
          * would violate the single-conversion audio topology. */
         return;
      }
      const rr_pcm_stream_format_t fmt = {rate, 1, RR_PCM_S16LE};
      if (!rr_audio_utility_radio_view(r->kind)) {
         if (!audio_local_rx_start_format(id, &fmt)) {
            return;
         }
         /* A new processor must remain silent until explicitly routed. */
         if (!audio_utility_set_pcm_route(id, 'M')) {
            audio_local_rx_stop(id);
            return;
         }
      } else if (r->kind == RR_UTILITY_AF_VIEW) {
         rr_af_spectrum_forget(id);
      }
      if (r->kind == 'D' || r->kind == 'T' || r->kind == 'E') {
         char second[64];
         g_snprintf(second, sizeof(second), "%s.B", id);
         if (!audio_local_rx_start_format(second, &fmt) || !audio_utility_set_pcm_route(second, 'M')) {
            audio_local_rx_stop(second);
            audio_local_rx_stop(id);
            return;
         }
      }
      util_init_slot(slot, r->kind);
      u->info.rate_hz = rate;
      u->info.rate_auto = auto_rate;
      if (r->kind == 'M' || r->kind == 'T' || r->kind == 'R' || r->kind == 'E' || r->kind == 'P') {
         g_mutex_init(&u->mix_lock);
         u->mixer = rr_audio_engine_new_rate(rate, util_mix_output, u);
         /* The autoloaded listener starts disconnected. Do not spawn a
          * 50Hz mixer thread until selected PCM actually arrives. */
         if (!u->mixer || (r->kind != 'E' && r->kind != 'P' && !rr_audio_engine_start(u->mixer))) {
            rr_audio_engine_free(u->mixer);
            g_mutex_clear(&u->mix_lock);
            audio_local_rx_stop(id);
            if (r->kind == 'T' || r->kind == 'E') {
               char second[64];
               g_snprintf(second, sizeof(second), "%s.B", id);
               audio_local_rx_stop(second);
            }
            memset(u, 0, sizeof(*u));
            return;
         }
         u->mixer_running = r->kind != 'E' && r->kind != 'P';
      }
      if (r->slot == 0 || !r->property[0]) {
         util_save(slot, "kind", (char[]){r->kind, 0});
         if (auto_rate) {
            util_save(slot, "rate", "auto");
         } else {
            util_save_num(slot, "rate", (float)rate);
         }
         util_save(slot, "route", "M");
      }
      /* Only a newly created first AF viewer receives a default PCM wire.
       * Never rewire restored graphs or subsequent diagnostic viewers. */
      if (!utility_restoring && r->kind == RR_UTILITY_AF_VIEW) {
         bool first = true;
         for (unsigned i = 0; i < RR_AUDIO_UTILITY_MAX; i++) {
            if (i != slot - 1 && utilities[i].info.active && utilities[i].info.kind == RR_UTILITY_AF_VIEW) {
               first = false;
               break;
            }
         }
         if (first) {
            g_strlcpy(u->info.source_a, "local.src.dsp0", sizeof(u->info.source_a));
            util_save(slot, "input", u->info.source_a);
         }
      }
   } else if (!u->info.active ||
              (rr_audio_utility_radio_view(u->info.kind) && r->action != 'D' &&
               !(u->info.kind == RR_UTILITY_AF_VIEW && r->action == 'I'))) {
      return;
   } else if (r->action == 'D') {
      unsigned incoming = 0;
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (u->mix_masks[j]) {
            incoming++;
         }
      }
      if (!utility_restoring) {
         Log(LOG_INFO, "audio.graph.edit",
             "revision=%" G_GUINT64_FORMAT " action=delete"
             " block=%s kind=%c connected-inputs=%u route=%c"
             " scoped-output=utility (other streams are not explicitly reset)",
             ++utility_graph_edit_revision, id, u->info.kind, incoming, u->info.route);
      }
      util_mix_close(u);
      rr_logic_signal(id, false, false);
      if (u->info.kind == RR_UTILITY_AF_VIEW) rr_af_spectrum_forget(id);
      if (!rr_audio_utility_radio_view(u->info.kind)) audio_local_rx_stop(id);
      if (u->info.kind == 'D' || u->info.kind == 'T' || u->info.kind == 'E') {
         char second[64];
         g_snprintf(second, sizeof(second), "%s.B", id);
         audio_local_rx_stop(second);
      }
      for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
         char key[32];
         g_snprintf(key, sizeof(key), "mix.%u", i);
         util_save(slot, key, "");
         g_snprintf(key, sizeof(key), "enabled.%u", i);
         util_save(slot, key, "");
      }
      util_save(slot, "route_b", "M");
      util_save(slot, "kind", "");
      util_save(slot, "input", "");
      util_save(slot, "input_b", "");
      util_save(slot, "route", "M");
      util_save(slot, "muted_pcm", "");
      util_save(slot, "control", "");
      util_save(slot, "selected", "");
      util_save(slot, "manual", "");
      util_save(slot, "auto", "");
      memset(u, 0, sizeof(*u));
   } else if ((u->info.kind == 'P' || u->info.kind == 'E') && r->action == 'H') {
      /* Explicitly silence the selector without destroying its cables. */
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (!u->mix_masks[j]) {
            continue;
         }
         if (u->mix_checked[j]) {
            rr_audio_engine_remove_stream(u->mixer, u->mix_sources[j]);
         }
         u->mix_checked[j] = false;
         util_listener_save_checked(slot, u, j);
      }
      u->info.selected_source[0] = 0;
      u->info.manual_source[0] = 0;
      u->info.auto_follow = false;
      util_save(slot, "auto", "0");
      util_save(slot, "manual", "");
      event_emit("client.audio.route.changed", NULL, NULL);
   } else if ((u->info.kind == 'E' || u->info.kind == 'P') && (r->action == 'Z' || r->action == 'K')) {
      /* Z solo (long press), K checks a stream without removing cables.
       * Manual state remains intact while Auto follows the active tab. */
      if (!memchr(r->source, 0, sizeof(r->source)) || !r->source[0] || !isfinite(r->value)) {
         return;
      }
      int picked = util_listener_index(u, r->source);
      if (picked < 0) {
         return;
      }
      if (u->info.auto_follow) {
         util_listener_flush(u);
      }
      u->info.auto_follow = false;
      util_save(slot, "auto", "0");
      if (r->action == 'Z' || u->info.kind == 'P') {
         for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
            if (!u->mix_masks[j]) {
               continue;
            }
            bool enabled = j == (unsigned)picked;
            if (u->mix_checked[j] && !enabled && u->mixer) {
               rr_audio_engine_remove_stream(u->mixer, u->mix_sources[j]);
            }
            u->mix_checked[j] = enabled;
            util_listener_save_checked(slot, u, j);
         }
         g_strlcpy(u->info.manual_source, r->source, sizeof(u->info.manual_source));
         util_save(slot, "manual", u->info.manual_source);
      } else {
         bool enabled = r->value >= .5f;
         if (u->mix_checked[picked] && !enabled && u->mixer) {
            rr_audio_engine_remove_stream(u->mixer, r->source);
         }
         u->mix_checked[picked] = enabled;
         util_listener_save_checked(slot, u, (unsigned)picked);
      }
      u->info.selected_source[0] = 0;
      event_emit("client.audio.route.changed", NULL, NULL);
   } else if (u->info.kind == 'E' && r->action == 'F') {
      if (!isfinite(r->value)) {
         return;
      }
      bool enabled = r->value >= .5f;
      if (u->info.auto_follow != enabled) {
         util_listener_flush(u);
      }
      u->info.auto_follow = enabled;
      util_save(slot, "auto", enabled ? "1" : "0");
      u->info.selected_source[0] = 0;
      event_emit("client.audio.route.changed", NULL, NULL);
   } else if (u->mixer && strchr("IJXY", r->action)) {
      if (!memchr(r->source, 0, sizeof(r->source)) || !r->source[0]) {
         return;
      }
      if (u->info.kind == 'R') {
         if (r->action == 'J' || r->action == 'Y') {
            return;
         }
         /* Resampler has exactly one input; replacing it disconnects
          * the previous cable, never silently mixes two producers. */
         if (r->action == 'I' && u->mix_masks[0] && strcmp(u->mix_sources[0], r->source)) {
            rr_audio_engine_remove_stream(u->mixer, u->mix_sources[0]);
            u->mix_masks[0] = 0;
            u->mix_sources[0][0] = 0;
            util_save(slot, "mix.0", "");
         }
      }
      unsigned bit = (r->action == 'J' || r->action == 'Y') && (u->info.kind == 'T' || u->info.kind == 'E') ? 2u : 1u;
      bool add = r->action == 'I' || r->action == 'J';
      unsigned parent = 0;
      if (add && sscanf(r->source, "proc.utility.%u", &parent) == 1 && parent && parent <= RR_AUDIO_UTILITY_MAX && util_reaches(slot, parent, 0)) {
         return;
      }
      unsigned index = RR_AUDIO_MIX_INPUT_MAX, free_index = RR_AUDIO_MIX_INPUT_MAX;
      for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
         if (u->mix_masks[i] && !strcmp(u->mix_sources[i], r->source)) {
            index = i;
            break;
         }
         if (!u->mix_masks[i] && free_index == RR_AUDIO_MIX_INPUT_MAX) {
            free_index = i;
         }
      }
      if (index == RR_AUDIO_MIX_INPUT_MAX) {
         index = free_index;
      }
      if (u->info.kind == 'R' && index != 0) {
         return;
      }
      if (index == RR_AUDIO_MIX_INPUT_MAX || (!add && !u->mix_masks[index])) {
         return;
      }
      unsigned mask = add ? u->mix_masks[index] | bit : u->mix_masks[index] & ~bit;
      if (mask) {
         rr_pcm_stream_format_t registered;
         if (rr_audio_engine_stream_format(u->mixer, r->source, &registered)) {
            if (!rr_audio_engine_route_preserve(u->mixer, r->source, mask == 3 ? 'S' : mask == 2 ? 'R' : 'L')) {
               return;
            }
         }
         g_strlcpy(u->mix_sources[index], r->source, 64);
      } else {
         rr_audio_engine_remove_stream(u->mixer, r->source);
         u->mix_sources[index][0] = 0;
      }
      bool was_empty = !u->mix_masks[index];
      u->mix_masks[index] = mask;
      if ((u->info.kind == 'E' || u->info.kind == 'P')) {
         if (!mask) {
            u->mix_checked[index] = false;
         } else if (was_empty) {
            u->mix_checked[index] = u->info.kind == 'E';
         }
         util_listener_save_checked(slot, u, index);
         if (!mask && !strcmp(u->info.selected_source, r->source)) {
            util_listener_choose(u, "");
         }
      }
      char key[32], value[80];
      g_snprintf(key, sizeof(key), "mix.%u", index);
      g_snprintf(value, sizeof(value), "%u:%s", mask, u->mix_sources[index]);
      util_save(slot, key, value);
   } else if (r->action == 'I' || r->action == 'J') {
      if (!memchr(r->source, 0, sizeof(r->source))) {
         return;
      }
      if (r->action == 'J' && u->info.kind != 'W' && u->info.kind != 'M') {
         return;
      }
      /* Source identity is validated against a registered upstream PCM
       * stream when packets arrive; never allow self-links or graph cycles. */
      unsigned parent = 0;
      char extra = 0;
      if (sscanf(r->source, "proc.utility.%u%c", &parent, &extra) >= 1 && parent >= 1 && parent <= RR_AUDIO_UTILITY_MAX && util_reaches(slot, parent, 0)) {
         return;
      }
      if (r->source[0] && (!g_utf8_validate(r->source, -1, NULL) || strlen(r->source) >= 64)) {
         return;
      }
      char *dest = r->action == 'I' ? u->info.source_a : u->info.source_b;
      if (u->mixer && strcmp(dest, r->source)) {
         if (r->source[0] && (!rr_audio_engine_add_stream(u->mixer, r->source) || !rr_audio_engine_route(u->mixer, r->source, 'S'))) {
            return;
         }
         const char *other = r->action == 'I' ? u->info.source_b : u->info.source_a;
         if (dest[0] && strcmp(dest, other)) {
            rr_audio_engine_remove_stream(u->mixer, dest);
         }
      }
      if (u->info.kind == RR_UTILITY_AF_VIEW && strcmp(dest, r->source))
         rr_af_spectrum_forget(id);
      g_strlcpy(dest, r->source, 64);
      if (r->action == 'J') {
         u->other_valid = false;
         u->other_updated_us = 0;
      }
      util_save(slot, r->action == 'I' ? "input" : "input_b", dest);
   } else if (r->action == 'C') {
      if ((u->info.kind != 'G' && u->info.kind != 'S' && u->info.kind != 'W' && u->info.kind != 'D' && u->info.kind != 'N' && u->info.kind != 'C' &&
           u->info.kind != 'V' && u->info.kind != 'F') ||
          !memchr(r->source, 0, sizeof(r->source)) ||
          (r->source[0] && !g_str_has_prefix(r->source, "control.") && !g_str_has_prefix(r->source, "proc.utility."))) {
         return;
      }
      if (g_str_has_prefix(r->source, "proc.utility.")) {
         unsigned parent = 0;
         char extra = 0;
         if (sscanf(r->source, "proc.utility.%u%c", &parent, &extra) != 1 || !parent || parent > RR_AUDIO_UTILITY_MAX || !utilities[parent - 1].info.active ||
             utilities[parent - 1].info.kind != 'V') {
            Log(LOG_WARN, "audio.graph.edit", "Cannot bind %s CONTROL to %s: source is not a Speech Detector COS", id, r->source);
            return;
         }
         if (util_reaches(slot, parent, 0)) {
            Log(LOG_WARN, "audio.graph.edit",
                "Cannot bind %s CONTROL to %s COS: feedback loop. "
                "Feed Speech Detector and Squelch from the same pre-squelch RX source.",
                id, r->source);
            return;
         }
      }
      g_strlcpy(u->info.control, r->source, 64);
      u->control_missing_reported = false;
      util_save(slot, "control", u->info.control);
      if (!utility_restoring && u->info.control[0]) {
         Log(LOG_INFO, "audio.graph.edit", "Bound %s CONTROL <- %s COS/numeric", id, u->info.control);
      }
   } else if (r->action == 'O' || r->action == 'Q') {
      if (!r->route || !strchr("LRSM", r->route)) {
         return;
      }
      /* Generic source registration uses this same PCM hub. */
      if (r->action == 'Q') {
         if (u->info.kind != 'D' && u->info.kind != 'T' && u->info.kind != 'E') {
            return;
         }
         char second[64];
         g_snprintf(second, sizeof(second), "%s.B", id);
         if (!audio_utility_set_pcm_route(second, r->route)) {
            return;
         }
         u->info.route_b = r->route;
         util_save(slot, "route_b", (char[]){r->route, 0});
      } else {
         if (!audio_utility_set_pcm_route(id, r->route)) {
            return;
         }
         u->info.route = r->route;
         util_save(slot, "route", (char[]){r->route, 0});
      }
   } else if (r->action == 'U') {
      if (!isfinite(r->value)) {
         return;
      }
      u->info.muted_pcm = r->value >= .5f;
      util_save(slot, "muted_pcm", u->info.muted_pcm ? "1" : "0");
   } else if (r->action == 'P') {
      if (!memchr(r->property, 0, sizeof(r->property)) || !isfinite(r->value)) {
         return;
      }
      if (!strcmp(r->property, "threshold")) {
         if (u->info.kind == 'V') {
            u->info.threshold = constrain(r->value, 0.f, 1.f);
         } else if (u->info.kind == 'S') {
            u->info.threshold = constrain(r->value, .05f, 1.f);
            rr_audio_squelch_set(&u->gate.gate, u->info.threshold, MAX(.00001f, u->info.threshold - .2f));
         } else {
            u->info.threshold = constrain(r->value, -80.f, 0.f);
            rr_audio_gate_set(&u->gate.gate, u->info.threshold, u->info.threshold - 6.f, 5.f, 120.f, 150.f);
         }
         util_save_num(slot, "threshold", u->info.threshold);
      } else if (!strcmp(r->property, "reduction_db") && u->info.kind == 'F') {
         u->info.reduction_db = constrain(r->value, 0.f, 60.f);
         util_save_num(slot, "reduction_db", u->info.reduction_db);
      } else if ((!strcmp(r->property, "notch_cw_tail_ms") || !strcmp(r->property, "notch_hold_ms")) && u->info.kind == 'F') {
         u->info.notch_cw_tail_ms = constrain(r->value, 100.f, 30000.f);
         u->info.notch_hold_ms = u->info.notch_cw_tail_ms;
         u->notch.hold_ms = u->notch.cw_tail_ms = u->info.notch_cw_tail_ms;
         util_save_num(slot, "notch_cw_tail_ms", u->info.notch_cw_tail_ms);
      } else if (!strcmp(r->property, "notch_cw_detect_ms") && u->info.kind == 'F') {
         u->info.notch_cw_detect_ms = constrain(r->value, 40.f, 2000.f);
         u->notch.cw_detect_ms = u->info.notch_cw_detect_ms;
         util_save_num(slot, "notch_cw_detect_ms", u->info.notch_cw_detect_ms);
      } else if (!strcmp(r->property, "notch_carrier_detect_ms") && u->info.kind == 'F') {
         u->info.notch_carrier_detect_ms = constrain(r->value, 100.f, 10000.f);
         u->notch.carrier_detect_ms = u->info.notch_carrier_detect_ms;
         util_save_num(slot, "notch_carrier_detect_ms", u->info.notch_carrier_detect_ms);
      } else if (!strcmp(r->property, "notch_max_cw") && u->info.kind == 'F') {
         u->notch.max_cw = u->info.notch_max_cw =
             (unsigned)constrain(r->value, 0.f, 4.f);
         util_save_num(slot, "notch_max_cw", u->info.notch_max_cw);
      } else if (!strcmp(r->property, "notch_max_carriers") && u->info.kind == 'F') {
         u->notch.max_carriers = u->info.notch_max_carriers =
             (unsigned)constrain(r->value, 0.f, 2.f);
         util_save_num(slot, "notch_max_carriers", u->info.notch_max_carriers);
      } else if (!strcmp(r->property, "notch_carrier_tail_ms") && u->info.kind == 'F') {
         u->info.notch_carrier_tail_ms = constrain(r->value, 1000.f, 120000.f);
         u->notch.carrier_tail_ms = u->info.notch_carrier_tail_ms;
         util_save_num(slot, "notch_carrier_tail_ms", u->info.notch_carrier_tail_ms);
      } else if (!strcmp(r->property, "notch_cw_enabled") && u->info.kind == 'F') {
         u->notch.cw_enabled = u->info.notch_cw_enabled = r->value >= .5f;
         util_save(slot, "notch_cw_enabled", u->info.notch_cw_enabled ? "1" : "0");
      } else if (!strcmp(r->property, "notch_carrier_enabled") && u->info.kind == 'F') {
         u->notch.carrier_enabled = u->info.notch_carrier_enabled = r->value >= .5f;
         util_save(slot, "notch_carrier_enabled", u->info.notch_carrier_enabled ? "1" : "0");
      } else if (!strcmp(r->property, "offset")) {
         u->info.offset = constrain(r->value, 3.f, 36.f);
         rr_audio_inline_gate_set_adaptive(&u->gate, u->info.adaptive, u->info.offset);
         util_save_num(slot, "offset", u->info.offset);
      } else if (!strcmp(r->property, "level")) {
         u->info.value = constrain(r->value, -100.f, -18.f);
         rr_comfort_noise_set(&u->noise, u->info.value, 80.f);
         rr_comfort_noise_set(&u->gate.noise, u->info.value, 80.f);
         util_save_num(slot, "level", u->info.value);
      } else if (!strcmp(r->property, "ceiling")) {
         u->info.threshold = constrain(r->value, -40.f, 0.f);
         rr_audio_limiter_set(&u->limiter, (rr_audio_limit_mode_t)u->info.limiter_mode, u->info.threshold, 80.f);
         util_save_num(slot, "ceiling", u->info.threshold);
      } else if (!strcmp(r->property, "mode")) {
         u->info.limiter_mode = (unsigned)constrain(r->value, 0.f, 2.f);
         rr_audio_limiter_set(&u->limiter, (rr_audio_limit_mode_t)u->info.limiter_mode, u->info.threshold, 80.f);
         util_save_num(slot, "mode", (float)u->info.limiter_mode);
      } else if (!strcmp(r->property, "adaptive")) {
         u->info.adaptive = r->value >= .5f;
         rr_audio_inline_gate_set_adaptive(&u->gate, u->info.adaptive, u->info.offset);
         util_save(slot, "adaptive", u->info.adaptive ? "1" : "0");
      } else if (!strcmp(r->property, "comfort")) {
         u->info.comfort = r->value >= .5f;
         u->gate.comfort_enabled = u->info.comfort;
         util_save(slot, "comfort", u->info.comfort ? "1" : "0");
      } else if (!strcmp(r->property, "select")) {
         u->info.value = constrain(r->value, 0.f, 1.f);
         util_save_num(slot, "select", u->info.value);
      } else {
         return;
      }
   } else {
      return;
   }
   if (!utility_restoring) {
      if (r->action == 'A' || r->action == 'I' || r->action == 'J' || r->action == 'X' || r->action == 'Y' || r->action == 'O' || r->action == 'Q') {
         Log(LOG_INFO, "audio.graph.edit", "revision=%" G_GUINT64_FORMAT " action=%c block=%s kind=%c source=%s route=%c", ++utility_graph_edit_revision,
             r->action, id, u->info.kind, r->source[0] ? r->source : "(none)", u->info.route);
      }
      gint64 elapsed = g_get_monotonic_time() - edit_started;
      if (elapsed > 20000) {
         Log(LOG_WARN, "audio.graph.edit", "slow graph operation action=%c block=%s elapsed_us=%" G_GINT64_FORMAT, r->action, id, elapsed);
      }
      event_emit_message(&(rr_event_message_t){.name = RR_AUDIO_UTILITY_APPLIED_EVENT, .payload = r, .length = sizeof(*r)});
   }
   event_emit("client.audio.route.changed", NULL, NULL);
}
static void util_request_core(const rr_event_message_t *msg, void *unused) {
   (void)unused;
   if (msg && msg->payload && msg->length == sizeof(rr_audio_utility_request_t)) {
      util_apply(msg->payload);
   }
}
void rr_audio_utility_request(const rr_audio_utility_request_t *r) {
   if (!r) {
      return;
   }
   event_emit_message(&(rr_event_message_t){.name = RR_AUDIO_UTILITY_EVENT, .payload = r, .length = sizeof(*r)});
}
bool rr_audio_utility_get(unsigned slot, rr_audio_utility_info_t *out) {
   if (!slot || slot > RR_AUDIO_UTILITY_MAX || !out || !utilities[slot - 1].info.active) {
      return false;
   }
   *out = utilities[slot - 1].info;
   out->mixer_running = utilities[slot - 1].mixer_running;
   return true;
}
bool rr_audio_utility_input(unsigned slot, char *out, size_t size) {
   if (!out || !size || !slot || slot > RR_AUDIO_UTILITY_MAX || !utilities[slot - 1].info.active) {
      return false;
   }
   utility_t *u = &utilities[slot - 1];
   if (!u->mixer) {
      return false;
   }
   g_strlcpy(out, u->mix_sources[0], size);
   return true;
}
bool rr_audio_utility_listener_checked(unsigned slot, unsigned index) {
   if (!slot || slot > RR_AUDIO_UTILITY_MAX || index >= RR_AUDIO_MIX_INPUT_MAX) {
      return false;
   }
   utility_t *u = &utilities[slot - 1];
   return u->info.active && (u->info.kind == 'E' || u->info.kind == 'P') && u->mix_masks[index] && u->mix_checked[index];
}
bool rr_audio_utility_mix_input(unsigned slot, unsigned index, char *source, size_t size, unsigned *mask) {
   if (!slot || slot > RR_AUDIO_UTILITY_MAX || index >= RR_AUDIO_MIX_INPUT_MAX || !source || !size || !mask || !utilities[slot - 1].mixer) {
      return false;
   }
   utility_t *u = &utilities[slot - 1];
   g_strlcpy(source, u->mix_sources[index], size);
   *mask = u->mix_masks[index];
   return true;
}
bool rr_audio_utility_score(const char *id, double *out) {
   unsigned slot = 0;
   char extra = 0;
   if (!id || !out) {
      return false;
   }
   bool legacy = sscanf(id, "control.speech.%u%c", &slot, &extra) == 1;
   if (!legacy && sscanf(id, "proc.utility.%u%c", &slot, &extra) != 1) {
      return false;
   }
   if (!slot || slot > RR_AUDIO_UTILITY_MAX) {
      return false;
   }
   utility_t *u = &utilities[slot - 1];
   if (!u->info.active) {
      return false;
   }
   if (u->info.kind == 'F' && !legacy) {
      *out = u->info.notch_active ? 1.0 : 0.0;
      return true;
   }
   if (u->info.kind != 'V') return false;
   /* A stale VAD score isn't a live COS. In particular, don't leave a
    * downstream squelch open after the detector's PCM source disappears. */
   if (!u->speech_updated_us || g_get_monotonic_time() - u->speech_updated_us > 200000) {
      return false;
   }
   /* The block's output is the thresholded speech decision.
    * Preserve the historical control.speech.N raw score for scripts. */
   *out = legacy ? u->info.score : (u->info.speech_detected ? 1.0 : 0.0);
   return true;
}
static float util_control(utility_t *u) {
   double value = 0.;
   if (u->info.control[0]) {
      if (audio_numeric_source_value(u->info.control, &value) && isfinite(value)) {
         u->control_missing_reported = false;
         return constrain((float)value, 0.f, u->info.kind == 'F' ? 60.f : 1.f);
      }
      /* A wired squelch must never silently fall back to audio-level
       * detection when its COS source stops publishing valid data. */
      if (u->info.kind == 'S') {
         if (!u->control_missing_reported && !utility_restoring) {
            Log(LOG_WARN, "audio.squelch", "Squelch CONTROL source %s has no valid COS value; holding closed", u->info.control);
         }
         u->control_missing_reported = true;
         return 0.f;
      }
   }
   return u->info.kind == 'S' ? -1.f : u->info.kind == 'V' ? u->info.threshold : u->info.kind == 'F' ? u->info.reduction_db : u->info.value;
}
static void util_process(utility_t *u, const char *id, const int16_t *in, size_t frames) {
   if (!frames) {
      return;
   }
   if (u->info.kind == RR_UTILITY_AF_VIEW) {
      rr_af_spectrum_push(id, in, frames);
      return;
   }
   float samples[320], other[320], out[320];
   for (size_t offset = 0; offset < frames; offset += 320) {
      size_t n = MIN((size_t)320, frames - offset);
      for (size_t i = 0; i < n; i++) {
         samples[i] = (float)in[offset + i] / 32768.f;
      }
      float control = util_control(u);
      switch (u->info.kind) {
         case 'G':
         case 'S':
         case 'C':
            if (u->info.kind == 'C') {
               /* Volume pin is normalized, with a hard -18 dBFS ceiling. */
               float level = u->info.value;
               if (u->info.control[0]) {
                  level = -100.f + 82.f * control;
               }
               rr_comfort_noise_set(&u->gate.noise, level, 80.f);
               control = -1.f; /* Always detect silence from incoming PCM. */
            }
            rr_audio_inline_gate_process(&u->gate, samples, out, n, control);
            break;
         case 'L':
            rr_audio_limiter_process(&u->limiter, samples, out, n);
            break;
         case 'F': {
            const float db = u->info.control[0] ? control : u->info.reduction_db;
            rr_audio_autonotch_process(&u->notch, samples, out, n, db);
            u->info.notch_count = db > 0.f ? u->notch.active_count : 0;
            for (unsigned i = 0; i < RR_AUDIO_AUTONOTCH_TRACKS; i++) {
               const rr_audio_notch_track_t *t = &u->notch.tracks[i];
               u->info.notch_tracks[i].hz = t->hz;
               u->info.notch_tracks[i].width_hz = t->hz > 0.f ? t->hz / 45.f : 0.f;
               u->info.notch_tracks[i].reduction_db = db;
               u->info.notch_tracks[i].mode = t->mode;
               u->info.notch_tracks[i].hold_ms = t->hold_frames / 16;
               u->info.notch_tracks[i].observed = t->observed;
               u->info.notch_tracks[i].active = db > 0.f && t->hold_frames && t->blend > .01f &&
                  ((t->mode == 1 && u->notch.cw_enabled) || (t->mode == 2 && u->notch.carrier_enabled));
            }
            u->info.notch_active = u->info.notch_count > 0;
            u->info.notch_hz = u->info.notch_active ? u->notch.frequency_hz : 0.f;
            u->info.notch_width_hz = u->info.notch_active ? u->notch.frequency_hz / 45.f : 0.f;
            u->notch_updated_us = g_get_monotonic_time();
            rr_logic_signal(id, true, u->info.notch_active);
            break;
         }
         case 'V':
            u->info.score = rr_speech_detector_process(&u->vad, samples, n);
            u->info.speech_detected = u->info.score >= control;
            u->speech_updated_us = g_get_monotonic_time();
            rr_logic_signal(id, true, u->info.speech_detected);
            memcpy(out, samples, n * sizeof(float));
            break;
         case 'D': {
            int16_t a[320], b[320];
            memset(other, 0, n * sizeof(float));
            rr_audio_switch_process(&u->sw, samples, other, out, n, control);
            for (size_t i = 0; i < n; i++) {
               a[i] = (int16_t)lrintf(constrain(out[i], -1.f, 32767.f / 32768.f) * 32768.f);
               b[i] = (int16_t)((int32_t)in[offset + i] - a[i]);
            }
            char second[64];
            g_snprintf(second, sizeof(second), "%s.B", id);
            if (!u->info.muted_pcm) {
               audio_local_rx_push_pcm(id, a, n);
               audio_local_rx_push_pcm(second, b, n);
            }
            continue;
         }
         case 'W':
            for (size_t i = 0; i < n; i++) {
               other[i] = u->other_valid ? u->other[i] : 0.f;
            }
            rr_audio_switch_process(&u->sw, samples, other, out, n, control);
            break;
         default:
            return;
      }
      int16_t pcm[320];
      for (size_t i = 0; i < n; i++) {
         pcm[i] = (int16_t)lrintf(constrain(out[i], -1.f, 32767.f / 32768.f) * 32768.f);
      }
      if (!u->info.muted_pcm) {
         audio_local_rx_push_pcm(id, pcm, n);
      }
   }
}
bool rr_audio_utility_wants(const char *source) {
   if (!source || !*source) {
      return false;
   }
   for (unsigned s = 0; s < RR_AUDIO_UTILITY_MAX; s++) {
      utility_t *u = &utilities[s];
      if (!u->info.active) {
         continue;
      }
      if (!strcmp(u->info.source_a, source) || !strcmp(u->info.source_b, source)) {
         return true;
      }
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (u->mix_masks[j] && !strcmp(u->mix_sources[j], source)) {
            return true;
         }
      }
   }
   return false;
}
static unsigned util_feed_mixer(const char *source, const void *pcm, size_t frames, const rr_pcm_stream_format_t *format) {
   unsigned count = 0;
   for (unsigned s = 0; s < RR_AUDIO_UTILITY_MAX; s++) {
      utility_t *u = &utilities[s];
      if (!u->mixer) {
         continue;
      }
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         unsigned mask = u->mix_masks[j];
         if (!mask || strcmp(u->mix_sources[j], source)) {
            continue;
         }
         if ((u->info.kind == 'E' || u->info.kind == 'P') && (u->info.auto_follow ? strcmp(u->info.selected_source, source) != 0 : !u->mix_checked[j])) {
            break; /* Auto solos active RX; manual mode mixes checked pairs. */
         }
         if (u->info.kind == 'R' && u->info.rate_hz == 16000 && format->sample_rate_hz != 16000) {
            /* Do not downsample into the low bus and then resample to HQ. */
            break;
         }
         rr_pcm_stream_format_t old = {0};
         if (rr_audio_engine_stream_format(u->mixer, source, &old) &&
             (old.sample_rate_hz != format->sample_rate_hz || old.channels != format->channels || old.format != format->format)) {
            rr_audio_engine_remove_stream(u->mixer, source);
            old.sample_rate_hz = 0;
         }
         if (!old.sample_rate_hz) {
            if (!rr_audio_engine_add_stream_format(u->mixer, source, format)) {
               break;
            }
            rr_audio_engine_route(u->mixer, source, mask == 3 ? 'S' : mask == 2 ? 'R' : 'L');
         }
         if ((u->info.kind == 'E' || u->info.kind == 'P') && !u->mixer_running) {
            if (!rr_audio_engine_start(u->mixer)) {
               break;
            }
            u->mixer_running = true;
         }
         if (rr_audio_engine_push_pcm(u->mixer, source, pcm, frames)) {
            count++;
            if (u->info.kind == 'E' || u->info.kind == 'P') {
               u->last_mix_input_us = g_get_monotonic_time();
            }
         }
         break;
      }
   }
   return count;
}
static unsigned util_feed_legacy(const char *source, const int16_t *pcm, size_t frames);
unsigned rr_audio_utility_feed_format(const char *source, const void *pcm, size_t frames, const rr_pcm_stream_format_t *format) {
   if (!source || !pcm || !frames || !format || !rr_pcm_stream_format_valid(format)) {
      return 0;
   }
   unsigned count = util_feed_mixer(source, pcm, frames, format);
   if (format->sample_rate_hz == 16000 && format->channels == 1 && format->format == RR_PCM_S16LE) {
      count += util_feed_legacy(source, pcm, frames);
   }
   return count;
}
unsigned rr_audio_utility_feed(const char *source, const int16_t *pcm, size_t frames) {
   const rr_pcm_stream_format_t format = {16000, 1, RR_PCM_S16LE};
   return rr_audio_utility_feed_format(source, pcm, frames, &format);
}
static unsigned util_feed_legacy(const char *source, const int16_t *pcm, size_t frames) {
   if (!source || !pcm || !frames || recursion_depth >= RR_AUDIO_UTILITY_MAX) {
      return 0;
   }
   recursion_depth++;
   unsigned count = 0;
   for (unsigned s = 1; s <= RR_AUDIO_UTILITY_MAX; s++) {
      utility_t *u = &utilities[s - 1];
      if (!u->info.active || u->info.kind == 'N') {
         continue;
      }
      if (u->mixer) {
         continue;
      }
      if (u->info.kind == 'W' && !strcmp(u->info.source_b, source)) {
         /* Keep a bounded latest-frame cache, never replay an old B stream
          * indefinitely after its source disconnects or stops producing. */
         size_t n = MIN(frames, (size_t)320);
         for (size_t i = 0; i < 320; i++) {
            u->other[i] = i < n ? (float)pcm[i] / 32768.f : 0.f;
         }
         u->other_valid = true;
         u->other_updated_us = g_get_monotonic_time();
      }
      if (strcmp(u->info.source_a, source)) {
         continue;
      }
      if (u->info.kind == 'W' && u->other_valid && g_get_monotonic_time() - u->other_updated_us > 120000) {
         u->other_valid = false;
      }
      char id[64];
      util_id(s, id, sizeof(id));
      util_process(u, id, pcm, frames);
      count++;
   }
   recursion_depth--;
   return count;
}
static gboolean noise_tick(gpointer unused) {
   (void)unused;
   if (!audio_enabled) {
      return G_SOURCE_CONTINUE;
   }
   util_listener_autofollow();
   for (unsigned s = 1; s <= RR_AUDIO_UTILITY_MAX; s++) {
      utility_t *u = &utilities[s - 1];
      if (!u->info.active) {
         continue;
      }
      if (u->info.kind == 'F' && u->info.notch_active &&
          (!u->notch_updated_us || g_get_monotonic_time() - u->notch_updated_us > 200000)) {
         u->info.notch_active = false;
         u->info.notch_hz = u->info.notch_width_hz = 0.f;
         u->notch.hold_frames = 0;
         char id[64];
         util_id(s, id, sizeof(id));
         rr_logic_signal(id, true, false);
      }
      if (u->info.kind == 'V' && u->speech_updated_us && g_get_monotonic_time() - u->speech_updated_us > 200000) {
         u->info.speech_detected = false;
         u->speech_updated_us = 0;
         char id[64];
         util_id(s, id, sizeof(id));
         rr_logic_signal(id, false, false);
      }
      if (u->mixer) {
         /* Inactive listeners have no live PCM clock. An abandoned or
          * disconnected input must not leave its thread burning CPU. */
         if ((u->info.kind == 'E' || u->info.kind == 'P') && u->mixer_running && g_get_monotonic_time() - u->last_mix_input_us > 2000000) {
            rr_audio_engine_stop(u->mixer);
            u->mixer_running = false;
         }
         int16_t pcm[2][960];
         size_t frames = 0;
         g_mutex_lock(&u->mix_lock);
         bool ready = u->mix_ready;
         if (ready) {
            frames = u->mix_frames;
            memcpy(pcm, u->mix_pcm, sizeof(pcm));
            u->mix_ready = false;
         }
         g_mutex_unlock(&u->mix_lock);
         if (ready && !u->info.muted_pcm) {
            char id[64];
            util_id(s, id, sizeof(id));
            audio_local_rx_push_pcm(id, pcm[0], frames);
            if (u->info.kind == 'T' || u->info.kind == 'E') {
               char second[64];
               g_snprintf(second, sizeof(second), "%s.B", id);
               audio_local_rx_push_pcm(second, pcm[1], frames);
            }
         }
         continue;
      }
      if (u->info.kind != 'N' || u->info.muted_pcm) {
         continue;
      }
      float out[320];
      int16_t pcm[320];
      bool enabled = !u->info.control[0] || util_control(u) >= .5f;
      rr_comfort_noise_process(&u->noise, out, 320, enabled);
      for (unsigned i = 0; i < 320; i++) {
         pcm[i] = (int16_t)lrintf(constrain(out[i], -1.f, 32767.f / 32768.f) * 32768.f);
      }
      char id[64];
      util_id(s, id, sizeof(id));
      audio_local_rx_push_pcm(id, pcm, 320);
   }
   return G_SOURCE_CONTINUE;
}
void rr_audio_utility_publish(rr_audio_graph_t *graph) {
   if (!graph) {
      return;
   }
   /* First register every processor in its actual kind. Registering
    * external source references before all processors exist could create
    * a fake SOURCE node for a downstream processor connected to an
    * upstream utility whose slot happens to appear later. */
   for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
      utility_t *u = &utilities[slot - 1];
      if (!u->info.active) {
         continue;
      }
      char id[64];
      util_id(slot, id, sizeof(id));
      if (!rr_audio_graph_add_node(graph, id, rr_audio_utility_radio_view(u->info.kind) ? RR_AG_SINK : RR_AG_PROCESSOR)) {
         continue;
      }
      rr_audio_graph_set_input_policy(graph, id, u->info.kind == 'R' || rr_audio_utility_radio_view(u->info.kind) ?
                                      RR_AG_INPUT_SINGLE : u->mixer ? RR_AG_INPUT_MIX : RR_AG_INPUT_PER_CHANNEL);
      if (u->info.kind == RR_UTILITY_AF_VIEW) rr_audio_graph_set_pcm_rates(graph, id, 16000, 0);
      rr_audio_graph_set_health(graph, id, RR_AG_HEALTHY);
      rr_audio_graph_set_route(graph, id, u->info.route);
   }
   for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
      utility_t *u = &utilities[slot - 1];
      if (!u->info.active) {
         continue;
      }
      char id[64];
      util_id(slot, id, sizeof(id));
      for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
         if (!u->mix_masks[j]) {
            continue;
         }
         const char *source = u->mix_sources[j];
         char parent[64];
         unsigned index = 0;
         char side = 0, tail = 0;
         unsigned channel = RR_AG_CHANNEL_LEFT;
         if (sscanf(source, "proc.utility.%u.%c%c", &index, &side, &tail) == 2 && side == 'B') {
            util_id(index, parent, sizeof(parent));
            source = parent;
            channel = RR_AG_CHANNEL_RIGHT;
         } else if (sscanf(source, "osc.%u.%c%c", &index, &side, &tail) == 2 && (side == 'I' || side == 'Q')) {
            g_snprintf(parent, sizeof(parent), "osc.%u", index);
            source = parent;
            channel = side == 'Q' ? 2 : 1;
         } else if (sscanf(source, "proc.lv2.%u.%c%c", &index, &side, &tail) == 2 && (side == 'L' || side == 'R')) {
            g_snprintf(parent, sizeof(parent), "proc.lv2.%u", index);
            source = parent;
            channel = side == 'R' ? 2 : 1;
         } else if (sscanf(source, "soundboard.%u.%c%c", &index, &side, &tail) == 2 && side == 'R') {
            g_snprintf(parent, sizeof(parent), "soundboard.%u", index);
            source = parent;
            channel = 2;
         }
         rr_audio_graph_add_port_link(graph, source, id, RR_AG_NORMAL, channel, u->mix_masks[j]);
      }
      if (u->info.source_a[0]) {
         rr_audio_graph_add_port_link(graph, u->info.source_a, id, RR_AG_NORMAL, RR_AG_CHANNEL_LEFT, RR_AG_CHANNEL_LEFT);
      }
      if (u->info.source_b[0]) {
         rr_audio_graph_add_port_link(graph, u->info.source_b, id, RR_AG_NORMAL, RR_AG_CHANNEL_LEFT, RR_AG_CHANNEL_RIGHT);
      }
      if (u->info.control[0]) {
         char source[64];
         g_strlcpy(source, u->info.control, sizeof(source));
         unsigned speech_slot = 0;
         char extra = 0;
         if (sscanf(source, "control.speech.%u%c", &speech_slot, &extra) == 1 && speech_slot >= 1 && speech_slot <= RR_AUDIO_UTILITY_MAX &&
             utilities[speech_slot - 1].info.active && utilities[speech_slot - 1].info.kind == 'V') {
            util_id(speech_slot, source, sizeof(source));
         }
         rr_audio_graph_add_numeric_link(graph, source, id, 0);
      }
      if (u->info.route != 'M') {
         rr_audio_graph_add_port_link(graph, id, u->info.rate_hz > 16000 ? "hq.mix" : "rx.mix", RR_AG_NORMAL, RR_AG_CHANNEL_LEFT,
                                      u->info.route == 'L'   ? RR_AG_CHANNEL_LEFT
                                      : u->info.route == 'R' ? RR_AG_CHANNEL_RIGHT
                                                             : RR_AG_CHANNEL_STEREO);
      }
      if ((u->info.kind == 'D' || u->info.kind == 'T' || u->info.kind == 'E') && u->info.route_b != 'M') {
         rr_audio_graph_add_port_link(graph, id, u->info.rate_hz > 16000 ? "hq.mix" : "rx.mix", RR_AG_NORMAL, RR_AG_CHANNEL_RIGHT,
                                      u->info.route_b == 'L'   ? RR_AG_CHANNEL_LEFT
                                      : u->info.route_b == 'R' ? RR_AG_CHANNEL_RIGHT
                                                               : RR_AG_CHANNEL_STEREO);
      }
   }
}
void rr_audio_utility_init(void) {
   utility_restoring = true;
   if (!utility_token) {
      utility_token = event_on_message_domain_token(RR_AUDIO_UTILITY_EVENT, util_request_core, NULL, "core");
   }
   for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
      char key[96];
      util_key(key, sizeof(key), slot, "kind");
      char *kind = rrclient_database_setting_get(key);
      if (!kind || !kind[0] || !valid_kind(kind[0])) {
         g_free(kind);
         continue;
      }
      util_key(key, sizeof(key), slot, "rate");
      char *saved_rate = rrclient_database_setting_get(key);
      float rate = saved_rate ? (float)g_ascii_strtod(saved_rate, NULL) : 16000.f;
      if (kind[0] == 'R' && (!saved_rate || !strcmp(saved_rate, "auto"))) {
         rate = 0.f;
      }
      g_free(saved_rate);
      util_apply(&(rr_audio_utility_request_t){.action = 'A', .slot = slot, .kind = kind[0], .value = rate, .property = "restore"});
      g_free(kind);
      const struct {
         const char *key;
         char action;
      } binds[] = {{"input", 'I'}, {"input_b", 'J'}, {"control", 'C'}};
      for (unsigned i = 0; i < G_N_ELEMENTS(binds); i++) {
         util_key(key, sizeof(key), slot, binds[i].key);
         char *value = rrclient_database_setting_get(key);
         if (value && *value) {
            rr_audio_utility_request_t req = {.slot = slot, .action = binds[i].action};
            g_strlcpy(req.source, value, sizeof(req.source));
            util_apply(&req);
         }
         g_free(value);
      }
      util_key(key, sizeof(key), slot, "route");
      char *route = rrclient_database_setting_get(key);
      if (route && route[0] && strchr("LRSM", route[0])) {
         util_apply(&(rr_audio_utility_request_t){.slot = slot, .action = 'O', .route = route[0]});
      }
      g_free(route);
      util_key(key, sizeof(key), slot, "route_b");
      route = rrclient_database_setting_get(key);
      if (route && route[0] && strchr("LRSM", route[0])) {
         util_apply(&(rr_audio_utility_request_t){.slot = slot, .action = 'Q', .route = route[0]});
      }
      g_free(route);
      util_key(key, sizeof(key), slot, "muted_pcm");
      char *muted = rrclient_database_setting_get(key);
      if (muted && !strcmp(muted, "1")) {
         util_apply(&(rr_audio_utility_request_t){.action = 'U', .slot = slot, .value = 1.f});
      }
      g_free(muted);
      if (utilities[slot - 1].mixer) {
         for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
            char name[32];
            g_snprintf(name, sizeof(name), "mix.%u", j);
            util_key(key, sizeof(key), slot, name);
            char *value = rrclient_database_setting_get(key);
            if (value && value[0] >= '1' && value[0] <= '3' && value[1] == ':' && value[2]) {
               rr_audio_utility_request_t req = {.slot = slot};
               g_strlcpy(req.source, value + 2, sizeof(req.source));
               unsigned mask = value[0] - '0';
               if (mask & 1) {
                  req.action = 'I';
                  util_apply(&req);
               }
               if (mask & 2) {
                  req.action = 'J';
                  util_apply(&req);
               }
            }
            g_free(value);
         }
      }
      if (utilities[slot - 1].info.kind == 'E' || utilities[slot - 1].info.kind == 'P') {
         for (unsigned j = 0; j < RR_AUDIO_MIX_INPUT_MAX; j++) {
            utility_t *listener = &utilities[slot - 1];
            if (!listener->mix_masks[j]) {
               continue;
            }
            char name[32];
            g_snprintf(name, sizeof(name), "enabled.%u", j);
            util_key(key, sizeof(key), slot, name);
            char *saved = rrclient_database_setting_get(key);
            if (saved && (saved[0] == '0' || saved[0] == '1') && saved[1] == ':' && !strcmp(saved + 2, listener->mix_sources[j])) {
               listener->mix_checked[j] = saved[0] == '1';
            }
            g_free(saved);
         }
         util_key(key, sizeof(key), slot, "manual");
         char *manual = rrclient_database_setting_get(key);
         if (!manual) {
            util_key(key, sizeof(key), slot, "selected");
            manual = rrclient_database_setting_get(key);
         }
         if (manual) {
            g_strlcpy(utilities[slot - 1].info.manual_source, manual, sizeof(utilities[slot - 1].info.manual_source));
            g_free(manual);
         }
         util_key(key, sizeof(key), slot, "auto");
         char *auto_setting = rrclient_database_setting_get(key);
         bool enabled = !auto_setting || strcmp(auto_setting, "0");
         g_free(auto_setting);
         utilities[slot - 1].info.auto_follow = enabled;
         /* Manual checked inputs are tracked in mix_checked[], never by
          * the Auto-only selected_source field. */
      }
      const char *props[] = {"threshold", "offset", "level", "ceiling", "mode", "adaptive", "comfort", "select", "reduction_db", "notch_hold_ms", "notch_cw_tail_ms", "notch_carrier_tail_ms", "notch_cw_detect_ms", "notch_carrier_detect_ms", "notch_max_cw", "notch_max_carriers", "notch_cw_enabled", "notch_carrier_enabled"};
      for (unsigned i = 0; i < G_N_ELEMENTS(props); i++) {
         util_key(key, sizeof(key), slot, props[i]);
         char *value = rrclient_database_setting_get(key);
         if (value && *value) {
            char *end = NULL;
            double v = g_ascii_strtod(value, &end);
            if (end != value && !*end && isfinite(v)) {
               rr_audio_utility_request_t req = {.action = 'P', .slot = slot, .value = (float)v};
               g_strlcpy(req.property, props[i], sizeof(req.property));
               util_apply(&req);
            }
         }
         g_free(value);
      }
   }
   utility_restoring = false;
   if (!noise_timer) {
      noise_timer = g_timeout_source_new(20);
      g_source_set_callback(noise_timer, noise_tick, NULL, NULL);
      g_source_attach(noise_timer, rrclient_core_context());
   }
}
void rr_audio_utility_stop(void) {
   if (noise_timer) {
      g_source_destroy(noise_timer);
      g_source_unref(noise_timer);
      noise_timer = NULL;
   }
   for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
      if (utilities[slot - 1].info.active) {
         char id[64];
         util_id(slot, id, sizeof(id));
         util_mix_close(&utilities[slot - 1]);
         rr_logic_signal(id, false, false);
         if (utilities[slot - 1].info.kind == RR_UTILITY_AF_VIEW) rr_af_spectrum_forget(id);
         if (!rr_audio_utility_radio_view(utilities[slot - 1].info.kind)) audio_local_rx_stop(id);
         if (utilities[slot - 1].info.kind == 'D' || utilities[slot - 1].info.kind == 'T' || utilities[slot - 1].info.kind == 'E') {
            char second[64];
            g_snprintf(second, sizeof(second), "%s.B", id);
            audio_local_rx_stop(second);
         }
      }
   }
   memset(utilities, 0, sizeof(utilities));
}
