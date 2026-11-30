// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_AUDIO_PULSE_PROFILES_H
#define RRCLIENT_AUDIO_PULSE_PROFILES_H
#include <stdbool.h>
/* Called before opening physical audio fwdsp devices or, after all workers
 * are stopped, on an explicit Apply. Does not start a Pulse daemon.
 * Missing/unavailable profiles are reported and never silently substituted. */
bool rr_audio_pulse_restore_profiles(
   const char *(*get_setting)(const char *key),
   unsigned *changed,unsigned *failed);
#endif
