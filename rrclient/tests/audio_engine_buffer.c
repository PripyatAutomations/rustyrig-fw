// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
/* Exercise the actual independent PCM mixer without GTK or fwdsp children. Keep the startup/recovery rules deterministic rather than relying on sleep. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "../audio.engine.c"

static int16_t last_pre_gain;
static unsigned pre_gain_calls;
static void verify_pre_gain(const int16_t *pcm, size_t frames, void *unused) {
   (void)unused;
   assert(frames == AUDIO_BLOCK);
   last_pre_gain = pcm[200];
   ++pre_gain_calls;
}

static void test_iq_oscillator(void) {
   rr_audio_engine_t *e = rr_audio_engine_new(NULL, NULL);
   assert(e);
   int16_t iq[960 * 2], mixed[AUDIO_BLOCK * 2];
   bool active = false;
   rr_audio_osc_config_t cfg = {.active = true, .frequency_hz = 1000., .level_db = -6., .waveform = 0, .route = 'M'};
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   assert(!rr_audio_engine_osc_set(e, 0, &cfg));
   rr_audio_osc_config_t check = {0};
   assert(rr_audio_engine_osc_get(e, 1, &check));
   assert(check.active && check.frequency_hz == 1000.);
   /* The graph's oscillator is silent until a consumer explicitly pulls it. */
   tick(e, mixed, &active);
   assert(!active);
   assert(rr_audio_engine_osc_render(e, 1, iq, AUDIO_BLOCK));
   assert(abs(iq[0]) <= 2 && iq[1] > 16000);
   assert(iq[8] > 16000 && abs(iq[9]) <= 2);
   assert(abs(iq[16]) <= 2 && iq[17] < -16000);
   double phase = e->oscillators[0].phase;
   cfg.frequency_hz = 1200.;
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   assert(fabs(e->oscillators[0].phase - phase) < 1e-12);
   assert(rr_audio_engine_osc_render(e, 1, iq, AUDIO_BLOCK));
   assert(fabs(e->oscillators[0].phase - phase) < 1e-8); /* 1200 Hz * 20ms = 24 cycles */
   assert(!rr_audio_engine_osc_render(e, 9, iq, AUDIO_BLOCK));
   /* 10ms in each clock domain advances the SAME phase by 30ms total. */
   cfg.frequency_hz = 137.;
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   double phase_before = e->oscillators[0].phase;
   assert(rr_audio_engine_osc_render_rate(e, 1, 16000, iq, 160));
   assert(rr_audio_engine_osc_render_rate(e, 1, 44100, iq, 441));
   assert(rr_audio_engine_osc_render_rate(e, 1, 48000, iq, 480));
   double expected = fmod(phase_before + 137. * .030, 1.);
   assert(fabs(e->oscillators[0].phase - expected) < 1e-8);
   /* A pitch above the 16k source ceiling still works at 44.1/48k. */
   cfg.frequency_hz = 9000.;
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   phase_before = e->oscillators[0].phase;
   assert(!rr_audio_engine_osc_render_rate(e, 1, 16000, iq, 160));
   assert(fabs(e->oscillators[0].phase - phase_before) < 1e-12);
   assert(rr_audio_engine_osc_render_rate(e, 1, 44100, iq, 441));
   assert(rr_audio_engine_osc_render_rate(e, 1, 48000, iq, 480));
   assert(!rr_audio_engine_osc_render_rate(e, 1, 32000, iq, 320));
   /* Both sample-rate domains describe one 20 ms time interval and must
    * advance the shared oscillator just once. */
   cfg.frequency_hz = 137.;
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   phase_before = e->oscillators[0].phase;
   int16_t low[320 * 2];
   assert(rr_audio_engine_osc_render_dual(e, 1, low, iq, 44100));
   expected = fmod(phase_before + 137. * .020, 1.);
   assert(fabs(e->oscillators[0].phase - expected) < 1e-8);
   assert(low[0] == iq[0] && low[1] == iq[1]);
   phase_before = e->oscillators[0].phase;
   assert(rr_audio_engine_osc_render_dual(e, 1, low, iq, 48000));
   expected = fmod(phase_before + 137. * .020, 1.);
   assert(fabs(e->oscillators[0].phase - expected) < 1e-8);
   phase_before = e->oscillators[0].phase;
   assert(rr_audio_engine_osc_render_dual(e, 1, NULL, iq, 48000));
   expected = fmod(phase_before + 137. * .020, 1.);
   assert(fabs(e->oscillators[0].phase - expected) < 1e-8);
   assert(!rr_audio_engine_osc_render_dual(e, 1, low, iq, 32000));
   cfg = (rr_audio_osc_config_t){0};
   assert(rr_audio_engine_osc_set(e, 1, &cfg));
   assert(!rr_audio_engine_osc_render(e, 1, iq, AUDIO_BLOCK));
   assert(rr_audio_engine_osc_get(e, 1, &check) && !check.active);
   rr_audio_engine_free(e);
}

