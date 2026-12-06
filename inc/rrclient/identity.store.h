//      This is part of rustyrig-fw. https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#ifndef RRCLIENT_IDENTITY_STORE_H
#define RRCLIENT_IDENTITY_STORE_H
#include <stdbool.h>
#include <librrprotocol/crypto.h>
/* Shared runtime key cache for all rrclient frontends. Owns keys, never persists decrypted key material or passwords. */
rr_crypto_key_t *rrclient_identity_get(const char *path);
bool rrclient_identity_unlock(const char *path, const char *password);
void rrclient_identity_lock(const char *path);
void rrclient_identity_lock_all(void);
/* Human-readable local labels never rename PEM files or change identity paths. */
char *rrclient_identity_display_name(const char *path);
bool rrclient_identity_set_display_name(const char *path, const char *name);
bool rrclient_identity_save_new(rr_crypto_key_t *key, const char *path);
bool rrclient_identity_any(void);
void rrclient_identity_shutdown(void);
#endif
