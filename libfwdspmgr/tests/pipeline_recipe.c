// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <string.h>
#include <glib.h>
#include <libfwdspmgr/pipeline.recipe.h>

int main(void) {
   rr_pipeline_recipe_t in = {.endpoint = RR_PIPELINE_CAPTURE_MONO,
                              .device_rate_hz = 48000,
                              .pcm_rate_hz = 16000,
                              .channels = 0,
                              .device = "default",
                              .backend = RR_PIPELINE_BACKEND_PULSE};
   char *text = rr_pipeline_recipe_compile(&in);
   assert(text && strstr(text, "pulsesrc  name=processor-mic"));
   assert(!strstr(text, "device=default"));
   assert(strstr(text, "processor-sink"));
   assert(strstr(text, "rate=16000,channels=1"));
   g_free(text);

   rr_pipeline_recipe_t out = {.endpoint = RR_PIPELINE_PLAYBACK_STEREO,
                               .device_rate_hz = 44100,
                               .pcm_rate_hz = 44100,
                               .channels = 2,
                               .device = "USB Audio DAC",
                               .backend = RR_PIPELINE_BACKEND_PULSE};
   text = rr_pipeline_recipe_compile(&out);
   assert(text && strstr(text, "appsrc name=processor-src"));
   assert(strstr(text, "rate=44100,channels=2"));
   assert(strstr(text, "device=\"USB Audio DAC\""));
   assert(strstr(text, "processor-vol"));
   g_free(text);

   out.device = "default";
   text = rr_pipeline_recipe_compile(&out);
   assert(text && strstr(text, "pulsesink  name=processor-speaker"));
   assert(!strstr(text, "device=default"));
   g_free(text);
   out.device = "x\" ! fakesink name=unsafe";
   text = rr_pipeline_recipe_compile(&out);
   assert(text && strstr(text, "device=\"x\\\" ! fakesink name=unsafe\""));
   g_free(text);

   out.device_rate_hz = 96000;
   assert(!rr_pipeline_recipe_compile(&out));
   out.device_rate_hz = 44100;
   out.pcm_rate_hz = 48000;
   assert(!rr_pipeline_recipe_compile(&out));
   out.pcm_rate_hz = 44100;
   out.device = "foo\nbar";
   assert(!rr_pipeline_recipe_compile(&out));
   rr_pipeline_recipe_t mac = {
      .endpoint = RR_PIPELINE_CAPTURE_MONO, .backend = RR_PIPELINE_BACKEND_COREAUDIO, .device = "default", .device_rate_hz = 48000, .pcm_rate_hz = 16000};
   text = rr_pipeline_recipe_compile(&mac);
   assert(text && strstr(text, "osxaudiosrc  name=processor-mic"));
   g_free(text);
   mac.endpoint = RR_PIPELINE_PLAYBACK_STEREO;
   mac.pcm_rate_hz = 48000;
   mac.device = "1234";
   text = rr_pipeline_recipe_compile(&mac);
   assert(text && strstr(text, "osxaudiosink device=1234"));
   g_free(text);
   mac.device = "USB DAC";
   assert(!rr_pipeline_recipe_compile(&mac));
   mac.device = "1 ! fakesink";
   assert(!rr_pipeline_recipe_compile(&mac));
   mac.device = "2147483648";
   assert(!rr_pipeline_recipe_compile(&mac));
   g_print("pipeline recipes: PASS\n");

   return 0;
}
