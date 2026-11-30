// SPDX-License-Identifier: GPL-2.0-only
/* Both hosts must compile exactly the same Pulse/PipeWire recipes, with
 * native HQ capture, native HQ playback and one 16k codec boundary. */
#include <libfwdspmgr/pipeline.recipe.h>
#include <glib.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
   for(unsigned rate=44100;rate<=48000;rate+=3900) {
      rr_pipeline_recipe_t capture={
         .endpoint=RR_PIPELINE_CAPTURE_STEREO,
         .device_rate_hz=rate,.pcm_rate_hz=rate,.device="alsa_input.test"
      };
      char *pipeline=rr_pipeline_recipe_compile(&capture);
      char expected[80];
      g_snprintf(expected,sizeof(expected),"rate=%u,channels=2",rate);
      assert(pipeline && strstr(pipeline,"pulsesrc ") &&
         strstr(pipeline,"processor-device-caps") &&
         strstr(pipeline,expected) && strstr(pipeline,"processor-sink"));
      g_free(pipeline);
      rr_pipeline_recipe_t old=capture;
      old.endpoint=RR_PIPELINE_CAPTURE_MONO;
      old.pcm_rate_hz=16000;
      pipeline=rr_pipeline_recipe_compile(&old);
      assert(pipeline && strstr(pipeline,"rate=16000,channels=1"));
      g_free(pipeline);
      rr_pipeline_recipe_t playback=capture;
      playback.endpoint=RR_PIPELINE_PLAYBACK_STEREO;
      pipeline=rr_pipeline_recipe_compile(&playback);
      assert(pipeline && strstr(pipeline,"pulsesink ") &&
         strstr(pipeline,expected) &&
         strstr(pipeline,"processor-src"));
      g_free(pipeline);
      for(unsigned channels=4;channels<=8;channels+=2) {
         rr_pipeline_recipe_t surround=playback;
         surround.endpoint=RR_PIPELINE_PLAYBACK_MULTICHANNEL;
         surround.channels=channels;
         pipeline=rr_pipeline_recipe_compile(&surround);
         g_snprintf(expected,sizeof(expected),
                    "rate=%u,channels=%u,channel-mask=(bitmask)%s",
                    rate,channels,channels==4?"0x33":
                    channels==6?"0x3f":"0xff");
         assert(pipeline && strstr(pipeline,expected) &&
                strstr(pipeline,"processor-speaker"));
         g_free(pipeline);
      }
      rr_pipeline_recipe_t invalid=playback;
      invalid.endpoint=RR_PIPELINE_PLAYBACK_MULTICHANNEL;
      invalid.channels=3;
      assert(!rr_pipeline_recipe_compile(&invalid));
      capture.pcm_rate_hz=16000;
      assert(!rr_pipeline_recipe_compile(&capture));
   }
   puts("PASS: shared Pulse/PipeWire 44.1/48k RX and TX device recipes");
   return 0;
}
