// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Focused Phase 2 tests for the runtime rig and backend-instance registry.
#if __has_include("build_config.h")
#include "build_config.h"
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <librrprotocol/rrprotocol.h>
#include <rrserver/backend.h>
#include <rrserver/backend.worker.h>
#include <rrserver/globalstate.h>
#include <rrserver/rig.compat.h>
#include <rrserver/rig.properties.h>
#include <rrserver/rig.registry.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
#endif

time_t now = 100;
bool dying;
bool restarting;
struct GlobalState rig;

/* A registry-only fixture has no active PTT session. */
rrconn_t *whos_talking(void) {
   return NULL;
}

void rr_backend_register_builtin_types(void) {
}

#ifdef USE_SQLITE
sqlite3 *masterdb;
static bool identity_failure;
static bool rig_identity_failure;
static bool vfo_identity_failure;
char *db_rig_uuid_get_or_create(sqlite3 *db, const char *identity_namespace, const char *alias) {
   (void)identity_namespace;

   if (!db || identity_failure || (rig_identity_failure && strcmp(alias, "@node"))) {
      return NULL;
   }

   return strdup(!strcmp(alias, "@node")   ? "00000000-0000-4000-8000-000000000001"
                 : !strcmp(alias, "first") ? "00000000-0000-4000-8000-000000000002"
                                           : "00000000-0000-4000-8000-000000000003");
}

char *db_vfo_uuid_get_or_create(sqlite3 *db, const char *rig_uuid, const char *alias) {
   (void)alias;

   if (!db || identity_failure || vfo_identity_failure) {
      return NULL;
   }

   return strdup(!strcmp(rig_uuid, "00000000-0000-4000-8000-000000000002") ? "00000000-0000-4000-8000-000000000004" : "00000000-0000-4000-8000-000000000005");
}

#endif

typedef struct fake_backend {
   float requested_power;
   long observed_frequency;
   long requested_frequency;
   int controls;
   int polls;
   bool fail_poll;
   char config_token[32];
} fake_backend_t;

static int broadcasts;
static long last_broadcast_frequency;
static int live_backends;

void ws_broadcast_dict(rrconn_t *sender, dict *message, int data_type) {
   (void)sender;
   assert(data_type == WEBSOCKET_OP_TEXT);
   broadcasts++;
   last_broadcast_frequency = dict_get_long(message, "cat.state.freq", -1);
}

bool ws_send_dict(rrconn_t *sender, rrconn_t *dest, dict *message, int data_type) {
   (void)sender;
   (void)dest;
   (void)message;
   (void)data_type;

   return false;
}

static fake_backend_t *fake_data(rr_backend_t *backend) {
   return rr_backend_instance_data(backend);
}

static bool fake_create(rr_backend_t *backend) {
   if (rr_backend_config_get_bool(backend, "fail-create", false)) {
      return true;
   }
   fake_backend_t *data = calloc(1, sizeof(*data));

   if (!data) {
      return true;
   }
   data->observed_frequency = !strcmp(rr_backend_instance_alias(backend), "rig0") ? 14074000 : 7074000;
   const char *token = rr_backend_config_get(backend, "test-token");
   snprintf(data->config_token, sizeof(data->config_token), "%s", token ? token : rr_backend_instance_alias(backend));
   rr_backend_instance_set_data(backend, data);
   live_backends++;

   return false;
}

static void fake_destroy(rr_backend_t *backend) {
   if (fake_data(backend)) {
      live_backends--;
   }
   free(fake_data(backend));
   rr_backend_instance_set_data(backend, NULL);
}

static bool fake_vfo_supported(rr_backend_t *backend, rr_server_vfo_t *vfo) {
   rr_vfo_t index;

   return rr_server_vfo_owner(vfo) == backend->owner && rr_server_vfo_native_index(vfo, &index) && index == VFO_A;
}

static bool fake_power_set(rr_backend_t *backend, rr_server_vfo_t *vfo, float power) {
   assert(fake_vfo_supported(backend, vfo));
   fake_data(backend)->requested_power = power;

   return false;
}

