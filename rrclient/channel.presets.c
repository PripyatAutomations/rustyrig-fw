// SPDX-License-Identifier: GPL-2.0-only
/* Portable channel libraries; legacy server JSON imports without changing
 * its groups/numbered-channel structure. Frequency and width are in Hz. */
#include <rrclient/channel.presets.h>
#include <rrclient/database.h>
#include <librustyaxe/event-bus.h>
#include <rrclient/media.h>
#include <rrclient/local.bridge.h>
#include <rrclient/connman.h>
#include <rrclient/vfo.h>
#include <librrprotocol/rrprotocol.h>
#include <librustyaxe/json.h>
#include <librustyaxe/dict.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

extern bool ws_send_freq_cmd_in_room(rrconn_t *, const char *, long, const char *);
extern bool ws_send_mode_cmd_in_room(rrconn_t *, const char *, const char *, const char *);
extern bool ws_send_width_cmd_in_room(rrconn_t *, const char *, const char *, const char *);
extern rrconn_t *rrclient_active_connection(void);

static void set_error(char **error, const char *message) {
   if (error) {
      *error = g_strdup(message);
   }
}
/* Parser flattening uses "." separators. A channel name can contain dots,
 * but the group name cannot: it is also a JSON path component. */
static gboolean valid_group(const char *name) {
   return name && *name && strlen(name) < 64 && g_utf8_validate(name, -1, NULL);
}
static gboolean numeric_field(dict *d, const char *key, uint64_t *out) {
   val_type_t type = dict_get_type(d, key);
   if (type == VAL_END || type == VAL_NULL) {
      return FALSE;
   }
   if (type == VAL_STR) {
      const char *text = dict_get(d, key, NULL);
      if (!text || !*text || !g_ascii_isdigit(*text)) {
         return FALSE;
      }
      char *end = NULL;
      guint64 num = g_ascii_strtoull(text, &end, 10);
      if (!end || *end) {
         return FALSE;
      }
      *out = num;
      return TRUE;
   }
   if (type == VAL_INT || type == VAL_LONG || type == VAL_LLONG) {
      long long val = dict_get_llong(d, key, -1);
      if (val < 0) {
         return FALSE;
      }
      *out = (uint64_t)val;
      return TRUE;
   }
   if (type == VAL_UINT || type == VAL_ULONG || type == VAL_ULLONG) {
      *out = dict_get_ullong(d, key, UINT64_MAX);
      return TRUE;
   }
   return FALSE;
}
typedef struct {
   rr_channel_preset_t preset;
   unsigned seen;
} ImportRecord;
static gboolean import_text(ImportRecord *rec, unsigned flag, const char *value, char *dst, size_t size) {
   if (!value || strlen(value) >= size || !g_utf8_validate(value, -1, NULL)) {
      return FALSE;
   }
   g_strlcpy(dst, value, size);
   rec->seen |= flag;
   return TRUE;
}
bool rr_channel_preset_import(const char *filename, bool replace, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!filename || !*filename) {
      set_error(error, "Missing filename");
      return false;
   }
   gchar *data = NULL;
   gsize len = 0;
   GError *read_error = NULL;
   if (!g_file_get_contents(filename, &data, &len, &read_error)) {
      if (error) {
         *error = g_strdup(read_error ? read_error->message : "Unable to read file");
      }
      g_clear_error(&read_error);
      return false;
   }
   if (len > 4 * 1024 * 1024 || memchr(data, 0, len) || !g_utf8_validate(data, (gssize)len, NULL)) {
      set_error(error, "Invalid or oversized channel JSON");
      g_free(data);
      return false;
   }
   dict *d = json2dict_escaped(data);
   g_free(data);
   if (!d) {
      set_error(error, "Malformed channel JSON");
      return false;
   }
   GPtrArray *records = g_ptr_array_new_with_free_func(g_free);
   GHashTable *indices = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
   gboolean ok = TRUE;
   const char *key;
   dict_value_t value;
   val_type_t type;
   int rank = 0;
   while (ok && (rank = dict_enumerate_typed(d, rank, &key, &value, &type)) >= 0) {
      if (strncmp(key, "groups.", 7)) {
         ok = FALSE;
         break;
      }
      const char *start = key + 7, *dot = start;
      /* Escaped dots are part of the group, not path separators. */
      while (*dot) {
         if (*dot == '\\' && dot[1]) {
            dot += 2;
            continue;
         }
         if (*dot == '.') {
            break;
         }
         dot++;
      }
      if (!*dot || dot == start) {
         ok = FALSE;
         break;
      }
      char *group_escaped = g_strndup(start, (gsize)(dot - start));
      GString *unescaped = g_string_new(NULL);
      for (const char *p = group_escaped; *p; p++) {
         if (*p == '\\' && p[1]) {
            p++;
         }
         g_string_append_c(unescaped, *p);
      }
      char *group = g_string_free(unescaped, FALSE);
      g_free(group_escaped);
      if (!valid_group(group)) {
         g_free(group);
         ok = FALSE;
         break;
      }
      const char *number = dot + 1, *field = strchr(number, '.');
      if (!field || number == field) {
         g_free(group);
         ok = FALSE;
         break;
      }
      char *slot_text = g_strndup(number, (gsize)(field - number));
      char *end = NULL;
      guint64 slot = g_ascii_strtoull(slot_text, &end, 10);
      if (!*slot_text || !g_ascii_isdigit(*slot_text) || !end || *end || slot > 99999) {
         g_free(group);
         g_free(slot_text);
         ok = FALSE;
         break;
      }
      char *identity = g_strdup_printf("%s/%u", group, (unsigned)slot);
      gpointer index_ptr = g_hash_table_lookup(indices, identity);
      ImportRecord *rec = NULL;
      if (index_ptr) {
         rec = g_ptr_array_index(records, GPOINTER_TO_UINT(index_ptr) - 1);
      } else if (records->len < 10000) {
         rec = g_new0(ImportRecord, 1);
         g_strlcpy(rec->preset.group, group, sizeof(rec->preset.group));
         rec->preset.slot = (unsigned)slot;
         g_ptr_array_add(records, rec);
         g_hash_table_insert(indices, g_strdup(identity), GUINT_TO_POINTER(records->len));
      } else {
         ok = FALSE;
      }
      if (ok) {
         const char *name = field + 1;
         if (!strcmp(name, "name") && type == VAL_STR) {
            ok = import_text(rec, 1, value.s, rec->preset.name, sizeof(rec->preset.name));
         } else if (!strcmp(name, "mode") && type == VAL_STR) {
            ok = import_text(rec, 2, value.s, rec->preset.mode, sizeof(rec->preset.mode));
         } else if (!strcmp(name, "notes") && type == VAL_STR) {
            ok = import_text(rec, 8, value.s, rec->preset.notes, sizeof(rec->preset.notes));
         } else if (!strcmp(name, "freq") || !strcmp(name, "bandwidth") || !strcmp(name, "tx_power")) {
            uint64_t n;
            ok = numeric_field(d, key, &n);
            if (ok && !strcmp(name, "freq")) {
               rec->preset.frequency_hz = n;
               rec->seen |= 4;
            } else if (ok && !strcmp(name, "bandwidth")) {
               ok = n <= UINT_MAX;
               if (ok) {
                  rec->preset.bandwidth_hz = (unsigned)n;
               }
            } else if (ok) {
               ok = n <= UINT_MAX;
               if (ok) {
                  rec->preset.tx_power = (unsigned)n;
               }
            }
         } else {
            ok = FALSE;
         }
      }
      g_free(identity);
      g_free(slot_text);
      g_free(group);
   }
   GArray *items = g_array_sized_new(FALSE, FALSE, sizeof(rr_channel_preset_t), records->len);
   for (guint i = 0; ok && i < records->len; i++) {
      ImportRecord *rec = g_ptr_array_index(records, i);
      if ((rec->seen & 7) != 7 || !rr_channel_preset_valid(&rec->preset)) {
         ok = FALSE;
         break;
      }
      g_array_append_val(items, rec->preset);
   }
   if (ok) {
      ok = rr_channel_preset_replace_many((const rr_channel_preset_t *)items->data, items->len, replace);
   }
   if (!ok) {
      set_error(error, "Invalid channel record or database write failed; no records imported");
   }
   g_array_unref(items);
   g_hash_table_destroy(indices);
   g_ptr_array_unref(records);
   dict_free(d);
   return ok;
}
typedef struct {
   dict *d;
   gboolean ok;
} Export;
static void export_one(const rr_channel_preset_t *p, void *user) {
   Export *state = user;
   if (!state->ok) {
      return;
   }
   if (!valid_group(p->group)) {
      state->ok = FALSE;
      return;
   }
   GString *encoded = g_string_new("groups.");
   for (const char *part = p->group; *part; part++) {
      if (*part == '.' || *part == '\\') {
         g_string_append_c(encoded, '\\');
      }
      g_string_append_c(encoded, *part);
   }
   g_string_append_printf(encoded, ".%u.", p->slot);
   char *prefix = g_string_free(encoded, FALSE);
   char *key = NULL;
#define PUT_STR(field, val)                                                                                                                                    \
   do {                                                                                                                                                        \
      key = g_strconcat(prefix, field, NULL);                                                                                                                  \
      if (dict_add(state->d, key, val))                                                                                                                        \
         state->ok = FALSE;                                                                                                                                    \
      g_free(key);                                                                                                                                             \
   } while (0)
   PUT_STR("name", p->name);
   PUT_STR("mode", p->mode);
   char width[32];
   g_snprintf(width, sizeof(width), "%u", p->bandwidth_hz);
   PUT_STR("bandwidth", width);
   if (p->notes[0]) {
      PUT_STR("notes", p->notes);
   }
#undef PUT_STR
   key = g_strconcat(prefix, "freq", NULL);
   if (dict_add_ullong(state->d, key, p->frequency_hz)) {
      state->ok = FALSE;
   }
   g_free(key);
   key = g_strconcat(prefix, "tx_power", NULL);
   if (dict_add_uint(state->d, key, p->tx_power)) {
      state->ok = FALSE;
   }
   g_free(key);
   g_free(prefix);
}
bool rr_channel_preset_export(const char *filename, char **error) {
   if (error) {
      *error = NULL;
   }
   if (!filename || !*filename) {
      set_error(error, "Missing filename");
      return false;
   }
   dict *d = dict_new();
   if (!d) {
      set_error(error, "Unable to allocate channel library");
      return false;
   }
   Export state = {.d = d, .ok = TRUE};
   rr_channel_preset_foreach(export_one, &state);
   char *json = state.ok ? dict2json_escaped(d) : NULL;
   GError *write_error = NULL;
   gboolean ok = json && g_file_set_contents(filename, json, -1, &write_error);
   if (!ok && error) {
      *error = g_strdup(write_error ? write_error->message : "Unable to export presets");
   }
   g_clear_error(&write_error);
   free(json);
   dict_free(d);
   return ok;
}
typedef struct {
   const rr_channel_preset_t *preset;
   const char *room, *vfo;
   rrconn_t *connection;
   bool success;
} ApplyContext;
static void apply_on_connection(void *user) {
   ApplyContext *ctx = user;
   const rr_channel_preset_t *p = ctx->preset;
   const char *room = ctx->room, *vfo = ctx->vfo;
   if (rrclient_media_sdr_vfo(room, NULL, 0, NULL, NULL, NULL)) {
      if (p->frequency_hz > UINT32_MAX) {
         return;
      }
      ctx->success = rrclient_media_sdr_tune(room, (uint32_t)p->frequency_hz, p->mode);
      return;
   }
   if (!ctx->connection || p->frequency_hz > LONG_MAX) {
      return;
   }
   bool ok = ws_send_freq_cmd_in_room(ctx->connection, vfo, (long)p->frequency_hz, room);
   ok = ws_send_mode_cmd_in_room(ctx->connection, vfo, p->mode, room) && ok;
   if (p->bandwidth_hz) {
      char width[32];
      g_snprintf(width, sizeof(width), "%u", p->bandwidth_hz);
      ok = ws_send_width_cmd_in_room(ctx->connection, vfo, width, room) && ok;
   }
   ctx->success = ok;
}
bool rr_channel_preset_apply_profile(const rr_channel_preset_t *p, const char *profile, const char *room, const char *vfo) {
   if (!rr_channel_preset_valid(p) || !room || !*room) {
      return false;
   }
   if (vfo && *vfo && (vfo[1] || (vfo[0] != 'A' && vfo[0] != 'B'))) {
      return false;
   }
   const char *target_vfo = vfo && *vfo ? vfo : "A";
   /* No transmitter control: power is intentionally not applied. */
   if (!g_ascii_strcasecmp(room, "&local-sdr")) {
      bool ok = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_FREQUENCY, target_vfo[0], p->frequency_hz, NULL);
      ok = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_MODE, target_vfo[0], 0, p->mode) && ok;
      if (p->bandwidth_hz) {
         char width[32];
         g_snprintf(width, sizeof(width), "%u", p->bandwidth_hz);
         ok = rrclient_local_bridge_request_tune(RR_LOCAL_TUNE_WIDTH, target_vfo[0], 0, width) && ok;
      }
      return ok;
   }
   rrconn_t *connection = profile && *profile ? rrclient_connection_find(profile) : rrclient_active_connection();
   if (!connection) {
      return false;
   }
   ApplyContext ctx = {.preset = p, .room = room, .vfo = target_vfo, .connection = connection};
   rrclient_connection_dispatch(connection, apply_on_connection, &ctx);
   return ctx.success;
}
bool rr_channel_preset_apply(const rr_channel_preset_t *p, const char *room, const char *vfo) {
   return rr_channel_preset_apply_profile(p, NULL, room, vfo);
}

