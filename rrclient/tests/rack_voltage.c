// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <rrclient/rack.voltage.h>
static bool nearly(double a, double b) {
   return fabs(a - b) < 1e-8;
}
int main(void) {
   assert(nearly(rr_rack_midi_to_voct(60), 0.));
   assert(nearly(rr_rack_midi_to_voct(72), 1.));
   assert(nearly(rr_rack_midi_to_voct(48), -1.));
   assert(nearly(rr_rack_midi_to_voct(61), 1. / 12.));
   assert(nearly(rr_rack_voct_frequency(0., RR_RACK_C4_HZ), RR_RACK_C4_HZ));
   assert(nearly(rr_rack_voct_frequency(1., RR_RACK_C4_HZ), 2. * RR_RACK_C4_HZ));
   assert(rr_rack_voct_frequency(NAN, RR_RACK_C4_HZ) == 0.);
   assert(rr_rack_voct_frequency(INFINITY, RR_RACK_C4_HZ) == 0.);
   assert(nearly(rr_rack_pcm_to_volts(1.), 5.));
   assert(nearly(rr_rack_volts_to_pcm(5.), 1.));
   assert(rr_rack_pcm_to_volts(NAN) == 0.);
   assert(rr_rack_gate_voltage(true) == 10.);
   assert(rr_rack_gate_voltage(false) == 0.);
   rr_rack_schmitt_t schmitt = {0};
   assert(!rr_rack_schmitt_process(&schmitt, .5));
   assert(rr_rack_schmitt_process(&schmitt, 1.));
   assert(!rr_rack_schmitt_process(&schmitt, .5));
   assert(!rr_rack_schmitt_process(&schmitt, .1));
   assert(rr_rack_schmitt_process(&schmitt, 1.5));
   rr_rack_pulse_t pulse = {0};
   assert(rr_rack_trigger_samples(16000) == 16);
   assert(rr_rack_trigger_samples(44100) == 45);
   assert(rr_rack_trigger_samples(48000) == 48);
   rr_rack_pulse_trigger(&pulse, 44100);
   for (unsigned i = 0; i < 45; i++) {
      assert(rr_rack_pulse_process(&pulse) == 10.);
   }
   assert(rr_rack_pulse_process(&pulse) == 0.);
   rr_rack_voltage_t mono = {.channels = 1, .kind = RR_RACK_VOLT_PITCH, .volts = {1.5}};
   for (unsigned c = 0; c < 16; c++) {
      assert(nearly(rr_rack_poly_voltage(&mono, c), 1.5));
   }
   rr_rack_voltage_t poly = {.channels = 3, .kind = RR_RACK_VOLT_CV, .volts = {1., 2., NAN}};
   assert(nearly(rr_rack_poly_voltage(&poly, 1), 2.));
   assert(rr_rack_poly_voltage(&poly, 2) == 0.);
   assert(rr_rack_poly_voltage(&poly, 4) == 0.);
   assert(nearly(rr_rack_poly_audio_sum(&poly), 3.));
   rr_rack_reset_guard_t guard = {0};
   rr_rack_reset_guard_reset(&guard, 16000);
   for (unsigned i = 0; i < 16; i++) {
      assert(!rr_rack_reset_guard_clock(&guard, true));
   }
   assert(rr_rack_reset_guard_clock(&guard, true));
   puts("PASS: RackBay 1V/oct, volts/PCM, gates, Schmitt, 1ms triggers, reset guard, polyphony");
   return 0;
}
