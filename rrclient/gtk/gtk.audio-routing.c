#include <rrclient/gtk.status-log.h>
// RustyRig GTK RX routing window. Licensed under the project's MIT/GPL terms.
#include <gtk/gtk.h>
#include <pango/pangocairo.h>
#include <gio/gio.h>
#include <math.h>
#include <stdio.h>
#include <rrclient/local.modem.h>
#include <rrclient/modem.capabilities.h>
#include <rrclient/local.bridge.h>
#include <rrclient/sercom.h>
#include <rrclient/connman.h>
#include <librustyaxe/json.h>
#include <librustyui/patchbay.h>
#include <librustyui/patchbay.history.h>
#include <librustyui/gtk.patchbay.history.h>
#include <librustyui/patchbay.group.h>
#include <librustyui/patchbay.menu.h>
#include <librustyui/patchbay.arrange.h>
#include <librustyui/patchbay.style.h>
#include <librustyui/patchbay.blocks.h>
#include <librustyui/gtk.patchbay.page.h>
#include <librustyui/gtk.patchbay.controls.h>
#include <librustyui/gtk.patchbay.wire-info.h>
#include <librustyscript/signal.gate.h>
#include <librustyaxe/event-bus.h>
#include <librustyaxe/config.h>
#include <rrclient/audio.h>
#include <rrclient/logic.model.h>
#include <rrclient/audio.logic.h>
#include <rrclient/audio.graph.h>
#include <rrclient/gtk/gtk.graph.h>
#include <rrclient/gtk/gtk.core.h>
#include <rrclient/database.h>
#include <rrclient/hotkeys.h>
#include "gtk.hotkey.h"
#include "gtk.audio-routing.h"
#include "gtk.profile.h"
#include "gtk.soundboard.h"
#include "gtk.file-editor.h"
#include <rrclient/soundboard.h>
#include <rrclient/audio.blocks.h>
#include "gtk.chat.h"
#include "gtk.tuning-group.h"
#include "gtk.canvas-marks.h"
#include "gtk.floating-panel.h"
#include "gtk.serial.h"
#include <rrclient/vrig.audio.h>
#include "gtk.control-graph.h"
#include "gtk.routing-pins.h"
#include "gtk.wire-sag.h"
#include "gtk.server-routing.h"
#include "gtk.help.h"
#include "gtk.pipeline-editor.h"
#ifdef RR_HAVE_GSTREAMER
#include <gst/gst.h>
#endif
/* Uses the Config editor's validated cfg merge and dirty-state handling. */
extern gboolean gtk_pipeline_editor_apply_output(GtkWidget *, const gchar *, gchar **);
extern GtkWidget *main_notebook;

static GtkWidget *routing_window, *split_rx, *ear_volume[2];
static bool volume_updating;
static GtkWidget *routing_overlay, *routing_body;
static RRFloatPanel *routing_panel;
static GtkWidget *volume_popover, *volume_grid;
/* Embedded tool page: deliberately omitted from the visible main tab strip. */
static GtkWidget *graph_page;
static GtkWidget *graph_canvas;
static rr_audio_graph_snapshot_t *graph_snapshot;
/* Draw core-declared plugin sockets. Exact I/Q labels select a visual
 * accent only; they never alter the declared signal type or wire identity.
 * Buffers are partitioned by node to keep pointers stable for this frame. */
#define ROUTING_PLUGIN_PORTS_PER_NODE RR_AUDIO_GRAPH_MAX_TYPED_PORTS_PER_NODE
static rr_gtk_graph_port_t routing_plugin_ports[RR_AUDIO_GRAPH_MAX_NODES][ROUTING_PLUGIN_PORTS_PER_NODE];
static char routing_plugin_labels[RR_AUDIO_GRAPH_MAX_NODES][ROUTING_PLUGIN_PORTS_PER_NODE][24];
static rr_gtk_graph_signal_t routing_plugin_signal(guint32 type) {
   switch (type) {
      case RR_SIGNAL_BOOL: return RR_GTK_GRAPH_SIGNAL_BOOLEAN;
      case RR_SIGNAL_NUMBER: return RR_GTK_GRAPH_SIGNAL_NUMBER;
      case RR_SIGNAL_PCM: return RR_GTK_GRAPH_SIGNAL_AUDIO;
      case RR_SIGNAL_SERIAL: return RR_GTK_GRAPH_SIGNAL_SERIAL;
      case RR_SIGNAL_SPECTRUM: return RR_GTK_GRAPH_SIGNAL_SPECTRUM;
      case RR_SIGNAL_STRING: return RR_GTK_GRAPH_SIGNAL_TEXT;
      case RR_SIGNAL_IQ: return RR_GTK_GRAPH_SIGNAL_IQ;
      case RR_SIGNAL_REAL: return RR_GTK_GRAPH_SIGNAL_REAL;
      default: return 0;
   }
}
/* A renderer ordinal is not a signal type. In particular, IQ/I/Q
 * sockets must never fall through the legacy PCM-mixer drag resolver. */
static guint32 routing_plugin_ordinal_signal(guint node, gint ordinal,
                                            gboolean input) {
   if (!graph_snapshot || node >= graph_snapshot->node_count || ordinal < 0)
      return 0;
   guint row = 0;
   for (guint i = 0; i < graph_snapshot->typed_port_count &&
                      i < RR_AUDIO_GRAPH_MAX_TYPED_PORTS; i++) {
      const rr_ag_view_port_t *port = &graph_snapshot->typed_ports[i];
      if (port->node != node || port->output == input)
         continue;
      if ((gint)row++ == ordinal)
         return port->signal_type;
   }
   return 0;
}
static gint routing_plugin_socket_position(guint node, guint32 socket) {
   if (!graph_snapshot || node >= graph_snapshot->node_count) return -1;
   gint slot = 0;
   for (guint i = 0; i < graph_snapshot->typed_port_count &&
                     i < RR_AUDIO_GRAPH_MAX_TYPED_PORTS; i++) {
      const rr_ag_view_port_t *port = &graph_snapshot->typed_ports[i];
      if (port->node != node || !routing_plugin_signal(port->signal_type))
         continue;
      if (port->socket_id == socket)
         return slot < ROUTING_PLUGIN_PORTS_PER_NODE ? slot : -1;
      slot++;
   }
   return -1;
}
static const rr_gtk_graph_port_t *routing_plugin_descriptors(const rr_ag_view_node_t *node, guint *count) {
   if (count) *count = 0;
   if (!graph_snapshot || !node || !count) return NULL;
   guint index = graph_snapshot->node_count;
   for (guint i = 0; i < graph_snapshot->node_count; i++)
      if (&graph_snapshot->nodes[i] == node) { index = i; break; }
   if (index == graph_snapshot->node_count) return NULL;
   guint inputs = 0, outputs = 0;
   for (guint i = 0; i < graph_snapshot->typed_port_count &&
                     i < RR_AUDIO_GRAPH_MAX_TYPED_PORTS; i++) {
      const rr_ag_view_port_t *port = &graph_snapshot->typed_ports[i];
      if (port->node != index || !routing_plugin_signal(port->signal_type))
         continue;
      if (*count >= ROUTING_PLUGIN_PORTS_PER_NODE) break;
      guint slot = (*count)++;
      guint row = port->output ? outputs++ : inputs++;
      g_snprintf(routing_plugin_labels[index][slot],
                 sizeof(routing_plugin_labels[index][slot]), "P%u", port->socket_id);
      routing_plugin_ports[index][slot] = (rr_gtk_graph_port_t){
         .name = port->label[0] ? port->label : routing_plugin_labels[index][slot],
         .signal = routing_plugin_signal(port->signal_type),
         .output = port->output,
         .color_variant = rr_gtk_graph_port_color_variant(routing_plugin_signal(port->signal_type), port->label),
         .x = RR_GTK_GRAPH_NODE_W * (port->output ? .91 : .09),
         /* Compact SDR blocks can expose PCM L/R plus IQ, I and Q.
          * Fit all five sockets inside the face instead of clipping Q. */
         .y = g_str_has_prefix(node->id, "local.sdr.") ?
               48. + row * 20. : 55. + row * 26.
      };
   }
   return *count ? routing_plugin_ports[index] : NULL;
}

static void graph_canvas_update_size(void);
/* Local paired trunks use the same RustyUI model as server trunks.
 * They are presentation partitions; never transmit an unvalidated signal. */
#define ROUTING_TRUNKS_KEY "audio.graph.trunks.v1"
static rrs_patch_graph_t *routing_trunk_graph;
static char routing_trunk_drag[64], routing_trunk_selected[64];
static char routing_trunk_wire_drag[64], routing_trunk_pin_drag[16];
static gboolean routing_disconnect_link(guint index, gint channel);
static double routing_trunk_wire_x, routing_trunk_wire_y;
static gboolean routing_trunk_attach_host(const char *trunk, const char *pin, gint host_index, gint channel, gboolean mixer, double local_x, double local_y);
static gboolean routing_trunk_attach_serial(const char *trunk, const char *pin, guint serial_index, guint kind, double x, double y);
static gboolean routing_trunk_resolving;
/* Restrict replayed trunk connections to their intended destination. */
static const char *routing_trunk_expected_target;
typedef struct {
   char trunk[64], pin[16], terminal[64], terminal_pin[16];
   guint signal, role, channel;
   gboolean output;
   double offset_x, offset_y;
} routing_trunk_wire_t;
static GPtrArray *routing_trunk_wires;
static gboolean routing_trunk_serial_unbind(const routing_trunk_wire_t *a, const routing_trunk_wire_t *b);
static gboolean routing_trunk_wire_exists(const routing_trunk_wire_t *wire) {
   if (!routing_trunk_graph || !wire) {
      return FALSE;
   }
   for (size_t i = 0; i < rrs_patch_link_count(routing_trunk_graph); i++) {
      const rrs_patch_link_t *link = rrs_patch_link_at(routing_trunk_graph, i);
      if (wire->output) {
         if (!strcmp(link->from, wire->terminal) && !strcmp(link->out, wire->terminal_pin) && !strcmp(link->to, wire->trunk) && !strcmp(link->in, wire->pin)) {
            return TRUE;
         }
      } else if (!strcmp(link->from, wire->trunk) && !strcmp(link->out, wire->pin) && !strcmp(link->to, wire->terminal) &&
                 !strcmp(link->in, wire->terminal_pin)) {
         return TRUE;
      }
   }
   return FALSE;
}
/* The live PCM engine sees the resolved direct source->sink route.
 * Its corresponding visual wire is instead split into two page-local
 * cables, with the A/B peer as the sole cross-page transport. */
static gboolean routing_trunk_bridges(const char *source, const char *sink) {
   if (!source || !sink || !routing_trunk_graph || !routing_trunk_wires) {
      return FALSE;
   }
   for (guint i = 0; i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *a = g_ptr_array_index(routing_trunk_wires, i);
      if (!a->output || strcmp(a->terminal, source) || !routing_trunk_wire_exists(a)) {
         continue;
      }
      const char *peer = rrs_patch_trunk_peer(routing_trunk_graph, a->trunk);
      for (guint j = 0; peer && j < routing_trunk_wires->len; j++) {
         const routing_trunk_wire_t *b = g_ptr_array_index(routing_trunk_wires, j);
         if (!b->output && !strcmp(b->terminal, sink) && !strcmp(b->trunk, peer) && !strcmp(b->pin, a->pin) && routing_trunk_wire_exists(b)) {
            return TRUE;
         }
      }
   }
   return FALSE;
}
static void routing_trunk_wires_prune(void) {
   if (!routing_trunk_wires) {
      return;
   }
   for (guint i = 0; i < routing_trunk_wires->len;) {
      routing_trunk_wire_t *w = g_ptr_array_index(routing_trunk_wires, i);
      if (!routing_trunk_wire_exists(w)) {
         g_ptr_array_remove_index(routing_trunk_wires, i);
      } else {
         i++;
      }
   }
}

static double routing_trunk_drag_dx, routing_trunk_drag_dy;
static void routing_trunks_sync_pages(void) {
   if (!routing_trunk_graph) {
      return;
   }
   guint highest = 1;
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      rr_page_info_t page;
      if (rr_logic_page_at(i, &page)) {
         highest = MAX(highest, page.id);
      }
   }
   while (rrs_patch_page_count(routing_trunk_graph) < highest && rrs_patch_page_count(routing_trunk_graph) < RRS_PATCH_MAX_PAGES) {
      if (!rrs_patch_page_add(routing_trunk_graph, "", "", NULL)) {
         break;
      }
   }
}
static void routing_trunks_save(void) {
   if (!routing_trunk_graph) {
      return;
   }
   GKeyFile *file = g_key_file_new();
   guint count = 0;
   for (size_t i = 0; i < rrs_patch_node_count(routing_trunk_graph); i++) {
      const rrs_patch_node_t *a = rrs_patch_node_at(routing_trunk_graph, i);
      if (!a || !rrs_patch_trunk_is_a(routing_trunk_graph, a->id)) {
         continue;
      }
      const char *peer = rrs_patch_trunk_peer(routing_trunk_graph, a->id);
      const rrs_patch_node_t *b = rrs_patch_node_find(routing_trunk_graph, peer);
      if (!b) {
         continue;
      }
      char group[32];
      g_snprintf(group, sizeof(group), "trunk.%u", count++);
      g_key_file_set_string(file, group, "a", a->id);
      g_key_file_set_string(file, group, "b", b->id);
      g_key_file_set_string(file, group, "label", rrs_patch_trunk_label(routing_trunk_graph, a->id));
      g_key_file_set_double(file, group, "ax", a->x);
      g_key_file_set_double(file, group, "ay", a->y);
      g_key_file_set_double(file, group, "bx", b->x);
      g_key_file_set_double(file, group, "by", b->y);
      g_key_file_set_integer(file, group, "apage", (int)a->page_id);
      g_key_file_set_integer(file, group, "bpage", (int)b->page_id);
   }
   routing_trunk_wires_prune();
   for (guint i = 0; routing_trunk_wires && i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *w = g_ptr_array_index(routing_trunk_wires, i);
      char group[40];
      g_snprintf(group, sizeof(group), "terminal.%u", i);
      g_key_file_set_string(file, group, "trunk", w->trunk);
      g_key_file_set_string(file, group, "pin", w->pin);
      g_key_file_set_string(file, group, "terminal", w->terminal);
      g_key_file_set_string(file, group, "terminal_pin", w->terminal_pin);
      g_key_file_set_integer(file, group, "signal", (int)w->signal);
      g_key_file_set_integer(file, group, "role", (int)w->role);
      g_key_file_set_integer(file, group, "channel", (int)w->channel);
      g_key_file_set_boolean(file, group, "output", w->output);
      g_key_file_set_double(file, group, "offset_x", w->offset_x);
      g_key_file_set_double(file, group, "offset_y", w->offset_y);
   }
   gchar *data = g_key_file_to_data(file, NULL, NULL);
   rrclient_database_setting_set(ROUTING_TRUNKS_KEY, data);
   g_free(data);
   g_key_file_unref(file);
}
static void routing_trunks_ensure(void) {
   if (routing_trunk_graph) {
      routing_trunks_sync_pages();
      return;
   }
   routing_trunk_graph = rrs_patch_graph_new();
   if (!routing_trunk_graph) {
      return;
   }
   routing_trunks_sync_pages();
   gchar *saved = rrclient_database_setting_get(ROUTING_TRUNKS_KEY);
   if (!saved) {
      return;
   }
   GKeyFile *file = g_key_file_new();
   if (g_key_file_load_from_data(file, saved, -1, G_KEY_FILE_NONE, NULL)) {
      gsize count = 0;
      gchar **groups = g_key_file_get_groups(file, &count);
      for (gsize i = 0; i < count; i++) {
         if (!g_str_has_prefix(groups[i], "trunk.")) {
            continue;
         }
         gchar *a = g_key_file_get_string(file, groups[i], "a", NULL);
         gchar *b = g_key_file_get_string(file, groups[i], "b", NULL);
         double ax = g_key_file_get_double(file, groups[i], "ax", NULL);
         double ay = g_key_file_get_double(file, groups[i], "ay", NULL);
         double bx = g_key_file_get_double(file, groups[i], "bx", NULL);
         double by = g_key_file_get_double(file, groups[i], "by", NULL);
         gint ap = g_key_file_get_integer(file, groups[i], "apage", NULL);
         gint bp = g_key_file_get_integer(file, groups[i], "bpage", NULL);
         if (a && b && ap >= 1 && bp >= 1 && ap <= RRS_PATCH_MAX_PAGES && bp <= RRS_PATCH_MAX_PAGES && isfinite(ax) && isfinite(ay) && isfinite(bx) &&
             isfinite(by) && ax >= 0 && ay >= 0 && bx >= 0 && by >= 0) {
            while (rrs_patch_page_count(routing_trunk_graph) < (size_t)MAX(ap, bp) && rrs_patch_page_count(routing_trunk_graph) < RRS_PATCH_MAX_PAGES) {
               if (!rrs_patch_page_add(routing_trunk_graph, "", "", NULL)) {
                  break;
               }
            }
            if (rrs_patch_trunk_add(routing_trunk_graph, a, ax, ay, b, bx, by)) {
               gchar *label = g_key_file_get_string(file, groups[i], "label", NULL);
               if (label) (void)rrs_patch_trunk_set_label(routing_trunk_graph, a, label);
               g_free(label);
               (void)rrs_patch_node_set_page(routing_trunk_graph, a, (uint32_t)ap);
               (void)rrs_patch_node_set_page(routing_trunk_graph, b, (uint32_t)bp);
            }
         }
         g_free(a);
         g_free(b);
      }
      for (gsize i = 0; i < count; i++) {
         if (!g_str_has_prefix(groups[i], "terminal.")) {
            continue;
         }
         routing_trunk_wire_t *w = g_new0(routing_trunk_wire_t, 1);
         gchar *trunk = g_key_file_get_string(file, groups[i], "trunk", NULL);
         gchar *pin = g_key_file_get_string(file, groups[i], "pin", NULL);
         gchar *terminal = g_key_file_get_string(file, groups[i], "terminal", NULL);
         gchar *term_pin = g_key_file_get_string(file, groups[i], "terminal_pin", NULL);
         gint signal = g_key_file_get_integer(file, groups[i], "signal", NULL);
         gint role = g_key_file_get_integer(file, groups[i], "role", NULL);
         gint channel = g_key_file_get_integer(file, groups[i], "channel", NULL);
         gboolean output = g_key_file_get_boolean(file, groups[i], "output", NULL);
         double dx = g_key_file_get_double(file, groups[i], "offset_x", NULL);
         double dy = g_key_file_get_double(file, groups[i], "offset_y", NULL);
         const rrs_patch_node_t *trunk_node = trunk ? rrs_patch_node_find(routing_trunk_graph, trunk) : NULL;
         if (trunk_node && pin && terminal && term_pin && strlen(trunk) < sizeof(w->trunk) && strlen(pin) < sizeof(w->pin) &&
             strlen(terminal) < sizeof(w->terminal) && strlen(term_pin) < sizeof(w->terminal_pin) && signal > 0 && signal <= RR_SIGNAL_IQ && role >= 0 &&
             role <= 2 && channel >= 0 && channel < 32 && isfinite(dx) && isfinite(dy) && fabs(dx) < 1000. && fabs(dy) < 1000. &&
             rrui_trunk_attach_terminal(routing_trunk_graph, trunk, pin, terminal, term_pin, (unsigned)signal, (unsigned)role, output, trunk_node->page_id)) {
            g_strlcpy(w->trunk, trunk, sizeof(w->trunk));
            g_strlcpy(w->pin, pin, sizeof(w->pin));
            g_strlcpy(w->terminal, terminal, sizeof(w->terminal));
            g_strlcpy(w->terminal_pin, term_pin, sizeof(w->terminal_pin));
            w->signal = (guint)signal;
            w->role = (guint)role;
            w->channel = (guint)channel;
            w->output = output;
            w->offset_x = dx;
            w->offset_y = dy;
            if (!routing_trunk_wires) {
               routing_trunk_wires = g_ptr_array_new_with_free_func(g_free);
            }
            g_ptr_array_add(routing_trunk_wires, w);
         } else {
            g_free(w);
         }
         g_free(trunk);
         g_free(pin);
         g_free(terminal);
         g_free(term_pin);
      }
      g_strfreev(groups);
   }
   g_key_file_unref(file);
   g_free(saved);
}
static gboolean routing_trunk_hit(double x, double y, char id[64]) {
   routing_trunks_ensure();
   if (!routing_trunk_graph) {
      return FALSE;
   }
   for (size_t k = rrs_patch_node_count(routing_trunk_graph); k > 0; k--) {
      const rrs_patch_node_t *n = rrs_patch_node_at(routing_trunk_graph, k - 1);
      if (!n || n->page_id != rr_logic_canvas_get_page() || !rrs_patch_trunk_peer(routing_trunk_graph, n->id)) {
         continue;
      }
      rrui_trunk_block_t block;
      if (!rrui_trunk_block(routing_trunk_graph, n->id, &block)) {
         continue;
      }
      if (x >= block.x && x <= block.x + block.width && y >= block.y && y <= block.y + block.height) {
         g_strlcpy(id, n->id, 64);
         return TRUE;
      }
   }
   return FALSE;
}

static gboolean routing_trunk_properties(const char *id) {
   routing_trunks_ensure();
   const char *label = routing_trunk_graph ? rrs_patch_trunk_label(routing_trunk_graph, id) : NULL;
   if (!label) return FALSE;
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWindow *parent = GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
   char updated[RRS_PATCH_TRUNK_LABEL_MAX];
   if (!rr_gtk_graph_trunk_label_edit(parent, label, updated)) return TRUE;
   if (strcmp(label, updated) && rrs_patch_trunk_set_label(routing_trunk_graph, id, updated)) {
      routing_trunks_save();
      graph_canvas_update_size();
   }
   return TRUE;
}
static void routing_trunk_properties_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   routing_trunk_properties(g_object_get_data(G_OBJECT(item), "trunk-id"));
}
static gboolean routing_trunk_pin_hit(double x, double y, char id[64], char pin[16]) {
   routing_trunks_ensure();
   if (!routing_trunk_graph) {
      return FALSE;
   }
   for (size_t i = rrs_patch_node_count(routing_trunk_graph); i > 0; i--) {
      const rrs_patch_node_t *node = rrs_patch_node_at(routing_trunk_graph, i - 1);
      if (!node || node->page_id != rr_logic_canvas_get_page() || !rrs_patch_trunk_peer(routing_trunk_graph, node->id)) {
         continue;
      }
      rrui_trunk_block_t shape;
      if (!rrui_trunk_block(routing_trunk_graph, node->id, &shape)) {
         continue;
      }
      for (size_t j = 0; j < shape.count; j++) {
         const rrui_trunk_pin_t *p = &shape.pins[j];
         if (hypot(x - shape.x - p->x, y - shape.y - p->y) <= 15.) {
            g_strlcpy(id, node->id, 64);
            g_strlcpy(pin, p->id, 16);
            return TRUE;
         }
      }
   }
   return FALSE;
}
static gboolean routing_trunk_detach_wire(const routing_trunk_wire_t *w) {
   if (!w || !routing_trunk_wires || !routing_trunk_graph || !routing_trunk_wire_exists(w)) {
      return FALSE;
   }
   const char *peer = rrs_patch_trunk_peer(routing_trunk_graph, w->trunk);
   const routing_trunk_wire_t *mate = NULL;
   for (guint i = 0; peer && i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *candidate = g_ptr_array_index(routing_trunk_wires, i);
      if (candidate->output == w->output || strcmp(candidate->trunk, peer) || strcmp(candidate->pin, w->pin)) {
         continue;
      }
      mate = candidate;
      break;
   }
   if (mate && w->signal == RR_SIGNAL_SERIAL) {
      if (!routing_trunk_serial_unbind(w, mate)) {
         return FALSE;
      }
   } else if (mate) {
      const char *source = w->output ? w->terminal : mate->terminal;
      const char *sink = w->output ? mate->terminal : w->terminal;
      gint channel = (gint)(w->output ? mate->channel : w->channel);
      gboolean disabled = FALSE;
      for (guint i = 0; graph_snapshot && i < graph_snapshot->link_count; i++) {
         const rr_ag_view_link_t *link = &graph_snapshot->links[i];
         if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count) {
            continue;
         }
         if (strcmp(graph_snapshot->nodes[link->src].id, source) || strcmp(graph_snapshot->nodes[link->dst].id, sink)) {
            continue;
         }
         disabled = routing_disconnect_link(i, channel);
         if (disabled) {
            break;
         }
      }
      /* Do not hide an executable route merely because its live graph
       * snapshot has not caught up yet, or the backend rejected removal. */
      if (!disabled) {
         return FALSE;
      }
   }
   if (!rrui_trunk_detach_terminal(routing_trunk_graph, w->trunk, w->pin, w->terminal, w->terminal_pin, w->output)) {
      return FALSE;
   }
   for (guint i = 0; i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *record = g_ptr_array_index(routing_trunk_wires, i);
      if (!strcmp(record->trunk, w->trunk) && !strcmp(record->pin, w->pin) && !strcmp(record->terminal, w->terminal) &&
          !strcmp(record->terminal_pin, w->terminal_pin)) {
         g_ptr_array_remove_index(routing_trunk_wires, i);
         break;
      }
   }
   routing_trunks_save();
   graph_canvas_update_size();
   return TRUE;
}
static void routing_trunk_disconnect_menu(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const routing_trunk_wire_t *w = g_object_get_data(G_OBJECT(item), "trunk-wire");
   if (!routing_trunk_detach_wire(w)) {
      GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                 "Cannot disconnect this trunk cable");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "The live route is still active or has not appeared in the "
                                                                           "routing snapshot. Refresh the graph and try again.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   }
}
static void routing_trunk_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   routing_trunks_ensure();
   if (!routing_trunk_graph) {
      return;
   }
   const char *id = g_object_get_data(G_OBJECT(item), "trunk-id");
   guint page = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "page"));
   if (!id) {
      return;
   }
   gboolean ok = page ? rrui_trunk_send_to_page(routing_trunk_graph, id, page) : TRUE;
   if (!page) {
      const char *peer = rrs_patch_trunk_peer(routing_trunk_graph, id);
      char other[64] = {0};
      if (peer) {
         g_strlcpy(other, peer, sizeof(other));
      }
      for (guint i = 0; ok && routing_trunk_wires && i < routing_trunk_wires->len;) {
         routing_trunk_wire_t copy = *(routing_trunk_wire_t *)g_ptr_array_index(routing_trunk_wires, i);
         if (strcmp(copy.trunk, id) && strcmp(copy.trunk, other)) {
            i++;
            continue;
         }
         ok = routing_trunk_detach_wire(&copy);
         /* Successful removal compacts the array; revisit index i. */
      }
      if (ok) {
         ok = rrs_patch_node_remove(routing_trunk_graph, id);
      }
   }
   if (!ok) {
      GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                 "Trunk still has an active route");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "Disconnect the connected terminals first. The existing live "
                                                                           "route was not removed, so the paired trunk remains visible.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   }
   if (ok) {
      if (!strcmp(routing_trunk_selected, id)) {
         routing_trunk_selected[0] = 0;
      }
      routing_trunks_save();
      if (graph_canvas) {
         gtk_widget_queue_draw(graph_canvas);
      }
   }
}
static void routing_send_to_page_menu(GtkWidget *menu, const char *target);
static gboolean routing_trunk_context(GdkEventButton *event, double x, double y) {
   char id[64];
   if (!routing_trunk_hit(x, y, id)) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *edit = gtk_menu_item_new_with_label("Properties");
   g_object_set_data_full(G_OBJECT(edit), "trunk-id", g_strdup(id), g_free);
   g_signal_connect(edit, "activate", G_CALLBACK(routing_trunk_properties_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), edit);
   routing_send_to_page_menu(menu, id);
   GtkWidget *wires = gtk_menu_item_new_with_label("Wires");
   GtkWidget *wire_submenu = gtk_menu_new();
   guint count = 0;
   for (guint i = 0; routing_trunk_wires && i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *w = g_ptr_array_index(routing_trunk_wires, i);
      if (strcmp(w->trunk, id) || !routing_trunk_wire_exists(w)) {
         continue;
      }
      char *label = g_strdup_printf("Disconnect %s — %s", w->pin, w->terminal);
      GtkWidget *option = gtk_menu_item_new_with_label(label);
      g_free(label);
      g_object_set_data_full(G_OBJECT(option), "trunk-wire", g_memdup2(w, sizeof(*w)), g_free);
      g_signal_connect(option, "activate", G_CALLBACK(routing_trunk_disconnect_menu), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(wire_submenu), option);
      count++;
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(wires), wire_submenu);
   gtk_widget_set_sensitive(wires, count > 0);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), wires);
   GtkWidget *remove = gtk_menu_item_new_with_label("Delete trunk pair");
   g_object_set_data_full(G_OBJECT(remove), "trunk-id", g_strdup(id), g_free);
   g_signal_connect(remove, "activate", G_CALLBACK(routing_trunk_menu_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}
/* Highlight roots are stable IDs, independent of selection and snapshots. */
static GHashTable *routing_wire_highlights;
/* A client preference, shared with Srv Routing. Auto mode is intentionally
 * limited to one selected block; explicit Highlight supports groups. */
#define ROUTING_AUTO_HIGHLIGHT_KEY "audio.graph.highlight-selected-cables"
static gboolean routing_auto_highlight_enabled;
static gboolean routing_auto_highlight_loaded;
static GtkWidget *routing_auto_highlight_checkbox;
extern void gtk_server_routing_auto_highlight_sync(gboolean enabled);
gboolean rr_gtk_routing_auto_highlight_get(void) {
   if (!routing_auto_highlight_loaded) {
      char *saved = rrclient_database_setting_get(ROUTING_AUTO_HIGHLIGHT_KEY);
      routing_auto_highlight_enabled = !saved || !strcmp(saved, "1") || !g_ascii_strcasecmp(saved, "true");
      g_free(saved);
      routing_auto_highlight_loaded = TRUE;
   }
   return routing_auto_highlight_enabled;
}
static void routing_auto_highlight_changed(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   routing_auto_highlight_loaded = TRUE;
   routing_auto_highlight_enabled = gtk_toggle_button_get_active(toggle);
   rrclient_database_setting_set(ROUTING_AUTO_HIGHLIGHT_KEY, routing_auto_highlight_enabled ? "1" : "0");
   gtk_server_routing_auto_highlight_sync(routing_auto_highlight_enabled);
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}
void rr_gtk_routing_auto_highlight_set(gboolean enabled) {
   routing_auto_highlight_loaded = TRUE;
   routing_auto_highlight_enabled = !!enabled;
   rrclient_database_setting_set(ROUTING_AUTO_HIGHLIGHT_KEY, enabled ? "1" : "0");
   if (GTK_IS_TOGGLE_BUTTON(routing_auto_highlight_checkbox) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(routing_auto_highlight_checkbox)) != !!enabled) {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(routing_auto_highlight_checkbox), !!enabled);
   }
   gtk_server_routing_auto_highlight_sync(!!enabled);
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}

static gboolean routing_rackbay_view;
typedef struct {
   gchar *selector, *title;
   guint8 finish;
   rr_gtk_rack_control_t controls[24];
   guint control_count;
} routing_rackbay_template_t;
static GPtrArray *routing_rackbay_templates;
static gboolean routing_rackbay_dirty = TRUE;
static rr_event_token_t routing_rackbay_token;
static void routing_rackbay_template_free(gpointer p) {
   routing_rackbay_template_t *t = p;
   for (guint i = 0; i < t->control_count; i++) {
      g_free((gpointer)t->controls[i].label);
      g_free((gpointer)t->controls[i].property);
   }
   g_free(t->selector);
   g_free(t->title);
   g_free(t);
}
static void routing_rackbay_templates_refresh(void) {
   g_clear_pointer(&routing_rackbay_templates, g_ptr_array_unref);
   routing_rackbay_templates = g_ptr_array_new_with_free_func(routing_rackbay_template_free);
   gchar *data = rrclient_database_setting_get("rackbay.modules.v1");
   GKeyFile *key = g_key_file_new();
   if (data && g_key_file_load_from_data(key, data, -1, G_KEY_FILE_NONE, NULL)) {
      gsize n = 0;
      gchar **groups = g_key_file_get_groups(key, &n);
      for (gsize i = 0; i < n && i < 128; i++) {
         if (!g_str_has_prefix(groups[i], "module.")) {
            continue;
         }
         const char *selector = groups[i] + 7;
         gchar *title = g_key_file_get_string(key, groups[i], "title", NULL);
         gchar *finish = g_key_file_get_string(key, groups[i], "finish", NULL);
         if (!selector[0] || !title || !*title) {
            g_free(title);
            g_free(finish);
            continue;
         }
         routing_rackbay_template_t *t = g_new0(routing_rackbay_template_t, 1);
         t->selector = g_strdup(selector);
         t->title = title;
         t->finish = !g_strcmp0(finish, "silver") ? 1 : !g_strcmp0(finish, "copper") ? 2 : !g_strcmp0(finish, "blue") ? 3 : 0;
         gsize control_count = 0;
         gchar **properties = g_key_file_get_string_list(key, groups[i], "controls", &control_count, NULL);
         for (gsize j = 0; properties && j < control_count && t->control_count < G_N_ELEMENTS(t->controls); j++) {
            gchar *kind_key = g_strdup_printf("control.%s.kind", properties[j]);
            gchar *label_key = g_strdup_printf("control.%s.label", properties[j]);
            gchar *kind = g_key_file_get_string(key, groups[i], kind_key, NULL);
            gchar *label = g_key_file_get_string(key, groups[i], label_key, NULL);
            rr_gtk_rack_control_kind_t type = RR_GTK_RACK_TEXT;
            gboolean valid = TRUE;
            if (!g_strcmp0(kind, "knob")) {
               type = RR_GTK_RACK_KNOB;
            } else if (!g_strcmp0(kind, "slider")) {
               type = RR_GTK_RACK_SLIDER;
            } else if (!g_strcmp0(kind, "meter")) {
               type = RR_GTK_RACK_METER;
            } else if (!g_strcmp0(kind, "switch")) {
               type = RR_GTK_RACK_SWITCH;
            } else if (!g_strcmp0(kind, "led")) {
               type = RR_GTK_RACK_LED;
            } else if (!g_strcmp0(kind, "text")) {
               type = RR_GTK_RACK_TEXT;
            } else {
               valid = FALSE;
            }
            if (valid && label && *label) {
               rr_gtk_rack_control_t *control = &t->controls[t->control_count++];
               control->kind = type;
               control->property = g_strdup(properties[j]);
               control->label = label;
               label = NULL;
               gchar *min_key = g_strdup_printf("control.%s.min", properties[j]);
               gchar *max_key = g_strdup_printf("control.%s.max", properties[j]);
               control->minimum = g_key_file_get_double(key, groups[i], min_key, NULL);
               control->maximum = g_key_file_get_double(key, groups[i], max_key, NULL);
               g_free(min_key);
               g_free(max_key);
            }
            g_free(kind_key);
            g_free(label_key);
            g_free(kind);
            g_free(label);
         }
         g_strfreev(properties);
         g_ptr_array_add(routing_rackbay_templates, t);
         g_free(finish);
      }
      g_strfreev(groups);
   }
   g_free(data);
   g_key_file_unref(key);
   routing_rackbay_dirty = FALSE;
}
static void routing_rackbay_updated(const char *event, const char *data, rrconn_t *conn, void *user) {
   (void)event;
   (void)data;
   (void)conn;
   (void)user;
   routing_rackbay_dirty = TRUE;
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}

static void routing_rackbay_changed(GtkToggleButton *button, gpointer unused);
static void routing_rackbay_apply(gboolean enabled, gboolean persist);

static GtkWidget *audio_tabs, *pipeline_editor_widget;
static char *graph_focus_id;
static GtkWidget *graph_profiles;
static GtkWidget *graph_profile_load_button, *graph_profile_save_button, *graph_profile_remove_button;
static gboolean graph_profile_updating;
static void graph_profile_modified(void);
static void graph_profile_update_buttons(void);

static rr_audio_stream_snapshot_t *routing_rx_snapshot;
struct routing_compact_control;
static void routing_compact_sync(void);
static void routing_compact_page_update(void);
extern void gtk_script_gui_patchbay_update(void);
static void routing_compact_draw(cairo_t *cr);
static gboolean routing_compact_hit(double x, double y, gboolean double_click);
static gboolean routing_delete_selected(void);
static gboolean routing_auto_plumb(void);
static void routing_context_append_actions(GtkWidget *menu, const char *target);
static gboolean routing_disconnect_link(guint index, gint channel);
static void routing_refresh_menu(GtkMenuItem *item, gpointer unused);
static gboolean routing_compact_drag_motion(double x, double y);
static gboolean routing_compact_drag_release(double x, double y);
static void routing_compact_restore(void);
static void routing_compact_save(const struct routing_compact_control *control);
static gboolean graph_gain_at(double x, double y, gint *source, gint *channel, gboolean *port);
static gboolean routing_controls_visible = TRUE;
static gboolean routing_effects_visible = TRUE;
static gboolean routing_modems_visible = TRUE;
static gboolean routing_logic_visible = TRUE;
static gboolean routing_show_inactive_blocks = TRUE;
/* Hide only the view representation. Underlying DSP/modem graph stays intact. */
/* A voltage probe is a real number-only sink. Its script-created face
 * may be placed independently; the socket follows this graph block. */
static const rr_gtk_graph_port_t routing_voltage_input_ports[] = {{"0-10 V", RR_GTK_GRAPH_SIGNAL_NUMBER, FALSE, 0., RR_GTK_GRAPH_PIN_MONO_Y, FALSE}};
/* PCM and device nodes share the logic graph's stable page IDs, but
 * their placement is presentation metadata: moving a block never changes
 * the running DSP pipeline. Older layouts default to Page 1. */
static GHashTable *routing_block_pages;
static gboolean routing_saved_room_identity(const char *profile, const char *room, char out[64]);
static const char *routing_page_identity(const char *id, char canonical[64]) {
   unsigned slot = 0;
   char tail = 0;
   if (sscanf(id, "modem%u.tx%c", &slot, &tail) == 1 && slot) {
      g_snprintf(canonical, 64, "modem%u.rx", slot);
      return canonical;
   }
   /* A room's page survives process-local client-rx-N ID changes too. */
   if (g_str_has_prefix(id, "client-rx-") || g_str_has_prefix(id, "saved.rx."))
      for (guint i = 0; graph_snapshot && i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (!strcmp(id, node->id) &&
             routing_saved_room_identity(node->stream_profile, node->stream_room, canonical))
            return canonical;
      }
   return id;
}
static uint32_t routing_block_page(const char *id) {
   if (!id || !*id) {
      return 1;
   }
   if (rr_logic_find(id)) {
      return rr_logic_page_of(id);
   }
   char canonical[64];
   id = routing_page_identity(id, canonical);
   if (!routing_block_pages) {
      routing_block_pages = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   gpointer value = NULL;
   if (g_hash_table_lookup_extended(routing_block_pages, id, NULL, &value)) {
      return GPOINTER_TO_UINT(value);
   }
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
   char *key = g_strdup_printf("audio.graph.node-page.%s", hash);
   char *saved = rrclient_database_setting_get(key);
   guint64 page = saved ? g_ascii_strtoull(saved, NULL, 10) : 1;
   g_free(saved);
   g_free(key);
   g_free(hash);
   uint32_t result = page > 0 && page <= UINT32_MAX ? (uint32_t)page : 1;
   g_hash_table_insert(routing_block_pages, g_strdup(id), GUINT_TO_POINTER(result));
   return result;
}
static gboolean routing_block_on_page(const char *id) {
   return routing_block_page(id) == rr_logic_canvas_get_page();
}
static void routing_block_assign_page(const char *id, uint32_t page) {
   if (!id || !*id || !page) {
      return;
   }
   char canonical[64];
   id = routing_page_identity(id, canonical);
   if (!routing_block_pages) {
      routing_block_pages = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   g_hash_table_replace(routing_block_pages, g_strdup(id), GUINT_TO_POINTER(page));
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
   char *key = g_strdup_printf("audio.graph.node-page.%s", hash);
   char value[24];
   g_snprintf(value, sizeof(value), "%u", page);
   rrclient_database_setting_set(key, value);
   g_free(key);
   g_free(hash);
}
static gint64 graph_missing_since[RR_AUDIO_GRAPH_MAX_NODES];
/* The last known patch is a *presentation blueprint*, not an executable DSP
 * graph. Offline devices must remain positionable between sessions without
 * pretending to have an open worker or a live PCM cable. */
#define ROUTING_BLUEPRINT_KEY "audio.graph.saved-topology.v1"
static char *routing_blueprint_last;

static void routing_blueprint_text(GKeyFile *file, const char *group, const char *field, char *out, gsize size);
/* Explicitly authored wires are independent of the core snapshot. The
 * endpoints are stable IDs; snapshot array offsets are never persisted. */
typedef struct {
   char id[40], from[64], to[64];
   rr_ag_link_type_t kind;
   guint8 src_channels, dst_channels, control_pin;
   unsigned source_port, destination_port, signal_type;
   rrui_patch_wire_state_t state;
   gint64 last_attempt;
   gboolean pending; /* Not yet acknowledged by a runtime snapshot. */
} routing_wire_intent_t;
static GPtrArray *routing_wire_intents;
static void routing_intents_ensure(void) {
   if (!routing_wire_intents)
      routing_wire_intents = g_ptr_array_new_with_free_func(g_free);
}
static const char *routing_wire_endpoint(const rr_ag_view_node_t *n, char out[64]) {
   if ((g_str_has_prefix(n->id, "client-rx-") ||
        g_str_has_prefix(n->id, "saved.rx.")) &&
       routing_saved_room_identity(n->stream_profile, n->stream_room, out))
      return out;
   return n->id;
}
static gboolean routing_intent_matches(const routing_wire_intent_t *intent,
                                       const rr_audio_graph_snapshot_t *g,
                                       const rr_ag_view_link_t *edge) {
   if (!g || edge->src >= g->node_count || edge->dst >= g->node_count)
      return FALSE;
   char from[64], to[64];
   return !strcmp(intent->from, routing_wire_endpoint(&g->nodes[edge->src], from)) &&
          !strcmp(intent->to, routing_wire_endpoint(&g->nodes[edge->dst], to)) &&
          intent->kind == edge->kind &&
          intent->src_channels == edge->src_channels &&
          intent->dst_channels == edge->dst_channels &&
          intent->control_pin == edge->control_pin;
}
static void routing_intent_add(const rr_audio_graph_snapshot_t *g,
                               const rr_ag_view_link_t *edge) {
   if (!g || edge->src >= g->node_count || edge->dst >= g->node_count)
      return;
   routing_intents_ensure();
   for (guint i = 0; i < routing_wire_intents->len; i++)
      if (routing_intent_matches(g_ptr_array_index(routing_wire_intents, i), g, edge))
         return;
   if (routing_wire_intents->len >= RR_AUDIO_GRAPH_MAX_LINKS) {
      Log(LOG_WARN, "gtk.routing", "Cannot retain another saved cable: graph limit reached");
      return;
   }
   routing_wire_intent_t *intent = g_new0(routing_wire_intent_t, 1);
   char from[64], to[64];
   g_strlcpy(intent->from, routing_wire_endpoint(&g->nodes[edge->src], from), sizeof(intent->from));
   g_strlcpy(intent->to, routing_wire_endpoint(&g->nodes[edge->dst], to), sizeof(intent->to));
   char *uuid = g_uuid_string_random();
   g_strlcpy(intent->id, uuid, sizeof(intent->id));
   g_free(uuid);
   intent->kind = edge->kind;
   intent->src_channels = edge->src_channels;
   intent->dst_channels = edge->dst_channels;
   intent->control_pin = edge->control_pin;
   intent->source_port = edge->src_channels == RR_AG_CHANNEL_RIGHT ? 1u : 0u;
   intent->destination_port = edge->kind == RR_AG_NUMBER ? edge->control_pin :
                              edge->dst_channels == RR_AG_CHANNEL_RIGHT ? 1u : 0u;
   intent->signal_type = edge->kind == RR_AG_NUMBER ? RR_SIGNAL_NUMBER :
                         edge->kind == RR_AG_CONTROL ? RR_SIGNAL_BOOL : RR_SIGNAL_PCM;
   intent->state = RRUI_PATCH_WIRE_PENDING;
   intent->pending = TRUE;
   g_ptr_array_add(routing_wire_intents, intent);
}
static void routing_intent_remove(const rr_audio_graph_snapshot_t *g,
                                  const rr_ag_view_link_t *edge) {
   for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len;) {
      const routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
      if (routing_intent_matches(intent, g, edge))
         g_ptr_array_remove_index(routing_wire_intents, i);
      else
         i++;
   }
}
static void routing_intent_drop_node(const rr_ag_view_node_t *node) {
   if (!node || !routing_wire_intents) return;
   char normalized[64];
   const char *id = routing_wire_endpoint(node, normalized);
   for (guint i = 0; i < routing_wire_intents->len;) {
      const routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
      if (!strcmp(intent->from, id) || !strcmp(intent->to, id))
         g_ptr_array_remove_index(routing_wire_intents, i);
      else
         i++;
   }
}
static void routing_intents_restore(GKeyFile *file, const rr_audio_graph_snapshot_t *g) {
   routing_intents_ensure();
   g_ptr_array_set_size(routing_wire_intents, 0);
   if (!g_key_file_has_group(file, "intents")) {
      /* Upgrade the old blueprint once, retaining its intended topology. */
      for (guint i = 0; g && i < g->link_count; i++)
         routing_intent_add(g, &g->links[i]);
      return;
   }
   gint count = g_key_file_get_integer(file, "intents", "count", NULL);
   if (count < 0 || count > RR_AUDIO_GRAPH_MAX_LINKS) return;
   for (gint i = 0; i < count; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "intent.%d", i);
      routing_wire_intent_t *intent = g_new0(routing_wire_intent_t, 1);
      routing_blueprint_text(file, section, "id", intent->id, sizeof(intent->id));
      routing_blueprint_text(file, section, "from", intent->from, sizeof(intent->from));
      routing_blueprint_text(file, section, "to", intent->to, sizeof(intent->to));
      intent->kind = g_key_file_get_integer(file, section, "kind", NULL);
      intent->src_channels = g_key_file_get_integer(file, section, "src_channels", NULL);
      intent->dst_channels = g_key_file_get_integer(file, section, "dst_channels", NULL);
      intent->control_pin = g_key_file_get_integer(file, section, "control_pin", NULL);
      intent->source_port = g_key_file_has_key(file, section, "source_port", NULL) ?
         g_key_file_get_integer(file, section, "source_port", NULL) :
         intent->src_channels == RR_AG_CHANNEL_RIGHT ? 1u : 0u;
      intent->destination_port = g_key_file_has_key(file, section, "destination_port", NULL) ?
         g_key_file_get_integer(file, section, "destination_port", NULL) :
         intent->kind == RR_AG_NUMBER ? intent->control_pin :
         intent->dst_channels == RR_AG_CHANNEL_RIGHT ? 1u : 0u;
      intent->signal_type = g_key_file_has_key(file, section, "signal_type", NULL) ?
         g_key_file_get_integer(file, section, "signal_type", NULL) :
         intent->kind == RR_AG_NUMBER ? RR_SIGNAL_NUMBER :
         intent->kind == RR_AG_CONTROL ? RR_SIGNAL_BOOL : RR_SIGNAL_PCM;
      intent->state = RRUI_PATCH_WIRE_PENDING;
      intent->pending = TRUE;
      if (*intent->from && *intent->to && intent->kind >= RR_AG_NORMAL &&
          intent->kind <= RR_AG_NUMBER && intent->src_channels <= 3 &&
          intent->dst_channels <= 3)
         g_ptr_array_add(routing_wire_intents, intent);
      else
         g_free(intent);
   }
}
static void routing_intents_save(GKeyFile *file) {
   g_key_file_set_integer(file, "intents", "count",
                          routing_wire_intents ? (gint)routing_wire_intents->len : 0);
   for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
      const routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
      char section[32];
      g_snprintf(section, sizeof(section), "intent.%u", i);
      g_key_file_set_string(file, section, "id", intent->id);
      g_key_file_set_string(file, section, "from", intent->from);
      g_key_file_set_string(file, section, "to", intent->to);
      g_key_file_set_integer(file, section, "kind", intent->kind);
      g_key_file_set_integer(file, section, "src_channels", intent->src_channels);
      g_key_file_set_integer(file, section, "dst_channels", intent->dst_channels);
      g_key_file_set_integer(file, section, "control_pin", intent->control_pin);
      g_key_file_set_integer(file, section, "source_port", (gint)intent->source_port);
      g_key_file_set_integer(file, section, "destination_port", (gint)intent->destination_port);
      g_key_file_set_integer(file, section, "signal_type", (gint)intent->signal_type);
   }
}
static gboolean routing_intent_present(const routing_wire_intent_t *intent,
                                        const rr_audio_graph_snapshot_t *g) {
   for (guint i = 0; i < g->link_count; i++)
      if (routing_intent_matches(intent, g, &g->links[i]))
         return TRUE;
   return FALSE;
}
static gboolean routing_wire_is_pending(const rr_audio_graph_snapshot_t *g,
                                        const rr_ag_view_link_t *link) {
   for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
      const routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
      if (intent->pending && routing_intent_matches(intent, g, link))
         return TRUE;
   }
   return FALSE;
}
static void routing_intents_merge(rr_audio_graph_snapshot_t *g,
                                  const rr_audio_graph_snapshot_t *runtime) {
   for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
      routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
      /* Only an observed core edge can acknowledge a requested wire.
       * The display graph already contains ghosts from earlier refreshes. */
      gboolean observed = routing_intent_present(intent, runtime);
      gboolean src_online = FALSE, dst_online = FALSE;
      for (guint j = 0; j < runtime->node_count; j++) {
         const rr_ag_view_node_t *n = &runtime->nodes[j];
         char stable[64];
         const char *id = routing_wire_endpoint(n, stable);
         gboolean online = n->health != RR_AG_STOPPED && n->health != RR_AG_FAILED;
         if (!strcmp(id, intent->from)) src_online = online;
         if (!strcmp(id, intent->to)) dst_online = online;
      }
      rrui_patch_wire_ref_t wire = {0};
      g_strlcpy(wire.uuid, intent->id, sizeof(wire.uuid));
      g_strlcpy(wire.source, intent->from, sizeof(wire.source));
      g_strlcpy(wire.destination, intent->to, sizeof(wire.destination));
      wire.source_port = intent->source_port;
      wire.destination_port = intent->destination_port;
      wire.signal_type = intent->signal_type;
      intent->state = rrui_patch_wire_ref_observe(&wire, src_online, dst_online,
                                                  observed, FALSE, FALSE);
      intent->pending = intent->state != RRUI_PATCH_WIRE_LIVE;
      if (!intent->pending || g->link_count >= RR_AUDIO_GRAPH_MAX_LINKS ||
          routing_intent_present(intent, g))
         continue;
      gint src = -1, dst = -1;
      for (guint j = 0; j < g->node_count; j++) {
         char canonical[64];
         const char *id = routing_wire_endpoint(&g->nodes[j], canonical);
         if (!strcmp(intent->from, id)) src = (gint)j;
         if (!strcmp(intent->to, id)) dst = (gint)j;
      }
      if (src < 0 || dst < 0) continue;
      g->links[g->link_count++] = (rr_ag_view_link_t){
         .src = (guint)src, .dst = (guint)dst, .kind = intent->kind,
         .src_channels = intent->src_channels,
         .dst_channels = intent->dst_channels,
         .channels = intent->src_channels,
         .control_pin = intent->control_pin};
   }
}

/* Reconcile only routable RX signal paths. Unknown plugin pins remain
 * pending rather than reporting a connection that core did not apply.
 * No PTT/TX edge may be implicitly reactivated. */
static gboolean routing_intent_activate_supported(const routing_wire_intent_t *wire,
                                                   const rr_ag_view_node_t *src,
                                                   const rr_ag_view_node_t *dst) {
   if (!wire || wire->kind != RR_AG_NORMAL || !wire->src_channels ||
       !wire->dst_channels || !src || !dst)
      return FALSE;
   const char *from = src->id, *to = dst->id;
   if (!strcmp(to, "tx.mix") || g_str_has_prefix(to, "rig.") ||
       g_str_has_suffix(to, ".tx") || g_str_has_suffix(from, ".tx"))
      return FALSE;
   char route = wire->dst_channels == 3 ? 'S' :
                wire->dst_channels == 2 ? 'R' : 'L';
   if (g_str_has_prefix(from, "client-rx-") && !strcmp(to, "rx.mix")) {
      /* Multiple persisted channel cords are one core route mask.
       * Issuing L then R separately would overwrite the first wire. */
      unsigned mask = 0;
      for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
         const routing_wire_intent_t *peer = g_ptr_array_index(routing_wire_intents, i);
         if (peer->kind == RR_AG_NORMAL && !strcmp(peer->from, wire->from) &&
             !strcmp(peer->to, wire->to))
            mask |= peer->dst_channels;
      }
      if (!mask || (mask & ~RR_AG_CHANNEL_STEREO))
         return FALSE;
      audio_request_rx_stream_route(from, mask == RR_AG_CHANNEL_STEREO ? 'S' :
                                           mask == RR_AG_CHANNEL_RIGHT ? 'R' : 'L');
      return TRUE;
   }
   unsigned fx = 0;
   char tail = 0;
   if (sscanf(to, "proc.lv2.%u%c", &fx, &tail) == 1 &&
       fx && fx <= RR_AUDIO_EFFECT_MAX &&
       wire->dst_channels != RR_AG_CHANNEL_STEREO) {
      rr_audio_effect_request_t req = {
         .action = 'R', .slot = fx,
         .channel = wire->dst_channels == 2 ? 1u : 0u
      };
      if (src->channels == 2 &&
          (g_str_has_prefix(from, "proc.lv2.") ||
           g_str_has_prefix(from, "soundboard."))) {
         g_snprintf(req.source, sizeof(req.source), "%s.%c", from,
                    wire->src_channels == 2 ? 'R' : 'L');
      } else {
         g_strlcpy(req.source, from, sizeof(req.source));
      }
      audio_request_effect_block(&req);
      return TRUE;
   }
   fx = 0;
   if (sscanf(from, "proc.lv2.%u%c", &fx, &tail) == 1 &&
       fx && fx <= RR_AUDIO_EFFECT_MAX && !strcmp(to, "rx.mix") &&
       wire->src_channels != RR_AG_CHANNEL_STEREO) {
      rr_audio_effect_request_t req = {
         .action = 'O', .slot = fx,
         .channel = wire->src_channels == 2 ? 1u : 0u,
         .output = route
      };
      audio_request_effect_block(&req);
      return TRUE;
   }
   return FALSE;
}
static void routing_intents_activate(const rr_audio_graph_snapshot_t *graph) {
   gint64 now = g_get_monotonic_time();
   for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
      routing_wire_intent_t *wire = g_ptr_array_index(routing_wire_intents, i);
      if (!wire->pending || (wire->last_attempt &&
          now - wire->last_attempt < 5 * G_USEC_PER_SEC))
         continue;
      gint a = -1, b = -1;
      for (guint j = 0; j < graph->node_count; j++) {
         char stable[64];
         const char *id = routing_wire_endpoint(&graph->nodes[j], stable);
         if (!strcmp(id, wire->from)) a = (gint)j;
         if (!strcmp(id, wire->to)) b = (gint)j;
      }
      if (a < 0 || b < 0 || graph_missing_since[a] || graph_missing_since[b])
         continue;
      const rr_ag_view_node_t *src = &graph->nodes[a], *dst = &graph->nodes[b];
      if (src->health == RR_AG_FAILED || dst->health == RR_AG_FAILED ||
          src->health == RR_AG_STOPPED || dst->health == RR_AG_STOPPED)
         continue;
      if (routing_intent_activate_supported(wire, src, dst)) {
         wire->last_attempt = now;
         Log(LOG_INFO, "gtk.routing",
             "Reactivating requested cable %s %s -> %s; awaiting core confirmation",
             wire->id, src->id, dst->id);
      }
   }
}
/* Offline utility processors retain their signal pin layout. */
static GHashTable *routing_saved_utility_kinds;
static char routing_saved_utility_kind(const char *id) {
   return routing_saved_utility_kinds ?
      (char)GPOINTER_TO_UINT(g_hash_table_lookup(routing_saved_utility_kinds, id)) : 0;
}
static void routing_saved_utility_set(const char *id, char kind) {
   if (!id || !*id || !kind) return;
   if (!routing_saved_utility_kinds)
      routing_saved_utility_kinds = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   g_hash_table_replace(routing_saved_utility_kinds, g_strdup(id), GUINT_TO_POINTER((unsigned char)kind));
}
/* client-rx-N is process-local. The saved presentation identity instead
 * follows its server profile and room, independent of connect order. */
static gboolean routing_saved_room_identity(const char *profile, const char *room, char out[64]) {
   if (!profile || !*profile || !room || !*room)
      return FALSE;
   char *normalized = g_ascii_strdown(room, -1);
   char *identity = g_strdup_printf("%s/%s", profile, normalized);
   char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
   g_snprintf(out, 64, "saved.rx.%.24s", digest);
   g_free(digest);
   g_free(identity);
   g_free(normalized);
   return TRUE;
}
/* Upgrade pre-stable-ID placements once, including the Rackbay layout and
 * per-page position. Never reset an already populated stable identity. */
static void routing_migrate_room_layout(const char *prior_id, const char *saved_id) {
   char *previous_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, prior_id, -1);
   char *stable_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, saved_id, -1);
   const char *prefixes[] = {"audio.graph.layout.", "audio.rackbay.layout.", "audio.graph.node-page."};
   for (guint i = 0; i < G_N_ELEMENTS(prefixes); i++) {
      char *old_key = g_strdup_printf("%s%s", prefixes[i], previous_hash);
      char *new_key = g_strdup_printf("%s%s", prefixes[i], stable_hash);
      char *old_value = rrclient_database_setting_get(old_key);
      char *new_value = rrclient_database_setting_get(new_key);
      if (old_value && *old_value && (!new_value || !*new_value))
         rrclient_database_setting_set(new_key, old_value);
      g_free(new_value);
      g_free(old_value);
      g_free(new_key);
      g_free(old_key);
   }
   g_free(stable_hash);
   g_free(previous_hash);
}
static void routing_blueprint_text(GKeyFile *file, const char *group, const char *field,
                                   char *out, gsize size) {
   char *value = g_key_file_get_string(file, group, field, NULL);
   g_strlcpy(out, value ? value : "", size);
   g_free(value);
}
static rr_audio_graph_snapshot_t *routing_blueprint_restore(void) {
   char *saved = rrclient_database_setting_get(ROUTING_BLUEPRINT_KEY);
   if (!saved || !*saved || strlen(saved) > 512 * 1024) {
      g_free(saved);
      return NULL;
   }
   GKeyFile *file = g_key_file_new();
   if (!g_key_file_load_from_data(file, saved, -1, G_KEY_FILE_NONE, NULL)) {
      g_key_file_unref(file);
      g_free(saved);
      return NULL;
   }
   const gint nodes = g_key_file_get_integer(file, "graph", "nodes", NULL);
   const gint links = g_key_file_get_integer(file, "graph", "links", NULL);
   if (nodes < 0 || nodes > RR_AUDIO_GRAPH_MAX_NODES || links < 0 || links > RR_AUDIO_GRAPH_MAX_LINKS) {
      g_key_file_unref(file);
      g_free(saved);
      return NULL;
   }
   rr_audio_graph_snapshot_t *graph = g_new0(rr_audio_graph_snapshot_t, 1);
   graph->node_count = (guint)nodes;
   graph->link_count = (guint)links;
   gboolean valid = TRUE;
   for (guint i = 0; i < graph->node_count && valid; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "node.%u", i);
      rr_ag_view_node_t *n = &graph->nodes[i];
      routing_blueprint_text(file, section, "id", n->id, sizeof(n->id));
      n->type = g_key_file_get_integer(file, section, "type", NULL);
      n->route = (char)g_key_file_get_integer(file, section, "route", NULL);
      n->channels = (guint8)g_key_file_get_integer(file, section, "channels", NULL);
      n->rate_hz = (guint32)g_key_file_get_integer(file, section, "rate", NULL);
      n->downstream_rate_hz = (guint32)g_key_file_get_integer(file, section, "downstream", NULL);
      n->pcm_output = g_key_file_get_boolean(file, section, "pcm_output", NULL);
      n->sample_format = g_key_file_get_integer(file, section, "sample_format", NULL);
      if (audio_local_sdr_source_id(n->id)) {
         n->pcm_output = TRUE;
         n->channels = 1;
         n->rate_hz = n->downstream_rate_hz = 16000;
         n->sample_format = RR_PCM_S16LE;
      }
      n->read_only = g_key_file_get_boolean(file, section, "read_only", NULL);
      routing_blueprint_text(file, section, "rig", n->rig, sizeof(n->rig));
      routing_blueprint_text(file, section, "profile", n->stream_profile, sizeof(n->stream_profile));
      routing_blueprint_text(file, section, "room", n->stream_room, sizeof(n->stream_room));
       if (g_str_has_prefix(n->id, "proc.utility.")) {
          int kind = g_key_file_get_integer(file, section, "utility_kind", NULL);
          if (kind > 0 && kind <= 255)
             routing_saved_utility_set(n->id, (char)kind);
       }
      /* Never reuse an ephemeral client-rx-N identity from the previous
       * process: the same numeric ID may now represent another receiver. */
      if (g_str_has_prefix(n->id, "client-rx-") && *n->stream_profile && *n->stream_room) {
         char stable[64];
         if (routing_saved_room_identity(n->stream_profile, n->stream_room, stable)) {
            routing_migrate_room_layout(n->id, stable);
            g_strlcpy(n->id, stable, sizeof(n->id));
         }
      }
      n->health = RR_AG_STOPPED;
      valid = *n->id && n->type >= RR_AG_SOURCE && n->type <= RR_AG_SINK &&
              (!n->route || strchr("SLRM", n->route));
      for (guint j = 0; j < i && valid; j++)
         if (!strcmp(graph->nodes[j].id, n->id)) valid = FALSE;
   }
   for (guint i = 0; i < graph->link_count && valid; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "link.%u", i);
      rr_ag_view_link_t *e = &graph->links[i];
      e->src = (guint32)g_key_file_get_integer(file, section, "src", NULL);
      e->dst = (guint32)g_key_file_get_integer(file, section, "dst", NULL);
      e->kind = g_key_file_get_integer(file, section, "kind", NULL);
      e->src_channels = (guint8)g_key_file_get_integer(file, section, "src_channels", NULL);
      e->dst_channels = (guint8)g_key_file_get_integer(file, section, "dst_channels", NULL);
      e->channels = e->src_channels;
      e->control_pin = (guint8)g_key_file_get_integer(file, section, "control_pin", NULL);
      valid = e->src < graph->node_count && e->dst < graph->node_count &&
              e->kind >= RR_AG_NORMAL && e->kind <= RR_AG_NUMBER;
   }
   if (valid)
      routing_intents_restore(file, graph);
   g_key_file_unref(file);
   g_free(saved);
   if (!valid) {
      Log(LOG_WARN, "gtk.routing", "Discarding invalid persisted Routing blueprint");
      g_free(graph);
      return NULL;
   }
   Log(LOG_INFO, "gtk.routing", "Restored %u saved Routing blocks and %u connections for offline editing",
       graph->node_count, graph->link_count);
   return graph;
}
static void routing_blueprint_save(const rr_audio_graph_snapshot_t *graph) {
   if (!graph || graph->node_count > RR_AUDIO_GRAPH_MAX_NODES || graph->link_count > RR_AUDIO_GRAPH_MAX_LINKS)
      return;
   GKeyFile *file = g_key_file_new();
   g_key_file_set_integer(file, "graph", "nodes", (gint)graph->node_count);
   g_key_file_set_integer(file, "graph", "links", (gint)graph->link_count);
   for (guint i = 0; i < graph->node_count; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "node.%u", i);
      const rr_ag_view_node_t *n = &graph->nodes[i];
      g_key_file_set_string(file, section, "id", n->id);
      g_key_file_set_integer(file, section, "type", n->type);
      g_key_file_set_integer(file, section, "route", n->route);
      g_key_file_set_integer(file, section, "channels", n->channels);
      g_key_file_set_integer(file, section, "rate", (gint)n->rate_hz);
      g_key_file_set_integer(file, section, "downstream", (gint)n->downstream_rate_hz);
      g_key_file_set_boolean(file, section, "pcm_output", n->pcm_output);
      g_key_file_set_integer(file, section, "sample_format", n->sample_format);
      g_key_file_set_boolean(file, section, "read_only", n->read_only);
      g_key_file_set_string(file, section, "rig", n->rig);
      g_key_file_set_string(file, section, "profile", n->stream_profile);
      g_key_file_set_string(file, section, "room", n->stream_room);
       if (g_str_has_prefix(n->id, "proc.utility.")) {
          unsigned slot = 0;
          rr_audio_utility_info_t info;
          char kind = routing_saved_utility_kind(n->id);
          if (sscanf(n->id, "proc.utility.%u", &slot) == 1 &&
              rr_audio_utility_get(slot, &info)) {
             kind = info.kind;
             routing_saved_utility_set(n->id, kind);
          }
          if (kind)
             g_key_file_set_integer(file, section, "utility_kind", (unsigned char)kind);
       }
   }
   for (guint i = 0; i < graph->link_count; i++) {
      char section[32];
      g_snprintf(section, sizeof(section), "link.%u", i);
      const rr_ag_view_link_t *e = &graph->links[i];
      g_key_file_set_integer(file, section, "src", (gint)e->src);
      g_key_file_set_integer(file, section, "dst", (gint)e->dst);
      g_key_file_set_integer(file, section, "kind", e->kind);
      g_key_file_set_integer(file, section, "src_channels", e->src_channels);
      g_key_file_set_integer(file, section, "dst_channels", e->dst_channels);
      g_key_file_set_integer(file, section, "control_pin", e->control_pin);
   }
   routing_intents_save(file);
   char *text = g_key_file_to_data(file, NULL, NULL);
   if (text && g_strcmp0(text, routing_blueprint_last)) {
      if (rrclient_database_setting_set(ROUTING_BLUEPRINT_KEY, text)) {
         g_free(routing_blueprint_last);
         routing_blueprint_last = g_strdup(text);
      } else {
         Log(LOG_WARN, "gtk.routing", "Could not persist Routing's offline block blueprint");
      }
   }
   g_free(text);
   g_key_file_unref(file);
}
static gboolean routing_same_snapshot_node(const rr_ag_view_node_t *old, const rr_ag_view_node_t *now) {
   if (old->type != now->type)
      return FALSE;
   const gboolean old_ephemeral = g_str_has_prefix(old->id, "saved.rx.") || g_str_has_prefix(old->id, "client-rx-");
   const gboolean now_ephemeral = g_str_has_prefix(now->id, "client-rx-");
   if (old_ephemeral && now_ephemeral) {
      /* RX stream indices are temporary: one room can reconnect under a
       * different index, and an old index can be reused for another room.
       * A stable profile/room identity must match in either case. */
      return *old->stream_profile && *old->stream_room &&
             *now->stream_profile && *now->stream_room &&
             !strcmp(old->stream_profile, now->stream_profile) &&
             !g_ascii_strcasecmp(old->stream_room, now->stream_room);
   }
   return !strcmp(old->id, now->id);
}
/* Reserve a layout slot even when the user temporarily hides inactive,
 * modem or effect blocks. This is geometry, not a visibility filter:
 * switching a checkbox must never make an occupied location available. */
static gboolean routing_pcm_node_reserved(const rr_ag_view_node_t *node) {
   if (!node || !routing_block_on_page(node->id))
      return FALSE;
   /* Explicitly disabled implicit legacy devices aren't physical blocks. */
   if (!strcmp(node->id, "local.src.dsp0") &&
       (!g_strcmp0(cfg_get("audio.capture-device"), "none") ||
        (!g_strcmp0(cfg_get("audio.capture-device"), "default") && (!cfg_get("audio.capture-devices") || !*cfg_get("audio.capture-devices"))))) {
      return FALSE;
   }
   if (!strcmp(node->id, "sink.client.dsp0") && !g_strcmp0(cfg_get("audio.playback-device"), "none")) {
      return FALSE;
   }
   return TRUE;
}
static gboolean routing_pcm_node_visible(const rr_ag_view_node_t *node) {
   if (!routing_pcm_node_reserved(node))
      return FALSE;
   gboolean inactive = node->health != RR_AG_HEALTHY;
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         if (&graph_snapshot->nodes[i] == node) {
            inactive |= graph_missing_since[i] != 0;
            break;
         }
      }
   }
   if (!rrui_patch_block_visible(routing_show_inactive_blocks, inactive, node->health == RR_AG_FAILED))
      return FALSE;
   if (!routing_modems_visible && g_str_has_prefix(node->id, "modem")) {
      return FALSE;
   }
   if (!routing_effects_visible && g_str_has_prefix(node->id, "proc.lv2.")) {
      return FALSE;
   }
   return TRUE;
}
static gint routing_control_drag_index = -1;
static void routing_compact_bounds(double *width, double *height);
static void routing_effect_refresh(void);
static void routing_effect_draw(cairo_t *cr);
static void routing_effect_bounds(double *width, double *height);
static gboolean routing_effect_press(double x, double y, gboolean dbl);
static gboolean routing_effect_motion(double x, double y);
static gboolean routing_effect_release(void);

/* Preserve display order through transient disconnects. Only GTK owns this history: the core graph and audio routing never contain retired nodes. */
#define GRAPH_GHOST_US (15 * G_USEC_PER_SEC)

/* Explicit user refresh skips the normal 15-second vanished-node grace. */
static gboolean graph_force_prune;

/* Fit when practical, but never shrink the default canvas below 80% just to squeeze a wide patchbay into a small window. Wheel/panel zoom may still zoom
 * further out. */
static double graph_zoom = 1.0, graph_wheel_zoom = 1.0;
static double graph_scale = 1.0, graph_offset_x, graph_offset_y;
static gboolean group_dragging;
/* Horizontal panning cannot expose space before the graph's left edge. Zero is the auto-centered starting position when the graph fits. */
static double graph_pan_x, graph_pan_y;

static GtkWidget *routing_zoom_slider;
static gboolean routing_zoom_sync;
/* Each page is its own visual workspace. Persist viewport independently
 * of the shared DSP/logic graph and never inherit another page's pan. */
static void routing_page_view_save(uint32_t page) {
   if (!page) {
      return;
   }
   char zoom[G_ASCII_DTOSTR_BUF_SIZE], panx[G_ASCII_DTOSTR_BUF_SIZE], pany[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_dtostr(zoom, sizeof(zoom), graph_wheel_zoom);
   g_ascii_dtostr(panx, sizeof(panx), graph_pan_x);
   g_ascii_dtostr(pany, sizeof(pany), graph_pan_y);
   char *key = g_strdup_printf("audio.graph.page.%u.viewport", page);
   char *value = g_strdup_printf("%s;%s;%s", zoom, panx, pany);
   rrclient_database_setting_set(key, value);
   g_free(value);
   g_free(key);
}
static void routing_page_view_restore(uint32_t page) {
   graph_wheel_zoom = 1.;
   graph_pan_x = graph_pan_y = 0.;
   char *key = g_strdup_printf("audio.graph.page.%u.viewport", page);
   char *value = rrclient_database_setting_get(key);
   if (value) {
      gchar **parts = g_strsplit(value, ";", 4);
      if (g_strv_length(parts) == 3) {
         char *end = NULL;
         double zoom = g_ascii_strtod(parts[0], &end);
         if (end && !*end && isfinite(zoom)) {
            graph_wheel_zoom = CLAMP(zoom, .10, 6.);
         }
         double panx = g_ascii_strtod(parts[1], &end);
         if (end && !*end && isfinite(panx)) {
            graph_pan_x = CLAMP(panx, -100000., 0.);
         }
         double pany = g_ascii_strtod(parts[2], &end);
         if (end && !*end && isfinite(pany)) {
            graph_pan_y = CLAMP(pany, -100000., 0.);
         }
      }
      g_strfreev(parts);
   }
   g_free(value);
   g_free(key);
   if (GTK_IS_RANGE(routing_zoom_slider)) {
      routing_zoom_sync = TRUE;
      gtk_range_set_value(GTK_RANGE(routing_zoom_slider), graph_wheel_zoom);
      routing_zoom_sync = FALSE;
   }
}

static void graph_canvas_update_size(void);
static void routing_marks_switch_page(uint32_t page);
static void routing_marks_ensure(void);
static void routing_graph_clear_selection(void);
static GtkWidget *routing_logic_pages_combo;
static gboolean routing_logic_pages_filling;
static void routing_logic_page_fill(uint32_t select_id) {
   if (!GTK_IS_COMBO_BOX_TEXT(routing_logic_pages_combo)) return;
   routing_logic_pages_filling = TRUE;
   const size_t total = rr_logic_page_count();
   rr_page_info_t *pages = g_new0(rr_page_info_t, total);
   rrui_gtk_patch_page_item_t *items =
      g_new0(rrui_gtk_patch_page_item_t, total);
   size_t used = 0;
   for (size_t i = 0; i < total; i++) {
      if (!rr_logic_page_at(i, &pages[i])) continue;
      items[used++] = (rrui_gtk_patch_page_item_t) {
         .id = pages[i].id,
         .name = pages[i].name,
         .description = pages[i].description
      };
   }
   rrui_gtk_patch_pages_fill(GTK_COMBO_BOX_TEXT(routing_logic_pages_combo),
                             items, used, select_id);
   g_free(items);
   g_free(pages);
   routing_logic_pages_filling = FALSE;
}
static void routing_logic_page_changed(GtkComboBox *combo, gpointer unused) {
   (void)unused;
   if (routing_logic_pages_filling) {
      return;
   }
   const gchar *selected_id = gtk_combo_box_get_active_id(combo);
   if (!selected_id) return;
   const uint32_t wanted = (uint32_t)g_ascii_strtoull(selected_id, NULL, 10);
   rr_page_info_t page;
   gboolean found = FALSE;
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      if (rr_logic_page_at(i, &page) && page.id == wanted) {
         found = TRUE;
         break;
      }
   }
   if (!found) return;
   if (page.id == rr_logic_canvas_get_page()) {
      return;
   }
   routing_trunk_drag[0] = 0;
   routing_trunks_sync_pages();
   routing_page_view_save(rr_logic_canvas_get_page());
   routing_marks_switch_page(page.id);
   rr_logic_canvas_set_page(page.id);
   routing_page_view_restore(page.id);
   routing_marks_ensure();
   routing_graph_clear_selection();
   routing_compact_page_update();
   gtk_script_gui_patchbay_update();
   char number[24];
   g_snprintf(number, sizeof(number), "%u", page.id);
   rrclient_database_setting_set("audio.graph.logic.active-page", number);
   if (graph_canvas) {
      graph_canvas_update_size();
   }
}
/* Page presentation is local, never part of the DSP or control topology. */
static char *routing_page_background_key(uint32_t page) {
   return g_strdup_printf("audio.graph.page.%u.background", page);
}
static void routing_page_background_draw(cairo_t *cr) {
   char *key = routing_page_background_key(rr_logic_canvas_get_page());
   char *value = rrclient_database_setting_get(key);
   /* The page color is rendered in device pixels, before graph scaling.
    * The graphical style and validation live in librustyui. */
   if (graph_canvas)
      rrui_gtk_page_background_paint(cr, value,
          gtk_widget_get_allocated_width(graph_canvas),
          gtk_widget_get_allocated_height(graph_canvas));
   g_free(value);
   g_free(key);
}
static void routing_logic_history_capture(void);
static void routing_logic_page_edit(GtkButton *button, gpointer user) {
   const gboolean create = GPOINTER_TO_INT(user) != 0;
   const gint index = routing_logic_pages_combo ?
      gtk_combo_box_get_active(GTK_COMBO_BOX(routing_logic_pages_combo)) : -1;
   rr_page_info_t page = {.id=1};
   if (!create && (index < 0 || !rr_logic_page_at(index,&page))) return;
   GtkWidget *owner = GTK_IS_WIDGET(button) ? GTK_WIDGET(button) : graph_canvas;
   char *color_key = routing_page_background_key(page.id);
   char *saved_color = create ? NULL : rrclient_database_setting_get(color_key);
   rrui_gtk_patch_page_edit_result_t result = {0};
   const gboolean accepted = rrui_gtk_patch_page_edit_dialog(
      owner,create,page.name,page.description,saved_color,
      RR_PAGES_NAME_MAX-1,RR_PAGES_DESC_MAX-1,!create && page.id != 1,&result);
   g_free(saved_color);
   g_free(color_key);
   if (accepted) {
      /* One page mutation (including the optional batch of logic blocks)
       * must become a single graph-history step. */
      routing_logic_history_capture();
      uint32_t id = page.id;
      const gboolean deleting = result.delete_requested;
      gboolean ok = FALSE;
      if (!deleting) {
         ok = create ? rr_logic_page_add(result.name,result.description,&id) :
                       rr_logic_page_update(id,result.name,result.description);
      } else {
         /* A page is NOT permission to delete its attached hardware,
          * virtual devices or cross-page trunks. Deleting logic gates is
          * supported only with the explicit destructive checkbox. */
         routing_trunks_ensure();
         gboolean protected_blocks = FALSE;
         for (size_t i = 0; routing_trunk_graph &&
                 i < rrs_patch_node_count(routing_trunk_graph); i++) {
            const rrs_patch_node_t *n = rrs_patch_node_at(routing_trunk_graph, i);
            if (n && n->page_id == id) { protected_blocks = TRUE; break; }
         }
         for (guint i = 0; graph_snapshot && i < graph_snapshot->node_count; i++) {
            const char *block_id = graph_snapshot->nodes[i].id;
            if (routing_block_page(block_id) == id && !rr_logic_find(block_id))
               protected_blocks = TRUE;
         }
         GPtrArray *deletable = g_ptr_array_new_with_free_func(g_free);
         for (unsigned i = 0; i < rr_logic_block_count; i++) {
            const char *block_id = rr_logic_blocks[i].id;
            if (rr_logic_page_of(block_id) == id)
               g_ptr_array_add(deletable, g_strdup(block_id));
         }
         if (!protected_blocks && (result.delete_blocks || !deletable->len)) {
            gchar *backup = rr_logic_export();
            ok = backup != NULL;
            for (guint i = 0; ok && i < deletable->len; i++)
               ok = rr_logic_remove(g_ptr_array_index(deletable, i));
            if (ok) ok = rr_logic_page_remove(id);
            if (!ok && backup) (void)rr_logic_import(backup);
            g_free(backup);
         }
         g_ptr_array_unref(deletable);
         if (!ok) {
            GtkWidget *warning = gtk_message_dialog_new(GTK_IS_WINDOW(owner) ? GTK_WINDOW(owner) : NULL,
               GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
               "Cannot delete this non-empty page safely");
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(warning),
               "Move or remove hardware/audio blocks and trunk ends first. "
               "Only local logic blocks can be deleted with the explicit checkbox.");
            gtk_dialog_run(GTK_DIALOG(warning));
            gtk_widget_destroy(warning);
         } else {
            id = 1;
         }
      }
      if (ok) {
         routing_logic_history_capture();
         routing_page_view_save(rr_logic_canvas_get_page());
         /* Keep deleted-page background and annotation data in persistent
          * storage so undo restores the exact appearance. The page itself
          * is removed from the live model and cannot be selected. */
         if (!deleting) {
            char *key = routing_page_background_key(id);
            rrclient_database_setting_set(key,result.background);
            g_free(key);
         }
         routing_logic_page_fill(id);
         routing_marks_switch_page(id);
         rr_logic_canvas_set_page(id);
         routing_page_view_restore(id);
         routing_marks_ensure();
         routing_graph_clear_selection();
         routing_compact_page_update();
         gtk_script_gui_patchbay_update();
         char page_value[24];
         g_snprintf(page_value, sizeof(page_value), "%u", id);
         rrclient_database_setting_set("audio.graph.logic.active-page", page_value);
         graph_canvas_update_size();
      }
   }
   rrui_gtk_patch_page_edit_result_clear(&result);
}
static void routing_snap_checkbox_toggled(GtkToggleButton *button, gpointer unused);
static void routing_visibility_checkbox_toggled(GtkToggleButton *toggle, gpointer kind);
/* Reusable annotation layer: viewport transformations stay with the host. */
static RRMarks *routing_marks;
static GtkWidget *routing_history_undo_button, *routing_history_redo_button;
static gboolean routing_annotation_tools_visible = TRUE;
/* The tools can be hidden without hiding the ordinary Routing toolbar. */
static void routing_annotation_tools_set_visible(gboolean visible) {
   routing_annotation_tools_visible = visible;
   if (!visible && routing_marks) {
      rr_marks_release(routing_marks);
      routing_marks->tool = RR_MARK_SELECT;
   }
   rrclient_database_setting_set("audio.graph.annotation-tools-visible", visible ? "true" : "false");
}
/* Graph blocks are identified by stable node IDs; annotation attachments
 * are explicit and never inferred while graph/wires are being redrawn. */
static double routing_node_x(const rr_ag_view_node_t *node);
static double routing_node_y(const rr_ag_view_node_t *node);
static void routing_marks_sync_anchors(void) {
   if (!routing_marks || !graph_snapshot) {
      return;
   }
   for (guint i = 0; i < routing_marks->items->len; i++) {
      RRMark *mark = g_ptr_array_index(routing_marks->items, i);
      if (!mark->anchor_node || mark->kind != RR_MARK_LABEL) {
         continue;
      }
      if (routing_marks->dragging && (routing_marks->active == mark || mark->selected)) {
         continue;
      }
      mark->hidden = TRUE;
      for (guint n = 0; n < graph_snapshot->node_count; n++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[n];
         if (strcmp(node->id, mark->anchor_node)) {
            continue;
         }
         if (routing_pcm_node_visible(node)) {
            double *xy = (double *)mark->xy->data;
            xy[0] = routing_node_x(node) + mark->anchor_dx;
            xy[1] = routing_node_y(node) + mark->anchor_dy;
            mark->hidden = FALSE;
         }
         break;
      }
   }
}
static void routing_marks_attach(RRMark *mark) {
   if (!graph_snapshot || !mark || mark->kind != RR_MARK_LABEL) {
      return;
   }
   const double *xy = (const double *)mark->xy->data;
   for (guint n = 0; n < graph_snapshot->node_count; n++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[n];
      if (!routing_pcm_node_visible(node)) {
         continue;
      }
      double left = routing_node_x(node), top = routing_node_y(node);
      if (xy[0] < left || xy[0] >= left + RR_GTK_GRAPH_NODE_W || xy[1] < top || xy[1] >= top + RR_GTK_GRAPH_NODE_H) {
         continue;
      }
      g_free(mark->anchor_node);
      mark->anchor_node = g_strdup(node->id);
      mark->anchor_dx = xy[0] - left;
      mark->anchor_dy = xy[1] - top;
      mark->hidden = FALSE;
      return;
   }
   /* Dragging onto empty rail space intentionally detaches the label. */
   g_clear_pointer(&mark->anchor_node, g_free);
   mark->hidden = FALSE;
}
static void routing_marks_save(void) {
   if (!routing_marks) {
      return;
   }
   char *text = rr_marks_dump(routing_marks);
   char *key = g_strdup_printf("audio.graph.annotations.page.%u", rr_logic_canvas_get_page());
   rrclient_database_setting_set(key, text);
   g_free(key);
   g_free(text);
}

/* Only logic graphs can be replayed safely through the validated importer.
 * PCM/devices have external lifetimes and are deliberately excluded. */
static rrui_patch_history_t routing_logic_history;
static rrui_gtk_history_window_t *routing_history_window;
static gboolean routing_logic_history_ready, routing_logic_history_restoring;
static guint routing_logic_history_source;
static void routing_logic_history_capture(void) {
   if (!routing_logic_history_ready || routing_logic_history_restoring) return;
   gchar *snapshot = rr_logic_export();
   if (snapshot) {
      rrui_patch_history_capture(&routing_logic_history, snapshot);
      g_free(snapshot);
   }
}
static gboolean routing_logic_history_restore(guint index, guint64 revision, gpointer user) {
   (void)user;
   if (!routing_logic_history_ready) return FALSE;
   routing_logic_history_capture();
   if (revision != routing_logic_history.revision || index == routing_logic_history.current) return FALSE;
   const char *candidate = rrui_patch_history_at(&routing_logic_history, index);
   if (!candidate) return FALSE;
   routing_logic_history_restoring = TRUE;
   const gboolean ok = rr_logic_import(candidate);
   if (ok) {
      rrui_patch_history_commit_index(&routing_logic_history, index);
      uint32_t page = rr_logic_canvas_get_page();
      gboolean exists = FALSE;
      rr_page_info_t entry;
      for (size_t i = 0; i < rr_logic_page_count(); i++)
         if (rr_logic_page_at(i, &entry) && entry.id == page) { exists = TRUE; break; }
      if (!exists) {
         routing_marks_switch_page(1);
         rr_logic_canvas_set_page(1);
         page = 1;
      }
      routing_logic_page_fill(page);
      routing_graph_clear_selection();
      graph_canvas_update_size();
      gtk_script_gui_patchbay_update();
   }
   routing_logic_history_restoring = FALSE;
   return ok;
}
static gboolean routing_logic_history_step(gboolean redo) {
   routing_logic_history_capture();
   if (!routing_logic_history_ready || !rrui_patch_history_can_step(&routing_logic_history, redo)) return FALSE;
   guint index = redo ? routing_logic_history.current + 1 : routing_logic_history.current - 1;
   return routing_logic_history_restore(index, routing_logic_history.revision, NULL);
}
static void routing_history_show(GtkButton *button, gpointer unused) {
   (void)unused;
   routing_logic_history_capture();
   rrui_gtk_history_show(GTK_WIDGET(button), &routing_history_window, &routing_logic_history,
      "Routing — Undo History", "Local logic graph snapshots. Annotation history is separate; live PCM and device changes are not included yet.",
      routing_logic_history_restore, NULL, routing_logic_history_ready);
}
static void routing_history_refresh(void) {
   rrui_gtk_history_refresh(routing_history_window, routing_logic_history_ready);
   gboolean undo = routing_logic_history_ready &&
      rrui_patch_history_can_step(&routing_logic_history, FALSE);
   gboolean redo = routing_logic_history_ready &&
      rrui_patch_history_can_step(&routing_logic_history, TRUE);
   if (GTK_IS_WIDGET(routing_history_undo_button))
      gtk_widget_set_sensitive(routing_history_undo_button,
         undo || (routing_marks && routing_marks->undo->len > 0));
   if (GTK_IS_WIDGET(routing_history_redo_button))
      gtk_widget_set_sensitive(routing_history_redo_button,
         redo || (routing_marks && routing_marks->redo->len > 0));
}
static gboolean routing_history_step(gboolean redo) {
   if (routing_logic_history_step(redo)) return TRUE;
   if (routing_marks && rr_marks_history(routing_marks, redo)) {
      routing_marks_save();
      graph_canvas_update_size();
      return TRUE;
   }
   return FALSE;
}
static gboolean routing_logic_history_tick(gpointer unused) {
   (void)unused;
   routing_logic_history_capture();
   routing_history_refresh();
   return G_SOURCE_CONTINUE;
}
static void routing_history_clicked(GtkButton *button, gpointer ignored) {
   (void)ignored;
   routing_history_step(GTK_WIDGET(button) == routing_history_redo_button);
   routing_history_refresh();
}
void gtk_audio_routing_theme_refresh(void) {
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}
static void routing_marks_changed(gpointer unused) {
   (void)unused;
   routing_history_refresh();
   graph_canvas_update_size();
}

/* Keep persistent canvas marks independent of opening the graph window.
 * Scripts can change them on the GTK owner thread, including at startup. */
static void routing_marks_ensure(void) {
   if (routing_marks) {
      return;
   }
   routing_marks = rr_marks_new(routing_marks_changed, NULL);
   uint32_t page = rr_logic_canvas_get_page();
   char *key = g_strdup_printf("audio.graph.annotations.page.%u", page);
   char *saved = rrclient_database_setting_get(key);
   /* One-time backward compatibility: legacy marks belong to Page 1. */
   if (!saved && page == 1) {
      saved = rrclient_database_setting_get("audio.graph.annotations");
   }
   if (saved) {
      rr_marks_load(routing_marks, saved);
      g_free(saved);
   }
   g_free(key);
}
static void routing_marks_switch_page(uint32_t page) {
   (void)page;
   /* The current page's marks have already been persisted by every edit.
    * Reopen the corresponding page's own annotation layer. */
   if (routing_marks) {
      rr_marks_free(routing_marks);
      routing_marks = NULL;
   }
   routing_history_refresh();
   /* Called before rr_logic_canvas_set_page(), so defer loading until
    * the new page is active (drawing/interaction invokes ensure). */
}
static RRMark *routing_annotation_find(const char *uuid) {
   if (!uuid || !*uuid) {
      return NULL;
   }
   routing_marks_ensure();
   if (!routing_marks) {
      return NULL;
   }
   for (guint i = 0; i < routing_marks->items->len; i++) {
      RRMark *mark = g_ptr_array_index(routing_marks->items, i);
      if (!strcmp(mark->uuid, uuid) && (mark->kind == RR_MARK_LABEL || mark->kind == RR_MARK_GROUP)) {
         return mark;
      }
   }
   return NULL;
}
static gboolean routing_annotation_text_ok(const char *text) {
   if (!text || strlen(text) > 4096 || !g_utf8_validate(text, -1, NULL)) {
      return FALSE;
   }
   for (const char *p = text; *p; p = g_utf8_next_char(p)) {
      gunichar c = g_utf8_get_char(p);
      if (g_unichar_iscntrl(c) && c != '\n' && c != '\t') {
         return FALSE;
      }
   }
   return TRUE;
}
char *gtk_audio_routing_annotation_list(void) {
   routing_marks_ensure();
   GString *ids = g_string_new(NULL);
   if (routing_marks) {
      for (guint i = 0; i < routing_marks->items->len; i++) {
         RRMark *m = g_ptr_array_index(routing_marks->items, i);
         if (m->kind != RR_MARK_LABEL && m->kind != RR_MARK_GROUP) {
            continue;
         }
         if (ids->len) {
            g_string_append_c(ids, '\n');
         }
         g_string_append(ids, m->uuid);
      }
   }
   return g_string_free(ids, FALSE);
}
gboolean gtk_audio_routing_annotation_get(const char *uuid, char **text, char **font, double *x, double *y, double *wrap, bool *underline) {
   RRMark *m = routing_annotation_find(uuid);
   if (!m || m->xy->len < 2) {
      return FALSE;
   }
   if (text) {
      *text = g_strdup(m->text ? m->text : "");
   }
   if (font) {
      *font = g_strdup(m->font ? m->font : "");
   }
   if (x) {
      *x = g_array_index(m->xy, double, 0);
   }
   if (y) {
      *y = g_array_index(m->xy, double, 1);
   }
   if (wrap) {
      *wrap = m->label_width;
   }
   if (underline) {
      *underline = m->underline;
   }
   return TRUE;
}
char *gtk_audio_routing_annotation_create(const char *text, double x, double y) {
   if (!routing_annotation_text_ok(text) || !isfinite(x) || !isfinite(y) || fabs(x) > 1e7 || fabs(y) > 1e7) {
      return NULL;
   }
   routing_marks_ensure();
   if (!routing_marks || routing_marks->items->len >= 5000) {
      return NULL;
   }
   RRMark *m = rr_mark_new(RR_MARK_LABEL, x, y);
   if (!m) {
      return NULL;
   }
   m->text = g_strdup(text);
   rr_marks_checkpoint(routing_marks);
   g_ptr_array_add(routing_marks->items, m);
   char *uuid = g_strdup(m->uuid);
   routing_marks_save();
   routing_marks_changed(NULL);
   return uuid;
}
gboolean gtk_audio_routing_annotation_update(const char *uuid, const char *text, const char *font, double wrap, bool underline) {
   RRMark *m = routing_annotation_find(uuid);
   if (!m || !routing_annotation_text_ok(text) || !font || strlen(font) > 160 || !g_utf8_validate(font, -1, NULL) || !isfinite(wrap) || wrap < 0. ||
       wrap > 1200.) {
      return FALSE;
   }
   for (const char *p = font; *p; p = g_utf8_next_char(p)) {
      if (g_unichar_iscntrl(g_utf8_get_char(p))) {
         return FALSE;
      }
   }
   rr_marks_checkpoint(routing_marks);
   g_free(m->text);
   m->text = g_strdup(text);
   g_free(m->font);
   m->font = *font ? g_strdup(font) : NULL;
   m->label_width = wrap;
   m->underline = underline;
   routing_marks_save();
   routing_marks_changed(NULL);
   return TRUE;
}
gboolean gtk_audio_routing_annotation_move(const char *uuid, double x, double y) {
   RRMark *m = routing_annotation_find(uuid);
   if (!m || m->xy->len < 2 || !isfinite(x) || !isfinite(y) || fabs(x) > 1e7 || fabs(y) > 1e7) {
      return FALSE;
   }
   double dx = x - g_array_index(m->xy, double, 0);
   double dy = y - g_array_index(m->xy, double, 1);
   for (guint i = 0; i + 1 < m->xy->len; i += 2) {
      if (fabs(g_array_index(m->xy, double, i) + dx) > 1e7 || fabs(g_array_index(m->xy, double, i + 1) + dy) > 1e7) {
         return FALSE;
      }
   }
   rr_marks_checkpoint(routing_marks);
   for (guint i = 0; i + 1 < m->xy->len; i += 2) {
      g_array_index(m->xy, double, i) += dx;
      g_array_index(m->xy, double, i + 1) += dy;
   }
   g_clear_pointer(&m->anchor_node, g_free);
   m->hidden = FALSE;
   routing_marks_save();
   routing_marks_changed(NULL);
   return TRUE;
}
gboolean gtk_audio_routing_annotation_remove(const char *uuid) {
   RRMark *m = routing_annotation_find(uuid);
   if (!m) {
      return FALSE;
   }
   for (guint i = 0; i < routing_marks->items->len; i++) {
      if (g_ptr_array_index(routing_marks->items, i) != m) {
         continue;
      }
      rr_marks_checkpoint(routing_marks);
      if (routing_marks->active == m) {
         rr_marks_release(routing_marks);
      }
      g_ptr_array_remove_index(routing_marks->items, i);
      routing_marks_save();
      routing_marks_changed(NULL);
      return TRUE;
   }
   return FALSE;
}

static gint routing_script_annotation_editor;
gboolean gtk_audio_routing_annotation_editor_active(bool active) {
   g_atomic_int_set(&routing_script_annotation_editor, active);
   return TRUE;
}
static void routing_marks_edit_text(RRMark *mark) {
   /* An autoloaded script can replace the native dialog while retaining
    * native undo/persistence. When unloaded, use the old GTK editor. */
   if (mark && g_atomic_int_get(&routing_script_annotation_editor)) {
      dict *payload = dict_new();
      if (payload) {
         dict_add(payload, "uuid", mark->uuid);
         event_emit_dict("client.annotation.edit", NULL, payload);
         dict_free(payload);
         return;
      }
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons(mark->kind == RR_MARK_GROUP ? "Section title" : "Edit label-maker tape", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL,
                                  GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
   gtk_container_set_border_width(GTK_CONTAINER(body), 12);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), body, TRUE, TRUE, 0);
   GtkWidget *hint = gtk_label_new("Text, pasted emojis and line breaks are supported.");
   gtk_label_set_xalign(GTK_LABEL(hint), 0.);
   gtk_box_pack_start(GTK_BOX(body), hint, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_widget_set_size_request(scroll, 450, 130);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
   GtkWidget *view = gtk_text_view_new();
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
   gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), mark->text ? mark->text : "", -1);
   gtk_container_add(GTK_CONTAINER(scroll), view);
   gtk_box_pack_start(GTK_BOX(body), scroll, TRUE, TRUE, 0);
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(body), row, FALSE, FALSE, 0);
   GtkWidget *font = gtk_font_button_new();
   const char *fallback = routing_marks && routing_marks->label_font ? routing_marks->label_font : "Sans Bold 11";
   gtk_font_chooser_set_font(GTK_FONT_CHOOSER(font), mark->font && *mark->font ? mark->font : fallback);
   gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Font / size / bold / italic"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(row), font, TRUE, TRUE, 0);
   GtkWidget *underline = gtk_check_button_new_with_label("Underline");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(underline), mark->underline);
   gtk_box_pack_start(GTK_BOX(body), underline, FALSE, FALSE, 0);
   GtkWidget *width = gtk_spin_button_new_with_range(80., 600., 10.);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), mark->label_width > 0. ? mark->label_width : routing_marks ? routing_marks->label_width : 220.);
   GtkWidget *width_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_box_pack_start(GTK_BOX(width_row), gtk_label_new("Wrap width (px)"), FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(width_row), width, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(body), width_row, FALSE, FALSE, 0);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GtkTextIter start, end;
      GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
      gtk_text_buffer_get_bounds(buffer, &start, &end);
      char *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
      /* Avoid unbounded annotation storage and pathological layouts. */
      if (text && strlen(text) <= 4096 && g_utf8_validate(text, -1, NULL)) {
         char *selected = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(font));
         rr_marks_checkpoint(routing_marks);
         g_free(mark->text);
         mark->text = g_strdup(text);
         g_free(mark->font);
         mark->font = g_strdup(selected);
         mark->underline = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(underline));
         mark->label_width = gtk_spin_button_get_value(GTK_SPIN_BUTTON(width));
         routing_marks_changed(NULL);
         routing_marks_save();
         g_free(selected);
      }
      g_free(text);
   }
   gtk_widget_destroy(dialog);
}

/* Annotation selection is independent of block selection. Move actual
 * owned mark objects between page stores; never clone them into both pages. */
static void routing_annotation_send_page(GtkMenuItem *item, gpointer user) {
   (void)user;
   uint32_t target = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "routing-annotation-page"));
   if (!target || target == rr_logic_canvas_get_page() || !routing_marks) {
      return;
   }
   GPtrArray *source = routing_marks->items;
   guint selected = 0;
   for (guint i = 0; i < source->len; i++) {
      if (((RRMark *)g_ptr_array_index(source, i))->selected) {
         selected++;
      }
   }
   if (!selected) {
      return;
   }
   RRMarks *destination = rr_marks_new(NULL, NULL);
   char *key = g_strdup_printf("audio.graph.annotations.page.%u", target);
   char *saved = rrclient_database_setting_get(key);
   if (saved && !rr_marks_load(destination, saved)) {
      g_warning("Patchbay: failed to load annotations for page %u", target);
      g_free(saved);
      g_free(key);
      rr_marks_free(destination);
      return;
   }
   g_free(saved);
   rr_marks_checkpoint(routing_marks);
   for (gint i = (gint)source->len - 1; i >= 0; i--) {
      RRMark *mark = g_ptr_array_index(source, (guint)i);
      if (!mark->selected) {
         continue;
      }
      mark = g_ptr_array_steal_index(source, (guint)i);
      mark->selected = FALSE;
      /* An attachment is only valid while the referenced block is on the
       * new page. Detached annotations keep their world coordinates. */
      if (mark->anchor_node && routing_block_page(mark->anchor_node) != target) {
         g_clear_pointer(&mark->anchor_node, g_free);
      }
      g_ptr_array_add(destination->items, mark);
   }
   char *data = rr_marks_dump(destination);
   rrclient_database_setting_set(key, data);
   g_free(data);
   g_free(key);
   routing_marks->active = NULL;
   routing_marks->dragging = FALSE;
   routing_marks_save();
   rr_marks_free(destination);
   graph_canvas_update_size();
}
static gboolean routing_annotation_context(GdkEventButton *event, double x, double y) {
   if (!routing_annotation_tools_visible || !routing_marks || routing_marks->tool != RR_MARK_SELECT) {
      return FALSE;
   }
   routing_marks_sync_anchors();
   RRMark *hit = NULL;
   for (gint i = (gint)routing_marks->items->len - 1; i >= 0; i--) {
      RRMark *mark = g_ptr_array_index(routing_marks->items, (guint)i);
      if (rr_mark_hit(mark, x, y, 8.)) {
         hit = mark;
         break;
      }
   }
   if (!hit) {
      return FALSE;
   }
   if (!hit->selected) {
      for (guint i = 0; i < routing_marks->items->len; i++) {
         ((RRMark *)g_ptr_array_index(routing_marks->items, i))->selected = FALSE;
      }
      hit->selected = TRUE;
   }
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *move = gtk_menu_item_new_with_label("Send to Page");
   GtkWidget *pages = gtk_menu_new();
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      rr_page_info_t page;
      if (!rr_logic_page_at(i, &page)) {
         continue;
      }
      char *title = page.name[0] ? g_strdup_printf("Page %u: %s", page.id, page.name) : g_strdup_printf("Page %u", page.id);
      GtkWidget *choice = gtk_menu_item_new_with_label(title);
      g_free(title);
      gtk_widget_set_sensitive(choice, page.id != rr_logic_canvas_get_page());
      g_object_set_data(G_OBJECT(choice), "routing-annotation-page", GUINT_TO_POINTER(page.id));
      g_signal_connect(choice, "activate", G_CALLBACK(routing_annotation_send_page), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(pages), choice);
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(move), pages);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), move);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   graph_canvas_update_size();
   return TRUE;
}
static gboolean routing_marks_press_event(GdkEventButton *e) {
   if (!routing_annotation_tools_visible || !routing_marks || e->button != 1) {
      return FALSE;
   }

   routing_marks_sync_anchors();
   if (e->type == GDK_2BUTTON_PRESS && routing_marks->tool == RR_MARK_SELECT) {
      double tx = (e->x - graph_offset_x) / MAX(.01, graph_scale);
      double ty = (e->y - graph_offset_y) / MAX(.01, graph_scale);

      for (gint i = (gint)routing_marks->items->len - 1; i >= 0; i--) {
         RRMark *mark = g_ptr_array_index(routing_marks->items, i);

         if ((mark->kind == RR_MARK_LABEL || mark->kind == RR_MARK_GROUP) && rr_mark_hit(mark, tx, ty, 8.)) {
            routing_marks->dragging = FALSE;
            routing_marks_edit_text(mark);

            return TRUE;
         }
      }
   }

   if (e->type != GDK_BUTTON_PRESS) {
      return FALSE;
   }
   double x = (e->x - graph_offset_x) / MAX(.01, graph_scale);
   double y = (e->y - graph_offset_y) / MAX(.01, graph_scale);

   if (routing_marks->tool == RR_MARK_SELECT) {
      if (!rr_marks_press(routing_marks, x, y, !!(e->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)))) {
         return FALSE;
      }
   } else {
      rr_marks_press(routing_marks, x, y, FALSE);
   }

   if (routing_marks->tool == RR_MARK_ERASER) {
      routing_marks_save();
   }

   return TRUE;
}

static gboolean routing_marks_motion_event(GdkEventMotion *e) {
   if (!routing_annotation_tools_visible || !routing_marks || !routing_marks->dragging) {
      return FALSE;
   }

   return rr_marks_motion(routing_marks, (e->x - graph_offset_x) / MAX(.01, graph_scale), (e->y - graph_offset_y) / MAX(.01, graph_scale),
                          !!(e->state & GDK_SHIFT_MASK));
}

static gboolean routing_marks_release_event(GdkEventButton *e) {
   if (!routing_annotation_tools_visible || !routing_marks || !routing_marks->dragging || e->button != 1) {
      return FALSE;
   }
   /* A freshly placed or moved sticker attaches to the block directly
    * under its origin, if any. Existing wires are never touched. */
   if (routing_marks->active && routing_marks->active->kind == RR_MARK_LABEL) {
      routing_marks_attach(routing_marks->active);
   }
   if (routing_marks->tool == RR_MARK_SELECT) {
      for (guint i = 0; i < routing_marks->items->len; i++) {
         RRMark *mark = g_ptr_array_index(routing_marks->items, i);
         if (mark->selected && mark->kind == RR_MARK_LABEL) {
            routing_marks_attach(mark);
         }
      }
   }
   rr_marks_release(routing_marks);
   routing_marks_save();

   return TRUE;
}

static void routing_select_all_blocks(void);
static void routing_graph_clear_selection(void);
static gboolean routing_marks_key_action(GtkWidget *w, GdkEventKey *e, gpointer unused) {
   (void)w;
   (void)unused;
   const rrui_gtk_patch_key_action_t shortcut = rrui_gtk_patch_key_action(e);
   if (shortcut == RRUI_GTK_PATCH_KEY_SELECT_ALL) {
      routing_select_all_blocks();
      return TRUE;
   }
   if (shortcut == RRUI_GTK_PATCH_KEY_CANCEL) {
      routing_graph_clear_selection();
      graph_canvas_update_size();
      return TRUE;
   }
   if (shortcut == RRUI_GTK_PATCH_KEY_UNDO ||
       shortcut == RRUI_GTK_PATCH_KEY_REDO) {
      gboolean handled = routing_history_step(shortcut == RRUI_GTK_PATCH_KEY_REDO);
      routing_history_refresh();
      return handled;
   }
   if (!routing_annotation_tools_visible || !routing_marks)
      return FALSE;
   gboolean handled = FALSE;
   if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) &&
            routing_marks->tool == RR_MARK_SELECT) {
      handled = routing_delete_selected();
      handled = rr_marks_delete_selected(routing_marks) || handled;
   }
   if (handled) {
      routing_marks_save();
      routing_history_refresh();
   }
   return handled;
}

typedef struct {
   const char *id,*label,*keys;
   guint keyval,modifiers;
} routing_hotkey_t;
static routing_hotkey_t routing_hotkeys[]={
   {"routing.select_all","Routing: Select all","_^A",GDK_KEY_a,GDK_CONTROL_MASK|GDK_SHIFT_MASK},
   {"routing.cancel","Routing: Cancel selection","Escape",GDK_KEY_Escape,0},
   {"routing.undo","Routing: Undo","^Z",GDK_KEY_z,GDK_CONTROL_MASK},
   {"routing.redo","Routing: Redo","_^Z;^Y;_^Y",GDK_KEY_z,GDK_CONTROL_MASK|GDK_SHIFT_MASK},
   {"routing.delete","Routing: Delete selection","Delete;BackSpace",GDK_KEY_Delete,0}
};
static bool routing_hotkey_handler(const char *id,void *input,void *data) {
   (void)id; (void)input;
   if (!graph_canvas || !gtk_widget_has_focus(graph_canvas)) return false;
   const routing_hotkey_t *binding=data;
   GdkEventKey action={.type=GDK_KEY_PRESS,.keyval=binding->keyval,.state=binding->modifiers};
   return routing_marks_key_action(graph_canvas,&action,NULL);
}
static void routing_hotkeys_register(void) {
   static gboolean registered;
   if (registered) return;
   registered=TRUE;
   for(unsigned i=0;i<G_N_ELEMENTS(routing_hotkeys);i++) {
      routing_hotkey_t *b=&routing_hotkeys[i];
      rr_hotkey_register(b->id,b->label,b->keys,"^main/Routing$",NULL,routing_hotkey_handler,b);
   }
}
static gboolean routing_marks_key(GtkWidget *widget,GdkEventKey *event,gpointer unused) {
   (void)unused;
   return gtk_hotkey_dispatch_canvas(widget,event);
}


static void routing_pan_clamp_left(void) {
   graph_pan_x = MIN(0., graph_pan_x);
   graph_pan_y = MIN(0., graph_pan_y);
}

/* The visual pins stay compact. Only finger input gets larger hit areas. */
static gboolean graph_touch_pointer, graph_touch_long_pressed;
static gboolean routing_is_touch_event(const GdkEvent *event) {
   GdkDevice *device = gdk_event_get_source_device(event);

   return device && gdk_device_get_source(device) == GDK_SOURCE_TOUCHSCREEN;
}

#define GRAPH_CONNECTION_LOOSENESS_KEY "audio.graph.connection-looseness"
#define GRAPH_WIRE_SAG_KEY "ui.patchbay.wire-sag"
#define GRAPH_SHADOW_BLOCK_SIZE_KEY "ui.patchbay.shadow.block-size"
#define GRAPH_SHADOW_BLOCK_OFFSET_KEY "ui.patchbay.shadow.block-offset"
#define GRAPH_SHADOW_WIRE_SIZE_KEY "ui.patchbay.shadow.wire-size"
#define GRAPH_SHADOW_WIRE_OFFSET_KEY "ui.patchbay.shadow.wire-offset"
#define GRAPH_SHADOW_ENABLED_KEY "ui.patchbay.shadow.enabled"
extern void gtk_script_gui_wire_sag_sync(double sag);
extern void gtk_server_routing_wire_sag_sync(double sag);
extern void gtk_server_routing_shadows_sync(double block_size, double block_offset,
                                            double wire_size, double wire_offset);
extern void gtk_server_routing_shadows_enabled_sync(gboolean enabled);
static GtkWidget *routing_shadow_spins[4], *routing_shadow_enabled;
static gboolean routing_shadows_restored, routing_shadow_updating;
static double routing_shadow_saved(const char *key, double fallback, double maximum) {
   char *saved = rrclient_database_setting_get(key);
   if (!saved) return fallback;
   char *end = NULL;
   const double value = g_ascii_strtod(saved, &end);
   const double result = end && end != saved && !*end && isfinite(value) ?
      CLAMP(value, 0., maximum) : fallback;
   g_free(saved);
   return result;
}
static void routing_shadows_restore(void) {
   if (routing_shadows_restored) return;
   routing_shadows_restored = TRUE;
   rr_gtk_graph_set_shadows(
      routing_shadow_saved(GRAPH_SHADOW_BLOCK_SIZE_KEY, 1., 3.),
      routing_shadow_saved(GRAPH_SHADOW_BLOCK_OFFSET_KEY, 4., 48.),
      routing_shadow_saved(GRAPH_SHADOW_WIRE_SIZE_KEY, 1., 3.),
      routing_shadow_saved(GRAPH_SHADOW_WIRE_OFFSET_KEY, 3., 48.));
   char *enabled = rrclient_database_setting_get(GRAPH_SHADOW_ENABLED_KEY);
   rr_gtk_graph_set_shadows_enabled(!enabled || (strcmp(enabled, "false") && strcmp(enabled, "0")));
   g_free(enabled);
}
void rr_gtk_routing_shadows_get(double *block_size, double *block_offset,
                                 double *wire_size, double *wire_offset) {
   routing_shadows_restore();
   rr_gtk_graph_get_shadows(block_size, block_offset, wire_size, wire_offset);
}
void rr_gtk_routing_shadows_set(double block_size, double block_offset,
                                 double wire_size, double wire_offset) {
   routing_shadows_restored = TRUE;
   rr_gtk_graph_set_shadows(block_size, block_offset, wire_size, wire_offset);
   double values[4];
   rr_gtk_graph_get_shadows(&values[0], &values[1], &values[2], &values[3]);
   const char *keys[4] = {
      GRAPH_SHADOW_BLOCK_SIZE_KEY, GRAPH_SHADOW_BLOCK_OFFSET_KEY,
      GRAPH_SHADOW_WIRE_SIZE_KEY, GRAPH_SHADOW_WIRE_OFFSET_KEY
   };
   routing_shadow_updating = TRUE;
   for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
      char text[G_ASCII_DTOSTR_BUF_SIZE];
      g_ascii_dtostr(text, sizeof(text), values[i]);
      rrclient_database_setting_set(keys[i], text);
      if (GTK_IS_SPIN_BUTTON(routing_shadow_spins[i]))
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(routing_shadow_spins[i]), values[i]);
   }
   routing_shadow_updating = FALSE;
   graph_canvas_update_size();
   gtk_server_routing_shadows_sync(values[0], values[1], values[2], values[3]);
}
gboolean rr_gtk_routing_shadows_enabled_get(void) {
   routing_shadows_restore();
   return rr_gtk_graph_shadows_enabled();
}
void rr_gtk_routing_shadows_enabled_set(gboolean enabled) {
   routing_shadows_restore();
   enabled = !!enabled;
   rr_gtk_graph_set_shadows_enabled(enabled);
   rrclient_database_setting_set(GRAPH_SHADOW_ENABLED_KEY, enabled ? "true" : "false");
   routing_shadow_updating = TRUE;
   if (GTK_IS_TOGGLE_BUTTON(routing_shadow_enabled))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(routing_shadow_enabled), enabled);
   routing_shadow_updating = FALSE;
   graph_canvas_update_size();
   gtk_server_routing_shadows_enabled_sync(enabled);
}
static void routing_shadows_enabled_toggled(GtkToggleButton *toggle, gpointer user) {
   (void)user;
   if (!routing_shadow_updating)
      rr_gtk_routing_shadows_enabled_set(gtk_toggle_button_get_active(toggle));
}
static void routing_shadow_changed(GtkSpinButton *spin, gpointer user) {
   (void)spin; (void)user;
   if (routing_shadow_updating) return;
   for (guint i = 0; i < G_N_ELEMENTS(routing_shadow_spins); i++)
      if (!GTK_IS_SPIN_BUTTON(routing_shadow_spins[i])) return;
   rr_gtk_routing_shadows_set(
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(routing_shadow_spins[0])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(routing_shadow_spins[1])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(routing_shadow_spins[2])),
      gtk_spin_button_get_value(GTK_SPIN_BUTTON(routing_shadow_spins[3])));
}
static GtkWidget *routing_wire_sag_spin;
static gulong routing_wire_sag_handler;
static gboolean routing_wire_sag_restored;
static void routing_wire_sag_restore(void) {
   if (routing_wire_sag_restored) return;
   routing_wire_sag_restored = TRUE;
   char *saved = rrclient_database_setting_get(GRAPH_WIRE_SAG_KEY);
   char *end = NULL;
   double sag = saved ? g_ascii_strtod(saved, &end) : 0.;
   if (!saved || end == saved || (end && *end) || !isfinite(sag))
      sag = cfg_get_int(GRAPH_WIRE_SAG_KEY, 0);
   rr_gtk_graph_set_wire_sag(CLAMP(sag, 0., 240.));
   g_free(saved);
}
static void routing_wire_sag_changed(GtkSpinButton *spin, gpointer user);
double rr_gtk_routing_wire_sag_get(void) {
   routing_wire_sag_restore();
   return rr_gtk_graph_wire_sag();
}
void rr_gtk_routing_wire_sag_set(double sag) {
   routing_wire_sag_restored = TRUE;
   if (!isfinite(sag)) {
      return;
   }
   sag = CLAMP(sag, 0., 240.);
   rr_gtk_graph_set_wire_sag(sag);
   char value[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_dtostr(value, sizeof(value), sag);
   rrclient_database_setting_set(GRAPH_WIRE_SAG_KEY, value);
   if (routing_wire_sag_spin && GTK_IS_SPIN_BUTTON(routing_wire_sag_spin) &&
       fabs(gtk_spin_button_get_value(GTK_SPIN_BUTTON(routing_wire_sag_spin)) - sag) > 0.0001) {
      if (routing_wire_sag_handler) {
         g_signal_handler_block(routing_wire_sag_spin, routing_wire_sag_handler);
      }
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(routing_wire_sag_spin), sag);
      if (routing_wire_sag_handler) {
         g_signal_handler_unblock(routing_wire_sag_spin, routing_wire_sag_handler);
      }
   }
   graph_canvas_update_size();
   gtk_server_routing_wire_sag_sync(sag);
   gtk_script_gui_wire_sag_sync(sag);
}
static void routing_wire_knob_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   gtk_patchbay_wire_knob_set_visible(gtk_toggle_button_get_active(toggle));
}
static void routing_wire_sag_changed(GtkSpinButton *spin, gpointer user) {
   (void)user;
   rr_gtk_routing_wire_sag_set(gtk_spin_button_get_value(spin));
}

static double graph_connection_looseness = 1.0;
static void routing_connection_looseness_changed(GtkSpinButton *spin, gpointer user) {
   (void)user;
   graph_connection_looseness = CLAMP(gtk_spin_button_get_value(spin), .5, 3.);
   char value[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_dtostr(value, sizeof(value), graph_connection_looseness);
   rrclient_database_setting_set(GRAPH_CONNECTION_LOOSENESS_KEY, value);
   rr_logic_canvas_set_snap_distance(16. * graph_connection_looseness);
}
static double routing_pin_radius(void) {
   return CLAMP((graph_touch_pointer ? 23. : 10.) / MAX(.01, graph_scale), graph_touch_pointer ? 17. : 8., graph_touch_pointer ? 36. : 20.);
}

static gboolean routing_create_at_cursor;
static double routing_create_x, routing_create_y;
static void routing_creation_point(double *x, double *y) {
   if (routing_create_at_cursor) {
      *x = routing_create_x;
      *y = routing_create_y;
   } else {
      double w = graph_canvas ? gtk_widget_get_allocated_width(graph_canvas) : 640.;
      double h = graph_canvas ? gtk_widget_get_allocated_height(graph_canvas) : 480.;
      *x = CLAMP((w / 2. - graph_offset_x) / MAX(graph_scale, .01), 0., 100000.);
      *y = CLAMP((h / 2. - graph_offset_y) / MAX(graph_scale, .01), 0., 100000.);
   }
}
static void routing_create_position_logic(void) {
   double x, y;
   routing_creation_point(&x, &y);
   rr_logic_canvas_place_next(x, y);
}
static gboolean graph_pan_dragging;
/* Gtk-style Shift-drag marquee; geometry is expressed in graph/world units. */
static gboolean graph_marquee_active;
static double graph_marquee_x0, graph_marquee_y0, graph_marquee_x1, graph_marquee_y1;
static GHashTable *graph_marquee_base, *graph_marquee_marks_base;
static void routing_select_logic_marquee(const char *id, double x, double y, double w, double h, gpointer user);
static void routing_marquee_update(void);
static void routing_marquee_draw(cairo_t *cr);
static gboolean routing_marquee_begin(double x, double y, guint modifiers);
static void routing_marquee_end(void);
/* Shared RustyUI pointer controller; GTK owns only its viewport adapter. */
static rrui_patch_view_t routing_patch_view;
static rrui_patch_drag_t routing_patch_drag;
static void routing_graph_bounds(double *width, double *height);
static void routing_shared_pan_begin(GdkEventButton *event) {
   double width = 0., height = 0.;
   routing_graph_bounds(&width, &height);
   rrui_patch_view_init(&routing_patch_view);
   routing_patch_view.zoom = MAX(.1, graph_scale);
   rrui_patch_view_resize(&routing_patch_view, width + 220., height + 220., graph_canvas ? gtk_widget_get_allocated_width(graph_canvas) : 0.,
                          graph_canvas ? gtk_widget_get_allocated_height(graph_canvas) : 0.);
   routing_patch_view.x = -graph_pan_x;
   routing_patch_view.y = -graph_pan_y;
   rrui_patch_view_clamp(&routing_patch_view);
   rrui_patch_pointer_down(&routing_patch_drag, &routing_patch_view, event->button, (event->state & GDK_MOD1_MASK) != 0, false, RRUI_PATCH_EMPTY, event->x,
                           event->y);
   graph_pan_dragging = routing_patch_drag.action == RRUI_PATCH_PAN;
}
static void graph_canvas_update_size(void) {
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}

/* Layout is GTK-owned and is never part of the executable audio graph. Only user-moved positions are stored; default positions follow topology. */
typedef struct {
   double x, y;
   gboolean pinned;
} routing_position_t;
static GHashTable *graph_positions;
static GHashTable *graph_patch_positions, *graph_rack_positions;
/* A newly created block may arrive in one graph event and gain its automatic
 * wire in the next. Keep its placement pending until the neighbor exists. */
static GHashTable *graph_pending_connected;
static gint graph_node_drag = -1;
static double graph_node_drag_x, graph_node_drag_y;
static double graph_node_press_x, graph_node_press_y;
static gboolean graph_node_moved;
/* Selection is keyed by stable graph node identity so refreshing the snapshot cannot silently select a different block at the same index. A group's wires move
 * automatically: they are drawn from node positions. */
static GHashTable *graph_selection;
static double graph_drag_start_node_x, graph_drag_start_node_y;
static double graph_group_origin_x[RR_AUDIO_GRAPH_MAX_NODES];
static double graph_group_origin_y[RR_AUDIO_GRAPH_MAX_NODES];
static gboolean graph_group_member[RR_AUDIO_GRAPH_MAX_NODES];
static gboolean routing_graph_is_selected(const char *id) {
   return graph_selection && g_hash_table_contains(graph_selection, id);
}
static gboolean routing_logic_selected(const char *id, gpointer user) {
   (void)user;
   return routing_graph_is_selected(id);
}

static void routing_graph_select(const char *id, gboolean selected) {
   if (!graph_selection) {
      graph_selection = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }

   if (selected) {
      g_hash_table_add(graph_selection, g_strdup(id));
   } else {
      g_hash_table_remove(graph_selection, id);
   }
}

static void routing_create_select_logic(void) {
   const char *id = rr_logic_canvas_last_created();
   if (id && *id) {
      routing_graph_select(id, TRUE);
      graph_canvas_update_size();
   }
}
static void routing_graph_clear_selection(void) {
   if (graph_selection) {
      g_hash_table_remove_all(graph_selection);
   }
}
/* Keep the existing dynamically-sized GTK selection store, but let RustyUI
 * decide modifier/click semantics. A larger-than-controller selection falls
 * back safely to equivalent local operations instead of losing any nodes. */
static void routing_shared_selection_click(const char *id, guint modifiers) {
   if (!id || !*id) {
      return;
   }
   const gboolean multi = (modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) != 0;
   rrui_patch_selection_t selected = {0};
   gboolean supported = TRUE;
   if (graph_selection) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, graph_selection);
      while (g_hash_table_iter_next(&it, &key, NULL)) {
         if (!rrui_patch_selection_set(&selected, (const char *)key, true)) {
            supported = FALSE;
            break;
         }
      }
   }
   if (supported && rrui_patch_selection_click(&selected, id, (modifiers & GDK_SHIFT_MASK) != 0, (modifiers & GDK_CONTROL_MASK) != 0)) {
      routing_graph_clear_selection();
      for (size_t i = 0; i < selected.count; i++) {
         routing_graph_select(selected.ids[i], TRUE);
      }
   } else if (multi) {
      routing_graph_select(id, !routing_graph_is_selected(id));
   } else if (!routing_graph_is_selected(id)) {
      routing_graph_clear_selection();
      routing_graph_select(id, TRUE);
   }
}

/* The snap setting affects only interactive node movement. Stored coordinates remain exact, and Shift temporarily bypasses snapping for fine placement. */
#define GRAPH_LAYOUT_MARGIN 28.0
#define GRAPH_SNAP_STEP 20.0
#define GRAPH_SNAP_KEY "audio.graph.snap-grid"
static gboolean graph_snap_enabled;
#define GRAPH_AUTO_PLACE_KEY "audio.graph.auto-placement"
static gboolean routing_auto_placement_enabled = TRUE;
static void routing_auto_placement_changed(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   routing_auto_placement_enabled = gtk_toggle_button_get_active(toggle);
   rrclient_database_setting_set(GRAPH_AUTO_PLACE_KEY, routing_auto_placement_enabled ? "true" : "false");
}

static double routing_snap_coordinate(double value) {
   /* Keep RustyRig's layout margin, delegate grid quantization to RustyUI. */
   const rrui_patch_view_t policy = {.grid = GRAPH_SNAP_STEP, .snap = true};
   return CLAMP(GRAPH_LAYOUT_MARGIN + rrui_patch_snap(&policy, value - GRAPH_LAYOUT_MARGIN), 0., 100000.);
}

#define GRAPH_LAYOUT_GAP_X 402.0
#define GRAPH_LAYOUT_GAP_Y 270.0
/* Rackbay uses wider Eurorack-style aisles and taller rails than Patchbay. */
#define RACKBAY_COLUMNS 4u
#define RACKBAY_SPARE_COLUMNS 3u
#define RACKBAY_SPARE_ROWS 1u
#define RACKBAY_START_X 42.0
#define RACKBAY_START_Y 64.0
#define RACKBAY_GAP_X 42.0
#define RACKBAY_GAP_Y 62.0
#define RACKBAY_PITCH_X (RR_GTK_GRAPH_NODE_W + RACKBAY_GAP_X)
#define RACKBAY_PITCH_Y RRUI_GTK_RACK_ROW_H

/* The RX endpoint owns the one visual position for a modem. */
static unsigned routing_modem_slot_id(const char *id) {
   unsigned slot = 0;
   int n = 0;
   char suffix[8];
   if (id && sscanf(id, "modem%u.%7[a-z]%n", &slot, suffix, &n) == 2 && n && !id[n] && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX &&
       (!strcmp(suffix, "rx") || !strcmp(suffix, "tx"))) {
      return slot;
   }
   return 0;
}
static const char *routing_visual_id(const char *id, char out[64]) {
   unsigned slot = routing_modem_slot_id(id);
   if (slot) {
      g_snprintf(out, 64, "modem%u.rx", slot);
      return out;
   }
   return id;
}
static char *routing_position_key(const char *id) {
   char canonical[64];
   id = routing_visual_id(id, canonical);
   if (g_str_has_prefix(id, "client-rx-") || g_str_has_prefix(id, "saved.rx.")) {
      for (guint i = 0; graph_snapshot && i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if (!strcmp(n->id, id) &&
             routing_saved_room_identity(n->stream_profile, n->stream_room, canonical)) {
            id = canonical;
            break;
         }
      }
   }
   char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
   /* Independent view geometry: do not overwrite Patchbay coordinates
    * when arranging the very same live graph in Rackbay. */
   char *key = g_strdup_printf(routing_rackbay_view ? "audio.rackbay.layout.%s" : "audio.graph.layout.%s", hash);
   g_free(hash);

   return key;
}

static routing_position_t *routing_position(const char *id) {
   if (!id || !*id) {
      return NULL;
   }

   char canonical[64];
   id = routing_visual_id(id, canonical);
   if (!graph_positions) {
      graph_positions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   }
   routing_position_t *pos = g_hash_table_lookup(graph_positions, id);

   if (pos) {
      return pos;
   }
   pos = g_new0(routing_position_t, 1);
   char *key = routing_position_key(id);
   char *saved = rrclient_database_setting_get(key);

   if (saved && *saved) {
      char *end = NULL;
      double x = g_ascii_strtod(saved, &end);

      if (end != saved && *end == ',') {
         char *y_start = end + 1;
         double y = g_ascii_strtod(y_start, &end);

         if (end != y_start && !*end && isfinite(x) && isfinite(y) && x >= 0 && x <= 100000 && y >= 0 && y <= 100000) {
            pos->x = x;
            pos->y = y;
            pos->pinned = TRUE;
         }
      }
   }
   g_free(saved);
   g_free(key);
   if (!routing_rackbay_view && !pos->pinned && !routing_auto_placement_enabled && graph_snapshot) {
      /* Manual-layout mode still needs distinct initial parking spaces.
       * It must not pile every newly discovered block at (0,0). */
      guint ordinal = 0;
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *candidate = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_visible(candidate)) {
            continue;
         }
         char visual[64];
         const char *candidate_id = routing_visual_id(candidate->id, visual);
         gboolean duplicate = FALSE;
         for (guint j = 0; j < i; j++) {
            char prior[64];
            if (routing_pcm_node_visible(&graph_snapshot->nodes[j]) && !strcmp(candidate_id, routing_visual_id(graph_snapshot->nodes[j].id, prior))) {
               duplicate = TRUE;
               break;
            }
         }
         if (duplicate) {
            continue;
         }
         if (!strcmp(candidate_id, id)) {
            break;
         }
         ordinal++;
      }
      pos->x = GRAPH_LAYOUT_MARGIN + (ordinal % 3u) * GRAPH_LAYOUT_GAP_X;
      pos->y = GRAPH_LAYOUT_MARGIN + (ordinal / 3u) * GRAPH_LAYOUT_GAP_Y;
   }
   if (routing_rackbay_view && !pos->pinned && graph_snapshot) {
      /* Pack the same nodes into compact horizontal equipment rows.
       * Saved Rackbay placements supersede this automatic first layout. */
      guint order = 0;
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *candidate = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_visible(candidate)) {
            continue;
         }
         char other[64];
         const char *candidate_id = routing_visual_id(candidate->id, other);
         gboolean duplicate = FALSE;
         for (guint j = 0; j < i; j++) {
            char prior[64];
            if (!routing_pcm_node_visible(&graph_snapshot->nodes[j])) {
               continue;
            }
            if (!strcmp(candidate_id, routing_visual_id(graph_snapshot->nodes[j].id, prior))) {
               duplicate = TRUE;
               break;
            }
         }
         if (duplicate) {
            continue;
         }
         if (!strcmp(candidate_id, id)) {
            break;
         }
         order++;
      }
      const guint cols = RACKBAY_COLUMNS;
      pos->x = RACKBAY_START_X + (order % cols) * RACKBAY_PITCH_X;
      pos->y = RACKBAY_START_Y + (order / cols) * RACKBAY_PITCH_Y;
   }
   g_hash_table_insert(graph_positions, g_strdup(id), pos);

   return pos;
}

static void routing_position_save(const char *id, const routing_position_t *pos) {
   char *key = routing_position_key(id);
   char x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(x, sizeof(x), "%.2f", pos->x);
   g_ascii_formatd(y, sizeof(y), "%.2f", pos->y);
   char *value = g_strdup_printf("%s,%s", x, y);
   rrclient_database_setting_set(key, value);
   g_free(value);
   g_free(key);
}

/* The two views share node IDs and graph edges, not layout positions.
 * Switching is an instant visual projection; no route requests are sent. */
static void routing_rackbay_apply(gboolean enabled, gboolean persist) {
   enabled = !!enabled;
   if (enabled != routing_rackbay_view) {
      if (routing_rackbay_view) {
         graph_rack_positions = graph_positions;
      } else {
         graph_patch_positions = graph_positions;
      }
      routing_rackbay_view = enabled;
      graph_positions = enabled ? graph_rack_positions : graph_patch_positions;
   }
   routing_rackbay_dirty = TRUE;
   /* Rack styling is applied only for this canvas draw, not globally to
    * server routing or any other shared graph renderer. */
   if (persist) {
      rrclient_database_setting_set("audio.graph.rackbay-view", enabled ? "1" : "0");
   }
   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}
static void routing_rackbay_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   routing_rackbay_apply(gtk_toggle_button_get_active(button), TRUE);
}
static double routing_node_x(const rr_ag_view_node_t *node) {
   routing_position_t *pos = routing_position(node->id);

   return pos ? pos->x : GRAPH_LAYOUT_MARGIN;
}

static double routing_node_y(const rr_ag_view_node_t *node) {
   routing_position_t *pos = routing_position(node->id);

   return pos ? pos->y : GRAPH_LAYOUT_MARGIN;
}

#include "gtk.patchbay-flows.inc"
static double graph_drag_limit_x, graph_drag_limit_y;
static void routing_graph_bounds(double *width, double *height);
static void routing_graph_begin_group(void) {
   double width = 0., height = 0.;
   routing_graph_bounds(&width, &height);
   double viewport_w = graph_canvas ? gtk_widget_get_allocated_width(graph_canvas) : 0.;
   double viewport_h = graph_canvas ? gtk_widget_get_allocated_height(graph_canvas) : 0.;
   graph_drag_limit_x = rrui_patch_drag_max(width, viewport_w, MAX(.01, graph_scale), RR_GTK_GRAPH_NODE_W, 220.);
   graph_drag_limit_y = rrui_patch_drag_max(height, viewport_h, MAX(.01, graph_scale), RR_GTK_GRAPH_NODE_H, 220.);
   memset(graph_group_member, 0, sizeof(graph_group_member));

   if (!graph_snapshot || graph_node_drag < 0 || (guint)graph_node_drag >= graph_snapshot->node_count) {
      return;
   }
   const rr_ag_view_node_t *anchor = &graph_snapshot->nodes[graph_node_drag];
   graph_drag_start_node_x = routing_node_x(anchor);
   graph_drag_start_node_y = routing_node_y(anchor);

   for (guint i = 0; i < graph_snapshot->node_count && i < G_N_ELEMENTS(graph_group_member); i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      if (!routing_graph_is_selected(n->id) || graph_missing_since[i]) {
         continue;
      }
      graph_group_member[i] = TRUE;
      graph_group_origin_x[i] = routing_node_x(n);
      graph_group_origin_y[i] = routing_node_y(n);
   }
}

static void routing_layout_set(const rr_ag_view_node_t *node, double x, double y, gboolean reset) {
   routing_position_t *pos = routing_position(node->id);

   if (!pos || (pos->pinned && !reset)) {
      return;
   }
   pos->x = x;
   pos->y = y;

   if (reset) {
      pos->pinned = FALSE;
      char *key = routing_position_key(node->id);
      rrclient_database_setting_set(key, "");
      g_free(key);
   }
}

/* AUTO: topological depth chooses the left-to-right flow. Wrap it into bounded-width bands (rather than one unbounded row), and give each column its own
 * vertically spaced lane. Neither connected blocks nor isolated nodes can share the same rectangle. Manually pinned nodes retain their positions unless AUTO is
 * explicitly requested. */
static gboolean routing_rect_overlap(double x, double y, double w, double h, double a, double b, double aw, double ah) {
   return x < a + aw && x + w > a && y < b + ah && y + h > b;
}
static void routing_layout_auto(gboolean reset) {
   if (!graph_snapshot || !graph_snapshot->node_count) {
      return;
   }
   if (routing_rackbay_view) {
      /* Rackbay has its own compact row layout. The ordinary Patchbay
       * topological placement is never applied to Rackbay positions. */
      if (reset) {
         guint order = 0;
         for (guint i = 0; i < graph_snapshot->node_count; i++) {
            const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
            if (!routing_pcm_node_reserved(node)) {
               continue;
            }
            char visual[64];
            const char *id = routing_visual_id(node->id, visual);
            gboolean duplicate = FALSE;
            for (guint j = 0; j < i; j++) {
               char previous[64];
               if (routing_pcm_node_reserved(&graph_snapshot->nodes[j]) && !strcmp(id, routing_visual_id(graph_snapshot->nodes[j].id, previous))) {
                  duplicate = TRUE;
                  break;
               }
            }
            if (duplicate) {
               continue;
            }
            routing_layout_set(node, RACKBAY_START_X + (order % RACKBAY_COLUMNS) * RACKBAY_PITCH_X,
                               RACKBAY_START_Y + (order / RACKBAY_COLUMNS) * RACKBAY_PITCH_Y, TRUE);
            order++;
         }
      }
      return;
   }
   const guint count = MIN(graph_snapshot->node_count, RR_AUDIO_GRAPH_MAX_NODES);
   if (reset) {
      /* Explicit AUTO shares the exact SrvRouting arranger. The two graph
       * models only supply an adapter from their own node/link snapshots.
       * Duplicate physical nodes (e.g. modem RX/TX views) occupy one face. */
      rr_gtk_graph_node_t *visual = g_new0(rr_gtk_graph_node_t, count);
      guint *canonical = g_new(guint, count);
      rr_gtk_graph_edge_t *wired = g_new0(rr_gtk_graph_edge_t, MAX(graph_snapshot->link_count, 1u));
      guint used = 0;
      for (guint i = 0; i < count; i++) {
         canonical[i] = G_MAXUINT;
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_reserved(node)) {
            visual[i].hidden = TRUE;
            continue;
         }
         char name[64];
         const char *id = routing_visual_id(node->id, name);
         for (guint j = 0; j < i; j++) {
            if (canonical[j] == G_MAXUINT || canonical[j] != j) {
               continue;
            }
            char prior[64];
            if (!strcmp(id, routing_visual_id(graph_snapshot->nodes[j].id, prior))) {
               canonical[i] = j;
               visual[i].hidden = TRUE;
               break;
            }
         }
         if (canonical[i] == G_MAXUINT) {
            canonical[i] = i;
         }
      }
      for (guint j = 0; j < graph_snapshot->link_count; j++) {
         const rr_ag_view_link_t *edge = &graph_snapshot->links[j];
         if (edge->src >= count || edge->dst >= count) {
            continue;
         }
         guint src = canonical[edge->src], dst = canonical[edge->dst];
         if (src == G_MAXUINT || dst == G_MAXUINT || src == dst) {
            continue;
         }
         wired[used++] = (rr_gtk_graph_edge_t){.from = src, .to = dst, .kind = RR_GTK_GRAPH_NORMAL};
      }
      rr_gtk_graph_auto_layout(visual, count, wired, used, 125., 96.);
      for (guint i = 0; i < count; i++) {
         if (visual[i].hidden) {
            continue;
         }
         routing_layout_set(&graph_snapshot->nodes[i], visual[i].x, visual[i].y, TRUE);
      }
      if (graph_pending_connected) {
         g_hash_table_remove_all(graph_pending_connected);
      }
      g_free(wired);
      g_free(canonical);
      g_free(visual);
      return;
   }
   if (reset && graph_pending_connected) {
      g_hash_table_remove_all(graph_pending_connected);
   }
   /* Remember an existing, connected neighbor before ordinary automatic
    * layout creates position entries for newly discovered nodes. Prefer the
    * upstream source: a new modem should sit just to its right. */
   gint new_neighbor[RR_AUDIO_GRAPH_MAX_NODES];
   gboolean new_downstream[RR_AUDIO_GRAPH_MAX_NODES] = {FALSE};
   for (guint i = 0; i < count; i++) {
      new_neighbor[i] = -1;
      if (!routing_pcm_node_reserved(&graph_snapshot->nodes[i])) {
         continue;
      }
      char visual[64];
      const char *id = routing_visual_id(graph_snapshot->nodes[i].id, visual);
      if (reset ||
          ((graph_positions && g_hash_table_contains(graph_positions, id)) &&
           (!graph_pending_connected || !g_hash_table_contains(graph_pending_connected, id))) ||
          (routing_modem_slot_id(graph_snapshot->nodes[i].id) && g_str_has_suffix(graph_snapshot->nodes[i].id, ".tx"))) {
         continue;
      }
      for (guint j = 0; j < graph_snapshot->link_count; j++) {
         const rr_ag_view_link_t *edge = &graph_snapshot->links[j];
         if (edge->src >= count || edge->dst >= count || !routing_pcm_node_reserved(&graph_snapshot->nodes[edge->src]) ||
             !routing_pcm_node_reserved(&graph_snapshot->nodes[edge->dst])) {
            continue;
         }
         gboolean downstream = edge->dst == i;
         if (!downstream && edge->src != i) {
            continue;
         }
         guint other = downstream ? edge->src : edge->dst;
         char other_visual[64];
         const char *other_id = routing_visual_id(graph_snapshot->nodes[other].id, other_visual);
         if (!strcmp(id, other_id) || !graph_positions || !g_hash_table_contains(graph_positions, other_id)) {
            continue;
         }
         new_neighbor[i] = (gint)other;
         new_downstream[i] = downstream;
         if (downstream) {
            break;
         }
      }
   }
   /* Follow the physical direction of the pipeline for longer before
    * wrapping. Three columns forced forward wires to jump back across the
    * entire canvas after nearly every mixer/codec pair. */
   const gint width = graph_canvas ? gtk_widget_get_allocated_width(graph_canvas) : 0;
   const guint columns = width >= 1650 ? 8 : 6;
   guint depth[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint rows[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint band_height[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint row_index[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   double band_y[RR_AUDIO_GRAPH_MAX_NODES] = {0};

   /* graph edges form a DAG; longest-path depth gives a stable forward hierarchy even when a node has several upstream inputs. */
   for (guint iteration = 0; iteration < count; iteration++) {
      gboolean changed = FALSE;

      for (guint j = 0; j < graph_snapshot->link_count; j++) {
         const rr_ag_view_link_t *edge = &graph_snapshot->links[j];

         if (edge->src >= count || edge->dst >= count || !routing_pcm_node_reserved(&graph_snapshot->nodes[edge->src]) ||
             !routing_pcm_node_reserved(&graph_snapshot->nodes[edge->dst])) {
            continue;
         }
         const guint next = MIN(count - 1, depth[edge->src] + 1);

         if (next > depth[edge->dst]) {
            depth[edge->dst] = next;
            changed = TRUE;
         }
      }

      if (!changed) {
         break;
      }
   }

   guint max_band = 0;

   for (guint i = 0; i < count; i++) {
      if (!routing_pcm_node_reserved(&graph_snapshot->nodes[i])) {
         continue;
      }
      guint layer = depth[i], band = layer / columns;
      rows[layer]++;
      band_height[band] = MAX(band_height[band], rows[layer]);
      max_band = MAX(max_band, band);
   }

   double offset = GRAPH_LAYOUT_MARGIN;

   for (guint band = 0; band <= max_band; band++) {
      band_y[band] = offset;
      offset += MAX(1u, band_height[band]) * GRAPH_LAYOUT_GAP_Y + 75.;
   }

   for (guint i = 0; i < count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      if (!routing_pcm_node_reserved(node)) {
         continue;
      }
      const guint layer = depth[i], band = layer / columns;
      const guint col = layer % columns;
      const double x = GRAPH_LAYOUT_MARGIN + col * GRAPH_LAYOUT_GAP_X;
      const double y = band_y[band] + row_index[layer]++ * GRAPH_LAYOUT_GAP_Y;
      if (!(routing_modem_slot_id(node->id) && g_str_has_suffix(node->id, ".tx"))) {
         routing_layout_set(node, x, y, reset);
      }
   }
   /* Preserve manual positions first. Resolve legacy overlaps and new
    * automatic placements without placing a block over an earlier one. */
   for (unsigned pass = 0; pass < 2; pass++) {
      for (guint i = 0; i < count; i++) {
         if (!routing_pcm_node_reserved(&graph_snapshot->nodes[i])) {
            continue;
         }
         routing_position_t *p = routing_position(graph_snapshot->nodes[i].id);
         if (!p || (!reset && p->pinned) || (!!p->pinned) != (pass == 0)) {
            /* Pinned includes remembered offline blocks. Never shove one
             * to make space for a new or reconnected resource; only the
             * newcomer may search for an unused location. */
            continue;
         }
         gboolean collision;
         do {
            collision = FALSE;
            for (guint j = 0; j < count; j++) {
               if (i == j || !routing_pcm_node_reserved(&graph_snapshot->nodes[j])) {
                  continue;
               }
               routing_position_t *q = routing_position(graph_snapshot->nodes[j].id);
               if (p == q) {
                  continue;
               }
               if (!q || (!q->pinned && (pass == 0 || j > i)) || (pass == 0 && j > i)) {
                  continue;
               }
               if (routing_rect_overlap(p->x, p->y, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H, q->x, q->y, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H)) {
                  p->y = q->y + RR_GTK_GRAPH_NODE_H + 12.;
                  collision = TRUE;
               }
            }
         } while (collision);
         if (p->pinned) {
            routing_position_save(graph_snapshot->nodes[i].id, p);
         }
      }
   }
   /* On first appearance, put wired blocks beside the block they connect to,
    * not at the end of a type-based lane. Existing manual positions win. */
   for (guint i = 0; i < count; i++) {
      if (new_neighbor[i] < 0 || !routing_pcm_node_reserved(&graph_snapshot->nodes[i])) {
         continue;
      }
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      routing_position_t *pos = routing_position(node->id);
      const rr_ag_view_node_t *neighbor = &graph_snapshot->nodes[new_neighbor[i]];
      routing_position_t *anchor = routing_position(neighbor->id);
      if (!pos || !anchor || pos == anchor || pos->pinned) {
         continue;
      }
      double dir = new_downstream[i] ? 1. : -1.;
      double x = MAX(GRAPH_LAYOUT_MARGIN, anchor->x + dir * GRAPH_LAYOUT_GAP_X);
      double y = anchor->y;
      gboolean clear = FALSE;
      for (unsigned ring = 0; ring < 30 && !clear; ring++) {
         for (unsigned side = 0; side < 3 && !clear; side++) {
            double cx = x + (side == 2 ? dir * GRAPH_LAYOUT_GAP_X : 0.);
            double cy = MAX(GRAPH_LAYOUT_MARGIN, y + (ring == 0 ? 0. : ((ring + 1) / 2) * GRAPH_LAYOUT_GAP_Y * (ring % 2 ? 1. : -1.)));
            if (cx < GRAPH_LAYOUT_MARGIN || cx > 99000. || cy > 99000.) {
               continue;
            }
            clear = TRUE;
            for (guint j = 0; j < count; j++) {
               if (i == j || !routing_pcm_node_reserved(&graph_snapshot->nodes[j])) {
                  continue;
               }
               routing_position_t *other = routing_position(graph_snapshot->nodes[j].id);
               if (!other || other == pos) {
                  continue;
               }
               if (routing_rect_overlap(cx, cy, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H, other->x, other->y, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H)) {
                  clear = FALSE;
                  break;
               }
            }
            if (clear) {
               pos->x = cx;
               pos->y = cy;
            }
         }
      }
      if (clear) {
         pos->pinned = TRUE;
         routing_position_save(node->id, pos);
         if (graph_pending_connected) {
            char visual[64];
            g_hash_table_remove(graph_pending_connected, routing_visual_id(node->id, visual));
         }
      }
   }
   /* Lock down every position that this first layout actually assigned.
    * Reconnection and active/inactive transitions are NOT layout actions.
    * Newly discovered nodes are placed around these reserved rectangles. */
   for (guint i = 0; i < count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      if (!routing_pcm_node_reserved(n) ||
          (routing_modem_slot_id(n->id) && g_str_has_suffix(n->id, ".tx")))
         continue;
      routing_position_t *pos = routing_position(n->id);
      if (pos && !pos->pinned) {
         pos->pinned = TRUE;
         routing_position_save(n->id, pos);
      }
   }
}

/* Serial is a separate, non-PCM overlay. Each black dashed connection represents a local CAT emulator/GPS publisher bound to a real rig, never a serial byte
 * stream transported to the server. */
#define ROUTING_SERIAL_MAX_TARGETS 32
#define ROUTING_SERIAL_W 210.
#define ROUTING_SERIAL_H 188.
typedef struct {
   char id[256], profile[128], rig[32], display_path[320];
   char pin_profile[2][128], pin_rig[2][32];
   unsigned slot, modem, modem_wire[2];
   gboolean virtual;
   double x, y;
} routing_serial_node_t;
static routing_serial_node_t routing_serial_nodes[RR_SERCOM_VRIG_MAX + ROUTING_SERIAL_MAX_TARGETS + RR_LOCAL_MODEM_MAX];
static guint routing_serial_count;
static gint routing_serial_drag = -1, routing_serial_move = -1;
static guint routing_serial_kind; /* 0=CAT, 1=GPS */
static double routing_serial_dx, routing_serial_dy, routing_serial_end_x, routing_serial_end_y;
static gboolean routing_serial_moved;
static rr_event_token_t routing_serial_result_token, routing_serial_wire_token;
static void routing_serial_refresh(void);
static rr_event_token_t routing_modem_result_token;
static gboolean routing_modem_tx_enabled[RR_LOCAL_MODEM_MAX + 1];
static char routing_modem_engine[RR_LOCAL_MODEM_MAX + 1][16];
static void routing_modem_snapshot_received(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_local_modem_snapshot_t)) {
      return;
   }
   const rr_local_modem_snapshot_t *snapshot = message->payload;
   memset(routing_modem_engine, 0, sizeof(routing_modem_engine));
   memset(routing_modem_tx_enabled, 0, sizeof(routing_modem_tx_enabled));

   for (unsigned i = 0; i < snapshot->count && i < RR_LOCAL_MODEM_MAX; i++) {
      const rr_local_modem_entry_t *entry = &snapshot->entries[i];

      if (entry->slot >= 1 && entry->slot <= RR_LOCAL_MODEM_MAX) {
         routing_modem_tx_enabled[entry->slot] = entry->running && entry->tx_enabled;
      }

      if (entry->slot >= 1 && entry->slot <= RR_LOCAL_MODEM_MAX) {
         g_strlcpy(routing_modem_engine[entry->slot], entry->running ? entry->engine : "", sizeof(routing_modem_engine[entry->slot]));
      }
   }
   routing_serial_refresh();
   graph_canvas_update_size();
}

static gboolean routing_serial_room_rig(const char *room, char out[32]) {
   if (!room) {
      return FALSE;
   }
   const char *p = NULL, *scan = room;
   while ((scan = strstr(scan, "-rig"))) {
      if (g_ascii_isdigit(scan[4])) {
         p = scan + 1;
      }
      scan += 4;
   }

   if (!p) {
      return FALSE;
   }
   const char *end = p + 3;
   while (g_ascii_isdigit(*end)) {
      end++;
   }

   if (*end && *end != '.' && *end != '/') {
      return FALSE;
   }

   if ((size_t)(end - p) >= 32) {
      return FALSE;
   }
   memcpy(out, p, (size_t)(end - p));
   out[end - p] = 0;

   return TRUE;
}

/* The profile is a transport alias. Station and domain are the remote identity; never display the profile as if it were a remote hostname. */
static void routing_serial_display_path(char out[320], const char *profile, const char *room, const char *rig) {
   out[0] = 0;

   if (!profile || !*profile || !room || !*room || !rig || !*rig) {
      return;
   }
   const char *name = room[0] == '#' ? room + 1 : room;
   const char *suffix = strstr(name, "-rig");

   if (!suffix || suffix == name) {
      return;
   }
   size_t station_len = (size_t)(suffix - name);

   if (station_len > 63) {
      return;
   }
   rrconn_t *conn = rrclient_connection_find(profile);
   const char *domain = conn ? rrclient_connection_domain(conn) : NULL;

   if (!domain || !*domain) {
      return;
   }
   g_snprintf(out, 320, "%.*s.%s/%s", (int)station_len, name, domain, rig);
}

static double routing_serial_base_y(void) {
   double bottom = 420.;

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         bottom = MAX(bottom, routing_node_y(&graph_snapshot->nodes[i]) + RR_GTK_GRAPH_NODE_H + 60.);
      }
   }

   return bottom;
}

static void routing_serial_add(const char *id, const char *profile, const char *rig, unsigned slot, gboolean virtual, guint index) {
   if (routing_serial_count >= G_N_ELEMENTS(routing_serial_nodes)) {
      return;
   }
   routing_serial_node_t *n = &routing_serial_nodes[routing_serial_count++];
   *n = (routing_serial_node_t){.slot = slot, .virtual = virtual};
   g_strlcpy(n->id, id, sizeof(n->id));
   g_strlcpy(n->profile, profile, sizeof(n->profile));
   g_strlcpy(n->rig, rig, sizeof(n->rig));
   routing_position_t *pos = routing_position(n->id);

   if (pos && !pos->pinned) {
      /* Serial sits in its own lane, away from the PCM topology. */
      pos->x = virtual ? 45. : 485.;
      pos->y = routing_serial_base_y() + index * (ROUTING_SERIAL_H + 24.);
   }
   n->x = pos ? pos->x : 45.;
   n->y = pos ? pos->y : 420.;
}

static void routing_serial_refresh(void) {
   routing_serial_count = 0;
   unsigned vindex = 0, tindex = 0;

   for (unsigned i = 0; i < RR_SERCOM_VRIG_MAX; i++) {
      if (!rr_vrig_present(i)) {
         continue;
      }
      char *profile[2], *rig[2];
      gboolean bound = FALSE;
      for (unsigned k = 0; k < 2; k++) {
         char *key = g_strdup_printf("serial.vrig.%u.%s.profile", i, k ? "gps" : "cat");
         profile[k] = rrclient_database_setting_get(key);
         g_free(key);
         key = g_strdup_printf("serial.vrig.%u.%s.rig", i, k ? "gps" : "cat");
         rig[k] = rrclient_database_setting_get(key);
         g_free(key);
         if (!profile[k]) {
            key = g_strdup_printf("serial.vrig.%u.profile", i);
            profile[k] = rrclient_database_setting_get(key);
            g_free(key);
         }
         if (!rig[k]) {
            key = g_strdup_printf("serial.vrig.%u.rig", i);
            rig[k] = rrclient_database_setting_get(key);
            g_free(key);
         }
         bound |= profile[k] && *profile[k] && rig[k] && *rig[k];
      }
      unsigned modem_wire[2] = {0};
      for (unsigned k = 0; k < 2; k++) {
         char *key = g_strdup_printf("serial.vrig.%u.modem.%s", i, k ? "rx" : "tx");
         char *value = rrclient_database_setting_get(key);
         modem_wire[k] = value ? (unsigned)g_ascii_strtoull(value, NULL, 10) : 0;
         g_free(value);
         g_free(key);
      }
      {
         (void)bound;
         char id[64];
         g_snprintf(id, sizeof(id), "serial.vrig%u", i);
         routing_serial_add(id, "", "", i, TRUE, vindex++);
         routing_serial_node_t *n = &routing_serial_nodes[routing_serial_count - 1];
         memcpy(n->modem_wire, modem_wire, sizeof(modem_wire));
         for (unsigned k = 0; k < 2; k++) {
            g_strlcpy(n->pin_profile[k], profile[k] ? profile[k] : "", sizeof(n->pin_profile[k]));
            g_strlcpy(n->pin_rig[k], rig[k] ? rig[k] : "", sizeof(n->pin_rig[k]));
         }
      }
      for (unsigned k = 0; k < 2; k++) {
         g_free(profile[k]);
         g_free(rig[k]);
      }
   }

   for (unsigned i = 1; i <= RR_LOCAL_MODEM_MAX; i++) {
      if (!routing_modems_visible || !routing_modem_engine[i][0]) {
         continue;
      }
      char id[64];
      g_snprintf(id, sizeof(id), "modem%u.rx", i);
      routing_serial_node_t *n = &routing_serial_nodes[routing_serial_count++];
      *n = (routing_serial_node_t){.modem = i};
      g_strlcpy(n->id, id, sizeof(n->id));
   }
   if (!routing_rx_snapshot) {
      return;
   }

   for (guint i = 0; i < routing_rx_snapshot->count && tindex < ROUTING_SERIAL_MAX_TARGETS; i++) {
      const struct rrclient_rx_stream *rx = &routing_rx_snapshot->streams[i];
      char rig[32];

      if (!rx->server[0] || !routing_serial_room_rig(rx->room, rig)) {
         continue;
      }
      gboolean duplicate = FALSE;

      for (guint j = 0; j < routing_serial_count; j++) {
         const routing_serial_node_t *n = &routing_serial_nodes[j];

         if (!n->virtual && !strcmp(n->profile, rx->server) && !strcmp(n->rig, rig)) {
            duplicate = TRUE;
            break;
         }
      }

      if (duplicate) {
         continue;
      }
      char *id = g_strdup_printf("serial.remote.%s.%s", rx->server, rig);
      routing_serial_add(id, rx->server, rig, 0, FALSE, tindex++);
      routing_serial_display_path(routing_serial_nodes[routing_serial_count - 1].display_path, rx->server, rx->room, rig);
      g_free(id);
   }
}

/* Modem serial pins are overlays on the actual PCM block, never a
 * separately movable box. Resolve positions live while dragging. */
static void routing_serial_pin_position(const routing_serial_node_t *n, unsigned k, double *x, double *y) {
   if (n->modem) {
      char id[64];
      g_snprintf(id, sizeof(id), "modem%u.rx", n->modem);
      routing_position_t *pos = routing_position(id);
      *x = pos->x + (k == 3 ? RR_GTK_GRAPH_NODE_W : 0.);
      *y = pos->y + 43.;
   } else if (n->virtual) {
      /* Preserve logical pin IDs; this table is shared by hit testing,
       * wire drawing and labels. Audio first, then serial interfaces. */
      static const double rows[] = {146., 168., 124., 124., 66., 88., 66.};
      *x = n->x + ((k < 3 || k == 6) ? ROUTING_SERIAL_W : 0.);
      *y = n->y + rows[k];
   } else {
      *x = n->x;
      *y = n->y + 62. + k * 26.;
   }
}
static gboolean routing_serial_pin_valid(const routing_serial_node_t *n, unsigned k) {
   return n->virtual ? k < 7 : n->modem ? routing_modems_visible && k >= 2 && k < 4 : k < 2;
}
static gboolean routing_serial_pin_hit(double x, double y, gint *index, guint *kind, gboolean *virtual) {
   double radius = routing_pin_radius();
   double closest = radius;
   gint best = -1;
   guint selected_kind = 0;

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];
      if (!routing_block_on_page(n->id)) {
         continue;
      }
      for (guint k = 0; k < 7; k++) {
         if (!routing_serial_pin_valid(n, k)) {
            continue;
         }
         double px, py;
         routing_serial_pin_position(n, k, &px, &py);
         double d = hypot(x - px, y - py);

         if (d <= closest) {
            closest = d;
            best = (gint)i;
            selected_kind = k;
         }
      }
   }

   if (best < 0) {
      return FALSE;
   }
   *index = best;
   *kind = selected_kind;
   *virtual = routing_serial_nodes[best].virtual;

   return TRUE;
}

static void routing_serial_bind(guint source, guint dest) {
   const routing_serial_node_t *v = &routing_serial_nodes[source];
   const routing_serial_node_t *r = &routing_serial_nodes[dest];

   if (v->virtual && r->modem && routing_serial_kind >= 2) {
      rr_sercom_serial_wire_t wire = {.vrig = v->slot, .modem = r->modem, .to_modem = routing_serial_kind == 2};
      event_emit_message(&(rr_event_message_t){.name = RR_SERCOM_SERIAL_WIRE_REQUEST, .payload = &wire, .length = sizeof(wire)});
      return;
   }
   if (!v->virtual || r->virtual || routing_serial_kind >= 2 || !r->profile[0] || !r->rig[0]) {
      return;
   }
   rr_sercom_vrig_bind_t request = {.slot = v->slot, .pins = 1u << routing_serial_kind};
   g_strlcpy(request.profile, r->profile, sizeof(request.profile));
   g_strlcpy(request.rig, r->rig, sizeof(request.rig));
   rr_event_message_t msg = {.name = RR_SERCOM_VRIG_BIND_REQUEST, .payload = &request, .length = sizeof(request)};
   event_emit_message(&msg);
}

static void routing_serial_unbind(guint wire) {
   unsigned k = wire % 4u;
   if (k >= 2) {
      rr_sercom_serial_wire_t req = {.vrig = wire / 4u, .to_modem = k == 2};
      event_emit_message(&(rr_event_message_t){.name = RR_SERCOM_SERIAL_WIRE_REQUEST, .payload = &req, .length = sizeof(req)});
      return;
   }
   rr_sercom_vrig_bind_t req = {.slot = wire / 4u, .pins = 1u << k};
   rr_event_message_t msg = {.name = RR_SERCOM_VRIG_BIND_REQUEST, .payload = &req, .length = sizeof(req)};
   event_emit_message(&msg);
}

static gboolean routing_trunk_serial_unbind(const routing_trunk_wire_t *a, const routing_trunk_wire_t *b) {
   if (!a || !b || a->signal != RR_SIGNAL_SERIAL || b->signal != RR_SIGNAL_SERIAL || a->channel != b->channel) {
      return FALSE;
   }
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];
      if (!n->virtual) {
         continue;
      }
      if (strcmp(n->id, a->terminal) && strcmp(n->id, b->terminal)) {
         continue;
      }
      routing_serial_unbind(n->slot * 4u + a->channel);
      return TRUE;
   }
   return FALSE;
}
/* Encode the slot and pin independently for wire removal. */
static gboolean routing_serial_link_at(double x, double y, guint *slot) {
   const double limit = CLAMP((graph_touch_pointer ? 20. : 12.) / MAX(.01, graph_scale), 8., 28.);

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (!n->virtual || !routing_block_on_page(n->id)) {
         continue;
      }

      for (guint j = 0; j < routing_serial_count; j++) {
         const routing_serial_node_t *dst = &routing_serial_nodes[j];

         if (dst->virtual || !routing_block_on_page(dst->id)) {
            continue;
         }

         for (guint k = 0; k < 4; k++) {
            if (!routing_serial_pin_valid(dst, k)) {
               continue;
            }
            if (k >= 2) {
               if (!dst->modem || n->modem_wire[k - 2] != dst->modem) {
                  continue;
               }
            } else if (!n->pin_profile[k][0] || !n->pin_rig[k][0] || strcmp(n->pin_profile[k], dst->profile) || strcmp(n->pin_rig[k], dst->rig)) {
               continue;
            }
            double x0, y0, x1, y1;
            routing_serial_pin_position(n, k, &x0, &y0);
            routing_serial_pin_position(dst, k, &x1, &y1);
            if (k == 3) {
               double tmp = x0;
               x0 = x1;
               x1 = tmp;
               tmp = y0;
               y0 = y1;
               y1 = tmp;
            }
            for (guint tstep = 0; tstep <= 48; tstep++) {
               double t = tstep / 48., px, py;
               rr_patchbay_wire_point(x0, y0, x1, y1, rr_gtk_graph_wire_sag(), t, &px, &py);

               if (hypot(px - x, py - y) < limit) {
                  *slot = n->slot * 4u + k;

                  return TRUE;
               }
            }
         }
      }
   }

   return FALSE;
}

static void routing_serial_result(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_sercom_vrig_bind_result_t)) {
      return;
   }
   const rr_sercom_vrig_bind_result_t *result = message->payload;

   if (!result->success) {
      Log(LOG_WARN, "gtk.routing", "Serial binding failed: %s", result->detail);
   }
   routing_serial_refresh();
   graph_canvas_update_size();
}

static void routing_serial_wire_result(const rr_event_message_t *message, void *unused) {
   (void)unused;
   if (!message || !message->payload || message->length != sizeof(rr_sercom_serial_wire_result_t)) {
      return;
   }
   const rr_sercom_serial_wire_result_t *result = message->payload;
   if (!result->success) {
      Log(LOG_WARN, "gtk.routing", "Modem serial wire rejected");
   }
   routing_serial_refresh();
   graph_canvas_update_size();
}
static void routing_serial_line(cairo_t *cr, double ax, double ay, double bx, double by) {
   /* A subtle light underlay makes black serial lines readable in dark GTK themes while retaining the requested dashed black semantics. */
   const double dash[] = {7., 5.};
   cairo_set_dash(cr, dash, 2, 0);
   cairo_set_source_rgba(cr, .85, .89, .91, .72);
   cairo_set_line_width(cr, 4.);
   double start, end, cx, cy0, cy1;
   rr_patchbay_wire_stem_controls(ax, ay, bx, by, rr_gtk_graph_wire_sag(), &start, &end, &cx, &cy0, &cy1);
   cairo_move_to(cr, ax, ay);
   cairo_line_to(cr, start, ay);
   cairo_curve_to(cr, cx, cy0, cx, cy1, end, by);
   cairo_line_to(cr, bx, by);
   cairo_stroke(cr);
   cairo_set_source_rgb(cr, .06, .07, .08);
   cairo_set_line_width(cr, 2.1);
   cairo_move_to(cr, ax, ay);
   cairo_line_to(cr, start, ay);
   cairo_curve_to(cr, cx, cy0, cx, cy1, end, by);
   cairo_line_to(cr, bx, by);
   cairo_stroke(cr);
   cairo_set_dash(cr, NULL, 0, 0);
}

static const char *routing_serial_full_path(const routing_serial_node_t *n) {
   if (!n->virtual) {
      return n->display_path;
   }

   return "";
}

static gboolean routing_serial_wire_connected(const routing_serial_node_t *src, const routing_serial_node_t *dst, guint pin) {
   if (!src || !dst || !src->virtual || dst->virtual || pin >= 4 || !routing_serial_pin_valid(dst, pin)) {
      return FALSE;
   }
   if (pin >= 2) {
      return dst->modem && src->modem_wire[pin - 2] == dst->modem;
   }
   return src->pin_profile[pin][0] && src->pin_rig[pin][0] && !strcmp(src->pin_profile[pin], dst->profile) && !strcmp(src->pin_rig[pin], dst->rig);
}
static gboolean routing_serial_wire_highlighted(const char *from, const char *to) {
   if (routing_wire_highlights && (g_hash_table_contains(routing_wire_highlights, from) || g_hash_table_contains(routing_wire_highlights, to))) {
      return TRUE;
   }
   if (!rrui_patch_auto_highlight(rr_gtk_routing_auto_highlight_get(), graph_selection ? g_hash_table_size(graph_selection) : 0)) {
      return FALSE;
   }
   return routing_graph_is_selected(from) || routing_graph_is_selected(to);
}
static void routing_serial_highlight_line(cairo_t *cr, double x0, double y0, double x1, double y1) {
   double start, end, cx, cy0, cy1;
   rr_patchbay_wire_stem_controls(x0, y0, x1, y1, rr_gtk_graph_wire_sag(), &start, &end, &cx, &cy0, &cy1);
   cairo_save(cr);
   cairo_set_dash(cr, NULL, 0, 0);
   cairo_set_source_rgba(cr, .91, 1., .12, .98);
   cairo_set_line_width(cr, 5.);
   cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
   cairo_move_to(cr, x0, y0);
   cairo_line_to(cr, start, y0);
   cairo_curve_to(cr, cx, cy0, cx, cy1, end, y1);
   cairo_line_to(cr, x1, y1);
   cairo_stroke(cr);
   cairo_restore(cr);
}
static void routing_serial_draw(cairo_t *cr) {
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (!n->virtual || !routing_block_on_page(n->id)) {
         continue;
      }

      for (guint j = 0; j < routing_serial_count; j++) {
         const routing_serial_node_t *dst = &routing_serial_nodes[j];

         if (dst->virtual || !routing_block_on_page(dst->id)) {
            continue;
         }

         for (guint k = 0; k < 4; k++) {
            if (!routing_serial_pin_valid(dst, k)) {
               continue;
            }
            if (k >= 2) {
               if (!dst->modem || n->modem_wire[k - 2] != dst->modem) {
                  continue;
               }
            } else if (!n->pin_profile[k][0] || !n->pin_rig[k][0] || strcmp(n->pin_profile[k], dst->profile) || strcmp(n->pin_rig[k], dst->rig)) {
               continue;
            }
            double x0, y0, x1, y1;
            routing_serial_pin_position(n, k, &x0, &y0);
            routing_serial_pin_position(dst, k, &x1, &y1);
            if (k == 3) {
               routing_serial_line(cr, x1, y1, x0, y0);
            } else {
               routing_serial_line(cr, x0, y0, x1, y1);
            }
            if (routing_serial_wire_highlighted(n->id, dst->id)) {
               if (k == 3) {
                  routing_serial_highlight_line(cr, x1, y1, x0, y0);
               } else {
                  routing_serial_highlight_line(cr, x0, y0, x1, y1);
               }
            }
         }
      }
   }

   if (routing_serial_drag >= 0 && (guint)routing_serial_drag < routing_serial_count && routing_block_on_page(routing_serial_nodes[routing_serial_drag].id)) {
      const routing_serial_node_t *n = &routing_serial_nodes[routing_serial_drag];
      double sx, sy;
      routing_serial_pin_position(n, routing_serial_kind, &sx, &sy);
      routing_serial_line(cr, sx, sy, routing_serial_end_x, routing_serial_end_y);
   }

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];
      if (!routing_block_on_page(n->id)) {
         continue;
      }
      if (n->virtual && graph_snapshot) {
         rr_vrig_tx_destination_t destination;
         if (rr_vrig_tx_destination(n->slot, &destination) && routing_rx_snapshot) {
            for (guint j = 0; j < routing_rx_snapshot->count; j++) {
               const struct rrclient_rx_stream *rx = &routing_rx_snapshot->streams[j];
               if (strcmp(rx->server, destination.profile) || strcmp(rx->uuid, destination.rx_uuid)) {
                  continue;
               }
               char id[64];
               g_snprintf(id, sizeof(id), "rig.%08x.tx", g_str_hash(rx->id));
               for (guint k = 0; k < graph_snapshot->node_count; k++) {
                  const rr_ag_view_node_t *node = &graph_snapshot->nodes[k];
                  if (strcmp(node->id, id) && !(rx->active_rx && rx->active_tx && !strcmp(node->id, "rig.sink"))) {
                     continue;
                  }
                  double px, py;
                  routing_serial_pin_position(n, 6, &px, &py);
                  double x = routing_node_x(node), y = routing_node_y(node) + RR_GTK_GRAPH_PIN_MONO_Y;
                  cairo_set_source_rgb(cr, .30, .77, .92);
                  cairo_set_line_width(cr, 2.);
                  cairo_move_to(cr, px, py);
                  cairo_curve_to(cr, (x + px) / 2, py, (x + px) / 2, y, x, y);
                  cairo_stroke(cr);
                  break;
               }
               break;
            }
         }
         char sources[RR_VRIG_PCM_INPUT_MAX][64];
         for (unsigned direction = 0; direction < 2; direction++) {
            size_t count =
               direction ? rr_vrig_tx_sources(n->slot, sources, G_N_ELEMENTS(sources)) : rr_vrig_rx_sources(n->slot, sources, G_N_ELEMENTS(sources));
            for (size_t k = 0; k < count; k++) {
               const char *source = sources[k];
               for (guint j = 0; j < graph_snapshot->node_count; j++) {
                  const rr_ag_view_node_t *node = &graph_snapshot->nodes[j];
                  if (!strcmp(source, node->id)) {
                     double px, py;
                     routing_serial_pin_position(n, 4 + direction, &px, &py);
                     cairo_set_source_rgb(cr, .30, .77, .92);
                     cairo_set_line_width(cr, 2.);
                     double x = routing_node_x(node) + RR_GTK_GRAPH_NODE_W,
                            y = routing_node_y(node) + (!strcmp(node->id, "src.client.dsp0") ? RR_GTK_GRAPH_PIN_MONO_Y : RR_GTK_GRAPH_PIN_L_Y);
                     cairo_move_to(cr, x, y);
                     cairo_curve_to(cr, (x + px) / 2, y, (x + px) / 2, py, px, py);
                     cairo_stroke(cr);
                     break;
                  }
               }
            }
         }
      }
      if (n->modem) {
         double px, py;
         routing_serial_pin_position(n, 2, &px, &py);
         cairo_set_source_rgb(cr, .84, .93, .96);
         cairo_set_font_size(cr, 8.);
         cairo_move_to(cr, px + 10., py + 28.);
         cairo_show_text(cr, "PCM RX");
         cairo_move_to(cr, px + RR_GTK_GRAPH_NODE_W - 48., py + 28.);
         cairo_show_text(cr, "PCM TX");
         for (unsigned k = 2; k < 4; k++) {
            if (!routing_serial_pin_valid(n, k)) {
               continue;
            }
            double px, py;
            routing_serial_pin_position(n, k, &px, &py);
            cairo_set_source_rgb(cr, .88, .92, .94);
            cairo_arc(cr, px, py, 5., 0, 2 * G_PI);
            cairo_fill(cr);
            if (k == 2) {
               cairo_set_source_rgb(cr, .04, .05, .06);
               cairo_arc(cr, px, py, 3.5, 0, 2 * G_PI);
               cairo_fill(cr);
            }
            cairo_set_source_rgb(cr, .88, .92, .94);
            cairo_set_font_size(cr, 8.);
            cairo_move_to(cr, px + (k == 2 ? 9. : -50.), py + 3.);
            cairo_show_text(cr, k == 2 ? "SER RX" : "SER TX");
         }
         continue;
      }
      cairo_set_source_rgb(cr, .17, .21, .26);
      cairo_rectangle(cr, n->x, n->y, ROUTING_SERIAL_W, ROUTING_SERIAL_H);
      cairo_fill_preserve(cr);
      cairo_set_source_rgb(cr, .56, .64, .70);
      cairo_set_line_width(cr, 1.5);
      cairo_stroke(cr);
      char label[160];

      if (n->virtual) {
         g_snprintf(label, sizeof(label), "vrig%u", n->slot);
      } else if (n->modem) {
         g_snprintf(label, sizeof(label), "modem%u", n->modem);
      } else {
         const char *path = routing_serial_full_path(n), *slash = strchr(path, '/');
         g_snprintf(label, sizeof(label), "%.*s", slash ? (int)(slash - path) : (int)strlen(path), *path ? path : "Identity unavailable");
      }
      cairo_set_source_rgb(cr, .93, .95, .98);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 13);
      cairo_move_to(cr, n->x + 12, n->y + 23);
      cairo_show_text(cr, label);
      cairo_set_font_size(cr, 10);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);

      if (n->virtual) {
         g_snprintf(label, sizeof(label), "Virtual Rig · %s audio · %s",
                    rr_vrig_audio_channels(n->slot) == 1 ? "Mono" : "Stereo",
                    !rr_vrig_audio_enabled(n->slot) ? "OFF" :
                    rr_vrig_audio_ready(n->slot) ? "READY" : "WAITING");
      } else {
         g_strlcpy(label, n->modem ? "Modem serial interface" : "Remote rig controls", sizeof(label));
      }
      cairo_move_to(cr, n->x + 12, n->y + 42);
      cairo_show_text(cr, label);
      if (n->virtual) {
         cairo_set_source_rgb(cr, .29, .35, .40);
         cairo_set_line_width(cr, 1.);
         cairo_move_to(cr, n->x, n->y + 50.);
         cairo_line_to(cr, n->x + ROUTING_SERIAL_W, n->y + 50.);
         cairo_move_to(cr, n->x, n->y + 106.);
         cairo_line_to(cr, n->x + ROUTING_SERIAL_W, n->y + 106.);
         cairo_stroke(cr);
      }
      bool connected[7] = {false};
      if (n->virtual) {
         connected[0] = n->pin_profile[0][0] && n->pin_rig[0][0];
         connected[1] = n->pin_profile[1][0] && n->pin_rig[1][0];
         connected[2] = n->modem_wire[0] != 0;
         connected[3] = n->modem_wire[1] != 0;
         connected[4] = rr_vrig_rx_sources(n->slot, NULL, 0) > 0;
         connected[5] = rr_vrig_tx_sources(n->slot, NULL, 0) > 0;
         rr_vrig_tx_destination_t target;
         connected[6] = rr_vrig_tx_destination(n->slot, &target);
      }

      for (guint k = 0; k < 7; k++) {
         if (!routing_serial_pin_valid(n, k)) {
            continue;
         }
         char port[64];

         if (k >= 4) {
            g_strlcpy(port, k == 4 ? "PCM RX IN" : k == 5 ? "PCM TX IN" : "PCM TX OUT", sizeof(port));
         } else if (k >= 2) {
            g_snprintf(port, sizeof(port), "%s", n->virtual ? (k == 2 ? "Serial TX" : "Serial RX") : (k == 2 ? "Serial RX" : "Serial TX"));
         } else if (n->virtual) {
            g_snprintf(port, sizeof(port), "tty%s%u", k ? "GPS" : "CAT", n->slot);
         } else {
            g_snprintf(port, sizeof(port), "%s", k ? "GPS" : "CAT");
         }
         double px, py;
         routing_serial_pin_position(n, k, &px, &py);
         cairo_text_extents_t extents;
         cairo_text_extents(cr, port, &extents);
         bool right = n->virtual && (k < 3 || k == 6);
         if (k >= 4) {
            cairo_set_source_rgb(cr, .30, .77, .92);
         } else {
            cairo_set_source_rgb(cr, .88, .91, .94);
         }
         cairo_move_to(cr, right ? px - 13. - extents.width - extents.x_bearing : px + 13., py + 3.5);
         cairo_show_text(cr, port);
         if (k >= 4) {
            cairo_set_source_rgb(cr, .30, .77, .92);
         } else {
            cairo_set_source_rgb(cr, .88, .92, .94);
         }
         cairo_arc(cr, px, py, 7., 0, 2 * G_PI);
         cairo_fill(cr);
         if ((k >= 4 && k < 6) || k < 2 || (n->virtual ? k == 3 : k == 2)) {
            cairo_set_source_rgb(cr, .04, .05, .06);
            cairo_arc(cr, px, py, 5.3, 0, 2 * G_PI);
            cairo_fill(cr);
         }
         /* A green dot denotes a configured wire, not live PCM or PTT.
          * Keep the hollow/solid direction and signal-type rim intact. */
         if (connected[k]) {
            cairo_set_source_rgb(cr, .32, .86, .43);
            cairo_arc(cr, right ? px - 9. : px + 9., py - 8., 2.6, 0, 2 * G_PI);
            cairo_fill(cr);
         }
      }
   }
}

/* Scalable logical PTT monitor. It follows only the output control pin selected by the stored wire; radio TX status is deliberately ignored. */
static gboolean onair_visible, onair_connected, onair_active, onair_restored;
static gboolean ptt_visible = TRUE;
static char onair_source[64]; /* Exact connected PTT control pin ID */
static char onair_drag_source[64];
static gboolean onair_drag_reverse;
static double onair_x = 670., onair_y = 360., onair_scale = 1., ptt_x = 420., ptt_y = 360.;
static gint onair_drag; /* sign=1, PTT block=2, control wire=3 */
static double onair_drag_dx, onair_drag_dy;
static rr_event_token_t onair_token, onair_disconnect_token;
static RRFloatPanel *onair_panel;
static GtkWidget *onair_panel_canvas;
static gboolean onair_logic_state(void);
#define ONAIR_W (175. * onair_scale)
#define ONAIR_H (76. * onair_scale)
static void onair_save(void) {
   char *v = g_strdup_printf("%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d,%d", onair_x, onair_y, ptt_x, ptt_y, onair_scale, onair_visible, onair_connected, ptt_visible);
   rrclient_database_setting_set("audio.graph.onair", v);
   rrclient_database_setting_set("audio.graph.onair.source", onair_connected ? onair_source : "");
   g_free(v);
}

static void onair_restore(void) {
   char *v = rrclient_database_setting_get("audio.graph.onair");

   if (!v) {
      return;
   }
   double x, y, px, py, z;
   int visible, bound, ptt_shown = 1;
   int parsed = sscanf(v, "%lf,%lf,%lf,%lf,%lf,%d,%d,%d", &x, &y, &px, &py, &z, &visible, &bound, &ptt_shown);

   if (parsed >= 7 && isfinite(x) && isfinite(y) && isfinite(px) && isfinite(py) && isfinite(z) && x >= 0 && y >= 0 && px >= 0 && py >= 0 && x <= 100000 &&
       y <= 100000 && px <= 100000 && py <= 100000 && z >= .5 && z <= 4.) {
      onair_x = x;
      onair_y = y;
      ptt_x = px;
      ptt_y = py;
      onair_scale = z;
      onair_visible = !!visible;
      ptt_visible = !!ptt_shown;
      onair_connected = FALSE; /* Old bindings watched rig TX, not the pin */
   }
   g_free(v);
   char *source = rrclient_database_setting_get("audio.graph.onair.source");
   unsigned slot = 0;
   char extra = 0;

   if (source && (!strcmp(source, RRCLIENT_ROUTING_PTT_LOCAL) || g_str_has_prefix(source, "gate.") || g_str_has_prefix(source, "constant.") ||
                  (sscanf(source, "modem%u.ptt%c", &slot, &extra) == 1 && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX))) {
      g_strlcpy(onair_source, source, sizeof(onair_source));
      onair_connected = TRUE;
   }
   g_free(source);
   onair_active = FALSE;
}

static void onair_ptt_event(const rr_event_message_t *msg, void *unused) {
   (void)unused;

   if (!msg || !msg->payload || msg->length != sizeof(rrclient_routing_ptt_signal_t)) {
      return;
   }
   const rrclient_routing_ptt_signal_t *signal = msg->payload;

   if (!memchr(signal->source, 0, sizeof(signal->source))) {
      return;
   }
   rr_logic_canvas_signal(signal->source, true, signal->raised);
   if (!onair_visible || !onair_connected) {
      return;
   }
   if (g_str_has_prefix(onair_source, "gate.")) {
      bool valid = false, high = false;
      rr_logic_canvas_output(onair_source, &valid, &high);
      onair_active = valid && high;
   } else if (!strcmp(signal->source, onair_source)) {
      onair_active = signal->raised;
   } else {
      return;
   }
   graph_canvas_update_size();

   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}

/* The ON AIR block is a BOOLEAN listener, never an audio endpoint.
 * Constant and gate outputs are evaluated directly, including after
 * profile reload and before a new physical PTT event has arrived. */
static gboolean onair_logic_state(void) {
   if (!onair_visible || !onair_connected) {
      return FALSE;
   }
   if (g_str_has_prefix(onair_source, "gate.") || g_str_has_prefix(onair_source, "constant.")) {
      bool valid = false, high = false;
      return rr_logic_canvas_output(onair_source, &valid, &high) && valid && high;
   }
   return onair_active;
}

/* A lost connection cannot leave an old asserted PTT line on the lamp. */
static void onair_connection_lost(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;
   onair_active = FALSE;
   rr_logic_canvas_reset_sources();
   graph_canvas_update_size();

   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}

static gboolean onair_source_position(const char *source, double *x, double *y);
static gboolean routing_onair_source_on_page(const char *source);
static gboolean onair_wire_hit(double x, double y) {
   if (!onair_visible || !onair_connected || !routing_block_on_page("ui.onair") || !routing_onair_source_on_page(onair_source)) {
      return FALSE;
   }
   double sx, sy;

   if (!onair_source_position(onair_source, &sx, &sy)) {
      return FALSE;
   }
   double ex = onair_x, ey = onair_y + ONAIR_H / 2.;
   double radius = CLAMP(12. / MAX(.01, graph_scale), 9., 26.);

   for (unsigned i = 0; i <= 64; i++) {
      double t = i / 64., px, py;
      rr_patchbay_wire_point(sx, sy, ex, ey, rr_gtk_graph_wire_sag(), t, &px, &py);

      if (hypot(x - px, y - py) <= radius) {
         return TRUE;
      }
   }

   return FALSE;
}

static void onair_disconnect(void) {
   onair_connected = FALSE;
   onair_source[0] = 0;
   onair_active = FALSE;
   onair_save();
   graph_canvas_update_size();

   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}

static gint onair_hit(double x, double y) {
   if ((!onair_visible || !routing_block_on_page("ui.onair")) && (!ptt_visible || !routing_block_on_page("ui.ptt"))) {
      return 0;
   }

   if (onair_visible && routing_block_on_page("ui.onair") && x >= onair_x && x <= onair_x + ONAIR_W && y >= onair_y && y <= onair_y + ONAIR_H) {
      return 1;
   }

   if (ptt_visible && routing_block_on_page("ui.ptt") && x >= ptt_x && x <= ptt_x + 150. && y >= ptt_y && y <= ptt_y + 70.) {
      return 2;
   }

   if (routing_block_on_page("ui.onair") && onair_wire_hit(x, y)) {
      return 3;
   }

   return 0;
}

/* The visible ON AIR display is a normal floating panel. Its associated routing block is only a red PTT input socket, not a second transmitter. */
static gboolean onair_panel_draw(GtkWidget *widget, cairo_t *cr, gpointer unused) {
   (void)unused;
   double w = MAX(1., gtk_widget_get_allocated_width(widget));
   double h = MAX(1., gtk_widget_get_allocated_height(widget));
   gboolean lit = onair_logic_state();
   cairo_save(cr);
   cairo_scale(cr, w / 175., h / 76.);
   cairo_set_source_rgb(cr, lit ? .55 : .14, lit ? .06 : .17, lit ? .04 : .20);
   cairo_rectangle(cr, 0, 0, 175, 76);
   cairo_fill(cr);
   cairo_set_source_rgb(cr, lit ? 1. : .50, lit ? .29 : .48, lit ? .22 : .50);
   cairo_set_line_width(cr, 3.);
   cairo_rectangle(cr, 1.5, 1.5, 172, 73);
   cairo_stroke(cr);
   cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
   cairo_set_font_size(cr, 31.);
   cairo_text_extents_t ext;
   cairo_text_extents(cr, "ON AIR", &ext);
   cairo_move_to(cr, (175. - ext.width) / 2. - ext.x_bearing, 48.);
   cairo_show_text(cr, "ON AIR");
   cairo_restore(cr);

   return FALSE;
}

static void onair_panel_ensure(gboolean explicit_open) {
   if (!routing_overlay || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }

   if (!onair_panel) {
      onair_panel = rr_floating_panel_new(GTK_OVERLAY(routing_overlay), GTK_NOTEBOOK(main_notebook), "onair-indicator", "ON AIR");

      if (!onair_panel) {
         return;
      }
      rr_floating_panel_set_content_sized(onair_panel);
      rr_floating_panel_set_minimizable(onair_panel, TRUE);
      rr_floating_panel_set_closable(onair_panel, TRUE);
      rr_floating_panel_set_initial_position(onair_panel, 360, 120);
      onair_panel_canvas = gtk_drawing_area_new();
      gtk_widget_set_size_request(onair_panel_canvas, 95, 42);
      /* Keep the indicator at its natural dimensions regardless of its dock. */
      gtk_widget_set_hexpand(onair_panel_canvas, FALSE);
      gtk_widget_set_vexpand(onair_panel_canvas, FALSE);
      g_signal_connect(onair_panel_canvas, "draw", G_CALLBACK(onair_panel_draw), NULL);
      gtk_box_pack_start(GTK_BOX(rr_floating_panel_body(onair_panel)), onair_panel_canvas, TRUE, TRUE, 0);
      /* The ON AIR sign is its own chrome and drag handle. Do not display a
       * redundant header/titlebar, but retain the panel's resizing behavior. */
      rr_floating_panel_set_compact(onair_panel, onair_panel_canvas);
   }

   if (explicit_open) {
      rr_floating_panel_present(onair_panel);
   } else {
      rr_floating_panel_show(onair_panel);
   }

   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}

static gboolean onair_source_position(const char *source, double *x, double *y) {
   if (rr_logic_canvas_output_position(source, x, y)) {
      return TRUE;
   }
   if (!strcmp(source, RRCLIENT_ROUTING_PTT_LOCAL)) {
      if (!ptt_visible) {
         return FALSE;
      }
      *x = ptt_x + 150.;
      *y = ptt_y + 35.;

      return TRUE;
   }
   unsigned slot = 0;
   char junk = 0;
   if (sscanf(source, "proc.utility.%u%c", &slot, &junk) == 1 && slot >= 1 && slot <= RR_AUDIO_UTILITY_MAX && graph_snapshot) {
      rr_audio_utility_info_t info;
      if (!rr_audio_utility_get(slot, &info) || info.kind != 'V') {
         return FALSE;
      }
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if (!strcmp(n->id, source) && !graph_missing_since[i]) {
            *x = routing_node_x(n) + RR_GTK_GRAPH_NODE_W;
            *y = routing_node_y(n) + 86.;
            return TRUE;
         }
      }
      return FALSE;
   }
   if (sscanf(source, "modem%u.ptt%c", &slot, &junk) != 1 || slot < 1 || slot > RR_LOCAL_MODEM_MAX || !graph_snapshot) {
      return FALSE;
   }
   char id[64];
   g_snprintf(id, sizeof(id), "modem%u.tx", slot);

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      if (strcmp(id, n->id) || graph_missing_since[i]) {
         continue;
      }
      *x = routing_node_x(n) + RR_GTK_GRAPH_NODE_W;
      *y = routing_node_y(n) + RR_GTK_GRAPH_NODE_H - 16.;

      return TRUE;
   }

   return FALSE;
}

/* A valid wire is not visible merely because the sink is on this page.
 * Its source must also belong to the page; interpage routes need trunks. */
static gboolean routing_onair_source_on_page(const char *source) {
   if (!source || !*source) {
      return FALSE;
   }
   if (!strcmp(source, RRCLIENT_ROUTING_PTT_LOCAL)) {
      return routing_block_on_page("ui.ptt");
   }
   unsigned slot = 0;
   char tail = 0;
   if (sscanf(source, "modem%u.ptt%c", &slot, &tail) == 1 && slot) {
      char id[64];
      g_snprintf(id, sizeof(id), "modem%u.tx", slot);
      return routing_block_on_page(id);
   }
   return routing_block_on_page(source);
}
/* Logic gate outputs are generic boolean sources. ON AIR is only a
 * visual sink; it never keys hardware. */
/* Preserve the existing ON AIR position helper's 3-argument interface;
 * the generic logic canvas callback accepts an opaque user pointer. */
static gboolean routing_logic_source_position(const char *source, double *x, double *y, gpointer user) {
   (void)user;
   return onair_source_position(source, x, y);
}
static void routing_logic_attach_onair(const char *source, gpointer user) {
   (void)user;
   if (!source || !*source) {
      return;
   }
   g_strlcpy(onair_source, source, sizeof(onair_source));
   onair_connected = TRUE;
   bool valid = false, high = false;
   onair_active = rr_logic_canvas_output(source, &valid, &high) && valid && high;
   onair_save();
   graph_canvas_update_size();
   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}
static void onair_draw(cairo_t *cr) {
   if ((!onair_visible || !routing_block_on_page("ui.onair")) && (!ptt_visible || !routing_block_on_page("ui.ptt"))) {
      return;
   }
   double sx = 0., sy = 0., dx = onair_x, dy = onair_y + ONAIR_H / 2.;
   const char *source = onair_drag == 3 && !onair_drag_reverse ? onair_drag_source : onair_source;
   gboolean source_found = routing_onair_source_on_page(source) && onair_source_position(source, &sx, &sy);

   if (onair_drag == 3 && onair_drag_reverse) {
      sx = onair_x;
      sy = onair_y + ONAIR_H / 2.;
      dx = onair_drag_dx;
      dy = onair_drag_dy;
      source_found = TRUE;
   } else if (onair_drag == 3) {
      dx = onair_drag_dx;
      dy = onair_drag_dy;
   }

   if (onair_visible && routing_block_on_page("ui.onair") && source_found && (onair_connected || onair_drag == 3)) {
      cairo_save(cr);
      double dash[] = {6., 5.};
      cairo_set_dash(cr, dash, 2, 0);
      cairo_set_line_width(cr, 2.);
      cairo_set_source_rgb(cr, .96, .20, .20);
      cairo_move_to(cr, sx, sy);
      double start, end, cx, cy0, cy1;
      rr_patchbay_wire_stem_controls(sx, sy, dx, dy, rr_gtk_graph_wire_sag(), &start, &end, &cx, &cy0, &cy1);
      cairo_line_to(cr, start, sy);
      cairo_curve_to(cr, cx, cy0, cx, cy1, end, dy);
      cairo_line_to(cr, dx, dy);
      cairo_stroke(cr);
      cairo_restore(cr);
   }
   if (ptt_visible && routing_block_on_page("ui.ptt")) {
      cairo_set_source_rgb(cr, .15, .20, .25);
      cairo_rectangle(cr, ptt_x, ptt_y, 150., 70.);
      cairo_fill(cr);
      cairo_set_source_rgb(cr, .75, .8, .85);
      cairo_set_line_width(cr, 1.5);
      cairo_rectangle(cr, ptt_x, ptt_y, 150., 70.);
      cairo_stroke(cr);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      /* Separate title and subtitle bands leave the middle connector
       * unobstructed even on this small 150x70 command-source block. */
      cairo_set_font_size(cr, 12.);
      cairo_move_to(cr, ptt_x + 12., ptt_y + 16.);
      cairo_show_text(cr, "PTT output");
      cairo_set_font_size(cr, 9.);
      cairo_move_to(cr, ptt_x + 12., ptt_y + 64.);
      cairo_show_text(cr, "Local command pin");
      /* Same chevron terminal as the rest of the patchbay. The cable
       * still ends at the exact exported PTT output coordinate. */
      rr_gtk_graph_named_port_draw(cr, ptt_x + 150., ptt_y + 35., RR_GTK_GRAPH_SIGNAL_BOOLEAN, TRUE, "PTT");
   }
   if (onair_visible && routing_block_on_page("ui.onair")) {
      /* This is the *input* endpoint. The real illuminated display lives in a floating panel; there is no second output PTT pin on the sign. */
      cairo_save(cr);
      cairo_translate(cr, onair_x, onair_y);
      cairo_scale(cr, onair_scale, onair_scale);
      cairo_set_source_rgb(cr, .16, .19, .24);
      cairo_rectangle(cr, 0, 0, 175, 76);
      cairo_fill(cr);
      cairo_set_source_rgb(cr, .52, .58, .64);
      cairo_set_line_width(cr, 2.);
      cairo_rectangle(cr, 1., 1., 173., 74.);
      cairo_stroke(cr);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 19.);
      cairo_move_to(cr, 31., 39.);
      gboolean lit = onair_logic_state();
      cairo_set_source_rgb(cr, lit ? .98 : .84, lit ? .17 : .87, lit ? .10 : .91);
      cairo_show_text(cr, "ON AIR");
      cairo_set_source_rgb(cr, lit ? .30 : .35, lit ? .95 : .35, lit ? .30 : .35);
      cairo_new_path(cr);
      cairo_arc(cr, 147., 37., 6., 0, 2 * G_PI);
      cairo_fill(cr);
      cairo_set_font_size(cr, 10.);
      cairo_move_to(cr, 31., 58.);
      cairo_show_text(cr, "PTT INPUT");
      cairo_restore(cr);
      /* Hollow RED ring = boolean input. Never fill its center, and never
       * stroke any path inherited from the ON AIR label. */
      cairo_save(cr);
      cairo_new_path(cr);
      cairo_set_source_rgb(cr, .96, .20, .20);
      cairo_set_line_width(cr, 3.);
      cairo_arc(cr, onair_x, onair_y + ONAIR_H / 2., 7., 0, 2. * G_PI);
      cairo_stroke(cr);
      cairo_set_source_rgb(cr, onair_logic_state() ? .24 : .48, onair_logic_state() ? .96 : .48, onair_logic_state() ? .24 : .48);
      cairo_new_path(cr);
      cairo_arc(cr, onair_x + 16., onair_y + ONAIR_H / 2., 4.5, 0, 2 * G_PI);
      cairo_fill(cr);
      cairo_restore(cr);
   }
}

static void onair_add(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   rr_logic_canvas_place_next(onair_x + ONAIR_W / 2., onair_y + ONAIR_H / 2.);
   rr_logic_canvas_add_sign();
   routing_create_select_logic();
   graph_canvas_update_size();
}

static void onair_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "onair-action"));

   if (action == 1) {
      onair_disconnect();
   } else if (action == 2) {
      onair_scale = CLAMP(onair_scale * 1.25, .5, 4.);
   } else if (action == 3) {
      onair_scale = CLAMP(onair_scale / 1.25, .5, 4.);
   } else if (action == 5) {
      ptt_visible = FALSE; /* GUI source only; never toggles transmitter PTT */
   } else if (action == 4) {
      onair_visible = FALSE;
      onair_connected = FALSE;
      onair_source[0] = 0;
      onair_active = FALSE;

      if (onair_panel) {
         rr_floating_panel_hide(onair_panel);
      }
   }
   onair_save();
   graph_canvas_update_size();

   if (onair_panel_canvas) {
      gtk_widget_queue_draw(onair_panel_canvas);
   }
}

static gboolean onair_context_menu(GdkEventButton *event, double x, double y) {
   gint which = onair_hit(x, y);
   if (!which) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   if (which == 2) {
      GtkWidget *remove = gtk_menu_item_new_with_label("Remove local PTT display");
      g_object_set_data(G_OBJECT(remove), "onair-action", GUINT_TO_POINTER(5));
      g_signal_connect(remove, "activate", G_CALLBACK(onair_menu_action), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
      return TRUE;
   }
   const char *labels[] = {"Disconnect boolean wire", "Make larger", "Make smaller", "Remove ON AIR"};

   for (unsigned i = 0; i < G_N_ELEMENTS(labels); i++) {
      if (i == 0 && !onair_connected) {
         continue;
      }
      GtkWidget *item = gtk_menu_item_new_with_label(labels[i]);
      gtk_widget_set_size_request(item, -1, 44);
      g_object_set_data(G_OBJECT(item), "onair-action", GUINT_TO_POINTER(i + 1));
      g_signal_connect(item, "activate", G_CALLBACK(onair_menu_action), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }

   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

/* Rackbay expansion is a view-only extent calculation. Its extra empty
 * slots belong to the same pan/zoom/drag coordinate space as Patchbay;
 * no separate input handling or adjustment model is needed. */
static void routing_rackbay_extent(double *width, double *height, guint *rail_rows) {
   double right = RACKBAY_START_X + RACKBAY_COLUMNS * RACKBAY_PITCH_X;
   double bottom = RACKBAY_START_Y;
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_visible(node)) {
            continue;
         }
         right = MAX(right, routing_node_x(node) + RR_GTK_GRAPH_NODE_W);
         bottom = MAX(bottom, routing_node_y(node) + RR_GTK_GRAPH_NODE_H);
      }
   }
   /* Three spare full-width module pitches at right, one complete
    * additional rack row below even when the furthest block is pinned. */
   double w = MAX(RACKBAY_START_X + (RACKBAY_COLUMNS + RACKBAY_SPARE_COLUMNS) * RACKBAY_PITCH_X, right + RACKBAY_SPARE_COLUMNS * RACKBAY_PITCH_X);
   guint occupied = (guint)CLAMP(ceil(MAX(0., bottom - RACKBAY_START_Y) / RACKBAY_PITCH_Y), 1., 999.);
   guint rows = occupied + RACKBAY_SPARE_ROWS;
   if (width) {
      *width = MIN(w + GRAPH_LAYOUT_MARGIN, 100000.);
   }
   if (height) {
      *height = MIN(RACKBAY_START_Y + rows * RACKBAY_PITCH_Y + GRAPH_LAYOUT_MARGIN, 100000.);
   }
   if (rail_rows) {
      *rail_rows = rows;
   }
}
static void routing_graph_bounds(double *width, double *height) {
   double max_x = 1080, max_y = 280;

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_visible(n)) {
            continue;
         }
         max_x = MAX(max_x, routing_node_x(n) + RR_GTK_GRAPH_NODE_W + GRAPH_LAYOUT_MARGIN);
         max_y = MAX(max_y, routing_node_y(n) + RR_GTK_GRAPH_NODE_H + GRAPH_LAYOUT_MARGIN);
      }
   }

   /* Control nodes occupy the same view coordinates but not the audio graph. Hidden controls must not influence canvas zoom/auto-fit. */
   if (routing_controls_visible) {
      routing_compact_bounds(&max_x, &max_y);
   }

   if (routing_effects_visible) {
      routing_effect_bounds(&max_x, &max_y);
   }

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];
      if (n->modem || !routing_block_on_page(n->id)) {
         continue;
      }
      max_x = MAX(max_x, n->x + ROUTING_SERIAL_W + GRAPH_LAYOUT_MARGIN);
      max_y = MAX(max_y, n->y + ROUTING_SERIAL_H + GRAPH_LAYOUT_MARGIN);
   }

   if ((onair_visible && routing_block_on_page("ui.onair")) || (ptt_visible && routing_block_on_page("ui.ptt"))) {
      max_x = MAX(max_x, MAX(onair_visible && routing_block_on_page("ui.onair") ? onair_x + ONAIR_W : 0.,
                             ptt_visible && routing_block_on_page("ui.ptt") ? ptt_x + 150. : 0.) +
                            GRAPH_LAYOUT_MARGIN);
      max_y = MAX(max_y, MAX(onair_visible && routing_block_on_page("ui.onair") ? onair_y + ONAIR_H : 0.,
                             ptt_visible && routing_block_on_page("ui.ptt") ? ptt_y + 70. : 0.) +
                            GRAPH_LAYOUT_MARGIN);
   }
   routing_trunks_ensure();
   for (size_t i = 0; routing_trunk_graph && i < rrs_patch_node_count(routing_trunk_graph); i++) {
      const rrs_patch_node_t *n = rrs_patch_node_at(routing_trunk_graph, i);
      if (!n || n->page_id != rr_logic_canvas_get_page() || !rrs_patch_trunk_peer(routing_trunk_graph, n->id)) {
         continue;
      }
      rrui_trunk_block_t block;
      if (rrui_trunk_block(routing_trunk_graph, n->id, &block)) {
         max_x = MAX(max_x, block.x + block.width + GRAPH_LAYOUT_MARGIN);
         max_y = MAX(max_y, block.y + block.height + GRAPH_LAYOUT_MARGIN);
      }
   }
   if (routing_logic_visible) {
      rr_logic_canvas_bounds(&max_x, &max_y);
   }
   routing_marks_sync_anchors();
   rr_marks_bounds(routing_marks, &max_x, &max_y);
   if (routing_rackbay_view) {
      double rack_width = 0., rack_height = 0.;
      routing_rackbay_extent(&rack_width, &rack_height, NULL);
      max_x = MAX(max_x, rack_width);
      max_y = MAX(max_y, rack_height);
   }
   *width = max_x;
   *height = max_y;
}

/* Mouse wheel retains zoom, smooth touchpad scroll pans. Shift+wheel pans horizontally and Ctrl+wheel explicitly zooms on either device. */
static gboolean routing_graph_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer unused) {
   (void)unused;
   const rrui_gtk_patch_scroll_t scroll = rrui_gtk_patch_scroll_parse(event);
   if (scroll.mode == RRUI_GTK_PATCH_SCROLL_IGNORE) return FALSE;
   if (scroll.mode == RRUI_GTK_PATCH_SCROLL_PAN) {
      graph_pan_x -= scroll.dx * 48.;
      graph_pan_y -= scroll.dy * 48.;
      routing_pan_clamp_left();
      graph_canvas_update_size();
      return TRUE;
   }
   /* Preserve the graph point under the pointer while changing zoom. */
   double before_x = (event->x - graph_offset_x) / MAX(.01, graph_scale);
   double before_y = (event->y - graph_offset_y) / MAX(.01, graph_scale);
   graph_wheel_zoom = rrui_gtk_patch_zoom_clamp(graph_wheel_zoom * scroll.factor);
   double w, h;
   routing_graph_bounds(&w, &h);
   double aw = MAX(1, gtk_widget_get_allocated_width(widget));
   double ah = MAX(1, gtk_widget_get_allocated_height(widget));
   double fit = MIN(aw / w, ah / h);
   double next_scale = MAX(.01, MAX(.80 * gtk_ui_geometry_scale(), fit) *
                                 graph_zoom * graph_wheel_zoom);
   graph_pan_x = event->x - before_x * next_scale;
   graph_pan_y = event->y - before_y * next_scale;
   routing_pan_clamp_left();
   graph_canvas_update_size();
   return TRUE;
}

/* Wheel, touch, and popup share one zoom multiplier. */
static void routing_zoom_set(double factor) {
   graph_wheel_zoom = rrui_gtk_patch_zoom_clamp(factor);

   if (routing_zoom_slider && !routing_zoom_sync) {
      routing_zoom_sync = TRUE;
      gtk_range_set_value(GTK_RANGE(routing_zoom_slider), graph_wheel_zoom);
      routing_zoom_sync = FALSE;
   }
   graph_canvas_update_size();
}

static void routing_zoom_step(GtkButton *button, gpointer direction) {
   (void)button;
   routing_zoom_set(rrui_gtk_patch_zoom_step(graph_wheel_zoom,
                                             GPOINTER_TO_INT(direction)));
}

static void routing_zoom_slider_changed(GtkRange *range, gpointer unused) {
   (void)unused;

   if (!routing_zoom_sync) {
      routing_zoom_set(gtk_range_get_value(range));
   }
}

static void routing_zoom_reset_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   routing_zoom_set(1.);
   graph_pan_x = graph_pan_y = 0.;
}

/* Pin-color legend and zoom popovers are shared RustyUI widgets. */
static guint routing_watchdog_source;
static gint64 snapshot_sent_at;
static rr_event_token_t show_token, snapshot_token, graph_token, routes_token;
static rr_event_token_t listener_open_token;
static bool snapshot_waiting;

/* Initial integrated audio graph view. It renders GTK-owned inventory snapshots only; fwdsp, mixer and supervisor never run in this window. */
static void routing_queue(void);
static void routing_force_refresh(void);
static gboolean graph_pointer(double x, double y, double *gx, double *gy);
static gint graph_drag_source = -1, graph_drag_channel = -1;
static gint gain_drag_source = -1, gain_drag_channel = -1;
static gboolean gain_drag_port;
/* Shared source/mixer/sink slider geometry; leave 12px between tracks and pins, so the port remains separately draggable. */
/* Compact L/R output trims reside inside each source block by its pins. */
#define GRAPH_GAIN_W 60.0
/* The slider is physically IN its signal-color terminal strip. Its hitbox,
 * text and visual rail use this same origin, with no overlap at the cable
 * endpoint on the outside wall. */
static double graph_gain_x(const rr_ag_view_node_t *n) {
   double x = routing_node_x(n);
   /* Processor input trims use their INPUT strip; source/output trims
    * belong to the output strip. The graphical socket stays outside both. */
   gboolean input = n->type == RR_AG_SINK || (n->type == RR_AG_PROCESSOR && !g_strcmp0(n->id, "rx16.resample"));
   return input ? x + 26. : x + RR_GTK_GRAPH_NODE_W - GRAPH_GAIN_W - 26.;
}
static double graph_gain_y(double node_y, unsigned channel) {
   return node_y + (channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y) - 8.;
}
#define GRAPH_GAIN_MIN (-60.0)
#define GRAPH_GAIN_MAX 12.0
static void graph_gain_drag(double x);
static const char *pipeline_for_node(const char *id);
static void routing_focus_pipeline(const char *id);
static gboolean graph_drag_mixer, graph_drag_moved;
static gint graph_drag_modem_target = -1;
static gboolean graph_drag_tx_mix;
static gint graph_drag_tx_mix_channel;
static gint graph_drag_dest_channel; /* 0 L, 1 R, 2 both */
static gint graph_drag_rig_target = -1;
static gint graph_drag_lv2_target = -1;
static gboolean graph_drag_lv2_output, graph_drag_lv2_tx;
static gint graph_drag_lv2_dest_channel;
static gint graph_drag_lv2_source_channel;
static char graph_drag_osc_bus[16];
static char graph_drag_board_bus[16];
static unsigned graph_drag_board_port;
static char graph_drag_device_mixer[64];
static gint graph_drag_numeric_target = -1;
static unsigned graph_drag_numeric_property;
/* A real utility request is issued on release, not while previewing a wire. */
static unsigned graph_drag_utility_slot;
static char graph_drag_utility_action;
static char graph_drag_utility_route;
static double graph_drag_start_x, graph_drag_start_y, graph_drag_x, graph_drag_y;
/* Locate a valid port on the opposite end of a patch cord. Use the same hit/clock-domain rules for live preview and final connection. */
static gboolean routing_modem_slot(const rr_ag_view_node_t *n, unsigned *slot) {
   unsigned value = 0;
   char tail = 0;

   if (n->type != RR_AG_SINK || sscanf(n->id, "modem%u.rx%c", &value, &tail) != 1 || value < 1 || value > RR_LOCAL_MODEM_MAX) {
      return FALSE;
   }
   *slot = value;

   return TRUE;
}

static gboolean routing_modem_source(const rr_ag_view_node_t *n) {
   if (n && n->type == RR_AG_SOURCE && !n->read_only &&
       (g_str_has_prefix(n->id, "osc.") || g_str_has_prefix(n->id, "soundboard.") || !strcmp(n->id, "recording.playback"))) {
      return TRUE;
   }
   return n->type == RR_AG_SOURCE && !n->read_only && n->downstream_rate_hz <= 16000 && n->channels == 1 && n->sample_format == RR_PCM_S16LE &&
          !g_str_has_prefix(n->id, "modem");
}
/* Capture PCM is resampled to 16 kHz mono before delivery to audio.c. */
static gboolean routing_lv2_source(const rr_ag_view_node_t *n) {
   return (strcmp(n->id, "recording.playback") && routing_modem_source(n)) ||
          (n->type == RR_AG_SOURCE && !strcmp(n->id, "src.client.dsp0"));
}

/* Convert the active rig graph alias back into a real PCM stream before passing it to the core modem route API. */
static const char *routing_real_source(const char *source) {
   if (strcmp(source, "rig.src")) {
      return source;
   }

   if (!routing_rx_snapshot) {
      return NULL;
   }

   for (guint i = 0; i < routing_rx_snapshot->count; i++) {
      if (routing_rx_snapshot->streams[i].active_rx) {
         return routing_rx_snapshot->streams[i].id;
      }
   }

   return NULL;
}

static gboolean routing_same_source(const char *node_id, const char *real_id) {
   if (!strcmp(node_id, real_id)) {
      return TRUE;
   }

   if (strcmp(node_id, "rig.src")) {
      return FALSE;
   }
   const char *actual = routing_real_source(node_id);

   return actual && !strcmp(actual, real_id);
}

static void routing_modem_connect(unsigned slot, const char *source, unsigned pin) {
   const char *actual = routing_real_source(source);

   if (!actual) {
      return;
   }
   rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_ROUTE, .slot = slot};
   if (!strcmp(actual, "recording.playback")) {
      g_snprintf(req.source, sizeof(req.source), "%s.%c", actual, pin ? 'R' : 'L');
   } else if (g_str_has_prefix(actual, "osc.")) {
      g_snprintf(req.source, sizeof(req.source), "%s.%c", actual, pin ? 'Q' : 'I');
   } else if (g_str_has_prefix(actual, "soundboard.") && pin) {
      g_snprintf(req.source, sizeof(req.source), "%s.R", actual);
   } else {
      g_strlcpy(req.source, actual, sizeof(req.source));
   }
   rr_local_modem_request(&req);
   routing_queue();
}

/* A narrowband source is already bridged into the HQ output through
 * rx.mix -> rx16.resample -> hq.mix. Dropping it on hq.mix is therefore a
 * valid *listening* route, but the core patch remains on rx.mix. Never
 * pretend that this changes the source's sample rate or creates an
 * independent direct HQ feed. The inverse direction has no such bridge. */
/* Offline state belongs to the graph node, not to an RX naming scheme. */
static gboolean routing_offline_source(guint i) {
   return graph_snapshot && i < graph_snapshot->node_count && graph_missing_since[i] &&
          graph_snapshot->nodes[i].type == RR_AG_SOURCE;
}
static gboolean routing_source_can_feed_mix(const rr_ag_view_node_t *source, const char *mix) {
   if (!source || !mix) {
      return FALSE;
   }
   /* Independent mixers accept native PCM from any registered output.
    * Utility processors publish the same PCM streams as local receivers. */
   if (g_str_has_prefix(mix, "mix.sink.client.")) {
      return rr_audio_graph_pcm_output(source);
   }
   if (source->type != RR_AG_SOURCE || (source->read_only &&
        !g_str_has_prefix(source->id, "saved.rx.") && !g_str_has_prefix(source->id, "client-rx-"))) {
      return FALSE;
   }
   if (g_str_has_prefix(source->id, "osc.") || g_str_has_prefix(source->id, "soundboard.")) {
      return !strcmp(mix, "rx.mix") || !strcmp(mix, "hq.mix");
   }
   return rr_audio_graph_listen_bus(source->downstream_rate_hz, mix) != NULL;
}

/* Audio sources can be dragged to modem RX inputs, and modem inputs can be dragged back to a source. The modem path ignores speaker L/R routing. */
/* Mono output dropped on a stereo input: top=L, middle=both,
 * bottom=R. The center is deliberately wide enough to select at zoom. */
static gint routing_mono_stereo_drop(double local_y) {
   /* Do not hardcode the midpoint at 69.5px: shared RustyUI pin
    * geometry changes with the block layout. Use equal L/Y/R zones. */
   const double left=RR_GTK_GRAPH_PIN_L_Y, right=RR_GTK_GRAPH_PIN_R_Y;
   const double middle=(left+right)*.5;
   const double margin=(right-left)*.20;
   if (local_y < middle-margin) return 0;
   if (local_y > middle+margin) return 1;
   return 2;
}
/* The listener shows each stereo input as adjacent L/R rings. One extra
 * unconnected L/R pair is always visible; the scrollable selection list
 * remains the authoritative view of all 64 registered stream pairs. */
/* Each input pair needs a full socket row. Four pairs cannot fit in the
 * 152px utility face; show one connected pair plus a spare pair. The full
 * listener inventory remains available in its scrolling configuration. */
#define RR_LISTENER_VISIBLE 1u
#define RR_SELECTOR_VISIBLE 3u
static const rr_gtk_graph_port_t *routing_utility_ports(char kind, unsigned slot, guint *count) {
   if (rr_audio_utility_radio_view(kind)) {
      static const rr_gtk_graph_port_t input = {
         .name = "AUDIO IN", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE,
         .x = 0, .y = RR_GTK_GRAPH_PIN_MONO_Y
      };
      if (count) *count = kind == RR_UTILITY_AF_VIEW ? 1 : 0;
      return &input;
   }
   if (slot < 1 || slot > RR_AUDIO_UTILITY_MAX || (kind != 'E' && kind != 'P')) {
      return rr_gtk_graph_utility_ports(kind, count);
   }
   if (kind == 'P') {
      static rr_gtk_graph_port_t pins[RR_AUDIO_UTILITY_MAX][RR_SELECTOR_VISIBLE + 2];
      static const char *labels[] = {"IN1", "IN2", "IN3", "IN+", "OUT"};
      unsigned connected = 0;
      for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
         char source[64];
         unsigned mask = 0;
         if (rr_audio_utility_mix_input(slot, i, source, sizeof(source), &mask) && mask) {
            connected++;
         }
      }
      /* One free input is always offered, just like a trunk end. */
      unsigned visible = MIN(connected, RR_SELECTOR_VISIBLE) + 1;
      rr_gtk_graph_port_t *p = pins[slot - 1];
      for (unsigned i = 0; i < visible; i++) {
         p[i] = (rr_gtk_graph_port_t){
            .name = labels[i], .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = RR_GTK_GRAPH_NODE_W * .09, .y = RR_GTK_GRAPH_PORT_Y(30. + 19. * i)};
      }
      p[visible] = (rr_gtk_graph_port_t){
         .name = "OUT", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W * .91, .y = RR_GTK_GRAPH_PIN_MONO_Y};
      if (count) {
         *count = visible + 1;
      }
      return p;
   }
   static rr_gtk_graph_port_t ports[RR_AUDIO_UTILITY_MAX][(RR_LISTENER_VISIBLE + 1) * 2 + 2];
   static const char *names[] = {"L1", "R1", "L2", "R2", "L3", "R3", "L+", "R+", "L", "R"};
   unsigned connected = 0;
   for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
      char source[64];
      unsigned mask = 0;
      if (rr_audio_utility_mix_input(slot, i, source, sizeof(source), &mask) && mask) {
         connected++;
      }
   }
   /* Always expose A and B stereo pairs, even before B is wired.
    * Distribute any additional listener sockets within the silhouette,
    * rather than allowing their coordinates to fall below the block. */
   unsigned visible = MAX(2u, MIN(connected, RR_LISTENER_VISIBLE) + 1u);
   rr_gtk_graph_port_t *out = ports[slot - 1];
   /* Two stereo pairs: L/R stay together; a visible aisle separates
    * group A from group B. Four sockets fit the taller switch face. */
   const double pair_span = visible > 1 ? 54. / (visible - 1.) : 0.;
   for (unsigned i = 0; i < visible; i++) {
      for (unsigned side = 0; side < 2; side++) {
         unsigned index = 2 * i + side;
         out[index] = (rr_gtk_graph_port_t){
            .name = names[index], .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = FALSE, .x = RR_GTK_GRAPH_NODE_W * .09, .y = 68. + i * pair_span + side * 23.};
      }
   }
   unsigned last = 2 * visible;
   out[last] =
      (rr_gtk_graph_port_t){.name = "L", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W * .91, .y = RR_GTK_GRAPH_PIN_L_Y};
   out[last + 1] =
      (rr_gtk_graph_port_t){.name = "R", .signal = RR_GTK_GRAPH_SIGNAL_AUDIO, .output = TRUE, .x = RR_GTK_GRAPH_NODE_W * .91, .y = RR_GTK_GRAPH_PIN_R_Y};
   if (count) {
      *count = last + 2;
   }
   return out;
}
static double routing_stereo_drop_y(gint channel) {
   return channel == 2 ? (RR_GTK_GRAPH_PIN_L_Y + RR_GTK_GRAPH_PIN_R_Y) * .5 : channel == 1 ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y;
}
/* A disconnected device still has graph ports. Resolving a cable to it
 * must not depend on a live PCM worker or the legacy RX->mixer route. */
static gboolean graph_port_at(double x, double y, gint *source, gint *channel, gboolean *mixer);
static guint routing_trunk_port_signal(gint index, gint ordinal, gboolean input, guint *role);
static gint routing_offline_target = -1;
static guint routing_offline_src_pin, routing_offline_dst_pin;
static gint routing_offline_kind;
static gboolean routing_offline_pin_target(double x, double y, gint origin,
                                            gint *source_index, double *snap_x, double *snap_y) {
   gint hit = -1, pin = -1;
   gboolean input = FALSE;
   if (!graph_port_at(x, y, &hit, &pin, &input) || pin < 0) {
      return FALSE;
   }
   gint candidate = hit < 0 ? -hit - 1 : hit;
   if (candidate < 0 || (guint)candidate >= graph_snapshot->node_count ||
       candidate == origin || input == graph_drag_mixer ||
       (!graph_missing_since[origin] && !graph_missing_since[candidate])) {
      return FALSE;
   }
   gint src = graph_drag_mixer ? candidate : origin;
   gint dst = graph_drag_mixer ? origin : candidate;
   guint src_pin = graph_drag_mixer ? (guint)pin : (guint)graph_drag_channel;
   guint dst_pin = graph_drag_mixer ? (guint)graph_drag_channel : (guint)pin;
   guint src_role = 0, dst_role = 0;
   guint src_type = routing_trunk_port_signal(src, src_pin, FALSE, &src_role);
   guint dst_type = routing_trunk_port_signal(dst, dst_pin, TRUE, &dst_role);
   if (!src_type || src_type != dst_type ||
       (src_role && dst_role && src_role != dst_role) ||
       (src_type != RR_SIGNAL_PCM && src_type != RR_SIGNAL_BOOL &&
        src_type != RR_SIGNAL_NUMBER)) {
      return FALSE;
   }
   routing_offline_target = dst;
   routing_offline_src_pin = src_pin;
   routing_offline_dst_pin = dst_pin;
   routing_offline_kind = src_type == RR_SIGNAL_PCM ? RR_AG_NORMAL :
                          src_type == RR_SIGNAL_BOOL ? RR_AG_CONTROL : RR_AG_NUMBER;
   *source_index = src;
   *snap_x = x;
   *snap_y = y;
   return TRUE;
}
static gboolean routing_drag_target(double x, double y, gint *source_index, double *snap_x, double *snap_y) {
   if (!graph_snapshot || graph_drag_channel < 0) {
      return FALSE;
   }
   const gint origin = graph_drag_mixer ? -graph_drag_source - 1 : graph_drag_source;

   if (origin < 0 || (guint)origin >= graph_snapshot->node_count) {
      return FALSE;
   }
   const rr_ag_view_node_t *origin_node = &graph_snapshot->nodes[origin];
   if (g_str_has_prefix(origin_node->id, "room.voice.")) {
      /* The room voice executor still owns microphone capture and its
       * boolean gates. Until typed PCM host activation exists, a drag
       * must not accidentally attach room speech to rig TX or PTT. */
      return FALSE;
   }
   guint32 drag_signal = routing_plugin_ordinal_signal(
      (guint)origin, graph_drag_channel, graph_drag_mixer);
   if (drag_signal && drag_signal != RR_SIGNAL_PCM) {
      /* Typed RF decoder links require a registered destination in the
       * core executor. Never synthesize an unrelated speaker/PCM route. */
      return FALSE;
   }
   routing_offline_target = -1;
   if (routing_offline_pin_target(x, y, origin, source_index, snap_x, snap_y)) {
      return TRUE;
   }
   if (!routing_trunk_resolving && !routing_pcm_node_visible(origin_node)) {
      return FALSE;
   }
   unsigned modem_slot = 0;
   gboolean from_modem = graph_drag_mixer && routing_modem_slot(origin_node, &modem_slot);
   gboolean from_lv2 = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "proc.lv2.");
   gboolean from_osc = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "osc.");
   gboolean from_lv2_input = graph_drag_mixer && g_str_has_prefix(origin_node->id, "proc.lv2.");
   gboolean from_mic = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "src.client.");
   gboolean from_soundboard = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "soundboard.");
   gboolean from_modem_tx = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "modem") && g_str_has_suffix(origin_node->id, ".tx");
   gboolean from_tx_mix = graph_drag_mixer && !strcmp(origin_node->id, "tx.mix");
   gboolean from_rig_sink = graph_drag_mixer && !strcmp(origin_node->id, "rig.sink");
   const char *required_bus = graph_drag_mixer ? origin_node->id : (origin_node->downstream_rate_hz > 16000 ? "hq.mix" : "rx.mix");
   const double limit =
      (graph_touch_pointer ? CLAMP(30. / MAX(.01, graph_scale), 24., 48.) : CLAMP(18. / MAX(.01, graph_scale), 14., 34.)) * graph_connection_looseness;
   double best = limit;
   gboolean found = FALSE;
   graph_drag_modem_target = -1;
   graph_drag_tx_mix = FALSE;
   graph_drag_tx_mix_channel = 0;
   graph_drag_dest_channel = 0;
   graph_drag_rig_target = -1;
   graph_drag_lv2_target = -1;
   graph_drag_lv2_output = graph_drag_lv2_tx = FALSE;
   graph_drag_lv2_dest_channel = 0;
   graph_drag_lv2_source_channel = 0;
   graph_drag_osc_bus[0] = 0;
   graph_drag_board_bus[0] = 0;
   graph_drag_board_port = 0;
   graph_drag_device_mixer[0] = 0;
   graph_drag_numeric_target = -1;
   graph_drag_utility_slot = 0;
   graph_drag_utility_action = 0;
   graph_drag_utility_route = 0;

   /* Utility pin matching is independent of the legacy LV2/rig mixer
    * rules. Only 16 kHz mono PCM can enter the current utility DSP host;
    * number/boolean controls use distinct numeric pins. */
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *target = &graph_snapshot->nodes[i];
      if (routing_trunk_resolving && routing_trunk_expected_target && strcmp(graph_snapshot->nodes[i].id, routing_trunk_expected_target)) {
         continue;
      }
      if ((gint)i == origin || (!routing_trunk_resolving && !routing_pcm_node_visible(target))) {
         continue;
      }
      const rr_ag_view_node_t *u = graph_drag_mixer ? origin_node : target;
      const rr_ag_view_node_t *other = graph_drag_mixer ? target : origin_node;
      if (!g_str_has_prefix(u->id, "proc.utility.")) {
         continue;
      }
      unsigned slot = 0;
      char tail = 0;
      rr_audio_utility_info_t info;
      if (sscanf(u->id, "proc.utility.%u%c", &slot, &tail) != 1 || !rr_audio_utility_get(slot, &info)) {
         continue;
      }
      /* Speech COS and Auto-notch ACTIVE both publish typed 0/1
       * outputs, usable as control sources without treating PCM as a
       * boolean. The separate audio OUT remains ordinary mono PCM. */
      unsigned control_slot = 0;
      char control_tail = 0;
      rr_audio_utility_info_t control_info;
      gboolean utility_boolean = sscanf(other->id, "proc.utility.%u%c", &control_slot, &control_tail) == 1 &&
                                 rr_audio_utility_get(control_slot, &control_info) &&
                                 (control_info.kind == 'V' || control_info.kind == 'F') &&
                                 (graph_drag_mixer || graph_drag_channel == 1);
      gboolean numeric = g_str_has_prefix(other->id, "control.") || utility_boolean;
      gboolean mixer = info.kind == 'M' || info.kind == 'T' || info.kind == 'R' || info.kind == 'E' || info.kind == 'P';
      gboolean pcm = !utility_boolean && rr_audio_graph_pcm_output(other) &&
                     (mixer ? (other->rate_hz == 16000 || other->rate_hz == 44100 || other->rate_hz == 48000) : other->rate_hz == 16000) &&
                     (other->channels == 1 || (mixer && other->channels == 2) || g_str_has_prefix(other->id, "soundboard."));
      unsigned pin = graph_drag_mixer ? (unsigned)graph_drag_channel : 0;
      char action = 0;
      double px = 0., py = 0.;
      guint count = 0;
      const rr_gtk_graph_port_t *ports = routing_utility_ports(info.kind, slot, &count);
      if (graph_drag_mixer) {
         unsigned index = 0;
         for (guint j = 0; j < count; j++) {
            if (ports[j].output) {
               continue;
            }
            if (index++ != pin) {
               continue;
            }
            if (ports[j].signal == RR_GTK_GRAPH_SIGNAL_NUMBER && numeric) {
               action = 'C';
            } else if (ports[j].signal == RR_GTK_GRAPH_SIGNAL_AUDIO && pcm) {
               action = info.kind == 'P' ? 'I' : (info.kind == 'E' ? (pin % 2 != 0) : (pin != 0)) ? 'J' : 'I';
            }
            break;
         }
         px = routing_node_x(other) + RR_GTK_GRAPH_NODE_W;
         py = routing_node_y(other) + RR_GTK_GRAPH_PIN_MONO_Y;
         unsigned upstream = 0;
         rr_audio_utility_info_t upstream_info;
         if (sscanf(other->id, "proc.utility.%u", &upstream) == 1 && rr_audio_utility_get(upstream, &upstream_info)) {
            guint n = 0;
            const rr_gtk_graph_port_t *p = routing_utility_ports(upstream_info.kind, upstream, &n);
            const rr_gtk_graph_port_t *out = rr_gtk_graph_find_port(p, n, TRUE, utility_boolean ? RR_GTK_GRAPH_SIGNAL_BOOLEAN : RR_GTK_GRAPH_SIGNAL_AUDIO, 0);
            if (out) {
               px = routing_node_x(other) + out->x;
               py = routing_node_y(other) + out->y;
            }
         }
      } else {
         double closest = best;
         unsigned audio_index = 0;
         for (guint j = 0; j < count; j++) {
            const rr_gtk_graph_port_t *p = &ports[j];
            if (p->output) {
               continue;
            }
            char candidate = 0;
            if (p->signal == RR_GTK_GRAPH_SIGNAL_AUDIO) {
               if (pcm) {
                  candidate = info.kind == 'P' ? 'I' : (info.kind == 'E' ? (audio_index % 2 != 0) : (audio_index != 0)) ? 'J' : 'I';
               }
               audio_index++;
            } else if (p->signal == RR_GTK_GRAPH_SIGNAL_NUMBER && numeric) {
               candidate = 'C';
            }
            double xx = routing_node_x(u) + p->x, yy = routing_node_y(u) + p->y;
            double distance = hypot(x - xx, y - yy);
            if (candidate && distance < closest) {
               closest = distance;
               action = candidate;
               px = xx;
               py = yy;
            }
         }
      }
      if (!action || hypot(x - px, y - py) >= best) {
         continue;
      }
      best = hypot(x - px, y - py);
      graph_drag_utility_slot = slot;
      graph_drag_utility_action = action;
      *source_index = graph_drag_mixer ? (gint)i : origin;
      *snap_x = px;
      *snap_y = py;
   }
   if (graph_drag_utility_slot) {
      return TRUE;
   }

   /* Utility outputs also connect to RX mixer ears; no implicit TX. */
   if (!graph_drag_mixer && g_str_has_prefix(origin_node->id, "proc.utility.")) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *target = &graph_snapshot->nodes[i];
         if (routing_trunk_resolving && routing_trunk_expected_target && strcmp(graph_snapshot->nodes[i].id, routing_trunk_expected_target)) {
            continue;
         }
         unsigned slot = 0;
         rr_audio_utility_info_t info;
         if (sscanf(origin_node->id, "proc.utility.%u", &slot) != 1 || !rr_audio_utility_get(slot, &info)) {
            continue;
         }
         const char *bus = info.rate_hz > 16000 ? "hq.mix" : "rx.mix";
         if (strcmp(target->id, bus)) {
            continue;
         }
         const double px = routing_node_x(target);
         unsigned right = fabs(y - routing_node_y(target) - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - routing_node_y(target) - RR_GTK_GRAPH_PIN_L_Y);
         const double py = routing_node_y(target) + (right ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y);
         if (hypot(x - px, y - py) < best) {
            graph_drag_utility_slot = (unsigned)g_ascii_strtoull(origin_node->id + 13, NULL, 10);
            graph_drag_utility_action = 'O';
            rr_audio_utility_info_t info;
            if (graph_drag_channel == 1 && rr_audio_utility_get(graph_drag_utility_slot, &info) && (info.kind == 'D' || info.kind == 'T' || info.kind == 'E')) {
               graph_drag_utility_action = 'Q';
            }
            graph_drag_utility_route = right ? 'R' : 'L';
            *source_index = origin;
            *snap_x = px;
            *snap_y = py;
            return TRUE;
         }
      }
   }

   /* Numeric signal paths have separate green input pins, not PCM sockets. */
   const gboolean from_numeric = !graph_drag_mixer && g_str_has_prefix(origin_node->id, "control.");
   const gboolean reverse_numeric = graph_drag_mixer && (g_str_has_prefix(origin_node->id, "osc.") || g_str_has_prefix(origin_node->id, "soundboard."));
   if (from_numeric || reverse_numeric) {
      double closest = limit;
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (routing_trunk_resolving && routing_trunk_expected_target && strcmp(graph_snapshot->nodes[i].id, routing_trunk_expected_target)) {
            continue;
         }
         if ((gint)i == origin) {
            continue;
         }
         if (from_numeric && !g_str_has_prefix(node->id, "osc.") && !g_str_has_prefix(node->id, "soundboard.") &&
             !g_str_has_prefix(node->id, "meter.voltage.")) {
            continue;
         }
         if (reverse_numeric && !g_str_has_prefix(node->id, "control.")) {
            continue;
         }
         const gboolean meter_target = g_str_has_prefix(node->id, "meter.voltage.");
         const gboolean soundboard_target = g_str_has_prefix(node->id, "soundboard.");
         guint ports_count = 0;
         const rr_gtk_graph_port_t *ports = meter_target ? routing_voltage_input_ports : soundboard_target ? rr_gtk_graph_soundboard_ports(&ports_count) : NULL;
         const double px = routing_node_x(node) + (reverse_numeric ? RR_GTK_GRAPH_NODE_W : (ports ? ports[0].x : 0.));
         if (from_numeric) {
            for (unsigned p = 0; p < (soundboard_target || meter_target ? 1u : 3u); p++) {
               const double py = routing_node_y(node) + (ports ? ports[0].y : 55. + 19. * p);
               const double distance = hypot(x - px, y - py);
               if (distance < closest) {
                  closest = distance;
                  graph_drag_numeric_target = (gint)i;
                  graph_drag_numeric_property = p;
                  *source_index = origin;
                  *snap_x = px;
                  *snap_y = py;
               }
            }
         } else {
            const double py = routing_node_y(node) + RR_GTK_GRAPH_PIN_MONO_Y;
            const double distance = hypot(x - px, y - py);
            if (distance < closest) {
               closest = distance;
               graph_drag_numeric_target = origin;
               graph_drag_numeric_property = (unsigned)graph_drag_channel;
               *source_index = (gint)i;
               *snap_x = px;
               *snap_y = py;
            }
         }
      }
      return graph_drag_numeric_target >= 0;
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      if (routing_trunk_resolving && routing_trunk_expected_target && strcmp(graph_snapshot->nodes[i].id, routing_trunk_expected_target)) {
         continue;
      }

      if (!routing_trunk_resolving && !routing_pcm_node_visible(n)) {
         continue;
      }
      unsigned target_slot = 0;
      gboolean is_modem = routing_modem_slot(n, &target_slot);
      gboolean modem_connection = from_modem ? routing_modem_source(n) : (!graph_drag_mixer && routing_modem_source(origin_node) && is_modem);
      gboolean to_lv2 = !graph_drag_mixer && (routing_lv2_source(origin_node) || from_lv2) && n->type == RR_AG_PROCESSOR &&
                        g_str_has_prefix(n->id, "proc.lv2.") && n != origin_node;
      gboolean lv2_reverse_output = graph_drag_mixer && (!strcmp(origin_node->id, "rx.mix") || !strcmp(origin_node->id, "tx.mix")) &&
                                    n->type == RR_AG_PROCESSOR && g_str_has_prefix(n->id, "proc.lv2.");
      gboolean lv2_output = (from_lv2 && n->type == RR_AG_MIXER && (!strcmp(n->id, "rx.mix") || !strcmp(n->id, "tx.mix"))) || lv2_reverse_output;
      gboolean reverse_from_effect = n->type == RR_AG_PROCESSOR && g_str_has_prefix(n->id, "proc.lv2.") && n != origin_node;
      gboolean lv2_reverse_input = from_lv2_input && (routing_lv2_source(n) || reverse_from_effect);
      gboolean lv2_connection = to_lv2 || lv2_output || lv2_reverse_input;
      gboolean tx_input = ((from_mic || from_soundboard || from_osc || (from_modem_tx && !graph_drag_channel)) && !strcmp(n->id, "tx.mix")) ||
                          (from_tx_mix && (g_str_has_prefix(n->id, "src.client.") || g_str_has_prefix(n->id, "soundboard.") ||
                                           (g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx"))));
      /* Audio and PTT are separate modem pins. Direct audio targets only
       * the active rig sink; PTT may target any real TX rig resource. */
      gboolean rig_target = from_modem_tx && n->type == RR_AG_SINK &&
                            (graph_drag_channel ? (g_str_has_prefix(n->id, "rig.") && (g_str_has_suffix(n->id, ".tx") || !strcmp(n->id, "rig.sink")))
                                                : !strcmp(n->id, "rig.sink"));
      gboolean rig_reverse = from_rig_sink && n->type == RR_AG_SOURCE && g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx");
      gboolean valid =
         tx_input || rig_target || rig_reverse || modem_connection || lv2_connection ||
         (!from_mic && !from_modem_tx && !from_tx_mix && !from_lv2 && !from_lv2_input &&
          (graph_drag_mixer ? routing_source_can_feed_mix(n, required_bus) : (n->type == RR_AG_MIXER && routing_source_can_feed_mix(origin_node, n->id))));

      if (!graph_drag_mixer && g_str_has_prefix(n->id, "mix.sink.client.") && rr_audio_graph_pcm_output(origin_node)) {
         valid = TRUE;
      }
      if (graph_drag_mixer && g_str_has_prefix(origin_node->id, "mix.sink.client.") && rr_audio_graph_pcm_output(n)) {
         valid = TRUE;
      }
      /* A terminal sound-card block is a legitimate stereo sink for
       * hq.mix, even before its on-demand mixer has been materialized. */
      if (!graph_drag_mixer && !strcmp(origin_node->id,"hq.mix") &&
          n->type==RR_AG_SINK && g_str_has_prefix(n->id,"sink.client."))
         valid=TRUE;
      if (graph_drag_mixer && origin_node->type==RR_AG_SINK &&
          g_str_has_prefix(origin_node->id,"sink.client.") && !strcmp(n->id,"hq.mix"))
         valid=TRUE;
      if (!valid) {
         continue;
      }
      /* The middle input is a mono-to-stereo Y adapter, not a way
       * to silently merge two stereo sources. */
      if (graph_drag_mixer && graph_drag_channel==2 &&
          origin_node->type==RR_AG_MIXER && n->channels!=1)
         continue;
      gint dest_channel = graph_drag_channel;
      /* Destination-side selection applies only when dragging the output
       * of a mono block to stereo inputs. Reverse drags retain their pin. */
      const gboolean mono_stereo_drop =
         !graph_drag_mixer && (origin_node->channels == 1 || from_soundboard) && n->channels == 2 && (n->type == RR_AG_MIXER || to_lv2);
      if (mono_stereo_drop) {
         dest_channel = routing_mono_stereo_drop(y - routing_node_y(n));
      }

      if (tx_input && !from_tx_mix && !from_modem_tx) {
         /* The microphone is mono but each TX mixer destination ear is
          * independently patchable. Choose the nearest hollow socket. */
         double ny0 = routing_node_y(n);
         dest_channel = fabs(y - ny0 - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - ny0 - RR_GTK_GRAPH_PIN_L_Y) ? 1 : 0;
      }
      if (lv2_reverse_output) {
         dest_channel = graph_drag_channel;
      } else if (lv2_output || (to_lv2 && n->channels == 2)) {
         /* Stereo sources remain pinned to L/R. Mono outputs may choose
          * the center to patch both independent destination inputs. */
         if (!mono_stereo_drop) {
            double ny0 = routing_node_y(n);
            dest_channel = fabs(y - ny0 - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - ny0 - RR_GTK_GRAPH_PIN_L_Y) ? 1 : 0;
         }
      } else if (to_lv2 && n->channels == 1) {
         /* A mono processor can explicitly accept L, R or BOTH outputs
          * of a stereo effect; the core averages two attached sources. */
         dest_channel = (from_lv2 || from_soundboard) && origin_node->channels == 2 ? graph_drag_channel : 0;
      }
      gint source_channel = 0;
      if (lv2_reverse_output && n->channels == 2) {
         source_channel = fabs(y - routing_node_y(n) - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - routing_node_y(n) - RR_GTK_GRAPH_PIN_L_Y) ? 1 : 0;
      }
      if (lv2_reverse_input && (g_str_has_prefix(n->id, "osc.") || g_str_has_prefix(n->id, "soundboard."))) {
         const double ny0 = routing_node_y(n);
         source_channel = fabs(y - ny0 - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - ny0 - RR_GTK_GRAPH_PIN_L_Y) ? 1 : 0;
      }
      if (lv2_reverse_input && reverse_from_effect && n->channels == 2) {
         double ny0 = routing_node_y(n);
         source_channel = fabs(y - ny0 - RR_GTK_GRAPH_PIN_R_Y) < fabs(y - ny0 - RR_GTK_GRAPH_PIN_L_Y) ? 1 : 0;
         if (origin_node->channels == 1) {
            dest_channel = source_channel;
         }
      }
      double nx = routing_node_x(n) + (graph_drag_mixer ? RR_GTK_GRAPH_NODE_W : 0.);
      double ny =
         routing_node_y(n) +
         (tx_input                      ? (from_tx_mix ? RR_GTK_GRAPH_PIN_MONO_Y
                                                       : ((from_mic || from_soundboard) ? (dest_channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y) : RR_GTK_GRAPH_PIN_L_Y))
          : (rig_target || rig_reverse) ? (graph_drag_channel ? RR_GTK_GRAPH_NODE_H - 16. : RR_GTK_GRAPH_PIN_MONO_Y)
          : lv2_connection ? (lv2_reverse_output ? (n->channels == 2 ? (source_channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y) : RR_GTK_GRAPH_PIN_MONO_Y)
                              : lv2_output       ? routing_stereo_drop_y(dest_channel)
                              : (to_lv2 && n->channels == 2)            ? routing_stereo_drop_y(dest_channel)
                              : (lv2_reverse_input && n->channels == 2) ? (source_channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y)
                                                                        : RR_GTK_GRAPH_PIN_MONO_Y)
          : modem_connection ? (from_modem ? RR_GTK_GRAPH_PIN_L_Y : RR_GTK_GRAPH_PIN_MONO_Y)
                             : (mono_stereo_drop ? routing_stereo_drop_y(dest_channel) : (graph_drag_channel ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y)));
      const gboolean reverse_board = graph_drag_mixer && g_str_has_prefix(n->id, "soundboard.");
      if (graph_drag_mixer && g_str_has_prefix(n->id, "proc.utility.")) {
         rr_audio_utility_info_t info;
         unsigned slot = 0;
         if (sscanf(n->id, "proc.utility.%u", &slot) == 1 && rr_audio_utility_get(slot, &info)) {
            guint count = 0;
            const rr_gtk_graph_port_t *ports = routing_utility_ports(info.kind, slot, &count);
            double closest = G_MAXDOUBLE;
            unsigned ordinal = 0;
            for (guint j = 0; j < count; j++) {
               if (!ports[j].output || ports[j].signal != RR_GTK_GRAPH_SIGNAL_AUDIO) {
                  continue;
               }
               double px = routing_node_x(n) + ports[j].x, py = routing_node_y(n) + ports[j].y;
               double d = hypot(x - px, y - py);
               if (d < closest) {
                  closest = d;
                  nx = px;
                  ny = py;
                  source_channel = ordinal;
               }
               ordinal++;
            }
         }
      }
      if (reverse_board) {
         guint count = 0;
         const rr_gtk_graph_port_t *p = rr_gtk_graph_soundboard_ports(&count);
         if (count >= 4) {
            source_channel = fabs(y - routing_node_y(n) - p[3].y) < fabs(y - routing_node_y(n) - p[2].y) ? 1 : 0;
            nx = routing_node_x(n) + p[2 + source_channel].x;
            ny = routing_node_y(n) + p[2 + source_channel].y;
         }
      }
      double dist = hypot(x - nx, y - ny);

      if (dist >= best) {
         continue;
      }
      best = dist;
      *source_index = graph_drag_mixer ? (gint)i : origin;
      *snap_x = nx;
      *snap_y = ny;
      /* The nearest socket must stay the one the user picked. Converting
       * via the RX bridge doesn't alter left/right destination selection. */
      graph_drag_modem_target = modem_connection ? (gint)(from_modem ? modem_slot : target_slot) : -1;
      graph_drag_rig_target = rig_target ? (gint)i : rig_reverse ? origin : -1;
      graph_drag_tx_mix = tx_input;
      graph_drag_dest_channel = mono_stereo_drop ? dest_channel : graph_drag_channel;
      graph_drag_board_port =
         (reverse_board || (graph_drag_mixer && g_str_has_prefix(n->id, "proc.utility."))) ? (unsigned)source_channel : (unsigned)graph_drag_channel;
      graph_drag_board_bus[0] = 0;
      if ((from_soundboard || reverse_board) && !lv2_connection) {
         const char *bus = reverse_board ? origin_node->id : n->id;
         if (!strcmp(bus, "rx.mix") || !strcmp(bus, "hq.mix") || !strcmp(bus, "tx.mix")) {
            g_strlcpy(graph_drag_board_bus, bus, sizeof(graph_drag_board_bus));
         }
      }
      if (tx_input) {
         graph_drag_tx_mix_channel = from_tx_mix ? graph_drag_channel : dest_channel;
      }

      if (from_osc && n->type == RR_AG_MIXER && !g_str_has_prefix(n->id, "mix.sink.client.")) {
         g_strlcpy(graph_drag_osc_bus, n->id, sizeof(graph_drag_osc_bus));
      } else {
         graph_drag_osc_bus[0] = 0;
      }
      const char *device_mixer = graph_drag_mixer ? origin_node->id : n->id;
      if (g_str_has_prefix(device_mixer, "mix.sink.client.") ||
          (!strcmp((graph_drag_mixer ? n : origin_node)->id,"hq.mix") &&
           g_str_has_prefix(device_mixer,"sink.client."))) {
         g_strlcpy(graph_drag_device_mixer, device_mixer, sizeof(graph_drag_device_mixer));
      } else {
         graph_drag_device_mixer[0] = 0;
      }
      if (lv2_connection) {
         const rr_ag_view_node_t *effect = (to_lv2 || lv2_reverse_output) ? n : origin_node;
         graph_drag_lv2_output = lv2_output;
         graph_drag_lv2_tx = lv2_output && !strcmp(lv2_reverse_output ? origin_node->id : n->id, "tx.mix");
         graph_drag_lv2_dest_channel = dest_channel;
         graph_drag_lv2_source_channel = (lv2_reverse_input || lv2_reverse_output) ? source_channel : graph_drag_channel;
         unsigned slot = 0;

         if (sscanf(effect->id, "proc.lv2.%u", &slot) == 1 && slot >= 1 && slot <= RR_AUDIO_EFFECT_MAX) {
            graph_drag_lv2_target = (gint)slot;
         }
      }
      found = TRUE;
   }

   return found;
}

/* Some topology-locked nodes nevertheless have genuine mixer gain stages. */
static gboolean routing_gain_supported(const rr_ag_view_node_t *n) {
   /* Modem RX/TX and rig TX ports do not have controllable mixer faders. In particular, showing +/- dB on a modem sink implies a working gain stage that does
    * not exist. */
   if (g_str_has_prefix(n->id, "osc.") || g_str_has_prefix(n->id, "control.") || g_str_has_prefix(n->id, "meter.voltage.") ||
       g_str_has_prefix(n->id, "soundboard.")) {
      return FALSE;
   }
   if (g_str_has_prefix(n->id, "modem") || !strcmp(n->id, "rig.sink") || (g_str_has_prefix(n->id, "rig.") && g_str_has_suffix(n->id, ".tx"))) {
      return FALSE;
   }

   if (n->type == RR_AG_SOURCE) {
      return !n->read_only || !strcmp(n->id, "legacy.speaker");
   }

   if (n->type == RR_AG_MIXER || n->type == RR_AG_SINK) {
      return TRUE;
   }

   return n->type == RR_AG_PROCESSOR && !strcmp(n->id, "rx16.resample");
}

static gboolean routing_gain_input(const rr_ag_view_node_t *n) {
   return n->type == RR_AG_SOURCE || !strcmp(n->id, "rx16.resample");
}

/* UI rate strings describe the real core format or a requested hardware boundary; never label the latter as negotiated GStreamer caps. */
static void routing_rate_label(guint32 rate, char *out, size_t size) {
   if (!rate) {
      g_strlcpy(out, "unknown", size);
   } else if (rate % 1000 == 0) {
      g_snprintf(out, size, "%uk", rate / 1000);
   } else if (rate % 100 == 0) {
      g_snprintf(out, size, "%u.%uk", rate / 1000, (rate % 1000) / 100);
   } else {
      g_snprintf(out, size, "%u Hz", rate);
   }
}

/* A full LV2 factory identifier belongs in the tooltip, not on the canvas.
 * Prefer the final two dotted components, falling back to the final one
 * if the result would still be too wide for a processor block. */
static void routing_lv2_short_name(const char *full, char *out, gsize size) {
   if (!out || !size) {
      return;
   }
   out[0] = 0;
   if (!full || !*full) {
      return;
   }
   const char *last = strrchr(full, '.');
   const char *name = full;
   if (last && last[1]) {
      const char *p = last;
      while (p > full && p[-1] != '.') {
         p--;
      }
      name = p;
      if (g_utf8_strlen(name, -1) > 30) {
         name = last + 1;
      }
   }
   if (g_utf8_strlen(name, -1) <= 30) {
      g_strlcpy(out, name, size);
      return;
   }
   /* Keep the tail readable without cutting through a UTF-8 codepoint. */
   const char *end = g_utf8_offset_to_pointer(name, 29);
   gchar *prefix = g_strndup(name, (gsize)(end - name));
   g_snprintf(out, size, "%s…", prefix);
   g_free(prefix);
}

/* Boolean trigger wires are owned by the GTK logic canvas; their resolved
 * state crosses into the core as an edge-sensitive soundboard request. */
static char soundboard_trigger_sources[RR_SOUNDBOARD_MAX][64];
static gboolean soundboard_trigger_states[RR_SOUNDBOARD_MAX];
static guint soundboard_trigger_timer;
static gint soundboard_trigger_drag = -1;
static double soundboard_trigger_x, soundboard_trigger_y;
static void soundboard_trigger_store(unsigned slot, const char *source) {
   if (slot < 1 || slot > RR_SOUNDBOARD_MAX) {
      return;
   }
   char key[96];
   g_snprintf(key, sizeof(key), "audio.soundboard.%u.trigger.source", slot);
   g_strlcpy(soundboard_trigger_sources[slot - 1], source ? source : "", sizeof(soundboard_trigger_sources[slot - 1]));
   rrclient_database_setting_set(key, soundboard_trigger_sources[slot - 1]);
   if (soundboard_trigger_states[slot - 1]) {
      rr_soundboard_request(&(rr_soundboard_request_t){.action = 'T', .board = (uint8_t)slot, .trigger = FALSE});
   }
   soundboard_trigger_states[slot - 1] = FALSE;
   graph_canvas_update_size();
}
static void soundboard_trigger_restore(void) {
   for (unsigned slot = 1; slot <= RR_SOUNDBOARD_MAX; slot++) {
      char key[96];
      g_snprintf(key, sizeof(key), "audio.soundboard.%u.trigger.source", slot);
      char *source = rrclient_database_setting_get(key);
      if (g_strcmp0(soundboard_trigger_sources[slot - 1], source ? source : "")) {
         if (soundboard_trigger_states[slot - 1]) {
            rr_soundboard_request(&(rr_soundboard_request_t){.action = 'T', .board = (uint8_t)slot, .trigger = FALSE});
         }
         g_strlcpy(soundboard_trigger_sources[slot - 1], source ? source : "", sizeof(soundboard_trigger_sources[slot - 1]));
         soundboard_trigger_states[slot - 1] = FALSE;
      }
      g_free(source);
   }
}
static gboolean soundboard_trigger_poll(gpointer unused) {
   (void)unused;
   if (!graph_canvas) {
      return G_SOURCE_CONTINUE;
   }
   for (unsigned slot = 1; slot <= RR_SOUNDBOARD_MAX; slot++) {
      const char *name = soundboard_trigger_sources[slot - 1];
      if (!*name) {
         continue;
      }
      bool valid = FALSE, high = FALSE;
      bool level = rr_logic_canvas_output(name, &valid, &high) && valid && high;
      if (level != soundboard_trigger_states[slot - 1]) {
         soundboard_trigger_states[slot - 1] = level;
         rr_soundboard_request(&(rr_soundboard_request_t){.action = 'T', .board = (uint8_t)slot, .trigger = level});
      }
   }
   return G_SOURCE_CONTINUE;
}
static void soundboard_trigger_draw(cairo_t *cr) {
   if (!graph_snapshot) {
      return;
   }
   cairo_save(cr);
   cairo_set_line_width(cr, 2.0);
   cairo_set_source_rgb(cr, .95, .28, .28);
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      unsigned slot = 0;
      if (!routing_pcm_node_visible(node) || sscanf(node->id, "soundboard.%u", &slot) != 1 || slot < 1 || slot > RR_SOUNDBOARD_MAX) {
         continue;
      }
      const char *source = soundboard_trigger_sources[slot - 1];
      if (*source && !routing_onair_source_on_page(source)) {
         continue;
      }

      guint count = 0;
      const rr_gtk_graph_port_t *ports = rr_gtk_graph_soundboard_ports(&count);
      if (count < 2) {
         continue;
      }
      double x0 = 0., y0 = 0.;
      double x1 = routing_node_x(node) + ports[1].x;
      double y1 = routing_node_y(node) + ports[1].y;
      if ((gint)slot == soundboard_trigger_drag) {
         x0 = soundboard_trigger_x;
         y0 = soundboard_trigger_y;
      } else if (!*source || (!rr_logic_canvas_output_position(source, &x0, &y0) && !routing_logic_source_position(source, &x0, &y0, graph_canvas))) {
         continue;
      }
      cairo_move_to(cr, x0, y0);
      double start, end, cx, cy0, cy1;
      rr_patchbay_wire_stem_controls(x0, y0, x1, y1, rr_gtk_graph_wire_sag(), &start, &end, &cx, &cy0, &cy1);
      cairo_line_to(cr, start, y0);
      cairo_curve_to(cr, cx, cy0, cx, cy1, end, y1);
      cairo_line_to(cr, x1, y1);
      cairo_stroke(cr);
   }
   cairo_restore(cr);
}
static gint soundboard_trigger_hit(double x, double y) {
   if (!graph_snapshot) {
      return -1;
   }
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      unsigned slot = 0;
      if (!routing_pcm_node_visible(node) || sscanf(node->id, "soundboard.%u", &slot) != 1 || slot < 1 || slot > RR_SOUNDBOARD_MAX) {
         continue;
      }
      guint count = 0;
      const rr_gtk_graph_port_t *ports = rr_gtk_graph_soundboard_ports(&count);
      if (count > 1 && hypot(x - routing_node_x(node) - ports[1].x, y - routing_node_y(node) - ports[1].y) <= routing_pin_radius()) {
         return (gint)slot;
      }
   }
   return -1;
}
/* VCV-inspired rails behind compact modules; decoration only. Their
 * existence doesn't imply ownership of any block, socket or connection. */
static void routing_rackbay_rails(cairo_t *cr, guint ignored) {
   (void)ignored;
   double width = 0., height = 0.;
   routing_rackbay_extent(&width, &height, NULL);
   rr_gtk_graph_rack_rails(cr, width, height, RACKBAY_START_Y);
}
static gboolean routing_graph_draw(GtkWidget *widget, cairo_t *cr, gpointer unused) {
   gint64 draw_started = rr_gtk_profile_enabled() ? g_get_monotonic_time() : 0;
   (void)widget;
   (void)unused;

   if (!graph_snapshot) {
      return FALSE;
   }
   const rr_audio_graph_snapshot_t *g = graph_snapshot;
   /* Appearance policy is a host preference, not a RustyUI config lookup.
    * Reapply on each redraw so live theme changes work without restarting. */
   rr_gtk_graph_set_appearance(cfg ? cfg_get("ui.gtk.patchbay.block-style") : NULL,
                               cfg ? cfg_get("ui.gtk.patchbay.block-decoration") : NULL);

   if (g->node_count > RR_AUDIO_GRAPH_MAX_NODES ||
       g->link_count > RR_AUDIO_GRAPH_MAX_LINKS ||
       g->typed_port_count > RR_AUDIO_GRAPH_MAX_TYPED_PORTS ||
       g->typed_wire_count > RR_AUDIO_GRAPH_MAX_TYPED_WIRES) {
      return FALSE;
   }
   /* A per-page canvas color stays behind every patch, wire and mark. */
   routing_page_background_draw(cr);
   /* Flows are background organization, never interactive obstacles. */
   routing_flows_draw(cr, g);
   rr_gtk_graph_node_t nodes[RR_AUDIO_GRAPH_MAX_NODES] = {{0}};
   rr_gtk_graph_edge_t edges[RR_AUDIO_GRAPH_MAX_LINKS * 2 + RR_AUDIO_GRAPH_MAX_TYPED_WIRES] = {{0}};
   char format_details[RR_AUDIO_GRAPH_MAX_NODES][96] = {{0}};
   char lv2_subtitles[RR_AUDIO_GRAPH_MAX_NODES][52] = {{0}};
   /* The graph keeps stable endpoint IDs for persisted wires/locations.
    * Display the checked physical devices as numbered local DSP blocks,
    * regardless of whether their sound card is currently available. */
   char local_dsp_titles[RR_AUDIO_GRAPH_MAX_NODES][64] = {{0}};
   unsigned secondary_dsp = 0;

   for (guint i = 0; i < g->node_count; i++) {
      const rr_ag_view_node_t *n = &g->nodes[i];
      gboolean source = n->type == RR_AG_SOURCE;
      if (!strcmp(n->id, "local.src.dsp0") && g_strcmp0(cfg_get("audio.capture-device"), "none")) {
         g_strlcpy(local_dsp_titles[i], "local.dsp0.capture", sizeof(local_dsp_titles[i]));
      } else if (!strcmp(n->id, "sink.client.dsp0") && g_strcmp0(cfg_get("audio.playback-device"), "none")) {
         g_strlcpy(local_dsp_titles[i], "local.dsp0.playback", sizeof(local_dsp_titles[i]));
      } else if ((g_str_has_prefix(n->id, "src.client.") || g_str_has_prefix(n->id, "sink.client.")) &&
                 strcmp(n->id, "sink.client.dsp0")) {
         /* Number secondary devices in their saved selection order. */
         g_snprintf(local_dsp_titles[i], sizeof(local_dsp_titles[i]), "local.dsp%u.%s",
                    ++secondary_dsp, source ? "capture" : "playback");
      }
      const char *route = n->route == 'L' ? "L" : n->route == 'R' ? "R" : n->route == 'M' ? "Muted" : "Stereo";
      char input[20], output[20];
      routing_rate_label(n->rate_hz, input, sizeof(input));
      routing_rate_label(n->downstream_rate_hz, output, sizeof(output));

      if (g_str_has_prefix(n->id, "meter.voltage.")) {
         g_strlcpy(format_details[i], "0-10 V numeric input", sizeof(format_details[i]));
      } else if (g_str_has_prefix(n->id, "control.")) {
         g_strlcpy(format_details[i], "Numeric signal", sizeof(format_details[i]));
      } else if (g_str_has_prefix(n->id, "osc.")) {
         g_strlcpy(format_details[i], "16 / 44.1 / 48 kHz", sizeof(format_details[i]));
      } else if (n->rate_hz && n->downstream_rate_hz && n->resampling) {
         g_snprintf(format_details[i], sizeof(format_details[i]), "%s -> %s%s", input, output, n->rate_requested ? " requested" : " SRC");
      } else if (n->rate_hz) {
         g_snprintf(format_details[i], sizeof(format_details[i]), "%s %s%s", input, n->channels == 2 ? "stereo" : "mono",
                    n->rate_requested ? " requested" : "");
      } else {
         g_strlcpy(format_details[i], "PCM format unknown", sizeof(format_details[i]));
      }

      if (source && !n->read_only && !g_str_has_prefix(n->id, "control.") && !g_str_has_prefix(n->id, "osc.")) {
         /* A mono RX stream is fanned out to two independently routable mixer ears. Show two destination pins, not a fake mono socket next to two unrelated
          * gain controls. */
         char *summary = g_strdup_printf("%s | %s%s", route, format_details[i], n->channels == 1 ? " -> L/R" : "");
         g_strlcpy(format_details[i], summary, sizeof(format_details[i]));
         g_free(summary);
      }

      if (g_str_has_prefix(n->id, "proc.lv2.") && n->rig[0]) {
         routing_lv2_short_name(n->rig, lv2_subtitles[i], sizeof(lv2_subtitles[i]));
      }
      nodes[i] =
         (rr_gtk_graph_node_t){.x = routing_node_x(n),
                               .y = routing_node_y(n),
                               /* The stable routing path is the bold headline. Receiver/device description occupies the regular-weight line beneath it. */
                               .title = local_dsp_titles[i][0] ? local_dsp_titles[i]
                                        : g_str_has_prefix(n->id, "room.voice.") && n->stream_room[0] ? n->stream_room
                                        : g_str_has_prefix(n->id, "proc.utility.") && n->rig[0] ? n->rig : n->id,
                               .hidden = !routing_pcm_node_visible(n),
                               .ports_only = routing_modem_slot_id(n->id) && g_str_has_suffix(n->id, ".tx"),
                               .subtitle = g_str_has_prefix(n->id, "proc.utility.")    ? n->id
                                           : lv2_subtitles[i][0]                       ? lv2_subtitles[i]
                                           : n->rig[0]                                 ? n->rig
                                           : g_str_has_prefix(n->id, "modem")          ? ""
                                           : g_str_has_prefix(n->id, "rig.")           ? "Rig TX audio / PTT"
                                           : g_str_has_prefix(n->id, "meter.voltage.") ? "Scriptable voltmeter probe"
                                           : g_str_has_prefix(n->id, "control.")       ? "Numeric control"
                                           : n->type == RR_AG_PROCESSOR                ? "Audio processor"
                                           : n->type == RR_AG_SINK                     ? "GStreamer playback"
                                           : n->type == RR_AG_MIXER                    ? "Core PCM mixer"
                                                                                       : "Audio source",
                               .detail = graph_missing_since[i] ? "Offline — saved routing retained"
                                         : n->health == RR_AG_STOPPED ? "Inactive — saved routing retained"
                                         : n->health == RR_AG_STARTING ? "Opening audio device"
                                         : n->health == RR_AG_FAILED ? "Audio device failed"
                                         : routing_modem_slot_id(n->id) ? "" : format_details[i],
                               .failed = n->health == RR_AG_FAILED,
                               /* An idle block is not running. Red is an
                                * outline only; selection overrides it in blue. */
                               .stale = graph_missing_since[i] != 0 || n->health == RR_AG_STARTING || n->health == RR_AG_STOPPED,
                               .selected = routing_graph_is_selected(n->id) || !g_strcmp0(graph_focus_id, n->id),
                               .bypass_pins = FALSE,
                               .stereo_pins = n->channels == 2 || (source && !n->read_only && !g_str_has_prefix(n->id, "src.client.")),
                               .io = n->type == RR_AG_SOURCE ? RR_GTK_GRAPH_IO_SOURCE
                                     : n->type == RR_AG_SINK ? RR_GTK_GRAPH_IO_SINK
                                                             : RR_GTK_GRAPH_IO_BOTH,
                               .gain_pins = !g_str_has_prefix(n->id, "modem") && routing_gain_supported(n),
                               .ptt_pin = g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx"),
                               .ptt_input = g_str_has_prefix(n->id, "rig.") && (g_str_has_suffix(n->id, ".tx") || !strcmp(n->id, "rig.sink")),
                               .fwdsp = (n->type == RR_AG_SINK && !strcmp(n->id, "sink.client.dsp0")) || g_str_has_prefix(n->id, "proc.lv2.")};
      if (g_str_has_prefix(n->id, "meter.voltage.")) {
         nodes[i].ports = routing_voltage_input_ports;
         nodes[i].port_count = G_N_ELEMENTS(routing_voltage_input_ports);
         nodes[i].stereo_pins = FALSE;
         nodes[i].gain_pins = FALSE;
      }
      if (g_str_has_prefix(n->id, "proc.utility.")) {
         nodes[i].shape = RR_GTK_GRAPH_SHAPE_UTILITY;
         unsigned slot = 0;
         rr_audio_utility_info_t info = {0};
         if (sscanf(n->id, "proc.utility.%u", &slot) == 1 &&
             (rr_audio_utility_get(slot, &info) ||
              (routing_saved_utility_kind(n->id) &&
               (info.kind = routing_saved_utility_kind(n->id), TRUE)))) {
            nodes[i].ports = routing_utility_ports(info.kind, slot, &nodes[i].port_count);
            if (rr_audio_utility_radio_view(info.kind)) nodes[i].shape = RR_GTK_GRAPH_SHAPE_RECT;
            if (info.kind == 'F') {
               /* Square Beep Buster face: all six notch slots fit inside it. */
               nodes[i].shape = RR_GTK_GRAPH_SHAPE_RECT;
               nodes[i].notch_status = TRUE;
               nodes[i].notch_active = info.notch_active;
               nodes[i].notch_center_hz = info.notch_hz;
               nodes[i].notch_width_hz = info.notch_width_hz;
               nodes[i].notch_count = info.notch_count;
               for (unsigned k = 0; k < RR_AUDIO_AUTONOTCH_TRACKS; k++) {
                  nodes[i].notch_tracks[k].hz = info.notch_tracks[k].hz;
                  nodes[i].notch_tracks[k].width_hz = info.notch_tracks[k].width_hz;
                  nodes[i].notch_tracks[k].mode = info.notch_tracks[k].mode;
                  nodes[i].notch_tracks[k].hold_ms = info.notch_tracks[k].hold_ms;
                  nodes[i].notch_tracks[k].active = info.notch_tracks[k].active;
                  nodes[i].notch_tracks[k].observed = info.notch_tracks[k].observed;
               }
            }
         }
         nodes[i].stereo_pins = FALSE;
         nodes[i].gain_pins = FALSE;
      }
      if (g_str_has_prefix(n->id, "soundboard.")) {
         nodes[i].shape = RR_GTK_GRAPH_SHAPE_UTILITY;
         nodes[i].ports = rr_gtk_graph_soundboard_ports(&nodes[i].port_count);
         nodes[i].stereo_pins = FALSE;
         nodes[i].gain_pins = FALSE;
      }
      if (!nodes[i].ports) {
         nodes[i].ports = routing_plugin_descriptors(n, &nodes[i].port_count);
         if (nodes[i].ports) {
            nodes[i].stereo_pins = FALSE;
            nodes[i].gain_pins = FALSE;
         }
      }
   }

   guint edge_count = 0;

   for (guint i = 0; i < g->link_count; i++) {
      const rr_ag_view_link_t *link = &g->links[i];

      if (link->src >= g->node_count || link->dst >= g->node_count) {
         continue;
      }
      rr_gtk_graph_edge_kind_t kind = link->kind == RR_AG_BYPASS    ? RR_GTK_GRAPH_BYPASS
                                      : link->kind == RR_AG_CONTROL ? RR_GTK_GRAPH_CONTROL
                                      : link->kind == RR_AG_NUMBER  ? RR_GTK_GRAPH_NUMBER
                                                                    : RR_GTK_GRAPH_NORMAL;

      if (kind == RR_GTK_GRAPH_NUMBER) {
         edges[edge_count++] = (rr_gtk_graph_edge_t){.from = link->src, .to = link->dst, .kind = kind, .pending = routing_wire_is_pending(g, link), .control_pin = link->control_pin};
         continue;
      }
      if (kind == RR_GTK_GRAPH_BYPASS || kind == RR_GTK_GRAPH_CONTROL) {
         edges[edge_count++] = (rr_gtk_graph_edge_t){.from = link->src, .to = link->dst, .kind = kind, .pending = routing_wire_is_pending(g, link)};
         continue;
      }

      /* A mono pin can feed both destination ears. Represent each
       * destination wire separately, even when the graph has one link
       * whose destination channel mask is stereo. */
      if ((link->src_channels == RR_AG_CHANNEL_LEFT || link->src_channels == RR_AG_CHANNEL_RIGHT) && (link->dst_channels == RR_AG_CHANNEL_STEREO)) {
         for (guint channel = 0; channel < 2; channel++) {
            edges[edge_count++] = (rr_gtk_graph_edge_t){.from = link->src,
                                                        .to = link->dst,
                                                        .kind = kind, .pending = routing_wire_is_pending(g, link),
                                                        .src_pin = link->src_channels == RR_AG_CHANNEL_RIGHT ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT,
                                                        .dst_pin = channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT};
         }
         continue;
      }
      if (link->src_channels & RR_AG_CHANNEL_LEFT) {
         edges[edge_count++] =
            (rr_gtk_graph_edge_t){.from = link->src,
                                  .to = link->dst,
                                  .kind = kind, .pending = routing_wire_is_pending(g, link),
                                  .src_pin = RR_GTK_GRAPH_PIN_LEFT,
                                  .dst_pin = link->dst_channels == RR_AG_CHANNEL_STEREO
                                                ? RR_GTK_GRAPH_PIN_LEFT
                                                : (link->dst_channels & RR_AG_CHANNEL_RIGHT ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT)};
      }

      if (link->src_channels & RR_AG_CHANNEL_RIGHT) {
         edges[edge_count++] =
            (rr_gtk_graph_edge_t){.from = link->src,
                                  .to = link->dst,
                                  .kind = kind, .pending = routing_wire_is_pending(g, link),
                                  .src_pin = RR_GTK_GRAPH_PIN_RIGHT,
                                  .dst_pin = link->dst_channels == RR_AG_CHANNEL_STEREO
                                                ? RR_GTK_GRAPH_PIN_RIGHT
                                                : (link->dst_channels & RR_AG_CHANNEL_RIGHT ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT)};
      }
   }

   /* Descriptors, not legacy L/R masks, locate arbitrary plugin sockets.
    * The same exact-port painter colors IQ/serial/spectrum/control cables. */
   for (guint i = 0; i < g->typed_wire_count && edge_count < G_N_ELEMENTS(edges); i++) {
      const rr_ag_view_typed_wire_t *wire = &g->typed_wires[i];
      if (wire->src >= g->node_count || wire->dst >= g->node_count ||
          nodes[wire->src].ports != routing_plugin_ports[wire->src] ||
          nodes[wire->dst].ports != routing_plugin_ports[wire->dst])
         continue;
      gint source_pos = routing_plugin_socket_position(wire->src, wire->source_socket);
      gint dest_pos = routing_plugin_socket_position(wire->dst, wire->destination_socket);
      if (source_pos < 0 || dest_pos < 0 ||
          (guint)source_pos >= nodes[wire->src].port_count ||
          (guint)dest_pos >= nodes[wire->dst].port_count)
         continue;
      edges[edge_count++] = (rr_gtk_graph_edge_t){
         .from = wire->src, .to = wire->dst,
         .kind = RR_GTK_GRAPH_NORMAL, .exact_ports = TRUE,
         .from_port = (guint16)source_pos, .to_port = (guint16)dest_pos
      };
   }

   double natural_w, natural_h;
   routing_graph_bounds(&natural_w, &natural_h);
   double available_w = MAX(1, gtk_widget_get_allocated_width(widget));
   double available_h = MAX(1, gtk_widget_get_allocated_height(widget));
   double fit = MIN(available_w / natural_w, available_h / natural_h);

   /* Keep pointer coordinates stable throughout a block drag; changes to layout bounds must not rescale the canvas mid-gesture. */
   if (!group_dragging && !routing_trunk_drag[0] && graph_node_drag < 0 && routing_control_drag_index < 0) {
      graph_scale = MAX(0.01, MAX(.80 * gtk_ui_geometry_scale(), fit) * graph_zoom * graph_wheel_zoom);
      /* After a zoom, delete, or page change, do not leave the viewport
       * parked in empty space beyond the current content. */
      graph_pan_x = CLAMP(graph_pan_x, -MAX(0., (natural_w + 220.) * graph_scale - available_w), 0.);
      graph_pan_y = CLAMP(graph_pan_y, -MAX(0., (natural_h + 220.) * graph_scale - available_h), 0.);
      graph_offset_x = graph_pan_x;
      graph_offset_y = graph_pan_y;
   }
   cairo_save(cr);
   cairo_translate(cr, graph_offset_x, graph_offset_y);
   cairo_scale(cr, graph_scale, graph_scale);
   if (routing_rackbay_view) {
      routing_rackbay_rails(cr, g->node_count);
   }
   routing_marks_sync_anchors();
   /* Theme changes affect tape on the next redraw; individual marks may
    * override the font without changing the selected global theme. */
   if (routing_marks) {
      const char *prefix = routing_rackbay_view ? "theme.rackbay." : "theme.patchbay.";
      char key[96];
      g_snprintf(key, sizeof(key), "%slabel.font", prefix);
      const char *font = cfg_get(key);
      if (font && *font && g_strcmp0(font, routing_marks->label_font)) {
         g_free(routing_marks->label_font);
         routing_marks->label_font = g_strdup(font);
      }
      g_snprintf(key, sizeof(key), "%slabel.tape", prefix);
      const char *tape = cfg_get(key);
      if (tape && *tape) {
         GdkRGBA rgba;
         if (gdk_rgba_parse(&rgba, tape)) {
            routing_marks->label_tape = rgba;
         }
      }
      g_snprintf(key, sizeof(key), "%slabel.ink", prefix);
      const char *ink = cfg_get(key);
      if (ink && *ink) {
         GdkRGBA rgba;
         if (gdk_rgba_parse(&rgba, ink)) {
            routing_marks->label_ink = rgba;
         }
      }
   }
   /* Section fills are behind signal paths and blocks. */
   rr_marks_draw_background(routing_marks, cr);
   /* Copies are per-node: a prefix template can match many independently
    * controlled instances, and their live values must never alias. */
   rr_gtk_rack_control_t rack_live[RR_AUDIO_GRAPH_MAX_NODES][24];
   if (routing_rackbay_view) {
      if (routing_rackbay_dirty) {
         routing_rackbay_templates_refresh();
      }
      for (guint i = 0; i < g->node_count; i++) {
         routing_rackbay_template_t *chosen = NULL;
         for (guint j = 0; routing_rackbay_templates && j < routing_rackbay_templates->len; j++) {
            routing_rackbay_template_t *candidate = g_ptr_array_index(routing_rackbay_templates, j);
            if (g_str_has_prefix(g->nodes[i].id, candidate->selector) && (!chosen || strlen(candidate->selector) > strlen(chosen->selector))) {
               chosen = candidate;
            }
         }
         /* Generic faceplates are fallbacks for real typed ports, never
          * invented socket declarations. Named templates always win. */
         if (!chosen && nodes[i].ports && nodes[i].port_count) {
            guint inputs = 0, outputs = 0;
            for (guint p = 0; p < nodes[i].port_count; p++) {
               if (nodes[i].ports[p].disabled) {
                  continue;
               }
               if (nodes[i].ports[p].output) {
                  outputs++;
               } else {
                  inputs++;
               }
            }
            const char *fallback = (inputs <= 2 && outputs <= 2)   ? "generic.2x2"
                                   : (inputs <= 4 && outputs <= 4) ? "generic.4x4"
                                   : (inputs <= 8 && outputs <= 8) ? "generic.8x8"
                                                                   : NULL;
            if (fallback) {
               for (guint j = 0; j < routing_rackbay_templates->len; j++) {
                  routing_rackbay_template_t *candidate = g_ptr_array_index(routing_rackbay_templates, j);
                  if (!strcmp(candidate->selector, fallback)) {
                     chosen = candidate;
                     break;
                  }
               }
            }
         }
         if (chosen) {
            nodes[i].subtitle = chosen->title;
            nodes[i].detail = NULL; /* Controls occupy the Rackbay face. */
            nodes[i].rack_finish = chosen->finish;
            nodes[i].rack_control_count = chosen->control_count;
            memcpy(rack_live[i], chosen->controls, chosen->control_count * sizeof(rack_live[i][0]));
            for (guint k = 0; k < chosen->control_count; k++) {
               rr_gtk_rack_control_t *control = &rack_live[i][k];
               const char *property = control->property;
               if (!graph_missing_since[i] && routing_gain_supported(&g->nodes[i]) && property &&
                   (!strcmp(property, "input_gain_l") || !strcmp(property, "input_gain_r") || !strcmp(property, "port_gain_l") ||
                    !strcmp(property, "port_gain_r"))) {
                  gboolean input = g_str_has_prefix(property, "input_");
                  guint channel = g_str_has_suffix(property, "_r") ? 1 : 0;
                  if (input == routing_gain_input(&g->nodes[i]) || (!input && (g->nodes[i].type == RR_AG_MIXER || g->nodes[i].type == RR_AG_SINK))) {
                     control->value = input ? g->nodes[i].input_gain_db[channel] : g->nodes[i].port_gain_db[channel];
                     control->bound = TRUE;
                     control->writable = control->kind == RR_GTK_RACK_KNOB || control->kind == RR_GTK_RACK_SLIDER;
                  }
               } else if (property && !strcmp(property, "signal_level") && g->nodes[i].signal_valid && !graph_missing_since[i]) {
                  control->value = g->nodes[i].signal_level;
                  control->bound = TRUE;
               }
            }
            nodes[i].rack_controls = rack_live[i];
         }
      }
   }
   if (routing_rackbay_view) {
      rr_gtk_graph_set_rackbay_label_theme(cfg_get("theme.rackbay.label.font"), cfg_get("theme.rackbay.label.tape"), cfg_get("theme.rackbay.label.ink"));
   }
   rr_gtk_graph_set_rackbay_style(routing_rackbay_view);
   /* Both local Routing and SrvRouting paint with the same shared
    * node->cable->socket compositor. Only their view data differ. */
   rr_gtk_graph_draw_foreground(cr, nodes, g->node_count, edges, edge_count);
   routing_trunks_ensure();
   /* The trunk circuit is drawn with the same cable compositor as the
    * ordinary graph. Only real local cables appear; the paired A/B
    * connection is implicit and may cross pages. */
   const guint terminal_capacity = routing_trunk_wires ? routing_trunk_wires->len : 0;
   const guint capacity = g->node_count + RRS_PATCH_MAX_NODES + terminal_capacity;
   rr_gtk_graph_node_t *all = g_new0(rr_gtk_graph_node_t, capacity);
   rr_gtk_graph_port_t *ports = g_new0(rr_gtk_graph_port_t, RRS_PATCH_MAX_NODES * RRS_PATCH_MAX_PORTS + terminal_capacity);
   rrui_trunk_block_t *shapes = g_new0(rrui_trunk_block_t, RRS_PATCH_MAX_NODES);
   const char **names = g_new0(const char *, RRS_PATCH_MAX_NODES);
   memcpy(all, nodes, g->node_count * sizeof(*all));
   guint shown = 0;
   for (size_t i = 0; routing_trunk_graph && i < rrs_patch_node_count(routing_trunk_graph) && shown < RRS_PATCH_MAX_NODES; i++) {
      const rrs_patch_node_t *n = rrs_patch_node_at(routing_trunk_graph, i);
      if (!n || n->page_id != rr_logic_canvas_get_page() || !rrs_patch_trunk_peer(routing_trunk_graph, n->id)) {
         continue;
      }
      if (!rrui_trunk_block(routing_trunk_graph, n->id, &shapes[shown])) {
         continue;
      }
      if (!rr_gtk_graph_trunk_node(&shapes[shown], &all[g->node_count + shown], &ports[shown * RRS_PATCH_MAX_PORTS], RRS_PATCH_MAX_PORTS)) {
         continue;
      }
      all[g->node_count + shown].selected = routing_graph_is_selected(n->id);
      names[shown] = n->id;
      shown++;
   }
   guint wires = 0, serial_nodes = 0;
   rr_gtk_graph_edge_t *links = g_new0(rr_gtk_graph_edge_t, MAX(1u, routing_trunk_wires ? routing_trunk_wires->len : 0));
   for (guint j = 0; routing_trunk_wires && j < routing_trunk_wires->len; j++) {
      const routing_trunk_wire_t *w = g_ptr_array_index(routing_trunk_wires, j);
      if (!routing_trunk_wire_exists(w)) {
         continue;
      }
      guint host = g->node_count, endpoint = shown;
      for (guint i = 0; i < g->node_count; i++) {
         if (!strcmp(g->nodes[i].id, w->terminal) && routing_pcm_node_visible(&g->nodes[i])) {
            host = i;
            break;
         }
      }
      for (guint k = 0; k < shown; k++) {
         if (names[k] && !strcmp(names[k], w->trunk)) {
            endpoint = k;
            break;
         }
      }
      if (endpoint == shown) {
         continue;
      }
      gboolean serial_terminal = FALSE;
      if (host == g->node_count && w->signal == RR_SIGNAL_SERIAL && serial_nodes < terminal_capacity) {
         for (guint si = 0; si < routing_serial_count; si++) {
            const routing_serial_node_t *sn = &routing_serial_nodes[si];
            if (strcmp(sn->id, w->terminal) || !routing_block_on_page(sn->id)) {
               continue;
            }
            host = g->node_count + shown + serial_nodes;
            rr_gtk_graph_port_t *sp = &ports[RRS_PATCH_MAX_NODES * RRS_PATCH_MAX_PORTS + serial_nodes];
            *sp = (rr_gtk_graph_port_t){.name = w->terminal_pin, .signal = RR_GTK_GRAPH_SIGNAL_SERIAL, .output = w->output, .x = w->offset_x, .y = w->offset_y};
            all[host] = (rr_gtk_graph_node_t){.x = sn->x, .y = sn->y, .ports = sp, .port_count = 1};
            serial_nodes++;
            serial_terminal = TRUE;
            break;
         }
      }
      if (host == g->node_count) {
         continue;
      }
      unsigned pin = (unsigned)g_ascii_strtoull(w->pin + 1, NULL, 10);
      if (!pin || pin > shapes[endpoint].count) {
         continue;
      }
      rr_gtk_graph_edge_t *e = &links[wires++];
      *e = (rr_gtk_graph_edge_t){.from = w->output ? host : g->node_count + endpoint,
                                 .to = w->output ? g->node_count + endpoint : host,
                                 .src_pin = w->channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT,
                                 .dst_pin = w->channel ? RR_GTK_GRAPH_PIN_RIGHT : RR_GTK_GRAPH_PIN_LEFT,
                                 .kind = w->signal == RR_SIGNAL_NUMBER ? RR_GTK_GRAPH_NUMBER
                                         : w->signal == RR_SIGNAL_BOOL ? (w->role == RR_SIGNAL_ROLE_COS ? RR_GTK_GRAPH_COS : RR_GTK_GRAPH_CONTROL)
                                                                       : RR_GTK_GRAPH_NORMAL,
                                 .exact_from = !w->output || serial_terminal,
                                 .exact_to = w->output || serial_terminal,
                                 .from_port = w->output ? 0 : pin - 1,
                                 .to_port = w->output ? pin - 1 : 0};
   }
   if (wires) {
      rr_gtk_graph_draw_cables(cr, all, g->node_count + shown + serial_nodes, links, wires);
   }
   for (guint i = 0; i < shown; i++) {
      rr_gtk_graph_edge_t no_links = {0};
      rr_gtk_graph_draw_foreground(cr, &all[g->node_count + i], 1, &no_links, 0);
   }
   g_free(links);
   g_free(names);
   g_free(shapes);
   g_free(ports);
   g_free(all);
   rr_gtk_graph_set_rackbay_style(FALSE);
   GHashTable *effective = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   if (routing_wire_highlights) {
      GHashTableIter iter;
      gpointer key;
      g_hash_table_iter_init(&iter, routing_wire_highlights);
      while (g_hash_table_iter_next(&iter, &key, NULL)) {
         if (routing_block_on_page((const char *)key)) {
            g_hash_table_add(effective, g_strdup((const char *)key));
         }
      }
   }
   if (rrui_patch_auto_highlight(routing_auto_highlight_enabled, graph_selection ? g_hash_table_size(graph_selection) : 0)) {
      GHashTableIter iter;
      gpointer key;
      g_hash_table_iter_init(&iter, graph_selection);
      if (g_hash_table_iter_next(&iter, &key, NULL) && routing_block_on_page((const char *)key)) {
         g_hash_table_add(effective, g_strdup((const char *)key));
      }
   }
   if (g_hash_table_size(effective)) {
      rr_gtk_graph_edge_t marked[RR_AUDIO_GRAPH_MAX_LINKS * 2];
      guint n_marked = 0;
      for (guint i = 0; i < edge_count; i++) {
         const rr_gtk_graph_edge_t *wire = &edges[i];
         if (wire->from >= g->node_count || wire->to >= g->node_count) {
            continue;
         }
         const char *src = g->nodes[wire->from].id;
         const char *dst = g->nodes[wire->to].id;
         if (g_hash_table_contains(effective, src) || g_hash_table_contains(effective, dst)) {
            marked[n_marked++] = *wire;
         }
      }
      if (n_marked) {
         rr_gtk_graph_set_rackbay_style(routing_rackbay_view);
         rr_gtk_graph_draw_highlight(cr, nodes, g->node_count, marked, n_marked);
         rr_gtk_graph_set_rackbay_style(FALSE);
      }
   }
   if (!routing_rackbay_view) {
      /* Five-state speech-likelihood readout. This is a *heuristic* score,
       * not speech recognition and not a calibrated probability. Read only
       * the immutable snapshot, never mutable core-owned DSP state. */
      for (guint i = 0; i < g->node_count; i++) {
         const rr_ag_view_node_t *node = &g->nodes[i];
         if (!node->signal_valid || graph_missing_since[i] || !routing_pcm_node_visible(node)) {
            continue;
         }
         /* Speech confidence belongs to VAD blocks only. Do not paint the
          * five-state confidence bar over other signal-capable processors. */
         unsigned utility_slot = 0;
         char tail = 0;
         rr_audio_utility_info_t info;
         if (sscanf(node->id, "proc.utility.%u%c", &utility_slot, &tail) != 1 || !rr_audio_utility_get(utility_slot, &info) || info.kind != 'V') {
            continue;
         }
         const float value = CLAMP(node->signal_level, 0.f, 1.f);
         const unsigned level = value < .2f ? 0 : value < .5f ? 1 : value < .65f ? 2 : value < .85f ? 3 : 4;
         const double colors[5][3] = {{.42, .45, .50}, {.86, .66, .25}, {.60, .78, .33}, {.35, .80, .32}, {.10, .78, .31}};
         /* The qualitative state is already on the Speech Detector's
          * second title line. Keep only a compact centered LED confidence
          * indicator in the footer, below the THRESHOLD/COS sockets. */
         const double nx = routing_node_x(node), ny = routing_node_y(node);
         const double pitch = 12., lamp_width = 9.;
         const double x = nx + (RR_GTK_GRAPH_NODE_W - 5. * pitch) * .5;
         const double y = ny + RR_GTK_GRAPH_NODE_H - 17.;
         cairo_save(cr);
         rr_gtk_graph_shape_path(cr, RR_GTK_GRAPH_SHAPE_UTILITY, nx, ny, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
         cairo_clip(cr);
         for (unsigned step = 0; step < 5; step++) {
            cairo_set_source_rgba(cr, colors[step][0], colors[step][1], colors[step][2], step <= level ? .95 : .20);
            cairo_rectangle(cr, x + step * pitch, y, lamp_width, 7.);
            cairo_fill(cr);
         }
         cairo_restore(cr);
      }

      /* Output trims inside each source block; backed by the existing per-stream L/R gains rather than by speaker/master volume. */
      for (guint i = 0; i < g->node_count; i++) {
         const rr_ag_view_node_t *node = &g->nodes[i];

         if (!routing_pcm_node_visible(node) || !routing_gain_input(node) || !routing_gain_supported(node)) {
            continue;
         }
         double y0 = routing_node_y(node);

         if (graph_missing_since[i]) {
            continue;
         }

         for (unsigned channel = 0; channel < 2; channel++) {
            double y = graph_gain_y(y0, channel);
            double db = CLAMP(node->input_gain_db[channel], GRAPH_GAIN_MIN, GRAPH_GAIN_MAX);
            double ratio = (db - GRAPH_GAIN_MIN) / (GRAPH_GAIN_MAX - GRAPH_GAIN_MIN);
            cairo_set_line_width(cr, 1.8);
            cairo_set_source_rgba(cr, .55, .67, .76, .85);
            double gain_x = graph_gain_x(node);
            cairo_move_to(cr, gain_x, y);
            cairo_line_to(cr, gain_x + GRAPH_GAIN_W, y);
            cairo_stroke(cr);
            cairo_set_source_rgb(cr, .31, .82, .97);
            cairo_arc(cr, gain_x + GRAPH_GAIN_W * ratio, y, 3.6, 0, 2 * G_PI);
            cairo_fill(cr);
            /* Port captions live on the base colored strip. Paint only the
             * live dB readback here, beneath the slider and away from the
             * edge-mounted cable chevrons. */
            cairo_set_source_rgb(cr, .90, .95, .98);
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 8.4);
            char value[20];
            g_snprintf(value, sizeof(value), "%+.0fdB", db);
            cairo_text_extents_t label_size;
            cairo_text_extents(cr, value, &label_size);
            cairo_move_to(cr, gain_x + GRAPH_GAIN_W - label_size.width, y + 17.);
            cairo_show_text(cr, value);
         }

         /* Source diagnostics are read-only and originate from the running mixer status; they are not the negotiated sound-device buffer. */
         char status[80];
         g_snprintf(status, sizeof(status), "Q:%ums D:%" G_GUINT64_FORMAT " U:%" G_GUINT64_FORMAT, node->queued_ms, node->dropped_frames,
                    node->starvation_events);
         cairo_set_source_rgb(cr, .72, .80, .84);
         cairo_set_font_size(cr, 8);
         /* Use the actual compact/tall block height, not the 184px maximum. */
         cairo_move_to(cr, routing_node_x(node) + 9,
                       y0 + rr_gtk_graph_node_height(&nodes[i]) - 9.);
         cairo_show_text(cr, status);
      }

      /* Two more independent DSP stages: mixer output trims and sink input trims. Both sit inside their corresponding blocks by the L/R pins. */
      for (guint i = 0; i < g->node_count; i++) {
         const rr_ag_view_node_t *node = &g->nodes[i];

         if (!routing_pcm_node_visible(node) || (node->type != RR_AG_MIXER && node->type != RR_AG_SINK)) {
            continue;
         }
         double x = graph_gain_x(node);

         if (graph_missing_since[i] || !routing_gain_supported(node)) {
            continue;
         }

         for (unsigned channel = 0; channel < 2; channel++) {
            double y = graph_gain_y(routing_node_y(node), channel);
            double db = CLAMP(node->port_gain_db[channel], GRAPH_GAIN_MIN, GRAPH_GAIN_MAX);
            double ratio = (db - GRAPH_GAIN_MIN) / (GRAPH_GAIN_MAX - GRAPH_GAIN_MIN);
            cairo_set_line_width(cr, 1.8);
            cairo_set_source_rgba(cr, .55, .67, .76, .85);
            cairo_move_to(cr, x, y);
            cairo_line_to(cr, x + GRAPH_GAIN_W, y);
            cairo_stroke(cr);
            cairo_set_source_rgb(cr, .31, .82, .97);
            cairo_arc(cr, x + GRAPH_GAIN_W * ratio, y, 3.6, 0, 2 * G_PI);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, .90, .95, .98);
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 8.4);
            char value[20];
            g_snprintf(value, sizeof(value), "%+.0fdB", db);
            cairo_text_extents_t label_size;
            cairo_text_extents(cr, value, &label_size);
            cairo_move_to(cr, x + GRAPH_GAIN_W - label_size.width, y + 17.);
            cairo_show_text(cr, value);
         }
      }
   }

   /* Draw control wires first, then the LV2 pins and backed labels. The text must remain readable when a wire crosses behind it. */
   routing_compact_draw(cr);
   routing_effect_draw(cr);
   routing_serial_draw(cr);
   if (routing_logic_visible) {
      rr_logic_canvas_draw(cr);
      if (g_hash_table_size(effective)) {
         rr_logic_canvas_highlight_wires(cr, effective);
      }
   }
   routing_flows_draw_labels(cr);
   soundboard_trigger_draw(cr);
   onair_draw(cr);
   g_hash_table_unref(effective);
   routing_marquee_draw(cr);
   /* Label-maker tape belongs in front of module faceplates and cables.
    * Only text labels are raised; section fills remain behind nodes. */
   rr_marks_draw_labels(routing_marks, cr);

   /* The preview always ends in a filled arrowhead. As it approaches a valid receiving ring the endpoint snaps to that exact pin. */
   if (graph_drag_channel >= 0) {
      const gint idx = graph_drag_mixer ? -graph_drag_source - 1 : graph_drag_source;

      if (idx >= 0 && (guint)idx < g->node_count) {
         const rr_ag_view_node_t *n = &g->nodes[idx];
         double ox = routing_node_x(n) + (graph_drag_mixer ? 0. : RR_GTK_GRAPH_NODE_W);
         double oy = routing_node_y(n) + (g_str_has_prefix(n->id, "proc.lv2.") && n->channels != 2
                                             ? RR_GTK_GRAPH_PIN_MONO_Y
                                             : (!graph_drag_mixer && g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx")
                                                   ? (graph_drag_channel ? RR_GTK_GRAPH_NODE_H - 16 : RR_GTK_GRAPH_PIN_MONO_Y)
                                                : graph_drag_mixer && g_str_has_prefix(n->id, "modem") ? RR_GTK_GRAPH_PIN_MONO_Y
                                                : graph_drag_channel                                   ? RR_GTK_GRAPH_PIN_R_Y
                                                                                                       : RR_GTK_GRAPH_PIN_L_Y));
         if (g_str_has_prefix(n->id, "soundboard.") || g_str_has_prefix(n->id, "proc.utility.")) {
            guint count = 0;
            const rr_gtk_graph_port_t *pins = NULL;
            if (g_str_has_prefix(n->id, "soundboard.")) {
               pins = rr_gtk_graph_soundboard_ports(&count);
            } else {
               rr_audio_utility_info_t info;
               unsigned slot = 0;
               if (sscanf(n->id, "proc.utility.%u", &slot) == 1 && rr_audio_utility_get(slot, &info)) {
                  pins = routing_utility_ports(info.kind, slot, &count);
               }
            }
            unsigned ordinal = 0;
            for (guint p = 0; p < count; p++) {
               if (pins[p].output == graph_drag_mixer) {
                  continue;
               }
               if (ordinal++ != (unsigned)graph_drag_channel) {
                  continue;
               }
               ox = routing_node_x(n) + pins[p].x;
               oy = routing_node_y(n) + pins[p].y;
               break;
            }
         }
         gint source_index = -1;
         double snap_x = graph_drag_x, snap_y = graph_drag_y;
         gboolean snap = routing_drag_target(graph_drag_x, graph_drag_y, &source_index, &snap_x, &snap_y);
         double sx = graph_drag_mixer ? snap_x : ox;
         double sy = graph_drag_mixer ? snap_y : oy;
         double ex = graph_drag_mixer ? ox : snap_x;
         double ey = graph_drag_mixer ? oy : snap_y;

         /* The preview, hit-test and final connection share the same socket
          * center. A visual 9px subtraction made snapped cables look loose. */
         gboolean ptt_preview = !graph_drag_mixer && g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx") && graph_drag_channel;
         cairo_set_source_rgba(cr,
                               ptt_preview ? .96
                               : snap      ? .45
                                           : (graph_drag_channel ? .73 : .34),
                               ptt_preview ? .20
                               : snap      ? .95
                                           : (graph_drag_channel ? .48 : .78),
                               ptt_preview ? .20
                               : snap      ? .65
                                           : (graph_drag_channel ? 1. : .93),
                               .95);
         const double dash[] = {5, 4};
         cairo_set_dash(cr, dash, 2, 0);
         cairo_set_line_width(cr, 2.5);
         cairo_move_to(cr, sx, sy);
         double start, end, sag_cx, sag_y0, sag_y1;
         rr_patchbay_wire_stem_controls(sx, sy, ex, ey, rr_gtk_graph_wire_sag(), &start, &end, &sag_cx, &sag_y0, &sag_y1);
         cairo_line_to(cr, start, sy);
         cairo_curve_to(cr, sag_cx, sag_y0, sag_cx, sag_y1, end, ey);
         cairo_line_to(cr, ex, ey);
         cairo_stroke(cr);
         cairo_set_dash(cr, NULL, 0, 0);
         /* Free-moving tip follows the cable; snapped tip enters the destination socket horizontally, left-to-right. */
         double dx = snap ? 1. : ex - sx;
         double dy = snap ? 0. : ey - sy;
         double length = hypot(dx, dy);

         if (length > .001) {
            dx /= length;
            dy /= length;
            cairo_move_to(cr, ex, ey);
            cairo_line_to(cr, ex - 9. * dx - 4.8 * dy, ey - 9. * dy + 4.8 * dx);
            cairo_line_to(cr, ex - 9. * dx + 4.8 * dy, ey - 9. * dy - 4.8 * dx);
            cairo_close_path(cr);
            cairo_fill(cr);
         }
      }
   }
   cairo_restore(cr);
   if (draw_started) {
      rr_gtk_profile_slow("routing-graph.draw", draw_started);
   }

   return FALSE;
}

/* Keep dialog presets consistent with the core's validated decoder modes.
 * Worker availability is probed live, so installing a modem package doesn't
 * require rebuilding the GTK client. */
typedef struct {
   const char *engine, *modes;
   unsigned value;
} routing_modem_preset_t;
static const routing_modem_preset_t routing_modem_presets[] = {{"ft8", "auto", 0},
                                                               {"sstv", "auto", 0},
                                                               {"wefax", "576|288", 120},
                                                               {"psk", "BPSK31|QPSK31|BPSK63|BPSK125|QPSK63|QPSK125", 1500},
                                                               {"olivia", "4|8|16|32|64", 500},
                                                               {"aprs", "1200|300|1200-kiss|300-kiss", 0},
                                                               {"multimon", "DTMF|AFSK1200|AFSK2400|POCSAG512|POCSAG1200|POCSAG2400", 0},
                                                               {"rtty", "45|50|75|100|45R|50R|75R|100R", 2125},
                                                               {"hell", "auto", 980},
                                                               {"mfsk", "MFSK16|MFSK32|MFSK64|MFSK16R|MFSK32R|MFSK64R", 1500},
                                                               {"navtex", "SITOR-B|SITOR-BR", 1615},
                                                               {"amtor", "AMTOR-B|AMTOR-BR", 1615},
                                                               {"contestia", "4|8|16|32|64", 250},
                                                               {"domino", "DOMINOEX5|DOMINOEX11|DOMINOEX16|DOMINOEX22", 1500},
                                                               {"thor", "THOR4|THOR5|THOR8|THOR11|THOR16|THOR22", 1500},
                                                               {"cw", "20|10|15|25|30|40", 700},
                                                               {"time", "WWV|WWVH", 0},
                                                               {"throb", "THROB1|THROB2|THROB4|THROBX1|THROBX2|THROBX4", 1500},
                                                               {"ifkp", "IFKP05|IFKP1|IFKP2", 1500},
                                                               {"fsq", "FSQ15|FSQ2|FSQ3|FSQ45|FSQ6", 1500},
                                                               {"rsid", "auto", 1500},
                                                               {"pi4", "OZ7IGY", 800}};
static const routing_modem_preset_t *routing_modem_preset(const char *engine) {
   for (guint i = 0; i < G_N_ELEMENTS(routing_modem_presets); i++) {
      if (!g_strcmp0(routing_modem_presets[i].engine, engine)) {
         return &routing_modem_presets[i];
      }
   }
   return NULL;
}
static void routing_modem_engine_changed(GtkComboBox *engine, gpointer unused) {
   (void)unused;
   GtkWidget *mode = g_object_get_data(G_OBJECT(engine), "rr-mode");
   GtkWidget *value = g_object_get_data(G_OBJECT(engine), "rr-value");
   GtkWidget *tx = g_object_get_data(G_OBJECT(engine), "rr-tx-enable");
   if (!mode || !value) {
      return;
   }
   const char *selected = gtk_combo_box_get_active_id(engine);
   GtkWidget *dialog = g_object_get_data(G_OBJECT(engine), "rr-dialog");
   GtkWidget *availability = g_object_get_data(G_OBJECT(engine), "rr-availability");
   gboolean installed = selected && rr_local_modem_worker_available(selected);
   if (GTK_IS_DIALOG(dialog)) {
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, installed);
   }
   if (GTK_IS_LABEL(availability)) {
      char *message = g_strdup_printf(installed ? "%s: installed — ready for testing" : "%s: worker not installed (listed for testing after rebuild)",
                                      selected ? selected : "No decoder selected");
      gtk_label_set_text(GTK_LABEL(availability), message);
      g_free(message);
   }
   const routing_modem_preset_t *preset = routing_modem_preset(selected);
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(mode));
   if (preset) {
      gchar **options = g_strsplit(preset->modes, "|", -1);
      for (guint i = 0; options[i]; i++) {
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), options[i], options[i]);
      }
      g_strfreev(options);
      gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
      gtk_spin_button_set_range(GTK_SPIN_BUTTON(value), 0, 5000);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(value), preset->value);
      gtk_widget_set_sensitive(value, preset->value != 0);
      gtk_widget_set_sensitive(mode, strchr(preset->modes, '|') != NULL);
   } else if (selected) {
      /* Newly installed RX-only workers use a no-argument default. */
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(mode), "auto", "Auto");
      gtk_combo_box_set_active(GTK_COMBO_BOX(mode), 0);
      gtk_spin_button_set_range(GTK_SPIN_BUTTON(value), 0, 5000);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(value), 0);
      gtk_widget_set_sensitive(value, FALSE);
      gtk_widget_set_sensitive(mode, FALSE);
   }
   if (tx) {
      gboolean can_tx = rr_local_modem_engine_cap(selected, RR_MODEM_CAP_TX_AUDIO);
      gtk_widget_set_sensitive(tx, can_tx);
      if (!can_tx) {
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tx), FALSE);
      }
      gtk_widget_set_tooltip_text(tx, can_tx ? "Off by default; TX requires wired audio, PTT and authorization" : "Receive-only decoder; TX cannot be enabled");
   }
}

static void routing_new_modem(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   GtkWidget *dlg =
      gtk_dialog_new_with_buttons("New Modem", GTK_IS_WINDOW(main_window) ? GTK_WINDOW(main_window) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Create", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_box_pack_start(GTK_BOX(body), grid, FALSE, FALSE, 0);
   GtkWidget *engine = gtk_combo_box_text_new();
   guint available = 0, total = 0;
   const char *first_available = NULL;
   for (size_t i = 0; i < rr_local_modem_registry_count(); i++) {
      rr_local_modem_worker_t item;
      if (!rr_local_modem_registry_at(i, &item)) {
         continue;
      }
      /* Keep the stable engine identifier "time" internally, but show
       * the actual station names in the Add Modem UI. CHU requires a
       * different decoder and must not be advertised by this worker. */
      const char *display = !strcmp(item.engine, "time") ? "WWV / WWVH (Radio time)" : item.engine;
      gchar *label =
         g_strdup_printf("%s — %s%s", display, (item.capabilities & RR_MODEM_CAP_TX_AUDIO) ? "RX/TX" : "RX only", item.available ? "" : " [not installed]");
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(engine), item.engine, label);
      if (item.available) {
         available++;
         if (!first_available) {
            first_available = g_intern_string(item.engine);
         }
      }
      total++;
      g_free(label);
   }
   if (first_available) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(engine), first_available);
   } else if (total) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(engine), 0);
   }
   GtkWidget *source = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(source), "unconnected", "Disconnected — connect later");

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

         if (routing_modem_source(n)) {
            const char *name = n->rig[0] ? n->rig : n->id;
            char *display = NULL;

            /* Show the stable local SDR/VFO ID and its catalog identity;
             * the selected value remains the opaque PCM stream ID. */
            if (g_str_has_prefix(n->id, "local.sdr.") && n->id[10] >= 'A' && n->id[10] <= 'Z' && !n->id[11]) {
               rr_local_bridge_ui_state_t receiver = {0};

               if (rrclient_local_bridge_ui_state_vfo(n->id[10], &receiver)) {
                  if (receiver.receiver_name[0] && receiver.receiver_location[0]) {
                     display = g_strdup_printf("%s — %s (%s)", n->id, receiver.receiver_name, receiver.receiver_location);
                  } else if (receiver.receiver_name[0] || receiver.receiver_location[0]) {
                     display = g_strdup_printf("%s — %s", n->id, receiver.receiver_name[0] ? receiver.receiver_name : receiver.receiver_location);
                  }
               }

               if (!display) {
                  display = g_strdup(n->id);
               }
            }
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(source), n->id, display ? display : name);
            g_free(display);
         }
      }
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(source), 0);
   GtkWidget *mode = gtk_combo_box_text_new();
   GtkWidget *value = gtk_spin_button_new_with_range(0, 3500, 1);
   g_object_set_data(G_OBJECT(engine), "rr-mode", mode);
   g_object_set_data(G_OBJECT(engine), "rr-value", value);
   g_object_set_data(G_OBJECT(engine), "rr-dialog", dlg);
   GtkWidget *availability = gtk_label_new(NULL);
   gtk_label_set_xalign(GTK_LABEL(availability), 0);
   gtk_label_set_line_wrap(GTK_LABEL(availability), TRUE);
   g_object_set_data(G_OBJECT(engine), "rr-availability", availability);
   gtk_grid_attach(GTK_GRID(grid), availability, 0, 5, 2, 1);
   g_signal_connect(engine, "changed", G_CALLBACK(routing_modem_engine_changed), NULL);
   routing_modem_engine_changed(GTK_COMBO_BOX(engine), NULL);
   GtkWidget *labels[] = {gtk_label_new("Modem"), gtk_label_new("RX source"), gtk_label_new("Mode / tones"), gtk_label_new("Audio Hz / bandwidth")};
   GtkWidget *fields[] = {engine, source, mode, value};

   for (unsigned i = 0; i < 4; i++) {
      gtk_widget_set_halign(labels[i], GTK_ALIGN_END);
      gtk_grid_attach(GTK_GRID(grid), labels[i], 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }

   GtkWidget *tx_enable = gtk_check_button_new_with_label("Enable TX routing");
   gtk_widget_set_tooltip_text(tx_enable, "Off by default. TX routing does not bypass server transmit permissions.");
   gtk_grid_attach(GTK_GRID(grid), tx_enable, 1, 4, 1, 1);
   g_object_set_data(G_OBJECT(engine), "rr-tx-enable", tx_enable);
   routing_modem_engine_changed(GTK_COMBO_BOX(engine), NULL);
   /* Inventory remains complete even before the modem packages are
    * rebuilt; only launching an unavailable worker is disabled. */
   if (!available) {
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT, FALSE);
   }
   gtk_widget_show_all(dlg);

   if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
      const char *selected_engine = gtk_combo_box_get_active_id(GTK_COMBO_BOX(engine));
      const char *selected_source = gtk_combo_box_get_active_id(GTK_COMBO_BOX(source));
      const char *selected_mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(mode));

      if (selected_engine && selected_source && selected_mode) {
         rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_START};
         req.tx_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tx_enable));
         g_strlcpy(req.engine, selected_engine, sizeof(req.engine));

         if (strcmp(selected_source, "unconnected")) {
            const char *actual = routing_real_source(selected_source);

            if (actual) {
               g_strlcpy(req.source, actual, sizeof(req.source));
            }
         }
         g_strlcpy(req.option, selected_mode, sizeof(req.option));
         req.value = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(value));

         if (!strcmp(selected_engine, "olivia") && req.value != 125 && req.value != 250 && req.value != 500 && req.value != 1000 && req.value != 2000) {
            req.value = 500;
         }
         /* Special image/FT8 workers do not use a center-frequency preset. */
         if (!strcmp(selected_engine, "ft8") || !strcmp(selected_engine, "sstv")) {
            req.value = 0;
         }
         rr_local_modem_request(&req);
      }
   }
   gtk_widget_destroy(dlg);
}

static void routing_modem_properties(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem-slot"));

   if (slot < 1 || slot > RR_LOCAL_MODEM_MAX) {
      return;
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Modem Properties", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
                                  GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(box), 16);
   gchar *title = g_strdup_printf("Modem %u", slot);
   GtkWidget *name = gtk_label_new(title);
   g_free(title);
   gtk_label_set_xalign(GTK_LABEL(name), 0);
   GtkWidget *tx = gtk_check_button_new_with_label("Enable TX routing");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tx), routing_modem_tx_enabled[slot]);
   gboolean supported = rr_modem_has_cap(routing_modem_engine[slot], RR_MODEM_CAP_TX_AUDIO);
   gtk_widget_set_sensitive(tx, supported);
   gtk_widget_set_tooltip_text(tx, supported ? "Requires wired TX audio/PTT and transmit privileges" : "This worker is RX-only");
   gtk_widget_set_size_request(tx, 220, 44);
   GtkWidget *info = gtk_label_new("Disabling TX removes TX/PTT routes. A PSK/Olivia text send "
                                   "requests PTT via its red pin, waits for confirmation, "
                                   "then transmits encoded audio and releases PTT.");
   gtk_label_set_line_wrap(GTK_LABEL(info), TRUE);
   gtk_label_set_xalign(GTK_LABEL(info), 0);
   gtk_box_pack_start(GTK_BOX(box), name, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), tx, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(box), info, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(area), box, TRUE, TRUE, 0);
   gtk_widget_show_all(dialog);

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_SET_TX_ENABLED, .slot = slot};
      req.tx_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tx));
      rr_local_modem_request(&req);
      routing_queue();
   }
   gtk_widget_destroy(dialog);
}

static void routing_modem_send_text(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem-slot"));

   if (slot < 1 || slot > RR_LOCAL_MODEM_MAX || (strcmp(routing_modem_engine[slot], "psk") && strcmp(routing_modem_engine[slot], "olivia")) ||
       !routing_modem_tx_enabled[slot]) {
      return;
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Modem Transmit Text", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Send", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *label = gtk_label_new("Wire TX audio and PTT to the same active rig. Sending requests "
                                    "PTT from this modem, waits for confirmation, emits encoded audio, "
                                    "then releases PTT.");
   gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
   gtk_widget_set_size_request(label, 320, -1);
   gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 8);
   GtkWidget *entry = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(entry), 240);
   gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Text to modulate and transmit");
   gtk_box_pack_start(GTK_BOX(content), entry, FALSE, FALSE, 8);
   gtk_widget_show_all(dialog);

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *text = gtk_entry_get_text(GTK_ENTRY(entry));

      if (*text && !strchr(text, '\n') && !strchr(text, '\r')) {
         rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_SEND_TEXT, .slot = slot};
         g_strlcpy(req.text, text, sizeof(req.text));
         rr_local_modem_request(&req);
      }
   }
   gtk_widget_destroy(dialog);
}

static void routing_modem_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem-slot"));
   unsigned action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "modem-action"));

   if (slot < 1 || slot > RR_LOCAL_MODEM_MAX) {
      return;
   }

   if (action == 1) {
      rr_local_modem_request_t req = {.slot = slot};
      req.action = RR_LOCAL_MODEM_ROUTE;
      rr_local_modem_request(&req);
      req.action = RR_LOCAL_MODEM_TX_ROUTE;
      rr_local_modem_request(&req);
      req.action = RR_LOCAL_MODEM_PTT_ROUTE;
      rr_local_modem_request(&req);
   } else if (action == 2) {
      rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_STOP, .slot = slot};
      rr_local_modem_request(&req);
   }
   routing_queue();
}

static void graph_set_channel(guint source, gint channel, gboolean connect);
static void routing_add_oscillator(GtkButton *button, gpointer unused);
static void routing_add_numeric_control(GtkButton *button, gpointer unused);
/* Shared actions on routing blocks; callbacks retain the stable ID rather than pointers into replaceable snapshots. */
static gboolean routing_block_removable(const char *id) {
   unsigned slot = 0;
   char tail = 0;
   if (!id) {
      return FALSE;
   }
   /* A speech-confidence control belongs to its VAD, not an independent
    * numeric control. Physical/remote endpoints are never deleted here. */
   if (g_str_has_prefix(id, "control.speech.")) {
      return FALSE;
   }
   if (g_str_has_prefix(id, "control.")) {
      return TRUE;
   }
   if (g_str_has_prefix(id, "meter.voltage.")) {
      return TRUE;
   }
   if (g_str_has_prefix(id, "mix.sink.client.")) {
      return TRUE;
   }
   if (sscanf(id, "osc.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_OSC_MAX) {
      return TRUE;
   }
   if (sscanf(id, "soundboard.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
      return TRUE;
   }
   if (sscanf(id, "proc.utility.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_UTILITY_MAX) {
      return TRUE;
   }
   return FALSE;
}
static void routing_block_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "routing-block-id");
   guint action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "routing-block-action"));

   if (!id) {
      return;
   }

   if (action == 4 && routing_block_removable(id)) {
      if (g_str_has_prefix(id, "meter.voltage.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(id, "meter.voltage.%u%c", &slot, &tail) == 1 && audio_voltage_meter_remove(slot)) {
            routing_queue();
         }
         return;
      }
      if (g_str_has_prefix(id, "soundboard.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(id, "soundboard.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
            rr_soundboard_request(&(rr_soundboard_request_t){.action = 'D', .board = (uint8_t)slot});
            routing_queue();
         }
         return;
      }
      if (g_str_has_prefix(id, "proc.utility.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(id, "proc.utility.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_UTILITY_MAX) {
            rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'D', .slot = slot});
            routing_queue();
         }
         return;
      }
      if (g_str_has_prefix(id, "mix.sink.client.")) {
         audio_request_device_mixer(id, NULL, 'D');
         routing_queue();
         return;
      }
      if (g_str_has_prefix(id, "control.")) {
         rr_audio_osc_control_request_t req = {.action = 'D'};
         g_strlcpy(req.source, id, sizeof(req.source));
         audio_request_oscillator_control(&req);
      } else {
         unsigned slot = 0;
         if (sscanf(id, "osc.%u", &slot) == 1) {
            audio_request_oscillator(&(rr_audio_osc_request_t){.action = 'D', .slot = slot});
         }
      }
      routing_queue();
      return;
   }
   if (action == 1 || action == 2) {
      routing_position_t *pos = routing_position(id);

      if (!pos) {
         return;
      }
      pos->pinned = FALSE;
      char *key = routing_position_key(id);
      rrclient_database_setting_set(key, "");
      g_free(key);

      if (g_str_has_prefix(id, "serial.")) {
         routing_serial_refresh();
      } else {
         routing_layout_auto(FALSE);
      }

      if (action == 1) {
         graph_pan_x = 0.;
         graph_pan_y = 0.;
      }
      graph_canvas_update_size();

      return;
   }

   if (action == 0 && g_str_has_prefix(id, "control.")) {
      g_object_set_data_full(G_OBJECT(item), "numeric-id", g_strdup(id), g_free);
      routing_add_numeric_control((GtkButton *)item, NULL);
      return;
   }
   if (action == 0 && g_str_has_prefix(id, "osc.")) {
      unsigned slot = 0;
      char tail = 0;
      if (sscanf(id, "osc.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_OSC_MAX) {
         g_object_set_data(G_OBJECT(item), "osc-slot", GUINT_TO_POINTER(slot));
         routing_add_oscillator((GtkButton *)item, NULL);
      }
      return;
   }
   if (action == 0) {
      gchar *details = NULL;

      for (guint i = 0; i < routing_serial_count; i++) {
         const routing_serial_node_t *n = &routing_serial_nodes[i];

         if (n->modem || strcmp(n->id, id)) {
            continue;
         }
         const char *path = routing_serial_full_path(n);
         details = g_strdup_printf("Remote resource: %s\nConnection profile: %s\nRig: %s", *path ? path : "Identity unavailable", n->profile, n->rig);
         break;
      }

      if (!details && graph_snapshot) {
         for (guint i = 0; i < graph_snapshot->node_count; i++) {
            const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

            if (strcmp(id, n->id)) {
               continue;
            }
            details = g_strdup_printf("Channels: %u\nSample rate: %u Hz\n%s", (unsigned)n->channels, (unsigned)n->rate_hz,
                                      n->read_only ? "Read-only node" : "Editable node");
            break;
         }
      }
      GtkWidget *top = gtk_widget_get_toplevel(graph_canvas);
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", id);
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", details ? details : "No additional properties available");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
      g_free(details);

      return;
   }

   if (action == 3 && graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

         if (strcmp(id, n->id) || n->type != RR_AG_SOURCE || n->read_only || graph_missing_since[i]) {
            continue;
         }
         graph_set_channel(i, 0, FALSE);
         graph_set_channel(i, 1, FALSE);

         return;
      }
   }
}

static unsigned routing_script_mask(const char *id, const char *mixer) {
   unsigned mask = 0;
   if (!graph_snapshot || !id || !mixer) {
      return 0;
   }
   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];
      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count) {
         continue;
      }
      if (!strcmp(graph_snapshot->nodes[link->src].id, id) && !strcmp(graph_snapshot->nodes[link->dst].id, mixer)) {
         mask |= link->dst_channels & 3u;
      }
   }
   return mask;
}
static void routing_script_toggle(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "rr-script-output");
   unsigned bus = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rr-script-bus"));
   unsigned bit = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rr-script-bit"));
   const char *target = bus == 0 ? "rx.mix" : bus == 1 ? "hq.mix" : "tx.mix";
   unsigned mask = routing_script_mask(id, target);
   if (gtk_check_menu_item_get_active(item)) {
      mask |= bit;
   } else {
      mask &= ~bit;
   }
   audio_request_script_route(id, bus, mask);
   routing_queue();
}
static void routing_script_destinations(GtkWidget *menu, const char *id) {
   GtkWidget *entry = gtk_menu_item_new_with_label("Route output to");
   GtkWidget *sub = gtk_menu_new();
   const char *targets[] = {"rx.mix", "hq.mix", "tx.mix"};
   const char *descriptions[] = {"RX mixer", "Local speakers (HQ)", "TX mixer"};
   for (unsigned bus = 0; bus < 3; bus++) {
      unsigned mask = routing_script_mask(id, targets[bus]);
      for (unsigned channel = 0; channel < 2; channel++) {
         char *label = g_strdup_printf("%s — %s", descriptions[bus], channel ? "R" : "L");
         GtkWidget *item = gtk_check_menu_item_new_with_label(label);
         g_free(label);
         gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), !!(mask & (1u << channel)));
         g_object_set_data_full(G_OBJECT(item), "rr-script-output", g_strdup(id), g_free);
         g_object_set_data(G_OBJECT(item), "rr-script-bus", GUINT_TO_POINTER(bus));
         g_object_set_data(G_OBJECT(item), "rr-script-bit", GUINT_TO_POINTER(1u << channel));
         g_signal_connect(item, "toggled", G_CALLBACK(routing_script_toggle), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(sub), item);
      }
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(entry), sub);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
}
static void routing_block_menu_items(GtkWidget *menu, const char *id) {
   static const char *labels[] = {"Properties…", "Auto Place", "Reset Saved Position"};
   for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
      if (i == 0 && g_str_has_prefix(id, "modem")) {
         continue;
      }
      GtkWidget *item = gtk_menu_item_new_with_label(labels[i]);
      gtk_widget_set_size_request(item, -1, 44);
      g_object_set_data_full(G_OBJECT(item), "routing-block-id", g_strdup(id), g_free);
      g_object_set_data(G_OBJECT(item), "routing-block-action", GUINT_TO_POINTER(i));
      g_signal_connect(item, "activate", G_CALLBACK(routing_block_action), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
}

static void routing_add_oscillator(GtkButton *button, gpointer unused);
static void routing_soundboard_panel(unsigned slot, gboolean create);
static void routing_soundboard_open_menu(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "soundboard-slot"));
   if (slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
      routing_soundboard_panel(slot, FALSE);
   }
}
/* Always offer a native setup panel even when an autoloaded script fails. */
static void routing_soundboard_native_menu(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "soundboard-slot"));
   if (slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
      gtk_soundboard_open(slot, FALSE);
   }
}
/* Listener control is a stereo-aware source selection panel.
 * It edits the same core requests as RustyScript and the TUI; it never
 * changes PTT or creates downstream speaker/TX cables. */
typedef struct {
   unsigned slot;
   GtkWidget *rows, *auto_check, *status;
   gboolean refreshing;
} routing_listener_form_t;
typedef struct {
   routing_listener_form_t *form;
   char source[64];
   GtkWidget *check;
} routing_listener_row_t;
static void routing_listener_command(unsigned slot, char action, const char *source, float value) {
   rr_audio_utility_request_t req = {.slot = slot, .action = action, .value = value};
   if (source) {
      g_strlcpy(req.source, source, sizeof(req.source));
   }
   rr_audio_utility_request(&req);
   routing_queue();
}
static void routing_listener_auto_changed(GtkToggleButton *button, gpointer data) {
   routing_listener_form_t *form = data;
   if (form->refreshing) {
      return;
   }
   routing_listener_command(form->slot, 'F', NULL, gtk_toggle_button_get_active(button) ? 1.f : 0.f);
}
static void routing_listener_checked_changed(GtkToggleButton *button, gpointer data) {
   routing_listener_row_t *row = data;
   routing_listener_form_t *form = row->form;
   if (form->refreshing) {
      return;
   }
   form->refreshing = TRUE;
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form->auto_check), FALSE);
   form->refreshing = FALSE;
   routing_listener_command(form->slot, 'K', row->source, gtk_toggle_button_get_active(button) ? 1.f : 0.f);
}
static void routing_listener_solo_clicked(GtkButton *button, gpointer data) {
   (void)button;
   routing_listener_row_t *picked = data;
   routing_listener_form_t *form = picked->form;
   form->refreshing = TRUE;
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form->auto_check), FALSE);
   GList *rows = gtk_container_get_children(GTK_CONTAINER(form->rows));
   for (GList *it = rows; it; it = it->next) {
      routing_listener_row_t *row = g_object_get_data(G_OBJECT(it->data), "listener-row");
      if (row && row->check)
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(row->check), row == picked);
   }
   g_list_free(rows);
   form->refreshing = FALSE;
   routing_listener_command(form->slot, 'Z', picked->source, 1.f);
}
static void routing_listener_clear_clicked(GtkButton *button, gpointer data) {
   (void)button;
   routing_listener_form_t *form = data;
   form->refreshing = TRUE;
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form->auto_check), FALSE);
   GList *rows = gtk_container_get_children(GTK_CONTAINER(form->rows));
   for (GList *it = rows; it; it = it->next) {
      routing_listener_row_t *row = g_object_get_data(G_OBJECT(it->data), "listener-row");
      if (row && row->check)
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(row->check), FALSE);
   }
   g_list_free(rows);
   form->refreshing = FALSE;
   routing_listener_command(form->slot, 'H', NULL, 0.f);
}
static gboolean routing_listener_refresh(gpointer data) {
   routing_listener_form_t *form = data;
   rr_audio_utility_info_t state = {0};
   if (!rr_audio_utility_get(form->slot, &state) || state.kind != 'E') {
      gtk_label_set_text(GTK_LABEL(form->status), "Listener is no longer available");
      return G_SOURCE_CONTINUE;
   }
   char text[256];
   if (state.muted_pcm)
      g_snprintf(text, sizeof(text), "Output muted (audio routing remains configured)");
   else if (state.auto_follow)
      g_snprintf(text, sizeof(text), "Auto listening: %s", state.selected_source[0] ? state.selected_source : "waiting for active RX");
   else
      g_snprintf(text, sizeof(text), "Manual listening: %s", state.mixer_running ? "running" : "idle / no audio");
   gtk_label_set_text(GTK_LABEL(form->status), text);
   return G_SOURCE_CONTINUE;
}
static gboolean routing_listener_dialog(unsigned slot) {
   rr_audio_utility_info_t info = {0};
   if (!rr_audio_utility_get(slot, &info) || info.kind != 'E') {
      return FALSE;
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Active Ears — Stereo Listener", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL,
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CLOSE, NULL);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   routing_listener_form_t *form = g_new0(routing_listener_form_t, 1);
   form->slot = slot;
   g_object_set_data_full(G_OBJECT(dialog), "listener-form", form, g_free);
   GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(outer), 12);
   gtk_box_pack_start(GTK_BOX(body), outer, TRUE, TRUE, 0);
   form->auto_check = gtk_check_button_new_with_label("Auto — follow active RX rig tab");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(form->auto_check), info.auto_follow);
   gtk_widget_set_tooltip_text(form->auto_check, "Auto solos the currently active RX; manual checkbox selections are saved.");
   gtk_box_pack_start(GTK_BOX(outer), form->auto_check, FALSE, FALSE, 0);
   form->status = gtk_label_new("Listening state");
   rr_gtk_status_watch(form->status,"gtk.routing.listener",LOG_CRAZY);
   gtk_label_set_xalign(GTK_LABEL(form->status), 0.);
   gtk_box_pack_start(GTK_BOX(outer), form->status, FALSE, FALSE, 0);
   g_signal_connect(form->auto_check, "toggled", G_CALLBACK(routing_listener_auto_changed), form);
   GtkWidget *heading = gtk_label_new("Active listening sources (checked = heard)");
   gtk_label_set_xalign(GTK_LABEL(heading), 0.);
   gtk_box_pack_start(GTK_BOX(outer), heading, FALSE, FALSE, 0);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroll, 350, MIN(350, 110 + 22 * RR_AUDIO_MIX_INPUT_MAX));
   form->rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_container_add(GTK_CONTAINER(scroll), form->rows);
   gtk_box_pack_start(GTK_BOX(outer), scroll, TRUE, TRUE, 0);
   unsigned connected = 0;
   for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
      char source[64] = {0};
      unsigned mask = 0;
      if (!rr_audio_utility_mix_input(slot, i, source, sizeof(source), &mask) || !mask) {
         continue;
      }
      connected++;
      char *label = g_strdup_printf("%s  [%s]", source, mask == 3 ? "L/R" : mask == 1 ? "L" : "R");
      GtkWidget *check = gtk_check_button_new_with_label(label);
      g_free(label);
      gtk_widget_set_tooltip_text(check, "Enable this stereo input; use Solo to hear this receiver alone.");
      routing_listener_row_t *row = g_new0(routing_listener_row_t, 1);
      row->form = form;
      g_strlcpy(row->source, source, sizeof(row->source));
      g_object_set_data_full(G_OBJECT(check), "listener-row", row, g_free);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), rr_audio_utility_listener_checked(slot, i));
      GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      row->check = check;
      g_object_set_data(G_OBJECT(line), "listener-row", row);
      gtk_box_pack_start(GTK_BOX(line), check, TRUE, TRUE, 0);
      GtkWidget *solo = gtk_button_new_with_label("Solo");
      gtk_box_pack_end(GTK_BOX(line), solo, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(form->rows), line, FALSE, FALSE, 2);
      g_signal_connect(check, "toggled", G_CALLBACK(routing_listener_checked_changed), row);
      g_signal_connect(solo, "clicked", G_CALLBACK(routing_listener_solo_clicked), row);
   }
   if (!connected) {
      gtk_box_pack_start(GTK_BOX(form->rows), gtk_label_new("No RX streams connected. Patch L/R input pins first."), FALSE, FALSE, 4);
   }
   GtkWidget *clear = gtk_button_new_with_label("Clear all — silence this listener");
   g_signal_connect(clear, "clicked", G_CALLBACK(routing_listener_clear_clicked), form);
   gtk_box_pack_start(GTK_BOX(outer), clear, FALSE, FALSE, 0);
   GtkWidget *help = gtk_label_new("Check multiple receivers to mix them. Solo hears just one receiver.\n"
                                   "L and R are kept together; Auto follows the active rig tab.");
   gtk_label_set_xalign(GTK_LABEL(help), 0.);
   gtk_box_pack_start(GTK_BOX(outer), help, FALSE, FALSE, 0);
   gtk_widget_show_all(dialog);
   routing_listener_refresh(form);
   guint refresh_id = g_timeout_add(250, routing_listener_refresh, form);
   gtk_dialog_run(GTK_DIALOG(dialog));
   g_source_remove(refresh_id);
   gtk_widget_destroy(dialog);
   return TRUE;
}
/* One checked input at a time. Unlike a mixer, selecting a source does
 * not add PCM together; inactive connections remain wired and silent. */
typedef struct {
   unsigned slot;
   gboolean updating;
   GtkWidget *rows;
} routing_selector_form_t;
typedef struct {
   routing_selector_form_t *form;
   char source[64];
} routing_selector_row_t;
static void routing_selector_changed(GtkToggleButton *button, gpointer data) {
   routing_selector_row_t *row = data;
   routing_selector_form_t *form = row->form;
   if (form->updating) {
      return;
   }
   gboolean active = gtk_toggle_button_get_active(button);
   if (active) {
      form->updating = TRUE;
      GList *children = gtk_container_get_children(GTK_CONTAINER(form->rows));
      for (GList *it = children; it; it = it->next) {
         if (GTK_WIDGET(it->data) == GTK_WIDGET(button) || !GTK_IS_TOGGLE_BUTTON(it->data)) {
            continue;
         }
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(it->data), FALSE);
      }
      g_list_free(children);
      form->updating = FALSE;
   }
   routing_listener_command(form->slot, active ? 'Z' : 'H', active ? row->source : NULL, active ? 1.f : 0.f);
}
static gboolean routing_selector_dialog(unsigned slot) {
   rr_audio_utility_info_t info = {0};
   if (!rr_audio_utility_get(slot, &info) || info.kind != 'P') {
      return FALSE;
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Multi-input Audio Selector", GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL,
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Close", GTK_RESPONSE_CLOSE, NULL);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(body), 12);
   routing_selector_form_t *form = g_new0(routing_selector_form_t, 1);
   form->slot = slot;
   g_object_set_data_full(G_OBJECT(dialog), "selector-form", form, g_free);
   GtkWidget *dropdown = gtk_menu_button_new();
   gtk_button_set_label(GTK_BUTTON(dropdown), "Select input  ▾");
   gtk_box_pack_start(GTK_BOX(body), dropdown, FALSE, FALSE, 5);
   GtkWidget *popover = gtk_popover_new(dropdown);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroll, 350, 280);
   form->rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
   gtk_container_add(GTK_CONTAINER(scroll), form->rows);
   gtk_container_add(GTK_CONTAINER(popover), scroll);
   gtk_menu_button_set_popover(GTK_MENU_BUTTON(dropdown), popover);
   unsigned count = 0;
   for (unsigned i = 0; i < RR_AUDIO_MIX_INPUT_MAX; i++) {
      char source[64] = {0};
      unsigned mask = 0;
      if (!rr_audio_utility_mix_input(slot, i, source, sizeof(source), &mask) || !mask) {
         continue;
      }
      GtkWidget *check = gtk_check_button_new_with_label(source);
      routing_selector_row_t *row = g_new0(routing_selector_row_t, 1);
      row->form = form;
      g_strlcpy(row->source, source, sizeof(row->source));
      g_object_set_data_full(G_OBJECT(check), "selector-row", row, g_free);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), rr_audio_utility_listener_checked(slot, i));
      g_signal_connect(check, "toggled", G_CALLBACK(routing_selector_changed), row);
      gtk_box_pack_start(GTK_BOX(form->rows), check, FALSE, FALSE, 2);
      count++;
   }
   if (!count) {
      gtk_box_pack_start(GTK_BOX(form->rows), gtk_label_new("No inputs connected. Wire a spare IN pin in the graph."), FALSE, FALSE, 4);
   }
   GtkWidget *note = gtk_label_new("Check one source to hear it. Uncheck it to silence the output. "
                                   "Connections remain attached when switching.");
   gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
   gtk_label_set_xalign(GTK_LABEL(note), 0.);
   gtk_box_pack_start(GTK_BOX(body), note, FALSE, FALSE, 6);
   gtk_widget_show_all(dialog);
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   return TRUE;
}
static void routing_listener_open_event(const rr_event_message_t *event, void *user) {
   (void)user;
   if (event && event->payload && event->length == sizeof(unsigned)) {
      unsigned slot = *(const unsigned *)event->payload;
      routing_listener_dialog(slot);
   }
}
static gboolean routing_utility_dialog(char kind, unsigned existing);
static void routing_utility_menu(GtkMenuItem *item, gpointer data) {
   (void)data;
   unsigned slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "utility-slot"));
   unsigned action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "utility-action"));
   rr_audio_utility_info_t info;
   if (!rr_audio_utility_get(slot, &info)) {
      return;
   }
   if (action == 1) {
      if (info.kind == 'E') {
         routing_listener_dialog(slot);
      } else if (info.kind == 'P') {
         routing_selector_dialog(slot);
      } else {
         routing_utility_dialog(info.kind, slot);
      }
   } else if (action == 2) {
      rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'D', .slot = slot});
      routing_queue();
   } else if (action == 3) {
      rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'U', .slot = slot, .value = info.muted_pcm ? 0.f : 1.f});
      routing_queue();
   }
}
/* The HQ bus is a live stereo source, not a terminal sound-card sink.
 * Select one output to avoid playing every receiver twice. */
static void routing_hq_output_choice(GtkMenuItem *item,gpointer unused) {
   (void)unused;
   const char *sink=g_object_get_data(G_OBJECT(item),"hq-output-sink");
   if (!sink || !*sink) return;
   audio_request_device_mixer(sink,"hq.mix",'H');
   Log(LOG_INFO,"gtk.routing","Requested HQ mixer playback destination %s",sink);
   routing_queue();
}
static void routing_hq_output_menu(GtkWidget *menu) {
   GtkWidget *heading=gtk_menu_item_new_with_label("Route HQ output to");
   GtkWidget *choices=gtk_menu_new();
   const char *current="sink.client.dsp0";
   if (graph_snapshot)
      for (guint i=0;i<graph_snapshot->link_count;i++) {
         const rr_ag_view_link_t *link=&graph_snapshot->links[i];
         if (link->src>=graph_snapshot->node_count || link->dst>=graph_snapshot->node_count ||
             strcmp(graph_snapshot->nodes[link->src].id,"hq.mix")) continue;
         const char *destination=graph_snapshot->nodes[link->dst].id;
         if (!strcmp(destination,"sink.client.dsp0")) current=destination;
         else if (g_str_has_prefix(destination,"mix.sink.client.")) current=destination+4;
      }
   GtkWidget *primary=gtk_radio_menu_item_new_with_label(NULL,"Primary speaker (dsp0)");
   gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(primary),!strcmp(current,"sink.client.dsp0"));
   g_object_set_data_full(G_OBJECT(primary),"hq-output-sink",g_strdup("sink.client.dsp0"),g_free);
   g_signal_connect(primary,"activate",G_CALLBACK(routing_hq_output_choice),NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(choices),primary);
   GSList *group=gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(primary));
   for (guint i=0;graph_snapshot && i<graph_snapshot->node_count;i++) {
      const rr_ag_view_node_t *node=&graph_snapshot->nodes[i];
      if (node->type!=RR_AG_SINK || !g_str_has_prefix(node->id,"sink.client.") ||
          !strcmp(node->id,"sink.client.dsp0") || graph_missing_since[i]) continue;
      GtkWidget *option=gtk_radio_menu_item_new_with_label(group,node->id);
      group=gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(option));
      gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(option),!strcmp(current,node->id));
      g_object_set_data_full(G_OBJECT(option),"hq-output-sink",g_strdup(node->id),g_free);
      g_signal_connect(option,"activate",G_CALLBACK(routing_hq_output_choice),NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(choices),option);
   }
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(heading),choices);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu),heading);
}
static gboolean routing_common_block_menu(GdkEventButton *event, double x, double y) {
   if (!graph_snapshot) {
      return FALSE;
   }

   for (gint i = (gint)graph_snapshot->node_count - 1; i >= 0; i--) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      if (!routing_pcm_node_visible(n)) {
         continue;
      }
      double nx = routing_node_x(n), ny = routing_node_y(n);

      if (x < nx || x > nx + RR_GTK_GRAPH_NODE_W || y < ny || y > ny + RR_GTK_GRAPH_NODE_H) {
         continue;
      }
      GtkWidget *menu = gtk_menu_new();
      if (!strcmp(n->id,"hq.mix")) routing_hq_output_menu(menu);
      if (graph_missing_since[i]) {
         /* Offline blueprint nodes cannot be started by reconnecting cables
          * or conjuring an external SDR. An oscillator can be restored
          * safely through its existing explicit configuration dialog. */
         unsigned slot=0; char extra=0;
         if (sscanf(n->id,"osc.%u%c",&slot,&extra)==1 &&
             slot>=1 && slot<=RR_AUDIO_OSC_MAX) {
            GtkWidget *activate=gtk_menu_item_new_with_label("Activate block…");
            g_object_set_data(G_OBJECT(activate),"osc-slot",GUINT_TO_POINTER(slot));
            g_signal_connect(activate,"activate",G_CALLBACK(routing_add_oscillator),NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu),activate);
            Log(LOG_DEBUG,"gtk.routing","Inactive oscillator %s: offering configuration-based activation",n->id);
         }
         routing_context_append_actions(menu,n->id);
         g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);
         gtk_widget_show_all(menu);
         gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent *)event);
         return TRUE;
      }
      routing_block_menu_items(menu, n->id);
      if (g_str_has_prefix(n->id, "rrs.")) {
         routing_script_destinations(menu, n->id);
      }
      if (g_str_has_prefix(n->id, "proc.utility.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(n->id, "proc.utility.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_UTILITY_MAX) {
            rr_audio_utility_info_t detail = {0};
            rr_audio_utility_get(slot, &detail);
            /* The shared Properties item is added below. The specialized
             * listener/selector actions remain available separately. */
            if (detail.kind == 'E' || detail.kind == 'P' || rr_audio_utility_radio_view(detail.kind)) {
               GtkWidget *mi = gtk_menu_item_new_with_label(rr_audio_utility_radio_view(detail.kind) ? "Open widget" :
                                                            detail.kind == 'P' ? "Select active input…" : "Configure listener…");
               g_object_set_data(G_OBJECT(mi), "utility-slot", GUINT_TO_POINTER(slot));
               g_object_set_data(G_OBJECT(mi), "utility-action", GUINT_TO_POINTER(1));
               g_signal_connect(mi, "activate", G_CALLBACK(routing_utility_menu), NULL);
               gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
               if (rr_audio_utility_radio_view(detail.kind)) {
                  char member[64];
                  g_snprintf(member, sizeof(member), detail.kind == RR_UTILITY_VFO_VIEW ? "rig-vfo-instance-%u" :
                             detail.kind == RR_UTILITY_RF_VIEW ? "rf-spectrum-instance-%u" : "af-spectrum-instance-%u", slot);
                  gtk_tuning_group_menu_append(menu, member);
               }
            }
            rr_audio_utility_info_t info;
            if (rr_audio_utility_get(slot, &info) && !rr_audio_utility_radio_view(info.kind)) {
               GtkWidget *mute = gtk_menu_item_new_with_label(info.muted_pcm ? "Activate block (unmute PCM)" : "Mute PCM output");
               g_object_set_data(G_OBJECT(mute), "utility-slot", GUINT_TO_POINTER(slot));
               g_object_set_data(G_OBJECT(mute), "utility-action", GUINT_TO_POINTER(3));
               g_signal_connect(mute, "activate", G_CALLBACK(routing_utility_menu), NULL);
               gtk_menu_shell_append(GTK_MENU_SHELL(menu), mute);
            }
         }
      }
      if (g_str_has_prefix(n->id, "soundboard.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(n->id, "soundboard.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
            GtkWidget *open = gtk_menu_item_new_with_label("Open Soundboard");
            g_object_set_data(G_OBJECT(open), "soundboard-slot", GUINT_TO_POINTER(slot));
            g_signal_connect(open, "activate", G_CALLBACK(routing_soundboard_open_menu), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), open);
            GtkWidget *native = gtk_menu_item_new_with_label("Open native soundboard controls");
            g_object_set_data(G_OBJECT(native), "soundboard-slot", GUINT_TO_POINTER(slot));
            g_signal_connect(native, "activate", G_CALLBACK(routing_soundboard_native_menu), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), native);
         }
      }
      if (g_str_has_prefix(n->id, "osc.")) {
         unsigned slot = 0;
         if (sscanf(n->id, "osc.%u", &slot) == 1 && slot >= 1 && slot <= RR_AUDIO_OSC_MAX) {
            GtkWidget *configure = gtk_menu_item_new_with_label("Configure I/Q oscillator");
            g_object_set_data(G_OBJECT(configure), "osc-slot", GUINT_TO_POINTER(slot));
            g_signal_connect(configure, "activate", G_CALLBACK(routing_add_oscillator), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), configure);
         }
      }
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      routing_context_append_actions(menu, n->id);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

      return TRUE;
   }

   return FALSE;
}

static void routing_serial_wire_remove(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   routing_serial_unbind(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rr-serial-slot")));
}

static gboolean routing_serial_wire_menu(GdkEventButton *event, double x, double y) {
   guint slot = 0;

   if (!routing_serial_link_at(x, y, &slot)) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *wires = gtk_menu_item_new_with_label("Wires");
   GtkWidget *wire_submenu = gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(wires), wire_submenu);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), wires);
   GtkWidget *item = gtk_menu_item_new_with_label("Disconnect serial connection");
   gtk_widget_set_size_request(item, -1, 48);
   g_object_set_data(G_OBJECT(item), "rr-serial-slot", GUINT_TO_POINTER(slot));
   g_signal_connect(item, "activate", G_CALLBACK(routing_serial_wire_remove), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(wire_submenu), item);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

/* One vrig block owns CAT/GPS, PCM routing and its full-duplex virtual
 * card. Properties reconfigure the existing export rather than add a DSP
 * block or another Pulse source/sink. */
static void routing_vrig_audio_properties(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const unsigned slot=GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item),"slot"));
   if (slot>=RR_SERCOM_VRIG_MAX || !rr_vrig_present(slot)) return;
   GtkWidget *top=gtk_widget_get_toplevel(graph_canvas);
   GtkWidget *dialog=gtk_dialog_new_with_buttons("Virtual Rig Audio",
       GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL,
       "_Cancel",GTK_RESPONSE_CANCEL,"_Apply",GTK_RESPONSE_ACCEPT,NULL);
   GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   gtk_container_set_border_width(GTK_CONTAINER(area),12);
   gtk_box_set_spacing(GTK_BOX(area),8);
   gchar *info=g_strdup_printf("rrclient-vrig%u · 48 kHz · full duplex\n"
       "Application playback: rrclient-vrig%u-tx\n"
       "Application recording: rrclient-vrig%u-rx",slot,slot,slot);
   GtkWidget *desc=gtk_label_new(info);
   g_free(info);
   gtk_label_set_xalign(GTK_LABEL(desc),0.);
   gtk_box_pack_start(GTK_BOX(area),desc,FALSE,FALSE,0);
   GtkWidget *enabled=gtk_check_button_new_with_label("Export virtual sound device");
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enabled),rr_vrig_audio_enabled(slot));
   gtk_box_pack_start(GTK_BOX(area),enabled,FALSE,FALSE,0);
   GtkWidget *line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
   gtk_box_pack_start(GTK_BOX(line),gtk_label_new("Audio channels"),FALSE,FALSE,0);
   GtkWidget *channels=gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(channels),"1","Mono");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(channels),"2","Stereo (default)");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(channels),
       rr_vrig_audio_channels(slot)==1 ? "1" : "2");
   gtk_box_pack_start(GTK_BOX(line),channels,TRUE,TRUE,0);
   gtk_box_pack_start(GTK_BOX(area),line,FALSE,FALSE,0);
   GtkWidget *tip=gtk_label_new("Changes rebuild only this virtual device. "
       "Existing CAT, GPS, PCM connections and PTT permissions are retained.");
   gtk_label_set_line_wrap(GTK_LABEL(tip),TRUE);
   gtk_label_set_xalign(GTK_LABEL(tip),0.);
   gtk_box_pack_start(GTK_BOX(area),tip,FALSE,FALSE,0);
   gtk_widget_show_all(dialog);
   if (gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT) {
      const char *selected=gtk_combo_box_get_active_id(GTK_COMBO_BOX(channels));
      unsigned mode=selected && !strcmp(selected,"1") ? 1u : 2u;
      if (mode != rr_vrig_audio_channels(slot)) {
         rr_vrig_audio_channels_request_t request={.slot=slot,.channels=mode};
         rr_vrig_audio_set_channels(&request);
      }
      if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(enabled)) != rr_vrig_audio_enabled(slot)) {
         rr_vrig_audio_request_t request={.slot=slot,
            .enabled=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(enabled))};
         rr_vrig_audio_request(&request);
      }
      graph_canvas_update_size();
   }
   gtk_widget_destroy(dialog);
}
static void routing_vrig_export(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   rr_vrig_audio_request_t req = {.slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "slot")), .enabled = gtk_check_menu_item_get_active(item)};
   rr_vrig_audio_request(&req);
}
static void routing_vrig_rx_remove(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   rr_vrig_rx_route_t req = {.slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "slot")),
                             .connect = FALSE,
                             .tx = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "tx")) != 0};
   const char *source = g_object_get_data(G_OBJECT(item), "source");
   if (source) {
      g_strlcpy(req.source, source, sizeof(req.source));
      rr_vrig_rx_request(&req);
      routing_queue();
   }
}
static void routing_vrig_tx_remove(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   rr_vrig_tx_destination_t req = {.slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "slot"))};
   rr_vrig_tx_destination_request(&req);
}
static gboolean routing_serial_context_menu(GdkEventButton *event, double x, double y) {
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (!routing_block_on_page(n->id) || n->modem || x < n->x || x > n->x + ROUTING_SERIAL_W || y < n->y || y > n->y + ROUTING_SERIAL_H) {
         continue;
      }
      GtkWidget *menu = gtk_menu_new();
      routing_block_menu_items(menu, n->id);

      if (n->virtual) {
         GtkWidget *properties=gtk_menu_item_new_with_label("Virtual Audio Properties");
         g_object_set_data(G_OBJECT(properties),"slot",GUINT_TO_POINTER(n->slot));
         g_signal_connect(properties,"activate",G_CALLBACK(routing_vrig_audio_properties),NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu),properties);
         GtkWidget *export = gtk_check_menu_item_new_with_label("Export virtual sound device");
         char key[80];
         g_snprintf(key, sizeof(key), "audio.vrig.%u.export", n->slot);
         char *saved = rrclient_database_setting_get(key);
         gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(export), saved ? !strcmp(saved, "true") : rr_vrig_audio_enabled(n->slot));
         g_free(saved);
         g_object_set_data(G_OBJECT(export), "slot", GUINT_TO_POINTER(n->slot));
         g_signal_connect(export, "toggled", G_CALLBACK(routing_vrig_export), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), export);
         rr_vrig_tx_destination_t target;
         if (rr_vrig_tx_destination(n->slot, &target)) {
            GtkWidget *disconnect = gtk_menu_item_new_with_label("Disconnect PCM TX output");
            g_object_set_data(G_OBJECT(disconnect), "slot", GUINT_TO_POINTER(n->slot));
            g_signal_connect(disconnect, "activate", G_CALLBACK(routing_vrig_tx_remove), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), disconnect);
         }
         char sources[RR_VRIG_PCM_INPUT_MAX][64];
         for (unsigned direction = 0; direction < 2; direction++) {
            size_t count =
               direction ? rr_vrig_tx_sources(n->slot, sources, G_N_ELEMENTS(sources)) : rr_vrig_rx_sources(n->slot, sources, G_N_ELEMENTS(sources));
            for (size_t j = 0; j < count; j++) {
               char *label = g_strdup_printf("Disconnect PCM %s: %s", direction ? "TX" : "RX", sources[j]);
               GtkWidget *item = gtk_menu_item_new_with_label(label);
               g_free(label);
               g_object_set_data(G_OBJECT(item), "slot", GUINT_TO_POINTER(n->slot));
               g_object_set_data(G_OBJECT(item), "tx", GUINT_TO_POINTER(direction));
               g_object_set_data_full(G_OBJECT(item), "source", g_strdup(sources[j]), g_free);
               g_signal_connect(item, "activate", G_CALLBACK(routing_vrig_rx_remove), NULL);
               gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
            }
         }
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      }
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      routing_context_append_actions(menu, n->id);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

      return TRUE;
   }

   return FALSE;
}

static gboolean routing_modem_context_menu(GdkEventButton *event, double x, double y) {
   if (!graph_snapshot || !routing_modems_visible) {
      return FALSE;
   }

   for (gint i = (gint)graph_snapshot->node_count - 1; i >= 0; i--) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      if (graph_missing_since[i] || !g_str_has_prefix(n->id, "modem")) {
         continue;
      }
      double nx = routing_node_x(n), ny = routing_node_y(n);

      if (x < nx || x > nx + RR_GTK_GRAPH_NODE_W || y < ny || y > ny + RR_GTK_GRAPH_NODE_H) {
         continue;
      }
      unsigned slot = 0;

      if (sscanf(n->id, "modem%u.", &slot) != 1) {
         continue;
      }
      GtkWidget *menu = gtk_menu_new();

      if (routing_modem_tx_enabled[slot] && (!strcmp(routing_modem_engine[slot], "psk") || !strcmp(routing_modem_engine[slot], "olivia"))) {
         GtkWidget *send = gtk_menu_item_new_with_label("Send Modem Text");
         gtk_widget_set_size_request(send, -1, 44);
         g_object_set_data(G_OBJECT(send), "modem-slot", GUINT_TO_POINTER(slot));
         g_signal_connect(send, "activate", G_CALLBACK(routing_modem_send_text), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), send);
      }
      GtkWidget *properties = gtk_menu_item_new_with_label("Properties");
      g_object_set_data(G_OBJECT(properties), "modem-slot", GUINT_TO_POINTER(slot));
      g_signal_connect(properties, "activate", G_CALLBACK(routing_modem_properties), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties);
      routing_block_menu_items(menu, n->id);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      const char *titles[] = {"Disconnect modem RX/TX/PTT routes"};

      for (unsigned j = 0; j < 1; j++) {
         GtkWidget *item = gtk_menu_item_new_with_label(titles[j]);
         g_object_set_data(G_OBJECT(item), "modem-slot", GUINT_TO_POINTER(slot));
         g_object_set_data(G_OBJECT(item), "modem-action", GUINT_TO_POINTER(j + 1));
         g_signal_connect(item, "activate", G_CALLBACK(routing_modem_menu_action), NULL);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
      }

      routing_context_append_actions(menu, n->id);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

      return TRUE;
   }

   return FALSE;
}

static void routing_graph_snapshot_event(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length != sizeof(rr_audio_graph_snapshot_t)) {
      return;
   }
   const rr_audio_graph_snapshot_t *incoming = message->payload;

   if (incoming->node_count > RR_AUDIO_GRAPH_MAX_NODES || incoming->link_count > RR_AUDIO_GRAPH_MAX_LINKS) {
      return;
   }

   const gint64 now = g_get_monotonic_time();
   /* Restore the user's last known patch before the first runtime result.
    * Runtime state always overrides it, but missing blocks stay as inactive
    * edit targets until the user explicitly removes their saved blueprint. */
   if (!graph_snapshot) {
      graph_snapshot = routing_blueprint_restore();
      if (graph_snapshot)
         for (guint i = 0; i < graph_snapshot->node_count; i++)
            graph_missing_since[i] = now;
   }

   rr_audio_graph_snapshot_t *merged = g_new0(rr_audio_graph_snapshot_t, 1);
   gint64 missing[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint incoming_to_display[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint old_to_display[RR_AUDIO_GRAPH_MAX_NODES];
   gboolean matched[RR_AUDIO_GRAPH_MAX_NODES] = {FALSE};
   gboolean topology_changed = FALSE;
   const gboolean force_prune = graph_force_prune;
   graph_force_prune = FALSE;
   for (guint i = 0; i < G_N_ELEMENTS(old_to_display); i++)
      old_to_display[i] = G_MAXUINT;

   /* First reserve capacity for ALL authoritative live nodes, keeping
    * their old view order and stable block positions when possible. */
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *old = &graph_snapshot->nodes[i];
         for (guint j = 0; j < incoming->node_count; j++) {
            if (matched[j] || !routing_same_snapshot_node(old, &incoming->nodes[j]))
               continue;
            guint k = merged->node_count++;
            merged->nodes[k] = incoming->nodes[j];
            incoming_to_display[j] = k;
            old_to_display[i] = k;
            matched[j] = TRUE;
            if (strcmp(old->id, incoming->nodes[j].id)) {
               /* A previously disconnected room got a new client-rx-N ID.
                * Transfer its saved view position/page, never its worker
                * state or a stale runtime route. */
               routing_position_t *prior = routing_position(old->id);
               if (prior) {
                  routing_position_t *next = routing_position(incoming->nodes[j].id);
                  if (next) {
                     *next = *prior;
                     routing_position_save(incoming->nodes[j].id, next);
                  }
               }
               routing_block_assign_page(incoming->nodes[j].id, routing_block_page(old->id));
            }
            break;
         }
      }
   }
   for (guint j = 0; j < incoming->node_count; j++) {
      if (matched[j]) continue;
      guint k = merged->node_count++;
      merged->nodes[k] = incoming->nodes[j];
      incoming_to_display[j] = k;
      topology_changed = TRUE;
      if (graph_snapshot) {
         if (!graph_pending_connected)
            graph_pending_connected = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
         char visual[64];
         g_hash_table_add(graph_pending_connected, g_strdup(routing_visual_id(incoming->nodes[j].id, visual)));
      }
   }
   /* Missing workers remain *view-only*. No ghost stream is ever added to
    * the audio engine. The oldest dormant views yield capacity to live
    * nodes, but a 15-second timeout no longer destroys saved wiring. */
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         if (old_to_display[i] != G_MAXUINT)
            continue;
         if (force_prune || merged->node_count >= RR_AUDIO_GRAPH_MAX_NODES) {
            topology_changed = TRUE;
            continue;
         }
         guint k = merged->node_count++;
         merged->nodes[k] = graph_snapshot->nodes[i];
         merged->nodes[k].health = RR_AG_STOPPED;
         missing[k] = graph_missing_since[i] ? graph_missing_since[i] : now;
         old_to_display[i] = k;
         if (!graph_missing_since[i])
            topology_changed = TRUE;
      }
   }
   /* Runtime links take priority. Only retain earlier links while a
    * connected endpoint is offline; these are visual intended wires,
    * not PCM streams, and are rendered dashed/inactive by RustyUI. */
   for (guint i = 0; i < incoming->link_count && merged->link_count < RR_AUDIO_GRAPH_MAX_LINKS; i++) {
      rr_ag_view_link_t link = incoming->links[i];
      if (link.src >= incoming->node_count || link.dst >= incoming->node_count)
         continue;
      link.src = incoming_to_display[link.src];
      link.dst = incoming_to_display[link.dst];
      merged->links[merged->link_count++] = link;
   }
   for (guint i = 0; graph_snapshot && i < graph_snapshot->link_count && merged->link_count < RR_AUDIO_GRAPH_MAX_LINKS; i++) {
      rr_ag_view_link_t link = graph_snapshot->links[i];
      if (link.src >= graph_snapshot->node_count || link.dst >= graph_snapshot->node_count ||
          old_to_display[link.src] == G_MAXUINT || old_to_display[link.dst] == G_MAXUINT)
         continue;
      link.src = old_to_display[link.src];
      link.dst = old_to_display[link.dst];
      if (!missing[link.src] && !missing[link.dst])
         continue;
      gboolean exists = FALSE;
      for (guint j = 0; j < merged->link_count; j++) {
         const rr_ag_view_link_t *e = &merged->links[j];
         if (e->src == link.src && e->dst == link.dst && e->kind == link.kind &&
             e->src_channels == link.src_channels && e->dst_channels == link.dst_channels &&
             e->control_pin == link.control_pin) {
            exists = TRUE;
            break;
         }
      }
      if (!exists)
         merged->links[merged->link_count++] = link;
   }

   /* Explicit graph edits survive reconnection independently of worker state. */
   routing_intents_merge(merged, incoming);
   if (topology_changed) {
      graph_node_drag = -1;

      if (graph_drag_channel >= 0) {
         graph_drag_source = graph_drag_channel = -1;
         graph_drag_mixer = graph_drag_moved = FALSE;
      }
      gain_drag_source = gain_drag_channel = -1;
      gain_drag_port = FALSE;
   }
   g_free(graph_snapshot);
   graph_snapshot = merged;
   memcpy(graph_missing_since, missing, sizeof(missing));
   routing_blueprint_save(graph_snapshot);
   routing_intents_activate(graph_snapshot);
   routing_compact_sync();
   if (force_prune) {
      /* A selection or focus referring to a deleted node must not leave
       * a detached handle, but positions for surviving nodes are retained. */
      if (graph_selection) {
         GHashTableIter it;
         gpointer key;
         g_hash_table_iter_init(&it, graph_selection);
         while (g_hash_table_iter_next(&it, &key, NULL)) {
            gboolean found = FALSE;
            for (guint i = 0; i < graph_snapshot->node_count; i++) {
               if (!strcmp((const char *)key, graph_snapshot->nodes[i].id)) {
                  found = TRUE;
                  break;
               }
            }
            if (!found) {
               g_hash_table_iter_remove(&it);
            }
         }
      }
      if (graph_pending_connected) {
         g_hash_table_remove_all(graph_pending_connected);
      }
   }

   /* A periodic topology refresh must never steal a node from the pointer while the user is dragging it. Reflow after drag release instead. */
   if (graph_node_drag < 0 && topology_changed && routing_auto_placement_enabled)
      routing_layout_auto(FALSE);
   graph_canvas_update_size();
   graph_profile_update_buttons();
}

/* The isolated fwdsp worker remains the only executor. GStreamer is used in rrclient's GTK editor for graph composition and property inspection. */
static const char *pipeline_for_node(const char *id) {
   if (!g_strcmp0(id, "sink.client.dsp0")) {
      return "sink.client.mix";
   }

   if (!g_strcmp0(id, "src.client.dsp0")) {
      return "src.client.dsp0";
   }

   return NULL;
}

static const char *node_for_pipeline(const char *id) {
   if (!g_strcmp0(id, "sink.client.mix")) {
      return "sink.client.dsp0";
   }

   if (!g_strcmp0(id, "src.client.dsp0")) {
      return "src.client.dsp0";
   }

   return NULL;
}

static void routing_focus_node(const char *id) {
   if (!id || !audio_tabs) {
      return;
   }
   g_free(graph_focus_id);
   graph_focus_id = g_strdup(id);
   gtk_notebook_set_current_page(GTK_NOTEBOOK(audio_tabs), 0);
   graph_canvas_update_size();
}

static void pipeline_element_focused(const gchar *pipeline, gpointer user) {
   (void)user;
   const char *node = node_for_pipeline(pipeline);

   if (node) {
      routing_focus_node(node);
   }
}

static gboolean pipeline_apply(const gchar *json, gpointer user) {
   (void)user;
   GtkWidget *parent = audio_tabs ? gtk_widget_get_toplevel(audio_tabs) : NULL;
   gchar *error = NULL;
   gboolean ok = gtk_pipeline_editor_apply_output(parent, json, &error);

   if (!ok) {
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                 GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", error ? error : "Cannot apply GStreamer pipeline changes.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   }

   if (ok) {
      routing_effect_refresh();
   }
   g_free(error);

   return ok;
}

static gchar *pipeline_config_json(void) {
   dict *document = dict_new();

   if (!document) {
      return NULL;
   }
   const char *key;
   char *value;
   guint count = 0;
   int rank = 0;
   gboolean ok = TRUE;
   while ((rank = dict_enumerate(cfg, rank, &key, &value)) >= 0) {
      if (!g_str_has_prefix(key, "pipeline:")) {
         continue;
      }

      if (count >= 512) {
         ok = FALSE;
         break;
      }
      gchar *id_key = g_strdup_printf("pipelines.%u.id", count);
      gchar *launch_key = g_strdup_printf("pipelines.%u.launch", count);
      ok = !dict_add(document, id_key, key + 9) && !dict_add(document, launch_key, value ? value : "");
      g_free(id_key);
      g_free(launch_key);

      if (!ok) {
         break;
      }
      count++;
   }

   if (ok) {
      ok = !dict_add_uint(document, "pipelines.count", count);
   }
   gchar *json = ok ? dict2json(document) : NULL;
   dict_free(document);

   return json;
}

static void routing_focus_pipeline(const char *id) {
   const char *pipeline = pipeline_for_node(id);

   if (!pipeline || !audio_tabs) {
      return;
   }
#ifdef RR_HAVE_GSTREAMER

   if (pipeline_editor_widget) {
      rr_pipeline_editor_select(pipeline_editor_widget, pipeline);
   }
#endif
   gtk_notebook_set_current_page(GTK_NOTEBOOK(audio_tabs), 1);
}

static GtkWidget *pipeline_page_new(void) {
#ifndef RR_HAVE_GSTREAMER

   return gtk_label_new("Pipelines require a GStreamer-enabled GTK build.");
#else
   gchar *json = pipeline_config_json();
   GError *error = NULL;
   GtkWidget *editor = json ? rr_pipeline_editor_new(json, pipeline_apply, NULL, pipeline_element_focused, NULL, &error) : NULL;
   g_free(json);

   if (!editor) {
      g_warning("Cannot initialize integrated GStreamer editor: %s", error ? error->message : "out of memory");
      GtkWidget *label = gtk_label_new(error ? error->message : "Unable to initialize the integrated pipeline editor");
      g_clear_error(&error);

      return label;
   }
   pipeline_editor_widget = editor;
   gtk_widget_set_hexpand(editor, TRUE);
   gtk_widget_set_vexpand(editor, TRUE);
   g_object_set_data(G_OBJECT(editor), "rr-scale-exempt", GINT_TO_POINTER(1));

   return editor;
#endif
}

static void routing_lv2_disconnect(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   guint slot = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "lv2-slot"));
   guint encoded = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "lv2-port"));
   rr_audio_effect_request_t req = {.action = encoded >= 2 ? 'O' : 'R', .slot = slot, .channel = encoded % 2, .output = 'M'};
   audio_request_effect_block(&req);
   routing_queue();
}

static gboolean routing_lv2_context_menu(GdkEventButton *event, double gx, double gy) {
   if (!graph_snapshot || !routing_effects_visible) {
      return FALSE;
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

      if (!g_str_has_prefix(node->id, "proc.lv2.") || !routing_pcm_node_visible(node)) {
         continue;
      }
      double x = routing_node_x(node), y = routing_node_y(node);

      if (gx < x || gx > x + RR_GTK_GRAPH_NODE_W || gy < y || gy > y + RR_GTK_GRAPH_NODE_H) {
         continue;
      }
      unsigned slot = 0;

      if (sscanf(node->id, "proc.lv2.%u", &slot) != 1 || slot < 1 || slot > RR_AUDIO_EFFECT_MAX) {
         return FALSE;
      }
      GtkWidget *menu = gtk_menu_new();
      routing_block_menu_items(menu, node->id);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

      for (guint ch = 0; ch < (node->channels == 2 ? 2u : 1u); ch++) {
         for (guint direction = 0; direction < 2; direction++) {
            gchar *label = g_strdup_printf("Disconnect %s %s", direction ? "output" : "input", node->channels == 2 ? (ch ? "R" : "L") : "MONO");
            GtkWidget *disconnect = gtk_menu_item_new_with_label(label);
            g_free(label);
            g_object_set_data(G_OBJECT(disconnect), "lv2-slot", GUINT_TO_POINTER(slot));
            g_object_set_data(G_OBJECT(disconnect), "lv2-port", GUINT_TO_POINTER(direction * 2 + ch));
            g_signal_connect(disconnect, "activate", G_CALLBACK(routing_lv2_disconnect), NULL);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), disconnect);
         }
      }

      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
      routing_context_append_actions(menu, node->id);
      g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
      gtk_widget_show_all(menu);
      gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

      return TRUE;
   }

   return FALSE;
}

#ifdef RR_HAVE_GSTREAMER
/* Inspect the installed LV2 factory's real audio pad templates in GTK, where GStreamer is linked. The core only receives the channel count. */
static guint routing_lv2_audio_channels(const char *name) {
   GstElementFactory *factory = gst_element_factory_find(name);

   if (!factory) {
      return 1;
   }
   GstCaps *mono = gst_caps_from_string("audio/x-raw,channels=(int)1");
   GstCaps *stereo = gst_caps_from_string("audio/x-raw,channels=(int)2");
   gboolean in_mono = FALSE, out_mono = FALSE, in_stereo = FALSE, out_stereo = FALSE;

   for (const GList *it = gst_element_factory_get_static_pad_templates(factory); it; it = it->next) {
      const GstStaticPadTemplate *pt = it->data;
      GstCaps *caps = gst_static_pad_template_get_caps((GstStaticPadTemplate *)pt);

      if (!caps) {
         continue;
      }

      if (pt->direction == GST_PAD_SINK) {
         in_mono |= gst_caps_can_intersect(caps, mono);
         in_stereo |= gst_caps_can_intersect(caps, stereo);
      } else if (pt->direction == GST_PAD_SRC) {
         out_mono |= gst_caps_can_intersect(caps, mono);
         out_stereo |= gst_caps_can_intersect(caps, stereo);
      }
      gst_caps_unref(caps);
   }

   gboolean stereo_only = in_stereo && out_stereo && (!in_mono || !out_mono);
   gst_caps_unref(mono);
   gst_caps_unref(stereo);
   gst_object_unref(factory);

   return stereo_only ? 2 : 1;
}

enum { LV2_NAME, LV2_DESC, LV2_LONG, LV2_CLASS, LV2_N };
typedef struct {
   GtkWidget *search, *details, *dialog;
   GtkTreeView *view;
   GtkTreeModelFilter *filter;
} lv2_picker_t;
static gboolean lv2_visible(GtkTreeModel *m, GtkTreeIter *it, gpointer data) {
   const char *query = gtk_entry_get_text(GTK_ENTRY(((lv2_picker_t *)data)->search));

   if (!*query) {
      return TRUE;
   }
   gchar *name = NULL, *desc = NULL, *longname = NULL, *klass = NULL;
   gtk_tree_model_get(m, it, LV2_NAME, &name, LV2_DESC, &desc, LV2_LONG, &longname, LV2_CLASS, &klass, -1);
   gchar *q = g_utf8_casefold(query, -1);
   gchar *n = g_utf8_casefold(name ? name : "", -1), *d = g_utf8_casefold(desc ? desc : "", -1);
   gchar *l = g_utf8_casefold(longname ? longname : "", -1), *k = g_utf8_casefold(klass ? klass : "", -1);
   gboolean match = strstr(n, q) || strstr(d, q) || strstr(l, q) || strstr(k, q);
   g_free(q);
   g_free(n);
   g_free(d);
   g_free(l);
   g_free(k);
   g_free(name);
   g_free(desc);
   g_free(longname);
   g_free(klass);

   return match;
}

static void lv2_selected(GtkTreeSelection *sel, gpointer data) {
   lv2_picker_t *p = data;
   GtkTreeModel *m;
   GtkTreeIter it;

   if (!gtk_tree_selection_get_selected(sel, &m, &it)) {
      gtk_label_set_text(GTK_LABEL(p->details), "No matching plugins");
      gtk_dialog_set_response_sensitive(GTK_DIALOG(p->dialog), GTK_RESPONSE_ACCEPT, FALSE);

      return;
   }
   gchar *name = NULL, *desc = NULL, *longname = NULL, *klass = NULL;
   gtk_tree_model_get(m, &it, LV2_NAME, &name, LV2_DESC, &desc, LV2_LONG, &longname, LV2_CLASS, &klass, -1);
   guint channels = routing_lv2_audio_channels(name ? name : "");
   gchar *markup = g_markup_printf_escaped("<b>%s</b>\n%s\n\n<b>Factory:</b> %s\n<b>Type:</b> %s\n<b>Audio ports:</b> %s",
                                           longname && *longname ? longname
                                           : name                ? name
                                                                 : "",
                                           desc && *desc ? desc : "No description available", name ? name : "", klass && *klass ? klass : "LV2",
                                           channels == 2 ? "Stereo (L/R input and output)" : "Mono (single input and output)");
   gtk_label_set_markup(GTK_LABEL(p->details), markup);
   gtk_dialog_set_response_sensitive(GTK_DIALOG(p->dialog), GTK_RESPONSE_ACCEPT, TRUE);
   g_free(markup);
   g_free(name);
   g_free(desc);
   g_free(longname);
   g_free(klass);
}

static void lv2_search(GtkEditable *entry, gpointer data) {
   (void)entry;
   lv2_picker_t *p = data;
   gtk_tree_model_filter_refilter(p->filter);
   GtkTreeIter it;
   GtkTreeModel *m = GTK_TREE_MODEL(p->filter);
   GtkTreeSelection *sel = gtk_tree_view_get_selection(p->view);

   if (gtk_tree_model_get_iter_first(m, &it)) {
      gtk_tree_selection_select_iter(sel, &it);
   } else {
      gtk_tree_selection_unselect_all(sel);
   }
}

static void lv2_activate(GtkTreeView *v, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
   (void)v;
   (void)path;
   (void)col;
   gtk_dialog_response(GTK_DIALOG(((lv2_picker_t *)data)->dialog), GTK_RESPONSE_ACCEPT);
}

#endif

/* Async processor creation: position the first new node after core ack. */
static gboolean routing_effect_place_pending;
static double routing_effect_place_x, routing_effect_place_y;
static gint64 routing_effect_place_until_us;
static void routing_add_effect(GtkButton *button, gpointer unused) {
   (void)unused;
#ifdef RR_HAVE_GSTREAMER

   if (!gst_is_initialized()) {
      gst_init(NULL, NULL);
   }
   GtkWidget *parent = gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Add LV2 Audio Block", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Add Effect", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);
   lv2_picker_t picker = {.dialog = dialog};
   picker.search = gtk_search_entry_new();
   gtk_entry_set_placeholder_text(GTK_ENTRY(picker.search), "Search LV2 plugins");
   gtk_grid_attach(GTK_GRID(grid), picker.search, 0, 0, 2, 1);
   GtkListStore *store = gtk_list_store_new(LV2_N, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
   GList *features = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
   guint found = 0;

   for (GList *it = features; it; it = it->next) {
      GstElementFactory *factory = it->data;

      if (g_strcmp0(gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(factory)), "lv2")) {
         continue;
      }
      GtkTreeIter row;
      gtk_list_store_append(store, &row);
      gtk_list_store_set(store, &row, LV2_NAME, gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), LV2_DESC,
                         gst_element_factory_get_description(factory), LV2_LONG, gst_element_factory_get_longname(factory), LV2_CLASS,
                         gst_element_factory_get_klass(factory), -1);
      found++;
   }

   gst_plugin_feature_list_free(features);
   GtkTreeModel *sorted = gtk_tree_model_sort_new_with_model(GTK_TREE_MODEL(store));
   gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(sorted), LV2_NAME, GTK_SORT_ASCENDING);
   picker.filter = GTK_TREE_MODEL_FILTER(gtk_tree_model_filter_new(sorted, NULL));
   gtk_tree_model_filter_set_visible_func(picker.filter, lv2_visible, &picker, NULL);
   picker.view = GTK_TREE_VIEW(gtk_tree_view_new_with_model(GTK_TREE_MODEL(picker.filter)));
   gtk_tree_view_set_headers_visible(picker.view, FALSE);
   GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
   g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
   gtk_tree_view_insert_column_with_attributes(picker.view, -1, "Plugin", renderer, "text", LV2_NAME, NULL);
   GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroll, 490, 200);
   gtk_container_add(GTK_CONTAINER(scroll), GTK_WIDGET(picker.view));
   gtk_grid_attach(GTK_GRID(grid), scroll, 0, 1, 2, 1);
   GtkTreeSelection *selection = gtk_tree_view_get_selection(picker.view);
   g_signal_connect(selection, "changed", G_CALLBACK(lv2_selected), &picker);
   g_signal_connect(picker.search, "changed", G_CALLBACK(lv2_search), &picker);
   g_signal_connect(picker.view, "row-activated", G_CALLBACK(lv2_activate), &picker);
   picker.details = gtk_label_new(NULL);
   gtk_label_set_xalign(GTK_LABEL(picker.details), 0.);
   gtk_label_set_yalign(GTK_LABEL(picker.details), 0.);
   gtk_label_set_line_wrap(GTK_LABEL(picker.details), TRUE);
   gtk_label_set_line_wrap_mode(GTK_LABEL(picker.details), PANGO_WRAP_WORD_CHAR);
   gtk_label_set_max_width_chars(GTK_LABEL(picker.details), 60);
   GtkWidget *frame = gtk_frame_new("Selected plugin");
   gtk_container_add(GTK_CONTAINER(frame), picker.details);
   gtk_grid_attach(GTK_GRID(grid), frame, 0, 2, 2, 1);
   GtkWidget *source_box = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(source_box), "", "Unconnected — wire input in Routing");
   gtk_combo_box_set_active(GTK_COMBO_BOX(source_box), 0);

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

         if (node->type != RR_AG_SOURCE || node->read_only || (node->rate_hz && node->rate_hz != 16000) || !strcmp(node->id, "recording.playback")) {
            continue;
         }
         gchar *label = node->rig[0] ? g_strdup_printf("%.58s (%s)", node->rig, node->id) : g_strdup(node->id);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(source_box), node->id, label);
         g_free(label);
      }
   }
   GtkWidget *source_label = gtk_label_new("RX source");
   gtk_widget_set_halign(source_label, GTK_ALIGN_END);
   gtk_grid_attach(GTK_GRID(grid), source_label, 0, 3, 1, 1);
   gtk_widget_set_hexpand(source_box, TRUE);
   gtk_grid_attach(GTK_GRID(grid), source_box, 1, 3, 1, 1);
   GtkWidget *hint = gtk_label_new("Independent fwdsp subprocess, 16 kHz mono. Leave unconnected to patch input later.");
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_label_set_max_width_chars(GTK_LABEL(hint), 60);
   gtk_grid_attach(GTK_GRID(grid), hint, 0, 4, 2, 1);
   gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, found != 0);
   gtk_widget_show_all(dialog);
   lv2_search(GTK_EDITABLE(picker.search), &picker);
   gtk_widget_grab_focus(picker.search);

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      GtkTreeModel *model = NULL;
      GtkTreeIter chosen;
      gchar *factory = NULL;

      if (gtk_tree_selection_get_selected(selection, &model, &chosen)) {
         gtk_tree_model_get(model, &chosen, LV2_NAME, &factory, -1);
      }
      const char *source = gtk_combo_box_get_active_id(GTK_COMBO_BOX(source_box));

      if (factory && source) {
         rr_audio_effect_request_t req = {.action = 'A'};
         req.channels = routing_lv2_audio_channels(factory);
         g_strlcpy(req.factory, factory, sizeof(req.factory));
         g_strlcpy(req.source, source, sizeof(req.source));
         routing_creation_point(&routing_effect_place_x, &routing_effect_place_y);
         routing_effect_place_pending = TRUE;
         routing_effect_place_until_us = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
         audio_request_effect_block(&req);
      }
      g_free(factory);
   }
   g_object_unref(picker.filter);
   g_object_unref(sorted);
   g_object_unref(store);
   gtk_widget_destroy(dialog);
#else
   GtkWidget *parent = gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE, "LV2 effects require a build with GStreamer support.");
   gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
#endif
}

/* Small reusable parameter widgets use the same core event path as the graph's own trims. The shared floating-panel manager provides docking, roll-up and saved
 * geometry. Stable IDs identify the target, not its row. */
typedef struct routing_compact_control {
   char id[64], uuid[40];
   char label[32], kind[16], unit[16];
   char choices[1024];   /* Numeric display labels or enum string options. */
   char enum_value[256]; /* Literal backend value for string enum controls. */
   char effect_worker[64], effect_element[96], effect_property[96];
   double effect_value, effect_default, hint_min, hint_max, hint_step;
   double x, y;
   double minimum, maximum, step;
   gboolean has_minimum, has_maximum, has_step, has_unit, has_label;
   gboolean moving, wiring;
   double start_x, start_y, pointer_x, pointer_y;
   gboolean position_dirty, hidden;
   guint save_source;
   uint32_t page;
   unsigned channel;
   gboolean port;
   gboolean updating, knob_dragging;
   double knob_y, knob_initial;
   RRFloatPanel *panel;
   GtkWidget *value, *knob, *selector, *label_widget, *move_handle;
} routing_compact_control_t;
typedef struct {
   char worker[64], element[96], property[96];
   double low, high, step, initial;
   gboolean string_property;
   char initial_string[256];
} routing_effect_port_t;
static gboolean routing_effect_pin_at(double x, double y, routing_effect_port_t *out);
static gboolean routing_effect_parameter_location(const char *worker, const char *element, const char *property, double *x, double *y);
static void routing_compact_set_effect(routing_compact_control_t *control, const routing_effect_port_t *port);
static GPtrArray *routing_compact_controls;
static gboolean routing_control_drag_wire;
static void routing_compact_sync(void);
static double routing_compact_current(const routing_compact_control_t *control);
static void routing_compact_apply_hints(routing_compact_control_t *control) {
   /* Explicit overrides are retained; absent values use metadata supplied by the active binding. Mixer gain ports currently publish dB/-60/+12/1. Future LV2
    * bindings can replace this hint provider without changing UI. */
   if (!control->has_minimum) {
      control->minimum = !strcmp(control->kind, "speech") ? 0. : control->effect_worker[0] ? control->hint_min : !control->id[0] ? 0. : GRAPH_GAIN_MIN;
   }

   if (!control->has_maximum) {
      control->maximum = !strcmp(control->kind, "speech") ? 1.
                         : control->effect_worker[0]      ? control->hint_max
                         : !control->id[0]                ? (!strcmp(control->kind, "selector") ? 7. : 100.)
                                                          : GRAPH_GAIN_MAX;
   }

   if (!control->has_step) {
      control->step = !strcmp(control->kind, "speech") ? .05 : control->effect_worker[0] ? control->hint_step : 1.;
   }

   if (!control->has_unit) {
      g_strlcpy(control->unit, control->effect_worker[0] || !control->id[0] ? "" : "dB", sizeof(control->unit));
   }

   if (!control->has_label) {
      if (control->effect_worker[0]) {
         g_strlcpy(control->label, control->effect_property, sizeof(control->label));
      } else if (!control->id[0]) {
         g_strlcpy(control->label, "Value", sizeof(control->label));
      } else {
         g_snprintf(control->label, sizeof(control->label), "%s %c gain", control->port ? "Output" : "Input", control->channel ? 'R' : 'L');
      }
   }

   if (!isfinite(control->minimum) || !isfinite(control->maximum) || control->maximum <= control->minimum) {
      control->minimum = GRAPH_GAIN_MIN;
      control->maximum = GRAPH_GAIN_MAX;
   }

   if (!isfinite(control->step) || control->step <= 0) {
      control->step = 1.;
   }
}

/* Keep the selector's textual options independent of the bound numeric
 * parameter. IDs are the actual numeric values; labels are presentation.
 * A blank list generates integer options from minimum to maximum. */
static void routing_compact_selector_sync(routing_compact_control_t *control) {
   if (!control->selector || !control->value) {
      return;
   }
   if (!strcmp(control->kind, "enum")) {
      gboolean old = control->updating;
      control->updating = TRUE;
      GtkComboBoxText *combo = GTK_COMBO_BOX_TEXT(control->selector);
      gtk_combo_box_text_remove_all(combo);
      gchar **names = g_strsplit(control->choices, ",", 128);
      for (guint i = 0; names[i]; i++) {
         g_strstrip(names[i]);
         if (*names[i] && strlen(names[i]) < sizeof(control->enum_value)) {
            gtk_combo_box_text_append(combo, names[i], names[i]);
         }
      }
      g_strfreev(names);
      if (!control->enum_value[0] || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), control->enum_value)) {
         gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
         const char *first = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
         if (first) {
            g_strlcpy(control->enum_value, first, sizeof(control->enum_value));
         }
      }
      control->updating = old;
      return;
   }
   GtkComboBoxText *combo = GTK_COMBO_BOX_TEXT(control->selector);
   if (!strcmp(control->kind, "speech")) {
      gboolean old = control->updating;
      control->updating = TRUE;
      gtk_combo_box_text_remove_all(combo);
      const char *ids[] = {"0", "0.2", "0.5", "0.65", "0.85"};
      const char *names[] = {"Not Speech", "Maybe Speech", "Probably Speech", "Speech", "Definitely Speech"};
      unsigned closest = 0;
      double error = G_MAXDOUBLE;
      double current = gtk_range_get_value(GTK_RANGE(control->value));
      for (unsigned i = 0; i < G_N_ELEMENTS(ids); i++) {
         gtk_combo_box_text_append(combo, ids[i], names[i]);
         double distance = fabs(current - g_ascii_strtod(ids[i], NULL));
         if (distance < error) {
            error = distance;
            closest = i;
         }
      }
      gtk_combo_box_set_active(GTK_COMBO_BOX(combo), closest);
      control->updating = old;
      return;
   }
   gboolean was_updating = control->updating;
   control->updating = TRUE;
   gtk_combo_box_text_remove_all(combo);
   double value = gtk_range_get_value(GTK_RANGE(control->value));
   double step = MAX(1., round(control->step));
   double first = ceil(control->minimum);
   if (control->choices[0]) {
      gchar **names = g_strsplit(control->choices, ",", 128);
      for (guint i = 0; names[i]; i++) {
         g_strstrip(names[i]);
         if (!*names[i]) {
            continue;
         }
         double choice = first + i * step;
         if (choice > control->maximum) {
            break;
         }
         gchar *id = g_strdup_printf("%.0f", choice);
         gtk_combo_box_text_append(combo, id, names[i]);
         g_free(id);
      }
      g_strfreev(names);
   } else {
      for (guint i = 0; i < 256; i++) {
         double choice = first + i * step;
         if (choice > control->maximum) {
            break;
         }
         gchar *id = g_strdup_printf("%.0f", choice);
         gtk_combo_box_text_append(combo, id, id);
         g_free(id);
      }
   }
   char id[48];
   g_snprintf(id, sizeof(id), "%.0f", round(value));
   if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), id)) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
   }
   control->updating = was_updating;
}

/* Every numeric widget has a stable source identity, independent of its
 * optional legacy gain/effect binding. The core owns oscillator fanout. */
static void routing_compact_numeric_publish(const routing_compact_control_t *control, char action) {
   if (!strcmp(control->kind, "enum")) {
      return;
   }
   rr_audio_osc_control_request_t req = {.action = action, .value = control->effect_value};
   g_snprintf(req.source, sizeof(req.source), "control.%s", control->uuid);
   audio_request_oscillator_control(&req);
}
static void routing_compact_schedule_save(routing_compact_control_t *control);
static void routing_compact_selector_changed(GtkComboBox *combo, gpointer data) {
   routing_compact_control_t *control = data;
   if (control->updating) {
      return;
   }
   const gchar *id = gtk_combo_box_get_active_id(combo);
   if (!id) {
      return;
   }
   if (!strcmp(control->kind, "enum")) {
      if (strlen(id) >= sizeof(control->enum_value) || !strcmp(id, control->enum_value)) {
         return;
      }
      g_strlcpy(control->enum_value, id, sizeof(control->enum_value));
      routing_compact_schedule_save(control);
      if (control->effect_worker[0]) {
         audio_request_effect_string(control->effect_worker, control->effect_element, control->effect_property, control->enum_value);
      }
      graph_canvas_update_size();
      return;
   }
   gchar *end = NULL;
   double value = g_ascii_strtod(id, &end);
   if (end == id || *end || !isfinite(value)) {
      return;
   }
   gtk_range_set_value(GTK_RANGE(control->value), value);
}

static void routing_compact_apply_widget(routing_compact_control_t *control) {
   if (!control->value) {
      return;
   }
   control->updating = TRUE;
   gtk_range_set_range(GTK_RANGE(control->value), control->minimum, control->maximum);
   gtk_range_set_increments(GTK_RANGE(control->value), control->step, control->step * 5.);
   gtk_range_set_value(GTK_RANGE(control->value), CLAMP(routing_compact_current(control), control->minimum, control->maximum));
   gtk_scale_set_digits(GTK_SCALE(control->value), control->step < .01 ? 3 : control->step < 1. ? 2 : 0);

   if (control->selector) {
      routing_compact_selector_sync(control);
   }

   if (control->panel) {
      rr_floating_panel_set_title(control->panel, control->label);
   }

   if (control->label_widget) {
      gtk_label_set_text(GTK_LABEL(control->label_widget), control->label);
   }

   if (control->knob) {
      gtk_widget_queue_draw(control->knob);
   }
   control->updating = FALSE;
}

static double routing_compact_current(const routing_compact_control_t *control) {
   if (control->effect_worker[0]) {
      return control->effect_value;
   }

   if (!graph_snapshot || !control->id[0]) {
      return control->effect_value; /* Unbound numeric selector state. */
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

      if (!routing_same_source(node->id, control->id)) {
         continue;
      }

      return control->port ? node->port_gain_db[control->channel] : node->input_gain_db[control->channel];
   }

   return 0.;
}

static gboolean routing_compact_on_page(const routing_compact_control_t *c) {
   return c->page == rr_logic_canvas_get_page();
}
static void routing_compact_page_update(void) {
   if (!routing_compact_controls) {
      return;
   }
   routing_control_drag_index = -1;
   for (guint i = 0; i < routing_compact_controls->len; i++) {
      routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
      GtkWidget *w = rr_floating_panel_widget(c->panel);
      gboolean visible = routing_controls_visible && routing_compact_on_page(c) && !c->hidden;
      if (visible) {
         rr_floating_panel_show(c->panel);
      } else {
         gtk_widget_set_no_show_all(w, TRUE);
         gtk_widget_hide(w);
      }
   }
}
static void routing_compact_sync(void) {
   if (!routing_compact_controls) {
      return;
   }

   for (guint i = 0; i < routing_compact_controls->len; i++) {
      routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, i);
      double pin_x = 0., pin_y = 0.;
      gboolean found = control->effect_worker[0] &&
                       routing_effect_parameter_location(control->effect_worker, control->effect_element, control->effect_property, &pin_x, &pin_y);

      if (!found && !control->effect_worker[0] && graph_snapshot) {
         for (guint n = 0; n < graph_snapshot->node_count; n++) {
            if (!strcmp(graph_snapshot->nodes[n].id, control->id) && !graph_missing_since[n]) {
               found = TRUE;
               break;
            }
         }
      }
      gboolean enabled = found || (!control->id[0] && !control->effect_worker[0]);
      gtk_widget_set_sensitive(control->value, enabled);
      if (control->selector) {
         gtk_widget_set_sensitive(control->selector, enabled);
      }

      /* Never overwrite a knob/fader mid-drag. */
      if (found && !control->effect_worker[0] && !control->knob_dragging && !gtk_widget_has_focus(control->value)) {
         control->updating = TRUE;
         gtk_range_set_value(GTK_RANGE(control->value), routing_compact_current(control));
         if (control->selector) {
            routing_compact_selector_sync(control);
         }
         control->updating = FALSE;

         if (control->knob) {
            gtk_widget_queue_draw(control->knob);
         }
      }
   }
}

static gboolean routing_compact_flush_value(gpointer user) {
   routing_compact_control_t *control = user;
   control->save_source = 0;
   /* Only the changed value needs writing, not the full widget metadata. */
   char key[128], value[G_ASCII_DTOSTR_BUF_SIZE];
   gboolean enumeration = !strcmp(control->kind, "enum");
   g_snprintf(key, sizeof(key), "audio.control.%s.%s", control->uuid, enumeration ? "selected-string" : "value");
   g_ascii_dtostr(value, sizeof(value), control->effect_value);
   rrclient_database_setting_set(key, enumeration ? control->enum_value : value);
   routing_compact_numeric_publish(control, 'S');
   return G_SOURCE_REMOVE;
}

static void routing_compact_schedule_save(routing_compact_control_t *control) {
   if (control->save_source) {
      g_source_remove(control->save_source);
   }
   control->save_source = g_timeout_add(750, routing_compact_flush_value, control);
}

static void routing_compact_changed(GtkRange *range, gpointer user) {
   routing_compact_control_t *control = user;

   if (control->updating) {
      return;
   }
   double db = gtk_range_get_value(range);
   control->effect_value = db;
   routing_compact_numeric_publish(control, 'V');
   routing_compact_schedule_save(control);
   if (control->selector) {
      routing_compact_selector_sync(control);
   }
   if (!control->id[0] && !control->effect_worker[0]) {
      /* An unbound selector still owns a stable numeric state. The future
       * SWITCH/control input can consume the same stored value by UUID. */
      if (control->knob) {
         gtk_widget_queue_draw(control->knob);
      }
      graph_canvas_update_size();
      return;
   }

   if (control->effect_worker[0]) {
      audio_request_effect_parameter(control->effect_worker, control->effect_element, control->effect_property, db);

      if (control->knob) {
         gtk_widget_queue_draw(control->knob);
      }

      return;
   }

   if (control->port) {
      audio_request_port_gain(control->id, control->channel, db);
   } else {
      audio_request_rx_input_gain(control->id, control->channel, db);
   }

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

         if (!routing_same_source(node->id, control->id)) {
            continue;
         }

         if (control->port) {
            node->port_gain_db[control->channel] = db;
         } else {
            node->input_gain_db[control->channel] = db;
         }
         break;
      }
   }

   if (control->knob) {
      gtk_widget_queue_draw(control->knob);
   }
   graph_canvas_update_size();
}

static gboolean routing_compact_reset(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;

   if (event->button != GDK_BUTTON_PRIMARY || event->type != GDK_2BUTTON_PRESS) {
      return FALSE;
   }
   routing_compact_control_t *control = g_object_get_data(G_OBJECT(widget), "rr-compact-control");
   gtk_range_set_value(GTK_RANGE(widget), control && control->effect_worker[0] ? control->effect_default : 0.);

   return TRUE;
}

/* Minimal Cairo knob: vertical drag or wheel controls the same GTK adjustment and thus the exact same asynchronous core request. */
static gboolean routing_knob_draw(GtkWidget *widget, cairo_t *cr, gpointer user) {
   routing_compact_control_t *control = user;
   double width = gtk_widget_get_allocated_width(widget);
   double height = gtk_widget_get_allocated_height(widget);
   double cx = width / 2., cy = height / 2.;
   double radius = MIN(width, height) / 2. - 7.;
   double value = gtk_range_get_value(GTK_RANGE(control->value));
   double fraction = CLAMP((value - control->minimum) / MAX(.00001, control->maximum - control->minimum), 0., 1.);
   double begin = 2.35, end = 2.35 + 4.73;
   cairo_set_line_width(cr, 5.);
   cairo_set_source_rgb(cr, .30, .32, .34);
   cairo_arc(cr, cx, cy, radius, begin, end);
   cairo_stroke(cr);
   cairo_set_source_rgb(cr, .23, .72, .92);
   cairo_arc(cr, cx, cy, radius, begin, begin + 4.73 * fraction);
   cairo_stroke(cr);
   double angle = begin + 4.73 * fraction;
   cairo_set_source_rgb(cr, .94, .94, .94);
   cairo_set_line_width(cr, 2.5);
   cairo_move_to(cr, cx, cy);
   cairo_line_to(cr, cx + (radius - 4.) * cos(angle), cy + (radius - 4.) * sin(angle));
   cairo_stroke(cr);
   char text[32];
   g_snprintf(text, sizeof(text), "%.*f %s", control->step < 1. ? 2 : 0, value, control->unit);
   cairo_set_font_size(cr, 10.);
   cairo_text_extents_t ext;
   cairo_text_extents(cr, text, &ext);
   cairo_move_to(cr, cx - ext.width / 2. - ext.x_bearing, cy + radius + 5.);
   cairo_show_text(cr, text);

   return FALSE;
}

static gboolean routing_knob_press(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)widget;
   routing_compact_control_t *control = user;

   if (event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }

   if (event->type == GDK_2BUTTON_PRESS) {
      gtk_range_set_value(GTK_RANGE(control->value), control->effect_worker[0] ? control->effect_default : 0.);

      return TRUE;
   }
   control->knob_dragging = TRUE;
   control->knob_y = event->y_root;
   control->knob_initial = gtk_range_get_value(GTK_RANGE(control->value));
   gtk_widget_grab_focus(widget);

   return TRUE;
}

static gboolean routing_knob_motion(GtkWidget *widget, GdkEventMotion *event, gpointer user) {
   (void)widget;
   routing_compact_control_t *control = user;

   if (!control->knob_dragging) {
      return FALSE;
   }
   gtk_range_set_value(
      GTK_RANGE(control->value),
      CLAMP(control->knob_initial + (control->knob_y - event->y_root) * (control->maximum - control->minimum) / 144., control->minimum, control->maximum));

   return TRUE;
}

static gboolean routing_knob_release(GtkWidget *widget, GdkEventButton *event, gpointer user) {
   (void)widget;
   routing_compact_control_t *control = user;

   if (event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   control->knob_dragging = FALSE;

   return TRUE;
}

static gboolean routing_knob_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer user) {
   (void)widget;
   routing_compact_control_t *control = user;
   double delta = event->direction == GDK_SCROLL_UP ? 1. : event->direction == GDK_SCROLL_DOWN ? -1. : 0.;

   if (!delta) {
      return FALSE;
   }
   gtk_range_set_value(GTK_RANGE(control->value),
                       CLAMP(gtk_range_get_value(GTK_RANGE(control->value)) + delta * control->step, control->minimum, control->maximum));

   return TRUE;
}

static void routing_compact_destroy(gpointer pointer) {
   routing_compact_control_t *control = pointer;

   if (control->save_source) {
      g_source_remove(control->save_source);
   }

   if (control->panel) {
      rr_floating_panel_destroy(control->panel);
   }
   g_free(control);
}

/* Popup menu actions refer to an immutable UUID; deletion occurs from an idle callback so no GtkMenu handler destroys its own event source. */
static void routing_compact_set_hidden(routing_compact_control_t *control, gboolean hide) {
   if (!control || !control->panel) {
      return;
   }
   control->hidden = hide;

   if (hide) {
      rr_floating_panel_hide(control->panel);
   } else {
      rr_floating_panel_present(control->panel);
   }
   routing_compact_save(control);
}

static gboolean routing_compact_delete_idle(gpointer data) {
   char *uuid = data;

   if (routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, i);

         if (strcmp(control->uuid, uuid)) {
            continue;
         }
         routing_compact_numeric_publish(control, 'D');
         g_ptr_array_remove_index(routing_compact_controls, i);

         if (routing_compact_controls->len) {
            routing_compact_save(g_ptr_array_index(routing_compact_controls, 0));
         } else {
            rrclient_database_setting_set("audio.controls.ids", "");
         }
         graph_canvas_update_size();
         break;
      }
   }
   g_free(uuid);

   return G_SOURCE_REMOVE;
}

/* The same selection table spans audio, serial, logic and UI overlays.
 * Delete only user-created UI objects; hardware and engine-owned audio
 * blocks cannot be removed from the canvas by pressing Delete. */
/* Only the visual blueprint owns a vanished block. Explicit deletion may
 * forget this saved placeholder, but must NEVER delete an active runtime
 * resource, release a device, or send a PCM disconnect request. */
static gboolean routing_forget_inactive_block(const char *id) {
   if (!id || !*id || !graph_snapshot)
      return FALSE;
   guint removed = graph_snapshot->node_count;
   for (guint i = 0; i < graph_snapshot->node_count; i++)
      if (graph_missing_since[i] && !strcmp(graph_snapshot->nodes[i].id, id)) {
         removed = i;
         break;
      }
   if (removed == graph_snapshot->node_count)
      return FALSE;
   routing_intent_drop_node(&graph_snapshot->nodes[removed]);
   char saved_alias[64] = {0};
   (void)routing_saved_room_identity(graph_snapshot->nodes[removed].stream_profile,
                                    graph_snapshot->nodes[removed].stream_room, saved_alias);
   rr_audio_graph_snapshot_t *next = g_new0(rr_audio_graph_snapshot_t, 1);
   gint64 missing[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   guint remap[RR_AUDIO_GRAPH_MAX_NODES];
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      if (i == removed) {
         remap[i] = G_MAXUINT;
         continue;
      }
      const guint n = next->node_count++;
      remap[i] = n;
      next->nodes[n] = graph_snapshot->nodes[i];
      missing[n] = graph_missing_since[i];
   }
   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      rr_ag_view_link_t wire = graph_snapshot->links[i];
      if (wire.src >= graph_snapshot->node_count || wire.dst >= graph_snapshot->node_count ||
          remap[wire.src] == G_MAXUINT || remap[wire.dst] == G_MAXUINT)
         continue;
      wire.src = remap[wire.src];
      wire.dst = remap[wire.dst];
      next->links[next->link_count++] = wire;
   }
   g_free(graph_snapshot);
   graph_snapshot = next;
   memcpy(graph_missing_since, missing, sizeof(missing));
   routing_blueprint_save(graph_snapshot);
   /* An explicit Delete frees the saved position and page assignment too.
    * Disconnect/reconnect by itself never touches either setting. */
   const char *identities[] = {id, saved_alias[0] ? saved_alias : NULL};
   const char *prefixes[] = {"audio.graph.layout.", "audio.rackbay.layout.", "audio.graph.node-page."};
   for (guint i = 0; i < G_N_ELEMENTS(identities); i++) {
      const char *identity = identities[i];
      if (!identity) continue;
      char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
      for (guint k = 0; k < G_N_ELEMENTS(prefixes); k++) {
         char *key = g_strdup_printf("%s%s", prefixes[k], hash);
         rrclient_database_setting_set(key, "");
         g_free(key);
      }
      g_free(hash);
      if (routing_saved_utility_kinds) g_hash_table_remove(routing_saved_utility_kinds, identity);
      if (graph_patch_positions) g_hash_table_remove(graph_patch_positions, identity);
      if (graph_rack_positions) g_hash_table_remove(graph_rack_positions, identity);
      if (graph_positions) g_hash_table_remove(graph_positions, identity);
      if (routing_block_pages) g_hash_table_remove(routing_block_pages, identity);
      if (graph_pending_connected) g_hash_table_remove(graph_pending_connected, identity);
   }
   Log(LOG_INFO, "gtk.routing", "Deleted explicitly saved inactive block %s and its visual cables", id);
   graph_canvas_update_size();
   return TRUE;
}
static gboolean routing_delete_selected(void) {
   if (!graph_selection || g_hash_table_size(graph_selection) == 0) {
      return FALSE;
   }
   gboolean removed = FALSE;
   GList *ids = g_hash_table_get_keys(graph_selection);
   for (GList *it = ids; it; it = it->next) {
      const char *id = it->data;
      if (routing_forget_inactive_block(id) || rr_logic_canvas_remove_block(id)) {
         removed = TRUE;
      } else if (!strcmp(id, "ui.onair")) {
         onair_disconnect();
         onair_visible = FALSE;
         if (onair_panel) {
            rr_floating_panel_hide(onair_panel);
         }
         onair_save();
         removed = TRUE;
      } else if (!strcmp(id, "ui.ptt")) {
         /* This is a graphical source block, not a hardware PTT device. */
         ptt_visible = FALSE;
         onair_save();
         removed = TRUE;
      } else if (routing_compact_controls) {
         for (guint i = 0; i < routing_compact_controls->len; i++) {
            routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
            if (!strcmp(c->uuid, id)) {
               g_idle_add(routing_compact_delete_idle, g_strdup(c->uuid));
               removed = TRUE;
               break;
            }
         }
      }
   }
   g_list_free(ids);
   if (removed) {
      routing_graph_clear_selection();
      graph_canvas_update_size();
   }
   return removed;
}

/* Shared context actions for empty space and individual blocks.
 * Never offer multi-delete: the menu must stay safe for group selections. */
static void routing_context_unselect(GtkMenuItem *item, gpointer unused) {
   (void)item;
   (void)unused;
   routing_graph_clear_selection();
   graph_canvas_update_size();
}
static void routing_context_select(GtkMenuItem *item, gpointer unused) {
   (void)item;
   (void)unused;
   routing_select_all_blocks();
}
typedef struct {
   const char *id;
   gboolean found;
} RoutingLogicLookup;
static void routing_context_logic_lookup(const char *id, double x, double y, double w, double h, gpointer data) {
   (void)x;
   (void)y;
   (void)w;
   (void)h;
   RoutingLogicLookup *lookup = data;
   if (!strcmp(id, lookup->id)) {
      lookup->found = TRUE;
   }
}
static gboolean routing_context_can_delete(const char *id) {
   if (!id || !*id) {
      return FALSE;
   }
   if (graph_snapshot)
      for (guint i = 0; i < graph_snapshot->node_count; i++)
         if (graph_missing_since[i] && !strcmp(graph_snapshot->nodes[i].id, id))
            return TRUE;
   if (routing_block_removable(id) || !strcmp(id, "ui.onair") || !strcmp(id, "ui.ptt") || g_str_has_prefix(id, "proc.lv2.") || g_str_has_prefix(id, "modem") ||
       g_str_has_prefix(id, "control.")) {
      return TRUE;
   }
   if (g_str_has_prefix(id, "serial.")) {
      for (guint i = 0; i < routing_serial_count; i++) {
         if (!strcmp(routing_serial_nodes[i].id, id)) {
            return routing_serial_nodes[i].virtual;
         }
      }
   }
   if (routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
         if (!strcmp(c->uuid, id)) {
            return TRUE;
         }
      }
   }
   RoutingLogicLookup lookup = {id, FALSE};
   if (routing_logic_visible) {
      rr_logic_canvas_foreach_block(routing_context_logic_lookup, &lookup);
   }
   return lookup.found;
}
static void routing_delete_id(const char *id) {
   unsigned slot = 0;
   char tail = 0;
   if (routing_forget_inactive_block(id)) {
      /* An offline saved placeholder has no live backend to stop. */
   } else if (routing_block_removable(id)) {
      /* The existing block callback owns core requests and persistence. */
      GtkWidget *proxy = gtk_menu_item_new();
      g_object_set_data_full(G_OBJECT(proxy), "routing-block-id", g_strdup(id), g_free);
      g_object_set_data(G_OBJECT(proxy), "routing-block-action", GUINT_TO_POINTER(4));
      routing_block_action(GTK_MENU_ITEM(proxy), NULL);
      gtk_widget_destroy(proxy);
   } else if (sscanf(id, "proc.lv2.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_EFFECT_MAX) {
      audio_request_effect_block(&(rr_audio_effect_request_t){.action = 'D', .slot = slot});
      routing_queue();
   } else if (sscanf(id, "modem%u.", &slot) == 1 && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX) {
      rr_local_modem_request(&(rr_local_modem_request_t){.action = RR_LOCAL_MODEM_STOP, .slot = slot});
      routing_queue();
   } else if (g_str_has_prefix(id, "serial.")) {
      for (guint i = 0; i < routing_serial_count; i++) {
         if (!strcmp(routing_serial_nodes[i].id, id) && routing_serial_nodes[i].virtual) {
            rr_vrig_block_request(&(rr_vrig_block_request_t){.slot = routing_serial_nodes[i].slot, .create = FALSE});
            routing_queue();
            break;
         }
      }
   } else {
      /* Reuse the existing logic, compact-widget, ON AIR/PTT delete path. */
      routing_graph_clear_selection();
      routing_graph_select(id, TRUE);
      routing_delete_selected();
   }
   routing_graph_clear_selection();
   graph_canvas_update_size();
}
static void routing_context_delete(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *target = g_object_get_data(G_OBJECT(item), "routing-delete-id");
   guint selected = graph_selection ? g_hash_table_size(graph_selection) : 0;
   if (selected > 1) {
      return;
   }
   if (!target && selected == 1) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, graph_selection);
      if (g_hash_table_iter_next(&it, &key, NULL)) {
         target = key;
      }
   }
   if (!routing_context_can_delete(target)) {
      return;
   }
   char *id = g_strdup(target);
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Delete routing block %s?", id);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "This removes the block and its connections. This cannot be undone.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Delete", GTK_RESPONSE_ACCEPT, NULL);
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dialog);
   if (!confirmed || (graph_selection && g_hash_table_size(graph_selection) > 1)) {
      g_free(id);
      return;
   }
   routing_delete_id(id);
   g_free(id);
}
/* Move the selected visual blocks, not their live DSP connections. Reject
 * a move that would leave a cross-page cable; the user can disconnect and
 * reconnect through an explicit trunk instead. */
static gboolean routing_link_disconnectable(const rr_ag_view_link_t *link);
static void routing_send_to_page(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   uint32_t destination = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-page"));
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "rrui-page-selection");
   if (!destination || !ids || !ids->len) {
      return;
   }
   /* Load the authoritative trunk graph BEFORE testing visible PCM
    * endpoints. A paired trunk is an intentional cross-page bridge;
    * validating before lazy initialization mistakes it for a direct wire. */
   routing_trunks_ensure();
   GHashTable *moving = g_hash_table_new(g_str_hash, g_str_equal);
   for (guint i = 0; i < ids->len; i++) {
      g_hash_table_add(moving, g_ptr_array_index(ids, i));
   }
   const char *problem = NULL;
   /* Use the graph snapshot as the authoritative list of live PCM wires.
    * All external endpoints must end up on the same page after the move. */
   for (guint i = 0; graph_snapshot && i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *wire = &graph_snapshot->links[i];
      if (wire->src >= graph_snapshot->node_count || wire->dst >= graph_snapshot->node_count) {
         continue;
      }
      const char *src = graph_snapshot->nodes[wire->src].id;
      const char *dst = graph_snapshot->nodes[wire->dst].id;
      if (routing_trunk_bridges(src, dst) ||
          !routing_link_disconnectable(wire)) {
         /* Always-on internal audio plumbing is visible but not a
          * movable physical cable. Only editable wires constrain pages. */
         continue;
      }
      gboolean move_src = g_hash_table_contains(moving, src);
      gboolean move_dst = g_hash_table_contains(moving, dst);
      if (!move_src && !move_dst) {
         continue;
      }
      uint32_t left = move_src ? destination : routing_block_page(src);
      uint32_t right = move_dst ? destination : routing_block_page(dst);
      if (left != right) {
         problem = move_src ? dst : src;
         Log(LOG_WARN,"gtk.routing",
             "Page move %u refused: cross-page PCM edge %s -> %s (moving source=%s destination=%s; final pages %u/%u)",
             destination,src,dst,move_src?"yes":"no",move_dst?"yes":"no",left,right);
         break;
      }
   }
   /* Page moves must also preserve serial/CAT/GPS connections. They are
    * not PCM snapshot links, so validate their actual binding table too. */
   for (guint v = 0; v < routing_serial_count && !problem; v++) {
      const routing_serial_node_t *src = &routing_serial_nodes[v];
      if (!src->virtual) {
         continue;
      }
      for (guint d = 0; d < routing_serial_count && !problem; d++) {
         const routing_serial_node_t *dst = &routing_serial_nodes[d];
         if (dst->virtual) {
            continue;
         }
         gboolean connected = FALSE;
         for (guint k = 0; k < 4; k++) {
            if (!routing_serial_pin_valid(dst, k)) {
               continue;
            }
            if (k >= 2) {
               if (dst->modem && src->modem_wire[k - 2] == dst->modem) {
                  connected = TRUE;
               }
            } else if (src->pin_profile[k][0] && src->pin_rig[k][0] && !strcmp(src->pin_profile[k], dst->profile) && !strcmp(src->pin_rig[k], dst->rig)) {
               connected = TRUE;
            }
         }
         if (!connected || routing_trunk_bridges(src->id, dst->id) || routing_trunk_bridges(dst->id, src->id)) {
            continue;
         }
         gboolean a = g_hash_table_contains(moving, src->id);
         gboolean b = g_hash_table_contains(moving, dst->id);
         if (!a && !b) {
            continue;
         }
         uint32_t page_a = a ? destination : routing_block_page(src->id);
         uint32_t page_b = b ? destination : routing_block_page(dst->id);
         if (page_a != page_b) {
            problem = a ? dst->id : src->id;
            Log(LOG_WARN,"gtk.routing","Page move %u refused: serial link %s -> %s would span pages %u/%u",
                destination,src->id,dst->id,page_a,page_b);
         }
      }
   }
   if (problem) {
      GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                 "Cannot send connected blocks to another page");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
                                               "A block connected to %s would be left behind. Select all "
                                               "connected blocks and send the entire selection to the new page "
                                               "together. Ordinary dragging within a page is unaffected.",
                                               problem);
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
      g_hash_table_destroy(moving);
      return;
   }
   /* Include trunk endpoints and their registered physical terminals in
    * the same atomic page transaction. The peer A/B connection itself is
    * intentionally not a physical wire and may cross pages. */
   routing_trunks_ensure();
   rrs_patch_graph_t *trunk_candidate = routing_trunk_graph ? rrs_patch_graph_copy(routing_trunk_graph) : NULL;
   GPtrArray *trunk_ids = g_ptr_array_new();
   for (guint i = 0; trunk_candidate && i < ids->len; i++) {
      const char *id = g_ptr_array_index(ids, i);
      if (rrs_patch_node_find(trunk_candidate, id)) {
         g_ptr_array_add(trunk_ids, (gpointer)id);
      }
   }
   const char *missing_trunk = NULL;
   gboolean trunk_ok = !trunk_ids->len || (trunk_candidate && rrs_patch_nodes_set_page_many(trunk_candidate, (const char *const *)trunk_ids->pdata,
                                                                                            trunk_ids->len, destination, &missing_trunk));
   if (!trunk_ok) {
      GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                 "Select all connected blocks before sending to another page");
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
                                               "The connected block '%s' would be left behind. Select it "
                                               "together with the trunk endpoint and the other connected "
                                               "blocks. Ordinary dragging remains unrestricted.",
                                               missing_trunk ? missing_trunk : "(unknown)");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
      rrs_patch_graph_free(trunk_candidate);
      g_ptr_array_unref(trunk_ids);
      g_hash_table_destroy(moving);
      return;
   }
   g_ptr_array_unref(trunk_ids);
   /* The logic graph validates all selected nodes in one transaction.
    * A connected group can move together without intermediate invalid wires. */
   GPtrArray *logic_ids = g_ptr_array_new();
   for (guint i = 0; i < ids->len; i++) {
      const char *id = g_ptr_array_index(ids, i);
      if (rr_logic_find(id)) {
         g_ptr_array_add(logic_ids, (gpointer)id);
      }
   }
   gboolean success = !logic_ids->len || rr_logic_page_move_many((const char *const *)logic_ids->pdata, logic_ids->len, destination);
   g_ptr_array_unref(logic_ids);
   if (success && trunk_candidate && !rrs_patch_graph_restore(routing_trunk_graph, trunk_candidate)) {
      success = FALSE;
   }
   if (success && trunk_candidate) {
      routing_trunks_save();
   }
   rrs_patch_graph_free(trunk_candidate);
   if (!success) {
      GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
      GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
                                                 "Cannot move selection to Page %u", destination);
      gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "Select every connected logic/control block, then use "
                                                                           "Send to Page on the complete selection. You can move them "
                                                                           "together without disconnecting their wires.");
      gtk_dialog_run(GTK_DIALOG(dialog));
      gtk_widget_destroy(dialog);
   }
   if (success) {
      for (guint i = 0; i < ids->len; i++) {
         const char *id = g_ptr_array_index(ids, i);
         if (rr_logic_find(id)) {
            continue;
         }
         gboolean compact = FALSE;
         for (guint j = 0; routing_compact_controls && j < routing_compact_controls->len; j++) {
            routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, j);
            if (strcmp(c->uuid, id)) {
               continue;
            }
            c->page = destination;
            routing_compact_save(c);
            compact = TRUE;
            break;
         }
         if (!compact) {
            routing_block_assign_page(id, destination);
         }
      }
      routing_compact_page_update();
      routing_graph_clear_selection();
      graph_canvas_update_size();
   }
   g_hash_table_destroy(moving);
}
static void routing_send_to_page_menu(GtkWidget *menu, const char *target) {
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
   gboolean selection = graph_selection && g_hash_table_size(graph_selection) > 0;
   if (selection) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, graph_selection);
      while (g_hash_table_iter_next(&it, &key, NULL))
         g_ptr_array_add(ids, g_strdup(key));
   }
   /* A right-clicked block outside the selection acts on itself. */
   if (target && *target && (!selection || !routing_graph_is_selected(target))) {
      g_ptr_array_set_size(ids,0);
      g_ptr_array_add(ids,g_strdup(target));
   }
   const size_t count = rr_logic_page_count();
   rr_page_info_t *details = g_new0(rr_page_info_t,count);
   rrui_gtk_patch_page_item_t *pages =
      g_new0(rrui_gtk_patch_page_item_t,count);
   size_t used = 0;
   for (size_t i = 0; i < count; i++) {
      if (!rr_logic_page_at(i,&details[i])) continue;
      pages[used++] = (rrui_gtk_patch_page_item_t){
         .id=details[i].id,.name=details[i].name,
         .description=details[i].description
      };
   }
   rrui_gtk_patch_send_to_page_menu(menu,pages,used,
      rr_logic_canvas_get_page(),NULL,ids,
      G_CALLBACK(routing_send_to_page),NULL);
   g_free(pages);
   g_free(details);
   g_ptr_array_unref(ids);
}

/* All wire actions capture stable IDs, never transient snapshot indexes.
 * Right-click on an unselected block targets only that block; right-click
 * an already selected block acts on the entire selection. */
static GPtrArray *routing_wire_action_targets(const char *target) {
   GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
   gboolean group = graph_selection && g_hash_table_size(graph_selection) > 0 && (!target || routing_graph_is_selected(target));
   if (group) {
      GHashTableIter iter;
      gpointer key;
      g_hash_table_iter_init(&iter, graph_selection);
      while (g_hash_table_iter_next(&iter, &key, NULL)) {
         g_ptr_array_add(ids, g_strdup(key));
      }
   } else if (target && *target) {
      g_ptr_array_add(ids, g_strdup(target));
   }
   return ids;
}
static GHashTable *routing_wire_action_set(GPtrArray *ids) {
   GHashTable *set = g_hash_table_new(g_str_hash, g_str_equal);
   for (guint i = 0; ids && i < ids->len; i++) {
      g_hash_table_add(set, g_ptr_array_index(ids, i));
   }
   return set;
}
static guint routing_wire_action_link_count(GHashTable *ids) {
   guint count = 0;
   for (guint i = 0; graph_snapshot && i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];
      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count) {
         continue;
      }
      const char *from = graph_snapshot->nodes[link->src].id;
      const char *to = graph_snapshot->nodes[link->dst].id;
      if (g_hash_table_contains(ids, from) || g_hash_table_contains(ids, to)) {
         count++;
      }
   }
   for (unsigned i = 0; i < rr_logic_wire_count; i++) {
      if (g_hash_table_contains(ids, rr_logic_wires[i].from) || g_hash_table_contains(ids, rr_logic_wires[i].to)) {
         count++;
      }
   }
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *src = &routing_serial_nodes[i];
      if (!src->virtual || !routing_block_on_page(src->id)) {
         continue;
      }
      for (guint k = 0; k < 4; k++) {
         for (guint j = 0; j < routing_serial_count; j++) {
            const routing_serial_node_t *dst = &routing_serial_nodes[j];
            if (!routing_block_on_page(dst->id) || !routing_serial_wire_connected(src, dst, k)) {
               continue;
            }
            if (g_hash_table_contains(ids, src->id) || g_hash_table_contains(ids, dst->id)) {
               count++;
               break;
            }
         }
      }
   }
   return count;
}
static void routing_wire_highlight_action(GtkCheckMenuItem *item, gpointer unused) {
   (void)unused;
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "routing-wire-action-ids");
   if (!ids) {
      return;
   }
   if (!routing_wire_highlights) {
      routing_wire_highlights = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   }
   gboolean active = gtk_check_menu_item_get_active(item);
   for (guint i = 0; i < ids->len; i++) {
      const char *id = g_ptr_array_index(ids, i);
      if (active) {
         g_hash_table_add(routing_wire_highlights, g_strdup(id));
      } else {
         g_hash_table_remove(routing_wire_highlights, id);
      }
   }
   graph_canvas_update_size();
}
static void routing_wire_disconnect_all_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "routing-wire-action-ids");
   if (!ids || !graph_snapshot) {
      return;
   }
   GHashTable *set = routing_wire_action_set(ids);
   guint count = routing_wire_action_link_count(set);
   if (!count) {
      g_hash_table_destroy(set);
      return;
   }
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Disconnect %u patchbay connection%s?", count, count == 1 ? "" : "s");
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "This disconnects matching PCM, control, logic, and serial links, "
                                                                        "including links between selected blocks. Unrelated connections remain unchanged.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Disconnect", GTK_RESPONSE_ACCEPT, NULL);
   gint answer = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);
   if (answer != GTK_RESPONSE_ACCEPT) {
      g_hash_table_destroy(set);
      return;
   }
   /* CAT/GPS/modem serial connections have independent binding commands.
    * Unbind each source port once, even if inventory duplicates a target. */
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *src = &routing_serial_nodes[i];
      if (!src->virtual || !routing_block_on_page(src->id)) {
         continue;
      }
      for (guint k = 0; k < 4; k++) {
         for (guint j = 0; j < routing_serial_count; j++) {
            const routing_serial_node_t *dst = &routing_serial_nodes[j];
            if (!routing_block_on_page(dst->id) || !routing_serial_wire_connected(src, dst, k)) {
               continue;
            }
            if (g_hash_table_contains(set, src->id) || g_hash_table_contains(set, dst->id)) {
               routing_serial_unbind(src->slot * 4u + k);
               break;
            }
         }
      }
   }
   /* Remove logic wires in reverse index order; they use their own
    * evaluator-owned connection table, not the audio graph snapshot. */
   for (gint i = (gint)rr_logic_wire_count - 1; i >= 0; i--) {
      if (g_hash_table_contains(set, rr_logic_wires[i].from) || g_hash_table_contains(set, rr_logic_wires[i].to)) {
         rr_logic_disconnect_index((unsigned)i);
      }
   }
   /* Requests are asynchronous, so use one immutable snapshot and issue
    * each distinct physical channel exactly once. */
   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];
      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count) {
         continue;
      }
      const char *from = graph_snapshot->nodes[link->src].id;
      const char *to = graph_snapshot->nodes[link->dst].id;
      if (!g_hash_table_contains(set, from) && !g_hash_table_contains(set, to)) {
         continue;
      }
      if (link->kind == RR_AG_NUMBER) {
         routing_disconnect_link(i, link->control_pin);
      } else if (link->kind == RR_AG_CONTROL) {
         routing_disconnect_link(i, 0);
      } else {
         if (link->dst_channels & RR_AG_CHANNEL_LEFT) {
            routing_disconnect_link(i, 0);
         }
         if (link->dst_channels & RR_AG_CHANNEL_RIGHT) {
            routing_disconnect_link(i, 1);
         }
      }
   }
   g_hash_table_destroy(set);
   graph_canvas_update_size();
}
/* Utilities have a core-thread clone factory. It copies DSP parameters
 * and rate, but does not replicate source, control, output, or mixer wiring. */
static gboolean routing_oscillator_exists(unsigned slot) {
   if (slot < 1 || slot > RR_AUDIO_OSC_MAX) {
      return FALSE;
   }
   char key[64];
   g_snprintf(key, sizeof(key), "audio.osc.%u", slot);
   char *saved = rrclient_database_setting_get(key);
   gboolean exists = saved && *saved;
   g_free(saved);
   return exists;
}
static gboolean routing_can_duplicate_id(const char *id) {
   if (rr_logic_canvas_can_duplicate(id)) {
      return TRUE;
   }
   unsigned slot = 0;
   char trailing = 0;
   if (id && sscanf(id, "osc.%u%c", &slot, &trailing) == 1 && routing_oscillator_exists(slot)) {
      return TRUE;
   }
   rr_audio_utility_info_t info;
   return id && sscanf(id, "proc.utility.%u%c", &slot, &trailing) == 1 && rr_audio_utility_get(slot, &info) && info.active;
}
static gboolean routing_duplicate_utility(const char *id, gboolean reserved[RR_AUDIO_UTILITY_MAX + 1]) {
   unsigned source = 0;
   char trailing = 0;
   rr_audio_utility_info_t original;
   if (!id || sscanf(id, "proc.utility.%u%c", &source, &trailing) != 1 || !rr_audio_utility_get(source, &original)) {
      return FALSE;
   }
   unsigned dest = 0;
   for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
      rr_audio_utility_info_t taken;
      if (!reserved[i] && !rr_audio_utility_get(i, &taken)) {
         dest = i;
         break;
      }
   }
   if (!dest) {
      return FALSE;
   }
   reserved[dest] = TRUE;
   char created[64];
   g_snprintf(created, sizeof(created), "proc.utility.%u", dest);
   /* The core applies all properties in one event on its owning thread. */
   rr_audio_utility_request_t request = {.action = 'B', .slot = dest};
   g_strlcpy(request.source, id, sizeof(request.source));
   rr_audio_utility_request(&request);
   routing_block_assign_page(created, rr_logic_canvas_get_page());
   routing_position_t *src = routing_position(id), *dst = routing_position(created);
   if (src && dst) {
      dst->x = CLAMP(src->x + 32., 0., 100000.);
      dst->y = CLAMP(src->y + 32., 0., 100000.);
      dst->pinned = TRUE;
      routing_position_save(created, dst);
   }
   routing_queue();
   return TRUE;
}
static gboolean routing_duplicate_oscillator(const char *id, gboolean reserved[RR_AUDIO_OSC_MAX + 1]) {
   unsigned source = 0;
   char trailing = 0;
   if (!id || sscanf(id, "osc.%u%c", &source, &trailing) != 1 || !routing_oscillator_exists(source)) {
      return FALSE;
   }
   unsigned dest = 0;
   for (unsigned i = 1; i <= RR_AUDIO_OSC_MAX; i++) {
      if (!reserved[i] && !routing_oscillator_exists(i)) {
         dest = i;
         break;
      }
   }
   if (!dest) {
      return FALSE;
   }
   reserved[dest] = TRUE;
   rr_audio_osc_request_t request = {.action = 'B', .slot = dest, .port = source};
   audio_request_oscillator(&request);
   char created[64];
   g_snprintf(created, sizeof(created), "osc.%u", dest);
   routing_block_assign_page(created, rr_logic_canvas_get_page());
   routing_position_t *src = routing_position(id), *dst = routing_position(created);
   if (src && dst) {
      dst->x = CLAMP(src->x + 32., 0., 100000.);
      dst->y = CLAMP(src->y + 32., 0., 100000.);
      dst->pinned = TRUE;
      routing_position_save(created, dst);
   }
   routing_queue();
   return TRUE;
}
static void routing_duplicate_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   GPtrArray *ids = g_object_get_data(G_OBJECT(item), "routing-duplicate-ids");
   if (!ids) {
      return;
   }
   guint duplicated = 0;
   gboolean reserved[RR_AUDIO_UTILITY_MAX + 1] = {0};
   gboolean oscillator_reserved[RR_AUDIO_OSC_MAX + 1] = {0};
   for (guint i = 0; i < ids->len; i++) {
      const char *id = g_ptr_array_index(ids, i);
      if (rr_logic_canvas_can_duplicate(id)) {
         if (rr_logic_canvas_duplicate(id)) {
            duplicated++;
         }
      } else if (routing_duplicate_utility(id, reserved) || routing_duplicate_oscillator(id, oscillator_reserved)) {
         duplicated++;
      }
   }
   if (duplicated) {
      graph_canvas_update_size();
   }
}
static void routing_wires_menu(GtkWidget *menu, const char *target) {
   GPtrArray *ids = routing_wire_action_targets(target);
   GHashTable *selected = routing_wire_action_set(ids);
   const guint links = routing_wire_action_link_count(selected);
   gboolean highlighted = ids->len > 0 && routing_wire_highlights;
   for (guint i = 0; highlighted && i < ids->len; i++) {
      if (!g_hash_table_contains(routing_wire_highlights,
                                 g_ptr_array_index(ids,i))) highlighted = FALSE;
   }
   gboolean clonable = ids->len > 0;
   for (guint i = 0; clonable && i < ids->len; i++) {
      if (!routing_can_duplicate_id(g_ptr_array_index(ids,i))) clonable = FALSE;
   }
   rrui_patch_menu_state_t policy = {
      .selected_blocks = ids->len, .adjacent_links = links,
      .editable = TRUE, .autorouter_available = FALSE, .all_clonable = clonable
   };
   rrui_gtk_patch_wire_items_t ui = rrui_gtk_patch_wires_menu(
      menu,policy,TRUE,highlighted,
      G_CALLBACK(routing_wire_disconnect_all_action),
      G_CALLBACK(routing_wire_highlight_action),
      G_CALLBACK(routing_duplicate_action),NULL);
   g_object_set_data_full(G_OBJECT(ui.disconnect),"routing-wire-action-ids",
       g_ptr_array_ref(ids),(GDestroyNotify)g_ptr_array_unref);
   g_object_set_data_full(G_OBJECT(ui.highlight),"routing-wire-action-ids",
       g_ptr_array_ref(ids),(GDestroyNotify)g_ptr_array_unref);
   g_object_set_data_full(G_OBJECT(ui.duplicate),"routing-duplicate-ids",
       g_ptr_array_ref(ids),(GDestroyNotify)g_ptr_array_unref);
   g_hash_table_destroy(selected);
   g_ptr_array_unref(ids);
   /* Specialist blocks may have individual Disconnect commands above.
    * Keep every wire operation under one shared Wires submenu without
    * replacing the original callbacks or adding a second Disconnect All. */
   GtkWidget *wires = gtk_widget_get_parent(ui.disconnect);
   GList *children = gtk_container_get_children(GTK_CONTAINER(menu));
   for (GList *it = children; it; it = it->next) {
      GtkWidget *entry = it->data;
      if (!GTK_IS_MENU_ITEM(entry)) continue;
      const char *label = gtk_menu_item_get_label(GTK_MENU_ITEM(entry));
      if (!label || !g_str_has_prefix(label, "Disconnect ")) continue;
      g_object_ref(entry);
      gtk_container_remove(GTK_CONTAINER(menu), entry);
      gtk_menu_shell_append(GTK_MENU_SHELL(wires), entry);
      g_object_unref(entry);
   }
   g_list_free(children);
}
/* Common graph Properties inspector. Stable IDs and read-only source
 * measurements are never edited as strings. DSP properties come from
 * the core schema and are applied through validated, persistent requests. */
static void routing_context_properties(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *id = g_object_get_data(G_OBJECT(item), "routing-property-id");
   if (!id || !*id) return;
   const rr_ag_view_node_t *node = NULL;
   for (guint i = 0; graph_snapshot && i < graph_snapshot->node_count; i++) {
      if (!strcmp(graph_snapshot->nodes[i].id, id)) {
         node = &graph_snapshot->nodes[i];
         break;
      }
   }
   guint slot = 0;
   char extra = 0;
   rr_audio_utility_info_t info = {0};
   const gboolean utility = sscanf(id, "proc.utility.%u%c", &slot, &extra) == 1 &&
                            rr_audio_utility_get(slot, &info);
   rr_audio_utility_property_t props[16] = {{0}};
   GtkWidget *inputs[16] = {NULL};
   const size_t count = utility ? rr_audio_utility_properties(slot, props, G_N_ELEMENTS(props)) : 0;
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_dialog_new_with_buttons("Block Properties",
       GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL,
       GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
       "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_APPLY, NULL);
   if (utility) gtk_dialog_add_button(GTK_DIALOG(dialog), "Audio & Wiring…", GTK_RESPONSE_HELP);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
   gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
   gtk_widget_set_size_request(scroller, 450, 390);
   gtk_box_pack_start(GTK_BOX(body), scroller, TRUE, TRUE, 0);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 7);
   gtk_container_add(GTK_CONTAINER(scroller), grid);
   guint row = 0;
   GtkWidget *heading = gtk_label_new(NULL);
   char *escaped = g_markup_escape_text(id, -1);
   char *markup = g_strdup_printf("<b>%s</b>", escaped);
   gtk_label_set_markup(GTK_LABEL(heading), markup);
   g_free(markup);
   g_free(escaped);
   gtk_label_set_xalign(GTK_LABEL(heading), 0.);
   gtk_grid_attach(GTK_GRID(grid), heading, 0, row++, 2, 1);
   GtkWidget *identity = gtk_label_new(utility ? "Local DSP processor — typed properties and saved audio routing" :
                                       node ? "Graph node — properties without an editor are read-only" :
                                              "Block identity — use its specialized configuration dialog");
   gtk_label_set_line_wrap(GTK_LABEL(identity), TRUE);
   gtk_label_set_xalign(GTK_LABEL(identity), 0.);
   gtk_grid_attach(GTK_GRID(grid), identity, 0, row++, 2, 1);
   if (node) {
      char details[128];
      g_snprintf(details, sizeof(details), "PCM: %u Hz, %u channel(s) · %s",
          node->rate_hz, node->channels,
          node->health == RR_AG_FAILED ? "Unavailable" : node->health == RR_AG_HEALTHY ? "Healthy" : "Inactive");
      GtkWidget *status = gtk_label_new(details);
      gtk_label_set_xalign(GTK_LABEL(status), 0.);
      gtk_grid_attach(GTK_GRID(grid), status, 0, row++, 2, 1);
   }
   if (utility) {
      GtkWidget *section = gtk_label_new(NULL);
      gtk_label_set_markup(GTK_LABEL(section),
          info.kind == 'F' ? "<b>AutoNotch settings</b>" : "<b>Properties</b>");
      gtk_label_set_xalign(GTK_LABEL(section), 0.);
      gtk_grid_attach(GTK_GRID(grid), section, 0, row++, 2, 1);
      for (size_t i = 0; i < count && i < G_N_ELEMENTS(inputs); i++) {
         const rr_audio_utility_property_t *p = &props[i];
         char *text = g_strdup_printf("%s%s%s", p->label, *p->unit ? " (" : "",
                                      *p->unit ? p->unit : "");
         char *label_text = *p->unit ? g_strconcat(text, ")", NULL) : g_strdup(text);
         GtkWidget *label = gtk_label_new(label_text);
         g_free(label_text);
         g_free(text);
         gtk_label_set_xalign(GTK_LABEL(label), 0.);
         gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
         if (p->writable && p->boolean) {
            inputs[i] = gtk_check_button_new();
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(inputs[i]), p->value >= .5);
         } else if (p->writable) {
            inputs[i] = gtk_spin_button_new_with_range(p->minimum, p->maximum, p->step);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(inputs[i]), p->value);
            gtk_spin_button_set_digits(GTK_SPIN_BUTTON(inputs[i]), p->step < 1. ? 2 : 0);
         } else {
            char value[48];
            if (p->boolean) {
               g_strlcpy(value, p->value >= .5 ? "Yes" : "No", sizeof(value));
            } else {
               g_snprintf(value, sizeof(value), "%.2f", p->value);
            }
            inputs[i] = gtk_label_new(value);
            gtk_label_set_xalign(GTK_LABEL(inputs[i]), 0.);
         }
         gtk_grid_attach(GTK_GRID(grid), inputs[i], 1, row++, 1, 1);
      }
      char desc[200];
      g_snprintf(desc, sizeof(desc), "Audio IN: %s\nControl: %s\nOutput route: %c",
          info.source_a[0] ? info.source_a : "(unwired)",
          info.control[0] ? info.control : "(stored property)", info.route);
      GtkWidget *wires = gtk_label_new(desc);
      gtk_label_set_xalign(GTK_LABEL(wires), 0.);
      gtk_label_set_line_wrap(GTK_LABEL(wires), TRUE);
      gtk_grid_attach(GTK_GRID(grid), wires, 0, row++, 2, 1);
      if (info.kind == 'F') {
         GtkWidget *hint = gtk_label_new(
            "Up to six simultaneous 350–3000 Hz notches (4 CW + 2 carriers by default).\n"
            "independent detection, decay and maximum active-track settings.\n"
            "Remembered pitches reacquire quickly; 0 dB bypasses filtering.");
         gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
         gtk_label_set_xalign(GTK_LABEL(hint), 0.);
         gtk_grid_attach(GTK_GRID(grid), hint, 0, row++, 2, 1);
      }
   }
   gtk_widget_set_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_APPLY), utility && count > 0);
   gtk_widget_show_all(dialog);
   const gint response = gtk_dialog_run(GTK_DIALOG(dialog));
   if (response == GTK_RESPONSE_APPLY && utility) {
      for (size_t i = 0; i < count && i < G_N_ELEMENTS(inputs); i++) {
         const rr_audio_utility_property_t *p = &props[i];
         if (!p->writable) continue;
         float value = p->boolean ? (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(inputs[i])) ? 1.f : 0.f)
                                  : (float)gtk_spin_button_get_value(GTK_SPIN_BUTTON(inputs[i]));
         rr_audio_utility_request_t req = {.slot = slot, .value = value};
         if (!strcmp(p->name, "muted_pcm")) {
            req.action = 'U';
         } else {
            req.action = 'P';
            g_strlcpy(req.property, p->name, sizeof(req.property));
         }
         rr_audio_utility_request(&req);
      }
      routing_queue();
   }
   gtk_widget_destroy(dialog);
   if (response == GTK_RESPONSE_HELP && utility)
      routing_utility_dialog(info.kind, slot);
}
/* Shared RustyUI geometry applies equally to patchbay and rackbay.
 * Position maps are view-specific; no DSP graph mutation is involved. */
static void routing_arrange_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   rrui_patch_arrange_action_t action =
      (rrui_patch_arrange_action_t)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "rr-arrange-action"));
   if (!graph_snapshot || !graph_selection) return;
   GPtrArray *nodes = g_ptr_array_new();
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      if (routing_pcm_node_visible(node) && g_hash_table_contains(graph_selection, node->id))
         g_ptr_array_add(nodes, (gpointer)node);
   }
   if (nodes->len < 2) { g_ptr_array_free(nodes, TRUE); return; }
   rrui_patch_arrange_box_t *boxes = g_new0(rrui_patch_arrange_box_t, nodes->len);
   for (guint i=0; i<nodes->len; ++i) {
      const rr_ag_view_node_t *node=g_ptr_array_index(nodes,i);
      const rr_gtk_graph_node_t face={.title=node->id};
      boxes[i]=(rrui_patch_arrange_box_t){routing_node_x(node), routing_node_y(node),
                                          RR_GTK_GRAPH_NODE_W, rr_gtk_graph_node_height(&face)};
   }
   if (rrui_patch_arrange(boxes,nodes->len,action,20.)) {
      for (guint i=0; i<nodes->len; ++i) {
         const rr_ag_view_node_t *node=g_ptr_array_index(nodes,i);
         routing_position_t *pos=routing_position(node->id);
         if (!pos) continue;
         pos->x=MAX(0.,boxes[i].x);
         pos->y=MAX(0.,boxes[i].y);
         pos->pinned=TRUE;
         routing_position_save(node->id,pos);
      }
      graph_canvas_update_size();
      gtk_widget_queue_draw(graph_canvas);
   }
   g_free(boxes);
   g_ptr_array_free(nodes,TRUE);
}
static void routing_arrange_menu(GtkWidget *menu) {
   if (!graph_selection || g_hash_table_size(graph_selection) < 2) return;
   rrui_gtk_patch_arrange_menu(menu,G_CALLBACK(routing_arrange_action),NULL);
}
/* Selection filters operate on the full canvas block catalog below. */
static void routing_select_filtered(unsigned mode);
static void routing_context_select_filter(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   routing_select_filtered(GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-menu-action")));
}
static void routing_context_zoom(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   unsigned percent = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rrui-menu-action"));
   if (percent) routing_zoom_set((double)percent / 100.);
}
static void routing_context_page_properties(GtkMenuItem *item, gpointer unused) {
   (void)item; (void)unused;
   routing_logic_page_edit(NULL, NULL);
}
static void routing_context_add_view_actions(GtkWidget *menu) {
   rrui_gtk_patch_view_menu(menu, G_CALLBACK(routing_context_zoom),
        G_CALLBACK(routing_context_select_filter),
        G_CALLBACK(routing_context_page_properties), NULL);
}
static void routing_context_append_actions(GtkWidget *menu, const char *target) {
   if (target && *target) {
      GtkWidget *properties = gtk_menu_item_new_with_label("Properties");
      g_object_set_data_full(G_OBJECT(properties), "routing-property-id", g_strdup(target), g_free);
      g_signal_connect(properties, "activate", G_CALLBACK(routing_context_properties), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   }
   routing_context_add_view_actions(menu);
   GtkWidget *refresh = gtk_menu_item_new_with_label("Refresh Graph");
   g_signal_connect(refresh, "activate", G_CALLBACK(routing_refresh_menu), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), refresh);
   routing_flows_append_menu(menu);
   /* View/page commands are distinct from layout/placement operations. */
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   routing_arrange_menu(menu);
   routing_wires_menu(menu, target);
   routing_send_to_page_menu(menu, target);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   GtkWidget *del = gtk_menu_item_new_with_label("Delete Block");
   guint selected = graph_selection ? g_hash_table_size(graph_selection) : 0;
   const char *id = target;
   if (!id && selected == 1) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, graph_selection);
      if (g_hash_table_iter_next(&it, &key, NULL)) {
         id = key;
      }
   }
   gtk_widget_set_sensitive(del, selected <= 1 && routing_context_can_delete(id));
   if (target) {
      g_object_set_data_full(G_OBJECT(del), "routing-delete-id", g_strdup(target), g_free);
   }
   g_signal_connect(del, "activate", G_CALLBACK(routing_context_delete), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), del);
}
/* Other patchbay canvases, including the logic-note layer, reuse
 * the same guarded menu and deletion confirmation. */
void rr_gtk_routing_append_context_actions(GtkWidget *menu, const char *id) {
   routing_context_append_actions(menu, id);
}
static void routing_compact_menu_action(GtkMenuItem *item, gpointer data) {
   routing_compact_control_t *control = data;
   const char *action = g_object_get_data(G_OBJECT(item), "control-action");

   if (!g_strcmp0(action, "hide")) {
      routing_compact_set_hidden(control, TRUE);
   } else if (!g_strcmp0(action, "delete")) {
      g_idle_add(routing_compact_delete_idle, g_strdup(control->uuid));
   } else if (!g_strcmp0(action, "move")) {
      gtk_widget_set_tooltip_text(control->move_handle, "Drag this label to reposition the control");
      GdkWindow *window = gtk_widget_get_window(control->move_handle);

      if (window) {
         GdkDisplay *display = gdk_window_get_display(window);
         GdkCursor *cursor = gdk_cursor_new_from_name(display, "move");

         if (cursor) {
            gdk_window_set_cursor(window, cursor);
            g_object_unref(cursor);
         }
      }
   }
}

static void routing_compact_move_page(GtkMenuItem *item, gpointer data) {
   routing_compact_control_t *c = data;
   c->page = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "rr-page"));
   routing_compact_save(c);
   routing_compact_page_update();
   graph_canvas_update_size();
}
static gboolean routing_compact_context(GtkWidget *widget, GdkEventButton *event, gpointer data) {
   (void)widget;
   routing_compact_control_t *control = data;

   if (event->button != GDK_BUTTON_SECONDARY) {
      return FALSE;
   }
   GtkWidget *menu = gtk_menu_new();
   const char *items[] = {"Move (drag label)", "Hide"};
   const char *actions[] = {"move", "hide"};

   for (guint i = 0; i < G_N_ELEMENTS(items); i++) {
      GtkWidget *entry = gtk_menu_item_new_with_label(items[i]);
      g_object_set_data(G_OBJECT(entry), "control-action", (gpointer)actions[i]);
      g_signal_connect(entry, "activate", G_CALLBACK(routing_compact_menu_action), control);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
   }

   gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
   GtkWidget *move = gtk_menu_item_new_with_label("Move to Page"), *pages = gtk_menu_new();
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(move), pages);
   for (size_t i = 0; i < rr_logic_page_count(); i++) {
      rr_page_info_t p;
      if (!rr_logic_page_at(i, &p)) {
         continue;
      }
      char *label = g_strdup_printf("Page %u%s%s", p.id, p.name[0] ? ": " : "", p.name);
      GtkWidget *entry = gtk_menu_item_new_with_label(label);
      g_free(label);
      g_object_set_data(G_OBJECT(entry), "rr-page", GUINT_TO_POINTER(p.id));
      gtk_widget_set_sensitive(entry, p.id != control->page);
      g_signal_connect(entry, "activate", G_CALLBACK(routing_compact_move_page), control);
      gtk_menu_shell_append(GTK_MENU_SHELL(pages), entry);
   }
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), move);
   routing_context_append_actions(menu, control->uuid);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

static void routing_compact_restore_one(routing_compact_control_t *control);
static void routing_compact_hidden_menu(GtkButton *button, gpointer unused) {
   (void)unused;
   GtkWidget *menu = gtk_menu_new();
   guint found = 0;

   if (routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, i);

         if (!control->hidden) {
            continue;
         }
         GtkWidget *entry = gtk_menu_item_new_with_label(control->label);
         g_signal_connect_swapped(entry, "activate", G_CALLBACK(routing_compact_restore_one), control);
         gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
         found++;
      }
   }

   if (!found) {
      GtkWidget *empty = gtk_menu_item_new_with_label("No hidden controls");
      gtk_widget_set_sensitive(empty, FALSE);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), empty);
   }
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(button), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void routing_compact_restore_one(routing_compact_control_t *control) {
   routing_compact_set_hidden(control, FALSE);
}

static void routing_compact_add(const char *node_id, unsigned channel, gboolean port, const char *label, const char *kind, const char *saved_uuid,
                                double saved_x, double saved_y) {
   if (!routing_overlay || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }

   if (!routing_compact_controls) {
      routing_compact_controls = g_ptr_array_new_with_free_func(routing_compact_destroy);
   }
   routing_compact_control_t *control = g_new0(routing_compact_control_t, 1);
   control->page = saved_uuid ? 1 : rr_logic_canvas_get_page();
   char *uuid = saved_uuid ? NULL : g_uuid_string_random();
   g_strlcpy(control->uuid, saved_uuid ? saved_uuid : uuid, sizeof(control->uuid));
   g_free(uuid);
   g_strlcpy(control->id, node_id ? node_id : "", sizeof(control->id));

   if (label && *label) {
      g_strlcpy(control->label, label, sizeof(control->label));
      control->has_label = TRUE;
   }
   g_strlcpy(control->kind, kind ? kind : "horizontal", sizeof(control->kind));
   if (!saved_uuid && !strcmp(control->kind, "speech")) {
      control->effect_value = .5; /* Probably Speech */
   }
   routing_compact_apply_hints(control);
   /* Distribute newly created graph controls rather than stacking all unbound/LV2 controls at the same point. Saved positions win below. */
   guint ordinal = routing_compact_controls->len;
   control->x = GRAPH_LAYOUT_MARGIN + 15. + (ordinal % 4) * 135.;
   control->y = GRAPH_LAYOUT_MARGIN + 160. + (ordinal / 4) * 82.;

   if (node_id && *node_id && graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         if (!strcmp(graph_snapshot->nodes[i].id, node_id)) {
            control->x = MAX(0., routing_node_x(&graph_snapshot->nodes[i]) - 135.);
            control->y = routing_node_y(&graph_snapshot->nodes[i]) + channel * 36.;
            break;
         }
      }
   }
   control->channel = channel;
   control->port = port;

   if (saved_uuid) {
      control->x = CLAMP(saved_x, 0., 100000.);
      control->y = CLAMP(saved_y, 0., 100000.);
   }
   char *panel_id = g_strdup_printf("audio-compact-%s", control->uuid);
   control->panel = rr_floating_panel_new(GTK_OVERLAY(routing_overlay), GTK_NOTEBOOK(main_notebook), panel_id, control->label);
   g_free(panel_id);

   if (!control->panel) {
      g_free(control);

      return;
   }
   /* The preferred location is only used for new panels or for repairing overlapping legacy window_states. A distinct saved position wins. */
   gint overlay_width = gtk_widget_get_allocated_width(routing_overlay);
   gint columns = overlay_width > 300 ? MAX(1, MIN(4, (overlay_width - 24) / 155)) : 4;
   rr_floating_panel_set_initial_position(control->panel, 18 + (gint)(ordinal % (guint)columns) * 155, 85 + (gint)(ordinal / (guint)columns) * 125);
   rr_floating_panel_set_resizable(control->panel, FALSE);
   rr_floating_panel_set_minimizable(control->panel, FALSE);
   GtkWidget *body = rr_floating_panel_body(control->panel);
   gtk_box_set_spacing(GTK_BOX(body), 0);
   GtkWidget *handle = gtk_event_box_new();
   gtk_event_box_set_visible_window(GTK_EVENT_BOX(handle), FALSE);
   GtkWidget *title = gtk_label_new(control->label);
   control->label_widget = title;
   control->move_handle = handle;
   gtk_widget_set_tooltip_text(handle, "Drag label to move; right-click for menu");
   gtk_container_add(GTK_CONTAINER(handle), title);
   gtk_box_pack_start(GTK_BOX(body), handle, FALSE, FALSE, 0);
   rr_floating_panel_set_compact(control->panel, handle);
   g_signal_connect(handle, "button-press-event", G_CALLBACK(routing_compact_context), control);

   gboolean vertical = !g_strcmp0(kind, "vertical");
   gboolean knob = !g_strcmp0(kind, "knob");
   gboolean selector = !g_strcmp0(kind, "selector") || !g_strcmp0(kind, "enum") || !g_strcmp0(kind, "speech");
   GtkWidget *scale =
      gtk_scale_new_with_range(vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, control->minimum, control->maximum, control->step);
   control->value = scale;
   g_object_set_data(G_OBJECT(scale), "rr-compact-control", control);
   gtk_scale_set_draw_value(GTK_SCALE(scale), TRUE);
   gtk_scale_set_digits(GTK_SCALE(scale), 0);
   gtk_widget_set_size_request(scale, vertical ? 34 : 96, vertical ? 90 : 20);
   gtk_widget_set_tooltip_text(scale, "Double-click to reset to the parameter default (0 dB for gains)");
   control->updating = TRUE;
   gtk_range_set_value(GTK_RANGE(scale), routing_compact_current(control));
   control->updating = FALSE;
   g_signal_connect(scale, "value-changed", G_CALLBACK(routing_compact_changed), control);
   gtk_widget_add_events(scale, GDK_BUTTON_PRESS_MASK);
   g_signal_connect(scale, "button-press-event", G_CALLBACK(routing_compact_reset), NULL);
   g_signal_connect(scale, "button-press-event", G_CALLBACK(routing_compact_context), control);
   gtk_box_pack_start(GTK_BOX(body), scale, FALSE, FALSE, 0);
   if (selector) {
      gtk_widget_set_no_show_all(scale, TRUE);
      gtk_widget_hide(scale);
      control->selector = gtk_combo_box_text_new();
      gtk_widget_set_size_request(control->selector, 92, -1);
      gtk_widget_set_tooltip_text(control->selector, !strcmp(kind, "enum") ? "Enum selector: sends the selected string unchanged to the bound backend property"
                                                     : !strcmp(kind, "speech") ? "Five speech threshold presets; emits a normalized numeric value"
                                                                               : "Numeric selector: labels are display-only; sends integer values");
      gtk_box_pack_start(GTK_BOX(body), control->selector, FALSE, FALSE, 0);
      g_signal_connect(control->selector, "changed", G_CALLBACK(routing_compact_selector_changed), control);
      g_signal_connect(control->selector, "button-press-event", G_CALLBACK(routing_compact_context), control);
   }
   routing_compact_apply_widget(control);

   if (knob) {
      gtk_widget_set_no_show_all(scale, TRUE);
      gtk_widget_hide(scale);
      control->knob = gtk_drawing_area_new();
      gtk_widget_set_size_request(control->knob, 62, 68);
      gtk_widget_set_can_focus(control->knob, TRUE);
      gtk_widget_add_events(control->knob, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK);
      g_signal_connect(control->knob, "draw", G_CALLBACK(routing_knob_draw), control);
      g_signal_connect(control->knob, "button-press-event", G_CALLBACK(routing_knob_press), control);
      g_signal_connect(control->knob, "button-press-event", G_CALLBACK(routing_compact_context), control);
      g_signal_connect(control->knob, "motion-notify-event", G_CALLBACK(routing_knob_motion), control);
      g_signal_connect(control->knob, "button-release-event", G_CALLBACK(routing_knob_release), control);
      g_signal_connect(control->knob, "scroll-event", G_CALLBACK(routing_knob_scroll), control);
      gtk_box_pack_start(GTK_BOX(body), control->knob, FALSE, FALSE, 0);
   }
   g_ptr_array_add(routing_compact_controls, control);

   if (!saved_uuid) {
      control->effect_value = gtk_range_get_value(GTK_RANGE(control->value));
      routing_compact_numeric_publish(control, 'S');
      routing_compact_save(control);
   }
   graph_canvas_update_size();
   gtk_widget_show_all(body);
   gboolean bound = !!control->id[0] || !!control->effect_worker[0];
   gtk_widget_set_sensitive(control->value, bound || strcmp(control->kind, "enum") || selector);
   if (control->selector) {
      gtk_widget_set_sensitive(control->selector, bound || selector);
   }
   rr_floating_panel_fit_content(control->panel);

   if (saved_uuid) {
      rr_floating_panel_show(control->panel); /* Restore saved size, location, roll/minimize. */
   } else {
      rr_floating_panel_present(control->panel);
   }
}

/* Save explicit overrides separately from inferred binding metadata. The existing floating-panel manager stores independent panel coordinates. */
static void routing_compact_save(const routing_compact_control_t *control) {
   if (!control || !routing_compact_controls) {
      return;
   }
   GString *ids = g_string_new(NULL);

   for (guint i = 0; i < routing_compact_controls->len; i++) {
      const routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, i);

      if (i) {
         g_string_append_c(ids, ',');
      }
      g_string_append(ids, item->uuid);
   }

   rrclient_database_setting_set("audio.controls.ids", ids->str);
   g_string_free(ids, TRUE);
   const char *fields[] = {"target",  "label",           "kind",    "port",     "channel",  "x",        "y",         "min",   "max",     "step",
                           "unit",    "worker",          "element", "property", "hint-min", "hint-max", "hint-step", "value", "default", "hidden",
                           "choices", "selected-string", "page"};
   char port[4], channel[4], x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE];
   char min[G_ASCII_DTOSTR_BUF_SIZE], max[G_ASCII_DTOSTR_BUF_SIZE], step[G_ASCII_DTOSTR_BUF_SIZE];
   g_snprintf(port, sizeof(port), "%d", control->port ? 1 : 0);
   g_snprintf(channel, sizeof(channel), "%u", control->channel);
   g_ascii_formatd(x, sizeof(x), "%.3f", control->x);
   g_ascii_formatd(y, sizeof(y), "%.3f", control->y);
   g_ascii_formatd(min, sizeof(min), "%.8g", control->minimum);
   g_ascii_formatd(max, sizeof(max), "%.8g", control->maximum);
   g_ascii_formatd(step, sizeof(step), "%.8g", control->step);
   char hmin[G_ASCII_DTOSTR_BUF_SIZE], hmax[G_ASCII_DTOSTR_BUF_SIZE], hstep[G_ASCII_DTOSTR_BUF_SIZE], current[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(hmin, sizeof(hmin), "%.8g", control->hint_min);
   g_ascii_formatd(hmax, sizeof(hmax), "%.8g", control->hint_max);
   g_ascii_formatd(hstep, sizeof(hstep), "%.8g", control->hint_step);
   g_ascii_formatd(current, sizeof(current), "%.8g", control->effect_value);
   char default_text[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(default_text, sizeof(default_text), "%.8g", control->effect_default);
   char page[24];
   g_snprintf(page, sizeof(page), "%u", control->page);
   const char *hidden = control->hidden ? "true" : "false";
   const char *values[] = {control->id,
                           control->has_label ? control->label : "",
                           control->kind,
                           port,
                           channel,
                           x,
                           y,
                           control->has_minimum ? min : "",
                           control->has_maximum ? max : "",
                           control->has_step ? step : "",
                           control->has_unit ? control->unit : "",
                           control->effect_worker,
                           control->effect_element,
                           control->effect_property,
                           hmin,
                           hmax,
                           hstep,
                           current,
                           default_text,
                           hidden,
                           control->choices,
                           control->enum_value,
                           page};

   for (guint i = 0; i < G_N_ELEMENTS(fields); i++) {
      char *key = g_strdup_printf("audio.control.%s.%s", control->uuid, fields[i]);
      rrclient_database_setting_set(key, values[i]);
      g_free(key);
   }
}

static char *routing_compact_field(const char *uuid, const char *field) {
   char *key = g_strdup_printf("audio.control.%s.%s", uuid, field);
   char *value = rrclient_database_setting_get(key);
   g_free(key);

   return value;
}

static gboolean routing_compact_parse_number(const char *input, double *result) {
   if (!input || !*input) {
      return FALSE;
   }
   char *end = NULL;
   double v = g_ascii_strtod(input, &end);

   if (end == input || *end || !isfinite(v)) {
      return FALSE;
   }
   *result = v;

   return TRUE;
}

static void routing_compact_restore(void) {
   if (routing_compact_controls) {
      return;
   }
   char *ids = rrclient_database_setting_get("audio.controls.ids");

   if (!ids || !*ids) {
      g_free(ids);

      return;
   }
   gchar **parts = g_strsplit(ids, ",", 128);

   for (guint i = 0; parts[i]; i++) {
      if (!g_uuid_string_is_valid(parts[i])) {
         continue;
      }
      char *target = routing_compact_field(parts[i], "target");
      char *label = routing_compact_field(parts[i], "label");
      char *kind = routing_compact_field(parts[i], "kind");
      char *port = routing_compact_field(parts[i], "port");
      char *channel = routing_compact_field(parts[i], "channel");
      char *x = routing_compact_field(parts[i], "x");
      char *y = routing_compact_field(parts[i], "y");
      char *minimum = routing_compact_field(parts[i], "min");
      char *maximum = routing_compact_field(parts[i], "max");
      char *step = routing_compact_field(parts[i], "step");
      char *unit = routing_compact_field(parts[i], "unit");
      char *worker = routing_compact_field(parts[i], "worker");
      char *element = routing_compact_field(parts[i], "element");
      char *property = routing_compact_field(parts[i], "property");
      char *hmin = routing_compact_field(parts[i], "hint-min");
      char *hmax = routing_compact_field(parts[i], "hint-max");
      char *hstep = routing_compact_field(parts[i], "hint-step");
      char *value = routing_compact_field(parts[i], "value");
      char *default_text = routing_compact_field(parts[i], "default");
      char *hidden = routing_compact_field(parts[i], "hidden");
      char *page = routing_compact_field(parts[i], "page");
      char *choices = routing_compact_field(parts[i], "choices");
      char *enum_value = routing_compact_field(parts[i], "selected-string");
      double px = 0., py = 0., mn = 0., mx = 0., st = 0.;
      gboolean valid =
         target && strlen(target) < 64 && kind &&
         (!strcmp(kind, "horizontal") || !strcmp(kind, "vertical") || !strcmp(kind, "knob") || !strcmp(kind, "selector") || !strcmp(kind, "enum")) && port &&
         (!strcmp(port, "0") || !strcmp(port, "1")) && channel && (!strcmp(channel, "0") || !strcmp(channel, "1")) && routing_compact_parse_number(x, &px) &&
         routing_compact_parse_number(y, &py) && px >= 0 && py >= 0 && px <= 100000 && py <= 100000;

      if (valid) {
         guint before = routing_compact_controls ? routing_compact_controls->len : 0;
         routing_compact_add(target, channel[0] - '0', port[0] == '1', label, kind, parts[i], px, py);

         if (routing_compact_controls && routing_compact_controls->len > before) {
            routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, routing_compact_controls->len - 1);
            if (page) {
               guint64 id = g_ascii_strtoull(page, NULL, 10);
               for (size_t j = 0; j < rr_logic_page_count(); j++) {
                  rr_page_info_t info;
                  if (rr_logic_page_at(j, &info) && info.id == id) {
                     item->page = info.id;
                     break;
                  }
               }
            }
            gboolean has_mn = routing_compact_parse_number(minimum, &mn);
            gboolean has_mx = routing_compact_parse_number(maximum, &mx);
            gboolean has_st = routing_compact_parse_number(step, &st);

            if (has_mn && has_mx && mx > mn) {
               item->has_minimum = item->has_maximum = TRUE;
               item->minimum = mn;
               item->maximum = mx;
            }

            if (has_st && st > 0) {
               item->has_step = TRUE;
               item->step = st;
            }

            if (unit && *unit) {
               g_strlcpy(item->unit, unit, sizeof(item->unit));
               item->has_unit = TRUE;
            }

            if (worker && *worker && element && *element && property && *property && strlen(worker) < sizeof(item->effect_worker) &&
                strlen(element) < sizeof(item->effect_element) && strlen(property) < sizeof(item->effect_property)) {
               g_strlcpy(item->effect_worker, worker, sizeof(item->effect_worker));
               g_strlcpy(item->effect_element, element, sizeof(item->effect_element));
               g_strlcpy(item->effect_property, property, sizeof(item->effect_property));
               item->hint_min = GRAPH_GAIN_MIN;
               item->hint_max = GRAPH_GAIN_MAX;
               item->hint_step = 1.;
               routing_compact_parse_number(hmin, &item->hint_min);
               routing_compact_parse_number(hmax, &item->hint_max);
               routing_compact_parse_number(hstep, &item->hint_step);
               routing_compact_parse_number(value, &item->effect_value);
               item->effect_default = item->effect_value;
               routing_compact_parse_number(default_text, &item->effect_default);
            } else if (!item->id[0]) {
               routing_compact_parse_number(value, &item->effect_value);
            }
            if (choices && strlen(choices) < sizeof(item->choices)) {
               g_strlcpy(item->choices, choices, sizeof(item->choices));
            }
            if (enum_value && strlen(enum_value) < sizeof(item->enum_value)) {
               g_strlcpy(item->enum_value, enum_value, sizeof(item->enum_value));
            }
            routing_compact_apply_hints(item);
            routing_compact_apply_widget(item);
            item->effect_value = gtk_range_get_value(GTK_RANGE(item->value));
            routing_compact_numeric_publish(item, 'S');

            if (!g_strcmp0(hidden, "true")) {
               item->hidden = TRUE;
               rr_floating_panel_hide(item->panel);
            }
         }
      }
      g_free(target);
      g_free(label);
      g_free(kind);
      g_free(port);
      g_free(channel);
      g_free(x);
      g_free(y);
      g_free(minimum);
      g_free(maximum);
      g_free(step);
      g_free(unit);
      g_free(worker);
      g_free(element);
      g_free(property);
      g_free(hmin);
      g_free(hmax);
      g_free(hstep);
      g_free(value);
      g_free(default_text);
      g_free(hidden);
      g_free(page);
      g_free(choices);
      g_free(enum_value);
   }

   g_strfreev(parts);
   g_free(ids);
   routing_compact_page_update();
   routing_compact_sync();
}

/* Display filters affect only what is painted and hit-tested, never routes. */
enum { ROUTING_VISIBLE_CONTROLS = 1, ROUTING_VISIBLE_EFFECTS, ROUTING_VISIBLE_MODEMS, ROUTING_VISIBLE_LOGIC };

static gboolean routing_saved_visible(const char *key) {
   char *saved = rrclient_database_setting_get(key);
   gboolean visible = !saved || strcmp(saved, "false");
   g_free(saved);
   return visible;
}
#define GRAPH_SHOW_INACTIVE_KEY "audio.graph.show-inactive-blocks"
static void routing_show_inactive_toggled(GtkToggleButton *toggle, gpointer unused) {
   (void)unused;
   routing_show_inactive_blocks = gtk_toggle_button_get_active(toggle);
   rrclient_database_setting_set(GRAPH_SHOW_INACTIVE_KEY, routing_show_inactive_blocks ? "true" : "false");
   graph_canvas_update_size();
}
static void routing_visibility_checkbox_toggled(GtkToggleButton *toggle, gpointer kind) {
   gboolean visible = gtk_toggle_button_get_active(toggle);
   const char *key = NULL;
   switch (GPOINTER_TO_INT(kind)) {
      case ROUTING_VISIBLE_CONTROLS:
         routing_controls_visible = visible;
         key = "audio.graph.show-controls";
         break;
      case ROUTING_VISIBLE_EFFECTS:
         routing_effects_visible = visible;
         key = "audio.graph.show-effects";
         break;
      case ROUTING_VISIBLE_MODEMS:
         routing_modems_visible = visible;
         key = "audio.graph.show-modems";
         break;
      case ROUTING_VISIBLE_LOGIC:
         routing_logic_visible = visible;
         key = "audio.graph.show-logic";
         break;
      default:
         return;
   }
   rrclient_database_setting_set(key, visible ? "true" : "false");
   routing_compact_page_update();
   graph_canvas_update_size();
}
static void routing_snap_checkbox_toggled(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   graph_snap_enabled = gtk_toggle_button_get_active(button);
   rrclient_database_setting_set(GRAPH_SNAP_KEY, graph_snap_enabled ? "true" : "false");
}

/* Controls are neutral diamonds, not PCM nodes. Green sockets and dashed green wires identify parameter signals exclusively. */
#define ROUTING_CONTROL_WIDTH 112.
#define ROUTING_CONTROL_HEIGHT 58.
static void routing_compact_bounds(double *width, double *height) {
   if (!routing_compact_controls) {
      return;
   }

   for (guint i = 0; i < routing_compact_controls->len; i++) {
      const routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, i);
      if (!routing_compact_on_page(item)) {
         continue;
      }
      *width = MAX(*width, item->x + ROUTING_CONTROL_WIDTH + GRAPH_LAYOUT_MARGIN);
      *height = MAX(*height, item->y + ROUTING_CONTROL_HEIGHT + GRAPH_LAYOUT_MARGIN);
   }
}

static gboolean routing_compact_target(const routing_compact_control_t *item, double *x, double *y) {
   if (item->effect_worker[0]) {
      return routing_effect_parameter_location(item->effect_worker, item->effect_element, item->effect_property, x, y);
   }

   if (!graph_snapshot) {
      return FALSE;
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

      if (!routing_same_source(node->id, item->id) || graph_missing_since[i] || !routing_gain_supported(node)) {
         continue;
      }
      /* The target socket is painted over the L/R trim's actual slider. Keep that control pin visually separate from the PCM connector. */
      *x = graph_gain_x(node);
      *y = graph_gain_y(routing_node_y(node), item->channel);

      return TRUE;
   }

   return FALSE;
}

static void routing_compact_output_corner(const routing_compact_control_t *item, double tx, double ty, double *out_x, double *out_y) {
   const double corners[4][2] = {{item->x, item->y + ROUTING_CONTROL_HEIGHT / 2.},
                                 {item->x + ROUTING_CONTROL_WIDTH / 2., item->y},
                                 {item->x + ROUTING_CONTROL_WIDTH, item->y + ROUTING_CONTROL_HEIGHT / 2.},
                                 {item->x + ROUTING_CONTROL_WIDTH / 2., item->y + ROUTING_CONTROL_HEIGHT}};
   double best = G_MAXDOUBLE;
   guint nearest = 2;

   for (guint k = 0; k < G_N_ELEMENTS(corners); k++) {
      double dx = tx - corners[k][0], dy = ty - corners[k][1];
      double distance = dx * dx + dy * dy;

      if (distance < best) {
         best = distance;
         nearest = k;
      }
   }

   *out_x = corners[nearest][0];
   *out_y = corners[nearest][1];
}

static void routing_compact_draw(cairo_t *cr) {
   if (!routing_controls_visible || !routing_compact_controls) {
      return;
   }

   for (guint i = 0; i < routing_compact_controls->len; i++) {
      const routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, i);
      if (!routing_compact_on_page(item)) {
         continue;
      }
      const double cx = item->x + ROUTING_CONTROL_WIDTH / 2.;
      const double cy = item->y + ROUTING_CONTROL_HEIGHT / 2.;
      double tx, ty;
      gboolean target = routing_compact_target(item, &tx, &ty);

      if (routing_control_drag_index == (gint)i && routing_control_drag_wire) {
         tx = item->pointer_x;
         ty = item->pointer_y;
         target = TRUE;
      }
      double start_x, start_y;
      routing_compact_output_corner(item, target ? tx : item->x + ROUTING_CONTROL_WIDTH + 40., target ? ty : cy, &start_x, &start_y);

      if (target) {
         cairo_set_source_rgba(cr, .24, .84, .38, .90);
         cairo_set_line_width(cr, 2.2);
         const double dash[] = {5., 4.};
         cairo_set_dash(cr, dash, 2, 0.);
         double mx = (start_x + tx) / 2., my = (start_y + ty) / 2.;
         cairo_move_to(cr, start_x, start_y);

         if (fabs(tx - start_x) >= fabs(ty - start_y)) {
            cairo_curve_to(cr, mx, start_y, mx, ty, tx, ty);
         } else {
            cairo_curve_to(cr, start_x, my, tx, my, tx, ty);
         }
         cairo_stroke(cr);
         cairo_set_dash(cr, NULL, 0, 0);
         cairo_arc(cr, tx, ty, 5.5, 0, 2 * G_PI);
         cairo_set_line_width(cr, 2.);
         cairo_stroke(cr);
      }
      cairo_new_path(cr);
      cairo_move_to(cr, item->x, cy);
      cairo_line_to(cr, cx, item->y);
      cairo_line_to(cr, item->x + ROUTING_CONTROL_WIDTH, cy);
      cairo_line_to(cr, cx, item->y + ROUTING_CONTROL_HEIGHT);
      cairo_close_path(cr);
      /* Distinct diamond silhouette, neutral body. Green is reserved for control sockets/wiring, like the other port colors. */
      cairo_set_source_rgba(cr, .23, .24, .27, .96);
      cairo_fill_preserve(cr);
      cairo_set_source_rgb(cr, .60, .63, .68);
      cairo_set_line_width(cr, 1.7);
      cairo_stroke(cr);
      cairo_arc(cr, start_x, start_y, 5., 0, 2 * G_PI);
      cairo_set_source_rgb(cr, .24, .84, .38);
      cairo_fill(cr);
      cairo_set_source_rgb(cr, .94, .97, 1.);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 10.);
      cairo_text_extents_t ext;
      cairo_text_extents(cr, item->label, &ext);
      cairo_move_to(cr, cx - ext.width / 2. - ext.x_bearing, cy - 1.);
      cairo_show_text(cr, item->label);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, 8.);
      const char *subtitle = item->kind[0] ? item->kind : "control";
      cairo_text_extents(cr, subtitle, &ext);
      cairo_move_to(cr, cx - ext.width / 2. - ext.x_bearing, cy + 12.);
      cairo_show_text(cr, subtitle);
   }
}

static void routing_compact_properties(routing_compact_control_t *item) {
   GtkWidget *owner = gtk_widget_get_toplevel(graph_canvas);
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Control Properties", GTK_IS_WINDOW(owner) ? GTK_WINDOW(owner) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);
   GtkWidget *fields[6];
   const char *captions[] = {"Label", "Minimum", "Maximum", "Step", "Unit", "Choice labels"};
   char min[G_ASCII_DTOSTR_BUF_SIZE], max[G_ASCII_DTOSTR_BUF_SIZE];
   char step[G_ASCII_DTOSTR_BUF_SIZE];
   g_ascii_formatd(min, sizeof(min), "%g", item->minimum);
   g_ascii_formatd(max, sizeof(max), "%g", item->maximum);
   g_ascii_formatd(step, sizeof(step), "%g", item->step);
   const char *values[] = {item->has_label ? item->label : "", item->has_minimum ? min : "",     item->has_maximum ? max : "",
                           item->has_step ? step : "",         item->has_unit ? item->unit : "", item->choices};

   for (unsigned i = 0; i < 6; i++) {
      GtkWidget *label = gtk_label_new(captions[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_END);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      fields[i] = gtk_entry_new();
      gtk_entry_set_max_length(GTK_ENTRY(fields[i]), i == 0 ? 31 : i == 4 ? 15 : i == 5 ? 1023 : 24);
      gtk_entry_set_text(GTK_ENTRY(fields[i]), values[i]);
      gtk_entry_set_placeholder_text(GTK_ENTRY(fields[i]), i == 0 ? item->label : i == 1 ? min : i == 2 ? max : i == 3 ? step : item->unit);
      if (i == 5) {
         gtk_entry_set_placeholder_text(GTK_ENTRY(fields[i]),
                                        !strcmp(item->kind, "enum") ? "USB, LSB, AM, FM (literal backend values)" : "Off, RX, TX (numeric display labels)");
      }
      gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
   }

   GtkWidget *hint = gtk_label_new("Leave a property blank to inherit from the bound parameter. "
                                   "Gain pins currently support -60…+12 dB; LV2 port metadata will supply its own ranges.");
   gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
   gtk_grid_attach(GTK_GRID(grid), hint, 0, 6, 2, 1);
   gtk_widget_show_all(dialog);
   while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *name = gtk_entry_get_text(GTK_ENTRY(fields[0]));
      const char *unit = gtk_entry_get_text(GTK_ENTRY(fields[4]));
      const char *str_min = gtk_entry_get_text(GTK_ENTRY(fields[1]));
      const char *str_max = gtk_entry_get_text(GTK_ENTRY(fields[2]));
      const char *str_step = gtk_entry_get_text(GTK_ENTRY(fields[3]));
      double allowed_min = item->effect_worker[0] ? item->hint_min : !item->id[0] ? -1000000000. : GRAPH_GAIN_MIN;
      double allowed_max = item->effect_worker[0] ? item->hint_max : !item->id[0] ? 1000000000. : GRAPH_GAIN_MAX;
      double mn = allowed_min, mx = allowed_max, st = item->step;
      gboolean hm = routing_compact_parse_number(str_min, &mn);
      gboolean hx = routing_compact_parse_number(str_max, &mx);
      gboolean hs = routing_compact_parse_number(str_step, &st);
      gboolean valid = (!*str_min || hm) && (!*str_max || hx) && (!*str_step || hs) && st > 0 && mn < mx && mn >= allowed_min && mx <= allowed_max &&
                       (strcmp(item->kind, "selector") || (floor(mn) == mn && floor(mx) == mx && floor(st) == st));

      if (!valid) {
         GtkWidget *error = gtk_message_dialog_new(GTK_WINDOW(dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                                                   "Use finite numbers with min < max, a positive step and "
                                                   "limits within the target's supported range.");
         gtk_dialog_run(GTK_DIALOG(error));
         gtk_widget_destroy(error);
         continue;
      }
      item->has_label = *name != 0;

      if (item->has_label) {
         g_strlcpy(item->label, name, sizeof(item->label));
      }
      item->has_unit = *unit != 0;

      if (item->has_unit) {
         g_strlcpy(item->unit, unit, sizeof(item->unit));
      }
      item->has_minimum = hm;
      item->has_maximum = hx;
      item->has_step = hs;
      item->minimum = mn;
      item->maximum = mx;
      item->step = st;
      /* Numeric selectors use display-only names. Enum selectors transmit
       * these literal strings to the backend, not their ordinal indices. */
      const char *labels = gtk_entry_get_text(GTK_ENTRY(fields[5]));
      g_strlcpy(item->choices, labels, sizeof(item->choices));
      routing_compact_apply_hints(item);
      routing_compact_apply_widget(item);
      item->effect_value = gtk_range_get_value(GTK_RANGE(item->value));
      routing_compact_numeric_publish(item, 'S');
      routing_compact_save(item);
      graph_canvas_update_size();
      break;
   }
   gtk_widget_destroy(dialog);
}

static gboolean routing_compact_graph_menu(GdkEventButton *event, double x, double y) {
   if (!event || !routing_controls_visible || !routing_compact_controls) {
      return FALSE;
   }
   for (gint i = (gint)routing_compact_controls->len - 1; i >= 0; i--) {
      routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, i);
      if (!routing_compact_on_page(item)) {
         continue;
      }
      double cx = item->x + ROUTING_CONTROL_WIDTH / 2., cy = item->y + ROUTING_CONTROL_HEIGHT / 2.;
      if (fabs(x - cx) / (ROUTING_CONTROL_WIDTH / 2.) + fabs(y - cy) / (ROUTING_CONTROL_HEIGHT / 2.) > 1.15) {
         continue;
      }
      return routing_compact_context(graph_canvas, event, item);
   }
   return FALSE;
}

static gboolean routing_compact_hit(double x, double y, gboolean dbl) {
   if (!routing_controls_visible || !routing_compact_controls) {
      return FALSE;
   }

   for (gint i = (gint)routing_compact_controls->len - 1; i >= 0; i--) {
      routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, i);
      if (!routing_compact_on_page(item)) {
         continue;
      }
      double cy = item->y + ROUTING_CONTROL_HEIGHT / 2.;
      double cx = item->x + ROUTING_CONTROL_WIDTH / 2.;

      /* Diamond hit region, including a small radius around the green pin. */
      if (fabs(x - cx) / (ROUTING_CONTROL_WIDTH / 2.) + fabs(y - cy) / (ROUTING_CONTROL_HEIGHT / 2.) > 1.15) {
         continue;
      }

      if (dbl) {
         routing_compact_properties(item);

         return TRUE;
      }
      routing_control_drag_index = i;
      double tx, ty, px, py;
      gboolean bound = routing_compact_target(item, &tx, &ty);
      routing_compact_output_corner(item, bound ? tx : item->x + ROUTING_CONTROL_WIDTH + 40., bound ? ty : cy, &px, &py);
      routing_control_drag_wire = hypot(x - px, y - py) <= 16.;
      item->start_x = x - item->x;
      item->start_y = y - item->y;
      item->pointer_x = x;
      item->pointer_y = y;
      item->position_dirty = FALSE;

      return TRUE;
   }

   return FALSE;
}

static gboolean routing_compact_drag_motion(double x, double y) {
   if (!routing_compact_controls || routing_control_drag_index < 0 || (guint)routing_control_drag_index >= routing_compact_controls->len) {
      return FALSE;
   }
   routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, routing_control_drag_index);

   if (routing_control_drag_wire) {
      item->pointer_x = x;
      item->pointer_y = y;
   } else {
      double nx = CLAMP(x - item->start_x, 0., 100000.);
      double ny = CLAMP(y - item->start_y, 0., 100000.);

      if (fabs(nx - item->x) > .1 || fabs(ny - item->y) > .1) {
         item->position_dirty = TRUE;
      }
      item->x = nx;
      item->y = ny;
   }
   graph_canvas_update_size();

   return TRUE;
}

static gboolean routing_compact_drag_release(double x, double y) {
   if (!routing_compact_controls || routing_control_drag_index < 0 || (guint)routing_control_drag_index >= routing_compact_controls->len) {
      return FALSE;
   }
   routing_compact_control_t *item = g_ptr_array_index(routing_compact_controls, routing_control_drag_index);

   if (routing_control_drag_wire) {
      if (graph_snapshot && strcmp(item->kind, "enum")) {
         for (guint j = 0; j < graph_snapshot->node_count; j++) {
            const rr_ag_view_node_t *node = &graph_snapshot->nodes[j];
            unsigned slot = 0;
            if (!g_str_has_prefix(node->id, "osc.") || sscanf(node->id, "osc.%u", &slot) != 1 || slot < 1 || slot > RR_AUDIO_OSC_MAX ||
                graph_missing_since[j]) {
               continue;
            }
            const char *properties[] = {"frequency", "level", "waveform"};
            for (unsigned k = 0; k < G_N_ELEMENTS(properties); k++) {
               if (hypot(x - routing_node_x(node), y - routing_node_y(node) - 55. - 19. * k) > routing_pin_radius()) {
                  continue;
               }
               rr_audio_osc_control_request_t req = {.action = 'B', .slot = slot};
               g_snprintf(req.source, sizeof(req.source), "control.%s", item->uuid);
               g_strlcpy(req.property, properties[k], sizeof(req.property));
               routing_compact_numeric_publish(item, 'S');
               audio_request_oscillator_control(&req);
               routing_control_drag_index = -1;
               routing_control_drag_wire = FALSE;
               routing_queue();
               graph_canvas_update_size();
               return TRUE;
            }
         }
      }
      /* Basic slider/knob controls publish NUMBER values, independent of
       * the target device. Utility inputs accepting control values bind
       * through the same typed 'C' operation (including Beep Buster dB).
       * Boolean control inputs use the DSP control threshold, not a PCM wire.
       * Do not treat arbitrary serial/text/PTT inputs as numeric controls. */
      if (graph_snapshot && strcmp(item->kind, "enum")) {
         for (guint j = 0; j < graph_snapshot->node_count; j++) {
            const rr_ag_view_node_t *node = &graph_snapshot->nodes[j];
            unsigned slot = 0;
            char extra = 0;
            rr_audio_utility_info_t info;
            if (sscanf(node->id, "proc.utility.%u%c", &slot, &extra) != 1 ||
                !rr_audio_utility_get(slot, &info) || graph_missing_since[j])
               continue;
            guint count = 0;
            const rr_gtk_graph_port_t *ports = routing_utility_ports(info.kind, slot, &count);
            for (guint k = 0; k < count; k++) {
               /* A generic control may feed the utility's numeric or
                * boolean CONTROL socket. Other boolean pins (PTT/COS etc)
                * are not generic writable controls and remain protected. */
               const gboolean compatible =
                  ports[k].signal == RR_GTK_GRAPH_SIGNAL_NUMBER ||
                  (ports[k].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN &&
                   ports[k].name && (!strcmp(ports[k].name, "CONTROL") ||
                                      !strcmp(ports[k].name, "ENABLE")));
               if (ports[k].output || !compatible ||
                   hypot(x - routing_node_x(node) - ports[k].x,
                         y - routing_node_y(node) - ports[k].y) > routing_pin_radius() + 4.)
                  continue;
               rr_audio_utility_request_t req = {.action = 'C', .slot = slot};
               g_snprintf(req.source, sizeof(req.source), "control.%s", item->uuid);
               routing_compact_numeric_publish(item, 'S');
               rr_audio_utility_request(&req);
               routing_control_drag_index = -1;
               routing_control_drag_wire = FALSE;
               routing_queue();
               graph_canvas_update_size();
               return TRUE;
            }
         }
      }
      routing_effect_port_t effect = {0};

      if (routing_effect_pin_at(x, y, &effect)) {
         routing_compact_set_effect(item, &effect);
         routing_control_drag_index = -1;
         routing_control_drag_wire = FALSE;
         graph_canvas_update_size();

         return TRUE;
      }
      gint index = -1, channel = -1;
      gboolean port = FALSE;

      if (graph_gain_at(x, y, &index, &channel, &port) && index >= 0 && graph_snapshot && channel >= 0) {
         const rr_ag_view_node_t *target = &graph_snapshot->nodes[index];
         g_strlcpy(item->id, target->id, sizeof(item->id));
         item->effect_worker[0] = item->effect_element[0] = item->effect_property[0] = 0;
         item->channel = (unsigned)channel;
         item->port = port;
         routing_compact_apply_hints(item);
         routing_compact_apply_widget(item);
         routing_compact_save(item);
      }
   } else if (item->position_dirty) {
      routing_compact_save(item);
   }
   routing_control_drag_index = -1;
   routing_control_drag_wire = FALSE;
   graph_canvas_update_size();

   return TRUE;
}

/* Inspect the exact configured client pipeline, never instantiate effects on the GTK audio path. This object is not PLAYING and is discarded after collecting
 * metadata; the live instance belongs to the fwdsp subprocess. */

#ifdef RR_HAVE_GSTREAMER
/* Discover numeric LV2 control metadata without ever starting the plugin in GTK. Both embedded and standalone fwdsp workers use this catalog. */
static void routing_lv2_properties(GtkComboBoxText *choice, GHashTable *ports, GstElement *element, const char *worker) {
   guint count = 0;
   GParamSpec **specs = g_object_class_list_properties(G_OBJECT_GET_CLASS(element), &count);

   for (guint j = 0; j < count; j++) {
      GParamSpec *spec = specs[j];

      if (!(spec->flags & G_PARAM_WRITABLE) || (spec->flags & G_PARAM_CONSTRUCT_ONLY)) {
         continue;
      }
      routing_effect_port_t meta = {0};
      g_strlcpy(meta.worker, worker, sizeof(meta.worker));
      g_strlcpy(meta.element, GST_OBJECT_NAME(element), sizeof(meta.element));
      g_strlcpy(meta.property, spec->name, sizeof(meta.property));
      meta.step = .01;

      if (G_IS_PARAM_SPEC_DOUBLE(spec)) {
         GParamSpecDouble *v = G_PARAM_SPEC_DOUBLE(spec);
         meta.low = v->minimum;
         meta.high = v->maximum;
         meta.initial = v->default_value;
      } else if (G_IS_PARAM_SPEC_FLOAT(spec)) {
         GParamSpecFloat *v = G_PARAM_SPEC_FLOAT(spec);
         meta.low = v->minimum;
         meta.high = v->maximum;
         meta.initial = v->default_value;
      } else if (G_IS_PARAM_SPEC_INT(spec)) {
         GParamSpecInt *v = G_PARAM_SPEC_INT(spec);
         meta.low = v->minimum;
         meta.high = v->maximum;
         meta.initial = v->default_value;
         meta.step = 1.;
      } else if (G_IS_PARAM_SPEC_UINT(spec)) {
         GParamSpecUInt *v = G_PARAM_SPEC_UINT(spec);
         meta.low = v->minimum;
         meta.high = v->maximum;
         meta.initial = v->default_value;
         meta.step = 1.;
      } else if (G_IS_PARAM_SPEC_BOOLEAN(spec)) {
         GParamSpecBoolean *v = G_PARAM_SPEC_BOOLEAN(spec);
         meta.low = 0.;
         meta.high = 1.;
         meta.initial = v->default_value;
         meta.step = 1.;
      } else if (G_IS_PARAM_SPEC_STRING(spec)) {
         meta.string_property = TRUE;
         meta.low = 0.;
         meta.high = 1.;
         meta.step = 1.;
      } else {
         continue;
      }

      if (!isfinite(meta.low) || !isfinite(meta.high) || meta.high <= meta.low) {
         continue;
      }
      /* The launch description can override the plugin's default. Read that configured value, not merely GParamSpec's default. */
      GValue actual = G_VALUE_INIT;
      g_value_init(&actual, G_PARAM_SPEC_VALUE_TYPE(spec));
      g_object_get_property(G_OBJECT(element), spec->name, &actual);

      if (G_VALUE_HOLDS_DOUBLE(&actual)) {
         meta.initial = g_value_get_double(&actual);
      } else if (G_VALUE_HOLDS_FLOAT(&actual)) {
         meta.initial = g_value_get_float(&actual);
      } else if (G_VALUE_HOLDS_INT(&actual)) {
         meta.initial = g_value_get_int(&actual);
      } else if (G_VALUE_HOLDS_UINT(&actual)) {
         meta.initial = g_value_get_uint(&actual);
      } else if (G_VALUE_HOLDS_BOOLEAN(&actual)) {
         meta.initial = g_value_get_boolean(&actual) ? 1. : 0.;
      } else if (G_VALUE_HOLDS_STRING(&actual)) {
         const char *current = g_value_get_string(&actual);
         g_strlcpy(meta.initial_string, current ? current : "", sizeof(meta.initial_string));
      }
      g_value_unset(&actual);
      gchar *id = g_strdup_printf("E|%s|%s|%s", meta.worker, meta.element, meta.property);
      gchar *label = g_strdup_printf("%s / %s / %s", meta.worker, meta.element, g_param_spec_get_nick(spec));
      routing_effect_port_t *saved = g_new(routing_effect_port_t, 1);
      *saved = meta;
      g_hash_table_replace(ports, g_strdup(id), saved);
      gtk_combo_box_text_append(choice, id, label);
      g_free(label);
      g_free(id);
   }

   g_free(specs);
}

static void routing_effect_choices(GtkComboBoxText *choice, GHashTable *ports) {
   const struct {
      const char *config, *worker;
   } sources[] = {{"pipeline:sink.client.mix", "sink.client.dsp0"}, {"pipeline:src.client.dsp0", "src.client.dsp0"}};

   if (!gst_is_initialized()) {
      gst_init(NULL, NULL);
   }

   for (guint s = 0; s < G_N_ELEMENTS(sources); s++) {
      const char *launch = cfg_get(sources[s].config);

      if (!launch || !*launch) {
         continue;
      }
      GError *error = NULL;
      GstElement *pipe = gst_parse_launch(launch, &error);

      if (error) {
         g_clear_error(&error);

         if (pipe) {
            gst_object_unref(pipe);
         }
         continue;
      }

      if (!pipe) {
         continue;
      }

      if (!GST_IS_BIN(pipe)) {
         gst_object_unref(pipe);
         continue;
      }
      GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipe));
      GValue value = G_VALUE_INIT;
      while (gst_iterator_next(it, &value) == GST_ITERATOR_OK) {
         GstElement *element = g_value_get_object(&value);
         GstElementFactory *factory = gst_element_get_factory(element);
         const char *provider = factory ? gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(factory)) : NULL;

         if (g_strcmp0(provider, "lv2")) {
            g_value_reset(&value);
            continue;
         }
         routing_lv2_properties(choice, ports, element, sources[s].worker);
         g_value_reset(&value);
      }

      if (G_VALUE_TYPE(&value)) {
         g_value_unset(&value);
      }
      gst_iterator_free(it);
      gst_object_unref(pipe);
   }

   /* Standalone effect instances are owned by Routing, not by a configured capture/playback pipeline. Inspect their factories using a temporary stopped
    * element; "effect" is also the name inside their fwdsp child. */
   for (guint slot = 1; slot <= RR_AUDIO_EFFECT_MAX; slot++) {
      gchar *key = g_strdup_printf("audio.lv2.%u.factory", slot);
      gchar *name = rrclient_database_setting_get(key);
      g_free(key);

      if (!name || !*name) {
         g_free(name);
         continue;
      }
      GstElement *element = gst_element_factory_make(name, "effect");

      if (element) {
         gchar *worker = g_strdup_printf("proc.lv2.%u", slot);
         routing_lv2_properties(choice, ports, element, worker);
         g_free(worker);
         gst_object_unref(element);
      }
      g_free(name);
   }
}

#else
static void routing_effect_choices(GtkComboBoxText *choice, GHashTable *ports) {
   (void)choice;
   (void)ports;
}

#endif
/* A control-only inventory of the LV2 instances embedded in local GStreamer pipelines. The live DSP remains in fwdsp; these blocks merely expose its named
 * parameter sockets and never move audio. */
typedef struct {
   char *id;
   char worker[64], element[96];
   gboolean standalone;
   GPtrArray *ports; /* routing_effect_port_t, copied from registry metadata */
} routing_effect_block_t;
static GPtrArray *routing_effect_blocks;
static gint routing_effect_drag_index = -1;
static double routing_effect_drag_x, routing_effect_drag_y;
/* Parameter sockets live on the audio-free horizontal edges. Reserve up to three bottom slots initially; remaining controls use the top edge. Wider effects
 * grow to fit every label without overlapping sockets. */
#define ROUTING_EFFECT_W 235.
#define ROUTING_EFFECT_SLOT 106.
#define ROUTING_EFFECT_MARGIN 20.
#define ROUTING_EFFECT_PIN_R 5.
static guint routing_effect_bottom_count(const routing_effect_block_t *block) {
   return MIN(block->ports->len, 3u);
}

static double routing_effect_width(const routing_effect_block_t *block) {
   if (block->standalone) {
      return RR_GTK_GRAPH_NODE_W;
   }
   guint bottom = routing_effect_bottom_count(block);
   guint top = block->ports->len - bottom;

   return MAX(ROUTING_EFFECT_W, 2. * ROUTING_EFFECT_MARGIN + MAX(bottom, top) * ROUTING_EFFECT_SLOT);
}

static double routing_effect_height(const routing_effect_block_t *block) {
   if (block->standalone) {
      return RR_GTK_GRAPH_NODE_H;
   }

   return block->ports->len > 3 ? 112. : 90.;
}

/* Shared by rendering, hit-testing and green-wire endpoints. */
static void routing_effect_socket(const routing_effect_block_t *block, const routing_position_t *pos, guint index, double *x, double *y, gboolean *top) {
   guint bottom = routing_effect_bottom_count(block);
   *top = index >= bottom;
   guint count = *top ? block->ports->len - bottom : bottom;
   guint column = *top ? index - bottom : index;
   *x = pos->x + (column + 1.) * routing_effect_width(block) / (count + 1.);
   *y = pos->y + (*top ? 0. : routing_effect_height(block));
}

static void routing_effect_block_free(gpointer ptr) {
   routing_effect_block_t *b = ptr;
   g_free(b->id);
   g_ptr_array_unref(b->ports);
   g_free(b);
}

static gint routing_effect_block_cmp(gconstpointer a, gconstpointer b) {
   const routing_effect_block_t *x = *(routing_effect_block_t *const *)a;
   const routing_effect_block_t *y = *(routing_effect_block_t *const *)b;

   return strcmp(x->id, y->id);
}

static gint routing_effect_port_cmp(gconstpointer a, gconstpointer b) {
   const routing_effect_port_t *x = *(routing_effect_port_t *const *)a;
   const routing_effect_port_t *y = *(routing_effect_port_t *const *)b;

   return strcmp(x->property, y->property);
}

static void routing_effect_refresh(void) {
   GHashTable *prior = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   if (routing_effect_blocks) {
      for (guint j = 0; j < routing_effect_blocks->len; j++) {
         const routing_effect_block_t *old = g_ptr_array_index(routing_effect_blocks, j);
         g_hash_table_add(prior, g_strdup(old->id));
      }
   }
   if (routing_effect_blocks) {
      g_ptr_array_unref(routing_effect_blocks);
      routing_effect_blocks = NULL;
   }
   routing_effect_drag_index = -1;
   routing_effect_blocks = g_ptr_array_new_with_free_func(routing_effect_block_free);
   GHashTable *ports = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   GtkWidget *dummy = gtk_combo_box_text_new();
   routing_effect_choices(GTK_COMBO_BOX_TEXT(dummy), ports);
   gtk_widget_destroy(dummy);
   GHashTableIter it;
   gpointer value;
   g_hash_table_iter_init(&it, ports);
   while (g_hash_table_iter_next(&it, NULL, &value)) {
      routing_effect_port_t *port = value;
      routing_effect_block_t *block = NULL;

      for (guint i = 0; i < routing_effect_blocks->len; i++) {
         routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);

         if (!strcmp(b->worker, port->worker) && !strcmp(b->element, port->element)) {
            block = b;
            break;
         }
      }

      if (!block) {
         block = g_new0(routing_effect_block_t, 1);
         g_strlcpy(block->worker, port->worker, sizeof(block->worker));
         g_strlcpy(block->element, port->element, sizeof(block->element));
         block->standalone = g_str_has_prefix(block->worker, "proc.lv2.");
         block->id = block->standalone ? g_strdup(block->worker) : g_strdup_printf("lv2.%s.%s", block->worker, block->element);
         block->ports = g_ptr_array_new_with_free_func(g_free);
         g_ptr_array_add(routing_effect_blocks, block);
      }
      routing_effect_port_t *copy = g_new(routing_effect_port_t, 1);
      *copy = *port;
      g_ptr_array_add(block->ports, copy);
   }
   g_hash_table_unref(ports);
   g_ptr_array_sort(routing_effect_blocks, routing_effect_block_cmp);
   double y = GRAPH_LAYOUT_MARGIN;

   for (guint i = 0; i < routing_effect_blocks->len; i++) {
      routing_effect_block_t *block = g_ptr_array_index(routing_effect_blocks, i);
      g_ptr_array_sort(block->ports, routing_effect_port_cmp);
      routing_position_t *pos = routing_position(block->id);
      if (routing_effect_place_pending && block->standalone && !g_hash_table_contains(prior, block->id) &&
          g_get_monotonic_time() < routing_effect_place_until_us) {
         pos->x = MAX(0., routing_effect_place_x - 80.);
         pos->y = MAX(0., routing_effect_place_y - 56.);
         pos->pinned = TRUE;
         routing_position_save(block->id, pos);
         routing_graph_select(block->id, TRUE);
         routing_effect_place_pending = FALSE;
      }

      if (!block->standalone && !pos->pinned && !pos->x && !pos->y) {
         pos->x = GRAPH_LAYOUT_MARGIN + GRAPH_LAYOUT_GAP_X * 5.;
         pos->y = y;
      }
      y += routing_effect_height(block) + 24.;
   }

   if (g_get_monotonic_time() >= routing_effect_place_until_us) {
      routing_effect_place_pending = FALSE;
   }
   g_hash_table_unref(prior);
   routing_compact_sync();
   graph_canvas_update_size();
}

static void routing_effect_bounds(double *width, double *height) {
   if (!routing_effect_blocks) {
      return;
   }

   for (guint i = 0; i < routing_effect_blocks->len; i++) {
      const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);
      const routing_position_t *pos = routing_position(b->id);

      if (b->standalone || !routing_block_on_page(b->id)) {
         continue; /* Already measured or on another page. */
      }
      *width = MAX(*width, pos->x + routing_effect_width(b) + GRAPH_LAYOUT_MARGIN);
      *height = MAX(*height, pos->y + routing_effect_height(b) + GRAPH_LAYOUT_MARGIN);
   }
}

static gboolean routing_effect_parameter_location(const char *worker, const char *element, const char *property, double *x, double *y) {
   if (!routing_effect_blocks) {
      return FALSE;
   }

   for (guint i = 0; i < routing_effect_blocks->len; i++) {
      const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);

      if (strcmp(worker, b->worker) || strcmp(element, b->element)) {
         continue;
      }
      routing_position_t *pos = routing_position(b->id);

      for (guint j = 0; j < b->ports->len; j++) {
         const routing_effect_port_t *port = g_ptr_array_index(b->ports, j);

         if (strcmp(port->property, property)) {
            continue;
         }
         gboolean top;
         routing_effect_socket(b, pos, j, x, y, &top);

         return TRUE;
      }
   }

   return FALSE;
}

static gboolean routing_effect_pin_at(double x, double y, routing_effect_port_t *out) {
   if (!routing_effects_visible || !routing_effect_blocks) {
      return FALSE;
   }

   for (guint i = 0; i < routing_effect_blocks->len; i++) {
      const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);
      if (!routing_block_on_page(b->id)) {
         continue;
      }
      const routing_position_t *pos = routing_position(b->id);

      for (guint j = 0; j < b->ports->len; j++) {
         double px, py;
         gboolean top;
         routing_effect_socket(b, pos, j, &px, &py, &top);

         if (hypot(x - px, y - py) <= 12.) {
            *out = *(routing_effect_port_t *)g_ptr_array_index(b->ports, j);

            return TRUE;
         }
      }
   }

   return FALSE;
}

static void routing_effect_draw(cairo_t *cr) {
   if (!routing_effects_visible || !routing_effect_blocks) {
      return;
   }

   for (guint i = 0; i < routing_effect_blocks->len; i++) {
      const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);
      if (!routing_block_on_page(b->id)) {
         continue;
      }
      const routing_position_t *pos = routing_position(b->id);
      double h = routing_effect_height(b);
      /* The PCM graph draws standalone LV2 blocks when their worker is present in its snapshot. If a worker has not appeared yet, render a complete placeholder
       * body instead of orphan control sockets. */
      gboolean graph_has_block = FALSE;

      if (b->standalone && graph_snapshot) {
         for (guint n = 0; n < graph_snapshot->node_count; n++) {
            if (!strcmp(graph_snapshot->nodes[n].id, b->id)) {
               graph_has_block = TRUE;
               break;
            }
         }
      }

      if (!graph_has_block) {
         cairo_rectangle(cr, pos->x, pos->y, routing_effect_width(b), h);
         cairo_set_source_rgba(cr, .17, .19, .23, .95);
         cairo_fill_preserve(cr);
         cairo_set_source_rgb(cr, .50, .53, .60);
         cairo_set_line_width(cr, 1.5);
         cairo_stroke(cr);
      }
      cairo_set_source_rgb(cr, .92, .94, .97);
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
      cairo_set_font_size(cr, 11.);
      char title[105];
      g_snprintf(title, sizeof(title), "LV2  %.84s", b->element);

      if (!b->standalone || !graph_has_block) {
         /* Top-edge ports claim the first label row. Keep the effect identity centered between upper and lower control labels. */
         double heading_y = pos->y + (b->ports->len > 3 ? 56. : 22.);
         cairo_move_to(cr, pos->x + 13., heading_y);
         cairo_show_text(cr, title);
         cairo_set_font_size(cr, 9.);
         cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
         cairo_move_to(cr, pos->x + 13., heading_y + 14.);
         cairo_show_text(cr, b->worker);
      }

      for (guint j = 0; j < b->ports->len; j++) {
         const routing_effect_port_t *port = g_ptr_array_index(b->ports, j);
         double px, py;
         gboolean top;
         routing_effect_socket(b, pos, j, &px, &py, &top);
         /* Parameter sockets terminate on the original top/bottom edge.
          * Use three vertical chevrons rather than a round jack: up is
          * output, down is input. Hit testing and wiring keep (px,py). */
         cairo_save(cr);
         cairo_set_source_rgb(cr, .24, .84, .38);
         cairo_set_line_width(cr, 1.9);
         cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
         for (unsigned chevron = 0; chevron < 3; chevron++) {
            double dy = top ? 1. : -1.;
            double tip = py + dy * (2. + chevron * 3.);
            cairo_move_to(cr, px - 4., tip - dy * 4.);
            cairo_line_to(cr, px, tip);
            cairo_line_to(cr, px + 4., tip - dy * 4.);
         }
         cairo_stroke(cr);
         cairo_restore(cr);
         cairo_set_source_rgb(cr, .92, .94, .97);
         /* Use the entire free lane between neighboring ports before
          * ellipsizing. The old fixed 9-character vertical tags truncated
          * LV2 names and protruded far beyond the block silhouette. */
         const char *text = port->property;
         const guint bottom = routing_effect_bottom_count(b);
         const guint count = top ? b->ports->len - bottom : bottom;
         const double lane = MIN(140., MAX(52., routing_effect_width(b) / (count + 1.) - 10.));
         PangoLayout *label = pango_cairo_create_layout(cr);
         PangoFontDescription *font = pango_font_description_from_string("Sans Bold 8");
         pango_layout_set_font_description(label, font);
         pango_layout_set_single_paragraph_mode(label, TRUE);
         pango_layout_set_ellipsize(label, PANGO_ELLIPSIZE_END);
         pango_layout_set_alignment(label, PANGO_ALIGN_CENTER);
         pango_layout_set_width(label, (int)((lane - 8.) * PANGO_SCALE));
         pango_layout_set_text(label, text, -1);
         /* Labels belong to the faceplate, not outside it. Both paths
          * (standalone processor and embedded effect) use the same lanes.
          * Top: under the socket; bottom: above it, within the body. */
         const double yy = top ? pos->y + 17. : pos->y + h - 37.;
         cairo_save(cr);
         cairo_set_source_rgba(cr, .10, .13, .18, .86);
         cairo_rectangle(cr, px - lane * .5, yy, lane, 17.);
         cairo_fill(cr);
         cairo_set_source_rgb(cr, .92, .94, .97);
         cairo_move_to(cr, px - lane * .5 + 4., yy + 3.);
         pango_cairo_show_layout(cr, label);
         cairo_restore(cr);
         pango_font_description_free(font);
         g_object_unref(label);
      }
   }
}

static gboolean routing_effect_press(double x, double y, gboolean dbl) {
   if (!routing_effects_visible || !routing_effect_blocks) {
      return FALSE;
   }
   routing_effect_port_t port;

   if (routing_effect_pin_at(x, y, &port)) {
      return TRUE;
   }

   for (gint i = (gint)routing_effect_blocks->len - 1; i >= 0; i--) {
      routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);

      if (b->standalone) {
         continue; /* Main graph owns audio-block dragging. */
      }
      routing_position_t *pos = routing_position(b->id);

      if (x < pos->x || x > pos->x + routing_effect_width(b) || y < pos->y || y > pos->y + routing_effect_height(b)) {
         continue;
      }

      if (dbl) {
#ifdef RR_HAVE_GSTREAMER

         if (pipeline_editor_widget) {
            rr_pipeline_editor_select(pipeline_editor_widget, !strcmp(b->worker, "sink.client.dsp0") ? "sink.client.mix" : "src.client.dsp0");
         }
#endif

         if (audio_tabs) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(audio_tabs), 1);
         }
      } else {
         routing_effect_drag_index = i;
         routing_effect_drag_x = x - pos->x;
         routing_effect_drag_y = y - pos->y;
      }

      return TRUE;
   }

   return FALSE;
}

static gboolean routing_effect_motion(double x, double y) {
   if (!routing_effect_blocks || routing_effect_drag_index < 0 || (guint)routing_effect_drag_index >= routing_effect_blocks->len) {
      return FALSE;
   }
   routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, routing_effect_drag_index);
   routing_position_t *pos = routing_position(b->id);
   pos->x = CLAMP(x - routing_effect_drag_x, 0., 100000.);
   pos->y = CLAMP(y - routing_effect_drag_y, 0., 100000.);
   graph_canvas_update_size();

   return TRUE;
}

static gboolean routing_effect_release(void) {
   if (!routing_effect_blocks || routing_effect_drag_index < 0 || (guint)routing_effect_drag_index >= routing_effect_blocks->len) {
      return FALSE;
   }
   routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, routing_effect_drag_index);
   routing_position_t *pos = routing_position(b->id);
   pos->pinned = TRUE;
   routing_position_save(b->id, pos);
   routing_effect_drag_index = -1;
   graph_canvas_update_size();

   return TRUE;
}

static void routing_compact_set_effect(routing_compact_control_t *control, const routing_effect_port_t *port) {
   /* Never connect a string selector to a numeric worker port (or vice
    * versa); the two IPC operations have distinct types. */
   if ((strcmp(control->kind, "enum") == 0) != port->string_property) {
      return;
   }
   g_strlcpy(control->effect_worker, port->worker, sizeof(control->effect_worker));
   g_strlcpy(control->effect_element, port->element, sizeof(control->effect_element));
   g_strlcpy(control->effect_property, port->property, sizeof(control->effect_property));
   control->id[0] = '\0';
   control->hint_min = port->low;
   control->hint_max = port->high;
   control->hint_step = port->step;
   control->effect_value = port->initial;
   control->effect_default = port->initial;
   if (port->string_property && !control->enum_value[0]) {
      g_strlcpy(control->enum_value, port->initial_string, sizeof(control->enum_value));
   }
   routing_compact_apply_hints(control);
   routing_compact_apply_widget(control);
   control->effect_value = gtk_range_get_value(GTK_RANGE(control->value));
   routing_compact_numeric_publish(control, 'S');
   gtk_widget_set_sensitive(control->value, TRUE);
   if (control->selector) {
      gtk_widget_set_sensitive(control->selector, TRUE);
   }
   routing_compact_save(control);
}

/* Compact controls can target existing mixer gains or locally configured LV2 numeric/boolean properties; server-side effect discovery and mesh parameter
 * transport are separate work. */
static void routing_control_kind_changed(GtkComboBox *selector, gpointer data) {
   GtkWidget **fields = data;
   const char *kind = gtk_combo_box_get_active_id(selector);
   gboolean indicator = kind && (!strcmp(kind, "onair") || !strcmp(kind, "gate") || !strcmp(kind, "true") || !strcmp(kind, "false") || !strcmp(kind, "ptt"));

   for (unsigned i = 0; i < 3; i++) {
      gtk_widget_set_sensitive(fields[i], !indicator);
   }
}

static const struct {
   const char *id, *label;
} routing_control_kinds[] = {{"horizontal", "Horizontal slider"}, {"vertical", "Vertical slider"},         {"knob", "Rotary knob"},
                             {"selector", "Numeric dropdown"},    {"speech", "Speech threshold dropdown"}, {"enum", "Enum string dropdown"},
                             {"onair", "ON AIR indicator"},       {"gate", "Boolean logic gate"},          {"true", "Constant TRUE"},
                             {"false", "Constant FALSE"},         {"ptt", "Local PTT boolean output"}};
/* Numeric controls are already wired to their target when created. Keep
 * their initial visual placement close to the target, not the viewport
 * midpoint, and avoid covering existing graph blocks or other controls. */
static gboolean routing_compact_place_by_target(routing_compact_control_t *control, const char *target_id) {
   if (!graph_snapshot || !target_id || !*target_id) {
      return FALSE;
   }
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      if (strcmp(node->id, target_id)) {
         continue;
      }
      double x = routing_node_x(node) - ROUTING_CONTROL_WIDTH - 24.;
      if (x < GRAPH_LAYOUT_MARGIN) {
         x = routing_node_x(node) + RR_GTK_GRAPH_NODE_W + 24.;
      }
      double y = routing_node_y(node) + 15.;
      for (unsigned ring = 0; ring < 30; ring++) {
         double cy = MAX(GRAPH_LAYOUT_MARGIN, y + (ring == 0 ? 0. : ((ring + 1) / 2) * 80. * (ring % 2 ? 1. : -1.)));
         gboolean clear = TRUE;
         for (guint j = 0; j < graph_snapshot->node_count; j++) {
            const rr_ag_view_node_t *other = &graph_snapshot->nodes[j];
            if (routing_rect_overlap(x, cy, ROUTING_CONTROL_WIDTH, ROUTING_CONTROL_HEIGHT, routing_node_x(other), routing_node_y(other), RR_GTK_GRAPH_NODE_W,
                                     RR_GTK_GRAPH_NODE_H)) {
               clear = FALSE;
               break;
            }
         }
         if (clear && routing_compact_controls) {
            for (guint j = 0; j < routing_compact_controls->len; j++) {
               const routing_compact_control_t *other = g_ptr_array_index(routing_compact_controls, j);
               if (other == control) {
                  continue;
               }
               if (routing_rect_overlap(x, cy, ROUTING_CONTROL_WIDTH, ROUTING_CONTROL_HEIGHT, other->x, other->y, ROUTING_CONTROL_WIDTH,
                                        ROUTING_CONTROL_HEIGHT)) {
                  clear = FALSE;
                  break;
               }
            }
         }
         if (clear) {
            control->x = x;
            control->y = cy;
            return TRUE;
         }
      }
      break;
   }
   return FALSE;
}
static void routing_compact_create(GtkButton *button, gpointer preferred_kind) {
   GtkWidget *parent = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : gtk_widget_get_toplevel(GTK_WIDGET(button));
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Add Routing Control", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 8);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
   gtk_box_pack_start(GTK_BOX(content), grid, TRUE, TRUE, 0);
   GtkWidget *name = gtk_entry_new();
   gtk_entry_set_max_length(GTK_ENTRY(name), 31);
   gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Auto: use parameter name");
   GtkWidget *target = gtk_combo_box_text_new();
   GHashTable *effect_ports = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   GtkWidget *ear = gtk_combo_box_text_new();
   GtkWidget *widget_kind = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ear), "0", "Left");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ear), "1", "Right");
   gtk_combo_box_set_active(GTK_COMBO_BOX(ear), 0);
   for (unsigned i = 0; i < G_N_ELEMENTS(routing_control_kinds); i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(widget_kind), routing_control_kinds[i].id, routing_control_kinds[i].label);
   }
   gtk_combo_box_set_active(GTK_COMBO_BOX(widget_kind), 0);
   if (preferred_kind) {
      gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget_kind), preferred_kind);
   }
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(target), "", "Unbound — connect green pin");
   routing_effect_choices(GTK_COMBO_BOX_TEXT(target), effect_ports);

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

         if (graph_missing_since[i] || !routing_gain_supported(node)) {
            continue;
         }
         char *id = g_strdup_printf("%c%s", routing_gain_input(node) ? 'I' : 'P', node->id);
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(target), id, node->id);

         if (graph_focus_id && !strcmp(graph_focus_id, node->id)) {
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(target), id);
         }
         g_free(id);
      }
   }

   if (gtk_combo_box_get_active(GTK_COMBO_BOX(target)) < 0) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(target), 0);
   }
   GtkWidget *widgets[] = {name, target, ear, widget_kind};
   GtkWidget *dependent[] = {name, target, ear};
   g_object_set_data_full(G_OBJECT(widget_kind), "routing-control-fields", g_memdup2(dependent, sizeof(dependent)), g_free);
   g_signal_connect(widget_kind, "changed", G_CALLBACK(routing_control_kind_changed), g_object_get_data(G_OBJECT(widget_kind), "routing-control-fields"));
   routing_control_kind_changed(GTK_COMBO_BOX(widget_kind), g_object_get_data(G_OBJECT(widget_kind), "routing-control-fields"));
   const char *names[] = {"Label", "Parameter", "Channel", "Widget"};

   for (int i = 0; i < 4; i++) {
      GtkWidget *label = gtk_label_new(names[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_END);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), widgets[i], 1, i, 1, 1);
   }

   gtk_widget_show_all(dialog);
   gboolean create_gate_after_close = FALSE;

   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(target));
      const char *channel = gtk_combo_box_get_active_id(GTK_COMBO_BOX(ear));
      const char *kind = gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget_kind));

      if (kind && !strcmp(kind, "onair")) {
         double x, y;
         routing_creation_point(&x, &y);
         onair_x = MAX(0., x - ONAIR_W / 2.);
         onair_y = MAX(0., y - ONAIR_H / 2.);
         onair_add(NULL, NULL);

      } else if (kind && !strcmp(kind, "gate")) {
         create_gate_after_close = TRUE;
      } else if (kind && !strcmp(kind, "ptt")) {
         double x, y;
         routing_creation_point(&x, &y);
         ptt_x = MAX(0., x - 75.);
         ptt_y = MAX(0., y - 35.);
         ptt_visible = TRUE;
         onair_save();
         routing_graph_select("ui.ptt", TRUE);
         graph_canvas_update_size();
      } else if (kind && (!strcmp(kind, "true") || !strcmp(kind, "false"))) {
         routing_create_position_logic();
         rr_logic_canvas_add_constant(!strcmp(kind, "true"));
         routing_create_select_logic();
         graph_canvas_update_size();
      } else if (id && channel && kind) {
         gboolean effect = g_str_has_prefix(id, "E|");
         guint before = routing_compact_controls ? routing_compact_controls->len : 0;
         routing_compact_add(!effect && *id ? id + 1 : "", (unsigned)g_ascii_strtoull(channel, NULL, 10), !effect && *id == 'P',
                             gtk_entry_get_text(GTK_ENTRY(name)), kind, NULL, 0., 0.);
         if (routing_compact_controls && routing_compact_controls->len > before) {
            routing_compact_control_t *new_control = g_ptr_array_index(routing_compact_controls, routing_compact_controls->len - 1);
            double x, y;
            routing_creation_point(&x, &y);
            new_control->x = MAX(0., x - ROUTING_CONTROL_WIDTH / 2.);
            new_control->y = MAX(0., y - ROUTING_CONTROL_HEIGHT / 2.);
            if (id && (*id == 'I' || *id == 'P')) {
               routing_compact_place_by_target(new_control, id + 1);
            }
            routing_compact_save(new_control);
            routing_graph_select(new_control->uuid, TRUE);
            graph_canvas_update_size();
         }
         if (effect && routing_compact_controls && routing_compact_controls->len > before) {
            routing_effect_port_t *meta = g_hash_table_lookup(effect_ports, id);

            if (meta) {
               routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, routing_compact_controls->len - 1);
               if ((strcmp(control->kind, "enum") == 0) == meta->string_property) {
                  routing_compact_set_effect(control, meta);
               } else {
                  Log(LOG_WARN, "gtk.routing", "Control kind does not match target parameter type");
               }
            }
         }
      }
   }
   g_hash_table_unref(effect_ports);
   gtk_widget_destroy(dialog);
   if (create_gate_after_close) {
      routing_create_position_logic();
      rr_logic_canvas_add(parent);
      routing_create_select_logic();
      graph_canvas_update_size();
   }
}

static gboolean graph_link_at_ex(double x,double y,guint *link_index,gint *channel,gboolean include_fixed);
/* Find a painted page-local trunk cable; the A/B transport itself has
 * no cross-page drawn cable. Shared spline sampling matches ordinary wires. */
static const routing_trunk_wire_t *routing_trunk_wire_hover(double x,double y) {
   if (!routing_trunk_graph || !routing_trunk_wires || !graph_snapshot) return NULL;
   const routing_trunk_wire_t *best_wire=NULL;
   double best=12. / MAX(.5,graph_scale);
   for (guint i=0;i<routing_trunk_wires->len;i++) {
      const routing_trunk_wire_t *w=g_ptr_array_index(routing_trunk_wires,i);
      if (!routing_trunk_wire_exists(w)) continue;
      const rrs_patch_node_t *t=rrs_patch_node_find(routing_trunk_graph,w->trunk);
      if (!t || t->page_id!=rr_logic_canvas_get_page()) continue;
      rrui_trunk_block_t shape;
      if (!rrui_trunk_block(routing_trunk_graph,w->trunk,&shape)) continue;
      unsigned index=(unsigned)g_ascii_strtoull(w->pin+1,NULL,10);
      if (!index || index>shape.count) continue;
      const rrui_trunk_pin_t *p=&shape.pins[index-1];
      double tx=shape.x+p->x,ty=shape.y+p->y;
      gboolean located=FALSE;
      double hx=0.,hy=0.;
      for (guint j=0;j<graph_snapshot->node_count;j++) {
         const rr_ag_view_node_t *n=&graph_snapshot->nodes[j];
         if (strcmp(n->id,w->terminal) || !routing_pcm_node_visible(n)) continue;
         hx=routing_node_x(n)+(w->output?RR_GTK_GRAPH_NODE_W:0.);
         hy=routing_node_y(n)+(w->channel?RR_GTK_GRAPH_PIN_R_Y:RR_GTK_GRAPH_PIN_L_Y);
         located=TRUE;
         break;
      }
      if (!located && w->signal==RR_SIGNAL_SERIAL)
         for (guint j=0;j<routing_serial_count;j++)
            if (!strcmp(routing_serial_nodes[j].id,w->terminal) &&
                routing_block_on_page(w->terminal)) {
               hx=routing_serial_nodes[j].x+w->offset_x;
               hy=routing_serial_nodes[j].y+w->offset_y;
               located=TRUE;
               break;
            }
      if (!located) continue;
      const double x0=w->output?hx:tx,y0=w->output?hy:ty;
      const double x1=w->output?tx:hx,y1=w->output?ty:hy;
      for (unsigned j=0;j<=64;j++) {
         double sx,sy;
         rr_patchbay_wire_point(x0,y0,x1,y1,rr_gtk_graph_wire_sag(),(double)j/64.,&sx,&sy);
         double d=hypot(x-sx,y-sy);
         if (d<best) {best=d;best_wire=w;}
      }
   }
   return best_wire;
}
static gchar *routing_trunk_hover_details(const char *id) {
   if (!routing_trunk_graph || !id) return NULL;
   rrui_trunk_block_t shape;
   if (!rrui_trunk_block(routing_trunk_graph,id,&shape)) return NULL;
   const char *label=rrs_patch_trunk_label(routing_trunk_graph,id);
   GString *text=g_string_new(label && *label ? label : id);
   g_string_append_printf(text,"\n%s · A: Page %u   Z: Page %u\n",
                          id,shape.is_a?shape.page_id:shape.peer_page_id,
                          shape.is_a?shape.peer_page_id:shape.page_id);
   g_string_append(text,"Pin  Type       A endpoint  /  Z endpoint\n");
   unsigned populated=0;
   for (size_t pin=0;pin<shape.count;pin++) {
      const rrui_trunk_pin_t *port=&shape.pins[pin];
      if (port->spare) continue;
      const char *a=NULL,*z=NULL,*a_pin=NULL,*z_pin=NULL;
      unsigned type=port->type;
      for (guint j=0;routing_trunk_wires && j<routing_trunk_wires->len;j++) {
         const routing_trunk_wire_t *w=g_ptr_array_index(routing_trunk_wires,j);
         if (strcmp(w->pin,port->id) || !routing_trunk_wire_exists(w)) continue;
         const char *peer=rrs_patch_trunk_peer(routing_trunk_graph,id);
         if (strcmp(w->trunk,id) && (!peer || strcmp(w->trunk,peer))) continue;
         if (rrs_patch_trunk_is_a(routing_trunk_graph,w->trunk)) {
            a=w->terminal; a_pin=w->terminal_pin;
         } else {
            z=w->terminal; z_pin=w->terminal_pin;
         }
         if (!type) type=w->signal;
      }
      gchar *a_name=a && a_pin && *a_pin ? g_strdup_printf("%s:%s",a,a_pin) : g_strdup(a?a:"");
      gchar *z_name=z && z_pin && *z_pin ? g_strdup_printf("%s:%s",z,z_pin) : g_strdup(z?z:"");
      rrui_gtk_wire_line(text,(unsigned)pin+1,rrui_gtk_wire_type(type),a_name,z_name);
      g_free(a_name);
      g_free(z_name);
      populated++;
   }
   if (!populated) g_string_append(text,"No assigned circuits\n");
   return g_string_free(text,FALSE);
}
static gboolean routing_graph_tooltip(GtkWidget *widget, gint px, gint py, gboolean keyboard, GtkTooltip *tooltip, gpointer unused) {
   (void)widget;
   (void)unused;

   if (keyboard || !graph_snapshot || graph_scale <= 0) {
      return FALSE;
   }
   const double x = (px - graph_offset_x) / graph_scale;
   const double y = (py - graph_offset_y) / graph_scale;
   char trunk_id[64]={0};
   if (routing_trunk_hit(x,y,trunk_id)) {
      gchar *details=routing_trunk_hover_details(trunk_id);
      if (details) rrui_gtk_wire_tooltip(tooltip,details);
      g_free(details);
      return TRUE;
   }

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (n->modem || x < n->x || x > n->x + ROUTING_SERIAL_W || y < n->y || y > n->y + ROUTING_SERIAL_H) {
         continue;
      }
      const char *path = routing_serial_full_path(n);

      if (!*path) {
         return FALSE;
      }
      gtk_tooltip_set_text(tooltip, path);

      return TRUE;
   }

   routing_effect_port_t control = {0};

   if (routing_effect_pin_at(x, y, &control)) {
      gchar *details = g_strdup_printf("LV2 control: %s / %s\n%s  (%.4g … %.4g)", control.worker, control.element, control.property, control.low, control.high);
      gtk_tooltip_set_text(tooltip, details);
      g_free(details);

      return TRUE;
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      const double nx = routing_node_x(n);
      const double ny = routing_node_y(n);

      if (x < nx || x > nx + RR_GTK_GRAPH_NODE_W || y < ny || y > ny + RR_GTK_GRAPH_NODE_H) {
         continue;
      }
      /* Socket inspection precedes block inspection, so hovering a pin
       * always reveals its role rather than only generic node statistics. */
      unsigned utility_slot = 0;
      char utility_tail = 0;
      rr_audio_utility_info_t utility;
      if (sscanf(n->id, "proc.utility.%u%c", &utility_slot, &utility_tail) == 1 && rr_audio_utility_get(utility_slot, &utility)) {
         guint port_count = 0;
         const rr_gtk_graph_port_t *ports = routing_utility_ports(utility.kind, utility_slot, &port_count);
         rr_audio_utility_port_t metadata[RR_AUDIO_UTILITY_PORT_MAX];
         size_t metadata_count = rr_audio_utility_describe(utility_slot, metadata, G_N_ELEMENTS(metadata));
         for (guint p = 0; p < port_count; p++) {
            const rr_gtk_graph_port_t *pin = &ports[p];
            if (hypot(x - nx - pin->x, y - ny - pin->y) > routing_pin_radius() + 2.) {
               continue;
            }
            /* Coordinates come from the reusable shape library; direction,
             * semantic type and status come from the core descriptor. */
            size_t ordinal = 0;
            for (guint prior = 0; prior < p; prior++) {
               if (ports[prior].output == pin->output && ports[prior].signal == pin->signal) {
                  ordinal++;
               }
            }
            const rr_audio_utility_port_t *meta = NULL;
            for (size_t k = 0; k < metadata_count; k++) {
               rr_utility_signal_t type = pin->signal == RR_GTK_GRAPH_SIGNAL_AUDIO    ? RR_UTILITY_PCM
                                          : pin->signal == RR_GTK_GRAPH_SIGNAL_NUMBER ? RR_UTILITY_NUMBER
                                                                                      : RR_UTILITY_BOOLEAN;
               if (metadata[k].output != pin->output || metadata[k].signal != type) {
                  continue;
               }
               if (!ordinal) {
                  meta = &metadata[k];
                  break;
               }
               ordinal--;
            }
            if (!meta) {
               continue;
            }
            const char *signal = meta->signal == RR_UTILITY_PCM ? "PCM audio" : meta->signal == RR_UTILITY_NUMBER ? "Numeric control" : "Boolean control";
            const char *direction = meta->output ? "Output" : "Input";
            const char *source = utility.source_a;
            char live[140] = "";
            if (utility.kind == 'R' && !pin->output) {
               char connected[64] = "";
               if (rr_audio_utility_input(utility_slot, connected, sizeof(connected))) {
                  source = connected;
               }
            }
            if (utility.kind == 'V' && (pin->signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN || (pin->output && pin->signal == RR_GTK_GRAPH_SIGNAL_NUMBER))) {
               g_snprintf(live, sizeof(live), "\nCOS: %s; speech score: %.2f", utility.speech_detected ? "HIGH" : "LOW", utility.score);
            } else if (utility.kind == 'R') {
               g_snprintf(live, sizeof(live), "\nResampler output: %u Hz%s", utility.rate_hz, utility.rate_auto ? " (auto HQ)" : "");
            } else if (utility.kind == 'M' || utility.kind == 'T') {
               g_snprintf(live, sizeof(live), "\nMixer clock: %u Hz", utility.rate_hz);
            }
            gchar *details = g_strdup_printf("%s / %s\n%s · %s\nMultiplicity: %u · Unit: %s\n"
                                             "Source: %s%s%s%s",
                                             n->id, meta->name, signal, direction, meta->multiplicity, meta->unit,
                                             !meta->output && source[0] ? source : "(inspect cable for source)",
                                             meta->valid && meta->signal != RR_UTILITY_PCM
                                                ? (meta->current >= .5 && meta->signal == RR_UTILITY_BOOLEAN ? "\nLive: HIGH" : "\nLive: numeric available")
                                                : "",
                                             live, utility.muted_pcm ? "\nPCM output: MUTED" : "");
            gtk_tooltip_set_text(tooltip, details);
            g_free(details);
            return TRUE;
         }
      }
      char from[24], to[24];
      routing_rate_label(n->rate_hz, from, sizeof(from));
      routing_rate_label(n->downstream_rate_hz, to, sizeof(to));
      const char *format = n->sample_format == RR_PCM_F32LE ? "F32LE" : n->sample_format == RR_PCM_S16LE ? "S16LE" : "unknown";
      const char *type = g_str_has_prefix(n->id, "modem") ? "Modem port (TX/PTT authorization not implemented)"
                         : n->type == RR_AG_SOURCE        ? "Source"
                         : n->type == RR_AG_SINK          ? "Playback sink"
                         : n->type == RR_AG_MIXER         ? "Mix bus"
                                                          : "Processor";
      gchar *details =
         g_strdup_printf("%s (%s)\nPCM: %s, %u channel(s), %s%s\n"
                         "Output clock: %s%s\nSample-rate conversion: %s\n"
                         "Mixer queue: %u ms\nDropped: %" G_GUINT64_FORMAT " frames\nStarvation/rebuffers: %" G_GUINT64_FORMAT "%s",
                         n->id, type, from, (unsigned)n->channels, format, n->rate_requested && n->type == RR_AG_SOURCE ? " (requested, not measured)" : "",
                         n->downstream_rate_hz ? to : "not specified", n->rate_requested && n->type == RR_AG_SINK ? " (requested, not measured)" : "",
                         n->resampling ? "active" : "none or not known", n->queued_ms, n->dropped_frames, n->starvation_events,
                         g_str_has_prefix(n->id, "proc.lv2.") ? "\nInput and output require separate patch connections"
                         : n->read_only                       ? "\nRead-only topology"
                                                              : "");
      if (g_str_has_prefix(n->id, "proc.lv2.") && n->rig[0]) {
         gchar *with_name = g_strdup_printf("LV2 plugin: %s\n%s", n->rig, details);
         gtk_tooltip_set_text(tooltip, with_name);
         g_free(with_name);
      } else {
         gtk_tooltip_set_text(tooltip, details);
      }
      g_free(details);

      return TRUE;
   }

   const routing_trunk_wire_t *trunk_wire=routing_trunk_wire_hover(x,y);
   if (trunk_wire) {
      gchar *details=routing_trunk_hover_details(trunk_wire->trunk);
      if (details) rrui_gtk_wire_tooltip(tooltip,details);
      g_free(details);
      return TRUE;
   }
   guint wire_index=0;
   gint channel=0;
   if (graph_link_at_ex(x,y,&wire_index,&channel,TRUE) &&
       wire_index<graph_snapshot->link_count) {
      const rr_ag_view_link_t *wire=&graph_snapshot->links[wire_index];
      if (wire->src<graph_snapshot->node_count && wire->dst<graph_snapshot->node_count) {
         const char *type=wire->kind==RR_AG_CONTROL?"BOOL":
                          wire->kind==RR_AG_NUMBER?"NUMBER":"AUDIO";
         GString *details=g_string_new(NULL);
         g_string_append_printf(details,"%s%s\nA: %s\nZ: %s",
              type,wire->kind==RR_AG_NORMAL?(channel?" · R":" · L"):"",
              graph_snapshot->nodes[wire->src].id,
              graph_snapshot->nodes[wire->dst].id);
         rrui_gtk_wire_tooltip(tooltip,details->str);
         g_string_free(details,TRUE);
         return TRUE;
      }
   }
   return FALSE;
}

static gboolean graph_pointer(double x, double y, double *gx, double *gy) {
   if (!graph_snapshot || graph_scale <= 0) {
      return FALSE;
   }
   *gx = (x - graph_offset_x) / graph_scale;
   *gy = (y - graph_offset_y) / graph_scale;

   return TRUE;
}

static gboolean graph_port_at(double x, double y, gint *source, gint *channel, gboolean *mixer) {
   double radius = routing_pin_radius();

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *modem = &graph_snapshot->nodes[i];
      if (!routing_pcm_node_visible(modem)) {
         continue;
      }
      guint plugin_count = 0;
      const rr_gtk_graph_port_t *plugin_ports = routing_plugin_descriptors(modem, &plugin_count);
      if (plugin_ports) {
         guint input = 0, output = 0;
         for (guint p = 0; p < plugin_count; p++) {
            const rr_gtk_graph_port_t *pin = &plugin_ports[p];
            guint ordinal = pin->output ? output++ : input++;
            if (hypot(x - routing_node_x(modem) - pin->x,
                      y - routing_node_y(modem) - pin->y) <= radius) {
               *source = pin->output ? (gint)i : -(gint)i - 1;
               *channel = (gint)ordinal;
               *mixer = !pin->output;
               return TRUE;
            }
         }
         continue;
      }

      if (!graph_missing_since[i] && g_str_has_prefix(modem->id, "modem") && g_str_has_suffix(modem->id, ".tx")) {
         double px = routing_node_x(modem) + RR_GTK_GRAPH_NODE_W;
         double py = routing_node_y(modem);

         if (hypot(x - px, y - py - (RR_GTK_GRAPH_NODE_H - 16)) <= radius || hypot(x - px, y - py - RR_GTK_GRAPH_PIN_MONO_Y) <= radius) {
            *source = (gint)i;
            *channel = fabs(y - py - RR_GTK_GRAPH_PIN_MONO_Y) < fabs(y - py - (RR_GTK_GRAPH_NODE_H - 16)) ? 0 : 1;
            *mixer = FALSE;

            return TRUE;
         }
      }

      if (graph_snapshot->nodes[i].type == RR_AG_PROCESSOR && g_str_has_prefix(graph_snapshot->nodes[i].id, "proc.lv2.")) {
         const rr_ag_view_node_t *fx = &graph_snapshot->nodes[i];

         for (gint ch = 0; ch < (fx->channels == 2 ? 2 : 1); ch++) {
            if (hypot(x - routing_node_x(fx) - RR_GTK_GRAPH_NODE_W,
                      y - routing_node_y(fx) - (fx->channels == 2 ? (ch ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y) : RR_GTK_GRAPH_PIN_MONO_Y)) <= radius) {
               *source = (gint)i;
               *channel = ch;
               *mixer = FALSE;

               return TRUE;
            }
         }
      }

      if (g_str_has_prefix(graph_snapshot->nodes[i].id, "proc.utility.")) {
         const rr_ag_view_node_t *u = &graph_snapshot->nodes[i];
         rr_audio_utility_info_t info;
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(u->id, "proc.utility.%u%c", &slot, &tail) == 1 &&
              (rr_audio_utility_get(slot, &info) ||
               (graph_missing_since[i] && routing_saved_utility_kind(u->id) &&
                (info.kind = routing_saved_utility_kind(u->id), TRUE)))) {
            guint count = 0;
            const rr_gtk_graph_port_t *ports = routing_utility_ports(info.kind, slot, &count);
            unsigned input = 0, output = 0;
            for (guint j = 0; j < count; j++) {
               const rr_gtk_graph_port_t *pin = &ports[j];
               unsigned index = pin->output ? output++ : input++;
               /* COS is a boolean patch source; VALUE remains reserved until
                * dedicated numeric-output routing is supported. */
               if (pin->output && pin->signal == RR_GTK_GRAPH_SIGNAL_NUMBER) {
                  continue;
               }
               if (hypot(x - routing_node_x(u) - pin->x, y - routing_node_y(u) - pin->y) <= radius) {
                  *source = pin->output ? (gint)i : -(gint)i - 1;
                  *channel = (gint)index;
                  *mixer = !pin->output;
                  return TRUE;
               }
            }
         }
         continue;
      }
      if (g_str_has_prefix(graph_snapshot->nodes[i].id, "soundboard.")) {
         const rr_ag_view_node_t *board = &graph_snapshot->nodes[i];
         guint count = 0;
         const rr_gtk_graph_port_t *pins = rr_gtk_graph_soundboard_ports(&count);
         for (guint p = 0; p < count; p++) {
            const double px = routing_node_x(board) + pins[p].x;
            const double py = routing_node_y(board) + pins[p].y;
            if (hypot(x - px, y - py) > radius) {
               continue;
            }
            *source = pins[p].output ? (gint)i : -(gint)i - 1;
            *channel = pins[p].output ? (gint)p - 2 : (gint)p;
            *mixer = !pins[p].output;
            return TRUE;
         }
         continue;
      }
      if (g_str_has_prefix(graph_snapshot->nodes[i].id, "osc.")) {
         for (gint p = 0; p < 3; p++) {
            const double px = routing_node_x(&graph_snapshot->nodes[i]);
            const double py = routing_node_y(&graph_snapshot->nodes[i]) + 55. + 19. * p;
            if (hypot(x - px, y - py) <= radius) {
               *source = -(gint)i - 1;
               *channel = p;
               *mixer = TRUE;
               return TRUE;
            }
         }
      }
      if (g_str_has_prefix(graph_snapshot->nodes[i].id, "control.")) {
         double px = routing_node_x(&graph_snapshot->nodes[i]) + RR_GTK_GRAPH_NODE_W;
         double py = routing_node_y(&graph_snapshot->nodes[i]) + RR_GTK_GRAPH_PIN_MONO_Y;
         if (hypot(x - px, y - py) <= radius) {
            *source = (gint)i;
            *channel = 0;
            *mixer = FALSE;
            return TRUE;
         }
         continue;
      }
      if (graph_snapshot->nodes[i].type != RR_AG_SOURCE &&
          strcmp(graph_snapshot->nodes[i].id,"hq.mix")) {
         continue;
      }
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      double px = routing_node_x(n) + RR_GTK_GRAPH_NODE_W;
      double py = routing_node_y(n);

      if (graph_snapshot->nodes[i].read_only && strcmp(n->id, "src.client.dsp0") &&
           !graph_missing_since[i]) {
         continue;
      }

      gint closest = -1;
      double best = radius;

      gboolean hardware_mono = (g_str_has_prefix(n->id, "src.client.") || g_str_has_prefix(n->id, "soundboard.")) && n->channels == 1;
      for (gint ch = 0; ch < (hardware_mono ? 1 : 2); ch++) {
         double port_y = hardware_mono ? RR_GTK_GRAPH_PIN_MONO_Y : (ch ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y);
         double distance = hypot(x - px, y - py - port_y);

         if (distance <= best) {
            best = distance;
            closest = ch;
         }
      }

      if (closest >= 0) {
         *source = (gint)i;
         *channel = closest;
         *mixer = FALSE;

         return TRUE;
      }
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      /* Reverse dragging from rig.sink: audio and PTT sockets are distinct. */
      if (node->type == RR_AG_SINK && !strcmp(node->id, "rig.sink")) {
         double px = routing_node_x(node), py = routing_node_y(node);
         if (hypot(x - px, y - py - RR_GTK_GRAPH_PIN_MONO_Y) <= radius || hypot(x - px, y - py - (RR_GTK_GRAPH_NODE_H - 16)) <= radius) {
            *source = -(gint)i - 1;
            *channel = fabs(y - py - RR_GTK_GRAPH_PIN_MONO_Y) < fabs(y - py - (RR_GTK_GRAPH_NODE_H - 16)) ? 0 : 1;
            *mixer = TRUE;
            return TRUE;
         }
      }
      if (node->type==RR_AG_SINK &&
          g_str_has_prefix(node->id,"sink.client.")) {
         for (gint ch=0;ch<2;ch++) {
            if (hypot(x-routing_node_x(node),
                      y-routing_node_y(node)-(ch?RR_GTK_GRAPH_PIN_R_Y:RR_GTK_GRAPH_PIN_L_Y))<=radius) {
               *source=-(gint)i-1;
               *channel=ch;
               *mixer=TRUE;
               return TRUE;
            }
         }
         continue;
      }
      gboolean lv2_input = node->type == RR_AG_PROCESSOR && g_str_has_prefix(node->id, "proc.lv2.");
      unsigned modem_slot = 0;
      gboolean modem_input = routing_modem_slot(node, &modem_slot);

      if (node->type != RR_AG_MIXER && !modem_input && !lv2_input) {
         continue;
      }

      if (lv2_input) {
         for (gint ch = 0; ch < (node->channels == 2 ? 2 : 1); ch++) {
            if (hypot(x - routing_node_x(node),
                      y - routing_node_y(node) - (node->channels == 2 ? (ch ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y) : RR_GTK_GRAPH_PIN_MONO_Y)) <=
                radius) {
               *source = -(gint)i - 1;
               *channel = ch;
               *mixer = TRUE;

               return TRUE;
            }
         }

         continue;
      }

      if (modem_input) {
         if (hypot(x - routing_node_x(node), y - routing_node_y(node) - RR_GTK_GRAPH_PIN_MONO_Y) <= radius) {
            *source = -(gint)i - 1;
            *channel = 0;
            *mixer = TRUE;

            return TRUE;
         }
         continue;
      }

      /* Middle socket is the mono-to-stereo Y input. It starts a
       * reverse drag from the paired L/R destination, not an arbitrary
       * 'R' drag. Keep its hit area separate from the ordinary pins. */
      if (node->channels == 2 &&
          hypot(x-routing_node_x(node),
                y-routing_node_y(node)-routing_stereo_drop_y(2))<=radius*.75 &&
          routing_mono_stereo_drop(y-routing_node_y(node))==2) {
         *source=-(gint)i-1;
         *channel=2;
         *mixer=TRUE;
         return TRUE;
      }
      gint closest = -1;
      double best = radius;

      for (gint ch = 0; ch < 2; ch++) {
         double distance = hypot(x - routing_node_x(node), y - routing_node_y(node) - (ch ? RR_GTK_GRAPH_PIN_R_Y : RR_GTK_GRAPH_PIN_L_Y));

         if (distance <= best) {
            best = distance;
            closest = ch;
         }
      }

      if (closest >= 0) {
         *source = -(gint)i - 1;
         *channel = closest;
         *mixer = TRUE;

         return TRUE;
      }
   }

   return FALSE;
}

static gboolean graph_gain_at(double x, double y, gint *source, gint *channel, gboolean *port) {
   if (routing_rackbay_view) {
      return FALSE;
   }
   if (!graph_snapshot) {
      return FALSE;
   }

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      if (!routing_pcm_node_visible(n)) {
         continue;
      }
      double left = 0., y0 = routing_node_y(n);

      if (routing_gain_input(n)) {
         left = graph_gain_x(n);
      } else if (n->type == RR_AG_MIXER) {
         left = graph_gain_x(n);
      } else if (n->type == RR_AG_SINK) {
         left = graph_gain_x(n);
      } else {
         continue;
      }

      if (!routing_gain_supported(n) || graph_missing_since[i] || x < left - 4 || x > left + GRAPH_GAIN_W + 4) {
         continue;
      }

      for (gint ch = 0; ch < 2; ch++) {
         if (fabs(y - graph_gain_y(y0, ch)) <= 8) {
            *source = (gint)i;
            *channel = ch;
            *port = !routing_gain_input(n);

            return TRUE;
         }
      }
   }

   return FALSE;
}

static void graph_gain_drag(double x) {
   if (!graph_snapshot || gain_drag_source < 0 || gain_drag_channel < 0) {
      return;
   }
   rr_ag_view_node_t *node = &graph_snapshot->nodes[gain_drag_source];
   double left = graph_gain_x(node);
   double ratio = CLAMP((x - left) / GRAPH_GAIN_W, 0., 1.);
   double db = round(GRAPH_GAIN_MIN + ratio * (GRAPH_GAIN_MAX - GRAPH_GAIN_MIN));
   float *current = gain_drag_port ? &node->port_gain_db[gain_drag_channel] : &node->input_gain_db[gain_drag_channel];

   if (*current == db) {
      return;
   }
   *current = db;

   if (gain_drag_port) {
      audio_request_port_gain(node->id, gain_drag_channel, db);
   } else {
      audio_request_rx_input_gain(node->id, gain_drag_channel, db);
   }
   graph_canvas_update_size();
}

/* Reset on double-click without changing wiring or dragging a port. The ordinary drag path still uses the same per-pin core event dispatch. */
static void graph_gain_reset(gint index, gint channel, gboolean port) {
   if (!graph_snapshot || index < 0 || channel < 0) {
      return;
   }
   rr_ag_view_node_t *node = &graph_snapshot->nodes[index];
   float *current = port ? &node->port_gain_db[channel] : &node->input_gain_db[channel];
   *current = 0.f;

   if (port) {
      audio_request_port_gain(node->id, channel, 0.);
   } else {
      audio_request_rx_input_gain(node->id, channel, 0.);
   }
   graph_canvas_update_size();
}

static unsigned graph_route_mask(char route) {
   return route == 'S' ? 3u : route == 'L' ? 1u : route == 'R' ? 2u : 0u;
}

static void routing_board_patch(const char *id, const char *bus, unsigned port, unsigned destination, gboolean connect) {
   unsigned slot = 0;
   char tail = 0;
   if (!id || !bus || port > 1 || destination > 2 || sscanf(id, "soundboard.%u%c", &slot, &tail) != 1 || slot < 1 || slot > RR_SOUNDBOARD_MAX) {
      return;
   }
   rr_soundboard_request_t req = {
      .action = connect ? 'C' : 'W', .board = (uint8_t)slot, .port = (uint8_t)port, .destination = (uint8_t)(destination == 2 ? 0 : destination)};
   g_strlcpy(req.source, bus, sizeof(req.source));
   rr_soundboard_request(&req);
   if (destination == 2) {
      req.destination = 1;
      rr_soundboard_request(&req);
   }
}
static void graph_set_channel(guint source, gint channel, gboolean connect) {
   if (!graph_snapshot || source >= graph_snapshot->node_count ||
       graph_snapshot->nodes[source].type != RR_AG_SOURCE) {
      return;
   }
   rr_ag_view_node_t *node = &graph_snapshot->nodes[source];

   if (node->read_only && !graph_missing_since[source]) {
      return;
   }
   if (routing_offline_source(source)) {
      unsigned bit = channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT;
      unsigned mask = graph_route_mask(node->route);
      mask = connect ? mask | bit : mask & ~bit;
      guint destination = graph_snapshot->node_count;
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         if (!strcmp(graph_snapshot->nodes[i].id, "rx.mix")) {
            destination = i;
            break;
         }
      }
      if (destination == graph_snapshot->node_count) {
         return;
      }
      for (guint i = 0; i < graph_snapshot->link_count;) {
         rr_ag_view_link_t *wire = &graph_snapshot->links[i];
         if (wire->src == source && wire->dst == destination && wire->kind == RR_AG_NORMAL) {
            routing_intent_remove(graph_snapshot, wire);
            memmove(wire, wire + 1, (graph_snapshot->link_count - i - 1) * sizeof(*wire));
            graph_snapshot->link_count--;
         } else {
            i++;
         }
      }
      if (mask && graph_snapshot->link_count < RR_AUDIO_GRAPH_MAX_LINKS) {
         rr_ag_view_link_t *edge = &graph_snapshot->links[graph_snapshot->link_count++];
         *edge = (rr_ag_view_link_t){.src = source, .dst = destination, .kind = RR_AG_NORMAL,
                                     .channels = mask, .src_channels = mask, .dst_channels = mask};
         routing_intent_add(graph_snapshot, edge);
      }
      node->route = mask == 3 ? 'S' : mask == 1 ? 'L' : mask == 2 ? 'R' : 'M';
      routing_blueprint_save(graph_snapshot);
      graph_canvas_update_size();
      return;
   }
   if (g_str_has_prefix(node->id, "rrs.")) {
      unsigned mask = graph_route_mask(node->route);
      unsigned bit = 1u << (unsigned)!!channel;
      mask = connect ? (mask | bit) : (mask & ~bit);
      audio_request_script_route(node->id, 0, mask);
      routing_queue();
      return;
   }
   if (g_str_has_prefix(node->id, "osc.")) {
      unsigned slot = 0;
      char tail = 0;
      if (sscanf(node->id, "osc.%u%c", &slot, &tail) == 1 && slot >= 1 && slot <= RR_AUDIO_OSC_MAX) {
         rr_audio_osc_request_t req = {.action = connect ? 'C' : 'U', .slot = slot, .port = (unsigned)!!channel};
         g_strlcpy(req.target, connect ? "rx.mix" : "all", sizeof(req.target));
         audio_request_oscillator(&req);
         routing_queue();
      }
      return;
   }
   if (g_str_has_prefix(node->id, "soundboard.")) {
      if (connect) {
         routing_board_patch(node->id, "rx.mix", (unsigned)channel, (unsigned)channel, TRUE);
      } else {
         for (unsigned bus = 0; bus < 3; bus++) {
            routing_board_patch(node->id, bus == 0 ? "rx.mix" : bus == 1 ? "hq.mix" : "tx.mix", (unsigned)channel, 2, FALSE);
         }
      }
      routing_queue();
      return;
   }
   unsigned bit = channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT;
   unsigned mask = graph_route_mask(node->route);
   mask = connect ? mask | bit : mask & ~bit;
   char route = mask == 3 ? 'S' : mask == 1 ? 'L' : mask == 2 ? 'R' : 'M';

   if (route == node->route) {
      return;
   }
   node->route = route;
   graph_profile_modified();
   audio_request_rx_stream_route(node->id, route);
   graph_canvas_update_size();
}

/* Match every patch-cord family actually drawn, not only RX->mixer. The selected link index is an immutable snapshot reference on GTK. */
static gboolean routing_link_disconnectable(const rr_ag_view_link_t *link) {
   if (!graph_snapshot || link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count) {
      return FALSE;
   }
   if (graph_missing_since[link->src] || graph_missing_since[link->dst] ||
       routing_wire_is_pending(graph_snapshot, link)) {
      return TRUE;
   }
   const char *from = graph_snapshot->nodes[link->src].id;
   const char *to = graph_snapshot->nodes[link->dst].id;

   if (link->kind == RR_AG_NUMBER) {
      return TRUE;
   }
   if (g_str_has_prefix(to, "proc.utility.") || g_str_has_prefix(from, "proc.utility.")) {
      return TRUE;
   }
   if (g_str_has_prefix(from, "src.client.") && !strcmp(to, "tx.mix")) {
      return TRUE;
   }
   if (g_str_has_prefix(to, "mix.sink.client.") && rr_audio_graph_pcm_output(&graph_snapshot->nodes[link->src])) {
      return TRUE;
   }

   if (g_str_has_prefix(from, "osc.") || g_str_has_prefix(from, "soundboard.") || g_str_has_prefix(from, "rrs.")) {
      return TRUE;
   }
   if (g_str_has_prefix(from, "modem") || g_str_has_prefix(to, "modem")) {
      return TRUE;
   }

   if (g_str_has_prefix(from, "proc.lv2.") || g_str_has_prefix(to, "proc.lv2.")) {
      return TRUE;
   }

   if (!strcmp(from, "src.client.dsp0") && g_str_has_prefix(to, "rig.")) {
      return TRUE;
   }

   return graph_snapshot->nodes[link->src].type == RR_AG_SOURCE &&
           (!graph_snapshot->nodes[link->src].read_only || routing_offline_source(link->src)) &&
          (!strcmp(to, "rx.mix") || !strcmp(to, "hq.mix"));
}

static const rr_gtk_graph_port_t *routing_typed_ports(const rr_ag_view_node_t *n, guint *count) {
   *count = 0;
   if (g_str_has_prefix(n->id, "soundboard.")) {
      return rr_gtk_graph_soundboard_ports(count);
   }
   unsigned slot = 0;
   rr_audio_utility_info_t info;
   if (g_str_has_prefix(n->id, "proc.utility.") && sscanf(n->id, "proc.utility.%u", &slot) == 1) {
      if (rr_audio_utility_get(slot, &info))
         return routing_utility_ports(info.kind, slot, count);
      char kind = routing_saved_utility_kind(n->id);
      if (kind)
         return routing_utility_ports(kind, slot, count);
   }
   return routing_plugin_descriptors(n, count);
}
static gboolean graph_link_at_ex(double x, double y, guint *link_index, gint *channel, gboolean include_fixed) {
   if (!graph_snapshot) {
      return FALSE;
   }
   double best = CLAMP((graph_touch_pointer ? 21. : 12.) / MAX(.01, graph_scale), 8., 30.);
   gboolean found = FALSE;

   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];

      if (!include_fixed && !routing_link_disconnectable(link)) {
         continue;
      }
      const rr_ag_view_node_t *src = &graph_snapshot->nodes[link->src];
      const rr_ag_view_node_t *dst = &graph_snapshot->nodes[link->dst];

      if (!routing_pcm_node_visible(src) || !routing_pcm_node_visible(dst)) {
         continue;
      }
      /* An offline wire stays selectable; its inactive style is separate. */

      for (int ch = 0; ch < 2; ch++) {
         if (link->kind == RR_AG_NUMBER && ch) {
            continue;
         }
         if (link->kind != RR_AG_CONTROL && link->kind != RR_AG_NUMBER && !(link->dst_channels & (ch ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT))) {
            continue;
         }

         if (link->kind == RR_AG_CONTROL && ch) {
            continue;
         }
         const gboolean mono_src = src->channels == 1 && (g_str_has_prefix(src->id, "modem") || g_str_has_prefix(src->id, "proc.lv2.") ||
                                                          g_str_has_prefix(src->id, "soundboard.") || !strcmp(src->id, "src.client.dsp0"));
         const gboolean mono_dst =
            dst->channels == 1 && (g_str_has_prefix(dst->id, "modem") || g_str_has_prefix(dst->id, "proc.lv2.") || g_str_has_prefix(dst->id, "rig."));
         double x0 = routing_node_x(src) + RR_GTK_GRAPH_NODE_W;
         double x1 = routing_node_x(dst) - 9.;
         double y0 = routing_node_y(src) + (link->kind == RR_AG_NUMBER    ? RR_GTK_GRAPH_PIN_MONO_Y
                                            : link->kind == RR_AG_CONTROL ? RR_GTK_GRAPH_NODE_H - 16.
                                            : mono_src                    ? RR_GTK_GRAPH_PIN_MONO_Y
                                            : ch                          ? RR_GTK_GRAPH_PIN_R_Y
                                                                          : RR_GTK_GRAPH_PIN_L_Y);
         if (g_str_has_prefix(src->id, "soundboard.") && link->kind == RR_AG_NORMAL) {
            guint count = 0;
            const rr_gtk_graph_port_t *p = rr_gtk_graph_soundboard_ports(&count);
            unsigned pin = link->src_channels & RR_AG_CHANNEL_RIGHT ? 3 : 2;
            if (pin < count) {
               x0 = routing_node_x(src) + p[pin].x;
               y0 = routing_node_y(src) + p[pin].y;
            }
         }
         double y1 = routing_node_y(dst) + (link->kind == RR_AG_NUMBER    ? 55. + 19. * link->control_pin
                                            : link->kind == RR_AG_CONTROL ? RR_GTK_GRAPH_NODE_H - 16.
                                            : mono_dst                    ? RR_GTK_GRAPH_PIN_MONO_Y
                                            : ch                          ? RR_GTK_GRAPH_PIN_R_Y
                                                                          : RR_GTK_GRAPH_PIN_L_Y);
         guint ac = 0, bc = 0;
         const rr_gtk_graph_port_t *ap = routing_typed_ports(src, &ac);
         const rr_gtk_graph_port_t *bp = routing_typed_ports(dst, &bc);
         rr_gtk_graph_signal_t signal = link->kind == RR_AG_NUMBER    ? RR_GTK_GRAPH_SIGNAL_NUMBER
                                        : link->kind == RR_AG_CONTROL ? RR_GTK_GRAPH_SIGNAL_BOOLEAN
                                                                      : RR_GTK_GRAPH_SIGNAL_AUDIO;
         rr_gtk_graph_signal_t source_signal = link->kind == RR_AG_NUMBER && g_str_has_prefix(src->id, "proc.utility.") ? RR_GTK_GRAPH_SIGNAL_BOOLEAN : signal;
         unsigned source_pin = link->src_channels == RR_AG_CHANNEL_RIGHT || (link->src_channels == RR_AG_CHANNEL_STEREO && ch);
         const rr_gtk_graph_port_t *a = rr_gtk_graph_find_port(ap, ac, TRUE, source_signal, source_pin);
         const rr_gtk_graph_port_t *b = rr_gtk_graph_find_port(bp, bc, FALSE, signal,
                                                               link->kind == RR_AG_NUMBER    ? link->control_pin
                                                               : link->kind == RR_AG_CONTROL ? 0
                                                                                             : ch);
         if (!a) {
            a = rr_gtk_graph_find_port(ap, ac, TRUE, source_signal, 0);
         }
         if (!b) {
            b = rr_gtk_graph_find_port(bp, bc, FALSE, signal, 0);
         }
         if (a) {
            x0 = routing_node_x(src) + a->x;
            y0 = routing_node_y(src) + a->y;
         }
         if (b) {
            x1 = routing_node_x(dst) + b->x - 8.;
            y1 = routing_node_y(dst) + b->y;
         }
         for (int k = 0; k <= 64; k++) {
            double t = k / 64., px, py;
            rr_patchbay_wire_point(x0, y0, x1, y1, rr_gtk_graph_wire_sag(), t, &px, &py);
            double d = hypot(x - px, y - py);

            if (d < best) {
               best = d;
               *link_index = i;
               *channel = link->kind == RR_AG_NUMBER ? (gint)link->control_pin : ch;
               found = TRUE;
            }
         }
      }
   }

   return found;
}

static gboolean graph_link_at(double x,double y,guint *link_index,gint *channel) {
   return graph_link_at_ex(x,y,link_index,channel,FALSE);
}
static gboolean routing_disconnect_link(guint index, gint channel) {
   if (!graph_snapshot || index >= graph_snapshot->link_count) {
      return FALSE;
   }
   const rr_ag_view_link_t *link = &graph_snapshot->links[index];

   if (!routing_link_disconnectable(link) || channel < 0 || channel > 2 ||
       (link->kind == RR_AG_NUMBER    ? channel != link->control_pin
        : link->kind == RR_AG_CONTROL ? channel != 0
                                      : channel > 1 || !(link->dst_channels & (channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT)))) {
      return FALSE;
   }
   const char *src = graph_snapshot->nodes[link->src].id;
   const char *dst = graph_snapshot->nodes[link->dst].id;
   if (graph_missing_since[link->src] || graph_missing_since[link->dst] ||
       routing_wire_is_pending(graph_snapshot, link)) {
      /* An unconfirmed wire has no live worker route to disconnect. */
      rr_ag_view_link_t *edge = &graph_snapshot->links[index];
      rr_ag_view_link_t original = *edge;
      routing_intent_remove(graph_snapshot, &original);
      if (edge->kind == RR_AG_NORMAL) {
         unsigned bit = channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT;
         edge->dst_channels &= ~bit;
         /* A mono output feeding a stereo Y keeps its one source pin
          * until both destination ears are disconnected. */
         if (edge->src_channels == RR_AG_CHANNEL_STEREO)
            edge->src_channels &= ~bit;
         edge->channels = edge->src_channels;
      }
      if (edge->kind != RR_AG_NORMAL || !edge->dst_channels) {
         memmove(edge, edge + 1,
                 (graph_snapshot->link_count - index - 1) * sizeof(*edge));
         graph_snapshot->link_count--;
      } else {
         routing_intent_add(graph_snapshot, edge);
      }
      routing_blueprint_save(graph_snapshot);
      graph_canvas_update_size();
      return TRUE;
   }
   unsigned slot = 0;
   rr_local_modem_request_t modem = {.slot = 0};

   if (g_str_has_prefix(dst, "proc.utility.") && sscanf(dst, "proc.utility.%u", &slot) == 1) {
      rr_audio_utility_info_t info;
      if (!rr_audio_utility_get(slot, &info)) {
         return FALSE;
      }
      rr_audio_utility_request_t req = {.slot = slot, .action = link->kind == RR_AG_NUMBER ? 'C' : channel ? 'J' : 'I'};
      if (link->kind == RR_AG_NORMAL && (info.kind == 'M' || info.kind == 'T' || info.kind == 'R' || info.kind == 'E' || info.kind == 'P')) {
         req.action = channel ? 'Y' : 'X';
         const char *suffix = "";
         if (g_str_has_prefix(src, "proc.utility.") && (link->src_channels & RR_AG_CHANNEL_RIGHT)) {
            suffix = ".B";
         } else if (g_str_has_prefix(src, "osc.")) {
            suffix = (link->src_channels & RR_AG_CHANNEL_RIGHT) ? ".Q" : ".I";
         } else if (g_str_has_prefix(src, "proc.lv2.")) {
            suffix = (link->src_channels & RR_AG_CHANNEL_RIGHT) ? ".R" : ".L";
         } else if (g_str_has_prefix(src, "soundboard.") && (link->src_channels & RR_AG_CHANNEL_RIGHT)) {
            suffix = ".R";
         }
         g_snprintf(req.source, sizeof(req.source), "%s%s", src, suffix);
      }
      rr_audio_utility_request(&req);
   } else if (g_str_has_prefix(src, "proc.utility.") && (!strcmp(dst, "rx.mix") || !strcmp(dst, "hq.mix")) && sscanf(src, "proc.utility.%u", &slot) == 1) {
      rr_audio_utility_info_t info;
      if (!rr_audio_utility_get(slot, &info)) {
         return FALSE;
      }
      gboolean second = (info.kind == 'D' || info.kind == 'T') && (link->src_channels & RR_AG_CHANNEL_RIGHT);
      char route = second ? info.route_b : info.route;
      unsigned mask = graph_route_mask(route) & ~(1u << channel);
      rr_audio_utility_request(&(rr_audio_utility_request_t){.slot = slot,
                                                             .action = second ? 'Q' : 'O',
                                                             .route = mask == 3   ? 'S'
                                                                      : mask == 1 ? 'L'
                                                                      : mask == 2 ? 'R'
                                                                                  : 'M'});
   } else if (link->kind == RR_AG_NUMBER && g_str_has_prefix(dst, "meter.voltage.")) {
      unsigned meter = 0;
      char tail = 0;
      if (sscanf(dst, "meter.voltage.%u%c", &meter, &tail) != 1 || !audio_voltage_meter_bind(meter, "")) {
         return FALSE;
      }
   } else if (link->kind == RR_AG_NUMBER && g_str_has_prefix(dst, "soundboard.")) {
      unsigned board = 0;
      if (sscanf(dst, "soundboard.%u", &board) != 1 || board < 1 || board > RR_SOUNDBOARD_MAX) {
         return FALSE;
      }
      rr_soundboard_request_t request = {.action = 'U', .board = (uint8_t)board};
      rr_soundboard_request(&request);
   } else if (link->kind == RR_AG_NUMBER) {
      unsigned oscillator = 0;
      if (sscanf(dst, "osc.%u", &oscillator) != 1 || oscillator < 1 || oscillator > RR_AUDIO_OSC_MAX) {
         return FALSE;
      }
      rr_audio_osc_control_request_t req = {.action = 'U', .slot = oscillator};
      g_strlcpy(req.source, src, sizeof(req.source));
      g_strlcpy(req.property, link->control_pin == 0 ? "frequency" : link->control_pin == 1 ? "level" : "waveform", sizeof(req.property));
      audio_request_oscillator_control(&req);
   } else if (!strcmp(src,"hq.mix") && g_str_has_prefix(dst,"mix.sink.client.")) {
      /* An exclusive hardware destination has no half-connected state. */
      audio_request_device_mixer("sink.client.dsp0","hq.mix",'H');
   } else if (g_str_has_prefix(dst, "mix.sink.client.")) {
      unsigned mask = (link->dst_channels & ~(channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT));
      char board_source[64];
      if ((link->src_channels & RR_AG_CHANNEL_RIGHT) && g_str_has_prefix(src, "soundboard.")) {
         g_snprintf(board_source, sizeof(board_source), "%s.R", src);
         src = board_source;
      } else if ((link->src_channels & RR_AG_CHANNEL_RIGHT) && g_str_has_prefix(src, "proc.utility.")) {
         g_snprintf(board_source, sizeof(board_source), "%s.B", src);
         src = board_source;
      } else if (g_str_has_prefix(src, "osc.")) {
         g_snprintf(board_source, sizeof(board_source), "%s.%c", src, link->src_channels & RR_AG_CHANNEL_RIGHT ? 'Q' : 'I');
         src = board_source;
      } else if (g_str_has_prefix(src, "proc.lv2.") && graph_snapshot->nodes[link->src].channels == 2) {
         g_snprintf(board_source, sizeof(board_source), "%s.%c", src, link->src_channels & RR_AG_CHANNEL_RIGHT ? 'R' : 'L');
         src = board_source;
      }
      audio_request_device_mixer(dst, src, mask == 3 ? 'S' : mask == 1 ? 'L' : mask == 2 ? 'R' : 'M');
   } else if (g_str_has_prefix(src, "rrs.") && (!strcmp(dst, "rx.mix") || !strcmp(dst, "hq.mix") || !strcmp(dst, "tx.mix"))) {
      unsigned bus = !strcmp(dst, "rx.mix") ? 0 : !strcmp(dst, "hq.mix") ? 1 : 2;
      unsigned mask = routing_script_mask(src, dst) & ~(1u << (unsigned)channel);
      audio_request_script_route(src, bus, mask);
   } else if (g_str_has_prefix(src, "osc.")) {
      unsigned oscillator = 0;
      char extra = 0;
      if (sscanf(src, "osc.%u%c", &oscillator, &extra) != 1 || oscillator < 1 || oscillator > RR_AUDIO_OSC_MAX) {
         return FALSE;
      }
      rr_audio_osc_request_t request = {.action = 'U', .slot = oscillator, .port = (unsigned)channel};
      if (!strcmp(dst, "tx.mix") || !strcmp(dst, "rx.mix") || !strcmp(dst, "hq.mix")) {
         g_strlcpy(request.target, dst, sizeof(request.target));
      } else if (g_str_has_prefix(dst, "proc.lv2.")) {
         unsigned effect = 0;
         if (sscanf(dst, "proc.lv2.%u", &effect) != 1 || !effect || effect > RR_AUDIO_EFFECT_MAX) {
            return FALSE;
         }
         g_snprintf(request.target, sizeof(request.target), "proc.lv2.%u.in.%c", effect, link->dst_channels & RR_AG_CHANNEL_RIGHT ? 'R' : 'L');
      } else if (g_str_has_prefix(dst, "modem")) {
         g_strlcpy(request.target, dst, sizeof(request.target));
      } else {
         return FALSE;
      }
      audio_request_oscillator(&request);
   } else if (sscanf(dst, "modem%u.rx", &slot) == 1 && slot && slot <= RR_LOCAL_MODEM_MAX) {
      modem.slot = slot;
      modem.action = RR_LOCAL_MODEM_ROUTE;
      rr_local_modem_request(&modem);
   } else if (sscanf(src, "modem%u.tx", &slot) == 1 && slot && slot <= RR_LOCAL_MODEM_MAX) {
      modem.slot = slot;
      modem.action = link->kind == RR_AG_CONTROL ? RR_LOCAL_MODEM_PTT_ROUTE : RR_LOCAL_MODEM_TX_ROUTE;
      rr_local_modem_request(&modem);
   } else if (g_str_has_prefix(src, "soundboard.") && (!strcmp(dst, "tx.mix") || !strcmp(dst, "rx.mix") || !strcmp(dst, "hq.mix"))) {
      routing_board_patch(src, dst, !!(link->src_channels & RR_AG_CHANNEL_RIGHT), (unsigned)channel, FALSE);
   } else if (!strcmp(src, "src.client.dsp0") && !strcmp(dst, "tx.mix")) {
      audio_request_mic_tx_channel((unsigned)channel, false);
   } else if (g_str_has_prefix(dst, "proc.lv2.")) {
      unsigned fx = 0;
      if (sscanf(dst, "proc.lv2.%u", &fx) != 1 || fx < 1 || fx > RR_AUDIO_EFFECT_MAX) {
         return FALSE;
      }
      rr_audio_effect_request_t req = {.action = 'R', .slot = fx, .channel = (unsigned)channel};
      audio_request_effect_block(&req);
   } else if (g_str_has_prefix(src, "proc.lv2.")) {
      unsigned fx = 0;

      if (sscanf(src, "proc.lv2.%u", &fx) != 1 || fx < 1 || fx > RR_AUDIO_EFFECT_MAX) {
         return FALSE;
      }
      rr_audio_effect_request_t req = {.action = 'O', .slot = fx, .channel = (unsigned)channel, .output = 'M'};
      audio_request_effect_block(&req);
   } else if (graph_snapshot->nodes[link->src].type == RR_AG_SOURCE) {
      graph_set_channel(link->src, channel, FALSE);
   } else {
      return FALSE;
   }
   routing_queue();

   return TRUE;
}

/* Menus hold stable node IDs, not snapshot indices: a core graph refresh between opening the menu and selecting Disconnect must not hit a new link. */
static void routing_wire_remove(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *from = g_object_get_data(G_OBJECT(item), "rr-wire-from");
   const char *to = g_object_get_data(G_OBJECT(item), "rr-wire-to");
   gint ch = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "rr-wire-channel"));
   gint kind = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "rr-wire-kind"));

   if (!graph_snapshot || !from || !to) {
      return;
   }

   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];

      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count || (gint)link->kind != kind ||
          (link->kind == RR_AG_NUMBER ? ch != link->control_pin
                                      : link->kind != RR_AG_CONTROL && !(link->dst_channels & (ch ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT))) ||
          strcmp(from, graph_snapshot->nodes[link->src].id) || strcmp(to, graph_snapshot->nodes[link->dst].id)) {
         continue;
      }
      routing_disconnect_link(i, ch);

      return;
   }
}

/* Reuse stable-ID disconnect operations for audio/boolean port fan-out. */
static gint routing_source_pin_for_link(const rr_ag_view_link_t *link, gint clicked) {
   if (!link || !graph_snapshot || link->src >= graph_snapshot->node_count) {
      return clicked;
   }
   if (g_str_has_prefix(graph_snapshot->nodes[link->src].id, "osc.")) {
      return link->src_channels & RR_AG_CHANNEL_RIGHT ? 1 : 0;
   }
   if (g_str_has_prefix(graph_snapshot->nodes[link->src].id, "soundboard.")) {
      return link->dst_channels & RR_AG_CHANNEL_LEFT ? 0 : 1;
   }
   /* For a single mono output the clicked source pin is always 0,
    * but the independently removable destination may be right-only. */
   if (link->src_channels == RR_AG_CHANNEL_LEFT && link->dst_channels == RR_AG_CHANNEL_RIGHT) {
      return 1;
   }
   return clicked;
}
static gboolean routing_audio_pin_disconnect(gint hit_source, gint channel, gboolean mixer, GdkEventButton *event) {
   if (!graph_snapshot || channel < 0) {
      return FALSE;
   }
   guint node = hit_source < 0 ? (guint)(-hit_source - 1) : (guint)hit_source;
   if (node >= graph_snapshot->node_count) {
      return FALSE;
   }
   gboolean incoming = hit_source < 0 || mixer;
   unsigned count = 0;
   guint first = 0;
   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];
      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count || !routing_link_disconnectable(link) ||
          !rr_routing_pin_matches_link(graph_snapshot, link, node, incoming, channel)) {
         continue;
      }
      first = i;
      count++;
   }
   if (!count) {
      return FALSE;
   }
   if (count == 1) {
      return routing_disconnect_link(first, graph_snapshot->links[first].kind == RR_AG_NUMBER ? graph_snapshot->links[first].control_pin
                                            : graph_snapshot->links[first].kind == RR_AG_CONTROL
                                               ? 0
                                               : routing_source_pin_for_link(&graph_snapshot->links[first], channel));
   }
   GtkWidget *menu = gtk_menu_new();
   for (guint i = 0; i < graph_snapshot->link_count; i++) {
      const rr_ag_view_link_t *link = &graph_snapshot->links[i];
      if (link->src >= graph_snapshot->node_count || link->dst >= graph_snapshot->node_count || !routing_link_disconnectable(link) ||
          !rr_routing_pin_matches_link(graph_snapshot, link, node, incoming, channel)) {
         continue;
      }
      const char *from = graph_snapshot->nodes[link->src].id;
      const char *to = graph_snapshot->nodes[link->dst].id;
      gchar *name = g_strdup_printf("%s → %s (%s)", from, to,
                                    link->kind == RR_AG_NUMBER    ? (link->control_pin == 0   ? "Frequency"
                                                                     : link->control_pin == 1 ? "Level"
                                                                                              : "Waveform")
                                    : link->kind == RR_AG_CONTROL ? "Boolean"
                                    : channel                     ? "R"
                                                                  : "L");
      GtkWidget *item = gtk_menu_item_new_with_label(name);
      g_free(name);
      g_object_set_data_full(G_OBJECT(item), "rr-wire-from", g_strdup(from), g_free);
      g_object_set_data_full(G_OBJECT(item), "rr-wire-to", g_strdup(to), g_free);
      g_object_set_data(G_OBJECT(item), "rr-wire-channel",
                        GINT_TO_POINTER(link->kind == RR_AG_NUMBER    ? link->control_pin
                                        : link->kind == RR_AG_CONTROL ? 0
                                                                      : routing_source_pin_for_link(link, channel)));
      g_object_set_data(G_OBJECT(item), "rr-wire-kind", GINT_TO_POINTER(link->kind));
      g_signal_connect(item, "activate", G_CALLBACK(routing_wire_remove), NULL);
      gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   }
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}

static gboolean routing_wire_context_menu(GdkEventButton *event, double x, double y) {
   guint index = 0;
   gint channel = 0;

   if (!graph_link_at(x, y, &index, &channel)) {
      return FALSE;
   }
   const rr_ag_view_link_t *link = &graph_snapshot->links[index];
   GtkWidget *menu = gtk_menu_new(), *disconnect = gtk_menu_item_new_with_label("Disconnect wire");
   gtk_widget_set_size_request(disconnect, -1, 48);
   g_object_set_data_full(G_OBJECT(disconnect), "rr-wire-from", g_strdup(graph_snapshot->nodes[link->src].id), g_free);
   g_object_set_data_full(G_OBJECT(disconnect), "rr-wire-to", g_strdup(graph_snapshot->nodes[link->dst].id), g_free);
   g_object_set_data(G_OBJECT(disconnect), "rr-wire-channel", GINT_TO_POINTER(link->kind == RR_AG_NUMBER ? link->control_pin : channel));
   g_object_set_data(G_OBJECT(disconnect), "rr-wire-kind", GINT_TO_POINTER(link->kind));
   g_signal_connect(disconnect, "activate", G_CALLBACK(routing_wire_remove), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), disconnect);
   g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);

   return TRUE;
}

/* Select only complete rectangular objects: the inclusive bounds test deliberately excludes anything intersecting the marquee edge. */
static gboolean routing_marquee_contains(double x, double y, double w, double h) {
   return rrui_patch_marquee_contains(graph_marquee_x0, graph_marquee_y0,
                                     graph_marquee_x1, graph_marquee_y1,
                                     x, y, w, h);
}

static void routing_marquee_update(void) {
   if (!graph_marquee_active) {
      return;
   }
   routing_graph_clear_selection();

   if (graph_marquee_base) {
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, graph_marquee_base);
      while (g_hash_table_iter_next(&it, &key, NULL)) {
         routing_graph_select(key, TRUE);
      }
   }

   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

         if (graph_missing_since[i] || !routing_pcm_node_visible(n)) {
            continue;
         }

         if (routing_marquee_contains(routing_node_x(n), routing_node_y(n), RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H)) {
            routing_graph_select(n->id, TRUE);
         }
      }
   }

   if (routing_logic_visible) {
      rr_logic_canvas_foreach_block(routing_select_logic_marquee, NULL);
   }

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (!n->modem && routing_marquee_contains(n->x, n->y, ROUTING_SERIAL_W, ROUTING_SERIAL_H)) {
         routing_graph_select(n->id, TRUE);
      }
   }

   if (routing_effects_visible && routing_effect_blocks) {
      for (guint i = 0; i < routing_effect_blocks->len; i++) {
         const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);

         if (b->standalone) {
            continue; /* Also present in PCM node list. */
         }
         routing_position_t *pos = routing_position(b->id);

         if (pos && routing_marquee_contains(pos->x, pos->y, routing_effect_width(b), routing_effect_height(b))) {
            routing_graph_select(b->id, TRUE);
         }
      }
   }

   if (routing_controls_visible && routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         const routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
         if (!routing_compact_on_page(c)) {
            continue;
         }
         if (routing_marquee_contains(c->x, c->y, ROUTING_CONTROL_WIDTH, ROUTING_CONTROL_HEIGHT)) {
            routing_graph_select(c->uuid, TRUE);
         }
      }
   }
   if (onair_visible || ptt_visible) {
      if (onair_visible && routing_block_on_page("ui.onair") && routing_marquee_contains(onair_x, onair_y, ONAIR_W, ONAIR_H)) {
         routing_graph_select("ui.onair", TRUE);
      }

      if (ptt_visible && routing_block_on_page("ui.ptt") && routing_marquee_contains(ptt_x, ptt_y, 150., 70.)) {
         routing_graph_select("ui.ptt", TRUE);
      }
   }

   if (routing_marks && routing_marks->tool == RR_MARK_SELECT) {
      for (guint i = 0; i < routing_marks->items->len; i++) {
         RRMark *mark = g_ptr_array_index(routing_marks->items, i);
         double left = G_MAXDOUBLE, right = -G_MAXDOUBLE, top = G_MAXDOUBLE, bottom = -G_MAXDOUBLE;

         for (guint j = 0; j + 1 < mark->xy->len; j += 2) {
            double x = g_array_index(mark->xy, double, j);
            double y = g_array_index(mark->xy, double, j + 1);
            left = MIN(left, x);
            right = MAX(right, x);
            top = MIN(top, y);
            bottom = MAX(bottom, y);
         }

         if (left == G_MAXDOUBLE) {
            continue;
         }

         if (mark->kind == RR_MARK_LABEL || mark->kind == RR_MARK_GROUP) {
            right = MAX(right, left + MAX(90., mark->text ? strlen(mark->text) * 8. : 0.));
            top -= 20.;
            bottom += 12.;
         }
         mark->selected = (graph_marquee_marks_base && g_hash_table_contains(graph_marquee_marks_base, mark->uuid)) ||
                          routing_marquee_contains(left, top, right - left, bottom - top);
      }
   }
   graph_canvas_update_size();
}

static void routing_select_logic_marquee(const char *id, double x, double y, double w, double h, gpointer user) {
   (void)user;
   if (routing_marquee_contains(x, y, w, h)) {
      routing_graph_select(id, TRUE);
   }
}
static void routing_draw_logic_selection(const char *id, double x, double y, double w, double h, gpointer user) {
   cairo_t *cr = user;
   if (routing_graph_is_selected(id)) {
      cairo_rectangle(cr, x - 3., y - 3., w + 6., h + 6.);
   }
}
static gboolean routing_marquee_begin(double x, double y, guint modifiers) {
   graph_marquee_active = TRUE;
   graph_marquee_x0 = graph_marquee_x1 = x;
   graph_marquee_y0 = graph_marquee_y1 = y;

   if (graph_marquee_base) {
      g_hash_table_unref(graph_marquee_base);
   }
   graph_marquee_base = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

   if (graph_marquee_marks_base) {
      g_hash_table_unref(graph_marquee_marks_base);
   }
   graph_marquee_marks_base = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

   if (modifiers & GDK_CONTROL_MASK) {
      if (graph_selection) {
         GHashTableIter it;
         gpointer key;
         g_hash_table_iter_init(&it, graph_selection);
         while (g_hash_table_iter_next(&it, &key, NULL)) {
            g_hash_table_add(graph_marquee_base, g_strdup(key));
         }
      }

      if (routing_marks) {
         for (guint i = 0; i < routing_marks->items->len; i++) {
            RRMark *mark = g_ptr_array_index(routing_marks->items, i);

            if (mark->selected) {
               g_hash_table_add(graph_marquee_marks_base, g_strdup(mark->uuid));
            }
         }
      }
   }
   routing_marquee_update();

   return TRUE;
}

static void routing_marquee_end(void) {
   graph_marquee_active = FALSE;
   g_clear_pointer(&graph_marquee_base, g_hash_table_unref);
   g_clear_pointer(&graph_marquee_marks_base, g_hash_table_unref);
   graph_canvas_update_size();
}

static void routing_marquee_draw(cairo_t *cr) {
   /* Called inside the graph transform, to match the object hit-test space. */
   if (graph_marquee_active) {
      double x = MIN(graph_marquee_x0, graph_marquee_x1);
      double y = MIN(graph_marquee_y0, graph_marquee_y1);
      double w = fabs(graph_marquee_x1 - graph_marquee_x0);
      double h = fabs(graph_marquee_y1 - graph_marquee_y0);
      cairo_save(cr);
      cairo_rectangle(cr, x, y, w, h);
      cairo_set_source_rgba(cr, .20, .66, .96, .18);
      cairo_fill_preserve(cr);
      cairo_set_source_rgba(cr, .33, .78, 1., .95);
      cairo_set_line_width(cr, 1.4 / MAX(.01, graph_scale));
      const double dashes[] = {5. / MAX(.01, graph_scale), 3. / MAX(.01, graph_scale)};
      cairo_set_dash(cr, dashes, 2, 0);
      cairo_stroke(cr);
      cairo_restore(cr);
   }
   /* Other canvas objects use the same cyan selection emphasis as PCM blocks. */
   cairo_save(cr);
   cairo_set_source_rgba(cr, .29, .80, 1., .95);
   cairo_set_line_width(cr, 2. / MAX(.01, graph_scale));

   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];

      if (!n->modem && routing_graph_is_selected(n->id)) {
         cairo_rectangle(cr, n->x - 3., n->y - 3., ROUTING_SERIAL_W + 6., ROUTING_SERIAL_H + 6.);
      }
   }

   if (routing_effects_visible && routing_effect_blocks) {
      for (guint i = 0; i < routing_effect_blocks->len; i++) {
         const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);

         if (b->standalone || !routing_graph_is_selected(b->id)) {
            continue;
         }
         routing_position_t *p = routing_position(b->id);

         if (p) {
            cairo_rectangle(cr, p->x - 3., p->y - 3., routing_effect_width(b) + 6., routing_effect_height(b) + 6.);
         }
      }
   }

   if (routing_logic_visible) {
      rr_logic_canvas_foreach_block(routing_draw_logic_selection, cr);
   }
   if (routing_controls_visible && routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         const routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
         if (!routing_compact_on_page(c)) {
            continue;
         }
         if (routing_graph_is_selected(c->uuid)) {
            cairo_rectangle(cr, c->x - 3., c->y - 3., ROUTING_CONTROL_WIDTH + 6., ROUTING_CONTROL_HEIGHT + 6.);
         }
      }
   }
   if (onair_visible || ptt_visible) {
      if (onair_visible && routing_graph_is_selected("ui.onair")) {
         cairo_rectangle(cr, onair_x - 3., onair_y - 3., ONAIR_W + 6., ONAIR_H + 6.);
      }

      if (ptt_visible && routing_graph_is_selected("ui.ptt")) {
         cairo_rectangle(cr, ptt_x - 3., ptt_y - 3., 156., 76.);
      }
   }
   cairo_stroke(cr);
   cairo_restore(cr);
}

static gboolean routing_canvas_add_menu(GdkEventButton *event, double x, double y);
static void routing_touch_long_pressed(GtkGestureLongPress *gesture, gdouble x, gdouble y, gpointer unused) {
   (void)gesture;
   (void)unused;
   double gx, gy;

   if (!graph_snapshot || !graph_pointer(x, y, &gx, &gy)) {
      return;
   }
   GdkEvent *event = gtk_get_current_event();
   gboolean handled = onair_context_menu((GdkEventButton *)event, gx, gy) || routing_serial_context_menu((GdkEventButton *)event, gx, gy) ||
                      routing_lv2_context_menu((GdkEventButton *)event, gx, gy) || routing_modem_context_menu((GdkEventButton *)event, gx, gy) ||
                      routing_compact_graph_menu((GdkEventButton *)event, gx, gy) || routing_common_block_menu((GdkEventButton *)event, gx, gy) ||
                      routing_wire_context_menu((GdkEventButton *)event, gx, gy) || routing_serial_wire_menu((GdkEventButton *)event, gx, gy);
   if (!handled && event)
      handled = routing_canvas_add_menu((GdkEventButton *)event, gx, gy);
   if (event) {
      gdk_event_free(event);
   }
   if (!handled) return;
   /* Cancel the emulated mouse gesture so lifting the finger cannot disconnect a cable, reposition a block, or change an audio level. */
   graph_touch_long_pressed = TRUE;
   graph_drag_source = graph_drag_channel = -1;
   graph_drag_modem_target = graph_drag_rig_target = graph_drag_lv2_target = -1;
   graph_drag_mixer = graph_drag_moved = FALSE;
   graph_node_drag = gain_drag_source = gain_drag_channel = -1;
   rrui_patch_cancel(&routing_patch_drag);
   graph_pan_dragging = FALSE;
}

/* Native I/Q tone generator. No implicit TX routing, and new blocks start muted. */
typedef struct {
   GtkWidget *frequency, *level, *wave;
   GtkWidget *bindings[3];
} routing_osc_form_t;
static void routing_osc_load(GtkSpinButton *slot, gpointer data) {
   routing_osc_form_t *form = data;
   unsigned index = (unsigned)gtk_spin_button_get_value_as_int(slot);
   char key[80];
   g_snprintf(key, sizeof(key), "audio.osc.%u", index);
   char *saved = rrclient_database_setting_get(key);
   double hz = 1200., db = -18.;
   unsigned wave = 0;
   char route = 'M';
   if (!saved || sscanf(saved, "%lf,%lf,%u,%c", &hz, &db, &wave, &route) != 4) {
      hz = 1200.;
      db = -18.;
      wave = 0;
      route = 'M';
   }
   g_free(saved);
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->frequency), CLAMP(hz, 0., 21000.));
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(form->level), CLAMP(db, -90., 0.));
   gtk_combo_box_set_active(GTK_COMBO_BOX(form->wave), MIN(wave, 3u));
   (void)route; /* Stored older monitor route ignored: output remains unpatched. */
   const char *props[] = {"frequency", "level", "waveform"};
   for (unsigned p = 0; p < 3; p++) {
      char key[96];
      g_snprintf(key, sizeof(key), "audio.osc.%u.control.%s", index, props[p]);
      char *value = rrclient_database_setting_get(key);
      gtk_entry_set_text(GTK_ENTRY(form->bindings[p]), value ? value : "");
      g_free(value);
   }
}
static void routing_add_oscillator(GtkButton *button, gpointer unused) {
   (void)unused;
   GtkWidget *parent = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Native I/Q Oscillator", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_REJECT, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);
   GtkWidget *slot = gtk_spin_button_new_with_range(1, RR_AUDIO_OSC_MAX, 1);
   unsigned selected = button ? GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "osc-slot")) : 0;
   if (selected >= 1 && selected <= RR_AUDIO_OSC_MAX) {
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(slot), selected);
   }
   routing_osc_form_t form = {
      .frequency = gtk_spin_button_new_with_range(0, 21000, 1), .level = gtk_spin_button_new_with_range(-90, 0, .5), .wave = gtk_combo_box_text_new()};
   for (unsigned p = 0; p < 3; p++) {
      form.bindings[p] = gtk_entry_new();
   }
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(form.frequency), 1);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(form.level), 1);
   const char *names[] = {"Sine", "Square", "Triangle", "Sawtooth"};
   for (unsigned i = 0; i < G_N_ELEMENTS(names); i++) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(form.wave), names[i]);
   }
   GtkWidget *widgets[] = {slot, form.frequency, form.level, form.wave};
   const char *labels[] = {"Slot (1–8)", "Frequency (Hz)", "Level (dBFS)", "Waveform"};
   for (unsigned i = 0; i < G_N_ELEMENTS(widgets); i++) {
      GtkWidget *label = gtk_label_new(labels[i]);
      gtk_widget_set_halign(label, GTK_ALIGN_START);
      gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), widgets[i], 1, i, 1, 1);
   }
   const char *binding_labels[] = {"Frequency input (control.*)", "Level input (control.*)", "Waveform input (control.*)"};
   for (unsigned p = 0; p < 3; p++) {
      GtkWidget *label = gtk_label_new(binding_labels[p]);
      gtk_widget_set_halign(label, GTK_ALIGN_START);
      gtk_entry_set_placeholder_text(GTK_ENTRY(form.bindings[p]), "Unconnected: use saved setting");
      gtk_grid_attach(GTK_GRID(grid), label, 0, 4 + p, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), form.bindings[p], 1, 4 + p, 1, 1);
   }
   GtkWidget *notice = gtk_label_new("I = sin(phase), Q = cos(phase). Connected numeric inputs override saved values; disconnected inputs use defaults.");
   gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
   gtk_grid_attach(GTK_GRID(grid), notice, 0, 7, 2, 1);
   g_signal_connect(slot, "value-changed", G_CALLBACK(routing_osc_load), &form);
   routing_osc_load(GTK_SPIN_BUTTON(slot), &form);
   gtk_widget_show_all(dialog);
   int response = gtk_dialog_run(GTK_DIALOG(dialog));
   if (response == GTK_RESPONSE_ACCEPT || response == GTK_RESPONSE_REJECT) {
      rr_audio_osc_request_t req = {.action = response == GTK_RESPONSE_ACCEPT ? 'A' : 'D',
                                    .slot = (unsigned)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(slot))};
      if (req.action == 'A') {
         req.config = (rr_audio_osc_config_t){.active = true,
                                              .frequency_hz = gtk_spin_button_get_value(GTK_SPIN_BUTTON(form.frequency)),
                                              .level_db = gtk_spin_button_get_value(GTK_SPIN_BUTTON(form.level)),
                                              .waveform = (unsigned)gtk_combo_box_get_active(GTK_COMBO_BOX(form.wave)),
                                              .route = 'M'};
      }
      audio_request_oscillator(&req);
      if (req.action == 'A') {
         const char *names[] = {"frequency", "level", "waveform"};
         for (unsigned p = 0; p < 3; p++) {
            char key[96];
            g_snprintf(key, sizeof(key), "audio.osc.%u.control.%s", req.slot, names[p]);
            char *old = rrclient_database_setting_get(key);
            const char *new_source = gtk_entry_get_text(GTK_ENTRY(form.bindings[p]));
            if (g_strcmp0(old ? old : "", new_source)) {
               if (old && *old) {
                  rr_audio_osc_control_request_t detach = {.action = 'U', .slot = req.slot};
                  g_strlcpy(detach.property, names[p], sizeof(detach.property));
                  g_strlcpy(detach.source, old, sizeof(detach.source));
                  audio_request_oscillator_control(&detach);
               }
               if (*new_source) {
                  rr_audio_osc_control_request_t attach = {.action = 'B', .slot = req.slot};
                  g_strlcpy(attach.property, names[p], sizeof(attach.property));
                  g_strlcpy(attach.source, new_source, sizeof(attach.source));
                  audio_request_oscillator_control(&attach);
               }
            }
            g_free(old);
         }
      }
   }
   gtk_widget_destroy(dialog);
}
/* Reusable numeric control output, available to oscillator parameter pins.
 * Saved values are fallback; scripts can replace them live without a GUI. */
static void routing_add_numeric_control(GtkButton *button, gpointer unused) {
   (void)unused;
   const char *old_id = button ? g_object_get_data(G_OBJECT(button), "numeric-id") : NULL;
   GtkWidget *parent = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dlg = gtk_dialog_new_with_buttons("Numeric Control Source", GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL,
                                                GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL, "_Remove",
                                                GTK_RESPONSE_REJECT, "_Save", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 9);
   gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), grid, TRUE, TRUE, 0);
   GtkWidget *name = gtk_entry_new();
   GtkWidget *value = gtk_spin_button_new_with_range(-1000000000., 1000000000., .1);
   gtk_spin_button_set_digits(GTK_SPIN_BUTTON(value), 3);
   gtk_entry_set_placeholder_text(GTK_ENTRY(name), "control.ctcss");
   if (old_id) {
      gtk_entry_set_text(GTK_ENTRY(name), old_id);
      gtk_editable_set_editable(GTK_EDITABLE(name), FALSE);
      char key[96];
      g_snprintf(key, sizeof(key), "audio.control.%s", old_id);
      char *saved = rrclient_database_setting_get(key);
      if (saved) {
         char *end = NULL;
         double number = g_ascii_strtod(saved, &end);
         if (end != saved && !*end && isfinite(number)) {
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(value), CLAMP(number, -1000000000., 1000000000.));
         }
      }
      g_free(saved);
   }
   GtkWidget *label = gtk_label_new("Source ID");
   gtk_widget_set_halign(label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), label, 0, 0, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), name, 1, 0, 1, 1);
   label = gtk_label_new("Value");
   gtk_widget_set_halign(label, GTK_ALIGN_START);
   gtk_grid_attach(GTK_GRID(grid), label, 0, 1, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), value, 1, 1, 1, 1);
   label = gtk_label_new("Attach the green VALUE output to an oscillator parameter input.");
   gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
   gtk_grid_attach(GTK_GRID(grid), label, 0, 2, 2, 1);
   gtk_widget_show_all(dlg);
   int response = gtk_dialog_run(GTK_DIALOG(dlg));
   if (response == GTK_RESPONSE_ACCEPT || response == GTK_RESPONSE_REJECT) {
      const char *id = gtk_entry_get_text(GTK_ENTRY(name));
      if (g_str_has_prefix(id, "control.") && strlen(id) > 8 && strlen(id) < 64) {
         rr_audio_osc_control_request_t req = {.action = response == GTK_RESPONSE_ACCEPT ? 'S' : 'D',
                                               .value = gtk_spin_button_get_value(GTK_SPIN_BUTTON(value))};
         g_strlcpy(req.source, id, sizeof(req.source));
         audio_request_oscillator_control(&req);
      }
   }
   gtk_widget_destroy(dlg);
}
/* Script panels follow live soundboard instances automatically.
 * Keep the native GTK widget as fallback when RustyScript is unavailable. */
extern bool rrclient_soundboard_script_enabled(void);
static void routing_soundboard_panel(unsigned slot, gboolean create) {
   if (slot < 1 || slot > RR_SOUNDBOARD_MAX) {
      return;
   }
   /* The native compact pad panel is the canonical routing editor.
    * The bundled RustyScript example is opt-in and must not silently
    * replace it or open a second, oversized panel. */
   gtk_soundboard_open(slot, create);
}
static void routing_mixer_rate_dialog(void) {
   GtkWidget *parent = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons("Add Mixer", parent && GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
   GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
   gtk_container_set_border_width(GTK_CONTAINER(row), 12);
   gtk_box_pack_start(GTK_BOX(area), row, FALSE, FALSE, 0);
   gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Output sample rate:"), FALSE, FALSE, 0);
   GtkWidget *speakers = gtk_combo_box_text_new();
   unsigned speaker_count = 0;
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if (!g_str_has_prefix(n->id, "sink.client.") || !strcmp(n->id, "sink.client.dsp0")) {
            continue;
         }
         char *mix_id = g_strdup_printf("mix.%s", n->id);
         gboolean exists = FALSE;
         for (guint j = 0; j < graph_snapshot->node_count; j++) {
            if (!strcmp(graph_snapshot->nodes[j].id, mix_id)) {
               exists = TRUE;
               break;
            }
         }
         g_free(mix_id);
         if (exists) {
            continue;
         }
         gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(speakers), n->id, n->rig[0] ? n->rig : n->id);
         speaker_count++;
      }
   }
   if (speaker_count) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(speakers), 0);
   }
   if (speaker_count > 1) {
      gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Speaker:"), FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(row), speakers, FALSE, FALSE, 0);
   } else {
      g_object_ref_sink(speakers);
   }
   GtkWidget *rates = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rates), "16000", "16 kHz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rates), "44100", "44.1 kHz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rates), "48000", "48 kHz");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(rates), "48000");
   gtk_box_pack_start(GTK_BOX(row), rates, FALSE, FALSE, 0);
   gtk_widget_show_all(area);
   if (!speaker_count) {
      GtkWidget *note = gtk_label_new("Configure a secondary playback device first.");
      gtk_box_pack_start(GTK_BOX(area), note, FALSE, FALSE, 0);
      gtk_widget_show(note);
      gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT, FALSE);
   }
   if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
      const char *value = gtk_combo_box_get_active_id(GTK_COMBO_BOX(rates));
      const char *sink = gtk_combo_box_get_active_id(GTK_COMBO_BOX(speakers));
      if (value && sink) {
         unsigned rate = (unsigned)g_ascii_strtoull(value, NULL, 10);
         audio_request_device_mixer_rate(sink, rate);
         routing_queue();
      }
   }
   gtk_widget_destroy(dialog);
   if (speaker_count <= 1) {
      g_object_unref(speakers);
   }
}
/* Utility blocks use a regular core event request. A selected PCM source
 * is connected at creation; unlike cosmetic graph nodes the source PCM
 * travels through the actual utility DSP host. This dialog also edits an
 * existing block without changing its stable routing identity. */
static gboolean routing_utility_dialog(char kind, unsigned existing) {
   if (rr_audio_utility_radio_view(kind)) {
      if (existing) {
         gtk_radio_widget_present(existing, kind);
         return TRUE;
      }
      for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
         char key[96];
         g_snprintf(key, sizeof(key), "audio.utility.%u.kind", slot);
         char *used = rrclient_database_setting_get(key);
         bool occupied = used && *used;
         g_free(used);
         if (occupied) continue;
         rr_audio_utility_info_t live;
         if (rr_audio_utility_get(slot, &live)) continue;
         char id[64];
         g_snprintf(id, sizeof(id), "proc.utility.%u", slot);
         routing_block_assign_page(id, rr_logic_canvas_get_page());
         rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'A', .kind = kind, .slot = slot});
         routing_queue();
         return TRUE;
      }
      Log(LOG_WARN, "gtk.routing", "No free graph utility slots for radio widget");
      return FALSE;
   }
   if (existing && kind == 'E') {
      return routing_listener_dialog(existing);
   }
   if (existing && kind == 'P') {
      return routing_selector_dialog(existing);
   }
   if (!kind || !strchr("GSLVNWCDMTREPF", kind)) {
      return FALSE;
   }
   GtkWidget *parent = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   const char *name = kind == 'G'   ? "Noise Gate"
                      : kind == 'S' ? "Squelch + CNG"
                      : kind == 'L' ? "Limiter"
                      : kind == 'F' ? "Beep Buster"
                      : kind == 'V' ? "Speech Detector"
                      : kind == 'N' ? "CNG"
                      : kind == 'C' ? "CNG"
                      : kind == 'D' ? "A/B Out"
                      : kind == 'M' ? "Mono Mixer"
                      : kind == 'T' ? "Stereo Mixer"
                      : kind == 'R' ? "Explicit Resampler"
                      : kind == 'E' ? "Stereo Listener"
                      : kind == 'P' ? "Multi-input Selector"
                                    : "A/B In";
   gboolean mixer = kind == 'M' || kind == 'T' || kind == 'E' || kind == 'P';
   gboolean clocked = mixer || kind == 'R';
   char *title = g_strdup_printf("%s %s", existing ? "Configure" : "Add", name);
   GtkWidget *dialog =
      gtk_dialog_new_with_buttons(title, parent && GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                  "_Cancel", GTK_RESPONSE_CANCEL, existing ? "_Apply" : "_Add", GTK_RESPONSE_ACCEPT, NULL);
   g_free(title);
   GtkWidget *body = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
   GtkWidget *grid = gtk_grid_new();
   gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
   gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
   gtk_box_pack_start(GTK_BOX(body), grid, FALSE, FALSE, 0);
   GtkWidget *source = gtk_combo_box_text_new_with_entry();
   GtkWidget *second = gtk_combo_box_text_new_with_entry();
   GtkWidget *control = gtk_combo_box_text_new_with_entry();
   GtkWidget *output = gtk_combo_box_text_new();
   GtkWidget *rate = gtk_combo_box_text_new();
   if (kind == 'R') {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "auto", "Automatic (HQ sink clock)");
   }
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "16000", "16 kHz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "44100", "44.1 kHz");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate), "48000", "48 kHz");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate), "16000");
   GtkWidget *output_b = gtk_combo_box_text_new();
   GtkWidget *level = gtk_spin_button_new_with_range(kind == 'F'   ? 0.
                                                      : kind == 'S'   ? .05
                                                     : kind == 'V' ? 0.
                                                     : kind == 'L' ? -40.
                                                                   : -100.,
                                                     kind == 'F' ? 60. : (kind == 'S' || kind == 'V') ? 1.
                                                     : kind == 'N'                ? -18.
                                                                                  : 0.,
                                                     (kind == 'S' || kind == 'V') ? .05 : 1.);
   GtkWidget *speech_choice = gtk_combo_box_text_new();
   const struct {
      const char *id, *label;
   } speech_options[] = {
      {"0", "Not Speech (0%)"}, {"0.2", "Maybe Speech (20%)"}, {"0.5", "Probably Speech (50%)"}, {"0.65", "Speech (65%)"}, {"0.85", "Definitely Speech (85%)"}};
   for (unsigned i = 0; i < G_N_ELEMENTS(speech_options); i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(speech_choice), speech_options[i].id, speech_options[i].label);
   }
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(speech_choice), "0.5");
   GtkWidget *comfort = gtk_check_button_new_with_label("Generate comfort noise when closed");
   GtkWidget *adaptive = gtk_check_button_new_with_label("Track previous audio level");
   GtkWidget *offset = gtk_spin_button_new_with_range(3., 36., 1.);
   GtkWidget *limiter_mode = gtk_combo_box_text_new();
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(limiter_mode), "0", "Peak limiter");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(limiter_mode), "1", "Hard clipper");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(limiter_mode), "2", "Soft clipper");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(limiter_mode), "0");
   gtk_spin_button_set_value(GTK_SPIN_BUTTON(offset), 15.);
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(adaptive), TRUE);
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output), "M", "Muted (default)");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output), "S", "RX stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output), "L", "RX left");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output), "R", "RX right");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(output), "M");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output_b), "M", "Muted");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output_b), "S", "RX stereo");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output_b), "L", "RX left");
   gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(output_b), "R", "RX right");
   gtk_combo_box_set_active_id(GTK_COMBO_BOX(output_b), "M");
   for (unsigned i = 0; graph_snapshot && i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      if (n->type == RR_AG_SOURCE && !n->read_only && !g_str_has_prefix(n->id, "control.") && !g_str_has_prefix(n->id, "proc.utility.")) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(source), n->id);
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(second), n->id);
      }
      if (g_str_has_prefix(n->id, "control.")) {
         gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(control), n->id);
      }
   }
   char stored_a[64] = "", stored_b[64] = "", stored_control[64] = "";
   if (existing) {
      rr_audio_utility_info_t info;
      if (rr_audio_utility_get(existing, &info)) {
         g_strlcpy(stored_a, info.source_a, sizeof(stored_a));
         if (kind == 'R') {
            rr_audio_utility_input(existing, stored_a, sizeof(stored_a));
         }
         g_strlcpy(stored_b, info.source_b, sizeof(stored_b));
         g_strlcpy(stored_control, info.control, sizeof(stored_control));
         char route[2] = {info.route, 0};
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(output), route);
         route[0] = info.route_b;
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(output_b), route);
         char clock[16];
         g_snprintf(clock, sizeof(clock), "%u", info.rate_hz);
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate), info.rate_auto ? "auto" : clock);
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(comfort), info.comfort);
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(adaptive), info.adaptive);
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(offset), info.offset);
         char mode_id[4];
         g_snprintf(mode_id, sizeof(mode_id), "%u", info.limiter_mode);
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(limiter_mode), mode_id);
         gtk_spin_button_set_value(GTK_SPIN_BUTTON(level), kind == 'F' ? info.reduction_db : kind == 'N' ? info.value : info.threshold);
         if (kind == 'V') {
            gtk_combo_box_set_active(GTK_COMBO_BOX(speech_choice), info.threshold >= .85f   ? 4
                                                                   : info.threshold >= .65f ? 3
                                                                   : info.threshold >= .5f  ? 2
                                                                   : info.threshold >= .2f  ? 1
                                                                                            : 0);
         }
      }
   } else {
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(level), kind == 'L' ? -1. : kind == 'N' ? -48. : kind == 'S' ? .6 : kind == 'V' ? .5 : kind == 'F' ? 30. : -36.);
   }
   gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(source))), stored_a);
   gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(second))), stored_b);
   gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(control))), stored_control);
   unsigned row = 0;
   if (clocked) {
      if (kind == 'R' && !existing) {
         gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate), "auto");
      }
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new(kind == 'R' ? "Output sample rate:" : "Mixer sample rate:"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), rate, 1, row++, 1, 1);
      gtk_widget_set_sensitive(rate, !existing);
      gtk_grid_attach(GTK_GRID(grid),
                      gtk_label_new(kind == 'R' ? "One input, one conversion, output clock matches the downstream bus."
                                                : "Connect and remove individual inputs on the canvas."),
                      0, row++, 2, 1);
   }
   if (kind != 'N' && !mixer) {
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new(kind == 'W' ? "Audio A:" : "Audio source:"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), source, 1, row++, 1, 1);
      if (kind == 'W' || kind == 'M') {
         gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Audio B:"), 0, row, 1, 1);
         gtk_grid_attach(GTK_GRID(grid), second, 1, row++, 1, 1);
      }
   }
   if (kind == 'W' || kind == 'D' || kind == 'S' || kind == 'N' || kind == 'C' || kind == 'V' || kind == 'F') {
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new(kind == 'F' ? "Reduction (dB) control source:" : "Control source (optional):"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), control, 1, row++, 1, 1);
   }
   if (kind == 'V') {
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new("COS threshold:"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), speech_choice, 1, row++, 1, 1);
   }
   if (kind == 'G' || kind == 'S' || kind == 'L' || kind == 'N' || kind == 'C' || kind == 'F') {
      gtk_grid_attach(GTK_GRID(grid),
                      gtk_label_new(kind == 'F'   ? "Notch reduction (0–60 dB):"
                                     : kind == 'L'   ? "Peak ceiling (dBFS):"
                                    : kind == 'N' ? "Noise level (dBFS):"
                                    : kind == 'S' ? "Speech confidence to open (0..1):"
                                                  : "Gate threshold (dBFS):"),
                      0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), level, 1, row++, 1, 1);
   }
   if (kind == 'G' || kind == 'S') {
      gtk_grid_attach(GTK_GRID(grid), comfort, 0, row++, 2, 1);
      gtk_grid_attach(GTK_GRID(grid), adaptive, 0, row++, 2, 1);
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Noise below audio (dB):"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), offset, 1, row++, 1, 1);
   }
   if (kind == 'L') {
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Limiter mode:"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), limiter_mode, 1, row++, 1, 1);
   }
   gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Audio output:"), 0, row, 1, 1);
   gtk_grid_attach(GTK_GRID(grid), output, 1, row++, 1, 1);
   if (kind == 'T' || kind == 'D' || kind == 'E') {
      gtk_grid_attach(GTK_GRID(grid), gtk_label_new(kind == 'E' ? "Audio output R:" : "Audio output B:"), 0, row, 1, 1);
      gtk_grid_attach(GTK_GRID(grid), output_b, 1, row++, 1, 1);
   }
   GtkWidget *note =
      gtk_label_new(clocked ? "Output clock is selected at creation. No implicit TX or PTT." : "DSP input clock: 16 kHz mono. No implicit TX or PTT.");
   gtk_grid_attach(GTK_GRID(grid), note, 0, row, 2, 1);
   gtk_widget_show_all(body);
   gboolean ok = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   if (ok) {
      unsigned slot = existing;
      if (!slot) {
         for (unsigned i = 1; i <= RR_AUDIO_UTILITY_MAX; i++) {
            char key[96];
            g_snprintf(key, sizeof(key), "audio.utility.%u.kind", i);
            char *used = rrclient_database_setting_get(key);
            gboolean occupied = used && *used;
            g_free(used);
            if (!occupied) {
               slot = i;
               break;
            }
         }
      }
      if (slot) {
         if (!existing) {
            rr_audio_utility_request(
               &(rr_audio_utility_request_t){.action = 'A',
                                             .kind = kind,
                                             .slot = slot,
                                             .value = clocked ? (float)g_ascii_strtod(gtk_combo_box_get_active_id(GTK_COMBO_BOX(rate)), NULL) : 0.f});
            /* A new processor belongs to the page where Add was used.
             * Never wait for the asynchronous snapshot to guess ownership. */
            char node_id[64];
            g_snprintf(node_id, sizeof(node_id), "proc.utility.%u", slot);
            routing_block_assign_page(node_id, rr_logic_canvas_get_page());
         }
         GtkWidget *w = gtk_bin_get_child(GTK_BIN(source));
         const char *a = gtk_entry_get_text(GTK_ENTRY(w));
         if (kind != 'N' && !mixer) {
            rr_audio_utility_request_t req = {.action = 'I', .slot = slot};
            g_strlcpy(req.source, a, sizeof(req.source));
            rr_audio_utility_request(&req);
         }
         if (kind == 'W') {
            rr_audio_utility_request_t req = {.action = 'J', .slot = slot};
            g_strlcpy(req.source, gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(second)))), sizeof(req.source));
            rr_audio_utility_request(&req);
         }
         if (kind == 'W' || kind == 'D' || kind == 'S' || kind == 'N' || kind == 'C' || kind == 'V') {
            rr_audio_utility_request_t req = {.action = 'C', .slot = slot};
            g_strlcpy(req.source, gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(control)))), sizeof(req.source));
            rr_audio_utility_request(&req);
         }
         if (kind == 'G' || kind == 'S' || kind == 'L' || kind == 'N' || kind == 'C' || kind == 'V' || kind == 'F') {
            rr_audio_utility_request_t req = {.action = 'P',
                                              .slot = slot,
                                              .value = kind == 'V' ? (float)g_ascii_strtod(gtk_combo_box_get_active_id(GTK_COMBO_BOX(speech_choice)), NULL)
                                                                   : (float)gtk_spin_button_get_value(GTK_SPIN_BUTTON(level))};
            g_strlcpy(req.property, kind == 'F' ? "reduction_db" : kind == 'L' ? "ceiling" : kind == 'N' ? "level" : "threshold", sizeof(req.property));
            rr_audio_utility_request(&req);
         }
         if (kind == 'G' || kind == 'S') {
            rr_audio_utility_request_t req = {.action = 'P', .slot = slot, .value = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(comfort)) ? 1.f : 0.f};
            g_strlcpy(req.property, "comfort", sizeof(req.property));
            rr_audio_utility_request(&req);
            req.value = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(adaptive)) ? 1.f : 0.f;
            g_strlcpy(req.property, "adaptive", sizeof(req.property));
            rr_audio_utility_request(&req);
            req.value = (float)gtk_spin_button_get_value(GTK_SPIN_BUTTON(offset));
            g_strlcpy(req.property, "offset", sizeof(req.property));
            rr_audio_utility_request(&req);
         }
         if (kind == 'L') {
            const char *mode = gtk_combo_box_get_active_id(GTK_COMBO_BOX(limiter_mode));
            rr_audio_utility_request_t req = {.action = 'P', .slot = slot, .value = mode ? (float)g_ascii_strtoull(mode, NULL, 10) : 0.f};
            g_strlcpy(req.property, "mode", sizeof(req.property));
            rr_audio_utility_request(&req);
         }
         const char *route = gtk_combo_box_get_active_id(GTK_COMBO_BOX(output));
         rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'O', .slot = slot, .route = route && *route ? *route : 'M'});
         if (kind == 'T' || kind == 'D' || kind == 'E') {
            const char *b = gtk_combo_box_get_active_id(GTK_COMBO_BOX(output_b));
            rr_audio_utility_request(&(rr_audio_utility_request_t){.action = 'Q', .slot = slot, .route = b && *b ? *b : 'M'});
         }
         routing_queue();
      }
   }
   gtk_widget_destroy(dialog);
   return ok;
}
static void routing_canvas_add_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   const char *kind = g_object_get_data(G_OBJECT(item), "routing-create");
   if (!kind) {
      return;
   }
   GtkWidget *toplevel = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   if (g_str_has_prefix(kind, "widget:")) {
      routing_compact_create((GtkButton *)item, (gpointer)(kind + 7));
   } else if (!strcmp(kind, "trunk")) {
      routing_trunks_ensure();
      if (routing_trunk_graph) {
         double x, y;
         routing_creation_point(&x, &y);
         char left[RRS_PATCH_NAME_MAX], right[RRS_PATCH_NAME_MAX];
         if (rrui_trunk_create(routing_trunk_graph, rr_logic_canvas_get_page(), MAX(0., x), MAX(0., y), left, right)) {
            g_strlcpy(routing_trunk_selected, left, sizeof(routing_trunk_selected));
            routing_trunks_save();
         }
      }
   } else if (!strcmp(kind, "effect")) {
      routing_add_effect((GtkButton *)item, NULL);
   } else if (!strcmp(kind, "oscillator")) {
      routing_add_oscillator((GtkButton *)item, NULL);
   } else if (!strcmp(kind, "numeric")) {
      routing_add_numeric_control((GtkButton *)item, NULL);
   } else if (!strcmp(kind, "voltmeter")) {
      for (unsigned slot = 1; slot <= RR_AUDIO_VOLT_METER_MAX; slot++) {
         if (audio_voltage_meter_info(slot, NULL, NULL, NULL, NULL)) {
            continue;
         }
         if (audio_voltage_meter_create(slot)) {
            routing_queue();
         }
         break;
      }
   } else if (!strcmp(kind, "new-vfo")) {
      routing_utility_dialog(RR_UTILITY_VFO_VIEW, 0);
   } else if (!strcmp(kind, "new-rf")) {
      routing_utility_dialog(RR_UTILITY_RF_VIEW, 0);
   } else if (!strcmp(kind, "new-af")) {
      routing_utility_dialog(RR_UTILITY_AF_VIEW, 0);
   } else if (!strcmp(kind, "modem")) {
      routing_new_modem((GtkButton *)item, NULL);
   } else if (!strcmp(kind, "pulse-device")) {
      gtk_client_audio_setup_open();
   } else if (g_str_has_prefix(kind, "utility:")) {
      routing_utility_dialog(kind[8], 0);
   } else if (!strcmp(kind, "soundboard")) {
      unsigned slot = 0;
      for (unsigned i = 1; i <= RR_SOUNDBOARD_MAX; i++) {
         char key[96];
         g_snprintf(key, sizeof(key), "audio.soundboard.%u.enabled", i);
         char *enabled = rrclient_database_setting_get(key);
         gboolean in_use = enabled && !g_ascii_strcasecmp(enabled, "true");
         g_free(enabled);
         if (!in_use) {
            slot = i;
            break;
         }
      }
      if (slot) {
         routing_soundboard_panel(slot, TRUE);
         routing_queue();
      }
   } else if (g_str_has_prefix(kind, "soundboard:")) {
      unsigned slot = (unsigned)g_ascii_strtoull(kind + 11, NULL, 10);
      routing_soundboard_panel(slot, FALSE);
   } else if (!strcmp(kind, "mixer")) {
      routing_mixer_rate_dialog();
   } else if (!strcmp(kind, "vrig")) {
      rr_vrig_block_request(&(rr_vrig_block_request_t){.slot = RR_SERCOM_VRIG_MAX, .create = TRUE});
      routing_queue();
   } else if (!strcmp(kind, "true") || !strcmp(kind, "false")) {
      routing_create_position_logic();
      rr_logic_canvas_add_constant(!strcmp(kind, "true"));
      routing_create_select_logic();
   } else if (!strcmp(kind, "note")) {
      routing_create_position_logic();
      rr_logic_canvas_add_note();
      routing_create_select_logic();
   } else if (!strcmp(kind, "text-indicator")) {
      routing_create_position_logic();
      rr_logic_canvas_add_text();
      routing_create_select_logic();
   } else if (!strcmp(kind, "onair")) {
      double x, y;
      routing_creation_point(&x, &y);
      onair_x = MAX(0., x - ONAIR_W / 2.);
      onair_y = MAX(0., y - ONAIR_H / 2.);
      onair_add(NULL, NULL);

   } else if (!strcmp(kind, "ptt")) {
      double x, y;
      routing_creation_point(&x, &y);
      ptt_x = MAX(0., x - 75.);
      ptt_y = MAX(0., y - 35.);
      ptt_visible = TRUE;
      onair_save();
      routing_graph_select("ui.ptt", TRUE);
   } else if (g_str_has_prefix(kind, "timer:")) {
      const char *name = kind + 6;
      const char *modes[] = {"duration", "delay", "repeat", "daily", "solar"};
      for (unsigned i = 0; i < G_N_ELEMENTS(modes); i++) {
         if (!strcmp(name, modes[i])) {
            routing_create_position_logic();
            rr_logic_canvas_add_timer(i == 4 ? 5 : i);
            routing_create_select_logic();
            break;
         }
      }
   } else if (g_str_has_prefix(kind, "gate:")) {
      for (unsigned g = 0; g <= RR_GATE_XNOR; g++) {
         if (!strcmp(kind + 5, rr_gate_kind_name((rr_gate_kind_t)g))) {
            routing_create_position_logic();
            rr_logic_canvas_add_kind(g);
            routing_create_select_logic();
            break;
         }
      }
   }
   (void)toplevel;
   routing_create_at_cursor = FALSE;
   graph_canvas_update_size();
}
static GtkWidget *routing_add_subitem(GtkWidget *menu, const char *label, const char *action) {
   GtkWidget *item = gtk_menu_item_new_with_label(label);
   g_object_set_data_full(G_OBJECT(item), "routing-create", g_strdup(action), g_free);
   g_signal_connect(item, "activate", G_CALLBACK(routing_canvas_add_action), NULL);
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
   return item;
}
static void routing_canvas_add_menu_done(GtkWidget *menu, gpointer unused) {
   (void)unused;
   routing_create_at_cursor = FALSE;
   gtk_widget_destroy(menu);
}
/* One Add menu model for pointer context and toolbar. Context-click places
 * graph items at the pointer; toolbar insertion uses the canvas center. */
/* Keep pointer, toolbar and keyboard Add menus identical. Categories follow
 * the signal flow rather than mixing source, processing and widget actions. */
static GtkWidget *routing_add_category(GtkWidget *parent, const char *label) {
   return rr_gtk_graph_menu_category(parent, label);
}
static void routing_annotation_menu_action(GtkMenuItem *item, gpointer unused) {
   (void)unused;
   routing_marks_ensure();
   guint action = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "mark-tool-action"));
   if (action >= 1 && action <= 7) {
      rr_marks_release(routing_marks);
      routing_marks->tool = (RRMarkTool)(action - 1);
      routing_annotation_tools_set_visible(TRUE);
      if (graph_canvas) {
         gtk_widget_grab_focus(graph_canvas);
      }
   } else if (action == 8) {
      GtkWidget *dialog = gtk_color_chooser_dialog_new("Annotation Color", NULL);
      gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &routing_marks->default_color);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
         rr_marks_checkpoint(routing_marks);
         gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &routing_marks->default_color);
         for (guint i = 0; i < routing_marks->items->len; i++) {
            RRMark *mark = g_ptr_array_index(routing_marks->items, i);
            if (mark->selected) {
               mark->color = routing_marks->default_color;
            }
         }
         routing_marks_changed(NULL);
         routing_marks_save();
      }
      gtk_widget_destroy(dialog);
   } else if (action == 9) {
      GtkWidget *dialog =
         gtk_dialog_new_with_buttons("Annotation Stroke Width", NULL, GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_OK, NULL);
      GtkWidget *spin = gtk_spin_button_new_with_range(.5, 30., .5);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), routing_marks->default_width);
      gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), spin);
      gtk_widget_show_all(dialog);
      if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
         rr_marks_checkpoint(routing_marks);
         routing_marks->default_width = gtk_spin_button_get_value(GTK_SPIN_BUTTON(spin));
         for (guint i = 0; i < routing_marks->items->len; i++) {
            RRMark *mark = g_ptr_array_index(routing_marks->items, i);
            if (mark->selected) {
               mark->width = routing_marks->default_width;
            }
         }
         routing_marks_changed(NULL);
         routing_marks_save();
      }
      gtk_widget_destroy(dialog);
   }
}
static GtkWidget *routing_add_menu_items(void) {
   GtkWidget *menu = gtk_menu_new();
   /* Frequently used routing choices should not require navigating
    * three nested menus to distinguish multi-input selection from A/B. */

   GtkWidget *audio = routing_add_category(menu, "Audio");
   routing_add_subitem(audio, "LV2 Effect…", "effect");
   GtkWidget *sources = routing_add_category(audio, "Sources");
   routing_add_subitem(sources, "PulseAudio / PipeWire Device…", "pulse-device");
   routing_add_subitem(sources, "Oscillator (I/Q)…", "oscillator");
   routing_add_subitem(sources, "CNG…", "utility:N");
   routing_add_subitem(sources, "Soundboard…", "soundboard");
   GtkWidget *boards = NULL;
   for (unsigned slot = 1; slot <= RR_SOUNDBOARD_MAX; slot++) {
      char key[96];
      g_snprintf(key, sizeof(key), "audio.soundboard.%u.enabled", slot);
      char *enabled = rrclient_database_setting_get(key);
      if (enabled && !g_ascii_strcasecmp(enabled, "true")) {
         if (!boards) {
            boards = routing_add_category(sources, "Existing Soundboards");
         }
         char *label = g_strdup_printf("Soundboard %u", slot);
         char *action = g_strdup_printf("soundboard:%u", slot);
         routing_add_subitem(boards, label, action);
         g_free(label);
         g_free(action);
      }
      g_free(enabled);
   }
   GtkWidget *processors = routing_add_category(audio, "Processors");
   routing_add_subitem(processors, "Noise Gate…", "utility:G");
   routing_add_subitem(processors, "Squelch + CNG…", "utility:S");
   routing_add_subitem(processors, "Speech Detector…", "utility:V");
   routing_add_subitem(processors, "Limiter / Clipper…", "utility:L");
   routing_add_subitem(processors, "Beep Buster (mono)…", "utility:F");
   GtkWidget *audio_routing = routing_add_category(menu, "Routing");
   routing_add_subitem(audio_routing, "Trunk pair", "trunk");
   routing_add_subitem(audio_routing, "Mono Mixer…", "utility:M");
   routing_add_subitem(audio_routing, "Stereo Mixer…", "utility:T");
   routing_add_subitem(audio_routing, "Stereo Listener (L/R)…", "utility:E");
   routing_add_subitem(audio_routing, "Multi-input Selector (64 → 1)…", "utility:P");
   routing_add_subitem(audio_routing, "Resampler…", "utility:R");
   routing_add_subitem(audio_routing, "Input Switch (A/B)…", "utility:W");
   routing_add_subitem(audio_routing, "Output Switch (A/B)…", "utility:D");
   routing_add_subitem(audio_routing, "Mixer…", "mixer");
   routing_add_subitem(audio_routing, "Virtual Rig…", "vrig");

   routing_add_subitem(menu, "Modem…", "modem");
   GtkWidget *controls = routing_add_category(menu, "Controls");
   for (unsigned i = 0; i < G_N_ELEMENTS(routing_control_kinds); i++) {
      char *action = g_strconcat("widget:", routing_control_kinds[i].id, NULL);
      routing_add_subitem(controls, routing_control_kinds[i].label, action);
      g_free(action);
   }
   routing_add_subitem(controls, "Numeric Value…", "numeric");
   routing_add_subitem(controls, "Voltmeter (0–10 V)", "voltmeter");
   /* Timer blocks are global control graph sources; keep the palette visible
    * at the Add root instead of burying them in generic widgets. */
   GtkWidget *timers = routing_add_category(menu, "Timers");
   GtkWidget *logic = routing_add_category(menu, "Logic");
   GtkWidget *gates = routing_add_category(logic, "Gates");
   GtkWidget *constant = routing_add_category(logic, "Constants");
   /* A single RustyUI catalog supplies every application's standard
    * control-block appearance, descriptions and stable action IDs. */
   for (size_t i = 0; i < rrui_patch_builtin_count(); i++) {
      const rrui_patch_block_spec_t *spec = rrui_patch_builtin_at(i);
      if (!spec) continue;
      GtkWidget *target = spec->group == RRUI_PATCH_BLOCK_TIMERS ? timers
                        : spec->group == RRUI_PATCH_BLOCK_GATES ? gates : constant;
      GtkWidget *item = routing_add_subitem(target, spec->label, spec->id);
      gtk_widget_set_tooltip_text(item, spec->description);
   }
   GtkWidget *views = routing_add_category(menu, "Radio widgets");
   routing_add_subitem(views, "VFO", "new-vfo");
   routing_add_subitem(views, "RF Waterfall", "new-rf");
   routing_add_subitem(views, "AF Waterfall (PCM input)", "new-af");
   GtkWidget *indicator = routing_add_category(menu, "Indicators");
   routing_add_subitem(indicator, "ON AIR", "onair");
   routing_add_subitem(indicator, "Text Indicator…", "text-indicator");
   routing_add_subitem(indicator, "PTT", "ptt");
   GtkWidget *misc = routing_add_category(menu, "Misc");
   routing_add_subitem(misc, "Note", "note");
   rr_gtk_graph_annotations_menu(menu, G_CALLBACK(routing_annotation_menu_action), NULL);
   return menu;
}
static void routing_select_all_blocks(void);
static gboolean routing_canvas_add_menu(GdkEventButton *event, double x, double y) {
   if (!event) {
      return FALSE;
   }
   routing_create_x = x;
   routing_create_y = y;
   GtkWidget *menu = gtk_menu_new();
   GtkWidget *add = gtk_menu_item_new_with_label("Add");
   gtk_menu_item_set_submenu(GTK_MENU_ITEM(add), routing_add_menu_items());
   gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
   routing_context_append_actions(menu, NULL);
   g_signal_connect(menu, "selection-done", G_CALLBACK(routing_canvas_add_menu_done), NULL);
   gtk_widget_show_all(menu);
   routing_create_at_cursor = TRUE;
   gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
   return TRUE;
}
static void routing_refresh_clicked(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   routing_force_refresh();
}
static void routing_refresh_menu(GtkMenuItem *item, gpointer unused) {
   (void)item;
   (void)unused;
   routing_force_refresh();
}
static void routing_toolbar_add_clicked(GtkButton *button, gpointer unused) {
   (void)unused;
   routing_create_at_cursor = FALSE;
   GtkWidget *menu = routing_add_menu_items();
   g_signal_connect(menu, "selection-done", G_CALLBACK(routing_canvas_add_menu_done), NULL);
   gtk_widget_show_all(menu);
   gtk_menu_popup_at_widget(GTK_MENU(menu), GTK_WIDGET(button), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}
/* One stable-ID drag transaction for every visible block family. */
typedef enum { GROUP_PCM, GROUP_SERIAL, GROUP_EFFECT, GROUP_CONTROL, GROUP_LOGIC, GROUP_ONAIR, GROUP_PTT } group_kind_t;
typedef struct {
   char *id;
   group_kind_t kind;
   double x, y, w, h, origin_x, origin_y;
   gboolean pushed;
} group_block_t;
static GPtrArray *group_blocks;
static rrui_patch_group_t *group_controller;
static double group_last_dx, group_last_dy;
static gboolean group_moved;
/* Movement and collision behavior now belong to the common RustyUI core. */
static guint group_obstacle_mode;
static double group_push_threshold = 28.;
static void group_block_free(gpointer data) {
   group_block_t *b = data;
   g_free(b->id);
   g_free(b);
}
static void group_add(GPtrArray *list, const char *id, group_kind_t kind, double x, double y, double w, double h) {
   group_block_t *b = g_new0(group_block_t, 1);
   b->id = g_strdup(id);
   b->kind = kind;
   b->x = x;
   b->y = y;
   b->origin_x = x;
   b->origin_y = y;
   b->w = w;
   b->h = h;
   g_ptr_array_add(list, b);
}
static void group_logic_add(const char *id, double x, double y, double w, double h, gpointer data) {
   group_add(data, id, GROUP_LOGIC, x, y, w, h);
}
static GPtrArray *group_collect(void) {
   GPtrArray *list = g_ptr_array_new_with_free_func(group_block_free);
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if ((!graph_missing_since[i] || routing_show_inactive_blocks) && routing_pcm_node_visible(n) && !(routing_modem_slot_id(n->id) && g_str_has_suffix(n->id, ".tx"))) {
            group_add(list, n->id, GROUP_PCM, routing_node_x(n), routing_node_y(n), RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H);
         }
      }
   }
   for (guint i = 0; i < routing_serial_count; i++) {
      const routing_serial_node_t *n = &routing_serial_nodes[i];
      if (!n->modem && routing_block_on_page(n->id)) {
         group_add(list, n->id, GROUP_SERIAL, n->x, n->y, ROUTING_SERIAL_W, ROUTING_SERIAL_H);
      }
   }
   if (routing_effects_visible && routing_effect_blocks) {
      for (guint i = 0; i < routing_effect_blocks->len; i++) {
         const routing_effect_block_t *b = g_ptr_array_index(routing_effect_blocks, i);
         if (!b->standalone && routing_block_on_page(b->id)) {
            routing_position_t *p = routing_position(b->id);
            if (p) {
               group_add(list, b->id, GROUP_EFFECT, p->x, p->y, routing_effect_width(b), routing_effect_height(b));
            }
         }
      }
   }
   if (routing_controls_visible && routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         const routing_compact_control_t *b = g_ptr_array_index(routing_compact_controls, i);
         if (!routing_compact_on_page(b)) {
            continue;
         }
         group_add(list, b->uuid, GROUP_CONTROL, b->x, b->y, ROUTING_CONTROL_WIDTH, ROUTING_CONTROL_HEIGHT);
      }
   }
   if (routing_logic_visible) {
      rr_logic_canvas_foreach_block(group_logic_add, list);
   }
   if (onair_visible && routing_block_on_page("ui.onair")) {
      group_add(list, "ui.onair", GROUP_ONAIR, onair_x, onair_y, ONAIR_W, ONAIR_H);
   }
   if (ptt_visible && routing_block_on_page("ui.ptt")) {
      group_add(list, "ui.ptt", GROUP_PTT, ptt_x, ptt_y, 150., 70.);
   }
   return list;
}
/* Includes PCM, serial, LV2, control widgets, logic blocks, notes,
 * PTT and ON AIR in one stable-ID selection. Drag any selected body to
 * translate the complete layout without touching routing connections. */
static void routing_select_all_blocks(void) {
   GPtrArray *blocks = group_collect();
   routing_graph_clear_selection();
   for (guint i = 0; i < blocks->len; i++) {
      const group_block_t *block = g_ptr_array_index(blocks, i);
      routing_graph_select(block->id, TRUE);
   }
   g_ptr_array_unref(blocks);
   routing_marks_ensure();
   if (routing_marks) {
      for (guint i = 0; i < routing_marks->items->len; i++) {
         RRMark *mark = g_ptr_array_index(routing_marks->items, i);
         mark->selected = TRUE;
      }
   }
   graph_canvas_update_size();
}
static gboolean routing_block_has_connection(const group_block_t *block) {
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (g_strcmp0(node->id, block->id)) continue;
         for (guint j = 0; j < graph_snapshot->link_count; j++) {
            const rr_ag_view_link_t *link = &graph_snapshot->links[j];
            if (link->src == i || link->dst == i) return TRUE;
         }
      }
   }
   for (guint i = 0; i < rr_logic_wire_count; i++)
      if (!strcmp(rr_logic_wires[i].to, block->id) ||
          !strcmp(rr_logic_wires[i].from, block->id)) return TRUE;
   return FALSE;
}
static gboolean routing_block_is_inactive(const group_block_t *block) {
   if (!graph_snapshot) return FALSE;
   for (guint i = 0; i < graph_snapshot->node_count; i++)
      if (!strcmp(graph_snapshot->nodes[i].id, block->id))
         return graph_missing_since[i] != 0 ||
                graph_snapshot->nodes[i].health == RR_AG_FAILED;
   return FALSE;
}
static void routing_select_filtered(unsigned mode) {
   GPtrArray *blocks = group_collect();
   /* A selection inversion operates on the previous set, so don't clear
    * it until the desired nodes are determined. */
   GHashTable *newset = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   for (guint i = 0; i < blocks->len; i++) {
      const group_block_t *block = g_ptr_array_index(blocks, i);
      gboolean selected = routing_graph_is_selected(block->id);
      rrui_patch_select_item_t item = {
         .visible = TRUE,
         .selected = selected,
         .connected = routing_block_has_connection(block),
         .inactive = routing_block_is_inactive(block)
      };
      gboolean include = rrui_patch_select_match((rrui_patch_select_mode_t)mode, item);
      if (include) g_hash_table_add(newset, g_strdup(block->id));
   }
   routing_graph_clear_selection();
   GHashTableIter iter;
   gpointer id;
   g_hash_table_iter_init(&iter, newset);
   while (g_hash_table_iter_next(&iter, &id, NULL))
      routing_graph_select(id, TRUE);
   g_hash_table_destroy(newset);
   g_ptr_array_unref(blocks);
   graph_canvas_update_size();
}
static group_block_t *group_hit(GPtrArray *list, double x, double y) {
   for (gint i = (gint)list->len - 1; i >= 0; i--) {
      group_block_t *b = g_ptr_array_index(list, i);
      if (x >= b->x && x <= b->x + b->w && y >= b->y && y <= b->y + b->h) {
         return b;
      }
   }
   return NULL;
}
/* While editing a Flow, clicks only modify its membership. They never
 * drag blocks, change routing, or trigger a control/pin gesture. */
static gboolean routing_flow_member_click(double x, double y) {
   if (!routing_flow_edit_id[0]) {
      return FALSE;
   }
   routing_flow_t *flow = routing_flow_find(routing_flow_edit_id);
   if (!flow) {
      routing_flow_stop_edit(NULL, NULL);
      return TRUE;
   }
   GPtrArray *blocks = group_collect();
   group_block_t *hit = group_hit(blocks, x, y);
   if (hit) {
      gboolean present = FALSE;
      for (guint i = 0; i < flow->members->len; i++) {
         if (strcmp(g_ptr_array_index(flow->members, i), hit->id)) {
            continue;
         }
         g_ptr_array_remove_index(flow->members, i);
         present = TRUE;
         break;
      }
      if (!present && flow->members->len < 256) {
         g_ptr_array_add(flow->members, g_strdup(hit->id));
      }
      routing_flows_save();
      if (graph_canvas) {
         gtk_widget_queue_draw(graph_canvas);
      }
   }
   g_ptr_array_unref(blocks);
   return TRUE; /* absorb empty-space left clicks during editing as well */
}
static gboolean group_begin(double x, double y, guint modifiers) {
   GPtrArray *list = group_collect();
   group_block_t *hit = group_hit(list, x, y);
   if (!hit) {
      g_ptr_array_unref(list);
      return FALSE;
   }
   if (modifiers & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
      routing_shared_selection_click(hit->id, modifiers);
      g_ptr_array_unref(list);
      graph_canvas_update_size();
      return TRUE;
   }
   /* A body drag must not steal an actual pin or gain gesture. */
   gboolean pin = FALSE;
   gint source = -1, channel = -1, serial = -1;
   guint serial_kind = 0;
   gboolean mixer = FALSE, port = FALSE, virt = FALSE;
   routing_effect_port_t effect_port;
   if (hit->kind == GROUP_PCM && graph_snapshot) {
      pin = graph_port_at(x, y, &source, &channel, &mixer) || graph_gain_at(x, y, &source, &channel, &port);
   } else if (hit->kind == GROUP_SERIAL) {
      pin = routing_serial_pin_hit(x, y, &serial, &serial_kind, &virt);
   } else if (hit->kind == GROUP_EFFECT) {
      pin = routing_effect_pin_at(x, y, &effect_port);
   } else if (hit->kind == GROUP_ONAIR) {
      pin = hypot(x - onair_x, y - onair_y - ONAIR_H / 2.) <= routing_pin_radius();
   } else if (hit->kind == GROUP_PTT) {
      pin = hypot(x - ptt_x - 150., y - ptt_y - 35.) <= routing_pin_radius();
   } else if (hit->kind == GROUP_LOGIC) {
      pin = rr_logic_canvas_pin_at(x, y);
   } else if (hit->kind == GROUP_CONTROL && routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *b = g_ptr_array_index(routing_compact_controls, i);
         if (!strcmp(b->uuid, hit->id)) {
            double tx, ty, px, py;
            gboolean bound = routing_compact_target(b, &tx, &ty);
            routing_compact_output_corner(b, bound ? tx : b->x + ROUTING_CONTROL_WIDTH + 40., bound ? ty : b->y + ROUTING_CONTROL_HEIGHT / 2., &px, &py);
            pin = hypot(x - px, y - py) <= 16.;
            break;
         }
      }
   }
   if (pin) {
      g_ptr_array_unref(list);
      return FALSE;
   }
   routing_shared_selection_click(hit->id, 0);
   rrui_patch_box_t *boxes = g_new0(rrui_patch_box_t, list->len);
   guint anchor = 0;
   for (guint i = 0; i < list->len; i++) {
      const group_block_t *b = g_ptr_array_index(list, i);
      boxes[i] = (rrui_patch_box_t){.x=b->x,.y=b->y,.w=b->w,.h=b->h,
                                    .selected=routing_graph_is_selected(b->id)};
      if (b == hit) anchor = i;
   }
   /* Freeze the occupied page extent before any block moves. Include
    * actual dimensions of non-PCM blocks, not just the standard faceplate. */
   double width = 0., height = 0.;
   routing_graph_bounds(&width, &height);
   for (guint i = 0; i < list->len; i++) {
      width = MAX(width, boxes[i].x + boxes[i].w);
      height = MAX(height, boxes[i].y + boxes[i].h);
   }
   const double zoom = MAX(.01, graph_scale);
   const double vw = gtk_widget_get_allocated_width(graph_canvas);
   const double vh = gtk_widget_get_allocated_height(graph_canvas);
   graph_drag_limit_x = rrui_patch_drag_max(width, vw - graph_offset_x, zoom, 0., 220.);
   graph_drag_limit_y = rrui_patch_drag_max(height, vh - graph_offset_y, zoom, 0., 220.);
   g_clear_pointer(&group_controller, rrui_patch_group_free);
   group_controller = rrui_patch_group_begin(boxes, list->len, anchor, x, y);
   g_free(boxes);
   if (!group_controller) {
      g_ptr_array_unref(list);
      return FALSE;
   }
   g_clear_pointer(&group_blocks, g_ptr_array_unref);
   group_blocks = list;
   group_dragging = TRUE;
   group_moved = FALSE;
   group_last_dx = group_last_dy = 0.;
   graph_canvas_update_size();
   return TRUE;
}
static void group_move_block(const group_block_t *b, double x, double y, gboolean save) {
   switch (b->kind) {
      case GROUP_PCM:
      case GROUP_EFFECT:
      case GROUP_SERIAL: {
         routing_position_t *p = routing_position(b->id);
         if (p) {
            p->x = x;
            p->y = y;
            p->pinned = TRUE;
            if (save) {
               routing_position_save(b->id, p);
            }
         }
         if (b->kind == GROUP_SERIAL) {
            for (guint i = 0; i < routing_serial_count; i++) {
               if (!strcmp(routing_serial_nodes[i].id, b->id)) {
                  routing_serial_nodes[i].x = x;
                  routing_serial_nodes[i].y = y;
                  break;
               }
            }
         }
         break;
      }
      case GROUP_LOGIC: {
         rr_logic_canvas_move_block(b->id, x, y);
         break;
      }
      case GROUP_CONTROL: {
         if (routing_compact_controls) {
            for (guint i = 0; i < routing_compact_controls->len; i++) {
               routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, i);
               if (!strcmp(control->uuid, b->id)) {
                  control->x = x;
                  control->y = y;
                  if (save) {
                     routing_compact_save(control);
                  }
                  break;
               }
            }
         }
         break;
      }
      case GROUP_ONAIR: {
         onair_x = x;
         onair_y = y;
         if (save) {
            onair_save();
         }
         break;
      }
      case GROUP_PTT: {
         ptt_x = x;
         ptt_y = y;
         if (save) {
            onair_save();
         }
         break;
      }
   }
}
/* All Routing movement uses the host-neutral RustyUI group controller.
 * Graph mutations and position persistence stay in the RustyRig adapter. */
static gboolean group_motion(double x, double y, guint modifiers) {
   if (!group_dragging || !group_controller || !group_blocks) return FALSE;
   rrui_patch_group_policy_t policy = {
      .grid = GRAPH_SNAP_STEP,
      .snap_origin = GRAPH_LAYOUT_MARGIN,
      .grid_y = routing_rackbay_view ? RRUI_GTK_RACK_UNIT_H : 0.,
      .snap_origin_y = RACKBAY_START_Y,
      .snap = routing_rackbay_view || graph_snap_enabled,
      .zoom = graph_scale,
      .limit_x = graph_drag_limit_x,
      .limit_y = graph_drag_limit_y,
      .max_step_px = 1000000. /* pointer-locked even when zoomed out */,
      .obstacles = (rrui_patch_obstacle_t)group_obstacle_mode,
      .push_threshold = group_push_threshold,
      .hybrid_delay_us = 500 * G_TIME_SPAN_MILLISECOND,
      .jump_over = (modifiers & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)) != 0,
      .jump_speed_px_s = 900.
   };
   if (!rrui_patch_group_motion(group_controller, x, y,
           (modifiers & GDK_SHIFT_MASK) != 0,
           g_get_monotonic_time(), &policy)) return TRUE;
   group_moved = rrui_patch_group_moved(group_controller);
   gboolean anchored = FALSE;
   for (guint i = 0; i < group_blocks->len; i++) {
      group_block_t *b = g_ptr_array_index(group_blocks, i);
      double nx = b->x, ny = b->y;
      bool changed = false;
      if (!rrui_patch_group_position(group_controller, i, &nx, &ny, &changed))
         continue;
      if (routing_graph_is_selected(b->id)) {
         group_move_block(b, nx, ny, FALSE);
         if (!anchored) {
            group_last_dx = nx - b->x;
            group_last_dy = ny - b->y;
            anchored = TRUE;
         }
      } else {
         if (nx != b->x || ny != b->y)
            group_move_block(b, nx, ny, FALSE);
         b->x = nx;
         b->y = ny;
         b->pushed = changed;
      }
   }
   graph_canvas_update_size();
   return TRUE;
}
static gboolean group_release(void) {
   if (!group_dragging) {
      return FALSE;
   }
   gboolean logic = FALSE;
   if (group_moved) {
      for (guint i = 0; i < group_blocks->len; i++) {
         group_block_t *b = g_ptr_array_index(group_blocks, i);
         if (routing_graph_is_selected(b->id)) {
            group_move_block(b, b->x + group_last_dx, b->y + group_last_dy, TRUE);
            logic |= b->kind == GROUP_LOGIC;
         } else if (b->pushed) {
            group_move_block(b, b->x, b->y, TRUE);
            logic |= b->kind == GROUP_LOGIC;
         }
      }
      if (logic) {
         rr_logic_canvas_save_positions();
      }
   }
   group_dragging = group_moved = FALSE;
   g_clear_pointer(&group_blocks, g_ptr_array_unref);
   g_clear_pointer(&group_controller, rrui_patch_group_free);
   graph_canvas_update_size();
   return TRUE;
}

/* Rackbay knobs are an alternate presentation of the existing gain
 * endpoints. No script-supplied name may authorize an arbitrary write. */
static gint rack_drag_node = -1;
static guint rack_drag_channel;
static gboolean rack_drag_input;
static double rack_drag_start_y, rack_drag_start_value, rack_drag_min, rack_drag_max;
static gboolean routing_rackbay_gain_hit(double x, double y, guint *node, guint *channel, gboolean *input, double *minimum, double *maximum) {
   if (!routing_rackbay_view || !graph_snapshot || !routing_rackbay_templates) {
      return FALSE;
   }
   for (gint i = (gint)graph_snapshot->node_count - 1; i >= 0; i--) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      if (graph_missing_since[i] || !routing_pcm_node_visible(n) || !routing_gain_supported(n)) {
         continue;
      }
      routing_rackbay_template_t *chosen = NULL;
      for (guint j = 0; j < routing_rackbay_templates->len; j++) {
         routing_rackbay_template_t *t = g_ptr_array_index(routing_rackbay_templates, j);
         if (g_str_has_prefix(n->id, t->selector) && (!chosen || strlen(t->selector) > strlen(chosen->selector))) {
            chosen = t;
         }
      }
      if (!chosen) {
         continue;
      }
      for (guint k = 0; k < MIN(chosen->control_count, 8u); k++) {
         const rr_gtk_rack_control_t *c = &chosen->controls[k];
         if (c->kind != RR_GTK_RACK_KNOB && c->kind != RR_GTK_RACK_SLIDER) {
            continue;
         }
         double px = routing_node_x(n) + 27. + (k % 4) * 35.;
         double py = routing_node_y(n) + 61. + (k / 4) * 29.;
         if (hypot(x - px, y - py) > 11.) {
            continue;
         }
         gboolean is_input = g_str_has_prefix(c->property, "input_gain_");
         gboolean is_port = g_str_has_prefix(c->property, "port_gain_");
         if (!is_input && !is_port) {
            continue;
         }
         if (strcmp(c->property + (is_input ? 11 : 10), "l") && strcmp(c->property + (is_input ? 11 : 10), "r")) {
            continue;
         }
         if (is_input != routing_gain_input(n) && !(is_port && (n->type == RR_AG_MIXER || n->type == RR_AG_SINK))) {
            continue;
         }
         if (node) {
            *node = (guint)i;
         }
         if (channel) {
            *channel = g_str_has_suffix(c->property, "_r") ? 1 : 0;
         }
         if (input) {
            *input = is_input;
         }
         if (minimum) {
            *minimum = MAX(GRAPH_GAIN_MIN, c->minimum);
         }
         if (maximum) {
            *maximum = MIN(GRAPH_GAIN_MAX, c->maximum);
         }
         return TRUE;
      }
   }
   return FALSE;
}
static void routing_rackbay_gain_set(guint node, guint channel, gboolean input, double value) {
   if (!graph_snapshot || node >= graph_snapshot->node_count || channel > 1) {
      return;
   }
   rr_ag_view_node_t *n = &graph_snapshot->nodes[node];
   float *current = input ? &n->input_gain_db[channel] : &n->port_gain_db[channel];
   value = CLAMP(value, GRAPH_GAIN_MIN, GRAPH_GAIN_MAX);
   if (fabs(*current - value) < .001) {
      return;
   }
   *current = (float)value;
   if (input) {
      audio_request_rx_input_gain(n->id, channel, value);
   } else {
      audio_request_port_gain(n->id, channel, value);
   }
   graph_canvas_update_size();
}
static gboolean routing_rackbay_gain_press(double x, double y, GdkEventButton *event) {
   if (event->button != GDK_BUTTON_PRIMARY || (event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) {
      return FALSE;
   }
   guint node = 0, channel = 0;
   gboolean input = FALSE;
   double minimum = 0., maximum = 0.;
   if (!routing_rackbay_gain_hit(x, y, &node, &channel, &input, &minimum, &maximum) || maximum <= minimum) {
      return FALSE;
   }
   if (event->type == GDK_2BUTTON_PRESS) {
      routing_rackbay_gain_set(node, channel, input, CLAMP(0., minimum, maximum));
      rack_drag_node = -1;
      return TRUE;
   }
   if (event->type != GDK_BUTTON_PRESS) {
      return TRUE;
   }
   rack_drag_node = (gint)node;
   rack_drag_channel = channel;
   rack_drag_input = input;
   rack_drag_start_y = y;
   rack_drag_start_value = input ? graph_snapshot->nodes[node].input_gain_db[channel] : graph_snapshot->nodes[node].port_gain_db[channel];
   rack_drag_min = minimum;
   rack_drag_max = maximum;
   return TRUE;
}
static gboolean routing_graph_motion(GtkWidget *widget, GdkEventMotion *event, gpointer unused);
#include "gtk.routing-autopan.inc"

/* A blank-canvas double click is a convenient alternative to right click.
 * Keep block, trunk, ON AIR and wire double-click gestures authoritative. */
static gboolean routing_blank_double_menu(GdkEventButton *event,double x,double y) {
   if (event->type != GDK_2BUTTON_PRESS || event->button != GDK_BUTTON_PRIMARY ||
       (event->state & (GDK_SHIFT_MASK|GDK_CONTROL_MASK|GDK_MOD1_MASK)))
      return FALSE;
   char trunk[64];
   if (routing_trunk_hit(x,y,trunk) || onair_hit(x,y)) return TRUE;
   if (routing_logic_visible &&
       (rr_logic_canvas_hit_block(x,y) || rr_logic_canvas_pin_at(x,y)))
      return TRUE;
   for (guint i=0;i<routing_serial_count;i++) {
      const routing_serial_node_t *n=&routing_serial_nodes[i];
      if (!routing_block_on_page(n->id)) continue;
      if (x>=n->x && x<=n->x+ROUTING_SERIAL_W &&
          y>=n->y && y<=n->y+ROUTING_SERIAL_H) return TRUE;
   }
   guint link=0;
   gint channel=-1;
   if (graph_snapshot && graph_link_at(x,y,&link,&channel)) return TRUE;
   return routing_canvas_add_menu(event,x,y);
}
static gboolean routing_graph_clicked(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;

   if (routing_flow_edit_id[0] && event->button == GDK_BUTTON_PRIMARY) {
      if (event->type == GDK_BUTTON_PRESS) {
         double x, y;
         if (graph_pointer(event->x, event->y, &x, &y)) {
            routing_flow_member_click(x, y);
         }
      }
      return TRUE; /* disable ordinary dragging/controls until Stop editing */
   }
   if (routing_marks_press_event(event)) {
      gtk_widget_grab_focus(widget);

      return TRUE;
   }

   if (event->type == GDK_BUTTON_PRESS) {
      graph_touch_pointer = routing_is_touch_event((GdkEvent *)event);
      graph_touch_long_pressed = FALSE;
   }

   if (event->type == GDK_BUTTON_PRESS && event->button == GDK_BUTTON_SECONDARY) {
      double gx, gy;
      if (!graph_pointer(event->x, event->y, &gx, &gy)) {
         return FALSE;
      }
      if (routing_trunk_context(event, gx, gy) || routing_annotation_context(event, gx, gy) ||
          (routing_logic_visible && rr_logic_canvas_press(gx, gy, event)) || onair_context_menu(event, gx, gy) || routing_serial_context_menu(event, gx, gy) ||
          routing_lv2_context_menu(event, gx, gy) || routing_modem_context_menu(event, gx, gy) || routing_compact_graph_menu(event, gx, gy) ||
          routing_common_block_menu(event, gx, gy) || routing_wire_context_menu(event, gx, gy) || routing_serial_wire_menu(event, gx, gy) ||
          routing_flow_context(event, gx, gy)) {
         return TRUE;
      }
      return routing_canvas_add_menu(event, gx, gy);
   }

   if (event->type == GDK_BUTTON_PRESS && (event->button == GDK_BUTTON_MIDDLE || (event->button == GDK_BUTTON_PRIMARY && (event->state & GDK_MOD1_MASK)))) {
      routing_shared_pan_begin(event);

      return TRUE;
   }

   if ((event->type != GDK_BUTTON_PRESS && event->type != GDK_2BUTTON_PRESS) || event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   double gx, gy;

   if (!graph_pointer(event->x, event->y, &gx, &gy)) {
      return FALSE;
   }

   if (event->type == GDK_2BUTTON_PRESS) {
      char trunk_id[64], pin_id[16], port_trunk[64];
      /* Double-click the BODY to edit; port clicks keep their wiring
       * semantics and must never accidentally open a properties dialog. */
      if (routing_trunk_hit(gx, gy, trunk_id) &&
          !routing_trunk_pin_hit(gx, gy, port_trunk, pin_id))
         return routing_trunk_properties(trunk_id);
   }
   if (event->type == GDK_BUTTON_PRESS) {
      if (routing_trunk_pin_hit(gx, gy, routing_trunk_wire_drag, routing_trunk_pin_drag)) {
         routing_trunk_wire_x = gx;
         routing_trunk_wire_y = gy;
         graph_drag_source = graph_drag_channel = -1;
         return TRUE;
      }
      char trunk_id[64];
      if (routing_trunk_hit(gx, gy, trunk_id)) {
         const rrs_patch_node_t *node = rrs_patch_node_find(routing_trunk_graph, trunk_id);
         if (node) {
            routing_shared_selection_click(trunk_id, event->state);
            g_strlcpy(routing_trunk_selected, trunk_id, sizeof(routing_trunk_selected));
            g_strlcpy(routing_trunk_drag, trunk_id, sizeof(routing_trunk_drag));
            routing_trunk_drag_dx = gx - node->x;
            routing_trunk_drag_dy = gy - node->y;
            if (graph_canvas) {
               gtk_widget_queue_draw(graph_canvas);
            }
            return TRUE;
         }
      }
   }
   if (event->type == GDK_2BUTTON_PRESS && graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
         if (!routing_pcm_node_visible(node)) {
            continue;
         }
         if (g_str_has_prefix(node->id, "proc.utility.")) {
            double x = routing_node_x(node), y = routing_node_y(node);
            if (gx >= x + 14 && gx < x + RR_GTK_GRAPH_NODE_W - 14 && gy >= y + 14 && gy < y + RR_GTK_GRAPH_NODE_H - 14) {
               unsigned slot = 0;
               char tail = 0;
               rr_audio_utility_info_t info;
               if (sscanf(node->id, "proc.utility.%u%c", &slot, &tail) == 1 && rr_audio_utility_get(slot, &info)) {
                  if (info.kind == 'E') {
                     routing_listener_dialog(slot);
                  } else if (info.kind == 'P') {
                     routing_selector_dialog(slot);
                  } else {
                     routing_utility_dialog(info.kind, slot);
                  }
                  return TRUE;
               }
            }
         }
         if (!g_str_has_prefix(node->id, "soundboard.")) {
            continue;
         }
         double x = routing_node_x(node), y = routing_node_y(node);
         if (gx >= x + 14 && gx < x + RR_GTK_GRAPH_NODE_W - 14 && gy >= y + 14 && gy < y + RR_GTK_GRAPH_NODE_H - 14) {
            unsigned slot = (unsigned)g_ascii_strtoull(node->id + 11, NULL, 10);
            routing_soundboard_panel(slot, FALSE);
            return TRUE;
         }
      }
   }
   if (routing_logic_visible && event->type == GDK_2BUTTON_PRESS && rr_logic_canvas_disconnect_at(gx, gy, event)) {
      graph_canvas_update_size();
      return TRUE;
   }
   if (event->type == GDK_2BUTTON_PRESS) {
      guint serial_slot = 0;

      if (routing_serial_link_at(gx, gy, &serial_slot)) {
         routing_serial_unbind(serial_slot);

         return TRUE;
      }
   }

   if (event->type == GDK_2BUTTON_PRESS && onair_connected &&
       (onair_wire_hit(gx, gy) || hypot(gx - onair_x, gy - onair_y - ONAIR_H / 2.) <= routing_pin_radius() * 2.)) {
      onair_disconnect();

      return TRUE;
   }

   if (event->button == GDK_BUTTON_PRIMARY && (event->type == GDK_BUTTON_PRESS || event->type == GDK_2BUTTON_PRESS)) {
      gint slot = soundboard_trigger_hit(gx, gy);
      if (slot > 0) {
         if (event->type == GDK_2BUTTON_PRESS) {
            soundboard_trigger_store((unsigned)slot, "");
         } else {
            soundboard_trigger_drag = slot;
            soundboard_trigger_x = gx;
            soundboard_trigger_y = gy;
         }
         return TRUE;
      }
   }

   /* Corner grips resize notes rather than starting a generic group
    * move. This must precede group_begin(), which otherwise owns the
    * entire logic-block rectangle. */
   if (event->type == GDK_BUTTON_PRESS && routing_logic_visible && rr_logic_canvas_note_grip_at(gx, gy) && rr_logic_canvas_press(gx, gy, event)) {
      return TRUE;
   }
   if (event->type == GDK_BUTTON_PRESS && group_begin(gx, gy, event->state)) {
      return TRUE;
   }

   if (event->type == GDK_BUTTON_PRESS && (onair_visible || ptt_visible)) {
      /* Drag from the hollow ON AIR input to a red PTT source, or from either local/modem PTT output into that input. */
      if (onair_visible && hypot(gx - onair_x, gy - onair_y - ONAIR_H / 2.) <= routing_pin_radius()) {
         onair_drag = 3;
         onair_drag_reverse = TRUE;
         onair_drag_dx = gx;
         onair_drag_dy = gy;

         return TRUE;
      }

      if (ptt_visible && hypot(gx - ptt_x - 150., gy - ptt_y - 35.) <= routing_pin_radius()) {
         onair_drag = 3;
         onair_drag_reverse = FALSE;
         g_strlcpy(onair_drag_source, RRCLIENT_ROUTING_PTT_LOCAL, sizeof(onair_drag_source));
         onair_drag_dx = gx;
         onair_drag_dy = gy;

         return TRUE;
      }
      gint which = onair_hit(gx, gy);

      if (which) {
         onair_drag = which;
         onair_drag_dx = gx - (which == 1 ? onair_x : ptt_x);
         onair_drag_dy = gy - (which == 1 ? onair_y : ptt_y);

         return TRUE;
      }
   }

   if (event->type == GDK_BUTTON_PRESS) {
      gint serial_index = -1;
      guint serial_kind = 0;
      gboolean serial_virtual = FALSE;

      if (routing_serial_pin_hit(gx, gy, &serial_index, &serial_kind, &serial_virtual)) {
         routing_serial_drag = serial_index;
         routing_serial_kind = serial_kind;
         routing_serial_end_x = gx;
         routing_serial_end_y = gy;
         routing_serial_moved = FALSE;

         return TRUE;
      }

      for (gint i = (gint)routing_serial_count - 1; i >= 0; i--) {
         const routing_serial_node_t *n = &routing_serial_nodes[i];

         if (n->modem || gx < n->x || gx > n->x + ROUTING_SERIAL_W || gy < n->y || gy > n->y + ROUTING_SERIAL_H) {
            continue;
         }
         routing_serial_move = i;
         routing_serial_dx = gx - n->x;
         routing_serial_dy = gy - n->y;
         routing_serial_moved = FALSE;

         return TRUE;
      }
   }

   if (routing_compact_hit(gx, gy, event->type == GDK_2BUTTON_PRESS)) {
      return TRUE;
   }
   /* The logic canvas owns its own typed ports and block movement. */
   if (routing_logic_visible && rr_logic_canvas_press(gx, gy, event)) {
      return TRUE;
   }

   /* Compact controls have their own persistent graph state; a missing live audio snapshot must not prevent moving or editing them. */
   if (!graph_snapshot) {
      return routing_blank_double_menu(event,gx,gy);
   }

   /* Modifier clicks select a whole block, even over a slider or port:
    * they must not adjust gain or initiate a patch-cord drag. */
   if (event->type == GDK_BUTTON_PRESS && (event->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) {
      for (gint i = (gint)graph_snapshot->node_count - 1; i >= 0; i--) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];

         if (graph_missing_since[i] || !routing_pcm_node_visible(node)) {
            continue;
         }
         const double nx = routing_node_x(node), ny = routing_node_y(node);

         if (gx < nx || gx > nx + RR_GTK_GRAPH_NODE_W || gy < ny || gy > ny + RR_GTK_GRAPH_NODE_H) {
            continue;
         }
         routing_shared_selection_click(node->id, event->state);
         graph_canvas_update_size();

         return TRUE;
      }
   }

   if (routing_rackbay_gain_press(gx, gy, event)) {
      return TRUE;
   }

   if (routing_effect_press(gx, gy, event->type == GDK_2BUTTON_PRESS)) {
      return TRUE;
   }
   gint source = -1, channel = -1;
   gboolean mixer = FALSE;
   gboolean port_gain = FALSE;

   if (graph_gain_at(gx, gy, &source, &channel, &port_gain)) {
      if (event->type == GDK_2BUTTON_PRESS) {
         gain_drag_source = gain_drag_channel = -1;
         gain_drag_port = FALSE;
         graph_gain_reset(source, channel, port_gain);

         return TRUE;
      }
      gain_drag_port = port_gain;
      gain_drag_source = source;
      gain_drag_channel = channel;
      graph_gain_drag(gx);

      return TRUE;
   }

   /* Double-click a port or its wire to disconnect. Resolve actual port targets before block-body navigation so connecting remains drag-only. */
   if (event->type == GDK_2BUTTON_PRESS) {
      gint hit_source = -1, hit_channel = -1;
      gboolean hit_mixer = FALSE;

      if (graph_port_at(gx, gy, &hit_source, &hit_channel, &hit_mixer)) {
         graph_drag_source = graph_drag_channel = -1;
         graph_drag_mixer = graph_drag_moved = FALSE;
         if (routing_audio_pin_disconnect(hit_source, hit_channel, hit_mixer, event)) {
            return TRUE;
         }

         /* A pin with no matching graph edge is already disconnected.
          * In particular, never reset the mic or TX mixer merely because
          * an empty pin was double-clicked. Those operations must identify
          * a live edge through routing_audio_pin_disconnect() above. */
         if (hit_source < 0) {
            const rr_ag_view_node_t *n = &graph_snapshot->nodes[-hit_source - 1];
            if (!strcmp(n->id, "tx.mix")) {
               return TRUE;
            }
         }

         if (hit_source >= 0) {
            const rr_ag_view_node_t *n = &graph_snapshot->nodes[hit_source];
            if (!strcmp(n->id, "src.client.dsp0")) {
               return TRUE;
            }

            if (n->type == RR_AG_SOURCE && !n->read_only && !g_str_has_prefix(n->id, "modem") && !g_str_has_prefix(n->id, "proc.lv2.")) {
               graph_set_channel((guint)hit_source, hit_channel, FALSE);

               return TRUE;
            }
            unsigned slot = 0;

            if (sscanf(n->id, "modem%u.tx", &slot) == 1 && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX) {
               rr_local_modem_request_t req = {.action = hit_channel ? RR_LOCAL_MODEM_PTT_ROUTE : RR_LOCAL_MODEM_TX_ROUTE, .slot = slot};
               rr_local_modem_request(&req);
               routing_queue();

               return TRUE;
            }
         }
      }
      guint link_index = 0;
      gint linked_channel = -1;

      if (graph_link_at(gx, gy, &link_index, &linked_channel) && routing_disconnect_link(link_index, linked_channel)) {
         return TRUE;
      }
   }

   /* Route/pipeline cross-navigation is read-only; trim double-click keeps its reset-to-unity behavior above. */
   if (event->type == GDK_2BUTTON_PRESS) {
      graph_node_drag = -1;

      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

         if (graph_missing_since[i] || !pipeline_for_node(n->id)) {
            continue;
         }
         double x = routing_node_x(n), y = routing_node_y(n);

         if (gx >= x && gx <= x + RR_GTK_GRAPH_NODE_W && gy >= y && gy <= y + RR_GTK_GRAPH_NODE_H) {
            /* Reuse right-click Properties for double-click on the face. */
            GtkWidget *item = gtk_menu_item_new();
            g_object_set_data_full(G_OBJECT(item), "routing-property-id", g_strdup(n->id), g_free);
            routing_context_properties(GTK_MENU_ITEM(item), NULL);
            gtk_widget_destroy(item);
            return TRUE;
         }
      }

      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
         if (graph_missing_since[i] || !routing_pcm_node_visible(n)) continue;
         double x = routing_node_x(n), y = routing_node_y(n);
         if (gx < x || gx > x + RR_GTK_GRAPH_NODE_W || gy < y || gy > y + RR_GTK_GRAPH_NODE_H) continue;
         GtkWidget *item = gtk_menu_item_new();
         g_object_set_data_full(G_OBJECT(item), "routing-property-id", g_strdup(n->id), g_free);
         routing_context_properties(GTK_MENU_ITEM(item), NULL);
         gtk_widget_destroy(item);
         return TRUE;
      }
      return routing_blank_double_menu(event,gx,gy);
   }

   if (graph_port_at(gx, gy, &source, &channel, &mixer)) {
      graph_drag_source = source;
      graph_drag_channel = channel;
      graph_drag_mixer = mixer;
      graph_drag_start_x = graph_drag_x = gx;
      graph_drag_start_y = graph_drag_y = gy;
      graph_drag_moved = FALSE;

      return TRUE;
   }

   /* Node movement wins over links crossing a block's body. Port and trim gestures still take precedence; link clicks only occur outside blocks to avoid
    * unexpectedly disconnecting audio. */
   for (gint i = (gint)graph_snapshot->node_count - 1; i >= 0; i--) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
      double nx = routing_node_x(n), ny = routing_node_y(n);

      if (gx >= nx && gx <= nx + RR_GTK_GRAPH_NODE_W && gy >= ny && gy <= ny + RR_GTK_GRAPH_NODE_H) {
         if (event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
            routing_shared_selection_click(n->id, event->state);
            graph_canvas_update_size();

            return TRUE;
         }

         /* An unmodified click on one selected block keeps the entire existing selection; an outside block becomes a new selection. */
         routing_shared_selection_click(n->id, 0);
         graph_node_drag = i;
         graph_node_drag_x = gx - nx;
         graph_node_drag_y = gy - ny;
         graph_node_press_x = gx;
         graph_node_press_y = gy;
         graph_node_moved = FALSE;
         routing_graph_begin_group();
         graph_canvas_update_size();

         return TRUE;
      }
   }

   /* Shift + empty-space drag selects completely enclosed widgets. Ctrl+Shift adds to the previous selection; plain drags still pan. */
   if (event->type == GDK_BUTTON_PRESS && (event->state & GDK_SHIFT_MASK)) {
      return routing_marquee_begin(gx, gy, event->state);
   }

   if (!(event->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))) {
      routing_graph_clear_selection();
      graph_canvas_update_size();
   }
   guint linked_index = 0;
   gint linked_channel = -1;

   if (graph_link_at(gx, gy, &linked_index, &linked_channel)) {
      return TRUE; /* Single clicks cannot remove a wire. */
   }
   /* Empty-space left drag pans like qpwgraph; occupied controls retain their own gesture precedence above. */
   routing_shared_pan_begin(event);

   return TRUE;
}

static gboolean routing_graph_motion(GtkWidget *widget, GdkEventMotion *event, gpointer unused) {
   (void)widget;
   (void)unused;
   routing_autopan_pointer(event->x, event->y, event->state);

   if (routing_trunk_wire_drag[0]) {
      graph_pointer(event->x, event->y, &routing_trunk_wire_x, &routing_trunk_wire_y);
      if (graph_canvas) {
         gtk_widget_queue_draw(graph_canvas);
      }
      return TRUE;
   }
   if (routing_trunk_drag[0]) {
      double x, y;
      const double sx = CLAMP(event->x, 0., MAX(1, gtk_widget_get_allocated_width(graph_canvas)));
      const double sy = CLAMP(event->y, 0., MAX(1, gtk_widget_get_allocated_height(graph_canvas)));
      if (graph_pointer(sx, sy, &x, &y) && routing_trunk_graph) {
         (void)rrs_patch_node_move(routing_trunk_graph, routing_trunk_drag, MAX(0., x - routing_trunk_drag_dx), MAX(0., y - routing_trunk_drag_dy));
         if (graph_canvas) {
            gtk_widget_queue_draw(graph_canvas);
         }
      }
      return TRUE;
   }
   if (soundboard_trigger_drag > 0) {
      graph_pointer(event->x, event->y, &soundboard_trigger_x, &soundboard_trigger_y);
      graph_canvas_update_size();
      return TRUE;
   }
   if (graph_marquee_active) {
      graph_marquee_x1 = (event->x - graph_offset_x) / MAX(.01, graph_scale);
      graph_marquee_y1 = (event->y - graph_offset_y) / MAX(.01, graph_scale);
      routing_marquee_update();

      return TRUE;
   }

   if (group_dragging) {
      double x, y;
      /* A GTK grab keeps delivering pointer motion outside the canvas.
       * Stop at its edge rather than sending a block after the pointer. */
      const double sx = CLAMP(event->x, 0., MAX(1, gtk_widget_get_allocated_width(graph_canvas)));
      const double sy = CLAMP(event->y, 0., MAX(1, gtk_widget_get_allocated_height(graph_canvas)));
      if (graph_pointer(sx, sy, &x, &y)) {
         group_motion(x, y, event->state);
      }
      return TRUE;
   }

   if (routing_marks_motion_event(event)) {
      return TRUE;
   }

   if (onair_drag) {
      double gx, gy;

      if (graph_pointer(event->x, event->y, &gx, &gy)) {
         if (onair_drag == 1) {
            onair_x = MAX(0., gx - onair_drag_dx);
            onair_y = MAX(0., gy - onair_drag_dy);
         } else if (onair_drag == 2) {
            ptt_x = MAX(0., gx - onair_drag_dx);
            ptt_y = MAX(0., gy - onair_drag_dy);
         } else {
            onair_drag_dx = gx;
            onair_drag_dy = gy;
         }
      }
      graph_canvas_update_size();

      return TRUE;
   }

   {
      double gx, gy;
      if (routing_logic_visible && graph_pointer(event->x, event->y, &gx, &gy) && rr_logic_canvas_motion(gx, gy, event->state)) {
         graph_canvas_update_size();
         return TRUE;
      }
   }
   if (routing_serial_drag >= 0 || routing_serial_move >= 0) {
      double gx, gy;

      if (!graph_pointer(event->x, event->y, &gx, &gy)) {
         return TRUE;
      }

      if (routing_serial_drag >= 0) {
         routing_serial_moved |= hypot(gx - routing_serial_end_x, gy - routing_serial_end_y) > 4.;
         routing_serial_end_x = gx;
         routing_serial_end_y = gy;
      } else if ((guint)routing_serial_move < routing_serial_count) {
         routing_serial_node_t *n = &routing_serial_nodes[routing_serial_move];
         n->x = MAX(0., gx - routing_serial_dx);
         n->y = MAX(0., gy - routing_serial_dy);
         routing_serial_moved = TRUE;
      }
      graph_canvas_update_size();

      return TRUE;
   }

   if (graph_pan_dragging) {
      double dx = 0., dy = 0.;
      if (rrui_patch_pointer_move(&routing_patch_drag, &routing_patch_view, event->x, event->y, &dx, &dy)) {
         graph_pan_x = -routing_patch_view.x;
         graph_pan_y = -routing_patch_view.y;
      }
      graph_canvas_update_size();

      return TRUE;
   }

   if (graph_drag_channel < 0 && gain_drag_source < 0 && graph_node_drag < 0 && !routing_controls_visible) {
      return FALSE;
   }
   double gx, gy;

   if (!graph_pointer(event->x, event->y, &gx, &gy)) {
      return FALSE;
   }

   if (rack_drag_node >= 0) {
      double value = CLAMP(rack_drag_start_value + (rack_drag_start_y - gy) * (rack_drag_max - rack_drag_min) / 144., rack_drag_min, rack_drag_max);
      routing_rackbay_gain_set((guint)rack_drag_node, rack_drag_channel, rack_drag_input, value);
      return TRUE;
   }

   if (routing_compact_drag_motion(gx, gy)) {
      return TRUE;
   }

   if (routing_effect_motion(gx, gy)) {
      return TRUE;
   }

   if (gain_drag_source >= 0) {
      graph_gain_drag(gx);

      return TRUE;
   }

   if (graph_drag_channel < 0 && graph_node_drag < 0) {
      return FALSE;
   }

   if (graph_node_drag >= 0 && (guint)graph_node_drag < graph_snapshot->node_count) {
      /* Auto-pan is advanced by the same timed pointer controller that
       * handles group drags; no second pan or modifier reset here. */
      const double sx = CLAMP(event->x, 0., MAX(1, gtk_widget_get_allocated_width(graph_canvas)));
      const double sy = CLAMP(event->y, 0., MAX(1, gtk_widget_get_allocated_height(graph_canvas)));
      (void)graph_pointer(sx, sy, &gx, &gy);
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[graph_node_drag];
      routing_position_t *pos = routing_position(n->id);

      if (hypot(gx - graph_node_press_x, gy - graph_node_press_y) > 3.) {
         graph_node_moved = TRUE;
      }

      if (pos && graph_node_moved) {
         double x = gx - graph_node_drag_x;
         double y = gy - graph_node_drag_y;

         if (routing_rackbay_view) {
            /* Rack mounting alignment always uses whole vertical units,
             * independent of the ordinary Patchbay snap preference. */
            y = MAX(RACKBAY_START_Y, rrui_gtk_rack_snap_y(y, RACKBAY_START_Y));
            if (graph_snap_enabled && !(event->state & GDK_SHIFT_MASK))
               x = routing_snap_coordinate(x);
         } else if (graph_snap_enabled && !(event->state & GDK_SHIFT_MASK)) {
            x = routing_snap_coordinate(x);
            y = routing_snap_coordinate(y);
         }
         /* Clamp one shared displacement, preserving group geometry. */
         double dx = x - graph_drag_start_node_x;
         double dy = y - graph_drag_start_node_y;
         double min_dx = -G_MAXDOUBLE, min_dy = -G_MAXDOUBLE;
         double max_dx = G_MAXDOUBLE, max_dy = G_MAXDOUBLE;

         for (guint i = 0; i < graph_snapshot->node_count && i < G_N_ELEMENTS(graph_group_member); i++) {
            if (!graph_group_member[i]) {
               continue;
            }
            min_dx = MAX(min_dx, -graph_group_origin_x[i]);
            min_dy = MAX(min_dy, -graph_group_origin_y[i]);
            max_dx = MIN(max_dx, graph_drag_limit_x - graph_group_origin_x[i]);
            max_dy = MIN(max_dy, graph_drag_limit_y - graph_group_origin_y[i]);
         }

         dx = CLAMP(dx, min_dx, max_dx);
         dy = CLAMP(dy, min_dy, max_dy);
         /* Reject a whole group displacement if any member would cover
          * an unselected block. Never distort the selected group. */
         for (guint i = 0; i < graph_snapshot->node_count; i++) {
            if (!graph_group_member[i]) {
               continue;
            }
            for (guint j = 0; j < graph_snapshot->node_count; j++) {
               if (graph_group_member[j]) {
                  continue;
               }
               const rr_ag_view_node_t *other = &graph_snapshot->nodes[j];
               if (routing_position(graph_snapshot->nodes[i].id) == routing_position(other->id)) {
                  continue;
               }
               if (routing_rect_overlap(graph_group_origin_x[i] + dx, graph_group_origin_y[i] + dy, RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H,
                                        routing_node_x(other), routing_node_y(other), RR_GTK_GRAPH_NODE_W, RR_GTK_GRAPH_NODE_H)) {
                  return TRUE;
               }
            }
         }

         for (guint i = 0; i < graph_snapshot->node_count && i < G_N_ELEMENTS(graph_group_member); i++) {
            if (!graph_group_member[i]) {
               continue;
            }
            routing_position_t *member = routing_position(graph_snapshot->nodes[i].id);

            if (!member) {
               continue;
            }
            member->x = graph_group_origin_x[i] + dx;
            member->y = graph_group_origin_y[i] + dy;
         }

         graph_canvas_update_size();
      }

      return TRUE;
   }
   graph_drag_moved |= hypot(gx - graph_drag_start_x, gy - graph_drag_start_y) > 4;
   graph_drag_x = gx;
   graph_drag_y = gy;
   graph_canvas_update_size();

   return TRUE;
}

/* A real typed-cable resolver, shared by an ordinary drag and the
 * completed A/B trunk. Caller has already selected a permitted target. */
static void routing_graph_commit_connected_target(gint source_index) {
   if (routing_offline_target >= 0) {
      guint dst = (guint)routing_offline_target;
      routing_offline_target = -1;
      if (source_index < 0 || (guint)source_index >= graph_snapshot->node_count ||
          dst >= graph_snapshot->node_count || graph_snapshot->link_count >= RR_AUDIO_GRAPH_MAX_LINKS) {
         return;
      }
      guint src_bit = 1u << !!routing_offline_src_pin;
      guint dst_bit = 1u << !!routing_offline_dst_pin;
      for (guint i = 0; i < graph_snapshot->link_count; i++) {
         rr_ag_view_link_t *edge = &graph_snapshot->links[i];
         if (edge->src == (guint)source_index && edge->dst == dst &&
             (gint)edge->kind == routing_offline_kind &&
             (edge->kind != RR_AG_NUMBER || edge->control_pin == routing_offline_dst_pin) &&
             edge->src_channels == src_bit && edge->dst_channels == dst_bit) {
            return;
         }
      }
      rr_ag_view_link_t *edge = &graph_snapshot->links[graph_snapshot->link_count++];
      *edge = (rr_ag_view_link_t){.src = (guint)source_index, .dst = dst,
                                 .kind = routing_offline_kind,
                                 .src_channels = src_bit, .dst_channels = dst_bit,
                                 .channels = src_bit,
                                 .control_pin = routing_offline_dst_pin};
      routing_intent_add(graph_snapshot, edge);
      for (guint i = 0; routing_wire_intents && i < routing_wire_intents->len; i++) {
         routing_wire_intent_t *intent = g_ptr_array_index(routing_wire_intents, i);
         if (routing_intent_matches(intent, graph_snapshot, edge)) {
            intent->source_port = routing_offline_src_pin;
            intent->destination_port = routing_offline_dst_pin;
            break;
         }
      }
      routing_blueprint_save(graph_snapshot);
      graph_canvas_update_size();
      return;
   }
   if (graph_drag_utility_slot) {
      rr_audio_utility_request_t req = {.action = graph_drag_utility_action, .slot = graph_drag_utility_slot, .route = graph_drag_utility_route};
      if (req.action != 'O' && req.action != 'Q') {
         const char *id = graph_snapshot->nodes[source_index].id;
         g_strlcpy(req.source, id, sizeof(req.source));
         if (req.action == 'I' || req.action == 'J') {
            if (!graph_drag_mixer && graph_drag_channel == 1 && g_str_has_prefix(id, "proc.utility.")) {
               g_snprintf(req.source, sizeof(req.source), "%s.B", id);
            } else if (!graph_drag_mixer && graph_drag_channel == 1 && g_str_has_prefix(id, "soundboard.")) {
               g_snprintf(req.source, sizeof(req.source), "%s.R", id);
            }
         }
      } else {
         rr_audio_utility_info_t info;
         if (rr_audio_utility_get(req.slot, &info)) {
            unsigned mask = graph_route_mask(req.action == 'Q' ? info.route_b : info.route);
            mask |= graph_route_mask(req.route);
            req.route = mask == 3 ? 'S' : mask == 1 ? 'L' : 'R';
         }
      }
      rr_audio_utility_request(&req);
      routing_queue();
   } else if (graph_drag_numeric_target >= 0) {
      const rr_ag_view_node_t *control = &graph_snapshot->nodes[source_index];
      const rr_ag_view_node_t *target = &graph_snapshot->nodes[graph_drag_numeric_target];
      unsigned slot = 0;
      if (g_str_has_prefix(control->id, "control.") && g_str_has_prefix(target->id, "meter.voltage.")) {
         unsigned slot = 0;
         char tail = 0;
         if (sscanf(target->id, "meter.voltage.%u%c", &slot, &tail) == 1 && audio_voltage_meter_bind(slot, control->id)) {
            routing_queue();
         }
      } else if (g_str_has_prefix(control->id, "control.") && g_str_has_prefix(target->id, "soundboard.") && sscanf(target->id, "soundboard.%u", &slot) == 1 &&
                 slot >= 1 && slot <= RR_SOUNDBOARD_MAX) {
         rr_soundboard_request_t req = {.action = 'B', .board = (uint8_t)slot};
         g_strlcpy(req.source, control->id, sizeof(req.source));
         rr_soundboard_request(&req);
         routing_queue();
      } else if (g_str_has_prefix(control->id, "control.") && sscanf(target->id, "osc.%u", &slot) == 1 && slot >= 1 && slot <= RR_AUDIO_OSC_MAX) {
         rr_audio_osc_control_request_t request = {.action = 'B', .slot = slot};
         g_strlcpy(request.source, control->id, sizeof(request.source));
         g_strlcpy(request.property,
                   graph_drag_numeric_property == 0   ? "frequency"
                   : graph_drag_numeric_property == 1 ? "level"
                                                      : "waveform",
                   sizeof(request.property));
         audio_request_oscillator_control(&request);
         routing_queue();
      }
   } else if (graph_drag_tx_mix) {
      const rr_ag_view_node_t *src = &graph_snapshot->nodes[source_index];

      if (g_str_has_prefix(src->id, "osc.")) {
         unsigned slot = 0;
         if (sscanf(src->id, "osc.%u", &slot) == 1 && slot > 0 && slot <= RR_AUDIO_OSC_MAX) {
            rr_audio_osc_request_t req = {.action = 'C', .slot = slot, .port = (unsigned)graph_drag_channel};
            g_strlcpy(req.target, "tx.mix", sizeof(req.target));
            audio_request_oscillator(&req);
         }
      } else if (g_str_has_prefix(src->id, "rrs.")) {
         unsigned mask = routing_script_mask(src->id, "tx.mix");
         mask |= graph_drag_tx_mix_channel ? 2u : 1u;
         audio_request_script_route(src->id, 2, mask);
      } else if (g_str_has_prefix(src->id, "soundboard.")) {
         routing_board_patch(src->id, "tx.mix", graph_drag_board_port, (unsigned)graph_drag_tx_mix_channel, TRUE);
      } else if (!strcmp(src->id, "src.client.dsp0")) {
         audio_request_mic_tx_channel((unsigned)graph_drag_tx_mix_channel, true);
      } else if (g_str_has_prefix(src->id, "src.client.")) {
         unsigned mask = graph_route_mask(src->route);
         mask |= graph_drag_tx_mix_channel ? RR_AG_CHANNEL_RIGHT : RR_AG_CHANNEL_LEFT;
         char output = mask == 3 ? 'S' : mask == 1 ? 'L' : mask == 2 ? 'R' : 'M';
         audio_request_rx_stream_route(src->id, output);
      } else {
         unsigned slot = 0;
         char tail = 0;

         if (sscanf(src->id, "modem%u.tx%c", &slot, &tail) == 1 && slot && slot <= RR_LOCAL_MODEM_MAX) {
            rr_local_modem_request_t req = {.action = RR_LOCAL_MODEM_TX_ROUTE, .slot = slot};
            g_strlcpy(req.source, "tx.mix", sizeof(req.source));
            rr_local_modem_request(&req);
         }
      }
      routing_queue();
   } else if (graph_drag_lv2_target > 0) {
      rr_audio_effect_request_t req = {.action = graph_drag_lv2_output ? 'O' : 'R', .slot = (unsigned)graph_drag_lv2_target};
      req.channel = (unsigned)graph_drag_lv2_dest_channel;

      if (graph_drag_lv2_output) {
         req.channel = (unsigned)graph_drag_lv2_source_channel;
         req.output = graph_drag_lv2_tx ? (graph_drag_lv2_dest_channel == 2   ? 'Z'
                                           : graph_drag_lv2_dest_channel == 1 ? 'Y'
                                                                              : 'X')
                                        : (graph_drag_lv2_dest_channel == 2   ? 'S'
                                           : graph_drag_lv2_dest_channel == 1 ? 'R'
                                                                              : 'L');
      } else {
         const rr_ag_view_node_t *origin = &graph_snapshot->nodes[source_index];
         if (g_str_has_prefix(origin->id, "osc.")) {
            g_snprintf(req.source, sizeof(req.source), "%s.%c", origin->id, graph_drag_lv2_source_channel ? 'Q' : 'I');
         } else if (g_str_has_prefix(origin->id, "soundboard.") && graph_drag_lv2_source_channel) {
            g_snprintf(req.source, sizeof(req.source), "%s.R", origin->id);
         } else if (g_str_has_prefix(origin->id, "proc.lv2.") && origin->channels == 2) {
            g_snprintf(req.source, sizeof(req.source), "%s.%c", origin->id, graph_drag_lv2_source_channel ? 'R' : 'L');
         } else {
            g_strlcpy(req.source, origin->id, sizeof(req.source));
         }
      }
      if (!graph_drag_lv2_output && graph_drag_lv2_dest_channel == 2) {
         /* Core stores inputs by channel, so two requests are two
          * independently removable connections. */
         req.channel = 0;
         audio_request_effect_block(&req);
         req.channel = 1;
      }
      audio_request_effect_block(&req);
      routing_queue();
   } else if (graph_drag_rig_target >= 0) {
      /* Reverse drags originate at a sink (negative graph_drag_source).
       * source_index always identifies the resolved output node. */
      const rr_ag_view_node_t *src = &graph_snapshot->nodes[source_index];
      const rr_ag_view_node_t *dst = &graph_snapshot->nodes[graph_drag_rig_target];

      if (!strcmp(src->id, "src.client.dsp0") && routing_rx_snapshot) {
         /* Resolve the drawn rig sink back to the stable RX media UUID. The core validates actual TX capability before accepting it. */
         for (guint j = 0; j < routing_rx_snapshot->count; j++) {
            const struct rrclient_rx_stream *rx = &routing_rx_snapshot->streams[j];
            char sink_id[64];
            g_snprintf(sink_id, sizeof(sink_id), "rig.%08x.tx", g_str_hash(rx->id));

            if (strcmp(dst->id, "rig.sink") && strcmp(dst->id, sink_id)) {
               continue;
            }

            if (!strcmp(dst->id, "rig.sink") && !(rx->active_rx && rx->active_tx)) {
               continue;
            }
            audio_request_mic_tx_route(rx->uuid);
            routing_queue();
            break;
         }
      }
      unsigned slot = 0;

      if (sscanf(src->id, "modem%u.tx", &slot) == 1 && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX) {
         const char *target_id = NULL;

         for (guint i = 0; i < graph_snapshot->node_count; i++) {
            const rr_ag_view_node_t *candidate = &graph_snapshot->nodes[i];

            if (candidate->type != RR_AG_SOURCE || g_str_has_prefix(candidate->id, "modem")) {
               continue;
            }
            char hash[64];
            g_snprintf(hash, sizeof(hash), "rig.%08x.", g_str_hash(candidate->id));

            if (g_str_has_prefix(dst->id, hash)) {
               target_id = candidate->id;
               break;
            }

            if (!strcmp(dst->id, "rig.sink") && !strcmp(candidate->id, "rig.src") && routing_rx_snapshot) {
               for (guint k = 0; k < routing_rx_snapshot->count; k++) {
                  if (routing_rx_snapshot->streams[k].active_rx && routing_rx_snapshot->streams[k].active_tx) {
                     target_id = routing_rx_snapshot->streams[k].id;
                     break;
                  }
               }

               if (target_id) {
                  break;
               }
            }
         }

         /* The audio sink ID is self-contained; only PTT requires a
          * stable underlying rig stream ID. */
         if (!graph_drag_channel && !strcmp(dst->id, "rig.sink")) {
            target_id = "rig.sink";
         }
         if (target_id) {
            rr_local_modem_request_t req = {.action = graph_drag_channel ? RR_LOCAL_MODEM_PTT_ROUTE : RR_LOCAL_MODEM_TX_ROUTE, .slot = slot};
            g_strlcpy(req.source, graph_drag_channel ? target_id : "rig.sink", sizeof(req.source));
            rr_local_modem_request(&req);
            routing_queue();
         }
      }
   } else if (graph_drag_modem_target > 0) {
      routing_modem_connect((unsigned)graph_drag_modem_target, graph_snapshot->nodes[source_index].id,
                            g_str_has_prefix(graph_snapshot->nodes[source_index].id, "soundboard.")
                               ? graph_drag_board_port
                               : (unsigned)(graph_drag_channel >= 0 ? graph_drag_channel : 0));
   } else {
      const rr_ag_view_node_t *src = &graph_snapshot->nodes[source_index];
      if (g_str_has_prefix(src->id, "soundboard.") && graph_drag_board_bus[0]) {
         routing_board_patch(src->id, graph_drag_board_bus, graph_drag_board_port, (unsigned)graph_drag_dest_channel, TRUE);
         routing_queue();
      } else if (g_str_has_prefix(src->id, "osc.") && graph_drag_osc_bus[0]) {
         unsigned slot = 0;
         if (sscanf(src->id, "osc.%u", &slot) == 1 && slot > 0 && slot <= RR_AUDIO_OSC_MAX) {
            rr_audio_osc_request_t req = {.action = 'C', .slot = slot, .port = (unsigned)graph_drag_channel};
            g_strlcpy(req.target, graph_drag_osc_bus, sizeof(req.target));
            audio_request_oscillator(&req);
            routing_queue();
         }
      } else if (graph_drag_device_mixer[0]) {
         const rr_ag_view_node_t *node = &graph_snapshot->nodes[source_index];
         if (rr_audio_graph_pcm_output(node)) {
            unsigned mask = 0;
            for (guint e = 0; e < graph_snapshot->link_count; e++) {
               const rr_ag_view_link_t *link = &graph_snapshot->links[e];
               if (link->src != (guint)source_index || link->dst >= graph_snapshot->node_count ||
                   strcmp(graph_snapshot->nodes[link->dst].id, graph_drag_device_mixer)) {
                  continue;
               }
               if ((g_str_has_prefix(node->id, "soundboard.") || g_str_has_prefix(node->id, "proc.utility.") || g_str_has_prefix(node->id, "osc.") ||
                    g_str_has_prefix(node->id, "proc.lv2.")) &&
                   !(link->src_channels & (1u << graph_drag_board_port))) {
                  continue;
               }
               mask |= link->dst_channels;
            }
            mask |= graph_drag_dest_channel == 2   ? (RR_AG_CHANNEL_LEFT | RR_AG_CHANNEL_RIGHT)
                    : graph_drag_dest_channel == 1 ? RR_AG_CHANNEL_RIGHT
                                                   : RR_AG_CHANNEL_LEFT;
            char board_source[64];
            const char *source = node->id;
            if (graph_drag_board_port && g_str_has_prefix(source, "soundboard.")) {
               g_snprintf(board_source, sizeof(board_source), "%s.R", source);
               source = board_source;
            } else if (graph_drag_board_port && g_str_has_prefix(source, "proc.utility.")) {
               g_snprintf(board_source, sizeof(board_source), "%s.B", source);
               source = board_source;
            } else if (g_str_has_prefix(source, "osc.")) {
               g_snprintf(board_source, sizeof(board_source), "%s.%c", source, graph_drag_board_port ? 'Q' : 'I');
               source = board_source;
            } else if (g_str_has_prefix(source, "proc.lv2.") && node->channels == 2) {
               g_snprintf(board_source, sizeof(board_source), "%s.%c", source, graph_drag_board_port ? 'R' : 'L');
               source = board_source;
            }
            audio_request_device_mixer(graph_drag_device_mixer, source,
                                       !strcmp(source,"hq.mix") ? 'H' : mask == 3 ? 'S' : mask == 1 ? 'L' : 'R');
            routing_queue();
         }
      } else if (graph_drag_dest_channel == 2) {
         graph_set_channel((guint)source_index, 0, TRUE);
         graph_set_channel((guint)source_index, 1, TRUE);
      } else {
         graph_set_channel((guint)source_index, graph_drag_dest_channel, TRUE);
      }
   }
}

static guint routing_trunk_port_signal(gint index, gint ordinal, gboolean input, guint *role) {
   if (role) {
      *role = 0;
   }
   if (!graph_snapshot || index < 0 || (guint)index >= graph_snapshot->node_count || ordinal < 0) {
      return 0;
   }
   const rr_ag_view_node_t *n = &graph_snapshot->nodes[index];
   const rr_gtk_graph_port_t *ports = NULL;
   guint count = 0;
   if (g_str_has_prefix(n->id, "proc.utility.")) {
      unsigned slot = 0;
      char extra = 0;
      rr_audio_utility_info_t info;
      if (sscanf(n->id, "proc.utility.%u%c", &slot, &extra) == 1) {
         if (rr_audio_utility_get(slot, &info))
            ports = routing_utility_ports(info.kind, slot, &count);
         else if (routing_saved_utility_kind(n->id))
            ports = routing_utility_ports(routing_saved_utility_kind(n->id), slot, &count);
      }
   } else if (g_str_has_prefix(n->id, "soundboard.")) {
      ports = rr_gtk_graph_soundboard_ports(&count);
   } else {
      ports = routing_plugin_descriptors(n, &count);
   }
   if (ports) {
      gint pos = 0;
      for (guint k = 0; k < count; k++) {
         if (ports[k].output == input) {
            continue;
         }
         if (pos++ != ordinal) {
            continue;
         }
         if (role) {
            *role = ports[k].role;
            if (ports[k].signal == RR_GTK_GRAPH_SIGNAL_BOOLEAN && !*role && ports[k].name) {
               if (!strcmp(ports[k].name, "COS")) {
                  *role = RR_SIGNAL_ROLE_COS;
               } else if (!strcmp(ports[k].name, "PTT") || !strcmp(ports[k].name, "AUTHORIZED")) {
                  *role = RR_SIGNAL_ROLE_PTT;
               }
            }
         }
         switch (ports[k].signal) {
            case RR_GTK_GRAPH_SIGNAL_AUDIO:
               return RR_SIGNAL_PCM;
            case RR_GTK_GRAPH_SIGNAL_NUMBER:
               return RR_SIGNAL_NUMBER;
            case RR_GTK_GRAPH_SIGNAL_BOOLEAN:
               return RR_SIGNAL_BOOL;
            case RR_GTK_GRAPH_SIGNAL_IQ:
               return RR_SIGNAL_IQ;
            case RR_GTK_GRAPH_SIGNAL_SERIAL:
               return RR_SIGNAL_SERIAL;
            case RR_GTK_GRAPH_SIGNAL_SPECTRUM:
               return RR_SIGNAL_SPECTRUM;
            case RR_GTK_GRAPH_SIGNAL_TEXT:
               return RR_SIGNAL_STRING;
         }
      }
      return 0;
   }
   if (g_str_has_prefix(n->id, "control.")) {
      return input ? 0 : RR_SIGNAL_NUMBER;
   }
   if (g_str_has_prefix(n->id, "osc.")) {
      return input ? RR_SIGNAL_NUMBER : RR_SIGNAL_IQ;
   }
   if (g_str_has_prefix(n->id, "modem") && g_str_has_suffix(n->id, ".tx") && !input && ordinal == 1) {
      if (role) {
         *role = RR_SIGNAL_ROLE_PTT;
      }
      return RR_SIGNAL_BOOL;
   }
   if (!strcmp(n->id, "rig.sink") && input && ordinal == 1) {
      if (role) {
         *role = RR_SIGNAL_ROLE_PTT;
      }
      return RR_SIGNAL_BOOL;
   }
   if (!input && n->type == RR_AG_SINK) {
      return 0;
   }
   if (input && n->type == RR_AG_SOURCE) {
      return 0;
   }
   return RR_SIGNAL_PCM;
}
static gboolean routing_trunk_resolve_channel(const char *trunk, const char *pin) {
   if (!routing_trunk_graph || !routing_trunk_wires || !graph_snapshot) {
      return FALSE;
   }
   const char *peer = rrs_patch_trunk_peer(routing_trunk_graph, trunk);
   if (!peer) {
      return FALSE;
   }
   const routing_trunk_wire_t *source = NULL, *dest = NULL;
   for (guint i = 0; i < routing_trunk_wires->len; i++) {
      const routing_trunk_wire_t *w = g_ptr_array_index(routing_trunk_wires, i);
      if (strcmp(w->pin, pin) || (strcmp(w->trunk, trunk) && strcmp(w->trunk, peer))) {
         continue;
      }
      if (w->output) {
         source = w;
      } else {
         dest = w;
      }
   }
   if (!source || !dest) {
      return TRUE; /* One end only: not yet executable. */
   }
   if (source->signal == RR_SIGNAL_SERIAL && dest->signal == RR_SIGNAL_SERIAL) {
      gint a = -1, b = -1;
      for (guint i = 0; i < routing_serial_count; i++) {
         if (!strcmp(routing_serial_nodes[i].id, source->terminal)) {
            a = (gint)i;
         }
         if (!strcmp(routing_serial_nodes[i].id, dest->terminal)) {
            b = (gint)i;
         }
      }
      if (a < 0 || b < 0 || a == b || source->channel != dest->channel || routing_serial_nodes[a].virtual == routing_serial_nodes[b].virtual) {
         return FALSE;
      }
      guint v = routing_serial_nodes[a].virtual ? (guint)a : (guint)b;
      guint p = routing_serial_nodes[a].virtual ? (guint)b : (guint)a;
      routing_serial_kind = source->channel;
      routing_serial_bind(v, p);
      return TRUE;
   }
   if (source->signal != dest->signal) {
      return FALSE;
   }
   gint src = -1, dst = -1;
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      if (!strcmp(graph_snapshot->nodes[i].id, source->terminal)) {
         src = (gint)i;
      }
      if (!strcmp(graph_snapshot->nodes[i].id, dest->terminal)) {
         dst = (gint)i;
      }
   }
   if (src < 0 || dst < 0 || src == dst) {
      return FALSE;
   }
   const rr_ag_view_node_t *target = &graph_snapshot->nodes[dst];
   const double x = routing_node_x(target) + dest->offset_x;
   const double y = routing_node_y(target) + dest->offset_y;
   routing_trunk_resolving = TRUE;
   routing_trunk_expected_target = dest->terminal;
   graph_drag_source = src;
   graph_drag_channel = (gint)source->channel;
   graph_drag_mixer = FALSE;
   graph_drag_moved = TRUE;
   graph_drag_start_x = routing_node_x(&graph_snapshot->nodes[src]);
   graph_drag_start_y = routing_node_y(&graph_snapshot->nodes[src]);
   gint resolved = -1;
   double snap_x = 0., snap_y = 0.;
   gboolean valid = routing_drag_target(x, y, &resolved, &snap_x, &snap_y);
   /* The ordinary cable resolver owns all audio, modem, numeric and TX
    * authorization checks. Cross-page visibility is ignored only while
    * replaying the completed typed trunk channel. */
   if (valid && resolved >= 0) {
      routing_graph_commit_connected_target(resolved);
   }
   graph_drag_source = graph_drag_channel = -1;
   graph_drag_modem_target = graph_drag_rig_target = -1;
   graph_drag_tx_mix = FALSE;
   graph_drag_moved = graph_drag_mixer = FALSE;
   graph_drag_lv2_target = -1;
   graph_drag_utility_slot = 0;
   graph_drag_board_bus[0] = graph_drag_osc_bus[0] = 0;
   graph_drag_device_mixer[0] = 0;
   routing_trunk_resolving = FALSE;
   routing_trunk_expected_target = NULL;
   return valid && resolved >= 0;
}
static gboolean routing_trunk_attach_serial(const char *trunk, const char *pin, guint serial_index, guint kind, double x, double y) {
   if (serial_index >= routing_serial_count || kind > 3) {
      return FALSE;
   }
   const routing_serial_node_t *n = &routing_serial_nodes[serial_index];
   if (!routing_serial_pin_valid(n, kind) || !routing_block_on_page(n->id)) {
      return FALSE;
   }
   /* The modem RX pin flows physical -> virtual. Other virtual
    * serial/CAT/GPS/TTY pins flow toward their selected physical peer. */
   gboolean output = (kind == 3) ? !n->virtual : n->virtual;
   char terminal_pin[16];
   g_snprintf(terminal_pin, sizeof(terminal_pin), "S%u", kind);
   routing_trunks_ensure();
   const rrs_patch_node_t *t = routing_trunk_graph ? rrs_patch_node_find(routing_trunk_graph, trunk) : NULL;
   if (!t || t->page_id != rr_logic_canvas_get_page() || routing_block_page(n->id) != t->page_id ||
       !rrui_trunk_attach_terminal(routing_trunk_graph, trunk, pin, n->id, terminal_pin, RR_SIGNAL_SERIAL, 0, output, t->page_id)) {
      return FALSE;
   }
   routing_trunk_wire_t *w = g_new0(routing_trunk_wire_t, 1);
   g_strlcpy(w->trunk, trunk, sizeof(w->trunk));
   g_strlcpy(w->pin, pin, sizeof(w->pin));
   g_strlcpy(w->terminal, n->id, sizeof(w->terminal));
   g_strlcpy(w->terminal_pin, terminal_pin, sizeof(w->terminal_pin));
   w->channel = kind;
   w->signal = RR_SIGNAL_SERIAL;
   w->output = output;
   w->offset_x = x - n->x;
   w->offset_y = y - n->y;
   if (!routing_trunk_wires) {
      routing_trunk_wires = g_ptr_array_new_with_free_func(g_free);
   }
   g_ptr_array_add(routing_trunk_wires, w);
   if (!routing_trunk_resolve_channel(trunk, pin)) {
      (void)rrui_trunk_detach_terminal(routing_trunk_graph, trunk, pin, n->id, terminal_pin, output);
      g_ptr_array_remove_index(routing_trunk_wires, routing_trunk_wires->len - 1);
      return FALSE;
   }
   routing_trunks_save();
   graph_canvas_update_size();
   return TRUE;
}
static gboolean routing_trunk_attach_host(const char *trunk, const char *pin, gint host_index, gint channel, gboolean mixer, double local_x, double local_y) {
   if (!graph_snapshot || !trunk || !pin || host_index == G_MININT || channel < 0) {
      return FALSE;
   }
   gint real = host_index < 0 ? -host_index - 1 : host_index;
   if (real < 0 || (guint)real >= graph_snapshot->node_count) {
      return FALSE;
   }
   const rr_ag_view_node_t *host = &graph_snapshot->nodes[real];
   if (!routing_pcm_node_visible(host) || (graph_missing_since[real] && !audio_local_sdr_source_id(host->id))) {
      return FALSE;
   }
   gboolean output = !mixer;
   guint role = 0;
   guint signal = routing_trunk_port_signal(real, channel, !output, &role);
   if (!signal) {
      return FALSE;
   }
   routing_trunks_ensure();
   if (!routing_trunk_graph) {
      return FALSE;
   }
   char terminal_pin[16];
   g_snprintf(terminal_pin, sizeof(terminal_pin), "%c%d", output ? 'O' : 'I', channel);
   const rrs_patch_node_t *t = rrs_patch_node_find(routing_trunk_graph, trunk);
   if (!t || t->page_id != rr_logic_canvas_get_page() || routing_block_page(host->id) != t->page_id) {
      return FALSE;
   }
   if (!rrui_trunk_attach_terminal(routing_trunk_graph, trunk, pin, host->id, terminal_pin, signal, role, output, t->page_id)) {
      return FALSE;
   }
   routing_trunk_wire_t *w = g_new0(routing_trunk_wire_t, 1);
   g_strlcpy(w->trunk, trunk, sizeof(w->trunk));
   g_strlcpy(w->pin, pin, sizeof(w->pin));
   g_strlcpy(w->terminal, host->id, sizeof(w->terminal));
   g_strlcpy(w->terminal_pin, terminal_pin, sizeof(w->terminal_pin));
   w->channel = (guint)channel;
   w->signal = signal;
   w->role = role;
   w->output = output;
   w->offset_x = local_x - routing_node_x(host);
   w->offset_y = local_y - routing_node_y(host);
   if (!routing_trunk_wires) {
      routing_trunk_wires = g_ptr_array_new_with_free_func(g_free);
   }
   g_ptr_array_add(routing_trunk_wires, w);
   if (!routing_trunk_resolve_channel(trunk, pin)) {
      (void)rrui_trunk_detach_terminal(routing_trunk_graph, trunk, pin, host->id, terminal_pin, output);
      g_ptr_array_remove_index(routing_trunk_wires, routing_trunk_wires->len - 1);
      return FALSE;
   }
   routing_trunks_save();
   graph_canvas_update_size();
   return TRUE;
}
static gboolean routing_graph_released(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)widget;
   (void)unused;

   /* A pin-to-real-terminal drag is a cable, not a block move. */
   if (routing_trunk_wire_drag[0] && event->button == GDK_BUTTON_PRIMARY) {
      double gx = 0., gy = 0.;
      gint node = -1, channel = -1;
      gboolean mixer = FALSE;
      gboolean valid = graph_pointer(event->x, event->y, &gx, &gy);
      gboolean ok = valid && graph_port_at(gx, gy, &node, &channel, &mixer) &&
                    routing_trunk_attach_host(routing_trunk_wire_drag, routing_trunk_pin_drag, node, channel, mixer, gx, gy);
      if (!ok && valid) {
         gint serial = -1;
         guint kind = 0;
         gboolean virtual_pin = FALSE;
         if (routing_serial_pin_hit(gx, gy, &serial, &kind, &virtual_pin)) {
            ok = routing_trunk_attach_serial(routing_trunk_wire_drag, routing_trunk_pin_drag, (guint)serial, kind, gx, gy);
         }
      }
      routing_trunk_wire_drag[0] = routing_trunk_pin_drag[0] = 0;
      if (!ok) {
         g_warning("Routing: trunk cable refused (type, page, or live route)");
      }
      graph_canvas_update_size();
      return TRUE;
   }
   if (routing_trunk_drag[0] && event->button == GDK_BUTTON_PRIMARY) {
      routing_trunk_drag[0] = 0;
      routing_trunks_save();
      graph_canvas_update_size();
      return TRUE;
   }
   if (soundboard_trigger_drag > 0 && event->button == GDK_BUTTON_PRIMARY) {
      double gx, gy;
      char source[64];
      if (graph_pointer(event->x, event->y, &gx, &gy) && rr_logic_canvas_output_at(gx, gy, source, sizeof(source))) {
         soundboard_trigger_store((unsigned)soundboard_trigger_drag, source);
      }
      soundboard_trigger_drag = -1;
      graph_canvas_update_size();
      return TRUE;
   }
   if (graph_marquee_active && event->button == GDK_BUTTON_PRIMARY) {
      graph_marquee_x1 = (event->x - graph_offset_x) / MAX(.01, graph_scale);
      graph_marquee_y1 = (event->y - graph_offset_y) / MAX(.01, graph_scale);
      routing_marquee_update();
      routing_marquee_end();

      return TRUE;
   }

   if (event->button == GDK_BUTTON_PRIMARY && group_release()) {
      return TRUE;
   }

   if (routing_marks_release_event(event)) {
      return TRUE;
   }

   if (event->button == GDK_BUTTON_PRIMARY && onair_drag) {
      if (onair_drag == 3) {
         double gx, gy;

         if (graph_pointer(event->x, event->y, &gx, &gy)) {
            const char *candidate = NULL;

            if (!onair_drag_reverse && hypot(gx - onair_x, gy - onair_y - ONAIR_H / 2.) <= routing_pin_radius() * 2.) {
               candidate = onair_drag_source;
            }

            if (onair_drag_reverse) {
               if (hypot(gx - ptt_x - 150., gy - ptt_y - 35.) <= routing_pin_radius() * 2.) {
                  candidate = RRCLIENT_ROUTING_PTT_LOCAL;
               }

               if (!candidate && graph_snapshot) {
                  for (guint i = 0; i < graph_snapshot->node_count; i++) {
                     const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];
                     unsigned slot = 0;
                     char extra = 0;

                     if (sscanf(n->id, "modem%u.tx%c", &slot, &extra) != 1 || slot < 1 || slot > RR_LOCAL_MODEM_MAX) {
                        continue;
                     }

                     if (hypot(gx - routing_node_x(n) - RR_GTK_GRAPH_NODE_W, gy - routing_node_y(n) - RR_GTK_GRAPH_NODE_H + 16.) <= routing_pin_radius() * 2.) {
                        g_snprintf(onair_drag_source, sizeof(onair_drag_source), "modem%u.ptt", slot);
                        candidate = onair_drag_source;
                        break;
                     }
                  }
               }
            }

            if (!candidate && onair_drag_reverse) {
               char selected[sizeof(onair_drag_source)] = {0};
               if (rr_logic_canvas_output_at(gx, gy, selected, sizeof(selected))) {
                  g_strlcpy(onair_drag_source, selected, sizeof(onair_drag_source));
                  candidate = onair_drag_source;
               }
            }

            if (!candidate && !onair_drag_reverse && rr_logic_canvas_connect_source(onair_drag_source, gx, gy)) {
               graph_canvas_update_size();
            }
            if (candidate && *candidate) {
               g_strlcpy(onair_source, candidate, sizeof(onair_source));
               onair_connected = TRUE;
               bool valid = FALSE, high = FALSE;
               onair_active = rr_logic_canvas_output(candidate, &valid, &high) && valid && high;
            }
         }
      }
      onair_drag = 0;
      onair_drag_reverse = FALSE;
      onair_drag_source[0] = 0;
      onair_save();
      graph_canvas_update_size();

      if (onair_panel_canvas) {
         gtk_widget_queue_draw(onair_panel_canvas);
      }

      return TRUE;
   }

   if (event->button == GDK_BUTTON_PRIMARY) {
      double gx, gy;
      if (routing_logic_visible && graph_pointer(event->x, event->y, &gx, &gy) &&
          rr_logic_canvas_release(gx, gy, onair_visible && hypot(gx - onair_x, gy - onair_y - ONAIR_H / 2.) <= routing_pin_radius() * 2.)) {
         graph_canvas_update_size();
         if (onair_panel_canvas) {
            gtk_widget_queue_draw(onair_panel_canvas);
         }
         return TRUE;
      }
   }
   if (event->button == GDK_BUTTON_PRIMARY && (routing_serial_drag >= 0 || routing_serial_move >= 0)) {
      double gx, gy;
      gboolean valid = graph_pointer(event->x, event->y, &gx, &gy);

      if (routing_serial_drag >= 0 && routing_serial_moved && valid) {
         char trunk[64], pin[16];
         if (routing_trunk_pin_hit(gx, gy, trunk, pin)) {
            if (!routing_trunk_attach_serial(trunk, pin, (guint)routing_serial_drag, routing_serial_kind, gx, gy)) {
               g_warning("Routing: serial trunk binding was rejected");
            }
            routing_serial_drag = routing_serial_move = -1;
            routing_serial_moved = FALSE;
            graph_canvas_update_size();
            return TRUE;
         }
         gint target = -1;
         guint kind = 0;
         gboolean is_virtual = FALSE;

         if (routing_serial_kind == 6 && graph_snapshot && routing_rx_snapshot) {
            for (guint j = 0; j < graph_snapshot->node_count; j++) {
               const rr_ag_view_node_t *node = &graph_snapshot->nodes[j];
               if (node->type != RR_AG_SINK ||
                   hypot(gx - routing_node_x(node), gy - routing_node_y(node) - RR_GTK_GRAPH_PIN_MONO_Y) > routing_pin_radius() * 2.) {
                  continue;
               }
               for (guint k = 0; k < routing_rx_snapshot->count; k++) {
                  const struct rrclient_rx_stream *rx = &routing_rx_snapshot->streams[k];
                  char id[64];
                  g_snprintf(id, sizeof(id), "rig.%08x.tx", g_str_hash(rx->id));
                  if (!rx->active_tx || (strcmp(node->id, id) && !(rx->active_rx && !strcmp(node->id, "rig.sink")))) {
                     continue;
                  }
                  rr_vrig_tx_destination_t req = {.slot = routing_serial_nodes[routing_serial_drag].slot};
                  g_strlcpy(req.profile, rx->server, sizeof(req.profile));
                  g_strlcpy(req.rx_uuid, rx->uuid, sizeof(req.rx_uuid));
                  rr_vrig_tx_destination_request(&req);
                  break;
               }
            }
         } else if (routing_serial_kind >= 4 && graph_snapshot) {
            gint src = -1, ch = 0;
            gboolean mixer = FALSE;
            if (graph_port_at(gx, gy, &src, &ch, &mixer) && src >= 0 && !mixer) {
               const rr_ag_view_node_t *node = &graph_snapshot->nodes[src];
               if (node->type == RR_AG_SOURCE && !g_str_has_prefix(node->id, "control.") && !g_str_has_prefix(node->id, "osc.") &&
                   !g_str_has_prefix(node->id, "modem")) {
                  rr_vrig_rx_route_t req = {.slot = routing_serial_nodes[routing_serial_drag].slot, .connect = TRUE, .tx = routing_serial_kind == 5};
                  g_strlcpy(req.source, node->id, sizeof(req.source));
                  rr_vrig_rx_request(&req);
               }
            }
         } else if (routing_serial_pin_hit(gx, gy, &target, &kind, &is_virtual) && kind == routing_serial_kind && target != routing_serial_drag) {
            const routing_serial_node_t *origin = &routing_serial_nodes[routing_serial_drag];
            const routing_serial_node_t *dest = &routing_serial_nodes[target];

            if (origin->virtual && !dest->virtual) {
               routing_serial_bind((guint)routing_serial_drag, (guint)target);
            } else if (!origin->virtual && dest->virtual) {
               routing_serial_bind((guint)target, (guint)routing_serial_drag);
            }
         }
      } else if (routing_serial_move >= 0 && routing_serial_moved && (guint)routing_serial_move < routing_serial_count) {
         routing_serial_node_t *n = &routing_serial_nodes[routing_serial_move];
         routing_position_t *pos = routing_position(n->id);

         if (pos) {
            pos->x = n->x;
            pos->y = n->y;
            pos->pinned = TRUE;
            routing_position_save(n->id, pos);
         }
      }
      routing_serial_drag = routing_serial_move = -1;
      routing_serial_moved = FALSE;
      graph_canvas_update_size();

      return TRUE;
   }

   if (graph_touch_long_pressed) {
      graph_touch_long_pressed = FALSE;
      graph_touch_pointer = FALSE;

      return TRUE;
   }

   if (graph_pan_dragging && rrui_patch_pointer_up(&routing_patch_drag, event->button)) {
      graph_pan_dragging = FALSE;

      return TRUE;
   }

   if (event->button == GDK_BUTTON_PRIMARY && rack_drag_node >= 0) {
      rack_drag_node = -1;
      return TRUE;
   }
   if (event->button != GDK_BUTTON_PRIMARY) {
      return FALSE;
   }
   double control_x = 0., control_y = 0.;

   if (graph_pointer(event->x, event->y, &control_x, &control_y) && routing_compact_drag_release(control_x, control_y)) {
      return TRUE;
   }

   if (routing_effect_release()) {
      return TRUE;
   }

   if (graph_node_drag >= 0) {
      if (graph_snapshot && graph_node_moved) {
         for (guint i = 0; i < graph_snapshot->node_count && i < G_N_ELEMENTS(graph_group_member); i++) {
            if (!graph_group_member[i]) {
               continue;
            }
            const char *id = graph_snapshot->nodes[i].id;
            routing_position_t *pos = routing_position(id);

            if (!pos) {
               continue;
            }
            pos->pinned = TRUE;
            routing_position_save(id, pos);
         }
      }
      memset(graph_group_member, 0, sizeof(graph_group_member));
      graph_node_drag = -1;
      graph_node_moved = FALSE;
      routing_layout_auto(FALSE);
      graph_canvas_update_size();

      return TRUE;
   }

   if (gain_drag_source >= 0) {
      double gx, gy;

      if (graph_pointer(event->x, event->y, &gx, &gy)) {
         graph_gain_drag(gx);
      }
      gain_drag_source = gain_drag_channel = -1;

      return TRUE;
   }

   /* A modem's red PTT output remains a normal draggable port. It can attach either to the rig PTT input (normal route) or to the ON AIR indicator's hollow PTT
    * sink without stealing its rig route. */
   if (onair_visible && graph_drag_channel == 1 && graph_drag_source >= 0 && !graph_drag_mixer && graph_snapshot &&
       (guint)graph_drag_source < graph_snapshot->node_count) {
      const rr_ag_view_node_t *source = &graph_snapshot->nodes[graph_drag_source];
      unsigned slot = 0;
      char extra = 0;
      double gx, gy;

      if (sscanf(source->id, "modem%u.tx%c", &slot, &extra) == 1 && slot >= 1 && slot <= RR_LOCAL_MODEM_MAX && graph_pointer(event->x, event->y, &gx, &gy) &&
          hypot(gx - onair_x, gy - onair_y - ONAIR_H / 2.) <= routing_pin_radius() * 2.) {
         g_snprintf(onair_source, sizeof(onair_source), "modem%u.ptt", slot);
         onair_connected = TRUE;
         onair_active = FALSE;
         onair_save();
         graph_drag_source = graph_drag_channel = -1;
         graph_drag_mixer = graph_drag_moved = FALSE;
         graph_canvas_update_size();

         if (onair_panel_canvas) {
            gtk_widget_queue_draw(onair_panel_canvas);
         }

         return TRUE;
      }
   }

   /* A regular output/input port may terminate on an unbound pin at
    * either end. The shared trunk graph infers type and direction. */
   if (graph_drag_channel >= 0 && graph_drag_source != G_MININT) {
      double gx = 0., gy = 0.;
      char trunk[64], pin[16];
      if (graph_pointer(event->x, event->y, &gx, &gy) && routing_trunk_pin_hit(gx, gy, trunk, pin)) {
         gboolean accepted =
            routing_trunk_attach_host(trunk, pin, graph_drag_source, graph_drag_channel, graph_drag_mixer, graph_drag_start_x, graph_drag_start_y);
         graph_drag_source = graph_drag_channel = -1;
         graph_drag_mixer = graph_drag_moved = FALSE;
         graph_canvas_update_size();
         if (!accepted) {
            g_warning("Routing: trunk cable refused (type, page, or live route)");
         }
         return TRUE;
      }
   }
   if (graph_drag_channel < 0) {
      return FALSE;
   }
   /* A modem's red PTT output may fan out to any number of gate inputs
    * without changing its existing hardware PTT destination. */
   if (graph_drag_moved && !graph_drag_mixer && graph_drag_channel == 1 && graph_snapshot && graph_drag_source >= 0 &&
       (guint)graph_drag_source < graph_snapshot->node_count) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[graph_drag_source];
      unsigned slot = 0;
      char extra = 0;
      double gx, gy;
      if (sscanf(n->id, "modem%u.tx%c", &slot, &extra) == 1 && slot > 0 && slot <= RR_LOCAL_MODEM_MAX && graph_pointer(event->x, event->y, &gx, &gy)) {
         char id[64];
         g_snprintf(id, sizeof(id), "modem%u.ptt", slot);
         if (rr_logic_canvas_connect_source(id, gx, gy)) {
            graph_drag_source = graph_drag_channel = -1;
            graph_drag_mixer = graph_drag_moved = FALSE;
            graph_canvas_update_size();
            return TRUE;
         }
      }
   }
   double gx, gy, snap_x = 0., snap_y = 0.;
   gint source_index = -1;
   gboolean hit = graph_pointer(event->x, event->y, &gx, &gy) && routing_drag_target(gx, gy, &source_index, &snap_x, &snap_y);

   if (graph_drag_moved && hit && source_index >= 0) {
      routing_graph_commit_connected_target(source_index);
   }
   /* Plain taps do not connect/disconnect. Double-click is reserved for removal. */
   graph_drag_source = graph_drag_channel = -1;
   graph_drag_modem_target = graph_drag_rig_target = -1;
   graph_drag_tx_mix = FALSE;
   graph_drag_tx_mix_channel = 0;
   graph_drag_dest_channel = 0;
   graph_drag_lv2_target = -1;
   graph_drag_lv2_output = graph_drag_lv2_tx = FALSE;
   graph_drag_lv2_dest_channel = 0;
   graph_drag_lv2_source_channel = 0;
   graph_drag_osc_bus[0] = 0;
   graph_drag_board_bus[0] = 0;
   graph_drag_board_port = 0;
   graph_drag_device_mixer[0] = 0;
   graph_drag_numeric_target = -1;
   graph_drag_utility_slot = 0;
   graph_drag_utility_action = graph_drag_utility_route = 0;
   graph_drag_mixer = graph_drag_moved = FALSE;
   graph_canvas_update_size();

   return TRUE;
}

/* Route IDs are stable protocol stream IDs; missing streams are skipped on load, so presets remain useful as receivers connect and disconnect. */
#define GRAPH_PROFILE_AUTO "***AUTO***"
#define GRAPH_PROFILE_NEW "New Preset"

static gboolean graph_profile_is_auto(const char *name) {
   return name && !g_ascii_strcasecmp(name, GRAPH_PROFILE_AUTO);
}

static gboolean graph_profile_is_placeholder(const char *name) {
   return !name || !*name || !g_ascii_strcasecmp(name, GRAPH_PROFILE_NEW);
}

static GtkWidget *graph_profile_entry(void) {
   return graph_profiles ? gtk_bin_get_child(GTK_BIN(graph_profiles)) : NULL;
}

static char *graph_profile_selected(void) {
   GtkWidget *entry = graph_profile_entry();

   if (!GTK_IS_ENTRY(entry)) {
      return NULL;
   }
   char *name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
   g_strstrip(name);

   if (!name[0]) {
      g_free(name);

      return NULL;
   }

   return name;
}

typedef struct {
   const char *name;
   gboolean found;
} GraphProfileLookup;
static void graph_profile_lookup_cb(const char *name, void *user) {
   GraphProfileLookup *lookup = user;

   if (!g_ascii_strcasecmp(name, lookup->name)) {
      lookup->found = TRUE;
   }
}

static gboolean graph_profile_exists(const char *name) {
   if (!name || graph_profile_is_auto(name) || graph_profile_is_placeholder(name)) {
      return FALSE;
   }
   GraphProfileLookup lookup = {.name = name};
   rrclient_database_audio_profile_list(graph_profile_lookup_cb, &lookup);

   return lookup.found;
}

static void graph_profile_update_buttons(void) {
   char *name = graph_profile_selected();
   gboolean editable = !graph_profile_is_auto(name) && !graph_profile_is_placeholder(name);
   gboolean exists = editable && graph_profile_exists(name);

   if (graph_profile_load_button) {
      gtk_widget_set_sensitive(graph_profile_load_button, exists);
   }

   if (graph_profile_save_button) {
      gtk_widget_set_sensitive(graph_profile_save_button, editable && graph_snapshot != NULL);
   }

   if (graph_profile_remove_button) {
      gtk_widget_set_sensitive(graph_profile_remove_button, exists);
   }
   g_free(name);
}

static void graph_profile_entry_changed(GtkEditable *editable, gpointer unused) {
   (void)editable;
   (void)unused;

   if (!graph_profile_updating) {
      graph_profile_update_buttons();
   }
}

static void graph_profile_name(const char *name, void *user) {
   /* Older versions could have persisted reserved display names. Do not expose those rows as writable presets. */
   if (!graph_profile_is_auto(name) && g_ascii_strcasecmp(name, GRAPH_PROFILE_NEW)) {
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(user), name);
   }
}

static void graph_profile_refresh(const char *selected) {
   if (!graph_profiles) {
      return;
   }
   graph_profile_updating = TRUE;
   gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(graph_profiles));
   gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(graph_profiles), GRAPH_PROFILE_AUTO);
   rrclient_database_audio_profile_list(graph_profile_name, graph_profiles);
   gtk_entry_set_text(GTK_ENTRY(graph_profile_entry()), selected && *selected ? selected : GRAPH_PROFILE_AUTO);
   graph_profile_updating = FALSE;
   graph_profile_update_buttons();
}

static void graph_profile_modified(void) {
   char *name = graph_profile_selected();

   if (graph_profile_is_auto(name)) {
      graph_profile_updating = TRUE;
      gtk_entry_set_text(GTK_ENTRY(graph_profile_entry()), GRAPH_PROFILE_NEW);
      graph_profile_updating = FALSE;
      graph_profile_update_buttons();
   }
   g_free(name);
}

static gboolean graph_profile_confirm_replace(const char *name) {
   GtkWidget *parent = graph_page ? gtk_widget_get_toplevel(graph_page) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Replace audio preset \"%s\"?", name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "This will overwrite the saved routes. The preset name remains unique.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Replace", GTK_RESPONSE_ACCEPT, NULL);
   gint response = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);

   return response == GTK_RESPONSE_ACCEPT;
}

static void graph_profile_save(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   char *name = graph_profile_selected();

   if (!name || graph_profile_is_auto(name) || graph_profile_is_placeholder(name) || !graph_snapshot) {
      g_free(name);

      return;
   }

   if (graph_profile_exists(name) && !graph_profile_confirm_replace(name)) {
      g_free(name);

      return;
   }
   const char *ids[RR_AUDIO_GRAPH_MAX_NODES];
   char routes[RR_AUDIO_GRAPH_MAX_NODES] = {0};
   size_t count = 0;

   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *n = &graph_snapshot->nodes[i];

      /* strchr() matches the string terminator for route == '\\0'; do not try to persist synthetic/readonly sources without an actual routing selection. The DB
       * correctly rejects a zero route. */
      if (graph_missing_since[i] || n->type != RR_AG_SOURCE || n->read_only || !n->route || !strchr("SLRM", n->route)) {
         continue;
      }
      ids[count] = n->id;
      routes[count++] = n->route;
   }

   if (rrclient_database_audio_profile_save(name, ids, routes, count)) {
      graph_profile_refresh(name);
   } else {
      g_warning("Unable to save audio route profile '%s'", name);
   }
   g_free(name);
}

static void graph_profile_apply(const char *id, char route, void *unused) {
   (void)unused;
   audio_request_rx_stream_route(id, route);
}

/* Export/import local patchbay positions by stable node ID. The live DSP graph
 * remains authoritative; importing a layout must never silently add cables. */
static gchar *routing_layout_snapshot(void) {
   if (!graph_snapshot) {
      return NULL;
   }
   GKeyFile *file = g_key_file_new();
   g_key_file_set_integer(file, "patchbay", "version", 1);
   guint count = 0;
   for (guint i = 0; i < graph_snapshot->node_count; i++) {
      const rr_ag_view_node_t *node = &graph_snapshot->nodes[i];
      if (!node->id[0]) {
         continue;
      }
      routing_position_t *position = routing_position(node->id);
      if (!position || !isfinite(position->x) || !isfinite(position->y)) {
         continue;
      }
      gchar *group = g_strdup_printf("node.%u", count++);
      g_key_file_set_string(file, group, "id", node->id);
      g_key_file_set_double(file, group, "x", position->x);
      g_key_file_set_double(file, group, "y", position->y);
      g_free(group);
   }
   gchar *snapshot = g_key_file_to_data(file, NULL, NULL);
   g_key_file_unref(file);
   return snapshot;
}
typedef struct {
   gchar *id;
   double x, y;
} rr_local_layout_entry_t;
static void routing_layout_entry_free(gpointer entry) {
   rr_local_layout_entry_t *p = entry;
   if (p) {
      g_free(p->id);
      g_free(p);
   }
}
static gboolean routing_layout_import(const gchar *snapshot, guint *applied) {
   if (applied) {
      *applied = 0;
   }
   if (!snapshot || !graph_snapshot || strlen(snapshot) > 131072) {
      return FALSE;
   }
   GKeyFile *file = g_key_file_new();
   GError *error = NULL;
   if (!g_key_file_load_from_data(file, snapshot, -1, G_KEY_FILE_NONE, &error)) {
      g_clear_error(&error);
      g_key_file_unref(file);
      return FALSE;
   }
   gint version = g_key_file_get_integer(file, "patchbay", "version", &error);
   if (error || version != 1) {
      g_clear_error(&error);
      g_key_file_unref(file);
      return FALSE;
   }
   gsize groups_len = 0;
   gchar **groups = g_key_file_get_groups(file, &groups_len);
   if (groups_len > RR_AUDIO_GRAPH_MAX_NODES + 1) {
      g_strfreev(groups);
      g_key_file_unref(file);
      return FALSE;
   }
   GPtrArray *pending = g_ptr_array_new_with_free_func(routing_layout_entry_free);
   gboolean valid = TRUE;
   for (gsize i = 0; i < groups_len && valid; i++) {
      if (!strcmp(groups[i], "patchbay")) {
         continue;
      }
      if (!g_str_has_prefix(groups[i], "node.")) {
         valid = FALSE;
         break;
      }
      rr_local_layout_entry_t *entry = g_new0(rr_local_layout_entry_t, 1);
      entry->id = g_key_file_get_string(file, groups[i], "id", &error);
      if (!error) {
         entry->x = g_key_file_get_double(file, groups[i], "x", &error);
      }
      if (!error) {
         entry->y = g_key_file_get_double(file, groups[i], "y", &error);
      }
      if (error || !entry->id || !*entry->id || !isfinite(entry->x) || !isfinite(entry->y) || entry->x < 0. || entry->y < 0. || entry->x > 100000. ||
          entry->y > 100000.) {
         valid = FALSE;
         routing_layout_entry_free(entry);
         break;
      }
      g_ptr_array_add(pending, entry);
   }
   g_clear_error(&error);
   g_strfreev(groups);
   g_key_file_unref(file);
   if (valid) {
      for (guint i = 0; i < pending->len; i++) {
         rr_local_layout_entry_t *entry = g_ptr_array_index(pending, i);
         for (guint j = 0; j < graph_snapshot->node_count; j++) {
            const rr_ag_view_node_t *node = &graph_snapshot->nodes[j];
            if (strcmp(node->id, entry->id)) {
               continue;
            }
            routing_position_t *pos = routing_position(node->id);
            if (pos) {
               pos->x = entry->x;
               pos->y = entry->y;
               pos->pinned = TRUE;
               routing_position_save(node->id, pos);
               if (applied) {
                  ++*applied;
               }
            }
            break;
         }
      }
      graph_canvas_update_size();
   }
   g_ptr_array_unref(pending);
   return valid;
}
static void routing_layout_export_file(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   gchar *snapshot = routing_layout_snapshot();
   gchar *source = rr_gtk_patchbay_script_export("client-audio-layout", snapshot);
   if (source) {
      (void)rr_gtk_patchbay_file_dialog(TRUE, "client-audio-layout", &source);
   }
   g_free(source);
   g_free(snapshot);
}
static void routing_layout_import_file(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   gchar *source = NULL;
   if (!rr_gtk_patchbay_file_dialog(FALSE, "client-audio-layout", &source)) {
      return;
   }
   gchar *snapshot = rr_gtk_patchbay_script_import("client-audio-layout", source);
   g_free(source);
   guint placed = 0;
   if (snapshot && routing_layout_import(snapshot, &placed)) {
      g_message("Client patchbay imported layout for %u matching blocks", placed);
   } else {
      g_warning("Client patchbay layout import rejected; previous layout retained");
   }
   g_free(snapshot);
}

static void graph_profile_load(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   char *name = graph_profile_selected();

   if (!graph_profile_exists(name)) {
      g_free(name);

      return;
   }
   rrclient_database_audio_profile_load(name, graph_profile_apply, NULL);
   routing_queue();
   g_free(name);
}

static void graph_profile_remove(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   char *name = graph_profile_selected();

   if (!graph_profile_exists(name)) {
      g_free(name);

      return;
   }
   GtkWidget *parent = graph_page ? gtk_widget_get_toplevel(graph_page) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(parent) ? GTK_WINDOW(parent) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Remove audio profile \"%s\"?", name);
   gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "The saved routing profile will be deleted. Active audio routing will not change.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Remove", GTK_RESPONSE_ACCEPT, NULL);
   gint response = gtk_dialog_run(GTK_DIALOG(dialog));
   gtk_widget_destroy(dialog);

   if (response == GTK_RESPONSE_ACCEPT) {
      if (rrclient_database_audio_profile_delete(name)) {
         graph_profile_refresh(NULL);
      } else {
         g_warning("Unable to remove audio route profile '%s'", name);
      }
   }
   g_free(name);
}

static gboolean routing_auto_plumb(void) {
   char *v = rrclient_database_setting_get("audio.graph.auto-plumb");
   gboolean enabled = !v || g_ascii_strcasecmp(v, "false");
   g_free(v);
   return enabled;
}
static void routing_auto_plumb_changed(GtkToggleButton *button, gpointer unused) {
   (void)unused;
   rrclient_database_setting_set("audio.graph.auto-plumb", gtk_toggle_button_get_active(button) ? "true" : "false");
}
static void routing_clear_collect_logic(const char *id, double x, double y, double w, double h, gpointer user) {
   (void)x;
   (void)y;
   (void)w;
   (void)h;
   g_hash_table_add((GHashTable *)user, g_strdup(id));
}
static void routing_clear_graph_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   GtkWidget *top = graph_canvas ? gtk_widget_get_toplevel(graph_canvas) : NULL;
   GtkWidget *dialog = gtk_message_dialog_new(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                              GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Clear user-created routing blocks?");
   gtk_message_dialog_format_secondary_text(
      GTK_MESSAGE_DIALOG(dialog), "Removes user-created blocks and their connections. Core hardware, built-in audio pipelines and annotations are retained.");
   gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Clear", GTK_RESPONSE_ACCEPT, NULL);
   gboolean confirmed = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
   gtk_widget_destroy(dialog);
   if (!confirmed) {
      return;
   }
   GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   if (graph_snapshot) {
      for (guint i = 0; i < graph_snapshot->node_count; i++) {
         const char *id = graph_snapshot->nodes[i].id;
         if (routing_context_can_delete(id) && !g_str_has_prefix(id, "control.speech.")) {
            g_hash_table_add(ids, g_strdup(id));
         }
      }
   }
   for (guint i = 0; i < routing_serial_count; i++) {
      if (routing_serial_nodes[i].virtual) {
         g_hash_table_add(ids, g_strdup(routing_serial_nodes[i].id));
      }
   }
   rr_logic_canvas_foreach_block(routing_clear_collect_logic, ids);
   if (routing_compact_controls) {
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *c = g_ptr_array_index(routing_compact_controls, i);
         g_hash_table_add(ids, g_strdup(c->uuid));
      }
   }
   if (onair_visible) {
      g_hash_table_add(ids, g_strdup("ui.onair"));
   }
   if (ptt_visible) {
      g_hash_table_add(ids, g_strdup("ui.ptt"));
   }
   GHashTableIter it;
   gpointer id;
   g_hash_table_iter_init(&it, ids);
   while (g_hash_table_iter_next(&it, &id, NULL)) {
      routing_delete_id(id);
   }
   g_hash_table_unref(ids);
   graph_pan_x = graph_pan_y = 0.;
   routing_queue();
   graph_canvas_update_size();
}
static void routing_auto_layout_clicked(GtkButton *button, gpointer unused) {
   (void)button;
   (void)unused;
   /* Clear user pins and re-center every active and transient block using the current clock-domain topology. Does not alter audio routing. */
   graph_node_drag = -1;
   memset(graph_group_member, 0, sizeof(graph_group_member));
   routing_graph_clear_selection();
   graph_pan_x = graph_pan_y = 0.;
   graph_wheel_zoom = 1.;
   routing_layout_auto(TRUE);
   graph_canvas_update_size();
}

/* The toolbar toggles this invisible main-notebook tool page. The page remembers the previous visible tab, without acquiring floating-panel chrome or taking a
 * slot in the application's tab strip. */
void gtk_audio_graph_hide(void) {
   if (!graph_page || !GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   GtkNotebook *book = GTK_NOTEBOOK(main_notebook);

   if (gtk_notebook_get_nth_page(book, gtk_notebook_get_current_page(book)) != graph_page) {
      return;
   }
   extern GtkWidget *status_tab;
   gint index = status_tab ? gtk_notebook_page_num(book, status_tab) : -1;

   if (index >= 0) {
      gtk_notebook_set_current_page(book, index);
   }
}

void gtk_audio_graph_toggle(void) {
   if (graph_page && GTK_IS_NOTEBOOK(main_notebook) &&
       gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook), gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook))) == graph_page) {
      gtk_audio_graph_hide();

      return;
   }
   gtk_audio_graph_present();
}

extern void gtk_script_gui_patchbay_update(void);
GtkOverlay *gtk_audio_graph_patchbay_overlay(void) {
   return GTK_IS_OVERLAY(graph_page) ? GTK_OVERLAY(graph_page) : NULL;
}
const char *gtk_audio_graph_hotkey_context(void) {
   if (!GTK_IS_NOTEBOOK(main_notebook) || !GTK_IS_NOTEBOOK(audio_tabs) || !graph_page ||
       gtk_notebook_get_nth_page(GTK_NOTEBOOK(main_notebook),gtk_notebook_get_current_page(GTK_NOTEBOOK(main_notebook))) != graph_page)
      return NULL;
   int page=gtk_notebook_get_current_page(GTK_NOTEBOOK(audio_tabs));
   return page==0?"main/Routing":page==1?"main/SrvRouting":NULL;
}
gboolean gtk_audio_graph_patchbay_active(void) {
   if (!GTK_IS_NOTEBOOK(main_notebook) || !GTK_IS_NOTEBOOK(audio_tabs) || !graph_page) {
      return FALSE;
   }
   GtkNotebook *main = GTK_NOTEBOOK(main_notebook);
   if (gtk_notebook_get_nth_page(main, gtk_notebook_get_current_page(main)) != graph_page) {
      return FALSE;
   }
   gint subpage = gtk_notebook_get_current_page(GTK_NOTEBOOK(audio_tabs));
   return subpage == 0 || subpage == 1;
}
/* Server-only tabs follow authenticated live connections, not stale profiles. */
static gboolean patchbay_has_server(void) {
   for (unsigned i = 0; i < 1024; i++) {
      const char *profile = rrclient_connection_iter(i);
      if (!profile) {
         break;
      }
      const rrconn_t *conn = rrclient_connection_find(profile);
      if (conn && conn->is_ws && conn->authenticated && rrclient_connection_state(profile) > 0) {
         return TRUE;
      }
   }
   return FALSE;
}
/* GTK notebook tab labels are ordinary widgets: making a label insensitive
 * greys it out, but does not prevent GtkNotebook from selecting the page.
 * Consume button presses over disabled labels before GTK handles selection. */
static gboolean patchbay_disabled_tab_press(GtkWidget *widget, GdkEventButton *event, gpointer unused) {
   (void)unused;
   if (event->type != GDK_BUTTON_PRESS || !GTK_IS_NOTEBOOK(widget)) {
      return FALSE;
   }
   GtkNotebook *book = GTK_NOTEBOOK(widget);
   for (gint i = 0; i < gtk_notebook_get_n_pages(book); i++) {
      GtkWidget *page = gtk_notebook_get_nth_page(book, i);
      GtkWidget *tab = page ? gtk_notebook_get_tab_label(book, page) : NULL;
      if (!tab || gtk_widget_get_sensitive(tab) || !gtk_widget_get_visible(tab)) {
         continue;
      }
      gint x = 0, y = 0;
      if (!gtk_widget_translate_coordinates(tab, widget, 0, 0, &x, &y)) {
         continue;
      }
      GtkAllocation allocation;
      gtk_widget_get_allocation(tab, &allocation);
      if (event->x >= x && event->x < x + allocation.width && event->y >= y && event->y < y + allocation.height) {
         return TRUE;
      }
   }
   return FALSE;
}
static void patchbay_server_tabs_update(void) {
   if (!GTK_IS_NOTEBOOK(audio_tabs)) {
      return;
   }
   GtkNotebook *book = GTK_NOTEBOOK(audio_tabs);
   gboolean online = patchbay_has_server();
   for (gint index = 1; index <= 3; index += 2) {
      GtkWidget *page = gtk_notebook_get_nth_page(book, index);
      if (!page) {
         continue;
      }
      GtkWidget *label = gtk_notebook_get_tab_label(book, page);
      if (label) {
         gtk_widget_set_sensitive(label, online);
      }
      gtk_widget_set_sensitive(page, online);
   }
   gint selected = gtk_notebook_get_current_page(book);
   if (!online && (selected == 1 || selected == 3)) {
      gtk_notebook_set_current_page(book, selected == 1 ? 0 : 2);
   }
}
static void patchbay_subpage_changed(GtkNotebook *book, GtkWidget *page, guint index, gpointer user) {
   (void)book;
   (void)page;
   (void)index;
   (void)user;
   gtk_script_gui_patchbay_update();
   gtk_help_context_refresh();
}
void gtk_audio_graph_present_patchbay(void) {
   gtk_audio_graph_present();
   if (GTK_IS_NOTEBOOK(audio_tabs)) {
      gint index = gtk_notebook_get_current_page(GTK_NOTEBOOK(audio_tabs));
      if (index != 0 && index != 1) {
         gtk_notebook_set_current_page(GTK_NOTEBOOK(audio_tabs), 0);
      }
   }
   gtk_script_gui_patchbay_update();
}
void gtk_audio_graph_present(void) {
   if (!GTK_IS_NOTEBOOK(main_notebook)) {
      return;
   }
   GtkNotebook *book = GTK_NOTEBOOK(main_notebook);

   if (!graph_page) {
      /* Graph page is the actual root for patchbay-scoped script panels. */
      graph_page = gtk_overlay_new();
      gtk_widget_set_hexpand(graph_page, TRUE);
      gtk_widget_set_vexpand(graph_page, TRUE);
      GtkWidget *graph_content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
      gtk_container_add(GTK_CONTAINER(graph_page), graph_content);
      g_object_set_data(G_OBJECT(graph_page), "rr-tab-hidden", GINT_TO_POINTER(1));
      GtkWidget *label = gtk_label_new("Routing");
      g_object_set_data(G_OBJECT(graph_page), "rr-main-zoom", GINT_TO_POINTER(1));
      gtk_notebook_append_page(book, graph_page, label);
      gtk_widget_set_no_show_all(label, TRUE);
      gtk_widget_hide(label);
      audio_tabs = gtk_notebook_new();
      gtk_widget_add_events(audio_tabs, GDK_BUTTON_PRESS_MASK);
      g_signal_connect(audio_tabs, "button-press-event", G_CALLBACK(patchbay_disabled_tab_press), NULL);
      gtk_box_pack_start(GTK_BOX(graph_content), audio_tabs, TRUE, TRUE, 0);
      g_signal_connect_after(audio_tabs, "switch-page", G_CALLBACK(patchbay_subpage_changed), NULL);
      GtkWidget *routing_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
      gtk_style_context_add_class(gtk_widget_get_style_context(routing_page), "rr-routing-page");
      static gboolean routing_css_installed = FALSE;

      if (!routing_css_installed) {
         routing_css_installed = TRUE;
         GtkCssProvider *css = gtk_css_provider_new();
         gtk_css_provider_load_from_data(css,
                                         ".rr-routing-page button, .rr-routing-page checkbutton,"
                                         " .rr-routing-page radiobutton { min-height: 24px;"
                                         " min-width: 24px; padding: 1px 4px; margin: 0; }"
                                         ".rr-routing-page flowboxchild { padding: 0; margin: 0; }"
                                         ".rr-routing-page combobox button { min-height: 24px; padding: 0 3px; }",
                                         -1, NULL);
         GdkScreen *screen = gdk_screen_get_default();

         if (screen) {
            gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
         }
         g_object_unref(css);
      }
      gtk_notebook_append_page(GTK_NOTEBOOK(audio_tabs), routing_page, gtk_label_new("Routing"));
      gtk_notebook_append_page(GTK_NOTEBOOK(audio_tabs), gtk_server_routing_page(), gtk_label_new("Srv Routing"));
      gtk_notebook_append_page(GTK_NOTEBOOK(audio_tabs), pipeline_page_new(), gtk_label_new("Pipelines"));
      gtk_notebook_append_page(GTK_NOTEBOOK(audio_tabs), gtk_server_pipelines_page(), gtk_label_new("Srv Pipelines"));
      patchbay_server_tabs_update();
      GtkWidget *profiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
      graph_profiles = gtk_combo_box_text_new_with_entry();
      g_signal_connect(graph_profile_entry(), "changed", G_CALLBACK(graph_profile_entry_changed), NULL);
      /* A profile selector is a compact control, not a text field that
       * should consume the entire routing width. */
      gtk_widget_set_hexpand(graph_profiles, FALSE);
      gtk_widget_set_size_request(graph_profiles, 230, -1);
      gtk_widget_set_tooltip_text(graph_profiles, "***AUTO*** is live routing; edit a link to start a New Preset, or choose a saved preset");
      gtk_box_pack_start(GTK_BOX(profiles), graph_profiles, FALSE, FALSE, 0);
      GtkWidget *load = gtk_button_new_with_label("Load");
      GtkWidget *save = gtk_button_new_with_label("Save");
      GtkWidget *remove = gtk_button_new_with_label("Remove");
      GtkWidget *layout_export = gtk_button_new_with_label("Export Layout");
      GtkWidget *layout_import = gtk_button_new_with_label("Import Layout");
      g_signal_connect(layout_export, "clicked", G_CALLBACK(routing_layout_export_file), NULL);
      g_signal_connect(layout_import, "clicked", G_CALLBACK(routing_layout_import_file), NULL);
      graph_profile_load_button = load;
      graph_profile_save_button = save;
      graph_profile_remove_button = remove;
      gtk_widget_set_tooltip_text(load, "Apply the selected profile's stream routes");
      gtk_widget_set_tooltip_text(save, "Save the current routes; replacing an existing preset requires confirmation");
      gtk_widget_set_tooltip_text(remove, "Delete the selected saved profile (confirmation required)");
      g_signal_connect(load, "clicked", G_CALLBACK(graph_profile_load), NULL);
      g_signal_connect(save, "clicked", G_CALLBACK(graph_profile_save), NULL);
      g_signal_connect(remove, "clicked", G_CALLBACK(graph_profile_remove), NULL);
      gtk_box_pack_start(GTK_BOX(profiles), load, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(profiles), save, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(profiles), remove, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(profiles), layout_export, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(profiles), layout_import, FALSE, FALSE, 0);

      routing_marks_ensure();
      /* A separate wrapping row keeps the preset selector usable and prevents a growing toolbar from setting the window's minimum width. */
      GtkWidget *tools = rr_gtk_graph_toolbar_new();
      char *annotations_visible = rrclient_database_setting_get("audio.graph.annotation-tools-visible");
      routing_annotation_tools_visible = !annotations_visible || strcmp(annotations_visible, "false");
      g_free(annotations_visible);
      /* FlowBox children are created above; hide after show-all below. */
      GtkWidget *auto_layout = gtk_button_new_with_label("AUTO");
      gtk_widget_set_tooltip_text(auto_layout, "Auto-arrange by wire topology in non-overlapping, wrapped columns; reset saved positions");
      g_signal_connect(auto_layout, "clicked", G_CALLBACK(routing_auto_layout_clicked), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), auto_layout, -1);
      /* Advanced graph appearance controls belong in one compact gear.
       * The popup retains native keyboard/touch controls and the old keys. */
      char *saved_snap = rrclient_database_setting_get(GRAPH_SNAP_KEY);
      graph_snap_enabled = saved_snap && (!g_ascii_strcasecmp(saved_snap, "true") || !strcmp(saved_snap, "1"));
      g_free(saved_snap);
      routing_auto_placement_enabled = routing_saved_visible(GRAPH_AUTO_PLACE_KEY);
      routing_controls_visible = routing_saved_visible("audio.graph.show-controls");
      routing_effects_visible = routing_saved_visible("audio.graph.show-effects");
      routing_modems_visible = routing_saved_visible("audio.graph.show-modems");
      routing_logic_visible = routing_saved_visible("audio.graph.show-logic");
      routing_show_inactive_blocks = routing_saved_visible(GRAPH_SHOW_INACTIVE_KEY);

      GtkWidget *gear = gtk_menu_button_new();
      GtkWidget *gear_icon = gtk_image_new_from_icon_name("preferences-system-symbolic", GTK_ICON_SIZE_BUTTON);
      gtk_button_set_image(GTK_BUTTON(gear), gear_icon);
      gtk_widget_set_tooltip_text(gear, "Patchbay settings, snapping and block visibility");
      GtkWidget *settings = gtk_popover_new(gear);
      GtkWidget *settings_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
      gtk_container_set_border_width(GTK_CONTAINER(settings_box), 6);
      GtkWidget *settings_grid = gtk_grid_new();
      gtk_grid_set_row_spacing(GTK_GRID(settings_grid), 3);
      gtk_grid_set_column_spacing(GTK_GRID(settings_grid), 6);
      GtkWidget *connection_label = gtk_label_new("Connect");
      gtk_widget_set_tooltip_text(connection_label, "Connection snap tolerance, 0.5× precise to 3× loose");
      gtk_grid_attach(GTK_GRID(settings_grid), connection_label, 0, 0, 1, 1);
      GtkWidget *connection_loose = gtk_spin_button_new_with_range(.5, 3., .25);
      gtk_spin_button_set_digits(GTK_SPIN_BUTTON(connection_loose), 2);
      char *saved_loose = rrclient_database_setting_get(GRAPH_CONNECTION_LOOSENESS_KEY);
      graph_connection_looseness = saved_loose ? CLAMP(g_ascii_strtod(saved_loose, NULL), .5, 3.) : 1.;
      g_free(saved_loose);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(connection_loose), graph_connection_looseness);
      rr_logic_canvas_set_snap_distance(16. * graph_connection_looseness);
      gtk_widget_set_tooltip_text(connection_loose, "How close a dragged wire must be to a compatible pin (× normal snap distance)");
      g_signal_connect(connection_loose, "value-changed", G_CALLBACK(routing_connection_looseness_changed), NULL);
      gtk_grid_attach(GTK_GRID(settings_grid), connection_loose, 1, 0, 1, 1);

      gtk_box_pack_start(GTK_BOX(settings_box), settings_grid, FALSE, FALSE, 0);
      double block_shadow_size, block_shadow_offset, wire_shadow_size, wire_shadow_offset;
      rr_gtk_routing_shadows_get(&block_shadow_size, &block_shadow_offset,
                                 &wire_shadow_size, &wire_shadow_offset);
      rrui_gtk_patch_wire_settings_t wire_controls = rrui_gtk_patch_wire_settings(
         settings_box, rr_gtk_routing_wire_sag_get(), gtk_patchbay_wire_knob_visible(),
         block_shadow_size, block_shadow_offset, wire_shadow_size, wire_shadow_offset,
         rr_gtk_routing_shadows_enabled_get());
      routing_shadow_enabled = wire_controls.shadows_enabled;
      g_object_add_weak_pointer(G_OBJECT(wire_controls.shadows_enabled), (gpointer *)&routing_shadow_enabled);
      g_signal_connect(wire_controls.shadows_enabled, "toggled", G_CALLBACK(routing_shadows_enabled_toggled), NULL);
      routing_wire_sag_spin = wire_controls.sag;
      g_object_add_weak_pointer(G_OBJECT(wire_controls.sag), (gpointer *)&routing_wire_sag_spin);
      routing_wire_sag_handler = g_signal_connect(wire_controls.sag, "value-changed", G_CALLBACK(routing_wire_sag_changed), NULL);
      g_signal_connect(wire_controls.knob, "toggled", G_CALLBACK(routing_wire_knob_toggled), NULL);
      GtkWidget *shadow_inputs[4] = {
         wire_controls.block_size, wire_controls.block_offset,
         wire_controls.wire_size, wire_controls.wire_offset
      };
      for (guint i = 0; i < G_N_ELEMENTS(shadow_inputs); i++) {
         routing_shadow_spins[i] = shadow_inputs[i];
         g_object_add_weak_pointer(G_OBJECT(shadow_inputs[i]), (gpointer *)&routing_shadow_spins[i]);
         g_signal_connect(shadow_inputs[i], "value-changed", G_CALLBACK(routing_shadow_changed), NULL);
      }

      routing_auto_highlight_enabled = rr_gtk_routing_auto_highlight_get();
      GtkWidget *highlight_check = gtk_check_button_new_with_label("Highlight cables of selected block");
      routing_auto_highlight_checkbox = highlight_check;
      g_object_add_weak_pointer(G_OBJECT(highlight_check), (gpointer *)&routing_auto_highlight_checkbox);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(highlight_check), routing_auto_highlight_enabled);
      gtk_widget_set_tooltip_text(highlight_check, "Temporarily brighten directly connected wires when exactly one "
                                                   "block is selected. Multi-select stays manual via Wires > Highlight.");
      g_signal_connect(highlight_check, "toggled", G_CALLBACK(routing_auto_highlight_changed), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), highlight_check, FALSE, FALSE, 0);
      GtkWidget *inactive_check = gtk_check_button_new_with_label(RRUI_PATCH_SHOW_INACTIVE_LABEL);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(inactive_check), routing_show_inactive_blocks);
      gtk_widget_set_tooltip_text(inactive_check, RRUI_PATCH_SHOW_INACTIVE_HELP);
      g_signal_connect(inactive_check, "toggled", G_CALLBACK(routing_show_inactive_toggled), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), inactive_check, FALSE, FALSE, 0);
      /* Rackbay is a view, not a separate audio/control graph. */
      char *rack_saved = rrclient_database_setting_get("audio.graph.rackbay-view");
      gboolean saved_rackbay = rack_saved && !strcmp(rack_saved, "1");
      g_free(rack_saved);
      routing_rackbay_apply(saved_rackbay, FALSE);
      GtkWidget *rack_toggle = gtk_check_button_new_with_label("Rackbay view?");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(rack_toggle), routing_rackbay_view);
      gtk_widget_set_tooltip_text(rack_toggle, "Eurorack-inspired view; same live blocks, wires and pin permissions");
      g_signal_connect(rack_toggle, "toggled", G_CALLBACK(routing_rackbay_changed), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), rack_toggle, FALSE, FALSE, 0);
      routing_autopan_settings_ui(settings_box);
      GtkWidget *autoplace = gtk_check_button_new_with_label("Automatically place newly discovered blocks");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autoplace), routing_auto_placement_enabled);
      gtk_widget_set_tooltip_text(autoplace, "When off, new blocks are not rearranged automatically. AUTO still works on demand.");
      g_signal_connect(autoplace, "toggled", G_CALLBACK(routing_auto_placement_changed), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), autoplace, FALSE, FALSE, 0);
      GtkWidget *autoplumb = gtk_check_button_new_with_label("Auto-plumb");
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autoplumb), routing_auto_plumb());
      gtk_widget_set_tooltip_text(autoplumb, "Automatically connect new sources; existing and manual patches are unaffected");
      g_signal_connect(autoplumb, "toggled", G_CALLBACK(routing_auto_plumb_changed), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), autoplumb, FALSE, FALSE, 0);
      GtkWidget *clear_graph = gtk_button_new_with_label("Clear");
      g_signal_connect(clear_graph, "clicked", G_CALLBACK(routing_clear_graph_clicked), NULL);
      gtk_box_pack_start(GTK_BOX(settings_box), clear_graph, FALSE, FALSE, 0);

      GtkWidget *visibility_button = gtk_menu_button_new();
      gtk_button_set_label(GTK_BUTTON(visibility_button), "Hide / Show ▸");
      GtkWidget *visibility_popover = gtk_popover_new(visibility_button);
      GtkWidget *visibility_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      gtk_container_set_border_width(GTK_CONTAINER(visibility_box), 5);
      const char *visibility_labels[4] = {"Controls", "LV2 effects", "Modems", "Logic gates"};
      const gboolean visibility_active[4] = {routing_controls_visible, routing_effects_visible, routing_modems_visible, routing_logic_visible};
      for (int idx = 0; idx < 4; idx++) {
         GtkWidget *check = gtk_check_button_new_with_label(visibility_labels[idx]);
         gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), visibility_active[idx]);
         g_signal_connect(check, "toggled", G_CALLBACK(routing_visibility_checkbox_toggled), GINT_TO_POINTER(idx + 1));
         gtk_box_pack_start(GTK_BOX(visibility_box), check, FALSE, FALSE, 0);
      }
      GtkWidget *restore_hidden = gtk_button_new_with_label("Restore hidden controls");
      g_signal_connect(restore_hidden, "clicked", G_CALLBACK(routing_compact_hidden_menu), NULL);
      gtk_box_pack_start(GTK_BOX(visibility_box), restore_hidden, FALSE, FALSE, 0);
      gtk_container_add(GTK_CONTAINER(visibility_popover), visibility_box);
      gtk_widget_show_all(visibility_box);
      gtk_menu_button_set_popover(GTK_MENU_BUTTON(visibility_button), visibility_popover);
      gtk_box_pack_start(GTK_BOX(settings_box), visibility_button, FALSE, FALSE, 0);

      gtk_container_add(GTK_CONTAINER(settings), settings_box);
      gtk_widget_show_all(settings_box);
      gtk_menu_button_set_popover(GTK_MENU_BUTTON(gear), settings);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), gear, -1);
      rrui_gtk_patch_history_controls_t history_controls = rrui_gtk_patch_history_controls(
         GTK_FLOW_BOX(tools), G_CALLBACK(routing_history_clicked),
         G_CALLBACK(routing_history_clicked), NULL);
      routing_history_undo_button = history_controls.undo;
      routing_history_redo_button = history_controls.redo;
      g_object_add_weak_pointer(G_OBJECT(history_controls.undo), (gpointer *)&routing_history_undo_button);
      g_object_add_weak_pointer(G_OBJECT(history_controls.redo), (gpointer *)&routing_history_redo_button);
      gtk_widget_set_tooltip_text(history_controls.undo,
         "Undo local logic graph or annotation edit (Ctrl+Z); PCM/device changes excluded.");
      gtk_widget_set_tooltip_text(history_controls.redo,
         "Redo local logic graph or annotation edit (Ctrl+Shift+Z); PCM/device changes excluded.");
      if (!routing_logic_history_ready) {
         rrui_patch_history_init(&routing_logic_history, 64);
         routing_logic_history_ready = TRUE;
         gchar *baseline = rr_logic_export();
         rrui_patch_history_reset(&routing_logic_history, baseline);
         g_free(baseline);
         routing_logic_history_source = g_timeout_add(250, routing_logic_history_tick, NULL);
      }
      routing_history_refresh();
      GtkWidget *history_button = gtk_button_new_with_label("History");
      gtk_widget_set_tooltip_text(history_button, "Browse local graph undo and redo history");
      g_signal_connect(history_button, "clicked", G_CALLBACK(routing_history_show), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), history_button, -1);
      GtkWidget *add_button = gtk_button_new_with_label("Add");
      gtk_widget_set_tooltip_text(add_button, "Add controls, effects, modems and gates (same menu as right-click on empty patchbay space)");
      g_signal_connect(add_button, "clicked", G_CALLBACK(routing_toolbar_add_clicked), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), add_button, -1);
      GtkWidget *refresh_button = gtk_button_new_with_label("Refresh");
      gtk_widget_set_tooltip_text(refresh_button, "Reload routing from live core and immediately prune deleted or stale graph blocks");
      g_signal_connect(refresh_button, "clicked", G_CALLBACK(routing_refresh_clicked), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), refresh_button, -1);
      /* One page selector partitions PCM, logic, serial and annotations.
       * Only paired trunks may intentionally link separate pages. */
      routing_logic_pages_combo = gtk_combo_box_text_new();
      gtk_widget_set_tooltip_text(routing_logic_pages_combo, "Patchbay page (blocks, wires and annotations are page-local)");
      routing_page_view_restore(rr_logic_canvas_get_page());
      routing_logic_page_fill(rr_logic_canvas_get_page());
      g_signal_connect(routing_logic_pages_combo, "changed", G_CALLBACK(routing_logic_page_changed), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), routing_logic_pages_combo, -1);
      GtkWidget *new_page = gtk_button_new_with_label("+ Page");
      g_signal_connect(new_page, "clicked", G_CALLBACK(routing_logic_page_edit), GINT_TO_POINTER(1));
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), new_page, -1);
      GtkWidget *edit_page = gtk_button_new_with_label("Edit Page");
      g_signal_connect(edit_page, "clicked", G_CALLBACK(routing_logic_page_edit), NULL);
      gtk_flow_box_insert(GTK_FLOW_BOX(tools), edit_page, -1);
      /* The actions stay at the front of the same wrapping toolbar.
       * Annotation buttons follow with icon AND caption; hiding drawing
       * tools never hides Add/Refresh/Settings/Auto. */
      /* Drawing tools now live under Add > Annotations, preserving canvas height. */
      gtk_box_pack_start(GTK_BOX(routing_page), profiles, FALSE, FALSE, 0);
      gtk_box_pack_start(GTK_BOX(routing_page), tools, FALSE, FALSE, 0);

      graph_profile_refresh(NULL);
      /* Routing gesture help is available on the toolbar tooltip, without consuming another full-height line above the canvas. */
      GtkWidget *scroller = gtk_scrolled_window_new(NULL, NULL);
      /* The graph has its own Cairo zoom. Never scale its viewport size request through the generic widget wrapper as well. */
      g_object_set_data(G_OBJECT(scroller), "rr-scale-exempt", GINT_TO_POINTER(1));
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_NEVER);
      graph_canvas = gtk_drawing_area_new();
      rr_logic_canvas_init(routing_logic_source_position, routing_logic_attach_onair, graph_canvas);
      soundboard_trigger_restore();
      gtk_soundboard_restore_enabled();
      if (!soundboard_trigger_timer) {
         soundboard_trigger_timer = g_timeout_add(60, soundboard_trigger_poll, NULL);
      }
      rr_logic_canvas_set_selected_cb(routing_logic_selected, NULL);
      gtk_widget_set_can_focus(graph_canvas, TRUE);
      routing_hotkeys_register();
   g_signal_connect(graph_canvas, "key-press-event", G_CALLBACK(routing_marks_key), NULL);
      gtk_widget_set_size_request(graph_canvas, 1, 1);
      gtk_widget_set_has_tooltip(graph_canvas, TRUE);
      gtk_widget_set_tooltip_text(tools, "Ctrl+Shift+A selects all blocks; drag any selected block to move the entire layout. "
                                         "Shift-drag selects enclosed blocks; Ctrl+Shift adds. Middle/Alt-drag pans; wheel zooms. "
                                         "Double-click trim resets to 0 dB.");
      g_signal_connect(graph_canvas, "query-tooltip", G_CALLBACK(routing_graph_tooltip), NULL);
      gtk_widget_set_hexpand(graph_canvas, TRUE);
      gtk_widget_set_vexpand(graph_canvas, TRUE);
      g_object_set_data(G_OBJECT(graph_canvas), "rr-scale-exempt", GINT_TO_POINTER(1));
      gtk_widget_set_size_request(scroller, 320, 240);
      gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroller), 240);
      gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroller), 160);
      gtk_widget_set_hexpand(scroller, TRUE);
      gtk_widget_set_vexpand(scroller, TRUE);
      graph_canvas_update_size();
      gtk_container_add(GTK_CONTAINER(scroller), graph_canvas);
      gtk_box_pack_start(GTK_BOX(routing_page), scroller, TRUE, TRUE, 0);
      /* Bottom-right, immediately above the tab strip; finger-sized targets. */
      rrui_gtk_patch_zoom_bar_t zoom = rrui_gtk_patch_zoom_bar_new(
          graph_wheel_zoom, G_CALLBACK(routing_zoom_step),
          G_CALLBACK(routing_zoom_reset_clicked),
          G_CALLBACK(routing_zoom_slider_changed), NULL);
       routing_zoom_slider = zoom.slider;
       gtk_box_pack_start(GTK_BOX(routing_page),zoom.bar,FALSE,FALSE,0);

      gtk_widget_add_events(graph_canvas, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_ENTER_NOTIFY_MASK |
                                             GDK_LEAVE_NOTIFY_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_TOUCH_MASK);
      GtkGesture *long_press = gtk_gesture_long_press_new(graph_canvas);
      gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(long_press), FALSE);
      g_signal_connect(long_press, "pressed", G_CALLBACK(routing_touch_long_pressed), NULL);
      g_object_set_data_full(G_OBJECT(graph_canvas), "rr-touch-long-press", long_press, g_object_unref);
      g_signal_connect(graph_canvas, "scroll-event", G_CALLBACK(routing_graph_scroll), NULL);
      g_signal_connect(graph_canvas, "button-press-event", G_CALLBACK(routing_graph_clicked), NULL);
      g_signal_connect(graph_canvas, "motion-notify-event", G_CALLBACK(routing_graph_motion), NULL);
      g_signal_connect(graph_canvas, "leave-notify-event", G_CALLBACK(routing_autopan_leave), NULL);
      g_signal_connect(graph_canvas, "destroy", G_CALLBACK(routing_autopan_canvas_destroy), NULL);
      g_signal_connect(graph_canvas, "button-release-event", G_CALLBACK(routing_graph_released), NULL);
      g_signal_connect(graph_canvas, "draw", G_CALLBACK(routing_graph_draw), NULL);
   }
   gtk_widget_show_all(graph_page);
   gtk_notebook_set_current_page(book, gtk_notebook_page_num(book, graph_page));
   gtk_script_gui_patchbay_update();

   if (!onair_restored) {
      onair_restore();
      onair_restored = TRUE;
   }

   if (onair_visible && !onair_panel) {
      onair_panel_ensure(FALSE);
   }
   routing_serial_refresh();

   if (!onair_token) {
      onair_token = event_on_message_domain_token(RRCLIENT_ROUTING_PTT_SIGNAL, onair_ptt_event, NULL, "gtk");
   }

   if (!onair_disconnect_token) {
      onair_disconnect_token = event_on_domain_token("disconnected", onair_connection_lost, NULL, "gtk");
   }

   if (!routing_modem_result_token) {
      routing_modem_result_token = event_on_message_domain_token(RR_LOCAL_MODEM_RESULT, routing_modem_snapshot_received, NULL, "gtk");
   }
   rr_local_modem_request_t modem_req = {.action = RR_LOCAL_MODEM_SNAPSHOT};
   rr_local_modem_request(&modem_req);

   if (!routing_serial_result_token) {
      routing_serial_result_token = event_on_message_domain_token(RR_SERCOM_VRIG_BIND_RESULT, routing_serial_result, NULL, "gtk");
   }
   if (!routing_serial_wire_token) {
      routing_serial_wire_token = event_on_message_domain_token(RR_SERCOM_SERIAL_WIRE_RESULT, routing_serial_wire_result, NULL, "gtk");
   }
   routing_queue(); /* Request an up-to-date core graph, not a stale UI cache. */

   if (graph_canvas) {
      gtk_widget_queue_draw(graph_canvas);
   }
}

void gtk_audio_graph_present_pipeline(const char *pipeline_id) {
   gtk_audio_graph_present();

   if (!audio_tabs) {
      return;
   }
#ifdef RR_HAVE_GSTREAMER

   if (pipeline_id && pipeline_editor_widget) {
      rr_pipeline_editor_select(pipeline_editor_widget, pipeline_id);
   }
#else
   (void)pipeline_id;
#endif
   gtk_notebook_set_current_page(GTK_NOTEBOOK(audio_tabs), 1);
}

static void routing_snapshot_event(const rr_event_message_t *message, void *unused) {
   (void)unused;

   if (!message || !message->payload || message->length < sizeof(rr_audio_stream_snapshot_t)) {
      return;
   }
   const rr_audio_stream_snapshot_t *snapshot = message->payload;

   if (snapshot->count > 128 || message->length != sizeof(*snapshot) + (size_t)snapshot->count * sizeof(struct rrclient_rx_stream)) {
      return;
   }
   g_free(routing_rx_snapshot);
   routing_rx_snapshot = g_malloc(message->length);
   memcpy(routing_rx_snapshot, snapshot, message->length);
   routing_serial_refresh();
   graph_canvas_update_size();
   snapshot_waiting = false;
   snapshot_sent_at = 0;
}

/* A request can be sent before audio_init() installs the core handler. Never let that leave the routing panel permanently waiting for a reply. */
static void routing_force_refresh(void) {
   /* Refresh runtime observations, but never silently forget saved offline
    * blocks or their intended connections. */
   routing_effect_refresh();
   routing_queue();
}
static void routing_queue(void) {
   if (snapshot_waiting && g_get_monotonic_time() - snapshot_sent_at < G_USEC_PER_SEC) {
      return;
   }
   snapshot_waiting = true;
   snapshot_sent_at = g_get_monotonic_time();
   const guint8 request_marker = 1;
   rr_event_message_t request = {.name = RRCLIENT_AUDIO_SNAPSHOT_REQUEST, .payload = &request_marker, .length = sizeof(request_marker)};
   event_emit_message(&request);
}

static gboolean routing_watchdog(gpointer unused) {
   (void)unused;
   patchbay_server_tabs_update();
   static gint64 last_request;
   const gint64 now = g_get_monotonic_time();
   gboolean speech_active = FALSE;
   /* Short VAD confidence bursts are invisible at the normal 1.5-second
    * topology poll rate. Poll more frequently only while a speech
    * detector is present and the graph is actually displayed. */
   if (graph_page && gtk_widget_get_mapped(graph_page)) {
      for (unsigned slot = 1; slot <= RR_AUDIO_UTILITY_MAX; slot++) {
         rr_audio_utility_info_t info;
         if (rr_audio_utility_get(slot, &info) && info.kind == 'V') {
            speech_active = TRUE;
            break;
         }
      }
   }
   const gint64 interval = speech_active ? 250000 : 1500000;
   if (now - last_request >= interval && ((graph_page && gtk_widget_get_mapped(graph_page)) || snapshot_waiting)) {
      last_request = now;
      routing_queue();
   }
   return G_SOURCE_CONTINUE;
}

/* Local RX playback gain, separate from per-ear routing and rig speaker volume. */
static void routing_rx_gain_changed(GtkRange *range, gpointer unused) {
   (void)unused;
   audio_request_rx_volume((int)gtk_range_get_value(range));
}

static void routing_volume_changed(GtkRange *range, gpointer user) {
   if (volume_updating) {
      return;
   }
   unsigned ear = GPOINTER_TO_UINT(user);
   int percent = (int)gtk_range_get_value(range);
   audio_request_rx_channel_volume(ear, percent);

   if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(split_rx))) {
      volume_updating = true;
      gtk_range_set_value(GTK_RANGE(ear_volume[1 - ear]), percent);
      audio_request_rx_channel_volume(1 - ear, percent);
      volume_updating = false;
   }
}

static void routing_changed(GtkWidget *widget, gpointer unused) {
   (void)widget;
   (void)unused;
   gboolean locked = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(split_rx));

   if (locked) {
      volume_updating = true;
      int percent = (int)gtk_range_get_value(GTK_RANGE(ear_volume[0]));
      gtk_range_set_value(GTK_RANGE(ear_volume[1]), percent);
      audio_request_rx_channel_volume(1, percent);
      volume_updating = false;
   }
}

static void routing_live_changed(const char *event, const char *data, rrconn_t *connection, void *unused) {
   (void)event;
   (void)data;
   (void)connection;
   (void)unused;

   soundboard_trigger_restore();
   /* Refresh the GUI-owned control-port catalog after a worker is added, removed or rebound. Only view metadata is inspected on GTK. */
   if (graph_page && graph_canvas && gtk_widget_get_mapped(graph_page)) {
      routing_effect_refresh();
      routing_queue();
   }
}

static void routing_show_event(const char *event, const char *data, rrconn_t *connection, void *context) {
   (void)event;
   (void)data;
   (void)connection;
   (void)context;

   if (routing_panel) {
      rr_floating_panel_restore(routing_panel);
      rr_floating_panel_show(routing_panel);
      routing_queue();
   }
}

/* Borrow the existing controls for a transient popup. No duplicate audio
 * controls or changes to persisted dock/visibility state. */
static void volume_popup_closed(GtkPopover *popover, gpointer unused) {
   (void)unused;
   if (volume_grid && routing_body && gtk_widget_get_parent(volume_grid) == GTK_WIDGET(popover)) {
      g_object_ref(volume_grid);
      gtk_container_remove(GTK_CONTAINER(popover), volume_grid);
      gtk_box_pack_start(GTK_BOX(routing_body), volume_grid, FALSE, FALSE, 0);
      g_object_unref(volume_grid);
   }
   if (volume_popover == GTK_WIDGET(popover)) {
      volume_popover = NULL;
   }
   gtk_widget_destroy(GTK_WIDGET(popover));
}

void gtk_volume_toggle_at(GtkWidget *anchor) {
   if (!routing_panel || !volume_grid) {
      return;
   }
   if (volume_popover) {
      gtk_popover_popdown(GTK_POPOVER(volume_popover));
      return;
   }
   if (!rr_floating_panels_hidden(RR_FLOATING_HIDE_TAB)) {
      gtk_volume_toggle();
      return;
   }
   volume_popover = gtk_popover_new(anchor);
   gtk_popover_set_position(GTK_POPOVER(volume_popover), GTK_POS_TOP);
   gtk_popover_set_modal(GTK_POPOVER(volume_popover), TRUE);
   g_signal_connect(volume_popover, "closed", G_CALLBACK(volume_popup_closed), NULL);
   g_object_ref(volume_grid);
   gtk_container_remove(GTK_CONTAINER(routing_body), volume_grid);
   gtk_container_add(GTK_CONTAINER(volume_popover), volume_grid);
   g_object_unref(volume_grid);
   gtk_widget_show_all(volume_popover);
   gtk_popover_popup(GTK_POPOVER(volume_popover));
}

void gtk_volume_toggle(void) {
   if (!routing_panel || !routing_window) {
      return;
   }

   if (gtk_widget_get_visible(routing_window)) {
      rr_floating_panel_hide(routing_panel);
   } else {
      rr_floating_panel_restore(routing_panel);
      rr_floating_panel_show(routing_panel);
   }
}

void gtk_audio_routing_init(void) {
   if (routing_window) {
      return;
   }

   if (!main_window || !GTK_IS_BIN(main_window)) {
      return;
   }
   /* Put a floating panel *inside* the existing main window, preserving its notebook and all shortcut/focus handling. */
   GtkWidget *content = gtk_bin_get_child(GTK_BIN(main_window));

   if (!content) {
      return;
   }
   g_object_ref(content);
   gtk_container_remove(GTK_CONTAINER(main_window), content);
   routing_overlay = gtk_overlay_new();
   gtk_container_add(GTK_CONTAINER(routing_overlay), content);
   g_object_unref(content);
   gtk_container_add(GTK_CONTAINER(main_window), routing_overlay);
   routing_panel = rr_floating_panel_new(GTK_OVERLAY(routing_overlay), GTK_NOTEBOOK(main_notebook), "Volume", "Volume");

   if (!routing_panel) {
      return;
   }
   rr_floating_panel_set_closable(routing_panel, FALSE);
   /* Volume is a compact control, not a resizable workspace. Ignore old
    * saved dimensions, retain placement/zoom and follow natural content. */
   rr_floating_panel_set_content_sized(routing_panel);
   routing_window = rr_floating_panel_widget(routing_panel);
   routing_body = rr_floating_panel_body(routing_panel);
   /* Three compact horizontal faders avoid the tall two-column vertical mixer layout. All existing control callbacks and DB keys stay intact. */
   GtkWidget *grid = gtk_grid_new();
   gtk_container_set_border_width(GTK_CONTAINER(grid), 2);
   gtk_grid_set_row_spacing(GTK_GRID(grid), 1);
   gtk_grid_set_column_spacing(GTK_GRID(grid), 5);
   /* A compact control grid: its own preferred width is authoritative.
    * Centering within an expanding parent made zoom appear to shrink only
    * the sliders while the panel remained full-width. */
   gtk_widget_set_hexpand(grid, FALSE);
   gtk_widget_set_vexpand(grid, FALSE);
   gtk_widget_set_halign(grid, GTK_ALIGN_START);
   gtk_widget_set_valign(grid, GTK_ALIGN_START);
   gtk_box_pack_start(GTK_BOX(routing_body), grid, FALSE, FALSE, 0);
   volume_grid = grid;

   for (unsigned ear = 0; ear < 2; ear++) {
      GtkWidget *label = gtk_label_new(ear ? "R" : "L");
      gtk_widget_set_halign(label, GTK_ALIGN_END);
      gtk_grid_attach(GTK_GRID(grid), label, 0, ear, 1, 1);
      ear_volume[ear] = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
      gtk_scale_set_draw_value(GTK_SCALE(ear_volume[ear]), FALSE);
      gtk_widget_set_size_request(ear_volume[ear], 112, -1);
      gtk_widget_set_hexpand(ear_volume[ear], FALSE);
      gtk_widget_set_tooltip_text(ear_volume[ear], ear ? "Right playback volume" : "Left playback volume");
      gtk_range_set_value(GTK_RANGE(ear_volume[ear]), CLAMP(cfg_get_int(ear ? "audio.volume.rx.right" : "audio.volume.rx.left", 100), 0, 100));
      gtk_grid_attach(GTK_GRID(grid), ear_volume[ear], 1, ear, 1, 1);
      g_signal_connect(ear_volume[ear], "value-changed", G_CALLBACK(routing_volume_changed), GUINT_TO_POINTER(ear));
   }

   /* RX Gain controls the fwdsp playback sink, not the rig speaker level. */
   GtkWidget *gain_label = gtk_label_new("Gain");
   gtk_widget_set_halign(gain_label, GTK_ALIGN_END);
   gtk_widget_set_tooltip_text(gain_label, "RX playback gain (fwdsp)");
   gtk_grid_attach(GTK_GRID(grid), gain_label, 0, 2, 1, 1);
   rx_vol_slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
   gtk_scale_set_draw_value(GTK_SCALE(rx_vol_slider), FALSE);
   gtk_widget_set_size_request(rx_vol_slider, 112, -1);
   gtk_widget_set_hexpand(rx_vol_slider, FALSE);
   gtk_widget_set_tooltip_text(rx_vol_slider, "Client RX playback gain (independent of rig speaker volume)");
   gtk_range_set_value(GTK_RANGE(rx_vol_slider), CLAMP(cfg_get_int("audio.volume.rx", 30), 0, 100));
   g_signal_connect(rx_vol_slider, "value-changed", G_CALLBACK(routing_rx_gain_changed), NULL);
   gtk_grid_attach(GTK_GRID(grid), rx_vol_slider, 1, 2, 1, 1);

   split_rx = gtk_check_button_new_with_label("Link L/R");
   gtk_widget_set_halign(split_rx, GTK_ALIGN_CENTER);
   gtk_widget_set_tooltip_text(split_rx, "Lock left and right playback volumes together, or adjust independently");
   gtk_grid_attach(GTK_GRID(grid), split_rx, 0, 3, 2, 1);
   g_signal_connect(split_rx, "toggled", G_CALLBACK(routing_changed), NULL);

   /* Start linked, preserving the previous non-split default. */
   gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(split_rx), TRUE);

   gtk_widget_show_all(routing_overlay);
   rr_floating_panel_hide(routing_panel);
   show_token = event_on_domain_token("client.audio.routing.show", routing_show_event, NULL, "gtk");
   snapshot_token = event_on_message_domain_token(RRCLIENT_AUDIO_SNAPSHOT_RESULT, routing_snapshot_event, NULL, "gtk");
   graph_token = event_on_message_domain_token(RRCLIENT_AUDIO_GRAPH_RESULT, routing_graph_snapshot_event, NULL, "gtk");
   routing_rackbay_token = event_on_domain_token("client.rackbay.updated", routing_rackbay_updated, NULL, "gtk");
   routes_token = event_on_domain_token("client.audio.route.changed", routing_live_changed, NULL, "gtk");
   listener_open_token = event_on_message_domain_token("client.audio.utility.open", routing_listener_open_event, NULL, "gtk");
   routing_watchdog_source = g_timeout_add(250, routing_watchdog, NULL);
   routing_queue();
   routing_compact_restore();
   routing_effect_refresh();
}

void gtk_audio_routing_shutdown(void) {
   rrui_gtk_history_close(&routing_history_window);
   if (routing_watchdog_source) {
      g_source_remove(routing_watchdog_source);
      routing_watchdog_source = 0;
   }
   if (routing_logic_history_source) {
      g_source_remove(routing_logic_history_source);
      routing_logic_history_source = 0;
   }
   if (routing_logic_history_ready) {
      rrui_patch_history_clear(&routing_logic_history);
      routing_logic_history_ready = FALSE;
   }

   if (graph_token) {
      event_off_token(graph_token);
      graph_token = 0;
   }
   if (routing_rackbay_token) {
      event_off_token(routing_rackbay_token);
      routing_rackbay_token = 0;
   }
   g_clear_pointer(&routing_rackbay_templates, g_ptr_array_unref);

   if (routes_token) {
      event_off_token(routes_token);
      routes_token = 0;
   }
   if (listener_open_token) {
      event_off_token(listener_open_token);
      listener_open_token = 0;
   }
   g_clear_pointer(&graph_snapshot, g_free);
   if (routing_trunk_graph) {
      routing_trunks_save();
      rrs_patch_graph_free(routing_trunk_graph);
      routing_trunk_graph = NULL;
      g_clear_pointer(&routing_trunk_wires, g_ptr_array_unref);
   }
   routing_trunk_drag[0] = routing_trunk_selected[0] = 0;
   g_clear_pointer(&routing_block_pages, g_hash_table_destroy);
   routing_control_drag_index = -1;

   if (routing_marks) {
      rr_marks_free(routing_marks);
      routing_marks = NULL;
   }

   if (routing_rackbay_view) {
      graph_rack_positions = graph_positions;
   } else {
      graph_patch_positions = graph_positions;
   }
   graph_positions = NULL;
   g_clear_pointer(&graph_patch_positions, g_hash_table_destroy);
   g_clear_pointer(&graph_rack_positions, g_hash_table_destroy);

   group_dragging = group_moved = FALSE;
   g_clear_pointer(&group_controller, rrui_patch_group_free);
   g_clear_pointer(&group_blocks, g_ptr_array_unref);
   if (graph_selection) {
      g_hash_table_destroy(graph_selection);
      graph_selection = NULL;
   }
   memset(graph_group_member, 0, sizeof(graph_group_member));
   graph_node_drag = -1;
   memset(graph_missing_since, 0, sizeof(graph_missing_since));

   if (soundboard_trigger_timer) {
      g_source_remove(soundboard_trigger_timer);
      soundboard_trigger_timer = 0;
   }
   soundboard_trigger_drag = -1;
   memset(soundboard_trigger_states, 0, sizeof(soundboard_trigger_states));

   if (graph_page) {
      if (GTK_IS_NOTEBOOK(main_notebook)) {
         gint page = gtk_notebook_page_num(GTK_NOTEBOOK(main_notebook), graph_page);

         if (page >= 0) {
            gtk_notebook_remove_page(GTK_NOTEBOOK(main_notebook), page);
         }
      }
      graph_page = NULL;
      graph_canvas = NULL;
      audio_tabs = pipeline_editor_widget = NULL;
      g_clear_pointer(&graph_focus_id, g_free);
      graph_profiles = NULL;
      graph_profile_load_button = graph_profile_save_button = graph_profile_remove_button = NULL;
   }

   if (snapshot_token) {
      event_off_token(snapshot_token);
      snapshot_token = 0;
   }
   g_clear_pointer(&routing_rx_snapshot, g_free);

   if (onair_token) {
      event_off_token(onair_token);
      onair_token = 0;
   }

   if (onair_disconnect_token) {
      event_off_token(onair_disconnect_token);
      onair_disconnect_token = 0;
   }
   onair_active = FALSE;
   routing_page_view_save(rr_logic_canvas_get_page());
   routing_zoom_slider = NULL;

   if (routing_modem_result_token) {
      event_off_token(routing_modem_result_token);
      routing_modem_result_token = 0;
   }

   if (routing_serial_result_token) {
      event_off_token(routing_serial_result_token);
      routing_serial_result_token = 0;
   }
   if (routing_serial_wire_token) {
      event_off_token(routing_serial_wire_token);
      routing_serial_wire_token = 0;
   }
   routing_serial_count = 0;
   routing_serial_drag = routing_serial_move = -1;
   snapshot_waiting = false;
   snapshot_sent_at = 0;

   if (show_token) {
      event_off_token(show_token);
      show_token = 0;
   }

   if (routing_compact_controls) {
      /* Flush pending slider values while the full array is still alive;
       * routing_compact_save also serializes the complete UUID index. */
      for (guint i = 0; i < routing_compact_controls->len; i++) {
         routing_compact_control_t *control = g_ptr_array_index(routing_compact_controls, i);

         if (control->save_source) {
            g_source_remove(control->save_source);
            control->save_source = 0;
            routing_compact_save(control);
         }
      }

      g_ptr_array_unref(routing_compact_controls);
      routing_compact_controls = NULL;
   }

   if (routing_effect_blocks) {
      g_ptr_array_unref(routing_effect_blocks);
      routing_effect_blocks = NULL;
   }
   routing_effect_drag_index = -1;

   if (onair_panel) {
      rr_floating_panel_destroy(onair_panel);
   }
   onair_panel = NULL;
   onair_panel_canvas = NULL;
   if (volume_popover) {
      volume_popup_closed(GTK_POPOVER(volume_popover), NULL);
   }
   volume_grid = NULL;
   rr_floating_panel_destroy(routing_panel);
   routing_panel = NULL;
   rx_vol_slider = NULL;
   rx_rig_vol_slider = NULL;
   ear_volume[0] = ear_volume[1] = NULL;
   routing_window = routing_overlay = routing_body = split_rx = NULL;
}
