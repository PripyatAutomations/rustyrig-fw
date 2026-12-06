/* SPDX-License-Identifier: GPL-2.0-only
 * Real RustyScript VM + native audio/sequence regression. No audio device,
 * GTK, Pulse/ALSA, PTT or radio hardware is needed.
 */
#include <rrscript/audio.h>
#include <rrscript/sequence.h>
#include <librustyaxe/event-bus.h>
#include <glib.h>
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
static rrs_value_t *eval(rrs_vm_t *vm, const char *source) {
   rrs_value_t *value = NULL;
   if (!rrs_vm_eval(vm, source, &value)) {
      fprintf(stderr, "RustyScript error: %s in %s\n", rrs_vm_error(vm), source);
      assert(false);
   }
   return value;
}
static void statement(rrs_vm_t *vm, const char *source) {
   rrs_value_t *v = eval(vm, source);
   rrs_value_free(v);
}
int main(void) {
   event_init();
   rrs_vm_t *vm = rrs_vm_new();
   assert(vm);
   rrscript_audio_t *audio = rrscript_audio_new();
   rrscript_sequence_t *sequence = rrscript_sequence_new();
   assert(audio && sequence);
   assert(rrscript_audio_register(audio, vm));
   assert(rrscript_sequence_register(sequence, vm));
   statement(vm, "audio.block(\"regression\")");
   statement(vm, "audio.output(\"courtesy\",16000)");
   statement(vm, "audio.output(\"monitor\",48000)");
   /* Fanout preserves a single start quantum despite different source rates. */
   rrs_value_t *fanout = eval(vm, "sound.play(\"test:d=16,o=6,b=180:c,g\",[\"courtesy\",\"monitor\"])");
   assert(rrs_value_type(fanout) == RRS_ARRAY && rrs_array_length(fanout) == 2);
   const rrs_value_t *first = rrs_array_get(fanout, 0);
   const rrs_value_t *second = rrs_array_get(fanout, 1);
   assert(rrs_value_type(first) == RRS_INT && rrs_value_type(second) == RRS_INT);
   char stop_group[100];
   snprintf(stop_group, sizeof(stop_group), "audio.stop([%lld,%lld])", (long long)rrs_value_int(first), (long long)rrs_value_int(second));
   statement(vm, stop_group);
   rrs_value_free(fanout);
   statement(vm, "routing.sequence.create(\"PLAYBACK\",\"player\")");
   statement(vm, "routing.sequence.set(\"player\",\"melody\",\"test:d=16,o=6,b=180:c,g\")");
   statement(vm, "routing.sequence.set(\"player\",\"output\",\"courtesy\")");
   statement(vm, "routing.sequence.set(\"player\",\"gain\",0.25)");
   rrs_value_t *stats = eval(vm, "routing.sequence.stats()");
   assert(!rrs_value_bool(rrs_value_field(stats, "timer_active")));
   rrs_value_free(stats);
   statement(vm, "routing.sequence.fire(\"player\")");
   stats = eval(vm, "routing.sequence.stats()");
   assert(rrs_value_bool(rrs_value_field(stats, "timer_active")));
   rrs_value_free(stats);
   rrs_value_t *state = eval(vm, "routing.sequence.state(\"player\")");
   assert(rrs_value_bool(rrs_value_field(state, "level")));
   rrs_value_free(state);
   for (int i = 0; i < 100; i++) {
      while (g_main_context_pending(NULL)) {
         g_main_context_iteration(NULL, FALSE);
      }
      state = eval(vm, "routing.sequence.state(\"player\")");
      bool finished = rrs_value_int(rrs_value_field(state, "done")) > 0;
      rrs_value_free(state);
      if (finished) {
         break;
      }
      g_usleep(20000);
   }
   state = eval(vm, "routing.sequence.state(\"player\")");
   assert(!rrs_value_bool(rrs_value_field(state, "level")));
   assert(rrs_value_int(rrs_value_field(state, "done")) == 1);
   rrs_value_free(state);
   statement(vm, "routing.sequence.create(\"INPUT\",\"ptt\")");
   statement(vm, "routing.sequence.create(\"EDGE\",\"detector\")");
   statement(vm, "routing.sequence.connect(\"ptt\",\"out\",\"detector\",\"in\")");
   statement(vm, "routing.sequence.drive(\"ptt\",true)");
   statement(vm, "routing.sequence.drive(\"ptt\",false)");
   state = eval(vm, "routing.sequence.state(\"detector\")");
   assert(rrs_value_int(rrs_value_field(state, "fall")) == 1);
   rrs_value_free(state);
   /* A graph with only idle EDGE/INPUT nodes must leave no 20ms source.
    * Advance the event loop to retire the final playback timer. */
   for (unsigned i = 0; i < 5; i++) {
      g_usleep(20000);
      while (g_main_context_pending(NULL)) {
         g_main_context_iteration(NULL, FALSE);
      }
   }
   stats = eval(vm, "routing.sequence.stats()");
   assert(!rrs_value_bool(rrs_value_field(stats, "timer_active")));
   gint64 idle_evaluations = rrs_value_int(rrs_value_field(stats, "evaluations"));
   rrs_value_free(stats);
   g_usleep(130000);
   while (g_main_context_pending(NULL)) {
      g_main_context_iteration(NULL, FALSE);
   }
   stats = eval(vm, "routing.sequence.stats()");
   assert(rrs_value_int(rrs_value_field(stats, "evaluations")) == idle_evaluations);
   rrs_value_free(stats);
   rrscript_sequence_free(sequence);
   rrscript_audio_free(audio);
   rrs_vm_free(vm);
   event_shutdown();
   puts("PASS: script PCM output, RTTTL PLAYBACK DONE and PTT falling-edge sequencing");
   return 0;
}
