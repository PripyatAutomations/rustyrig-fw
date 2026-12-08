/* Server-owned RustyScript integration; no client frontend bindings.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <rrscript/host.h>
#include <librustyaxe/core.h>
#include <rrserver/rig.registry.h>
#include <rrserver/globalstate.h>
#include <rrserver/gpio.blocks.h>
#include <errno.h>
#include <glib.h>
#include <string.h>
#include "audio.routing.h"

extern struct GlobalState rig;
#include "script.graph.inc"
#include "script.gpio.inc"
static bool rrserver_script_register_all(rrs_vm_t *vm) {
   return rrserver_script_register_graph(vm) && rrserver_script_register_gpio(vm);
}

rrscript_host_t *rrserver_script_host;
void rrserver_script_init(void) {
   const char *path = cfg_get("security.scripting.path");
   rrserver_script_host = rrscript_host_open(path && *path ? path : "/etc/rustyrig/scripts", false, rrserver_script_register_all);
}
void rrserver_script_shutdown(void) {
   rrscript_host_close(rrserver_script_host);
   rrserver_script_host = NULL;
}
