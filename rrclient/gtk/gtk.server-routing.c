#include <rrclient/gtk.status-log.h>
// SPDX-License-Identifier: GPL-2.0-only
#include <librustyui/patchbay.h>
#include <librustyui/patchbay.history.h>
#include <librustyui/gtk.patchbay.history.h>
#include <librustyui/patchbay.group.h>
#include <librustyui/patchbay.menu.h>
#include <librustyui/patchbay.arrange.h>
#include <librustyui/patchbay.style.h>
#include <librustyui/gtk.patchbay.page.h>
#include <librustyui/gtk.patchbay.owner.h>
#include <librustyui/gtk.patchbay.wire-info.h>
#include <librustyui/gtk.patchbay.controls.h>
#include <librustyaxe/config.h>
#include <librustyaxe/logger.h>
#include <librustyscript/signal.gate.h>
#include "gtk.toolbar-icons.h"
/* Server-owned graph configuration editor. Uses the same validated neutral
 * graph snapshot as the client and the existing admin request transport.
 * Deliberately does not expose a GTK-thread path to physical PTT. */
#include "gtk.server-routing.h"
#include "gtk.confirm.h"
#include "gtk.admin.command.h"
#include "gtk.control-graph.h"
#include "gtk.freqentry.h"
#include "gtk.graph.h"
#include "gtk.audio-routing.h"
#include "gtk.wire-sag.h"
#include "gtk.canvas-marks.h"
#include <rrclient/database.h>
#include <rrclient/hotkeys.h>
#include "gtk.hotkey.h"
#include <rrclient/rig.group.h>
#include <rrclient/connman.h>
#include <rrclient/rooms.h>
#include <rrclient/control.graph.h>
#include <rrclient/audio.route.model.h>
#include <rustyrig/audio-device-uri.h>
#include <glib.h>
#include <string.h>
#include <math.h>

static GtkWidget *server_entry, *editor, *status, *revision_label, *save_button;
static gulong server_changed_handler;
static const char *routing_mesh_owner(void);
static gboolean routing_admin_command_event(GtkWidget *label, const char *profile,
                                             const char *command, const char *tail,
                                             const char *target, dict *fields);
static GtkWidget *control_preview;
static const char *selected(void);
static gboolean pipeline_result(const char *action, dict *row, const char *profile);
static void set_status(const char *message);
static void rig_visual_menu(GtkWidget *menu, const char *node);
static GtkWidget *audio_append_wire_actions(GtkWidget *menu, guint node);
static void audio_wire_choices_append(GtkWidget *wires, GPtrArray *choices);
static void audio_arrange_menu(GtkWidget *menu);

/* Server PCM graph state is staged in the v5 document, not in local
 * audio-engine widgets. Only an authenticated, revisioned Save mutates rrserver. */
static GtkWidget *audio_canvas, *audio_status, *audio_revision_label, *audio_save_button;
static GtkWidget *audio_add_button, *audio_add_page_button, *audio_edit_page_button;
static void audio_add_controls_update(void);
static GtkWidget *audio_pages_combo;
static unsigned audio_active_page = 1;
static gboolean audio_add_at_cursor;
static double audio_add_x, audio_add_y;
static gboolean audio_page_refilling;
static void audio_size_canvas(void);
static guint audio_trunk_base(void);
static void audio_page_fill(unsigned wanted);
static GtkWidget *audio_zoom_slider;
static gboolean audio_snap_enabled;
static gboolean server_auto_place_enabled = TRUE;
static gboolean server_auto_route_enabled = TRUE;
static gboolean server_show_inactive_blocks = TRUE;
#define SERVER_SHOW_INACTIVE_KEY "server.audio.show-inactive-blocks"
#define SERVER_AUTO_PLACE_KEY "server.audio.auto-placement"
#define SERVER_AUTO_ROUTE_KEY "server.audio.auto-route-new-rx"
/* Keep unsaved local graph edits when a new SDR is added/removed remotely. */
static gboolean audio_sdr_refresh_preserve_draft;
static void audio_sdr_refresh_graph(void);
static double audio_zoom = 1.;
static RRMarks *server_marks;
static GtkWidget *server_annotation_tools;
static gboolean server_annotations_visible = TRUE;
/* Must precede the annotation persistence helpers. */
static char audio_profile[128];
static char audio_owner[37];
/* Local presentation state is scoped by immutable mesh identity.
 * Preserve existing profile keys for directly connected servers. */
static const char *audio_view_identity(void) {
   return *audio_owner ? audio_owner : audio_profile;
}
static char *audio_last_status;
static void audio_status_set(const char *message);
/* Route the existing UI status messages to the normal client log, without
 * flooding it with identical progress text on repeated redraw/refresh. */
static void audio_status_set(const char *message) {
   const char *value=message?message:"";
   if (audio_status && GTK_IS_LABEL(audio_status))
      gtk_label_set_text(GTK_LABEL(audio_status),value);
   if (g_strcmp0(audio_last_status,value)) {
      gboolean problem=g_strrstr(value,"Invalid") || g_strrstr(value,"invalid") ||
         g_strrstr(value,"failed") || g_strrstr(value,"Failed") ||
         g_strrstr(value,"rejected") || g_strrstr(value,"Rejected") ||
         g_strrstr(value,"Unable") || g_strrstr(value,"Cannot") ||
         g_strrstr(value,"Could not") || g_strrstr(value,"not active") ||
         g_strrstr(value,"error") || g_strrstr(value,"Error");
      Log(problem?LOG_WARN:LOG_INFO,"gtk.server-routing",
          "SrvRouting [%s]: %s",audio_profile[0]?audio_profile:"no server",value);
      g_free(audio_last_status);
      audio_last_status=g_strdup(value);
   }
}

/* A queued admin command is not a server acknowledgment. Keep the GTK status
 * tied to a server result and surface a missing reply rather than leaving
 * "awaiting response" on screen forever. */
static char audio_pending_kind[24], audio_pending_profile[128];
static guint audio_pending_timer;
static gboolean audio_loaded;
static guint audio_fetch_timer, audio_fetch_serial;
static char audio_fetch_profile[128], audio_fetch_owner[37];
static void audio_fetch_stop(void) {
   if (audio_fetch_timer) {
      g_source_remove(audio_fetch_timer);
      audio_fetch_timer = 0;
   }
}
static gboolean audio_fetch_timed_out(gpointer user) {
   if (GPOINTER_TO_UINT(user) != audio_fetch_serial)
      return G_SOURCE_REMOVE;
   audio_fetch_timer = 0;
   if (!audio_loaded && !g_strcmp0(audio_profile, audio_fetch_profile) &&
       !g_strcmp0(audio_owner, audio_fetch_owner) &&
       !g_strcmp0(selected(), audio_fetch_profile))
      audio_status_set("Server PCM graph request timed out. Check selected mesh node and server logs; click Refresh to retry.");
   return G_SOURCE_REMOVE;
}
/* The second dialog belongs to one acknowledged Add Rig, never to the
 * first rig in the catalog or a subsequently selected server. */
static char audio_add_card_alias[64], audio_add_card_profile[128];
static char audio_add_card_uuid[64];
static guint audio_add_card_page, audio_add_card_timer;
static gint64 audio_add_card_deadline;
static void audio_add_card_clear(void) {
   if (audio_add_card_timer) {
      g_source_remove(audio_add_card_timer);
      audio_add_card_timer = 0;
   }
   audio_add_card_alias[0] = audio_add_card_profile[0] = audio_add_card_uuid[0] = 0;
   audio_add_card_page = 0;
   audio_add_card_deadline = 0;
}
static char *audio_pending_snapshot;
static gboolean audio_live_apply_enabled;
static GtkWidget *server_live_apply_toggle;
static gboolean audio_pending_timed_out(gpointer unused) {
   (void)unused;
   audio_pending_timer = 0;
   if (!strcmp(audio_pending_kind, "backend")) {
      audio_add_card_clear();
   }
   if (audio_live_apply_enabled && !g_strcmp0(audio_pending_kind, "routing") &&
       GTK_IS_TOGGLE_BUTTON(server_live_apply_toggle))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_live_apply_toggle), FALSE);
   if (*audio_pending_kind && audio_status && !g_strcmp0(audio_profile, audio_pending_profile) &&
       !g_strcmp0(selected(), audio_pending_profile)) {
      audio_status_set(
         !g_strcmp0(audio_pending_kind, "backend")
            ? "No rig/backend result from rrserver yet. Check server logs; Refresh to confirm the live rig catalog."
            : "No graph-apply result from rrserver yet. The edit may have been saved; check server logs before retrying Apply.");
   }
   audio_pending_kind[0] = 0;
   g_clear_pointer(&audio_pending_snapshot, g_free);
   return G_SOURCE_REMOVE;
}
static void audio_pending_stop(const char *kind) {
   if (kind && g_strcmp0(kind, audio_pending_kind))
      return;
   if (audio_pending_timer) {
      g_source_remove(audio_pending_timer);
      audio_pending_timer = 0;
   }
   audio_pending_kind[0] = 0;
   g_clear_pointer(&audio_pending_snapshot, g_free);
}
static void audio_pending_start(const char *kind) {
   audio_pending_stop(NULL);
   g_strlcpy(audio_pending_profile, audio_profile, sizeof(audio_pending_profile));
   g_strlcpy(audio_pending_kind, kind, sizeof(audio_pending_kind));
   /* Live hardware/backend reloads may outlast the network round trip.
    * This only affects feedback; the server remains authoritative. */
   audio_pending_timer = g_timeout_add_seconds(15, audio_pending_timed_out, NULL);
}
static void server_marks_save(void) {
   if (!server_marks || !*audio_profile) {
      return;
   }
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, audio_view_identity(), -1);
   char *key = g_strdup_printf("server.audio.annotations.%s.page.%u", hash, audio_active_page);
   char *snapshot = rr_marks_dump(server_marks);
   rrclient_database_setting_set(key, snapshot);
   g_free(snapshot);
   g_free(key);
   g_free(hash);
}
static void server_marks_reload(void) {
   if (!server_marks || !*audio_profile) {
      return;
   }
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, audio_view_identity(), -1);
   char *key = g_strdup_printf("server.audio.annotations.%s.page.%u", hash, audio_active_page);
   char *snapshot = rrclient_database_setting_get(key);
   /* Migrate the old single-page server annotation layer to Page 1. */
   if (!snapshot && audio_active_page == 1) {
      char *legacy = g_strdup_printf("server.audio.annotations.%s", hash);
      snapshot = rrclient_database_setting_get(legacy);
      g_free(legacy);
   }
   if (snapshot) {
      (void)rr_marks_load(server_marks, snapshot);
   } else {
      GPtrArray *empty = g_ptr_array_new_with_free_func(rr_mark_free);
      g_ptr_array_unref(server_marks->items);
      server_marks->items = empty;
      server_marks->active = NULL;
   }
   g_free(snapshot);
   g_free(key);
   g_free(hash);
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void server_marks_changed(gpointer unused) {
   (void)unused;
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void server_annotations_set_visible(gboolean visible) {
   server_annotations_visible = visible;
   if (!visible && server_marks) {
      rr_marks_release(server_marks);
      server_marks->tool = RR_MARK_SELECT;
   }
   rrclient_database_setting_set("server.audio.annotation-tools-visible", visible ? "true" : "false");
}
static void server_mark_edit_label(RRMark *mark) {
   GtkWidget *dialog = gtk_dialog_new_with_buttons(mark->kind == RR_MARK_GROUP ? "Section title" : "Text note", NULL, GTK_DIALOG_MODAL, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 240);
   gtk_entry_set_text(GTK_ENTRY(entry), mark->text ? mark->text : "");
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      rr_marks_checkpoint(server_marks);
      g_free(mark->text);
      mark->text = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
      server_marks_save();
      server_marks_changed(NULL);
   }
   gtk_widget_destroy(dialog);
}
static gboolean server_mark_press(GdkEventButton *event) {
   if (!server_annotations_visible || !server_marks || event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   double x = event->x / audio_zoom, y = event->y / audio_zoom;
   if (event->type == GDK_2BUTTON_PRESS && server_marks->tool == RR_MARK_SELECT) {
      for (gint i = (gint)server_marks->items->len - 1; i >= 0; i--) {
         RRMark *mark = g_ptr_array_index(server_marks->items, i);
         if ((mark->kind == RR_MARK_LABEL || mark->kind == RR_MARK_GROUP) && rr_mark_hit(mark, x, y, 8.)) {
            server_mark_edit_label(mark);
            return TRUE;
         }
      }
   }
   gboolean clicked = rr_marks_press(server_marks, x, y, (event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)) != 0);
   if (clicked) {
      server_marks_save();
   }
   return clicked;
}
static gboolean server_mark_motion(GdkEventMotion *event) {
   return server_annotations_visible && server_marks && server_marks->dragging &&
          rr_marks_motion(server_marks, event->x / audio_zoom, event->y / audio_zoom, (event->state & GDK_SHIFT_MASK) != 0);
}
static gboolean server_mark_release(GdkEventButton *event) {
   if (!server_annotations_visible || !server_marks || !server_marks->dragging || event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   rr_marks_release(server_marks);
   server_marks_save();
   return TRUE;
}

static GtkWidget *audio_wire_sag_spin;
static gulong audio_wire_sag_handler;
static GtkWidget *audio_shadow_spins[4], *audio_shadows_enabled;
static gboolean audio_shadow_updating;
static void audio_shadows_enabled_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   if (!audio_shadow_updating)
      rr_gtk_routing_shadows_enabled_set(gtk_toggle_button_get_active(toggle));
}
void gtk_server_routing_shadows_enabled_sync(gboolean enabled) {
   audio_shadow_updating = TRUE;
   if (GTK_IS_TOGGLE_BUTTON(audio_shadows_enabled))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(audio_shadows_enabled), enabled);
   audio_shadow_updating = FALSE;
   if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
}
static void audio_wire_sag_changed(GtkSpinButton *, gpointer);
static void audio_shadows_changed(GtkSpinButton *spin, gpointer unused) {
   (void)spin; (void)unused;
   if (audio_shadow_updating) return;
   for (guint i = 0; i < G_N_ELEMENTS(audio_shadow_spins); i++)
      if (!GTK_IS_SPIN_BUTTON(audio_shadow_spins[i])) return;
   rr_gtk_routing_shadows_set(
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_shadow_spins[0])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_shadow_spins[1])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_shadow_spins[2])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_shadow_spins[3])));
}
void gtk_server_routing_shadows_sync(double block_size, double block_offset,
                                     double wire_size, double wire_offset) {
   const double values[4] = {block_size, block_offset, wire_size, wire_offset};
   audio_shadow_updating = TRUE;
   for (guint i = 0; i < G_N_ELEMENTS(values); i++)
      if (GTK_IS_SPIN_BUTTON(audio_shadow_spins[i]) &&
          fabs(gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_shadow_spins[i])) - values[i]) > .0001)
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_shadow_spins[i]), values[i]);
   audio_shadow_updating = FALSE;
   if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
}
static void server_wire_knob_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   gtk_patchbay_wire_knob_set_visible(gtk_toggle_button_get_active(toggle));
}
void gtk_server_routing_wire_sag_sync(double sag) {
   if (!isfinite(sag)) {
      return;
   }
   sag = CLAMP(sag, 0., 240.);
   if (GTK_IS_SPIN_BUTTON(audio_wire_sag_spin) && fabs(gtk_spin_button_get_value(GTK_SPIN_BUTTON(audio_wire_sag_spin)) - sag) > 0.0001) {
      if (audio_wire_sag_handler) {
         g_signal_handler_block(audio_wire_sag_spin, audio_wire_sag_handler);
      }
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(audio_wire_sag_spin), sag);
      if (audio_wire_sag_handler) {
         g_signal_handler_unblock(audio_wire_sag_spin, audio_wire_sag_handler);
      }
   }
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static gint64 audio_revision;
static gboolean audio_loaded, audio_editable, audio_persistent;
typedef struct {
   char id[64], alias[64];
   bool has_rx, has_tx;
   unsigned hq_rate;
   bool pulse;
   char backend_type[64];
   char capture_device[256], playback_device[256], audio_source[256], audio_sink[256];
   char capture_runtime[16], playback_runtime[16];
   char backend_device[256], backend_model[64], backend_baud[24];
   char backend_vfos[64];
   char rig_name[128], reconnect_interval[16], state_interval[16], hamlib_timeout[16];
   char audio_rate[16], audio_backend[16], audio_mode[24];
   gboolean rx_independent, audio_per_vfo;
   gboolean backend_tx_enabled;
   gboolean backend_enabled;
} rr_server_audio_rig_view_t;
static GPtrArray *audio_rigs;
/* Live status is never written to the v5 graph or undo history. The server
 * pushes only changed runtime values while SrvRouting is mapped. */
#define SERVER_STATUS_HZ_KEY "server.audio.runtime-status-hz"
static double audio_status_hz = 1.;
static GtkWidget *audio_status_rate_note;
static guint audio_status_rate_timer;
/* The inventory comes from the selected server's rrsdr process, not from
 * GTK's local host. Keep serials as opaque USB identities. */
typedef struct {
   char serial[256], manufacturer[256], product[256];
} server_sdr_device_t;
static GPtrArray *audio_sdr_devices;
static gboolean audio_sdr_pending, audio_sdr_open_on_end;
/* The catalog is owned by rrserver, not by the GTK chooser. A normal Add
 * reads the cached catalog; Scan forces rrsdr --list and republishes it. */
static void audio_sdr_request(gboolean force, gboolean open_dialog) {
   if (!audio_loaded || !*audio_profile) {
      if (audio_status) {
         audio_status_set( "Select a connected server and Refresh routing before scanning RTL-SDRs.");
      }
      return;
   }
   if (audio_sdr_pending) {
      return;
   }
   audio_sdr_pending = TRUE;
   audio_sdr_open_on_end = open_dialog;
   if (!routing_admin_command_event(audio_status, audio_profile, force ? "sdr-devices-rescan" : "sdr-devices-list", "", NULL, NULL)) {
      audio_sdr_pending = FALSE;
      audio_sdr_open_on_end = FALSE;
      audio_status_set( "Could not request the selected server's RTL-SDR catalog.");
   } else {
      audio_status_set( force ? "Scanning server USB RTL-SDR hardware…" : "Reading the server's RTL-SDR hardware catalog…");
   }
}
static void audio_sdr_discover(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   audio_sdr_request(FALSE, TRUE);
}
static void audio_sdr_rescan(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   /* A manual hardware scan updates the catalog/status, but does not
    * unexpectedly launch the Add dialog. */
   audio_sdr_request(TRUE, FALSE);
}
/* All hardware fields go to the owning server; the GUI never opens USB
 * devices or runs rrsdr locally. A saved source becomes a separate RX-only
 * PCM block on the next graph refresh. */
static GtkWidget *audio_sdr_form_row(GtkWidget *grid, int n, const char *label, GtkWidget *value) {
   GtkWidget *caption = gtk_label_new(label);
   gtk_widget_set_halign(caption, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), caption, 0, n, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), value, 1, n, 1, 1);
   gtk_widget_set_hexpand(value, TRUE);
   return value;
}
static void audio_sdr_setup_dialog(void) {
   guint available = audio_sdr_devices ? audio_sdr_devices->len : 0;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Add remote RTL-SDR receiver", NULL, GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Save receiver",
                                                   GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *intro = gtk_label_new(available ? "Choose an RTL-SDR discovered by the connected server. "
                                                "Each 16 kHz RX slice has its own mixer, codec and subscriber transport. "
                                                "For another slice on the same USB stick, choose sdr0.slice1 "
                                                "with identical center frequency, PPM and tuner gain."
                                              : "No RTL-SDR hardware is in this server's catalog. Plug in a receiver "
                                                "or use Scan RTL-SDRs to refresh the physical USB inventory.");
   gtk_label_set_line_wrap(GTK_LABEL(intro), TRUE);
   gtk_label_set_xalign(GTK_LABEL(intro), 0.);
   gtk_box_pack_start(GTK_BOX(box), intro, FALSE, FALSE, 8);
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 6);
   GtkWidget *serial = audio_sdr_form_row(grid, 0, "Detected RTL-SDR", gtk_combo_box_text_new());
   for (guint i = 0; i < available; i++) {
      const server_sdr_device_t *device = g_ptr_array_index(audio_sdr_devices, i);
      gchar *label = g_strdup_printf("%s · %s (%s)", device->manufacturer, device->product, device->serial);
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(serial), device->serial, label);
      g_free(label);
   }
   if (available) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(serial), 0);
   }
   GtkWidget *name = audio_sdr_form_row(grid, 1, "Slice name (sdr0, sdr0.slice1…)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(name), "sdr0");
   GtkWidget *center = audio_sdr_form_row(grid, 3, "Hardware center (Hz)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(center), "146520000");
   GtkWidget *tuned = audio_sdr_form_row(grid, 4, "Slice frequency (Hz)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(tuned), "146520000");
   GtkWidget *mode = audio_sdr_form_row(grid, 5, "Demodulation", gtk_combo_box_text_new());
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "NFM", "NFM");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "AM", "AM");
   gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
   GtkWidget *ppm = audio_sdr_form_row(grid, 6, "PPM correction", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(ppm), "0");
   GtkWidget *gain = audio_sdr_form_row(grid, 7, "Tuner gain (0.1 dB, -1 = auto)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(gain), "-1");
   GtkWidget *notice = gtk_label_new("The RTL-SDR slice is RX-only and cannot enable PTT. "
                                     "Each slice owns an independent 16 kHz RX mixer, codec and network "
                                     "transport. No physical rig or PTT connection is required.");
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   rr_gtk_status_watch(notice,"gtk.srvrouting.slice",LOG_INFO);
   gtk_box_pack_start(GTK_BOX(box), notice, FALSE, FALSE, 8);
   /* The server still validates every field and USB identity. An empty
    * inventory is not proof the hardware is absent. */
   gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, available > 0 && audio_editable);
   gtk_widget_show_all(dialog);
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *selected_serial = gtk_combo_box_get_active_id(GTK_COMBO_BOX(serial));
      if (!selected_serial || !*selected_serial) {
         gtk_label_set_text(GTK_LABEL(notice), "Select a discovered RTL-SDR.");
         continue;
      }
      GKeyFile *file = g_key_file_new();
      g_key_file_set_string(file, "sdr", "name", gtk_entry_get_text(GTK_ENTRY(name)));
      g_key_file_set_string(file, "sdr", "serial", selected_serial);
      g_key_file_set_string(file, "sdr", "center_hz", gtk_entry_get_text(GTK_ENTRY(center)));
      g_key_file_set_string(file, "sdr", "tune_hz", gtk_entry_get_text(GTK_ENTRY(tuned)));
      g_key_file_set_string(file, "sdr", "mode", gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode)));
      g_key_file_set_string(file, "sdr", "ppm", gtk_entry_get_text(GTK_ENTRY(ppm)));
      g_key_file_set_string(file, "sdr", "gain", gtk_entry_get_text(GTK_ENTRY(gain)));
      gchar *payload = g_key_file_to_data(file, NULL, NULL);
      g_key_file_unref(file);
      gboolean sent = payload && routing_admin_command_event(audio_status, audio_profile, "sdr-configure", payload, NULL, NULL);
      g_free(payload);
      if (sent) {
         audio_status_set( "RTL-SDR configuration sent; updating graph after server confirmation.");
         break;
      }
      gtk_label_set_text(GTK_LABEL(notice), "Could not submit the SDR configuration to this server.");
   }
   gtk_widget_destroy(dialog);
}
typedef struct {
   char name[32], serial[128], rig_alias[64], mode[8], center[24], tune[24];
   gboolean online, connected;
} server_sdr_status_t;
static GPtrArray *audio_sdr_status_rows;
static void audio_sdr_status_request(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   if (!audio_loaded || !*audio_profile) {
      return;
   }
   if (!routing_admin_command_event(audio_status, audio_profile, "sdr-config-list", "", NULL, NULL) && audio_status) {
      audio_status_set( "Cannot request managed SDR inventory.");
   }
}
static gboolean audio_sdr_status_result(const char *action, dict *row, const char *profile) {
   if (g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile)) {
      return TRUE;
   }
   if (!strcmp(action, "begin")) {
      if (!audio_sdr_status_rows) {
         audio_sdr_status_rows = g_ptr_array_new_with_free_func(g_free);
      } else {
         g_ptr_array_set_size(audio_sdr_status_rows, 0);
      }
   } else if (!strcmp(action, "row") && row) {
      if (!audio_sdr_status_rows || audio_sdr_status_rows->len >= 8) {
         return TRUE;
      }
      server_sdr_status_t *item = g_new0(server_sdr_status_t, 1);
      g_strlcpy(item->name, dict_get(row, "name", ""), sizeof(item->name));
      g_strlcpy(item->serial, dict_get(row, "serial", ""), sizeof(item->serial));
      g_strlcpy(item->rig_alias, dict_get(row, "rig_alias", ""), sizeof(item->rig_alias));
      g_strlcpy(item->center, dict_get(row, "center_hz", ""), sizeof(item->center));
      g_strlcpy(item->tune, dict_get(row, "tune_hz", ""), sizeof(item->tune));
      g_strlcpy(item->mode, dict_get(row, "mode", ""), sizeof(item->mode));
      item->online = !strcmp(dict_get(row, "online", "false"), "true");
      item->connected = !strcmp(dict_get(row, "connected", "false"), "true");
      g_ptr_array_add(audio_sdr_status_rows, item);
   } else if (!strcmp(action, "end")) {
      GtkWidget *dialog = gtk_dialog_new_with_buttons("Managed server RTL-SDR receivers", NULL, GTK_DIALOG_MODAL, "_Close", GTK_RESPONSE_CLOSE,
                                                      "_Remove selected", GTK_RESPONSE_ACCEPT, NULL);
      GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
      guint n = audio_sdr_status_rows ? audio_sdr_status_rows->len : 0;
      GtkWidget *list = gtk_combo_box_text_new();
      for (guint i = 0; i < n; i++) {
         const server_sdr_status_t *item = g_ptr_array_index(audio_sdr_status_rows, i);
         gchar *label = g_strdup_printf("%s · USB %s · %s %s Hz · %s", item->name, item->serial, item->mode, item->tune,
                                        item->connected ? "Receiving"
                                        : item->online  ? "Connecting"
                                                        : "Offline");
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(list), item->name, label);
         g_free(label);
      }
      if (n) {
         gtk_combo_box_set_active(GTK_COMBO_BOX(list), 0);
      }
      gtk_box_pack_start(GTK_BOX(box), list, FALSE, FALSE, 8);
      GtkWidget *tip = gtk_label_new(n ? "Receiving means this slice is connected and tuned. "
                                         "Its media channel, RX mixer, codec and transport are independent "
                                         "of all rigs; listeners join its SDR room and subscribe to its stream."
                                       : "No server SDR slices are configured. Use Remote RTL-SDR to add one.");
      gtk_label_set_line_wrap(GTK_LABEL(tip), TRUE);
      gtk_box_pack_start(GTK_BOX(box), tip, FALSE, FALSE, 8);
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, n > 0 && audio_editable);
      gtk_widget_show_all(dialog);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
         const char *name = gtk_combo_box_get_active_id(GTK_COMBO_BOX(list));
         if (name && routing_admin_command_event(audio_status, audio_profile, "sdr-remove", name, NULL, NULL) && audio_status) {
            audio_status_set( "SDR removal requested; graph updates after server confirmation.");
         }
      }
      gtk_widget_destroy(dialog);
   } else if (!strcmp(action, "removed") && audio_status) {
      audio_status_set( "RTL-SDR receiver removed; updating Srv Routing graph…");
      audio_sdr_refresh_graph();
   }
   return TRUE;
}
static gboolean audio_sdr_inventory(const char *action, dict *row, const char *profile) {
   if (g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile)) {
      return TRUE;
   }
   if (!g_strcmp0(action, "begin")) {
      if (!audio_sdr_devices) {
         audio_sdr_devices = g_ptr_array_new_with_free_func(g_free);
      } else {
         g_ptr_array_set_size(audio_sdr_devices, 0);
      }
      return TRUE;
   }
   if (!g_strcmp0(action, "device") && row) {
      if (!audio_sdr_devices || audio_sdr_devices->len >= 64) {
         return TRUE;
      }
      const char *serial = dict_get(row, "serial", "");
      if (!*serial || strlen(serial) >= 256) {
         return TRUE;
      }
      server_sdr_device_t *device = g_new0(server_sdr_device_t, 1);
      g_strlcpy(device->serial, serial, sizeof(device->serial));
      g_strlcpy(device->manufacturer, dict_get(row, "manufacturer", ""), sizeof(device->manufacturer));
      g_strlcpy(device->product, dict_get(row, "product", ""), sizeof(device->product));
      g_ptr_array_add(audio_sdr_devices, device);
      return TRUE;
   }
   if (!g_strcmp0(action, "changed")) {
      /* Hotplug updates never open an unsolicited modal dialog. */
      if (!audio_sdr_pending) {
         audio_sdr_request(FALSE, FALSE);
      }
   } else if (!g_strcmp0(action, "end")) {
      audio_sdr_pending = FALSE;
      if (audio_status) {
         gchar *message = g_strdup_printf("%u RTL-SDR device(s) available in server catalog.", audio_sdr_devices ? audio_sdr_devices->len : 0);
         audio_status_set( message);
         g_free(message);
      }
      if (audio_sdr_open_on_end) {
         audio_sdr_setup_dialog();
      }
      audio_sdr_open_on_end = FALSE;
   } else if (!g_strcmp0(action, "error") && row && audio_status) {
      audio_sdr_pending = FALSE;
      const char *message = dict_get(row, "message", "RTL-SDR enumeration failed");
      audio_status_set( message);
      if (audio_sdr_open_on_end) {
         audio_sdr_setup_dialog();
      }
      audio_sdr_open_on_end = FALSE;
   }
   return TRUE;
}
typedef struct {
   char id[128], name[96], rig_uuid[64];
   gboolean online, pcm_output, is_sdr;
   guint32 center_hz, tune_hz;
   unsigned modem_hq_rate, script_pcm_rate;
   gboolean modem_aprs;
   char mode[8];
} rr_server_audio_modem_view_t;
#define RR_SERVER_AUDIO_MODEMS_MAX 64u
static GPtrArray *audio_modems;
static void audio_modems_clear(void) {
   if (!audio_modems) {
      audio_modems = g_ptr_array_new_with_free_func(g_free);
   } else {
      g_ptr_array_set_size(audio_modems, 0);
   }
}
/* Local selection state only: never transmitted as a server graph edit. */
#define AUDIO_SELECTION_CAPACITY                                                                                                                               \
   (RR_AUDIO_ROUTE_MAX_RIGS * RR_AUDIO_ROUTE_RIG_BLOCKS + RR_SERVER_AUDIO_MODEMS_MAX * 4u + RR_AUDIO_ROUTE_MAX_SINKS + RR_AUDIO_ROUTE_MAX_CAPTURES +           \
    RR_AUDIO_ROUTE_MAX_TRUNKS * 2u)
static bool audio_selected_nodes[AUDIO_SELECTION_CAPACITY];
static GHashTable *server_wire_highlights;
static void server_auto_highlight_changed(GtkToggleButton *, gpointer);
static GtkWidget *server_auto_highlight_check;
static gulong server_auto_highlight_handler;
static gboolean server_auto_highlight_enabled;
void gtk_server_routing_auto_highlight_sync(gboolean enabled) {
   server_auto_highlight_enabled = !!enabled;
   if (GTK_IS_TOGGLE_BUTTON(server_auto_highlight_check) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(server_auto_highlight_check)) != !!enabled) {
      if (server_auto_highlight_handler) {
         g_signal_handler_block(server_auto_highlight_check, server_auto_highlight_handler);
      }
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_auto_highlight_check), !!enabled);
      if (server_auto_highlight_handler) {
         g_signal_handler_unblock(server_auto_highlight_check, server_auto_highlight_handler);
      }
   }
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void server_auto_highlight_changed(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   rr_gtk_routing_auto_highlight_set(gtk_toggle_button_get_active(toggle));
}

static GtkWidget *audio_scroller;

/* Shift-drag selects blocks wholly enclosed by the marquee.
 * Ctrl+Shift adds to the current selection, matching Client Routing. */
static gboolean audio_marquee_active, audio_marquee_additive;
static double audio_marquee_x0, audio_marquee_y0;
static double audio_marquee_x1, audio_marquee_y1;
static bool audio_marquee_base[AUDIO_SELECTION_CAPACITY];
static void audio_marquee_update(void);
static void audio_marquee_end(void);
static gboolean audio_panning;
static double audio_push_threshold = 28.;
static guint audio_obstacle_mode = 2;
static gboolean server_rackbay_view;
static gboolean audio_edge_scroll_enabled = TRUE;
static rrui_patch_view_t audio_patch_view;
static rrui_patch_drag_t audio_patch_drag;
static rrui_patch_group_t *audio_group_controller;
static void server_audio_motion_clear(void);
/* GTK adjustments are viewport adapters; RustyUI owns gesture math. */
static void audio_patch_read_view(void) {
   GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   rrui_patch_view_init(&audio_patch_view);
   /* Resize clamps the viewport: apply the current zoom first. */
   audio_patch_view.zoom = audio_zoom;
   rrui_patch_view_resize(&audio_patch_view, gtk_adjustment_get_upper(h) / audio_zoom, gtk_adjustment_get_upper(v) / audio_zoom,
                          gtk_adjustment_get_page_size(h), gtk_adjustment_get_page_size(v));
   audio_patch_view.x = gtk_adjustment_get_value(h);
   audio_patch_view.y = gtk_adjustment_get_value(v);
   rrui_patch_view_clamp(&audio_patch_view);
}
static void audio_patch_apply_view(void) {
   GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   gtk_adjustment_set_value(h, audio_patch_view.x);
   gtk_adjustment_set_value(v, audio_patch_view.y);
}
static void audio_pan_begin(GdkEventButton *event) {
   if (!audio_scroller) {
      return;
   }
   audio_patch_read_view();
   rrui_patch_pointer_down(&audio_patch_drag, &audio_patch_view, event->button, (event->state & GDK_MOD1_MASK) != 0, false, RRUI_PATCH_EMPTY, event->x_root,
                           event->y_root);
   audio_panning = audio_patch_drag.action == RRUI_PATCH_PAN;
}
static void audio_size_canvas(void);
static void audio_rigs_clear(void) {
   server_audio_motion_clear();
   audio_modems_clear();
   memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
   if (server_wire_highlights) {
      g_hash_table_remove_all(server_wire_highlights);
   }
   audio_marquee_active = FALSE;
   audio_panning = FALSE;
   g_clear_pointer(&audio_group_controller, rrui_patch_group_free);
   if (!audio_rigs) {
      audio_rigs = g_ptr_array_new_with_free_func(g_free);
   } else {
      g_ptr_array_set_size(audio_rigs, 0);
   }
   if (audio_canvas) {
      gtk_widget_set_size_request(audio_canvas, 760, 340);
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void audio_rig_update(dict *row) {
   const char *id = dict_get(row, "id", "");
   const char *alias = dict_get(row, "alias", "");
   if (!*id || !*alias || strlen(id) >= 64 || strlen(alias) >= 64) {
      return;
   }
   if (!audio_rigs) {
      audio_rigs_clear();
   }
   for (guint i = 0; i < audio_rigs->len; i++) {
      rr_server_audio_rig_view_t *existing = g_ptr_array_index(audio_rigs, i);
      if (!strcmp(existing->id, id)) {
         return;
      }
   }
   /* Selection indices and persisted v5 positions are bounded by the same
    * shared routing model. Ignore a larger or malformed remote catalog. */
   if (audio_rigs->len >= RR_AUDIO_ROUTE_MAX_RIGS) {
      return;
   }
   rr_server_audio_rig_view_t *view = g_new0(rr_server_audio_rig_view_t, 1);
   g_strlcpy(view->id, id, sizeof(view->id));
   g_strlcpy(view->alias, alias, sizeof(view->alias));
   g_strlcpy(view->backend_type, dict_get(row, "backend_type", "unknown"), sizeof(view->backend_type));
   g_strlcpy(view->backend_device, dict_get(row, "backend_device", ""), sizeof(view->backend_device));
   g_strlcpy(view->backend_model, dict_get(row, "backend_model", ""), sizeof(view->backend_model));
   g_strlcpy(view->backend_baud, dict_get(row, "backend_baud", "38400"), sizeof(view->backend_baud));
   g_strlcpy(view->backend_vfos, dict_get(row, "backend_vfos", "A B"), sizeof(view->backend_vfos));
   view->backend_tx_enabled = !strcmp(dict_get(row, "backend_tx_enabled", "false"), "true");
   view->backend_enabled = dict_get_bool(row, "backend_enabled", TRUE);
   g_strlcpy(view->rig_name, dict_get(row, "rig_name", alias), sizeof(view->rig_name));
   g_strlcpy(view->reconnect_interval, dict_get(row, "reconnect_interval", "30"), sizeof(view->reconnect_interval));
   g_strlcpy(view->state_interval, dict_get(row, "state_interval", "15"), sizeof(view->state_interval));
   g_strlcpy(view->hamlib_timeout, dict_get(row, "hamlib_timeout", "250"), sizeof(view->hamlib_timeout));
   g_strlcpy(view->audio_rate, dict_get(row, "audio_rate", "48000"), sizeof(view->audio_rate));
   g_strlcpy(view->audio_backend, dict_get(row, "audio_backend", "pulse"), sizeof(view->audio_backend));
   g_strlcpy(view->audio_mode, dict_get(row, "audio_mode", "generated"), sizeof(view->audio_mode));
   view->rx_independent = !strcmp(dict_get(row, "rx_independent", "false"), "true");
   view->audio_per_vfo = !strcmp(dict_get(row, "audio_per_vfo", "false"), "true");
   g_strlcpy(view->capture_device, dict_get(row, "capture_device", "default"), sizeof(view->capture_device));
   g_strlcpy(view->audio_source, dict_get(row, "audio_source", ""), sizeof(view->audio_source));
   g_strlcpy(view->audio_sink, dict_get(row, "audio_sink", ""), sizeof(view->audio_sink));
   g_strlcpy(view->playback_device, dict_get(row, "playback_device", "default"), sizeof(view->playback_device));
   g_strlcpy(view->capture_runtime, dict_get(row, "capture_runtime", "unknown"), sizeof(view->capture_runtime));
   g_strlcpy(view->playback_runtime, dict_get(row, "playback_runtime", "unknown"), sizeof(view->playback_runtime));
   view->has_rx = !strcmp(dict_get(row, "rx_configured", "false"), "true");
   view->has_tx = !strcmp(dict_get(row, "tx_configured", "false"), "true");
   const char *rate = dict_get(row, "device_rate_hz", "0");
   view->hq_rate = (unsigned)g_ascii_strtoull(rate, NULL, 10);
   if (view->hq_rate != 44100 && view->hq_rate != 48000) {
      view->hq_rate = 0;
   }
   view->pulse = !strcmp(dict_get(row, "device_backend", ""), "pulse");
   g_ptr_array_add(audio_rigs, view);
   audio_size_canvas();
}
static void audio_modem_update(dict *row) {
   if (!row) {
      return;
   }
   const char *id = dict_get(row, "id", "");
   const char *name = dict_get(row, "name", "");
   const char *rig_uuid = dict_get(row, "rig_uuid", "");
   const gboolean is_sdr = !strcmp(dict_get(row, "kind", ""), "sdr-source");
   if (!*id || !*name || (!is_sdr && !*rig_uuid) || strlen(id) >= 128 || strlen(name) >= 96 || strlen(rig_uuid) >= 64) {
      return;
   }
   if (!audio_modems) {
      audio_modems_clear();
   }
   for (guint i = 0; i < audio_modems->len; i++) {
      rr_server_audio_modem_view_t *item = g_ptr_array_index(audio_modems, i);
      if (!strcmp(item->id, id) && !strcmp(item->rig_uuid, rig_uuid)) {
         item->online = !strcmp(dict_get(row, "online", "false"), "true");
         item->is_sdr = !strcmp(dict_get(row, "kind", ""), "sdr-source");
         item->center_hz = (guint32)g_ascii_strtoull(dict_get(row, "center_hz", "0"), NULL, 10);
         item->tune_hz = (guint32)g_ascii_strtoull(dict_get(row, "tune_hz", "0"), NULL, 10);
         g_strlcpy(item->mode, dict_get(row, "mode", "AM"), sizeof(item->mode));
         item->pcm_output = !strcmp(dict_get(row, "pcm_output_available", "false"), "true");
         item->modem_hq_rate = (unsigned)g_ascii_strtoull(dict_get(row, "modem_hq_rate_hz", "0"), NULL, 10);
         item->script_pcm_rate = (unsigned)g_ascii_strtoull(dict_get(row, "script_pcm_rate_hz", "0"), NULL, 10);
         item->modem_aprs = !strcmp(dict_get(row, "modem_aprs", "false"), "true");
         return;
      }
   }
   if (audio_modems->len >= RR_SERVER_AUDIO_MODEMS_MAX) {
      return;
   }
   rr_server_audio_modem_view_t *item = g_new0(rr_server_audio_modem_view_t, 1);
   g_strlcpy(item->id, id, sizeof(item->id));
   g_strlcpy(item->name, name, sizeof(item->name));
   g_strlcpy(item->rig_uuid, rig_uuid, sizeof(item->rig_uuid));
   item->online = !strcmp(dict_get(row, "online", "false"), "true");
   item->is_sdr = !strcmp(dict_get(row, "kind", ""), "sdr-source");
   item->center_hz = (guint32)g_ascii_strtoull(dict_get(row, "center_hz", "0"), NULL, 10);
   item->tune_hz = (guint32)g_ascii_strtoull(dict_get(row, "tune_hz", "0"), NULL, 10);
   g_strlcpy(item->mode, dict_get(row, "mode", "AM"), sizeof(item->mode));
   item->pcm_output = !strcmp(dict_get(row, "pcm_output_available", "false"), "true");
   item->modem_hq_rate = (unsigned)g_ascii_strtoull(dict_get(row, "modem_hq_rate_hz", "0"), NULL, 10);
   item->script_pcm_rate = (unsigned)g_ascii_strtoull(dict_get(row, "script_pcm_rate_hz", "0"), NULL, 10);
   item->modem_aprs = !strcmp(dict_get(row, "modem_aprs", "false"), "true");
   g_ptr_array_add(audio_modems, item);
   audio_size_canvas();
}
/* The server patchbay shares renderer and typed pin geometry with the client.
 * Persisted v6 PCM connections drive the server runtime. Virtual modem
 * inputs carry PCM only; serial bytes never flow through this audio graph. */
enum {
   SB_RIG,
   SB_CAPTURE,
   SB_RX_HQ,
   SB_RX_SRC,
   SB_RX_16,
   SB_GAIN_CODEC,
   SB_NET_RX,
   SB_GAIN_SERIAL,
   SB_SERIAL,
   SB_NET_TX,
   SB_TX_16,
   SB_TX_SRC,
   SB_TX_HQ,
   SB_PLAYBACK,
   SB_COUNT
};
typedef struct {
   const char *name, *title;
   double x, y;
   rr_gtk_graph_io_t io;
} server_block_spec_t;
G_STATIC_ASSERT(SB_COUNT == RR_AUDIO_ROUTE_RIG_BLOCKS);
static const server_block_spec_t server_specs[SB_COUNT] = {{"rig", "Rig controls", 40., 300., RR_GTK_GRAPH_IO_BOTH},
                                                           {"device.rx.hq", "Sound card capture (RX)", 40., 40., RR_GTK_GRAPH_IO_SOURCE},
                                                           {"mix.rx.hq", "RX HQ mixer", 390., 40., RR_GTK_GRAPH_IO_BOTH},
                                                           {"src.rx", "RX HQ → 16k SRC", 740., 40., RR_GTK_GRAPH_IO_BOTH},
                                                           {"mix.rx.16", "RX 16k mixer", 1090., 40., RR_GTK_GRAPH_IO_BOTH},
                                                           {"gain.codec", "Network RX gain", 1440., 40., RR_GTK_GRAPH_IO_BOTH},
                                                           {"transport.rx", "Network RX", 1790., 40., RR_GTK_GRAPH_IO_SINK},
                                                           {"gain.modem", "Modem gain", 1440., 290., RR_GTK_GRAPH_IO_BOTH},
                                                           {"modem.audio", "Modem audio", 1790., 290., RR_GTK_GRAPH_IO_BOTH},
                                                           {"transport.tx", "Network TX", 40., 560., RR_GTK_GRAPH_IO_SOURCE},
                                                           {"mix.tx.16", "TX 16k mixer", 390., 560., RR_GTK_GRAPH_IO_BOTH},
                                                           {"src.tx", "TX 16k → HQ SRC", 740., 560., RR_GTK_GRAPH_IO_BOTH},
                                                           {"mix.tx.hq", "TX HQ mixer", 1090., 560., RR_GTK_GRAPH_IO_BOTH},
                                                           {"device.tx.hq", "Sound card playback (TX)", 1440., 560., RR_GTK_GRAPH_IO_SINK}};
typedef struct {
   rr_gtk_graph_node_t *nodes;
   rr_gtk_graph_port_t *ports;
   rr_gtk_graph_edge_t *edges;
   gchar **ids, **details, **titles, **port_labels;
   guint count, edge_count;
} server_audio_view_t;
static server_audio_view_t audio_motion_view;
static gboolean audio_motion_view_valid;
static void server_audio_motion_clear(void);
typedef struct {
   char name[256], description[256];
   char card_index[256], channel_map[256], backend[16], uri[288];
   unsigned channels;
} server_pulse_device_t;
typedef struct {
   char name[256], description[256];
} server_pulse_profile_t;
typedef struct {
   char index[256], name[256], description[256], active[256], saved[256];
   gboolean selected;
   GPtrArray *profiles;
} server_pulse_card_t;
static void server_pulse_card_free(gpointer ptr) {
   server_pulse_card_t *card = ptr;
   if (!card) {
      return;
   }
   if (card->profiles) {
      g_ptr_array_unref(card->profiles);
   }
   g_free(card);
}
static GPtrArray *audio_capture_devices, *audio_playback_devices, *audio_cards;
static GtkWidget *audio_device_rows;
/* Open Add Sound Device dialog: refresh its selectors from the selected
 * server's inventory, never from rrclient's local sound hardware. */
static GtkWidget *audio_picker_source, *audio_picker_speaker, *audio_picker_notice;
static gulong audio_picker_source_handler, audio_picker_speaker_handler;
static GtkWidget *audio_picker_source_uri, *audio_picker_speaker_uri;
static void audio_card_device_options(GtkComboBoxText *combo, gboolean capture, const char *active);
static void audio_devices_picker_refresh(const char *message);
static gboolean audio_devices_pending, audio_devices_ready;
static gboolean audio_server_pulse_loaded;
static gboolean audio_devices_refresh_after_pending;
static guint audio_devices_request_serial;
static guint audio_devices_retry_source, audio_devices_retry_count;
static void audio_devices_fetch(GtkButton *button, gpointer user);
static gboolean audio_devices_retry(gpointer unused) {
   (void)unused;
   audio_devices_retry_source = 0;
   if (!audio_loaded || !audio_profile[0] || g_strcmp0(selected(), audio_profile))
      return G_SOURCE_REMOVE;
   if (audio_devices_pending) {
      audio_devices_retry_source = g_timeout_add_seconds(2, audio_devices_retry, NULL);
      return G_SOURCE_REMOVE;
   }
   audio_devices_fetch(NULL, NULL);
   return G_SOURCE_REMOVE;
}
static gboolean audio_devices_request_timeout(gpointer generation) {
   if (audio_devices_pending && audio_devices_request_serial == GPOINTER_TO_UINT(generation)) {
      audio_devices_pending = FALSE;
      audio_devices_ready = FALSE;
      audio_devices_refresh_after_pending = FALSE;
      const char *message = "Server sound device inventory timed out. "
                            "Check the selected server connection and audio modules, then Refresh.";
      if (audio_status) {
         audio_status_set( message);
      }
      if (audio_picker_notice) {
         gtk_label_set_text(GTK_LABEL(audio_picker_notice), message);
      }
   }
   return G_SOURCE_REMOVE;
}
static void audio_devices_clear(void) {
   if (audio_capture_devices) {
      g_ptr_array_set_size(audio_capture_devices, 0);
   }
   if (audio_playback_devices) {
      g_ptr_array_set_size(audio_playback_devices, 0);
   }
   if (audio_cards) {
      g_ptr_array_set_size(audio_cards, 0);
   }
   audio_devices_ready = FALSE;
}
static void audio_devices_fetch(GtkButton *button, gpointer user) {
   (void)button;
   const gboolean rescan = GPOINTER_TO_INT(user) != 0;
   if (audio_devices_pending) {
      return; /* One inventory stream per editor. */
   }
   const char *profile = selected();
   if (!profile || !*profile) {
      return;
   }
   if (!audio_loaded || g_strcmp0(profile, audio_profile)) {
      if (audio_status) {
         audio_status_set( "Refresh this server's routing graph before requesting devices.");
      }
      return;
   }
   audio_devices_pending = TRUE;
   audio_devices_ready = FALSE;
   if (audio_picker_notice) {
      gtk_label_set_text(GTK_LABEL(audio_picker_notice), "Requesting the selected server's ALSA/Pulse/PipeWire devices…");
   }
   if (!routing_admin_command_event(audio_status, profile, rescan ? "audio-devices-rescan" : "audio-devices-list", "", NULL, NULL)) {
      audio_devices_pending = FALSE;
      if (audio_status) {
         audio_status_set( "Unable to request the server's ALSA/Pulse/PipeWire devices.");
      }
      if (audio_picker_notice) {
         gtk_label_set_text(GTK_LABEL(audio_picker_notice), "Device request failed. Check your server connection and permissions.");
      }
   } else {
      if (audio_status) {
         audio_status_set( "Requesting server ALSA/Pulse/PipeWire sound devices…");
      }
      g_timeout_add_seconds(10, audio_devices_request_timeout, GUINT_TO_POINTER(++audio_devices_request_serial));
   }
}
static server_pulse_card_t *audio_card_by_index(const char *index) {
   if (!audio_cards || !index || !*index) {
      return NULL;
   }
   for (guint i = 0; i < audio_cards->len; i++) {
      server_pulse_card_t *card = g_ptr_array_index(audio_cards, i);
      if (!strcmp(card->index, index)) {
         return card;
      }
   }
   return NULL;
}
static void audio_devices_show_rows(void);
static gboolean audio_devices_result(const char *action, dict *row, const char *profile) {
   if (!audio_profile[0] || g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile)) {
      return FALSE;
   }
   if (!strcmp(action, "configured")) {
      if (row && audio_cards) {
         const char *name = dict_get(row, "name", "");
         for (guint i = 0; i < audio_cards->len; i++) {
            server_pulse_card_t *card = g_ptr_array_index(audio_cards, i);
            if (strcmp(card->name, name)) {
               continue;
            }
            card->selected = !strcmp(dict_get(row, "selected", "false"), "true");
            g_strlcpy(card->saved, dict_get(row, "profile", ""), sizeof(card->saved));
            break;
         }
      }
      if (row && audio_status) {
         const gboolean applied = !strcmp(dict_get(row, "applied", "false"), "true");
         gchar *status = g_strdup_printf(applied
                   ? "Applied %s card profile live; server PCM endpoints reconnected without a restart."
                   : "Saved %s card configuration but live PCM reactivation failed. "
                     "Inspect server audio.device logs; retry APPLY or change the profile.",
                   dict_get(row, "name", "server"));
         audio_status_set( status);
         g_free(status);
      }
      return TRUE;
   }
   if (!strcmp(action, "changed")) {
      /* A PipeWire-Pulse card/source/sink hotplug refreshes the open
       * device selector in place; the graph itself is not rewritten. */
      audio_devices_ready = FALSE;
      /* Refresh cached inventory even when only the Add Sound Device
       * selector is open, or the routing page is visible. The previous
       * implementation required Manage Sound Devices to be open. */
      if (audio_devices_pending) {
         audio_devices_refresh_after_pending = TRUE;
      } else if (audio_loaded) {
         audio_devices_fetch(NULL, NULL);
      }
      return TRUE;
   }
   if (!audio_devices_pending) {
      return FALSE;
   }
   if (!strcmp(action, "begin")) {
      audio_devices_clear();
   } else if (!strcmp(action, "row") && row) {
      const char *kind = dict_get(row, "kind", "");
      const char *card_index = dict_get(row, "card_index", "");
      if (!strcmp(kind, "card")) {
         if (*card_index && strlen(card_index) < 256 && !audio_card_by_index(card_index)) {
            if (!audio_cards) {
               audio_cards = g_ptr_array_new_with_free_func(server_pulse_card_free);
            }
            server_pulse_card_t *card = g_new0(server_pulse_card_t, 1);
            g_strlcpy(card->index, card_index, sizeof(card->index));
            g_strlcpy(card->name, dict_get(row, "name", ""), sizeof(card->name));
            g_strlcpy(card->description, dict_get(row, "description", ""), sizeof(card->description));
            g_strlcpy(card->active, dict_get(row, "active_profile", ""), sizeof(card->active));
            g_strlcpy(card->saved, dict_get(row, "saved_profile", ""), sizeof(card->saved));
            card->selected = !strcmp(dict_get(row, "selected", "false"), "true");
            card->profiles = g_ptr_array_new_with_free_func(g_free);
            g_ptr_array_add(audio_cards, card);
         }
      } else if (!strcmp(kind, "profile")) {
         server_pulse_card_t *card = audio_card_by_index(card_index);
         const char *name = dict_get(row, "name", "");
         if (card && *name && strlen(name) < 256) {
            server_pulse_profile_t *item = g_new0(server_pulse_profile_t, 1);
            g_strlcpy(item->name, name, sizeof(item->name));
            g_strlcpy(item->description, dict_get(row, "description", ""), sizeof(item->description));
            g_ptr_array_add(card->profiles, item);
         }
      } else {
         const char *direction = dict_get(row, "direction", "");
         const char *name = dict_get(row, "name", "");
         GPtrArray **list = !strcmp(direction, "capture") ? &audio_capture_devices : !strcmp(direction, "playback") ? &audio_playback_devices : NULL;
         if (list && *name && strlen(name) < 256) {
            if (!*list) {
               *list = g_ptr_array_new_with_free_func(g_free);
            }
            server_pulse_device_t *device = g_new0(server_pulse_device_t, 1);
            g_strlcpy(device->name, name, sizeof(device->name));
            g_strlcpy(device->backend, dict_get(row, "backend", "pulse"), sizeof(device->backend));
            g_strlcpy(device->description, dict_get(row, "description", ""), sizeof(device->description));
            g_strlcpy(device->uri, dict_get(row, "uri", ""), sizeof(device->uri));
            g_strlcpy(device->card_index, card_index, sizeof(device->card_index));
            g_strlcpy(device->channel_map, dict_get(row, "channel_map", ""), sizeof(device->channel_map));
            device->channels = (unsigned)g_ascii_strtoull(dict_get(row, "channels", "0"), NULL, 10);
            g_ptr_array_add(*list, device);
         }
      }
   } else if (!strcmp(action, "end")) {
      audio_devices_pending = FALSE;
      audio_devices_ready = row && !strcmp(dict_get(row, "complete", "false"), "true");
      if (audio_devices_ready) {
         audio_devices_retry_count = 0;
         if (audio_devices_retry_source) {
            g_source_remove(audio_devices_retry_source);
            audio_devices_retry_source = 0;
         }
      } else if (row && !strcmp(dict_get(row, "refreshing", "false"), "true") &&
                 audio_devices_retry_count < 5 && !audio_devices_retry_source) {
         /* Server discovery is asynchronous: an empty first result is not
          * evidence of absent hardware. Query the completed inventory. */
         audio_devices_retry_count++;
         audio_devices_retry_source = g_timeout_add_seconds(2, audio_devices_retry, NULL);
      }
      audio_devices_show_rows();
      const char *message = row ? dict_get(row, "message", "") : "";
      const gboolean pulse = row && !strcmp(dict_get(row, "pulse_loaded", "false"), "true");
      audio_server_pulse_loaded = pulse;
      const gboolean alsa = row && !strcmp(dict_get(row, "alsa_loaded", "false"), "true");
      const guint inputs = audio_capture_devices ? audio_capture_devices->len : 0;
      const guint outputs = audio_playback_devices ? audio_playback_devices->len : 0;
      guint alsa_devices = 0, pulse_devices = 0;
      for (guint i = 0; audio_capture_devices && i < audio_capture_devices->len; i++) {
         const server_pulse_device_t *d = g_ptr_array_index(audio_capture_devices, i);
         if (!g_ascii_strcasecmp(d->backend, "alsa")) alsa_devices++;
         else if (!g_ascii_strcasecmp(d->backend, "pulse")) pulse_devices++;
      }
      for (guint i = 0; audio_playback_devices && i < audio_playback_devices->len; i++) {
         const server_pulse_device_t *d = g_ptr_array_index(audio_playback_devices, i);
         if (!g_ascii_strcasecmp(d->backend, "alsa")) alsa_devices++;
         else if (!g_ascii_strcasecmp(d->backend, "pulse")) pulse_devices++;
      }
      gchar *status = NULL;
      if (!inputs && !outputs) {
         status = g_strdup_printf("%s%sServer audio backends: ALSA %s, Pulse/PipeWire %s. "
                                  "Default device entries are placeholders, not detected hardware. "
                                  "ALSA enumeration does not require a desktop Pulse session. "
                                  "Install matching librustyaxe audio packages on the server and "
                                  "Refresh: current rrserver builds retry missing providers on demand. "
                                  "If loading still fails, inspect the server audio.device/module logs.",
                                  *message ? message : "No server endpoints reported.", " ", alsa ? "loaded" : "NOT loaded", pulse ? "loaded" : "NOT loaded");
      } else if (*message) {
         status = g_strdup_printf("%s (%u cached capture, %u cached playback; "
                                  "ALSA %u listed/provider %s, Pulse/PipeWire %u listed/provider %s)",
                                  message, inputs, outputs, alsa_devices, alsa ? "ready" : "unavailable",
                                  pulse_devices, pulse ? "ready" : "unavailable");
      } else {
         status = g_strdup_printf("%u cached server capture, %u cached playback; "
                                  "ALSA: %u listed, provider %s; Pulse/PipeWire: %u listed, provider %s.",
                                  inputs, outputs, alsa_devices, alsa ? "ready" : "unavailable",
                                  pulse_devices, pulse ? "ready" : "unavailable");
      }
      audio_devices_picker_refresh(status);
      if (audio_status) {
         audio_status_set( status);
      }
      g_free(status);
      /* A completion notification can overtake the end of an older
       * snapshot. Don't discard it merely because that read was pending. */
      if (audio_devices_refresh_after_pending) {
         audio_devices_refresh_after_pending = FALSE;
         audio_devices_fetch(NULL, NULL);
      }
   }
   return TRUE;
}
static void server_card_checked(GtkToggleButton *check, gpointer userdata) {
   GtkWidget *combo = userdata;
   gtk_widget_set_sensitive(combo, gtk_toggle_button_get_active(check));
}
static void audio_device_rows_clear(void) {
   if (!audio_device_rows) {
      return;
   }
   GList *children = gtk_container_get_children(GTK_CONTAINER(audio_device_rows));
   for (GList *it = children; it; it = it->next) {
      gtk_widget_destroy(GTK_WIDGET(it->data));
   }
   g_list_free(children);
}
static void audio_devices_show_rows(void) {
   if (!audio_device_rows) {
      return;
   }
   audio_device_rows_clear();
   for (guint i = 0; audio_cards && i < audio_cards->len; i++) {
      const server_pulse_card_t *card = g_ptr_array_index(audio_cards, i);
      GtkWidget *frame = gtk_frame_new(card->description[0] ? card->description : card->name);
      GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
      gtk_container_set_border_width(GTK_CONTAINER(column), 8);
      gtk_container_add(GTK_CONTAINER(frame), column);
      GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      GtkWidget *check = gtk_check_button_new_with_label("Enable this physical sound card");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), card->selected);
      GtkWidget *mode = gtk_combo_box_text_new();
      gtk_widget_set_size_request(mode, 225, -1);
      gtk_widget_set_tooltip_text(mode, "Pulse card profile (both capture and playback). "
                                        "Changing a profile can replace this card's sinks and sources.");
      gboolean found = FALSE;
      const char *wanted = card->saved[0] ? card->saved : card->active;
      for (guint j = 0; j < card->profiles->len; j++) {
         const server_pulse_profile_t *profile = g_ptr_array_index(card->profiles, j);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), profile->name, profile->description[0] ? profile->description : profile->name);
         if (!strcmp(profile->name, wanted)) {
            found = TRUE;
         }
      }
      if (!found && *wanted) {
         gchar *label = g_strdup_printf("%s (not currently discovered)", wanted);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), wanted, label);
         g_free(label);
      }
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(mode), wanted);
      gtk_widget_set_sensitive(mode, card->selected);
      g_signal_connect(check, "toggled", G_CALLBACK(server_card_checked), mode);
      g_object_set_data_full(G_OBJECT(frame), "pa-card-name", g_strdup(card->name), g_free);
      g_object_set_data(G_OBJECT(frame), "pa-check", check);
      g_object_set_data(G_OBJECT(frame), "pa-mode", mode);
      gtk_box_pack_start(GTK_BOX(header), check, TRUE, TRUE, 0);
      gtk_box_pack_end(GTK_BOX(header), mode, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(column), header, FALSE, FALSE, 0);
      for (guint direction = 0; direction < 2; direction++) {
         GPtrArray *list = direction ? audio_playback_devices : audio_capture_devices;
         for (guint j = 0; list && j < list->len; j++) {
            const server_pulse_device_t *device = g_ptr_array_index(list, j);
            if (strcmp(device->card_index, card->index)) {
               continue;
            }
            gchar *label = device->channels ? g_strdup_printf("%s: %s · %u channels%s%s", direction ? "Speakers" : "Microphone",
                                                              device->description[0] ? device->description : device->name, device->channels,
                                                              *device->channel_map ? " · " : "", device->channel_map)
                                            : g_strdup_printf("%s: %s [%s]", direction ? "Speakers" : "Microphone",
                                                              device->description[0] ? device->description : device->name, device->backend);
            GtkWidget *entry = gtk_label_new(label);
            gtk_label_set_xalign(GTK_LABEL(entry), 0);
            gtk_label_set_line_wrap(GTK_LABEL(entry), TRUE);
            gtk_box_pack_start(GTK_BOX(column), entry, FALSE, FALSE, 0);
            gtk_widget_set_tooltip_text(entry, device->name);
            g_free(label);
         }
      }
      gtk_box_pack_start(GTK_BOX(audio_device_rows), frame, FALSE, FALSE, 0);
   }
   /* ALSA PCM names are backend identifiers, not Pulse card profiles. */
   for (unsigned direction = 0; direction < 2; direction++) {
      GPtrArray *devices = direction ? audio_playback_devices : audio_capture_devices;
      GtkWidget *frame = NULL, *column = NULL;
      for (guint i = 0; devices && i < devices->len; i++) {
         server_pulse_device_t *device = g_ptr_array_index(devices, i);
         if (strcmp(device->backend, "alsa")) {
            continue;
         }
         if (!frame) {
            frame = gtk_frame_new(direction ? "ALSA playback PCMs" : "ALSA capture PCMs");
            column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_container_set_border_width(GTK_CONTAINER(column), 8);
            gtk_container_add(GTK_CONTAINER(frame), column);
         }
         gchar *description = g_strdup_printf("%s — %s", device->name, device->description[0] ? device->description : device->name);
         GtkWidget *label = gtk_label_new(description);
         gtk_label_set_xalign(GTK_LABEL(label), 0);
         gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
         gtk_box_pack_start(GTK_BOX(column), label, FALSE, FALSE, 0);
         g_free(description);
      }
      if (frame) {
         gtk_box_pack_start(GTK_BOX(audio_device_rows), frame, FALSE, FALSE, 0);
      }
   }
   GtkWidget *tip = gtk_label_new("Selecting a card saves its physical profile on the server. "
                                  "Audio capture and playback still require explicit graph routes. "
                                  "Changes are applied live to the server's audio endpoints; active streams may pause briefly.");
   gtk_label_set_xalign(GTK_LABEL(tip), 0);
   gtk_label_set_line_wrap(GTK_LABEL(tip), TRUE);
   gtk_box_pack_start(GTK_BOX(audio_device_rows), tip, FALSE, FALSE, 5);
   gtk_widget_show_all(audio_device_rows);
}
static void audio_devices_dialog_open(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_loaded || !audio_profile[0]) {
      audio_devices_fetch(NULL, NULL);
      return;
   }
   GtkWidget *top = gtk_widget_get_toplevel(audio_canvas);
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Server Audio Devices", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, "_Close",
                                                   GTK_RESPONSE_CLOSE, "_Refresh", GTK_RESPONSE_APPLY, "_Save Selections", GTK_RESPONSE_ACCEPT, NULL);
   gtk_window_set_default_size(GTK_WINDOW(dialog), 660, 510);
   GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 4);
   audio_device_rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(audio_device_rows), 8);
   gtk_container_add(GTK_CONTAINER(scroll), audio_device_rows);
   audio_devices_show_rows();
   gtk_widget_show_all(dialog);
   if (!audio_devices_ready) {
      audio_devices_fetch(NULL, NULL);
   }
   int response;
   while ((response = gtk_dialog_run(GTK_DIALOG(dialog))) == GTK_RESPONSE_APPLY) {
      audio_devices_fetch(NULL, NULL);
   }
   if (response == GTK_RESPONSE_ACCEPT && audio_editable) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(audio_device_rows));
      guint sent = 0;
      for (GList *it = children; it; it = it->next) {
         GtkWidget *frame = GTK_WIDGET(it->data);
         const char *name = g_object_get_data(G_OBJECT(frame), "pa-card-name");
         GtkWidget *check = g_object_get_data(G_OBJECT(frame), "pa-check");
         GtkWidget *mode = g_object_get_data(G_OBJECT(frame), "pa-mode");
         if (!name || !check || !mode) {
            continue;
         }
         const gboolean enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(check));
         const char *profile = gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode));
         gchar *data = g_strdup_printf("%d|%s", enabled ? 1 : 0, profile ? profile : "");
         if (routing_admin_command_event(audio_status, audio_profile, "audio-card-configure", data, name, NULL)) {
            sent++;
         }
         g_free(data);
      }
      if (audio_status) {
         gchar *msg = g_strdup_printf("Saving %u card selections to the server; restart to "
                                      "activate changed hardware profiles.",
                                      sent);
         audio_status_set( msg);
         g_free(msg);
      }
   }
   audio_device_rows = NULL;
   gtk_widget_destroy(dialog);
}
static rr_audio_route_document_t *audio_document;
static void audio_add_controls_update(void) {
   const gboolean enabled = audio_loaded && audio_editable && audio_document;
   if (audio_add_button)
      gtk_widget_set_sensitive(audio_add_button, enabled);
   if (audio_add_page_button)
      gtk_widget_set_sensitive(audio_add_page_button, enabled);
   if (audio_edit_page_button)
      gtk_widget_set_sensitive(audio_edit_page_button, enabled);
}

#include "gtk.server-gpio.inc"
static rr_audio_route_document_t *audio_applied_devices;
static gboolean audio_devices_changed(void) {
   const rr_audio_route_document_t *a = audio_applied_devices, *b = audio_document;
   if (!a || !b || a->capture_count != b->capture_count || a->sink_count != b->sink_count) return TRUE;
   for (unsigned i = 0; i < b->capture_count; i++) {
      const rr_audio_route_capture_node_t *x = &a->captures[i], *y = &b->captures[i];
      if (strcmp(x->name,y->name) || x->sample_rate_hz != y->sample_rate_hz || x->channels != y->channels || x->sink_ref != y->sink_ref || x->virtual_slot != y->virtual_slot) return TRUE;
   }
   for (unsigned i = 0; i < b->sink_count; i++) {
      const rr_audio_route_sink_node_t *x = &a->sinks[i], *y = &b->sinks[i];
      if (strcmp(x->name,y->name) || x->sample_rate_hz != y->sample_rate_hz || x->channels != y->channels) return TRUE;
   }
   for (unsigned i = 0; i < b->rig_count; i++) {
      const rr_audio_route_rig_t *y = &b->rigs[i];
      for (unsigned j = 0; j < a->rig_count; j++) {
         const rr_audio_route_rig_t *x = &a->rigs[j];
         if (!strcmp(x->uuid,y->uuid) && (strcmp(x->capture_device,y->capture_device) || strcmp(x->playback_device,y->playback_device) || strcmp(x->source_endpoint,y->source_endpoint) || strcmp(x->sink_endpoint,y->sink_endpoint) || x->capture_channel != y->capture_channel || x->playback_channels != y->playback_channels || x->playback_left_channel != y->playback_left_channel || x->playback_right_channel != y->playback_right_channel)) return TRUE;
      }
   }
   return FALSE;
}


static gint audio_drag_node = -1, audio_drag_source = -1, audio_drag_target = -1;
static guint audio_drag_source_pin, audio_drag_target_pin;
static gboolean audio_wire_armed; /* Click source, then destination. */
static double audio_drag_offset_x, audio_drag_offset_y;
/* Frozen during a block drag: occupied graph bounds + small working margin. */
static gboolean audio_drag_bounded;
static double audio_drag_limit_x = 100000., audio_drag_limit_y = 100000.;
static void audio_drag_edge_scroll(GdkEventMotion *event) {
   if (!audio_scroller || !audio_drag_bounded || !audio_edge_scroll_enabled) {
      return;
   }
   GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   double vw = gtk_adjustment_get_page_size(h);
   double vh = gtk_adjustment_get_page_size(v);
   double dx = 0., dy = 0.;
   double px = event->x - gtk_adjustment_get_value(h);
   double py = event->y - gtk_adjustment_get_value(v);
   if (px < 0. || py < 0. || px > vw || py > vh) {
      return; /* GTK pointer grab outside the viewport is not edge-panning. */
   }
   rrui_patch_edge_delta(px, py, vw, vh, 48., 18., &dx, &dy);
   double max_x = MAX(0., MIN(gtk_adjustment_get_upper(h) - vw, (audio_drag_limit_x + RR_GTK_GRAPH_NODE_W + 48.) * audio_zoom - vw));
   double max_y = MAX(0., MIN(gtk_adjustment_get_upper(v) - vh, (audio_drag_limit_y + RR_GTK_GRAPH_NODE_H + 48.) * audio_zoom - vh));
   gtk_adjustment_set_value(h, CLAMP(gtk_adjustment_get_value(h) + dx, 0., max_x));
   gtk_adjustment_set_value(v, CLAMP(gtk_adjustment_get_value(v) + dy, 0., max_y));
}

static double audio_drag_x, audio_drag_y;
static bool audio_dirty;
/* Bounded graph snapshots make local edits undoable independently of the
 * server's revisioned transaction log. A rejected PUT never becomes an
 * irreversible local operation. */
#define AUDIO_HISTORY_MAX 48
static rrui_patch_history_t audio_history;
static rrui_gtk_history_window_t *audio_history_window;
static gboolean audio_history_ready;
static GtkWidget *audio_history_undo_button, *audio_history_redo_button;
static gboolean audio_history_restoring;
static gboolean audio_history_timer_started;
/* Deliberately opt-in: automatic live PUTs may reopen hardware endpoints.
 * Each PUT remains revision-checked and server-authorized. */
static gboolean audio_live_apply_dispatch;
static gint64 audio_live_last_edit_us;
static void audio_save(GtkButton *button, gpointer unused);
static void audio_history_refresh(void) {
   gboolean editable = audio_loaded && audio_editable && audio_history_ready && !*audio_pending_kind && audio_drag_node < 0;
   rrui_gtk_history_refresh(audio_history_window, editable);
   gboolean graph_undo = editable &&
      rrui_patch_history_can_step(&audio_history, FALSE);
   gboolean graph_redo = editable &&
      rrui_patch_history_can_step(&audio_history, TRUE);
   gboolean marks_undo = server_annotations_visible && server_marks &&
      server_marks->undo->len > 0;
   gboolean marks_redo = server_annotations_visible && server_marks &&
      server_marks->redo->len > 0;
   if (GTK_IS_WIDGET(audio_history_undo_button))
      gtk_widget_set_sensitive(audio_history_undo_button, graph_undo || marks_undo);
   if (GTK_IS_WIDGET(audio_history_redo_button))
      gtk_widget_set_sensitive(audio_history_redo_button, graph_redo || marks_redo);
}
static void audio_history_reset(void) {
   if (!audio_history_ready) {
      rrui_patch_history_init(&audio_history, AUDIO_HISTORY_MAX);
      audio_history_ready = TRUE;
   }
   char *snapshot = audio_document ? rr_audio_route_document_format(audio_document) : NULL;
   rrui_patch_history_reset(&audio_history, snapshot);
   g_free(snapshot);
   audio_history_refresh();
}
static void audio_history_capture(void) {
   if (!audio_document || !audio_loaded || !audio_dirty || audio_history_restoring ||
       audio_drag_node >= 0) return;
   char *snapshot = rr_audio_route_document_format(audio_document);
   if (!snapshot) return;
   if (!audio_history_ready || !audio_history.states->len) {
      audio_history_reset();
   } else if (rrui_patch_history_capture(&audio_history, snapshot)) {
      audio_live_last_edit_us = g_get_monotonic_time();
   }
   g_free(snapshot);
}
static gboolean audio_history_tick(gpointer ignored) {
   (void)ignored;
   audio_history_capture();
   audio_history_refresh();
   if (audio_live_apply_enabled && audio_dirty && audio_loaded && audio_editable &&
       !*audio_pending_kind && audio_live_last_edit_us &&
       g_get_monotonic_time() - audio_live_last_edit_us >= 1000000) {
      audio_live_last_edit_us = 0; /* one attempt per edit; no retry storm */
      audio_live_apply_dispatch = TRUE;
      audio_save(NULL, NULL);
      audio_live_apply_dispatch = FALSE;
   }
   return G_SOURCE_CONTINUE;
}
static gboolean audio_history_restore(guint index, guint64 revision, gpointer user) {
   (void)user;
   /* Never roll a staged revision while a server Apply is unresolved. */
   if (!audio_loaded || !audio_editable || !audio_history_ready || *audio_pending_kind || audio_drag_node >= 0) return FALSE;
   audio_history_capture();
   if (revision != audio_history.revision || index == audio_history.current) return FALSE;
   gboolean redo = index > audio_history.current;
   const char *candidate = rrui_patch_history_at(&audio_history, index);
   if (!candidate) return FALSE;
   rr_audio_route_document_t *restored = g_new0(rr_audio_route_document_t, 1);
   if (!rr_audio_route_document_parse(candidate, restored, NULL, 0)) {
      g_free(restored);
      return FALSE;
   }
   audio_history_restoring = TRUE;
   g_clear_pointer(&audio_document, g_free);
   audio_document = restored;
   rrui_patch_history_commit_index(&audio_history, index);
   audio_dirty = TRUE;
   audio_page_fill(audio_active_page);
   audio_size_canvas();
   gtk_widget_queue_draw(audio_canvas);
   if (audio_status)
      audio_status_set( redo ? "Redo staged; APPLY to save." : "Undo staged; APPLY to save.");
   audio_history_restoring = FALSE;
   audio_live_last_edit_us = g_get_monotonic_time();
   audio_history_refresh();
   return TRUE;
}
static gboolean audio_history_step(gboolean redo) {
   audio_history_capture();
   if (!audio_history_ready || !rrui_patch_history_can_step(&audio_history, redo)) return FALSE;
   guint index = redo ? audio_history.current + 1 : audio_history.current - 1;
   return audio_history_restore(index, audio_history.revision, NULL);
}
static void audio_history_show(GtkButton *button, gpointer user) {
   (void)user;
   audio_history_capture();
   rrui_gtk_history_show(GTK_WIDGET(button), &audio_history_window, &audio_history,
      "SrvRouting — Undo History", "Selected server's staged graph snapshots. Restore stages a change; APPLY saves through server revision checks. Annotation history is separate.",
      audio_history_restore, NULL,
      audio_loaded && audio_editable && audio_history_ready && !*audio_pending_kind && audio_drag_node < 0);
}
static void audio_history_clicked(GtkButton *button, gpointer user) {
   (void)user;
   const gboolean redo = GTK_WIDGET(button) == audio_history_redo_button;
   if (!(audio_editable && audio_loaded && audio_history_step(redo)) &&
       server_annotations_visible && server_marks &&
       rr_marks_history(server_marks, redo))
      server_marks_save();
   audio_history_refresh();
}
/* All server page metadata comes from the staged and validated server
 * routing document, not the client's local logic-page global. */
static void audio_page_fill(unsigned wanted) {
   if (!audio_pages_combo || !audio_document) return;
   audio_page_refilling = TRUE;
   const size_t count = audio_document->page_count;
   rrui_gtk_patch_page_item_t *items =
      g_new0(rrui_gtk_patch_page_item_t, count);
   for (size_t i = 0; i < count; i++) {
      const rr_audio_route_page_t *p = &audio_document->pages[i];
      items[i] = (rrui_gtk_patch_page_item_t){
         .id=p->id, .name=p->title, .description=NULL
      };
   }
   audio_active_page = rrui_gtk_patch_pages_fill(
      GTK_COMBO_BOX_TEXT(audio_pages_combo), items, count, wanted);
   g_free(items);
   audio_page_refilling = FALSE;
}
static void audio_page_changed(GtkComboBox *combo, gpointer user) {
   (void)user;
   if (audio_page_refilling || !audio_document) {
      return;
   }
   const gchar *id = gtk_combo_box_get_active_id(combo);
   if (!id) {
      return;
   }
   unsigned page = (unsigned)g_ascii_strtoull(id, NULL, 10);
   if (page == audio_active_page || !rr_audio_route_page_valid(audio_document, page)) {
      return;
   }
   server_marks_save();
   g_clear_pointer(&audio_group_controller, rrui_patch_group_free);
   server_audio_motion_clear();
   audio_drag_node = audio_drag_source = audio_drag_target = -1;
   memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
   audio_active_page = page;
   audio_wire_armed = FALSE;
   audio_drag_source = audio_drag_target = -1;
   server_marks_reload();
   audio_size_canvas();
}
/* Server canvas colors are client-side page preferences, namespaced by
 * server profile. They never change a server audio graph or TLS identity. */
static char *audio_page_background_key(unsigned page) {
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, audio_view_identity(), -1);
   char *key = g_strdup_printf("server.audio.page.%s.%u.background", hash, page);
   g_free(hash);
   return key;
}
static void audio_page_background_draw(GtkWidget *canvas, cairo_t *cr) {
   char *key = audio_page_background_key(audio_active_page);
   char *saved = rrclient_database_setting_get(key);
   rrui_gtk_page_background_paint(cr, saved,
       gtk_widget_get_allocated_width(canvas),
       gtk_widget_get_allocated_height(canvas));
   g_free(saved);
   g_free(key);
}
static void audio_page_edit(GtkButton *button, gpointer user) {
   if (!audio_loaded || !audio_document || !audio_editable) return;
   const gboolean create = GPOINTER_TO_INT(user) != 0;
   rr_audio_route_page_t current = {0};
   for (unsigned i = 0; i < audio_document->page_count; i++)
      if (audio_document->pages[i].id == audio_active_page)
         current = audio_document->pages[i];
   GtkWidget *owner = GTK_IS_WIDGET(button) ? GTK_WIDGET(button) : audio_canvas;
   char *color_key = audio_page_background_key(audio_active_page);
   char *saved_color = create ? NULL : rrclient_database_setting_get(color_key);
   rrui_gtk_patch_page_edit_result_t result = {0};
   const gboolean accepted = rrui_gtk_patch_page_edit_dialog(
      owner,create,current.title,current.description,saved_color,
      79,255,!create && audio_active_page != 1,&result);
   g_free(saved_color);
   g_free(color_key);
   if (accepted) {
      unsigned id = audio_active_page;
      const gboolean deleting = result.delete_requested;
      const gboolean ok = deleting ?
         rr_audio_route_page_remove(audio_document, id, result.delete_blocks) :
         create ? rr_audio_route_page_add(audio_document,result.name,result.description,&id) :
                  rr_audio_route_page_update(audio_document,id,result.name,result.description);
      if (ok) {
         if (!deleting) {
            char *key = audio_page_background_key(id);
            rrclient_database_setting_set(key,result.background);
            g_free(key);
         }
         server_marks_save();
         audio_page_fill(deleting ? 1 : id);
         server_marks_reload();
         memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
         audio_dirty = TRUE;
         audio_size_canvas();
         if (audio_status)
            audio_status_set(
               deleting ? "Page deleted (and explicitly selected removable blocks removed). APPLY to save; Undo available."
                        : "Server page staged; APPLY to persist.");
      } else if (audio_status) {
         audio_status_set(
            deleting ? "Page not empty or contains protected rig/worker or cross-page trunk blocks. Move or remove them first."
                     : "Could not update the selected page.");
      }
   }
   rrui_gtk_patch_page_edit_result_clear(&result);
}

static const rr_audio_route_rig_t *audio_override(const char *uuid) {
   if (!audio_document || !uuid) {
      return NULL;
   }
   for (unsigned i = 0; i < audio_document->rig_count; i++) {
      if (!g_ascii_strcasecmp(audio_document->rigs[i].uuid, uuid)) {
         return &audio_document->rigs[i];
      }
   }
   return NULL;
}
static rr_audio_route_rig_t *audio_edit_override(const char *uuid) {
   if (!audio_document) {
      audio_document = g_new0(rr_audio_route_document_t, 1);
      rr_audio_route_document_init(audio_document);
   }
   return rr_audio_route_document_ensure(audio_document, uuid);
}
static rr_audio_route_state_t audio_rig_state(const char *uuid) {
   return rr_audio_route_document_state(audio_document, uuid);
}
static void audio_block_position(guint rig_index, guint slot, double *x, double *y) {
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
   const rr_audio_route_rig_t *saved = audio_override(rig->id);
   if (saved && saved->placed[slot]) {
      *x = saved->x[slot];
      *y = saved->y[slot];
   } else {
      *x = server_specs[slot].x;
      *y = server_specs[slot].y + rig_index * 1150.;
   }
}
/* Free-floating capture sources follow all SDR continuation nodes so
 * existing rig/modem/speaker/SDR indices and wiring remain stable. */
static guint audio_card_index_for_sink(guint sink_index) {
   if (audio_document) {
      for (guint i = 0; i < audio_document->capture_count; i++) {
         if (audio_document->captures[i].sink_ref == sink_index + 1u) {
            return i;
         }
      }
   }
   return G_MAXUINT;
}
static guint audio_card_speaker_channels(guint card_index) {
   if (!audio_document || card_index >= audio_document->capture_count) {
      return 0;
   }
   const guint ref = audio_document->captures[card_index].sink_ref;
   return ref && ref <= audio_document->sink_count ? audio_document->sinks[ref - 1].channels : 0;
}
static guint audio_capture_base(void) {
   guint count = (audio_rigs ? audio_rigs->len : 0) * SB_COUNT + (audio_modems ? audio_modems->len : 0);
   for (guint i = 0; audio_modems && i < audio_modems->len; i++) {
      const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, i);
      if (worker->is_sdr) {
         count += 3;
      }
   }
   return count;
}
/* SDR continuation nodes live after the physical sink nodes; map each
 * node back to its own slice and slot without borrowing a rig identity. */
static gboolean audio_sdr_node(guint node, guint *modem_index, guint *part) {
   const guint rigs = audio_rigs ? audio_rigs->len : 0;
   const guint modems = audio_modems ? audio_modems->len : 0;
   const guint base = rigs * SB_COUNT + modems;
   if (node < base || node >= audio_capture_base() || !audio_modems) {
      return FALSE;
   }
   guint ordinal = (node - base) / 3u;
   for (guint i = 0; i < modems; i++) {
      const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, i);
      if (!worker->is_sdr) {
         continue;
      }
      if (ordinal-- == 0) {
         if (modem_index) {
            *modem_index = i;
         }
         if (part) {
            *part = 1 + (node - base) % 3u;
         }
         return TRUE;
      }
   }
   return FALSE;
}
static gboolean audio_sdr_position(guint modem_index, unsigned part, double *x, double *y) {
   if (!x || !y || part >= RR_AUDIO_ROUTE_SDR_BLOCKS || !audio_modems || modem_index >= audio_modems->len) {
      return FALSE;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   if (!worker->is_sdr) {
      return FALSE;
   }
   const rr_audio_route_sdr_t *saved = audio_document ? rr_audio_route_document_sdr(audio_document, worker->name, false) : NULL;
   if (saved && saved->placed[part]) {
      *x = saved->x[part];
      *y = saved->y[part];
      return TRUE;
   }
   guint order = 0;
   for (guint i = 0; i < modem_index; i++) {
      const rr_server_audio_modem_view_t *previous = g_ptr_array_index(audio_modems, i);
      if (previous->is_sdr) {
         order++;
      }
   }
   *x = 40. + part * 350.;
   *y = 1120. + order * 245.;
   return TRUE;
}
/* Typed source-to-sink control links may bridge rig backends, but never
 * synthesize a PTT assertion or create frequency/mode feedback cycles. */
static gboolean audio_rig_control_link_edit(guint from, guint from_pin, guint to, guint to_pin, gboolean enable) {
   if (!audio_editable || !audio_loaded || !audio_document || !audio_rigs || !((from_pin == 4 && to_pin == 2) || (from_pin == 5 && to_pin == 3))) {
      return FALSE;
   }
   const guint fixed = audio_rigs->len * SB_COUNT;
   if (from >= fixed || to >= fixed || from % SB_COUNT != SB_RIG || to % SB_COUNT != SB_RIG || from / SB_COUNT == to / SB_COUNT) {
      return FALSE;
   }
   const rr_server_audio_rig_view_t *source = g_ptr_array_index(audio_rigs, from / SB_COUNT);
   const rr_server_audio_rig_view_t *target = g_ptr_array_index(audio_rigs, to / SB_COUNT);
   rr_audio_route_rig_t *saved = audio_edit_override(target->id);
   if (!saved) {
      return FALSE;
   }
   char *connection = from_pin == 4 ? saved->frequency_source_rig : saved->mode_source_rig;
   if (!enable && strcmp(connection, source->id)) {
      return FALSE;
   }
   char previous[64];
   g_strlcpy(previous, connection, sizeof(previous));
   g_strlcpy(connection, enable ? source->id : "", 64);
   char *validated = rr_audio_route_document_format(audio_document);
   if (!validated) {
      g_strlcpy(connection, previous, 64);
      return FALSE;
   }
   g_free(validated);
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}
static gboolean audio_sdr_control_link_edit(guint from, guint from_pin, guint to, guint to_pin, gboolean enable) {
   if (!audio_editable || !audio_loaded || !audio_document || !audio_rigs || !audio_modems ||
       !((from_pin == 4 && to_pin == 1) || (from_pin == 5 && to_pin == 2))) {
      return FALSE;
   }
   const guint fixed = audio_rigs->len * SB_COUNT;
   if (from >= fixed || from % SB_COUNT != SB_RIG || to < fixed || to >= fixed + audio_modems->len) {
      return FALSE;
   }
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, from / SB_COUNT);
   const rr_server_audio_modem_view_t *sdr = g_ptr_array_index(audio_modems, to - fixed);
   if (!sdr->is_sdr) {
      return FALSE;
   }
   rr_audio_route_sdr_t *slice = rr_audio_route_document_sdr(audio_document, sdr->name, TRUE);
   if (!slice) {
      return FALSE;
   }
   char *source = from_pin == 4 ? slice->frequency_source_rig : slice->mode_source_rig;
   if (!enable && strcmp(source, rig->id)) {
      return FALSE;
   }
   char previous[64];
   g_strlcpy(previous, source, sizeof(previous));
   g_strlcpy(source, enable ? rig->id : "", 64);
   /* Validate SDR VFO/control dependencies just like rig-to-rig links.
    * A rejected graph must leave the staged editor state unchanged. */
   char *validated = rr_audio_route_document_format(audio_document);
   if (!validated) {
      g_strlcpy(source, previous, 64);
      return FALSE;
   }
   g_free(validated);
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}
static gboolean audio_sdr_edge_edit(guint from, guint to, gboolean enable) {
   if (!audio_loaded || !audio_editable || !audio_document || !audio_modems) {
      return FALSE;
   }
   const guint fixed = (audio_rigs ? audio_rigs->len : 0) * SB_COUNT;
   const guint count = audio_modems->len;
   guint modem_index = G_MAXUINT, part = 0, src_part = 0;
   if (from >= fixed && from < fixed + count) {
      modem_index = from - fixed;
      const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
      if (!worker->is_sdr) {
         return FALSE;
      }
      src_part = 0;
   } else if (audio_sdr_node(from, &modem_index, &src_part)) {
      if (src_part >= 3) {
         return FALSE;
      }
   } else {
      return FALSE;
   }
   guint destination_modem = G_MAXUINT;
   if (!audio_sdr_node(to, &destination_modem, &part) || destination_modem != modem_index || part != src_part + 1) {
      return FALSE;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   rr_audio_route_sdr_t *state = rr_audio_route_document_sdr(audio_document, worker->name, true);
   if (!state) {
      return FALSE;
   }
   state->edges[src_part] = enable;
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}
static gboolean audio_modem_position(guint modem_index, double *x, double *y, guint *rig_index) {
   if (!audio_modems || modem_index >= audio_modems->len || !x || !y) {
      return FALSE;
   }
   const rr_server_audio_modem_view_t *modem = g_ptr_array_index(audio_modems, modem_index);
   if (modem->is_sdr) {
      /* No physical rig owns this receiver. Each slice gets an isolated row
       * of source -> RX mixer -> codec -> subscriber transport blocks. */
      if (!audio_sdr_position(modem_index, 0, x, y)) {
         return FALSE;
      }
      if (rig_index) {
         *rig_index = 0;
      }
      return TRUE;
   }
   if (!audio_rigs) {
      return FALSE;
   }
   for (guint i = 0; i < audio_rigs->len; i++) {
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, i);
      if (strcmp(rig->id, modem->rig_uuid)) {
         continue;
      }
      const rr_audio_route_modem_t *saved = rr_audio_route_document_modem(audio_document, modem->rig_uuid, modem->name, false);
      if (saved && saved->placed) {
         *x = saved->x;
         *y = saved->y;
         if (rig_index) {
            *rig_index = i;
         }
         return TRUE;
      }
      guint index = 0;
      for (guint j = 0; j < modem_index; j++) {
         const rr_server_audio_modem_view_t *previous = g_ptr_array_index(audio_modems, j);
         if (!strcmp(previous->rig_uuid, modem->rig_uuid)) {
            index++;
         }
      }
      double anchor_x, anchor_y;
      audio_block_position(i, SB_SERIAL, &anchor_x, &anchor_y);
      *x = anchor_x + 350. + (index % 3) * 345.;
      *y = anchor_y + (index / 3) * 245.;
      if (rig_index) {
         *rig_index = i;
      }
      return TRUE;
   }
   return FALSE;
}
static gboolean audio_modem_link_edit(guint modem_index, guint destination, gboolean enable) {
   if (!audio_loaded || !audio_editable || !audio_document || !audio_modems || modem_index >= audio_modems->len ||
       (destination != SB_GAIN_CODEC && destination != SB_TX_16)) {
      return FALSE;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   /* A provisioned SDR source can be wired while USB capture is offline.
    * The worker remains inert until connected; graph cables are persisted
    * independently of whether hardware is currently present. */
   /* No cable from an independent SDR stream may target a rig mixer. */
   if (worker->is_sdr || !worker->online || !worker->pcm_output) {
      return FALSE;
   }
   double x, y;
   guint rig_index = 0;
   if (!audio_modem_position(modem_index, &x, &y, &rig_index)) {
      return FALSE;
   }
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
   if (destination == SB_TX_16 && !rig->has_tx) {
      return FALSE;
   }
   const unsigned previous_count = audio_document->modem_count;
   rr_audio_route_modem_t *override = rr_audio_route_document_modem(audio_document, rig->id, worker->name, true);
   if (!override) {
      return FALSE;
   }
   const rr_audio_route_modem_t previous = *override;
   if (g_str_has_prefix(worker->name, "rrs.") && (audio_document->modem_count > previous_count || override->inherit_routing)) {
      /* A script port is SILENT until an administrator adds its exact
       * cable. Never seed its edges from ordinary rig/modem defaults. */
      override->network = false;
      override->playback = false;
      override->inherit_routing = false;
   } else if (override->inherit_routing) {
      rr_audio_route_document_modem_state(audio_document, rig->id, worker->name, &override->network, &override->playback);
      override->inherit_routing = false;
   }
   if (destination == SB_GAIN_CODEC) {
      override->network = enable;
   } else {
      override->playback = enable;
   }
   rr_audio_route_state_t state = audio_rig_state(rig->id);
   state.aux_to_transport = override->network;
   state.aux_to_playback = override->playback;
   rr_audio_route_matrix_t matrix;
   if (!rr_audio_route_compile_matrix(&state, &matrix)) {
      *override = previous;
      audio_document->modem_count = previous_count;
      return FALSE;
   }
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   if (audio_status) {
      audio_status_set( "Modem PCM cable staged; APPLY to update the server.");
   }
   return TRUE;
}
static gboolean audio_modem_hq_link_edit(guint modem_index, gboolean enable) {
   if (!audio_loaded || !audio_editable || !audio_document || !audio_modems || modem_index >= audio_modems->len) {
      return FALSE;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   if (worker->is_sdr || !worker->modem_hq_rate) {
      return FALSE;
   }
   rr_audio_route_modem_t *row = rr_audio_route_document_modem(audio_document, worker->rig_uuid, worker->name, true);
   if (!row) {
      return FALSE;
   }
   row->hq_input = enable;
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   if (audio_status) {
      audio_status_set( "Native-rate modem PCM cable staged; APPLY to activate.");
   }
   return TRUE;
}
static gboolean audio_link_on(const rr_audio_route_state_t *r, guint src, guint dst) {
   if (src == SB_CAPTURE && dst == SB_RX_HQ) {
      return r->capture_to_rx;
   }
   if (src == SB_RX_HQ && dst == SB_RX_SRC) {
      return TRUE;
   }
   if (src == SB_RX_SRC && dst == SB_RX_16) {
      return TRUE;
   }
   if (src == SB_RX_16 && dst == SB_GAIN_CODEC) {
      return r->remote_rx;
   }
   if (src == SB_SERIAL && dst == SB_GAIN_CODEC) {
      return r->aux_to_transport;
   }
   if (src == SB_SERIAL && dst == SB_TX_16) {
      return r->aux_to_playback;
   }
   if (src == SB_GAIN_CODEC && dst == SB_NET_RX) {
      return TRUE;
   }
   if (src == SB_RX_16 && dst == SB_GAIN_SERIAL) {
      return r->serial_rx;
   }
   if (src == SB_NET_TX && dst == SB_GAIN_SERIAL) {
      return r->talkback_to_serial;
   }
   if (src == SB_RX_HQ && dst == SB_TX_HQ) {
      return r->capture_monitor && r->capture_to_rx;
   }
   if (src == SB_GAIN_SERIAL && dst == SB_SERIAL) {
      return r->modem_input_enabled;
   }
   if (src == SB_NET_TX && dst == SB_TX_16) {
      return r->tx_playback;
   }
   if (src == SB_TX_16 && dst == SB_TX_SRC) {
      return TRUE;
   }
   if (src == SB_TX_SRC && dst == SB_TX_HQ) {
      return TRUE;
   }
   if (src == SB_TX_HQ && dst == SB_PLAYBACK) {
      return r->playback_to_device;
   }
   return FALSE;
}
static gboolean audio_link_supported(guint src, guint dst) {
   return (src == SB_CAPTURE && dst == SB_RX_HQ) ||
          (src == SB_RX_16 && (dst == SB_GAIN_CODEC || dst == SB_GAIN_SERIAL)) || (src == SB_SERIAL && (dst == SB_GAIN_CODEC || dst == SB_TX_16)) ||
          (src == SB_NET_TX && (dst == SB_TX_16 || dst == SB_GAIN_SERIAL)) || (src == SB_TX_HQ && dst == SB_PLAYBACK) ||
          (src == SB_GAIN_SERIAL && dst == SB_SERIAL) || (src == SB_RX_HQ && dst == SB_TX_HQ);
}
static gboolean audio_link_edit(guint rig_index, guint src, guint dst, gboolean enable) {
   if (!audio_loaded || !audio_editable || !audio_rigs || rig_index >= audio_rigs->len || !audio_link_supported(src, dst)) {
      return FALSE;
   }
   rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
   rr_audio_route_rig_t *rig = audio_edit_override(view->id);
   if (!rig) {
      return FALSE;
   }
   rr_audio_route_state_t before = rig->state;
   if (src == SB_CAPTURE) {
      if (!view->has_rx) {
         return FALSE;
      }
      rig->state.capture_to_rx = enable;
   } else if (dst == SB_GAIN_CODEC && src == SB_RX_16) {
      rig->state.remote_rx = enable;
   } else if (dst == SB_GAIN_CODEC && src == SB_SERIAL) {
      rig->state.aux_to_transport = enable;
   } else if (dst == SB_TX_16 && src == SB_SERIAL) {
      if (!view->has_tx) {
         return FALSE;
      }
      rig->state.aux_to_playback = enable;
   } else if (dst == SB_GAIN_SERIAL && src == SB_RX_16) {
      rig->state.serial_rx = enable;
   } else if (dst == SB_GAIN_SERIAL && src == SB_NET_TX) {
      rig->state.talkback_to_serial = enable;
   } else if (src == SB_GAIN_SERIAL && dst == SB_SERIAL) {
      rig->state.modem_input_enabled = enable;
   } else if (src == SB_TX_HQ && dst == SB_PLAYBACK) {
      /* Allow a valid PCM cable even if audio.sink=none is currently
       * configured. The separate host device selection still controls
       * whether a physical TX/playback endpoint is available. */
      rig->state.playback_to_device = enable;
   } else if (src == SB_RX_HQ && dst == SB_TX_HQ) {
      if (!view->has_rx || !view->has_tx) {
         return FALSE;
      }
      rig->state.capture_monitor = enable;
   } else if (src == SB_NET_TX) {
      if (!view->has_tx) {
         return FALSE;
      }
      rig->state.tx_playback = enable;
   }
   rr_audio_route_matrix_t route_validation;
   if (!rr_audio_route_compile_matrix(&rig->state, &route_validation)) {
      rig->state = before;
      return FALSE;
   }
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   if (audio_status) {
      audio_status_set( "PCM cable staged. APPLY to change the live server.");
   }
   return TRUE;
}
/* Physical device pin rows are laid out per *side*: playback inputs on
 * the left, capture outputs on the right. 10px stereo input spacing used
 * to overlay 19/34px tabs and obscure FR on full-duplex cards. */
static double audio_card_pin_y(unsigned count, unsigned channel) {
   if (count <= 1u)
      return RR_GTK_GRAPH_PIN_MONO_Y;
   if (count == 2u)
      return channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y;
   return 70. + 28. * channel;
}
static double audio_card_visual_height(unsigned playback, unsigned capture) {
   const unsigned lanes = MAX(playback, capture);
   return MAX((double)RR_GTK_GRAPH_COMPACT_H,
              lanes ? audio_card_pin_y(lanes, lanes - 1u) + 23. : RR_GTK_GRAPH_COMPACT_H);
}
static void audio_size_canvas(void) {
   if (!audio_canvas) {
      return;
   }
   guint rigs = audio_rigs ? audio_rigs->len : 0;
   double width = 1200., height = MAX(900., 40. + rigs * 1150.);
   for (guint i = 0; i < rigs; i++) {
      /* Include both saved and default block coordinates. Previously only
       * saved positions grew the canvas, while the default layout extends
       * beyond x=1790; those untouched blocks could be drawn off-canvas
       * and no amount of panning would reach them. */
      for (guint p = 0; p < SB_COUNT; p++) {
         /* Retired hardware blocks do not occupy the server patchbay. */
         if (p == SB_CAPTURE || p == SB_PLAYBACK) {
            continue;
         }
         double x, y;
         audio_block_position(i, p, &x, &y);
         if (isfinite(x) && isfinite(y)) {
            width = MAX(width, x + RR_GTK_GRAPH_NODE_W + 220.);
            height = MAX(height, y + RR_GTK_GRAPH_NODE_H + 220.);
         }
      }
   }
   if (srvgpio_blocks) for (guint i=0;i<srvgpio_blocks->len;i++) {
      const srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
      width=MAX(width,b->x+RR_GTK_GRAPH_NODE_W+50.);
      height=MAX(height,b->y+RR_GTK_GRAPH_NODE_H+100.);
   }
   rr_marks_bounds(server_marks, &width, &height);
   if (audio_document) {
      for (unsigned i = 0; i < audio_document->sink_count; i++) {
         const rr_audio_route_sink_node_t *node = &audio_document->sinks[i];
         width = MAX(width, node->x + RR_GTK_GRAPH_NODE_W + 40.);
         height = MAX(height, node->y + RR_GTK_GRAPH_NODE_H + 40.);
      }
      for (unsigned i = 0; i < audio_document->capture_count; i++) {
         const rr_audio_route_capture_node_t *node = &audio_document->captures[i];
         const rr_audio_route_sink_node_t *speaker =
            node->sink_ref && node->sink_ref <= audio_document->sink_count
            ? &audio_document->sinks[node->sink_ref - 1u] : NULL;
         width = MAX(width, node->x + RR_GTK_GRAPH_NODE_W + 40.);
         height = MAX(height, node->y + audio_card_visual_height(speaker ? speaker->channels : 0, node->channels) + 40.);
      }
   }
   if (audio_modems) {
      for (guint i = 0; i < audio_modems->len; i++) {
         double x, y;
         if (audio_modem_position(i, &x, &y, NULL)) {
            width = MAX(width, x + RR_GTK_GRAPH_NODE_W + 40.);
            height = MAX(height, y + RR_GTK_GRAPH_NODE_H + 40.);
         }
      }
   }
   if (audio_modems) {
      for (guint i = 0; i < audio_modems->len; i++) {
         const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, i);
         if (!worker->is_sdr) {
            continue;
         }
         for (unsigned part = 1; part < RR_AUDIO_ROUTE_SDR_BLOCKS; part++) {
            double x = 0., y = 0.;
            if (audio_sdr_position(i, part, &x, &y)) {
               width = MAX(width, x + RR_GTK_GRAPH_NODE_W + 40.);
               height = MAX(height, y + RR_GTK_GRAPH_NODE_H + 40.);
            }
         }
      }
   }
   for (unsigned i = 0; audio_document && i < audio_document->trunk_count; i++) {
      const rr_audio_route_trunk_t *t = &audio_document->trunks[i];
      for (unsigned side = 0; side < 2; side++) {
         if (t->page[side] != audio_active_page) {
            continue;
         }
         width = MAX(width, t->x[side] + RR_GTK_GRAPH_NODE_W + 40.);
         height = MAX(height, t->y[side] + RRUI_TRUNK_HEADER_HEIGHT + (t->circuits + 1u) * RRUI_TRUNK_ROW_HEIGHT + RRUI_TRUNK_FOOTER_HEIGHT + 40.);
      }
   }
   if (audio_drag_bounded) {
      width = MAX(width, audio_drag_limit_x + RR_GTK_GRAPH_NODE_W + 48.);
      height = MAX(height, audio_drag_limit_y + RR_GTK_GRAPH_NODE_H + 48.);
   }
   /* Keep enough free workspace for mouse-drag panning even when the
    * graph is smaller than the scrolled window (notably on 4K displays). */
   if (audio_scroller) {
      int viewport_w = gtk_widget_get_allocated_width(audio_scroller);
      int viewport_h = gtk_widget_get_allocated_height(audio_scroller);
      if (viewport_w > 1 && viewport_h > 1) {
         width = MAX(width + 220., ((double)viewport_w + 480.) / audio_zoom);
         height = MAX(height + 220., ((double)viewport_h + 360.) / audio_zoom);
      }
   }
   gtk_widget_set_size_request(audio_canvas, (int)ceil(width * audio_zoom), (int)ceil(height * audio_zoom));
   gtk_widget_queue_draw(audio_canvas);
}
/* Re-evaluate available pan room when the window/viewport is resized.
 * Needed when the canvas was first sized before GTK realized the tab. */
static void audio_scroller_resized(GtkWidget *widget, GtkAllocation *allocation, gpointer unused) {
   (void)widget;
   (void)unused;
   if (!audio_canvas || !allocation || allocation->width <= 1 || allocation->height <= 1) {
      return;
   }
   int minimum_w = allocation->width + 480;
   int minimum_h = allocation->height + 360;
   int request_w = -1, request_h = -1;
   gtk_widget_get_size_request(audio_canvas, &request_w, &request_h);
   if (request_w < minimum_w || request_h < minimum_h) {
      audio_size_canvas();
   }
}
static void server_audio_view_clear(server_audio_view_t *view) {
   if (!view) {
      return;
   }
   for (guint i = 0; i < view->count; i++) {
      g_free(view->ids[i]);
      g_free(view->details[i]);
      g_free(view->titles[i]);
   }
   g_free(view->ids);
   g_free(view->details);
   g_free(view->titles);
   for (guint i = 0; view->port_labels && i < view->count * 32u; i++) {
      g_free(view->port_labels[i]);
   }
   g_free(view->port_labels);
   g_free(view->nodes);
   g_free(view->ports);
   g_free(view->edges);
   memset(view, 0, sizeof(*view));
}
static void server_audio_motion_clear(void) {
   if (audio_motion_view_valid) {
      server_audio_view_clear(&audio_motion_view);
      audio_motion_view_valid = FALSE;
   }
}
static void server_audio_edge(server_audio_view_t *v, guint rig_index, guint src, guint dst) {
   v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){
      .from = rig_index * SB_COUNT + src,
      .to = rig_index * SB_COUNT + dst,
      .kind = RR_GTK_GRAPH_NORMAL
   };
}
/* The editor retains disconnected/offline sound-card blocks for repair.
 * Only mark a card stale when the server has supplied a complete inventory;
 * never mistake an inventory still being fetched for a missing device.
 * Opaque URI patterns and default aliases remain unresolved until opened. */
static gboolean audio_card_endpoint_in_inventory(const char *configured, gboolean capture) {
   if (!audio_devices_ready || !configured || !*configured ||
       !strcmp(configured, "default") || g_str_has_suffix(configured, "://default") ||
       strstr(configured, "dev="))
      return TRUE;
   /* Arbitrary ALSA PCM names (hw:, plughw:, default, etc.) and numeric
    * Pulse indices are resolvable by the backend but need not appear
    * literally in the discovery catalog. Never mark those dead based only
    * on a nonmatching label. */
   if (g_str_has_prefix(configured, "alsa://") ||
       (g_str_has_prefix(configured, "pulse://") &&
        strspn(configured + strlen("pulse://"), "0123456789") == strlen(configured + strlen("pulse://"))))
      return TRUE;
   GPtrArray *devices = capture ? audio_capture_devices : audio_playback_devices;
   for (guint i = 0; devices && i < devices->len; i++) {
      const server_pulse_device_t *endpoint = g_ptr_array_index(devices, i);
      if (!g_strcmp0(configured, endpoint->uri) || !g_strcmp0(configured, endpoint->name))
         return TRUE;
   }
   return FALSE;
}
static void server_audio_view_build(server_audio_view_t *v) {
   memset(v, 0, sizeof(*v));
   guint rigs = audio_rigs ? audio_rigs->len : 0;
   guint modems = audio_modems ? audio_modems->len : 0;
   const guint captures = audio_document ? audio_document->capture_count : 0;
   guint sdrs = 0;
   for (guint i = 0; i < modems; i++) {
      if (((const rr_server_audio_modem_view_t *)g_ptr_array_index(audio_modems, i))->is_sdr) {
         sdrs++;
      }
   }
   const guint existing = rigs * SB_COUNT + modems + sdrs * 3u + captures;
   const guint trunks = audio_document ? audio_document->trunk_count : 0;
   v->count = existing + trunks * 2u + (srvgpio_blocks ? srvgpio_blocks->len : 0);
   v->nodes = g_new0(rr_gtk_graph_node_t, MAX(v->count, 1u));
   v->ports = g_new0(rr_gtk_graph_port_t, MAX(v->count, 1u) * 32u);
   v->port_labels = g_new0(gchar *, MAX(v->count, 1u) * 32u);
   v->ids = g_new0(gchar *, MAX(v->count, 1u));
   v->details = g_new0(gchar *, MAX(v->count, 1u));
   v->titles = g_new0(gchar *, MAX(v->count, 1u));
   v->edges = g_new0(rr_gtk_graph_edge_t, MAX(rigs * 20u + modems * 5u + sdrs * 3u + (audio_document ? audio_document->sink_edge_count : 0) +
                                                 (audio_document ? audio_document->capture_edge_count : 0) + trunks * (RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS * 2u + 1u) +
                                                 (srvgpio_links ? srvgpio_links->len : 0),
                                              1u));
   static const guint topology[][2] = {{SB_CAPTURE, SB_RX_HQ},      {SB_RX_HQ, SB_RX_SRC},       {SB_RX_SRC, SB_RX_16},      {SB_RX_16, SB_GAIN_CODEC},
                                       {SB_SERIAL, SB_GAIN_CODEC},  {SB_SERIAL, SB_TX_16},       {SB_GAIN_CODEC, SB_NET_RX}, {SB_RX_16, SB_GAIN_SERIAL},
                                       {SB_GAIN_SERIAL, SB_SERIAL}, {SB_NET_TX, SB_GAIN_SERIAL}, {SB_RX_HQ, SB_TX_HQ},       {SB_NET_TX, SB_TX_16},
                                       {SB_TX_16, SB_TX_SRC},       {SB_TX_SRC, SB_TX_HQ},       {SB_TX_HQ, SB_PLAYBACK}};
   for (guint i = 0; i < rigs; i++) {
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, i);
      rr_audio_route_state_t state = audio_rig_state(rig->id);
      /* audio.source describes the rig's existing fwdsp source, not its
       * independently routable physical capture_device. */
      const char *rig_capture=rig->audio_source;
      const char *rig_playback=rig->audio_sink;
      for (guint slot = 0; slot < SB_COUNT; slot++) {
         guint n = i * SB_COUNT + slot;
         rr_gtk_graph_node_t *node = &v->nodes[n];
         rr_gtk_graph_port_t *pins = &v->ports[n * 32u];
         const server_block_spec_t *spec = &server_specs[slot];
         double x, y;
         audio_block_position(i, slot, &x, &y);
         /* Reuse the rig's configured generator; never create another DSP source. */
         const gboolean pink_generator=slot==SB_CAPTURE && g_str_has_prefix(rig_capture,"src.");
         const gboolean named_sink=slot==SB_PLAYBACK && g_str_has_prefix(rig_playback,"sink.");
         /* Only the backend control node has a special suffix. All other
          * per-rig blocks use their spec name; physical sinks are separate. */
         v->ids[n] = pink_generator ? g_strdup_printf("%s.%s",rig->alias,rig_capture) :
                        named_sink ? g_strdup_printf("%s.%s",rig->alias,rig_playback) :
                        slot == SB_RIG ? g_strdup_printf("%s.backend", rig->alias) : g_strdup_printf("%s.%s", rig->alias, spec->name);
         if (pink_generator) {
             v->details[n]=g_strdup("Existing src.pink generator · RX pink-noise PCM source");
          } else if (slot == SB_GAIN_CODEC || slot == SB_GAIN_SERIAL) {
            v->details[n] = g_strdup_printf("%u%% · server mixer", slot == SB_GAIN_CODEC ? state.remote_gain_percent : state.serial_gain_percent);
         } else if (slot == SB_RX_SRC) {
            v->details[n] = g_strdup_printf("%u Hz → 16000 Hz", rig->hq_rate);
         } else if (slot == SB_TX_SRC) {
            v->details[n] = g_strdup_printf("16000 Hz → %u Hz", rig->hq_rate);
         } else if (slot == SB_CAPTURE || slot == SB_PLAYBACK) {
            const rr_audio_route_rig_t *selected_device = audio_override(rig->id);
            const char *name = selected_device ? (slot == SB_CAPTURE ? selected_device->capture_device : selected_device->playback_device) : "";
            if (slot == SB_PLAYBACK && selected_device && selected_device->playback_channels) {
               v->details[n] =
                  g_strdup_printf("%s · %u Hz · %s · %u ch · L→%u R→%u", rig->pulse ? "Pulse/PipeWire" : "fwdsp endpoint", rig->hq_rate,
                                  *name                ? name
                                  : slot == SB_CAPTURE ? rig->capture_device
                                                       : rig->playback_device,
                                  selected_device->playback_channels, selected_device->playback_left_channel, selected_device->playback_right_channel);
            } else {
               v->details[n] = g_strdup_printf("%s · %u Hz · %s", rig->pulse ? "Pulse/PipeWire" : "fwdsp endpoint", rig->hq_rate,
                                               *name                ? name
                                               : slot == SB_CAPTURE ? rig->capture_device
                                                                    : rig->playback_device);
            }
         } else if (slot == SB_RIG) {
            v->details[n] = g_strdup_printf("Backend %s · rig %s · %s. Physical microphone "
                                            "and speaker PCM are owned by independent sound-card blocks.",
                                            rig->backend_type, rig->alias,
                                            rig->backend_enabled ? "control only" : "DISABLED (enabled=false)");
         } else if (slot == SB_NET_RX) {
            v->details[n] = g_strdup("Outbound RX PCM: fwdsp encodes server RX audio for subscribed "
                                     "listeners. This endpoint does not connect to TX.");
         } else if (slot == SB_NET_TX) {
            v->details[n] = g_strdup_printf("Inbound TX PCM: decoded audio from an authorized remote "
                                            "talker enters the separate TX mixer. PTT is enforced "
                                            "by the server. Talkback fan-out %s",
                                            state.talkback_to_codec ? "ON" : "OFF");
         } else if (slot == SB_SERIAL) {
            v->details[n] = g_strdup("16 kHz PCM IN/OUT · output may feed network mixer; no PTT");
         } else {
            v->details[n] = g_strdup("Shared PCM engine");
         }
         *node = (rr_gtk_graph_node_t){.x = x,
                                       .y = y,
                                       .selected = audio_selected_nodes[n],
                                       .title = pink_generator ? rig_capture : named_sink ? rig_playback : v->ids[n],
                                       /* UUID stays in v->ids/details for tooltips, not as pin text. */
                                       .subtitle = pink_generator ? (!strcmp(rig_capture,"src.pink") ? "Signal Generator · Pink Noise" : "Configured Signal Source")
                                                    : named_sink ? "Configured Signal Sink"
                                                    : slot == SB_RIG      ? (rig->backend_enabled ? rig->backend_type : "DISABLED")
                                                   : slot == SB_NET_RX ? "server → listeners"
                                                   : slot == SB_NET_TX ? "authorized talker → rig"
                                                                       : spec->name,
                                       /* Dense control pins reserve rows 55-100 for their labels.
                                        * Full backend/device metadata remains in the tooltip. */
                                       .detail = NULL,
                                       .io = spec->io,
                                       .shape = RR_GTK_GRAPH_SHAPE_RECT,
                                       .fwdsp = slot == SB_NET_RX || slot == SB_NET_TX,
                                       /* Rig, generator and transport worker states need
                                        * their own authoritative readback. Never infer they
                                        * are running from physical sound-card readiness. */
                                       /* Hide obsolete rig-owned hardware devices; keep their slot
                                        * indices reserved for stable v6 graph layouts. */
                                       .hidden = (slot == SB_CAPTURE && !pink_generator) || (slot == SB_PLAYBACK && !named_sink),
                                       /* A disabled rig retains its graph identity and
                                        * connections, but every owned block is inactive.
                                        * Re-enabling restores the saved topology. */
                                       .stale = !rig->backend_enabled,
                                       .ports = pins};
         if (slot == SB_RIG) {
            /* This is the CAT/control backend, not a second audio path.
             * PTT/COS/FREQ/MODE are typed control pins; PCM belongs to
             * the separate src.audio and sink.audio device blocks. */
            const unsigned count = rr_audio_route_rig_control_port_count();
            unsigned input = 0, output = 0;
            for (guint p = 0; p < count; p++) {
               rr_audio_route_port_descriptor_t desc;
               if (!rr_audio_route_rig_port_at_rate(rig->id, p, rig->has_rx, rig->has_tx, rig->hq_rate, &desc)) {
                  continue;
               }
               const guint ordinal = desc.output ? output++ : input++;
               /* The backend is a rectangle, not a rounded capsule:
                * draw and hit-test sockets at its actual walls.
                * Keep the title/subtitle above the pin-label rows. */
               pins[node->port_count++] = (rr_gtk_graph_port_t){.name = desc.pin_id,
                                                                .signal = desc.signal == RR_AUDIO_ROUTE_PORT_BOOLEAN ? RR_GTK_GRAPH_SIGNAL_BOOLEAN
                                                                          : desc.signal == RR_AUDIO_ROUTE_PORT_PCM   ? RR_GTK_GRAPH_SIGNAL_AUDIO
                                                                                                                     : RR_GTK_GRAPH_SIGNAL_NUMBER,
                                                                .output = desc.output,
                                                                .x = desc.output ? RR_GTK_GRAPH_NODE_W : 0.,
                                                                /* Three pins per side must all fit inside the
                                                                 * 112px backend block and share aligned rows. */
                                                                .y = 74. + ordinal * 24.};
            }
         } else if (slot == SB_RX_HQ) {
            /* Preserve existing PCM OUT at pin 1 for modem HQ cables.
             * Independent capture sources can target distinct L/R lanes
             * on pins 0 and 2 without shifting the old graph indexes. */
            pins[0] = (rr_gtk_graph_port_t){.name = "L IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 80.};
            pins[1] = (rr_gtk_graph_port_t){.name = "PCM OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
            pins[2] = (rr_gtk_graph_port_t){.name = "R IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 116.};
            node->port_count = 3;
         } else if (slot == SB_TX_HQ) {
            pins[0] = (rr_gtk_graph_port_t){.name = "HQ PCM IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 98.};
            pins[1] = (rr_gtk_graph_port_t){.name = "L OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 80.};
            pins[2] = (rr_gtk_graph_port_t){.name = "R OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 116.};
            node->port_count = 3;
         } else if (slot == SB_PLAYBACK) {
            /* Primary HQ playback is stereo: a matching input for each
             * left/right mixer output, with a single paired route flag. */
            pins[0] = (rr_gtk_graph_port_t){.name = "L IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 80.};
            pins[1] = (rr_gtk_graph_port_t){.name = "R IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 116.};
            node->port_count = 2;
         } else if (slot == SB_NET_RX || slot == SB_NET_TX) {
            char endpoint[128];
            const gboolean output = slot == SB_NET_TX;
            rr_audio_route_port_descriptor_t port;
            if (rr_audio_route_transport_id(rig->id, endpoint, sizeof(endpoint)) && rr_audio_route_transport_port_at(endpoint, output, &port)) {
               pins[0] = (rr_gtk_graph_port_t){.name = output ? "TALKER OUT" : "RX TO NET",
                                               .signal = RR_GTK_GRAPH_SIGNAL_AUDIO,
                                               .output = output,
                                               .x = output ? RR_GTK_GRAPH_NODE_W : 0.,
                                               .y = 98.};
               node->port_count = 1;
            }
         } else if (slot == SB_SERIAL) {
            /* Same PCM descriptor as any other audio processor. */
            for (unsigned direction = 0; direction < 2; direction++) {
               rr_audio_route_port_descriptor_t port;
               if (!rr_audio_route_pcm_endpoint_port(v->ids[n], 16000, direction != 0, &port)) {
                  continue;
               }
               pins[node->port_count++] = (rr_gtk_graph_port_t){
                  .name = port.pin_id, .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = port.output, .x = port.output ? RR_GTK_GRAPH_NODE_W : 0., .y = 98.};
            }
         } else {
            if (spec->io != RR_GTK_GRAPH_IO_SOURCE) {
               pins[node->port_count++] = (rr_gtk_graph_port_t){.name = "PCM IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 98.};
            }
            if (spec->io != RR_GTK_GRAPH_IO_SINK) {
               pins[node->port_count++] =
                  (rr_gtk_graph_port_t){.name = "PCM OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
            }
         }
      }
      for (guint link = 0; link < G_N_ELEMENTS(topology); link++) {
         guint src = topology[link][0], dst = topology[link][1];
         if ((src == SB_CAPTURE && !g_str_has_prefix(rig_capture,"src.")) ||
             (dst == SB_PLAYBACK && !g_str_has_prefix(rig_playback,"sink.")) || (src == SB_RX_HQ && dst == SB_TX_HQ && (!rig->has_rx || !rig->has_tx))) {
            continue;
         }
         if (audio_link_on(&state, src, dst)) {
            if (src == SB_TX_HQ && dst == SB_PLAYBACK) {
               /* This is a two-lane HQ route, never a phantom mono edge.
                * Both lanes follow the one playback_to_device flag. */
               for (guint channel = 0; channel < 2; channel++) {
                  v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = i * SB_COUNT + src,
                                                                    .to = i * SB_COUNT + dst,
                                                                    .kind = RR_GTK_GRAPH_NORMAL,
                                                                    .exact_ports = TRUE,
                                                                    .from_port = (guint16)(channel + 1),
                                                                    .to_port = (guint16)channel};
               }
            } else {
               server_audio_edge(v, i, src, dst);
            }
         }
      }
   }
   /* Executable VFO feedback-free control routes connect distinct rig
    * backend blocks. Source pins are observations; PTT remains separate. */
   for (guint destination = 0; destination < rigs; destination++) {
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, destination);
      const rr_audio_route_rig_t *saved = NULL;
      for (guint j = 0; audio_document && j < audio_document->rig_count; j++) {
         if (!strcmp(audio_document->rigs[j].uuid, rig->id)) {
            saved = &audio_document->rigs[j];
            break;
         }
      }
      if (!saved) {
         continue;
      }
      const char *const sources[2] = {saved->frequency_source_rig, saved->mode_source_rig};
      for (guint kind = 0; kind < 2; kind++) {
         if (!sources[kind][0]) {
            continue;
         }
         for (guint source = 0; source < rigs; source++) {
            const rr_server_audio_rig_view_t *upstream = g_ptr_array_index(audio_rigs, source);
            if (strcmp(upstream->id, sources[kind])) {
               continue;
            }
            v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = source * SB_COUNT + SB_RIG,
                                                              .to = destination * SB_COUNT + SB_RIG,
                                                              .kind = RR_GTK_GRAPH_CONTROL,
                                                              .exact_ports = TRUE,
                                                              .from_port = (guint16)(4 + kind),
                                                              .to_port = (guint16)(2 + kind)};
            break;
         }
      }
   }
   /* Active workers are first-class PCM sources and consumers. These are
    * inventory-backed nodes (not fabricated per-worker save settings):
    * their live connections inherit the selected rig's routing policy. */
   for (guint i = 0; i < modems; i++) {
      const rr_server_audio_modem_view_t *modem = g_ptr_array_index(audio_modems, i);
      const guint n = rigs * SB_COUNT + i;
      rr_gtk_graph_node_t *node = &v->nodes[n];
      rr_gtk_graph_port_t *pins = &v->ports[n * 32u];
      guint rig_index = 0;
      double x = 0., y = 0.;
      const gboolean known = audio_modem_position(i, &x, &y, &rig_index);
      const rr_server_audio_rig_view_t *owner =
         known && !modem->is_sdr && audio_rigs && rig_index < audio_rigs->len ? g_ptr_array_index(audio_rigs, rig_index) : NULL;
      /* The SDR's source identity belongs to the receiver, not the rig
       * whose legacy audio host currently carries its PCM. */
      const gboolean script_source = g_str_has_prefix(modem->name, "rrs.");
      v->ids[n] = modem->is_sdr || script_source ? g_strdup(modem->name) : g_strdup_printf("%s.modem.%s", owner ? owner->alias : "unknown", modem->name);
      v->details[n] = g_strdup_printf("%s · %s · %s · worker %s", modem->online ? "Online" : "Offline",
                                      script_source          ? (modem->script_pcm_rate == 44100   ? "44.1 kHz PCM"
                                                                : modem->script_pcm_rate == 48000 ? "48 kHz PCM"
                                                                                                  : "16 kHz PCM")
                                      : modem->modem_hq_rate ? (modem->modem_hq_rate == 44100 ? "APRS9600 44.1 kHz HQ" : "APRS9600 48 kHz HQ")
                                                             : "16 kHz PCM",
                                      modem->pcm_output ? "output available" : "no output", modem->id);
      if (script_source) {
         pins[0] = (rr_gtk_graph_port_t){.name = "PCM_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
      } else if (modem->is_sdr) {
         pins[0] = (rr_gtk_graph_port_t){.name = "PCM_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
         pins[1] = (rr_gtk_graph_port_t){.name = "FREQ_IN", .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = FALSE, .x = 0., .y = 106.};
         pins[2] = (rr_gtk_graph_port_t){.name = "MODE_IN", .signal = RR_GTK_GRAPH_SIGNAL_NUMBER, .output = FALSE, .x = 0., .y = 128.};
      } else {
         pins[0] = (rr_gtk_graph_port_t){.name = "PCM_IN",
                                         .signal = RR_GTK_GRAPH_SIGNAL_AUDIO,
                                         .output = FALSE,
                                         .disabled = modem->modem_aprs && modem->modem_hq_rate != 0,
                                         .x = 0.,
                                         .y = 98.};
         pins[1] = (rr_gtk_graph_port_t){
            .name = "PCM_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .disabled = modem->modem_aprs, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
         if (modem->modem_aprs) {
            /* Always show the HQ pins. RX requires a working matching
             * sample-rate capture; TX remains reserved until KISS/PTT. */
            const gboolean ready = modem->online && modem->modem_hq_rate && owner && owner->has_rx && owner->hq_rate == modem->modem_hq_rate;
            pins[2] =
               (rr_gtk_graph_port_t){.name = "PCM_9600_IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .disabled = !ready, .x = 0., .y = 128.};
            pins[3] = (rr_gtk_graph_port_t){
               .name = "PCM_9600_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .disabled = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 128.};
         }
      }
      *node = (rr_gtk_graph_node_t){.x = x,
                                    .y = y,
                                    .title = v->ids[n],
                                    .selected = audio_selected_nodes[n],
                                    .subtitle = script_source   ? "RustyScript PCM output"
                                                : modem->is_sdr ? "Remote RTL-SDR RX"
                                                                : "Modem worker",
                                    .detail = NULL,
                                    .shape = RR_GTK_GRAPH_SHAPE_RECT,
                                    .io = script_source || modem->is_sdr ? RR_GTK_GRAPH_IO_SOURCE : RR_GTK_GRAPH_IO_BOTH,
                                    .fwdsp = !modem->is_sdr && !script_source,
                                    .hidden = !known,
                                    .stale = !modem->online,
                                    .ports = pins,
                                    .port_count = script_source       ? 1u
                                                  : modem->is_sdr     ? 3u
                                                  : modem->modem_aprs ? 4u
                                                                      : 2u};
      if (!known || (!modem->online && !modem->is_sdr)) {
         continue;
      }
      /* The per-slice network path has no connection to a rig's RX or TX
       * engine. The three continuation nodes are constructed below. */
      if (modem->is_sdr) {
         const rr_audio_route_sdr_t *slice = audio_document ? rr_audio_route_document_sdr(audio_document, modem->name, FALSE) : NULL;
         if (slice) {
            const char *const sources[2] = {slice->frequency_source_rig, slice->mode_source_rig};
            for (guint pin = 0; pin < 2; pin++) {
               if (!sources[pin][0]) {
                  continue;
               }
               for (guint r = 0; r < rigs; r++) {
                  const rr_server_audio_rig_view_t *source = g_ptr_array_index(audio_rigs, r);
                  if (!strcmp(source->id, sources[pin])) {
                     v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = r * SB_COUNT + SB_RIG,
                                                                       .to = n,
                                                                       .kind = RR_GTK_GRAPH_CONTROL,
                                                                       .exact_ports = TRUE,
                                                                       .from_port = (guint16)(4 + pin),
                                                                       .to_port = (guint16)(1 + pin)};
                     break;
                  }
               }
            }
         }
         continue;
      }
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
      const rr_audio_route_state_t state = audio_rig_state(rig->id);
      bool modem_network = false, modem_playback = false;
      rr_audio_route_document_modem_state(audio_document, rig->id, modem->name, &modem_network, &modem_playback);
      if (script_source) {
         modem_network = modem_playback = false;
         for (unsigned j = 0; j < audio_document->modem_count; j++) {
            const rr_audio_route_modem_t *m = &audio_document->modems[j];
            if (!strcmp(m->name, modem->name) && !strcmp(m->rig_uuid, rig->id) && !m->inherit_routing) {
               modem_network = m->network;
               modem_playback = m->playback;
               break;
            }
         }
      }
      if (!script_source && !modem->is_sdr && state.modem_input_enabled &&
          (!modem->modem_hq_rate || (!pins[2].disabled && rr_audio_route_document_modem_hq_input(audio_document, rig->id, modem->name)))) {
         v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = rig_index * SB_COUNT + (modem->modem_hq_rate ? SB_RX_HQ : SB_GAIN_SERIAL),
                                                           .to = n,
                                                           .kind = RR_GTK_GRAPH_NORMAL,
                                                           .exact_ports = modem->modem_hq_rate != 0,
                                                           .from_port = modem->modem_hq_rate ? 1u : 0u,
                                                           .to_port = modem->modem_hq_rate ? 2u : 0u};
      }
      if (modem->pcm_output && modem_network) {
         v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = n, .to = rig_index * SB_COUNT + SB_GAIN_CODEC, .kind = RR_GTK_GRAPH_NORMAL};
      }
      if (modem->pcm_output && modem_playback) {
         v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = n, .to = rig_index * SB_COUNT + SB_TX_16, .kind = RR_GTK_GRAPH_NORMAL};
      }
   }
   /* The physical card itself has one owner and one block. Native
    * playback and capture endpoints remain independent execution streams,
    * but their speaker inputs/microphone outputs share this graph node. */
   static const char *const speaker_names[8] = {"FL", "FR", "FC", "LFE", "RL", "RR", "SL", "SR"};
   const guint base = rigs * SB_COUNT + modems;
   /* One complete RX-only chain per slice. These nodes describe the live
    * independent mixer and UUID-bound fwdsp encoder, not a shared rig host. */
   guint sdr_row = 0;
   for (guint i = 0; i < modems; i++) {
      const rr_server_audio_modem_view_t *receiver = g_ptr_array_index(audio_modems, i);
      if (!receiver->is_sdr) {
         continue;
      }
      const guint from = rigs * SB_COUNT + i;
      const guint first = base + sdr_row * 3u;
      static const char *const suffixes[] = {"rx.mix", "rx.codec", "transport.rx"};
      static const char *const labels[] = {"16 kHz RX mixer", "fwdsp RX encoder", "Subscriber RX transport"};
      for (guint j = 0; j < 3; j++) {
         const guint n = first + j;
         rr_gtk_graph_port_t *pins = &v->ports[n * 32u];
         v->ids[n] = g_strdup_printf("%s.%s", receiver->name, suffixes[j]);
         v->details[n] = g_strdup_printf("%s · independent SDR slice %s · RX only", labels[j], receiver->name);
         pins[0] = (rr_gtk_graph_port_t){.name = "PCM_IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = 98.};
         if (j < 2) {
            pins[1] = (rr_gtk_graph_port_t){.name = "PCM_OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 98.};
         }
         double x = 0., y = 0.;
         audio_sdr_position(i, j + 1, &x, &y);
         v->nodes[n] = (rr_gtk_graph_node_t){.x = x,
                                             .y = y,
                                             .title = v->ids[n],
                                             .selected = audio_selected_nodes[n],
                                             .subtitle = labels[j],
                                             .detail = NULL,
                                             .shape = RR_GTK_GRAPH_SHAPE_RECT,
                                             .io = j == 2 ? RR_GTK_GRAPH_IO_SINK : RR_GTK_GRAPH_IO_BOTH,
                                             .fwdsp = j >= 1,
                                             .stale = !receiver->online,
                                             .ports = pins,
                                             .port_count = j == 2 ? 1u : 2u};
         if (rr_audio_route_document_sdr_edge(audio_document, receiver->name, j)) {
            v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = j ? first + j - 1 : from, .to = n, .kind = RR_GTK_GRAPH_NORMAL};
         }
      }
      sdr_row++;
   }
   /* Every card appears exactly once. Selected speaker pins face left,
    * microphone output pins face right; either direction may be absent.
    * The underlying sink/capture indices preserve existing saved cables. */
   for (guint i = 0; i < captures; i++) {
      const rr_audio_route_capture_node_t *card = &audio_document->captures[i];
      const rr_audio_route_sink_node_t *speaker = card->sink_ref ? &audio_document->sinks[card->sink_ref - 1] : NULL;
      const unsigned ins = speaker ? speaker->channels : 0;
      const guint n = base + sdrs * 3u + i;
      rr_gtk_graph_port_t *pins = &v->ports[n * 32u];
      const gboolean is_virtual = card->virtual_slot > 0;
      const gboolean catalog_missing = is_virtual ? (audio_devices_ready && !audio_server_pulse_loaded) :
         ((card->channels && !audio_card_endpoint_in_inventory(card->name, TRUE)) ||
          (speaker && !audio_card_endpoint_in_inventory(speaker->name, FALSE)));
      /* Inventory presence only means a device was discovered. The actual
       * native PCM worker reports ready/opening independently for every rig
       * wired to this card. Never imply a sound card is live just because
       * ALSA/Pulse enumerated it. */
      gboolean rx_wired = FALSE, tx_wired = FALSE;
      gboolean rx_ready = TRUE, tx_ready = TRUE, rx_failed = FALSE, tx_failed = FALSE;
      for (guint e = 0; !is_virtual && audio_document && e < audio_document->capture_edge_count; e++) {
         const rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[e];
         if (edge->capture_index != i) continue;
         rx_wired = TRUE;
         for (guint k = 0; k < rigs; k++) {
            const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, k);
            if (!g_ascii_strcasecmp(rig->id, edge->rig_uuid)) {
               rx_ready &= !g_strcmp0(rig->capture_runtime, "ready");
               rx_failed |= !g_strcmp0(rig->capture_runtime, "failed");
               break;
            }
         }
      }
      for (guint e = 0; !is_virtual && speaker && audio_document && e < audio_document->sink_edge_count; e++) {
         const rr_audio_route_sink_edge_t *edge = &audio_document->sink_edges[e];
         if (edge->sink_index != card->sink_ref - 1u) continue;
         tx_wired = TRUE;
         for (guint k = 0; k < rigs; k++) {
            const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, k);
            if (!g_ascii_strcasecmp(rig->id, edge->rig_uuid)) {
               tx_ready &= !g_strcmp0(rig->playback_runtime, "ready");
               tx_failed |= !g_strcmp0(rig->playback_runtime, "failed");
               break;
            }
         }
      }
      const gboolean offline = catalog_missing ||
         (!is_virtual && ((rx_wired && !rx_ready) || (tx_wired && !tx_ready) ||
                         (!rx_wired && !tx_wired)));
      const char *rx_state = !card->channels ? "Off" : !rx_wired ? "Unwired" : rx_ready ? "Live" : rx_failed ? "Failed (retrying)" : "Opening";
      const char *tx_state = !speaker ? "Off" : !tx_wired ? "Unwired" : tx_ready ? "Live" : tx_failed ? "Failed (retrying)" : "Opening";
      v->ids[n] = is_virtual ? g_strdup_printf("virtual:rrserver-dsp%u", card->virtual_slot - 1u) :
         g_strdup_printf("soundcard:%s", card->name[0] ? card->name : speaker ? speaker->name : "unavailable");
      v->titles[n] = is_virtual ? g_strdup_printf("rrserver-dsp%u", card->virtual_slot - 1u) :
         g_strdup_printf("Sound Card %u", i);
      v->details[n] = is_virtual ?
         g_strdup_printf("%sExternal apps play to rrserver-dsp%u-tx; record from rrserver-dsp%u-rx · 48 kHz stereo",
                         offline ? "Offline (Pulse provider unavailable) · " : "",
                         card->virtual_slot - 1u, card->virtual_slot - 1u) :
         g_strdup_printf("%sCapture %s: %s (%u ch) · Playback %s: %s (%u ch) · RustyAxe",
                         catalog_missing ? "Device missing from inventory · " : "",
                         rx_state, card->name[0] ? card->name : "off", card->channels,
                         tx_state, speaker ? speaker->name : "off", ins);
      for (guint ch = 0; ch < ins; ch++) {
         const unsigned speaker_label = speaker->channels == 4 && ch >= 2 ? ch + 2 : ch;
         pins[ch] =
            (rr_gtk_graph_port_t){.name = speaker_names[speaker_label], .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = 0., .y = audio_card_pin_y(ins, ch)};
      }
      for (guint ch = 0; ch < card->channels; ch++) {
         pins[ins + ch] = (rr_gtk_graph_port_t){.name = card->channels == 1 ? "MONO OUT"
                                                        : ch                ? "R OUT"
                                                                            : "L OUT",
                                                .signal = RR_GTK_GRAPH_SIGNAL_AUDIO,
                                                .output = TRUE,
                                                .x = RR_GTK_GRAPH_NODE_W,
                                                .y = audio_card_pin_y(card->channels, ch)};
      }
      v->nodes[n] = (rr_gtk_graph_node_t){.x = card->x,
                                          .y = card->y,
                                          .title = v->titles[n],
                                          .selected = audio_selected_nodes[n],
                                          .subtitle = is_virtual ? (offline ? "Virtual Card · OFFLINE" : "Virtual Sound Card")
                                                    : catalog_missing ? "Sound Card · MISSING"
                                                    : !rx_wired && !tx_wired ? "Sound Card · UNWIRED"
                                                    : rx_failed || tx_failed ? "Sound Card · FAILED"
                                                    : offline ? "Sound Card · OPENING"
                                                              : "Sound Card · LIVE",
                                          /* Full driver URI and channel configuration belongs to tooltip;
                                           * drawing it under active pins makes the block illegible. */
                                          .detail = NULL,
                                          .shape = RR_GTK_GRAPH_SHAPE_RECT,
                                          .io = ins && card->channels ? RR_GTK_GRAPH_IO_BOTH
                                                : ins                 ? RR_GTK_GRAPH_IO_SINK
                                                                      : RR_GTK_GRAPH_IO_SOURCE,
                                          .fwdsp = FALSE,
                                          .stale = offline,
                                          .failed = catalog_missing || (!is_virtual && (rx_failed || tx_failed)),
                                          .runtime_led = catalog_missing || (!is_virtual && (rx_failed || tx_failed)) ? 3 :
                                                         !rx_wired && !tx_wired ? 4 :
                                                         offline ? 2 : 1,
                                          .ports = pins,
                                          .port_count = ins + card->channels};
   }
   for (guint i = 0; audio_document && i < audio_document->capture_edge_count; i++) {
      const rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[i];
      for (guint j = 0; j < rigs; j++) {
         const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, j);
         if (g_ascii_strcasecmp(rig->id, edge->rig_uuid)) {
            continue;
         }
         v->edges[v->edge_count++] =
            (rr_gtk_graph_edge_t){.from = base + sdrs * 3u + edge->capture_index,
                                  .to = j * SB_COUNT + SB_RX_HQ,
                                  .kind = RR_GTK_GRAPH_NORMAL,
                                  .exact_ports = TRUE,
                                  .from_port = (guint16)((audio_document->captures[edge->capture_index].sink_ref
                                                             ? audio_document->sinks[audio_document->captures[edge->capture_index].sink_ref - 1].channels
                                                             : 0) +
                                                         edge->source_channel),
                                  .to_port = (guint16)(edge->target_channel ? 2 : 0)};
         break;
      }
   }
   for (guint i = 0; audio_document && i < audio_document->sink_edge_count; i++) {
      const rr_audio_route_sink_edge_t *edge = &audio_document->sink_edges[i];
      for (guint rig_index = 0; rig_index < rigs; rig_index++) {
         const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
         if (!g_ascii_strcasecmp(rig->id, edge->rig_uuid)) {
            const guint card_index = audio_card_index_for_sink(edge->sink_index);
            if (card_index == G_MAXUINT) {
               break;
            }
            v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = rig_index * SB_COUNT + SB_TX_HQ,
                                                              .to = base + sdrs * 3u + card_index,
                                                              .kind = RR_GTK_GRAPH_NORMAL,
                                                              .exact_ports = TRUE,
                                                              .from_port = (guint16)(edge->source_channel + 1),
                                                              .to_port = (guint16)edge->sink_channel};
            break;
         }
      }
   }
   /* Paired trunk endpoints use the same shared RustyUI snapshot/render. */
   for (guint i = 0; i < trunks; i++) {
      const rr_audio_route_trunk_t *t = &audio_document->trunks[i];
      for (guint end = 0; end < 2; end++) {
         guint n = existing + i * 2u + end;
         rrui_trunk_block_t shape = {0};
         g_strlcpy(shape.id, t->id, sizeof(shape.id));
         g_strlcpy(shape.label, t->label, sizeof(shape.label));
         shape.is_a = end == 0;
         shape.page_id = t->page[end];
         shape.peer_page_id = t->page[1 - end];
         shape.x = t->x[end];
         shape.y = t->y[end];
         shape.count = MIN(t->circuits, RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS) + 1u;
         shape.width = RRUI_TRUNK_BLOCK_WIDTH;
         shape.height = RRUI_TRUNK_HEADER_HEIGHT + shape.count * RRUI_TRUNK_ROW_HEIGHT + RRUI_TRUNK_FOOTER_HEIGHT;
         for (guint k = 0; k < shape.count; k++) {
            rrui_trunk_pin_t *p = &shape.pins[k];
            g_snprintf(p->id, sizeof(p->id), "P%u", k + 1);
            p->y = RRUI_TRUNK_HEADER_HEIGHT + (k + .5) * RRUI_TRUNK_ROW_HEIGHT;
            if (k >= t->circuits || !t->channel[k].direction) {
               p->spare = TRUE;
               p->direction = RRS_PATCH_UNBOUND;
               /* Spare ports are electrically neutral but must live on
                * a physical edge, just like assigned connectors. */
               p->x = end ? shape.width : 0.;
               strcpy(p->label, "SPARE");
            } else {
               const rr_audio_route_trunk_circuit_t *ch = &t->channel[k];
               p->type = ch->type;
               p->role = ch->role;
               gboolean incoming = end == (ch->direction == 1 ? 0u : 1u);
               p->direction = incoming ? RRS_PATCH_INPUT : RRS_PATCH_OUTPUT;
               p->x = incoming ? 0. : shape.width;
               strcpy(p->label, ch->direction == 1 ? "A>B" : "B>A");
            }
         }
         v->ids[n] = g_strdup_printf("%s.%c", t->id, end ? 'B' : 'A');
         v->details[n] = g_strdup_printf("Paired trunk to Page %u", t->page[1 - end]);
         rr_gtk_graph_trunk_node(&shape, &v->nodes[n], &v->ports[n * 32u], 32u);
         v->titles[n] = g_strdup(shape.label);
         v->nodes[n].detail = v->titles[n];
         v->nodes[n].subtitle = v->details[n];
         /* Port labels are borrowed by the renderer. The shape snapshot
          * is stack-local, so the view must own its own string storage. */
         for (guint k = 0; k < shape.count; k++) {
            guint offset = n * 32u + k;
            v->port_labels[offset] = g_strdup(shape.pins[k].label);
            v->ports[offset].name = v->port_labels[offset];
         }
         v->nodes[n].selected = n < AUDIO_SELECTION_CAPACITY ? audio_selected_nodes[n] : FALSE;
         v->nodes[n].hidden = t->page[end] != audio_active_page;
      }
   }
   /* A/B has an internal logical connection at all times. Only draw the
    * thick presentation cable when both endpoints share the active page.
    * Ordinary cables terminate at their nearest trunk, never span pages. */
   for (guint i = 0; i < trunks; i++) {
      const rr_audio_route_trunk_t *t = &audio_document->trunks[i];
      if (t->page[0] == audio_active_page && t->page[1] == audio_active_page) {
         v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){
            .from = existing + i * 2u, .to = existing + i * 2u + 1u,
            .trunk_pair = TRUE};
      }
      for (guint k = 0; k < t->circuits; k++) {
         const rr_audio_route_trunk_circuit_t *ch = &t->channel[k];
         guint in_end = ch->direction == 1 ? 0u : 1u;
         guint out_end = 1u - in_end;
         guint in_block = existing + i * 2u + in_end;
         guint out_block = existing + i * 2u + out_end;
         guint source = v->count, destination = v->count;
         for (guint n = 0; n < existing; n++) {
            if (v->ids[n] && ch->source[0] && !strcmp(v->ids[n], ch->source)) {
               source = n;
            }
            if (v->ids[n] && ch->destination[0] && !strcmp(v->ids[n], ch->destination)) {
               destination = n;
            }
         }
         if (source < existing && ch->source_pin < v->nodes[source].port_count) {
            v->edges[v->edge_count++] = (rr_gtk_graph_edge_t){.from = source, .to = in_block, .exact_ports = TRUE, .from_port = ch->source_pin, .to_port = k};
         }
         if (destination < existing && ch->destination_pin < v->nodes[destination].port_count) {
            v->edges[v->edge_count++] =
               (rr_gtk_graph_edge_t){.from = out_block, .to = destination, .exact_ports = TRUE, .from_port = k, .to_port = ch->destination_pin};
         }
      }
   }
   /* Physical GPIO blocks are appended after trunk pairs so the fixed
    * rig/SDR/audio indices never change when hardware is added or removed. */
   for (guint i=0; srvgpio_blocks && i<srvgpio_blocks->len; i++) {
      const srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
      guint n=existing+trunks*2u+i;
      rr_gtk_graph_port_t *pins=&v->ports[n*32u];
      v->ids[n]=g_strdup_printf("gpio.%s",b->id);
      v->titles[n]=g_strdup_printf("%s · %s",b->klass,b->id);
      v->details[n]=g_strdup_printf("%s:%u • %s • %s%s",b->chip,b->offset,
                         b->output?"OUTPUT":"INPUT",b->online?"AVAILABLE":"OFFLINE",
                         b->fault?" • FAULT":"");
      gboolean high=b->observed && b->value>0 && !b->fault;
      gboolean low=b->observed && b->value==0 && !b->fault;
      pins[0]=(rr_gtk_graph_port_t){.name="SET",.signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,
            .output=FALSE,.disabled=!b->output,.x=0.,.y=72.};
      pins[1]=(rr_gtk_graph_port_t){.name=high?"VALUE ●":"VALUE ○",
            .signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,.output=TRUE,
            .x=RR_GTK_GRAPH_NODE_W,.y=72.};
      pins[2]=(rr_gtk_graph_port_t){.name=b->fault?"FAULT ●":"FAULT ○",
            .signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,.output=TRUE,
            .x=RR_GTK_GRAPH_NODE_W,.y=110.};
      guint ports=3;
      if (!g_strcmp0(b->klass,"relay")) {
         pins[3]=(rr_gtk_graph_port_t){.name=high?"NO ●":"NO ○",
               .signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,.output=TRUE,
               .x=RR_GTK_GRAPH_NODE_W,.y=146.};
         pins[4]=(rr_gtk_graph_port_t){.name=low?"NC ●":"NC ○",
               .signal=RR_GTK_GRAPH_SIGNAL_BOOLEAN,.output=TRUE,
               .x=RR_GTK_GRAPH_NODE_W,.y=182.};
         ports=5;
      }
      const char *subtitle=!g_strcmp0(b->klass,"relay")?
              (high?"Relay · NO closed":low?"Relay · NC closed":"Relay · UNKNOWN"):
              high?"ACTIVE":low?"INACTIVE":"UNKNOWN";
      v->nodes[n]=(rr_gtk_graph_node_t){.x=b->x,
            .y=b->y,.title=v->titles[n],.subtitle=subtitle,
            .detail=v->details[n],.shape=RR_GTK_GRAPH_SHAPE_RECT,
            .io=RR_GTK_GRAPH_IO_BOTH,.ports=pins,.port_count=ports,
            .stale=!b->online,.failed=b->fault};
   }
   /* Persisted logical GPIO wiring is not PCM and does not touch TX.
    * Render only server-confirmed connections; a queued request is not ACK. */
   for (guint k=0;srvgpio_links && k<srvgpio_links->len;k++) {
      const srvgpio_link_t *l=g_ptr_array_index(srvgpio_links,k);
      guint from=v->count,to=v->count;
      for (guint i=0;srvgpio_blocks && i<srvgpio_blocks->len;i++) {
         const srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,i);
         if (!strcmp(b->id,l->source)) from=existing+trunks*2u+i;
         if (!strcmp(b->id,l->target)) to=existing+trunks*2u+i;
      }
      if (from<v->count && to<v->count && l->pin<v->nodes[from].port_count)
         v->edges[v->edge_count++]=(rr_gtk_graph_edge_t){
             .from=from,.to=to,.exact_ports=TRUE,.from_port=l->pin,.to_port=0u};
   }
   /* Page selection changes visibility only. Preserve original indices so
    * the staged executor and pointer hit tests never confuse node identity. */
   for (guint n = 0; n < existing; n++) {
      if (v->ids[n] && audio_document && rr_audio_route_page_of(audio_document, v->ids[n]) != audio_active_page) {
         v->nodes[n].hidden = TRUE;
      }
   }
   /* Stale graph objects are retained as repairable configuration, but
    * their red faces and dashed wires are optional on this client UI. */
   for (guint n = 0; n < v->count; n++)
      if (!rrui_patch_block_visible(server_show_inactive_blocks, v->nodes[n].stale, v->nodes[n].failed))
         v->nodes[n].hidden = TRUE;
}
/* Associations are visual-only and keyed by server and stable node ID.
 * They do not change PCM edges, physical device ownership, or PTT. */
static GHashTable *rig_visual_cache;
static char rig_visual_profile[128];
static GHashTable *rig_group_info_cache;
static char rig_group_info_profile[128];
/* Cached by immutable UUID; painting must never query SQLite per frame.
 * Visual metadata is local to a server profile and does not alter rigs. */
static const rr_rig_group_info_t *rig_group_info(const rr_server_audio_rig_view_t *rig) {
   if (!rig || !*audio_profile) return NULL;
   if (!rig_group_info_cache || strcmp(rig_group_info_profile,audio_view_identity())) {
      g_clear_pointer(&rig_group_info_cache,g_hash_table_destroy);
      rig_group_info_cache=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
      g_strlcpy(rig_group_info_profile,audio_view_identity(),sizeof(rig_group_info_profile));
   }
   rr_rig_group_info_t *info=g_hash_table_lookup(rig_group_info_cache,rig->id);
   if (!info) {
      info=g_new0(rr_rig_group_info_t,1);
      if (!rr_rig_group_load(audio_view_identity(),rig->id,info)) {
         char *normalized=rr_rig_group_normalize(rig->alias);
         g_strlcpy(info->uuid,rig->id,sizeof(info->uuid));
         g_strlcpy(info->name,normalized,sizeof(info->name));
         char *label=rig->rig_name[0] && strcmp(rig->rig_name,rig->alias)
            ?g_strdup_printf("%s · %s",rig->alias,rig->rig_name):g_strdup(rig->alias);
         g_strlcpy(info->label,label,sizeof(info->label));
         g_free(label);
         g_free(normalized);
      }
      g_hash_table_insert(rig_group_info_cache,g_strdup(rig->id),info);
   }
   return info;
}
static void rig_group_properties(guint index) {
   if (!audio_rigs || index>=audio_rigs->len) return;
   const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,index);
   const rr_rig_group_info_t *existing=rig_group_info(rig);
   if (!existing) return;
   rrui_gtk_patch_owner_properties_t edit={0};
   if (!rrui_gtk_patch_owner_properties_dialog(audio_canvas,existing->name,
                                               existing->label,existing->description,&edit))
      return;
   rr_rig_group_info_t updated={0};
   g_strlcpy(updated.uuid,rig->id,sizeof(updated.uuid));
   gchar *normalized=rr_rig_group_normalize(edit.name);
   g_strlcpy(updated.name,normalized,sizeof(updated.name));
   g_strlcpy(updated.label,edit.label?edit.label:"",sizeof(updated.label));
   g_strlcpy(updated.description,edit.description?edit.description:"",sizeof(updated.description));
   char problem[256]={0};
   if (edit.description && strlen(edit.description)>=sizeof(updated.description))
      g_strlcpy(problem,"Description exceeds 4095 bytes",sizeof(problem));
   else if (edit.label && strlen(edit.label)>=sizeof(updated.label))
      g_strlcpy(problem,"Label exceeds 255 bytes",sizeof(problem));
   /* Include unedited rig aliases in uniqueness, not just persisted rows.
    * Scripts must never resolve a name ambiguously after another rig is edited. */
   if (!*problem) {
      for (guint i=0;i<audio_rigs->len;i++) {
         if (i==index) continue;
         const rr_server_audio_rig_view_t *other=g_ptr_array_index(audio_rigs,i);
         const rr_rig_group_info_t *other_info=rig_group_info(other);
         if (other_info && !strcmp(other_info->name,updated.name)) {
            g_strlcpy(problem,"Another rig group already uses that script name",sizeof(problem));
            break;
         }
      }
   }
   if (!*problem && rr_rig_group_save(audio_view_identity(),&updated,problem,sizeof(problem))) {
      rr_rig_group_info_t *cached=g_hash_table_lookup(rig_group_info_cache,rig->id);
      if (cached) *cached=updated;
      if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
      if (audio_status) {
         char *notice=g_strdup_printf("Rig group '%s' saved (script name: %s).",
                                       updated.label,updated.name);
         audio_status_set(notice);
         g_free(notice);
      }
      Log(LOG_INFO,"gtk.srvrouting.rig-group",
          "Saved rig group profile=%s uuid=%s name=%s label=%s",
          audio_profile,updated.uuid,updated.name,updated.label);
   } else {
      GtkWidget *warning=gtk_message_dialog_new(GTK_WINDOW(gtk_widget_get_toplevel(audio_canvas)),
            GTK_DIALOG_MODAL,GTK_MESSAGE_ERROR,GTK_BUTTONS_CLOSE,
            "Cannot save rig group properties");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(warning),"%s",
            *problem?problem:"Unknown error");
      gtk_dialog_run(GTK_DIALOG(warning));
      gtk_widget_destroy(warning);
      Log(LOG_WARN,"gtk.srvrouting.rig-group","Cannot save rig group: %s",problem);
   }
   g_free(normalized);
   rrui_gtk_patch_owner_properties_clear(&edit);
}
static void rig_group_properties_menu(GtkMenuItem *item,gpointer unused) {
   (void)unused;
   guint encoded=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"rig-group-index"));
   if (encoded) rig_group_properties(encoded-1);
}
static void rig_group_context_menu(GdkEventButton *event,guint index) {
   GtkWidget *menu=gtk_menu_new();
   GtkWidget *properties=gtk_menu_item_new_with_label("Properties…");
   g_object_set_data(G_OBJECT(properties),"rig-group-index",GUINT_TO_POINTER(index+1));
   g_signal_connect(properties,"activate",G_CALLBACK(rig_group_properties_menu),NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),properties);
   g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
}
static void rig_visual_ensure(void) {
   if (rig_visual_cache && !strcmp(rig_visual_profile,audio_view_identity())) return;
   g_clear_pointer(&rig_visual_cache,g_hash_table_destroy);
   rig_visual_cache=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
   g_strlcpy(rig_visual_profile,audio_view_identity(),sizeof(rig_visual_profile));
}
static char *rig_visual_key(const char *node) {
   char *server=g_compute_checksum_for_string(G_CHECKSUM_SHA256,audio_profile,-1);
   char *id=g_compute_checksum_for_string(G_CHECKSUM_SHA256,node,-1);
   char *key=g_strdup_printf("server.audio.rig-visual.%s.%s",server,id);
   g_free(server); g_free(id);
   return key;
}
static const char *rig_visual_get(const char *node) {
   if (!node || !*node || !*audio_profile) return NULL;
   rig_visual_ensure();
   const char *value=g_hash_table_lookup(rig_visual_cache,node);
   if (!value) {
      char *key=rig_visual_key(node);
      char *saved=rrclient_database_setting_get(key);
      if (saved)
         g_hash_table_insert(rig_visual_cache,g_strdup(node),g_strdup(saved));
      g_free(saved); g_free(key);
      value=g_hash_table_lookup(rig_visual_cache,node);
   }
   return value && *value ? value : NULL;
}
/* Only built-in rig children, explicit membership, or an exact
 * '<rig alias>.' prefix belong to that rig. Never infer from graph wires. */
static guint rig_visual_owner(const server_audio_view_t *v,guint node) {
   if (!v || !audio_rigs || node>=v->count) return 0;
   const gboolean builtin=node<audio_rigs->len*SB_COUNT;
   if (builtin && node%SB_COUNT==SB_RIG) return node/SB_COUNT+1;
   const char *id=v->ids[node];
   if (!id) return 0;
   const char *uuid=rig_visual_get(id);
   /* Explicit Ungroup must suppress the rig-prefix default. */
   gboolean overridden=rig_visual_cache &&
                       g_hash_table_contains(rig_visual_cache,id);
   if (overridden && !uuid) return 0;
   for (guint i=0;uuid && i<audio_rigs->len;i++) {
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,i);
      if (!strcmp(uuid,rig->id)) return i+1;
   }
   if (overridden) return 0; /* stale/deleted rig UUID; do not reassign */
   if (builtin) return node/SB_COUNT+1;
   for (guint i=0;i<audio_rigs->len;i++) {
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,i);
      size_t length=strlen(rig->alias);
      if (length && !strncmp(id,rig->alias,length) && id[length]=='.')
         return i+1;
   }
   return 0;
}
/* One visible green box per spatial island of the same rig. Distant
 * blocks are not enclosed in a huge rectangle spanning unrelated racks.
 * Ownership is unchanged; only this graphical presentation is grouped. */
static void rig_visual_partition(const server_audio_view_t *v,
                                 guint *owners, guint *components) {
   for (guint n=0;n<v->count;n++)
      owners[n]=rig_visual_owner(v,n);
   rrui_gtk_patch_owner_components(v->nodes,owners,v->count,components,48.);
}
static void audio_rig_groups_draw(cairo_t *cr,const server_audio_view_t *v,gboolean headers) {
   if (!audio_rigs || !v || !v->count) return;
   guint *owners=g_new(guint,v->count);
   guint *components=g_new(guint,v->count);
   rig_visual_partition(v,owners,components);
   for (guint n=0;n<v->count;n++) {
      if (!owners[n] || components[n]!=n+1) continue; /* one frame/island */
      guint rig_index=owners[n]-1;
      if (rig_index>=audio_rigs->len) continue;
      rrui_gtk_patch_owner_frame_t frame;
      if (!rrui_gtk_patch_owner_component_bounds(
             v->nodes,components,v->count,components[n],&frame)) continue;
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,rig_index);
      gboolean selected=FALSE;
      for (guint i=0;i<v->count && i<G_N_ELEMENTS(audio_selected_nodes);i++)
         if (components[i]==components[n] && audio_selected_nodes[i]) {
            selected=TRUE;
            break;
         }
      const rr_rig_group_info_t *info=rig_group_info(rig);
      rrui_gtk_patch_owner_draw_detail(cr,&frame,rig->id,
          info?info->label:rig->alias,info?info->description:NULL,selected,headers);
   }
   g_free(components);
   g_free(owners);
}
/* 0=green background, 1=inset label, 2=outline or label.
 * Callers ignore group hits when a block or port has been hit. */
static gint audio_rig_group_at(const server_audio_view_t *v,
                                double x,double y,guint *owner_out,guint mode) {
   if (!audio_rigs || !v || !v->count) return -1;
   gint hit=-1;
   guint *owners=g_new(guint,v->count);
   guint *components=g_new(guint,v->count);
   rig_visual_partition(v,owners,components);
   for (guint n=0;n<v->count;n++) {
      if (!owners[n] || components[n]!=n+1) continue;
      rrui_gtk_patch_owner_frame_t frame;
      if (rrui_gtk_patch_owner_component_bounds(
             v->nodes,components,v->count,components[n],&frame) &&
          (mode==1 ? rrui_gtk_patch_owner_header_hit(&frame,x,y) :
           mode==2 ? rrui_gtk_patch_owner_border_hit(&frame,x,y) :
                     rrui_gtk_patch_owner_background_hit(&frame,x,y))) {
         hit=(gint)owners[n]-1;
         if (owner_out) *owner_out=owners[n];
         break;
      }
   }
   g_free(components);
   g_free(owners);
   return hit;
}
static void rig_visual_store(const char *node,const char *uuid) {
   if (!node || !*node) return;
   char *key=rig_visual_key(node);
   rrclient_database_setting_set(key,uuid?uuid:"");
   g_free(key);
   g_hash_table_replace(rig_visual_cache,g_strdup(node),g_strdup(uuid?uuid:""));
}
static void rig_visual_assign(GtkMenuItem *item,gpointer unused) {
   (void)unused;
   const char *node=g_object_get_data(G_OBJECT(item),"rig-node");
   const char *uuid=g_object_get_data(G_OBJECT(item),"rig-uuid");
   if (!node || !*node) return;
   rig_visual_ensure();
   server_audio_view_t view;
   server_audio_view_build(&view);
   guint target=view.count;
   for (guint i=0;i<view.count;i++)
      if (view.ids[i] && !strcmp(view.ids[i],node)) {target=i;break;}
   const gboolean selected=target<G_N_ELEMENTS(audio_selected_nodes) &&
                              audio_selected_nodes[target];
   guint changed=0;
   for (guint i=0;i<view.count;i++) {
      if (i<(audio_rigs?audio_rigs->len:0)*SB_COUNT && i%SB_COUNT==SB_RIG) continue;
      if (i==target || (selected && i<G_N_ELEMENTS(audio_selected_nodes) &&
                        audio_selected_nodes[i])) {
         rig_visual_store(view.ids[i],uuid);
         changed++;
      }
   }
   if (!changed && target==view.count) rig_visual_store(node,uuid);
   server_audio_view_clear(&view);
   if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
}
static void rig_visual_menu(GtkWidget *menu,const char *node) {
   if (!menu || !node || !*node || !audio_rigs || !audio_rigs->len) return;
   server_audio_view_t v;
   server_audio_view_build(&v);
   gboolean builtin=FALSE, grouped=FALSE;
   for (guint i=0;i<v.count;i++)
      if (v.ids[i] && !strcmp(v.ids[i],node)) {
         builtin=i<audio_rigs->len*SB_COUNT && i%SB_COUNT==SB_RIG;
         grouped=rig_visual_owner(&v,i)!=0;
         break;
      }
   server_audio_view_clear(&v);
   if (grouped && !builtin) {
      GtkWidget *remove=gtk_menu_item_new_with_label("Remove from Rig Group");
      g_object_set_data_full(G_OBJECT(remove),"rig-node",g_strdup(node),g_free);
      g_signal_connect(remove,"activate",G_CALLBACK(rig_visual_assign),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),remove);
   }
   GtkWidget *item=gtk_menu_item_new_with_label("Add to rig group");
   GtkWidget *submenu=gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(item),submenu);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);
   const char *current=rig_visual_get(node);
   if (!current) {
      server_audio_view_t graph;
      server_audio_view_build(&graph);
      for (guint i=0;i<graph.count;i++)
         if (graph.ids[i] && !strcmp(graph.ids[i],node)) {
            guint owner=rig_visual_owner(&graph,i);
            if (owner && owner<=audio_rigs->len) {
               const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,owner-1);
               current=rig->id;
            }
            break;
         }
      server_audio_view_clear(&graph);
   }
   for (guint i=0;i<audio_rigs->len;i++) {
      const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,i);
      gchar *label=g_strdup_printf("%s%s",current && !strcmp(current,rig->id)?"✓ ":"",rig->alias);
      GtkWidget *choice=gtk_menu_item_new_with_label(label);
      g_free(label);
      gtk_widget_set_sensitive(choice,!builtin);
      g_object_set_data_full(G_OBJECT(choice),"rig-node",g_strdup(node),g_free);
      g_object_set_data_full(G_OBJECT(choice),"rig-uuid",g_strdup(rig->id),g_free);
      g_signal_connect(choice,"activate",G_CALLBACK(rig_visual_assign),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(submenu),choice);
   }
}
static gboolean audio_draw(GtkWidget *widget, cairo_t *cr, gpointer user) {
   (void)widget;
   (void)user;
   server_audio_view_t current = {0};
   if (!audio_motion_view_valid)
      server_audio_view_build(&current);
   server_audio_view_t *graph = audio_motion_view_valid ? &audio_motion_view : &current;
   /* Identical faceplate policy for local and remote graphs. */
   rr_gtk_graph_set_appearance(cfg ? cfg_get("ui.gtk.patchbay.block-style") : NULL,
                               cfg ? cfg_get("ui.gtk.patchbay.block-decoration") : NULL);
   audio_page_background_draw(widget, cr);
   cairo_save(cr);
   cairo_scale(cr, audio_zoom, audio_zoom);
   if (server_rackbay_view) {
      const double width = gtk_widget_get_allocated_width(audio_canvas) / MAX(.01, audio_zoom);
      const double height = gtk_widget_get_allocated_height(audio_canvas) / MAX(.01, audio_zoom);
      rr_gtk_graph_rack_rails(cr, width, height, 0.);
   }
   /* Rig ownership is a background grouping, never a signal cable.
    * The independently routed physical cards live outside this frame. */
   audio_rig_groups_draw(cr, graph, FALSE);
   /* Exactly the Routing layering order: section backgrounds, blocks and
    * foreground wires, then annotation labels above the complete graph. */
   rr_marks_draw_background(server_marks, cr);
   /* Shared faceplates; scoped to this draw so Routing's view is untouched. */
   gboolean previous_rackbay = rr_gtk_graph_rackbay_style();
   rr_gtk_graph_set_rackbay_style(server_rackbay_view);
   rr_gtk_graph_draw_foreground(cr, graph->nodes, graph->count, graph->edges, graph->edge_count);
   srvgpio_symbols_draw(cr,graph);
   GHashTable *roots = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   if (server_wire_highlights) {
      GHashTableIter iter;
      gpointer key;
      g_hash_table_iter_init(&iter, server_wire_highlights);
      while (g_hash_table_iter_next(&iter, &key, NULL)) {
         g_hash_table_add(roots, g_strdup(key));
      }
   }
   if (server_auto_highlight_enabled) {
      guint count = 0, chosen = 0;
      for (guint i = 0; i < graph->count && i < G_N_ELEMENTS(audio_selected_nodes); i++) {
         if (audio_selected_nodes[i] && !graph->nodes[i].hidden) {
            chosen = i;
            count++;
         }
      }
      if (rrui_patch_auto_highlight(server_auto_highlight_enabled, count) && graph->ids[chosen]) {
         g_hash_table_add(roots, g_strdup(graph->ids[chosen]));
      }
   }
   if (g_hash_table_size(roots)) {
      rr_gtk_graph_edge_t *marked = g_new(rr_gtk_graph_edge_t, graph->edge_count);
      guint count = 0;
      for (guint i = 0; i < graph->edge_count; i++) {
         const rr_gtk_graph_edge_t *e = &graph->edges[i];
         if (e->from >= graph->count || e->to >= graph->count) {
            continue;
         }
         if (g_hash_table_contains(roots, graph->ids[e->from]) || g_hash_table_contains(roots, graph->ids[e->to])) {
            marked[count++] = *e;
         }
      }
      if (count) {
         rr_gtk_graph_draw_highlight(cr, graph->nodes, graph->count, marked, count);
      }
      g_free(marked);
   }
   g_hash_table_unref(roots);
   rr_gtk_graph_set_rackbay_style(previous_rackbay);
   rr_marks_draw_labels(server_marks, cr);
   audio_rig_groups_draw(cr, graph, TRUE); /* readable above cables */
   if (audio_marquee_active) {
      double left = MIN(audio_marquee_x0, audio_marquee_x1);
      double top = MIN(audio_marquee_y0, audio_marquee_y1);
      double width = fabs(audio_marquee_x1 - audio_marquee_x0);
      double height = fabs(audio_marquee_y1 - audio_marquee_y0);
      cairo_set_source_rgba(cr, .27, .69, .96, .14);
      cairo_rectangle(cr, left, top, width, height);
      cairo_fill_preserve(cr);
      cairo_set_source_rgba(cr, .30, .78, 1., .9);
      cairo_set_line_width(cr, 1.5 / MAX(.1, audio_zoom));
      const double dashes[] = {5., 4.};
      cairo_set_dash(cr, dashes, 2, 0.);
      cairo_stroke(cr);
   }
   if (audio_drag_source >= 0 && (guint)audio_drag_source < graph->count) {
      const rr_gtk_graph_node_t *source = &graph->nodes[audio_drag_source];
      const double x = source->x + RR_GTK_GRAPH_NODE_W, y = source->y + 56.;
      cairo_set_source_rgb(cr, .34, .78, .93);
      cairo_set_line_width(cr, 2.);
      cairo_move_to(cr, x, y);
      cairo_curve_to(cr, x + 85., y, audio_drag_x - 80., audio_drag_y, audio_drag_x, audio_drag_y);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
   if (!audio_motion_view_valid) server_audio_view_clear(graph);
   return FALSE;
}
static void audio_gain_dialog(guint rig_index, guint slot) {
   if (!audio_loaded || !audio_editable || !audio_rigs || rig_index >= audio_rigs->len || (slot != SB_GAIN_CODEC && slot != SB_GAIN_SERIAL)) {
      return;
   }
   const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
   rr_audio_route_state_t state = audio_rig_state(view->id);
   guint value = slot == SB_GAIN_CODEC ? state.remote_gain_percent : state.serial_gain_percent;
   GtkWidget *dialog = gtk_dialog_new_with_buttons(slot == SB_GAIN_CODEC ? "Remote RX gain" : "Modem gain", NULL, GTK_DIALOG_MODAL, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 200, 5);
   gtk_widget_set_size_request(scale, 340, -1);
   gtk_range_set_value(GTK_RANGE(scale), value);
   gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), scale);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      rr_audio_route_rig_t *rig = audio_edit_override(view->id);
      if (rig) {
         guint adjusted = (guint)gtk_range_get_value(GTK_RANGE(scale));
         if (slot == SB_GAIN_CODEC) {
            rig->state.remote_gain_percent = adjusted;
         } else {
            rig->state.serial_gain_percent = adjusted;
         }
         audio_dirty = TRUE;
         gtk_widget_queue_draw(audio_canvas);
         audio_status_set( "Gain staged; APPLY to update the server mixer.");
      }
   }
   gtk_widget_destroy(dialog);
}
static void audio_menu_gain(GtkMenuItem *item, gpointer user) {
   (void)user;
   guint rig_index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1;
   guint slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "slot")) - 1;
   audio_gain_dialog(rig_index, slot);
}
static void audio_menu_toggle(GtkMenuItem *item, gpointer user) {
   (void)user;
   guint rig_index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1;
   guint src = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "src")) - 1;
   guint dst = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "dst")) - 1;
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
   rr_audio_route_state_t state = audio_rig_state(rig->id);
   audio_link_edit(rig_index, src, dst, !audio_link_on(&state, src, dst));
}
/* A single device block can expose inputs, outputs, or both. Device
 * discovery is RustyAxe-owned; this dialog only edits an inert graph draft.
 * Backing sink/capture arrays retain established PCM cable IDs. */
static const server_pulse_device_t *audio_card_endpoint(const char *id, gboolean capture) {
   const char *name = NULL;
   const char *backend = rr_audio_device_uri_backend(id, &name);
   if (!name) {
      return NULL;
   }
   GPtrArray *list = capture ? audio_capture_devices : audio_playback_devices;
   for (guint i = 0; list && i < list->len; i++) {
      const server_pulse_device_t *device = g_ptr_array_index(list, i);
      if (!strcmp(backend, device->backend) && !strcmp(name, device->name)) {
         return device;
      }
   }
   return NULL;
}
static const char *audio_picker_value(GtkWidget *entry) {
   return GTK_IS_ENTRY(entry) ? gtk_entry_get_text(GTK_ENTRY(entry)) : NULL;
}
/* The collapsed chooser is necessarily narrow, but never discard names
 * from its model. Show the selected server's complete description and
 * backend identifier in a selectable, wrapping line beneath the chooser. */
static void audio_picker_selection_details(GtkComboBox *combo) {
   GtkWidget *label = g_object_get_data(G_OBJECT(combo), "rr-device-details");
   if (!GTK_IS_LABEL(label)) return;
   const char *id = gtk_combo_box_get_active_id(combo);
   GPtrArray *list = g_object_get_data(G_OBJECT(combo), "rr-device-capture")
                        ? audio_capture_devices : audio_playback_devices;
   for (guint i = 0; id && list && i < list->len; i++) {
      const server_pulse_device_t *dev = g_ptr_array_index(list, i);
      const gboolean alsa = !strcmp(dev->backend, "alsa");
      gchar *uri = *dev->uri ? g_strdup(dev->uri)
                             : g_strdup_printf("%s://%s", alsa ? "alsa" : "pulse", dev->name);
      gboolean chosen = !strcmp(id, uri);
      g_free(uri);
      if (!chosen) continue;
      gchar *details = g_strdup_printf("%s: %s\nDevice: %s",
                                       alsa ? "ALSA" : "Pulse/PipeWire",
                                       *dev->description ? dev->description : dev->name,
                                       dev->name);
      gtk_label_set_text(GTK_LABEL(label), details);
      g_free(details);
      return;
   }
   gtk_label_set_text(GTK_LABEL(label), "");
}
static GtkWidget *audio_picker_details_label(GtkWidget *combo, gboolean capture) {
   GtkWidget *label = gtk_label_new(NULL);
   gtk_label_set_xalign(GTK_LABEL(label), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
   gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
   gtk_label_set_max_width_chars(GTK_LABEL(label), 68);
   gtk_label_set_selectable(GTK_LABEL(label), TRUE);
   gtk_widget_set_hexpand(label, TRUE);
   g_object_set_data(G_OBJECT(combo), "rr-device-details", label);
   g_object_set_data(G_OBJECT(combo), "rr-device-capture", GINT_TO_POINTER(capture));
   return label;
}
static void audio_picker_chosen(GtkComboBox *combo, gpointer user) {
   const char *id = gtk_combo_box_get_active_id(combo);
   if (!id || !GTK_IS_ENTRY(user)) {
      return;
   }
   gtk_entry_set_text(GTK_ENTRY(user), !strcmp(id, "default") ? "pulse://default" : !strcmp(id, "alsa:default") ? "alsa://default" : id);
   audio_picker_selection_details(combo);
}
static void audio_card_device_options(GtkComboBoxText *combo, gboolean capture, const char *active) {
   /* GTK's text renderer wraps long full labels inside the popup rather
    * than clipping or expanding the entire dialog to the longest device. */
   GList *cells = gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(combo));
   for (GList *it = cells; it; it = it->next)
      if (GTK_IS_CELL_RENDERER_TEXT(it->data))
         g_object_set(it->data, "wrap-width", 540, "wrap-mode", PANGO_WRAP_WORD_CHAR,
                      "ellipsize", PANGO_ELLIPSIZE_NONE, NULL);
   g_list_free(cells);
   gtk_combo_box_text_append(combo, "none", capture ? "No microphone on this block" : "No speaker on this block");
   gtk_combo_box_text_append(combo, "default", capture ? "pulse://default — system default input" : "pulse://default — system default output");
   gtk_combo_box_text_append(combo, "alsa:default", capture ? "alsa://default — ALSA default input" : "alsa://default — ALSA default output");
   GPtrArray *list = capture ? audio_capture_devices : audio_playback_devices;
   gboolean selected = FALSE;
   const char *wanted = NULL;
   const char *wanted_backend = rr_audio_device_uri_backend(active, &wanted);
   for (guint i = 0; list && i < list->len; i++) {
      const server_pulse_device_t *dev = g_ptr_array_index(list, i);
      const gboolean alsa = !strcmp(dev->backend, "alsa");
      /* Prefer the exact URI published by the owning server catalog. */
      gchar *id = *dev->uri ? g_strdup(dev->uri)
                            : g_strdup_printf("%s://%s", alsa ? "alsa" : "pulse", dev->name);
      /* Full catalog labels must remain distinguishable: identical first
       * 36 characters are common on USB/ALSA and PipeWire cards. */
      gchar *label = g_strdup_printf("[%s] %s", alsa ? "ALSA" : "Pulse",
                                      *dev->description ? dev->description : dev->name);
      gtk_combo_box_text_append(combo, id, label);
      if (active && (!strcmp(active, id) || (wanted && !strcmp(wanted_backend, dev->backend) && !strcmp(wanted, dev->name)))) {
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), id);
         selected = TRUE;
      }
      g_free(id);
      g_free(label);
   }
   if (!selected) {
      if (active && *active && strcmp(active, "none") && strcmp(active, "default") && strcmp(active, "alsa:default")) {
         gchar *label = g_strdup("Manual / saved address");
         gtk_combo_box_text_append(combo, active, label);
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), active);
         g_free(label);
      } else {
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), active && *active ? active : "none");
      }
   }
}
static void audio_devices_picker_refresh(const char *message) {
   if (!audio_picker_source || !audio_picker_speaker) {
      return;
   }
   /* Device discovery can finish while gtk_dialog_run's nested GTK loop is
    * open. Rebuild both selectors and retain manually chosen/stale IDs. */
   gchar *mic = g_strdup(audio_picker_value(audio_picker_source_uri));
   gchar *speaker = g_strdup(audio_picker_value(audio_picker_speaker_uri));
   if (audio_picker_source_handler) {
      g_signal_handler_block(audio_picker_source, audio_picker_source_handler);
   }
   if (audio_picker_speaker_handler) {
      g_signal_handler_block(audio_picker_speaker, audio_picker_speaker_handler);
   }
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(audio_picker_source));
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(audio_picker_speaker));
   audio_card_device_options(GTK_COMBO_BOX_TEXT(audio_picker_source), TRUE, mic ? mic : "none");
   audio_card_device_options(GTK_COMBO_BOX_TEXT(audio_picker_speaker), FALSE, speaker ? speaker : "none");
   audio_picker_selection_details(GTK_COMBO_BOX(audio_picker_source));
   audio_picker_selection_details(GTK_COMBO_BOX(audio_picker_speaker));
   if (audio_picker_source_handler) {
      g_signal_handler_unblock(audio_picker_source, audio_picker_source_handler);
   }
   if (audio_picker_speaker_handler) {
      g_signal_handler_unblock(audio_picker_speaker, audio_picker_speaker_handler);
   }
   g_free(mic);
   g_free(speaker);
   if (audio_picker_notice) {
      const guint inputs = audio_capture_devices ? audio_capture_devices->len : 0;
      const guint outputs = audio_playback_devices ? audio_playback_devices->len : 0;
      gchar *status;
      if (audio_devices_pending || !audio_devices_ready) {
         status = g_strdup("Server devices: scanning…");
      } else if (!inputs && !outputs) {
         status = g_strdup("No server audio devices found — check backend modules.");
      } else {
         status = g_strdup_printf("Server devices: %u inputs, %u outputs.", inputs, outputs);
      }
      gtk_label_set_text(GTK_LABEL(audio_picker_notice), status);
      if (message && *message)
         gtk_widget_set_tooltip_text(audio_picker_notice, message);
      g_free(status);
   }
}
static void audio_card_drop_sink(guint index) {
   if (!audio_document || index >= audio_document->sink_count) {
      return;
   }
   for (guint i = 0; i < audio_document->sink_edge_count;) {
      rr_audio_route_sink_edge_t *e = &audio_document->sink_edges[i];
      if (e->sink_index == index) {
         memmove(e, e + 1, (--audio_document->sink_edge_count - i) * sizeof(*e));
         continue;
      }
      if (e->sink_index > index) {
         e->sink_index--;
      }
      i++;
   }
   memmove(&audio_document->sinks[index], &audio_document->sinks[index + 1], (audio_document->sink_count - index - 1) * sizeof(audio_document->sinks[0]));
   audio_document->sink_count--;
   for (guint i = 0; i < audio_document->capture_count; i++) {
      guint *ref = &audio_document->captures[i].sink_ref;
      if (*ref == index + 1) {
         *ref = 0;
      } else if (*ref > index + 1) {
         (*ref)--;
      }
   }
}
/* A new sound-card block is placed near its graph neighbors without
 * disturbing user-positioned nodes. The shared layout provides a preferred
 * position; occupancy is checked against the current staged view. */
static void audio_new_card_place(guint index) {
   if (!audio_document || index >= audio_document->capture_count) {
      return;
   }
   rr_audio_route_capture_node_t *card = &audio_document->captures[index];
   server_audio_view_t current, planned;
   server_audio_view_build(&current);
   server_audio_view_build(&planned);
   rr_gtk_graph_auto_layout(planned.nodes, planned.count, planned.edges, planned.edge_count, 125., 96.);
   const guint target = audio_capture_base() + index;
   if (target < planned.count && server_auto_place_enabled) {
      card->x = planned.nodes[target].x;
      card->y = planned.nodes[target].y;
   }
   for (guint attempt = 0; attempt < 100; attempt++) {
      gboolean overlaps = FALSE;
      for (guint i = 0; i < current.count; i++) {
         if (i == target || current.nodes[i].hidden) {
            continue;
         }
         const rr_gtk_graph_node_t *n = &current.nodes[i];
         const double other_height = rr_gtk_graph_node_height(n);
         const rr_audio_route_sink_node_t *speaker = card->sink_ref && card->sink_ref <= audio_document->sink_count
             ? &audio_document->sinks[card->sink_ref - 1u] : NULL;
         const double new_height = audio_card_visual_height(speaker ? speaker->channels : 0u, card->channels);
         if (card->x < n->x + RR_GTK_GRAPH_NODE_W + 76. && card->x + RR_GTK_GRAPH_NODE_W + 76. > n->x &&
             card->y < n->y + other_height + 72. && card->y + new_height + 72. > n->y) {
            card->y = n->y + other_height + 86.;
            overlaps = TRUE;
            break;
         }
      }
      if (!overlaps) {
         break;
      }
   }
   if (card->sink_ref && card->sink_ref <= audio_document->sink_count) {
      rr_audio_route_sink_node_t *sink = &audio_document->sinks[card->sink_ref - 1];
      sink->x = card->x;
      sink->y = card->y;
   }
   server_audio_view_clear(&planned);
   server_audio_view_clear(&current);
}
static gboolean audio_physical_capture_link(guint capture_index, guint source_channel, guint rig_index, guint target_channel, gboolean enabled);
static gboolean audio_physical_sink_link(guint rig_index, guint source_channel, guint sink_index, guint sink_channel, gboolean enabled);
static gint audio_card_rig_index(const char *uuid) {
   for (guint i = 0; uuid && audio_rigs && i < audio_rigs->len; i++) {
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, i);
      if (!strcmp(rig->id, uuid)) {
         return (gint)i;
      }
   }
   return -1;
}
/* A newly staged card can be below the current viewport. Reveal it
 * after the modal dialog closes and the canvas expands. */
static gboolean audio_reveal_staged_card(gpointer data) {
   double *xy = data;
   if (GTK_IS_SCROLLED_WINDOW(audio_scroller)) {
      GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      const double x = xy[0] * audio_zoom, y = xy[1] * audio_zoom;
      const double w = RR_GTK_GRAPH_NODE_W * audio_zoom;
      const double height = RR_GTK_GRAPH_NODE_H * audio_zoom;
      const double pad = 28.;
      const double vx = gtk_adjustment_get_value(h), vy = gtk_adjustment_get_value(v);
      const double pw = gtk_adjustment_get_page_size(h), ph = gtk_adjustment_get_page_size(v);
      double nx = vx, ny = vy;
      if (x < vx + pad) {
         nx = x - pad;
      } else if (x + w > vx + pw - pad) {
         nx = x + w - pw + pad;
      }
      if (y < vy + pad) {
         ny = y - pad;
      } else if (y + height > vy + ph - pad) {
         ny = y + height - ph + pad;
      }
      gtk_adjustment_set_value(h, CLAMP(nx, gtk_adjustment_get_lower(h), MAX(gtk_adjustment_get_lower(h), gtk_adjustment_get_upper(h) - pw)));
      gtk_adjustment_set_value(v, CLAMP(ny, gtk_adjustment_get_lower(v), MAX(gtk_adjustment_get_lower(v), gtk_adjustment_get_upper(v) - ph)));
   }
   g_free(xy);
   return G_SOURCE_REMOVE;
}
static void audio_save(GtkButton *button, gpointer unused);
static void audio_card_configure_for_rig(gint edit_index, const char *rig_uuid, guint rig_page) {
   if (!audio_loaded || !audio_editable || !audio_document) {
      return;
   }
   const gboolean editing = edit_index >= 0 && (guint)edit_index < audio_document->capture_count;
   const gboolean rig_card = !editing && rig_uuid && *rig_uuid;
   char dialog_profile[128];
   g_strlcpy(dialog_profile, audio_profile, sizeof(dialog_profile));
   const gint64 dialog_revision = audio_revision;
   if (rig_card && (audio_card_rig_index(rig_uuid) < 0 ||
                    !rr_audio_route_page_valid(audio_document, rig_page))) {
      audio_status_set("Cannot add sound device: new rig or its routing page is no longer available.");
      return;
   }
   if (editing && audio_document->captures[edit_index].virtual_slot) {
      /* Virtual endpoints are process-owned, not manually selected cards.
       * Preserve their immutable generated monitor/remap identity. */
      if (audio_status)
         audio_status_set( "Virtual device names are owned by rrserver. Remove and re-add the block to change its slot.");
      return;
   }
   if (!editing && audio_document->capture_count >= RR_AUDIO_ROUTE_MAX_CAPTURES) {
      if (rig_card) {
         audio_status_set("Rig created without a sound device: physical device block capacity reached.");
      }
      return;
   }
   const rr_audio_route_capture_node_t *before = editing ? &audio_document->captures[edit_index] : NULL;
   const rr_audio_route_sink_node_t *old_sink = before && before->sink_ref ? &audio_document->sinks[before->sink_ref - 1] : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons(editing ? "Configure physical sound device" : "Add physical sound device", NULL, GTK_DIALOG_MODAL,
                                                   rig_card ? "_Skip" : "_Cancel", GTK_RESPONSE_CANCEL,
                                                   "_Refresh Devices", GTK_RESPONSE_APPLY, editing ? "_OK" : "_Add", GTK_RESPONSE_ACCEPT, NULL);
   double *reveal_card = NULL;
   gtk_window_set_default_size(GTK_WINDOW(dialog), 790, -1);
   gtk_window_set_resizable(GTK_WINDOW(dialog), TRUE);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(body), 8);
   gtk_box_set_spacing(GTK_BOX(body), 5);
   GtkWidget *note = gtk_label_new(rig_card
      ? "Choose the new rig's sound device. Capture is wired to its RX path and playback to its TX path. Click APPLY in SrvRouting to activate the changes. Skip keeps the new rig without a sound device; you can wire one later."
      : "Choose a server device below, or enter an address manually. Click APPLY in SrvRouting to activate the changes.");
   gtk_label_set_xalign(GTK_LABEL(note), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_box_pack_start(GTK_BOX(body), note, FALSE, FALSE, 2);
   GtkWidget *source = gtk_combo_box_text_new();
   GtkWidget *speaker = gtk_combo_box_text_new();
   gtk_widget_set_hexpand(source, TRUE);
   gtk_widget_set_hexpand(speaker, TRUE);
   GtkWidget *source_details = audio_picker_details_label(source, TRUE);
   GtkWidget *speaker_details = audio_picker_details_label(speaker, FALSE);
   GtkWidget *source_uri = gtk_entry_new();
   GtkWidget *speaker_uri = gtk_entry_new();
   GtkWidget *auto_uri = gtk_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(auto_uri), "pulse://dev=*Yaesu*");
   gtk_entry_set_width_chars(GTK_ENTRY(auto_uri), 36);
   gtk_entry_set_placeholder_text(GTK_ENTRY(source_uri), "pulse://dev=*Yaesu*");
   gtk_entry_set_placeholder_text(GTK_ENTRY(speaker_uri), "pulse://default");
   gtk_entry_set_width_chars(GTK_ENTRY(source_uri), 36);
   gtk_entry_set_width_chars(GTK_ENTRY(speaker_uri), 36);
   GtkWidget *picker_grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(picker_grid), 4);
   gtk_grid_set_column_spacing(GTK_GRID(picker_grid), 8);
   gtk_widget_set_hexpand(auto_uri, TRUE);
   gtk_widget_set_hexpand(source_uri, TRUE);
   gtk_widget_set_hexpand(speaker_uri, TRUE);
   gtk_grid_attach(GTK_GRID(picker_grid), gtk_label_new("Device URI (auto)"), 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), auto_uri, 1, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), gtk_label_new("Capture URI"), 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), source_uri, 1, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), gtk_label_new("Detected input (optional)"), 0, 2, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), source, 1, 2, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), source_details, 1, 3, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), gtk_label_new("Playback URI"), 0, 4, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), speaker_uri, 1, 4, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), gtk_label_new("Detected output (optional)"), 0, 5, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), speaker, 1, 5, 1, 1);
   gtk_grid_attach(GTK_GRID(picker_grid), speaker_details, 1, 6, 1, 1);
   gtk_box_pack_start(GTK_BOX(body), picker_grid, FALSE, FALSE, 2);
   const char *mic_initial = before && before->channels ? before->name : "none";
   const char *spk_initial = old_sink ? old_sink->name : "none";
   gtk_entry_set_text(GTK_ENTRY(source_uri), !strcmp(mic_initial, "default")        ? "pulse://default"
                                             : !strcmp(mic_initial, "alsa:default") ? "alsa://default"
                                                                                    : mic_initial);
   gtk_entry_set_text(GTK_ENTRY(speaker_uri), !strcmp(spk_initial, "default")        ? "pulse://default"
                                              : !strcmp(spk_initial, "alsa:default") ? "alsa://default"
                                                                                     : spk_initial);
   audio_card_device_options(GTK_COMBO_BOX_TEXT(source), TRUE, mic_initial);
   audio_card_device_options(GTK_COMBO_BOX_TEXT(speaker), FALSE, spk_initial);
   audio_picker_selection_details(GTK_COMBO_BOX(source));
   audio_picker_selection_details(GTK_COMBO_BOX(speaker));
   audio_picker_source_handler = g_signal_connect(source, "changed", G_CALLBACK(audio_picker_chosen), source_uri);
   audio_picker_speaker_handler = g_signal_connect(speaker, "changed", G_CALLBACK(audio_picker_chosen), speaker_uri);
   GtkWidget *inventory_note = gtk_label_new("Server devices: scanning…");
   rr_gtk_status_watch(inventory_note,"gtk.srvrouting.devices",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(inventory_note), 0.);
   gtk_label_set_ellipsize(GTK_LABEL(inventory_note), PANGO_ELLIPSIZE_END);
   gtk_widget_set_tooltip_text(inventory_note,
       "Device discovery runs on rrserver, not this client. "
       "For diagnosis open Server Audio Devices or check rrserver audio.device/module logs.");
   gtk_box_pack_start(GTK_BOX(body), inventory_note, FALSE, FALSE, 2);
   GtkWidget *help = gtk_expander_new("Manual address examples");
   GtkWidget *help_text = gtk_label_new("Pulse: pulse://default, pulse://0, pulse://dev=*Yaesu*\n"
                                        "ALSA: alsa://default, alsa://hw:0,0, alsa://hw:CARD=USB,DEV=0\n"
                                        "Wildcards ignore case and must match one device per direction.");
   gtk_label_set_line_wrap(GTK_LABEL(help_text), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(help_text), 52);
   gtk_container_add(GTK_CONTAINER(help), help_text);
   gtk_box_pack_start(GTK_BOX(body), help, FALSE, FALSE, 2);
   audio_picker_source = source;
   audio_picker_speaker = speaker;
   audio_picker_source_uri = source_uri;
   audio_picker_speaker_uri = speaker_uri;
   audio_picker_notice = inventory_note;
   audio_devices_picker_refresh(NULL);
   GtkWidget *advanced = gtk_expander_new("Advanced: rates and channels");
   GtkWidget *advanced_grid = gtk_grid_new();
   gtk_grid_set_column_spacing(GTK_GRID(advanced_grid), 8);
   gtk_grid_set_row_spacing(GTK_GRID(advanced_grid), 4);
   gtk_container_add(GTK_CONTAINER(advanced), advanced_grid);
   gtk_box_pack_start(GTK_BOX(body), advanced, FALSE, FALSE, 2);
   GtkWidget *rate = gtk_combo_box_text_new(), *out_rate = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "44100", "44100 Hz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "48000", "48000 Hz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(out_rate), "44100", "44100 Hz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(out_rate), "48000", "48000 Hz");
   gchar hz[16], speaker_hz[16];
   g_snprintf(hz, sizeof(hz), "%u", before && before->channels ? before->sample_rate_hz : 48000);
   g_snprintf(speaker_hz, sizeof(speaker_hz), "%u", old_sink ? old_sink->sample_rate_hz : 48000);
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate), hz);
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(out_rate), speaker_hz);
   gtk_grid_attach(GTK_GRID(advanced_grid), gtk_label_new("Mic rate"), 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), rate, 1, 0, 1, 1);
   GtkWidget *channels = gtk_combo_box_text_new(), *layout = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(channels), "1", "Mono");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(channels), "2", "Stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(layout), "2", "Stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(layout), "4", "Quad");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(layout), "6", "5.1");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(layout), "8", "7.1");
   char mic_width[8], out_width[8];
   g_snprintf(mic_width, sizeof(mic_width), "%u", before && before->channels ? before->channels : 2);
   g_snprintf(out_width, sizeof(out_width), "%u", old_sink ? old_sink->channels : 2);
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(channels), mic_width);
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(layout), out_width);
   gtk_grid_attach(GTK_GRID(advanced_grid), gtk_label_new("Mic channels"), 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), channels, 1, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), gtk_label_new("Speaker rate"), 0, 2, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), out_rate, 1, 2, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), gtk_label_new("Speaker channels"), 0, 3, 1, 1);
   gtk_grid_attach(GTK_GRID(advanced_grid), layout, 1, 3, 1, 1);
   gtk_widget_show_all(dialog);
   /* Manual URI fields are primary and never locked by remote enumeration.
    * Give keyboard focus to capture so a server with no enumerated cards
    * is still immediately usable. */
   gtk_widget_grab_focus(auto_uri);
   /* Enumeration runs on the server asynchronously; the device picker
    * updates in place when the remote inventory response arrives. */
   if (!audio_devices_pending) {
      /* The server publishes host devices at startup and after rescans.
       * Fetch that completed global catalog snapshot immediately; forcing
       * a new hardware scan on every Add temporarily hides valid choices. */
      audio_devices_fetch(NULL, NULL);
   }
   gboolean skipped = FALSE;
   for (;;) {
      const gint response = gtk_dialog_run(GTK_DIALOG(dialog));
      if (rig_card && response != GTK_RESPONSE_ACCEPT && response != GTK_RESPONSE_APPLY) {
         skipped = TRUE;
         break;
      }
      if (rig_card && (!audio_loaded || !audio_editable || !audio_document ||
                       strcmp(dialog_profile, audio_profile) || strcmp(dialog_profile, selected()) ||
                       dialog_revision != audio_revision || audio_card_rig_index(rig_uuid) < 0)) {
         audio_status_set("Sound device not added: server graph changed while choosing the new rig's card.");
         break;
      }
      if (response == GTK_RESPONSE_APPLY) {
         audio_devices_fetch(NULL, GINT_TO_POINTER(1));
         continue;
      }
      if (response != GTK_RESPONSE_ACCEPT) {
         break;
      }
      gboolean staged = FALSE;
      const char *mic_input = audio_picker_value(source_uri);
      const char *out_input = audio_picker_value(speaker_uri);
      const char *automatic = gtk_entry_get_text(GTK_ENTRY(auto_uri));
      if (automatic && *automatic) {
         const char *pattern = NULL;
         const char *backend = rr_audio_device_uri_backend(automatic, &pattern);
         guint inputs = 0, outputs = 0;
         if (pattern && g_str_has_prefix(pattern, "dev=") && !strcmp(backend, "pulse")) {
            gchar *lower = g_ascii_strdown(pattern + 4, -1);
            for (guint direction = 0; direction < 2; direction++) {
               GPtrArray *list = direction ? audio_playback_devices : audio_capture_devices;
               for (guint i = 0; list && i < list->len; i++) {
                  const server_pulse_device_t *dev = g_ptr_array_index(list, i);
                  gchar *name = g_ascii_strdown(dev->name, -1);
                  gchar *desc = g_ascii_strdown(dev->description, -1);
                  gboolean match = !strcmp(dev->backend, "pulse") && (g_pattern_match_simple(lower, name) || g_pattern_match_simple(lower, desc));
                  if (match) {
                     if (direction) {
                        outputs++;
                     } else {
                        inputs++;
                     }
                  }
                  g_free(name);
                  g_free(desc);
               }
            }
            g_free(lower);
         }
         if (audio_devices_ready && (inputs > 1 || outputs > 1)) {
            gtk_label_set_text(GTK_LABEL(inventory_note), "Several endpoints match; narrow the wildcard.");
            continue;
         }
         if (audio_devices_ready && (inputs || outputs)) {
            mic_input = inputs ? automatic : "none";
            out_input = outputs ? automatic : "none";
         } else {
            /* No inventory: allow manual setup; graph pins determine which
             * stream is opened, so neither direction is silently discarded. */
            mic_input = automatic;
            out_input = automatic;
         }
      }
      char mic_id[256] = {0}, out_id[256] = {0};
      const gboolean valid_mic = rr_audio_device_uri_normalize(mic_input ? mic_input : "none", mic_id, sizeof(mic_id));
      const gboolean valid_out = rr_audio_device_uri_normalize(out_input ? out_input : "none", out_id, sizeof(out_id));
      /* Keep the routing document's existing legacy device IDs intact:
       * the UI URI is only syntactic sugar for choosing the backend.
       * Empty or none always disable that direction. */
      const char *mic = !strcmp(mic_id, "pulse:default") ? "default" : mic_id;
      const char *out = !strcmp(out_id, "pulse:default") ? "default" : out_id;
      const gboolean mic_on = valid_mic && strcmp(mic, "none");
      const gboolean out_on = valid_out && strcmp(out, "none");
      const server_pulse_device_t *md = mic_on ? audio_card_endpoint(mic, TRUE) : NULL;
      const server_pulse_device_t *sd = out_on ? audio_card_endpoint(out, FALSE) : NULL;
      gboolean same_backend = TRUE;
      if (mic_on && out_on) {
         const gboolean ma = g_str_has_prefix(mic, "alsa:");
         const gboolean sa = g_str_has_prefix(out, "alsa:");
         same_backend = ma == sa && (!md || !sd || !md->card_index[0] || !sd->card_index[0] || !strcmp(md->card_index, sd->card_index));
      }
      gboolean duplicate = FALSE;
      for (guint i = 0; i < audio_document->capture_count; i++) {
         if (editing && i == (guint)edit_index) {
            continue;
         }
         const rr_audio_route_capture_node_t *card = &audio_document->captures[i];
         const rr_audio_route_sink_node_t *sink = card->sink_ref ? &audio_document->sinks[card->sink_ref - 1] : NULL;
         if ((mic_on && card->name[0] && !strcmp(card->name, mic)) || (out_on && sink && !strcmp(sink->name, out))) {
            duplicate = TRUE;
         }
         const server_pulse_device_t *existing_mic = card->channels ? audio_card_endpoint(card->name, TRUE) : NULL;
         const server_pulse_device_t *existing_spk = sink ? audio_card_endpoint(sink->name, FALSE) : NULL;
         const char *key = md && md->card_index[0] ? md->card_index : sd && sd->card_index[0] ? sd->card_index : NULL;
         const char *old_key = existing_mic && existing_mic->card_index[0]   ? existing_mic->card_index
                               : existing_spk && existing_spk->card_index[0] ? existing_spk->card_index
                                                                             : NULL;
         if (key && old_key && !strcmp(key, old_key) &&
             (mic_on ? g_str_has_prefix(mic, "alsa:") : g_str_has_prefix(out, "alsa:")) ==
                (card->channels ? g_str_has_prefix(card->name, "alsa:") : sink && g_str_has_prefix(sink->name, "alsa:"))) {
            duplicate = TRUE;
         }
      }
      if (!valid_mic || !valid_out) {
         gtk_label_set_text(GTK_LABEL(inventory_note), "Invalid address. Use alsa://<ALSA PCM name> or "
                                                       "pulse://<Pulse sink/source name>, or choose None.");
      } else if (!mic_on && !out_on) {
         gtk_label_set_text(GTK_LABEL(inventory_note), "Select at least one input or output; use Remove to delete the card.");
      } else if (!same_backend || duplicate) {
         gtk_label_set_text(GTK_LABEL(inventory_note), duplicate ? "This sound card endpoint already has a block."
                                                                 : "Capture and playback must belong to the same physical card/backend.");
      } else if (out_on && !old_sink && audio_document->sink_count >= RR_AUDIO_ROUTE_MAX_SINKS) {
         gtk_label_set_text(GTK_LABEL(inventory_note), "Maximum speaker endpoints reached.");
      } else if (rig_card &&
                 ((mic_on && audio_document->capture_edge_count +
                    (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(channels)), NULL, 10) > RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES) ||
                  (out_on && audio_document->sink_edge_count + 2u > RR_AUDIO_ROUTE_MAX_SINK_EDGES))) {
         gtk_label_set_text(GTK_LABEL(inventory_note), "Not enough free PCM cable slots for this rig.");
      } else {
         rr_audio_route_document_t *backup = rig_card ? g_new(rr_audio_route_document_t, 1) : NULL;
         if (backup) {
            *backup = *audio_document;
         }
         const gboolean was_dirty = audio_dirty;
         const guint index = editing ? (guint)edit_index : audio_document->capture_count++;
         rr_audio_route_capture_node_t *card = &audio_document->captures[index];
         if (!editing) {
            memset(card, 0, sizeof(*card));
            card->x = 110. + index * 385.;
            card->y = 1070. + index * 245.;
         }
         if (!mic_on || (editing && card->channels > (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(channels)), NULL, 10))) {
            for (guint i = 0; i < audio_document->capture_edge_count;) {
               rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[i];
               if (edge->capture_index == index &&
                   (!mic_on || edge->source_channel >= (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(channels)), NULL, 10))) {
                  memmove(edge, edge + 1, (--audio_document->capture_edge_count - i) * sizeof(*edge));
                  continue;
               }
               i++;
            }
         }
         g_strlcpy(card->name, mic_on ? mic : "", sizeof(card->name));
         card->sample_rate_hz = mic_on ? (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(rate)), NULL, 10) : 0;
         card->channels = mic_on ? (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(channels)), NULL, 10) : 0;
         if (out_on) {
            guint sink_index = card->sink_ref ? card->sink_ref - 1 : audio_document->sink_count++;
            rr_audio_route_sink_node_t *sink = &audio_document->sinks[sink_index];
            if (!card->sink_ref) {
               memset(sink, 0, sizeof(*sink));
            }
            const unsigned width = (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(layout)), NULL, 10);
            for (guint i = 0; i < audio_document->sink_edge_count;) {
               rr_audio_route_sink_edge_t *edge = &audio_document->sink_edges[i];
               if (edge->sink_index == sink_index && edge->sink_channel >= width) {
                  memmove(edge, edge + 1, (--audio_document->sink_edge_count - i) * sizeof(*edge));
                  continue;
               }
               i++;
            }
            g_strlcpy(sink->name, out, sizeof(sink->name));
            sink->sample_rate_hz = (unsigned)g_ascii_strtoull(gtk_combo_box_get_active_id(GTK_COMBO_BOX(out_rate)), NULL, 10);
            sink->channels = width;
            sink->x = card->x;
            sink->y = card->y;
            card->sink_ref = sink_index + 1;
         } else if (card->sink_ref) {
            audio_card_drop_sink(card->sink_ref - 1);
         }
         if (rig_card) {
            const gint ri = audio_card_rig_index(rig_uuid);
            gboolean ok = ri >= 0;
            if (ok && mic_on) {
               ok = audio_physical_capture_link(index, 0, (guint)ri, 0, TRUE);
               if (ok && card->channels > 1) {
                  ok = audio_physical_capture_link(index, 1, (guint)ri, 1, TRUE);
               }
            }
            if (ok && out_on) {
               const guint sink_index = card->sink_ref - 1u;
               ok = audio_physical_sink_link((guint)ri, 0, sink_index, 0, TRUE);
               if (ok && audio_document->sinks[sink_index].channels > 1) {
                  ok = audio_physical_sink_link((guint)ri, 1, sink_index, 1, TRUE);
               }
            }
            gchar *card_id = g_strdup_printf("soundcard:%s", card->name[0] ? card->name : audio_document->sinks[card->sink_ref - 1u].name);
            if (ok && rr_audio_route_page_of(audio_document, card_id) != rig_page) {
               ok = rr_audio_route_page_move(audio_document, card_id, rig_page);
            }
            g_free(card_id);
            if (!ok) {
               *audio_document = *backup;
               audio_dirty = was_dirty;
               g_free(backup);
               gtk_widget_queue_draw(audio_canvas);
               gtk_label_set_text(GTK_LABEL(inventory_note), "Unable to wire the new card to this rig. No changes were staged.");
               continue;
            }
            audio_active_page = rig_page;
            audio_page_fill(rig_page);
            g_free(backup);
         }
         if (!editing) {
            audio_new_card_place(index);
            if (!rig_card && server_auto_route_enabled && mic_on && audio_rigs) {
               /* Only RX capture is automatically patched. Never create a
                * TX/playback/PTT wire merely because a card was added. */
               for (guint ri = 0; ri < audio_rigs->len; ri++) {
                  /* A fresh rig frequently reports has_rx=false until
                   * its first graph capture is wired. Never use that
                   * derived state as a prerequisite for creating the wire. */
                  (void)audio_physical_capture_link(index, 0, ri, 0, TRUE);
                  if (card->channels > 1) {
                     (void)audio_physical_capture_link(index, 1, ri, 1, TRUE);
                  }
                  break;
               }
            }
         }
         audio_dirty = TRUE;
         audio_size_canvas();
         if (!editing) {
            memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
            const guint node = audio_capture_base() + index;
            if (node < G_N_ELEMENTS(audio_selected_nodes)) {
               audio_selected_nodes[node] = TRUE;
            }
            reveal_card = g_new(double, 2);
            reveal_card[0] = card->x;
            reveal_card[1] = card->y;
            gtk_widget_queue_draw(audio_canvas);
         }
         if (audio_status) {
            audio_status_set( rig_card ? "New rig sound device and RX/TX cables staged. APPLY to activate." :
                              server_auto_route_enabled ? "Sound card staged; optional RX cables added. APPLY to save."
                                                                                  : "Sound card staged. Wire PCM pins and APPLY.");
         }
         staged = TRUE;
      }
      if (staged) {
         break; /* Leave invalid addresses editable in this dialog. */
      }
   }
   audio_picker_source = NULL;
   audio_picker_speaker = NULL;
   audio_picker_source_uri = NULL;
   audio_picker_speaker_uri = NULL;
   audio_picker_notice = NULL;
   gtk_widget_destroy(dialog);
   if (skipped) {
      if (!strcmp(dialog_profile, audio_profile) && !strcmp(dialog_profile, selected())) {
         audio_status_set("Rig created without a physical sound device. Add or wire a sound device later.");
      } else {
         Log(LOG_INFO, "gtk.server-routing",
             "SrvRouting [%s]: sound device skipped for newly created rig %s",
             dialog_profile, rig_uuid);
      }
   }
   if (reveal_card) {
      g_idle_add(audio_reveal_staged_card, reveal_card);
   }
}
static void audio_card_configure(gint edit_index) {
   audio_card_configure_for_rig(edit_index, NULL, 0);
}
/* Snapshot precedes the rig catalog rows on the wire. Wait for both
 * rather than opening a modal chooser in the admin result callback. */
static gboolean audio_add_card_after_rig(gpointer unused) {
   (void)unused;
   if (strcmp(audio_add_card_profile, audio_profile) ||
       strcmp(audio_add_card_profile, selected()) ||
       g_get_monotonic_time() >= audio_add_card_deadline) {
      if (!strcmp(audio_add_card_profile, audio_profile)) {
         audio_status_set("Rig created; sound device chooser cancelled because the refreshed graph was unavailable.");
      }
      audio_add_card_timer = 0;
      audio_add_card_clear();
      return G_SOURCE_REMOVE;
   }
   if (!audio_loaded || audio_card_rig_index(audio_add_card_uuid) < 0) {
      return G_SOURCE_CONTINUE;
   }
   char uuid[64];
   g_strlcpy(uuid, audio_add_card_uuid, sizeof(uuid));
   const guint page = audio_add_card_page;
   audio_add_card_timer = 0;
   audio_add_card_clear();
   if (!audio_dirty && audio_editable) {
      audio_card_configure_for_rig(-1, uuid, page);
   } else {
      audio_status_set("Rig created; sound device chooser cancelled to preserve existing staged edits.");
   }
   return G_SOURCE_REMOVE;
}
static void audio_card_edit_menu(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "capture-index")) - 1u;
   audio_card_configure((gint)index);
}
static void audio_remove_physical_capture(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "capture-index")) - 1u;
   if (!audio_editable || !audio_document || index >= audio_document->capture_count) {
      return;
   }
   if (audio_document->captures[index].sink_ref) {
      audio_card_drop_sink(audio_document->captures[index].sink_ref - 1);
   }
   for (unsigned e = 0; e < audio_document->capture_edge_count;) {
      rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[e];
      if (edge->capture_index == index) {
         memmove(edge, edge + 1, (--audio_document->capture_edge_count - e) * sizeof(*edge));
         continue;
      }
      if (edge->capture_index > index) {
         edge->capture_index--;
      }
      e++;
   }
   memmove(&audio_document->captures[index], &audio_document->captures[index + 1],
           (audio_document->capture_count - index - 1) * sizeof(audio_document->captures[0]));
   audio_document->capture_count--;
   audio_dirty = TRUE;
   audio_size_canvas();
}
static gboolean audio_trunk_bridges(const rr_audio_route_document_t *doc, const char *source, const char *sink) {
   if (!doc || !source || !sink) {
      return FALSE;
   }
   for (unsigned i = 0; i < doc->trunk_count; i++) {
      const rr_audio_route_trunk_t *t = &doc->trunks[i];
      for (unsigned k = 0; k < t->circuits; k++) {
         const rr_audio_route_trunk_circuit_t *ch = &t->channel[k];
         if (ch->source[0] && ch->destination[0] && !strcmp(ch->source, source) && !strcmp(ch->destination, sink)) {
            return TRUE;
         }
      }
   }
   return FALSE;
}
/* Atomic selected-block move. Ordinary connections are page-local; a trunk
 * crosses pages via its paired endpoints, never via a dangling direct cable.
 * Selection is evaluated as one transaction, not block-by-block. */
static gboolean audio_page_move_group(const char *id, unsigned page) {
   if (!audio_document || !audio_editable || !id || !rr_audio_route_page_valid(audio_document, page)) {
      return FALSE;
   }
   server_audio_view_t view;
   server_audio_view_build(&view);
   guint clicked = view.count;
   for (guint i = 0; i < view.count; i++) {
      if (view.ids[i] && !strcmp(view.ids[i], id)) {
         clicked = i;
         break;
      }
   }
   if (clicked == view.count) {
      server_audio_view_clear(&view);
      return FALSE;
   }
   gboolean *moving = g_new0(gboolean, MAX(1u, view.count));
   gboolean group = clicked < G_N_ELEMENTS(audio_selected_nodes) && audio_selected_nodes[clicked];
   for (guint i = 0; i < view.count; i++) {
      moving[i] = i == clicked || (group && i < G_N_ELEMENTS(audio_selected_nodes) && audio_selected_nodes[i]);
   }
   const char *missing = NULL;
   /* Validate the FINAL page of every affected physical connection. A
    * temporary incomplete group must never mutate the document. */
   for (guint e = 0; e < view.edge_count; e++) {
      const rr_gtk_graph_edge_t *wire = &view.edges[e];
      if (wire->trunk_pair || wire->from >= view.count || wire->to >= view.count || (!moving[wire->from] && !moving[wire->to])) {
         continue;
      }
      /* Internal read-only links between a rig's built-in processing
       * stages are runtime topology, not user-authored patch cables.
       * They must not prevent moving an explicitly selected group. */
      const guint fixed=audio_rigs ? audio_rigs->len*SB_COUNT : 0;
      if (wire->from<fixed && wire->to<fixed &&
          wire->from/SB_COUNT==wire->to/SB_COUNT &&
          !audio_link_supported(wire->from%SB_COUNT,wire->to%SB_COUNT))
         continue;
      /* A fully connected trunk makes the engine's direct route
       * logically continuous, but its visible physical cables end at
       * A and B. Do not treat that engine edge as cross-page wiring. */
      if (wire->from < audio_trunk_base() && wire->to < audio_trunk_base() && audio_trunk_bridges(audio_document, view.ids[wire->from], view.ids[wire->to])) {
         continue;
      }
      guint ends[2] = {wire->from, wire->to};
      unsigned final_page[2] = {0, 0};
      for (unsigned k = 0; k < 2; k++) {
         guint n = ends[k];
         if (moving[n]) {
            final_page[k] = page;
         } else if (n >= audio_trunk_base()) {
            guint relative = n - audio_trunk_base();
            guint ti = relative / 2u, side = relative % 2u;
            if (ti < audio_document->trunk_count) {
               final_page[k] = audio_document->trunks[ti].page[side];
            }
         } else if (view.ids[n]) {
            final_page[k] = rr_audio_route_page_of(audio_document, view.ids[n]);
         }
      }
      if (final_page[0] != final_page[1] || !final_page[0]) {
         guint stranded = moving[wire->from] ? wire->to : wire->from;
         missing = view.ids[stranded];
         break;
      }
   }
   if (missing) {
      GtkWidget *top = audio_canvas ? gtk_widget_get_toplevel(audio_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE, "Select all connected blocks before sending to another page");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
                                               "The connected block '%s' would be left behind. Select it and "
                                               "all other blocks connected to the moving selection, then use "
                                               "Send to Page again. Ordinary dragging is unaffected.",
                                               missing ? missing : "(unknown)");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
      g_free(moving);
      server_audio_view_clear(&view);
      return FALSE;
   }
   rr_audio_route_document_t *staged = g_memdup2(audio_document, sizeof(*audio_document));
   gboolean ok = TRUE;
   for (guint i = 0; i < view.count && ok; i++) {
      if (!moving[i] || !view.ids[i]) {
         continue;
      }
      if (i >= audio_trunk_base()) {
         guint relative = i - audio_trunk_base();
         guint ti = relative / 2u, side = relative % 2u;
         if (ti >= staged->trunk_count) {
            ok = FALSE;
         } else {
            staged->trunks[ti].page[side] = page;
         }
      } else {
         ok = rr_audio_route_page_move(staged, view.ids[i], page);
      }
   }
   if (ok) {
      /* Validate the complete staged document, not just visible cable
       * endpoints. A failed cross-page move must never reach APPLY. */
      char reason[256] = "";
      char *snapshot = rr_audio_route_document_format(staged);
      rr_audio_route_document_t *verified = g_new0(rr_audio_route_document_t, 1);
      ok = snapshot && verified &&
           rr_audio_route_document_parse(snapshot, verified, reason, sizeof(reason));
      if (!ok) {
         gchar *message = g_strdup_printf("Page move rejected: %s",
                                           reason[0] ? reason : "invalid staged PCM graph");
         audio_status_set(message);
         g_free(message);
      }
      g_free(verified);
      g_free(snapshot);
   }
   if (ok) {
      memcpy(audio_document, staged, sizeof(*staged));
      audio_dirty = TRUE;
      memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
      audio_size_canvas();
      if (audio_status) {
         audio_status_set( "Connected selection moved together. APPLY to save.");
      }
   }
   g_free(staged);
   g_free(moving);
   server_audio_view_clear(&view);
   return ok;
}
static void audio_page_move_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rrui-page-target");
   unsigned page = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-page"));
   (void)audio_page_move_group(id, page);
}
static void audio_page_menu_append(GtkWidget *menu, const char *id) {
   if (!menu || !id) return;
   rig_visual_menu(menu,id);
   if (!audio_document || audio_document->page_count < 2) return;
   const size_t count = audio_document->page_count;
   rrui_gtk_patch_page_item_t *pages =
      g_new0(rrui_gtk_patch_page_item_t,count);
   for (size_t i = 0; i < count; i++) {
      const rr_audio_route_page_t *p = &audio_document->pages[i];
      pages[i] = (rrui_gtk_patch_page_item_t){
         .id=p->id,.name=p->title,.description=NULL
      };
   }
   rrui_gtk_patch_send_to_page_menu(menu,pages,count,
      rr_audio_route_page_of(audio_document,id),id,NULL,
      G_CALLBACK(audio_page_move_action),NULL);
   g_free(pages);
}
/* Retry an already-wired, available device using the ordinary revisioned
 * server Apply path. Never create a card, invent connections, or key TX. */
static gboolean audio_card_can_activate(guint index) {
   if (!audio_editable || !audio_loaded || !audio_document ||
       index >= audio_document->capture_count) return FALSE;
   const rr_audio_route_capture_node_t *card=&audio_document->captures[index];
   if (card->virtual_slot) return FALSE;
   gboolean wired=FALSE;
   for (guint i=0;i<audio_document->capture_edge_count;i++)
      if (audio_document->capture_edges[i].capture_index==index) wired=TRUE;
   if (card->sink_ref)
      for (guint i=0;i<audio_document->sink_edge_count;i++)
         if (audio_document->sink_edges[i].sink_index+1u==card->sink_ref) wired=TRUE;
   if (!wired) return FALSE;
   if (card->channels && !audio_card_endpoint_in_inventory(card->name,TRUE))
      return FALSE;
   if (card->sink_ref && card->sink_ref<=audio_document->sink_count &&
       !audio_card_endpoint_in_inventory(audio_document->sinks[card->sink_ref-1u].name,FALSE))
      return FALSE;
   return TRUE;
}
static void audio_card_activate_menu(GtkMenuItem *item,gpointer unused) {
   (void)unused;
   guint value=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"capture-index"));
   if (!value || !audio_card_can_activate(value-1u)) {
      audio_status_set("Cannot activate: card is unavailable, unwired, or server routing is read-only.");
      Log(LOG_WARN,"gtk.server-routing","Sound card activation rejected: capture index %u not eligible",value);
      return;
   }
   if (audio_dirty) {
      audio_status_set("Unsaved routing edits exist; use APPLY to activate the edited graph.");
      return;
   }
   Log(LOG_INFO,"gtk.server-routing","Retrying sound card %u activation through ordinary server graph Apply",value);
   audio_status_set("Retrying sound card activation using saved routing; awaiting server result.");
   audio_dirty=TRUE;
   audio_save(NULL,NULL);
}
static void audio_physical_capture_menu(GdkEventButton *event, guint index) {
   GtkWidget *menu = gtk_menu_new();
   const gboolean exported = audio_document && index < audio_document->capture_count &&
                               audio_document->captures[index].virtual_slot != 0;
   server_audio_view_t view;
   server_audio_view_build(&view);
   guint node=audio_capture_base()+index;
   gboolean inactive=node<view.count &&
      (view.nodes[node].stale || view.nodes[node].failed);
   if (inactive && audio_card_can_activate(index)) {
      GtkWidget *activate=gtk_menu_item_new_with_label("Activate block");
      g_object_set_data(G_OBJECT(activate),"capture-index",GUINT_TO_POINTER(index+1u));
      g_signal_connect(activate,"activate",G_CALLBACK(audio_card_activate_menu),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu),activate);
   }
   if (!exported) {
      GtkWidget *configure = gtk_menu_item_new_with_label("Configure physical microphone / speaker");
      g_object_set_data(G_OBJECT(configure), "capture-index", GUINT_TO_POINTER(index + 1u));
      g_signal_connect(configure, "activate", G_CALLBACK(audio_card_edit_menu), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), configure);
   }
   GtkWidget *remove = gtk_menu_item_new_with_label(exported ? "Remove virtual sound device" : "Remove physical sound device");
   gtk_widget_set_sensitive(remove, audio_editable);
   g_object_set_data(G_OBJECT(remove), "capture-index", GUINT_TO_POINTER(index + 1u));
   g_signal_connect(remove, "activate", G_CALLBACK(audio_remove_physical_capture), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
   if (node < view.count) {
      audio_page_menu_append(menu, view.ids[node]);
   }
   server_audio_view_clear(&view);
   audio_append_wire_actions(menu, audio_capture_base() + index);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}
static gboolean audio_physical_capture_link(guint capture_index, guint source_channel, guint rig_index, guint target_channel, gboolean enabled) {
   if (!audio_editable || !audio_document || !audio_rigs || capture_index >= audio_document->capture_count ||
       source_channel >= audio_document->captures[capture_index].channels || rig_index >= audio_rigs->len || target_channel >= 2) {
      return FALSE;
   }
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
   for (unsigned i = 0; i < audio_document->capture_edge_count; i++) {
      rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[i];
      if (edge->capture_index == capture_index && edge->source_channel == source_channel && edge->target_channel == target_channel &&
          !g_ascii_strcasecmp(edge->rig_uuid, rig->id)) {
         if (enabled) {
            return TRUE;
         }
         memmove(edge, edge + 1, (--audio_document->capture_edge_count - i) * sizeof(*edge));
         audio_dirty = TRUE;
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
   }
   if (!enabled) {
      return TRUE;
   }
   if (audio_document->capture_edge_count >= RR_AUDIO_ROUTE_MAX_CAPTURE_EDGES) {
      return FALSE;
   }
   rr_audio_route_capture_edge_t *edge = &audio_document->capture_edges[audio_document->capture_edge_count++];
   memset(edge, 0, sizeof(*edge));
   edge->capture_index = capture_index;
   edge->source_channel = source_channel;
   edge->target_channel = target_channel;
   edge->gain_percent = 100;
   g_strlcpy(edge->rig_uuid, rig->id, sizeof(edge->rig_uuid));
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}
static gboolean audio_physical_sink_link(guint rig_index, guint source_channel, guint sink_index, guint sink_channel, gboolean enabled) {
   if (!audio_editable || !audio_document || !audio_rigs || rig_index >= audio_rigs->len || sink_index >= audio_document->sink_count || source_channel >= 2 ||
       sink_channel >= audio_document->sinks[sink_index].channels) {
      return FALSE;
   }
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
   for (unsigned i = 0; i < audio_document->sink_edge_count; i++) {
      rr_audio_route_sink_edge_t *edge = &audio_document->sink_edges[i];
      if (!g_ascii_strcasecmp(edge->rig_uuid, rig->id) && edge->source_channel == source_channel && edge->sink_index == sink_index &&
          edge->sink_channel == sink_channel) {
         if (enabled) {
            return TRUE;
         }
         memmove(edge, edge + 1, (--audio_document->sink_edge_count - i) * sizeof(*edge));
         audio_dirty = TRUE;
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
   }
   if (!enabled) {
      return TRUE;
   }
   if (audio_document->sink_edge_count >= RR_AUDIO_ROUTE_MAX_SINK_EDGES) {
      return FALSE;
   }
   rr_audio_route_sink_edge_t *edge = &audio_document->sink_edges[audio_document->sink_edge_count++];
   memset(edge, 0, sizeof(*edge));
   g_strlcpy(edge->rig_uuid, rig->id, sizeof(edge->rig_uuid));
   edge->source_channel = source_channel;
   edge->sink_index = sink_index;
   edge->sink_channel = sink_channel;
   edge->gain_percent = 100;
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}
typedef struct {
   GtkWidget *type, *device, *model, *baud, *tx, *vfos;
   GtkWidget *name, *reconnect, *state_interval, *hamlib_timeout;
   GtkWidget *audio_rate, *audio_backend, *audio_mode, *rx_independent, *audio_per_vfo;
} server_backend_form_t;
static void backend_form_type_changed(GtkComboBox *combo, gpointer user) {
   server_backend_form_t *f = user;
   const char *type = gtk_combo_box_get_active_id(combo);
   gboolean hardware = type && strcmp(type, "internal");
   gboolean hamlib = type && (!strcmp(type, "hamlib") || !strcmp(type, "hamlib-legacy"));
   gtk_widget_set_sensitive(f->device, hardware);
   gtk_widget_set_sensitive(f->model, hardware);
   gtk_widget_set_sensitive(f->baud, hardware);
   gtk_widget_set_sensitive(f->tx, hamlib);
   gtk_entry_set_placeholder_text(GTK_ENTRY(f->model), hamlib                           ? "Hamlib model number (FT-891: 1036)"
                                                       : type && !strcmp(type, "yaesu") ? "FT-891 or FT-991A"
                                                                                        : "No model needed");
}
static GtkWidget *backend_form_row(GtkWidget *grid, int n, const char *label, GtkWidget *widget) {
   GtkWidget *caption = gtk_label_new(label);
   gtk_widget_set_halign(caption, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), caption, 0, n, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), widget, 1, n, 1, 1);
   gtk_widget_set_hexpand(widget, TRUE);
   return widget;
}
static void audio_backend_dialog(const rr_server_audio_rig_view_t *existing) {
   /* New backends extend the graph on its existing page and bump the
    * server revision. Preserve staged changes until explicitly applied. */
   if (*audio_pending_kind || audio_add_card_timer) {
      audio_status_set("Wait for the current rig or routing request to finish before editing another rig.");
      return;
   }
   if (!existing && audio_dirty) {
      if (audio_status)
         audio_status_set( "APPLY before adding a rig so your staged cables are preserved.");
      return;
   }
   if (!audio_loaded || !audio_editable || !*audio_profile) {
      if (audio_status)
         audio_status_set(
                            !audio_loaded ? "Load SrvRouting with Refresh before creating or editing a rig."
                            : !audio_editable ? "Rig creation requires owner or superadmin permission."
                                              : "Select a connected rrserver and Refresh before creating a rig.");
      return;
   }
   if (!audio_persistent && !existing) {
      if (audio_status) {
         audio_status_set( "Adding new rig backends requires persistent configuration. "
                                                     "File-only mode permits temporary edits to an existing Hamlib worker.");
      }
      return;
   }
   GtkWidget *dialog = gtk_dialog_new_with_buttons(existing ? "Configure rig backend" : "Add server rig backend", NULL, GTK_DIALOG_MODAL, "_Cancel",
                                                   GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *notice = gtk_label_new(existing ? "This server reloads only the selected rig's backend worker, type, and VFOs. "
                                          "Existing audio connections and other rigs keep running; TX stays disabled until the replacement is ready."
                                        : "A new rig is created on the selected server immediately, including its backend, VFOs, "
                                          "room, and an editable RX/TX/PTT chain on the existing routing page. Optionally add and wire a physical sound device next. Existing rigs keep running.");
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   rr_gtk_status_watch(notice,"gtk.srvrouting.backend",LOG_INFO);
   gtk_box_pack_start(GTK_BOX(area), notice, FALSE, FALSE, 6);
   if (existing) {
      char live[512];
      g_snprintf(live, sizeof(live),
          "Physical sound-card status from rrserver (last Refresh): capture %s, playback %s. "
          "Opening means the worker exists but the ALSA/Pulse device is not ready yet.",
          existing->capture_runtime, existing->playback_runtime);
      GtkWidget *health = gtk_label_new(live);
      gtk_label_set_line_wrap(GTK_LABEL(health), TRUE);
      gtk_label_set_xalign(GTK_LABEL(health), 0);
      gtk_box_pack_start(GTK_BOX(area), health, FALSE, FALSE, 6);
   }
   GtkWidget *add_card = NULL;
   if (!existing) {
      add_card = gtk_check_button_new_with_label("Add sound device too?");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(add_card), TRUE);
      gtk_widget_set_tooltip_text(add_card, "After the new rig is confirmed, choose its physical audio device and wire its RX and TX paths. APPLY is still required.");
      gtk_box_pack_start(GTK_BOX(area), add_card, FALSE, FALSE, 6);
   }
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroller, 600, 430);
   gtk_container_add(GTK_CONTAINER(scroller), grid);
   gtk_box_pack_start(GTK_BOX(area), scroller, TRUE, TRUE, 6);
   GtkWidget *alias = backend_form_row(grid, 0, "Rig alias", gtk_entry_new());
   char new_alias[32] = "rig1";
   if (!existing) {
      for (unsigned serial = 1; serial < 1000; serial++) {
         g_snprintf(new_alias, sizeof(new_alias), "rig%u", serial);
         gboolean used = FALSE;
         for (guint i = 0; audio_rigs && i < audio_rigs->len; i++) {
            const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, i);
            if (!g_strcmp0(rig->alias, new_alias)) { used = TRUE; break; }
         }
         if (!used) break;
      }
   }
   gtk_entry_set_text(GTK_ENTRY(alias), existing ? existing->alias : new_alias);
   gtk_widget_set_sensitive(alias, !existing);
   server_backend_form_t form = {0};
   form.type = backend_form_row(grid, 1, "Backend", gtk_combo_box_text_new());
   const char *types[] = {"internal", "hamlib", "hamlib-legacy", "yaesu"};
   for (guint i = 0; i < G_N_ELEMENTS(types); i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.type), types[i], types[i]);
   }
   const char *current = existing ? existing->backend_type : "internal";
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.type), current)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(form.type), 0);
   }
   form.device = backend_form_row(grid, 2, "CAT device / endpoint", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.device), existing ? existing->backend_device : "/dev/ttyUSB0");
   form.model = backend_form_row(grid, 3, "Model", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.model), existing ? existing->backend_model : "1036");
   form.baud = backend_form_row(grid, 4, "Baud", gtk_combo_box_text_new_with_entry());
   const char *rates[] = {"4800", "9600", "19200", "38400", "57600", "115200"};
   for (guint i = 0; i < G_N_ELEMENTS(rates); i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form.baud), rates[i]);
   }
   GtkWidget *baud_entry = gtk_bin_get_child(GTK_BIN(form.baud));
   gtk_entry_set_text(GTK_ENTRY(baud_entry), existing ? existing->backend_baud : "38400");
   form.vfos = backend_form_row(grid, 5, "VFOs", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.vfos), existing ? existing->backend_vfos : "A B");
   form.tx = backend_form_row(grid, 6, "Enable Hamlib TX", gtk_check_button_new());
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form.tx), existing && existing->backend_tx_enabled);
   /* Use the exact [rig] keys on the server, not a separate SrvRouting
    * configuration vocabulary. Settings not shown here remain untouched. */
   form.name = backend_form_row(grid, 7, "Display name", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.name), existing ? existing->rig_name : new_alias);
   form.reconnect = backend_form_row(grid, 8, "Reconnect interval (seconds)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.reconnect), existing ? existing->reconnect_interval : "30");
   form.state_interval = backend_form_row(grid, 9, "State update interval (seconds)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.state_interval), existing ? existing->state_interval : "15");
   form.hamlib_timeout = backend_form_row(grid, 10, "Hamlib timeout (ms)", gtk_entry_new());
   gtk_entry_set_text(GTK_ENTRY(form.hamlib_timeout), existing ? existing->hamlib_timeout : "250");
   form.rx_independent = backend_form_row(grid, 11, "Independent RX tuning", gtk_check_button_new());
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form.rx_independent), existing && existing->rx_independent);
   form.audio_per_vfo = backend_form_row(grid, 12, "Separate media channels per VFO", gtk_check_button_new());
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form.audio_per_vfo), existing && existing->audio_per_vfo);
   form.audio_backend = backend_form_row(grid, 13, "Rig audio backend", gtk_combo_box_text_new());
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_backend), "alsa", "ALSA");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_backend), "pulse", "Pulse / PipeWire");
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_backend), existing ? existing->audio_backend : "pulse"))
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_backend), "pulse");
   form.audio_rate = backend_form_row(grid, 14, "Rig audio rate", gtk_combo_box_text_new());
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_rate), "44100", "44100 Hz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_rate), "48000", "48000 Hz");
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_rate), existing ? existing->audio_rate : "48000"))
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_rate), "48000");
   form.audio_mode = backend_form_row(grid, 15, "Audio pipeline mode", gtk_combo_box_text_new());
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_mode), "generated", "Generated / SrvRouting");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(form.audio_mode), "configured", "Configured legacy pipeline");
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_mode), existing ? existing->audio_mode : "generated"))
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(form.audio_mode), "generated");
   gtk_widget_set_tooltip_text(form.audio_backend, "This selects the server rig's physical audio provider; it does not create a client vRig.");
   gtk_widget_set_tooltip_text(form.audio_mode, "Sound cards are connected separately as SrvRouting blocks; configured mode uses legacy custom pipelines.");
   g_signal_connect(form.type, "changed", G_CALLBACK(backend_form_type_changed), &form);
   backend_form_type_changed(GTK_COMBO_BOX(form.type), &form);
   gtk_widget_show_all(dialog);
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *kind = gtk_combo_box_get_active_id(GTK_COMBO_BOX(form.type));
      const char *rig_alias = gtk_entry_get_text(GTK_ENTRY(alias));
      const char *device = gtk_entry_get_text(GTK_ENTRY(form.device));
      const char *model = gtk_entry_get_text(GTK_ENTRY(form.model));
      const char *baud = gtk_entry_get_text(GTK_ENTRY(baud_entry));
      const char *vfos = gtk_entry_get_text(GTK_ENTRY(form.vfos));
      if (!kind || !*rig_alias || !*vfos) {
         gtk_label_set_text(GTK_LABEL(notice), "Rig alias, backend, and VFO list are required.");
         continue;
      }
      GKeyFile *kf = g_key_file_new();
      g_key_file_set_string(kf, "backend", "alias", rig_alias);
      g_key_file_set_boolean(kf, "backend", "create", existing == NULL);
      g_key_file_set_string(kf, "backend", "type", kind);
      g_key_file_set_string(kf, "backend", "device", device);
      g_key_file_set_string(kf, "backend", "model", model);
      g_key_file_set_string(kf, "backend", "baud", baud);
      g_key_file_set_string(kf, "backend", "vfos", vfos);
      g_key_file_set_string(kf, "backend", "tx_enabled", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(form.tx)) ? "true" : "false");
      g_key_file_set_string(kf, "backend", "name", gtk_entry_get_text(GTK_ENTRY(form.name)));
      g_key_file_set_string(kf, "backend", "reconnect_interval", gtk_entry_get_text(GTK_ENTRY(form.reconnect)));
      g_key_file_set_string(kf, "backend", "state_interval", gtk_entry_get_text(GTK_ENTRY(form.state_interval)));
      g_key_file_set_string(kf, "backend", "hamlib_timeout", gtk_entry_get_text(GTK_ENTRY(form.hamlib_timeout)));
      g_key_file_set_string(kf, "backend", "rx_independent", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(form.rx_independent)) ? "true" : "false");
      g_key_file_set_string(kf, "backend", "audio_per_vfo", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(form.audio_per_vfo)) ? "true" : "false");
      g_key_file_set_string(kf, "backend", "audio_backend", gtk_combo_box_get_active_id(GTK_COMBO_BOX(form.audio_backend)));
      g_key_file_set_string(kf, "backend", "audio_rate", gtk_combo_box_get_active_id(GTK_COMBO_BOX(form.audio_rate)));
      g_key_file_set_string(kf, "backend", "audio_mode", gtk_combo_box_get_active_id(GTK_COMBO_BOX(form.audio_mode)));
      gchar *data = g_key_file_to_data(kf, NULL, NULL);
      g_key_file_unref(kf);
      gboolean sent = data && routing_admin_command_event(audio_status, audio_profile, "rig-backend-stage", data, NULL, NULL);
      g_free(data);
      if (sent) {
         audio_pending_start("backend");
         audio_add_card_clear();
         if (add_card && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(add_card))) {
            g_strlcpy(audio_add_card_alias, rig_alias, sizeof(audio_add_card_alias));
            g_strlcpy(audio_add_card_profile, audio_profile, sizeof(audio_add_card_profile));
         }
         if (audio_status)
            audio_status_set( "Backend configuration sent; awaiting rrserver confirmation…");
      }
      if (!sent) {
         gtk_label_set_text(GTK_LABEL(notice), "Unable to send backend settings to the selected server.");
         continue;
      }
      break;
   }
   gtk_widget_destroy(dialog);
}
static void audio_menu_rig_enabled(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1u;
   if (!audio_editable || !audio_loaded || !audio_rigs || index >= audio_rigs->len)
      return;
   const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, index);
   const gboolean enable = !view->backend_enabled;
   if (routing_admin_command_event(audio_status, audio_profile, "rig-enabled-set",
                               enable ? "true" : "false", view->alias, NULL)) {
      audio_pending_start("backend");
      audio_status_set(enable ? "Enabling server rig; awaiting backend confirmation…"
                              : "Disabling server rig and stopping its worker; awaiting confirmation…");
   } else {
      audio_status_set("Unable to send rig enabled change to selected server");
   }
}
static void audio_menu_backend(GtkMenuItem *item, gpointer user) {
   (void)user;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1;
   if (!audio_rigs || index >= audio_rigs->len) {
      return;
   }
   audio_backend_dialog(g_ptr_array_index(audio_rigs, index));
}
static void audio_add_rig_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   audio_backend_dialog(NULL);
}
static void audio_add_sdr_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   audio_sdr_discover(NULL, NULL);
}
static void audio_add_soundcard_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   audio_card_configure(-1);
}
static void audio_add_virtual_sound_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   if (!audio_loaded || !audio_editable || !audio_document)
      return;
   unsigned slot = 0, index = 0;
   if (!rr_audio_route_document_add_virtual_sound(audio_document, "rrserver", &slot, &index)) {
      if (audio_status)
         audio_status_set( "Could not allocate a virtual sound device. Check graph capacity and unique slot names.");
      return;
   }
   audio_new_card_place(index);
   audio_dirty = TRUE;
   memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
   const guint node = audio_capture_base() + index;
   if (node < G_N_ELEMENTS(audio_selected_nodes))
      audio_selected_nodes[node] = TRUE;
   audio_size_canvas();
   if (audio_status) {
      gchar *note = g_strdup_printf("Virtual rrserver-dsp%u staged. APPLY to export "
                                    "rrserver-dsp%u-tx (app playback) and rrserver-dsp%u-rx (app recording).", slot, slot, slot);
      audio_status_set( note);
      g_free(note);
   }
   double *reveal = g_new(double, 2);
   reveal[0] = audio_document->captures[index].x;
   reveal[1] = audio_document->captures[index].y;
   g_idle_add(audio_reveal_staged_card, reveal);
}
static void audio_add_devices_menu(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   audio_devices_dialog_open(NULL, NULL);
}
/* Client and Srv Routing both use an Add button and right-click Add menu.
 * The backing callbacks remain server-specific and permission checked. */
/* Both patchbays use the same Add > Annotations tool palette. */
static void server_annotation_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   if (!server_marks) {
      return;
   }
   guint action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "mark-tool-action"));
   if (action >= 1 && action <= 7) {
      rr_marks_release(server_marks);
      server_marks->tool = (RRMarkTool)(action - 1);
      server_annotations_set_visible(TRUE);
      if (audio_canvas) {
         gtk_widget_grab_focus(audio_canvas);
      }
   } else if (action == 8) {
      GtkWidget *dialog = gtk_color_chooser_dialog_new("Annotation Color", NULL);
      gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &server_marks->default_color);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
         gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &server_marks->default_color);
      }
      gtk_widget_destroy(dialog);
   } else if (action == 9) {
      GtkWidget *dialog =
         gtk_dialog_new_with_buttons("Annotation Stroke Width", NULL, GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_OK, NULL);
      GtkWidget *spin = gtk_spin_button_new_with_range(.5, 30., .5);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), server_marks->default_width);
      gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), spin);
      gtk_widget_show_all(dialog);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
         server_marks->default_width = gtk_spin_button_get_value(GTK_SPIN_BUTTON(spin));
      }
      gtk_widget_destroy(dialog);
   }
}
static void audio_add_trunk(GtkMenuItem *item, gpointer user) {
   (void)item;
   (void)user;
   if (!audio_document || !audio_editable) {
      return;
   }
   unsigned index = 0;
   double x = audio_add_x, y = audio_add_y;
   if (!audio_add_at_cursor && audio_scroller) {
      GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      x = (gtk_adjustment_get_value(h) + gtk_adjustment_get_page_size(h) * .5) / MAX(.1, audio_zoom) - 120.;
      y = (gtk_adjustment_get_value(v) + gtk_adjustment_get_page_size(v) * .5) / MAX(.1, audio_zoom) - 60.;
   }
   x = MAX(0., x);
   y = MAX(0., y);
   if (!rr_audio_route_trunk_add(audio_document, audio_active_page, x, y, &index)) {
      if (audio_status) {
         audio_status_set( "Unable to create trunk pair.");
      }
      return;
   }
   audio_dirty = TRUE;
   audio_size_canvas();
   if (audio_status) {
      audio_status_set( "Trunk A/B created on this page; Send to Page moves either end.");
   }
}
static GtkWidget *audio_add_menu_items(void) {
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *devices = rr_gtk_graph_menu_category(menu, "Devices");
   rr_gtk_graph_menu_item(devices, "Rig", G_CALLBACK(audio_add_rig_menu), NULL);
   rr_gtk_graph_menu_item(devices, "Remote RTL-SDR", G_CALLBACK(audio_add_sdr_menu), NULL);
   GtkWidget *audio = rr_gtk_graph_menu_category(menu, "Audio");
   rr_gtk_graph_menu_item(audio, rrui_patch_audio_device_label(RRUI_PATCH_AUDIO_PHYSICAL), G_CALLBACK(audio_add_soundcard_menu), NULL);
   rr_gtk_graph_menu_item(audio, rrui_patch_audio_device_label(RRUI_PATCH_AUDIO_VIRTUAL), G_CALLBACK(audio_add_virtual_sound_menu), NULL);
   rr_gtk_graph_menu_item(audio, "Manage Sound Devices", G_CALLBACK(audio_add_devices_menu), NULL);
   GtkWidget *external = rr_gtk_graph_menu_category(menu, "External");
   GtkWidget *placeholder = gtk_menu_item_new_with_label("Placeholders");
   gtk_widget_set_sensitive(placeholder, FALSE);
   gtk_menu_shell_append(GTK_MENU_SHELL(external), placeholder);
   gtk_menu_shell_append(GTK_MENU_SHELL(external), gtk_separator_menu_item_new());
   rr_gtk_graph_menu_item(external, "GPIO Line", G_CALLBACK(srvgpio_add_menu), (gpointer) "gpio");
   rr_gtk_graph_menu_item(external, "Relay", G_CALLBACK(srvgpio_add_menu), (gpointer) "relay");
   rr_gtk_graph_menu_item(external, "LED", G_CALLBACK(srvgpio_add_menu), (gpointer) "led");
   rr_gtk_graph_menu_item(external, "Transistor", G_CALLBACK(srvgpio_add_menu), (gpointer) "transistor");
   rr_gtk_graph_menu_item(external, "MOSFET", G_CALLBACK(srvgpio_add_menu), (gpointer) "mosfet");
   rr_gtk_graph_menu_item(external, "Buzzer", G_CALLBACK(srvgpio_add_menu), (gpointer) "buzzer");
   GtkWidget *routing = rr_gtk_graph_menu_category(menu, "Routing");
   rr_gtk_graph_menu_item(routing, "Trunk Pair", G_CALLBACK(audio_add_trunk), NULL);
   rr_gtk_graph_annotations_menu(menu, G_CALLBACK(server_annotation_menu_action), NULL);
   return menu;
}
static void audio_add_menu_done(GtkWidget *menu, gpointer user) {
   (void)user;
   gtk_widget_destroy(menu);
}
static void audio_add_button_clicked(GtkButton *button, gpointer user) {
   (void)user;
   if (!audio_loaded || !audio_editable || !audio_document)
      return;
   audio_add_at_cursor = FALSE;
   GtkWidget *menu = audio_add_menu_items();
   g_signal_connect(menu, "selection-done", G_CALLBACK(audio_add_menu_done), NULL);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(button), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}
static void audio_canvas_menu_zoom(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint pct = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-menu-action"));
   if (pct && GTK_IS_RANGE(audio_zoom_slider))
      gtk_range_set_value(GTK_RANGE(audio_zoom_slider), CLAMP((double)pct / 100., .10, 6.));
}
static void audio_canvas_menu_select(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint mode = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-menu-action"));
   server_audio_view_t view;
   server_audio_view_build(&view);
   /* Evaluate against the old selection, then apply once. */
   bool wanted[AUDIO_SELECTION_CAPACITY] = {false};
   for (guint i = 0; i < view.count && i < G_N_ELEMENTS(wanted); i++) {
      const rr_gtk_graph_node_t *n = &view.nodes[i];
      gboolean connected = FALSE;
      for (guint j = 0; j < view.edge_count; j++) {
         if (view.edges[j].from == i || view.edges[j].to == i) {
            connected = TRUE;
            break;
         }
      }
      rrui_patch_select_item_t item = {
         .visible = !n->hidden,
         .selected = audio_selected_nodes[i],
         .connected = connected,
         .inactive = n->stale || n->failed
      };
      wanted[i] = rrui_patch_select_match((rrui_patch_select_mode_t)mode, item);
   }
   memcpy(audio_selected_nodes, wanted, sizeof(wanted));
   server_audio_view_clear(&view);
   gtk_widget_queue_draw(audio_canvas);
}
static void audio_canvas_menu_page(GtkMenuItem *item, gpointer unused) {
   (void)item; (void)unused;
   audio_page_edit(NULL, NULL);
}
static void audio_canvas_view_menu(GtkWidget *menu) {
   rrui_gtk_patch_view_menu(menu, G_CALLBACK(audio_canvas_menu_zoom),
                            G_CALLBACK(audio_canvas_menu_select),
                            G_CALLBACK(audio_canvas_menu_page), NULL);
}
static void audio_add_canvas_menu(GdkEventButton *event) {
   audio_add_at_cursor = TRUE;
   audio_add_x = event ? event->x / MAX(.1, audio_zoom) : 120.;
   audio_add_y = event ? event->y / MAX(.1, audio_zoom) : 120.;
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *add = gtk_menu_item_new_with_label("Add");
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(add), audio_add_menu_items());
   gtk_widget_set_sensitive(add, audio_loaded && audio_editable && audio_document);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
   audio_canvas_view_menu(menu);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   audio_arrange_menu(menu);
   g_signal_connect(menu, "selection-done", G_CALLBACK(audio_add_menu_done), NULL);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}

static void audio_menu_talkback(GtkMenuItem *item, gpointer user) {
   (void)user;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1;
   if (!audio_loaded || !audio_editable || !audio_rigs || index >= audio_rigs->len) {
      return;
   }
   const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, index);
   rr_audio_route_rig_t *rig = audio_edit_override(view->id);
   if (!rig) {
      return;
   }
   /* This is a transport-worker fan-out setting, not an audio feedback
    * wire or permission to transmit. fwdsp itself still manages codecs. */
   rig->state.talkback_to_codec = !rig->state.talkback_to_codec;
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   if (audio_status) {
      audio_status_set( "Decoded talkback fan-out staged; APPLY to update fwdsp feed.");
   }
}
static void audio_menu_reset(GtkMenuItem *item, gpointer user) {
   (void)user;
   guint rig_index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1;
   guint slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "slot")) - 1;
   if (rig_index >= audio_rigs->len || slot >= SB_COUNT) {
      return;
   }
   const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
   rr_audio_route_rig_t *rig = audio_edit_override(view->id);
   if (!rig) {
      return;
   }
   rig->placed[slot] = false;
   audio_dirty = TRUE;
   audio_size_canvas();
}
static void audio_menu_item_data(GtkWidget *item, guint rig_index, guint slot) {
   g_object_set_data(G_OBJECT(item), "rig", GUINT_TO_POINTER(rig_index + 1));
   g_object_set_data(G_OBJECT(item), "slot", GUINT_TO_POINTER(slot + 1));
}
/* The PTT gate is a backend property. No synthetic source block or cable.
 * The server still requires an authorized PTT lease and safety interlocks. */
static void audio_menu_ptt_gate(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint rig_index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig")) - 1u;
   if (!audio_editable || !audio_loaded || !audio_rigs || rig_index >= audio_rigs->len)
      return;
   const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
   rr_audio_route_rig_t *rig = audio_edit_override(view->id);
   if (!rig)
      return;
   rr_audio_route_state_t before = rig->state;
   rig->state.ptt_control_enabled = !before.ptt_control_enabled;
   rr_audio_route_matrix_t matrix;
   if (!rr_audio_route_compile_matrix(&rig->state, &matrix)) {
      rig->state = before;
      audio_status_set("PTT gate change rejected by routing validation.");
      return;
   }
   audio_dirty = TRUE;
   gtk_widget_queue_draw(audio_canvas);
   audio_status_set("Rig PTT gate staged; APPLY to change the live server.");
}
/* Backend deletion is not a canvas decoration. The destination server owns
 * its registry, persistent configuration, media channels and revision. */
static void audio_delete_rig(guint index) {
   if (!audio_editable || !audio_loaded || audio_dirty || *audio_pending_kind ||
       !audio_rigs || index >= audio_rigs->len || !audio_document) {
      audio_status_set("Apply or discard staged changes before deleting a rig.");
      return;
   }
   const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, index);
   rr_audio_route_document_t *preview = g_memdup2(audio_document, sizeof(*preview));
   gboolean valid = preview &&
      rr_audio_route_document_remove_rig(preview, rig->id, rig->alias);
   g_free(preview);
   if (!valid) {
      audio_status_set("Cannot safely remove this rig and its dependent graph edges.");
      return;
   }
   char title[160], warning[512], confirmation[128];
   g_snprintf(title, sizeof(title), "Delete rig %s?", rig->alias);
   g_snprintf(warning, sizeof(warning),
      "Permanently remove rig %s, its backend, VFOs, modem blocks, "
      "RX/TX routes, room bindings and media channels. Shared sound devices "
      "and unrelated rig blocks will be preserved. This cannot be undone.",
      rig->alias);
   g_snprintf(confirmation, sizeof(confirmation), "DELETE %s", rig->alias);
   rrui_confirm_spec_t prompt = {
      .title = title,
      .summary = warning,
      .impact = "All active streams for this rig will be disconnected.",
      .target = audio_view_identity(),
      .required_role = "owner or superadmin",
      .confirmation = confirmation,
      .severity = RRUI_CONFIRM_PRIVILEGED
   };
   if (!rr_gtk_confirm_operation(NULL, &prompt)) {
      return;
   }
   char revision[40];
   g_snprintf(revision, sizeof(revision), "%" G_GINT64_FORMAT, audio_revision);
   if (routing_admin_command_event(audio_status, audio_profile, "rig-delete",
                                    revision, rig->id, NULL)) {
      audio_pending_start("delete");
      audio_status_set("Deleting rig on owning server; awaiting confirmation…");
   }
}
static void audio_menu_delete_rig(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint n = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rig"));
   if (n) {
      audio_delete_rig(n - 1u);
   }
}
static void audio_block_menu(GdkEventButton *event, guint rig_index, guint slot) {
   if (!audio_editable || !audio_loaded || !audio_rigs || rig_index >= audio_rigs->len || slot >= SB_COUNT) {
      return;
   }
   GtkWidget *menu = gtk_menu_new();
   GPtrArray *wire_choices = g_ptr_array_new();
   guint src = SB_COUNT;
   if (slot == SB_RX_HQ) {
      src = SB_CAPTURE;
   } else if (slot == SB_GAIN_CODEC || slot == SB_GAIN_SERIAL) {
      src = SB_RX_16;
   } else if (slot == SB_TX_16) {
      src = SB_NET_TX;
   } else if (slot == SB_TX_HQ) {
      src = SB_RX_HQ;
   } else if (slot == SB_PLAYBACK) {
      src = SB_TX_HQ;
   }
   if (src < SB_COUNT) {
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(rig->id);
      GtkWidget *item = gtk_menu_item_new_with_label(audio_link_on(&state, src, slot) ? "Disconnect live input" : "Connect live input");
      audio_menu_item_data(item, rig_index, slot);
      g_object_set_data(G_OBJECT(item), "src", GUINT_TO_POINTER(src + 1));
      g_object_set_data(G_OBJECT(item), "dst", GUINT_TO_POINTER(slot + 1));
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_toggle), NULL);
      g_ptr_array_add(wire_choices, item);
   }
   if (slot == SB_RIG) {
      const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(view->id);
      GtkWidget *gate = gtk_menu_item_new_with_label(state.ptt_control_enabled
         ? "Disable authorized PTT gate" : "Enable authorized PTT gate");
      audio_menu_item_data(gate, rig_index, slot);
      g_signal_connect(gate, "activate", G_CALLBACK(audio_menu_ptt_gate), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gate);
   }
   if (slot == SB_GAIN_CODEC) {
      const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(view->id);
      GtkWidget *item =
         gtk_menu_item_new_with_label(state.aux_to_transport ? "Disconnect modem PCM output → network mixer" : "Connect modem PCM output → network mixer");
      audio_menu_item_data(item, rig_index, slot);
      g_object_set_data(G_OBJECT(item), "src", GUINT_TO_POINTER(SB_SERIAL + 1));
      g_object_set_data(G_OBJECT(item), "dst", GUINT_TO_POINTER(SB_GAIN_CODEC + 1));
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_toggle), NULL);
      g_ptr_array_add(wire_choices, item);
   }
   if (slot == SB_TX_16) {
      const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(view->id);
      GtkWidget *item = gtk_menu_item_new_with_label(state.aux_to_playback ? "Disconnect modem PCM → HQ playback" : "Connect modem PCM → HQ playback");
      audio_menu_item_data(item, rig_index, slot);
      g_object_set_data(G_OBJECT(item), "src", GUINT_TO_POINTER(SB_SERIAL + 1));
      g_object_set_data(G_OBJECT(item), "dst", GUINT_TO_POINTER(SB_TX_16 + 1));
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_toggle), NULL);
      g_ptr_array_add(wire_choices, item);
   }
   if (slot == SB_GAIN_SERIAL) {
      const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(view->id);
      GtkWidget *item = gtk_menu_item_new_with_label(state.talkback_to_serial ? "Disconnect network TX PCM → modem" : "Connect network TX PCM → modem");
      audio_menu_item_data(item, rig_index, slot);
      g_object_set_data(G_OBJECT(item), "src", GUINT_TO_POINTER(SB_NET_TX + 1));
      g_object_set_data(G_OBJECT(item), "dst", GUINT_TO_POINTER(SB_GAIN_SERIAL + 1));
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_toggle), NULL);
      g_ptr_array_add(wire_choices, item);
   }
   if (slot == SB_NET_TX) {
      const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, rig_index);
      rr_audio_route_state_t state = audio_rig_state(view->id);
      GtkWidget *item = gtk_menu_item_new_with_label(state.talkback_to_codec ? "Stop relaying decoded talker audio to network listeners"
                                                                             : "Relay decoded talker audio to network listeners");
      audio_menu_item_data(item, rig_index, slot);
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_talkback), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   if (slot == SB_RIG) {
      GtkWidget *backend = gtk_menu_item_new_with_label("Configure backend");
      audio_menu_item_data(backend, rig_index, slot);
      g_signal_connect(backend, "activate", G_CALLBACK(audio_menu_backend), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), backend);
      const rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, rig_index);
      GtkWidget *toggle = gtk_menu_item_new_with_label(rig->backend_enabled ? "Disable rig" : "Enable rig");
      audio_menu_item_data(toggle, rig_index, slot);
      g_signal_connect(toggle, "activate", G_CALLBACK(audio_menu_rig_enabled), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), toggle);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      GtkWidget *remove = gtk_menu_item_new_with_label("Delete Rig…");
      audio_menu_item_data(remove, rig_index, slot);
      g_signal_connect(remove, "activate", G_CALLBACK(audio_menu_delete_rig), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
      /* Physical mic/speaker selection lives exclusively in Sound Card
       * blocks. The rig backend owns only CAT/PTT/control ports. */
   }

   if (slot == SB_GAIN_CODEC || slot == SB_GAIN_SERIAL) {
      GtkWidget *item = gtk_menu_item_new_with_label("Set gain");
      audio_menu_item_data(item, rig_index, slot);
      g_signal_connect(item, "activate", G_CALLBACK(audio_menu_gain), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   GtkWidget *reset = gtk_menu_item_new_with_label("Reset block position");
   audio_menu_item_data(reset, rig_index, slot);
   g_signal_connect(reset, "activate", G_CALLBACK(audio_menu_reset), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), reset);
   server_audio_view_t graph;
   server_audio_view_build(&graph);
   guint node = rig_index * SB_COUNT + slot;
   if (node < graph.count) {
      audio_page_menu_append(menu, graph.ids[node]);
   }
   server_audio_view_clear(&graph);
   audio_wire_choices_append(audio_append_wire_actions(menu, rig_index * SB_COUNT + slot), wire_choices);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}
static void audio_modem_menu_toggle(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem")) - 1;
   guint destination = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "destination")) - 1;
   if (!audio_modems || index >= audio_modems->len) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, index);
   bool network = false, playback = false;
   rr_audio_route_document_modem_state(audio_document, worker->rig_uuid, worker->name, &network, &playback);
   gboolean current = destination == SB_GAIN_CODEC ? network : playback;
   audio_modem_link_edit(index, destination, !current);
}
static void audio_modem_menu_inherit(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem")) - 1;
   if (!audio_editable || !audio_document || !audio_modems || index >= audio_modems->len) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, index);
   for (unsigned i = 0; i < audio_document->modem_count; i++) {
      rr_audio_route_modem_t *entry = &audio_document->modems[i];
      if (!strcmp(entry->rig_uuid, worker->rig_uuid) && !strcmp(entry->name, worker->name)) {
         if (entry->placed) {
            /* Reset PCM links without discarding a saved block position. */
            entry->inherit_routing = true;
            entry->hq_input = true;
         } else {
            const unsigned remaining = audio_document->modem_count - i - 1;
            if (remaining) {
               memmove(&audio_document->modems[i], &audio_document->modems[i + 1], remaining * sizeof(audio_document->modems[0]));
            }
            audio_document->modem_count--;
            memset(&audio_document->modems[audio_document->modem_count], 0, sizeof(audio_document->modems[0]));
         }
         audio_dirty = TRUE;
         gtk_widget_queue_draw(audio_canvas);
         audio_status_set( "Rig PCM defaults restored for this worker; Apply to commit.");
         return;
      }
   }
}
static void audio_modem_menu_reset(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem")) - 1;
   if (!audio_editable || !audio_document || !audio_modems || index >= audio_modems->len) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, index);
   rr_audio_route_modem_t *entry = rr_audio_route_document_modem(audio_document, worker->rig_uuid, worker->name, false);
   if (!entry || !entry->placed) {
      return;
   }
   if (entry->inherit_routing) {
      /* No explicit cables remain: discard the layout-only record. */
      const unsigned i = (unsigned)(entry - audio_document->modems);
      const unsigned remaining = audio_document->modem_count - i - 1;
      if (remaining) {
         memmove(&audio_document->modems[i], &audio_document->modems[i + 1], remaining * sizeof(audio_document->modems[0]));
      }
      audio_document->modem_count--;
      memset(&audio_document->modems[audio_document->modem_count], 0, sizeof(audio_document->modems[0]));
   } else {
      entry->placed = false;
   }
   audio_dirty = TRUE;
   audio_size_canvas();
}
static void audio_modem_block_menu(GdkEventButton *event, guint index) {
   if (!audio_editable || !audio_modems || index >= audio_modems->len) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, index);
   bool network = false, playback = false;
   rr_audio_route_document_modem_state(audio_document, worker->rig_uuid, worker->name, &network, &playback);
   if (g_str_has_prefix(worker->name, "rrs.")) {
      network = playback = false;
      for (unsigned i = 0; i < audio_document->modem_count; i++) {
         const rr_audio_route_modem_t *m = &audio_document->modems[i];
         if (!strcmp(m->name, worker->name) && !strcmp(m->rig_uuid, worker->rig_uuid) && !m->inherit_routing) {
            network = m->network;
            playback = m->playback;
            break;
         }
      }
   }
   GtkWidget *menu = gtk_menu_new();
   GPtrArray *wire_choices = g_ptr_array_new();
   const guint destinations[] = {SB_GAIN_CODEC, SB_TX_16};
   for (guint i = 0; i < G_N_ELEMENTS(destinations); i++) {
      const gboolean active = i == 0 ? network : playback;
      const char *label = i == 0 ? (active ? "Disconnect PCM OUT → network mixer" : "Connect PCM OUT → network mixer")
                                 : (active ? "Disconnect PCM OUT → HQ playback" : "Connect PCM OUT → HQ playback");
      GtkWidget *item = gtk_menu_item_new_with_label(label);
      g_object_set_data(G_OBJECT(item), "modem", GUINT_TO_POINTER(index + 1));
      g_object_set_data(G_OBJECT(item), "destination", GUINT_TO_POINTER(destinations[i] + 1));
      gtk_widget_set_sensitive(item, worker->is_sdr || (worker->online && worker->pcm_output));
      g_signal_connect(item, "activate", G_CALLBACK(audio_modem_menu_toggle), NULL);
      g_ptr_array_add(wire_choices, item);
   }
   if (!g_str_has_prefix(worker->name, "rrs.")) {
      GtkWidget *inherit = gtk_menu_item_new_with_label("Inherit this rig's PCM routing");
      g_object_set_data(G_OBJECT(inherit), "modem", GUINT_TO_POINTER(index + 1));
      g_signal_connect(inherit, "activate", G_CALLBACK(audio_modem_menu_inherit), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), inherit);
   }
   GtkWidget *reset = gtk_menu_item_new_with_label("Reset block position");
   g_object_set_data(G_OBJECT(reset), "modem", GUINT_TO_POINTER(index + 1));
   g_signal_connect(reset, "activate", G_CALLBACK(audio_modem_menu_reset), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), reset);
   server_audio_view_t view;
   server_audio_view_build(&view);
   guint node = audio_rigs->len * SB_COUNT + index;
   if (node < view.count) {
      audio_page_menu_append(menu, view.ids[node]);
   }
   server_audio_view_clear(&view);
   audio_wire_choices_append(audio_append_wire_actions(menu, audio_rigs->len * SB_COUNT + index), wire_choices);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}
/* Pick the same cubic as gtk.graph draws, in unzoomed canvas units.
 * Sampling short segments handles backward cables and user-selected sag.
 * Pin/endcap hits are deliberately left to ordinary block interaction. */
static const rr_gtk_graph_port_t *audio_wire_port(const rr_gtk_graph_node_t *node, gboolean output, unsigned ordinal) {
   if (!node || !node->ports) {
      return NULL;
   }
   unsigned seen = 0;
   const rr_gtk_graph_port_t *first = NULL;
   for (guint i = 0; i < node->port_count; i++) {
      const rr_gtk_graph_port_t *port = &node->ports[i];
      if (port->output != output || port->signal != RR_GTK_GRAPH_SIGNAL_AUDIO) {
         continue;
      }
      if (!first) {
         first = port;
      }
      if (seen++ == ordinal) {
         return port;
      }
   }
   return first;
}
static gint audio_wire_hit_mode(const server_audio_view_t *v, double x, double y, gboolean inspect_all) {
   if (!v) {
      return -1;
   }
   double nearest = 10. * 10.;
   gint result = -1;
   for (guint i = 0; i < v->edge_count; i++) {
      const rr_gtk_graph_edge_t *edge = &v->edges[i];
      if (edge->from >= v->count || edge->to >= v->count) {
         continue;
      }
      const rr_gtk_graph_node_t *from = &v->nodes[edge->from];
      const rr_gtk_graph_node_t *to = &v->nodes[edge->to];
      if (from->hidden || to->hidden || edge->trunk_pair || (!inspect_all && edge->kind != RR_GTK_GRAPH_NORMAL)) {
         continue;
      }
      const rr_gtk_graph_port_t *out = NULL, *in = NULL;
      if (edge->exact_ports) {
         if (edge->from_port >= from->port_count || edge->to_port >= to->port_count) {
            continue;
         }
         out = &from->ports[edge->from_port];
         in = &to->ports[edge->to_port];
         if (!out->output || in->output) {
            continue;
         }
      } else {
         out = audio_wire_port(from, TRUE, edge->src_pin == RR_GTK_GRAPH_PIN_RIGHT ? 1u : 0u);
         in = audio_wire_port(to, FALSE, edge->dst_pin == RR_GTK_GRAPH_PIN_RIGHT ? 1u : 0u);
      }
      const double x0 = from->x + (out ? out->x : RR_GTK_GRAPH_NODE_W);
      const double y0 = from->y + (out ? out->y : 56.);
      const double x1 = to->x + (in ? in->x - 8. : -9.);
      const double y1 = to->y + (in ? in->y : 56.);
      double px = x0, py = y0;
      for (unsigned step = 1; step <= 64; step++) {
         double nx, ny;
         rr_patchbay_wire_point(x0, y0, x1, y1, rr_gtk_graph_wire_sag(), (double)step / 64., &nx, &ny);
         double dx = nx - px, dy = ny - py;
         double denom = dx * dx + dy * dy;
         double t = denom > 0. ? CLAMP(((x - px) * dx + (y - py) * dy) / denom, 0., 1.) : 0.;
         double dist = (x - px - t * dx) * (x - px - t * dx) + (y - py - t * dy) * (y - py - t * dy);
         if (dist < nearest) {
            nearest = dist;
            result = (gint)i;
         }
         px = nx;
         py = ny;
      }
   }
   return result;
}
static gint audio_wire_hit(const server_audio_view_t *v, double x, double y) {
   return audio_wire_hit_mode(v,x,y,FALSE);
}
static gboolean audio_wire_disconnect(const server_audio_view_t *v, guint index) {
   if (!v || index >= v->edge_count || !audio_editable) {
      return FALSE;
   }
   const rr_gtk_graph_edge_t *edge = &v->edges[index];
   const guint gpio_base=audio_trunk_base()+(audio_document?audio_document->trunk_count*2u:0u);
   if (edge->exact_ports && edge->from>=gpio_base && edge->to>=gpio_base)
      return srvgpio_link_edit(edge->from,edge->from_port,edge->to,edge->to_port,FALSE);
   if (!audio_rigs) return FALSE;
   if (edge->exact_ports && audio_rig_control_link_edit(edge->from, edge->from_port, edge->to, edge->to_port, FALSE)) {
      return TRUE;
   }
   if (edge->exact_ports && audio_sdr_control_link_edit(edge->from, edge->from_port, edge->to, edge->to_port, FALSE)) {
      return TRUE;
   }
   if (audio_sdr_edge_edit(edge->from, edge->to, FALSE)) {
      return TRUE;
   }
   const guint fixed = audio_rigs->len * SB_COUNT;
   const guint capture_base = audio_capture_base();
   if (edge->exact_ports && audio_document && edge->from >= capture_base && edge->from < capture_base + audio_document->capture_count && edge->to < fixed &&
       edge->to % SB_COUNT == SB_RX_HQ && (edge->to_port == 0 || edge->to_port == 2)) {
      const guint ci = edge->from - capture_base;
      const guint offset = audio_card_speaker_channels(ci);
      if (edge->from_port < offset) {
         return FALSE;
      }
      return audio_physical_capture_link(ci, edge->from_port - offset, edge->to / SB_COUNT, edge->to_port == 2, FALSE);
   }
   const guint modem_count = audio_modems ? audio_modems->len : 0;
   const guint sink_base = fixed + modem_count;
   if (edge->exact_ports && edge->from < fixed && edge->to >= capture_base && audio_document && edge->to < capture_base + audio_document->capture_count) {
      const guint src = edge->from % SB_COUNT;
      const guint ci = edge->to - capture_base;
      const guint ref = audio_document->captures[ci].sink_ref;
      if (src != SB_TX_HQ || edge->from_port < 1 || !ref || edge->to_port >= audio_card_speaker_channels(ci)) {
         return FALSE;
      }
      return audio_physical_sink_link(edge->from / SB_COUNT, edge->from_port - 1, ref - 1, edge->to_port, FALSE);
   }
   if (edge->from >= fixed && edge->from < sink_base && edge->to < fixed) {
      return audio_modem_link_edit(edge->from - fixed, edge->to % SB_COUNT, FALSE);
   }
   if (edge->from < fixed && edge->to >= fixed && edge->to < sink_base && edge->from % SB_COUNT == SB_RX_HQ && edge->to_port == 2) {
      return audio_modem_hq_link_edit(edge->to - fixed, FALSE);
   }
   if (edge->from < fixed && edge->to >= fixed && edge->to < sink_base && edge->from % SB_COUNT == SB_GAIN_SERIAL) {
      guint owner = 0;
      double mx, my;
      if (audio_modem_position(edge->to - fixed, &mx, &my, &owner) && owner == edge->from / SB_COUNT &&
          !((rr_server_audio_modem_view_t *)g_ptr_array_index(audio_modems, edge->to - fixed))->is_sdr) {
         return audio_link_edit(owner, SB_GAIN_SERIAL, SB_SERIAL, FALSE);
      }
   }
   if (edge->from < fixed && edge->to < fixed && edge->from / SB_COUNT == edge->to / SB_COUNT) {
      return audio_link_edit(edge->from / SB_COUNT, edge->from % SB_COUNT, edge->to % SB_COUNT, FALSE);
   }
   return FALSE;
}
/* Server routing keeps an editable draft. A right-click wire operation
 * must go through its existing permission-checked document editor, never
 * through client PCM requests. Capture names, not graph-array addresses. */
static GPtrArray *audio_wire_menu_roots(guint node) {
   server_audio_view_t view;
   server_audio_view_build(&view);
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
   gboolean group = node < view.count && node < G_N_ELEMENTS(audio_selected_nodes) && audio_selected_nodes[node];
   if (group) {
      for (guint i = 0; i < view.count && i < G_N_ELEMENTS(audio_selected_nodes); i++) {
         if (audio_selected_nodes[i] && view.ids[i]) {
            g_ptr_array_add(ids, g_strdup(view.ids[i]));
         }
      }
   } else if (node < view.count && view.ids[node]) {
      g_ptr_array_add(ids, g_strdup(view.ids[node]));
   }
   server_audio_view_clear(&view);
   return ids;
}
static guint audio_wire_menu_count(GPtrArray *roots, server_audio_view_t *view, gboolean *can_disconnect) {
   guint count = 0;
   GHashTable *set = g_hash_table_new(g_str_hash, g_str_equal);
   for (guint j = 0; j < roots->len; j++) {
      g_hash_table_add(set, g_ptr_array_index(roots, j));
   }
   for (guint i = 0; i < view->edge_count; i++) {
      const rr_gtk_graph_edge_t *e = &view->edges[i];
      if (e->trunk_pair || e->from >= view->count || e->to >= view->count) {
         continue;
      }
      if (g_hash_table_contains(set, view->ids[e->from]) || g_hash_table_contains(set, view->ids[e->to])) {
         count++;
      }
   }
   g_hash_table_destroy(set);
   if (can_disconnect) {
      *can_disconnect = audio_editable && count > 0;
   }
   return count;
}
static void audio_wire_menu_highlight(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "rr-server-wire-ids");
   if (!ids) {
      return;
   }
   if (!server_wire_highlights) {
      server_wire_highlights = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   gboolean active = gtk_check_menu_item_get_active(item);
   for (guint i = 0; i < ids->len; i++) {
      const char *id = g_ptr_array_index(ids, i);
      if (active) {
         g_hash_table_add(server_wire_highlights, g_strdup(id));
      } else {
         g_hash_table_remove(server_wire_highlights, id);
      }
   }
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void audio_wire_menu_disconnect_all(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   if (!audio_editable || !audio_loaded || !audio_document) {
      return;
   }
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "rr-server-wire-ids");
   if (!ids || !ids->len) {
      return;
   }
   server_audio_view_t graph;
   server_audio_view_build(&graph);
   gboolean can_disconnect = FALSE;
   guint count = audio_wire_menu_count(ids, &graph, &can_disconnect);
   if (!can_disconnect) {
      server_audio_view_clear(&graph);
      return;
   }
   GtkWidget *top = audio_canvas ? gtk_widget_get_toplevel(audio_canvas) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Disconnect %u server routing wire%s?", count, count == 1 ? "" : "s");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "Only editable links will be disconnected in the current draft. "
                                                                        "Fixed internal links remain unchanged. Use APPLY to commit.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Disconnect", GTK_RESPONSE_ACCEPT, NULL);
   gint response = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   if (response != GTK_RESPONSE_ACCEPT) {
      server_audio_view_clear(&graph);
      return;
   }
   GHashTable *set = g_hash_table_new(g_str_hash, g_str_equal);
   for (guint j = 0; j < ids->len; j++) {
      g_hash_table_add(set, g_ptr_array_index(ids, j));
   }
   guint removed = 0;
   /* A reverse walk avoids skipping draft edges removed from contiguous
    * arrays; the immutable view still identifies their original endpoints. */
   for (gint i = (gint)graph.edge_count - 1; i >= 0; i--) {
      const rr_gtk_graph_edge_t *e = &graph.edges[i];
      if (e->from >= graph.count || e->to >= graph.count) {
         continue;
      }
      if (!g_hash_table_contains(set, graph.ids[e->from]) && !g_hash_table_contains(set, graph.ids[e->to])) {
         continue;
      }
      if (audio_wire_disconnect(&graph, (guint)i)) {
         removed++;
      }
   }
   g_hash_table_unref(set);
   server_audio_view_clear(&graph);
   if (audio_status) {
      char *status_text = g_strdup_printf("%u of %u selected server wires disconnected in draft. "
                                          "APPLY to commit.",
                                          removed, count);
      audio_status_set( status_text);
      g_free(status_text);
   }
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
/* Layout-only edits of the draft; the server graph is not changed until Apply. */
static void audio_arrange_set_position(guint n, double x, double y) {
   if (!audio_document || !audio_rigs) return;
   const guint rigs=audio_rigs->len * SB_COUNT;
   const guint modems=audio_modems ? audio_modems->len : 0;
   const guint sink_base=rigs+modems;
   x=MAX(0.,x); y=MAX(0.,y);
   if (n<rigs) {
      const rr_server_audio_rig_view_t *view=g_ptr_array_index(audio_rigs,n/SB_COUNT);
      rr_audio_route_rig_t *rig=audio_edit_override(view->id);
      if (!rig) return;
      const guint slot=n%SB_COUNT;
      rig->x[slot]=x; rig->y[slot]=y; rig->placed[slot]=true;
   } else if (n<sink_base) {
      const rr_server_audio_modem_view_t *worker=g_ptr_array_index(audio_modems,n-rigs);
      if (worker->is_sdr) {
         rr_audio_route_sdr_t *slice=rr_audio_route_document_sdr(audio_document,worker->name,true);
         if (!slice) return;
         slice->x[0]=x; slice->y[0]=y; slice->placed[0]=true;
      } else {
         const gboolean existed=rr_audio_route_document_modem(audio_document,worker->rig_uuid,worker->name,false)!=NULL;
         rr_audio_route_modem_t *modem=rr_audio_route_document_modem(audio_document,worker->rig_uuid,worker->name,true);
         if (!modem) return;
         if (!existed) modem->inherit_routing=true;
         modem->x=x; modem->y=y; modem->placed=true;
      }
   } else if (srvgpio_blocks && n>=audio_trunk_base()+audio_document->trunk_count*2u &&
              n<audio_trunk_base()+audio_document->trunk_count*2u+srvgpio_blocks->len) {
      srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,
                     n-(audio_trunk_base()+audio_document->trunk_count*2u));
      b->x=x;b->y=y;b->moved=TRUE;
      return;
   } else if (n>=audio_trunk_base()) {
      const guint relative=n-audio_trunk_base(), ti=relative/2, side=relative%2;
      if (ti>=audio_document->trunk_count) return;
      audio_document->trunks[ti].x[side]=x;
      audio_document->trunks[ti].y[side]=y;
   } else if (n>=audio_capture_base() && n<audio_capture_base()+audio_document->capture_count) {
      rr_audio_route_capture_node_t *card=&audio_document->captures[n-audio_capture_base()];
      card->x=x; card->y=y;
      if (card->sink_ref && card->sink_ref<=audio_document->sink_count) {
         rr_audio_route_sink_node_t *sink=&audio_document->sinks[card->sink_ref-1];
         sink->x=x; sink->y=y;
      }
   } else {
      guint modem_index=0,part=0;
      if (!audio_sdr_node(n,&modem_index,&part)) return;
      const rr_server_audio_modem_view_t *worker=g_ptr_array_index(audio_modems,modem_index);
      rr_audio_route_sdr_t *slice=rr_audio_route_document_sdr(audio_document,worker->name,true);
      if (!slice) return;
      slice->x[part]=x; slice->y[part]=y; slice->placed[part]=true;
   }
   audio_dirty=TRUE;
}
static void audio_arrange_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   if (!audio_editable || !audio_document) return;
   server_audio_view_t view;
   server_audio_view_build(&view);
   const guint count=MIN(view.count,G_N_ELEMENTS(audio_selected_nodes));
   guint *indices=g_new(guint,count);
   rrui_patch_arrange_box_t *boxes=g_new(rrui_patch_arrange_box_t,count);
   guint n=0;
   for (guint i=0;i<count;++i) {
      if (!audio_selected_nodes[i] || view.nodes[i].hidden) continue;
      indices[n]=i;
      boxes[n++]=(rrui_patch_arrange_box_t){view.nodes[i].x,view.nodes[i].y,
                                             RR_GTK_GRAPH_NODE_W,rr_gtk_graph_node_height(&view.nodes[i])};
   }
   if (n>=2 && rrui_patch_arrange(boxes,n,
      (rrui_patch_arrange_action_t)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item),"rr-arrange-action")),20.)) {
      for (guint i=0;i<n;++i) audio_arrange_set_position(indices[i],boxes[i].x,boxes[i].y);
      audio_size_canvas();
      gtk_widget_queue_draw(audio_canvas);
   }
   g_free(indices); g_free(boxes);
   server_audio_view_clear(&view);
}
static void audio_arrange_menu(GtkWidget *menu) {
   if (!audio_editable) return;
   guint count = 0;
   for (guint i = 0; i < G_N_ELEMENTS(audio_selected_nodes); i++)
      if (audio_selected_nodes[i]) count++;
   if (count < 2) return;
   rrui_gtk_patch_arrange_menu(menu,G_CALLBACK(audio_arrange_action),NULL);
}
static GtkWidget *audio_append_wire_actions(GtkWidget *menu, guint node) {
   audio_arrange_menu(menu);
   GPtrArray *ids = audio_wire_menu_roots(node);
   server_audio_view_t view;
   server_audio_view_build(&view);
   gboolean can_disconnect = FALSE;
   guint links = audio_wire_menu_count(ids, &view, &can_disconnect);
   server_audio_view_clear(&view);
   gboolean highlighted = ids->len > 0 && server_wire_highlights;
   for (guint i = 0; highlighted && i < ids->len; i++) {
      if (!g_hash_table_contains(server_wire_highlights,
                                 g_ptr_array_index(ids,i))) highlighted = FALSE;
   }
   rrui_patch_menu_state_t policy = {
      .selected_blocks=ids->len, .adjacent_links=links,
      .editable=audio_editable, .autorouter_available=FALSE,
      .all_clonable=FALSE
   };
   rrui_gtk_patch_wire_items_t ui = rrui_gtk_patch_wires_menu(
      menu,policy,can_disconnect,highlighted,
      G_CALLBACK(audio_wire_menu_disconnect_all),
      G_CALLBACK(audio_wire_menu_highlight),NULL,NULL);
   g_object_set_data_full(G_OBJECT(ui.disconnect),"rr-server-wire-ids",
       g_ptr_array_ref(ids),(GDestroyNotify)g_ptr_array_unref);
   g_object_set_data_full(G_OBJECT(ui.highlight),"rr-server-wire-ids",
       g_ptr_array_ref(ids),(GDestroyNotify)g_ptr_array_unref);
   gtk_widget_set_tooltip_text(ui.duplicate,
      "Server-owned hardware, SDR and transport nodes cannot be duplicated "
      "without a server-side instance factory.");
   g_ptr_array_unref(ids);
   return gtk_widget_get_parent(ui.disconnect); /* Shared Wires submenu. */
}
/* Append specialist Connect/Disconnect items into the same shared Wires
 * submenu as Disconnect All and Highlight, preserving their callbacks. */
static void audio_wire_choices_append(GtkWidget *wires, GPtrArray *choices) {
   for (guint i = 0; choices && i < choices->len; i++) {
      GtkWidget *item = g_ptr_array_index(choices, i);
      if (GTK_IS_MENU_SHELL(wires))
         gtk_menu_shell_append(GTK_MENU_SHELL(wires), item);
      else
         gtk_widget_destroy(item);
   }
   if (choices) g_ptr_array_unref(choices);
}
static void audio_marquee_update(void) {
   if (!audio_marquee_active || !audio_rigs) {
      return;
   }
   server_audio_view_t view;
   server_audio_view_build(&view);
   const guint fixed = MIN(view.count, G_N_ELEMENTS(audio_selected_nodes));
   for (guint i = 0; i < fixed && i < view.count; i++) {
      const rr_gtk_graph_node_t *node = &view.nodes[i];
      const gboolean inside = !node->hidden &&
         rrui_patch_marquee_contains(audio_marquee_x0,audio_marquee_y0,
              audio_marquee_x1,audio_marquee_y1,node->x,node->y,
              RR_GTK_GRAPH_NODE_W,RR_GTK_GRAPH_NODE_H);
      audio_selected_nodes[i] = (audio_marquee_additive && audio_marquee_base[i]) || inside;
   }
   server_audio_view_clear(&view);
   gtk_widget_queue_draw(audio_canvas);
}
static void audio_marquee_end(void) {
   audio_marquee_active = FALSE;
   gtk_widget_queue_draw(audio_canvas);
}
/* The ordinary digit-stepping GTK VFO may target a remote slice without
 * changing the current rig VFO, client room, or any other SDR channel. */
typedef struct {
   char name[64], profile[128];
   guint32 center_hz, tune_hz;
   char mode[8];
   GtkWidget *frequency, *mode_combo;
} rr_server_sdr_vfo_t;
static bool audio_sdr_vfo_tune(unsigned long frequency, void *userdata) {
   rr_server_sdr_vfo_t *vfo = userdata;
   if (!vfo || !vfo->center_hz || frequency > UINT32_MAX) {
      return FALSE;
   }
   const gint64 offset = (gint64)frequency - (gint64)vfo->center_hz;
   if (frequency < 1000000UL || offset < -1000000 || offset > 1000000) {
      if (audio_status) {
         audio_status_set( "SDR frequency must remain within hardware center ±1 MHz.");
      }
      return FALSE;
   }
   const char *mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(vfo->mode_combo));
   if (!mode || (strcmp(mode, "AM") && strcmp(mode, "NFM"))) {
      return FALSE;
   }
   GKeyFile *file = g_key_file_new();
   g_key_file_set_string(file, "sdr", "name", vfo->name);
   gchar *number = g_strdup_printf("%lu", frequency);
   g_key_file_set_string(file, "sdr", "frequency", number);
   g_key_file_set_string(file, "sdr", "mode", mode);
   g_free(number);
   gchar *data = g_key_file_to_data(file, NULL, NULL);
   gboolean sent = data && routing_admin_command_event(audio_status, vfo->profile, "sdr-tune", data, NULL, NULL);
   g_free(data);
   g_key_file_unref(file);
   if (sent) {
      vfo->tune_hz = (guint32)frequency;
      g_strlcpy(vfo->mode, mode, sizeof(vfo->mode));
   }
   return sent;
}
static void audio_sdr_vfo_mode_changed(GtkComboBox *combo, gpointer userdata) {
   (void)combo;
   rr_server_sdr_vfo_t *vfo = userdata;
   if (vfo && vfo->frequency) {
      (void)audio_sdr_vfo_tune(gtk_freq_entry_get_frequency(GTK_FREQ_ENTRY(vfo->frequency)), vfo);
   }
}
static void audio_sdr_vfo_dialog(guint index) {
   if (!audio_modems || index >= audio_modems->len || !audio_editable || !*audio_profile) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, index);
   if (!worker->is_sdr || !worker->center_hz) {
      return;
   }
   rr_server_sdr_vfo_t *vfo = g_new0(rr_server_sdr_vfo_t, 1);
   g_strlcpy(vfo->name, worker->name, sizeof(vfo->name));
   g_strlcpy(vfo->profile, audio_profile, sizeof(vfo->profile));
   g_strlcpy(vfo->mode, worker->mode, sizeof(vfo->mode));
   vfo->center_hz = worker->center_hz;
   vfo->tune_hz = worker->tune_hz;
   gchar *title = g_strdup_printf("VFO — %s", worker->name);
   GtkWidget *dialog = gtk_dialog_new_with_buttons(title, NULL, GTK_DIALOG_MODAL, "_Close", GTK_RESPONSE_CLOSE, NULL);
   g_free(title);
   GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *label = gtk_label_new("RX-only slice VFO · independent frequency and mode");
   gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 4);
   vfo->frequency = gtk_freq_entry_new(10);
   gtk_freq_entry_set_frequency(GTK_FREQ_ENTRY(vfo->frequency), worker->tune_hz);
   gtk_freq_entry_set_tune_callback(GTK_FREQ_ENTRY(vfo->frequency), audio_sdr_vfo_tune, vfo);
   gtk_box_pack_start(GTK_BOX(content), vfo->frequency, FALSE, FALSE, 4);
   vfo->mode_combo = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(vfo->mode_combo), "AM", "AM");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(vfo->mode_combo), "NFM", "NFM");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(vfo->mode_combo), !strcmp(worker->mode, "NFM") ? "NFM" : "AM");
   gtk_box_pack_start(GTK_BOX(content), vfo->mode_combo, FALSE, FALSE, 4);
   gchar *range =
      g_strdup_printf("Valid frequency: %u–%u Hz (hardware center %u Hz)", worker->center_hz - 1000000u, worker->center_hz + 1000000u, worker->center_hz);
   GtkWidget *hint = gtk_label_new(range);
   g_free(range);
   gtk_box_pack_start(GTK_BOX(content), hint, FALSE, FALSE, 4);
   g_signal_connect(vfo->mode_combo, "changed", G_CALLBACK(audio_sdr_vfo_mode_changed), vfo);
   gtk_widget_show_all(dialog);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   g_free(vfo);
}
/* Right-click actions edit the same revisioned SDR cable state as
 * dragging, never a UI-only copy of the graph. */
static gboolean audio_sdr_from_node(guint node, guint *modem_index, guint *part) {
   const guint fixed = (audio_rigs ? audio_rigs->len : 0) * SB_COUNT;
   const guint count = audio_modems ? audio_modems->len : 0;
   if (node >= fixed && node < fixed + count) {
      const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, node - fixed);
      if (worker->is_sdr) {
         if (modem_index) {
            *modem_index = node - fixed;
         }
         if (part) {
            *part = 0;
         }
         return TRUE;
      }
   }
   return audio_sdr_node(node, modem_index, part);
}
static void audio_sdr_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint node = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "sdr-node"));
   guint operation = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "sdr-action"));
   guint modem_index = 0, part = 0;
   if (!audio_editable || !audio_document || !audio_sdr_from_node(node, &modem_index, &part)) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   rr_audio_route_sdr_t *slice = rr_audio_route_document_sdr(audio_document, worker->name, true);
   if (!slice) {
      return;
   }
   if (operation == 0) {
      slice->placed[part] = false;
   } else if (operation >= 1 && operation <= 3) {
      const guint edge = operation - 1;
      slice->edges[edge] = !slice->edges[edge];
   } else {
      return;
   }
   audio_dirty = TRUE;
   audio_size_canvas();
}
static void audio_sdr_vfo_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   audio_sdr_vfo_dialog(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "sdr-modem")));
}
static void audio_sdr_block_menu(GdkEventButton *event, guint node) {
   guint modem_index = 0, part = 0;
   if (!audio_editable || !audio_sdr_from_node(node, &modem_index, &part)) {
      return;
   }
   const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
   GtkWidget *menu = gtk_menu_new();
   GPtrArray *wire_choices = g_ptr_array_new();
   GtkWidget *tune = gtk_menu_item_new_with_label("Tune VFO");
   g_object_set_data(G_OBJECT(tune), "sdr-modem", GUINT_TO_POINTER(modem_index));
   g_signal_connect(tune, "activate", G_CALLBACK(audio_sdr_vfo_menu_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), tune);
   GtkWidget *reset = gtk_menu_item_new_with_label("Reset block position");
   g_object_set_data(G_OBJECT(reset), "sdr-node", GUINT_TO_POINTER(node));
   g_object_set_data(G_OBJECT(reset), "sdr-action", GUINT_TO_POINTER(0));
   g_signal_connect(reset, "activate", G_CALLBACK(audio_sdr_menu_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), reset);
   static const char *const cable_names[] = {"Slice → RX mixer", "RX mixer → codec", "Codec → RX transport"};
   for (guint edge = 0; edge < 3; edge++) {
      gboolean connected = rr_audio_route_document_sdr_edge(audio_document, worker->name, edge);
      gchar *label = g_strdup_printf("%s %s", connected ? "Disconnect" : "Connect", cable_names[edge]);
      GtkWidget *option = gtk_menu_item_new_with_label(label);
      g_free(label);
      g_object_set_data(G_OBJECT(option), "sdr-node", GUINT_TO_POINTER(node));
      g_object_set_data(G_OBJECT(option), "sdr-action", GUINT_TO_POINTER(edge + 1));
      g_signal_connect(option, "activate", G_CALLBACK(audio_sdr_menu_action), NULL);
      g_ptr_array_add(wire_choices, option);
   }
   server_audio_view_t view;
   server_audio_view_build(&view);
   if (node < view.count) {
      audio_page_menu_append(menu, view.ids[node]);
   }
   server_audio_view_clear(&view);
   audio_wire_choices_append(audio_append_wire_actions(menu, node), wire_choices);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}
/* Both patchbays use the same saved obstacle policy. Read at the
 * beginning of each gesture so changes in Routing take effect here too. */
static void audio_obstacle_settings_load(void) {
   char *mode = rrclient_database_setting_get("ui.patchbay.panning.obstacle-mode");
   audio_obstacle_mode = !mode || !strcmp(mode, "hybrid") ? 2 : !strcmp(mode, "glide") ? 0 : 1;
   g_free(mode);
   char *value = rrclient_database_setting_get("ui.patchbay.panning.push-threshold");
   audio_push_threshold = 28.;
   if (value) {
      char *end = NULL;
      double number = g_ascii_strtod(value, &end);
      if (end != value && !*end && isfinite(number)) {
         audio_push_threshold = CLAMP(number, 8., 96.);
      }
   }
   g_free(value);
}
static guint audio_trunk_base(void) {
   return audio_capture_base() + (audio_document ? audio_document->capture_count : 0);
}
/* Resolve a staged physical route from two REAL terminal endpoints.
 * Trunks call this once both sides are bound; it never synthesizes PTT. */
static gboolean audio_server_link_edit(const server_audio_view_t *v, guint from, guint source_pin, guint to, guint target_pin, gboolean enable) {
   if (!v || from >= v->count || to >= v->count || source_pin >= v->nodes[from].port_count || target_pin >= v->nodes[to].port_count ||
       !rrui_patch_wire_compatible((unsigned)v->nodes[from].ports[source_pin].signal + 1u, v->nodes[from].ports[source_pin].output,
                                   (unsigned)v->nodes[to].ports[target_pin].signal + 1u, v->nodes[to].ports[target_pin].output)) {
      return FALSE;
   }
   const guint gpio_base=audio_trunk_base()+
      (audio_document ? audio_document->trunk_count*2u : 0u);
   if (from>=gpio_base || to>=gpio_base)
      return srvgpio_link_edit(from,source_pin,to,target_pin,enable);
   gboolean accepted = FALSE;
   const guint fixed = audio_rigs->len * SB_COUNT;
   const guint sink_base = fixed + (audio_modems ? audio_modems->len : 0);
   if (audio_rig_control_link_edit((guint)from, source_pin, (guint)to, target_pin, enable)) {
      accepted = TRUE;
   } else if (audio_sdr_control_link_edit((guint)from, source_pin, (guint)to, target_pin, enable)) {
      accepted = TRUE;
   } else if (audio_sdr_edge_edit((guint)from, (guint)to, enable)) {
      accepted = TRUE;
   } else if (audio_document && (guint)from >= audio_capture_base() && (guint)from < audio_capture_base() + audio_document->capture_count &&
              (guint)to < fixed && (guint)to % SB_COUNT == SB_RX_HQ && (target_pin == 0 || target_pin == 2)) {
      const guint ci = (guint)from - audio_capture_base();
      const guint offset = audio_card_speaker_channels(ci);
      if (source_pin >= offset) {
         accepted = audio_physical_capture_link(ci, source_pin - offset, (guint)to / SB_COUNT, target_pin == 2, enable);
      }
   } else if ((guint)from < fixed && (guint)from % SB_COUNT == SB_GAIN_SERIAL && (guint)to >= fixed && (guint)to < sink_base) {
      guint owner = 0;
      double mx, my;
      if (audio_modem_position((guint)to - fixed, &mx, &my, &owner) && owner == (guint)from / SB_COUNT &&
          v->nodes[to].ports[target_pin].signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
         accepted = audio_link_edit(owner, SB_GAIN_SERIAL, SB_SERIAL, enable);
      }
   } else if ((guint)from < fixed && (guint)from % SB_COUNT == SB_RX_HQ && (guint)to >= fixed && (guint)to < sink_base) {
      guint mi = (guint)to - fixed, owner = 0;
      double mx, my;
      if (audio_modem_position(mi, &mx, &my, &owner) && owner == (guint)from / SB_COUNT && source_pin == 1 && target_pin == 2) {
         accepted = audio_modem_hq_link_edit(mi, enable);
      }
   } else if ((guint)from < fixed && (guint)from % SB_COUNT == SB_TX_HQ && (guint)to >= audio_capture_base() && audio_document &&
              (guint)to < audio_capture_base() + audio_document->capture_count) {
      const guint from_pin = source_pin;
      const guint to_pin = target_pin;
      const guint ci = (guint)to - audio_capture_base();
      const guint ref = audio_document->captures[ci].sink_ref;
      if (ref && to_pin < audio_card_speaker_channels(ci) && (from_pin == 1 || from_pin == 2)) {
         accepted = audio_physical_sink_link((guint)from / SB_COUNT, from_pin - 1, ref - 1, to_pin, enable);
      }
   } else if ((guint)from >= fixed && (guint)to < fixed) {
      guint modem_index = (guint)from - fixed;
      guint destination = (guint)to % SB_COUNT;
      guint rig_index = 0;
      double mx, my;
      if (audio_modem_position(modem_index, &mx, &my, &rig_index) && rig_index == (guint)to / SB_COUNT) {
         accepted = audio_modem_link_edit(modem_index, destination, enable);
      }
   } else if ((guint)from < fixed && (guint)to < fixed && (guint)from / SB_COUNT == (guint)to / SB_COUNT) {
      guint rig_index = (guint)from / SB_COUNT;
      guint src = (guint)from % SB_COUNT, dst = (guint)to % SB_COUNT;
      if (src == SB_TX_HQ && dst == SB_PLAYBACK) {
         /* Either lane enables/disables the complete stereo
          * primary playback route. Reject crossed channel pins. */
         accepted = (source_pin == 1 && target_pin == 0) || (source_pin == 2 && target_pin == 1);
         if (accepted) {
            accepted = audio_link_edit(rig_index, src, dst, enable);
         }
      } else {
         accepted = audio_link_edit(rig_index, src, dst, enable);
      }
   }
   return accepted;
}
/* A paired trunk is a transparent same-type bridge. Its two local cables
 * resolve back to the existing authorized server route edit. Neither side
 * can fabricate a PTT transition or bypass route-policy validation. */
static unsigned audio_trunk_signal(const rr_gtk_graph_port_t *port) {
   if (!port) {
      return 0;
   }
   switch (port->signal) {
      case RR_GTK_GRAPH_SIGNAL_AUDIO:
         return RR_SIGNAL_PCM;
      case RR_GTK_GRAPH_SIGNAL_BOOLEAN:
         return RR_SIGNAL_BOOL;
      case RR_GTK_GRAPH_SIGNAL_NUMBER:
         return RR_SIGNAL_NUMBER;
      case RR_GTK_GRAPH_SIGNAL_SERIAL:
         return RR_SIGNAL_SERIAL;
      case RR_GTK_GRAPH_SIGNAL_SPECTRUM:
         return RR_SIGNAL_SPECTRUM;
      case RR_GTK_GRAPH_SIGNAL_TEXT:
         return RR_SIGNAL_STRING;
      case RR_GTK_GRAPH_SIGNAL_IQ:
         return RR_SIGNAL_IQ;
      default:
         return 0;
   }
}
static gboolean audio_trunk_attach(const server_audio_view_t *view, guint trunk_node, guint channel, guint endpoint, guint endpoint_pin) {
   if (!view || !audio_document || !audio_editable || trunk_node < audio_trunk_base() || trunk_node >= view->count || endpoint >= audio_trunk_base() ||
       endpoint_pin >= view->nodes[endpoint].port_count) {
      return FALSE;
   }
   guint relative = trunk_node - audio_trunk_base();
   guint index = relative / 2u, side = relative % 2u;
   if (index >= audio_document->trunk_count) {
      return FALSE;
   }
   rr_audio_route_trunk_t *t = &audio_document->trunks[index];
   if (channel > t->circuits || channel >= RR_AUDIO_ROUTE_TRUNK_MAX_CIRCUITS) {
      return FALSE;
   }
   const rr_gtk_graph_port_t *p = &view->nodes[endpoint].ports[endpoint_pin];
   unsigned type = audio_trunk_signal(p);
   if (!type || p->disabled || !view->ids[endpoint] || rr_audio_route_page_of(audio_document, view->ids[endpoint]) != t->page[side]) {
      return FALSE;
   }
   unsigned role = p->role;
   if (type == RR_SIGNAL_BOOL && !role && p->name) {
      if (!strcmp(p->name, "COS")) {
         role = RR_SIGNAL_ROLE_COS;
      } else if (!strcmp(p->name, "PTT") || !strcmp(p->name, "AUTHORIZED")) {
         role = RR_SIGNAL_ROLE_PTT;
      }
   }
   unsigned direction = p->output ? (side == 0 ? 1u : 2u) : (side == 0 ? 2u : 1u);
   gboolean fresh = channel == t->circuits;
   rr_audio_route_trunk_circuit_t *ch = &t->channel[channel];
   rr_audio_route_trunk_circuit_t original = *ch;
   if (!fresh && (ch->direction != direction || ch->type != type || (ch->role && role && ch->role != role))) {
      return FALSE;
   }
   if (p->output && ch->source[0]) {
      return FALSE;
   }
   if (!p->output && ch->destination[0]) {
      return FALSE;
   }
   if (fresh) {
      *ch = (rr_audio_route_trunk_circuit_t){.type = type, .role = role, .direction = direction};
      t->circuits++;
   }
   /* A generic Boolean socket may take the role established by the
    * opposite end, but PTT and COS may never be reinterpreted. */
   if (!ch->role && role) {
      ch->role = role;
   }
   if (p->output) {
      g_strlcpy(ch->source, view->ids[endpoint], sizeof(ch->source));
      ch->source_pin = endpoint_pin;
   } else {
      g_strlcpy(ch->destination, view->ids[endpoint], sizeof(ch->destination));
      ch->destination_pin = endpoint_pin;
   }
   if (ch->source[0] && ch->destination[0]) {
      guint src = view->count, dst = view->count;
      for (guint n = 0; n < audio_trunk_base(); n++) {
         if (view->ids[n] && !strcmp(view->ids[n], ch->source)) {
            src = n;
         }
         if (view->ids[n] && !strcmp(view->ids[n], ch->destination)) {
            dst = n;
         }
      }
      if (src >= audio_trunk_base() || dst >= audio_trunk_base() || !audio_server_link_edit(view, src, ch->source_pin, dst, ch->destination_pin, TRUE)) {
         *ch = original;
         if (fresh) {
            t->circuits--;
         }
         return FALSE;
      }
   }
   audio_dirty = TRUE;
   audio_size_canvas();
   return TRUE;
}
static gboolean audio_trunk_disable_route(const server_audio_view_t *view, const rr_audio_route_trunk_circuit_t *ch) {
   if (!ch->source[0] || !ch->destination[0]) {
      return TRUE;
   }
   guint src = view->count, dst = view->count;
   for (guint n = 0; n < audio_trunk_base(); n++) {
      if (view->ids[n] && !strcmp(view->ids[n], ch->source)) {
         src = n;
      }
      if (view->ids[n] && !strcmp(view->ids[n], ch->destination)) {
         dst = n;
      }
   }
   return src < audio_trunk_base() && dst < audio_trunk_base() && audio_server_link_edit(view, src, ch->source_pin, dst, ch->destination_pin, FALSE);
}
static gboolean audio_trunk_disconnect(const server_audio_view_t *view, guint edge) {
   if (!audio_document || !view || edge >= view->edge_count) {
      return FALSE;
   }
   const rr_gtk_graph_edge_t *wire = &view->edges[edge];
   guint base = audio_trunk_base(), node = view->count, channel = 0;
   gboolean disconnect_source = FALSE;
   const guint trunk_end=base+audio_document->trunk_count*2u;
   if (wire->to >= base && wire->to < trunk_end) {
      node = wire->to;
      channel = wire->to_port;
      disconnect_source = TRUE;
   } else if (wire->from >= base && wire->from < trunk_end) {
      node = wire->from;
      channel = wire->from_port;
   } else {
      return FALSE;
   }
   guint ti = (node - base) / 2u;
   if (ti >= audio_document->trunk_count) {
      return FALSE;
   }
   rr_audio_route_trunk_t *t = &audio_document->trunks[ti];
   if (channel >= t->circuits) {
      return FALSE;
   }
   rr_audio_route_trunk_circuit_t *ch = &t->channel[channel];
   if (!audio_trunk_disable_route(view, ch)) {
      return FALSE;
   }
   if (disconnect_source) {
      ch->source[0] = 0;
   } else {
      ch->destination[0] = 0;
   }
   if (!ch->source[0] && !ch->destination[0]) {
      memmove(ch, ch + 1, (t->circuits - channel - 1) * sizeof(*ch));
      t->circuits--;
      memset(&t->channel[t->circuits], 0, sizeof(t->channel[0]));
   }
   audio_dirty = TRUE;
   audio_size_canvas();
   return TRUE;
}
static void audio_trunk_properties(guint index) {
   if (!audio_document || !audio_editable || index >= audio_document->trunk_count) return;
   rr_audio_route_trunk_t *trunk = &audio_document->trunks[index];
   char label[RRS_PATCH_TRUNK_LABEL_MAX];
   GtkWidget *top = audio_canvas ? gtk_widget_get_toplevel(audio_canvas) : NULL;
   GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
   if (!rr_gtk_graph_trunk_label_edit(parent, trunk->label, label)) return;
   if (strcmp(trunk->label, label) && rr_audio_route_trunk_set_label(audio_document, index, label)) {
      audio_dirty = TRUE;
      audio_size_canvas();
      if (audio_status) audio_status_set(
         "Trunk pair label updated (staged). APPLY to save both ends.");
   }
}
static void audio_trunk_properties_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   audio_trunk_properties(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "trunk-index")));
}
static void audio_trunk_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   if (!audio_document || !audio_editable) {
      return;
   }
   guint i = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "trunk-index"));
   guint side = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "trunk-side"));
   guint page = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "trunk-page"));
   if (i >= audio_document->trunk_count) {
      return;
   }
   gboolean ok = FALSE;
   if (page) {
      char *id = g_strdup_printf("%s.%c", audio_document->trunks[i].id, side ? 'B' : 'A');
      ok = audio_page_move_group(id, page);
      g_free(id);
      return;
   } else {
      server_audio_view_t view;
      server_audio_view_build(&view);
      rr_audio_route_trunk_t *t = &audio_document->trunks[i];
      ok = TRUE;
      for (unsigned k = 0; k < t->circuits; k++) {
         if (!audio_trunk_disable_route(&view, &t->channel[k])) {
            ok = FALSE;
            break;
         }
      }
      server_audio_view_clear(&view);
      if (ok) {
         t->circuits = 0;
         memset(t->channel, 0, sizeof(t->channel));
         ok = rr_audio_route_trunk_remove(audio_document, i);
      }
   }
   if (ok) {
      audio_dirty = TRUE;
      audio_size_canvas();
   } else if (audio_status) {
      audio_status_set( "Trunk has active wires on this page, or a live route. Disconnect first.");
   }
}
static void audio_trunk_menu(GdkEventButton *event, guint node) {
   if (!audio_document || !audio_editable || node < audio_trunk_base() ||
       node >= audio_trunk_base()+audio_document->trunk_count*2u) {
      return;
   }
   guint relative = node - audio_trunk_base();
   guint i = relative / 2u, side = relative % 2u;
   if (i >= audio_document->trunk_count) {
      return;
   }
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *edit = gtk_menu_item_new_with_label("Properties");
   g_object_set_data(G_OBJECT(edit), "trunk-index", GUINT_TO_POINTER(i));
   g_signal_connect(edit, "activate", G_CALLBACK(audio_trunk_properties_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), edit);
   GtkWidget *pages = gtk_menu_item_new_with_label("Send to Page");
   GtkWidget *submenu = gtk_menu_new();
   for (unsigned p = 0; p < audio_document->page_count; p++) {
      const rr_audio_route_page_t *page = &audio_document->pages[p];
      char *label = *page->title ? g_strdup_printf("Page %u — %s", page->id, page->title) : g_strdup_printf("Page %u", page->id);
      GtkWidget *option = gtk_menu_item_new_with_label(label);
      g_free(label);
      gtk_widget_set_sensitive(option, page->id != audio_document->trunks[i].page[side]);
      g_object_set_data(G_OBJECT(option), "trunk-index", GUINT_TO_POINTER(i));
      g_object_set_data(G_OBJECT(option), "trunk-side", GUINT_TO_POINTER(side));
      g_object_set_data(G_OBJECT(option), "trunk-page", GUINT_TO_POINTER(page->id));
      g_signal_connect(option, "activate", G_CALLBACK(audio_trunk_menu_action), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(submenu), option);
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(pages), submenu);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), pages);
   GtkWidget *remove = gtk_menu_item_new_with_label("Delete trunk pair");
   g_object_set_data(G_OBJECT(remove), "trunk-index", GUINT_TO_POINTER(i));
   g_object_set_data(G_OBJECT(remove), "trunk-side", GUINT_TO_POINTER(side));
   g_signal_connect(remove, "activate", G_CALLBACK(audio_trunk_menu_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
   server_audio_view_t group_view;
   server_audio_view_build(&group_view);
   if (node < group_view.count && group_view.ids[node])
      rig_visual_menu(menu, group_view.ids[node]);
   server_audio_view_clear(&group_view);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}
static gboolean audio_canvas_release(GtkWidget *widget, GdkEventButton *event, gpointer user);
static gboolean audio_canvas_press(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)user;
   if (event->button == GDK_BUTTON_MIDDLE || (event->button == GDK_BUTTON_PRIMARY && (event->state & GDK_MOD1_MASK))) {
      audio_wire_armed = FALSE;
      audio_drag_source = audio_drag_target = -1;
      gtk_widget_grab_focus(widget);
      audio_pan_begin(event);
      return TRUE;
   }
   /* Socket gestures take precedence over annotation tools. Annotation
    * pens/erasers consume every left press otherwise, making the live
    * server patchbay unwireable while an annotation tool is selected. */
   if (audio_loaded && audio_editable && event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS) {
      server_audio_view_t pins_view;
      server_audio_view_build(&pins_view);
      rr_gtk_graph_hit_t pin_hit;
      gboolean on_pin = rr_gtk_graph_hit(pins_view.nodes, pins_view.count, event->x / audio_zoom, event->y / audio_zoom, 11., &pin_hit) &&
                         pin_hit.on_port;
      if (on_pin && audio_wire_armed) {
         gboolean same = (audio_drag_source == (gint)pin_hit.node && audio_drag_source_pin == pin_hit.port) ||
                         (audio_drag_target == (gint)pin_hit.node && audio_drag_target_pin == pin_hit.port);
         audio_wire_armed = FALSE;
         server_audio_view_clear(&pins_view);
         if (!same) {
            /* Route a second click through the exact normal drag-release
             * validation and authorized server graph editing path. */
            GdkEventButton release = *event;
            release.type = GDK_BUTTON_RELEASE;
            return audio_canvas_release(widget, &release, user);
         }
         audio_drag_source = audio_drag_target = -1;
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
      if (audio_wire_armed) {
         audio_wire_armed = FALSE;
         audio_drag_source = audio_drag_target = -1;
      }
      if (on_pin) {
         const rr_gtk_graph_port_t *pin = &pins_view.nodes[pin_hit.node].ports[pin_hit.port];
         audio_drag_node = -1;
         audio_drag_source = pin->output ? (gint)pin_hit.node : -1;
         audio_drag_target = pin->output ? -1 : (gint)pin_hit.node;
         if (pin->output) {
            audio_drag_source_pin = pin_hit.port;
         } else {
            audio_drag_target_pin = pin_hit.port;
         }
         audio_drag_x = event->x / audio_zoom;
         audio_drag_y = event->y / audio_zoom;
         gtk_widget_grab_focus(widget);
         if (audio_status) {
            audio_status_set( "Drag to a matching socket and release to stage the cable.");
         }
         server_audio_view_clear(&pins_view);
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
      server_audio_view_clear(&pins_view);
   }
   if (server_mark_press(event)) {
      gtk_widget_grab_focus(widget);
      return TRUE;
   }
   if (!audio_loaded) {
      if ((event->button == GDK_BUTTON_SECONDARY && event->type == GDK_BUTTON_PRESS) ||
          (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_2BUTTON_PRESS &&
           !(event->state & (GDK_SHIFT_MASK|GDK_CONTROL_MASK|GDK_MOD1_MASK)))) {
         audio_add_canvas_menu(event);
         return TRUE;
      }
      return FALSE;
   }
   gtk_widget_grab_focus(widget);
   double x = event->x / audio_zoom, y = event->y / audio_zoom;
   server_audio_view_t v;
   server_audio_view_build(&v);
   /* A double click on empty cable space disconnects only a staged,
    * editable cable. Never interpret a block/port double-click as a cut. */
   if (event->type == GDK_2BUTTON_PRESS && event->button == GDK_BUTTON_PRIMARY) {
      rr_gtk_graph_hit_t block_hit;
      if (!rr_gtk_graph_hit(v.nodes, v.count, x, y, 13., &block_hit)) {
         /* Treat the green outline as the group's editable surface, even
          * if a signal cable happens to cross it. */
         const gint group_index=audio_rig_group_at(&v,x,y,NULL,2);
         if (group_index>=0) {
            server_audio_view_clear(&v);
            rig_group_properties((guint)group_index);
            return TRUE;
         }
         const gint cable = audio_wire_hit(&v, x, y);
         if (cable >= 0) {
            gboolean removed = audio_trunk_disconnect(&v, (guint)cable);
            if (!removed) {
               removed = audio_wire_disconnect(&v, (guint)cable);
            }
            if (audio_status) {
               audio_status_set( removed ? "PCM cable disconnected (staged). APPLY to save."
                                                                   : "Fixed internal PCM connection cannot be disconnected.");
            }
            server_audio_view_clear(&v);
            return TRUE;
         }
      }
   }
   rr_gtk_graph_hit_t hit;
   gboolean found = rr_gtk_graph_hit(v.nodes, v.count, x, y, 13., &hit);
   if (found && !hit.on_port && event->button == GDK_BUTTON_PRIMARY) {
      audio_obstacle_settings_load();
      char *edge = rrclient_database_setting_get("ui.patchbay.panning.enabled");
      audio_edge_scroll_enabled = !edge || strcmp(edge, "0");
      g_free(edge);
      g_clear_pointer(&audio_group_controller, rrui_patch_group_free);
   }
   if (found && !hit.on_port && event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS && audio_editable) {
      double occupied_w = 0., occupied_h = 0.;
      for (guint i = 0; i < v.count; i++) {
         occupied_w = MAX(occupied_w, v.nodes[i].x + RR_GTK_GRAPH_NODE_W);
         occupied_h = MAX(occupied_h, v.nodes[i].y + RR_GTK_GRAPH_NODE_H);
      }
      GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      GtkAdjustment *vscroll = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      audio_drag_limit_x = rrui_patch_drag_max(occupied_w, gtk_adjustment_get_page_size(h), audio_zoom, RR_GTK_GRAPH_NODE_W, 220.);
      audio_drag_limit_y = rrui_patch_drag_max(occupied_h, gtk_adjustment_get_page_size(vscroll), audio_zoom, RR_GTK_GRAPH_NODE_H, 220.);
      audio_drag_bounded = TRUE;
      audio_size_canvas();
   }
   if (!found) {
      /* Double-click on the green group background edits that group;
       * genuinely blank canvas opens the existing right-click menu. */
      if (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_2BUTTON_PRESS &&
          !(event->state & (GDK_SHIFT_MASK|GDK_CONTROL_MASK|GDK_MOD1_MASK))) {
         const gint group_index=audio_rig_group_at(&v,x,y,NULL,0);
         server_audio_view_clear(&v);
         if (group_index>=0) rig_group_properties((guint)group_index);
         else audio_add_canvas_menu(event);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_SECONDARY && event->type == GDK_BUTTON_PRESS) {
         const gint group_index=audio_rig_group_at(&v,x,y,NULL,0);
         if (group_index>=0) {
            server_audio_view_clear(&v);
            rig_group_context_menu(event,(guint)group_index);
            return TRUE;
         }
      }
      guint group_part = 0;
      const gint group_index = event->button == GDK_BUTTON_PRIMARY ?
         audio_rig_group_at(&v, x, y, &group_part, 1) : -1;
      if (group_index >= 0 && (event->type == GDK_BUTTON_PRESS || event->type == GDK_2BUTTON_PRESS)) {
         if (event->type == GDK_2BUTTON_PRESS) {
            server_audio_view_clear(&v);
            rig_group_properties((guint)group_index);
            return TRUE;
         }
         if (!(event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)))
            memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
         for (guint i=0;i<v.count && i<G_N_ELEMENTS(audio_selected_nodes);i++)
            if (rig_visual_owner(&v,i)==group_part && !v.nodes[i].hidden)
               audio_selected_nodes[i]=TRUE;
         server_audio_view_clear(&v);
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_SECONDARY && event->type == GDK_BUTTON_PRESS) {
         server_audio_view_clear(&v);
         audio_add_canvas_menu(event);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS && (event->state & GDK_SHIFT_MASK)) {
         audio_marquee_active = TRUE;
         audio_marquee_additive = (event->state & GDK_CONTROL_MASK) != 0;
         memcpy(audio_marquee_base, audio_selected_nodes, sizeof(audio_marquee_base));
         audio_marquee_x0 = audio_marquee_x1 = x;
         audio_marquee_y0 = audio_marquee_y1 = y;
         server_audio_view_clear(&v);
         gtk_widget_queue_draw(audio_canvas);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_PRIMARY && !(event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) {
         memset(audio_selected_nodes, 0, sizeof(audio_selected_nodes));
         gtk_widget_queue_draw(audio_canvas);
      }
      server_audio_view_clear(&v);
      if (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS && !(event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) {
         audio_pan_begin(event);
         return TRUE;
      }
      return FALSE;
   }
   if (audio_document && hit.node >= audio_trunk_base() &&
       hit.node < audio_trunk_base() + audio_document->trunk_count*2u) {
      if (!hit.on_port && event->button == GDK_BUTTON_PRIMARY && event->type == GDK_2BUTTON_PRESS) {
         const guint index = (hit.node - audio_trunk_base()) / 2u;
         server_audio_view_clear(&v);
         audio_trunk_properties(index);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_SECONDARY && !hit.on_port) {
         audio_trunk_menu(event, hit.node);
      } else if (event->button == GDK_BUTTON_PRIMARY && event->type == GDK_BUTTON_PRESS && audio_editable) {
         if (hit.on_port) {
            const rr_gtk_graph_port_t *pin = &v.nodes[hit.node].ports[hit.port];
            if (pin->unbound || !pin->output) {
               audio_drag_target = (gint)hit.node;
               audio_drag_target_pin = hit.port;
            } else {
               audio_drag_source = (gint)hit.node;
               audio_drag_source_pin = hit.port;
            }
         } else {
            audio_selected_nodes[hit.node] = TRUE;
            audio_drag_node = (gint)hit.node;
            audio_drag_offset_x = x - v.nodes[hit.node].x;
            audio_drag_offset_y = y - v.nodes[hit.node].y;
         }
      }
      audio_drag_x = x;
      audio_drag_y = y;
      server_audio_view_clear(&v);
      gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   const guint capture_base = audio_capture_base();
   const guint capture_count = audio_document ? audio_document->capture_count : 0;
   if (hit.node >= capture_base && hit.node < capture_base + capture_count) {
      const guint index = hit.node - capture_base;
      if (!hit.on_port && event->button == GDK_BUTTON_PRIMARY && event->type == GDK_2BUTTON_PRESS) {
         const rr_audio_route_capture_node_t *card = &audio_document->captures[index];
         server_audio_view_clear(&v);
         if (!card->virtual_slot) {
            audio_card_configure((gint)index);
         } else if (audio_status) {
            audio_status_set(
                               "Virtual sound device: generated Pulse/PipeWire endpoints; edit cables or use its context menu.");
         }
         return TRUE;
      }
      if (event->button == GDK_BUTTON_PRIMARY && !hit.on_port && event->type == GDK_BUTTON_PRESS) {
         const gboolean multi = (event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) != 0;
         (void)rrui_patch_selection_index(audio_selected_nodes, MIN(v.count, G_N_ELEMENTS(audio_selected_nodes)), hit.node,
                                          (event->state & GDK_SHIFT_MASK) != 0, (event->state & GDK_CONTROL_MASK) != 0);
         if (!multi && audio_editable) {
            audio_drag_node = (gint)hit.node;
            audio_drag_offset_x = x - v.nodes[hit.node].x;
            audio_drag_offset_y = y - v.nodes[hit.node].y;
         }
      } else if (event->button == GDK_BUTTON_SECONDARY && !hit.on_port) {
         audio_physical_capture_menu(event, index);
      } else if (event->button == GDK_BUTTON_PRIMARY && hit.on_port && audio_editable) {
         if (v.nodes[hit.node].ports[hit.port].output) {
            audio_drag_source = (gint)hit.node;
            audio_drag_source_pin = hit.port;
         } else {
            audio_drag_target = (gint)hit.node;
            audio_drag_target_pin = hit.port;
         }
      }
      audio_drag_x = x;
      audio_drag_y = y;
      server_audio_view_clear(&v);
      gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   const guint gpio_base=audio_trunk_base()+
          (audio_document ? audio_document->trunk_count*2u : 0);
   if (hit.node >= gpio_base && srvgpio_blocks &&
       hit.node < gpio_base+srvgpio_blocks->len) {
      const guint gpio_index=hit.node-gpio_base;
      if ((event->button==GDK_BUTTON_SECONDARY && !hit.on_port) ||
          (event->button==GDK_BUTTON_PRIMARY && event->type==GDK_2BUTTON_PRESS && !hit.on_port)) {
         server_audio_view_clear(&v);
         if (event->button==GDK_BUTTON_PRIMARY && event->type==GDK_2BUTTON_PRESS)
            srvgpio_dialog(NULL,g_ptr_array_index(srvgpio_blocks,gpio_index));
         else srvgpio_block_menu(event,gpio_index);
         return TRUE;
      }
      if (event->button==GDK_BUTTON_PRIMARY && event->type==GDK_BUTTON_PRESS) {
         if (hit.on_port && audio_editable) {
            if (v.nodes[hit.node].ports[hit.port].output) {
               audio_drag_source=(gint)hit.node;
               audio_drag_source_pin=hit.port;
            } else {
               audio_drag_target=(gint)hit.node;
               audio_drag_target_pin=hit.port;
            }
         } else if (!hit.on_port) {
            (void)rrui_patch_selection_index(audio_selected_nodes,
                     MIN(v.count,G_N_ELEMENTS(audio_selected_nodes)),hit.node,FALSE,FALSE);
            if (audio_editable) {
               audio_drag_node=(gint)hit.node;
               audio_drag_offset_x=x-v.nodes[hit.node].x;
               audio_drag_offset_y=y-v.nodes[hit.node].y;
            }
         }
         audio_drag_x=x; audio_drag_y=y;
      }
      server_audio_view_clear(&v);
      if (audio_canvas) gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   /* SDR continuation nodes live after the modem list and before
    * independent sound cards; they have no sound-card sink indices. */
   if (hit.node >= audio_rigs->len * SB_COUNT + (audio_modems ? audio_modems->len : 0)) {
      if (event->button == GDK_BUTTON_PRIMARY && !hit.on_port) {
         (void)rrui_patch_selection_index(audio_selected_nodes, MIN(v.count, G_N_ELEMENTS(audio_selected_nodes)), hit.node,
                                          (event->state & GDK_SHIFT_MASK) != 0, (event->state & GDK_CONTROL_MASK) != 0);
         if (audio_editable && !(event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))) {
            audio_drag_node = (gint)hit.node;
            audio_drag_offset_x = x - v.nodes[hit.node].x;
            audio_drag_offset_y = y - v.nodes[hit.node].y;
         }
      } else if (event->button == GDK_BUTTON_SECONDARY && !hit.on_port) {
         audio_sdr_block_menu(event, hit.node);
      } else if (event->button == GDK_BUTTON_PRIMARY && hit.on_port && audio_editable) {
         if (v.nodes[hit.node].ports[hit.port].output) {
            audio_drag_source = (gint)hit.node;
            audio_drag_source_pin = hit.port;
         } else {
            audio_drag_target = (gint)hit.node;
            audio_drag_target_pin = hit.port;
         }
      }
      audio_drag_x = x;
      audio_drag_y = y;
      server_audio_view_clear(&v);
      gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   /* Named modem outputs are independent sources. A drag from their
    * PCM_OUT pin may feed the rig's network or HQ playback mixer without
    * ever entering the serial byte or physical PTT control plane. */
   if (hit.node >= audio_rigs->len * SB_COUNT) {
      if (event->button == GDK_BUTTON_PRIMARY && !hit.on_port && event->type == GDK_BUTTON_PRESS) {
         (void)rrui_patch_selection_index(audio_selected_nodes, MIN(v.count, G_N_ELEMENTS(audio_selected_nodes)), hit.node,
                                          (event->state & GDK_SHIFT_MASK) != 0, (event->state & GDK_CONTROL_MASK) != 0);
         gtk_widget_queue_draw(audio_canvas);
         if (!(event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) && audio_editable && audio_editable) {
            audio_drag_node = (gint)hit.node;
            audio_drag_offset_x = x - v.nodes[hit.node].x;
            audio_drag_offset_y = y - v.nodes[hit.node].y;
         }
         server_audio_view_clear(&v);
         return TRUE;
      }
      if (event->button == GDK_BUTTON_SECONDARY) {
         const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, hit.node - audio_rigs->len * SB_COUNT);
         if (!worker->is_sdr) {
            audio_modem_block_menu(event, hit.node - audio_rigs->len * SB_COUNT);
         } else {
            audio_sdr_block_menu(event, hit.node);
         }
      } else if (event->type == GDK_BUTTON_PRESS && event->button == GDK_BUTTON_PRIMARY && hit.on_port && v.nodes[hit.node].ports[hit.port].output &&
                 audio_editable) {
         audio_drag_source = (gint)hit.node;
         audio_drag_source_pin = hit.port;
         audio_drag_x = x;
         audio_drag_y = y;
      } else if (audio_status) {
         audio_status_set( "Modem worker: drag PCM_OUT to a network or HQ playback mixer.");
      }
      server_audio_view_clear(&v);
      return TRUE;
   }
   guint rig_index = hit.node / SB_COUNT, slot = hit.node % SB_COUNT;
   if (event->type == GDK_2BUTTON_PRESS && event->button == GDK_BUTTON_PRIMARY && !hit.on_port) {
      server_audio_view_clear(&v);
      if (slot == SB_RIG) {
         audio_backend_dialog(g_ptr_array_index(audio_rigs, rig_index));
      } else if (slot == SB_GAIN_CODEC || slot == SB_GAIN_SERIAL) {
         audio_gain_dialog(rig_index, slot);
      } else if (audio_status) {
         audio_status_set(
                            "This block has no separate settings yet; right-click for available routing actions.");
      }
      return TRUE;
   }
   if (event->button == GDK_BUTTON_SECONDARY) {
      server_audio_view_clear(&v);
      audio_block_menu(event, rig_index, slot);
      return TRUE;
   }
   if (event->button != GDK_BUTTON_PRIMARY || event->type != GDK_BUTTON_PRESS) {
      server_audio_view_clear(&v);
      return FALSE;
   }
   if (!hit.on_port) {
      /* The same RustyUI selection policy applies to all block types. */
      const gboolean multi = (event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) != 0;
      (void)rrui_patch_selection_index(audio_selected_nodes, MIN(v.count, G_N_ELEMENTS(audio_selected_nodes)), hit.node, (event->state & GDK_SHIFT_MASK) != 0,
                                       (event->state & GDK_CONTROL_MASK) != 0);
      gtk_widget_queue_draw(audio_canvas);
      if (multi) {
         server_audio_view_clear(&v);
         return TRUE;
      }
   }
   if (!audio_editable) {
      server_audio_view_clear(&v);
      return TRUE;
   }
   if (hit.on_port && slot == SB_RIG && hit.port == 0) {
      audio_drag_target = (gint)hit.node;
      audio_drag_target_pin = hit.port;
   } else if (hit.on_port && slot == SB_RIG) {
      /* VFO_OUT/MODE_OUT -> FREQ/MODE and SDR slice inputs are
       * executable server PCM-document control edges. Never infer PTT
       * authority from these observational pins; PTT remains
       * an independently authorized input on the rig backend. */
      const rr_gtk_graph_port_t *port = &v.nodes[hit.node].ports[hit.port];
      if (port->output) {
         audio_drag_source = (gint)hit.node;
         audio_drag_source_pin = hit.port;
      } else {
         audio_drag_target = (gint)hit.node;
         audio_drag_target_pin = hit.port;
      }
   } else if (hit.on_port) {
      const rr_gtk_graph_port_t *port = &v.nodes[hit.node].ports[hit.port];
      if (port->output) {
         audio_drag_source = (gint)hit.node;
         audio_drag_source_pin = hit.port;
      } else {
         audio_drag_target = (gint)hit.node;
         audio_drag_target_pin = hit.port;
      }
   } else if (!hit.on_port) {
      audio_drag_node = (gint)hit.node;
      audio_drag_offset_x = x - v.nodes[hit.node].x;
      audio_drag_offset_y = y - v.nodes[hit.node].y;
   }
   audio_drag_x = x;
   audio_drag_y = y;
   server_audio_view_clear(&v);
   return TRUE;
}
static gboolean audio_canvas_motion(GtkWidget *widget, GdkEventMotion *event, gpointer user) {
   (void)widget;
   (void)user;
   if (audio_panning && audio_scroller) {
      double dx = 0., dy = 0.;
      if (rrui_patch_pointer_move(&audio_patch_drag, &audio_patch_view, event->x_root, event->y_root, &dx, &dy)) {
         audio_patch_apply_view();
      }
      return TRUE;
   }
   if (audio_marquee_active) {
      audio_marquee_x1 = event->x / audio_zoom;
      audio_marquee_y1 = event->y / audio_zoom;
      audio_marquee_update();
      return TRUE;
   }
   if (server_mark_motion(event)) {
      return TRUE;
   }
   if (audio_drag_node >= 0) {
      audio_drag_edge_scroll(event);
   }
   double x = event->x / audio_zoom, y = event->y / audio_zoom;
   if (audio_drag_node >= 0 && audio_scroller) {
      GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
      const double left = gtk_adjustment_get_value(h), top = gtk_adjustment_get_value(v);
      x = CLAMP(event->x, left, left + gtk_adjustment_get_page_size(h)) / audio_zoom;
      y = CLAMP(event->y, top, top + gtk_adjustment_get_page_size(v)) / audio_zoom;
   }
   if (audio_drag_node >= 0 && audio_rigs && audio_document) {
      const guint index = (guint)audio_drag_node;
      const guint rig_count = audio_rigs->len * SB_COUNT;
      const guint modem_count = audio_modems ? audio_modems->len : 0;
      const guint sink_base = rig_count + modem_count;
      if (!audio_motion_view_valid) {
         server_audio_view_build(&audio_motion_view);
         audio_motion_view_valid = TRUE;
      }
      server_audio_view_t *graph = &audio_motion_view;
      const guint count = MIN(graph->count, AUDIO_SELECTION_CAPACITY);
      double old_x = 0., old_y = 0.;
      if (index < rig_count) {
         audio_block_position(index / SB_COUNT, index % SB_COUNT, &old_x, &old_y);
      } else if (index < sink_base) {
         if (!audio_modem_position(index - rig_count, &old_x, &old_y, NULL)) {
            return FALSE;
         }
      } else if (index < count) {
         old_x = graph->nodes[index].x;
         old_y = graph->nodes[index].y;
      } else {
         /* Cached until gesture finishes. */
         return FALSE;
      }
      if (!audio_group_controller) {
         rrui_patch_box_t *initial = g_new0(rrui_patch_box_t, count);
         audio_selected_nodes[index] = true;
         for (guint n = 0; n < count; n++) {
            initial[n] = (rrui_patch_box_t){
               .x=graph->nodes[n].x, .y=graph->nodes[n].y,
               .w=RR_GTK_GRAPH_NODE_W, .h=RR_GTK_GRAPH_NODE_H,
               .selected=audio_selected_nodes[n], .hidden=graph->nodes[n].hidden
            };
         }
         audio_group_controller = rrui_patch_group_begin(initial, count, index,
             old_x + audio_drag_offset_x, old_y + audio_drag_offset_y);
         g_free(initial);
      }
      if (audio_group_controller) {
         const rrui_patch_group_policy_t policy = {
            .grid=20., .snap_origin=0.,
             .grid_y=server_rackbay_view ? RRUI_GTK_RACK_UNIT_H : 0.,
             .snap_origin_y=0.,
             .snap=server_rackbay_view || audio_snap_enabled, .zoom=audio_zoom,
            .limit_x=audio_drag_limit_x+RR_GTK_GRAPH_NODE_W,
            .limit_y=audio_drag_limit_y+RR_GTK_GRAPH_NODE_H,
            .max_step_px=1000000. /* pointer-locked; no artificial per-event lag */,
            .obstacles=(rrui_patch_obstacle_t)audio_obstacle_mode,
            .push_threshold=audio_push_threshold,
            .hybrid_delay_us=500 * G_TIME_SPAN_MILLISECOND,
            .jump_over=(event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)) != 0,
            .jump_speed_px_s=900.
         };
         if (!rrui_patch_group_motion(audio_group_controller,x,y,
                 (event->state&GDK_SHIFT_MASK)!=0,
                 g_get_monotonic_time(),&policy)) {
            /* Cached until gesture finishes. */
            return FALSE;
         }
         /* The shared controller owns geometry. Server-specific document
          * writes below are still staged and revision-checked by RustyRig. */
         rr_gtk_graph_shove_box_t *boxes = g_new0(rr_gtk_graph_shove_box_t, count);
         for (guint n = 0; n < count; n++) {
            boxes[n] = (rr_gtk_graph_shove_box_t){.x=graph->nodes[n].x,
              .y=graph->nodes[n].y,.w=RR_GTK_GRAPH_NODE_W,
              .h=RR_GTK_GRAPH_NODE_H,.selected=audio_selected_nodes[n],
              .hidden=graph->nodes[n].hidden};
            (void)rrui_patch_group_position(audio_group_controller,n,
                  &boxes[n].x,&boxes[n].y,NULL);
         }
         /* Cache positions before moving the rig anchor. Unplaced workers
          * derive their initial positions from it, but must only move once. */
         double before_x[AUDIO_SELECTION_CAPACITY] = {0};
         double before_y[AUDIO_SELECTION_CAPACITY] = {0};
          for (guint n = 0; n < count && n < AUDIO_SELECTION_CAPACITY; n++) {
            double bx = 0., by = 0.;
            if (n < rig_count) {
               audio_block_position(n / SB_COUNT, n % SB_COUNT, &bx, &by);
            } else if (n < sink_base) {
               if (!audio_modem_position(n - rig_count, &bx, &by, NULL)) {
                  continue;
               }
            } else {
               bx = graph->nodes[n].x;
               by = graph->nodes[n].y;
            }
            before_x[n] = bx;
            before_y[n] = by;
         }
         for (guint n = 0; n < count && n < AUDIO_SELECTION_CAPACITY; n++) {
            if (!audio_selected_nodes[n] && boxes[n].x == before_x[n] && boxes[n].y == before_y[n])
               continue;
            double move_dx = boxes[n].x - before_x[n];
            double move_dy = boxes[n].y - before_y[n];
            if (!move_dx && !move_dy) {
               continue;
            }
            if (n < rig_count) {
               const rr_server_audio_rig_view_t *view = g_ptr_array_index(audio_rigs, n / SB_COUNT);
               rr_audio_route_rig_t *rig = audio_edit_override(view->id);
               if (!rig) {
                  continue;
               }
               const guint slot = n % SB_COUNT;
               rig->x[slot] = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
               rig->y[slot] = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
               rig->placed[slot] = true;
               audio_dirty = TRUE;
            } else if (n < sink_base) {
               const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, n - rig_count);
               if (worker->is_sdr) {
                  rr_audio_route_sdr_t *slice = rr_audio_route_document_sdr(audio_document, worker->name, true);
                  if (!slice) {
                     continue;
                  }
                  slice->x[0] = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
                  slice->y[0] = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
                  slice->placed[0] = true;
                  audio_dirty = TRUE;
               } else {
                  const gboolean existed = rr_audio_route_document_modem(audio_document, worker->rig_uuid, worker->name, false) != NULL;
                  rr_audio_route_modem_t *modem = rr_audio_route_document_modem(audio_document, worker->rig_uuid, worker->name, true);
                  if (!modem) {
                     continue;
                  }
                  if (!existed) {
                     modem->inherit_routing = true;
                  }
                  modem->x = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
                  modem->y = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
                  modem->placed = true;
                  audio_dirty = TRUE;
               }
            } else if (srvgpio_blocks && n>=audio_trunk_base()+audio_document->trunk_count*2u &&
                       n<audio_trunk_base()+audio_document->trunk_count*2u+srvgpio_blocks->len) {
               srvgpio_block_t *b=g_ptr_array_index(srvgpio_blocks,
                                 n-(audio_trunk_base()+audio_document->trunk_count*2u));
               b->x=CLAMP(before_x[n]+move_dx,0.,audio_drag_limit_x);
               b->y=CLAMP(before_y[n]+move_dy,0.,audio_drag_limit_y);
               b->moved=TRUE;
            } else if (n >= audio_trunk_base()) {
               guint relative = n - audio_trunk_base();
               guint ti = relative / 2u, side = relative % 2u;
               if (ti >= audio_document->trunk_count) {
                  continue;
               }
               rr_audio_route_trunk_t *t = &audio_document->trunks[ti];
               t->x[side] = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
               t->y[side] = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
               audio_dirty = TRUE;
            } else if (n >= audio_capture_base() && n < audio_capture_base() + audio_document->capture_count) {
               rr_audio_route_capture_node_t *card = &audio_document->captures[n - audio_capture_base()];
               card->x = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
               card->y = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
               if (card->sink_ref) {
                  rr_audio_route_sink_node_t *sink = &audio_document->sinks[card->sink_ref - 1];
                  sink->x = card->x;
                  sink->y = card->y;
               }
               audio_dirty = TRUE;
            } else {
               guint modem_index = 0, part = 0;
               if (!audio_sdr_node(n, &modem_index, &part)) {
                  continue;
               }
               const rr_server_audio_modem_view_t *worker = g_ptr_array_index(audio_modems, modem_index);
               rr_audio_route_sdr_t *slice = rr_audio_route_document_sdr(audio_document, worker->name, true);
               if (!slice) {
                  continue;
               }
               slice->x[part] = CLAMP(before_x[n] + move_dx, 0., audio_drag_limit_x);
               slice->y[part] = CLAMP(before_y[n] + move_dy, 0., audio_drag_limit_y);
               slice->placed[part] = true;
               audio_dirty = TRUE;
            }
         }
         for (guint n = 0; n < count; n++) {
            graph->nodes[n].x = boxes[n].x;
            graph->nodes[n].y = boxes[n].y;
         }
         g_free(boxes);
      }
      /* Cached until gesture finishes. */
   }
   if (audio_drag_source >= 0 || audio_drag_target >= 0 || audio_drag_node >= 0) {
      audio_drag_x = x;
      audio_drag_y = y;
      gtk_widget_queue_draw(audio_canvas);
      return TRUE;
   }
   return FALSE;
}
static gboolean audio_canvas_release(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)widget;
   (void)user;
   if (audio_panning && rrui_patch_pointer_up(&audio_patch_drag, event->button)) {
      audio_panning = FALSE;
      return TRUE;
   }
   if (server_mark_release(event)) {
      return TRUE;
   }
   if (event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   if (audio_marquee_active) {
      audio_marquee_x1 = event->x / audio_zoom;
      audio_marquee_y1 = event->y / audio_zoom;
      audio_marquee_update();
      audio_marquee_end();
      return TRUE;
   }
   if (audio_drag_bounded) {
      audio_drag_bounded = FALSE;
      audio_size_canvas();
   }
   gboolean handled = audio_drag_node >= 0 || audio_drag_source >= 0 || audio_drag_target >= 0;
   if (audio_drag_source >= 0 || audio_drag_target >= 0) {
      server_audio_view_t v;
      server_audio_view_build(&v);
      rr_gtk_graph_hit_t hit;
      double x = event->x / audio_zoom, y = event->y / audio_zoom;
      if (rr_gtk_graph_hit(v.nodes, v.count, x, y, 11., &hit) && hit.on_port) {
         gboolean same = (audio_drag_source == (gint)hit.node && audio_drag_source_pin == hit.port) ||
                         (audio_drag_target == (gint)hit.node && audio_drag_target_pin == hit.port);
         if (same) {
            audio_wire_armed = TRUE;
            if (audio_status) {
               audio_status_set( "Socket selected: click a destination pin to stage a cable; click the same socket to cancel.");
            }
            server_audio_view_clear(&v);
            gtk_widget_queue_draw(audio_canvas);
            return TRUE;
         }
         gint from = audio_drag_source >= 0 ? audio_drag_source : (gint)hit.node;
         gint to = audio_drag_target >= 0 ? audio_drag_target : (gint)hit.node;
         const guint source_pin = audio_drag_source >= 0 ? audio_drag_source_pin : hit.port;
         const guint target_pin = audio_drag_target >= 0 ? audio_drag_target_pin : hit.port;
         const gboolean compatible_direction =
            from >= 0 && to >= 0 && source_pin < v.nodes[from].port_count && target_pin < v.nodes[to].port_count &&
            rrui_patch_wire_compatible((unsigned)v.nodes[from].ports[source_pin].signal + 1u, v.nodes[from].ports[source_pin].output,
                                       (unsigned)v.nodes[to].ports[target_pin].signal + 1u, v.nodes[to].ports[target_pin].output);
         const guint trunk_base = audio_trunk_base();
         const guint trunk_end=trunk_base+(audio_document?audio_document->trunk_count*2u:0u);
         if (from >= 0 && to >= 0 &&
             (((guint)from>=trunk_base && (guint)from<trunk_end) ||
              ((guint)to>=trunk_base && (guint)to<trunk_end))) {
            guint trunk = (guint)from >= trunk_base ? (guint)from : (guint)to;
            guint endpoint = trunk == (guint)from ? (guint)to : (guint)from;
            guint trunk_pin = trunk == (guint)from ? source_pin : target_pin;
            guint terminal_pin = trunk == (guint)from ? target_pin : source_pin;
            gboolean accepted = !(event->state & GDK_CONTROL_MASK) && audio_trunk_attach(&v, trunk, trunk_pin, endpoint, terminal_pin);
            if (!accepted && audio_status) {
               audio_status_set( "Invalid trunk pin, direction, type or server route.");
            }
         } else if (from >= 0 && to >= 0 && compatible_direction) {
            gboolean accepted = audio_server_link_edit(&v, (guint)from, source_pin, (guint)to, target_pin, !(event->state & GDK_CONTROL_MASK));
            if (audio_status) {
               const gboolean gpio_live=(guint)from>=trunk_end && (guint)to>=trunk_end;
               audio_status_set(
                  accepted ? (gpio_live ? "GPIO cable requested; server will apply after authorization." :
                                           "Cable staged. Click APPLY to update the live server.")
                           : "Unsupported or unsafe cable; no routing changes staged.");
            }
         } else if (audio_status) {
            audio_status_set( "Sockets must have matching signal types and opposite IN/OUT directions.");
         }
      } else if (audio_status) {
         audio_status_set( "Cable not staged: release on a compatible socket, or click the first socket and then the second.");
      }
      server_audio_view_clear(&v);
   }
   if (audio_drag_node >= 0) {
      audio_size_canvas();
   }
   srvgpio_flush_positions();
   audio_drag_node = -1;
   server_audio_motion_clear();
   g_clear_pointer(&audio_group_controller, rrui_patch_group_free);
   audio_history_capture();
   if (!audio_wire_armed) {
      audio_drag_source = audio_drag_target = -1;
   }
   if (handled) {
      gtk_widget_queue_draw(audio_canvas);
   }
   return handled;
}
/* Human-readable data comes from the authoritative staged document. */
static const char *audio_wire_kind_name(const rr_gtk_graph_edge_t *edge,
                                        const rr_gtk_graph_port_t *port) {
   if (port) {
      switch (port->signal) {
      case RR_GTK_GRAPH_SIGNAL_AUDIO: return "AUDIO";
      case RR_GTK_GRAPH_SIGNAL_NUMBER: return "NUMBER";
      case RR_GTK_GRAPH_SIGNAL_BOOLEAN: return "BOOL";
      case RR_GTK_GRAPH_SIGNAL_SERIAL: return "SERIAL";
      case RR_GTK_GRAPH_SIGNAL_SPECTRUM: return "SPECTRUM";
      case RR_GTK_GRAPH_SIGNAL_IQ: return "IQ";
      case RR_GTK_GRAPH_SIGNAL_TEXT: return "TEXT";
      }
   }
   return edge->kind==RR_GTK_GRAPH_COS?"COS":
          edge->kind==RR_GTK_GRAPH_CONTROL?"BOOL":
          edge->kind==RR_GTK_GRAPH_NUMBER?"NUMBER":"AUDIO";
}
static gchar *audio_trunk_hover_details(unsigned index) {
   if (!audio_document || index>=audio_document->trunk_count) return NULL;
   const rr_audio_route_trunk_t *t=&audio_document->trunks[index];
   GString *text=g_string_new(t->label[0]?t->label:t->id);
   g_string_append_printf(text,"\n%s  ·  A: Page %u   Z: Page %u\n",
                          t->id,t->page[0],t->page[1]);
   g_string_append(text,"Pin  Type       A endpoint  /  Z endpoint\n");
   server_audio_view_t view;
   server_audio_view_build(&view);
   for (unsigned i=0;i<t->circuits;i++) {
      const rr_audio_route_trunk_circuit_t *ch=&t->channel[i];
      const char *type=rrui_gtk_wire_type(ch->type);
      /* Map physical trunk ends independently of signal direction. */
      const char *a=ch->direction==2?ch->destination:ch->source;
      const char *z=ch->direction==2?ch->source:ch->destination;
      unsigned apin=ch->direction==2?ch->destination_pin:ch->source_pin;
      unsigned zpin=ch->direction==2?ch->source_pin:ch->destination_pin;
      const char *apname=NULL,*zpname=NULL;
      for (guint n=0;n<view.count;n++) {
         if (a && *a && view.ids[n] && !strcmp(a,view.ids[n]) &&
             apin<view.nodes[n].port_count)
            apname=view.nodes[n].ports[apin].name;
         if (z && *z && view.ids[n] && !strcmp(z,view.ids[n]) &&
             zpin<view.nodes[n].port_count)
            zpname=view.nodes[n].ports[zpin].name;
      }
      gchar *an=apname && *apname?g_strdup_printf("%s:%s",a,apname):g_strdup(a?a:"");
      gchar *zn=zpname && *zpname?g_strdup_printf("%s:%s",z,zpname):g_strdup(z?z:"");
      rrui_gtk_wire_line(text,i+1,type,an,zn);
      g_free(an); g_free(zn);
   }
   server_audio_view_clear(&view);
   if (!t->circuits) g_string_append(text,"No assigned circuits\n");
   return g_string_free(text,FALSE);
}
static gchar *audio_edge_hover_details(const server_audio_view_t *v,guint i) {
   if (!v || i>=v->edge_count) return NULL;
   const rr_gtk_graph_edge_t *e=&v->edges[i];
   if (e->from>=v->count || e->to>=v->count) return NULL;
   guint base=audio_trunk_base();
   const guint trunk_end=base+(audio_document?audio_document->trunk_count*2u:0u);
   if ((e->from>=base && e->from<trunk_end) ||
       (e->to>=base && e->to<trunk_end))
      return audio_trunk_hover_details(((e->from>=base && e->from<trunk_end?e->from:e->to)-base)/2u);
   const rr_gtk_graph_node_t *a=&v->nodes[e->from],*z=&v->nodes[e->to];
   const rr_gtk_graph_port_t *ap=e->exact_ports && e->from_port<a->port_count?
      &a->ports[e->from_port]:audio_wire_port(a,TRUE,e->src_pin==RR_GTK_GRAPH_PIN_RIGHT);
   const rr_gtk_graph_port_t *zp=e->exact_ports && e->to_port<z->port_count?
      &z->ports[e->to_port]:audio_wire_port(z,FALSE,e->dst_pin==RR_GTK_GRAPH_PIN_RIGHT);
   const char *an=v->ids[e->from]?v->ids[e->from]:a->title;
   const char *zn=v->ids[e->to]?v->ids[e->to]:z->title;
   GString *text=g_string_new(NULL);
   g_string_append_printf(text,"%s\nA: %s%s%s\nZ: %s%s%s",
      audio_wire_kind_name(e,ap),an?an:"?",
      ap&&ap->name?" / ":"",ap&&ap->name?ap->name:"",
      zn?zn:"?",zp&&zp->name?" / ":"",zp&&zp->name?zp->name:"");
   return g_string_free(text,FALSE);
}
static gboolean rig_group_set_tooltip(GtkTooltip *tip,guint index) {
   if (!audio_rigs || index>=audio_rigs->len) return FALSE;
   const rr_server_audio_rig_view_t *rig=g_ptr_array_index(audio_rigs,index);
   const rr_rig_group_info_t *info=rig_group_info(rig);
   if (!info) return FALSE;
   gchar *details=g_strdup_printf("Rig group: %s\nScript name: %s%s%s",
      info->label,info->name,info->description[0]?"\n":"",info->description);
   gtk_tooltip_set_text(tip,details);
   g_free(details);
   return TRUE;
}
/* The visible labels are compact; hover shows exact backend identities,
 * configuration and individual pin direction/type. No remote data is edited. */
static gboolean audio_canvas_tooltip(GtkWidget *widget, gint px, gint py, gboolean keyboard, GtkTooltip *tip, gpointer user) {
   (void)widget;
   (void)user;
   if (keyboard || !audio_loaded) {
      return FALSE;
   }
   server_audio_view_t graph;
   server_audio_view_build(&graph);
   rr_gtk_graph_hit_t hit;
   gboolean found = rr_gtk_graph_hit(graph.nodes, graph.count, px / audio_zoom, py / audio_zoom, 11., &hit);
   if (found && audio_document && hit.node>=audio_trunk_base() &&
       hit.node<audio_trunk_base()+audio_document->trunk_count*2u) {
      gchar *details=audio_trunk_hover_details((hit.node-audio_trunk_base())/2u);
      if (details) rrui_gtk_wire_tooltip(tip,details);
      g_free(details);
      server_audio_view_clear(&graph);
      return TRUE;
   }
   if (!found) {
      const double x=px/audio_zoom, y=py/audio_zoom;
      gint group=audio_rig_group_at(&graph,x,y,NULL,2);
      if (group>=0) {
         gboolean ok=rig_group_set_tooltip(tip,(guint)group);
         server_audio_view_clear(&graph);
         return ok;
      }
      gint wire=audio_wire_hit_mode(&graph,px/audio_zoom,py/audio_zoom,TRUE);
      if (wire>=0) {
         gchar *details=audio_edge_hover_details(&graph,(guint)wire);
         gboolean ok=details!=NULL;
         if (details) rrui_gtk_wire_tooltip(tip,details);
         g_free(details);
         server_audio_view_clear(&graph);
         return ok;
      }
      group=audio_rig_group_at(&graph,x,y,NULL,0);
      if (group>=0) {
         gboolean ok=rig_group_set_tooltip(tip,(guint)group);
         server_audio_view_clear(&graph);
         return ok;
      }
   }
   if (found) {
      const rr_gtk_graph_node_t *node = &graph.nodes[hit.node];
      const char *pin_name = "", *direction = "", *signal = "";
      if (hit.on_port && hit.port < node->port_count) {
         const rr_gtk_graph_port_t *port = &node->ports[hit.port];
         pin_name = port->name ? port->name : "";
         direction = port->output ? "OUT" : "IN";
         signal = port->signal == RR_GTK_GRAPH_SIGNAL_AUDIO ? "PCM" : port->signal == RR_GTK_GRAPH_SIGNAL_NUMBER ? "number" : "boolean";
      }
      gchar *details = g_strdup_printf("%s\n%s\n%s%s%s%s%s", node->title ? node->title : "", graph.ids[hit.node] ? graph.ids[hit.node] : "",
                                       graph.details[hit.node] ? graph.details[hit.node] : "", hit.on_port ? "\n" : "", pin_name, hit.on_port ? " — " : "",
                                       hit.on_port ? (direction) : "");
      if (details) {
         if (hit.on_port) {
            gchar *with_type = g_strdup_printf("%s (%s)", details, signal);
            gtk_tooltip_set_text(tip, with_type);
            g_free(with_type);
         } else {
            gtk_tooltip_set_text(tip, details);
         }
      }
      g_free(details);
   }
   server_audio_view_clear(&graph);
   return found;
}
static gboolean audio_canvas_key_action(GtkWidget *widget, GdkEventKey *event, gpointer user) {
   (void)widget;
   (void)user;
   const rrui_gtk_patch_key_action_t shortcut =
      rrui_gtk_patch_key_action(event);
   if (shortcut == RRUI_GTK_PATCH_KEY_UNDO ||
       shortcut == RRUI_GTK_PATCH_KEY_REDO) {
      const gboolean redo = shortcut == RRUI_GTK_PATCH_KEY_REDO;
      /* Graph history wins; annotation history is the fallback. */
      if (audio_loaded && audio_history_step(redo)) return TRUE;
      if (server_annotations_visible && server_marks &&
          rr_marks_history(server_marks,redo)) {
         server_marks_save();
         return TRUE;
      }
      return FALSE;
   }
   if (server_annotations_visible && server_marks &&
       (event->keyval == GDK_KEY_Delete ||
        event->keyval == GDK_KEY_BackSpace) &&
       server_marks->tool == RR_MARK_SELECT &&
       rr_marks_delete_selected(server_marks)) {
      server_marks_save();
      return TRUE;
   }
   if ((event->keyval == GDK_KEY_Delete ||
        event->keyval == GDK_KEY_BackSpace) && audio_loaded && audio_rigs) {
      guint candidate = G_MAXUINT, selected_count = 0;
      for (guint i = 0; i < audio_rigs->len * SB_COUNT; i++) {
         if (!audio_selected_nodes[i]) {
            continue;
         }
         selected_count++;
         if (i % SB_COUNT == SB_RIG) {
            candidate = i / SB_COUNT;
         }
      }
      if (selected_count == 1 && candidate != G_MAXUINT) {
         audio_delete_rig(candidate);
         return TRUE;
      }
   }
   if (shortcut == RRUI_GTK_PATCH_KEY_SELECT_ALL) {
      memset(audio_selected_nodes,0,sizeof(audio_selected_nodes));
      if (audio_loaded && audio_rigs) {
         server_audio_view_t view;
         server_audio_view_build(&view);
         for (guint n = 0; n < MIN(view.count,
                                     G_N_ELEMENTS(audio_selected_nodes)); n++)
            audio_selected_nodes[n] = !view.nodes[n].hidden;
         server_audio_view_clear(&view);
      }
      if (server_marks) {
         for (guint i = 0; i < server_marks->items->len; i++) {
            RRMark *mark = g_ptr_array_index(server_marks->items, i);
            mark->selected = TRUE;
         }
      }
   } else if (shortcut == RRUI_GTK_PATCH_KEY_CANCEL) {
      g_clear_pointer(&audio_group_controller,rrui_patch_group_free);
      audio_drag_node = -1;
      audio_wire_armed = FALSE;
      audio_drag_source = audio_drag_target = -1;
      memset(audio_selected_nodes,0,sizeof(audio_selected_nodes));
   } else return FALSE;
   gtk_widget_queue_draw(audio_canvas);
   return TRUE;
}

typedef struct {
   const char *id,*label,*keys;
   guint keyval,modifiers;
} srvrouting_hotkey_t;
static srvrouting_hotkey_t srvrouting_hotkeys[]={
   {"srvrouting.select_all","SrvRouting: Select all","_^A",GDK_KEY_a,GDK_CONTROL_MASK|GDK_SHIFT_MASK},
   {"srvrouting.cancel","SrvRouting: Cancel selection","Escape",GDK_KEY_Escape,0},
   {"srvrouting.undo","SrvRouting: Undo","^Z",GDK_KEY_z,GDK_CONTROL_MASK},
   {"srvrouting.redo","SrvRouting: Redo","_^Z;^Y;_^Y",GDK_KEY_z,GDK_CONTROL_MASK|GDK_SHIFT_MASK},
   {"srvrouting.delete","SrvRouting: Delete selection","Delete;BackSpace",GDK_KEY_Delete,0}
};
static bool srvrouting_hotkey_handler(const char *id,void *input,void *data) {
   (void)id; (void)input;
   if (!audio_canvas || !gtk_widget_has_focus(audio_canvas)) return false;
   const srvrouting_hotkey_t *binding=data;
   GdkEventKey action={.type=GDK_KEY_PRESS,.keyval=binding->keyval,.state=binding->modifiers};
   return audio_canvas_key_action(audio_canvas,&action,NULL);
}
static void srvrouting_hotkeys_register(void) {
   static gboolean registered;
   if (registered) return;
   registered=TRUE;
   for(unsigned i=0;i<G_N_ELEMENTS(srvrouting_hotkeys);i++) {
      srvrouting_hotkey_t *b=&srvrouting_hotkeys[i];
      rr_hotkey_register(b->id,b->label,b->keys,"^main/SrvRouting$",NULL,srvrouting_hotkey_handler,b);
   }
}
static gboolean audio_canvas_key(GtkWidget *widget,GdkEventKey *event,gpointer unused) {
   (void)unused;
   return gtk_hotkey_dispatch_canvas(widget,event);
}

static void audio_zoom_changed(GtkRange *range, gpointer user) {
   (void)user;
   audio_zoom = gtk_range_get_value(range);
   audio_size_canvas();
}
static void audio_zoom_step(GtkButton *button, gpointer direction) {
   (void)button;
   gtk_range_set_value(GTK_RANGE(audio_zoom_slider),
                       rrui_gtk_patch_zoom_step(audio_zoom,GPOINTER_TO_INT(direction)));
}
static void audio_zoom_reset(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   gtk_range_set_value(GTK_RANGE(audio_zoom_slider), 1.);
   if (audio_scroller) {
      GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(
         GTK_SCROLLED_WINDOW(audio_scroller));
      GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(
         GTK_SCROLLED_WINDOW(audio_scroller));
      gtk_adjustment_set_value(h,gtk_adjustment_get_lower(h));
      gtk_adjustment_set_value(v,gtk_adjustment_get_lower(v));
   }
}
/* Use Routing's wheel semantics and preserve the graph point under the
 * mouse when the server canvas is resized by zoom. */
static gboolean audio_canvas_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer unused) {
   (void)widget;
   (void)unused;
   if (!audio_scroller) return FALSE;
   const rrui_gtk_patch_scroll_t scroll = rrui_gtk_patch_scroll_parse(event);
   if (scroll.mode == RRUI_GTK_PATCH_SCROLL_IGNORE) return FALSE;
   GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   if (scroll.mode == RRUI_GTK_PATCH_SCROLL_PAN) {
      audio_patch_read_view();
      rrui_patch_scroll(&audio_patch_view,
          scroll.dx * gtk_adjustment_get_step_increment(h) * 3.,
          scroll.dy * gtk_adjustment_get_step_increment(v) * 3.);
      audio_patch_apply_view();
      return TRUE;
   }
   const double px = event->x - gtk_adjustment_get_value(h);
   const double py = event->y - gtk_adjustment_get_value(v);
   const double gx = event->x / MAX(.10,audio_zoom);
   const double gy = event->y / MAX(.10,audio_zoom);
   gtk_range_set_value(GTK_RANGE(audio_zoom_slider),
      rrui_gtk_patch_zoom_clamp(audio_zoom * scroll.factor));
   gtk_adjustment_set_value(h,CLAMP(gx * audio_zoom - px,
      gtk_adjustment_get_lower(h),
      MAX(gtk_adjustment_get_lower(h),
          gtk_adjustment_get_upper(h)-gtk_adjustment_get_page_size(h))));
   gtk_adjustment_set_value(v,CLAMP(gy * audio_zoom - py,
      gtk_adjustment_get_lower(v),
      MAX(gtk_adjustment_get_lower(v),
          gtk_adjustment_get_upper(v)-gtk_adjustment_get_page_size(v))));
   return TRUE;
}
static void server_obstacle_mode_changed(GtkComboBox *combo, gpointer unused) {
   (void)unused;
   const char *id = gtk_combo_box_get_active_id(combo);
   audio_obstacle_mode = id && !strcmp(id, "glide") ? 0 : id && !strcmp(id, "shove") ? 1 : 2;
   rrclient_database_setting_set("ui.patchbay.panning.obstacle-mode", audio_obstacle_mode == 0 ? "glide" : audio_obstacle_mode == 1 ? "shove" : "hybrid");
}
static void server_push_resistance_changed(GtkSpinButton *spin, gpointer unused) {
   (void)unused;
   audio_push_threshold = gtk_spin_button_get_value(spin);
   char value[24];
   g_snprintf(value, sizeof(value), "%.0f", audio_push_threshold);
   rrclient_database_setting_set("ui.patchbay.panning.push-threshold", value);
}
static void server_edge_scroll_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   audio_edge_scroll_enabled = gtk_toggle_button_get_active(toggle);
   rrclient_database_setting_set("ui.patchbay.panning.enabled", audio_edge_scroll_enabled ? "1" : "0");
}
static void server_reset_view(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_scroller) {
      return;
   }
   GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(audio_scroller));
   gtk_adjustment_set_value(h, gtk_adjustment_get_lower(h));
   gtk_adjustment_set_value(v, gtk_adjustment_get_lower(v));
}
static void audio_snap_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   audio_snap_enabled = gtk_toggle_button_get_active(button);
}
static void server_auto_place_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   server_auto_place_enabled = gtk_toggle_button_get_active(button);
   rrclient_database_setting_set(SERVER_AUTO_PLACE_KEY, server_auto_place_enabled ? "true" : "false");
}
static void server_live_apply_changed(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   const gboolean enabled = gtk_toggle_button_get_active(toggle);
   if (enabled) {
      rrui_confirm_spec_t prompt = {
         .title = "Enable live server patchbay edits",
         .summary = "Apply and persist each SrvRouting edit automatically after a short pause",
         .impact = "Hardware capture/playback changes may reopen sound devices and briefly interrupt audio. "
                   "All changes remain revision-checked and authorized by rrserver; TX/PTT safety checks remain active. "
                   "Undo/Redo creates a new server revision rather than changing another administrator's history.",
         .target = audio_profile,
         .required_role = "owner or superadmin",
         .confirmation = "LIVE",
         .severity = RRUI_CONFIRM_PRIVILEGED
      };
      if (!audio_loaded || !audio_editable || !rr_gtk_confirm_operation(NULL, &prompt)) {
         gtk_toggle_button_set_active(toggle, FALSE);
         return;
      }
   }
   audio_live_apply_enabled = enabled;
   audio_live_last_edit_us = enabled && audio_dirty ? g_get_monotonic_time() : 0;
   if (audio_status) audio_status_set(
       enabled ? "Live Apply enabled. Edits are debounced, revision-checked, and saved automatically."
               : "Live Apply disabled. Changes remain staged until APPLY.");
}
static void server_auto_route_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   server_auto_route_enabled = gtk_toggle_button_get_active(button);
   rrclient_database_setting_set(SERVER_AUTO_ROUTE_KEY, server_auto_route_enabled ? "true" : "false");
}
static void audio_wire_sag_changed(GtkSpinButton *spin, gpointer unused) {
   (void)unused;
   rr_gtk_routing_wire_sag_set(gtk_spin_button_get_value(spin));
}
/* Reuse the exact same graph geometry and edge topology that the shared
 * renderer paints. AUTO is a placement action only: never touch PCM cables,
 * PTT privileges, engine settings or modem routing. */
static void server_rackbay_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   server_rackbay_view = gtk_toggle_button_get_active(button);
   rrclient_database_setting_set("server.audio.rackbay-view", server_rackbay_view ? "true" : "false");
   if (audio_canvas) {
      gtk_widget_queue_draw(audio_canvas);
   }
}
static void server_show_inactive_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   server_show_inactive_blocks = gtk_toggle_button_get_active(button);
   rrclient_database_setting_set(SERVER_SHOW_INACTIVE_KEY, server_show_inactive_blocks ? "true" : "false");
   if (audio_canvas)
      gtk_widget_queue_draw(audio_canvas);
}
static void audio_auto_layout(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_loaded || !audio_editable || !audio_document) {
      return;
   }
   server_audio_view_t view;
   server_audio_view_build(&view);
   rr_gtk_graph_auto_layout(view.nodes, view.count, view.edges, view.edge_count, 125., 96.);
   const guint rigs = audio_rigs ? audio_rigs->len : 0;
   const guint modems = audio_modems ? audio_modems->len : 0;
   const guint card_base = audio_capture_base();
   for (guint i = 0; i < view.count; i++) {
      if (view.nodes[i].hidden) {
         continue;
      }
      const double x = view.nodes[i].x, y = view.nodes[i].y;
      if (i < rigs * SB_COUNT) {
         const guint rig_index = i / SB_COUNT, slot = i % SB_COUNT;
         const rr_server_audio_rig_view_t *item = g_ptr_array_index(audio_rigs, rig_index);
         rr_audio_route_rig_t *rig = audio_edit_override(item->id);
         if (!rig) {
            continue;
         }
         rig->placed[slot] = true;
         rig->x[slot] = x;
         rig->y[slot] = y;
      } else if (i < rigs * SB_COUNT + modems) {
         const rr_server_audio_modem_view_t *item = g_ptr_array_index(audio_modems, i - rigs * SB_COUNT);
         if (item->is_sdr) {
            rr_audio_route_sdr_t *sdr = rr_audio_route_document_sdr(audio_document, item->name, true);
            if (sdr) {
               sdr->placed[0] = true;
               sdr->x[0] = x;
               sdr->y[0] = y;
            }
         } else {
            rr_audio_route_modem_t *modem = rr_audio_route_document_modem(audio_document, item->rig_uuid, item->name, true);
            if (modem) {
               modem->placed = true;
               modem->x = x;
               modem->y = y;
            }
         }
      } else if (i < card_base) {
         guint modem_index = 0, part = 0;
         if (audio_sdr_node(i, &modem_index, &part)) {
            const rr_server_audio_modem_view_t *item = g_ptr_array_index(audio_modems, modem_index);
            rr_audio_route_sdr_t *sdr = rr_audio_route_document_sdr(audio_document, item->name, true);
            if (sdr && part < RR_AUDIO_ROUTE_SDR_BLOCKS) {
               sdr->placed[part] = true;
               sdr->x[part] = x;
               sdr->y[part] = y;
            }
         }
      } else if (i - card_base < audio_document->capture_count) {
         rr_audio_route_capture_node_t *card = &audio_document->captures[i - card_base];
         card->x = x;
         card->y = y;
         if (card->sink_ref && card->sink_ref <= audio_document->sink_count) {
            rr_audio_route_sink_node_t *sink = &audio_document->sinks[card->sink_ref - 1];
            sink->x = x;
            sink->y = y;
         }
      }
   }
   server_audio_view_clear(&view);
   audio_dirty = TRUE;
   audio_size_canvas();
   if (audio_status) {
      audio_status_set( "Connected blocks arranged left-to-right with wire clearance. "
                                                  "APPLY to save positions.");
   }
}
/* The remote graph is owned by rrserver, but its device invalidations
 * must not be pushed when the SrvRouting page is not visible. */
static char audio_subscribed_profile[128];
static char audio_subscribed_owner[37];
/* Unsubscribe from the ORIGINAL owner, even if the dropdown has already
 * switched to another node on the same transport profile. */
static gboolean audio_subscription_command(const char *profile, const char *owner,
                                           const char *command, const char *rate) {
   dict *fields = dict_new();
   if (!fields) {
      return FALSE;
   }
   if (owner && *owner) {
      dict_add(fields, "mesh.owner", owner);
   }
   gboolean sent = gtk_admin_command_event(NULL, profile, command,
                                           rate ? rate : "", NULL, fields);
   dict_free(fields);
   return sent;
}
static void audio_status_rate_timer_cancel(void) {
   if (audio_status_rate_timer) {
      g_source_remove(audio_status_rate_timer);
      audio_status_rate_timer = 0;
   }
}
static void audio_view_subscription(const char *profile) {
   const char *owner = profile && *profile ? routing_mesh_owner() : "";
   if (!g_strcmp0(profile, audio_subscribed_profile) &&
       !g_strcmp0(owner, audio_subscribed_owner)) {
      return;
   }
   audio_status_rate_timer_cancel();
   if (*audio_subscribed_profile) {
      (void)audio_subscription_command(audio_subscribed_profile,
             audio_subscribed_owner, "audio-routing-unsubscribe", "");
   }
   audio_subscribed_profile[0] = audio_subscribed_owner[0] = 0;
   if (profile && *profile) {
      char rate[G_ASCII_DTOSTR_BUF_SIZE];
      g_ascii_dtostr(rate, sizeof(rate), audio_status_hz);
      if (audio_subscription_command(profile, owner, "audio-routing-subscribe", rate)) {
         g_strlcpy(audio_subscribed_profile, profile, sizeof(audio_subscribed_profile));
         g_strlcpy(audio_subscribed_owner, owner, sizeof(audio_subscribed_owner));
      }
   }
}
static gboolean audio_status_rate_send(gpointer user) {
   (void)user;
   audio_status_rate_timer = 0;
   if (!*audio_subscribed_profile || !audio_canvas || !gtk_widget_get_mapped(audio_canvas) ||
       g_strcmp0(selected(), audio_subscribed_profile) ||
       g_strcmp0(routing_mesh_owner(), audio_subscribed_owner)) {
      return G_SOURCE_REMOVE;
   }
   char rate[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_dtostr(rate, sizeof(rate), audio_status_hz);
   (void)audio_subscription_command(audio_subscribed_profile, audio_subscribed_owner,
                                     "audio-routing-subscribe", rate);
   return G_SOURCE_REMOVE;
}
static void audio_status_rate_changed(GtkRange *range, gpointer user) {
   (void)user;
   audio_status_hz = CLAMP(gtk_range_get_value(range), .1, 5.);
   char rate[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_dtostr(rate, sizeof(rate), audio_status_hz);
   rrclient_database_setting_set(SERVER_STATUS_HZ_KEY, rate);
   if (GTK_IS_LABEL(audio_status_rate_note)) {
      char label[96];
      g_snprintf(label, sizeof(label), "Live status: %.1f Hz (%.1f s), only while tab is open",
                 audio_status_hz, 1. / audio_status_hz);
      gtk_label_set_text(GTK_LABEL(audio_status_rate_note), label);
   }
   /* Don't send a subscribe command for every mouse-motion event. Only
    * one compact rate change after the slider settles, and never hidden. */
   audio_status_rate_timer_cancel();
   if (*audio_subscribed_profile)
      audio_status_rate_timer = g_timeout_add(300, audio_status_rate_send, NULL);
}
static gboolean audio_status_runtime_result(const char *action, dict *row, const char *profile) {
   if (!row || !audio_rigs || !audio_canvas || !gtk_widget_get_mapped(audio_canvas) ||
       !audio_loaded || !*audio_subscribed_profile ||
       g_strcmp0(profile, audio_subscribed_profile) ||
       g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile))
      return TRUE;
   const char *id = dict_get(row, "id", "");
   const char *rx = dict_get(row, "capture_runtime", "");
   const char *tx = dict_get(row, "playback_runtime", "");
   if (g_strcmp0(action, "status-rig") || !*id || strlen(id) >= 64 ||
       (strcmp(rx, "ready") && strcmp(rx, "opening") && strcmp(rx, "failed") && strcmp(rx, "unwired")) ||
       (strcmp(tx, "ready") && strcmp(tx, "opening") && strcmp(tx, "failed") && strcmp(tx, "unwired")))
      return TRUE;
   for (guint i = 0; i < audio_rigs->len; i++) {
      rr_server_audio_rig_view_t *rig = g_ptr_array_index(audio_rigs, i);
      if (strcmp(rig->id, id)) continue;
      if (strcmp(rig->capture_runtime, rx) || strcmp(rig->playback_runtime, tx)) {
         Log(LOG_INFO, "gtk.server-routing",
             "SrvRouting [%s] rig %s live state changed: capture=%s playback=%s",
             audio_profile, rig->alias, rx, tx);
         g_strlcpy(rig->capture_runtime, rx, sizeof(rig->capture_runtime));
         g_strlcpy(rig->playback_runtime, tx, sizeof(rig->playback_runtime));
         gtk_widget_queue_draw(audio_canvas);
      }
      break;
   }
   return TRUE;
}
static void audio_fetch(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   audio_fetch_stop();
   ++audio_fetch_serial;
   audio_pending_stop(NULL);
   /* Explicit refresh/server switching supersedes any pending automatic
    * SDR inventory-only refresh; never misapply its stale draft flag. */
   audio_sdr_refresh_preserve_draft = FALSE;
   const char *profile = selected();
   if (!*profile) {
      return;
   }
   if (audio_canvas && gtk_widget_get_mapped(audio_canvas))
      audio_view_subscription(profile);
   if (audio_dirty && audio_loaded && !g_strcmp0(profile, audio_profile)) {
      rrui_confirm_spec_t prompt = {.title = "Discard staged server routing?",
                                    .summary = "Refreshing reloads the live server graph and discards unapplied changes.",
                                    .impact = "Unsaved block positions and cable changes will be lost.",
                                    .target = audio_profile,
                                    .required_role = "owner or superadmin",
                                    .confirmation = "DISCARD",
                                    .severity = RRUI_CONFIRM_PRIVILEGED};
      if (!rr_gtk_confirm_operation(NULL, &prompt)) {
         return;
      }
   }
   if (server_marks && *audio_profile) {
      server_marks_save();
   }
   g_strlcpy(audio_profile, profile, sizeof(audio_profile));
   g_strlcpy(audio_owner, routing_mesh_owner(), sizeof(audio_owner));
   server_marks_reload();
   audio_loaded = FALSE;
   audio_editable = FALSE;
   audio_add_controls_update();
   audio_revision = 0;
   audio_dirty = FALSE;
   audio_drag_node = audio_drag_source = audio_drag_target = -1;
   audio_panning = FALSE;
   g_clear_pointer(&audio_document, g_free);
   g_clear_pointer(&audio_applied_devices, g_free);
   audio_rigs_clear();
   audio_devices_clear();
   audio_devices_pending = FALSE;
   audio_devices_refresh_after_pending = FALSE;
   gtk_widget_set_sensitive(audio_save_button, FALSE);
   srvgpio_refresh();
   if (routing_admin_command_event(audio_status, profile, "audio-routing-get", "", NULL, NULL)) {
      g_strlcpy(audio_fetch_profile, audio_profile, sizeof(audio_fetch_profile));
      g_strlcpy(audio_fetch_owner, audio_owner, sizeof(audio_fetch_owner));
      audio_fetch_timer = g_timeout_add_seconds(15, audio_fetch_timed_out,
                                                 GUINT_TO_POINTER(audio_fetch_serial));
      audio_status_set("Loading live server PCM graph…");
   } else {
      audio_profile[0] = 0;
      audio_status_set( "Unable to request server routing");
   }
}

/* SDR configuration is asynchronous. Refresh on the server's confirmed
 * saved/removed event, not on the optimistic dialog submit. */
static void audio_sdr_refresh_graph(void) {
   if (!audio_loaded || !*audio_profile || g_strcmp0(selected(), audio_profile)) {
      return;
   }
   if (!audio_dirty) {
      audio_fetch(NULL, NULL);
      return;
   }
   /* Do not discard unsaved graph edits just because a receiver was added.
    * Fetch the authoritative device/worker inventory while preserving the
    * draft graph. The ordinary APPLY button remains responsible
    * for saving that draft with its original revision. */
   audio_sdr_refresh_preserve_draft = TRUE;
   audio_modems_clear();
   if (!routing_admin_command_event(audio_status, audio_profile, "audio-routing-get", "", NULL, NULL)) {
      audio_sdr_refresh_preserve_draft = FALSE;
      audio_status_set( "SDR saved, but the graph inventory could not be refreshed.");
   }
}

/* A deliberately inert RustyScript-style patchbay snapshot. Do not execute
 * imported code: only this exact declarative call and a strict base64
 * payload are accepted, then the existing graph parser validates content.
 * This keeps exported snapshots readable/editable in script tooling without
 * granting file imports the privileges of arbitrary scripts. */
gchar *rr_gtk_patchbay_script_export(const char *kind, const char *snapshot) {
   if (!kind || !snapshot) {
      return NULL;
   }
   gchar *encoded = g_base64_encode((const guchar *)snapshot, strlen(snapshot));
   gchar *source = g_strdup_printf("// RustyRig patchbay snapshot v1; data is base64, never evaluated.\n"
                                   "patchbay.snapshot(\"%s\", \"%s\");\n",
                                   kind, encoded);
   g_free(encoded);
   return source;
}
gchar *rr_gtk_patchbay_script_import(const char *kind, const char *source) {
   if (!kind || !source || strlen(source) > 262144) {
      return NULL;
   }
   const gchar *prefix = "// RustyRig patchbay snapshot v1; data is base64, never evaluated.\n";
   if (!g_str_has_prefix(source, prefix)) {
      return NULL;
   }
   const char *call = source + strlen(prefix);
   const char *head = "patchbay.snapshot(\"";
   if (!g_str_has_prefix(call, head)) {
      return NULL;
   }
   const char *start = call + strlen(head);
   const char *between = "\", \"";
   if (strncmp(start, kind, strlen(kind)) || strncmp(start + strlen(kind), between, strlen(between))) {
      return NULL;
   }
   const char *encoded = start + strlen(kind) + strlen(between);
   const char *tail = "\");\n";
   const char *end = strstr(encoded, tail);
   if (!end || end[strlen(tail)] != 0 || end == encoded) {
      return NULL;
   }
   for (const char *p = encoded; p < end; p++) {
      if (!g_ascii_isalnum(*p) && *p != '+' && *p != '/' && *p != '=') {
         return NULL;
      }
   }
   gsize len = (gsize)(end - encoded);
   if (len % 4 || len > 180000) {
      return NULL;
   }
   gchar *base64 = g_strndup(encoded, len);
   gsize size = 0;
   guchar *bytes = g_base64_decode(base64, &size);
   g_free(base64);
   if (!bytes || !size || size > 131072 || memchr(bytes, 0, size)) {
      g_free(bytes);
      return NULL;
   }
   gchar *decoded = g_strndup((const char *)bytes, size);
   g_free(bytes);
   return decoded;
}
gboolean rr_gtk_patchbay_file_dialog(gboolean save, const char *kind, gchar **contents) {
   if (!contents) {
      return FALSE;
   }
   GtkWidget *dialog =
      gtk_file_chooser_dialog_new(save ? "Export patchbay" : "Import patchbay", NULL, save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
                                  "_Cancel", GTK_RESPONSE_CANCEL, save ? "_Export" : "_Import", GTK_RESPONSE_ACCEPT, NULL);
   /* Keep the shared client/server chooser compact on large desktops. */
   gtk_window_set_default_size(GTK_WINDOW(dialog), 720, 480);
   if (save) {
      gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), TRUE);
      gchar *filename = g_strdup_printf("%s.rrs", kind);
      gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), filename);
      g_free(filename);
   }
   GtkFileFilter *filter = gtk_file_filter_new();
   gtk_file_filter_set_name(filter, "RustyScript patchbay snapshot (*.rrs)");
   gtk_file_filter_add_pattern(filter, "*.rrs");
   gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
   gboolean ok = FALSE;
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      gchar *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
      if (filename) {
         if (save) {
            ok = *contents && g_file_set_contents(filename, *contents, -1, NULL);
         } else {
            gsize length = 0;
            gchar *source = NULL;
            if (g_file_get_contents(filename, &source, &length, NULL) && length <= 262144) {
               *contents = source;
               source = NULL;
               ok = TRUE;
            }
            g_free(source);
         }
      }
      g_free(filename);
   }
   gtk_widget_destroy(dialog);
   return ok;
}
static void audio_export_graph(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_loaded || !audio_document) {
      return;
   }
   gchar *snapshot = rr_audio_route_document_format(audio_document);
   gchar *source = rr_gtk_patchbay_script_export("server-audio", snapshot);
   if (source && rr_gtk_patchbay_file_dialog(TRUE, "server-audio", &source)) {
      audio_status_set( "Server PCM graph exported with block positions.");
   } else if (!source) {
      audio_status_set( "Cannot serialize server PCM graph.");
   }
   g_free(source);
   g_free(snapshot);
}
static void audio_import_graph(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_loaded || !audio_editable || !audio_document || g_strcmp0(audio_profile, selected())) {
      return;
   }
   gchar *source = NULL;
   if (!rr_gtk_patchbay_file_dialog(FALSE, "server-audio", &source)) {
      return;
   }
   gchar *snapshot = rr_gtk_patchbay_script_import("server-audio", source);
   g_free(source);
   if (!snapshot) {
      audio_status_set( "Invalid RustyScript PCM snapshot.");
      return;
   }
   rr_audio_route_document_t *staged = g_new0(rr_audio_route_document_t, 1);
   char error[256] = {0};
   gboolean valid = rr_audio_route_document_parse(snapshot, staged, error, sizeof(error));
   g_free(snapshot);
   if (!valid) {
      audio_status_set( error[0] ? error : "Invalid imported PCM graph. Previous graph retained.");
      g_free(staged);
      return;
   }
   g_clear_pointer(&audio_document, g_free);
   audio_document = staged;
   audio_dirty = TRUE;
   audio_size_canvas();
   gtk_widget_queue_draw(audio_canvas);
   audio_status_set( "PCM graph imported and staged. Review wiring; APPLY to save on server.");
}
static void local_export_graph(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   gchar *snapshot = rr_logic_canvas_export();
   gchar *source = rr_gtk_patchbay_script_export("client-control", snapshot);
   if (source && rr_gtk_patchbay_file_dialog(TRUE, "client-control", &source)) {
      set_status("Local control graph exported.");
   }
   g_free(source);
   g_free(snapshot);
}
static void local_import_graph(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   gchar *source = NULL;
   if (!rr_gtk_patchbay_file_dialog(FALSE, "client-control", &source)) {
      return;
   }
   gchar *snapshot = rr_gtk_patchbay_script_import("client-control", source);
   g_free(source);
   if (!snapshot || !rr_control_graph_text_validate(snapshot, NULL)) {
      set_status("Invalid local control graph; existing graph retained.");
   } else if (rr_logic_canvas_import(snapshot)) {
      set_status("Local control graph imported.");
   } else {
      set_status("Local control graph import failed; existing graph retained.");
   }
   g_free(snapshot);
}

static void audio_save(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   if (!audio_loaded || !audio_editable || !audio_document || !*audio_profile || g_strcmp0(selected(), audio_profile)) {
      return;
   }
   if (*audio_pending_kind) return;
   if (!audio_dirty) {
      audio_status_set( "No staged PCM changes to apply.");
      return;
   }
   char *graph = rr_audio_route_document_format(audio_document);
   if (!graph) {
      audio_status_set( "Invalid staged PCM graph");
      return;
   }
   char parse_error[256] = "";
   rr_audio_route_document_t *preflight = g_new0(rr_audio_route_document_t, 1);
   const gboolean valid = rr_audio_route_document_parse(graph, preflight, parse_error, sizeof(parse_error));
   g_free(preflight);
   if (!valid) {
      gchar *message = g_strdup_printf("Invalid staged PCM graph: %s",
                                        parse_error[0] ? parse_error : "document validation failed");
      audio_status_set(message);
      g_free(message);
      g_free(graph);
      return;
   }
   rrui_confirm_spec_t prompt = {.title = "Apply live server routing",
                                 .summary = audio_persistent ? "Apply and persist this server's active PCM patchbay connections"
                                                             : "Apply temporary PCM changes (not saved; reset at restart)",
                                 .impact = "Capture, remote listeners, serial decoders and authorized "
                                           "talkback playback may be connected or disconnected. "
                                           "This does not authorize PTT or transmit.",
                                 .target = audio_profile,
                                 .required_role = "owner or superadmin",
                                 .confirmation = "APPLY",
                                 .severity = RRUI_CONFIRM_PRIVILEGED};
   const gboolean device_change = audio_devices_changed();
   if (device_change && audio_live_apply_dispatch) {
      audio_status_set("Audio device changes staged; click APPLY to confirm and activate.");
      g_free(graph);
      return;
   }
   if (!device_change || rr_gtk_confirm_operation(NULL, &prompt)) {
      char revision[32];
      g_snprintf(revision, sizeof(revision), "%" G_GINT64_FORMAT, audio_revision);
      if (routing_admin_command_event(audio_status, audio_profile, "audio-routing-put", graph, revision, NULL)) {
         audio_history_capture();
         audio_pending_start("routing");
         audio_pending_snapshot = g_strdup(graph);
         audio_status_set( "Applying versioned PCM connections to the live server…");
      }
   }
   g_free(graph);
}
static gboolean audio_result(dict *row, const char *profile) {
   if (!row || !audio_canvas || !*audio_profile || g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile)) {
      return TRUE;
   }
   audio_fetch_stop();
   const char *value = dict_get(row, "data", "");
   const char *rev = dict_get(row, "revision", "0");
   gchar *end = NULL;
   gint64 number = g_ascii_strtoll(rev, &end, 10);
   if (!end || *end || number < 0) {
      return TRUE;
   }
   rr_audio_route_document_t *document = g_new0(rr_audio_route_document_t, 1);
   char error[256] = {0};
   if (!rr_audio_route_document_parse(value, document, error, sizeof(error))) {
      g_free(document);
      audio_status_set( error[0] ? error : "Server returned an unsupported routing graph");
      return TRUE;
   }
   if (audio_sdr_refresh_preserve_draft) {
      audio_sdr_refresh_preserve_draft = FALSE;
      if (audio_dirty) {
         /* The inventory follows this snapshot. Preserve every unsaved
          * cable/position and its base revision; no silent data loss. */
         g_free(document);
         audio_size_canvas();
         audio_status_set( "SDR blocks updating; unsaved routing edits preserved.");
         return TRUE;
      }
   }
   /* An Apply acknowledgement is not permission to overwrite edits
    * made after the request was sent. Keep the newer draft, but accept
    * the authoritative revision so its next CAS save can proceed. */
   g_free(audio_applied_devices);
   audio_applied_devices = g_new(rr_audio_route_document_t, 1);
   *audio_applied_devices = *document;
   const gboolean saved_reply = !g_strcmp0(dict_get(row, "saved", "false"), "true");
   if (saved_reply && audio_pending_snapshot && audio_dirty && audio_document) {
      char *current = rr_audio_route_document_format(audio_document);
      const gboolean newer = current && strcmp(current, audio_pending_snapshot);
      g_free(current);
      if (newer) {
         g_free(document);
         audio_revision = number;
         audio_pending_stop("routing");
         gchar *revision_label = g_strdup_printf("Revision: %" G_GINT64_FORMAT, audio_revision);
         gtk_label_set_text(GTK_LABEL(audio_revision_label), revision_label);
         g_free(revision_label);
         audio_status_set(
                            "Server applied earlier revision; newer local edits preserved. Click APPLY again to send them.");
         return TRUE;
      }
   }
   /* An authoritative graph refresh invalidates frozen drag indices. */
   server_audio_motion_clear();
   g_clear_pointer(&audio_group_controller, rrui_patch_group_free);
   audio_drag_node = -1;
   g_clear_pointer(&audio_document, g_free);
   audio_document = document;
   audio_page_fill(audio_active_page);
   server_marks_reload();
   const gint64 previous_revision = audio_revision;
   audio_revision = number;
   audio_wire_armed = FALSE;
   audio_drag_source = audio_drag_target = -1;
   audio_editable = !g_strcmp0(dict_get(row, "writable", "false"), "true");
   audio_persistent = !g_strcmp0(dict_get(row, "persistent", "true"), "true");
   audio_loaded = TRUE;
   audio_add_controls_update();
   audio_dirty = FALSE;
   /* Preserve Undo/Redo across acknowledged live commits. If a different
    * administrator supplied a new snapshot, start a fresh history instead
    * of silently merging incompatible timelines. */
   char *current_history_text = rr_audio_route_document_format(audio_document);
   const gboolean same_history = current_history_text && audio_history_ready &&
      audio_history.states->len &&
      !strcmp(g_ptr_array_index(audio_history.states, audio_history.current), current_history_text);
   g_free(current_history_text);
   if (!same_history) audio_history_reset();
   if (!audio_history_timer_started) {
      audio_history_timer_started = TRUE;
      g_timeout_add(250, audio_history_tick, NULL);
   }
   gtk_widget_set_sensitive(audio_save_button, audio_editable);
   gchar *label = g_strdup_printf("Revision: %" G_GINT64_FORMAT, audio_revision);
   gtk_label_set_text(GTK_LABEL(audio_revision_label), label);
   g_free(label);
   audio_size_canvas();
   const gboolean saved = !g_strcmp0(dict_get(row, "saved", "false"), "true");
   const gboolean applied = !g_strcmp0(dict_get(row, "applied", "true"), "true");
   /* A successful PUT returns a saved snapshot. Also clear a pending
    * Apply when a newer authoritative revision arrives via subscription:
    * another valid snapshot must not leave a stale timeout running. */
   if (saved || (*audio_pending_kind && !strcmp(audio_pending_kind, "routing") && number > previous_revision))
      audio_pending_stop("routing");
   const char *warning = dict_get(row, "warning", "");
   if (saved && (!applied || *warning) && audio_live_apply_enabled &&
       GTK_IS_TOGGLE_BUTTON(server_live_apply_toggle))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_live_apply_toggle), FALSE);
   audio_status_set(
                      saved && (!applied || *warning) ? (*warning ? warning : "Routing persisted but not active; see rrserver logs.")
                    : saved ? (audio_persistent ? "Server PCM graph applied and saved (SQLite)." : "Temporary server PCM graph applied.")
                    : !audio_editable ? "Server PCM routing read-only; owner/superadmin required"
                    : audio_persistent ? "Live server routing loaded. Drag pins; APPLY persists to SQLite."
                                       : "File-managed server: live routing edits are temporary and will reset at restart.");
   /* Every successful server graph load also requests that same server's
    * RustyAxe device inventory. Add → Sound Card must not require opening
    * a separate admin dialog first, and disconnected profiles must not leak
    * previously discovered device names into the picker. */
   if (!audio_devices_pending && !audio_devices_ready) {
      audio_devices_fetch(NULL, NULL);
   }
   return TRUE;
}

/* A connection profile is a transport, never a mesh server identity. */
typedef struct {
   char profile[128];
   char owner[37];
   char label[240];
} routing_mesh_node_t;
static GPtrArray *routing_mesh_nodes;
static GHashTable *routing_mesh_request_times;
static GtkWidget *routing_page_widget;
static const routing_mesh_node_t *routing_mesh_selected(void) {
   if (!server_entry) {
      return NULL;
   }
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(server_entry));
   if (!GTK_IS_ENTRY(entry) || !routing_mesh_nodes) {
      return NULL;
   }
   const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
   for (guint i = 0; i < routing_mesh_nodes->len; i++) {
      const routing_mesh_node_t *item = g_ptr_array_index(routing_mesh_nodes, i);
      if (!strcmp(item->label, text)) {
         return item;
      }
   }
   return NULL;
}
static const char *routing_mesh_owner(void) {
   const routing_mesh_node_t *item = routing_mesh_selected();
   return item ? item->owner : "";
}
static gboolean routing_admin_command_event(GtkWidget *label, const char *profile,
                                             const char *command, const char *tail,
                                             const char *target, dict *fields) {
   const char *owner = routing_mesh_owner();
   if (!*owner) {
      return gtk_admin_command_event(label, profile, command, tail, target, fields);
   }
   dict *options = fields ? dict_clone(fields) : dict_new();
   if (!options) {
      return FALSE;
   }
   dict_add(options, "mesh.owner", owner);
   if (g_str_has_prefix(command, "sdr-")) {
      /* SDR has a dedicated protocol family and already knows how to
       * dispatch signed owner-scoped requests across the mesh. */
      dict_add(options, "sdr.owner", owner);
   }
   gboolean sent = gtk_admin_command_event(label, profile, command, tail, target, options);
   dict_free(options);
   return sent;
}
static gboolean server_selector_online(const char *profile);
static void server_selector_refresh(GtkComboBoxText *combo);
static gboolean routing_mesh_nodes_result(const char *action, dict *row, const char *profile);
static void routing_mesh_nodes_request(const char *profile) {
   if (!profile || !*profile || !server_selector_online(profile)) {
      return;
   }
   /* Opening the popup repeatedly must not generate one full mesh
    * enumeration per click on metered/mobile links. */
   if (!routing_mesh_request_times) {
      routing_mesh_request_times = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                         g_free, g_free);
   }
   gint64 now = g_get_monotonic_time();
   gint64 *last = g_hash_table_lookup(routing_mesh_request_times, profile);
   if (last && now - *last < 30 * G_USEC_PER_SEC) {
      return;
   }
   if (gtk_admin_command_event(NULL, profile, "mesh-nodes-list", "", NULL, NULL)) {
      gint64 *when = g_new(gint64, 1);
      *when = now;
      g_hash_table_replace(routing_mesh_request_times, g_strdup(profile), when);
   }
}

/* Both server-facing tabs select an authenticated RustyRig connection,
 * independently of the active chat server. Keep their editable profile entry
 * for manually entered names, but refresh menu choices when connections change.
 * connman retains disconnected sessions, so enumeration alone is not enough. */
static gboolean server_selector_online(const char *profile) {
   if (!profile || !*profile) {
      return FALSE;
   }
   const rrconn_t *connection = rrclient_connection_find(profile);
   return connection && connection->is_ws && connection->authenticated && rrclient_connection_state(profile) > 0;
}
static gboolean routing_mesh_nodes_result(const char *action, dict *row, const char *profile) {
   if (!profile || !*profile) {
      return TRUE;
   }
   if (!routing_mesh_nodes) {
      routing_mesh_nodes = g_ptr_array_new_with_free_func(g_free);
   }
   if (!strcmp(action, "begin")) {
      for (guint i = routing_mesh_nodes->len; i > 0; i--) {
         routing_mesh_node_t *node = g_ptr_array_index(routing_mesh_nodes, i - 1);
         if (!strcmp(node->profile, profile)) {
            g_ptr_array_remove_index(routing_mesh_nodes, i - 1);
         }
      }
   } else if (!strcmp(action, "row") && row && server_selector_online(profile)) {
      const char *owner = dict_get(row, "uuid", "");
      const char *alias = dict_get(row, "alias", owner);
      const char *via = dict_get(row, "via", "");
      if (!g_uuid_string_is_valid(owner) || strlen(alias) > 100 ||
          strlen(profile) >= 128 || !g_utf8_validate(alias, -1, NULL)) {
         return TRUE;
      }
      routing_mesh_node_t *node = g_new0(routing_mesh_node_t, 1);
      g_strlcpy(node->owner, owner, sizeof(node->owner));
      g_strlcpy(node->profile, profile, sizeof(node->profile));
      /* UUID disambiguates duplicate aliases across the mesh. */
      g_snprintf(node->label, sizeof(node->label), "%s [%.*s] ↗ via %s",
                 *alias ? alias : owner, 8, owner, profile);
      g_ptr_array_add(routing_mesh_nodes, node);
      (void)via;
   } else if (!strcmp(action, "end") && GTK_IS_COMBO_BOX_TEXT(server_entry)) {
      server_selector_refresh(GTK_COMBO_BOX_TEXT(server_entry));
   }
   return TRUE;
}
static void server_selector_refresh(GtkComboBoxText *combo) {
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(combo));
   gchar *old = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
   gchar *old_id = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)));
   const char *selected_server = rrclient_selected_server();
   const char *admin_server = gtk_admin_selected_profile();
   const char *preferred = server_selector_online(selected_server) ? selected_server :
                           server_selector_online(admin_server) ? admin_server : NULL;
   gchar *first = NULL, *preserved = NULL;
   /* A connection profile is never presented as the server identity.
    * The node-name was pinned or verified on connection establishment. */
   const guint changed_signal = g_signal_lookup("changed", GTK_TYPE_COMBO_BOX);
   g_signal_handlers_block_matched(combo, G_SIGNAL_MATCH_ID, changed_signal, 0, NULL, NULL, NULL);
   gtk_combo_box_text_remove_all(combo);
   for (unsigned i = 0; i < 1024; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      if (!server_selector_online(profile) || strlen(profile) >= 128) {
         continue;
      }
      const char *name = get_server_property(profile, "server.node-name");
      gchar *label = name && *name ? g_strdup_printf("%s (via %s)", name, profile) :
                       g_strdup_printf("%s (connection profile)", profile);
      gtk_combo_box_text_append(combo, profile, label);
      if (!first) {
         first = g_strdup(profile);
      }
      if (!preserved && (!g_strcmp0(old_id, profile) ||
                         !strcmp(old, label) || !strcmp(old, profile))) {
         preserved = g_strdup(profile);
      }
      g_free(label);
      if (routing_mesh_nodes) {
         for (guint k = 0; k < routing_mesh_nodes->len; k++) {
            const routing_mesh_node_t *node = g_ptr_array_index(routing_mesh_nodes, k);
            if (!strcmp(node->profile, profile)) {
               gtk_combo_box_text_append(combo, node->label, node->label);
               if (!g_strcmp0(old_id, node->label) ||
                   !strcmp(node->label, old)) {
                  g_free(preserved);
                  preserved = g_strdup(node->label);
               }
            }
         }
      }
   }
   /* A staged draft is never redirected to another server on refresh. */
   const gboolean dirty = GTK_WIDGET(combo) == server_entry && audio_dirty;
   const char *wanted = preserved ? preserved :
                        dirty ? NULL : preferred ? preferred : first;
   if (wanted) {
      if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), wanted)) {
         gtk_entry_set_text(GTK_ENTRY(entry), old);
      }
   } else {
      gtk_entry_set_text(GTK_ENTRY(entry), dirty ? old : "");
   }
   const gboolean switched = g_strcmp0(old, gtk_entry_get_text(GTK_ENTRY(entry))) != 0;
   g_signal_handlers_unblock_matched(combo, G_SIGNAL_MATCH_ID, changed_signal, 0, NULL, NULL, NULL);
   if (switched && !preserved) {
      g_signal_emit_by_name(combo, "changed");
   }
   g_free(preserved);
   g_free(old_id);
   g_free(first);
   g_free(old);
}
static void server_selector_request_mesh(void) {
   for (unsigned i = 0; i < 1024; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      routing_mesh_nodes_request(profile);
   }
}
gboolean gtk_server_routing_open_target(const char *profile, const char *owner, const char *label) {
   if (!server_selector_online(profile) || !server_entry || !routing_page_widget ||
       !GTK_IS_COMBO_BOX_TEXT(server_entry) ||
       (owner && *owner && !g_uuid_string_is_valid(owner))) {
      return FALSE;
   }
   /* Preserve drafts: a context-menu jump must never silently discard
    * uncommitted wiring on a different server. */
   if (audio_dirty && (g_strcmp0(profile, audio_profile) ||
                       g_strcmp0(owner ? owner : "", routing_mesh_owner()))) {
      audio_status_set("Apply or discard the staged graph before switching servers.");
      return FALSE;
   }
   if (owner && *owner) {
      if (!routing_mesh_nodes) {
         routing_mesh_nodes = g_ptr_array_new_with_free_func(g_free);
      }
      routing_mesh_node_t *found = NULL;
      for (guint i = 0; i < routing_mesh_nodes->len; i++) {
         routing_mesh_node_t *item = g_ptr_array_index(routing_mesh_nodes, i);
         if (!strcmp(item->profile, profile) && !strcmp(item->owner, owner)) {
            found = item;
            break;
         }
      }
      if (!found) {
         found = g_new0(routing_mesh_node_t, 1);
         g_strlcpy(found->profile, profile, sizeof(found->profile));
         g_strlcpy(found->owner, owner, sizeof(found->owner));
         const char *safe = label && g_utf8_validate(label, -1, NULL) ? label : owner;
         g_snprintf(found->label, sizeof(found->label), "%.*s [%.8s] ↗ via %s",
                    90, safe, owner, profile);
         g_ptr_array_add(routing_mesh_nodes, found);
      }
   }
   server_selector_refresh(GTK_COMBO_BOX_TEXT(server_entry));
   if (owner && *owner) {
      const routing_mesh_node_t *node = NULL;
      for (guint i = 0; i < routing_mesh_nodes->len; i++) {
         const routing_mesh_node_t *candidate = g_ptr_array_index(routing_mesh_nodes, i);
         if (!strcmp(candidate->profile, profile) && !strcmp(candidate->owner, owner)) {
            node = candidate;
            break;
         }
      }
      if (!node || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(server_entry), node->label)) {
         return FALSE;
      }
   } else {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(server_entry), profile);
   }
   /* Traverse nested notebooks from the actual editor widget rather than
    * guessing page numbers or making a duplicate routing editor. */
   for (GtkWidget *child = routing_page_widget; child;) {
      GtkWidget *parent = gtk_widget_get_parent(child);
      if (!parent) {
         break;
      }
      if (GTK_IS_NOTEBOOK(parent)) {
         int index = gtk_notebook_page_num(GTK_NOTEBOOK(parent), child);
         if (index >= 0) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(parent), index);
         }
      }
      child = parent;
   }
   if (audio_canvas && gtk_widget_get_mapped(audio_canvas) &&
       (!audio_loaded || g_strcmp0(audio_profile, selected()))) {
      audio_fetch(NULL, NULL);
   }
   return TRUE;
}
static void server_selector_mapped(GtkWidget *widget, gpointer unused) {
   (void)unused;
   server_selector_refresh(GTK_COMBO_BOX_TEXT(widget));
   server_selector_request_mesh();
}
static void server_selector_popup_notify(GObject *object, GParamSpec *param, gpointer unused) {
   (void)param;
   (void)unused;
   gboolean open = FALSE;
   g_object_get(object, "popup-shown", &open, NULL);
   if (open) {
      server_selector_refresh(GTK_COMBO_BOX_TEXT(object));
      server_selector_request_mesh();
   }
}
GtkWidget *gtk_server_routing_server_selector(void) {
   GtkWidget *combo = gtk_combo_box_text_new_with_entry();
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(combo));
   gtk_entry_set_max_length(GTK_ENTRY(entry), 127);
   gtk_widget_set_tooltip_text(combo, "Live RustyRig servers; open the list to refresh available connections");
   g_signal_connect(combo, "map", G_CALLBACK(server_selector_mapped), NULL);
   g_signal_connect(combo, "notify::popup-shown", G_CALLBACK(server_selector_popup_notify), NULL);
   server_selector_refresh(GTK_COMBO_BOX_TEXT(combo));
   return combo;
}

static char requested_profile[128];
static gint64 current_revision;
static gboolean may_edit, loaded;
static const char *selected(void);

static gchar *editor_text(void) {
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
   GtkTextIter start, end;
   gtk_text_buffer_get_bounds(buffer, &start, &end);
   return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}
static void preview_text_changed(GtkTextBuffer *buffer, gpointer user) {
   (void)buffer;
   (void)user;
   if (control_preview) {
      gtk_widget_queue_draw(control_preview);
   }
}
static rr_gtk_graph_shape_t preview_shape(const char *kind) {
   if (!g_strcmp0(kind, "AND")) {
      return RR_GTK_GRAPH_SHAPE_AND;
   }
   if (!g_strcmp0(kind, "NAND")) {
      return RR_GTK_GRAPH_SHAPE_NAND;
   }
   if (!g_strcmp0(kind, "OR")) {
      return RR_GTK_GRAPH_SHAPE_OR;
   }
   if (!g_strcmp0(kind, "NOR")) {
      return RR_GTK_GRAPH_SHAPE_NOR;
   }
   if (!g_strcmp0(kind, "XOR")) {
      return RR_GTK_GRAPH_SHAPE_XOR;
   }
   if (!g_strcmp0(kind, "XNOR")) {
      return RR_GTK_GRAPH_SHAPE_XNOR;
   }
   if (!g_strcmp0(kind, "NOT")) {
      return RR_GTK_GRAPH_SHAPE_NOT;
   }
   return RR_GTK_GRAPH_SHAPE_UTILITY;
}
/* Server graph preview is deliberately stateless: importing into the
 * global client logic model here would change the user's local routes. */
static gboolean control_preview_draw(GtkWidget *widget, cairo_t *cr, gpointer user) {
   (void)user;
   if (!editor) {
      return FALSE;
   }
   gchar *source = editor_text();
   if (!source || !rr_control_graph_text_validate(source, NULL)) {
      g_free(source);
      return FALSE;
   }
   GKeyFile *keyfile = g_key_file_new();
   if (!g_key_file_load_from_data(keyfile, source, -1, G_KEY_FILE_NONE, NULL)) {
      g_key_file_unref(keyfile);
      g_free(source);
      return FALSE;
   }
   guint count = (guint)CLAMP(g_key_file_get_integer(keyfile, "control", "gates", NULL), 0, RR_CONTROL_MAX_GATES);
   guint wire_count = (guint)CLAMP(g_key_file_get_integer(keyfile, "control", "wires", NULL), 0, RR_CONTROL_MAX_WIRES);
   rr_gtk_graph_node_t *nodes = g_new0(rr_gtk_graph_node_t, MAX(1u, count));
   rr_gtk_graph_port_t *ports = g_new0(rr_gtk_graph_port_t, MAX(1u, count) * 33u);
   rr_gtk_graph_edge_t *edges = g_new0(rr_gtk_graph_edge_t, MAX(1u, wire_count));
   gchar **ids = g_new0(gchar *, MAX(1u, count));
   gchar **kinds = g_new0(gchar *, MAX(1u, count));
   char (*port_names)[12] = g_malloc0_n(MAX(1u, count) * 33u, 12);
   double max_x = 720., max_y = 280.;
   for (guint i = 0; i < count; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "gate.%u", i);
      ids[i] = g_key_file_get_string(keyfile, section, "id", NULL);
      kinds[i] = g_key_file_get_string(keyfile, section, "kind", NULL);
      guint inputs = (guint)CLAMP(g_key_file_get_integer(keyfile, section, "inputs", NULL), 0, 32);
      gboolean note = !g_strcmp0(kinds[i], "SIGN") && g_key_file_get_boolean(keyfile, section, "note", NULL);
      gboolean src = !g_strcmp0(kinds[i], "TIMER") || !g_strcmp0(kinds[i], "TRUE") || !g_strcmp0(kinds[i], "FALSE");
      guint pins = note ? 0 : inputs + (src ? 1 : !g_strcmp0(kinds[i], "SIGN") ? 0 : 1);
      rr_gtk_graph_port_t *visible = &ports[i * 33u];
      for (guint p = 0; p < inputs && p < pins; p++) {
         g_snprintf(port_names[i * 33u + p], 12, "IN%u", p + 1);
         visible[p] = (rr_gtk_graph_port_t){.name = port_names[i * 33u + p],
                                            .signal = RR_GTK_GRAPH_SIGNAL_BOOLEAN,
                                            .output = FALSE,
                                            .x = 0.,
                                            .y = inputs == 1 ? 56. : 20. + 72. * p / (inputs - 1)};
      }
      if (pins > inputs) {
         visible[inputs] = (rr_gtk_graph_port_t){.name = "OUT", .signal = RR_GTK_GRAPH_SIGNAL_BOOLEAN, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W, .y = 56.};
      }
      double x = g_key_file_get_double(keyfile, section, "x", NULL);
      double y = g_key_file_get_double(keyfile, section, "y", NULL);
      nodes[i] = (rr_gtk_graph_node_t){.x = x,
                                       .y = y,
                                       .title = kinds[i],
                                       .subtitle = ids[i],
                                       .detail = src ? "Control source" : "Control logic",
                                       .io = src ? RR_GTK_GRAPH_IO_SOURCE : RR_GTK_GRAPH_IO_BOTH,
                                       .shape = preview_shape(kinds[i]),
                                       .ports = visible,
                                       .port_count = pins};
      max_x = MAX(max_x, x + RR_GTK_GRAPH_NODE_W + 32);
      max_y = MAX(max_y, y + RR_GTK_GRAPH_NODE_H + 32);
   }
   guint links = 0;
   for (guint w = 0; w < wire_count; w++) {
      char section[32];
      g_snprintf(section, sizeof(section), "wire.%u", w);
      gchar *from = g_key_file_get_string(keyfile, section, "from", NULL);
      gchar *to = g_key_file_get_string(keyfile, section, "to", NULL);
      guint src = count, dst = count;
      for (guint i = 0; i < count; i++) {
         if (!g_strcmp0(from, ids[i])) {
            src = i;
         }
         if (!g_strcmp0(to, ids[i])) {
            dst = i;
         }
      }
      if (src < count && dst < count) {
         edges[links++] = (rr_gtk_graph_edge_t){.from = src, .to = dst, .kind = RR_GTK_GRAPH_CONTROL};
      }
      g_free(from);
      g_free(to);
   }
   int width = (int)MIN(4096., MAX(740., max_x));
   int height = (int)MIN(4096., MAX(280., max_y));
   int requested_width = 0, requested_height = 0;
   gtk_widget_get_size_request(widget, &requested_width, &requested_height);
   if (requested_width != width || requested_height != height) {
      gtk_widget_set_size_request(widget, width, height);
   }
   rr_gtk_graph_draw(cr, nodes, count, edges, links);
   for (guint i = 0; i < count; i++) {
      g_free(ids[i]);
      g_free(kinds[i]);
   }
   g_free(port_names);
   g_free(ids);
   g_free(kinds);
   g_free(nodes);
   g_free(ports);
   g_free(edges);
   g_key_file_unref(keyfile);
   g_free(source);
   return FALSE;
}

static void set_status(const char *value) {
   if (status)
      gtk_label_set_text(GTK_LABEL(status), value ? value : "");
   const char *message = value ? value : "";
   gboolean problem = g_strrstr(message, "Invalid") || g_strrstr(message, "invalid") ||
                      g_strrstr(message, "failed") || g_strrstr(message, "Failed") ||
                      g_strrstr(message, "rejected") || g_strrstr(message, "Rejected") ||
                      g_strrstr(message, "Unable") || g_strrstr(message, "Cannot") ||
                      g_strrstr(message, "Could not") || g_strrstr(message, "error") ||
                      g_strrstr(message, "Error");
   Log(problem ? LOG_WARN : LOG_INFO, "gtk.server-routing", "ServerRouting [%s]: %s",
       requested_profile[0] ? requested_profile : "no server", message);
}
static const char *selected(void) {
   const routing_mesh_node_t *node = routing_mesh_selected();
   if (node) {
      return node->profile;
   }
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(server_entry));
   const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(server_entry));
   if (id && server_selector_online(id)) {
      return id;
   }
   const char *value = gtk_entry_get_text(GTK_ENTRY(entry));
   return value ? value : "";
}
static void server_changed(GtkComboBox *combo, gpointer user) {
   (void)user;
   const char *next_profile = selected();
   const char *next_owner = routing_mesh_owner();
   if (audio_dirty && audio_loaded &&
       (g_strcmp0(next_profile, audio_profile) ||
        g_strcmp0(next_owner, audio_owner))) {
      rrui_confirm_spec_t prompt = {
         .title = "Discard staged server routing?",
         .summary = "Changing the mesh target discards unapplied graph changes.",
         .impact = "Your staged cables and block positions will be lost.",
         .target = audio_view_identity(),
         .required_role = "owner or superadmin",
         .confirmation = "DISCARD",
         .severity = RRUI_CONFIRM_PRIVILEGED
      };
      if (!rr_gtk_confirm_operation(NULL, &prompt)) {
         const char *restore = audio_profile;
         if (*audio_owner && routing_mesh_nodes) {
            for (guint i = 0; i < routing_mesh_nodes->len; i++) {
               const routing_mesh_node_t *node =
                  g_ptr_array_index(routing_mesh_nodes, i);
               if (!strcmp(node->owner, audio_owner) &&
                   !strcmp(node->profile, audio_profile)) {
                  restore = node->label;
                  break;
               }
            }
         }
         g_signal_handler_block(combo, server_changed_handler);
         if (!gtk_combo_box_set_active_id(combo, restore)) {
            GtkWidget *entry = gtk_bin_get_child(GTK_BIN(combo));
            gtk_entry_set_text(GTK_ENTRY(entry), restore);
         }
         g_signal_handler_unblock(combo, server_changed_handler);
         return;
      }
   }
   if (*audio_profile) {
      server_marks_save();
   }
   /* Live Apply is authorized for one selected remote server only. A
    * target switch always requires explicit opt-in again. */
   if (GTK_IS_TOGGLE_BUTTON(server_live_apply_toggle) && audio_live_apply_enabled)
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_live_apply_toggle), FALSE);
   audio_pending_stop(NULL);
   audio_fetch_stop();
   ++audio_fetch_serial;
   audio_add_card_clear();
   audio_view_subscription(NULL);
   loaded = FALSE;
   may_edit = FALSE;
   audio_loaded = FALSE;
   audio_editable = FALSE;
   audio_add_controls_update();
   audio_profile[0] = audio_owner[0] = 0;
   audio_sdr_pending = FALSE;
   audio_sdr_open_on_end = FALSE;
   audio_rigs_clear();
   audio_devices_clear();
   audio_devices_pending = FALSE;
   audio_devices_refresh_after_pending = FALSE;
   g_clear_pointer(&audio_document, g_free);
   audio_dirty = FALSE;
   audio_drag_node = audio_drag_source = audio_drag_target = -1;
   if (audio_save_button) {
      gtk_widget_set_sensitive(audio_save_button, FALSE);
   }
   if (audio_revision_label) {
      gtk_label_set_text(GTK_LABEL(audio_revision_label), "Audio revision: —");
   }
   requested_profile[0] = '\0';
   current_revision = 0;
   if (save_button) {
      gtk_widget_set_sensitive(save_button, FALSE);
   }
   if (revision_label) {
      gtk_label_set_text(GTK_LABEL(revision_label), "Revision: —");
   }
   if (audio_status) {
      audio_status_set( "Server selection changed; select from the list or press Enter to load.");
   }
   set_status("Server selection changed; Refresh before editing or saving");
   /* Drop-down selection reloads immediately; text input waits for Enter. */
   if (audio_canvas && gtk_widget_get_mapped(audio_canvas) && gtk_combo_box_get_active(combo) >= 0) {
      audio_fetch(NULL, NULL);
   }
}
static void audio_entry_activate(GtkEntry *entry, gpointer user) {
   (void)entry;
   (void)user;
   if (audio_canvas && gtk_widget_get_mapped(audio_canvas)) {
      audio_fetch(NULL, NULL);
   }
}
static void audio_page_mapped(GtkWidget *widget, gpointer user) {
   (void)widget;
   (void)user;
   if (selected()[0])
      audio_view_subscription(selected());
   if (!audio_loaded && !audio_dirty && selected()[0])
      audio_fetch(NULL, NULL);
}
static void audio_page_unmapped(GtkWidget *widget, gpointer user) {
   (void)widget;
   (void)user;
   audio_view_subscription(NULL);
}
static void fetch(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   const char *profile = selected();
   if (!*profile) {
      set_status("Enter a connected server profile name");
      return;
   }
   g_strlcpy(requested_profile, profile, sizeof(requested_profile));
   loaded = FALSE;
   may_edit = FALSE;
   gtk_widget_set_sensitive(save_button, FALSE);
   if (revision_label) {
      gtk_label_set_text(GTK_LABEL(revision_label), "Revision: —");
   }
   if (routing_admin_command_event(status, profile, "routing-get", "", NULL, NULL)) {
      set_status("Requesting server-owned routing graph…");
   } else {
      requested_profile[0] = '\0';
   }
}
static void stage(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   gchar *source = rr_logic_canvas_export();
   if (!source || !*source) {
      set_status("Client Routing graph has no saved configuration");
   } else {
      GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
      gtk_text_buffer_set_text(buffer, source, -1);
      set_status("Client graph staged locally; validate and save explicitly");
   }
   g_free(source);
}
static gboolean validate_text(const char *text) {
   char *error = NULL;
   gboolean valid = rr_control_graph_text_validate(text, &error);
   set_status(valid ? "Graph topology valid; physical outputs stay disconnected" : (error ? error : "Invalid graph"));
   g_free(error);
   return valid;
}
static void validate(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   gchar *value = editor_text();
   validate_text(value);
   g_free(value);
}
static void store(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   if (!loaded || !may_edit || !*requested_profile || g_strcmp0(selected(), requested_profile)) {
      set_status("Refresh the selected server first; owner/superadmin required to save");
      return;
   }
   gchar *value = editor_text();
   if (!validate_text(value)) {
      g_free(value);
      return;
   }
   char revision[32];
   g_snprintf(revision, sizeof(revision), "%" G_GINT64_FORMAT, current_revision);
   rrui_confirm_spec_t prompt = {.title = "Save server routing",
                                 .summary = "Replace a stored server routing configuration",
                                 .impact = "This saves a new server-owned topology revision. "
                                           "The legacy control graph remains inert.",
                                 .target = requested_profile,
                                 .required_role = "owner or superadmin",
                                 .confirmation = "SAVE",
                                 .severity = RRUI_CONFIRM_PRIVILEGED};
   if (rr_gtk_confirm_operation(NULL, &prompt) && routing_admin_command_event(status, requested_profile, "routing-put", value, revision, NULL)) {
      set_status("Submitting version-checked server graph configuration…");
   }
   g_free(value);
}
static void apply_client(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   gchar *value = editor_text();
   if (!validate_text(value)) {
      g_free(value);
      return;
   }
   if (rr_logic_canvas_import(value)) {
      set_status("Graph applied to client canvas; no server or PTT state changed");
   } else {
      set_status("Client import failed; prior graph retained");
   }
   g_free(value);
}
static void copy_graph(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   gchar *value = editor_text();
   GtkClipboard *clip = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
   gtk_clipboard_set_text(clip, value, -1);
   g_free(value);
   set_status("Graph snapshot copied; no server state changed");
}
/* The legacy server control-graph snapshot is deliberately kept behind an
 * Advanced dialog. It must not split the live audio graph or be mistaken for
 * executing hardware control cables. */
static void advanced_graph_open(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Advanced server control graph (stored, not executing)", NULL,
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CLOSE, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_widget_set_size_request(dialog, 900, 620);
   GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
   GtkWidget *refresh = gtk_button_new_with_label("Refresh");
   GtkWidget *stage_button = gtk_button_new_with_label("Stage Client Graph");
   GtkWidget *validate_button = gtk_button_new_with_label("Validate");
   save_button = gtk_button_new_with_label("Save Control Graph");
   GtkWidget *local_export = gtk_button_new_with_label("Export");
   GtkWidget *local_import = gtk_button_new_with_label("Import");
   g_signal_connect(local_export, "clicked", G_CALLBACK(local_export_graph), NULL);
   g_signal_connect(local_import, "clicked", G_CALLBACK(local_import_graph), NULL);
   GtkWidget *copy_button = gtk_button_new_with_label("Copy");
   GtkWidget *apply_button = gtk_button_new_with_label("Apply to Client");
   gtk_widget_set_sensitive(save_button, FALSE);
   GtkWidget *buttons[] = {refresh, stage_button, validate_button, save_button, copy_button, apply_button, local_export, local_import};
   for (guint i = 0; i < G_N_ELEMENTS(buttons); i++) {
      gtk_box_pack_start(GTK_BOX(toolbar), buttons[i], FALSE, FALSE, 0);
   }
   gtk_box_pack_start(GTK_BOX(area), toolbar, FALSE, FALSE, 0);
   GtkWidget *notice = gtk_label_new("This is a stored control-graph snapshot, NOT a live PTT or hardware "
                                     "output patch. The main Srv Routing canvas owns live PCM connections.");
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   gtk_label_set_xalign(GTK_LABEL(notice), 0.);
   gtk_box_pack_start(GTK_BOX(area), notice, FALSE, FALSE, 3);
   GtkWidget *preview_scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(preview_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(preview_scroll, -1, 170);
   control_preview = gtk_drawing_area_new();
   gtk_widget_set_size_request(control_preview, 740, 280);
   gtk_container_add(GTK_CONTAINER(preview_scroll), control_preview);
   gtk_box_pack_start(GTK_BOX(area), preview_scroll, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   editor = gtk_text_view_new();
   gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), TRUE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor), GTK_WRAP_NONE);
   gtk_container_add(GTK_CONTAINER(scroll), editor);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
   status = gtk_label_new("Choose a server and Refresh.");
   rr_gtk_status_watch(status,"gtk.server-control-graph",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(status), 0.);
   gtk_box_pack_start(GTK_BOX(area), status, FALSE, FALSE, 2);
   revision_label = gtk_label_new("Revision: —");
   gtk_box_pack_start(GTK_BOX(area), revision_label, FALSE, FALSE, 0);
   g_signal_connect(control_preview, "draw", G_CALLBACK(control_preview_draw), NULL);
   g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "changed", G_CALLBACK(preview_text_changed), NULL);
   g_signal_connect(refresh, "clicked", G_CALLBACK(fetch), NULL);
   g_signal_connect(stage_button, "clicked", G_CALLBACK(stage), NULL);
   g_signal_connect(validate_button, "clicked", G_CALLBACK(validate), NULL);
   g_signal_connect(save_button, "clicked", G_CALLBACK(store), NULL);
   g_signal_connect(copy_button, "clicked", G_CALLBACK(copy_graph), NULL);
   g_signal_connect(apply_button, "clicked", G_CALLBACK(apply_client), NULL);
   gtk_widget_show_all(dialog);
   fetch(NULL, NULL);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   editor = control_preview = save_button = revision_label = status = NULL;
   requested_profile[0] = 0;
   loaded = may_edit = FALSE;
}

static void audio_setup_wizard(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   const char *profile = selected();
   if (!profile || !*profile) {
      audio_status_set("Select a connected server first.");
      return;
   }
   if (audio_dirty || *audio_pending_kind) {
      audio_status_set("Apply or discard staged routing changes before opening server setup.");
      return;
   }
   dict *request = dict_new();
   if (request) {
      dict_add(request, "scope", "server");
      dict_add(request, "profile", profile);
      dict_add(request, "owner", routing_mesh_owner());
      event_emit_dict("client.setup.wizard.open", NULL, request);
      dict_free(request);
   }
}
GtkWidget *gtk_server_routing_page(void) {
   if (!server_marks) {
      server_marks = rr_marks_new(server_marks_changed, NULL);
   }
   char *annotation_saved = rrclient_database_setting_get("server.audio.annotation-tools-visible");
   server_annotations_visible = !annotation_saved || strcmp(annotation_saved, "false");
   g_free(annotation_saved);
   GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
   routing_page_widget = page;
   gtk_style_context_add_class(gtk_widget_get_style_context(page), "rr-routing-page");
   /* One toolbar, with the remote selector where Routing has its profile
    * chooser. Do not steal another row from the canvas. */
   GtkWidget *toolbar = rr_gtk_graph_toolbar_new();
   server_entry = gtk_server_routing_server_selector();
   GtkWidget *server_text = gtk_bin_get_child(GTK_BIN(server_entry));
   gtk_entry_set_placeholder_text(GTK_ENTRY(server_text), "Server");
   gtk_widget_set_size_request(server_entry, 170, -1);
   gtk_widget_set_hexpand(server_entry, FALSE);
   gtk_widget_set_tooltip_text(server_entry, "Choose a cluster server by its signed node identity; a connection profile is just the transport.");
   char *inactive_saved = rrclient_database_setting_get(SERVER_SHOW_INACTIVE_KEY);
   server_show_inactive_blocks = !inactive_saved || strcmp(inactive_saved, "false");
   g_free(inactive_saved);
   char *rack_saved = rrclient_database_setting_get("server.audio.rackbay-view");
   server_rackbay_view = rack_saved && !strcmp(rack_saved, "true");
   g_free(rack_saved);
   GtkWidget *auto_button = gtk_button_new_with_label("AUTO");
   gtk_widget_set_tooltip_text(auto_button, "Arrange connected blocks left-to-right, with clear space for wires; Apply to save.");
   GtkWidget *settings = gtk_menu_button_new();
   gtk_button_set_image(GTK_BUTTON(settings), gtk_image_new_from_icon_name("preferences-system-symbolic", GTK_ICON_SIZE_BUTTON));
   gtk_widget_set_tooltip_text(settings, "Patchbay movement and appearance settings");
   GtkWidget *settings_popover = gtk_popover_new(settings);
   GtkWidget *settings_body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
   gtk_container_set_border_width(GTK_CONTAINER(settings_body), 8);
   GtkWidget *rack_check = gtk_check_button_new_with_label("Rackbay view?");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(rack_check), server_rackbay_view);
   gtk_widget_set_tooltip_text(rack_check, "Rackbay faceplates; server wiring is unchanged");
   g_signal_connect(rack_check, "toggled", G_CALLBACK(server_rackbay_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), rack_check, FALSE, FALSE, 0);
   audio_obstacle_settings_load();
   char *edge_setting = rrclient_database_setting_get("ui.patchbay.panning.enabled");
   audio_edge_scroll_enabled = !edge_setting || strcmp(edge_setting, "0");
   g_free(edge_setting);
   GtkWidget *navigation = gtk_menu_button_new();
   gtk_button_set_label(GTK_BUTTON(navigation), "View Navigation ▸");
   GtkWidget *nav_popup = gtk_popover_new(navigation);
   GtkWidget *nav_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
   gtk_container_set_border_width(GTK_CONTAINER(nav_box), 8);
   GtkWidget *edge_toggle = gtk_check_button_new_with_label("Auto-scroll canvas while dragging near edges");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(edge_toggle), audio_edge_scroll_enabled);
   g_signal_connect(edge_toggle, "toggled", G_CALLBACK(server_edge_scroll_toggled), NULL);
   gtk_box_pack_start(GTK_BOX(nav_box), edge_toggle, FALSE, FALSE, 0);
   GtkWidget *reset_view = gtk_button_new_with_label("Reset viewport to origin");
   g_signal_connect(reset_view, "clicked", G_CALLBACK(server_reset_view), NULL);
   gtk_box_pack_start(GTK_BOX(nav_box), reset_view, FALSE, FALSE, 0);
   GtkWidget *nav_help = gtk_label_new("Middle-drag or Alt+drag pans the server canvas.\n"
                                       "Wheel zooms; Shift+wheel or smooth trackpad pans. Ctrl+wheel zooms.");
   gtk_label_set_xalign(GTK_LABEL(nav_help), 0.);
   gtk_box_pack_start(GTK_BOX(nav_box), nav_help, FALSE, FALSE, 0);
   gtk_container_add(GTK_CONTAINER(nav_popup), nav_box);
   gtk_widget_show_all(nav_box);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(navigation), nav_popup);
   gtk_box_pack_start(GTK_BOX(settings_body), navigation, FALSE, FALSE, 0);
   (void)rrui_gtk_patch_movement_settings(settings_body,audio_snap_enabled,
      audio_obstacle_mode,audio_push_threshold,
      G_CALLBACK(audio_snap_toggled),
      G_CALLBACK(server_obstacle_mode_changed),
      G_CALLBACK(server_push_resistance_changed),NULL);
   char *place_saved = rrclient_database_setting_get(SERVER_AUTO_PLACE_KEY);
   server_auto_place_enabled = !place_saved || g_ascii_strcasecmp(place_saved, "false");
   g_free(place_saved);
   char *route_saved = rrclient_database_setting_get(SERVER_AUTO_ROUTE_KEY);
   /* RX-only capture autowiring is the safe default. A saved user
    * preference (including false) always wins. TX stays disconnected. */
   server_auto_route_enabled = !route_saved || !g_ascii_strcasecmp(route_saved, "true");
   g_free(route_saved);
   GtkWidget *autoplace = gtk_check_button_new_with_label("Auto-place new sound devices");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autoplace), server_auto_place_enabled);
   gtk_widget_set_tooltip_text(autoplace, "Keep existing blocks where they are; place new cards in free graph space.");
   g_signal_connect(autoplace, "toggled", G_CALLBACK(server_auto_place_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), autoplace, FALSE, FALSE, 0);
   GtkWidget *autoroute = gtk_check_button_new_with_label("Auto-route new card capture to first RX rig");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autoroute), server_auto_route_enabled);
   gtk_widget_set_tooltip_text(autoroute, "Optional RX-only wiring; never auto-connect TX or PTT.");
   g_signal_connect(autoroute, "toggled", G_CALLBACK(server_auto_route_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), autoroute, FALSE, FALSE, 0);
   GtkWidget *live_apply = gtk_check_button_new_with_label("Live Apply changes (Undo/Redo supported)");
   server_live_apply_toggle = live_apply;
   gtk_widget_set_tooltip_text(live_apply,
       "Opt-in: debounce graph edits then automatically apply a version-checked server revision. "
       "May briefly reopen physical audio devices. Disabled on server rejection.");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(live_apply), audio_live_apply_enabled);
   g_signal_connect(live_apply, "toggled", G_CALLBACK(server_live_apply_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), live_apply, FALSE, FALSE, 0);
   server_auto_highlight_enabled = rr_gtk_routing_auto_highlight_get();
   GtkWidget *auto_highlight = gtk_check_button_new_with_label("Highlight cables of selected block");
   server_auto_highlight_check = auto_highlight;
   g_object_add_weak_pointer(G_OBJECT(auto_highlight), (gpointer *)&server_auto_highlight_check);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_highlight), server_auto_highlight_enabled);
   gtk_widget_set_tooltip_text(auto_highlight, "Uses the global client preference; only a single selection is "
                                               "highlighted automatically. Groups use Wires > Highlight.");
   server_auto_highlight_handler = g_signal_connect(auto_highlight, "toggled", G_CALLBACK(server_auto_highlight_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), auto_highlight, FALSE, FALSE, 0);
   /* Restore the slider before connecting its change signal: one subscribe
    * message on tab-open, one unsubscribe on tab-close, no client polling. */
   char *status_saved = rrclient_database_setting_get(SERVER_STATUS_HZ_KEY);
   if (status_saved && *status_saved) {
      char *end = NULL;
      double rate = g_ascii_strtod(status_saved, &end);
      if (end && !*end && isfinite(rate))
         audio_status_hz = CLAMP(rate, .1, 5.);
   }
   g_free(status_saved);
   GtkWidget *status_rate_label = gtk_label_new("Live block status refresh (0.1–5 Hz)");
   gtk_label_set_xalign(GTK_LABEL(status_rate_label), 0.);
   gtk_box_pack_start(GTK_BOX(settings_body), status_rate_label, FALSE, FALSE, 0);
   GtkWidget *status_rate_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, .1, 5., .1);
   gtk_scale_set_digits(GTK_SCALE(status_rate_slider), 1);
   gtk_scale_add_mark(GTK_SCALE(status_rate_slider), .1, GTK_POS_BOTTOM, "10 s");
   gtk_scale_add_mark(GTK_SCALE(status_rate_slider), 1., GTK_POS_BOTTOM, "1 Hz");
   gtk_scale_add_mark(GTK_SCALE(status_rate_slider), 5., GTK_POS_BOTTOM, "5 Hz");
   gtk_range_set_value(GTK_RANGE(status_rate_slider), audio_status_hz);
   gtk_widget_set_size_request(status_rate_slider, 220, -1);
   gtk_widget_set_tooltip_text(status_rate_slider,
       "Server pushes only changed runtime state while this tab is open; does not reload or change the PCM graph.");
   g_signal_connect(status_rate_slider, "value-changed", G_CALLBACK(audio_status_rate_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), status_rate_slider, FALSE, FALSE, 0);
   audio_status_rate_note = gtk_label_new("Only while SrvRouting is open");
   gtk_label_set_xalign(GTK_LABEL(audio_status_rate_note), 0.);
   gtk_box_pack_start(GTK_BOX(settings_body), audio_status_rate_note, FALSE, FALSE, 0);
   GtkWidget *inactive_check = gtk_check_button_new_with_label(RRUI_PATCH_SHOW_INACTIVE_LABEL);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(inactive_check), server_show_inactive_blocks);
   gtk_widget_set_tooltip_text(inactive_check, RRUI_PATCH_SHOW_INACTIVE_HELP);
   g_signal_connect(inactive_check, "toggled", G_CALLBACK(server_show_inactive_changed), NULL);
   gtk_box_pack_start(GTK_BOX(settings_body), inactive_check, FALSE, FALSE, 0);
   double block_shadow_size, block_shadow_offset, wire_shadow_size, wire_shadow_offset;
   rr_gtk_routing_shadows_get(&block_shadow_size, &block_shadow_offset,
                               &wire_shadow_size, &wire_shadow_offset);
   rrui_gtk_patch_wire_settings_t wire_controls = rrui_gtk_patch_wire_settings(
      settings_body, rr_gtk_routing_wire_sag_get(), gtk_patchbay_wire_knob_visible(),
      block_shadow_size, block_shadow_offset, wire_shadow_size, wire_shadow_offset,
      rr_gtk_routing_shadows_enabled_get());
   audio_shadows_enabled = wire_controls.shadows_enabled;
   g_object_add_weak_pointer(G_OBJECT(wire_controls.shadows_enabled), (gpointer *)&audio_shadows_enabled);
   g_signal_connect(wire_controls.shadows_enabled, "toggled", G_CALLBACK(audio_shadows_enabled_toggled), NULL);
   audio_wire_sag_spin = wire_controls.sag;
   g_object_add_weak_pointer(G_OBJECT(wire_controls.sag), (gpointer *)&audio_wire_sag_spin);
   g_signal_connect(wire_controls.knob, "toggled", G_CALLBACK(server_wire_knob_toggled), NULL);
   GtkWidget *shadow_inputs[4] = {
      wire_controls.block_size, wire_controls.block_offset,
      wire_controls.wire_size, wire_controls.wire_offset
   };
   for (guint i = 0; i < G_N_ELEMENTS(shadow_inputs); i++) {
      audio_shadow_spins[i] = shadow_inputs[i];
      g_object_add_weak_pointer(G_OBJECT(shadow_inputs[i]), (gpointer *)&audio_shadow_spins[i]);
      g_signal_connect(shadow_inputs[i], "value-changed", G_CALLBACK(audio_shadows_changed), NULL);
   }
   gtk_container_add(GTK_CONTAINER(settings_popover), settings_body);
   gtk_widget_show_all(settings_body);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(settings), settings_popover);
   GtkWidget *refresh = gtk_button_new_with_label("Refresh");
   gtk_widget_set_tooltip_text(refresh, "Reload this server's live PCM graph");
   GtkWidget *scan_sdr = gtk_button_new_with_label("Scan RTL-SDRs");
   gtk_widget_set_tooltip_text(scan_sdr, "Force server USB discovery and republish detected receivers to the global catalog");
   g_signal_connect(scan_sdr, "clicked", G_CALLBACK(audio_sdr_rescan), NULL);
   GtkWidget *status_sdr = gtk_button_new_with_label("SDR Status");
   gtk_widget_set_tooltip_text(status_sdr, "View running server RTL-SDR workers and remove a receiver");
   g_signal_connect(status_sdr, "clicked", G_CALLBACK(audio_sdr_status_request), NULL);
   GtkWidget *add_button = gtk_button_new_with_label("Add");
   audio_add_button = add_button;
   gtk_widget_set_sensitive(add_button, FALSE);
   gtk_widget_set_tooltip_text(add_button, "Add devices to the server PCM graph; same menu on empty-canvas right click");
   g_signal_connect(add_button, "clicked", G_CALLBACK(audio_add_button_clicked), NULL);
   GtkWidget *export_graph = gtk_button_new_with_label("Export");
   GtkWidget *import_graph = gtk_button_new_with_label("Import");
   g_signal_connect(export_graph, "clicked", G_CALLBACK(audio_export_graph), NULL);
   g_signal_connect(import_graph, "clicked", G_CALLBACK(audio_import_graph), NULL);
   audio_save_button = gtk_button_new_with_label("APPLY");
   GtkWidget *advanced = gtk_button_new_with_label("Advanced");
   gtk_widget_set_tooltip_text(advanced, "Stored server control graph (not yet executing)");
   gtk_widget_set_sensitive(audio_save_button, FALSE);
   /* Keep selector and actions in one wrapping, compact toolbar. */
   gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), server_entry, -1);
   rrui_gtk_patch_history_controls_t history_controls = rrui_gtk_patch_history_controls(
      GTK_FLOW_BOX(toolbar), G_CALLBACK(audio_history_clicked),
      G_CALLBACK(audio_history_clicked), NULL);
   audio_history_undo_button = history_controls.undo;
   audio_history_redo_button = history_controls.redo;
   g_object_add_weak_pointer(G_OBJECT(history_controls.undo), (gpointer *)&audio_history_undo_button);
   g_object_add_weak_pointer(G_OBJECT(history_controls.redo), (gpointer *)&audio_history_redo_button);
   GtkWidget *history_button = gtk_button_new_with_label("History");
   gtk_widget_set_tooltip_text(history_button, "Browse staged server graph undo and redo history");
   g_signal_connect(history_button, "clicked", G_CALLBACK(audio_history_show), NULL);
   gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), history_button, -1);
   audio_history_refresh();
   audio_pages_combo = gtk_combo_box_text_new();
   gtk_widget_set_tooltip_text(audio_pages_combo, "Server routing page; all pages share one authorized live graph");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(audio_pages_combo), "1", "Page 1");
   gtk_combo_box_set_active(GTK_COMBO_BOX(audio_pages_combo), 0);
   g_signal_connect(audio_pages_combo, "changed", G_CALLBACK(audio_page_changed), NULL);
   GtkWidget *add_page = gtk_button_new_with_label("+ Page");
   GtkWidget *edit_page = gtk_button_new_with_label("Edit Page");
   audio_add_page_button = add_page;
   audio_edit_page_button = edit_page;
   gtk_widget_set_sensitive(add_page, FALSE);
   gtk_widget_set_sensitive(edit_page, FALSE);
   g_signal_connect(add_page, "clicked", G_CALLBACK(audio_page_edit), GINT_TO_POINTER(1));
   g_signal_connect(edit_page, "clicked", G_CALLBACK(audio_page_edit), NULL);
   gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), audio_pages_combo, -1);
   gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), add_page, -1);
   gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), edit_page, -1);
   server_annotation_tools = toolbar;
   GtkWidget *setup = gtk_button_new_with_label("Setup Wizard");
   gtk_widget_set_tooltip_text(setup, "Open the RustyScript configuration wizard for the selected server");
   g_signal_connect(setup, "clicked", G_CALLBACK(audio_setup_wizard), NULL);
   GtkWidget *graph_actions[] = {auto_button, settings,     add_button,        setup, refresh, scan_sdr,
                                 status_sdr,  export_graph, import_graph, audio_save_button, advanced};
   for (guint i = 0; i < G_N_ELEMENTS(graph_actions); i++) {
      gtk_flow_box_insert(GTK_FLOW_BOX(toolbar), graph_actions[i], -1);
   }
   gtk_box_pack_start(GTK_BOX(page), toolbar, FALSE, FALSE, 0);

   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   audio_scroller = scroll;
   g_signal_connect(scroll, "size-allocate", G_CALLBACK(audio_scroller_resized), NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_ALWAYS, GTK_POLICY_AUTOMATIC);
   gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 240);
   gtk_widget_set_hexpand(scroll, TRUE);
   gtk_widget_set_vexpand(scroll, TRUE);
   g_object_set_data(G_OBJECT(scroll), "rr-scale-exempt", GINT_TO_POINTER(1));
   audio_canvas = gtk_drawing_area_new();
   if (!srvgpio_status_timer)
      srvgpio_status_timer=g_timeout_add_seconds(2,srvgpio_status_tick,NULL);
   gtk_widget_set_can_focus(audio_canvas, TRUE);
   gtk_widget_set_has_tooltip(audio_canvas, TRUE);
   gtk_widget_add_events(audio_canvas, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
   gtk_container_add(GTK_CONTAINER(scroll), audio_canvas);
   gtk_box_pack_start(GTK_BOX(page), scroll, TRUE, TRUE, 0);
   audio_size_canvas();

   /* Identical bottom-right zoom controls; server revision and status share
    * the same footer, so nothing increases the vertical toolbar count. */
   GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
   audio_status = gtk_label_new("Open the tab to load the live server graph.");
   rr_gtk_status_watch(audio_status,"gtk.srvrouting",LOG_INFO);
   audio_revision_label = gtk_label_new("Revision: —");
   gtk_label_set_xalign(GTK_LABEL(audio_status), 0.);
   gtk_label_set_ellipsize(GTK_LABEL(audio_status), PANGO_ELLIPSIZE_END);
   gtk_widget_set_hexpand(audio_status, TRUE);
   gtk_box_pack_start(GTK_BOX(footer), audio_status, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(footer), audio_revision_label, FALSE, FALSE, 4);
   rrui_gtk_patch_zoom_bar_t zoom = rrui_gtk_patch_zoom_bar_new(
      audio_zoom,G_CALLBACK(audio_zoom_step),G_CALLBACK(audio_zoom_reset),
      G_CALLBACK(audio_zoom_changed),NULL);
   audio_zoom_slider = zoom.slider;
   gtk_box_pack_start(GTK_BOX(footer),zoom.bar,FALSE,FALSE,0);
   gtk_box_pack_start(GTK_BOX(page), footer, FALSE, FALSE, 0);

   server_changed_handler = g_signal_connect(server_entry, "changed", G_CALLBACK(server_changed), NULL);
   g_signal_connect(server_text, "activate", G_CALLBACK(audio_entry_activate), NULL);
   g_signal_connect(page, "map", G_CALLBACK(audio_page_mapped), NULL);
   g_signal_connect(page, "unmap", G_CALLBACK(audio_page_unmapped), NULL);
   g_signal_connect(auto_button, "clicked", G_CALLBACK(audio_auto_layout), NULL);
   audio_wire_sag_handler = g_signal_connect(wire_controls.sag, "value-changed", G_CALLBACK(audio_wire_sag_changed), NULL);
   g_signal_connect(refresh, "clicked", G_CALLBACK(audio_fetch), NULL);
   g_signal_connect(audio_save_button, "clicked", G_CALLBACK(audio_save), NULL);
   g_signal_connect(advanced, "clicked", G_CALLBACK(advanced_graph_open), NULL);
   g_signal_connect(audio_canvas, "scroll-event", G_CALLBACK(audio_canvas_scroll), NULL);
   srvrouting_hotkeys_register();
   g_signal_connect(audio_canvas, "key-press-event", G_CALLBACK(audio_canvas_key), NULL);
   g_signal_connect(audio_canvas, "draw", G_CALLBACK(audio_draw), NULL);
   g_signal_connect(audio_canvas, "query-tooltip", G_CALLBACK(audio_canvas_tooltip), NULL);
   g_signal_connect(audio_canvas, "button-press-event", G_CALLBACK(audio_canvas_press), NULL);
   g_signal_connect(audio_canvas, "motion-notify-event", G_CALLBACK(audio_canvas_motion), NULL);
   g_signal_connect(audio_canvas, "button-release-event", G_CALLBACK(audio_canvas_release), NULL);
   return page;
}

gboolean gtk_server_routing_result(const char *table, const char *action, dict *row, const char *profile) {
   if (!g_strcmp0(table, "server-mesh-nodes")) {
      return routing_mesh_nodes_result(action, row, profile);
   }
   /* A connection can carry responses from several mesh owners. Refuse
    * stale replies from a previously selected server before touching a
    * revision, hardware list, graph, or draft edit. */
   if (row && profile && !strcmp(profile, selected())) {
      const char *reply_owner = dict_get(row, "mesh.reply.owner", "");
      const char *wanted = routing_mesh_owner();
      if (*wanted) {
         if (strcmp(wanted, reply_owner)) {
            return TRUE;
         }
      } else if (*reply_owner && dict_get_bool(row, "mesh.reply.relayed", false) && routing_mesh_nodes) {
         for (guint i = 0; i < routing_mesh_nodes->len; i++) {
            const routing_mesh_node_t *node = g_ptr_array_index(routing_mesh_nodes, i);
            if (!strcmp(node->profile, profile) && !strcmp(node->owner, reply_owner)) {
               return TRUE;
            }
         }
      }
   }
   if (!g_strcmp0(table, "server-gpio")) return srvgpio_result(action,row,profile);
   if (!g_strcmp0(table, "audio-devices")) {
      return audio_devices_result(action, row, profile);
   }
   if (!g_strcmp0(table, "server-pipelines")) {
      return pipeline_result(action, row, profile);
   }
   if (!g_strcmp0(table, "server-sdr-devices")) {
      return audio_sdr_inventory(action, row, profile);
   }
   if (!g_strcmp0(table, "server-sdr-config") &&
       (!g_strcmp0(action, "begin") || !g_strcmp0(action, "row") || !g_strcmp0(action, "end") || !g_strcmp0(action, "removed"))) {
      return audio_sdr_status_result(action, row, profile);
   }
   if (!g_strcmp0(table, "server-sdr-config")) {
      if (!g_strcmp0(profile, audio_profile) && !g_strcmp0(selected(), audio_profile) && !g_strcmp0(action, "saved") && row && audio_status) {
         const char *name = dict_get(row, "name", "RTL-SDR");
         const gboolean persisted = !g_strcmp0(dict_get(row, "persistent", "false"), "true");
         gchar *message = g_strdup_printf("%s saved (%s). Updating Srv Routing graph…", name, persisted ? "persistent SQLite" : "temporary RAM SQLite");
         audio_status_set( message);
         g_free(message);
         /* Kiwi's attach path automatically requests JOIN. A successfully
          * configured server RTL-SDR is an equivalent RX-only receiver:
          * join its server-issued room, then allow media.available and the
          * normal JOIN confirmation to drive automatic RX subscription. */
         const char *room = dict_get(row, "room", "");
         if (*room && !rrclient_room_request_join_on_server(profile, room)) {
            audio_status_set( "RTL-SDR saved, but automatic room JOIN could not be sent.");
         }
         audio_sdr_refresh_graph();
      }
      return TRUE;
   }
   if (!g_strcmp0(table, "server-audio-routing")) {
      if (!g_strcmp0(action, "rig-deleted") && row &&
          !g_strcmp0(profile, audio_profile)) {
         audio_pending_stop(NULL);
         const char *alias = dict_get(row, "alias", "rig");
         if (dict_get_bool(row, "live", FALSE)) {
            gchar *notice = g_strdup_printf("Rig %s deleted. Reloading server graph…", alias);
            audio_status_set(notice);
            g_free(notice);
         } else {
            audio_status_set("Rig deletion saved, but live cleanup failed. Restart rrserver to finish retirement.");
         }
         audio_fetch(NULL, NULL);
         return TRUE;
      }
      if (!g_strcmp0(action, "status-rig"))
         return audio_status_runtime_result(action, row, profile);
      if (!g_strcmp0(action, "snapshot")) {
         return audio_result(row, profile);
      }
      if (!g_strcmp0(profile, audio_profile) && !g_strcmp0(selected(), audio_profile) && row &&
          (!g_strcmp0(action, "backend-failed") || !g_strcmp0(action, "rejected"))) {
         const gboolean backend = !g_strcmp0(action, "backend-failed");
         const gboolean loading_failed = !backend && !audio_loaded && audio_fetch_timer;
         if (loading_failed)
            audio_fetch_stop();
         audio_pending_stop(backend ? "backend" : "routing");
         if (backend) {
            audio_add_card_clear();
         }
         if (!backend && audio_live_apply_enabled && GTK_IS_TOGGLE_BUTTON(server_live_apply_toggle))
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(server_live_apply_toggle), FALSE);
         const char *reason = dict_get(row, "message", "Server rejected the request");
         gchar *message = g_strdup_printf("%s: %s",
                                           backend ? "Add Rig rejected" : loading_failed ? "PCM graph load rejected" : "APPLY rejected",
                                           reason);
         if (audio_status)
            audio_status_set( message);
         g_free(message);
         /* A rejected graph PUT is not a snapshot: keep all unsaved cables
          * and the original revision so the operator can fix the error. */
         return TRUE;
      }
      if (!g_strcmp0(action, "backend-staged") && row && !g_strcmp0(profile, audio_profile)) {
         audio_pending_stop("backend");
         const gboolean new_rig = !g_strcmp0(dict_get(row, "new_rig", "false"), "true");
         const gboolean live = !g_strcmp0(dict_get(row, "live", "false"), "true");
         const gboolean graph_ready = !g_strcmp0(dict_get(row, "graph_ready", "false"), "true");
         const gboolean toggle_ack = dict_get_type(row, "enabled") != VAL_END;
         const char *warning = dict_get(row, "warning", "");
         if (audio_status) {
            audio_status_set(
                               *warning ? warning :
                               toggle_ack && live ? (dict_get_bool(row, "enabled", TRUE) ?
                                  "Rig enabled; server backend restarted and routing retained." :
                                  "Rig disabled; backend stopped, TX inhibited and routing retained.") :
                               new_rig && live ? "Rig activated with default RX/TX/PTT chain on the current graph page." :
                               live ? "Rig backend/type/VFO changes reloaded live; other rigs and graph preserved." :
                               new_rig && !live ? "Rig settings saved; backend startup failed. Check server logs." :
                               "Backend configuration saved but isolated live reload failed; rig remains halted for TX safety.");
         }
         if (!audio_dirty) {
            /* Refresh the authoritative rig inventory after BOTH new and
             * existing backend edits. Otherwise an edited Hamlib model
             * appears to revert because the dialog reuses stale rows.
             * The graph is preserved while the inventory catches up. */
            /* A running backend is authoritative independently of graph
             * provisioning. Refresh the live rig catalog even when the
             * server could not lay out its default patchbay blocks. */
            guint page = (guint)g_ascii_strtoull(dict_get(row, "page", "0"), NULL, 10);
            if (new_rig && graph_ready && page) audio_active_page = page;
            const char *uuid = dict_get(row, "id", "");
            const gboolean choose_card = new_rig && graph_ready && page && *uuid &&
               strlen(uuid) < sizeof(audio_add_card_uuid) &&
               audio_add_card_alias[0] && !strcmp(profile, audio_add_card_profile) &&
               !strcmp(dict_get(row, "alias", ""), audio_add_card_alias);
            if (choose_card) {
               g_strlcpy(audio_add_card_uuid, uuid, sizeof(audio_add_card_uuid));
               audio_add_card_page = page;
               audio_add_card_deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
            } else {
               audio_add_card_clear();
            }
            audio_fetch(NULL, NULL);
            if (choose_card) {
               audio_add_card_timer = g_timeout_add(100, audio_add_card_after_rig, NULL);
            }
            if (new_rig && live && !graph_ready && audio_status)
               audio_status_set(
                                  "Rig started; routing blocks are pending. Check server routing logs.");
         }
         return TRUE;
      }
      if (g_strcmp0(profile, audio_profile) || g_strcmp0(selected(), audio_profile) || !row) {
         return TRUE;
      }
      if (!g_strcmp0(action, "rig")) {
         audio_rig_update(row);
         return TRUE;
      }
      if (!g_strcmp0(action, "modem")) {
         audio_modem_update(row);
         return TRUE;
      }

      return TRUE;
   }
   if (g_strcmp0(table, "server-routing")) {
      return FALSE;
   }
   if (!row || !editor || !*requested_profile || g_strcmp0(action, "snapshot") || g_strcmp0(profile, requested_profile) ||
       g_strcmp0(selected(), requested_profile)) {
      return TRUE;
   }
   const char *data = dict_get(row, "data", "");
   const char *rev = dict_get(row, "revision", "0");
   char *end = NULL;
   gint64 number = g_ascii_strtoll(rev, &end, 10);
   if (!end || *end || number < 0) {
      return TRUE;
   }
   current_revision = number;
   may_edit = !g_strcmp0(dict_get(row, "writable", "false"), "true");
   loaded = TRUE;
   gtk_widget_set_sensitive(save_button, may_edit);
   GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
   gtk_text_buffer_set_text(buffer, data, -1);
   gchar *title = g_strdup_printf("Revision: %" G_GINT64_FORMAT, current_revision);
   gtk_label_set_text(GTK_LABEL(revision_label), title);
   g_free(title);
   set_status(may_edit ? "Server graph loaded (owner/superadmin; inactive until runtime integration)"
                       : "Server graph loaded read-only; owner/superadmin required to edit");
   return TRUE;
}

/* Server pipeline topology is not exposed by rrserver yet. Keep the
 * second server tab and its cluster selector separate from the client
 * GStreamer pipeline model: displaying client elements here would imply
 * they belong to the selected server. */
/* Inventory is fetched from rrserver, not guessed from client GStreamer. */
static GtkWidget *pipeline_server, *pipeline_status, *pipeline_text;
static char pipeline_profile[128];
static GString *pipeline_buffer;
static void pipeline_fetch(GtkButton *button, gpointer user) {
   (void)button;
   (void)user;
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(pipeline_server));
   const char *profile = gtk_entry_get_text(GTK_ENTRY(entry));
   if (!profile || !*profile) {
      return;
   }
   g_strlcpy(pipeline_profile, profile, sizeof(pipeline_profile));
   if (!pipeline_buffer) {
      pipeline_buffer = g_string_new("");
   }
   g_string_truncate(pipeline_buffer, 0);
   gtk_label_set_text(GTK_LABEL(pipeline_text), "Requesting worker list…");
   if (routing_admin_command_event(pipeline_status, profile, "pipeline-inventory", "", NULL, NULL)) {
      gtk_label_set_text(GTK_LABEL(pipeline_status), "Request sent to the selected server");
   } else {
      pipeline_profile[0] = 0;
      gtk_label_set_text(GTK_LABEL(pipeline_status), "Unable to request pipelines");
   }
}
static void pipeline_changed(GtkComboBox *combo, gpointer data) {
   (void)combo;
   (void)data;
   pipeline_profile[0] = 0;
   if (pipeline_text) {
      gtk_label_set_text(GTK_LABEL(pipeline_text), "Refresh to inspect this server");
   }
}
static gboolean pipeline_result(const char *action, dict *row, const char *profile) {
   if (!pipeline_server || !row || !*pipeline_profile || g_strcmp0(profile, pipeline_profile)) {
      return TRUE;
   }
   GtkWidget *entry = gtk_bin_get_child(GTK_BIN(pipeline_server));
   if (g_strcmp0(gtk_entry_get_text(GTK_ENTRY(entry)), pipeline_profile)) {
      return TRUE;
   }
   if (!pipeline_buffer) {
      pipeline_buffer = g_string_new("");
   }
   if (!strcmp(action, "row")) {
      g_string_append_printf(pipeline_buffer, "%s   PID %s   IN %s B   OUT %s B   WARN %s   ERR %s\n", dict_get(row, "name", "?"), dict_get(row, "pid", "?"),
                             dict_get(row, "input_bytes", "0"), dict_get(row, "output_bytes", "0"), dict_get(row, "warnings", "0"),
                             dict_get(row, "errors", "0"));
      gtk_label_set_text(GTK_LABEL(pipeline_text), pipeline_buffer->str);
   } else if (!strcmp(action, "end")) {
      if (!pipeline_buffer->len) {
         gtk_label_set_text(GTK_LABEL(pipeline_text), "No running fwdsp pipeline workers on this server.");
      }
      gtk_label_set_text(GTK_LABEL(pipeline_status), "Live server worker inventory received (read-only)");
   }
   return TRUE;
}
GtkWidget *gtk_server_pipelines_page(void) {
   GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(page), 8);
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
   GtkWidget *label = gtk_label_new("Server:");
   pipeline_server = gtk_server_routing_server_selector();
   GtkWidget *refresh = gtk_button_new_with_label("Refresh Workers");
   gtk_widget_set_hexpand(pipeline_server, TRUE);
   gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(row), pipeline_server, TRUE, TRUE, 0);
   gtk_box_pack_start(GTK_BOX(row), refresh, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(page), row, FALSE, FALSE, 0);
   GtkWidget *note = gtk_label_new("Running fwdsp processors on the selected server. "
                                   "This is live server state; editing and device selection will be added "
                                   "after the server publishes validated pipeline recipes.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_label_set_xalign(GTK_LABEL(note), 0.);
   gtk_box_pack_start(GTK_BOX(page), note, FALSE, FALSE, 4);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   pipeline_text = gtk_label_new("Choose a server, then Refresh Workers");
   rr_gtk_status_watch(pipeline_text,"gtk.server-pipelines.inventory",LOG_CRAZY);
   gtk_label_set_selectable(GTK_LABEL(pipeline_text), TRUE);
   gtk_label_set_xalign(GTK_LABEL(pipeline_text), 0.);
   gtk_label_set_yalign(GTK_LABEL(pipeline_text), 0.);
   gtk_container_add(GTK_CONTAINER(scroll), pipeline_text);
   gtk_widget_set_vexpand(scroll, TRUE);
   gtk_box_pack_start(GTK_BOX(page), scroll, TRUE, TRUE, 0);
   pipeline_status = gtk_label_new("");
   rr_gtk_status_watch(pipeline_status,"gtk.server-pipelines",LOG_INFO);
   gtk_label_set_xalign(GTK_LABEL(pipeline_status), 0.);
   gtk_box_pack_start(GTK_BOX(page), pipeline_status, FALSE, FALSE, 0);
   g_signal_connect(refresh, "clicked", G_CALLBACK(pipeline_fetch), NULL);
   g_signal_connect(pipeline_server, "changed", G_CALLBACK(pipeline_changed), NULL);
   return page;
}