/* Add only new OZ7IGY factory slots to an already-seeded client.db.
 * Never re-import the whole reference library on upgrade: that could
 * overwrite WWV/other groups edited by the operator.
 *
 * The canonical source remains config/radio.channels.json; no separate
 * hard-coded frequencies or second version of the channel table.
 */
static bool seed_oz7igy_reference(void) {
   char *done = rrclient_database_setting_get("channel.presets.oz7igy.2026");
   bool seeded = done && !strcmp(done, "true");
   g_free(done);
   if (seeded) {
      return true;
   }

   const char *paths[] = {"/usr/share/rustyrig/channels/radio.channels.json", "config/radio.channels.json"};
   for (unsigned path = 0; path < G_N_ELEMENTS(paths); path++) {
      gchar *data = NULL;
      if (!g_file_get_contents(paths[path], &data, NULL, NULL)) {
         continue;
      }
      dict *d = json2dict_escaped(data);
      g_free(data);
      if (!d) {
         continue;
      }
      bool ok = true;
      for (unsigned slot = 0; slot < 12 && ok; slot++) {
         rr_channel_preset_t preset = {0}, existing = {0};
         preset.slot = slot;
         g_strlcpy(preset.group, "OZ7IGY", sizeof(preset.group));
         char key[96];
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.name", slot);
         const char *name = dict_get(d, key, NULL);
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.mode", slot);
         const char *mode = dict_get(d, key, NULL);
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.notes", slot);
         const char *notes = dict_get(d, key, "");
         if (!name || !mode || !notes || strlen(name) >= sizeof(preset.name) || strlen(mode) >= sizeof(preset.mode) || strlen(notes) >= sizeof(preset.notes)) {
            ok = false;
            break;
         }
         g_strlcpy(preset.name, name, sizeof(preset.name));
         g_strlcpy(preset.mode, mode, sizeof(preset.mode));
         g_strlcpy(preset.notes, notes, sizeof(preset.notes));
         uint64_t freq = 0, width = 0, power = 0;
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.freq", slot);
         ok = numeric_field(d, key, &freq);
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.bandwidth", slot);
         ok = ok && numeric_field(d, key, &width);
         g_snprintf(key, sizeof(key), "groups.OZ7IGY.%u.tx_power", slot);
         ok = ok && numeric_field(d, key, &power);
         if (!ok || width > UINT_MAX || power != 0) {
            break;
         }
         preset.frequency_hz = freq;
         preset.bandwidth_hz = (unsigned)width;
         preset.tx_power = 0;
         if (!rr_channel_preset_valid(&preset)) {
            ok = false;
            break;
         }
         /* User-modified entries are strictly preserved. */
         if (!rr_channel_preset_load("OZ7IGY", slot, &existing)) {
            ok = rr_channel_preset_save(&preset);
         }
      }
      dict_free(d);
      if (ok) {
         return rrclient_database_setting_set("channel.presets.oz7igy.2026", "true");
      }
      /* A partial write is safe: retries skip all existing slots. */
   }
   return false;
}

