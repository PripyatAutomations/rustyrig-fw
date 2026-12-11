// Part of RustyRig (GPL-2.0-only)
// Private call signaling and UI notifications. The event payload is copied
// across core/GTK domains; no rrconn_t pointer crosses the boundary.
#ifndef RRCLIENT_VOICE_H
#define RRCLIENT_VOICE_H
#include <librustyaxe/core.h>
#define RR_VOICE_OFFER_UI_EVENT "client.ui.voice.offer"
typedef struct {
   char profile[512];
   char peer[128];
   char id[64];     /* Empty for legacy IRC DCC offers. */
   bool rrprotocol; /* rrprotocol call vs IRC DCC AUDIO */
} rr_voice_offer_ui_t;
bool rrclient_voice_send(rrconn_t *connection, const char *cmd, const char *target, const char *id);
void rrclient_voice_capture(const void *pcm, size_t length);
bool cmd_voice(int argc, char **argv);
bool cmd_roomvoice(int argc, char **argv);
/* A room-voice bus is authorized by the server and scoped to the owning
 * connection. This is separate from private calls and radio PTT. */
/* Availability requires an installed, loadable Opus runtime. */
bool rrclient_room_voice_available(void);
bool rrclient_room_voice_active(const char *room);
bool rrclient_room_voice_talking(const char *room);
/* Joining an ordinary chat room subscribes listening only. Microphone
 * remains muted until /roomvoice talk on; rig PTT is never touched. */
void rrclient_room_voice_auto_listen(const char *room);
void rrclient_room_voice_auto_leave(const char *room);
#endif
