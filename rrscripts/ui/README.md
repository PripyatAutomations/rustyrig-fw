# RustyRig UI layouts

RustyRig loads each named UI layout independently, using the first usable
script in this order:

1. User: `$XDG_CONFIG_HOME/rustyrig/scripts/client/ui/`
   (defaults to `~/.config/rustyrig/scripts/client/ui/`).
2. Administrator: `/etc/rustyrig/scripts/client/ui/`.
3. Distribution: `/usr/share/rustyrig/scripts/client/ui/`.

The distribution directory is package-owned and may be replaced on upgrade.
Copy only the files you want to customize into the user or administrator
directory, retaining the same filename. Do not edit the packaged copies.
The directories are not merged within a file: an override replaces that
entire layout. Missing, unreadable, malformed or incompatible overrides are
logged and the next location is tried. The client log subsystem
`ui.layout` identifies the actual loaded path.

## Available layouts

- `server-picker.rrs`: Alt+X or /server; profile list and actions.
- `server-editor.rrs`: new/edit profile form.
- `userlist.rrs`: upper right room roster tile.
- `vfo.rrs`: lower right radio controls tile.

The primary Main pane and the two-to-one roster/VFO split are currently
native workspace geometry. Layout scripts describe the controls inside each
tile; arbitrary split trees are not yet script-configurable.

Example (personal override):

```sh
mkdir -p "${XDG_CONFIG_HOME:-$HOME/.config}/rustyrig/scripts/client/ui"
cp /usr/share/rustyrig/scripts/client/ui/vfo.rrs \
   "${XDG_CONFIG_HOME:-$HOME/.config}/rustyrig/scripts/client/ui/"
```

Edit the copy. Preserve native binding IDs, widget kinds and action names.
Password entries must remain masked. Restart rrclient to reload the workspace;
picker/editor layouts are reread when opened. Remove the override to restore
the next lower-priority copy.

These are restricted layout scripts, not ordinary user/autoload RustyScripts.
They run in a separate layout VM with UI creation and capability functions;
normal script-manager/autoload rules are separate. GTK does not consume these
layouts yet.

## Themes

`default.theme` is a shared semantic RGB palette in GLib keyfile format.
Copy it to the same user or administrator override directory as a UI layout.
Set `[theme]` properties to `#RRGGBB` values. Missing properties use built-in
colors; invalid recognized values reject that file and try the next location.
Restart the TUI to apply changes. The `ui.theme` log identifies the loaded
file. Terminal rendering selects truecolor, 256-color or 16-color output;
explicit IRC formatting remains separate. GTK3 does not use this palette yet.

## IRC tools and workspace sizing

The Tools tile replaces VFO on IRC connections. Override `toolbar-irc.rrs` to add
buttons with `action="/command arguments"`; commands use the normal client
parser and permissions. Load any addon defining custom commands separately.
Radio and IRC divider width and tile weights are saved independently in
client.db under `ui.tui.radio.*` and `ui.tui.irc.*`. The active titlebar
background is `panel.header.active` in the theme.

`toolbar-rig.rrs` defines an optional second Tools tile alongside the radio
VFO. Set the root panel's `value="enabled"` in a user override to show it.
The VFO remains independently defined by `vfo.rrs`. The rig toolbar has its
own persisted tile weight. The old `tools.rrs` is a fallback if the renamed
IRC layout cannot be loaded.

## Configuration wizard pages

The ordinary autoload script `cfgwizard.rrs` owns wizard navigation, GUI
construction, catalog state, form defaults and explicit save actions.
Open it with `/server-setup [profile]` or `/client-setup`. The server
wizard is also offered on owner/superadmin login to a hardware-unconfigured
server. The stock internal test rig alone does not count as a hardware setup.

Pages are discovered from the same three UI directories above, in their
`cfgwizard/` subdirectory. A filename must have the form
`<decimal-index>-<scope>-<name>.rrs`, for example
`150-server-users.rrs` or `150-client-audio.rrs`. The scope is either
`server` or `client`. The index is a numeric ordering key, not a page
number; equal indices are ordered by filename. A same-name higher-priority
file replaces the lower-priority file. Invalid layouts fall back to the
next scope. Reopen the wizard to discover new or changed pages.

Example custom page, saved as `cfgwizard/125-server-site-check.rrs`:

```c
ui.add(dict {
    kind="panel"; id="sitecheck"; label="Site checklist"; spacing=12;
});

ui.add(dict {
    kind="label"; id="check"; parent="sitecheck";
    label="Verify the radio is on the correct antenna before testing RX.";
});
```

The root is a panel, its label is the page title, and all other controls
must have a parent. Supported page controls currently include labels,
entries, masked entries, checkboxes, buttons, rows and columns. Keep
control IDs short. The wizard wraps labels and scrolls long pages.
A button action beginning with `/` invokes an ordinary local client
command on an explicit click. Built-in dynamic sections use named
actions in the controller (such as `rigs` and `soundcards`).
Custom actions requiring new behavior can extend the autoload controller.
The client never downloads or executes arbitrary server-supplied scripts.

Wizard pages appear in Scripts Manager as **Wizard page · Packaged**,
**System** or **User**; editing a packaged page creates a user override.

### Current setup APIs

- `ui.wizard.pages(scope)`: ordered, parsed page descriptors.
- `ui.wizard.count(array)`, `ui.wizard.at(array,index)`: inspect arrays.
- `server.config.profile()`, `server.config.refresh(profile)`: selected
  profile and owner-only catalog refresh.
- `client.server.config.catalog`: status, begin, setting, rig, device,
  graph and end events tagged with profile. Graph includes CAS revision.
- `server.config.rig.save(profile,fields)`: validated backend request.
- `server.config.audio.cards(snapshot)`: existing graph-owned cards.
- `server.config.audio.add(snapshot,rx,tx,rate,rx_channels,tx_channels)`:
  candidate graph with a new card (no implicit connections).
- `server.config.audio.wire(snapshot,uuid,rx,tx)`: candidate graph with
  missing RX/TX lanes. Refuses conflicting existing routes.
- `routing.server.audio.save(profile,revision,snapshot)`: existing CAS
  save, with server authorization and PTT interlocks.
- `client.server.config.routing`: backend and graph acknowledgments.

The catalog is not a relay/mesh object and does not contain credentials.
Configuration discovery does not change anything. Each explicit save
is separate; a rejected or timed-out operation requires reloading
authoritative values before retrying. The general settings and module pages now use typed, allowlisted
`server.config.setting.save(profile,fields)` requests with the original
saved value (compare-and-set). Settings are persisted in
`server_setup_settings` in master.db and take effect on the next rrserver
start, not mid-session. File-managed servers are read-only for these
settings. Station identity and secrets are not writable through this API.
The GPSD and NMEA modules have install-aware toggles; required and
backend-dependent modules retain their existing lifecycle.

The Users page uses `server.config.user.add(profile,fields)` and
`server.config.user.save(profile,fields)`. These require a local owner
and share the existing temporary-password and partial-account-edit paths.
The current account is protected; no password is included in the catalog
or acknowledgment. Privileges, session limits and enabled state can be
edited, using compare-and-set against the original values. Advanced
resource grants, groups, account removal and password resets remain in
Admin.

Open the server wizard from Panels > Connections > Server Configuration
Wizard, or SrvRouting > Setup Wizard for that tab's selected server.
A fresh-server TLS protocol regression is in
`rrserver/tests/server_setup_live.py`; run it with
`bash rrserver/tests/test_server_routing_live.sh` after building rrserver
and rrhashpass. Full interactive GTK testing also requires installed
client/server packages and their shared libraries.
