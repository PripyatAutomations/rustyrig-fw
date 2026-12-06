# RustyRig troubleshooting and diagnostic guide

This guide is for operators diagnosing a problem themselves or preparing an
actionable bug report. Start with the narrowest logging needed; collecting
everything usually makes timing-related problems harder to reproduce.

## Quick start: collecting a useful report

1. Write down the **RustyRig version/commit**, distribution, desktop/session
   (X11/Wayland), what action triggered the fault, and whether it reproduces.
   For an SDR problem, include the *receiver type*, whether the connection is
   local or proxied, and whether another server or client can reproduce it.
2. Open the **Log** tab, then click **Settings** (gear). In the **Debug
   profile** list, select the closest preset and click **Load**, followed
   by **Apply to Client**. Leave the ordinary log level at `*:info` after
   the test.
3. Reproduce the problem. If the UI freezes, launch the client from a terminal
   in GUI mode so independent watchdog messages remain visible. GTK and core
   stall watchdogs also write home-directory files.
4. In the **Log** tab select **Export → Diagnostic Bundle (ZIP)**, or
   **Export All (CSV)** / **Export Selected (CSV)** when a smaller sample
   suffices. The bundle includes retained log rows and, when available, the
   current process's GTK and core watchdog files.
5. **Review before sharing.** Log messages can contain callsigns, server
   addresses, hostnames, chat messages, file paths or other station details.
   The ZIP does not intentionally bundle passwords, private keys or entire
   configuration databases. A screenshot plus the exact sequence of clicks
   is often useful.

The Log tab can be filtered by text; temporarily disable **follow tail** by
scrolling upward or selecting entries. Return to the bottom to resume.
**Settings → Session log file** is separate from the runtime logger:
**Start capture** writes retained backlog, inserts a
`SESSION CAPTURE START` boundary in the Log tab, then appends new rows until
**Stop** or exit. This distinction lets someone tell what occurred before and
after recording began.

## Where `log.file` writes

The **runtime logger** uses the `log.file` configuration key. In
`~/.config/rrclient.cfg` (or the system `/etc/rustyrig/rrclient.cfg`), add
the following under `[general]`:

```ini
[general]
log.file=~/rrclient.log
log.level=*:info
```

Absolute paths are supported, as are `~/filename`, `$HOME/filename`
and relative paths. On Linux, relative names such as `rrclient.log` resolve
against **your home directory**, not necessarily the directory where the
client was launched. Parent directories must exist and be writable. Files are
opened in append mode, so previous log content is retained.

Most effective settings use packaged defaults, the system file, the
user file, then saved `client.db` overrides. **`log.file` is the
exception:** when explicitly set under `[general]` in a configuration
file (system, user, or `-f`), that path wins over an older saved SQLite
override both at startup and on reload. If no file explicitly sets
`log.file`, the database-saved setting can still override its packaged
default. This prevents previous **Save Config** snapshots from silently
redirecting logs to stale locations.

For a one-off diagnostic run that bypasses all database overrides:

```sh
rrclient --ignore-db-config
```

Use **Log → Settings → Runtime log.file → Apply / Reopen** to change the
real logger destination **without restarting**. This is not the Session
capture path. A successful reopen retains the logging callbacks, log filters
and queued worker logs. The Log tab shows a success or failure result;
on failure the previous output file remains active. Use **Save Config** or
`/save` to persist the new path *when no explicit file setting exists*.
If `rrclient.cfg` explicitly specifies `log.file`, edit that file instead
to make the change persist across restarts. Reloading config (including
SIGHUP) reopens the log when the effective `log.file` changes.

**If a configured file appears empty or missing:** inspect the active
`log.file` value in Config; check for saved DB overrides; check the
permissions of its parent directory; and remember that the logger appends
rather than truncating. A path under `/var/log` may not be writable by a
normal user. Testing a path such as `~/rrclient-debug.log` is a useful
way to separate permissions from configuration problems.

The TUI reserves stdout for its terminal interface. It does **not** mirror
ordinary logger messages or core-watchdog reports to stdout; use log files
or the in-application log instead. GUI mode may mirror logs to the launching
terminal. Explicit startup errors may still appear on stderr.

## Fullscreen startup and persistence

`ui.full-screen` sets the default GTK startup window state:

```ini
[general]
ui.full-screen=true
```

Use `false` to start in normal windowed mode. The client requests the
configured state before the window is displayed and reasserts fullscreen
after restoring the window geometry.

