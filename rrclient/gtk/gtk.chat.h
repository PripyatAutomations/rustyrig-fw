//
// rrclient/gtk/gtk.chat.h: Chat stuff
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#if !defined(__gtk_chat_h)
#define __gtk_chat_h

extern bool parse_chat_input(GtkButton *button, gpointer entry); // chat.cmd.c
extern void gtk_chat_links_attach(GtkWidget *view);
void gtk_chat_highlight_prefix(GtkWidget *view, int start_offset);
extern GtkWidget *chat_textview;
extern GtkWidget *chat_entry;
extern GtkTextBuffer *text_buffer;
extern GtkWidget *create_chat_box(void);
extern void gtk_chat_incoming(const char *room, bool query, const char *text, const char *nickname);
extern void gtk_chat_room_add(const char *room);
extern void gtk_chat_query_add(const char *user);
extern void gtk_chat_room_remove(const char *room);
extern bool gtk_chat_copy_selection(void);
extern bool gtk_chat_history_keypress(GtkWidget *widget, GdkEventKey *event);
extern bool gtk_chat_execute_command(const char *window, const char *command);
extern void gtk_chat_set_authoritative_room(const char *room);
extern void gtk_chat_show_status(void);
extern void gtk_chat_set_navigation_only(bool value);
extern const char *gtk_chat_current_room(void);
bool gtk_chat_voice_ptt_available(void);
bool gtk_chat_voice_ptt(bool on);
extern const char *gtk_chat_current_server(void);
extern const char *gtk_chat_controls_room(void);
void gtk_vfo_instance_add(void);
void gtk_rf_instance_add(void);
void gtk_af_instance_add(void);
void gtk_radio_widget_present(unsigned slot, char kind);
void gtk_vfo_instances_shutdown(void);
bool gtk_vfo_instance_hotkey(const char *action, GtkWidget *focus);
extern bool gtk_chat_status_active(void);
extern void gtk_chat_room_set_topic(const char *room, const char *topic);

/* Per-view follow state survives hidden tabs and GTK reallocation. */
bool gtk_chat_view_should_follow(GtkWidget *view);
void gtk_chat_view_schedule_follow(GtkWidget *view);

extern void gtk_chat_room_vfos_changed(const char *room);

#endif // !defined(__gtk_chat_h)
