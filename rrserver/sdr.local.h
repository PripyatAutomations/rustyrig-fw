// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_SDR_LOCAL_H
#define RRSERVER_SDR_LOCAL_H
#include <stdbool.h>
#include <stdint.h>
struct rr_server_sdr_config {
   char name[32], serial[128], rig_alias[64], mode[8];
   uint32_t center_hz, tune_hz;
   int ppm, gain_tenths;
};
typedef bool (*rrserver_sdr_visit_fn)(const struct rr_server_sdr_config *config,
   bool online, bool connected, void *user);
/* All lifecycle operations run on rrserver's main/admin event loop. */
bool rrserver_sdr_local_init(void);
void rrserver_sdr_local_poll(void);
void rrserver_sdr_local_fini(void);
bool rrserver_sdr_local_configure(const struct rr_server_sdr_config *config,
   char *error, unsigned error_length);
void rrserver_sdr_local_foreach(rrserver_sdr_visit_fn visit,void *user);
/* Permanently (or for this process in RAM mode) remove the worker config. */
bool rrserver_sdr_local_remove(const char *name);
#endif
