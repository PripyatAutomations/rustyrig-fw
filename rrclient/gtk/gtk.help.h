// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
#ifndef RRCLIENT_GTK_HELP_H
#define RRCLIENT_GTK_HELP_H
void gtk_help_show(void);
void gtk_help_show_general(void);
gboolean gtk_help_is_open(void);
void gtk_help_hide(void);
void gtk_help_toggle(void);
void gtk_help_context_refresh(void);
void gtk_help_shutdown(void);
#endif
