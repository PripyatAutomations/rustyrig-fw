/* SPDX-License-Identifier: GPL-2.0-only
 * Host-independent RustyScript timing graph. All state is private to one VM:
 * unloading a script stops its timers and cannot leave a TX/PTT hold behind.
 */
#include <rrscript/sequence.h>
#include <rrscript/audio.h>
#include <librustyaxe/event-bus.h>
#include <math.h>
#include <librustyaxe/control.sequence.h>
#include <glib.h>
#include <stdint.h>
#include <string.h>
#define MAX_NODES 64u
#define MAX_EDGES 128u
typedef struct {
   char id[64];
   rr_seq_logic_t logic;
   rr_seq_state_t state;
   bool source, event, playback, valid, level;
   bool fire, cancel, kick;
   char melody[256], output[24];
   unsigned playback_id;
   float gain;
} seq_node_t;
typedef struct {
   seq_node_t *src, *dst;
   int out, in;
   uint64_t last;
} seq_edge_t;
struct rrscript_sequence {
   rrs_vm_t *vm;
   GPtrArray *nodes, *edges;
   guint timer;
   uint64_t evaluations;
   rr_event_token_t completed, stopped;
};
static GHashTable *by_vm;
enum { OUT_LEVEL = 1, OUT_RISE, OUT_FALL, OUT_DONE, OUT_EXPIRED, OUT_EVENT };
enum { IN_BOOL = 1, IN_FIRE, IN_CANCEL, IN_KICK };
static seq_node_t *node_get(rrscript_sequence_t *g, const char *id) {
   if (!g || !id) {
      return NULL;
   }
   for (guint i = 0; i < g->nodes->len; i++) {
      seq_node_t *n = g_ptr_array_index(g->nodes, i);
      if (!strcmp(id, n->id)) {
         return n;
      }
   }
   return NULL;
}
static bool identifier(const char *s) {
   if (!s || !*s || strlen(s) >= 64) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '.' && *p != '_' && *p != '-') {
         return false;
      }
   }
   return true;
}
static uint64_t emitted(const seq_node_t *n, int port) {
   if (!n) {
      return 0;
   }
   switch (port) {
      case OUT_RISE:
         return n->state.rising;
      case OUT_FALL:
         return n->state.falling;
      case OUT_DONE:
      case OUT_EVENT:
         return n->state.done;
      case OUT_EXPIRED:
         return n->state.expired;
      default:
         return 0;
   }
}
static int output_port(const char *s) {
   if (!strcmp(s, "out") || !strcmp(s, "level") || !strcmp(s, "active") || !strcmp(s, "busy")) {
      return OUT_LEVEL;
   }
   if (!strcmp(s, "rise") || !strcmp(s, "rising")) {
      return OUT_RISE;
   }
   if (!strcmp(s, "fall") || !strcmp(s, "falling")) {
      return OUT_FALL;
   }
   if (!strcmp(s, "done")) {
      return OUT_DONE;
   }
   if (!strcmp(s, "expired") || !strcmp(s, "error")) {
      return OUT_EXPIRED;
   }
   if (!strcmp(s, "event")) {
      return OUT_EVENT;
   }
   return 0;
}
static int input_port(const char *s) {
   if (!strcmp(s, "in")) {
      return IN_BOOL;
   }
   if (!strcmp(s, "trigger") || !strcmp(s, "arm") || !strcmp(s, "set") || !strcmp(s, "play")) {
      return IN_FIRE;
   }
   if (!strcmp(s, "cancel") || !strcmp(s, "reset") || !strcmp(s, "stop")) {
      return IN_CANCEL;
   }
   if (!strcmp(s, "kick")) {
      return IN_KICK;
   }
   return 0;
}
/* Timer expiry and playback completion are scheduled boundaries, not
 * combinational links. Their event outputs may close a feedback loop without
 * creating a same-tick evaluation cycle. */
