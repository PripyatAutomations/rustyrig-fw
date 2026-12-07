#include <rrclient/gtk.status-log.h>
// SPDX-License-Identifier: GPL-2.0-only
// GTK decode output and callsign highlighting (separate from serial terminal).
#include <gtk/gtk.h>
#include <gio/gio.h>
#include "gtk.profile.h"
#include <librustyaxe/core.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <rrclient/local.modem.h>
#include <rrclient/time.radio.h>
#include <rrclient/audio.graph.h>
#include <rrclient/modem.callsign.h>
#include <rrclient/database.h>
#include <librustyaxe/json.h>
#include "gtk.decoders.h"
#include "gtk.audio-routing.h"
#include "gtk.modem-terminal.h"
#include "gtk.map.h"

static GtkWidget *decode_notebook;
static void decoder_time_sync_clicked(GtkButton *button, gpointer data);
static void decoder_system_sync_clicked(GtkButton *button, gpointer data);
static void decoder_system_relinquish_clicked(GtkButton *button, gpointer data);
static void decoder_system_sync_response(GObject *source, GAsyncResult *result, gpointer data);
/* Decoded messages are not serial bytes. Keep this event-driven view separate from VTE so a noisy worker cannot overwrite or reflow an interactive PTY. */
typedef struct {
   char source[64], mode[32], grid[16], site[64], receiver_url[512];
   guint64 frequency_hz;
   guint32 origin_candidates;
   rr_ag_origin_status_t origin_status;
} decode_image_origin_t;
typedef struct {
   GtkWidget *page, *list, *scroll, *compose, *send, *tx_status, *tx_box, *sstv_status;
   GtkWidget *sstv_level, *sstv_level_text, *sstv_progress;
   gboolean sstv_failed;
   unsigned rows;
   gboolean follow;
   guint follow_idle;
   /* Only the current WEFAX chart is writable. Completed charts remain
    * in the same scrollback as SSTV images. */
   GtkWidget *wefax_image;
   unsigned long wefax_id;
   unsigned wefax_width, wefax_height;
   GdkPixbuf *wefax_pix, *wefax_full;
   guint wefax_rows;
   decode_image_origin_t wefax_origin;
   GtkWidget *sstv_image;
   GtkWidget *time_clock, *time_station, *time_status, *time_detail;
   GtkWidget *time_progress, *time_sync, *time_system_sync, *time_system_relinquish, *time_system_status;
   GSubprocess *time_authorizer;
   GDataInputStream *time_authorizer_output;
   GCancellable *time_authorizer_cancel;
   gboolean time_authorized, time_setting;
   guint64 time_anchor_sample;
   guint time_sample_rate;
   int time_year, time_day, time_hour, time_minute;
   gboolean time_have_utc;
   gint64 time_utc_anchor_us, time_last_decode_utc_us;
   guint64 time_last_decode_sample, time_last_marker_sample;
   gint64 time_last_marker_mono_us;
   unsigned time_consecutive_frames;
   char time_station_id[16];
   double time_frame_anchor_seconds;
   GdkPixbuf *sstv_pix, *sstv_full;
   guint sstv_rows;
   decode_image_origin_t sstv_origin;
   unsigned long sstv_id;
   unsigned sstv_width, sstv_height;
   /* FeldHell is a column-scanned facsimile ticker, not OCR text. */
   GtkWidget *hell_image;
   GdkPixbuf *hell_pix;
   unsigned long hell_id;
   unsigned hell_width, hell_height, hell_columns;
   decode_image_origin_t hell_origin;
} decode_tab_t;
static rr_audio_graph_snapshot_t *decoder_graph_snapshot;
static gchar *decode_field(const char *json, const char *key);
#include "gtk.decoder-archive.inc"
#define RR_DECODER_TABS (RR_LOCAL_MODEM_MAX + RR_REMOTE_MODEM_SLOTS)
static decode_tab_t decode_tabs[RR_DECODER_TABS];
static rr_event_token_t decode_token, decode_snapshot_token, decode_reset_token;
static rr_event_token_t decoder_graph_token;
static char decode_highlight_call[32];

static void decoder_graph_received(const rr_event_message_t *message, void *user) {
   (void)user;
   if (!message || !message->payload || message->length != sizeof(rr_audio_graph_snapshot_t)) {
      return;
   }
   const rr_audio_graph_snapshot_t *snapshot = message->payload;
   if (snapshot->node_count > RR_AUDIO_GRAPH_MAX_NODES || snapshot->link_count > RR_AUDIO_GRAPH_MAX_LINKS) {
      return;
   }
   if (!decoder_graph_snapshot) {
      decoder_graph_snapshot = g_new0(rr_audio_graph_snapshot_t, 1);
   }
   if (decoder_graph_snapshot) {
      memcpy(decoder_graph_snapshot, snapshot, sizeof(*decoder_graph_snapshot));
   }
}
static gboolean decode_follow_idle(gpointer data) {
   decode_tab_t *tab = data;
   tab->follow_idle = 0;

   if (!tab->scroll || !tab->follow) {
      return G_SOURCE_REMOVE;
   }
   GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(tab->scroll));
   gtk_adjustment_set_value(adj, MAX(0., gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj)));

   return G_SOURCE_REMOVE;
}

static void decode_scroll_changed(GtkAdjustment *adj, gpointer data) {
   decode_tab_t *tab = data;

   /* Do not interrupt selection/scrollback: resume only when back at bottom. */
   if (!tab->follow_idle) {
      tab->follow = gtk_adjustment_get_upper(adj) - gtk_adjustment_get_page_size(adj) - gtk_adjustment_get_value(adj) < 36.;
   }
}

static void decode_tab_closed(GtkWidget *page, gpointer user) {
   decode_tab_t *tab = user;
   (void)page;

   if (tab->follow_idle) {
      g_source_remove(tab->follow_idle);
   }
   g_clear_object(&tab->wefax_pix);
   g_clear_object(&tab->wefax_full);
   g_clear_object(&tab->sstv_pix);
   g_clear_object(&tab->sstv_full);
   g_clear_object(&tab->hell_pix);
   if (tab->time_authorizer_cancel) g_cancellable_cancel(tab->time_authorizer_cancel);
   if (tab->time_authorizer) g_subprocess_force_exit(tab->time_authorizer);
   g_clear_object(&tab->time_authorizer_output);
   g_clear_object(&tab->time_authorizer_cancel);
   g_clear_object(&tab->time_authorizer);
   memset(tab, 0, sizeof(*tab));
}

/* Compose and send over the same core-owned request path as Routing's
 * Send Modem Text dialog. No direct worker write or GTK-side PTT request. */
static void decode_send_clicked(GtkWidget *widget, gpointer user) {
   (void)widget;
   decode_tab_t *tab = user;
   if (!tab || !tab->compose || !tab->send || !gtk_widget_get_sensitive(tab->send)) {
      return;
   }
   const char *value = gtk_entry_get_text(GTK_ENTRY(tab->compose));
   if (!value || !*value || strchr(value, '\n') || strchr(value, '\r') || strlen(value) >= sizeof(((rr_local_modem_request_t *)0)->text)) {
      if (tab->tx_status) {
         gtk_label_set_text(GTK_LABEL(tab->tx_status), "Enter 1–255 bytes of text (no newline)");
      }
      return;
   }
   unsigned slot = (unsigned)(tab - decode_tabs) + 1u;
   if (slot < 1 || slot > RR_LOCAL_MODEM_MAX) {
      return;
   }
   rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_SEND_TEXT, .slot = slot};
   g_strlcpy(req.text, value, sizeof(req.text));
   rr_local_modem_request(&req);
   /* Sending is asynchronous. Do not say it transmitted: the core may
    * reject missing TX audio/PTT wires or unavailable TX authorization. */
   if (tab->tx_status) {
      gtk_label_set_text(GTK_LABEL(tab->tx_status), "TX request queued; awaiting modem/PTT result");
   }
   gtk_entry_set_text(GTK_ENTRY(tab->compose), "");
}
static void decode_close_clicked(GtkButton *button, gpointer user) {
   (void)button;
   decode_tab_t *tab = user;

   if (tab->page) {
      gtk_widget_destroy(tab->page);
   }
}

