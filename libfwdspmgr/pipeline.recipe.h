// SPDX-License-Identifier: GPL-2.0-only
#ifndef RUSTYRIG_PIPELINE_RECIPE_H
#define RUSTYRIG_PIPELINE_RECIPE_H
/* Host-neutral pipeline description. No GTK, registry or running GStreamer objects: usable by client and server supervisors alike. */
#include <stdbool.h>
#include <stdint.h>
typedef enum {
   RR_PIPELINE_CAPTURE_MONO,
   RR_PIPELINE_PLAYBACK_STEREO,
   RR_PIPELINE_CAPTURE_STEREO,       /* Native 44.1/48 kHz RX PCM into HQ mixer */
   RR_PIPELINE_PLAYBACK_MULTICHANNEL /* Native 4/6/8-channel physical output */
} rr_pipeline_endpoint_t;
typedef enum {
   RR_PIPELINE_BACKEND_PULSE = 0,
   RR_PIPELINE_BACKEND_ALSA = 1,
   RR_PIPELINE_BACKEND_COREAUDIO = 2 /* GStreamer osxaudio on macOS */
} rr_pipeline_backend_t;
typedef struct {
   rr_pipeline_endpoint_t endpoint;
   unsigned device_rate_hz;       /* capture-side device hint, playback rate */
   unsigned pcm_rate_hz;          /* Capture mono=16k; stereo capture/playback=device rate */
   unsigned channels;             /* Multichannel playback: 4, 6 or 8; ignored otherwise */
   const char *device;            /* Backend-specific device; NULL = default */
   rr_pipeline_backend_t backend; /* Zero-initialized recipes use Pulse */
} rr_pipeline_recipe_t;
/* Return newly allocated launch string (g_free), or NULL on invalid recipe. The generated pipeline is launched exclusively in a fwdsp subprocess. */
char *rr_pipeline_recipe_compile(const rr_pipeline_recipe_t *recipe);
#endif
