// SPDX-License-Identifier: GPL-2.0-only
#include <libfwdspmgr/pipeline.recipe.h>
#include <glib.h>
#include <string.h>
#ifdef __linux__
#include <unistd.h>
#endif
/* GStreamer fallback streams should identify their owning DSP endpoint in
 * Pulse/PipeWire monitors just like the RustyAxe native streams. */
static gboolean recipe_server_process(void) {
#ifdef __linux__
   char binary[256];
   ssize_t size = readlink("/proc/self/exe", binary, sizeof(binary) - 1);
   if (size > 0) {
      binary[size] = 0;
      const char *base = strrchr(binary, '/');
      base = base ? base + 1 : binary;
      if (!strcmp(base, "rrserver")) {
         return TRUE;
      }
      if (!strcmp(base, "rrclient")) {
         return FALSE;
      }
   }
#endif
   const char *name = g_get_prgname();
   return name && strstr(name, "rrserver") != NULL;
}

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

   for (const char *p = device; *p; p++) {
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
   if (!recipe ||
       (recipe->backend != RR_PIPELINE_BACKEND_PULSE && recipe->backend != RR_PIPELINE_BACKEND_ALSA && recipe->backend != RR_PIPELINE_BACKEND_COREAUDIO) ||
       (recipe->device_rate_hz != 44100 && recipe->device_rate_hz != 48000)) {
      return NULL;
   }
   const bool capture_mono = recipe->endpoint == RR_PIPELINE_CAPTURE_MONO;
   const bool capture_hq = recipe->endpoint == RR_PIPELINE_CAPTURE_STEREO;
   const bool capture = capture_mono || capture_hq;

   const bool multichannel = recipe->endpoint == RR_PIPELINE_PLAYBACK_MULTICHANNEL;
   if (!capture && recipe->endpoint != RR_PIPELINE_PLAYBACK_STEREO && !multichannel) {
      return NULL;
   }
   if (multichannel && recipe->channels != 4 && recipe->channels != 6 && recipe->channels != 8) {
      return NULL;
   }

   if (recipe->pcm_rate_hz != (capture_mono ? 16000u : recipe->device_rate_hz)) {
      return NULL;
   }
   const bool coreaudio = recipe->backend == RR_PIPELINE_BACKEND_COREAUDIO;
   /* osxaudio's device property is an integer AudioDeviceID; zero means
    * the default. Never pass Pulse/ALSA device names to CoreAudio. */
   if (coreaudio && recipe->device && *recipe->device && strcmp(recipe->device, "default")) {
      size_t len = strlen(recipe->device);
      if (len > 10) {
         return NULL;
      }
      for (const char *p = recipe->device; *p; p++) {
         if (*p < '0' || *p > '9') {
            return NULL;
         }
      }
      if (g_ascii_strtoull(recipe->device, NULL, 10) > G_MAXINT) {
         return NULL;
      }
   }
   char *device =
      coreaudio ? ((!recipe->device || !*recipe->device || !strcmp(recipe->device, "default")) ? g_strdup("") : g_strdup_printf("device=%s", recipe->device))
                : device_argument(recipe->device);

   if (!device) {
      return NULL;
   }
   char *description;
   const bool alsa = recipe->backend == RR_PIPELINE_BACKEND_ALSA;
   const char *source = coreaudio ? "osxaudiosrc" : alsa ? "alsasrc" : "pulsesrc";
   const char *sink = coreaudio ? "osxaudiosink" : alsa ? "alsasink" : "pulsesink";
   const gboolean server = recipe_server_process();
   const char *source_properties = (alsa || coreaudio) ? "do-timestamp=true"
                                   : server            ? "client-name=rrserver-dsp0 do-timestamp=true"
                                                       : "client-name=rrclient-dsp0 do-timestamp=true";
   const char *sink_properties = (alsa || coreaudio) ? "sync=false" : server ? "client-name=rrserver-dsp0 sync=false" : "client-name=rrclient-dsp0 sync=false";

   if (capture) {
      /* This is the same PulseAudio/PipeWire-Pulse block for either host.
       * HQ capture delivers native stereo PCM; the core 16 kHz RX bus
       * performs the ONE required rate conversion downstream. */
      description = g_strdup_printf("%s %s name=processor-mic %s ! "
                                    "audioconvert ! capsfilter name=processor-device-caps caps=audio/x-raw ! "
                                    "audioresample ! audio/x-raw,format=S16LE,rate=%u,channels=%u,layout=interleaved ! "
                                    "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
                                    "appsink name=processor-sink emit-signals=false sync=false max-buffers=5 drop=true",
                                    source, device, source_properties, recipe->pcm_rate_hz, capture_hq ? 2u : 1u);
   } else if (multichannel) {
      /* Canonical GStreamer channel positions, pinned on BOTH sides of the
       * converter: FL FR RL RR (4), FL FR FC LFE RL RR (6), and
       * FL FR FC LFE RL RR SL SR (8). Do not fold independent sources
       * into stereo before they reach the physical sound card. */
      const char *mask = recipe->channels == 4 ? "0x33" : recipe->channels == 6 ? "0x3f" : "0xff";
      description = g_strdup_printf("appsrc name=processor-src is-live=true format=time do-timestamp=true "
                                    "caps=audio/x-raw,format=S16LE,rate=%u,channels=%u,channel-mask=(bitmask)%s,layout=interleaved ! "
                                    "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
                                    "volume name=processor-vol ! audioconvert ! audioresample ! "
                                    "capsfilter name=processor-device-caps caps=audio/x-raw,rate=%u,channels=%u,channel-mask=(bitmask)%s ! "
                                    "%s %s name=processor-speaker %s",
                                    recipe->pcm_rate_hz, recipe->channels, mask, recipe->device_rate_hz, recipe->channels, mask, sink, device, sink_properties);
   } else {
      description = g_strdup_printf("appsrc name=processor-src is-live=true format=time do-timestamp=true "
                                    "caps=audio/x-raw,format=S16LE,rate=%u,channels=2,layout=interleaved ! "
                                    "queue max-size-buffers=8 max-size-time=100000000 leaky=downstream ! "
                                    "volume name=processor-vol ! audioconvert ! audioresample ! "
                                    "capsfilter name=processor-device-caps caps=audio/x-raw,rate=%u ! "
                                    "%s %s name=processor-speaker %s",
                                    recipe->pcm_rate_hz, recipe->device_rate_hz, sink, device, sink_properties);
   }
   g_free(device);

   return description;
}
