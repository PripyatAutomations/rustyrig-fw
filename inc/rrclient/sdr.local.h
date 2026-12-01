// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_SDR_LOCAL_H
#define RRCLIENT_SDR_LOCAL_H
#include <stdbool.h>
#include <stdint.h>
/* Local RX never connects to rrbridge or rrserver. One USB owner; each
 * connected slicer is an independent named client PCM graph source. */
bool rrclient_sdr_local_open(const char *serial,uint32_t center_hz,
                             uint32_t tune_hz,const char *mode);
void rrclient_sdr_local_stop(void);
bool rrclient_sdr_local_running(void);
const char *rrclient_sdr_local_serial(void);
const char *rrclient_sdr_local_source(void);
bool rrclient_sdr_local_cli(int argc,char **args);
#endif
