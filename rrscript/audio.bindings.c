/* SPDX-License-Identifier: GPL-2.0-only
 * Native bounded audio synthesis for script-owned named PCM outputs.
 * Graph routing and transmitter permission remain entirely host owned.
 */
#include <rrscript/audio.h>
#include <librustyaxe/tone.h>
#include <librustyaxe/event-bus.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define SCRIPT_AUDIO_PORTS 16u
#define SCRIPT_AUDIO_VOICES 32u
#define SCRIPT_AUDIO_MAX_QUEUED_BYTES (32u * 1024u * 1024u)
typedef struct {
   guint id;
   int16_t *samples;
   size_t frames, offset;
   rrscript_audio_t *owner;
} voice_t;
typedef struct {
   rrscript_audio_port_message_t desc;
   GPtrArray *voices;
} port_t;
struct rrscript_audio {
   rrs_vm_t *vm;
   char block[32]; /* Unqualified name; host exposes rrs.<block> */
   GPtrArray *ports;
   guint tick;
   guint next_voice;
   size_t queued_bytes; /* Includes remaining PCM that is still resident. */
};
static GHashTable *audio_vms;
static bool identifier(const char *id, size_t limit) {
   if (!id || !*id || strlen(id) >= limit) {
      return false;
   }
   for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
      if (!g_ascii_isalnum(*p) && *p != '_' && *p != '-') {
         return false;
      }
   }
   return true;
}
static void voice_free(gpointer v) {
   voice_t *voice = v;
   if (!voice) {
      return;
   }
   if (voice->owner) {
      size_t bytes = voice->frames * sizeof(int16_t);
      if (voice->owner->queued_bytes >= bytes) {
         voice->owner->queued_bytes -= bytes;
      } else {
         voice->owner->queued_bytes = 0;
      }
   }
   free(voice->samples);
   g_free(voice);
}
static void port_free(gpointer v) {
   port_t *p = v;
   if (!p) {
      return;
   }
   g_ptr_array_unref(p->voices);
   g_free(p);
}
static port_t *port_named(const rrscript_audio_t *ctx, const char *name) {
   if (!ctx || !ctx->block[0] || !name) {
      return NULL;
   }
   char id[RR_SCRIPT_AUDIO_PORT_ID];
   g_snprintf(id, sizeof(id), "rrs.%s.%s", ctx->block, name);
   for (guint i = 0; i < ctx->ports->len; i++) {
      port_t *p = g_ptr_array_index(ctx->ports, i);
      if (!strcmp(p->desc.id, id)) {
         return p;
      }
   }
   return NULL;
}
static bool port_taken(const char *id, const rrscript_audio_t *except) {
   if (!audio_vms) {
      return false;
   }
   GHashTableIter it;
   gpointer key, value;
   g_hash_table_iter_init(&it, audio_vms);
   while (g_hash_table_iter_next(&it, &key, &value)) {
      rrscript_audio_t *ctx = value;
      if (ctx == except) {
         continue;
      }
      for (guint i = 0; i < ctx->ports->len; i++) {
         port_t *p = g_ptr_array_index(ctx->ports, i);
         if (!strcmp(p->desc.id, id)) {
            return true;
         }
      }
   }
   return false;
}
static void port_notify(port_t *p, char action) {
   rrscript_audio_port_message_t msg = p->desc;
   msg.action = action;
   rr_event_message_t event = {.name = RR_SCRIPT_AUDIO_PORT_EVENT, .payload = &msg, .length = sizeof(msg)};
   event_emit_message(&event);
}
void rrscript_audio_foreach(rrscript_audio_visit_fn visit, void *user) {
   if (!visit || !audio_vms) {
      return;
   }
   GHashTableIter it;
   gpointer k, v;
   g_hash_table_iter_init(&it, audio_vms);
   while (g_hash_table_iter_next(&it, &k, &v)) {
      rrscript_audio_t *ctx = v;
      for (guint i = 0; i < ctx->ports->len; i++) {
         port_t *p = g_ptr_array_index(ctx->ports, i);
         visit(&p->desc, user);
      }
   }
}
static void finish(const port_t *p, unsigned id, bool stopped) {
   rrscript_audio_finished_message_t result = {.id = id, .stopped = stopped};
   g_strlcpy(result.port, p->desc.id, sizeof(result.port));
   rr_event_message_t event = {.name = stopped ? "sound.stopped" : "sound.finished", .payload = &result, .length = sizeof(result)};
   event_emit_message(&event);
}
static gboolean audio_tick(gpointer user) {
   rrscript_audio_t *ctx = user;
   for (guint i = 0; i < ctx->ports->len; i++) {
      port_t *port = g_ptr_array_index(ctx->ports, i);
      if (port->desc.direction != 'O' || !port->voices->len) {
         continue;
      }
      rrscript_audio_pcm_message_t pcm = {0};
      g_strlcpy(pcm.id, port->desc.id, sizeof(pcm.id));
      pcm.rate = port->desc.rate;
      pcm.frames = pcm.rate / 50;
      int32_t mix[RR_SCRIPT_AUDIO_MAX_FRAMES] = {0};
      guint completed[SCRIPT_AUDIO_VOICES], ncompleted = 0;
      for (gint j = (gint)port->voices->len - 1; j >= 0; j--) {
         voice_t *voice = g_ptr_array_index(port->voices, j);
         size_t left = voice->frames - voice->offset;
         size_t count = MIN((size_t)pcm.frames, left);
         for (size_t k = 0; k < count; k++) {
            mix[k] += voice->samples[voice->offset + k];
         }
         voice->offset += count;
         if (voice->offset >= voice->frames) {
            completed[ncompleted++] = voice->id;
            g_ptr_array_remove_index(port->voices, j);
         }
      }
      for (unsigned k = 0; k < pcm.frames; k++) {
         pcm.samples[k] = (int16_t)CLAMP(mix[k], -32768, 32767);
      }
      rr_event_message_t event = {.name = RR_SCRIPT_AUDIO_PCM_EVENT, .payload = &pcm, .length = sizeof(pcm)};
      event_emit_message(&event);
      /* Completion happens only after the final chunk has been submitted
       * to the core PCM queue. Physical mixer drain remains asynchronous. */
      for (guint j = 0; j < ncompleted; j++) {
         finish(port, completed[j], false);
      }
   }
   /* A completed/aborted sound must not leave a 50 Hz wakeup running
    * forever. Restart the source only on the next enqueue. */
   for (guint i = 0; i < ctx->ports->len; i++) {
      const port_t *port = g_ptr_array_index(ctx->ports, i);
      if (port->voices->len) {
         return G_SOURCE_CONTINUE;
      }
   }
   ctx->tick = 0;
   return G_SOURCE_REMOVE;
}
rrscript_audio_t *rrscript_audio_new(void) {
   rrscript_audio_t *ctx = g_new0(rrscript_audio_t, 1);
   ctx->ports = g_ptr_array_new_with_free_func(port_free);
   return ctx;
}
void rrscript_audio_free(rrscript_audio_t *ctx) {
   if (!ctx) {
      return;
   }
   if (ctx->tick) {
      g_source_remove(ctx->tick);
   }
   if (audio_vms && ctx->vm) {
      g_hash_table_remove(audio_vms, ctx->vm);
      if (g_hash_table_size(audio_vms) == 0) {
         g_clear_pointer(&audio_vms, g_hash_table_destroy);
      }
   }
   for (guint i = 0; i < ctx->ports->len; i++) {
      port_notify(g_ptr_array_index(ctx->ports, i), 'D');
   }
   g_ptr_array_unref(ctx->ports);
   g_free(ctx);
}
static double number(const rrs_value_t *v) {
   if (rrs_value_type(v) == RRS_INT) {
      return (double)rrs_value_int(v);
   }
   if (rrs_value_type(v) == RRS_FLOAT) {
      return rrs_value_float(v);
   }
   return NAN;
}
static bool register_port(rrscript_audio_t *ctx, const char *name, unsigned rate, char direction) {
   if (!identifier(name, 24) || (rate != 16000 && rate != 44100 && rate != 48000) || !ctx->block[0] || ctx->ports->len >= SCRIPT_AUDIO_PORTS) {
      return false;
   }
   port_t *existing = port_named(ctx, name);
   if (existing) {
      return existing->desc.rate == rate && existing->desc.direction == direction;
   }
   port_t *p = g_new0(port_t, 1);
   g_snprintf(p->desc.id, sizeof(p->desc.id), "rrs.%s.%s", ctx->block, name);
   if (port_taken(p->desc.id, ctx)) {
      g_free(p);
      return false;
   }
   p->desc.rate = rate;
   p->desc.direction = direction;
   p->desc.action = 'A';
   p->voices = g_ptr_array_new_with_free_func(voice_free);
   g_ptr_array_add(ctx->ports, p);
   port_notify(p, 'A');
   return true;
}
static unsigned enqueue_id(rrscript_audio_t *ctx, port_t *port, int16_t *samples, size_t frames) {
   if (!samples || !frames || !port || frames > SCRIPT_AUDIO_MAX_QUEUED_BYTES / sizeof(int16_t) ||
       ctx->queued_bytes > SCRIPT_AUDIO_MAX_QUEUED_BYTES - frames * sizeof(int16_t) || port->voices->len >= SCRIPT_AUDIO_VOICES) {
      free(samples);
      return 0;
   }
   voice_t *voice = g_new0(voice_t, 1);
   voice->id = ++ctx->next_voice;
   if (!voice->id) {
      voice->id = ++ctx->next_voice;
   }
   voice->samples = samples;
   voice->frames = frames;
   voice->owner = ctx;
   ctx->queued_bytes += frames * sizeof(int16_t);
   g_ptr_array_add(port->voices, voice);
   if (!ctx->tick) {
      ctx->tick = g_timeout_add(20, audio_tick, ctx);
   }
   return voice->id;
}
unsigned rrscript_audio_play_vm(rrs_vm_t *vm, const char *rtttl, const char *output, float gain) {
   rrscript_audio_t *ctx = audio_vms ? g_hash_table_lookup(audio_vms, vm) : NULL;
   if (!ctx || !rtttl || !output || !isfinite(gain) || gain < 0 || gain > 1) {
      return 0;
   }
   port_t *port = port_named(ctx, output);
   if (!port || port->desc.direction != 'O') {
      return 0;
   }
   int16_t *pcm = NULL;
   size_t frames = 0;
   char error[128] = {0};
   if (rr_tone_rtttl(rtttl, port->desc.rate, RR_TONE_SINE, gain, &pcm, &frames, error, sizeof(error)) != 0) {
      return 0;
   }
   return enqueue_id(ctx, port, pcm, frames);
}
bool rrscript_audio_port_matches_vm(rrs_vm_t *vm, const char *name, const char *qualified) {
   rrscript_audio_t *ctx = audio_vms ? g_hash_table_lookup(audio_vms, vm) : NULL;
   port_t *port = port_named(ctx, name);
   return port && qualified && !strcmp(port->desc.id, qualified);
}
bool rrscript_audio_busy_vm(rrs_vm_t *vm, unsigned id) {
   rrscript_audio_t *ctx = audio_vms ? g_hash_table_lookup(audio_vms, vm) : NULL;
   if (!ctx || !id) {
      return false;
   }
   for (guint i = 0; i < ctx->ports->len; i++) {
      const port_t *p = g_ptr_array_index(ctx->ports, i);
      for (guint j = 0; j < p->voices->len; j++) {
         const voice_t *voice = g_ptr_array_index(p->voices, j);
         if (voice->id == id) {
            return true;
         }
      }
   }
   return false;
}
bool rrscript_audio_stop_vm(rrs_vm_t *vm, unsigned id) {
   rrscript_audio_t *ctx = audio_vms ? g_hash_table_lookup(audio_vms, vm) : NULL;
   if (!ctx || !id) {
      return false;
   }
   for (guint i = 0; i < ctx->ports->len; i++) {
      port_t *p = g_ptr_array_index(ctx->ports, i);
      for (guint j = 0; j < p->voices->len; j++) {
         voice_t *voice = g_ptr_array_index(p->voices, j);
         if (voice->id != id) {
            continue;
         }
         g_ptr_array_remove_index(p->voices, j);
         finish(p, id, true);
         return true;
      }
   }
   return false;
}
static rrs_value_t *native(rrs_vm_t *vm, int argc, const rrs_value_t *const a[], void *user) {
   rrscript_audio_t *ctx = audio_vms ? g_hash_table_lookup(audio_vms, vm) : NULL;
   int op = GPOINTER_TO_INT(user);
   if (!ctx) {
      rrs_vm_raise(vm, "Script audio unavailable");
      return NULL;
   }
   if (op == 1) { /* audio.block(name): must run before port declarations */
      if (argc != 1 || rrs_value_type(a[0]) != RRS_STRING || !identifier(rrs_value_string(a[0]), sizeof(ctx->block))) {
         goto invalid;
      }
      if (ctx->ports->len && strcmp(ctx->block, rrs_value_string(a[0]))) {
         goto invalid;
      }
      g_strlcpy(ctx->block, rrs_value_string(a[0]), sizeof(ctx->block));
      char id[48];
      g_snprintf(id, sizeof(id), "rrs.%s", ctx->block);
      return rrs_string(id);
   }
   if (op == 2 || op == 3) { /* output or input */
      if (argc != 2 || rrs_value_type(a[0]) != RRS_STRING || rrs_value_type(a[1]) != RRS_INT || rrs_value_int(a[1]) < 0 || rrs_value_int(a[1]) > 48000) {
         goto invalid;
      }
      return rrs_boolean(register_port(ctx, rrs_value_string(a[0]), (unsigned)rrs_value_int(a[1]), op == 2 ? 'O' : 'I'));
   }
   if (op == 4 || op == 5) {
      if ((op == 4 && (argc != 2 || rrs_value_type(a[0]) != RRS_STRING)) || (op == 5 && (argc != 3 || !isfinite(number(a[0])) || !isfinite(number(a[1]))))) {
         goto invalid;
      }
      const rrs_value_t *destination = a[op == 4 ? 1 : 2];
      rrs_type_t type = rrs_value_type(destination);
      if (type != RRS_STRING && type != RRS_ARRAY) {
         goto invalid;
      }
      size_t count = type == RRS_STRING ? 1 : rrs_array_length(destination);
      if (!count || count > SCRIPT_AUDIO_PORTS) {
         goto invalid;
      }
      typedef struct {
         port_t *port;
         int16_t *pcm;
         size_t frames;
      } prepared_t;
      prepared_t prepared[SCRIPT_AUDIO_PORTS] = {0};
      char error[128] = {0};
      bool valid = true;
      size_t reserved = 0;
      double hz = 0, duration = 0;
      if (op == 5) {
         hz = number(a[0]);
         duration = number(a[1]);
         if (duration < 1 || duration > 60000 || hz < 20 || hz > 20000 || duration != (double)(unsigned)duration) {
            goto invalid;
         }
      }
      /* Validate and render every destination before enqueuing anything:
       * a bad second output cannot leave the first output half-started. */
      for (size_t i = 0; i < count && valid; i++) {
         const rrs_value_t *v = type == RRS_STRING ? destination : rrs_array_get(destination, i);
         if (!v || rrs_value_type(v) != RRS_STRING) {
            valid = false;
            break;
         }
         port_t *port = port_named(ctx, rrs_value_string(v));
         if (!port || port->desc.direction != 'O' || port->voices->len >= SCRIPT_AUDIO_VOICES) {
            valid = false;
            break;
         }
         for (size_t j = 0; j < i; j++) {
            if (prepared[j].port == port) {
               valid = false;
            }
         }
         if (!valid) {
            break;
         }
         prepared[i].port = port;
         int status =
            op == 4 ? rr_tone_rtttl(rrs_value_string(a[0]), port->desc.rate, RR_TONE_SINE, 0.30f, &prepared[i].pcm, &prepared[i].frames, error, sizeof(error))
                    : rr_tone_beep(hz, (unsigned)duration, port->desc.rate, RR_TONE_SINE, 0.30f, &prepared[i].pcm, &prepared[i].frames, error, sizeof(error));
         if (status != 0) {
            valid = false;
         } else {
            size_t bytes = prepared[i].frames * sizeof(int16_t);
            if (bytes > SCRIPT_AUDIO_MAX_QUEUED_BYTES || reserved > SCRIPT_AUDIO_MAX_QUEUED_BYTES - bytes ||
                ctx->queued_bytes > SCRIPT_AUDIO_MAX_QUEUED_BYTES - reserved - bytes) {
               valid = false;
            } else {
               reserved += bytes;
            }
         }
      }
      if (!valid) {
         for (size_t i = 0; i < count; i++) {
            free(prepared[i].pcm);
         }
         rrs_vm_raise(vm, *error ? error : "Invalid or duplicate sound destination");
         return NULL;
      }
      rrs_value_t *ids = count == 1 ? NULL : rrs_array();
      for (size_t i = 0; i < count; i++) {
         unsigned id = enqueue_id(ctx, prepared[i].port, prepared[i].pcm, prepared[i].frames);
         if (count == 1) {
            return id ? rrs_integer(id) : rrs_null();
         }
         rrs_value_t *value = rrs_integer(id);
         rrs_array_append(ids, value);
         rrs_value_free(value);
      }
      return ids;
   }
   if (op == 6 || op == 7) { /* audio.stop(id) / audio.busy(id) */
      if (argc != 1) {
         goto invalid;
      }
      rrs_type_t type = rrs_value_type(a[0]);
      if (type != RRS_INT && type != RRS_ARRAY) {
         goto invalid;
      }
      size_t count = type == RRS_INT ? 1 : rrs_array_length(a[0]);
      if (count > SCRIPT_AUDIO_PORTS) {
         return rrs_boolean(false);
      }
      bool any = false;
      for (size_t i = 0; i < count; i++) {
         const rrs_value_t *entry = type == RRS_INT ? a[0] : rrs_array_get(a[0], i);
         if (!entry || rrs_value_type(entry) != RRS_INT || rrs_value_int(entry) <= 0 || rrs_value_int(entry) > G_MAXUINT) {
            goto invalid;
         }
         guint id = (guint)rrs_value_int(entry);
         any |= op == 7 ? rrscript_audio_busy_vm(vm, id) : rrscript_audio_stop_vm(vm, id);
      }
      return rrs_boolean(any);
   }
invalid:
   rrs_vm_raise(vm, "Invalid audio.block/output/input, sound.play/beep or audio.stop/busy call");
   return NULL;
}
bool rrscript_audio_register(rrscript_audio_t *ctx, rrs_vm_t *vm) {
   if (!ctx || !vm) {
      return false;
   }
   ctx->vm = vm;
   if (!audio_vms) {
      audio_vms = g_hash_table_new(g_direct_hash, g_direct_equal);
   }
   g_hash_table_insert(audio_vms, vm, ctx);
#define REG(name, op) rrs_vm_register_native(vm, name, native, GINT_TO_POINTER(op))
   bool ok = REG("audio.block", 1) && REG("audio.output", 2) && REG("audio.input", 3) && REG("sound.play", 4) && REG("sound.beep", 5) && REG("audio.stop", 6) &&
             REG("audio.busy", 7) && REG("sound.stop", 6) && REG("sound.busy", 7);
#undef REG
   return ok;
}
