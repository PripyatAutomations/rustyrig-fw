# Isolated Hamlib worker — experimental integration

`backend=hamlib` now runs a private `rrhamlib` process per rig using a
versioned local IPC protocol. Experimental PTT is supported **only** with
`hamlib.tx-enabled=true` and existing server transmit authorization.
The legacy in-process implementation remains available as `hamlib-legacy`.

The transport is a private `socketpair(AF_UNIX, SOCK_SEQPACKET, ...)` created
before spawning one worker per physical rig. There is no public listener. Each
packet starts with a 20-byte network-order header (magic, version, type,
sequence, payload length, reserved flags), then at most 4096 bytes. Receivers
must reject truncated, oversized, unknown-version, unknown-type, and
nonzero-flags messages. Both peers must enforce bounded command queues and
deadlines; the framing limit alone does not prevent blocked Hamlib calls.

## TX safety rules and remaining hardware limitations

- Server authenticates and authorizes TX, enforces existing interlocks and
  accounting, and gives RELEASE priority over ordinary work.
- Worker exclusively owns the physical CAT port. An independently expiring
  *monotonic-clock* lease must be enforced inside the process driving PTT.
- Worker startup/restart must establish a verified OFF state before accepting
  KEY_ON. A failed PTT release is **unknown/unsafe**, never success.
- Worker must respond to missed renewals, parent loss, closed IPC, and normal
  shutdown by attempting an OFF operation; rekeying after reconnect is forbidden.
- Never let an indefinitely blocked CAT call prevent lease expiry from being
  enforced. Design the Hamlib I/O deadlines and watchdog accordingly.
- `SIGKILL`, host power loss, a hung kernel driver, or a radio retaining PTT
  cannot be fixed by process-local cleanup. An independent hardware TX-enable
  watchdog is required to make a stronger RF-off guarantee.
- The subprocess backend is experimental. Dummy-rig tests cover worker/parent
  failure, lease expiry and control heartbeat loss; blocked hardware CAT and
  physical PTT behavior remain for real-rig validation.

Protocol unit test (no hardware): `make test-hamlib-ipc`.


## Backend naming and packaging migration

Target topology:

- `backend=hamlib` selects the **new external-process IPC proxy**. It must
  never load or link against `libhamlib` in the server process.
- `backend=hamlib-legacy` explicitly selects the old in-process module.
  The compatibility module keeps the filename `rrserver-hamlib.so` for package
  continuity but registers **only** the type `hamlib-legacy`.
- `rrhamlib` belongs in `/usr/libexec/rustyrig/rrhamlib`, alongside other
  private subprocesses (modems are under its `modems/` subdirectory).
- The existing `rr_backend_t` API, typed properties and server-owned worker
  queue must remain stable. The proxy transforms operations to IPC; the child
  exclusively owns the physical Hamlib device.
- Never open the same radio through both backends at once.

**Migration status:** The server now registers a subprocess-backed `hamlib`
type when Hamlib support is selected at build time; the original module
registers only `hamlib-legacy`. The IPC proxy implements strict request/response
for polling, frequency, mode, numeric width, split, VFO swap, and verified
PTT release. The worker rejects unleased TX_ON and refuses CAT mutations if PTT is on
or unknown; it confirms targeted VFO selection before mutations.

**Experimental status:** Worker restart and offline-startup recovery are now
implemented with bounded `hamlib.reconnect-ms` backoff (default 5000,
allowed 1000–60000). Recovery discards stale PTT and property state and starts
with no TX lease; the new worker must verify PTT OFF before accepting work.
After recovery, TX remains inhibited until an explicit new PTT OFF
request is verified; commands queued before recovery cannot rearm the new
worker. A lost or ambiguous PTT acknowledgment also inhibits TX until that
fault is cleared through verified recovery or explicit release. Power
calibration, full rig controls, and hardware-specific parity
with `hamlib-legacy` are not yet implemented. Hardware TX testing remains
outstanding.

For development builds only, the worker path may be set as the absolute
per-rig `hamlib.worker-path` setting (default
`/usr/libexec/rustyrig/rrhamlib`). Package installations use the default.

