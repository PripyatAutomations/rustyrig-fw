//
// rrclient/gtk/gtk.hotkey.h:
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if !defined(__rrclient_gtk_hotkey_h)
#define __rrclient_gtk_hotkey_h
#include <librustyaxe/config.h>

extern bool gui_hotkey_register(GtkWidget *widget);
extern gboolean gtk_hotkey_dispatch_canvas(GtkWidget *widget, GdkEventKey *event);

#endif // !defined(__rrclient_gtk_hotkey_h)