static bool fake_freq_set(rr_backend_t *backend, rr_server_vfo_t *vfo, int freq) {
   fake_backend_t *data = fake_data(backend);
   assert(fake_vfo_supported(backend, vfo));
   data->controls++;
   data->requested_frequency = freq;

   return false;
}

static bool fake_mode_set(rr_backend_t *backend, rr_server_vfo_t *vfo, rr_mode_t mode) {
   (void)backend;
   (void)vfo;
   (void)mode;

   return false;
}

static bool fake_ptt_get(rr_backend_t *backend, rr_server_vfo_t *vfo) {
   (void)backend;
   (void)vfo;

   return false;
}

static int fake_widths_get(rr_backend_t *backend, rr_server_vfo_t *vfo, int *widths, int max) {
   (void)backend;
   (void)vfo;

   if (!widths || max < 3) {
      return 0;
   }
   widths[0] = 1800;
   widths[1] = 3000;
   widths[2] = 3600;

   return 3;
}

static rr_vfo_data_t *fake_poll(rr_backend_t *backend, rr_server_vfo_t *vfo) {
   fake_backend_t *data = fake_data(backend);
   data->polls++;

   if (data->fail_poll) {
      return NULL;
   }
   char property[RR_PROPERTY_NAME_MAX];
   assert(rr_property_vfo_name(property, sizeof(property), 'A', RR_PROP_VFO_FREQUENCY));
   dict_value_t value = {.l = data->observed_frequency};
   assert(rr_backend_property_observe(backend, vfo, RR_PROP_VFO_FREQUENCY, VAL_LONG, &value) != RR_PROPERTY_ERROR);
   value.s = "USB";
   assert(rr_property_vfo_name(property, sizeof(property), 'A', RR_PROP_VFO_MODE));
   assert(rr_backend_property_observe(backend, vfo, RR_PROP_VFO_MODE, VAL_STR, &value) != RR_PROPERTY_ERROR);
   value.i = 3000;
   assert(rr_property_vfo_name(property, sizeof(property), 'A', RR_PROP_VFO_WIDTH));
   assert(rr_backend_property_observe(backend, vfo, RR_PROP_VFO_WIDTH, VAL_INT, &value) != RR_PROPERTY_ERROR);

   rr_vfo_data_t *result = calloc(1, sizeof(*result));

   if (!result) {
      return NULL;
   }
   assert(fake_vfo_supported(backend, vfo));
   assert(rr_server_vfo_native_index(vfo, &result->id));
   result->freq = data->observed_frequency;
   result->mode = MODE_USB;
   result->width = 3000;

   return result;
}

static const rr_backend_funcs_t fake_api = {
   .create = fake_create,
   .destroy = fake_destroy,
   .poll_state = fake_poll,
   .vfo_supported = fake_vfo_supported,
   .freq_set = fake_freq_set,
   .power_set = fake_power_set,
   .mode_set = fake_mode_set,
   .ptt_get = fake_ptt_get,
   .widths_get = fake_widths_get,
};

const rr_backend_type_t rr_backend_internal = {
   .name = "fake",
   .description = "test backend",
   .uses_property_state = true,
   .api = &fake_api,
};
/* Exercise Hamlib worker lifecycle without opening physical hardware. */
static const rr_backend_type_t isolated_hamlib_fixture = {
   .name = "hamlib",
   .description = "isolated restart fixture",
   .uses_property_state = true,
   .api = &fake_api,
};

#ifdef USE_HAMLIB
const rr_backend_type_t rr_backend_hamlib = {
   .name = "fake-hamlib",
   .description = "test placeholder",
   .uses_property_state = true,
   .api = &fake_api,
};
#endif

static void ignore_property_event(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)client;
   (void)user;
}

static bool compat_supported(rr_server_rig_t *radio, rr_vfo_t vfo, void *user) {
   assert(radio == user);

   return vfo == VFO_A;
}