## Slow CAT polling and IPC timeouts

A single RX state poll may perform several Hamlib CAT transactions (frequency,
mode, and physical PTT readback). The worker now executes CAT commands on a
dedicated serialized thread so a slow USB/serial operation cannot starve the
child's IPC HEARTBEAT and sequenced PONG processing. The independent TX lease
and 1-second watchdog are unchanged; they may still force key-up if CAT blocks
during transmission. A stuck CAT driver still causes a bounded parent timeout,
worker retirement/restart, and UNKNOWN hardware state.

The server waits **8 seconds by default** for a read-only CAT poll. Set
`hamlib.poll-ipc-timeout-ms` per rig to tune the IPC read deadline
(1000–15000 ms). The old 4-second deadline remains for modifying controls;
RELEASE has its own 4-second deadline. Do not increase these to conceal a
radio or serial port that consistently fails to reply.

Timeout logs now show `op=1` for polls, `vfo=0/1`, elapsed milliseconds and
whether the IPC send failed, the peer disconnected/timed out, or the reply
was mismatched. A separate `slow CAT` message reports a CAT operation
taking over 1000ms (along with its actual status), which helps distinguish a
slow radio from a blocked or dead worker.

`make PROFILE=radio test-hamlib-dummy` includes a test-only worker with
1.35-second CAT polls, proving the watchdog remains live during slow RX
operations without enabling physical TX.

A successful protocol framing test does not demonstrate hardware PTT safety.
Use a dummy rigctld first and do not connect a transmitter for initial
integration testing.

## Development test targets

```sh
make PROFILE=radio test-hamlib-ipc
make PROFILE=radio test-hamlib-transport
make PROFILE=radio test-hamlib-dummy
make PROFILE=radio test-hamlib-subprocess
```

The second target builds a **fake worker** (not linked against Hamlib) and
tests actual `posix_spawn`, inherited descriptor 3, hello/ack, heartbeat
multiplexing, sequence-matched release acknowledgments, and worker teardown.
It requires Linux/glibc 2.34 or later for the close-from spawn file action.
The dummy-rig tests additionally exercise actual Hamlib CAT polling, tuning,
lease expiry, child death, parent suspension, and reconnect through the
server's real backend/registry. They cannot prove physical RF shutdown.

On a development checkout, `hamlib.worker-path` must point to an absolute
path for the compiled `bin/rrhamlib`; installed packages use libexec.

## Experimental TX: opt-in and limitations

The subprocess-backed `hamlib` backend permits key-down **only** if the
rig's configuration explicitly contains:

```ini
[rig:rig0]
backend=hamlib
hamlib.tx-enabled=true
```

The default remains `false`. The regular `rrserver` TX authorization,
interlocks, and control-room permissions still apply before invoking the
backend. The worker requires a fresh **1,500ms TX lease**, verifies
physical PTT-off before key-down, and verifies PTT-on after it keys.
A separate watchdog thread observes the deadline and keeps attempting
PTT-off if it expires; lease expiry latches the worker into refusing further
TX until that subprocess is replaced.

**Heartbeats do not renew TX.** Only an active backend polling cycle while
the proxy believes the rig keyed explicitly renews the lease. An unexpected
slow CAT transaction, stalled poll queue, or overloaded scheduler may thus
cause a legitimate transmission to cut off: this is intentional.

**Not a guaranteed hardware interlock:** Hamlib drivers can block on serial
operations, the radio can ignore CAT PTT-off, USB can disconnect, or the
host can lose power. Even a dedicated watchdog thread can be blocked by
Hamlib's internal lock. A physical TX-disable/PTT interlock is required
when a strict guarantee is needed.

The dummy rig test drives real key-down and validates:

- PTT-on rejected without a lease.
- Key-down with a valid lease, with readback confirmation.
- Periodic explicit renewals keep TX keyed while server activity continues.
- Stopping renewals causes PTT-off despite a live IPC heartbeat.
- Expired lease refuses new key-down and new lease requests.

