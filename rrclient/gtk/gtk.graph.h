// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
/* Shared graph canvas primitives for GTK audio routing and pipeline editing. View data only: graph execution, validation and routing belong to core.
 */
#ifndef RRCLIENT_GTK_GRAPH_H
#define RRCLIENT_GTK_GRAPH_H
#include <gtk/gtk.h>
#include <librustyui/patchbay.trunk.h>
/* Aesthetic cable droop in logical canvas units, not part of DSP routing. */
void rr_gtk_graph_set_wire_sag(double sag);
double rr_gtk_graph_wire_sag(void);
/* Optional Eurorack-inspired faceplates. Purely visual: same graph ports,
 * hit testing, signal colors and permissions as the regular patchbay. */
void rr_gtk_graph_set_rackbay_style(gboolean enabled);
gboolean rr_gtk_graph_rackbay_style(void);
/* Canvas theme is explicit and independent of GTK's global CSS theme. */
void rr_gtk_graph_set_rackbay_label_theme(const char *font, const char *tape_hex, const char *ink_hex);
typedef enum {
   RR_GTK_GRAPH_NORMAL,
   RR_GTK_GRAPH_BYPASS,
   RR_GTK_GRAPH_CONTROL,
   RR_GTK_GRAPH_COS,   /* carrier/synchronization indication, not PTT */
   RR_GTK_GRAPH_NUMBER /* numeric modulation/control input */
} rr_gtk_graph_edge_kind_t;
typedef enum { RR_GTK_GRAPH_IO_BOTH = 0, RR_GTK_GRAPH_IO_SOURCE, RR_GTK_GRAPH_IO_SINK } rr_gtk_graph_io_t;
/* Node silhouette, separate from signal type or the application's backend.
 * Defaults to RECT for zero-initialized nodes. Gate polarity is represented
 * with a visual bubble, without changing the red boolean signal type. */
typedef enum {
   RR_GTK_GRAPH_SHAPE_RECT = 0,
   RR_GTK_GRAPH_SHAPE_AND,
   RR_GTK_GRAPH_SHAPE_NAND,
   RR_GTK_GRAPH_SHAPE_OR,
   RR_GTK_GRAPH_SHAPE_NOR,
   RR_GTK_GRAPH_SHAPE_XOR,
   RR_GTK_GRAPH_SHAPE_XNOR,
   RR_GTK_GRAPH_SHAPE_NOT,
   RR_GTK_GRAPH_SHAPE_THRESHOLD,
   RR_GTK_GRAPH_SHAPE_UTILITY,
   RR_GTK_GRAPH_SHAPE_CAPSULE,
   RR_GTK_GRAPH_SHAPE_MODEM
} rr_gtk_graph_shape_t;

/* Named pin placement for forthcoming typed control nodes. The legacy
 * audio pin coordinates are unchanged; keep routing/hit testing in sync. */
typedef enum {
   RR_GTK_GRAPH_SIGNAL_AUDIO,
   RR_GTK_GRAPH_SIGNAL_NUMBER,
   RR_GTK_GRAPH_SIGNAL_BOOLEAN,
   RR_GTK_GRAPH_SIGNAL_IQ, /* complex sample stream, never PCM */
   RR_GTK_GRAPH_SIGNAL_SERIAL,
   RR_GTK_GRAPH_SIGNAL_SPECTRUM,
   RR_GTK_GRAPH_SIGNAL_TEXT
} rr_gtk_graph_signal_t;
typedef struct {
   const char *name;
   rr_gtk_graph_signal_t signal;
   gboolean output;
   double x, y;       /* offsets from node's top-left; use shared node geometry */
   gboolean disabled; /* Grey socket, ignored by hits and typed links.
                       * Appended to preserve existing positional initializers. */
   gboolean unbound;  /* Trunk spare: neutral but wire-hit-testable. */
   guint role;        /* Semantic signal role; COS must not look like PTT. */
} rr_gtk_graph_port_t;

/* Script-authored Rackbay face controls. Metadata only until a typed
 * property adapter supplies readback and authorized writes. */