static decode_tab_t *decode_tab_for(const rr_local_modem_decode_t *d) {
   if (!decode_notebook || d->slot < 1 || d->slot > RR_DECODER_TABS) {
      return NULL;
   }
   decode_tab_t *tab = &decode_tabs[d->slot - 1];

   if (tab->page) {
      return tab;
   }
   tab->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
   tab->follow = TRUE;

   if (!g_ascii_strcasecmp(d->engine, "ft8") || !g_ascii_strcasecmp(d->engine, "ft4") || !g_ascii_strcasecmp(d->engine, "wspr")) {
      GtkWidget *header = gtk_label_new(!g_ascii_strcasecmp(d->engine, "wspr") ? "UTC       DT       Audio Hz   SNR    Message"
                                                                               : "UTC       DT       Audio Hz   Sync   Message");
      gtk_widget_set_halign(header, GTK_ALIGN_START);
      gtk_widget_set_margin_start(header, 8);
      gtk_widget_set_margin_top(header, 3);
      gtk_widget_set_margin_bottom(header, 3);
      PangoAttrList *attrs = pango_attr_list_new();
      PangoAttribute *mono = pango_attr_family_new("monospace");
      pango_attr_list_insert(attrs, mono);
      gtk_label_set_attributes(GTK_LABEL(header), attrs);
      pango_attr_list_unref(attrs);
      gtk_box_pack_start(GTK_BOX(tab->page), header, FALSE, FALSE, 0);
   }
   if (!g_ascii_strcasecmp(d->engine, "time")) {
      GtkWidget *frame = gtk_frame_new("WWV / WWVH — radio time");
      GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
      gtk_container_set_border_width(GTK_CONTAINER(body), 10);
      gtk_container_add(GTK_CONTAINER(frame), body);
      tab->time_clock = gtk_label_new(NULL);
      gtk_label_set_markup(GTK_LABEL(tab->time_clock), "<span size='xx-large' weight='bold'>--:--:-- UTC</span>");
      gtk_widget_set_halign(tab->time_clock, GTK_ALIGN_START);
      gtk_box_pack_start(GTK_BOX(body), tab->time_clock, FALSE, FALSE, 0);
      tab->time_station = gtk_label_new("Station: waiting for PCM / time markers");
      gtk_label_set_xalign(GTK_LABEL(tab->time_station), 0.);
      gtk_box_pack_start(GTK_BOX(body), tab->time_station, FALSE, FALSE, 0);
      tab->time_status = gtk_label_new("Awaiting 100 Hz WWV time-code frame (60 seconds)");
      rr_gtk_status_watch(tab->time_status,"gtk.decoders",LOG_CRAZY);
      gtk_label_set_xalign(GTK_LABEL(tab->time_status), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(tab->time_status), TRUE);
      gtk_box_pack_start(GTK_BOX(body), tab->time_status, FALSE, FALSE, 0);
      tab->time_detail = gtk_label_new("The displayed time is the received frame's UTC minute, not your system clock.");
      gtk_label_set_xalign(GTK_LABEL(tab->time_detail), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(tab->time_detail), TRUE);
      gtk_box_pack_start(GTK_BOX(body), tab->time_detail, FALSE, FALSE, 0);
      tab->time_progress = gtk_progress_bar_new();
      gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(tab->time_progress), TRUE);
      gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->time_progress), "Waiting for minute reference marker");
      gtk_box_pack_start(GTK_BOX(body), tab->time_progress, FALSE, FALSE, 0);
      tab->time_sync = gtk_button_new_with_label("Sync Digimode Time Offset (approx.)");
      gtk_widget_set_sensitive(tab->time_sync, FALSE);
      gtk_widget_set_tooltip_text(tab->time_sync, "After two consistent WWV/WWVH minute frames, apply a manual, "
                                                  "approximate client UTC correction based on the tracked PCM sample "
                                                  "clock and latest second marker. SDR buffering/network delay is "
                                                  "uncalibrated; never changes OS time. Limited to +/-30 seconds.");
      g_signal_connect(tab->time_sync, "clicked", G_CALLBACK(decoder_time_sync_clicked), tab);
      gtk_box_pack_start(GTK_BOX(body), tab->time_sync, FALSE, FALSE, 0);
      tab->time_system_sync = gtk_button_new_with_label("Sync system time");
      gtk_widget_set_tooltip_text(tab->time_system_sync,
          "Authorize with Polkit on click. The next consistent WWV/WWVH time decode "
          "and fresh second marker triggers a one-shot system-clock step. "
          "Remote SDR buffering may introduce 100-5000 ms or more of error, "
          "with no guaranteed upper bound. Affects the entire computer.");
      g_signal_connect(tab->time_system_sync, "clicked", G_CALLBACK(decoder_system_sync_clicked), tab);
      gtk_box_pack_start(GTK_BOX(body), tab->time_system_sync, FALSE, FALSE, 0);
      tab->time_system_relinquish = gtk_button_new_with_label("Relinquish privileges");
      gtk_widget_set_tooltip_text(tab->time_system_relinquish,
          "Cancel the armed clock change and terminate RustyRig's privileged time helper. "
          "Does not revoke authorizations granted to other applications.");
      gtk_widget_set_sensitive(tab->time_system_relinquish, FALSE);
      g_signal_connect(tab->time_system_relinquish, "clicked",
                       G_CALLBACK(decoder_system_relinquish_clicked), tab);
      gtk_box_pack_start(GTK_BOX(body), tab->time_system_relinquish, FALSE, FALSE, 0);
      tab->time_system_status = gtk_label_new(
          "OS clock unchanged. Remote SDR timing may be off by 100–5,000 ms or more; "
          "network buffering is uncalibrated.");
      gtk_label_set_xalign(GTK_LABEL(tab->time_system_status), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(tab->time_system_status), TRUE);
      rr_gtk_status_watch(tab->time_system_status, "gtk.decoders.time-system", LOG_INFO);
      gtk_box_pack_start(GTK_BOX(body), tab->time_system_status, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(tab->page), frame, FALSE, FALSE, 4);
   }
   tab->scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tab->scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   tab->list = gtk_list_box_new();
   gtk_list_box_set_selection_mode(GTK_LIST_BOX(tab->list), GTK_SELECTION_NONE);
   gtk_container_add(GTK_CONTAINER(tab->scroll), tab->list);
   gtk_box_pack_start(GTK_BOX(tab->page), tab->scroll, TRUE, TRUE, 0);
   if (!g_ascii_strcasecmp(d->engine, "sstv")) {
      GtkWidget *meters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      GtkWidget *level_label = gtk_label_new("RX level");
      tab->sstv_level = gtk_level_bar_new_for_interval(-60., 0.);
      gtk_widget_set_size_request(tab->sstv_level, 115, 12);
      gtk_level_bar_set_value(GTK_LEVEL_BAR(tab->sstv_level), -60.);
      tab->sstv_level_text = gtk_label_new("Waiting for 16 kHz PCM");
      gtk_label_set_xalign(GTK_LABEL(tab->sstv_level_text), 0.);
      gtk_widget_set_tooltip_text(tab->sstv_level, "Input RMS in dBFS. Aim for a clean signal below clipping; "
                                                   "SSTV decoding also needs correctly tuned audio and VIS sync.");
      gtk_box_pack_start(GTK_BOX(meters), level_label, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(meters), tab->sstv_level, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(meters), tab->sstv_level_text, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(tab->page), meters, FALSE, FALSE, 3);
      tab->sstv_status = gtk_label_new("Searching for SSTV VIS header…");
      rr_gtk_status_watch(tab->sstv_status,"gtk.decoders",LOG_CRAZY);
      gtk_label_set_xalign(GTK_LABEL(tab->sstv_status), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(tab->sstv_status), TRUE);
      gtk_box_pack_start(GTK_BOX(tab->page), tab->sstv_status, FALSE, FALSE, 2);
      tab->sstv_progress = gtk_progress_bar_new();
      gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(tab->sstv_progress), TRUE);
      gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->sstv_progress), "Waiting for VIS sync");
      gtk_box_pack_start(GTK_BOX(tab->page), tab->sstv_progress, FALSE, FALSE, 3);
   }
   /* A modem's advertised TX-enabled state controls the composer, not
    * the decoder engine name. This leaves room for other text-capable TX
    * workers without adding engine-name conditions to GTK. */
   {
      GtkWidget *tx_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
      tab->tx_box = tx_box;
      tab->compose = gtk_entry_new();
      gtk_entry_set_max_length(GTK_ENTRY(tab->compose), 255);
      gtk_entry_set_placeholder_text(GTK_ENTRY(tab->compose), "Type text to send via this modem…");
      gtk_widget_set_tooltip_text(tab->compose, "Send one text message. TX requires enabled modem, TX audio and PTT routes, and radio permission.");
      gtk_widget_set_hexpand(tab->compose, TRUE);
      tab->send = gtk_button_new_with_label("Send");
      gtk_widget_set_sensitive(tab->send, FALSE);
      gtk_widget_set_sensitive(tab->compose, FALSE);
      g_signal_connect(tab->send, "clicked", G_CALLBACK(decode_send_clicked), tab);
      g_signal_connect(tab->compose, "activate", G_CALLBACK(decode_send_clicked), tab);
      gtk_box_pack_start(GTK_BOX(tx_box), tab->compose, TRUE, TRUE, 0);
      gtk_box_pack_start(GTK_BOX(tx_box), tab->send, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(tab->page), tx_box, FALSE, FALSE, 2);
      tab->tx_status = gtk_label_new("Enable TX for this modem in Routing before composing");
      rr_gtk_status_watch(tab->tx_status,"gtk.decoders",LOG_INFO);
      gtk_label_set_xalign(GTK_LABEL(tab->tx_status), 0.f);
      gtk_label_set_ellipsize(GTK_LABEL(tab->tx_status), PANGO_ELLIPSIZE_END);
      gtk_box_pack_start(GTK_BOX(tab->page), tab->tx_status, FALSE, FALSE, 2);
   }
   GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(tab->scroll));
   g_signal_connect(adj, "value-changed", G_CALLBACK(decode_scroll_changed), tab);
   GtkWidget *title = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   gchar *name = d->slot > RR_LOCAL_MODEM_MAX ? g_strdup_printf("%s (%s)", d->engine, d->source) : g_strdup_printf("%s #%u", !g_ascii_strcasecmp(d->engine, "sstv") ? "SSTV" : d->engine, d->slot);
   gtk_box_pack_start(GTK_BOX(title), gtk_label_new(name), FALSE, FALSE, 0);
   g_free(name);
   GtkWidget *close = gtk_button_new_from_icon_name("window-close", GTK_ICON_SIZE_MENU);
   gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
   gtk_box_pack_start(GTK_BOX(title), close, FALSE, FALSE, 0);
   g_signal_connect(close, "clicked", G_CALLBACK(decode_close_clicked), tab);
   g_signal_connect(tab->page, "destroy", G_CALLBACK(decode_tab_closed), tab);
   gtk_notebook_append_page(GTK_NOTEBOOK(decode_notebook), tab->page, title);
   gtk_widget_show_all(title);
   gtk_widget_show_all(tab->page);
   if (tab->tx_box) {
      gtk_widget_hide(tab->tx_box);
      gtk_widget_hide(tab->tx_status);
   }

   return tab;
}

