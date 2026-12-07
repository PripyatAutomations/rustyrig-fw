// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_CHANNEL_PRESETS_H
#define RRCLIENT_CHANNEL_PRESETS_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef struct {
   char group[64], name[128], mode[24], notes[256];
   unsigned slot;
   uint64_t frequency_hz;
   unsigned bandwidth_hz, tx_power;
} rr_channel_preset_t;

/* All memories are receiver-independent and live in client.db.
 * Import/export accepts the server's groups -> slot JSON layout. */
typedef void (*rr_channel_preset_visitor)(const rr_channel_preset_t *, void *);
bool rr_channel_preset_save(const rr_channel_preset_t *preset);
bool rr_channel_preset_load(const char *group, unsigned slot, rr_channel_preset_t *out);
bool rr_channel_preset_delete(const char *group, unsigned slot);
/* Atomic move across groups; retains source slot if free, else allocates a free destination slot. */
bool rr_channel_preset_move(const char *group, unsigned slot, const char *destination_group, unsigned *new_slot);
void rr_channel_preset_foreach(rr_channel_preset_visitor visitor, void *user);
/* Persistent groups, including empty ones. Rename is atomic; delete moves
 * memories to permanent Ungrouped, allocating free destination slots. */
typedef void (*rr_channel_group_visitor)(const char *group, void *user);
void rr_channel_group_foreach(rr_channel_group_visitor visitor, void *user);
bool rr_channel_group_create(const char *name);
bool rr_channel_group_rename(const char *old_name, const char *new_name);
bool rr_channel_group_delete(const char *name);

bool rr_channel_preset_import(const char *file, bool replace, char **error);
bool rr_channel_preset_export(const char *file, char **error);
bool rr_channel_preset_valid(const rr_channel_preset_t *preset);
/* Import packaged defaults only when their JSON content changes; preserve user data. */
bool rr_channel_preset_seed_defaults(void);
/* Atomic factory-template merge; content identity ignores slot number. */
bool rr_channel_preset_seed_many(const rr_channel_preset_t *items, size_t count);
/* Atomic JSON import: add missing slots; replace=true also updates matching slots.
 * Unrelated SQLite memories are never deleted. */
bool rr_channel_preset_replace_many(const rr_channel_preset_t *items, size_t count, bool replace);

/* RX-only tune request; TX power is stored metadata and never applied
 * automatically, even if a source file contains tx_power > 0. */
bool rr_channel_preset_apply(const rr_channel_preset_t *preset, const char *room, const char *vfo);
/* Target a connected server by profile without switching the UI server. */
bool rr_channel_preset_apply_profile(const rr_channel_preset_t *preset, const char *profile, const char *room, const char *vfo);
/* GTK/TUI requests cross to the core event domain before interacting with
 * connection contexts. True means queued, not hardware confirmed. */
bool rr_channel_preset_request_apply(const rr_channel_preset_t *preset, const char *profile, const char *room, const char *vfo);
void rr_channel_preset_events_init(void);
void rr_channel_preset_events_shutdown(void);
#endif
