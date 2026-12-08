//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
/* Immutable, fixed-size VFO snapshot for frontend-domain event delivery. */
#ifndef RRCLIENT_VFO_SNAPSHOT_H
#define RRCLIENT_VFO_SNAPSHOT_H
#include <stdbool.h>
#include <stdint.h>
typedef struct {
   char vfo[4];
   char mode[32];
   char room[128];
   char server[1024];
   long freq;
   int width;
   int power;
   bool ptt;
   bool has_mode;
   bool available;
} rrclient_vfo_snapshot_t;
#define RRCLIENT_VFO_SNAPSHOT_EVENT "client.ui.vfo.snapshot"
typedef struct {
   char profile[512], room[128], grid[32], mode[32], holder[128];
   char recording_user[128], recording_sources[2048];
   char vfo;
   bool online, transmitting;
   long frequency, width;
   double watts;
} rrclient_locator_snapshot_t;
#define RRCLIENT_LOCATOR_REQUEST_EVENT "client.ui.locator.request"
#define RRCLIENT_LOCATOR_SNAPSHOT_EVENT "client.ui.locator.snapshot"

/* Instance-bound VFO controls. The core enumerates joined, controllable
 * resources across every connection; the frontend never borrows a core
 * dictionary or connection pointer. UUID guards against room name reuse. */
#define RRCLIENT_VFO_PANELS_REQUEST "client.ui.vfo-panels.request"
#define RRCLIENT_VFO_PANELS_SNAPSHOT "client.ui.vfo-panels.snapshot"
#define RRCLIENT_VFO_PANEL_CONTROL "client.ui.vfo-panel.control"
#define RRCLIENT_VFO_PANEL_TARGET_MAX 128
typedef struct {
   char profile[512], room[128], uuid[37];
   char vfo;
} rrclient_vfo_panel_target_t;
typedef struct {
   rrclient_vfo_panel_target_t target;
   uint64_t frequency;
   char mode[32];
   int width, power;
   bool active, tunable, tx_control, transmitting, sdr, local;
} rrclient_vfo_panel_state_t;
typedef enum {
   RR_VFO_PANEL_FREQUENCY = 1, RR_VFO_PANEL_MODE, RR_VFO_PANEL_WIDTH,
   RR_VFO_PANEL_POWER
} rrclient_vfo_panel_action_t;
typedef struct {
   rrclient_vfo_panel_target_t target;
   rrclient_vfo_panel_action_t action;
   uint64_t number;
   char value[32];
} rrclient_vfo_panel_control_t;
#endif