typedef enum { RR_GTK_RACK_KNOB, RR_GTK_RACK_SLIDER, RR_GTK_RACK_METER, RR_GTK_RACK_SWITCH, RR_GTK_RACK_LED, RR_GTK_RACK_TEXT } rr_gtk_rack_control_kind_t;
typedef struct {
   const char *label, *property;
   rr_gtk_rack_control_kind_t kind;
   double minimum, maximum;
   double value; /* Live graph snapshot value. */
   gboolean bound, writable;
} rr_gtk_rack_control_t;
typedef struct {
   double x, y;
   const char *title, *subtitle, *detail;
   gboolean selected, failed, stale, bypass_pins, hidden; /* View-only filtering. */
   gboolean notch_status;  /* Draw the Auto-notch LED/measurement face, not a generic LED. */
   gboolean notch_active;
   double notch_center_hz, notch_width_hz;
   guint notch_count;
   struct { double hz, width_hz; guint mode, hold_ms; gboolean active, observed; } notch_tracks[6];
   gboolean stereo_pins, fwdsp, gain_pins;
   gboolean ports_only;         /* Additional backend endpoint on an existing visual block. */
   gboolean ptt_pin, ptt_input; /* Digital control pins, distinct from PCM. */
   gboolean cos_pin, cos_input; /* Yellow COS outputs and compatible control inputs. */
   rr_gtk_graph_io_t io;
   rr_gtk_graph_shape_t shape;       /* Optional: zero preserves old rectangle. */
   const rr_gtk_graph_port_t *ports; /* Optional borrowed port array. */
   guint port_count;
   guint8 rack_finish;                         /* 0 slate, 1 silver, 2 copper, 3 blue; view only. */
   const rr_gtk_rack_control_t *rack_controls; /* Borrowed per-draw metadata. */
   guint rack_control_count;
   guint trunk_rows; /* Zero for ordinary blocks; dynamic height for trunks. */
} rr_gtk_graph_node_t;
typedef enum { RR_GTK_GRAPH_PIN_DEFAULT, RR_GTK_GRAPH_PIN_LEFT, RR_GTK_GRAPH_PIN_RIGHT } rr_gtk_graph_pin_t;
typedef struct {
   unsigned from, to;
   rr_gtk_graph_edge_kind_t kind;
   rr_gtk_graph_pin_t src_pin, dst_pin;
   guint8 control_pin;   /* RR_GTK_GRAPH_NUMBER: oscillator property input 0..2 */
   gboolean exact_ports; /* Both named socket indexes are exact. */
   guint16 from_port, to_port;
   gboolean exact_from, exact_to; /* One-sided exact port, e.g. a trunk. */
   gboolean trunk_pair; /* Visual-only thick A/B link; never an executable cable. */
} rr_gtk_graph_edge_t;
/* Enlarged Hybrid faceplate. All topology and pointer consumers share these
 * logical dimensions; the drawn wire still ends at the actual socket. */
#define RR_GTK_GRAPH_NODE_W 216
/* Taller common faceplate: LV2 bottom parameter captions sit BELOW the
 * lower R-channel socket strip instead of intersecting it. This is the
 * shared drawing, hit-test, auto-layout and shove bounding-box height. */
#define RR_GTK_GRAPH_NODE_H 184
#define RR_GTK_GRAPH_COMPACT_H 152
/* Height depends on the equipment's actual face controls. LV2 processors
 * reserve a bottom parameter lane and A/B Switch has two stereo inputs.
 * All ordinary blocks retain the original compact height. */
static inline double rr_gtk_graph_node_height(const rr_gtk_graph_node_t *node) {
   if (node && node->trunk_rows) {
      return RRUI_TRUNK_HEADER_HEIGHT + node->trunk_rows * RRUI_TRUNK_ROW_HEIGHT + RRUI_TRUNK_FOOTER_HEIGHT;
   }
   /* Auto-notch has two PCM/control socket rows PLUS live measurement and
    * LED readouts. A compact 152px body clips both status rows through the
    * lower utility silhouette, so reserve the same height as LV2. */
   double height = node && node->notch_status ? (double)RR_GTK_GRAPH_NODE_W : node && ((node->title &&
                   (g_str_has_prefix(node->title, "proc.lv2.") || !g_strcmp0(node->title, "A/B Switch"))) ||
                   node->notch_status)
                      ? RR_GTK_GRAPH_NODE_H : RR_GTK_GRAPH_COMPACT_H;
   /* A physical multichannel card may expose up to eight playback lanes.
    * Grow its face to fit the final socket row; the normal stereo blocks
    * remain 152px high. Drawing, picking and wire endpoints share this. */
   for (guint i = 0; node && node->ports && i < node->port_count && i < 64; i++) {
      const double y = node->ports[i].y;
      if (y > 0. && y < 2048. && y + 23. > height)
         height = y + 23.;
   }
   return height;
}
#define RR_GTK_GRAPH_PIN_L_Y 80.
#define RR_GTK_GRAPH_PIN_R_Y 116.
#define RR_GTK_GRAPH_PIN_MONO_Y 98.
/* Raised port rows for shaped/utility blocks. Leave a readable header
 * above the first socket even on a 5-input comparator. */
/* Match the 23%-77% straight side of the Utility silhouette:
 * legacy rows 20..92 map to 38..116 within the 152px face. */
#define RR_GTK_GRAPH_PORT_Y(legacy_y) (38. + ((legacy_y) - 20.) * 1.08)
/* Adapt the shared librustyui trunk snapshot to normal GTK graph nodes.
 * Caller retains both snapshot and ports through the draw/hit pass. */
gboolean rr_gtk_graph_trunk_node(const rrui_trunk_block_t *trunk, rr_gtk_graph_node_t *node, rr_gtk_graph_port_t *ports, guint capacity);
/* Draw a shape-independent block silhouette and reusable typed pins.
 * Shape helpers do not infer wiring or mutate processing/control state. */
