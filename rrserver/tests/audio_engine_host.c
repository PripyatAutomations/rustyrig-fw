// SPDX-License-Identifier: GPL-2.0-only
/* The server must use the actual client audio mixer without GTK, a
 * soundcard, a client connection or any fwdsp worker. */
#include <rrclient/audio.engine.h>
#include <assert.h>
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
   GMutex mutex;
   unsigned calls;
   int peak;
   int peak_left, peak_right;
} output_t;
static void output(const int16_t *stereo, size_t frames, void *userdata) {
   output_t *state = userdata;
   assert(frames == 320 && stereo);
   int maximum = 0, left_peak = 0, right_peak = 0;
   for (size_t i = 0; i < frames; i++) {
      int l = stereo[2 * i], r = stereo[2 * i + 1];
      if (l < 0) {
         l = -l;
      }
      if (r < 0) {
         r = -r;
      }
      if (l > maximum) {
         maximum = l;
      }
      if (r > maximum) {
         maximum = r;
      }
      if (l > left_peak) {
         left_peak = l;
      }
      if (r > right_peak) {
         right_peak = r;
      }
   }
   g_mutex_lock(&state->mutex);
   state->calls++;
   if (maximum > state->peak) {
      state->peak = maximum;
   }
   if (left_peak > state->peak_left) {
      state->peak_left = left_peak;
   }
   if (right_peak > state->peak_right) {
      state->peak_right = right_peak;
   }
   g_mutex_unlock(&state->mutex);
}
static void output_hq_44100(const int16_t *stereo, size_t frames, void *userdata) {
   output_t *state = userdata;
   assert(frames == 882 && stereo);
   int peak = 0;
   for (size_t i = 0; i < frames * 2; i++) {
      int value = stereo[i];
      if (value < 0) {
         value = -value;
      }
      if (value > peak) {
         peak = value;
      }
   }
   g_mutex_lock(&state->mutex);
   state->calls++;
   if (peak > state->peak) {
      state->peak = peak;
   }
   g_mutex_unlock(&state->mutex);
}
static void output_device_44100(const int16_t *stereo, size_t frames, void *userdata) {
   output_t *state = userdata;
   assert(frames == 882 && stereo);
   for (size_t i = 0; i < frames * 2; i++) {
      assert(stereo[i] == 0);
   }
   g_mutex_lock(&state->mutex);
   state->calls++;
   g_mutex_unlock(&state->mutex);
}
static void output_device(const int16_t *stereo, size_t frames, void *userdata) {
   output_t *state = userdata;
   assert(frames == 960 && stereo);
   for (size_t i = 0; i < frames * 2; i++) {
      assert(stereo[i] == 0);
   }
   g_mutex_lock(&state->mutex);
   state->calls++;
   g_mutex_unlock(&state->mutex);
}
int main(void) {
   output_t first = {0}, second = {0};
   g_mutex_init(&first.mutex);
   g_mutex_init(&second.mutex);
   rr_audio_engine_t *rig_a = rr_audio_engine_new(output, &first);
   rr_audio_engine_t *rig_b = rr_audio_engine_new(output, &second);
   assert(rig_a && rig_b);
   assert(rr_audio_engine_sample_rate(rig_a) == 16000);
   assert(rr_audio_engine_add_stream(rig_a, "rig.rx"));
   assert(rr_audio_engine_add_stream(rig_b, "rig.rx"));
   rr_pcm_stream_format_t format;
   assert(rr_audio_engine_stream_format(rig_a, "rig.rx", &format));
   assert(format.sample_rate_hz == 16000 && format.channels == 1 && format.format == RR_PCM_S16LE);
   int16_t samples[320 * 12];
   for (size_t i = 0; i < G_N_ELEMENTS(samples); i++) {
      samples[i] = 6000;
   }
   rr_audio_engine_gains(rig_a, 50, 100);
   assert(rr_audio_engine_start(rig_a) && rr_audio_engine_start(rig_b));
   /* A registered stream without PCM must not generate output callbacks. */
   g_usleep(100000);
   g_mutex_lock(&first.mutex);
   assert(first.calls == 0);
   g_mutex_unlock(&first.mutex);
   g_mutex_lock(&second.mutex);
   assert(second.calls == 0);
   g_mutex_unlock(&second.mutex);
   assert(rr_audio_engine_push(rig_a, "rig.rx", samples, G_N_ELEMENTS(samples)));
   /* The second rig has no incoming PCM: it must never receive rig A. */
   g_usleep(260000);
   g_mutex_lock(&first.mutex);
   assert(first.calls > 0 && first.peak > 0);
   assert(first.peak_right >= first.peak_left * 18 / 10);
   assert(first.peak_left > 0);
   g_mutex_unlock(&first.mutex);
   g_mutex_lock(&second.mutex);
   assert(second.calls == 0);
   g_mutex_unlock(&second.mutex);
   /* Native 48k capture must pass through the shared 16k mixer once,
    * with independent remote/serial gains just like legacy 16k capture. */
   output_t hq = {0};
   g_mutex_init(&hq.mutex);
   rr_audio_engine_t *hq_rx = rr_audio_engine_new(output, &hq);
   assert(hq_rx);
   const rr_pcm_stream_format_t native = {.sample_rate_hz = 48000, .channels = 1, .format = RR_PCM_S16LE};
   assert(rr_audio_engine_add_stream_format(hq_rx, "rig.rx.hq", &native));
   rr_audio_engine_gains(hq_rx, 25, 100);
   int16_t native_samples[960 * 16];
   for (size_t i = 0; i < G_N_ELEMENTS(native_samples); i++) {
      native_samples[i] = 6000;
   }
   assert(rr_audio_engine_start(hq_rx));
   assert(rr_audio_engine_push_pcm(hq_rx, "rig.rx.hq", native_samples, G_N_ELEMENTS(native_samples)));
   g_usleep(260000);
   g_mutex_lock(&hq.mutex);
   assert(hq.calls > 0 && hq.peak_left > 0);
   assert(hq.peak_right >= hq.peak_left * 3);
   g_mutex_unlock(&hq.mutex);
   /* Above-unity route gain must not be silently clamped at 100%. */
   g_mutex_lock(&hq.mutex);
   hq.peak_left = 0;
   hq.peak_right = 0;
   g_mutex_unlock(&hq.mutex);
   rr_audio_engine_gains(hq_rx, 200, 100);
   assert(rr_audio_engine_push_pcm(hq_rx, "rig.rx.hq", native_samples, G_N_ELEMENTS(native_samples)));
   g_usleep(260000);
   g_mutex_lock(&hq.mutex);
   assert(hq.peak_right > 0 && hq.peak_left >= hq.peak_right * 18 / 10);
   g_mutex_unlock(&hq.mutex);
   rr_audio_engine_free(hq_rx);
   g_mutex_clear(&hq.mutex);
   /* Physical 44.1k capture enters the same 16k bus using one FIR. */
   output_t rx44 = {0};
   g_mutex_init(&rx44.mutex);
   rr_audio_engine_t *capture44 = rr_audio_engine_new(output, &rx44);
   const rr_pcm_stream_format_t source44 = {.sample_rate_hz = 44100, .channels = 1, .format = RR_PCM_S16LE};
   assert(capture44 && rr_audio_engine_add_stream_format(capture44, "capture.44100", &source44));
   int16_t native_44[882 * 12];
   for (size_t i = 0; i < G_N_ELEMENTS(native_44); i++) {
      native_44[i] = 7000;
   }
   assert(rr_audio_engine_start(capture44));
   assert(rr_audio_engine_push_pcm(capture44, "capture.44100", native_44, G_N_ELEMENTS(native_44)));
   g_usleep(260000);
   g_mutex_lock(&rx44.mutex);
   assert(rx44.calls > 0 && rx44.peak > 0);
   g_mutex_unlock(&rx44.mutex);
   rr_audio_engine_free(capture44);
   g_mutex_clear(&rx44.mutex);
   /* Decoder 16k PCM must also upsample into native 44.1k HQ TX. */
   output_t tx44 = {0};
   g_mutex_init(&tx44.mutex);
   rr_audio_engine_t *playback44 = rr_audio_engine_new_rate(44100, output_hq_44100, &tx44);
   const rr_pcm_stream_format_t source16 = {.sample_rate_hz = 16000, .channels = 1, .format = RR_PCM_S16LE};
   assert(playback44 && rr_audio_engine_add_stream_format(playback44, "talker.16", &source16));
   assert(rr_audio_engine_start(playback44));
   assert(rr_audio_engine_push_pcm(playback44, "talker.16", samples, G_N_ELEMENTS(samples)));
   g_usleep(260000);
   g_mutex_lock(&tx44.mutex);
   assert(tx44.calls > 0 && tx44.peak > 0);
   unsigned first_playback_calls = tx44.calls;
   g_mutex_unlock(&tx44.mutex);
   /* Independent named modem PCM producers enter the same native-rate
    * playback sink without another converter or replacement worker. */
   assert(rr_audio_engine_add_stream_format(playback44, "modem.alpha", &source16));
   assert(rr_audio_engine_add_stream_format(playback44, "modem.beta", &source16));
   assert(rr_audio_engine_push_pcm(playback44, "modem.alpha", samples, G_N_ELEMENTS(samples)));
   assert(rr_audio_engine_push_pcm(playback44, "modem.beta", samples, G_N_ELEMENTS(samples)));
   g_usleep(260000);
   g_mutex_lock(&tx44.mutex);
   assert(tx44.calls > first_playback_calls && tx44.peak > 0);
   g_mutex_unlock(&tx44.mutex);
   rr_audio_engine_free(playback44);
   g_mutex_clear(&tx44.mutex);
   /* The same mixer must keep an idle physical sink supplied with
    * silent native-clock frames when explicitly requested, without
    * changing the inactive codec-bus behavior above. */
   output_t device = {0};
   g_mutex_init(&device.mutex);
   rr_audio_engine_t *playback = rr_audio_engine_new_rate(48000, output_device, &device);
   assert(playback);
   rr_audio_engine_set_idle_output(playback, true);
   assert(rr_audio_engine_start(playback));
   g_usleep(140000);
   g_mutex_lock(&device.mutex);
   assert(device.calls >= 2);
   g_mutex_unlock(&device.mutex);
   rr_audio_engine_free(playback);
   g_mutex_clear(&device.mutex);
   output_t device44 = {0};
   g_mutex_init(&device44.mutex);
   rr_audio_engine_t *idle44 = rr_audio_engine_new_rate(44100, output_device_44100, &device44);
   assert(idle44);
   rr_audio_engine_set_idle_output(idle44, true);
   assert(rr_audio_engine_start(idle44));
   g_usleep(140000);
   g_mutex_lock(&device44.mutex);
   assert(device44.calls >= 2);
   g_mutex_unlock(&device44.mutex);
   rr_audio_engine_free(idle44);
   g_mutex_clear(&device44.mutex);
   /* A one-second burst may arrive in one producer callback; it must be
    * bounded before expensive FIR conversion and still preserve the tail. */
   rr_audio_engine_t *burst = rr_audio_engine_new(NULL, NULL);
   assert(burst);
   assert(rr_audio_engine_add_stream_format(burst, "burst.48", &native));
   int16_t big_burst[48000];
   for (size_t i = 0; i < G_N_ELEMENTS(big_burst); i++) {
      big_burst[i] = (int16_t)(i % 4096);
   }
   assert(rr_audio_engine_push_pcm(burst, "burst.48", big_burst, 960 * 4u));
   size_t overwritten = rr_audio_engine_pending(burst, "burst.48");
   assert(overwritten > 0);
   assert(rr_audio_engine_push_pcm(burst, "burst.48", big_burst, G_N_ELEMENTS(big_burst)));
   rr_audio_engine_stats_t stats = {0};
   rr_audio_engine_stats(burst, &stats, false);
   assert(stats.overflow_samples >= overwritten);
   assert(stats.max_push_samples == G_N_ELEMENTS(big_burst));
   rr_audio_stream_status_t status = {0};
   assert(rr_audio_engine_stream_status(burst, "burst.48", &status));
   assert(status.dropped_frames >= overwritten);
   size_t remaining = rr_audio_engine_pending(burst, "burst.48");
   assert(remaining > 0 && remaining <= 12u * 320u);
   assert(!rr_audio_engine_push_pcm(burst, "burst.48", big_burst, SIZE_MAX));
   rr_audio_engine_free(burst);
   rr_audio_engine_free(rig_a);
   rr_audio_engine_free(rig_b);
   g_mutex_clear(&first.mutex);
   g_mutex_clear(&second.mutex);
   /* Two unrelated SDRs occupy independent physical speakers. Fanout,
    * summing, attenuation, clipping and disconnected silence are explicit. */
   const int16_t sdr_a[] = {1000, -2000, 3000, -4000};
   const int16_t sdr_b[] = {5000, 6000};
   int16_t physical[2 * 8] = {0};
   rr_audio_channel_edge_t edges[] = {{.pcm = sdr_a, .source_channels = 2, .source_channel = 0, .sink_channel = 0, .gain_percent = 100},
                                      {.pcm = sdr_a, .source_channels = 2, .source_channel = 1, .sink_channel = 4, .gain_percent = 100},
                                      {.pcm = sdr_b, .source_channels = 1, .source_channel = 0, .sink_channel = 2, .gain_percent = 50},
                                      {.pcm = sdr_b, .source_channels = 1, .source_channel = 0, .sink_channel = 2, .gain_percent = 50}};
   assert(rr_audio_channels_mix_s16(physical, 2, 8, edges, G_N_ELEMENTS(edges)));
   assert(physical[0] == 1000 && physical[2] == 5000 && physical[4] == -2000 && physical[8] == 3000 && physical[10] == 6000 && physical[12] == -4000);
   for (size_t ch = 0; ch < G_N_ELEMENTS(physical); ch++) {
      if (ch != 0 && ch != 2 && ch != 4 && ch != 8 && ch != 10 && ch != 12) {
         assert(physical[ch] == 0);
      }
   }
   /* One external stereo fwdsp capture feed, two unrelated mono rigs.
    * Both channels must stay independent before entering their HQ buses. */
   const int16_t input_stereo[] = {111, -222, 333, -444, 555, -666};
   int16_t left_capture[6] = {0}, right_capture[6] = {0};
   assert(rr_audio_channels_capture_lane_s16(left_capture, input_stereo, 3, 0));
   assert(rr_audio_channels_capture_lane_s16(right_capture, input_stereo, 3, 1));
   const int16_t expected_left[] = {111, 111, 333, 333, 555, 555};
   const int16_t expected_right[] = {-222, -222, -444, -444, -666, -666};
   assert(!memcmp(left_capture, expected_left, sizeof(expected_left)));
   assert(!memcmp(right_capture, expected_right, sizeof(expected_right)));
   assert(!rr_audio_channels_capture_lane_s16(left_capture, input_stereo, 3, 2));
   assert(!memcmp(left_capture, expected_left, sizeof(expected_left)));
   assert(!rr_audio_channels_capture_lane_s16(left_capture, left_capture, 3, 0));
   assert(!memcmp(left_capture, expected_left, sizeof(expected_left)));
   edges[0].sink_channel = 8;
   assert(!rr_audio_channels_mix_s16(physical, 2, 8, edges, G_N_ELEMENTS(edges)));
   assert(physical[0] == 1000); /* reject transaction without modifying output */
   edges[0].sink_channel = 0;
   edges[0].gain_percent = 201;
   assert(!rr_audio_channels_mix_s16(physical, 2, 8, edges, G_N_ELEMENTS(edges)));
   edges[0].gain_percent = 100;
   int16_t loud[] = {30000, -30000};
   rr_audio_channel_edge_t clipping[] = {{.pcm = loud, .source_channels = 1, .source_channel = 0, .sink_channel = 0, .gain_percent = 200},
                                         {.pcm = loud, .source_channels = 1, .source_channel = 0, .sink_channel = 0, .gain_percent = 200}};
   assert(rr_audio_channels_mix_s16(physical, 2, 6, clipping, 2));
   assert(physical[0] == 32767 && physical[6] == -32768);
   assert(rr_audio_channels_mix_s16(physical, 2, 6, NULL, 0));
   for (size_t i = 0; i < 12; i++) {
      assert(physical[i] == 0);
   }
   puts("PASS: audio engine; isolated buses, 44.1/48k SRC, bounded FIR, 25-200% gains and idle device clocks");
   return 0;
}
