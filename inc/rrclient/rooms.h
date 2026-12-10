//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_ROOMS_H
#define RRCLIENT_ROOMS_H

#include <stdbool.h>
#include <stdint.h>

bool rrclient_room_join(const char *room);
bool rrclient_room_request_join(const char *room);
/* Request a room on its owning connected server, without switching tabs. */
bool rrclient_room_request_join_on_server(const char *profile, const char *room);
/* Send a real PART on the owning connection (not just local state removal). */
bool rrclient_room_request_part_on_server(const char *profile, const char *room);
bool rrclient_room_part(const char *room);
bool rrclient_room_offline(const char *room);
void rrclient_room_set_offline(const char *room, bool offline);
bool rrclient_chat_input_blocked(const char *text);
bool rrclient_room_is_joined(const char *room);
/* Query membership on a specific connected server, not the active tab. */
bool rrclient_room_is_joined_on_server(const char *profile, const char *room);
void rrclient_rooms_clear(void);
void rrclient_rooms_disconnect(void);
void rrclient_rooms_rejoin_available(void);
const char *rrclient_room_iter(unsigned int index);
void rrclient_rooms_set_available(const char *rooms);
void rrclient_room_available_remove(const char *room);
const char *rrclient_room_available_iter(unsigned int index);
const char *rrclient_current_room(void);
bool rrclient_room_set_vfos(const char *room, const char *vfos);
bool rrclient_room_set_vfo_mask(const char *room, unsigned long mask);
const char *rrclient_room_vfos(const char *room);
bool rrclient_room_set_topic(const char *room, const char *topic);
const char *rrclient_room_topic(const char *room);

extern void rrclient_room_set_control_flags(const char *room, bool tx, bool rx);
extern bool rrclient_room_tx_control(const char *room);
extern bool rrclient_room_rx_tunable(const char *room);
extern void rrclient_room_set_rx_tuning_mask(const char *room, uint32_t mask);
extern uint32_t rrclient_room_rx_tuning_mask(const char *room);
extern uint32_t rrclient_room_vfo_mask(const char *room);
void rrclient_room_set_has_vfos(const char *room, bool enabled);
bool rrclient_room_has_vfos(const char *room);
extern char rrclient_room_active_vfo(const char *room);
extern void rrclient_room_set_active_vfo(const char *room, char vfo);
#endif