static bool delayed_event_edge(const seq_edge_t *edge) {
   if (!edge || edge->out == OUT_LEVEL || edge->src->source) {
      return false;
   }
   rr_seq_kind_t kind = edge->src->logic.config.kind;
   return edge->src->playback || kind == RR_SEQ_ONESHOT || kind == RR_SEQ_WATCHDOG || kind == RR_SEQ_PULSE;
}
static bool path_to(rrscript_sequence_t *g, seq_node_t *src, seq_node_t *target, unsigned depth) {
   if (src == target) {
      return true;
   }
   if (depth >= MAX_NODES) {
      return false;
   }
   for (guint i = 0; i < g->edges->len; i++) {
      seq_edge_t *e = g_ptr_array_index(g->edges, i);
      if (e->src == src && !delayed_event_edge(e) && path_to(g, e->dst, target, depth + 1)) {
         return true;
      }
   }
   return false;
}
static gboolean sequence_tick(gpointer data);
static gboolean sequence_timer(gpointer data) {
   rrscript_sequence_t *g = data;
   g->timer = 0;
   sequence_tick(g);
   return G_SOURCE_REMOVE;
}
static gboolean sequence_tick(gpointer data) {
   rrscript_sequence_t *g = data;
   g->evaluations++;
   bool done[MAX_NODES] = {0};
   uint64_t now = (uint64_t)(g_get_monotonic_time() / 1000);
   /* Evaluate in topological order even when the user connects blocks in
    * reverse creation order. Event generations persist until consumed. */
   for (guint pass = 0; pass < g->nodes->len; pass++) {
      seq_node_t *n = NULL;
      guint idx = 0;
      for (guint i = 0; i < g->nodes->len; i++) {
         if (done[i]) {
            continue;
         }
         seq_node_t *candidate = g_ptr_array_index(g->nodes, i);
         bool ready = true;
         for (guint j = 0; j < g->edges->len; j++) {
            seq_edge_t *e = g_ptr_array_index(g->edges, j);
            if (e->dst != candidate || delayed_event_edge(e)) {
               continue;
            }
            for (guint k = 0; k < g->nodes->len; k++) {
               if (g_ptr_array_index(g->nodes, k) == e->src && !done[k]) {
                  ready = false;
               }
            }
         }
         if (ready) {
            n = candidate;
            idx = i;
            break;
         }
      }
      if (!n) {
         break; /* Impossible unless a corrupted cycle bypassed connect. */
      }
      done[idx] = true;
      if (n->source) {
         continue;
      }
      bool valid = false, level = false, fire = n->fire, cancel = n->cancel, kick = n->kick;
      n->fire = n->cancel = n->kick = false;
      for (guint i = 0; i < g->edges->len; i++) {
         seq_edge_t *e = g_ptr_array_index(g->edges, i);
         if (e->dst != n) {
            continue;
         }
         if (e->in == IN_BOOL) {
            valid = e->src->state.valid;
            level = e->src->state.level;
            continue;
         }
         uint64_t generation = emitted(e->src, e->out);
         if (generation <= e->last) {
            continue;
         }
         /* One event per step; bursts drain in order on subsequent ticks. */
         e->last++;
         if (e->in == IN_FIRE) {
            fire = true;
         }
         if (e->in == IN_CANCEL) {
            cancel = true;
         }
         if (e->in == IN_KICK) {
            kick = true;
         }
      }
      if (n->playback) {
         if (cancel && n->playback_id) {
            unsigned id = n->playback_id;
            n->playback_id = 0;
            n->state.level = false;
            rrscript_audio_stop_vm(g->vm, id);
         }
         if (fire && !n->playback_id) {
            n->state.valid = true;
            n->playback_id = rrscript_audio_play_vm(g->vm, n->melody, n->output, n->gain);
            if (n->playback_id) {
               n->state.level = true;
               n->state.rising++;
            } else {
               n->state.level = false;
               n->state.expired++; /* ERROR: malformed or missing playback. */
            }
         }
         continue;
      }
      rr_seq_logic_step(&n->logic, now, valid, level, fire, cancel, kick);
      n->state = rr_seq_logic_state(&n->logic);
   }
   /* INPUT and EVENT changes are synchronous. An idle sequencer needs
    * no 20ms timer. Wake only for active timing, playback, debounce or
    * unconsumed event generations. */
   bool running = false;
   for (guint i = 0; i < g->nodes->len; i++) {
      const seq_node_t *n = g_ptr_array_index(g->nodes, i);
      rr_seq_kind_t kind = n->logic.config.kind;
      bool timed_active = (kind == RR_SEQ_ONESHOT || kind == RR_SEQ_WATCHDOG || kind == RR_SEQ_PULSE) && n->logic.active;
      if (n->playback_id || timed_active || n->logic.pending ||
          (n->logic.config.debounce_ms && n->logic.raw_valid && (!n->logic.input_seen || n->logic.raw_level != n->logic.input_level))) {
         running = true;
         break;
      }
   }
   if (!running) {
      for (guint i = 0; i < g->edges->len; i++) {
         const seq_edge_t *e = g_ptr_array_index(g->edges, i);
         if (e->out != OUT_LEVEL && emitted(e->src, e->out) > e->last) {
            running = true;
            break;
         }
      }
   }
   if (running && !g->timer) {
      g->timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 20, sequence_timer, g, NULL);
   }
   return G_SOURCE_CONTINUE;
}
/* Sound events include the qualified port name because operation IDs are
 * local to each VM, and two scripts can both have operation #1. */
