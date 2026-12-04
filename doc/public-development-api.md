# RustyRig public development interfaces

`rustyrig-dev` contains the **stable, intentionally small** interfaces
for third-party worker processes. It is a GPLv2-compatible, architecture-
independent header-only Debian package.

## Modem worker process ABI (v1.0)

Header: `#include <rustyrig/modem-worker.h>`

```sh
pkg-config --cflags rustyrig-worker
```

Worker data paths:

| FD | Meaning |
| --- | --- |
| 0 | Optional command input (RX workers need not read it) |
| 1 | Receive output: structured NDJSON for frame decoders, or raw character stream for keyboard PSK/Olivia |
| 3 | Optional worker status/control channel (worker-specific) |
| 4 | Little-endian signed 16-bit mono PCM receive samples |
| 5 | **TX PCM only for separately reviewed/authorized encoders** |

`RR_MODEM_WORKER_ABI_MAJOR/MINOR` version this interface.
`RR_MODEM_WORKER_EVENT_MAX` is the structured JSON record budget. Raw
keyboard text is not subject to JSON framing. Actual mode-specific
arguments, output framing and event keys must be documented alongside each
worker; the header does **not** promise one universal decoder CLI.
TX mode authorization and PTT permissions live in the GPLv2 core registry,
routing graph and rig control checks, not in the worker package.

**Licensing boundary:** This header is GPLv2. A separate GPLv3-only
`rrmodem-*` executable may be packaged and spawned using this process
interface without importing GPLv3 implementation source into RustyRig;
the overall distribution and license notices must still be reviewed.
No GPLv3 source or protocol tables are included here.

## Not public yet

The many headers under `inc/rrclient/`, `inc/rrserver/`, and other private
implementation folders are **not** installed by `rustyrig-dev`. They
expose internal structures, routing state and implementation-specific
dependencies, and should not become an accidental external ABI. Existing
library SDK headers remain owned by their respective `*-dev` packages,
including `librustyaxe-dev`, `librrprotocol-dev`, and `librustyscript-dev`.
`rustyrig-fwdsp` currently provides its own manager headers.

Future independently reviewed public plugin APIs can be introduced in
`inc/rustyrig/` with explicit versioning. Avoid promising ABI stability
for structures exported unintentionally by including private headers.
