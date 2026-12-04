// SPDX-License-Identifier: GPL-2.0-only
/* Shared headless Pulse/PipeWire card profile restoration for rrclient and
 * rrserver. Card names, not transient card indices, key saved selections.
 * Only the host with an audio account and a saved choice applies profiles. */
#include <rrclient/audio.pulse-profiles.h>
#ifdef RRSERVER_NO_HOST_AUDIO
bool rr_audio_pulse_restore_profiles(
   const char *(*get_setting)(const char *key),
   unsigned *changed,unsigned *failed) {
   (void)get_setting;
   if(changed)*changed=0;
   if(failed)*failed=0;
   return true; /* No host card profiles in headless mode. */
}
#else

#include <rrclient/audio.route.model.h>
#include <pulse/pulseaudio.h>
#include <glib.h>
#include <string.h>

typedef struct {
   pa_mainloop *loop;
   pa_context *context;
   const char *(*get_setting)(const char *key);
   unsigned pending,changed,failed;
} rr_pa_restore_t;

static void restore_result(pa_context *context,int success,void *userdata) {
   (void)context;
   rr_pa_restore_t *scan=userdata;
   if(success) { scan->changed++; }
   else { scan->failed++; }
   if(scan->pending) { scan->pending--; }
}
static void restore_card(pa_context *context,const pa_card_info *info,
                         int eol,void *userdata) {
   rr_pa_restore_t *scan=userdata;
   if(eol) {
      if(eol<0) { scan->failed++; }
      if(scan->pending) { scan->pending--; }
      return;
   }
   if(!info || !info->name) { return; }
   char *key=rr_audio_route_card_profile_key(info->name);
   const char *requested=key?scan->get_setting(key):NULL;
   if(requested && *requested &&
      (!info->active_profile ||
       strcmp(info->active_profile->name,requested))) {
      gboolean supported=FALSE;
      for(uint32_t i=0;i<info->n_profiles;i++) {
         if(!strcmp(info->profiles[i].name,requested)) {
            supported=TRUE;
            break;
         }
      }
      if(supported) {
         scan->pending++;
         pa_operation *op=pa_context_set_card_profile_by_index(context,
            info->index,requested,restore_result,scan);
         if(op) { pa_operation_unref(op); }
         else {
            scan->pending--;
            scan->failed++;
         }
      } else {
         scan->failed++;
      }
   }
   g_free(key);
}
bool rr_audio_pulse_restore_profiles(
   const char *(*get_setting)(const char *key),
   unsigned *changed,unsigned *failed) {
   if(changed) { *changed=0; }
   if(failed) { *failed=0; }
   if(!get_setting) { return false; }
   rr_pa_restore_t scan={.get_setting=get_setting};
   scan.loop=pa_mainloop_new();
   if(scan.loop) {
      scan.context=pa_context_new(pa_mainloop_get_api(scan.loop),
                                   "RustyRig card profile restoration");
   }
   gboolean ready=FALSE;
   if(scan.context &&
      pa_context_connect(scan.context,NULL,PA_CONTEXT_NOAUTOSPAWN,NULL)>=0) {
      gint64 deadline=g_get_monotonic_time()+1500000;
      while(g_get_monotonic_time()<deadline) {
         pa_mainloop_iterate(scan.loop,0,NULL);
         pa_context_state_t state=pa_context_get_state(scan.context);
         if(state==PA_CONTEXT_READY) { ready=TRUE;break; }
         if(state==PA_CONTEXT_FAILED ||
            state==PA_CONTEXT_TERMINATED) { break; }
         g_usleep(10000);
      }
   }
   if(ready) {
      scan.pending++;
      pa_operation *op=pa_context_get_card_info_list(scan.context,
                                                     restore_card,&scan);
      if(op) { pa_operation_unref(op); }
      else {
         scan.pending--;
         scan.failed++;
      }
      gint64 deadline=g_get_monotonic_time()+3000000;
      while(scan.pending && g_get_monotonic_time()<deadline) {
         pa_mainloop_iterate(scan.loop,0,NULL);
         if(pa_context_get_state(scan.context)!=PA_CONTEXT_READY) {
            scan.failed++;
            break;
         }
         g_usleep(10000);
      }
      if(scan.pending) { scan.failed++; }
   }
   if(scan.context) {
      pa_context_disconnect(scan.context);
      pa_context_unref(scan.context);
   }
   if(scan.loop) { pa_mainloop_free(scan.loop); }
   if(changed) { *changed=scan.changed; }
   if(failed) { *failed=scan.failed; }
   return ready && !scan.failed;
}

#endif /* RRSERVER_NO_HOST_AUDIO */
