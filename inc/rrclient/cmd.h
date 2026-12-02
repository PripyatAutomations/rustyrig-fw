//
// rrclient/command.h
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
#ifndef __rrclient_cmd_h
#define __rrclient_cmd_h
#include <stdint.h>
#include <librustyaxe/core.h>
#include <librustyaxe/config.h>
#include <librustyaxe/struct.h>
#include <librustyaxe/event-bus.h>
#include <librustyui/tui.h>

typedef struct client_cmd {
   const char *cmd;
   const char *desc;
   const char *help_section;
   int min_args;
   int max_args;
   bool admin;                  // admin-only: hidden from /help and rejected for non-staff
   bool (*cb)(int argc, char **args);
   event_cb_t (*event_cb)(const char *event, void *data, rrconn_t *cptr, void *user);
} client_cmd_t;
extern client_cmd_t client_cmds[];

// Media channel table iteration for completion providers (media.c owns the
// storage; these walk the stored rrclient_media_known entries).
#define RR_CLIENT_MEDIA_MAX_CHANS 64

struct rr_client_media_chan {
   char uuid[64];
   char name[64];
   uint8_t subsystem;
   uint8_t direction;
   uint8_t vfo;
   uint8_t rig;
   uint8_t stream;
   bool stream_valid;
   uint32_t source_rate_hz;     /* native receiver clock, if server advertises it */
   char codec[5];               // active (negotiated) codec magic
   char profiles[512];
   char descr[128];
   bool subscribed;
   bool disabled;               // explicit NONE, eligible for re-enable
   char room[128];
   bool joined;
   bool automatic;
   char rig_uuid[64];
   char vfo_uuid[64];
   char control_room[128];
   char pending_codec[5];
   char gps_coordinates[64];
   /* Advertised by rrserver for independent RTL-SDR RX slice channels.
    * No physical rig VFO or TX privilege is implied. */
   char sdr_name[64],sdr_mode[8];
   uint32_t sdr_center_hz,sdr_frequency_hz;
};

// Iterate stored channels: idx 0..n. Returns NULL past the end. `listno`
// (when non-NULL) receives the 1-based list number shown by /media LIST.
extern const struct rr_client_media_chan *rrclient_media_chan_iter(int idx, int *listno);
extern int rrclient_media_chan_count(void);
extern bool media_have_priv(const char *priv);

#ifdef USE_GTK
#include <gtk/gtk.h>
#if defined(USE_GTK)
extern bool parse_chat_input_gtk(GtkButton *button, gpointer entry);
#endif
#endif

extern bool parse_chat_input_real(const char *msg);
extern bool parse_chat_input_text(const char *msg);
/* Script-agnostic, tagged chat-send API using the normal IRC/WS flood queue. */
bool rrclient_script_chat_send(const char *profile,const char *target,
                               const char *text,const char *tag,unsigned interval_ms);
void rrclient_script_chat_cancel(const char *tag);
void rrclient_script_chat_cancel_owner(const char *owner);
bool cmd_exec(int argc, char **args);
void rrclient_exec_shutdown(void);
extern bool tui_register_completion_provider(char **(*fn) (const char *line, const char *word));
extern void client_cmd_completion_describe(const char *line, const char *value, char *out, size_t capacity);
extern char **client_cmd_completions(const char *line, const char *word);
extern char *client_chat_complete(const char *line, size_t *cursor, void **state);
extern void client_chat_completion_free(void *state);
extern bool cmd_admin(int argc, char **args);
extern bool cmd_room(int argc, char **args);
extern bool cmd_clear(int argc, char **args);
extern bool cmd_clearlog(int argc, char **args);
extern bool cmd_config(int argc, char **args);
extern bool cmd_die(int argc, char **args);
extern bool cmd_disconnect(int argc, char **args);
extern bool cmd_css_reload(int argc, char **args); // cfg.gtkcss.c
extern bool cmd_help(int argc, char **args);
extern bool cmd_join(int argc, char **args);
extern bool cmd_list(int argc, char **args);
extern bool cmd_query(int argc, char **args);
extern rrconn_t *rrclient_active_connection(void);
extern const char *rrclient_active_room(void);
extern bool cmd_kick(int argc, char **args);
extern bool rrclient_kick_send(rrconn_t *connection, const char *room, const char *window, int argc, char **args);
extern bool cmd_nick(int argc, char **args);
extern bool cmd_mode(int argc, char **args);
extern bool cmd_ban(int argc, char **args);
extern bool cmd_log(int argc, char **args);
extern bool cmd_media(int argc, char **args);
extern bool cmd_webcam(int argc, char **args);  // cmd.c
extern bool media_have_priv(const char *priv);  // media.c
extern bool cmd_me(int argc, char **args);
extern bool cmd_msg(int argc, char **args);
extern bool cmd_users(int argc, char **args);
extern bool cmd_names(int argc, char **args);
extern bool cmd_mute(int argc, char **args);
extern bool cmd_notice(int argc, char **args);
extern bool cmd_part(int argc, char **args);
extern bool cmd_quit(int argc, char **args);
extern bool cmd_raw(int argc, char **args);
extern bool cmd_syslog(int argc, char **args);
extern bool cmd_quota(int argc, char **args);
extern bool cmd_qrz(int argc, char **args);
extern bool cmd_grid(int argc, char **args);
/* Render one structured callsign-lookup response line in the active UI. */
extern void rrclient_print_callsign_line(const char *line);
extern bool cmd_rehash(int argc, char **args);
extern bool cmd_restart(int argc, char **args);
extern bool cmd_receivers(int argc, char **args);
extern bool cmd_rxroute(int argc, char **args);
extern bool cmd_rxvol(int argc, char **args);
extern bool cmd_save(int argc, char **args);
extern bool cmd_server(int argc, char **args);
extern bool cmd_set(int argc, char **args);
extern bool cmd_topic(int argc, char **args);
extern bool cmd_unmute(int argc, char **args);
extern bool cmd_supervise(int argc, char **args);
extern bool cmd_link(int argc, char **args);
extern bool cmd_admin_query(int argc, char **args);
extern bool cmd_user(int argc, char **args);
extern bool cmd_whois(int argc, char **args);
extern bool cmd_win(int argc, char **args);

#endif // __rrclient_cmd_h
