// rrserver/serial.h: Support for serial channels
//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRSERVER_SERIAL_H
#define RRSERVER_SERIAL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct rr_server_rig;
struct rrconn;
extern void rrserver_serial_init(void);
extern void rrserver_serial_fini(void);
extern bool rrserver_serial_poll(void);
extern void rrserver_serial_client_exports(const struct rrconn *client, char *out, size_t size);
extern bool rrserver_serial_rx_demand(const struct rr_server_rig *radio);
extern void rrserver_serial_rx_pcm(struct rr_server_rig *radio, const void *samples, size_t len);
/* Native HQ PCM path for explicitly configured 44.1/48k modem workers.
 * never derived from the legacy 16k radio/modem bus. No PTT authority. */
extern void rrserver_serial_rx_pcm_hq(struct rr_server_rig *radio,
   const void *samples,size_t len,unsigned sample_rate_hz);

/* Existing modem worker's fd4/fd5 are ordinary PCM audio endpoints.
 * These adapters expose worker identity independently of its serial-data
 * tunnel. No modem PCM input/output grants PTT or CAT privileges.
 * The visitor is called on the server event thread. */
typedef bool (*rrserver_modem_pcm_visitor_t)(const char *name,
   const char *rig_alias,bool online,bool has_pcm_output,void *userdata);
unsigned rrserver_serial_modem_hq_rate(const char *name);
bool rrserver_serial_modem_is_aprs(const char *name);
void rrserver_serial_modem_pcm_foreach(rrserver_modem_pcm_visitor_t visit,
                                       void *userdata);
bool rrserver_serial_modem_pcm_input(const char *name,
                                     const void *samples,size_t len);
/* Worker fd5 is a generic 16-kHz S16LE PCM producer. The event loop
 * drains it even if no graph consumer is registered, preventing stale
 * samples from unexpectedly replaying when a connection is added.
 * A callback must never implicitly key a transmitter. */
typedef void (*rrserver_modem_pcm_output_fn)(const char *name,
   const char *rig_alias,const void *pcm,size_t bytes,void *userdata);
void rrserver_serial_modem_pcm_set_output(rrserver_modem_pcm_output_fn callback,
                                          void *userdata);
#endif