static gboolean decode_has_call(const char *line, const char *call);
static void decode_set_call(GtkEditable *edit, gpointer unused) {
   (void)unused;
   const char *value = gtk_entry_get_text(GTK_ENTRY(edit));
   g_strlcpy(decode_highlight_call, value, sizeof(decode_highlight_call));
   rrclient_database_setting_set("modem.my_callsign", decode_highlight_call);

   for (unsigned i = 0; i < RR_DECODER_TABS; i++) {
      decode_tab_t *tab = &decode_tabs[i];

      if (!tab->list) {
         continue;
      }
      GList *rows = gtk_container_get_children(GTK_CONTAINER(tab->list));

      for (GList *p = rows; p; p = p->next) {
         GtkWidget *row = p->data;
         const char *body = g_object_get_data(G_OBJECT(row), "rr-decoded-text");
         GtkStyleContext *style = gtk_widget_get_style_context(row);

         if (decode_has_call(body, decode_highlight_call)) {
            gtk_style_context_add_class(style, "rr-modem-highlight");
         } else {
            gtk_style_context_remove_class(style, "rr-modem-highlight");
         }
      }

      g_list_free(rows);
   }
}

static gboolean decode_has_call(const char *line, const char *call) {
   return rr_modem_callsign_in_text(line, call);
}

/* Match watched calls as complete call tokens, never substrings (K1AB must not match K1ABC). The RF dial determines band; audio offset is not part of the
 * amateur band selection. Unknown RF matches only "Any". */
typedef struct {
   const char *message, *mode, *band;
   gboolean matched;
   gboolean global_cq;
} DecodeWatchMatch;
static void decode_watch_match_entry(const rrclient_watched_call_t *rule, void *user) {
   DecodeWatchMatch *match = user;

   if (match->matched) {
      return;
   }
   gboolean mode_ok = !g_ascii_strcasecmp(rule->mode, "Any") || !g_ascii_strcasecmp(rule->mode, match->mode) ||
                      (!g_ascii_strcasecmp(rule->mode, "PSK31") && (!g_ascii_strcasecmp(match->mode, "BPSK31") || !g_ascii_strcasecmp(match->mode, "QPSK31")));
   gboolean band_ok = !g_ascii_strcasecmp(rule->band, "Any") || (match->band && !g_ascii_strcasecmp(rule->band, match->band));

   if (mode_ok && band_ok) {
      char *call = rr_watch_match(match->message, rule->callsign, rule->match_type, rule->cq_only || match->global_cq);
      match->matched = call != NULL;
      g_free(call);
   }
}

static gboolean decode_watch_matches(const rr_local_modem_decode_t *d, const char *body) {
   if (!body || !*body) {
      return FALSE;
   }
   DecodeWatchMatch match = {.message = body, .mode = rr_modem_callsign_mode(d->engine, d->mode), .band = rr_modem_callsign_band(d->frequency_hz)};
   char *cq = rrclient_database_setting_get("watch.cq-only");
   match.global_cq = !g_strcmp0(cq, "true");
   g_free(cq);
   rrclient_database_watched_calls_foreach(decode_watch_match_entry, &match);

   return match.matched;
}

/* Format data using the actual decoder JSON schema; sync_score is not SNR. Other decoder families keep their own rendering path as they gain metadata. */
/* The FT8 worker emits a fixed flat JSON record. Read it directly instead of relying on generic dict flattening, which may rename dotted event fields. */
static gchar *decode_field(const char *json, const char *key) {
   if (!json || !key) {
      return NULL;
   }
   gchar *needle = g_strdup_printf("\"%s\"", key);
   const char *p = strstr(json, needle);
   size_t len = strlen(needle);
   g_free(needle);

   if (!p) {
      return NULL;
   }
   p += len;
   while (g_ascii_isspace(*p)) {
      p++;
   }

   if (*p++ != ':') {
      return NULL;
   }
   while (g_ascii_isspace(*p)) {
      p++;
   }

   if (*p == '"') {
      GString *value = g_string_new(NULL);

      for (p++; *p && *p != '"'; p++) {
         if (*p == '\\' && p[1]) {
            p++;

            switch (*p) {
               case 'n': {
                  g_string_append_c(value, '\n');
                  break;
               }
               case 'r': {
                  g_string_append_c(value, '\r');
                  break;
               }
               case 't': {
                  g_string_append_c(value, '\t');
                  break;
               }
               default: {
                  g_string_append_c(value, *p);
                  break;
               }
            }
         } else {
            g_string_append_c(value, *p);
         }
      }

      return g_string_free(value, FALSE);
   }
   const char *end = p;
   while (*end && *end != ',' && *end != '}' && !g_ascii_isspace(*end)) {
      end++;
   }
   return end > p ? g_strndup(p, end - p) : NULL;
}

static GDateTime *decoder_now_utc(void) {
   gint64 corrected = rr_local_modem_corrected_time_us();
   GDateTime *origin = g_date_time_new_from_unix_utc(corrected / G_USEC_PER_SEC);
   if (!origin) {
      return NULL;
   }
   GDateTime *at = g_date_time_add(origin, (corrected % G_USEC_PER_SEC));
   g_date_time_unref(origin);
   return at;
}
static gchar *decode_format_line(const rr_local_modem_decode_t *d, char **plain) {
   const char *raw = d->line;
   *plain = NULL;
   gchar *prefix = NULL;
   gchar *type = decode_field(raw, "type");

   if ((!g_ascii_strcasecmp(d->engine, "ft8") || !g_ascii_strcasecmp(d->engine, "ft4")) && type &&
       (!strcmp(type, "ft8.decode") || !strcmp(type, "ft4.decode"))) {
      gchar *message = decode_field(raw, "text");
      gchar *slot_text = decode_field(raw, "slot");
      gchar *hz_text = decode_field(raw, "audio_hz");
      gchar *dt_text = decode_field(raw, "dt");
      gchar *sync_text = decode_field(raw, "sync_score");
      gint64 slot = slot_text ? g_ascii_strtoll(slot_text, NULL, 10) : 0;
      GDateTime *utc = slot > 0 ? g_date_time_new_from_unix_utc(slot) : NULL;
      gchar *clock = utc ? g_date_time_format(utc, "%H:%M:%S") : g_strdup("--:--:--");

      if (utc) {
         g_date_time_unref(utc);
      }
      char hz[24] = "--", dt[24] = "--", sync[24] = "--";

      if (hz_text) {
         double value = g_ascii_strtod(hz_text, NULL);

         if (isfinite(value)) {
            g_snprintf(hz, sizeof(hz), "%.0f", value);
         }
      }

      if (dt_text) {
         double value = g_ascii_strtod(dt_text, NULL);

         if (isfinite(value)) {
            g_snprintf(dt, sizeof(dt), "%+.2f", value);
         }
      }

      if (sync_text) {
         g_strlcpy(sync, sync_text, sizeof(sync));
      }
      prefix = g_strdup_printf("%-8s %7s %10s %6s  ", clock, dt, hz, sync);
      *plain = message ? message : g_strdup("");
      g_free(clock);
      g_free(slot_text);
      g_free(hz_text);
      g_free(dt_text);
      g_free(sync_text);
   } else if (!g_ascii_strcasecmp(d->engine, "wspr") && type && !strcmp(type, "wspr.decode")) {
      gchar *message = decode_field(raw, "text");
      gchar *slot_text = decode_field(raw, "slot");
      gchar *snr_text = decode_field(raw, "snr");
      gchar *dt_text = decode_field(raw, "dt");
      gchar *hz_text = decode_field(raw, "audio_hz");
      gint64 slot = slot_text ? g_ascii_strtoll(slot_text, NULL, 10) : 0;
      GDateTime *utc = slot > 0 ? g_date_time_new_from_unix_utc(slot) : NULL;
      gchar *clock = utc ? g_date_time_format(utc, "%H:%M:%S") : g_strdup("--:--:--");
      if (utc) {
         g_date_time_unref(utc);
      }
      char hz[24] = "--", dt[24] = "--", snr[24] = "--";
      if (hz_text) {
         g_snprintf(hz, sizeof(hz), "%.0f", g_ascii_strtod(hz_text, NULL));
      }
      if (dt_text) {
         g_snprintf(dt, sizeof(dt), "%+.1f", g_ascii_strtod(dt_text, NULL));
      }
      if (snr_text) {
         g_snprintf(snr, sizeof(snr), "%s", snr_text);
      }
      prefix = g_strdup_printf("%-8s %7s %10s %6s  ", clock, dt, hz, snr);
      *plain = message ? message : g_strdup("");
      g_free(clock);
      g_free(slot_text);
      g_free(snr_text);
      g_free(dt_text);
      g_free(hz_text);
   } else if (!g_ascii_strcasecmp(d->engine, "mfsk") && type && !strcmp(type, "mfsk.decode")) {
      gchar *message = decode_field(raw, "text");
      gchar *afc_text = decode_field(raw, "afc_hz");
      gchar *clock_text = decode_field(raw, "timing_adjust_samples");
      gchar *locked_text = decode_field(raw, "locked");
      char afc[32] = "--", clock_delta[32] = "--";
      if (afc_text) {
         char *tail = NULL;
         double value = g_ascii_strtod(afc_text, &tail);
         if (tail && tail != afc_text && !*tail && isfinite(value)) {
            g_snprintf(afc, sizeof(afc), "%+.1f Hz", value);
         }
      }
      if (clock_text) {
         char *tail = NULL;
         double value = g_ascii_strtod(clock_text, &tail);
         if (tail && tail != clock_text && !*tail && isfinite(value)) {
            g_snprintf(clock_delta, sizeof(clock_delta), "%+.1f smp", value);
         }
      }
      GDateTime *utc = decoder_now_utc();
      gchar *now = g_date_time_format(utc, "%H:%M:%S");
      gboolean locked = locked_text && !g_ascii_strcasecmp(locked_text, "true");
      prefix = g_strdup_printf("%s  AFC %s  Clock %s%s  ", now, afc, clock_delta, locked ? "" : " (acquiring)");
      *plain = message ? message : g_strdup("");
      g_free(now);
      g_date_time_unref(utc);
      g_free(afc_text);
      g_free(clock_text);
      g_free(locked_text);
   } else {
      gchar *message = decode_field(raw, "text");
      *plain = message ? message : g_strdup(raw);
   }
   g_free(type);

   if (!prefix) {
      GDateTime *utc = decoder_now_utc();
      gchar *clock = g_date_time_format(utc, "%H:%M:%S");
      prefix = g_strdup_printf("%-8s  ", clock);
      g_free(clock);
      g_date_time_unref(utc);
   }

   return prefix;
}

