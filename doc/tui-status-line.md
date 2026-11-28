# TUI top status line

`tui.status-line` controls the first terminal row, where the window topic or
“status window” appears. It does not change the bottom status bar.

The default is:

```
tui.status-line=${topic} | VFO ${active_vfo}: ${active_freq_khz:---} kHz ${active_mode:---}
```

For example, show both VFOs and highlight the active one:

```
tui.status-line=\C11VFO ${active_vfo}\O A:${vfo_a_freq_khz:---} B:${vfo_b_freq_khz:---} kHz ${active_mode:---} ${active_ptt:RX}
```

Values are read from current client state whenever the TUI redraws. Updates
to inactive VFOs also trigger a redraw. After editing the configuration, use
`/reload`. An empty template leaves the top row blank; `${topic}` alone keeps
the original window topic. Long lines are clipped to the terminal width.

| Variable | Value |
|---|---|
| `active_vfo` | Active VFO letter |
| `active_freq`, `active_freq_hz` | Active frequency in integer Hz |
| `active_freq_khz` | Frequency in kHz with three decimal places |
| `active_freq_mhz` | Frequency in MHz with six decimal places |
| `active_mode` | Mode name |
| `active_width` | Filter width in Hz |
| `active_power` | Radio's reported power value |
| `active_ptt` | `TX` or `RX` |
| `vfo_a_freq`, `vfo_b_mode`, etc. | Same fields for a specific VFO; letters A–Z, either case |
| `window`, `win.title` | Current window title |
| `topic` | Current window topic/status text |
| `win.scroll` | Current window scroll offset |
| `server`, `user` | Server name and login user |
| `connection` | `ONLINE`, `CONNECTING` or `OFFLINE` |
| `rxcodec`, `txcodec` | Current local codec ID, or `NONE` |

Use `${name:fallback}` to display a fallback when a value is unavailable.
Unknown variables without a fallback expand to an empty string. Colors use
IRC formatting controls; in config values, `\C12` selects color 12 and `\O`
resets formatting. The full color table and style escapes are in
`doc/irc-formatting.md`. They respect `tui.use-color`. Percent signs are
literal. This template is TUI-specific;
GTK and the browser continue using their own displays of the same radio state.

The TUI has one Status, one Client Log and one Host Log tab shared by all
servers. Each line identifies its source server. **Alt+S** cycles the
connected servers from any TUI tab. If invoked in a room chat tab, it first
focuses Status so that the room's server context does not immediately override
the chosen server. Ctrl+Tab also works when the terminal sends it as a
distinct key sequence; most terminals send plain Tab instead, so Alt+S is
the reliable shortcut. **Alt+X** opens the server picker to select a particular
profile or connect an offline server. The shared system tabs' prompt shows
the selected server (or `no server`). Commands use that server; these tabs
are not chat destinations. The prompt is separate from the configurable top
row and the bottom tab list.
