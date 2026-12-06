// SPDX-License-Identifier: GPL-2.0-only
#ifndef RUSTYRIG_AUDIO_DEVICE_URI_H
#define RUSTYRIG_AUDIO_DEVICE_URI_H
/* Host-audio identifiers are opaque to the routing graph. A scheme chooses
 * the RustyAxe backend; the remainder is handed unchanged to ALSA or Pulse.
 * Legacy alsa:<name>, pulse:<name>, and bare Pulse names are accepted. */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
static inline const char *rr_audio_device_uri_backend(const char *id, const char **device) {
   if (!id) {
      id = "";
   }
   const char *backend = "pulse";
   if (!strncmp(id, "alsa://", 7)) {
      backend = "alsa";
      id += 7;
   } else if (!strncmp(id, "pulse://", 8)) {
      id += 8;
   } else if (!strncmp(id, "alsa:", 5)) {
      backend = "alsa";
      id += 5;
   } else if (!strncmp(id, "pulse:", 6)) {
      id += 6;
   }
   if (device) {
      *device = (!*id || !strcmp(id, "default")) ? NULL : id;
   }
   return backend;
}
static inline bool rr_audio_device_uri_normalize(const char *input, char *dst, size_t capacity) {
   if (!input || !dst || !capacity) {
      return false;
   }
   if (!strcmp(input, "none") || !strcmp(input, "")) {
      if (capacity < 5) {
         return false;
      }
      strcpy(dst, "none");
      return true;
   }
   const char *name = NULL;
   const char *backend = rr_audio_device_uri_backend(input, &name);
   /* Unrecognized URI schemes, control characters and empty explicit
    * names are not valid sound device selectors. */
   if (strstr(input, "://") && strncmp(input, "alsa://", 7) && strncmp(input, "pulse://", 8)) {
      return false;
   }
   if ((!strncmp(input, "alsa://", 7) || !strncmp(input, "pulse://", 8) || !strncmp(input, "alsa:", 5) || !strncmp(input, "pulse:", 6)) &&
       (!name && !strstr(input, "default"))) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)input; *p; p++) {
      if (*p < 32 || *p == 127) {
         return false;
      }
   }
   int n = snprintf(dst, capacity, "%s:%s", backend, name ? name : "default");
   return n > 0 && (size_t)n < capacity;
}
#endif
