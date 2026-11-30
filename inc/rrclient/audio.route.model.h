// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_AUDIO_ROUTE_MODEL_H
#define RRCLIENT_AUDIO_ROUTE_MODEL_H
#include <stdbool.h>
#include <stddef.h>

/* Pure routing snapshot representation. Consumer retains ownership of state. */
typedef struct {
   bool remote_rx,serial_rx;
   unsigned remote_gain_percent,serial_gain_percent;
} rr_audio_route_state_t;
typedef enum {
   RR_AUDIO_ROUTE_PORT_PCM,RR_AUDIO_ROUTE_PORT_NUMBER,RR_AUDIO_ROUTE_PORT_BOOLEAN
} rr_audio_route_signal_t;
typedef struct {
   const char *block_id,*kind,*pin_id,*unit;
   rr_audio_route_signal_t signal;
   bool output;
   unsigned multiplicity,rate_hz;
   bool has_range;
   double minimum,maximum,current;
   bool current_valid;
} rr_audio_route_port_descriptor_t;
const char *rr_audio_route_default(void);
bool rr_audio_route_parse(const char *text,rr_audio_route_state_t *out,
                          char *error,size_t error_size);
unsigned rr_audio_route_port_count(void);
bool rr_audio_route_port_at(unsigned index,const rr_audio_route_state_t *state,
                            rr_audio_route_port_descriptor_t *out);
const void *rr_audio_route_pcm_gain(const void *pcm,size_t bytes,
                                    unsigned gain_percent);
#endif
