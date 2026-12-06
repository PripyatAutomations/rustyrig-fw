// SPDX-License-Identifier: GPL-2.0-only
/* Shared, backend-neutral Pulse card-profile restore.
 * Pulse/ALSA SDKs belong to optional librustyaxe backend .so modules. */
#include <rrclient/audio.pulse-profiles.h>
#include <rrclient/audio.route.model.h>
#include <librustyaxe/audio.host.h>
#include <glib.h>
#include <string.h>
typedef struct {
   const char *(*get_setting)(const char *key);
   unsigned changed, failed;
   bool visited;
} profile_restore_t;
static void restore_card_profile(const rr_audio_host_profile_t *p, void *user) {
   profile_restore_t *s = user;
   if (!p || !p->card[0] || !p->name[0]) {
      return;
   }
   s->visited = true;
   char *key = rr_audio_route_card_profile_key(p->card);
   const char *want = key ? s->get_setting(key) : NULL;
   if (want && *want && !strcmp(want, p->name) && !p->active) {
      if (rr_audio_host_set_profile("pulse", p->card, want)) {
         s->changed++;
      } else {
         s->failed++;
      }
   }
   g_free(key);
}
bool rr_audio_pulse_restore_profiles(const char *(*get_setting)(const char *key), unsigned *changed, unsigned *failed) {
   if (changed) {
      *changed = 0;
   }
   if (failed) {
      *failed = 0;
   }
   if (!get_setting) {
      return false;
   }
   /* No Pulse daemon/module is normal on headless or ALSA-only hosts. */
   if (!rr_audio_host_available("pulse")) {
      return true;
   }
   profile_restore_t s = {.get_setting = get_setting};
   rr_audio_host_profiles("pulse", NULL, restore_card_profile, &s);
   if (changed) {
      *changed = s.changed;
   }
   if (failed) {
      *failed = s.failed;
   }
   return !s.failed;
}
