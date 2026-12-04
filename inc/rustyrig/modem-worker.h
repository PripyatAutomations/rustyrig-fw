// SPDX-License-Identifier: GPL-2.0-only
#ifndef RUSTYRIG_MODEM_WORKER_H
#define RUSTYRIG_MODEM_WORKER_H

/* Public process boundary for separately packaged RustyRig modem workers.
 * This describes the ABI; it does not grant any worker transmit privileges.
 * Other RustyRig internals (inc/rrclient, inc/rrserver) are private APIs.
 */
#define RR_MODEM_WORKER_ABI_MAJOR 1
#define RR_MODEM_WORKER_ABI_MINOR 0

/* POSIX descriptors inherited by the worker from rrclient/rrserver. */
#define RR_MODEM_FD_COMMAND 0 /* optional input commands; RX workers ignore */
#define RR_MODEM_FD_EVENTS 1  /* newline-delimited decode output */
#define RR_MODEM_FD_CONTROL 3 /* optional worker status, implementation-specific */
#define RR_MODEM_FD_PCM_RX 4  /* mono signed PCM16 little-endian */
#define RR_MODEM_FD_PCM_TX 5  /* optional TX PCM, ONLY with explicit host grant */

/* Per-event line should fit in the normal host IPC/event budget.
 * Only decoder output to FD_EVENTS is supported for RX-only workers.
 */
#define RR_MODEM_WORKER_EVENT_MAX 512u

/* External workers must not assume this header authorizes FD_PCM_TX or PTT.
 * Host permission checks and mode allowlists remain independent of worker
 * implementation and worker packaging.
 *
 * RX workers typically accept a mode plus an audio center/rate on argv,
 * and publish one bounded JSON object per line:
 * {"type":"example.decode","mode":"EXAMPLE","text":"CQ"}
 * The exact arguments and event payload are mode-specific.
 *
 * A build/package may choose to ship GPLv3 workers as separate processes;
 * this GPLv2 header does not imply license compatibility for linking code.
 */
#endif