int main(void) {
   test_iq_oscillator();
   rr_audio_engine_t *engine = rr_audio_engine_new(NULL, NULL);
   assert(engine && rr_audio_engine_add_stream(engine, "receiver-a"));
   rr_pcm_stream_format_t native = {16000, 1, RR_PCM_S16LE};
   rr_pcm_stream_format_t wide = {48000, 1, RR_PCM_S16LE};
   rr_pcm_stream_format_t reported = {0};
   assert(rr_pcm_stream_format_valid(&native));
   assert(rr_pcm_stream_format_valid(&wide));
   assert(rr_audio_engine_stream_format(engine, "receiver-a", &reported));
   assert(reported.sample_rate_hz == 16000 && reported.channels == 1);
   assert(rr_audio_engine_add_stream_format(engine, "wide-am", &wide));
   rr_audio_stream_status_t stream_state = {0};
   assert(rr_audio_engine_stream_status(engine, "wide-am", &stream_state));
   assert(stream_state.source.sample_rate_hz == 48000);
   assert(stream_state.mixer_rate_hz == 16000 && stream_state.resampling);
   assert(stream_state.queued_frames == 0 && stream_state.dropped_frames == 0);
   assert(!rr_audio_engine_stream_status(engine, "no-such-source", &stream_state));
   assert(rr_audio_engine_stream_status(engine, "receiver-a", &stream_state));
   assert(!stream_state.resampling && stream_state.source.channels == 1);
   assert(rr_audio_engine_route(engine, "wide-am", 'M'));
   assert(!rr_audio_engine_push(engine, "wide-am", (const int16_t[]){1}, 1));
   /* No output pin/route must not be reported as lost PCM. */
   int16_t unpatched_pcm[3200] = {0};
   for (unsigned n = 0; n < 16; n++) {
      assert(!rr_audio_engine_push_pcm(engine, "wide-am", unpatched_pcm, 3200));
   }
   assert(rr_audio_engine_stream_status(engine, "wide-am", &stream_state));
   assert(stream_state.queued_frames == 0 && stream_state.dropped_frames == 0);
   rr_audio_engine_stats_t unpatched_stats = {0};
   rr_audio_engine_stats(engine, &unpatched_stats, false);
   assert(unpatched_stats.overflow_samples == 0);
   assert(!rr_audio_engine_add_stream_format(engine, "receiver-a", &wide));
   assert(rr_audio_engine_add_stream_format(engine, "receiver-a", &native));
   assert(rr_audio_engine_route(engine, "receiver-a", 'S'));
   int16_t pcm[3200];

   for (size_t i = 0; i < G_N_ELEMENTS(pcm); ++i) {
      pcm[i] = 1000;
   }

   int16_t stereo[AUDIO_BLOCK * 2];
   bool active = false;

   /* One packet does not start playback prematurely or count as lost audio. */
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, 320));
   tick(engine, stereo, &active);
   assert(active && stereo[0] == 0 && stereo[200] == 0);
   rr_audio_engine_stats_t stats = {0};
   rr_audio_engine_stats(engine, &stats, false);
   assert(stats.startup_blocks == 1 && stats.underrun_blocks == 0);
   assert(rr_audio_engine_stream_status(engine, "receiver-a", &stream_state));
   assert(stream_state.queued_frames == 320 && stream_state.starvation_events == 0);

   /* At 80 ms accumulated, play without waiting for the UI loop. */
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, 960));
   tick(engine, stereo, &active);
   assert(active && stereo[0] == 0 && stereo[200] == 1000);
   tick(engine, stereo, &active);
   tick(engine, stereo, &active);
   tick(engine, stereo, &active);
   tick(engine, stereo, &active); /* First genuine starvation. */
   rr_audio_engine_stats(engine, &stats, false);
   assert(stats.starvation_events == 1 && stats.underrun_blocks == 1);
   assert(rr_audio_engine_stream_status(engine, "receiver-a", &stream_state));
   assert(stream_state.starvation_events == 1);

   /* Recovery also requires 80 ms; a single frame must remain buffered. */
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, 320));
   tick(engine, stereo, &active);
   assert(stereo[0] == 0 && stereo[200] == 0);
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, 960));
   tick(engine, stereo, &active);
   assert(stereo[0] == 0 && stereo[200] == 1000);
   rr_audio_engine_stats(engine, &stats, false);
   assert(stats.rebuffer_blocks == 1 && stats.starvation_events == 1);

   /* A 200 ms decoder burst is retained under the new 240 ms ceiling. */
   assert(rr_audio_engine_route(engine, "receiver-a", 'S'));
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, G_N_ELEMENTS(pcm)));
   stream_t *stream = find_stream(engine, "receiver-a");
   assert(stream && stream->count == G_N_ELEMENTS(pcm));
   /* Regression: an unrelated patchbay edit may reapply the same route,
    * but MUST NOT flush PCM, reset FIR history, or re-prime the receiver. */
   size_t queued_before = stream->count;
   uint64_t received_before = stream->received;
   bool primed_before = stream->primed;
   assert(rr_audio_engine_route(engine, "receiver-a", 'S'));
   assert(stream->count == queued_before);
   assert(stream->received == received_before);
   assert(stream->primed == primed_before);
   /* Deleting an unplumbed utility output must affect only its stream. */
   assert(rr_audio_engine_add_stream(engine, "proc.utility.15"));
   assert(rr_audio_engine_route(engine, "proc.utility.15", 'M'));
   rr_audio_engine_remove_stream(engine, "proc.utility.15");
   assert(stream->count == queued_before);
   rr_audio_engine_stats(engine, &stats, false);
   assert(stats.overflow_samples == 0);
   assert(stats.max_push_samples == G_N_ELEMENTS(pcm));
   assert(stats.max_queued_samples >= G_N_ELEMENTS(pcm));

   /* RX gain changes must alter speaker PCM but never the analyzer/recorder tap. */
   rr_audio_engine_set_pre_gain_tap(engine, verify_pre_gain, NULL);
   rr_audio_engine_gain(engine, 0, 0);
   rr_audio_engine_gain(engine, 1, 0);
   assert(rr_audio_engine_push(engine, "receiver-a", pcm, 1600));
   unsigned calls_before = pre_gain_calls;
   tick(engine, stereo, &active);
   assert(active && pre_gain_calls > calls_before);
   assert(last_pre_gain > 0 && stereo[200] == 0);
   rr_audio_engine_gain(engine, 0, 100);
   rr_audio_engine_gain(engine, 1, 100);
   tick(engine, stereo, &active);
   assert(last_pre_gain > 0 && stereo[200] > 0);

   assert(rr_audio_engine_route(engine, "receiver-a", 'M'));
   tick(engine, stereo, &active);
   assert(!active);
   uint64_t before = stats.underrun_blocks;
   rr_audio_engine_stats(engine, &stats, false);
   assert(stats.underrun_blocks == before);
   rr_audio_engine_free(engine);
   /* EOF with only 10 ms of audio must bypass the usual 80 ms prefill. */
   engine = rr_audio_engine_new(NULL, NULL);
   assert(rr_audio_engine_add_stream(engine, "short-recording"));
   assert(rr_audio_engine_push(engine, "short-recording", pcm, 160));
   tick(engine, stereo, &active);
   assert(rr_audio_engine_pending(engine, "short-recording") == 160);
   rr_audio_engine_finish_stream(engine, "short-recording");
   tick(engine, stereo, &active);
   assert(active && stereo[100] == 1000);
   assert(rr_audio_engine_pending(engine, "short-recording") == 0);
   rr_audio_engine_free(engine);
   /* A graph input's 0 dB trim is unity; L/R are independent. */
   engine = rr_audio_engine_new(NULL, NULL);
   assert(rr_audio_engine_add_stream(engine, "graph.receiver"));
   assert(rr_audio_engine_input_gain_get(engine, "graph.receiver", 0) == 0.0);
   assert(rr_audio_engine_input_gain_get(engine, "graph.receiver", 1) == 0.0);
   assert(rr_audio_engine_input_gain(engine, "graph.receiver", 0, -6.0));
   assert(rr_audio_engine_input_gain(engine, "graph.receiver", 1, 0.0));
   assert(!rr_audio_engine_input_gain(engine, "graph.receiver", 0, 24.0));
   rr_audio_engine_set_pre_gain_tap(engine, verify_pre_gain, NULL);
   assert(rr_audio_engine_push(engine, "graph.receiver", pcm, 1600));
   tick(engine, stereo, &active);
   /* Recording and analysis must stay at raw 1000 even when the speaker's mixer input has a -6 dB trim. */
   assert(last_pre_gain == 1000);
   assert(active && stereo[200] >= 490 && stereo[200] <= 510);
   assert(stereo[201] == 1000);
   /* Mixer output and speaker sink input each have real, independently controlled L/R gain stages. Raw capture/recording remains unchanged. */
   assert(rr_audio_engine_port_gain_get(engine, false, 0) == 0.);
   assert(rr_audio_engine_port_gain_get(engine, true, 0) == 0.);
   assert(rr_audio_engine_port_gain(engine, false, 0, -6.));
   assert(rr_audio_engine_port_gain(engine, true, 1, -6.));
   assert(!rr_audio_engine_port_gain(engine, false, 0, 18.));
   tick(engine, stereo, &active);
   assert(last_pre_gain == 1000);
   assert(stereo[200] >= 245 && stereo[200] <= 255);
   assert(stereo[201] >= 490 && stereo[201] <= 510);
   assert(rr_audio_engine_port_gain(engine, false, 0, 0.));
   assert(rr_audio_engine_port_gain(engine, true, 1, 0.));
   size_t queued = rr_audio_engine_pending(engine, "graph.receiver");
   assert(queued > 0);
   /* Changing a playback destination must not flush the buffered tail. */
   assert(rr_audio_engine_route_preserve(engine, "graph.receiver", 'R'));
   assert(rr_audio_engine_pending(engine, "graph.receiver") == queued);
   tick(engine, stereo, &active);
   assert(stereo[200] == 0 && stereo[201] == 1000);
   rr_audio_engine_free(engine);
   /* Opt-in 48 kHz clock: output is 960 stereo frames per 20 ms, source queues retain an 80 ms prebuffer and 240 ms maximum. */
   engine = rr_audio_engine_new_rate(48000, NULL, NULL);
   assert(engine && rr_audio_engine_sample_rate(engine) == 48000);
   rr_pcm_stream_format_t wide_native = {48000, 1, RR_PCM_S16LE};
   rr_pcm_stream_format_t old_native = {16000, 1, RR_PCM_S16LE};
   assert(rr_audio_engine_add_stream_format(engine, "legacy-rate", &old_native));
   assert(rr_audio_engine_add_stream_format(engine, "wide", &wide_native));
   assert(!rr_audio_engine_add_stream_format(engine, "wide", &old_native));
   int16_t wide_pcm[4800];

   for (size_t i = 0; i < G_N_ELEMENTS(wide_pcm); ++i) {
      wide_pcm[i] = 1200;
   }

   int16_t wide_stereo[960 * 2];
   assert(rr_audio_engine_push(engine, "wide", wide_pcm, 960));
   tick(engine, wide_stereo, &active);
   assert(active && wide_stereo[200] == 0);
   assert(rr_audio_engine_push(engine, "wide", wide_pcm, 2880));
   tick(engine, wide_stereo, &active);
   assert(active && wide_stereo[200] == 1200 && wide_stereo[201] == 1200);
   assert(rr_audio_engine_pending(engine, "wide") == 2880);
   assert(rr_audio_engine_input_gain(engine, "wide", 0, -6.0));
   tick(engine, wide_stereo, &active);
   assert(wide_stereo[200] >= 590 && wide_stereo[200] <= 610);
   assert(wide_stereo[201] == 1200);
   rr_audio_stream_status_t wide_status = {0};
   assert(rr_audio_engine_stream_status(engine, "legacy-rate", &wide_status));
   assert(wide_status.resampling && wide_status.mixer_rate_hz == 48000);
   assert(rr_audio_engine_stream_status(engine, "wide", &wide_status));
   assert(!wide_status.resampling && wide_status.queued_frames > 0);

   /* Excess producer PCM is capped at 240 ms, reported per stream. */
   for (unsigned n = 0; n < 3; n++) {
      assert(rr_audio_engine_push(engine, "wide", wide_pcm, 4800));
   }

   assert(rr_audio_engine_stream_status(engine, "wide", &wide_status));
   assert(wide_status.dropped_frames > 0 && wide_status.queued_frames <= 11520);
   rr_audio_engine_free(engine);
   /* Modem TX is always 16 kHz mono S16LE. Both direct rig.sink and
    * tx.mix patches use this single encoder bus; its source must convert
    * automatically if a future TX bus runs at 48 kHz. A missing patch mutes
    * the modem even if its subprocess continues producing PCM. */
   engine = rr_audio_engine_new_rate(48000, NULL, NULL);
   assert(engine && rr_audio_engine_add_stream_format(engine, "modem1.tx", &old_native));
   assert(rr_audio_engine_route(engine, "modem1.tx", 'M'));
   assert(!rr_audio_engine_push(engine, "modem1.tx", pcm, 1600));
   rr_audio_stream_status_t modem_status = {0};
   assert(rr_audio_engine_stream_status(engine, "modem1.tx", &modem_status));
   assert(modem_status.resampling && modem_status.source.sample_rate_hz == 16000 && modem_status.source.channels == 1 && modem_status.mixer_rate_hz == 48000);
   tick(engine, wide_stereo, &active);
   assert(!active);
   assert(rr_audio_engine_route(engine, "modem1.tx", 'S'));
   assert(rr_audio_engine_push(engine, "modem1.tx", pcm, 1600));
   gboolean tx_heard = FALSE;
   for (unsigned i = 0; i < 5; i++) {
      tick(engine, wide_stereo, &active);
      if (active && wide_stereo[200] > 0 && wide_stereo[201] > 0) {
         tx_heard = TRUE;
      }
   }
   assert(tx_heard);
   assert(rr_audio_engine_route(engine, "modem1.tx", 'M'));
   tick(engine, wide_stereo, &active);
   assert(!active);
   rr_audio_engine_free(engine);
   /* Two independent mixer clocks: the legacy 16 kHz radio bus is resampled once into 48 kHz, alongside a direct 48 kHz HQ source. */
   rr_audio_engine_t *narrow_bus = rr_audio_engine_new(NULL, NULL);
   rr_audio_engine_t *hq_bus = rr_audio_engine_new_rate(48000, NULL, NULL);
   assert(narrow_bus && hq_bus);
   rr_pcm_stream_format_t narrow_stereo = {16000, 2, RR_PCM_S16LE};
   rr_pcm_stream_format_t hq_stereo = {48000, 2, RR_PCM_S16LE};
   assert(rr_audio_engine_add_stream(narrow_bus, "ham.radio"));
   assert(rr_audio_engine_add_stream_format(hq_bus, "bus.rx16", &narrow_stereo));
   assert(rr_audio_engine_add_stream_format(hq_bus, "fm.broadcast", &hq_stereo));
   int16_t hq_direct[4800 * 2], radio_pcm[3200], narrow_out[320 * 2];

   for (size_t i = 0; i < G_N_ELEMENTS(radio_pcm); i++) {
      radio_pcm[i] = 1000;
   }

   for (size_t i = 0; i < 4800; i++) {
      hq_direct[2 * i] = 2000;
      hq_direct[2 * i + 1] = -500;
   }

   assert(rr_audio_engine_push(narrow_bus, "ham.radio", radio_pcm, 3200));
   assert(rr_audio_engine_push_pcm(hq_bus, "fm.broadcast", hq_direct, 4800));
   bool heard_both = false;

   for (unsigned i = 0; i < 10; i++) {
      bool narrow_active = false, hq_active = false;
      tick(narrow_bus, narrow_out, &narrow_active);

      if (narrow_active) {
         assert(rr_audio_engine_push_pcm(hq_bus, "bus.rx16", narrow_out, 320));
      }

      if (i == 4) {
         assert(rr_audio_engine_push_pcm(hq_bus, "fm.broadcast", hq_direct, 4800));
      }
      tick(hq_bus, wide_stereo, &hq_active);

      if (hq_active && wide_stereo[200] > 2400 && wide_stereo[200] < 3200 && wide_stereo[201] > 300 && wide_stereo[201] < 1300) {
         heard_both = true;
      }
   }

   assert(heard_both && "legacy radio and native HQ stereo failed to mix");
   rr_audio_stream_status_t bridge_state = {0};
   assert(rr_audio_engine_stream_status(hq_bus, "bus.rx16", &bridge_state));
   assert(bridge_state.resampling && bridge_state.source.sample_rate_hz == 16000 && bridge_state.mixer_rate_hz == 48000);
   rr_audio_engine_free(narrow_bus);
   rr_audio_engine_free(hq_bus);

   /* 44.1 kHz stereo must mix at 48 kHz with its channels intact, even across packet boundaries that do not align to 20 ms. */
   engine = rr_audio_engine_new_rate(48000, NULL, NULL);
   assert(engine);
   rr_pcm_stream_format_t cd = {44100, 2, RR_PCM_S16LE};
   rr_pcm_stream_format_t float_48 = {48000, 2, RR_PCM_F32LE};
   assert(rr_audio_engine_add_stream_format(engine, "broadcast", &cd));
   assert(rr_audio_engine_add_stream_format(engine, "float-source", &float_48));
   rr_pcm_stream_format_t actual = {0};
   assert(rr_audio_engine_stream_format(engine, "broadcast", &actual));
   assert(actual.sample_rate_hz == 44100 && actual.channels == 2);
   rr_audio_stream_status_t cd_status = {0};
   assert(rr_audio_engine_stream_status(engine, "broadcast", &cd_status));
   assert(cd_status.resampling && cd_status.source.channels == 2 && cd_status.source.format == RR_PCM_S16LE && cd_status.mixer_rate_hz == 48000);
   int16_t cd_frames[4410 * 2];

   for (size_t i = 0; i < 4410; i++) {
      cd_frames[i * 2] = 1400;
      cd_frames[i * 2 + 1] = -700;
   }

   assert(!rr_audio_engine_push(engine, "broadcast", cd_frames, 4410));
   assert(rr_audio_engine_push_pcm(engine, "broadcast", cd_frames, 1211));
   assert(rr_audio_engine_push_pcm(engine, "broadcast", cd_frames + 1211 * 2, 3199));
   float float_frames[4800 * 2] = {0};

   for (size_t i = 0; i < 4800; i++) {
      float_frames[2 * i] = .125f;
      float_frames[2 * i + 1] = -.0625f;
   }

   /* Keep the other source muted while testing the broadcast stereo path. */
   assert(rr_audio_engine_route(engine, "float-source", 'M'));
   assert(rr_audio_engine_push_pcm(engine, "float-source", float_frames, 4800));

   for (unsigned i = 0; i < 4; i++) {
      tick(engine, wide_stereo, &active);
      assert(active);
   }

   assert(wide_stereo[200] >= 1300 && wide_stereo[200] <= 1500);
   assert(wide_stereo[201] <= -640 && wide_stereo[201] >= -760);
   assert(rr_audio_engine_route_preserve(engine, "broadcast", 'L'));
   tick(engine, wide_stereo, &active);
   assert(wide_stereo[201] == 0 && wide_stereo[200] >= 1300);
   rr_audio_engine_free(engine);

   /* Downsampling to the legacy clock filters high-frequency content before it can fold into the ham-radio audio band. */
   engine = rr_audio_engine_new(NULL, NULL);
   assert(engine && rr_audio_engine_add_stream_format(engine, "downsample", &wide));
   int16_t hf[4800];

   for (size_t i = 0; i < G_N_ELEMENTS(hf); i++) {
      hf[i] = (int16_t)(16000. * sin(2. * G_PI * 11000. * i / 48000.));
   }

   assert(rr_audio_engine_push_pcm(engine, "downsample", hf, G_N_ELEMENTS(hf)));
   stream_t *d = find_stream(engine, "downsample");
   assert(d && d->count > 1200);
   int32_t peak = 0;

   for (size_t i = 300; i < d->count; i++) {
      int v = abs(d->samples[2 * ((d->head + i) % AUDIO_CAPACITY)]);

      if (v > peak) {
         peak = v;
      }
   }

   assert(peak < 2200); /* >17 dB attenuation at 11 kHz */
   rr_audio_engine_free(engine);

   engine = rr_audio_engine_new_rate(44100, NULL, NULL);
   assert(engine && rr_audio_engine_sample_rate(engine) == 44100);
   assert(rr_audio_engine_add_stream_format(engine, "cd-float", &float_48));
   assert(rr_audio_engine_push_pcm(engine, "cd-float", float_frames, 4800));
   int16_t cd_stereo[882 * 2];
   tick(engine, cd_stereo, &active);
   assert(active && cd_stereo[200] > 0 && cd_stereo[201] < 0);
   rr_audio_engine_free(engine);
   /* A user-created mixer must accept native-rate 48 kHz stereo and
    * narrowband 16 kHz mono on the same 44.1 kHz output clock. Neither
    * input is preconverted to the lowest common rate. */
   engine = rr_audio_engine_new_rate(44100, NULL, NULL);
   assert(engine);
   const rr_pcm_stream_format_t mixer_low = {16000, 1, RR_PCM_S16LE};
   const rr_pcm_stream_format_t mixer_high = {48000, 2, RR_PCM_S16LE};
   assert(rr_audio_engine_add_stream_format(engine, "mixer.low", &mixer_low));
   assert(rr_audio_engine_add_stream_format(engine, "mixer.high", &mixer_high));
   rr_audio_stream_status_t low_status = {0}, high_status = {0};
   assert(rr_audio_engine_stream_status(engine, "mixer.low", &low_status));
   assert(rr_audio_engine_stream_status(engine, "mixer.high", &high_status));
   assert(low_status.resampling && high_status.resampling);
   assert(low_status.mixer_rate_hz == 44100 && high_status.mixer_rate_hz == 44100);
   int16_t narrow[1600], stereo_high[4800 * 2];
   for (size_t i = 0; i < G_N_ELEMENTS(narrow); i++) {
      narrow[i] = 1200;
   }
   for (size_t i = 0; i < 4800; i++) {
      stereo_high[2 * i] = 2400;
      stereo_high[2 * i + 1] = -600;
   }
   assert(rr_audio_engine_push_pcm(engine, "mixer.low", narrow, 1600));
   assert(rr_audio_engine_push_pcm(engine, "mixer.high", stereo_high, 4800));
   stream_t *l = find_stream(engine, "mixer.low");
   stream_t *h = find_stream(engine, "mixer.high");
   assert(l && h && l->count > 3000 && h->count > 3000);
   /* Stereo high source keeps its separate L/R values on conversion. */
   unsigned index = (unsigned)((h->head + 900) % AUDIO_CAPACITY);
   assert(h->samples[2 * index] > 2200 && h->samples[2 * index] < 2600);
   assert(h->samples[2 * index + 1] < -450 && h->samples[2 * index + 1] > -750);
   rr_audio_engine_free(engine);

   puts("PASS: native 16k, 44.1/48k stereo, independent gains, bandlimited resampling, EOF");

   return 0;
}
