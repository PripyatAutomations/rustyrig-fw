// rrserver/backend.hamlib.h
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
#if !defined(__rrserver_backend_hamlib_h)
#define __rrserver_backend_hamlib_h

/* Legacy module only. The default hamlib backend is the external worker. */
extern const rr_backend_type_t rr_backend_hamlib;
extern void rr_backend_hamlib_register(void);
/* Normal hamlib backend: compiled into server as an IPC proxy. */
extern const rr_backend_type_t rr_backend_hamlib_subprocess;
extern void rr_backend_hamlib_subprocess_register(void);
/* Read-only copy of the latest connected rig capability snapshot.
 * Include rrserver/hamlib.ipc.h where the full structure is needed.
 * A true return means metadata was discovered, NOT that CAT/PTT is ready. */
struct rr_hamlib_caps_snapshot;
extern bool rr_backend_hamlib_capabilities(const rr_backend_t *backend, struct rr_hamlib_caps_snapshot *out);

#endif // !defined(__rrserver_backend_hamlib_h)
