// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the production shared control model with an isolated settings
 * store, no GTK, no radio devices, and the real RustyScript VM. */
#include <assert.h>
#include <string.h>
#include <rrclient/logic.model.h>
#include <rrclient/database.h>
#include <rrscript/host.h>
#include <librustyscript/runtime.h>

static GHashTable *settings;
static gboolean reject_write;
char *rrclient_database_setting_get(const char *key) {
   return g_strdup(g_hash_table_lookup(settings, key));
}
bool rrclient_database_setting_set(const char *key, const char *value) {
   if (reject_write) {
      return false;
   }
   g_hash_table_replace(settings, g_strdup(key), g_strdup(value));
   return true;
}
guint rrscript_timer_schedule(guint ms, bool repeat, GSourceFunc fire, gpointer user, GDestroyNotify destroy) {
   (void)ms;
   (void)repeat;
   (void)fire;
   if (destroy) {
      destroy(user);
   }
   return 0;
}
bool rrscript_timer_solar_altitude_utc(int64_t day, double lat, double lon, bool rise, double altitude, int64_t *out) {
   (void)day;
   (void)lat;
   (void)lon;
   (void)rise;
   (void)altitude;
   (void)out;
   return false;
}
static gpointer foreign_registry_lookup(gpointer unused) {
   (void)unused;
   return rr_logic_actions();
}
static gboolean apply(rrui_actions_t *actions, const char *id, const char *second, double x, double y) {
   GVariantBuilder rows;
   g_variant_builder_init(&rows, G_VARIANT_TYPE("a(sdddd)"));
   g_variant_builder_add(&rows, "(sdddd)", id, x, y, 220., 160.);
   if (second) {
      g_variant_builder_add(&rows, "(sdddd)", second, 200., 300., 220., 160.);
   }
   GVariant *args = g_variant_ref_sink(g_variant_new("(a(sdddd))", &rows));
   gboolean ok = rrui_actions_invoke(actions, "routing.logic.layout.set", args, NULL);
   g_variant_unref(args);
   return ok;
}
int main(void) {
   settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
   /* The core owns actions even if GTK has a separate event domain. */
   g_setenv("RRCLIENT_GTK_THREAD_EXPERIMENT", "1", TRUE);
   rrui_actions_t *actions = rr_logic_actions();
   assert(actions);
   g_unsetenv("RRCLIENT_GTK_THREAD_EXPERIMENT");
   assert(rr_logic_actions() == actions);
   /* A second thread must not receive or recreate the mutable registry. */
   GThread *worker = g_thread_new("macro-foreign", foreign_registry_lookup, NULL);
   assert(g_thread_join(worker) == NULL);
   assert(rr_logic_actions() == actions);
   gate_view_t *note = rr_logic_add_note("private note text");
   gate_view_t *gate = rr_logic_add(RR_GATE_AND, 2, false, false);
   assert(note && gate);
   const double nx = note->x, ny = note->y, gx = gate->x, gy = gate->y;
   rrui_actions_invalidate_history(actions);
   assert(rrui_actions_record_start(actions, NULL));
   /* Exactly the mutation path used by a GTK group drag: preview only,
    * then one save for the complete selection. */
   note->x = 35.; note->y = 40.;
   gate->x = 235.; gate->y = 40.;
   GVariant *history = rrui_actions_history(actions);
   assert(g_variant_n_children(history) == 0);
   g_variant_unref(history);
   rr_logic_save();
   assert(rr_logic_note_resize(note->id, 400., 300.));
   char *source = rrui_actions_record_stop(actions, NULL);
   assert(source && strstr(source, "routing.logic.layout.set") && !strstr(source, "private note text"));
   history = rrui_actions_history(actions);
   assert(g_variant_n_children(history) == 2);
   g_variant_unref(history);
   assert(rrui_actions_step(actions, FALSE, NULL) && note->width == 220. && note->height == 160.);
   assert(rrui_actions_step(actions, FALSE, NULL));
   assert(note->x == nx && note->y == ny && gate->x == gx && gate->y == gy);
   rrs_vm_t *vm = rrs_vm_new();
   assert(rrui_actions_bind(actions, vm));
   assert(rrs_vm_load(vm, source));
   assert(rrs_vm_invoke(vm, RRSCRIPT_COMMAND, "/recorded-macro", NULL));
   assert(note->x == 35. && note->y == 40. && gate->x == 235. && gate->y == 40.);
   assert(note->width == 400. && note->height == 300.);
   g_free(source);
   /* An invalid second member must not apply the first member. */
   assert(!apply(actions, note->id, "sign.missing", 50., 50.));
   assert(!apply(actions, note->id, note->id, 50., 50.));
   assert(!apply(actions, note->id, NULL, -5., 50.));
   assert(note->x == 35. && note->y == 40. && note->width == 400.);
   reject_write = TRUE;
   assert(!apply(actions, note->id, NULL, 50., 50.));
   reject_write = FALSE;
   assert(note->x == 35. && note->y == 40. && note->width == 400.);
   /* Refuse replay during an unfinished preview. */
   note->x = 36.;
   assert(!apply(actions, note->id, NULL, 50., 50.));
   note->x = 35.;
   assert(rrui_actions_record_start(actions, NULL));
   assert(rr_logic_note_set_text(note->id, "different private note"));
   assert(rrui_actions_record_state(actions) == RRUI_RECORD_INCOMPLETE);
   assert(!rrui_actions_record_stop(actions, NULL));
   assert(!rrui_actions_step(actions, FALSE, NULL));
   assert(rrui_actions_record_start(actions, NULL));
   assert(rrui_actions_record_pause(actions, TRUE, NULL));
   assert(rr_logic_note_set_text(note->id, "paused text"));
   assert(rrui_actions_record_pause(actions, FALSE, NULL));
   assert(rr_logic_note_resize(note->id, 450., 350.));
   source = rrui_actions_record_stop(actions, NULL);
   assert(source && !strstr(source, "paused text"));
   g_free(source);
   /* Record actual creation, connection, property changes and deletion
    * through the same model APIs as the GTK and TUI editors. */
   rrui_actions_invalidate_history(actions);
   assert(rrui_actions_record_start(actions, NULL));
   gate_view_t *created = rr_logic_add(RR_GATE_AND, 2, false, false);
   assert(created);
   char id[RR_CONTROL_NAME_LEN];
   g_strlcpy(id, created->id, sizeof(id));
   char original_id[RR_CONTROL_NAME_LEN];
   g_strlcpy(original_id, gate->id, sizeof(original_id));
   assert(rr_logic_connect(original_id, id, 0, TRUE));
   assert(!rr_logic_connect(id, original_id, 0, TRUE)); /* cycle */
   assert(rr_logic_configure(id, RR_GATE_OR, 3));
   assert(rr_logic_connect(original_id, id, 2, TRUE));
   assert(!rr_logic_configure(id, RR_GATE_NOT, 1)); /* wired input */
   assert(rr_logic_disconnect_index(rr_logic_wire_count - 1));
   reject_write = TRUE;
   assert(!rr_logic_remove(id));
   assert(rr_logic_find(id) && rr_logic_wire_count == 1);
   reject_write = FALSE;
   assert(rr_logic_remove(id));
   assert(!rr_logic_find(id) && rr_logic_wire_count == 0);
   source = rrui_actions_record_stop(actions, NULL);
   assert(source && strstr(source, "routing.logic.block.create") &&
          strstr(source, "routing.logic.wire.connect") &&
          strstr(source, "routing.logic.block.configure") &&
          strstr(source, "routing.logic.wire.disconnect") &&
          strstr(source, "routing.logic.block.delete"));
   /* Undo deletion restores the stable block identity and all incident wires. */
   assert(rrui_actions_step(actions, FALSE, NULL));
   assert(rr_logic_find(id) && rr_logic_find(id)->kind == RR_GATE_OR && rr_logic_wire_count == 1);
   assert(rrui_actions_step(actions, TRUE, NULL));
   assert(!rr_logic_find(id) && rr_logic_wire_count == 0);
   rrs_vm_free(vm);
   vm = rrs_vm_new();
   assert(rrui_actions_bind(actions, vm));
   assert(rrs_vm_load(vm, source));
   assert(rrs_vm_invoke(vm, RRSCRIPT_COMMAND, "/recorded-macro", NULL));
   assert(!rr_logic_find(id) && rr_logic_wire_count == 0);
   g_free(source);
   gate_view_t *constant = rr_logic_add(RR_GATE_AND, 0, true, false);
   assert(constant);
   gboolean constant_ok = rr_logic_constant_set(constant->id, TRUE);
   if (!constant_ok) {
      GError *diagnostic = NULL;
      GVariant *arg = g_variant_ref_sink(g_variant_new("(sb)", constant->id, TRUE));
      rrui_actions_invoke(actions, "routing.logic.constant.set", arg, &diagnostic);
      fprintf(stderr, "constant set failed: id=%s present=%d level=%d error=%s\\n",
              constant->id, rr_logic_find(constant->id) != NULL, constant->level,
              diagnostic ? diagnostic->message : "(none)");
      g_clear_error(&diagnostic);
      g_variant_unref(arg);
   }
   assert(constant_ok);
   bool valid = false, high = false;
   assert(rr_logic_output(constant->id, &valid, &high) && valid && high);
   assert(rrui_actions_step(actions, FALSE, NULL));
   assert(rr_logic_output(constant->id, &valid, &high) && valid && !high);
   rrs_vm_free(vm);
   g_hash_table_unref(settings);
   return 0;
}