static void playback_completed(const rr_event_message_t *message, void *user) {
   rrscript_sequence_t *g = user;
   if (!g || !message || !message->payload || message->length != sizeof(rrscript_audio_finished_message_t)) {
      return;
   }
   const rrscript_audio_finished_message_t *event = message->payload;
   for (guint i = 0; i < g->nodes->len; i++) {
      seq_node_t *n = g_ptr_array_index(g->nodes, i);
      if (!n->playback || !n->playback_id || n->playback_id != event->id || !rrscript_audio_port_matches_vm(g->vm, n->output, event->port)) {
         continue;
      }
      n->playback_id = 0;
      if (n->state.level) {
         n->state.falling++;
      }
      n->state.level = false;
      if (event->stopped) {
         n->state.expired++;
      } else {
         n->state.done++;
      }
      if (!g->timer) {
         g->timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 1, sequence_timer, g, NULL);
      }
   }
}
rrscript_sequence_t *rrscript_sequence_new(void) {
   rrscript_sequence_t *g = g_new0(rrscript_sequence_t, 1);
   g->nodes = g_ptr_array_new_with_free_func(g_free);
   g->edges = g_ptr_array_new_with_free_func(g_free);
   g->completed = event_on_message_token("sound.finished", playback_completed, g, NULL, NULL);
   g->stopped = event_on_message_token("sound.stopped", playback_completed, g, NULL, NULL);
   if (!g->completed || !g->stopped) {
      rrscript_sequence_free(g);
      return NULL;
   }
   return g;
}
void rrscript_sequence_free(rrscript_sequence_t *g) {
   if (!g) {
      return;
   }
   if (g->timer) {
      g_source_remove(g->timer);
   }
   if (g->completed) {
      event_off_token(g->completed);
   }
   if (g->stopped) {
      event_off_token(g->stopped);
   }
   if (by_vm && g->vm) {
      g_hash_table_remove(by_vm, g->vm);
      if (g_hash_table_size(by_vm) == 0) {
         g_clear_pointer(&by_vm, g_hash_table_destroy);
      }
   }
   g_ptr_array_unref(g->edges);
   g_ptr_array_unref(g->nodes);
   g_free(g);
}
static bool value_int(const rrs_value_t *v, uint32_t *out) {
   if (rrs_value_type(v) != RRS_INT || rrs_value_int(v) < 0 || rrs_value_int(v) > 86400000) {
      return false;
   }
   *out = (uint32_t)rrs_value_int(v);
   return true;
}
static rrs_value_t *native(rrs_vm_t *vm, int argc, const rrs_value_t *const a[], void *user) {
   int op = GPOINTER_TO_INT(user);
   rrscript_sequence_t *g = by_vm ? g_hash_table_lookup(by_vm, vm) : NULL;
   if (!g) {
      rrs_vm_raise(vm, "Sequence runtime unavailable");
      return NULL;
   }
   if (op == 1) { /* create(kind,name) */
      if (argc != 2 || rrs_value_type(a[0]) != RRS_STRING || rrs_value_type(a[1]) != RRS_STRING || !identifier(rrs_value_string(a[1])) ||
          g->nodes->len >= MAX_NODES || node_get(g, rrs_value_string(a[1]))) {
         goto invalid;
      }
      const char *kind = rrs_value_string(a[0]);
      rr_seq_config_t c = {0};
      bool external = false;
      if (!g_ascii_strcasecmp(kind, "INPUT") || !g_ascii_strcasecmp(kind, "EVENT")) {
         external = true;
      } else if (!g_ascii_strcasecmp(kind, "EDGE")) {
         c.kind = RR_SEQ_EDGE;
      } else if (!g_ascii_strcasecmp(kind, "DELAY-STRETCH")) {
         c.kind = RR_SEQ_DELAY_STRETCH;
      } else if (!g_ascii_strcasecmp(kind, "ONESHOT")) {
         c.kind = RR_SEQ_ONESHOT;
         c.duration_ms = 1000;
      } else if (!g_ascii_strcasecmp(kind, "WATCHDOG")) {
         c.kind = RR_SEQ_WATCHDOG;
         c.timeout_ms = 3000;
      } else if (!g_ascii_strcasecmp(kind, "LATCH")) {
         c.kind = RR_SEQ_LATCH;
      } else if (!g_ascii_strcasecmp(kind, "PULSE")) {
         c.kind = RR_SEQ_PULSE;
         c.duration_ms = 100;
      } else if (!g_ascii_strcasecmp(kind, "PLAYBACK")) {
         external = true;
      } else {
         goto invalid;
      }
      seq_node_t *n = g_new0(seq_node_t, 1);
      g_strlcpy(n->id, rrs_value_string(a[1]), sizeof(n->id));
      n->source = external && g_ascii_strcasecmp(kind, "PLAYBACK") != 0;
      n->event = !g_ascii_strcasecmp(kind, "EVENT");
      n->playback = !g_ascii_strcasecmp(kind, "PLAYBACK");
      n->gain = 0.30f;
      if (!external && !rr_seq_logic_init(&n->logic, &c)) {
         g_free(n);
         goto invalid;
      }
      g_ptr_array_add(g->nodes, n);
      /* Inactive nodes are driven by their inputs; no idle timer. */
      return rrs_string(n->id);
   }
   if (op == 11) {
      if (argc) {
         goto invalid;
      }
      rrs_value_t *stats = rrs_dictionary();
      if (!stats) {
         return NULL;
      }
      struct {
         const char *name;
         int64_t value;
      } values[] = {
         {"nodes", (int64_t)g->nodes->len}, {"links", (int64_t)g->edges->len}, {"timer_active", g->timer ? 1 : 0}, {"evaluations", (int64_t)g->evaluations}};
      for (unsigned i = 0; i < G_N_ELEMENTS(values); i++) {
         rrs_value_t *v = i == 2 ? rrs_boolean(values[i].value != 0) : rrs_integer(values[i].value);
         rrs_dict_put(stats, values[i].name, v);
         rrs_value_free(v);
      }
      return stats;
   }
   if (argc < 1 || rrs_value_type(a[0]) != RRS_STRING) {
      goto invalid;
   }
   const char *name = rrs_value_string(a[0]);
   seq_node_t *n = node_get(g, name);
   if (!n) {
      return rrs_boolean(false);
   }
   if (op == 2) { /* set(name,property,value) */
      if (n->source || argc != 3 || rrs_value_type(a[1]) != RRS_STRING) {
         goto invalid;
      }
      const char *property = rrs_value_string(a[1]);
      if (n->playback) {
         if (!strcmp(property, "melody") || !strcmp(property, "output")) {
            if (rrs_value_type(a[2]) != RRS_STRING) {
               goto invalid;
            }
            const char *str = rrs_value_string(a[2]);
            size_t capacity = !strcmp(property, "melody") ? sizeof(n->melody) : sizeof(n->output);
            if (!*str || strlen(str) >= capacity) {
               goto invalid;
            }
            if (!strcmp(property, "melody")) {
               g_strlcpy(n->melody, str, sizeof(n->melody));
            } else {
               g_strlcpy(n->output, str, sizeof(n->output));
            }
            return rrs_boolean(true);
         }
         if (!strcmp(property, "gain")) {
            double gain = rrs_value_type(a[2]) == RRS_FLOAT ? rrs_value_float(a[2]) : rrs_value_type(a[2]) == RRS_INT ? (double)rrs_value_int(a[2]) : NAN;
            if (!isfinite(gain) || gain < 0 || gain > 1) {
               goto invalid;
            }
            n->gain = (float)gain;
            return rrs_boolean(true);
         }
         goto invalid;
      }
      rr_seq_config_t c = n->logic.config;
      uint32_t v = 0;
      if (!strcmp(property, "retrigger")) {
         if (rrs_value_type(a[2]) != RRS_STRING) {
            goto invalid;
         }
         const char *s = rrs_value_string(a[2]);
         if (!strcmp(s, "ignore")) {
            c.retrigger = RR_SEQ_IGNORE;
         } else if (!strcmp(s, "restart")) {
            c.retrigger = RR_SEQ_RESTART;
         } else if (!strcmp(s, "extend")) {
            c.retrigger = RR_SEQ_EXTEND;
         } else {
            goto invalid;
         }
      } else {
         if (!value_int(a[2], &v)) {
            goto invalid;
         }
         if (!strcmp(property, "on_delay_ms")) {
            c.on_delay_ms = v;
         } else if (!strcmp(property, "off_delay_ms")) {
            c.off_delay_ms = v;
         } else if (!strcmp(property, "min_on_ms")) {
            c.min_on_ms = v;
         } else if (!strcmp(property, "debounce_ms")) {
            c.debounce_ms = v;
         } else if (!strcmp(property, "duration_ms")) {
            c.duration_ms = v;
         } else if (!strcmp(property, "timeout_ms")) {
            c.timeout_ms = v;
         } else {
            goto invalid;
         }
      }
      bool ok = rr_seq_logic_configure(&n->logic, &c);
      if (ok) {
         n->state = rr_seq_logic_state(&n->logic);
      }
      return rrs_boolean(ok);
   }
   if (op == 3) { /* connect(from,out,to,in) */
      if (argc != 4 || rrs_value_type(a[1]) != RRS_STRING || rrs_value_type(a[2]) != RRS_STRING || rrs_value_type(a[3]) != RRS_STRING ||
          g->edges->len >= MAX_EDGES) {
         goto invalid;
      }
      seq_node_t *dst = node_get(g, rrs_value_string(a[2]));
      int out = output_port(rrs_value_string(a[1]));
      int in = input_port(rrs_value_string(a[3]));
      if (!dst || dst->source || !out || !in || (out == OUT_LEVEL) != (in == IN_BOOL) || path_to(g, dst, n, 0) ||
          (in == IN_BOOL && dst->logic.config.kind != RR_SEQ_EDGE && dst->logic.config.kind != RR_SEQ_DELAY_STRETCH) ||
          (in != IN_BOOL && !dst->playback && (dst->logic.config.kind == RR_SEQ_EDGE || dst->logic.config.kind == RR_SEQ_DELAY_STRETCH)) ||
          (dst->playback && in == IN_KICK)) {
         goto invalid;
      }
      for (guint i = 0; i < g->edges->len; i++) {
         const seq_edge_t *w = g_ptr_array_index(g->edges, i);
         /* Boolean pins accept one driver. Event triggers intentionally
          * accept fan-in, such as playback DONE and ERROR -> CANCEL. */
         if (w->dst == dst && w->in == in && (in == IN_BOOL || (w->src == n && w->out == out))) {
            return rrs_boolean(false);
         }
      }
      seq_edge_t *wire = g_new0(seq_edge_t, 1);
      wire->src = n;
      wire->dst = dst;
      wire->out = out;
      wire->in = in;
      wire->last = emitted(n, out);
      g_ptr_array_add(g->edges, wire);
      return rrs_boolean(true);
   }
   if (op == 4) { /* drive(name,level): create INPUT first */
      if (argc != 2 || !n->source || n->event || rrs_value_type(a[1]) != RRS_BOOL) {
         goto invalid;
      }
      bool level = rrs_value_bool(a[1]);
      if (n->state.valid && n->state.level != level) {
         if (level) {
            n->state.rising++;
         } else {
            n->state.falling++;
         }
         n->state.changed++;
      }
      n->state.valid = true;
      n->state.level = level;
      sequence_tick(g);
      return rrs_boolean(true);
   }
   if (op == 5) { /* fire(name) or trigger native block */
      if (argc != 1 || (n->source && !n->event)) {
         goto invalid;
      }
      if (n->event) {
         n->state.done++;
      } else {
         n->fire = true;
      }
      sequence_tick(g);
      return rrs_boolean(true);
   }
   if (op == 6 || op == 7) { /* cancel / kick */
      if (argc != 1 || n->source) {
         goto invalid;
      }
      if (op == 6) {
         n->cancel = true;
      } else {
         n->kick = true;
      }
      sequence_tick(g);
      return rrs_boolean(true);
   }
   if (op == 8) { /* state(name) */
      if (argc != 1) {
         goto invalid;
      }
      sequence_tick(g);
      rrs_value_t *dict = rrs_dictionary();
      if (!dict) {
         return NULL;
      }
      struct {
         const char *key;
         int64_t value;
      } fields[] = {{"valid", n->state.valid},           {"level", n->state.level},        {"rise", (int64_t)n->state.rising},
                    {"fall", (int64_t)n->state.falling}, {"done", (int64_t)n->state.done}, {"expired", (int64_t)n->state.expired}};
      for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
         rrs_value_t *value = i < 2 ? rrs_boolean(!!fields[i].value) : rrs_integer(fields[i].value);
         rrs_dict_put(dict, fields[i].key, value);
         rrs_value_free(value);
      }
      return dict;
   }
   if (op == 9) { /* invalidate(name): disconnection isn't a falling edge */
      if (argc != 1 || !n->source || n->event) {
         goto invalid;
      }
      n->state.valid = false;
      n->state.level = false;
      sequence_tick(g);
      return rrs_boolean(true);
   }
   if (op == 10) { /* remove(name) */
      if (argc != 1) {
         goto invalid;
      }
      for (guint i = 0; i < g->edges->len;) {
         seq_edge_t *w = g_ptr_array_index(g->edges, i);
         if (w->src == n || w->dst == n) {
            g_ptr_array_remove_index(g->edges, i);
         } else {
            i++;
         }
      }
      if (n->playback_id) {
         rrscript_audio_stop_vm(vm, n->playback_id);
      }
      g_ptr_array_remove(g->nodes, n);
      if (!g->nodes->len && g->timer) {
         g_source_remove(g->timer);
         g->timer = 0;
      }
      return rrs_boolean(true);
   }
invalid:
   rrs_vm_raise(vm, "Invalid routing.sequence operation, block, pin, or parameter");
   return NULL;
}
bool rrscript_sequence_register(rrscript_sequence_t *g, rrs_vm_t *vm) {
   if (!g || !vm) {
      return false;
   }
   g->vm = vm;
   if (!by_vm) {
      by_vm = g_hash_table_new(g_direct_hash, g_direct_equal);
   }
   g_hash_table_insert(by_vm, vm, g);
#define REG(name, op) rrs_vm_register_native(vm, name, native, GINT_TO_POINTER(op))
   return REG("routing.sequence.create", 1) && REG("routing.sequence.set", 2) && REG("routing.sequence.connect", 3) && REG("routing.sequence.drive", 4) &&
          REG("routing.sequence.fire", 5) && REG("routing.sequence.cancel", 6) && REG("routing.sequence.kick", 7) && REG("routing.sequence.state", 8) &&
          REG("routing.sequence.invalidate", 9) && REG("routing.sequence.remove", 10) && REG("routing.sequence.stats", 11);
#undef REG
}
