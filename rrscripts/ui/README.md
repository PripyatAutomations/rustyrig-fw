# RustyRig UI layouts

**API docs:** [Widget and packing API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md) · [RustyRig UI controls and events](../../doc/RUSTYSCRIPT-UI.md) · [Handbook source map](../../doc/HANDBOOK-SOURCES.md).

The top-level UI files in this directory run in the shared RustyUI **declarative layout VM**. They use `ui.widget.create(dict { kind=...; id=...; parent=...; })` and the model's `ui.pack` API. This differs from executable RustyScript pages under `cfgwizard/`, which use positional widget factories and receive events.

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
normal script-manager/autoload rules are separate. The RustyUI model
supports both GTK3 and TUI backends, but that is **not** a claim every
RustyRig GTK screen currently consumes every layout file. Confirm each
specific screen's adapter before claiming frontend parity.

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

## Executable configuration wizard pages

The packaged autoload script `cfgwizard.rrs` is the generic wizard
controller. It owns discovery, ordering, the dialog, navigation and catalog
collection. **Every page is an ordinary executable RustyScript**, not a UI
layout descriptor: it creates controls and handles UI/server events itself.
Open with `/server-setup [profile]` or `/client-setup`. On first owner login
to an unconfigured server, the script offers setup automatically.

Page filenames follow `cfgwizard/<index>-<scope>-<name>.rrs`. Scope is
`server` or `client`; index is numeric sort order, not a page number.
Pages are discovered under the standard *client UI* directories in order:
user, system, packaged. A same-name higher-priority page shadows the lower.
The script host resolves those same directories; it does not download or
execute code from the connected server.

Each page is loaded as its own VM when the wizard builds, and unloaded
when it closes. `script.init` first calls `ui.wizard.attach()` to use the
controller's GUI owner. The controller supplies `wz.page.root` as the
parent column and shared `wz.catalog`, `wz.graph`, `wz.revision`, and
`wz.profile` via ordinary `state.get`. Pages may use normal script
functions, `event ui.click`, server event handlers, catalog reads and
validated save APIs. The controller contains **no rig/soundcard/account-specific
button dispatch**. Native C still enforces server permissions and validates
all configuration submissions.

An independently editable custom page, saved as
`cfgwizard/125-server-site-check.rrs`:

```c
event script.init {
    if (!ui.wizard.attach()) {
        return
    }
    string root = state.get("wz.page.root")
    widget notice = ui.widget.create(root, "label", "site_check",
        "Verify your antenna and receive path before enabling TX.")
    ui.wrap(notice, true)
    widget done = ui.button.create(root, "site_check_done", "Checklist complete")
    ui.pack(root, done, dict { padding=6; align="end"; })
}

event ui.click {
    if (event.id == "site_check_done") {
        log.info("Setup checklist complete")
    }
}
```

Wizard lifecycle callbacks are **VM-local and page-scoped**. Define only
the actions a page needs: `event ui.wizard.enter`,
`event ui.wizard.leave`, or `event ui.wizard.validate`. The controller
invokes the selected page synchronously (so validation happens before Next),
rather than broadcasting to every page. A handler never has to compare
`event.page` or `event.action`; those are included only for compatibility.
The older `event ui.wizard.page` remains a fallback for user overrides.
If both are defined, the action-specific handler takes precedence.

Pages can use the full supported RustyScript GUI/event APIs. Keep widget
IDs unique across the wizard and wrap long descriptions for half-screen
windows. Avoid UI operations before attaching to the wizard. Save operations
are explicit; changing tabs does not automatically submit configuration.
The script editor shows packaged, system and user page overrides. Editing
a packaged page produces a user override. Close and reopen the wizard to
reload its modules.

`ui.wizard.entries(scope)` returns ordered `{file,title}` dictionaries,
`ui.wizard.module(file,load)` loads or unloads page scripts, and
`ui.wizard.attach()` lets a `cfgwizard/` page join its controller GUI.
`ui.wizard.count()` and `ui.wizard.at()` inspect arrays. The earlier
`ui.wizard.pages()` restricted layout parser is retained for compatibility
with other clients, but is no longer used by this wizard.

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
