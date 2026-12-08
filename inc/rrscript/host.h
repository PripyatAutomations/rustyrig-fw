/* RustyScript host integration, shared by rrclient and rrserver.
 * SPDX-License-Identifier: GPL-2.0-only */
#ifndef RR_RRSCRIPT_HOST_H
#define RR_RRSCRIPT_HOST_H
#include <stdbool.h>
typedef struct rrscript_host rrscript_host_t;
/* The graph and RustyScript timers use the same GLib scheduler. The source
 * belongs to the caller's main context and is cancelled with g_source_remove.
 * A zero result means the requested interval was outside 100ms..24h. */
#include <glib.h>
#include <stdint.h>
/* NOAA-style civil dawn/dusk with the sun 6 degrees below the horizon.
 * day_utc is Unix midnight; positive longitude is east. Returns false for
 * unavailable polar events or invalid coordinates, never a guessed time. */
bool rrscript_timer_solar_utc(int64_t day_utc, double latitude, double longitude, bool sunrise, int64_t *event_unix);
/* Solar elevation crossing. -6 is civil twilight; -3 approximately tracks
 * the midpoint of the RF greyline twilight band, not an HF propagation model. */
bool rrscript_timer_solar_altitude_utc(int64_t day_utc, double latitude, double longitude, bool sunrise, double altitude_degrees, int64_t *event_unix);
guint rrscript_timer_schedule(guint milliseconds, bool repeat, GSourceFunc fire, gpointer user, GDestroyNotify destroy);

/* Loads local .rrs scripts. Scripts do not run merely by being loaded.
 * The caller owns the returned host and closes it before event_shutdown(). */
#include <librustyscript/runtime.h>
/* Called for each VM before activation to register host-specific natives. */
typedef bool (*rrscript_host_register_fn)(rrs_vm_t *vm);
rrscript_host_t *rrscript_host_open(const char *directory, bool client, rrscript_host_register_fn register_host);
void rrscript_host_close(rrscript_host_t *host);
/* Unique generation-scoped script ID; never a VM or toolkit pointer. The
 * caller receives a copied token, or false when the VM is not active. */
bool rrscript_host_vm_owner(rrs_vm_t *vm, char owner[32]);
/* Share only the active cfgwizard controller's GUI lifetime with a page. */
bool rrscript_host_wizard_attach(rrs_vm_t *vm);
/* Synchronous, controller-authorized page lifecycle call (not an event queue). */
bool rrscript_host_wizard_signal(rrs_vm_t *vm, const char *page_name, const char *action);
/* Names are .rrs filenames at the script root, or autoload/name.rrs.
 * No absolute paths or traversal. These functions must run in the host's
 * script execution context, not concurrently with callback delivery. */
bool rrscript_host_load(rrscript_host_t *host, const char *name, char **error);
bool rrscript_host_unload(rrscript_host_t *host, const char *name, char **error);
bool rrscript_host_reload(rrscript_host_t *host, const char *name, char **error);
/* Lists available scripts in the root and autoload directories, including
 * whether each is currently loaded. */
void rrscript_host_list(rrscript_host_t *host, void (*visit)(const char *name, bool loaded, void *user), void *user);
/* Enumerate live command handlers in dispatch order, with registered
 * description and relative .rrs filename. No uninstalled scripts. */
void rrscript_host_commands(rrscript_host_t *host, void (*visit)(const char *command, const char *description, const char *script, void *user), void *user);
/* Return true if a script binding consumed the command or shortcut. */
/* Lookup only, with no execution; allows local script commands while offline. */
bool rrscript_host_has_command(rrscript_host_t *host, const char *line);
bool rrscript_host_command(rrscript_host_t *host, const char *line);
bool rrscript_host_hotkey(rrscript_host_t *host, const char *sequence);
/* Evaluate code in a separate console VM. Variables persist until host closes;
 * loaded scripts are not modified. Diagnostic/error strings are caller-owned. */
bool rrscript_host_console_eval(rrscript_host_t *host, const char *source, char **output, char **error);

#endif
