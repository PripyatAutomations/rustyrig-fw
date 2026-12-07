// SPDX-License-Identifier: GPL-2.0-only
/* Standalone native JSON compatibility test with an in-memory preset store.
 * Deliberately does not require rrclient, a server, GTK, or a radio. */
#include <rrclient/channel.presets.h>
#include <rrclient/local.bridge.h>
#include <rrclient/media.h>
#include <rrclient/connman.h>
#include <glib.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

static rr_channel_preset_t library[256];
static size_t library_count;
static char *template_checksum;
static unsigned factory_imports;
static rrconn_t connection;
static int sent_freq, sent_mode, sent_width, local_freq, local_mode, local_width;
static const char *last_room, *last_vfo;
static unsigned long last_hz;

bool rr_channel_preset_valid(const rr_channel_preset_t *p) {
   return p && p->group[0] && p->name[0] && p->mode[0] && p->frequency_hz > 0 && p->frequency_hz <= 99999999999ULL && p->slot <= 99999 &&
          p->bandwidth_hz <= 10000000 && p->tx_power <= 10000;
}
bool rr_channel_preset_replace_many(const rr_channel_preset_t *items, size_t count, bool replace) {
   if ((!items && count) || count > 256) {
      return false;
   }
   /* Import preserves all unrelated memories, regardless of replace. */
   for (size_t i = 0; i < count; i++) {
      if (!rr_channel_preset_valid(&items[i])) {
         return false;
      }
      size_t slot = library_count;
      for (size_t j = 0; j < library_count; j++) {
         if (!g_ascii_strcasecmp(items[i].group, library[j].group) && items[i].slot == library[j].slot) {
            slot = j;
            break;
         }
      }
      if (slot >= G_N_ELEMENTS(library)) {
         return false;
      }
      if (slot == library_count || replace) {
         library[slot] = items[i];
      }
      if (slot == library_count) {
         library_count++;
      }
   }
   return true;
}
bool rr_channel_preset_load(const char *group, unsigned slot, rr_channel_preset_t *out) {
   for (size_t i = 0; i < library_count; i++) {
      if (!strcmp(library[i].group, group) && library[i].slot == slot) {
         if (out) {
            *out = library[i];
         }
         return true;
      }
   }
   return false;
}
bool rr_channel_preset_save(const rr_channel_preset_t *preset) {
   return rr_channel_preset_replace_many(preset, 1, true);
}
void rr_channel_preset_foreach(rr_channel_preset_visitor cb, void *user) {
   for (size_t i = 0; i < library_count; i++) {
      cb(&library[i], user);
   }
}
bool rr_channel_preset_seed_many(const rr_channel_preset_t *items, size_t count) {
   factory_imports++;
   for (size_t i = 0; i < count; i++) {
      const rr_channel_preset_t *p = &items[i];
      bool duplicate = false;
      for (size_t j = 0; j < library_count; j++) {
         const rr_channel_preset_t *e = &library[j];
         if (!g_ascii_strcasecmp(p->group,e->group) && !strcmp(p->name,e->name) &&
             p->frequency_hz == e->frequency_hz && !strcmp(p->mode,e->mode) &&
             p->bandwidth_hz == e->bandwidth_hz && p->tx_power == e->tx_power &&
             !strcmp(p->notes,e->notes)) { duplicate = true; break; }
      }
      if (duplicate) continue;
      rr_channel_preset_t item = *p;
      for (unsigned tries = 0; tries < 100000; tries++) {
         bool taken = false;
         for (size_t j = 0; j < library_count; j++)
            if (!g_ascii_strcasecmp(item.group,library[j].group) && item.slot == library[j].slot)
               taken = true;
         if (!taken) break;
         item.slot = (item.slot+1)%100000;
      }
      if (library_count >= G_N_ELEMENTS(library) ||
          !rr_channel_preset_replace_many(&item, 1, false)) return false;
   }
   return true;
}
char *rrclient_database_setting_get(const char *key) {
   return !strcmp(key, "channel.presets.template.sha256") ? g_strdup(template_checksum) : NULL;
}
bool rrclient_database_setting_set(const char *key, const char *value) {
   if (!strcmp(key, "channel.presets.template.sha256")) {
      g_free(template_checksum);
      template_checksum = g_strdup(value);
   }
   return true;
}
rrconn_t *rrclient_connection_find(const char *name) {
   return !strcmp(name, "test") ? &connection : NULL;
}
rrconn_t *rrclient_active_connection(void) {
   return &connection;
}
void rrclient_connection_dispatch(rrconn_t *c, void (*callback)(void *), void *data) {
   assert(c == &connection);
   callback(data);
}
bool rrclient_media_sdr_vfo(const char *room, char *slice, size_t capacity, uint32_t *freq, uint32_t *center, const char **mode) {
   (void)room;
   (void)slice;
   (void)capacity;
   (void)freq;
   (void)center;
   (void)mode;
   return false;
}
bool rrclient_media_sdr_tune(const char *room, uint32_t hz, const char *mode) {
   (void)room;
   (void)hz;
   (void)mode;
   return false;
}
bool rrclient_local_bridge_request_tune(rr_local_tune_kind_t kind, char vfo, uint64_t hz, const char *text) {
   (void)vfo;
   (void)hz;
   (void)text;
   if (kind == RR_LOCAL_TUNE_FREQUENCY) local_freq++;
   if (kind == RR_LOCAL_TUNE_MODE) local_mode++;
   if (kind == RR_LOCAL_TUNE_WIDTH) local_width++;
   return true;
}
bool ws_send_freq_cmd_in_room(rrconn_t *c, const char *vfo, long hz, const char *room) {
   assert(c == &connection);
   sent_freq++;
   last_hz = (unsigned long)hz;
   last_room = room;
   last_vfo = vfo;
   return true;
}
bool ws_send_mode_cmd_in_room(rrconn_t *c, const char *vfo, const char *mode, const char *room) {
   assert(c == &connection && vfo && mode && room);
   sent_mode++;
   return true;
}
bool ws_send_width_cmd_in_room(rrconn_t *c, const char *vfo, const char *width, const char *room) {
   assert(c == &connection && vfo && width && room);
   sent_width++;
   return true;
}
static const rr_channel_preset_t *find(const char *group, unsigned slot) {
   for (size_t i = 0; i < library_count; i++) {
      if (!strcmp(library[i].group, group) && library[i].slot == slot) {
         return &library[i];
      }
   }
   return NULL;
}
int main(int argc, char **argv) {
   assert(argc == 2);
   char *error = NULL;
   assert(rr_channel_preset_import("config/radio.channels.json", false, &error));
   assert(!error);
   assert(library_count > 30);
   const rr_channel_preset_t *wwv = find("BEACON", 0);
   assert(wwv && wwv->frequency_hz == 2500000 && wwv->bandwidth_hz == 12000);
   assert(!strcmp(wwv->mode, "AM"));
   /* New factory memories exercise the changed-template import path. */
   const rr_channel_preset_t *sstv = find("SSTV", 2);
   assert(sstv && sstv->frequency_hz == 14230000 && !strcmp(sstv->mode, "USB"));
   assert(sstv->bandwidth_hz == 2800 && sstv->tx_power == 0);
   const rr_channel_preset_t *dsstv = find("SSTV", 3);
   assert(dsstv && dsstv->frequency_hz == 14233000 && !strcmp(dsstv->mode, "USB"));
   assert(find("FT8", 4) && find("FT8", 4)->frequency_hz == 14074000);
   assert(find("FT4", 3) && find("FT4", 3)->frequency_hz == 14080000);
   assert(find("CW QRP", 4) && find("CW QRP", 4)->frequency_hz == 14060000);
   assert(find("SSB CALLING", 8) && find("SSB CALLING", 8)->frequency_hz == 50125000);

   /* Twelve official OZ7IGY beacons. freq is the USB dial, 800 Hz
    * below the nominal carrier, and notes retain the exact RF beacon.
    * These memories are receive-only even when a radio supports TX. */
   static const uint64_t oz_dial_hz[] = {28270200ULL,   40070200ULL,   50470200ULL,   70070200ULL,   144470200ULL,   432470200ULL,
                                         1296929200ULL, 2400929200ULL, 3400929200ULL, 5760929200ULL, 10368929200ULL, 24048929200ULL};
   for (unsigned n = 0; n < G_N_ELEMENTS(oz_dial_hz); n++) {
      const rr_channel_preset_t *beacon = find("OZ7IGY", n);
      assert(beacon && beacon->frequency_hz == oz_dial_hz[n]);
      assert(!strcmp(beacon->mode, "USB") && beacon->tx_power == 0);
      assert(beacon->bandwidth_hz == 2400);
      assert(strstr(beacon->notes, "800 Hz lower"));
      assert(strstr(beacon->notes, "JO55WM54"));
   }
   assert(!find("OZ7IGY", 12));
   const rr_channel_preset_t *wasteland = find("WASTELAND", 0);
   assert(wasteland && wasteland->tx_power == 1000);
   rr_channel_preset_t wasteland_copy = *wasteland;
   /* Simulate an established client.db built before OZ7IGY existed:
    * keep custom WWV and custom OZ7IGY slots, add only missing slots. */
   rr_channel_preset_t manual = *find("OZ7IGY", 0);
   g_strlcpy(manual.name, "My custom OZ7IGY memory", sizeof(manual.name));
   rr_channel_preset_t edited_wwv = *wwv;
   g_strlcpy(edited_wwv.name, "WWV user edit", sizeof(edited_wwv.name));
   assert(rr_channel_preset_save(&edited_wwv));
   size_t w = 0;
   for (size_t i = 0; i < library_count; i++) {
      if (strcmp(library[i].group, "OZ7IGY")) {
         library[w++] = library[i];
      }
   }
   library_count = w;
   assert(rr_channel_preset_save(&manual));
   assert(!find("OZ7IGY", 1));
   assert(rr_channel_preset_seed_defaults());
   assert(template_checksum && factory_imports == 1);
   assert(find("OZ7IGY", 11)->frequency_hz == 24048929200ULL);
   assert(!strcmp(find("OZ7IGY", 0)->name, "My custom OZ7IGY memory"));
   assert(!strcmp(find("BEACON", 0)->name, "WWV user edit"));
   size_t after_seed = library_count;
   assert(rr_channel_preset_seed_defaults());
   assert(library_count == after_seed && factory_imports == 1);
   /* Simulate an upgraded packaged JSON checksum. Reimport must not create
    * slot-number duplicates or alter the user's edited WWV/OZ7IGY memories. */
   g_free(template_checksum);
   template_checksum = g_strdup("previous-package-checksum");
   assert(rr_channel_preset_seed_defaults());
   assert(factory_imports == 2 && library_count == after_seed);
   assert(!strcmp(find("BEACON", 0)->name, "WWV user edit"));
   assert(!strcmp(find("OZ7IGY", 0)->name, "My custom OZ7IGY memory"));
   size_t original_count = library_count;
   assert(rr_channel_preset_export(argv[1], &error));
   assert(!error);
   assert(rr_channel_preset_import(argv[1], true, &error));
   assert(!error && library_count == original_count);
   assert(find("BEACON", 0)->frequency_hz == 2500000);
   /* Factory importer must ignore slot numbers for duplicate detection. */
   rr_channel_preset_t changed_slot = *find("BEACON", 0);
   changed_slot.slot = 900;
   size_t before_duplicate = library_count;
   assert(rr_channel_preset_seed_many(&changed_slot, 1));
   assert(library_count == before_duplicate);
   /* A genuinely new memory at an occupied slot is placed elsewhere. */
   g_strlcpy(changed_slot.name, "Additional template station", sizeof(changed_slot.name));
   changed_slot.slot = 0;
   assert(rr_channel_preset_seed_many(&changed_slot, 1));
   assert(library_count == before_duplicate + 1);
   assert(!strcmp(find("BEACON", 0)->name, "WWV user edit"));

   /* Import without replacement must retain edited DB records. */
   rr_channel_preset_t edited_after_export = *find("BEACON", 0);
   g_strlcpy(edited_after_export.name, "My persisted WWV", sizeof(edited_after_export.name));
   assert(rr_channel_preset_save(&edited_after_export));
   assert(rr_channel_preset_import(argv[1], false, &error));
   assert(!error && !strcmp(find("BEACON", 0)->name, "My persisted WWV"));
   /* Replacement updates matching slots, not the rest of the library. */
   rr_channel_preset_t unrelated = edited_after_export;
   g_strlcpy(unrelated.group, "MY FAVORITES", sizeof(unrelated.group));
   unrelated.slot = 999;
   assert(rr_channel_preset_save(&unrelated));
   assert(rr_channel_preset_import(argv[1], true, &error));
   assert(!error && strcmp(find("BEACON", 0)->name, "My persisted WWV"));
   assert(find("MY FAVORITES", 999));
   assert(rr_channel_preset_apply_profile(&wasteland_copy, "test", "#test-rig0", "B"));
   assert(sent_freq == 1 && sent_mode == 1 && sent_width == 1);
   assert(last_hz == 3840000 && !strcmp(last_room, "#test-rig0") && !strcmp(last_vfo, "B"));
   assert(rr_channel_preset_apply_profile(&wasteland_copy, NULL, "&local-sdr", "A"));
   assert(local_freq == 1 && local_mode == 1 && local_width == 0);
   assert(!rr_channel_preset_apply_profile(wasteland, "absent", "#test-rig0", "A"));
   rr_channel_preset_t special = wasteland_copy;
   g_strlcpy(special.group, "HF.Broadcast\\\\Archive", sizeof(special.group));
   special.slot = 77;
   assert(rr_channel_preset_replace_many(&special, 1, false));
   assert(rr_channel_preset_export(argv[1], &error));
   assert(!error);
   assert(rr_channel_preset_import(argv[1], true, &error));
   assert(!error);
   assert(find("HF.Broadcast\\\\Archive", 77));
   assert(find("HF.Broadcast\\\\Archive", 77)->frequency_hz == special.frequency_hz);
   puts("PASS: server channel JSON import/export; portable receiver tuning; no automatic PTT/power");
   return 0;
}