/* Both SSTV and WEFAX use this picture row and scrollback. For WEFAX
 * the returned GtkImage is updated after each completed scan line. */
static GtkWidget *decode_picture_pixbuf(decode_tab_t *tab, GdkPixbuf *picture, const char *title) {
   if (!tab || !picture) {
      return NULL;
   }
   GtkWidget *row = gtk_list_box_row_new();
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   GtkWidget *label = gtk_label_new(title);
   gtk_label_set_xalign(GTK_LABEL(label), 0);
   gtk_label_set_selectable(GTK_LABEL(label), TRUE);
   gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
   GtkWidget *image = gtk_image_new_from_pixbuf(picture);
   gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(row), box);
   gtk_list_box_insert(GTK_LIST_BOX(tab->list), row, -1);
   gtk_widget_show_all(row);
   if (++tab->rows > 1000) {
      GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(tab->list), 0);
      if (first) {
         gtk_widget_destroy(GTK_WIDGET(first));
      }
   }
   if (tab->follow && !tab->follow_idle) {
      tab->follow_idle = g_idle_add(decode_follow_idle, tab);
   }
   return image;
}
/* WEFAX is a transportable event stream: BEGIN establishes canvas dimensions,
 * LINE supplies bounded raster fragments, END closes the page. No path
 * appears in these events, so a server can relay the same decoder output. */
static void decode_wefax_begin(decode_tab_t *tab, const char *payload) {
   unsigned long id = 0;
   unsigned width = 0, height = 0, ioc = 0, lpm = 0;
   int used = 0;
   if (sscanf(payload, "%lu %u %u %u %u %n", &id, &width, &height, &ioc, &lpm, &used) != 5 || payload[used] || !id || width < 100 || width > 4096 ||
       height != 1200 || (ioc != 288 && ioc != 576) || (lpm != 60 && lpm != 90 && lpm != 120 && lpm != 240)) {
      return;
   }
   g_clear_object(&tab->wefax_pix);
   g_clear_object(&tab->wefax_full);
   tab->wefax_image = NULL;
   tab->wefax_rows = 0;
   GdkPixbuf *pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, MIN(width, 640u), MIN(height, 512u));
   if (!pix) {
      return;
   }
   gdk_pixbuf_fill(pix, 0xffffffff);
   gchar *label = g_strdup_printf("WEFAX IOC %u / %u LPM — unverified raster (no APT lock)", ioc, lpm);
   tab->wefax_image = decode_picture_pixbuf(tab, pix, label);
   g_free(label);
   if (!tab->wefax_image) {
      g_object_unref(pix);
      return;
   }
   tab->wefax_pix = pix;
   tab->wefax_full = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
   if (tab->wefax_full) {
      gdk_pixbuf_fill(tab->wefax_full, 0xffffffff);
   }
   g_snprintf(tab->wefax_origin.mode, sizeof(tab->wefax_origin.mode), "IOC%u-%uLPM", ioc, lpm);
   tab->wefax_id = id;
   tab->wefax_width = width;
   tab->wefax_height = height;
}
static int decode_hex_digit(char c) {
   if (c >= '0' && c <= '9') {
      return c - '0';
   }
   if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
   }
   if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
   }
   return -1;
}
static void decode_wefax_line(decode_tab_t *tab, const char *payload) {
   if (!tab || !tab->wefax_pix || !tab->wefax_image) {
      return;
   }
   unsigned long id = 0;
   unsigned row = 0, width = 0, offset = 0, count = 0;
   char hex[193] = {0};
   int used = 0;
   if (sscanf(payload, "%lu %u %u %u %u %192s %n", &id, &row, &width, &offset, &count, hex, &used) != 6 || payload[used] || id != tab->wefax_id ||
       width != tab->wefax_width || row >= tab->wefax_height || count < 1 || count > 96 || offset >= width || count > width - offset ||
       strlen(hex) != (size_t)count * 2) {
      return;
   }
   uint8_t samples[96];
   for (unsigned i = 0; i < count; i++) {
      int high = decode_hex_digit(hex[2 * i]), low = decode_hex_digit(hex[2 * i + 1]);
      if (high < 0 || low < 0) {
         return;
      }
      samples[i] = (uint8_t)((high << 4) | low);
   }
   GdkPixbuf *pix = tab->wefax_pix;
   unsigned scaled_w = (unsigned)gdk_pixbuf_get_width(pix);
   unsigned scaled_h = (unsigned)gdk_pixbuf_get_height(pix);
   unsigned y = (unsigned)((uint64_t)row * scaled_h / tab->wefax_height);
   unsigned next_y = (unsigned)((uint64_t)(row + 1) * scaled_h / tab->wefax_height);
   if (next_y <= y) {
      next_y = MIN(y + 1, scaled_h);
   }
   unsigned first_x = (unsigned)((uint64_t)offset * scaled_w / width);
   unsigned last_x = (unsigned)(((uint64_t)(offset + count) * scaled_w + width - 1) / width);
   int stride = gdk_pixbuf_get_rowstride(pix);
   guchar *pixels = gdk_pixbuf_get_pixels(pix);
   for (unsigned yy = y; yy < next_y; yy++) {
      for (unsigned x = first_x; x < last_x && x < scaled_w; x++) {
         unsigned source = (unsigned)((uint64_t)x * width / scaled_w);
         if (source < offset || source >= offset + count) {
            continue;
         }
         guchar *dst = pixels + yy * stride + x * 3;
         dst[0] = dst[1] = dst[2] = samples[source - offset];
      }
   }
   if (tab->wefax_full) {
      guchar *full = gdk_pixbuf_get_pixels(tab->wefax_full);
      int full_stride = gdk_pixbuf_get_rowstride(tab->wefax_full);
      for (unsigned i = 0; i < count; i++) {
         guchar *dst = full + (size_t)row * full_stride + (offset + i) * 3;
         dst[0] = dst[1] = dst[2] = samples[i];
      }
   }
   if (offset + count == width) {
      tab->wefax_rows = MAX(tab->wefax_rows, row + 1);
      gtk_widget_queue_draw(tab->wefax_image);
   }
}
/* FeldHell writes a scrolling facsimile ticker, one 14-pixel column
 * per bounded event. This is the same image scrollback used by WEFAX/SSTV,
 * with independent per-decoder ownership and no shared raster files. */
static void decode_hell_begin(decode_tab_t *tab, const char *payload) {
   unsigned long id = 0;
   unsigned width = 0, height = 0, center = 0;
   int used = 0;
   if (sscanf(payload, "%lu %u %u %u %n", &id, &width, &height, &center, &used) != 4 || payload[used] || !id || width != 700 || height != 14 || center < 300 ||
       center > 5000) {
      return;
   }
   g_clear_object(&tab->hell_pix);
   tab->hell_image = NULL;
   tab->hell_columns = 0;
   GdkPixbuf *pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, (int)width, (int)(height * 4));
   if (!pix) {
      return;
   }
   gdk_pixbuf_fill(pix, 0xffffffff);
   gchar *label = g_strdup_printf("FeldHell / %u Hz — facsimile ticker", center);
   tab->hell_image = decode_picture_pixbuf(tab, pix, label);
   g_free(label);
   if (!tab->hell_image) {
      g_object_unref(pix);
      return;
   }
   tab->hell_pix = pix;
   tab->hell_id = id;
   tab->hell_width = width;
   tab->hell_height = height;
}
static void decode_hell_column(decode_tab_t *tab, const char *payload) {
   if (!tab || !tab->hell_pix || !tab->hell_image) {
      return;
   }
   unsigned long id = 0;
   unsigned column = 0;
   char hex[29] = {0};
   int used = 0;
   if (sscanf(payload, "%lu %u %28s %n", &id, &column, hex, &used) != 3 || payload[used] || id != tab->hell_id || column >= tab->hell_width ||
       tab->hell_height != 14 || strlen(hex) != 28) {
      return;
   }
   uint8_t pixels[14];
   for (unsigned row = 0; row < 14; row++) {
      int hi = decode_hex_digit(hex[row * 2]);
      int lo = decode_hex_digit(hex[row * 2 + 1]);
      if (hi < 0 || lo < 0) {
         return;
      }
      pixels[row] = (uint8_t)((hi << 4) | lo);
   }
   GdkPixbuf *pix = tab->hell_pix;
   int stride = gdk_pixbuf_get_rowstride(pix);
   guchar *buf = gdk_pixbuf_get_pixels(pix);
   /* Magnify the 14-row raster so its printed glyphs are readable. */
   for (unsigned row = 0; row < 14; row++) {
      for (unsigned sub = 0; sub < 4; sub++) {
         guchar *dst = buf + (size_t)(row * 4 + sub) * stride + column * 3;
         dst[0] = dst[1] = dst[2] = pixels[row];
      }
   }
   tab->hell_columns = MAX(tab->hell_columns, column + 1);
   gtk_widget_queue_draw(tab->hell_image);
}

/* SSTV uses the same GTK image-row/scrollback widget as WEFAX, but its
 * fragments contain RGB triples rather than grayscale samples. */
