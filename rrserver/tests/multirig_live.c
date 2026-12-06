// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Real internal/Hamlib registry diagnostic; no client discovery required.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <glib.h>
#include <librustyaxe/core.h>
#include <librustyaxe/event-bus.h>
#include <librrprotocol/rrprotocol.h>
#include <rrserver/backend.h>
#include <rrserver/backend.worker.h>
#include <stdatomic.h>
#include <rrserver/database.h>
#include <rrserver/globalstate.h>
#include <rrserver/cfg.rig.h>
#include <rrserver/rig.properties.h>
#include <rrserver/rig.registry.h>

/* This CAT/identity fixture deliberately has no audio listener or media graph. */
bool rrserver_media_rx_requested(rr_server_rig_t *radio) {
   (void)radio;

   return false;
}

/* Dynamic receiver provisioning is outside this control-only fixture. */
bool rrserver_media_add_rig(rr_server_rig_t *radio) {
   (void)radio;
   assert(!"unexpected dynamic receiver in control-only fixture");

   return false;
}

void rrserver_media_rx_pcm(rr_server_rig_t *radio, const void *samples, size_t len) {
   (void)radio;
   (void)samples;
   (void)len;
   assert(!"unexpected bridge audio in control-only fixture");
}

extern defconfig_t defcfg[];
time_t now;
bool dying;
bool restarting;
struct GlobalState rig;

/* Control/identity fixture has no PTT client or built-in Yaesu device. */
rrconn_t *whos_talking(void) {
   return NULL;
}
void rr_backend_yaesu_register(void) {
}

/* Standalone Hamlib rig/identity diagnostic: register only the backend under
 * test and the built-in reference rig. Bridge, Yaesu and WebSDR have their
 * own suites and must not pull network/ACL/media services into this binary. */
void rr_backend_register_builtin_types(void) {
   rr_backend_internal_register();
#ifdef RR_TEST_HAMLIB_SUBPROCESS
   rr_backend_hamlib_subprocess_register();
#endif
}

/* The database helper carries optional session/chat functionality, but this
 * rig registry fixture has no authenticated users, rooms or transports. */
http_user_t http_users[HTTP_MAX_USERS];
void http_reconcile_users(const http_user_t *previous) {
   (void)previous;
}
const char *ws_authoritative_room(void) {
   return "#live-validation";
}
bool ws_client_in_room(const rrconn_t *client, const char *room) {
   (void)client;
   (void)room;
   return false;
}
static atomic_llong worker_clock;
long long mono_ms(void) {
   return atomic_load(&worker_clock);
}

static bool backend_busy(rr_server_rig_t *radio, void *user) {
   return rr_backend_worker_busy(rr_server_rig_backend(radio));
}

static void wait_workers(void) {
   gint64 deadline = g_get_monotonic_time() + 5000000;
   do {
      rr_backend_drain_all();

      if (!rr_rig_registry_foreach(rig.rigs, backend_busy, NULL)) {
         return;
      }
      g_usleep(1000);
   } while (g_get_monotonic_time() < deadline);
   assert(!"backend workers did not finish");
}

static unsigned broadcasts;
static long internal_frequency = 14074000;

void shutdown_rig(uint32_t signal) {
   (void)signal;
   dying = true;
}

void ws_broadcast_dict(rrconn_t *sender, dict *message, int type) {
   (void)sender;
   (void)type;
   assert(!strcmp(dict_get(message, "msg.type", ""), "cat"));
   assert(dict_get_long(message, "cat.state.freq", 0) == internal_frequency);
   broadcasts++;
}

#ifndef RR_TEST_OBJECT_PROTOCOL
bool ws_send_dict(rrconn_t *sender, rrconn_t *dest, dict *message, int type) {
   (void)sender;
   (void)dest;
   (void)message;
   (void)type;

   return false;
}

#endif

static bool ignore_section(const char *path, int line, const char *section, const char *buf) {
   (void)path;
   (void)line;
   (void)section;
   (void)buf;

   return false;
}

