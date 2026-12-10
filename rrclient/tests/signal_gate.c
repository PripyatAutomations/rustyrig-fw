/* SPDX-License-Identifier: GPL-2.0-only */
#include <rrclient/signal.gate.h>
#include <assert.h>
#include <stdio.h>
int main(void) {
   const int16_t pcm[] = {-123, 456};
   double number = 123.5;
   const unsigned char serial[] = {0, 255, 13};
   bool level = true;
   rr_signal_value_t inputs[] = {{{RR_SIGNAL_PCM, RR_SIGNAL_ROLE_GENERIC}, true, pcm, sizeof(pcm)},
                                 {{RR_SIGNAL_NUMBER, RR_SIGNAL_ROLE_GENERIC}, true, &number, sizeof(number)},
                                 {{RR_SIGNAL_SERIAL, RR_SIGNAL_ROLE_GENERIC}, true, serial, sizeof(serial)},
                                 {{RR_SIGNAL_BOOL, RR_SIGNAL_ROLE_PTT}, true, &level, sizeof(level)}};
   for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
      rr_signal_value_t in = inputs[i];
      rr_signal_value_t out = rr_signal_gate(in, true, true);
      assert(out.valid && out.data == in.data && out.bytes == in.bytes);
      assert(out.pin.type == in.pin.type && out.pin.role == in.pin.role);
      out = rr_signal_gate(in, true, false);
      assert(!out.valid && !out.data && !out.bytes && out.pin.type == in.pin.type);
      out = rr_signal_gate(in, false, true);
      assert(!out.valid && !out.data && !out.bytes);
      in.valid = false;
      assert(!rr_signal_gate(in, true, true).valid);
   }
   assert(rr_signal_pin_compatible(inputs[0].pin, (rr_signal_pin_t){RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}));
   assert(!rr_signal_pin_compatible(inputs[0].pin, inputs[1].pin));
   /* A block of real RF samples is neither complex IQ, demodulated PCM,
    * nor a scalar numeric control voltage. */
   rr_signal_pin_t real = {RR_SIGNAL_REAL, RR_SIGNAL_ROLE_GENERIC};
   assert(rr_signal_pin_compatible(real, real));
   assert(!rr_signal_pin_compatible(real, (rr_signal_pin_t){RR_SIGNAL_IQ, RR_SIGNAL_ROLE_GENERIC}));
   assert(!rr_signal_pin_compatible(real, (rr_signal_pin_t){RR_SIGNAL_NUMBER, RR_SIGNAL_ROLE_GENERIC}));
   assert(!rr_signal_pin_compatible(real, (rr_signal_pin_t){RR_SIGNAL_PCM, RR_SIGNAL_ROLE_GENERIC}));
   assert(rr_signal_pin_compatible(inputs[3].pin, (rr_signal_pin_t){RR_SIGNAL_BOOL, RR_SIGNAL_ROLE_COS}));
   rr_signal_pin_t resolved = {0};
   assert(rr_signal_pin_resolve((rr_signal_pin_t){RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}, inputs[0].pin, &resolved));
   assert(resolved.type == RR_SIGNAL_PCM && resolved.role == RR_SIGNAL_ROLE_GENERIC);
   assert(rr_signal_pin_resolve(inputs[3].pin, (rr_signal_pin_t){RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}, &resolved));
   assert(resolved.type == RR_SIGNAL_BOOL && resolved.role == RR_SIGNAL_ROLE_PTT);
   assert(
      !rr_signal_pin_resolve((rr_signal_pin_t){RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}, (rr_signal_pin_t){RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}, &resolved));
   assert(!rr_signal_pin_resolve(inputs[0].pin, inputs[1].pin, &resolved));
   assert(rr_signal_value_matches(inputs[3], resolved));
   assert(!rr_signal_value_matches(inputs[0], resolved));
   bool enabled = true;
   rr_signal_value_t trigger = {{RR_SIGNAL_BOOL, RR_SIGNAL_ROLE_GENERIC}, true, &enabled, sizeof(enabled)};
   rr_signal_value_t out = rr_signal_gate_trigger(inputs[0], trigger);
   assert(out.valid && out.data == pcm && out.bytes == sizeof(pcm));
   enabled = false;
   out = rr_signal_gate_trigger(inputs[0], trigger);
   assert(!out.valid && !out.data && !out.bytes);
   enabled = true;
   trigger.pin.type = RR_SIGNAL_NUMBER;
   assert(!rr_signal_gate_trigger(inputs[0], trigger).valid);
   trigger.pin.type = RR_SIGNAL_BOOL;
   trigger.bytes = 0;
   assert(!rr_signal_gate_trigger(inputs[0], trigger).valid);
   trigger.bytes = sizeof(enabled);
   trigger.valid = false;
   assert(!rr_signal_gate_trigger(inputs[0], trigger).valid);
   /* A host application uses the same socket rules for synth, radio and
    * automation blocks; neither the GTK renderer nor DSP owns the types. */
   rr_signal_port_t source = {"data.out", {RR_SIGNAL_PCM, RR_SIGNAL_ROLE_GENERIC}, RR_SIGNAL_OUTPUT};
   rr_signal_port_t sink = {"gate.in", {RR_SIGNAL_ANY, RR_SIGNAL_ROLE_GENERIC}, RR_SIGNAL_INPUT};
   assert(rr_signal_patch_resolve(&source, &sink, &resolved));
   assert(resolved.type == RR_SIGNAL_PCM);
   source.direction = RR_SIGNAL_INPUT;
   assert(!rr_signal_patch_resolve(&source, &sink, &resolved));
   source.direction = RR_SIGNAL_OUTPUT;
   sink.direction = RR_SIGNAL_OUTPUT;
   assert(!rr_signal_patch_resolve(&source, &sink, &resolved));
   sink.direction = RR_SIGNAL_INPUT;
   sink.pin.type = RR_SIGNAL_SERIAL;
   assert(!rr_signal_patch_resolve(&source, &sink, &resolved));
   sink.pin.type = RR_SIGNAL_ANY;
   source.id = "";
   assert(!rr_signal_patch_resolve(&source, &sink, &resolved));
   source.id = "data.out";
   assert(!rr_signal_patch_resolve(NULL, &sink, &resolved));
   assert(!rr_signal_patch_resolve(&source, &sink, NULL));
   puts("PASS: typed signal gate forwarding, invalidation and compatibility");
   return 0;
}