static void decode_sstv_begin(decode_tab_t *tab, const char *payload) {
   unsigned long id = 0;
   unsigned width = 0, height = 0, vis = 0;
   char mode[16] = {0};
   int used = 0;
   if (sscanf(payload, "%lu %u %u %u %15s %n", &id, &width, &height, &vis, mode, &used) != 5 || payload[used] || !id || !width || !height || width > 2048 ||
       height > 2048 || (uint64_t)width * height > 4194304) {
      return;
   }
   g_clear_object(&tab->sstv_pix);
   g_clear_object(&tab->sstv_full);
   tab->sstv_image = NULL;
   tab->sstv_rows = 0;
   GdkPixbuf *pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, MIN(width, 640u), MIN(height, 512u));
   if (!pix) {
      return;
   }
   gdk_pixbuf_fill(pix, 0x000000ff);
   gchar *label = g_strdup_printf("SSTV %s / VIS %u — RGB", mode, vis);
   tab->sstv_image = decode_picture_pixbuf(tab, pix, label);
   g_free(label);
   if (!tab->sstv_image) {
      g_object_unref(pix);
      return;
   }
   tab->sstv_pix = pix;
   tab->sstv_full = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
   if (tab->sstv_full) {
      gdk_pixbuf_fill(tab->sstv_full, 0x000000ff);
   }
   g_strlcpy(tab->sstv_origin.mode, mode, sizeof(tab->sstv_origin.mode));
   tab->sstv_id = id;
   tab->sstv_width = width;
   tab->sstv_height = height;
   tab->sstv_failed = FALSE;
   if (tab->sstv_status) {
      char message[96];
      g_snprintf(message, sizeof(message), "Receiving SSTV %s (VIS %u), %u × %u", mode, vis, width, height);
      gtk_label_set_text(GTK_LABEL(tab->sstv_status), message);
   }
   if (tab->sstv_progress) {
      gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(tab->sstv_progress), 0.);
      gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->sstv_progress), "VIS synchronized — 0%");
   }
}
static void decode_sstv_line(decode_tab_t *tab, const char *payload) {
   if (!tab || !tab->sstv_pix || !tab->sstv_image) {
      return;
   }
   unsigned long id = 0;
   unsigned row = 0, width = 0, offset = 0, count = 0;
   char hex[193] = {0};
   int used = 0;
   if (sscanf(payload, "%lu %u %u %u %u %192s %n", &id, &row, &width, &offset, &count, hex, &used) != 6 || payload[used] || id != tab->sstv_id ||
       width != tab->sstv_width || row >= tab->sstv_height || count < 1 || count > 32 || offset >= width || count > width - offset ||
       strlen(hex) != (size_t)count * 6) {
      return;
   }
   gint64 started = rr_gtk_profile_enabled() ? g_get_monotonic_time() : 0;
   uint8_t rgb[32 * 3];
   for (unsigned i = 0; i < count * 3; i++) {
      int hi = decode_hex_digit(hex[2 * i]);
      int lo = decode_hex_digit(hex[2 * i + 1]);
      if (hi < 0 || lo < 0) {
         return;
      }
      rgb[i] = (uint8_t)((hi << 4) | lo);
   }
   GdkPixbuf *pix = tab->sstv_pix;
   unsigned sw = (unsigned)gdk_pixbuf_get_width(pix);
   unsigned sh = (unsigned)gdk_pixbuf_get_height(pix);
   unsigned y = (unsigned)((uint64_t)row * sh / tab->sstv_height);
   unsigned yend = (unsigned)((uint64_t)(row + 1) * sh / tab->sstv_height);
   if (yend <= y) {
      yend = MIN(y + 1, sh);
   }
   unsigned xstart = (unsigned)((uint64_t)offset * sw / width);
   unsigned xend = (unsigned)(((uint64_t)(offset + count) * sw + width - 1) / width);
   guchar *pixels = gdk_pixbuf_get_pixels(pix);
   int stride = gdk_pixbuf_get_rowstride(pix);
   for (unsigned yy = y; yy < yend; yy++) {
      for (unsigned x = xstart; x < xend && x < sw; x++) {
         unsigned source = (unsigned)((uint64_t)x * width / sw);
         if (source < offset || source >= offset + count) {
            continue;
         }
         memcpy(pixels + (size_t)yy * stride + x * 3, rgb + (source - offset) * 3, 3);
      }
   }
   if (tab->sstv_full) {
      guchar *full = gdk_pixbuf_get_pixels(tab->sstv_full);
      int full_stride = gdk_pixbuf_get_rowstride(tab->sstv_full);
      memcpy(full + (size_t)row * full_stride + offset * 3, rgb, (size_t)count * 3);
   }
   if (offset + count == width) {
      tab->sstv_rows = MAX(tab->sstv_rows, row + 1);
      gtk_widget_queue_draw(tab->sstv_image);
   }
   if (started) {
      rr_gtk_profile_slow("sstv.decode-line", started);
   }
}

/* Display radio time at the latest *received sample*, never free-run
 * from the GTK wall clock while the audio stream is stalled. */
static void decode_time_update_clock(decode_tab_t *tab, guint64 sample) {
   if (!tab->time_have_utc || !tab->time_sample_rate || sample < tab->time_anchor_sample) {
      return;
   }
   guint64 seconds = (sample - tab->time_anchor_sample) / tab->time_sample_rate;
   if (seconds > 180) {
      tab->time_have_utc = FALSE; // stale or replayed stream, wait for a new BCD frame
      gtk_label_set_text(GTK_LABEL(tab->time_status), "Radio UTC lock expired — waiting for another full time-code frame");
      return;
   }
   GDateTime *origin = g_date_time_new_utc(tab->time_year, 1, 1, tab->time_hour, tab->time_minute, 0);
   if (!origin) {
      return;
   }
   GDateTime *start = g_date_time_add_days(origin, tab->time_day - 1);
   GDateTime *now = start ? g_date_time_add_seconds(start, (gdouble)seconds) : NULL;
   if (now) {
      gchar *formatted = g_date_time_format(now, "%H:%M:%S UTC");
      gchar *markup = g_markup_printf_escaped("<span size='xx-large' weight='bold'>%s</span>", formatted ? formatted : "--:--:-- UTC");
      gtk_label_set_markup(GTK_LABEL(tab->time_clock), markup);
      g_free(markup);
      g_free(formatted);
      g_date_time_unref(now);
   }
   if (start) {
      g_date_time_unref(start);
   }
   g_date_time_unref(origin);
}

