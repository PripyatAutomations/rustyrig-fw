// SPDX-License-Identifier: GPL-2.0-only
#ifndef RR_GTK_PROFILE_H
#define RR_GTK_PROFILE_H
#include <glib.h>
void rr_gtk_profile_start(void);
void rr_gtk_profile_stop(void);
gboolean rr_gtk_profile_enabled(void);
void rr_gtk_profile_slow(const char *name, gint64 started_us);
void rr_gtk_profile_metric(const char *name, const char *message);
/* GTK owner thread only. Independent watchdog reports the active handler. */
void rr_gtk_profile_event_begin(const char *event, unsigned subscriber_id);
void rr_gtk_profile_event_end(void);
#endif
