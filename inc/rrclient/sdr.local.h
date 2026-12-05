// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_SDR_LOCAL_H
#define RRCLIENT_SDR_LOCAL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* Local RX never connects to rrbridge or rrserver. One USB owner; each
 * connected slicer is an independent named client PCM graph source. */
/* One hardware-owner process, independently connected demodulation slices. */
bool rrclient_sdr_local_start(const char *serial,uint32_t center_hz);
bool rrclient_sdr_local_slice_add(const char *name,uint32_t tune_hz,
                                   const char *mode);
bool rrclient_sdr_local_slice_remove(const char *name);
/* VFO state of a live local DDC slice, including its fixed hardware center.
 * Mode is copied into the provided eight-byte buffer. */
bool rrclient_sdr_local_slice_state(const char *name,uint32_t *center_hz,
   uint32_t *tune_hz,char mode[8]);
/* Feed a validated VFO Hz control value to an independent live DDC slice. */
bool rrclient_sdr_local_slice_tune(const char *name,uint32_t tune_hz,
                                   const char *mode);
bool rrclient_sdr_local_open(const char *serial,uint32_t center_hz,
                             uint32_t tune_hz,const char *mode);
void rrclient_sdr_local_stop(void);
bool rrclient_sdr_local_running(void);
/* Any local rrserver process owns USB SDRs, regardless of client connection. */
bool rrclient_sdr_local_server_running(void);
/* Return a connected local rrprotocol profile for the Cluster SDRs UI. */
const char *rrclient_sdr_local_server_profile(void);
/* One RF stream per physical USB receiver, independent of all local slices. */
#define RRCLIENT_LOCAL_SDR_RF_ROW "client.local-sdr.rf.row"
#define RRCLIENT_LOCAL_SDR_RF_CHANGED "client.local-sdr.rf.changed"
void rrclient_sdr_local_waterfall_enable(bool enable);
const char *rrclient_sdr_local_serial(void);
const char *rrclient_sdr_local_source(void);
/* Enumerate active standalone USB slice PCM sources for the patchbay. */
size_t rrclient_sdr_local_slices(char (*sources)[64],size_t capacity);
bool rrclient_sdr_local_cli(int argc,char **args);
#endif