**A fullscreen change made inside the client takes precedence over the
configuration file.** The fullscreen toggle immediately writes the new
`ui.full-screen` value to the `config_overrides` table in `client.db`.
The effective configuration is assembled from packaged defaults, the
system configuration, the user's configuration, and finally these saved
database overrides. Therefore a subsequent restart or normal config
reload respects the saved user choice even if `rrclient.cfg` still says
the opposite. The setting persists independently of `ui.save-on-exit`.

To diagnose a conflicting `rrclient.cfg`, start once with
`rrclient --ignore-db-config` to bypass saved overrides; this does not
delete them. Changing the effective `ui.full-screen` setting during a
normal config reload also updates the visible GTK window. The window
manager may reject fullscreen requests, so examine GTK's startup window
state log if the configured preference and actual state disagree.

## Log levels and subsystem filters

The `log.level` filter accepts a default level and subsystem patterns,
separated by commas. Examples:

```ini
log.level=*:info
log.level=*:warn,receiver.*:debug,sdr.*:debug
log.level=*:warn,audio.*:debug,routing.*:debug
```

Severity choices in the Log Settings dialog include `crit`, `audit`,
`warn`, `info`, `debug`, `crazy`, and `blitz`. Start with `info`
or `warn` for most reports; enable `debug` only for the area involved.
The **Subsystem** field can be searched, and **Add rule** helps compose a
filter without typing it manually. **Apply to Client** changes the local
client; **Server (copy only)** generates text for the server administrator
and deliberately does not push a remote log-level change.

The following built-in **Debug profiles** are available in the Log Settings
dialog (choose **Load**, then **Apply to Client**):

| Preset | Useful for |
| --- | --- |
| Normal | Return to ordinary `*:info` logging |
| Profiling / performance | All `profiling.*` and `profile.*` DEBUG records plus core scheduling, GTK, audio, fwdsp and `profile.media.rtp` timing context; unrelated subsystems stay at WARN |
| Core stalls / freezes | Scheduler delays, core thread and event dispatch |
| SDR connection / directory | SDR availability, catalogs, bridges and connection attempts |
| Audio / underruns | Audio routing, streams, timing and media underruns |
| Patchbay / DSP | Routing graph, patchbay operations and DSP |
| Modems / decoders | Worker or decoder failures and events |
| Network / cluster | Connections, WebSocket, mesh and media transport |
| GTK UI / windows | GTK interactions, UI timing and window behavior |
| Everything (very verbose) | Broad `*:debug` capture; use only briefly |

The **Profiling / performance** preset collects timing events without enabling full
DEBUG traffic from chat, network sessions or device protocols. It changes the
client log-level filter, not the independent GTK profiler settings; enable
**Profile GTK** separately when detailed callback, redraw or thread snapshots
are needed. Export a diagnostic bundle after reproducing the issue and review
it for station identifiers, addresses or other sensitive metadata before sharing.

You may also **Save as…** a custom profile. Custom recipes are stored in
the client settings database and can be loaded again later. The Log tab's
**Export** menu offers CSV for all or selected rows and a ZIP diagnostic
bundle. These exports contain only retained history: export promptly after
reproducing a problem.

## GTK profiling configuration

GTK profiling is configured through `profiling.gtk.*` under `[general]`.
The lightweight independent watchdog is enabled by default to help diagnose
rare freezes, but regular detailed metrics are not. Config's **Profile GTK**
checkbox controls `profiling.gtk.detailed`; Save Config persists the choice.

```ini
[general]
profiling.gtk.watchdog=true
profiling.gtk.detailed=false
profiling.gtk.stall-ms=500
profiling.gtk.slow-ms=250
profiling.gtk.metrics=true
profiling.gtk.threads=true
profiling.gtk.heartbeat=true
profiling.gtk.window-focus=false
profiling.gtk.slow-callbacks=true
profiling.gtk.events=true
profiling.gtk.spectrum=true
profiling.gtk.stdout=true
profiling.gtk.file=true
profiling.gtk.log=true
profiling.core.stdout=true
```