static void count_preset(const rr_channel_preset_t *preset, void *data) {
   (void)preset;
   ++*(unsigned *)data;
}
bool rr_channel_preset_seed_defaults(void) {
   char *done = rrclient_database_setting_get("channel.presets.seeded");
   bool seeded = done && !strcmp(done, "true");
   g_free(done);
   if (seeded) {
      return seed_oz7igy_reference();
   }
   unsigned count = 0;
   rr_channel_preset_foreach(count_preset, &count);
   if (count > 0) {
      return rrclient_database_setting_set("channel.presets.seeded", "true") && seed_oz7igy_reference();
   }
   /* The installed copy is a reference library, not an operator-owned
    * config file. Source checkouts can seed from config/ as well. */
   const char *paths[] = {"/usr/share/rustyrig/channels/radio.channels.json", "config/radio.channels.json"};
   for (unsigned i = 0; i < G_N_ELEMENTS(paths); i++) {
      if (!g_file_test(paths[i], G_FILE_TEST_IS_REGULAR)) {
         continue;
      }
      char *error = NULL;
      bool ok = rr_channel_preset_import(paths[i], false, &error);
      if (!ok) {
         g_warning("Unable to load default channel memories %s: %s", paths[i], error ? error : "unknown error");
      }
      g_free(error);
      if (ok) {
         return rrclient_database_setting_set("channel.presets.seeded", "true");
      }
   }
   /* Retry on next startup if no reference asset is installed. */
   return false;
}

