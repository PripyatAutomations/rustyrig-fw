// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_HOTKEYS_H
#define RRCLIENT_HOTKEYS_H
#include <stdbool.h>
#include <glib.h>
typedef bool (*rr_hotkey_handler_t)(const char *id, void *input, void *data);
typedef struct {
   char *id, *label, *keys, *windows, *default_keys, *default_windows, *owner;
   bool conflict;
} rr_hotkey_info_t;
/* Register native actions on their input thread; script actions have NULL handler
 * and an owner token. IDs are stable persistence keys. Empty keys unbind. */
bool rr_hotkey_register(const char *id, const char *label, const char *keys,
                        const char *windows, const char *owner,
                        rr_hotkey_handler_t handler, void *data);
bool rr_hotkey_unregister(const char *id, const char *owner);
void rr_hotkey_unregister_owner(const char *owner);
bool rr_hotkey_set(const char *id, const char *keys, const char *windows);
bool rr_hotkey_reset(const char *id);
char *rr_hotkey_sequence(const char *key, bool shift, bool alt, bool ctrl, bool super);
bool rr_hotkey_dispatch(const char *sequence, const char *context,
                        const char *alternate, void *input);
/* Snapshot, caller unrefs. NULL context lists all. Scoped actions precede global. */
GPtrArray *rr_hotkey_list(const char *context, const char *alternate);
char *rr_hotkey_active_context(void);
void rr_hotkey_context(const char *context, const char *alternate);
#endif