static bool compat_ptt(rr_server_rig_t *radio, rr_vfo_t vfo, void *user) {
   assert(radio == user);
   (void)vfo;

   return false;
}

static int compat_widths(rr_server_rig_t *radio, rr_vfo_t vfo, int *widths, int max, void *user) {
   assert(radio == user);
   (void)vfo;

   if (max < 3) {
      return 0;
   }
   widths[0] = 1800;
   widths[1] = 3000;
   widths[2] = 3600;

   return 3;
}

static void define_properties(rr_server_rig_t *radio) {
   char uuid[64];
   snprintf(uuid, sizeof(uuid), "%s-vfo-a", rr_server_rig_id(radio));
   assert(rr_server_vfo_add(radio, uuid, "A", "A", RR_VFO_PERSISTENT));
   assert(!rr_rig_define_vfo_properties(radio, 'A'));
}

static long read_frequency(rr_server_rig_t *radio) {
   char property[RR_PROPERTY_NAME_MAX];
   rr_property_snapshot_t snapshot = {0};
   assert(rr_property_vfo_name(property, sizeof(property), 'A', RR_PROP_VFO_FREQUENCY));
   assert(rr_rig_property_read(radio, property, &snapshot));
   assert(snapshot.known);

   return snapshot.value.l;
}