| Key | Default | Purpose |
| --- | --- | --- |
| `profiling.gtk.watchdog` | `true` | Keep the independent stall watchdog running, even without verbose profiling |
| `profiling.gtk.detailed` | `false` | Enable detailed GTK profiling; also controlled by Config → Profile GTK |
| `profiling.gtk.stall-ms` | `500` | Stall threshold, clamped to 100–60,000 ms |
| `profiling.gtk.slow-ms` | `250` | Slow-callback threshold, clamped to 10–60,000 ms |
| `profiling.gtk.metrics` | `true` | Include named GTK METRIC records *when detailed mode is enabled* |
| `profiling.gtk.threads` | `true` | Include Linux per-thread CPU and wait-state snapshots during stalls in detailed mode |
| `profiling.gtk.heartbeat` | `true` | Report periodic GTK heartbeat and CPU summaries in detailed mode |
| `profiling.gtk.window-focus` | `false` | Include `GTK METRIC window-focus in/out` when detailed metrics are enabled |
| `profiling.gtk.slow-callbacks` | `true` | Include slow GTK callback warnings when the profiler is active |
| `profiling.gtk.events` | `true` | Attribute GTK stalls to the active event/subscriber when known |
| `profiling.gtk.spectrum` | `true` | Collect AF/RF spectrum paint and sample-rate metrics when detailed metrics are on |
| `profiling.gtk.stdout` | `true` | Mirror GTK profiler output to the GUI process's terminal |
| `profiling.gtk.file` | `true` | Append GTK profiler output to a PID-specific file in the home directory |
| `profiling.gtk.log` | `true` | Mirror detailed profiler messages to client `profiling.gtk` logging |
| `profiling.core.stdout` | `true` | Print core watchdog messages in GUI mode only; never in TUI |

For detailed diagnostics, set `profiling.gtk.detailed=true` and restart the
client, or toggle **Profile GTK** in Config. `--profile-gtk` also sets
the detailed config option for that launch. The legacy
`RR_GTK_PROFILE` environment variable is no longer needed.
Turning on details emits significantly more records; return the checkbox
to off after reproducing the problem. The watchdog's output files are:

- `~/rustyrig-gtk-profile-<PID>.log`
- `~/rustyrig-core-stalls-<PID>.log`

A GTK stall message identifies the duration, active event/subscriber (when
known), and CPU percentage. An independent core stall message identifies
the delayed phase, callback and queue backlog. The two watchdogs run
independently of the affected UI/core loop, so their files may reveal a
hang even when the Log tab cannot redraw.

The focus messages:

```text
GTK METRIC window-focus in
GTK METRIC window-focus out
```

are **off by default**. They are not errors. To enable them for a
focus/visibility freeze, set
`profiling.gtk.detailed=true`,
`profiling.gtk.metrics=true`, and
`profiling.gtk.window-focus=true`. Setting the final option to false
removes the noise while keeping other profiling.

To limit diagnostic overhead, use `profiling.gtk.metrics=false` or
`profiling.gtk.heartbeat=false` in detailed mode. When changing profiling
settings in a configuration file, restart GTK or toggle the Profile GTK
checkbox off and on to re-read them. The watchdog never calls GTK
from its worker thread.

## Problem-specific suggestions

**UI freezes while SDR audio continues:** compare timestamps from
`GTK STALL`, `CORE STALL`, `core.event`, `profiling.gtk`,
`RF-spectrum` and `AF-spectrum`. Does switching to another application
temporarily unfreeze paint? Note whether the clock continues and whether
the problem begins on Connect. Enable the `GTK UI / windows` and
`Core stalls / freezes` profiles for separate reproductions, instead
of using Everything immediately.

**SDR will not connect:** use the `SDR connection / directory` preset.
Report source type (KiwiSDR, OpenWebRX, SpyServer, RTL-SDR/cluster),
whether it is in Favorites, direct vs proxy/room connection, and what
the status shows at the point of failure. Map and Directory connection
actions should share the same server-assigned listening-room path.

**No sound but a moving waterfall:** check the selected speaker/device,
capture and playback state, per-stream gain, mute and RX routing. Use
`Audio / underruns`. A visible waterfall by itself does not prove
audio is reaching the speaker sink.

**A patchbay graph looks wrong:** note local vs server routing, page number,
any trunk links, saved positions and whether the problem is visual or
actually changes audio. Use `Patchbay / DSP`; screenshots with labels
visible help reproduce layout issues.

**Modem decode missing:** use `Modems / decoders`. Record receiver
frequency and mode, sample rate, worker/decoder type, AF waterfall
activity, and whether input came from a live stream or Recording
Playback. A test WAV and precise failure timestamp are especially useful.

**Settings changed but nothing happened:** determine whether you modified
the file or the active configuration, whether `client.db` overrides the
file, and whether a restart is required. Use
`rrclient --ignore-db-config` *only for diagnostic isolation*, not as
a substitute for deliberately saving the settings you want.

### Safe sharing

Before sending diagnostics, inspect included log rows and screenshots.
Remove passwords, tokens, private keys, precise private station locations,
and anything else you do not want to disclose. Prefer a short, reproducible
test with the narrowest applicable log preset.

More detail: [portable settings and GTK profiling](doc/portable-settings-and-ui-profiling.md),
[operator guide](doc/operator-guide.md), and [environment variables](doc/environment-variables.md).
