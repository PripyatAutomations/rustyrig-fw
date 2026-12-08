# Client hotkeys

GTK and TUI register native actions by stable ID; client.db stores overrides
under hotkeys.v1.ID. Restarting or reloading scripts retains those overrides.
An empty binding disables an action. A semicolon separates alternate keys.
Prefixes are _ (Shift), & (Alt), ^ (Ctrl), @ (Super). Examples: &Z, ^space,
_^F, F1. Use logical key names (Return, Left, question). The regex is matched
against main and main/<page> or the registered GTK window ID; empty is global.
Scoped actions win over global actions, then registration order. Duplicate
bindings in identical scopes or against global bindings are flagged; regex
overlap in different scopes is not generally decidable.

Use /hotkeys in GTK for a script-built manager or in TUI for a text listing.
Each GTK row has its own Apply and Reset buttons. Both frontends support /hotkeys active and commands such as:
    /hotkeys set sdr.directory '^D' ''
    /hotkeys reset sdr.directory

Script API: hotkeys.list([window]), get(id), set(id,keys,windows), reset(id),
register(id,label,keys,windows), unregister(id), context(). Script registration
IDs must be globally unique. Actions deliver an owner-scoped event:

    event script.init {
        hotkeys.register("example.toggle", "Toggle example", "&E", "^main$")
    }
    event hotkey.action {
        if (event.id == "example.toggle") { chat.print("Example") }
    }

Script unload unregisters its actions but retains overrides. Legacy hotkey
declarations still work as fallback. GTK tracks the physical PTT key until
release; terminal input supports PTT toggle only. Rebuild/install librustyui
before building this client. GTK Routing and SrvRouting register their canvas undo, redo, select, cancel and delete actions. Other toolkit-local editing/navigation shortcuts are not yet migrated.