static gboolean decode_time_event(decode_tab_t *tab, const rr_local_modem_decode_t *d) {
   if (!tab || !tab->time_clock || d->line[0] != '{') {
      return TRUE;
   }
   dict *event = json2dict(d->line);
   if (!event) {
      return TRUE;
   }
   const char *type = dict_get(event, "type", "");
   const char *station = dict_get(event, "station", "WWV/WWVH");
   char station_text[160];
   if (d->frequency_hz) {
      g_snprintf(station_text, sizeof(station_text), "%s — %.6f MHz", station, (double)d->frequency_hz / 1e6);
   } else {
      g_snprintf(station_text, sizeof(station_text), "%s — audio receiver", station);
   }
   gtk_label_set_text(GTK_LABEL(tab->time_station), station_text);
   if (!strcmp(type, "time.decode")) {
      int hour = (int)dict_get_double(event, "hour", -1);
      int minute = (int)dict_get_double(event, "minute", -1);
      int year = (int)dict_get_double(event, "year", -1);
      int doy = (int)dict_get_double(event, "day_of_year", -1);
      guint64 anchor = 0;
      unsigned rate = (unsigned)dict_get_double(event, "sample_rate", 0);
      double anchor_number = dict_get_double(event, "utc_at_stream_sample", -1);
      if (hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59 && year >= 2000 && year <= 2099 && doy >= 1 && doy <= 366 &&
          (rate == 16000 || rate == 44100 || rate == 48000) && isfinite(anchor_number) && anchor_number >= 0 && anchor_number <= 9007199254740991.0) {
         anchor = (guint64)anchor_number;
         GDateTime *jan1 = g_date_time_new_utc(year, 1, 1, hour, minute, 0.);
         GDateTime *start = jan1 ? g_date_time_add_days(jan1, doy - 1) : NULL;
         if (jan1) {
            g_date_time_unref(jan1);
         }
         if (!start || g_date_time_get_year(start) != year) {
            if (start) {
               g_date_time_unref(start);
            }
            goto radio_decode_finished;
         }
         gint64 utc_anchor_us = g_date_time_to_unix(start) * G_USEC_PER_SEC;
         g_date_time_unref(start);
         if (rr_radio_time_frames_consecutive(tab->time_last_decode_utc_us, tab->time_last_decode_sample, utc_anchor_us, anchor, rate) &&
             !g_strcmp0(tab->time_station_id, station)) {
            tab->time_consecutive_frames = MIN(3u, tab->time_consecutive_frames + 1);
         } else {
            tab->time_consecutive_frames = 1;
         }
         tab->time_last_decode_utc_us = utc_anchor_us;
         tab->time_last_decode_sample = anchor;
         tab->time_utc_anchor_us = utc_anchor_us;
         g_strlcpy(tab->time_station_id, station, sizeof(tab->time_station_id));
         tab->time_year = year;
         tab->time_day = doy;
         tab->time_hour = hour;
         tab->time_minute = minute;
         tab->time_anchor_sample = anchor;
         tab->time_sample_rate = rate;
         tab->time_have_utc = TRUE;
         char markup[160];
         g_snprintf(markup, sizeof(markup), "<span size='xx-large' weight='bold'>%02d:%02d:00 UTC</span>", hour, minute);
         gtk_label_set_markup(GTK_LABEL(tab->time_clock), markup);
         decode_time_update_clock(tab, anchor + (guint64)rate * 60);
         char detail[200];
         g_snprintf(detail, sizeof(detail), "%d · day %03d · received minute start (decoded after 60 seconds)", year, doy);
         gtk_label_set_text(GTK_LABEL(tab->time_detail), detail);
         gtk_label_set_text(GTK_LABEL(tab->time_status), tab->time_consecutive_frames >= 2
                                                            ? "Two consistent UTC frames · manual approximate sync available"
                                                            : "Decoded UTC · waiting for a second consistent minute before sync");
         gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(tab->time_progress), 1.0);
         gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->time_progress), "60-second BCD frame decoded");
      }
   radio_decode_finished:
      gtk_widget_set_sensitive(tab->time_sync, tab->time_have_utc && tab->time_consecutive_frames >= 2);
      if (tab->time_authorized && tab->time_authorizer && !tab->time_setting &&
          tab->time_consecutive_frames >= 2 && tab->time_have_utc) {
         /* The decoder is approximate: require a recent marker and refuse
          * extreme steps in addition to the two independent minute frames. */
         gint64 realtime = g_get_real_time(), offset = 0;
         if (rr_radio_time_estimate_offset_us(tab->time_utc_anchor_us, tab->time_anchor_sample,
                                               tab->time_last_marker_sample, tab->time_sample_rate,
                                               tab->time_last_marker_mono_us, g_get_monotonic_time(),
                                               realtime, &offset)) {
            if (offset < -INT64_C(86400000000) || offset > INT64_C(86400000000)) {
               gtk_label_set_text(GTK_LABEL(tab->time_system_status),
                   "WWV clock difference exceeds 24 hours; refusing clock change");
            } else {
               char command[80];
               gint64 target_utc = realtime + offset;
               g_snprintf(command, sizeof(command), "SET %" G_GINT64_FORMAT "\n", target_utc);
               GOutputStream *pipe = g_subprocess_get_stdin_pipe(tab->time_authorizer);
               GError *write_error = NULL;
               gsize written = 0;
               tab->time_setting = TRUE;
               tab->time_authorized = FALSE;
               if (g_output_stream_write_all(pipe, command, strlen(command), &written, NULL, &write_error)) {
                  gtk_label_set_text(GTK_LABEL(tab->time_system_status),
                     "Sent WWV time to authorized clock helper; awaiting system result…");
               } else {
                  gtk_label_set_text(GTK_LABEL(tab->time_system_status),
                     "Failed to send WWV time to authorized clock helper");
                  Log(LOG_WARN, "gtk.decoders.time-system", "Clock helper write failed: %s",
                      write_error ? write_error->message : "unknown error");
               }
               g_clear_error(&write_error);
               g_output_stream_close(pipe, NULL, NULL);
            }
         }
      }
   } else if (!strcmp(type, "time.minute_marker")) {
      tab->time_frame_anchor_seconds = dict_get_double(event, "stream_seconds", 0);
      double sample_at = dict_get_double(event, "sample_index", -1);
      if (isfinite(sample_at) && sample_at >= 0 && sample_at <= 9007199254740991.0) {
         tab->time_last_marker_sample = (guint64)sample_at;
         tab->time_last_marker_mono_us = g_get_monotonic_time();
      }
      if (tab->time_have_utc) {
         decode_time_update_clock(tab, (guint64)dict_get_double(event, "sample_index", 0));
      }
      gtk_label_set_text(GTK_LABEL(tab->time_status), "Minute reference detected — receiving 100 Hz UTC BCD data");
      gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(tab->time_progress), 0.0);
      gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->time_progress), "Collecting 60-second frame…");
   } else if (!strcmp(type, "time.marker")) {
      double sample_at = dict_get_double(event, "sample_index", -1);
      if (isfinite(sample_at) && sample_at >= 0 && sample_at <= 9007199254740991.0) {
         tab->time_last_marker_sample = (guint64)sample_at;
         tab->time_last_marker_mono_us = g_get_monotonic_time();
      }
      if (tab->time_have_utc) {
         decode_time_update_clock(tab, tab->time_last_marker_sample);
      }
      double at = dict_get_double(event, "stream_seconds", 0) - tab->time_frame_anchor_seconds;
      if (at > 0 && at < 60 && tab->time_progress) {
         gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(tab->time_progress), at / 60.);
         char progress[90];
         g_snprintf(progress, sizeof(progress), "100 Hz time code · %.0f / 60 seconds", at);
         gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->time_progress), progress);
      }
   } else if (!strcmp(type, "time.frame_rejected")) {
      tab->time_consecutive_frames = 0;
      gtk_widget_set_sensitive(tab->time_sync, FALSE);
      gtk_label_set_text(GTK_LABEL(tab->time_status), "Time code incomplete or inconsistent — awaiting two valid frames");
      gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->time_progress), "No valid BCD lock");
   }
   /* A new minute marker must not clear an already validated radio clock.
    * Manual sync remains usable while the latest PCM marker stays fresh. */
   dict_free(event);
   return TRUE;
}

static void decode_received(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_local_modem_decode_t)) {
      return;
   }
   const rr_local_modem_decode_t *d = message->payload;
   /* Local PSK uses the modem terminal; remote text has no local PTY. */
   if (!g_ascii_strcasecmp(d->engine, "psk") && d->slot <= RR_LOCAL_MODEM_MAX) {
      return;
   }
   decode_tab_t *tab = decode_tab_for(d);

   if (!tab) {
      return;
   }
   if (!g_ascii_strcasecmp(d->engine, "time")) {
      decode_time_event(tab, d);
      return;
   }
   if (!g_ascii_strcasecmp(d->engine, "hell")) {
      if (g_str_has_prefix(d->line, "HELL_BEGIN ")) {
         decoder_image_origin_capture(&tab->hell_origin, d, "FeldHell");
         decode_hell_begin(tab, d->line + 11);
         return;
      }
      if (g_str_has_prefix(d->line, "HELL_COLUMN ")) {
         decode_hell_column(tab, d->line + 12);
         return;
      }
      if (g_str_has_prefix(d->line, "HELL_END ")) {
         if (tab->hell_pix && tab->hell_columns >= 80) {
            decoder_archive_image("FeldHell", tab->hell_pix, &tab->hell_origin);
         }
         tab->hell_image = NULL;
         g_clear_object(&tab->hell_pix);
         return;
      }
      return; /* This decoder produces pixels, never OCR or text guesses. */
   }
   if (!g_ascii_strcasecmp(d->engine, "wefax")) {
      if (g_str_has_prefix(d->line, "WEFAX_BEGIN ")) {
         decoder_image_origin_capture(&tab->wefax_origin, d, "WEFAX");
         decode_wefax_begin(tab, d->line + 12);
         return;
      }
      if (g_str_has_prefix(d->line, "WEFAX_LINE ")) {
         decode_wefax_line(tab, d->line + 11);
         return;
      }
      if (g_str_has_prefix(d->line, "WEFAX_END ")) {
         unsigned long id = 0;
         unsigned rows = 0, informative = 0;
         char confidence[16] = {0};
         int parsed = sscanf(d->line + 10, "%lu %u %u %15s", &id, &rows, &informative, confidence);
         /* The worker's "candidate" means raster activity only, NOT
          * confirmed APT synchronization. Never archive unverified noise. */
         if (parsed == 4 && id == tab->wefax_id && !strcmp(confidence, "candidate") && rows >= 20 && informative >= 6 && tab->wefax_full &&
             tab->wefax_rows >= 20) {
            unsigned height = MIN(rows, tab->wefax_rows);
            GdkPixbuf *crop = gdk_pixbuf_new_subpixbuf(tab->wefax_full, 0, 0, (int)tab->wefax_width, (int)MIN(height, tab->wefax_height));
            if (crop) {
               decoder_archive_image("WEFAX", crop, &tab->wefax_origin);
               g_object_unref(crop);
            }
         } else {
            g_message("WEFAX raster not archived: APT not confirmed; %u lines, %u varied lines", rows, informative);
         }
         tab->wefax_image = NULL;
         g_clear_object(&tab->wefax_pix);
         g_clear_object(&tab->wefax_full);
         return;
      }
   }
   if (!g_ascii_strcasecmp(d->engine, "sstv")) {
      if (g_str_has_prefix(d->line, "SSTV_LEVEL ")) {
         double rms = -120., peak = -120., clips = 0.;
         int used = 0;
         if (sscanf(d->line + 11, "%lf %lf %lf %n", &rms, &peak, &clips, &used) == 3 && !d->line[11 + used] && isfinite(rms) && isfinite(peak) &&
             isfinite(clips)) {
            if (tab->sstv_level) {
               gtk_level_bar_set_value(GTK_LEVEL_BAR(tab->sstv_level), CLAMP(rms, -60., 0.));
            }
            if (tab->sstv_level_text) {
               const char *quality = clips >= .1 ? "CLIPPING" : peak > -3. ? "Hot" : rms < -42. ? "Very quiet" : rms < -32. ? "Quiet" : "Signal present";
               char label[128];
               g_snprintf(label, sizeof(label), "RMS %.0f dBFS / peak %.0f dBFS — %s", rms, peak, quality);
               gtk_label_set_text(GTK_LABEL(tab->sstv_level_text), label);
            }
         }
         return;
      }
      if (g_str_has_prefix(d->line, "SSTV_PROGRESS ")) {
         unsigned long id = 0;
         unsigned rows = 0, height = 0;
         int used = 0;
         if (sscanf(d->line + 14, "%lu %u %u %n", &id, &rows, &height, &used) == 3 && !d->line[14 + used] && id == tab->sstv_id && height == tab->sstv_height &&
             height > 0 && rows <= height && tab->sstv_progress) {
            unsigned percent = (unsigned)((uint64_t)rows * 100 / height);
            char label[96];
            g_snprintf(label, sizeof(label), "%u / %u lines (%u%%)", rows, height, percent);
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(tab->sstv_progress), (double)rows / height);
            gtk_progress_bar_set_text(GTK_PROGRESS_BAR(tab->sstv_progress), label);
         }
         return;
      }
      if (g_str_has_prefix(d->line, "SSTV_ERROR ")) {
         tab->sstv_failed = TRUE;
         if (tab->sstv_status) {
            gtk_label_set_text(GTK_LABEL(tab->sstv_status), d->line + 11);
         }
         return;
      }
      if (g_str_has_prefix(d->line, "SSTV_BEGIN ")) {
         decoder_image_origin_capture(&tab->sstv_origin, d, "SSTV");
         decode_sstv_begin(tab, d->line + 11);
         return;
      }
      if (g_str_has_prefix(d->line, "SSTV_LINE ")) {
         decode_sstv_line(tab, d->line + 10);
         return;
      }
      if (g_str_has_prefix(d->line, "SSTV_END ")) {
         /* VIS and substantial decoded line coverage are required. Partial
          * stalled frames are kept in visual scrollback, not Downloads. */
         if (!tab->sstv_failed && tab->sstv_full && tab->sstv_height && tab->sstv_rows * 10 >= tab->sstv_height * 9) {
            decoder_archive_image("SSTV", tab->sstv_full, &tab->sstv_origin);
         }
         tab->sstv_image = NULL;
         g_clear_object(&tab->sstv_pix);
         g_clear_object(&tab->sstv_full);
         if (tab->sstv_status && !tab->sstv_failed) {
            gtk_label_set_text(GTK_LABEL(tab->sstv_status), "SSTV image complete. Listening for the next VIS header.");
         }
         return;
      }
      /* Never interpret a server-controlled filename as a local image. */
      if (g_str_has_prefix(d->line, "SSTV_IMAGE ")) {
         return;
      }
   }
   char *body = NULL;
   gchar *prefix = decode_format_line(d, &body);
   decoder_archive_text_event(d, body);
   gboolean cq = g_ascii_strncasecmp(body, "CQ ", 3) == 0;
   gboolean highlight = decode_has_call(body, decode_highlight_call);
   gboolean watched = decode_watch_matches(d, body);
   GtkWidget *row = gtk_list_box_row_new();
   g_object_set_data_full(G_OBJECT(row), "rr-decoded-text", g_strdup(body), g_free);
   GtkStyleContext *style = gtk_widget_get_style_context(row);

   /* The row counter continues across pruning; 1000 retained rows means zebra parity remains stable while the oldest entries are dropped. */
   if (tab->rows & 1) {
      gtk_style_context_add_class(style, "rr-modem-odd");
   }

   if (highlight) {
      gtk_style_context_add_class(style, "rr-modem-highlight");
   }

   if (watched) {
      gtk_style_context_add_class(style, "rr-modem-watched");
   }

   if (cq) {
      gtk_style_context_add_class(style, "rr-modem-cq");
   }
   GtkWidget *label = gtk_label_new(NULL);
   gchar *escaped_prefix = g_markup_escape_text(prefix, -1);
   gchar *escaped_body = g_markup_escape_text(body, -1);
   gboolean reply = strstr(body, "RR73") != NULL || strstr(body, " 73") != NULL;
   gboolean report = !reply && (strstr(body, " -") != NULL || strstr(body, " R-") != NULL);
   const char *message_style = watched     ? "foreground='#241e08' weight='bold'"
                               : highlight ? "foreground='#241e08'"
                               : cq        ? "foreground='#159c72' weight='bold'"
                               : reply     ? "foreground='#ae8200'"
                               : report    ? "foreground='#3686d0'"
                                           : "";
   gchar *markup = g_strdup_printf("<span alpha='75%%'>%s</span><span %s>%s</span>", escaped_prefix, message_style, escaped_body);
   gtk_label_set_markup(GTK_LABEL(label), markup);
   gtk_label_set_xalign(GTK_LABEL(label), 0);
   gtk_label_set_selectable(GTK_LABEL(label), TRUE);
   gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
   gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
   gtk_widget_set_halign(label, GTK_ALIGN_FILL);
   gtk_widget_set_margin_start(label, 8);
   gtk_widget_set_margin_end(label, 8);
   gtk_widget_set_margin_top(label, 2);
   gtk_widget_set_margin_bottom(label, 2);
   gtk_style_context_add_class(gtk_widget_get_style_context(label), "rr-modem-decode-label");
   gtk_widget_set_tooltip_text(label, body);
   gtk_container_add(GTK_CONTAINER(row), label);
   gtk_list_box_insert(GTK_LIST_BOX(tab->list), row, -1);
   gtk_widget_show_all(row);

   if (++tab->rows > 1000) {
      GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(tab->list), 0);

      if (first) {
         gtk_widget_destroy(GTK_WIDGET(first));
      }
      /* Keep total count for stable alternating parity. */
   }

   if (tab->follow && !tab->follow_idle) {
      tab->follow_idle = g_idle_add(decode_follow_idle, tab);
   }
   g_free(markup);
   g_free(escaped_body);
   g_free(escaped_prefix);
   g_free(prefix);
   g_free(body);
}

