//
// rrclient/gtk/gtk.file-editor.h:
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if     !defined(__rrclient_gtk_file_editor_h)
#define __rrclient_gtk_file_editor_h
#include <librustyaxe/config.h>
#include <glib.h>
void gtk_file_editor_shutdown(void);
/* Switch the main Config notebook to its persistent Window State editor. */
void gtk_config_show_window_state(void);
/* Choose native PulseAudio / PipeWire-Pulse sources and sinks for Routing. */
void gtk_client_audio_setup_open(void);
void gui_file_editor_open(const char *filepath);
/* Callback owns data on success; caller retains it on failure. */
bool gui_file_editor_open_notify(const char *filepath,GDestroyNotify notify,gpointer data);
void gui_file_editor_open_at(const char *filepath, unsigned line, unsigned column);
/* Jump to a diagnostic and shade its source line without changing file contents. */
void gui_file_editor_highlight_diagnostic(const char *filepath,
                                          unsigned line,unsigned column);
void gui_file_editor_open_config(const char *filepath);
bool gui_file_editor_open_remote(const char *, const char *, bool (*) (const char *, void *), void *, GDestroyNotify);

#endif // !defined(__rrclient_gtk_file_editor_h)
