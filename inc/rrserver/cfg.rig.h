// rrserver/cfg.rig.h: scoped configuration for named rig instances
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#if !defined(__rrserver_cfg_rig_h)
#define __rrserver_cfg_rig_h

#include <stdbool.h>
#include <stdint.h>
#ifdef USE_SQLITE
#include <sqlite3.h>
/* Only configuration tables use this handle. Auth/audit always use masterdb.
 * In file-only mode the handle lives in RAM until server shutdown. */
sqlite3 *rr_server_config_db(void);
/* Release the separate in-memory config DB (not masterdb) and cached overrides. */
bool rr_server_config_db_close(void);
#endif

extern bool rr_rig_config_init(void);
/* Caller frees the combined file + SQLite rig alias list. */
extern char *rr_rig_config_instances(void);
/* Replace one rig's cached DB override layer after an atomic admin save. */
extern bool rr_rig_config_refresh_alias(const char *alias);
extern bool rr_rig_config_section_cb(const char *path, int line, const char *section, const char *buf);
extern bool rr_rig_config_alias_valid(const char *alias);
extern const char *rr_rig_config_get(const char *alias, const char *key);
/* Returns an allocated expanded value, following cfg_get_exp(). */
extern char *rr_rig_config_get_exp(const char *alias, const char *key);
extern int rr_rig_config_get_int(const char *alias, const char *key, int default_value);
extern bool rr_rig_config_get_bool(const char *alias, const char *key, bool default_value);
/* Compatibility mask for the configured default rig's traditional A-Z VFOs. */
extern uint32_t rr_rig_config_default_vfo_mask(void);

#endif // !defined(__rrserver_cfg_rig_h)