static void decode_remote_reset(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(unsigned)) {
      return;
   }
   unsigned slot = *(const unsigned *)message->payload;
   if (slot <= RR_LOCAL_MODEM_MAX || slot > RR_DECODER_TABS) {
      return;
   }
   decode_tab_t *tab = &decode_tabs[slot - 1];
   if (tab->page) {
      gtk_widget_destroy(tab->page);
   }
}

static void decode_snapshot_received(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_local_modem_snapshot_t)) {
      return;
   }
   const rr_local_modem_snapshot_t *snapshot = message->payload;

   for (unsigned i = 0; i < RR_LOCAL_MODEM_MAX; i++) {
      const rr_local_modem_entry_t *entry = &snapshot->entries[i];

      if (!entry->running || !entry->engine[0]) {
         rr_gtk_modem_terminal_sync(entry);
         if (decode_tabs[i].page) {
            gtk_widget_destroy(decode_tabs[i].page);
         }
         continue;
      }
      rr_gtk_modem_terminal_sync(entry);
      if (!g_ascii_strcasecmp(entry->engine, "psk")) {
         if (decode_tabs[i].page) {
            gtk_widget_destroy(decode_tabs[i].page);
         }
         continue;
      }
      rr_local_modem_decode_t sample = {.slot = entry->slot};
      g_strlcpy(sample.engine, entry->engine, sizeof(sample.engine));
      g_strlcpy(sample.source, entry->source, sizeof(sample.source));
      decode_tab_t *tab = decode_tab_for(&sample);
      if (tab && tab->compose) {
         /* Hide the whole composer when TX is disabled; a later snapshot
          * can reveal it without recreating the decoder tab or losing RX. */
         gtk_widget_set_visible(tab->tx_box, entry->tx_enabled);
         gtk_widget_set_visible(tab->tx_status, entry->tx_enabled);
         gtk_widget_set_sensitive(tab->compose, entry->tx_enabled);
         gtk_widget_set_sensitive(tab->send, entry->tx_enabled);
         if (tab->tx_status) {
            if (!entry->tx_enabled) {
               gtk_label_set_text(GTK_LABEL(tab->tx_status), "TX disabled; enable in Routing and connect TX audio + PTT");
            } else {
               char prefix[32];
               g_snprintf(prefix, sizeof(prefix), "Modem %u ", entry->slot);
               if (g_str_has_prefix(snapshot->status, prefix)) {
                  gtk_label_set_text(GTK_LABEL(tab->tx_status), snapshot->status);
               } else if (g_str_has_prefix(gtk_label_get_text(GTK_LABEL(tab->tx_status)), "TX disabled")) {
                  gtk_label_set_text(GTK_LABEL(tab->tx_status), "Ready to request TX (requires audio/PTT routes and authorization)");
               }
            }
         }
      }
   }
}


/* Every async read pins its process identity; a canceled read must never
 * consume responses or change controls for a later sync using this tab. */
typedef struct {
   decode_tab_t *tab;
   GSubprocess *process;
} decoder_system_read_t;
static void decoder_system_sync_read(decode_tab_t *tab) {
   decoder_system_read_t *context=g_new0(decoder_system_read_t,1);
   context->tab=tab;
   context->process=g_object_ref(tab->time_authorizer);
   g_data_input_stream_read_line_async(tab->time_authorizer_output,G_PRIORITY_DEFAULT,
                                        tab->time_authorizer_cancel,decoder_system_sync_response,context);
}
static void decoder_system_read_free(decoder_system_read_t *context) {
   g_object_unref(context->process);
   g_free(context);
}
/* pkexec prompts immediately on click; after READY the helper remains
 * blocked until a fresh radio decode is available. No shell is involved. */
static void decoder_system_sync_response(GObject *source, GAsyncResult *result, gpointer data) {
   decoder_system_read_t *context=data;
   decode_tab_t *tab=context->tab;
   GError *error = NULL;
   gsize length = 0;
   char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, &length, &error);
   if (!tab->time_system_status || tab->time_authorizer != context->process ||
       !tab->time_authorizer_cancel || g_cancellable_is_cancelled(tab->time_authorizer_cancel)) {
      g_clear_error(&error);
      g_free(line);
      decoder_system_read_free(context);
      return;
   }
   if (line && !strcmp(line, "READY") && !tab->time_setting) {
      tab->time_authorized = TRUE;
      gtk_label_set_text(GTK_LABEL(tab->time_system_status),
          "Authorized. Waiting for next consistent WWV UTC frame and fresh second marker.");
      Log(LOG_INFO, "gtk.decoders.time-system", "WWV clock helper authorized; waiting for fresh time decode");
      decoder_system_sync_read(tab);
      g_free(line);
      decoder_system_read_free(context);
      return;
   }
   if (line && !strcmp(line, "OK")) {
      gtk_label_set_text(GTK_LABEL(tab->time_system_status),
          "System clock set from WWV estimate (RF/SDR delay uncalibrated).");
      Log(LOG_INFO, "gtk.decoders.time-system", "System clock update succeeded");
   } else {
      char *status = g_strdup_printf("System clock unchanged: %s",
          line ? line : error ? error->message : "authorization denied or helper exited");
      gtk_label_set_text(GTK_LABEL(tab->time_system_status), status);
      Log(LOG_WARN, "gtk.decoders.time-system", "%s", status);
      g_free(status);
   }
   tab->time_authorized = FALSE;
   tab->time_setting = FALSE;
   gtk_widget_set_sensitive(tab->time_system_sync, TRUE);
   gtk_widget_set_sensitive(tab->time_system_relinquish, FALSE);
   g_clear_object(&tab->time_authorizer_output);
   g_clear_object(&tab->time_authorizer_cancel);
   g_clear_object(&tab->time_authorizer);
   g_clear_error(&error);
   g_free(line);
   decoder_system_read_free(context);
}