static void property_event(const char *event, const char *data, rrconn_t *client, void *user) {
   (void)event;
   (void)data;
   (void)client;
   (void)user;
}

static rr_property_snapshot_t snapshot(rr_server_vfo_t *vfo, const char *property) {
   rr_property_snapshot_t value = {0};
   assert(rr_vfo_property_read(vfo, property, &value));

   return value;
}

#ifdef RR_TEST_OBJECT_PROTOCOL
#include "object_protocol.h"

/* This fixture exercises a standalone owner, without peer sessions. */
void rrserver_relay_objects(rrconn_t *client, const char *request) {
   (void)client;
   (void)request;
}

void rrserver_relay_inventory(rrconn_t *client, const char *request) {
   (void)client;
   (void)request;
}

#endif

static bool dump_vfo(rr_server_vfo_t *vfo, void *user) {
   const char *alias = user;
   assert(rr_server_vfo_lifecycle(vfo) == RR_VFO_PERSISTENT);
   assert(g_uuid_string_is_valid(rr_server_vfo_id(vfo)));
   rr_property_snapshot_t freq = snapshot(vfo, RR_PROP_VFO_FREQUENCY);
   rr_property_snapshot_t mode = snapshot(vfo, RR_PROP_VFO_MODE);
   printf("VFO %s %s %s frequency=%ld known=%d available=%d mode=%s mode-available=%d\n", alias, rr_server_vfo_alias(vfo), rr_server_vfo_id(vfo),
          freq.known ? freq.value.l : 0, freq.known, freq.available, mode.known ? mode.value.s : "unknown", mode.available);

   return false;
}

static bool dump_rig(rr_server_rig_t *radio, void *user) {
   (void)user;
   const char *alias = rr_rig_registry_alias(rig.rigs, radio);
   printf("RIG %s %s %s default=%d\n", alias, rr_server_rig_id(radio), rr_server_rig_backend(radio)->type->name, radio == rr_rig_registry_default(rig.rigs));
   assert(g_uuid_string_is_valid(rr_server_rig_id(radio)));
   assert(rr_server_vfo_count(radio) == 2);

   return rr_server_vfo_foreach(radio, dump_vfo, (void *)alias);
}

