// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_SDR_LOCAL_H
#define RRSERVER_SDR_LOCAL_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
struct rr_server_sdr_config {
   char name[32], serial[128], rig_alias[64], mode[8];
   uint32_t center_hz, tune_hz;
   int ppm, gain_tenths;
};
typedef bool (*rrserver_sdr_visit_fn)(const struct rr_server_sdr_config *config, bool online, bool connected, void *user);
/* Authoritative local USB inventory. The same bounded, read-only snapshot
 * feeds signed site catalog entries and Srv Routing's Add chooser. */
typedef struct {
   char serial[128], manufacturer[256], product[256];
   unsigned index;
} rrserver_sdr_device_t;
typedef bool (*rrserver_sdr_device_visit_fn)(const rrserver_sdr_device_t *device, void *user);
bool rrserver_sdr_local_devices_foreach(rrserver_sdr_device_visit_fn visit, void *user, char *error, unsigned error_length);
/* Force a fresh read-only rrsdr --list and update the shared catalog cache. */
bool rrserver_sdr_local_devices_rescan(char *error, unsigned error_length);

/* All lifecycle operations run on rrserver's main/admin event loop. */
bool rrserver_sdr_local_init(void);
void rrserver_sdr_local_poll(void);
void rrserver_sdr_local_fini(void);
bool rrserver_sdr_local_configure(const struct rr_server_sdr_config *config, char *error, unsigned error_length);
/* Allocate a fresh, non-disruptive slice for a discovered USB serial. Reuse
 * the physical owner's hardware center and return its dedicated media room. */
bool rrserver_sdr_local_request_slice(const char *serial, uint32_t frequency, const char *mode, char *slice, unsigned slice_size, char *error,
                                      unsigned error_length);
/* Live frequency/mode update. The USB center never changes and no other
 * slice or RX media UUID is affected. Changes are acknowledged by rrsdr. */
bool rrserver_sdr_local_slice_state(const char *name, struct rr_server_sdr_config *out);
bool rrserver_sdr_local_tune(const char *name, uint32_t frequency, const char *mode, char *error, unsigned error_length);
void rrserver_sdr_local_foreach(rrserver_sdr_visit_fn visit, void *user);
/* Return one joined slice room authorized to view the physical SDR's
 * shared waterfall; same hardware resource across all virtual slices. */
bool rrserver_sdr_local_waterfall_room(const char *waterfall_name, const char *joined_rooms, char *room, size_t capacity);

/* Permanently (or for this process in RAM mode) remove the worker config. */
bool rrserver_sdr_local_remove(const char *name);
#endif
