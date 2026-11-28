/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared endpoint resolution for the subprocess and legacy Hamlib backends. */
#ifndef RRSERVER_HAMLIB_ENDPOINT_H
#define RRSERVER_HAMLIB_ENDPOINT_H

#include <rrserver/backend.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rig_pathname token is host:port for network models 2 (rigctld)
 * and 4 (FLRig). A separate hamlib.port overrides the embedded port.
 * Serial Hamlib models continue to use hamlib.device unchanged. */
static inline char *rr_hamlib_endpoint(const rr_backend_t *backend, int model) {
   char *device = rr_backend_config_get_exp(backend, "hamlib.device");
   const char *fallback = model == 4 ? "127.0.0.1:12345" : "127.0.0.1:4532";
   if (!device || !*device) {
      free(device);
      device = strdup(fallback);
   }
   if (!device) {
      return NULL;
   }

   const char *port_value = rr_backend_config_get(backend, "hamlib.port");
   if (!port_value || !*port_value) {
      return device;
   }
   if (model != 2 && model != 4) {
      rr_backend_log((rr_backend_t *)backend, LOG_WARN, "backend.hamlib",
         "%s: hamlib.port is only valid for network model 2 (rigctld) or 4 (FLRig); model=%d",
         rr_backend_instance_alias(backend), model);
      free(device);
      return NULL;
   }
   errno = 0;
   char *end = NULL;
   long port = strtol(port_value, &end, 10);
   if (errno || end == port_value || *end || port < 1 || port > 65535) {
      rr_backend_log((rr_backend_t *)backend, LOG_CRIT, "backend.hamlib",
         "%s: invalid hamlib.port '%s' (expected TCP port 1..65535)",
         rr_backend_instance_alias(backend), port_value);
      free(device);
      return NULL;
   }

   size_t host_length = strlen(device);
   if (device[0] == '[') {
      char *close = strchr(device, ']');
      if (!close || (close[1] && close[1] != ':')) {
         free(device);
         return NULL;
      }
      host_length = (size_t)(close - device + 1);
   } else {
      char *colon = strrchr(device, ':');
      /* An unbracketed IPv6 address must not be mistaken for host:port. */
      if (colon && strchr(device, ':') == colon) {
         host_length = (size_t)(colon - device);
      }
   }
   if (!host_length) {
      free(device);
      return NULL;
   }
   size_t needed = host_length + 1 + 5 + 1;
   char *resolved = malloc(needed);
   if (resolved) {
      snprintf(resolved, needed, "%.*s:%ld", (int)host_length, device, port);
   }
   free(device);
   return resolved;
}
#endif
