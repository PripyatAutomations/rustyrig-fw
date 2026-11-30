// SPDX-License-Identifier: GPL-2.0-only
#include <libfwdspmgr/pipeline.recipe.h>
#include <glib.h>
#include <string.h>

/* Restrict inputs to bounded integer rates and escaped device identifiers. Gst's launch string parser must never treat the device as pipeline syntax. */
static char *device_argument(const char *device) {
   if (!device || !*device || !strcmp(device, "default")) {
      /* GStreamer uses the PulseAudio server's default when the property
       * is absent. "default" is not necessarily a real PA sink name. */
      return g_strdup("");
   }

   if (strlen(device) > 255 || !g_utf8_validate(device, -1, NULL)) {
      return NULL;
   }
   GString *quoted = g_string_new("device=\"");

   for (const char *p = device ; *p ; p++) {
      if (*p == '\\' || *p == '"') {
         g_string_append_c(quoted, '\\');
      }

      if ((unsigned char)*p < 0x20 || (unsigned char)*p == 0x7f) {
         g_string_free(quoted, TRUE);

         return NULL;
      }
      g_string_append_c(quoted, *p);
   }

   g_string_append_c(quoted, '"');

   return g_string_free(quoted, FALSE);
}

char *rr_pipeline_recipe_compile(const rr_pipeline_recipe_t *recipe) {
   if (!recipe || (recipe->device_rate_hz != 44100 && recipe->device_rate_hz != 48000)) {
      return NULL;
   }
   const bool capture_mono = recipe->endpoint == RR_PIPELINE_CAPTURE_MONO;
   const bool capture_hq = recipe->endpoint == RR_PIPELINE_CAPTURE_STEREO;
   const bool capture = capture_mono || capture_hq;

   const bool multichannel=recipe->endpoint==RR_PIPELINE_PLAYBACK_MULTICHANNEL;
   if (!capture && recipe->endpoint != RR_PIPELINE_PLAYBACK_STEREO &&
       !multichannel) {
      return NULL;
   }
   if(multichannel && recipe->channels!=4 && recipe->channels!=6 &&
      recipe->channels!=8) {
      return NULL;
   }

   if (recipe->pcm_rate_hz != (capture_mono ? 16000u : recipe->device_rate_hz)) {
      return NULL;
   }
   char *device = device_argument(recipe->device);

   if (!device) {
      return NULL;
   }
   char *description;

   if (capture) {
      /* This is the same PulseAudio/PipeWire-Pulse block for either host.
       * HQ capture delivers native stereo PCM; the core 16 kHz RX bus
       * performs the ONE required rate conversion downstream. */
      description = g_strdup_printf("pulsesrc %s name=processor-mic client-name=rustyrig-capture do-timestamp=true ! "
         "audioconvert ! capsfilter name=processor-device-caps caps=audio/x-raw ! "
         "audioresample ! audio/x-raw,format=S16LE,rate=%u,channels=%u,layout=interleaved ! "
         "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
         "appsink name=processor-sink emit-signals=false sync=false max-buffers=5 drop=true",
         device,recipe->pcm_rate_hz,capture_hq?2u:1u);
   } else if(multichannel) {
      /* Canonical GStreamer channel positions, pinned on BOTH sides of the
       * converter: FL FR RL RR (4), FL FR FC LFE RL RR (6), and
       * FL FR FC LFE RL RR SL SR (8). Do not fold independent sources
       * into stereo before they reach the physical sound card. */
      const char *mask=recipe->channels==4?"0x33":
                       recipe->channels==6?"0x3f":"0xff";
      description=g_strdup_printf(
         "appsrc name=processor-src is-live=true format=time do-timestamp=true "
         "caps=audio/x-raw,format=S16LE,rate=%u,channels=%u,channel-mask=(bitmask)%s,layout=interleaved ! "
         "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
         "volume name=processor-vol ! audioconvert ! audioresample ! "
         "capsfilter name=processor-device-caps caps=audio/x-raw,rate=%u,channels=%u,channel-mask=(bitmask)%s ! "
         "pulsesink %s name=processor-speaker client-name=rustyrig-playback sync=false",
         recipe->pcm_rate_hz,recipe->channels,mask,
         recipe->device_rate_hz,recipe->channels,mask,device);
   } else {
      description = g_strdup_printf("appsrc name=processor-src is-live=true format=time do-timestamp=true "
         "caps=audio/x-raw,format=S16LE,rate=%u,channels=2,layout=interleaved ! "
         "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
         "volume name=processor-vol ! audioconvert ! audioresample ! "
         "capsfilter name=processor-device-caps caps=audio/x-raw,rate=%u ! "
         "pulsesink %s name=processor-speaker client-name=rustyrig-playback sync=false", recipe->pcm_rate_hz, recipe->device_rate_hz, device);
   }
   g_free(device);

   return description;
}
