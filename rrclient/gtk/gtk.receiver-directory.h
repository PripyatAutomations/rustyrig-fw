// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#ifndef RRCLIENT_GTK_RECEIVER_DIRECTORY_H
#define RRCLIENT_GTK_RECEIVER_DIRECTORY_H
void gtk_receiver_directory_init(void);
void gtk_receiver_directory_shutdown(void);
/* Handle the server-issued cluster slice room ACK in the same GTK thread
 * that owns the directory widget. */
#include <glib.h>
#include <librustyaxe/dict.h>
gboolean gtk_receiver_directory_sdr_result(const char *table,
   const char *action,const dict *row,const char *profile);
#endif
