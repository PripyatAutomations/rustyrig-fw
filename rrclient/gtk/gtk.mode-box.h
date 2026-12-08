//
// rrclient/gtk/gtk.mode-box.h:
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if !defined(__rrclient_gtk_mode_box_h)
#define __rrclient_gtk_mode_box_h
#include <librustyaxe/config.h>

extern GtkWidget *create_mode_box(void);
void gtk_modebox_populate_modes(GtkComboBoxText *combo);
void modebox_vfo_switched(void);

#endif // !defined(__rrclient_gtk_mode_box_h)