Use `make PROFILE=radio test-hamlib-dummy` on a Hamlib-enabled host. This
is not proof of physical transmitter safety. Test with a dummy receiver
before explicitly opting a real transceiver into experimental TX.

## Child-initiated control-plane liveness

Each `rrhamlib` child now sends a sequenced `PING` every 250ms **through
the existing per-rig SOCK_SEQPACKET control channel** (no additional socket).
The normal rrserver control transport answers with a matching `PONG`,
whether the backend is idle or waiting for an ordinary CAT reply.

Only a matched, fresh `PONG` refreshes the child's liveness clock.
An unresponsive control path for over 1,000ms latches the worker's fault
state, cancels its transmit lease, and causes repeated verified PTT-off
attempts. The independent 1,500ms TX lease still applies. Parent-to-child
heartbeats do not count as replies to the child's challenges.

The dummy integration suite SIGSTOPs the control parent for 1.3s **without
closing the socket** while the dummy rig is keyed; the child must dekey and
refuse further TX even when the control parent resumes. As with the lease
watchdog, physical dekey cannot be guaranteed when CAT is blocked or ignored.

## Real-rig acceptance checklist

Do not start tonight's test with RF output into an antenna. Use a dummy load
or leave TX disabled initially. Verify:

1. Installed helper exists and is executable at
   `/usr/libexec/rustyrig/rrhamlib` (`rustyrig-server-hamlib` package).
2. RX-only: `hamlib.tx-enabled=false`. Start server, read both VFOs,
   change mode/frequency and confirm on the radio display.
3. With RX idle, terminate `rrhamlib` and confirm the rig is marked
   unavailable, a new worker eventually appears, and VFO values refresh.
   Verify PTT cannot key again until a new explicit PTT OFF has completed.
4. Unplug CAT at RX idle; verify state becomes unavailable and reconnect
   works on replug. Startup with CAT disconnected should also recover.
5. Only with a dummy load and explicitly enabled experimental TX:
   verify normal key-down and verified PTT release, the existing TX
   authorization/interlocks, and watchdog lease expiry. Stop immediately
   if the radio fails to dekey.
6. Check that restarting `rrserver` never causes old TX state or an
   old lease to be replayed. Inspect the log for unknown/unconfirmed PTT.
7. Verify no duplicate CAT owner (for example `rigctld` or WSJT-X)
   is opening the same serial device concurrently.

The 250ms child PING / 1000ms PONG timeout and 1500ms TX lease are
software safety mechanisms. CAT calls can block and radios can ignore
commands. A physical TX-disable interlock is required for guaranteed dekey.


## Hamlib capability discovery (private IPC v4)

After `rig_open()` and independent startup PTT-OFF verification, `rrhamlib`
captures the connected Hamlib `rig_state` and sends a bounded,
big-endian capability snapshot with the HELLO frame. This works for direct CAT
and `rigctld` (`hamlib.model=2`), whose `dump_state` may describe the
actual downstream rig rather than the generic NET rigctl driver.

The snapshot includes the reported model/manufacturer/version, available VFO
and mode bitmasks, separate get/set function/level/parameter masks,
VFO operations, scanning, direct-VFO targeting, individual RX/TX bands,
mode-specific filters and tuning steps. A bounded per-rig copy is retained by
`rrserver` across transient CAT disconnects and can be read with
`rr_backend_hamlib_capabilities()`. Reconnecting replaces it with a fresh
snapshot. No Hamlib pointers or native structs cross IPC.

**Capabilities are descriptive, not authority.** Hamlib can advertise
features that a particular `rigctld` endpoint cannot execute. Runtime CAT
probing overrides advertised VFO support, the worker stays online for an
explicitly unsupported VFO, and unknown PTT readback remains unknown. The
snapshot never grants TX and the normal TX opt-in, watchdog, PTT-off verification,
and authorization requirements still apply.

The structured snapshot is a foundation for later client-facing property
descriptors, not a new public protocol message. Additional Hamlib enumerations
such as level granularity, extension functions/levels, CTCSS/DCS and model
configuration tables require separate schema entries before being exposed.
