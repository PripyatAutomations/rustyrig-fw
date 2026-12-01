// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSDR_GRAPH_H
#define RRSDR_GRAPH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RRSDR_GRAPH_MAX_SLICES 16u
/* I/Q is complex unsigned 8-bit hardware-rate data, not PCM audio.
 * Control-plane links reference one hardware clock and many demodulators.
 * Rendering clients and headless servers share the same port contract. */
typedef enum {
   RRSDR_GRAPH_IQ_U8,
   RRSDR_GRAPH_PCM_S16LE,
   RRSDR_GRAPH_VFO_HZ
} rrsdr_graph_signal_t;
typedef struct {
   rrsdr_graph_signal_t signal;
   uint32_t rate_hz;
   bool output;
} rrsdr_graph_port_t;
typedef struct {
   uint32_t center_hz;
   uint32_t sample_rate_hz;
   bool connected[RRSDR_GRAPH_MAX_SLICES];
   bool vfo_connected[RRSDR_GRAPH_MAX_SLICES];
   uint32_t frequency_hz[RRSDR_GRAPH_MAX_SLICES];
} rrsdr_iq_graph_t;
void rrsdr_iq_graph_init(rrsdr_iq_graph_t *graph,uint32_t center,
                         uint32_t sample_rate);
bool rrsdr_iq_graph_link(rrsdr_iq_graph_t *graph,unsigned slicer,
                         bool connected);
bool rrsdr_iq_graph_connected(const rrsdr_iq_graph_t *graph,unsigned slicer);
/* A VFO source may drive one or more slicers. It changes their DDC
 * frequency, never the shared hardware center or any PTT state. */
bool rrsdr_iq_graph_vfo_link(rrsdr_iq_graph_t *graph,unsigned slicer,
                              bool connected);
bool rrsdr_iq_graph_vfo_set(rrsdr_iq_graph_t *graph,unsigned slicer,
                             uint32_t frequency_hz);
rrsdr_graph_port_t rrsdr_iq_graph_vfo_source(void);
rrsdr_graph_port_t rrsdr_iq_graph_slice_vfo_input(void);
bool rrsdr_iq_graph_tune_valid(const rrsdr_iq_graph_t *graph,
                               uint32_t frequency_hz);
/* Each node's wiring is always IQ/U8/source -> IQ/U8/input,
 * followed by an independent PCM/S16LE/16 kHz output. */
rrsdr_graph_port_t rrsdr_iq_graph_source_port(const rrsdr_iq_graph_t *graph);
rrsdr_graph_port_t rrsdr_iq_graph_slice_input(const rrsdr_iq_graph_t *graph);
rrsdr_graph_port_t rrsdr_iq_graph_slice_output(void);
#endif
