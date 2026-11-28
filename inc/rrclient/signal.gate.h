/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef RRCLIENT_SIGNAL_GATE_H
#define RRCLIENT_SIGNAL_GATE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Transport-neutral pin contract. ANY is resolved by a patch, never a
 * payload type. PTT/COS are semantic roles of Boolean signals. */
typedef enum {
   RR_SIGNAL_ANY=0, RR_SIGNAL_BOOL, RR_SIGNAL_NUMBER, RR_SIGNAL_PCM,
   RR_SIGNAL_SERIAL, RR_SIGNAL_SPECTRUM, RR_SIGNAL_STRING
} rr_signal_type_t;
typedef enum {
   RR_SIGNAL_ROLE_GENERIC=0, RR_SIGNAL_ROLE_PTT, RR_SIGNAL_ROLE_COS
} rr_signal_role_t;
typedef struct {
   rr_signal_type_t type;
   rr_signal_role_t role;
} rr_signal_pin_t;
typedef struct {
   rr_signal_pin_t pin;
   bool valid;
   const void *data;
   size_t bytes;
} rr_signal_value_t;

/* No implicit reinterpretation of a payload as another signal type. */
static inline bool rr_signal_pin_compatible(rr_signal_pin_t from,rr_signal_pin_t to) {
   if (from.type>RR_SIGNAL_STRING || to.type>RR_SIGNAL_STRING ||
       from.role>RR_SIGNAL_ROLE_COS || to.role>RR_SIGNAL_ROLE_COS) { return false; }
   if ((from.role!=RR_SIGNAL_ROLE_GENERIC && from.type!=RR_SIGNAL_BOOL && from.type!=RR_SIGNAL_ANY) ||
       (to.role!=RR_SIGNAL_ROLE_GENERIC && to.type!=RR_SIGNAL_BOOL && to.type!=RR_SIGNAL_ANY)) { return false; }
   return (from.type==RR_SIGNAL_ANY || to.type==RR_SIGNAL_ANY || from.type==to.type) &&
      (from.role==RR_SIGNAL_ROLE_GENERIC || to.role==RR_SIGNAL_ROLE_GENERIC || from.role==to.role);
}

/* A gate forwards a borrowed payload unchanged. Closed means absent,
 * not a fabricated numeric value or a buffered packet. Consumers choose
 * silence/invalid/deassertion as appropriate for their type. */
static inline rr_signal_value_t rr_signal_gate(rr_signal_value_t input,bool enable_valid,bool enable) {
   if (!enable_valid || !enable || !input.valid || input.pin.type==RR_SIGNAL_ANY ||
       input.pin.type>RR_SIGNAL_STRING || !input.data || !input.bytes) {
      input.valid=false;
      input.data=NULL;
      input.bytes=0;
   }
   return input;
}
#endif