void rr_gtk_graph_shape_path(cairo_t *cr, rr_gtk_graph_shape_t shape, double x, double y, double width, double height);
gboolean rr_gtk_graph_shape_contains(rr_gtk_graph_shape_t shape, double local_x, double local_y);
/* Return standard geometry for a comparator (five input, two output pins).
 * Caller owns the returned pointer only as a borrowed, static reference. */
const rr_gtk_graph_port_t *rr_gtk_graph_threshold_ports(guint *count);
/* Shared soundboard pin geometry for painting and pointer hit testing. */
const rr_gtk_graph_port_t *rr_gtk_graph_soundboard_ports(guint *count);
const rr_gtk_graph_port_t *rr_gtk_graph_utility_ports(char kind, guint *count);
const rr_gtk_graph_port_t *rr_gtk_graph_find_port(const rr_gtk_graph_port_t *ports, guint count, gboolean output, rr_gtk_graph_signal_t signal,
                                                  unsigned ordinal);
void rr_gtk_graph_typed_port_draw(cairo_t *cr, double x, double y, rr_gtk_graph_signal_t signal, gboolean output);
/* A named chevron socket whose logical terminal is exactly (x,y).
 * Useful for standalone sign/PTT blocks without a graph-node wrapper. */
void rr_gtk_graph_named_port_draw(cairo_t *cr, double x, double y, rr_gtk_graph_signal_t signal, gboolean output, const char *name);

/* Identical wrapping action/drawing toolbar for both patchbays.
 * The caller supplies the actions and handlers, never custom flowbox CSS. */
GtkWidget *rr_gtk_graph_toolbar_new(void);
/* Shared Add > Annotations palette. Actions 0..6 select a drawing tool,
 * 7 edits the pen color, 8 edits the stroke width. */
GtkWidget *rr_gtk_graph_annotations_menu(GtkWidget *parent, GCallback activate, gpointer user);
/* One annotation toolbox UI and gestures for both routing editors.
 * Handlers operate on each editor's own marks/model. */
void rr_gtk_graph_annotation_toolbar(GtkFlowBox *flow, const GdkRGBA *color, double width, GCallback tool_changed, GCallback color_changed,
                                     GCallback width_changed, GPtrArray *children);
/* Both patchbays use the same rectangular/titled node and cable painter;
 * graph topology and its persistent ownership remain client/server-specific. */
/* Shared GTK menu construction for Client and Srv Routing Add menus.
 * The application chooses actions; menu construction stays identical. */
GtkWidget *rr_gtk_graph_menu_category(GtkWidget *parent, const char *label);
GtkWidget *rr_gtk_graph_menu_item(GtkWidget *parent, const char *label, GCallback callback, gpointer user);
/* Shared pointer hit testing for interactive client and server patchbays.
 * Pins are picked before block bodies. This uses exactly the named port
 * coordinates rendered by rr_gtk_graph_draw, avoiding UI-specific hitboxes. */
typedef struct {
   guint node, port;
   gboolean on_port;
} rr_gtk_graph_hit_t;
gboolean rr_gtk_graph_hit(const rr_gtk_graph_node_t *nodes, guint count, double x, double y, double radius, rr_gtk_graph_hit_t *hit);
/* Transactional block shove: selected boxes translate as a rigid group.
 * Collisions displace neighbors recursively in the drag direction.
 * On failure (wall/invalid geometry), no box is changed. This is a pure
 * geometry operation: callers own persistence and audio graph wiring. */
typedef struct {
   double x, y, w, h;
   gboolean selected, hidden;
} rr_gtk_graph_shove_box_t;
gboolean rr_gtk_graph_shove(rr_gtk_graph_shove_box_t *boxes, guint count, double dx, double dy, double gap, double limit_x, double limit_y);
/* Layout is shared by local and remote patchbays. Arrange connected
 * components in left-to-right layers with clear aisles for patch cords.
 * Hidden nodes do not consume space. View coordinates only; the caller
 * decides when and how to persist them. */
void rr_gtk_graph_auto_layout(rr_gtk_graph_node_t *nodes, guint node_count, const rr_gtk_graph_edge_t *edges, guint edge_count, double column_gap,
                              double row_gap);
/* Pointer-free view objects make it safe to render snapshots produced by other domains. Call on GTK's owning thread only. */
void rr_gtk_graph_draw(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges);
/* Foreground cable order for the server patchbay: nodes, then cables, then sockets. */
void rr_gtk_graph_draw_highlight(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges);
void rr_gtk_graph_draw_foreground(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges);
/* Paint only live cables atop an existing graph without repainting blocks.
 * Supports one exact named-port endpoint and one legacy PCM socket. */
void rr_gtk_graph_draw_cables(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges);
/* Identical audio-graph blocks with top-input / bottom-output signal flow. */
void rr_gtk_graph_draw_vertical(cairo_t *cr, const rr_gtk_graph_node_t *nodes, guint n_nodes, const rr_gtk_graph_edge_t *edges, guint n_edges);
#endif
