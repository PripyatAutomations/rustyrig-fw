// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_HARDWARE_WATCH_H
#define RRSERVER_HARDWARE_WATCH_H
#include <stdbool.h>
/* Only rrserver's event-loop thread calls these functions. USB uevents and
 * PulseAudio/PipeWire subscriptions never perform radio control or PTT. */
typedef struct {
   char kind[24], name[256], description[256], state[32];
   char backend[16], direction[16], uri[288];
} rrserver_audio_hardware_t;
typedef void (*rrserver_audio_hardware_visit_fn)(const rrserver_audio_hardware_t *device, void *user);
/* A tab-scoped client subscription; false on tab close/disconnect. */
void rrserver_hardware_audio_subscribe(void *client, bool enabled);
void rrserver_hardware_watch_init(void);
void rrserver_hardware_watch_poll(void);
void rrserver_hardware_watch_fini(void);
/* Trigger a nonblocking host audio scan and notify clients on completion,
 * even if the device names are unchanged. Runs on the server loop thread. */
/* Re-probe optional installed provider modules on an explicit inventory request.
 * Does not override [modules] noload. Safe on the server control loop. */
bool rrserver_hardware_audio_load_backends(void);
bool rrserver_hardware_audio_refresh(void);
void rrserver_hardware_audio_foreach(rrserver_audio_hardware_visit_fn visit, void *user);
#endif