/* The only elevated process belongs to this specific decoder tab.
 * Revoke its ability to change the clock by terminating it immediately.
 * The dedicated policy uses auth_admin (not auth_admin_keep), so no temporary
 * authorization for this action is retained by our default policy. */
static void decoder_system_relinquish_clicked(GtkButton *button, gpointer data) {
   (void)button;
   decode_tab_t *tab = data;
   if (!tab || !tab->time_authorizer || !tab->time_system_status) return;
   gboolean setting = tab->time_setting;
   tab->time_authorized = FALSE;
   tab->time_setting = FALSE;
   if (tab->time_authorizer_cancel) g_cancellable_cancel(tab->time_authorizer_cancel);
   g_subprocess_force_exit(tab->time_authorizer);
   g_clear_object(&tab->time_authorizer_output);
   g_clear_object(&tab->time_authorizer_cancel);
   g_clear_object(&tab->time_authorizer);
   gtk_widget_set_sensitive(tab->time_system_sync, TRUE);
   gtk_widget_set_sensitive(tab->time_system_relinquish, FALSE);
   gtk_label_set_text(GTK_LABEL(tab->time_system_status),
       setting ? "Clock helper terminated; a previously submitted clock update may already have completed."
               : "Clock sync disarmed; privileged clock helper terminated.");
   Log(LOG_INFO, "gtk.decoders.time-system",
       "Operator relinquished WWV system-clock helper; %s",
       setting ? "clock update was already submitted" : "no clock update submitted");
}

static void decoder_system_sync_clicked(GtkButton *button, gpointer data) {
   decode_tab_t *tab = data;
   if (!tab || !tab->time_system_status || tab->time_authorizer) return;
   GtkWidget *confirm = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL,
       GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Set system time from WWV/WWVH?");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(confirm),
       "Remote SDR buffering and network latency can cause 100–5,000 ms or "
       "MORE of clock error, with no reliable upper bound. This is not "
       "precision time synchronization.\n\n"
       "Authorizing now allows one automatic OS clock change on the next "
       "consistent radio-time decode. The whole computer will be affected.");
   gtk_dialog_add_buttons(GTK_DIALOG(confirm), "_Cancel", GTK_RESPONSE_CANCEL,
                          "_Authorize and arm", GTK_RESPONSE_ACCEPT, NULL);
   gint response = gtk_dialog_run(GTK_DIALOG(confirm));
   gtk_widget_destroy(confirm);
   if (response != GTK_RESPONSE_ACCEPT) return;
   GError *error = NULL;
   tab->time_authorizer = g_subprocess_new(
       G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
       &error, "/usr/bin/pkexec", "/usr/libexec/rustyrig/rr-time-set-helper", NULL);
   if (!tab->time_authorizer) {
      char *status = g_strdup_printf("Clock authorization unavailable: %s",
                                    error ? error->message : "pkexec not installed");
      gtk_label_set_text(GTK_LABEL(tab->time_system_status), status);
      Log(LOG_WARN, "gtk.decoders.time-system", "%s", status);
      g_free(status);
      g_clear_error(&error);
      return;
   }
   gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);
   gtk_widget_set_sensitive(tab->time_system_relinquish, TRUE);
   tab->time_authorizer_cancel = g_cancellable_new();
   tab->time_authorizer_output = g_data_input_stream_new(g_subprocess_get_stdout_pipe(tab->time_authorizer));
   gtk_label_set_text(GTK_LABEL(tab->time_system_status), "Requesting Polkit authorization now…");
   Log(LOG_INFO, "gtk.decoders.time-system", "Operator requested one-shot WWV system clock sync");
   decoder_system_sync_read(tab);
}

/* Explicit operator adjustment; unverified radio ticks never set this value. */
static void decoder_time_offset_apply(int offset_ms) {
   rr_local_modem_request_t request = {.action = RR_LOCAL_MODEM_SET_TIME_OFFSET};
   request.time_offset_ms = offset_ms;
   rr_local_modem_request(&request);
}

/* Manual client-only sync. This deliberately does not claim a calibrated
 * capture-to-UTC delay or request privileged changes to the OS clock. */
static void decoder_time_sync_clicked(GtkButton *button, gpointer data) {
   (void)button;
   decode_tab_t *tab = data;
   if (!tab || !tab->time_have_utc || tab->time_consecutive_frames < 2) {
      return;
   }
   gint64 offset_us = 0;
   if (!rr_radio_time_estimate_offset_us(tab->time_utc_anchor_us, tab->time_anchor_sample, tab->time_last_marker_sample, tab->time_sample_rate,
                                         tab->time_last_marker_mono_us, g_get_monotonic_time(), g_get_real_time(), &offset_us)) {
      gtk_label_set_text(GTK_LABEL(tab->time_status), "Radio timing observation is stale; wait for fresh second markers");
      return;
   }
   gint64 offset_ms = offset_us >= 0 ? (offset_us + 500) / 1000 : -((-offset_us + 500) / 1000);
   if (offset_ms < -30000 || offset_ms > 30000) {
      char message[224];
      g_snprintf(message, sizeof(message),
                 "Estimated difference %+.1f s exceeds +/-30 s client limit; "
                 "correct the OS clock separately.",
                 offset_us / 1e6);
      gtk_label_set_text(GTK_LABEL(tab->time_status), message);
      return;
   }
   decoder_time_offset_apply((int)offset_ms);
   char message[224];
   g_snprintf(message, sizeof(message), "Applied approximate client offset %+" G_GINT64_FORMAT " ms (uncalibrated SDR delay; OS clock unchanged)", offset_ms);
   gtk_label_set_text(GTK_LABEL(tab->time_status), message);
}

void gtk_decoder_view_init(GtkWidget *notebook, GtkWidget *toolbar) {
   decode_notebook = notebook;
   rr_gtk_map_init();
   GtkWidget *highlight_call = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(highlight_call), "My callsign");
   gtk_entry_set_width_chars(GTK_ENTRY(highlight_call), 13);
   char *stored_call = rrclient_database_setting_get("modem.my_callsign");
   if (stored_call) {
      g_strlcpy(decode_highlight_call, stored_call, sizeof(decode_highlight_call));
      gtk_entry_set_text(GTK_ENTRY(highlight_call), decode_highlight_call);
      g_free(stored_call);
   }
   gtk_widget_set_tooltip_text(highlight_call, "Highlight this callsign and emit watch.callsign events for scripts; saved across restarts");
   g_signal_connect(highlight_call, "changed", G_CALLBACK(decode_set_call), NULL);
   gtk_box_pack_start(GTK_BOX(toolbar), highlight_call, FALSE, FALSE, 0);
   /* Each decoder creates its own decode subtab on its first event. */
   decode_token = event_on_message_domain_token(RR_LOCAL_MODEM_DECODE, decode_received, NULL, "gtk");
   decoder_graph_token = event_on_message_domain_token(RRCLIENT_AUDIO_GRAPH_RESULT, decoder_graph_received, NULL, "gtk");
   decode_reset_token = event_on_message_domain_token(RR_LOCAL_MODEM_REMOTE_RESET, decode_remote_reset, NULL, "gtk");
   decode_snapshot_token = event_on_message_domain_token(RR_LOCAL_MODEM_RESULT, decode_snapshot_received, NULL, "gtk");
   rr_local_modem_request_t request = {.action = RR_LOCAL_MODEM_SNAPSHOT};
   rr_local_modem_request(&request);
   GtkCssProvider *css = gtk_css_provider_new();
   gtk_css_provider_load_from_data(css,
                                   "row.rr-modem-odd { background-image: none; background-color: alpha(@theme_fg_color, 0.18); }"
                                   "label.rr-modem-decode-label { font-family: monospace; }"
                                   "row.rr-modem-highlight, row.rr-modem-highlight.rr-modem-odd {"
                                   " background-image: none; background-color: #ffe073; }"
                                   "row.rr-modem-highlight label { color: #241e08; }"
                                   "row.rr-modem-watched, row.rr-modem-watched.rr-modem-odd,"
                                   "row.rr-modem-watched.rr-modem-highlight {"
                                   " background-image: none; background-color: #ffac36; }"
                                   "row.rr-modem-watched label { color: #241e08; }",
                                   -1, NULL);
   gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
   g_object_unref(css);
}

void gtk_decoder_view_shutdown(void) {
   rr_gtk_map_shutdown();
   if (decode_token) {
      event_off_token(decode_token);
   }

   if (decode_snapshot_token) {
      event_off_token(decode_snapshot_token);
   }
   if (decoder_graph_token) {
      event_off_token(decoder_graph_token);
      decoder_graph_token = 0;
   }
   g_clear_pointer(&decoder_graph_snapshot, g_free);
   if (decode_reset_token) {
      event_off_token(decode_reset_token);
   }
   decode_token = decode_snapshot_token = decode_reset_token = 0;
   /* The terminal notebook still owns decoder pages: destroy them before
    * clearing the state, so row follow-idles are cancelled by page teardown. */
   for (unsigned i = 0; i < RR_DECODER_TABS; i++) {
      if (decode_tabs[i].page) {
         gtk_widget_destroy(decode_tabs[i].page);
      }
   }
   memset(decode_tabs, 0, sizeof(decode_tabs));
   decode_notebook = NULL;
}

void gtk_decoders_show(void) {
   gtk_audio_graph_present();
}
void gtk_decoders_shutdown(void) {
   gtk_decoder_view_shutdown();
}