int main(void) {
   cfg = dict_new();
   default_cfg = dict_new();
   assert(cfg && default_cfg);
   dict_add(cfg, "rig:rig0.state-interval", "15");
   event_init();
   event_on(RR_PROPERTY_CHANGED_EVENT, ignore_property_event, NULL);
   assert(rr_backend_type_register(&rr_backend_internal));
   assert(rr_backend_type_find("fake") == &rr_backend_internal);

   rig.rigs = rr_rig_registry_new();
   assert(rig.rigs);
   const char *uuid_a = "11111111-1111-4111-8111-111111111111";
   const char *uuid_b = "22222222-2222-4222-8222-222222222222";
   rr_server_rig_t *radio_a = rr_rig_registry_add(rig.rigs, uuid_a, "rig0", "Radio A", &rr_backend_internal);
   rr_server_rig_t *radio_b = rr_rig_registry_add(rig.rigs, uuid_b, "rig1", "Radio B", &rr_backend_internal);
   assert(radio_a && radio_b && radio_a != radio_b);
   assert(rr_rig_registry_count(rig.rigs) == 2);
   assert(rr_rig_registry_find_uuid(rig.rigs, uuid_a) == radio_a);
   assert(rr_rig_registry_find_uuid(rig.rigs, uuid_b) == radio_b);
   assert(rr_rig_registry_find_alias(rig.rigs, "rig0") == radio_a);
   assert(rr_rig_registry_find_alias(rig.rigs, "rig1") == radio_b);
   assert(strcmp(rr_server_rig_id(radio_a), rr_server_rig_id(radio_b)));
   assert(rr_server_rig_backend(radio_a) != rr_server_rig_backend(radio_b));
   assert(rr_server_rig_backend(radio_a)->type == rr_server_rig_backend(radio_b)->type);
   assert(fake_data(rr_server_rig_backend(radio_a)) != fake_data(rr_server_rig_backend(radio_b)));
   define_properties(radio_a);
   define_properties(radio_b);

   assert(!rr_rig_registry_set_default(rig.rigs, radio_a));
   assert(rr_rig_registry_default(rig.rigs) == radio_a);
   assert(rr_rig_registry_remove(rig.rigs, uuid_a));
   rr_cat_compat_ops_t compat_ops = {
      .vfo_supported = compat_supported,
      .ptt_get = compat_ptt,
      .widths_get = compat_widths,
      .user = radio_a,
   };
   rig.default_cat = rr_cat_compat_new(radio_a, &compat_ops);
   assert(rig.default_cat);

   /* The non-default rig observes independently and cannot publish cat.state. */
   rr_server_vfo_t *vfo_a = rr_server_vfo_find_alias(radio_a, "A");
   rr_server_vfo_t *vfo_b = rr_server_vfo_find_alias(radio_b, "A");
   assert(vfo_a && vfo_b && vfo_a != vfo_b);
   assert(!rr_backend_poll_rig(radio_b, vfo_b));
   assert(read_frequency(radio_b) == 7074000);
   assert(broadcasts == 0);
   assert(!rr_backend_poll_rig(radio_a, vfo_a));
   assert(read_frequency(radio_a) == 14074000);
   assert(read_frequency(radio_b) == 7074000);
   assert(broadcasts == 1);
   assert(last_broadcast_frequency == 14074000);

   char frequency[RR_PROPERTY_NAME_MAX];
   assert(rr_property_vfo_name(frequency, sizeof(frequency), 'A', RR_PROP_VFO_FREQUENCY));
   rr_control_request_t request_a = {
      .rig = radio_a,
      .property = frequency,
      .value_type = VAL_LONG,
      .value.l = 14200000,
      .source = "test",
   };
   rr_control_request_t request_b = {
      .rig = radio_b,
      .property = frequency,
      .value_type = VAL_LONG,
      .value.l = 7100000,
      .source = "test",
   };
   assert(rr_rig_control(&request_a) == RR_CONTROL_OK);
   assert(fake_data(rr_server_rig_backend(radio_a))->controls == 1);
   assert(fake_data(rr_server_rig_backend(radio_b))->controls == 0);
   assert(rr_rig_control(&request_b) == RR_CONTROL_OK);
   assert(fake_data(rr_server_rig_backend(radio_a))->controls == 1);
   assert(fake_data(rr_server_rig_backend(radio_b))->controls == 1);
   assert(fake_data(rr_server_rig_backend(radio_a))->requested_frequency == 14200000);
   assert(fake_data(rr_server_rig_backend(radio_b))->requested_frequency == 7100000);
   /* Successful controls do not overwrite observations. */
   assert(read_frequency(radio_a) == 14074000);
   assert(read_frequency(radio_b) == 7074000);

   fake_backend_t *data_a = fake_data(rr_server_rig_backend(radio_a));
   fake_backend_t *data_b = fake_data(rr_server_rig_backend(radio_b));
   assert(!rr_backend_power_set_rig(radio_b, vfo_b, 25));
   assert(data_b->requested_power == 25 && data_a->requested_power == 0);
   assert(rr_backend_power_set_rig(radio_a, vfo_b, 30));
   assert(data_b->requested_power == 25 && data_a->requested_power == 0);
   data_a->polls = data_b->polls = 0;
   data_b->fail_poll = true;
   assert(rr_backend_poll_all());
   assert(data_a->polls == 1);
   assert(data_b->polls == 1);

   rr_cat_compat_free(rig.default_cat);
   rig.default_cat = NULL;
   assert(!rr_rig_registry_remove(rig.rigs, uuid_b));
   assert(rr_rig_registry_count(rig.rigs) == 1);
   assert(rr_rig_registry_find_uuid(rig.rigs, uuid_a) == radio_a);
   assert(read_frequency(radio_a) == 14074000);
   assert(rr_rig_registry_find_uuid(rig.rigs, uuid_b) == NULL);

   rr_rig_registry_free(rig.rigs);
   rig.rigs = NULL;
   assert(live_backends == 0);

   /* Full configuration startup: two instances of one backend receive only their scoped values and an explicit default selection. */
   dict_add(cfg, "station.name", "test-node");
   /* The runtime config layer now queries SQLite for optional rig
    * overrides. Keep identity helpers mocked, but use a real memory DB. */
   assert(sqlite3_open(":memory:", &masterdb) == SQLITE_OK);
   dict_add(cfg, "rig.instances", "first second");
   dict_add(cfg, "rig.default", "second");
   dict_add(cfg, "rig:first.backend", "fake");
   dict_add(cfg, "rig:first.name", "First radio");
   dict_add(cfg, "rig:first.vfos", "A");
   dict_add(cfg, "rig:first.test-token", "alpha");
   dict_add(cfg, "rig:second.backend", "fake");
   dict_add(cfg, "rig:second.name", "Second radio");
   dict_add(cfg, "rig:second.vfos", "A");
   dict_add(cfg, "rig:second.test-token", "beta");
   assert(!rr_backend_init());
   assert(rr_rig_registry_count(rig.rigs) == 2);
   rr_server_rig_t *first = rr_rig_registry_find_alias(rig.rigs, "first");
   rr_server_rig_t *second = rr_rig_registry_find_alias(rig.rigs, "second");
   assert(first && second && first != second);
   assert(rr_rig_registry_default(rig.rigs) == second);
   assert(!strcmp(rr_rig_registry_alias(rig.rigs, first), "first"));
   assert(!strcmp(rr_rig_registry_public_alias(rig.rigs, second), "rig0"));
   assert(!strcmp(rr_rig_registry_public_alias(rig.rigs, first), "rig1"));
   assert(rr_rig_registry_find_public_alias(rig.rigs, "rig1") == first);
   assert(!rr_rig_registry_find_public_alias(rig.rigs, "first"));
   assert(!strcmp(fake_data(rr_server_rig_backend(first))->config_token, "alpha"));
   assert(!strcmp(fake_data(rr_server_rig_backend(second))->config_token, "beta"));
   assert(rr_server_rig_backend(first)->type == rr_server_rig_backend(second)->type);
   /* Live worker recreation is deliberately limited to isolated Hamlib.
    * A different backend type must be rejected without halting its rig. */
   assert(!rr_backend_restart_hamlib("first"));
   assert(!rr_rig_halted(first));
#ifdef USE_SQLITE
   assert(rr_backend_type_register(&isolated_hamlib_fixture));
   const char *test_uuid = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
   rr_server_rig_t *test_radio = rr_rig_registry_add(rig.rigs, test_uuid, "hamtest", "Hamlib restart fixture", &isolated_hamlib_fixture);
   assert(test_radio);
   rr_backend_t *test_backend = rr_server_rig_backend(test_radio);
   assert(test_backend && !strcmp(fake_data(test_backend)->config_token, "hamtest"));
   assert(!rr_backend_worker_start(test_backend, NULL));
   assert(sqlite3_exec(masterdb,
                       "CREATE TABLE IF NOT EXISTS server_rig_backend_settings("
                       "alias TEXT NOT NULL,key TEXT NOT NULL,value TEXT NOT NULL,"
                       "PRIMARY KEY(alias,key))",
                       NULL, NULL, NULL) == SQLITE_OK);
   assert(sqlite3_exec(masterdb,
                       "INSERT INTO server_rig_backend_settings(alias,key,value) "
                       "VALUES('hamtest','test-token','after-restart')",
                       NULL, NULL, NULL) == SQLITE_OK);
   assert(rr_backend_restart_hamlib("hamtest"));
   assert(!rr_rig_halted(test_radio));
   assert(test_backend->worker);
   assert(fake_data(test_backend));
   assert(!strcmp(fake_data(test_backend)->config_token, "after-restart"));
   assert(rr_rig_registry_find_alias(rig.rigs, "hamtest") == test_radio);
   assert(!strcmp(rr_server_rig_id(test_radio), test_uuid));
   /* A failed replacement constructor must never rearm the rig or leave
    * an invalid worker pointer after the previous worker was stopped. */
   assert(sqlite3_exec(masterdb,
                       "INSERT INTO server_rig_backend_settings(alias,key,value) "
                       "VALUES('hamtest','fail-create','true')",
                       NULL, NULL, NULL) == SQLITE_OK);
   assert(!rr_backend_restart_hamlib("hamtest"));
   assert(rr_rig_halted(test_radio));
   assert(!test_backend->worker);
   assert(!fake_data(test_backend));
   assert(!rr_rig_registry_remove(rig.rigs, test_uuid));
#endif
   assert(strcmp(rr_server_rig_id(first), rr_server_rig_id(second)));
   rr_server_vfo_t *first_a = rr_server_vfo_find_alias(first, "A");
   rr_server_vfo_t *second_a = rr_server_vfo_find_alias(second, "A");
   assert(first_a && second_a && first_a != second_a);
   assert(strcmp(rr_server_vfo_id(first_a), rr_server_vfo_id(second_a)));
   assert(rr_rig_registry_find_vfo_uuid(rig.rigs, rr_server_vfo_id(first_a)) == first_a);
   rr_backend_fini();
   assert(!rig.rigs && !rig.default_cat && live_backends == 0);

   /* A disabled configured rig must not execute its constructor, even if
    * that constructor would fail or contact unavailable physical hardware. */
   dict_add(cfg, "rig:second.fail-create", "true");
   dict_add(cfg, "rig:second.enabled", "false");
   assert(!rr_backend_init());
   rr_server_rig_t *disabled = rr_rig_registry_find_alias(rig.rigs, "second");
   assert(disabled && rr_rig_halted(disabled) && !rr_server_rig_backend(disabled));
   assert(rr_server_vfo_count(disabled) == 1);
   assert(live_backends == 1);
   rr_backend_drain_all();
   (void)rr_backend_poll_all();
   rr_backend_fini();
   assert(live_backends == 0);
   dict_del(cfg, "rig:second.enabled");
   dict_del(cfg, "rig:second.fail-create");

   /* Duplicate aliases and invalid backend names are deterministic startup failures and always tear down partially constructed instances. */
   dict_add(cfg, "rig.instances", "first first");
   assert(rr_backend_init());
   assert(!rig.rigs && live_backends == 0);
   dict_add(cfg, "rig.instances", "first");
   dict_add(cfg, "rig:first.backend", "missing-backend");
   assert(rr_backend_init());
   assert(!rig.rigs && live_backends == 0);

   dict_add(cfg, "rig.instances", "first second");
   dict_add(cfg, "rig:first.backend", "fake");
   dict_add(cfg, "rig.default", "absent");
   assert(rr_backend_init());
   assert(!rig.rigs && live_backends == 0);
   assert(dict_del(cfg, "rig.default") == 0);
   assert(rr_backend_init());
   assert(!rig.rigs && live_backends == 0);

   /* If the second constructor fails, the first backend is destroyed. */
   dict_add(cfg, "rig.instances", "first second");
   dict_add(cfg, "rig.default", "first");
   dict_add(cfg, "rig:first.backend", "fake");
   dict_add(cfg, "rig:second.backend", "fake");
   dict_add(cfg, "rig:second.fail-create", "true");
   assert(rr_backend_init());
   assert(!rig.rigs && !rig.default_cat && live_backends == 0);

   identity_failure = true;
   assert(rr_backend_init());
   assert(!rig.rigs && !rig.default_cat && live_backends == 0);
   identity_failure = false;
   rig_identity_failure = true;
   assert(rr_backend_init());
   assert(!rig.rigs && !rig.default_cat && live_backends == 0);
   rig_identity_failure = false;
   vfo_identity_failure = true;
   dict_add(cfg, "rig.instances", "first");
   dict_add(cfg, "rig.default", "first");
   assert(rr_backend_init());
   assert(!rig.rigs && !rig.default_cat && live_backends == 0);
   vfo_identity_failure = false;
   assert(sqlite3_close(masterdb) == SQLITE_OK);
   masterdb = NULL;
   assert(rr_backend_init());
   assert(!rig.rigs && live_backends == 0);
   event_shutdown();
   dict_free(cfg);
   cfg = NULL;
   dict_free(default_cfg);
   default_cfg = NULL;
   puts("PASS: independent UUID-addressed rigs and backend instances");

   return 0;
}

void shutdown_rig(uint32_t code) {
   assert(false);
}
