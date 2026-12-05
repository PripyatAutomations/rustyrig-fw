# Troubleshooting RustyRig

## GTK focus metric messages

The following lines are **diagnostic focus-transition events**, not errors:

```text
GTK METRIC window-focus in
GTK METRIC window-focus out
```

They are **disabled by default**, even when GTK profiling is enabled, because changing window focus can produce a lot of repetitive output.

To enable these messages when investigating a focus-related freeze, add this option to the `[general]` section of your client configuration:

```ini
[general]
ui.gtk.profile.window-focus=true
```

Set it back to `false` (the default) to hide them again:

```ini
ui.gtk.profile.window-focus=false
```

On Linux, the client reads `~/.config/rrclient.cfg` and `/etc/rustyrig/rrclient.cfg`. The active client configuration can also be saved to `client.db` through **Save Config** or `/save`; saved database overrides take precedence over file defaults on subsequent startups. If changing the file has no effect, check the active Config settings and saved overrides. Restart the client after changing this setting.

**Focus messages require GTK profiling to be running.** Enable it through **Config → Profile GTK** or start the client with:

```sh
RR_GTK_PROFILE=1 rrclient
```

Profiling writes `~/rustyrig-gtk-profile-<PID>.log` and can also report to stdout and the client log. With `ui.gtk.profile.window-focus=false`, other diagnostics (including stall and watchdog reports) continue to work. The setting only suppresses the two `window-focus` metric records; it does not alter focus behavior.

For more profiling details, see [Portable settings and UI stall profiling](doc/portable-settings-and-ui-profiling.md).
