# Portable settings JSON and UI stall profiling

## Selective settings transfer

The Config panel offers **Export JSON** and **Import JSON** alongside the
existing encrypted SQL backup. Select only the desired categories:

- SDR Favorites (receiver URLs, labels, driver IDs)
- Favorites folders and their assignments, including empty folders
- Audio input/output device names and selected capture/playback sample rates
- Theme preference

The schema is `rustyrig-settings-1`. JSON import merges the selected categories;
it does **not** replace the client database, delete existing favorites or restore
private keys, passwords, authentication material, or active sessions.

The SDR Directory also has separate **Export Favorites…** and
**Import Favorites…** buttons. It supports including or skipping folder
assignments. The older **Import JSON…** action remains a provider-directory
catalog import, and is not a favorites backup.

Device settings and theme may require a restart after import. Imported audio
device IDs may not exist on another machine.

## GTK profiling for intermittent hangs

Open **Config → Profile GTK**, or start the client with
`RR_GTK_PROFILE=1`. Profiling defaults off and is session-only. The log lives at:

`~/rustyrig-gtk-profile-<PID>.log`

The watchdog runs on a separate thread and writes the same profiling records to stdout, RustyRig's `Log()` under `gtk.profile`, and the home-directory profile file. It emits:

- Main-loop heartbeat and process CPU percentage
- GTK stalls longer than 750 ms
- Per-thread Linux names, cumulative CPU milliseconds, and wait channels
- Slow SDR-directory population, SSTV line updates, and routing paints
- AF/RF spectrum sample and redraw counts, average and maximum redraw time
- Floating-panel layout event counts and window focus transitions

To reproduce the intermittent slowdown, turn profiling on before connecting to
the SDR, keep RustyRig focused until it becomes choppy, then switch to another
window and back. Compare the **GTK STALL** records and per-thread CPU changes
with **window-focus** and **RF-spectrum**/**AF-spectrum** records. If there
are no heartbeat stalls but CPU is high, inspect redraw rates and the busiest
threads instead of assuming the main loop is blocked.

The profile contains process/thread names and environment-dependent details;
review it before sharing. Disable the checkbox or unset
`RR_GTK_PROFILE` for normal use.
