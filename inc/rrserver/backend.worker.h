//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
// Per-instance hardware I/O workers; all completion callbacks run on the server thread.
#ifndef RRSERVER_BACKEND_WORKER_H
#define RRSERVER_BACKEND_WORKER_H
#include <rrserver/backend.h>
#include <rrserver/rig.properties.h>

typedef enum {
   RR_BACKEND_POLL,
   RR_BACKEND_SELECT,
   RR_BACKEND_FREQ,
   RR_BACKEND_MODE,
   RR_BACKEND_WIDTH,
   RR_BACKEND_POWER,
   RR_BACKEND_PTT,
   RR_BACKEND_SPLIT,
   RR_BACKEND_SWAP,
   RR_BACKEND_BRIGHTNESS,
   RR_BACKEND_SPEAKER_VOLUME,
   RR_BACKEND_RIG_CONTROL,
   RR_BACKEND_MENU_READ,
   RR_BACKEND_MENU_WRITE
} rr_backend_operation_t;
typedef void (*rr_backend_completion_fn)(rr_backend_t *, rr_server_vfo_t *, bool failed, void *);
typedef void (*rr_backend_observation_fn)(rr_backend_t *, rr_server_vfo_t *, rr_vfo_data_t *);

bool rr_backend_worker_start(rr_backend_t *, rr_backend_observation_fn);
void rr_backend_worker_stop(rr_backend_t *);
void rr_backend_worker_drain(rr_backend_t *);
bool rr_backend_worker_busy(rr_backend_t *);
bool rr_backend_worker_yield(rr_backend_t *);
bool rr_backend_worker_submit(rr_backend_t *, rr_server_vfo_t *, rr_backend_operation_t, dict_value_t, rr_backend_completion_fn, void *);
rr_property_update_t rr_backend_property_observe(rr_backend_t *, rr_server_vfo_t *, const char *, val_type_t, const dict_value_t *);
rr_property_update_t rr_backend_property_unavailable(rr_backend_t *, rr_server_vfo_t *, const char *);
bool rr_backend_worker_shutdown(rr_backend_t *, int code);
/* Backend associated with the current worker thread, NULL elsewhere. */
rr_backend_t *rr_backend_worker_current(void);
/* CLOCK_MONOTONIC ms when the currently executing command was queued;
 * -1 outside a backend job. Used to invalidate commands predating recovery.
 */
long long rr_backend_worker_job_queued_ms(void);
void rr_backend_log(rr_backend_t *, logpriority_t, const char *, const char *, ...) __attribute__((format(printf, 4, 5)));
#endif