/* The GTK frontend has its own thread: never mutate the global connection
 * context from a click callback. The core owns server selection/tuning. */
#define RR_CHANNEL_APPLY_EVENT "client.channel.preset.apply"
typedef struct {
   rr_channel_preset_t preset;
   char profile[128], room[128], vfo[4];
} ChannelApplyRequest;
static rr_event_token_t channel_apply_token;
static void channel_apply_received(const rr_event_message_t *message, void *user) {
   (void)user;
   if (!message || !message->payload || message->length != sizeof(ChannelApplyRequest)) {
      return;
   }
   const ChannelApplyRequest *req = message->payload;
   if (!memchr(req->room, 0, sizeof(req->room)) || !memchr(req->profile, 0, sizeof(req->profile)) || !memchr(req->vfo, 0, sizeof(req->vfo))) {
      return;
   }
   rr_channel_preset_apply_profile(&req->preset, req->profile, req->room, req->vfo);
}
bool rr_channel_preset_request_apply(const rr_channel_preset_t *preset, const char *profile, const char *room, const char *vfo) {
   if (!rr_channel_preset_valid(preset) || !room || !*room || strlen(room) >= sizeof(((ChannelApplyRequest *)0)->room) ||
       (profile && strlen(profile) >= sizeof(((ChannelApplyRequest *)0)->profile)) || (vfo && (*vfo && (vfo[1] || (vfo[0] != 'A' && vfo[0] != 'B'))))) {
      return false;
   }
   ChannelApplyRequest req = {.preset = *preset};
   g_strlcpy(req.room, room, sizeof(req.room));
   if (profile) {
      g_strlcpy(req.profile, profile, sizeof(req.profile));
   }
   g_strlcpy(req.vfo, vfo && *vfo ? vfo : "A", sizeof(req.vfo));
   event_emit_message(&(rr_event_message_t){.name = RR_CHANNEL_APPLY_EVENT, .sender = "gtk", .payload = &req, .length = sizeof(req)});
   return true;
}
void rr_channel_preset_events_init(void) {
   if (!channel_apply_token) {
      channel_apply_token = event_on_message_domain_token(RR_CHANNEL_APPLY_EVENT, channel_apply_received, NULL, "core");
   }
}
void rr_channel_preset_events_shutdown(void) {
   if (channel_apply_token) {
      event_off_token(channel_apply_token);
   }
   channel_apply_token = 0;
}
