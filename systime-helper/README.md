# System-time helper

This directory is the complete C source of `rr-time-set-helper`.
It has no dependency on the RustyRig libraries, GTK, GLib, or libcap.

## Authority

1. The user explicitly selects **Sync system time**. The client runs
   `pkexec /usr/libexec/rustyrig/rr-time-set-helper` under the dedicated
   `org.rustyrig.set-system-time` PolicyKit action (`auth_admin`, not
   `auth_admin_keep`).
2. `pkexec` briefly starts the executable as root. **Before reading stdin,
   parsing any request, inspecting the environment, or performing NSS lookups**,
   the helper clears supplementary groups, changes to UID/GID 65534,
   retains only effective/permitted `CAP_SYS_TIME`, disables core dumps,
   and sets `no_new_privs`. Any failure exits without reading requests.
3. The helper prints `READY` only after the privilege drop succeeds. It
   accepts exactly one ASCII record of the form `SET <microseconds>\n`,
   with an unsigned UTC microsecond timestamp from 2000-01-01 through
   2100-01-01. It waits at most four minutes. Additional commands, paths,
   options and shell code are not supported.
4. It makes at most one `clock_settime(CLOCK_REALTIME, …)` call, prints
   `OK` or an `ERROR` response, and exits. Exiting releases the remaining
   capability.

**Never grant `cap_sys_time` with filesystem `setcap` or make this executable
setuid**: either would bypass the PolicyKit authentication boundary. This
helper has no privilege to modify arbitrary files or run another program.

There is necessarily a short root bootstrap with `pkexec`; full elimination
of root startup requires a distinct, narrowly scoped privileged service.
The executable performs no application-controlled input processing during
that bootstrap. It does not authenticate on its own—PolicyKit owns that step.

## Independent compile

```sh
make -C systime-helper
```

The main RustyRig build compiles the same source into
`bin/rr-time-set-helper`; Debian/source install places the executable at
`/usr/libexec/rustyrig/rr-time-set-helper`, matching the dedicated
PolicyKit policy's annotated executable path.

A failed permission drop is a **hard failure**. On hosts/containers where
`CAP_SYS_TIME` is excluded from the capability bounding set, the helper
refuses to proceed instead of silently falling back to root privileges.