int main(int argc, char **argv) {
   assert(argc == 3); // config and a disposable diagnostic database
   setvbuf(stdout, NULL, _IOLBF, 0);
   now = time(NULL);
   atomic_store(&worker_clock, (long long)now * 1000);
   default_cfg = dict_new();
   assert(default_cfg && cfg_set_defaults(default_cfg, defcfg));
   cfg = dict_new();
   assert(rr_rig_config_init());
   assert(cfg_add_callback(NULL, "fwdsp", ignore_section));
   assert(cfg_add_callback(NULL, "pipelines", ignore_section));
   dict *loaded = cfg_load(argv[1]);
   assert(loaded);
   dict_free(cfg);
   cfg = loaded;
   /* cfg_get_path() expands relative names under HOME. The SQL fixtures
    * belong to the source tree; resolve them before opening a fresh DB. */
   char *template = realpath("sql/sqlite.master.sql", NULL);
   char *preload = realpath("sql/sqlite.master.preload.sql", NULL);
   assert(template && preload);
   dict_add(cfg, "path.db.master.template", template);
   dict_add(cfg, "path.db.master.preload", preload);
   free(template);
   free(preload);
   char *bootstrap = g_strdup_printf("%s.bootstrap-password", argv[2]);
   assert(bootstrap);
   dict_add(cfg, "path.admin.bootstrap-password", bootstrap);
   g_free(bootstrap);
   masterdb = db_open(argv[2]);
   assert(masterdb);
   event_init();
   event_on(RR_PROPERTY_CHANGED_EVENT, property_event, NULL);
#ifdef RR_TEST_HAMLIB_MODULE
   /* Module paths are expanded relative to HOME by cfg_get_path(). */
   char *modules = realpath("bin", NULL);
   assert(modules);
   dict_add(cfg, "path.modules", modules);
   free(modules);
#elif !defined(RR_TEST_HAMLIB_SUBPROCESS)
   rr_backend_hamlib_register(); // This fixture links the implementation directly.
#endif
   assert(!rr_backend_init());
   assert(rr_rig_registry_count(rig.rigs) == 2);
   rr_server_rig_t *r0 = rr_rig_registry_find_alias(rig.rigs, "rig0");
   rr_server_rig_t *r1 = rr_rig_registry_find_alias(rig.rigs, "rig1");
   assert(r0 && r1 && r0 != r1);
   assert(strcmp(rr_server_rig_id(r0), rr_server_rig_id(r1)));
   assert(rr_rig_registry_default(rig.rigs) == r0);
   assert(rr_server_rig_backend(r0)->type == &rr_backend_internal);
   rr_backend_t *hamlib = rr_server_rig_backend(r1);
#ifdef RR_TEST_HAMLIB_SUBPROCESS
   assert(!strcmp(hamlib->type->name, "hamlib"));
#elif defined(RR_TEST_HAMLIB_MODULE)
   assert(!strcmp(hamlib->type->name, "hamlib-legacy"));
   assert(rr_find_loaded_module("rrserver-hamlib"));
   assert(!rr_unload_module("rrserver-hamlib")); // Active backend callbacks pin the module.
#else
   assert(hamlib->type == &rr_backend_hamlib);
#endif
   printf("CONFIG rig1 model=%d device=%s baud=%d reconnect=%d\n", rr_backend_config_get_int(hamlib, "hamlib.model", 2),
          rr_backend_config_get(hamlib, "hamlib.device"), rr_backend_config_get_int(hamlib, "hamlib.baud", 38400),
          rr_backend_config_get_int(hamlib, "reconnect-interval", 30));
   rr_server_vfo_t *a0 = rr_server_vfo_find_alias(r0, "A");
   rr_server_vfo_t *a1 = rr_server_vfo_find_alias(r1, "A");
   assert(a0 && a1 && strcmp(rr_server_vfo_id(a0), rr_server_vfo_id(a1)));
   printf("NODE %s\n", rr_rig_registry_node(rig.rigs));
   assert(!rr_rig_registry_foreach(rig.rigs, dump_rig, NULL));
#ifdef RR_TEST_OBJECT_PROTOCOL
   object_net_init();
#endif
   puts("READY");

   char command[32];
   while (fgets(command, sizeof(command), stdin)) {
      if (!strncmp(command, "quit", 4)) {
         break;
      }
      bool offline = !strncmp(command, "offline", 7);
      bool observe = !strncmp(command, "observe", 7);
      // Advance the existing project clock to exercise scheduled retries.
      wait_workers();
      now += 31;
      atomic_store(&worker_clock, (long long)now * 1000);
      internal_frequency += 1000;
      assert(!rr_freq_set(VFO_A, (int)internal_frequency));
      assert(!rr_freq_set(VFO_B, (int)internal_frequency));
      rr_backend_poll_all();
      wait_workers();
      /* Reconnect is intentionally delayed after a failed CAT connection.
       * Do not assert immediately after restarting rigctld: wait until
       * the actual backend publishes fresh VFO observations instead.
       */
      if (!strncmp(command, "recover", 7)) {
         gint64 deadline = g_get_monotonic_time() + 10000000;
         bool recovered = false;
         do {
            recovered = true;
            for (const char *alias = "AB"; *alias; ++alias) {
               char name[] = {*alias, 0};
               rr_server_vfo_t *vfo = rr_server_vfo_find_alias(r1, name);
               if (!vfo) {
                  recovered = false;
                  break;
               }
               rr_property_snapshot_t freq = snapshot(vfo, RR_PROP_VFO_FREQUENCY);
               rr_property_snapshot_t mode = snapshot(vfo, RR_PROP_VFO_MODE);
               rr_property_snapshot_t width = snapshot(vfo, RR_PROP_VFO_WIDTH);
               if (!freq.known || !freq.available || freq.value.l <= 0 || !mode.known || !mode.available || !width.known || !width.available) {
                  recovered = false;
                  break;
               }
            }
            if (recovered) {
               break;
            }
            g_usleep(100000);
            rr_backend_poll_all();
            wait_workers();
         } while (g_get_monotonic_time() < deadline);
         if (!recovered) {
            fprintf(stderr, "FAIL: Hamlib worker did not refresh BOTH VFOs within 10s\n");
            abort();
         }
      }
      assert(!dying);
      rr_property_snapshot_t f0 = snapshot(a0, RR_PROP_VFO_FREQUENCY);
      rr_property_snapshot_t f1 = snapshot(a1, RR_PROP_VFO_FREQUENCY);
      rr_property_snapshot_t m1 = snapshot(a1, RR_PROP_VFO_MODE);
      assert(f0.known && f0.available && f0.value.l == internal_frequency);
      assert(vfos[VFO_A].freq == internal_frequency);
      assert(vfos[VFO_B].freq == internal_frequency);
      assert(broadcasts > 0);

      if (!offline && !observe) {
         assert(f1.known && f1.available && f1.value.l > 0);
         assert(m1.known && m1.available && *m1.value.s);
      }

      for (const char *alias = "AB"; *alias; alias++) {
         char name[2] = {*alias, 0};
         rr_server_vfo_t *vfo = rr_server_vfo_find_alias(r1, name);
         assert(vfo && rr_server_vfo_owner(vfo) == r1);
         rr_property_snapshot_t freq = snapshot(vfo, RR_PROP_VFO_FREQUENCY);
         rr_property_snapshot_t mode = snapshot(vfo, RR_PROP_VFO_MODE);
         rr_property_snapshot_t width = snapshot(vfo, RR_PROP_VFO_WIDTH);

         if (offline) {
            assert(!freq.available && !mode.available && !width.available);
         } else if (!observe) {
            assert(freq.available && mode.available && width.available);
            assert(freq.value.l == (*alias == 'A' ? 145000000 : 146000000));
            assert(!strcmp(mode.value.s, "FM"));
         }
      }

      unsigned before = broadcasts;
      rr_vfo_data_t legacy = vfos[VFO_A];
      rr_backend_poll_rig(r1, a1);
      wait_workers();
      assert(broadcasts == before);
      assert(!memcmp(&legacy, &vfos[VFO_A], sizeof(legacy)));
      assert(!rr_rig_registry_foreach(rig.rigs, dump_rig, NULL));
#ifdef RR_TEST_OBJECT_PROTOCOL
      static bool validated;

      if (!validated && !offline) {
         object_validate(r0, r1, true);
         validated = true;
      } else if (offline) {
         object_validate(r0, r1, false);
      } else {
         object_pump();
      }
#endif
      printf("PASS: %s", command);
   }
#ifdef RR_TEST_OBJECT_PROTOCOL
   object_net_fini();
#endif
   rr_backend_fini();
#ifdef RR_TEST_HAMLIB_MODULE
   /* LeakSanitizer normally reports allocations after dlclose(), leaving
    * plugin frames as <unknown module>. Allow an opt-in intermediate check
    * with the plugin mapped to identify the actual allocation sites.
    * The final process-exit leak check remains enabled and authoritative. */
   if (getenv("RR_TEST_LSAN_DIAG")) {
      extern int __lsan_do_recoverable_leak_check(void) __attribute__((weak));
      if (__lsan_do_recoverable_leak_check) {
         fprintf(stderr, "Hamlib module leak diagnostic before unload:\n");
         __lsan_do_recoverable_leak_check();
      }
   }
   assert(rr_unload_module("rrserver-hamlib"));
   assert(!rr_backend_type_find("hamlib-legacy"));
   assert(rr_load_module("rrserver-hamlib"));
   assert(rr_backend_type_find("hamlib-legacy"));
   assert(!rr_backend_type_find("hamlib")); /* proxy is registered by rrserver, not the legacy module */
   assert(rr_unload_module("rrserver-hamlib"));
#endif
   assert(!rig.rigs && !rig.default_cat);
   event_shutdown();
   sqlite3_close(masterdb);
   masterdb = NULL;
   cfg_fini();

   return 0;
}
