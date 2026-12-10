// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// No display is needed: exercise the shutdown timer's control flow.
#include <assert.h>
#include "rrclient/gtk/gtk.core.c"
time_t now;
const char *server_name = "test";
struct rr_user *global_userlist;
bool dying, restarting;
static unsigned quit_calls, refresh_calls, roster_paints;
void userlist_redraw_gtk(void) {
   roster_paints++;
}

guint gtk_main_level(void) {
   return 1;
}

void gtk_main_quit(void) {
   quit_calls++;
}

void ptt_button_refresh(void) {
   refresh_calls++;
}

void gtk_widget_set_tooltip_text(GtkWidget *widget, const gchar *text) {
   assert(text && *text);
}

static bool editing;
static bool frequency_available = true;
static unsigned long displayed_frequency;
static const char *selected_room = "#rig0";
static GThread *test_gtk_owner;
static char selected_vfo = 'A';
time_t freqentry_last_send;
unsigned long gtk_freq_entry_get_frequency(GtkFreqEntry *fe) {
   return displayed_frequency;
}

char vfo_state_get_active(void) {
   return selected_vfo;
}

const char *rrclient_selected_server(void) {
   return "test";
}

static void flush_ui(void) {
   while (g_main_context_pending(NULL)) {
      g_main_context_iteration(NULL, false);
   }
}

const char *rrclient_media_active_room(void) {
   return selected_room;
}

GType gtk_freq_entry_get_type(void) {
   return G_TYPE_OBJECT;
}

bool gtk_freq_entry_is_editing(GtkFreqEntry *fe) {
   return editing;
}

void gtk_freq_entry_set_frequency(GtkFreqEntry *fe, unsigned long frequency) {
   displayed_frequency = frequency;
   editing = false;
}

void gtk_freq_entry_set_unavailable(GtkFreqEntry *fe) {
   displayed_frequency = 0;
   editing = false;
}

long vfo_state_get_long(const char *vfo, const char *key, long fallback) {
   return frequency_available ? 7200000 : fallback;
}

void modebox_update_state(const char *mode, int width) {
}

int main(void) {
   test_gtk_owner = g_thread_self();
   frontend_gtk_owner = test_gtk_owner;
   frontend_gtk_event_context = g_main_context_ref_thread_default();
   freq_entry = (GtkWidget *)g_object_new(G_TYPE_OBJECT, NULL);
   frontend_gtk_vfo_state("A", 7200000, "LSB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 7200000);
   editing = true;
   frontend_gtk_vfo_state("A", 7300000, "LSB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 7200000 && editing);
   selected_vfo = 'B';
   frontend_gtk_vfo_state("B", 14250000, "USB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 14250000 && !editing);
   editing = true;
   selected_room = "#rig1";
   frontend_gtk_vfo_state("B", 145000000, "FM", 12000, 0, false);
   flush_ui();
   assert(displayed_frequency == 145000000 && !editing);
   frequency_available = false;
   frontend_gtk_vfo_state("B", 0, "---", 0, 0, false);
   flush_ui();
   assert(displayed_frequency == 0 && !editing);
   frequency_available = true;
   editing = false;
   unsigned long before_paint = displayed_frequency;

   for (unsigned i = 0; i < 1000; i++) {
      frontend_gtk_vfo_state("B", 145000000 + i, "FM", 12000, 0, false);
   }

   assert(displayed_frequency == before_paint && pending_vfo_paint.source);
   flush_ui();
   assert(displayed_frequency == 145000999 && !pending_vfo_paint.source);
   frontend_gtk_vfo_state("B", 7100000, "LSB", 2700, 0, false);
   selected_vfo = 'A';
   flush_ui();
   assert(displayed_frequency == 7100000); // The legacy callback paints synchronously before selection changes.
   frontend_gtk_vfo_state("A", 7100000, "LSB", 2700, 0, false);
   selected_room = "#another-rig";
   flush_ui();
   assert(displayed_frequency == 7100000); // The legacy callback paints synchronously before the room changes.
   /* Alt-Tab must not let a stale core poll repaint a just-submitted
    * tune. The observed new value acknowledges it; changing room/VFO
    * correctly releases the guard for the next selected receiver. */
   now = 100;
   gtk_freq_entry_set_frequency(GTK_FREQ_ENTRY(freq_entry), 7200000);
   freqentry_last_send = now;
   frontend_gtk_vfo_state("A", 7100000, "LSB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 7200000 && freqentry_last_send == 100);
   frontend_gtk_vfo_state("A", 7200000, "LSB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 7200000 && freqentry_last_send == 0);
   gtk_freq_entry_set_frequency(GTK_FREQ_ENTRY(freq_entry), 7250000);
   freqentry_last_send = now;
   selected_room = "#another-room";
   frontend_gtk_vfo_state("A", 14100000, "USB", 2700, 0, false);
   flush_ui();
   assert(displayed_frequency == 14100000 && !freqentry_last_send);
   g_object_unref(freq_entry);
   freq_entry = NULL;
   puts("PASS: GTK selection refreshes frequency across VFOs/rooms while same-VFO polling preserves edits");
   assert(frontend_gtk_update_now(NULL) == G_SOURCE_CONTINUE);
   assert(refresh_calls == 1 && !quit_calls);

   for (unsigned i = 0; i < 1000; i++) {
      frontend_gtk_userlist_redraw();
   }

   assert(!roster_paints && !frontend_gtk_roster_source);
   frontend_gtk_roster_redraw_event(NULL, NULL);
   assert(frontend_gtk_roster_source);
   while (g_main_context_pending(NULL)) {
      g_main_context_iteration(NULL, false);
   }
   assert(roster_paints == 1 && !frontend_gtk_roster_source);
   struct rr_user member = {0};
   g_strlcpy(member.name, "alice", sizeof(member.name));
   GtkRosterHeader header = {0};
   g_strlcpy(header.profile, "alpha", sizeof(header.profile));
   GByteArray *packet = g_byte_array_new();
   g_byte_array_append(packet, (const guint8 *)&header, sizeof(header));
   g_byte_array_append(packet, (const guint8 *)&member, sizeof(member));
   rr_event_message_t message = {.payload = packet->data, .length = packet->len};
   frontend_gtk_roster_redraw_event(&message, NULL);
   g_strlcpy(header.profile, "beta", sizeof(header.profile));
   g_strlcpy(member.name, "bob", sizeof(member.name));
   memcpy(packet->data, &header, sizeof(header));
   memcpy(packet->data + sizeof(header), &member, sizeof(member));
   frontend_gtk_roster_redraw_event(&message, NULL);
   g_byte_array_unref(packet);
   size_t count;
   assert(!strcmp(gtk_roster_members("alpha", &count)->name, "alice") && count == 1);
   assert(!strcmp(gtk_roster_members("beta", &count)->name, "bob") && count == 1);
   flush_ui();
   assert(roster_paints == 2);
   roster_paints = 1;
   g_clear_pointer(&gtk_roster_snapshots, g_hash_table_unref);
   frontend_gtk_userlist_redraw();
   dying = true;
   while (g_main_context_pending(NULL)) {
      g_main_context_iteration(NULL, false);
   }
   assert(roster_paints == 1 && !frontend_gtk_roster_source);
   puts("PASS: GTK batches roster observations after transport polling and drops pending paints during shutdown");
   frontend_gtk_update_source = 123;
   assert(frontend_gtk_update_now(NULL) == G_SOURCE_REMOVE);
   assert(!frontend_gtk_update_source);
   assert(quit_calls == 1 && refresh_calls == 1);
   puts("PASS: GTK shutdown timer quits its loop and returns without unloading executing module code");
}
