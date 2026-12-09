// This is part of RustyRig: https://github.com/PripyatAutomations/rustyrig-fw
// SPDX-License-Identifier: GPL-2.0-only
// See doc/LICENSE for the full GNU General Public License version 2 text.
// Verify scoped rig configuration parsing, defaults, and instance isolation.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <librustyaxe/core.h>
#include <rrserver/cfg.rig.h>

extern defconfig_t defcfg[];
time_t now;

static bool ignore_section(const char *path, int line, const char *section, const char *buf) {
   (void)path;
   (void)line;
   (void)section;
   (void)buf;

   return false;
}

int main(int argc, char **argv) {
   assert(argc == 2);
   default_cfg = dict_new();
   assert(default_cfg && cfg_set_defaults(default_cfg, defcfg));
   cfg = dict_new();
   assert(cfg);
   assert(!strcmp(cfg_get("rig.instances"), "rig0"));
   /* Regression: escaped delimiters used to treat r/t/n as separators,
    * turning rig0 into ig0 before backend initialization. */
   char *instances = rr_rig_config_instances();
   assert(instances && !strcmp(instances, "rig0"));
   g_free(instances);
   assert(!strcmp(rr_rig_config_get("rig0", "backend"), "internal"));
   assert(!strcmp(rr_rig_config_get("rig0", "vfos"), "A B"));
   assert(!rr_rig_config_get("other", "backend"));
   assert(rr_rig_config_init());
   // These unrelated sections have their own callbacks in server startup.
   assert(cfg_add_callback(NULL, "fwdsp", ignore_section));
   assert(cfg_add_callback(NULL, "pipelines", ignore_section));
   dict *loaded = cfg_load("config/rrserver.cfg");
   assert(loaded);
   dict_free(cfg);
   cfg = loaded;
   assert(!strcmp(cfg_get("rig.instances"), "rig0 rig1"));
   instances = rr_rig_config_instances();
   assert(instances && !strcmp(instances, "rig0 rig1"));
   g_free(instances);
   assert(!strcmp(cfg_get("rig.default"), "rig0"));
   assert(!strcmp(rr_rig_config_get("rig0", "backend"), "internal"));
   assert(!strcmp(rr_rig_config_get("rig0", "vfos"), "A B"));
   assert(!strcmp(rr_rig_config_get("rig1", "backend"), "hamlib"));
   assert(!strcmp(rr_rig_config_get("rig1", "vfos"), "A B"));
   assert(rr_rig_config_default_vfo_mask() == 3);
   assert(rr_rig_config_get_int("rig1", "hamlib.model", 0) == 2);
   assert(!strcmp(rr_rig_config_get("rig1", "hamlib.device"), "127.0.0.1:4532"));
   loaded = cfg_load(argv[1]);
   assert(loaded);
   dict_free(cfg);
   cfg = loaded;
   assert(!strcmp(cfg_get("rig.instances"), "first second"));
   instances = rr_rig_config_instances();
   assert(instances && !strcmp(instances, "first second"));
   g_free(instances);
   assert(!strcmp(rr_rig_config_get("first", "backend"), "internal"));
   assert(!strcmp(rr_rig_config_get("second", "backend"), "hamlib"));
   assert(!strcmp(rr_rig_config_get("second", "hamlib.device"), "localhost:4533"));
   assert(rr_rig_config_get_int("second", "hamlib.baud", 0) == 9600);
   assert(!rr_rig_config_get("first", "hamlib.device"));
   assert(!rr_rig_config_get("invalid.alias", "backend"));
   assert(rr_rig_config_default_vfo_mask() == 3);
   cfg_fini();
   puts("PASS: rig section parsing, shipped configuration, defaults, and isolation");

   return 0;
}
