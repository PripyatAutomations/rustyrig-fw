# RustyRig desktop tune-in links

The GTK client package installs a hidden `rustyrig-rrr.desktop` handler for
`x-scheme-handler/rrr` (XDG / XFCE). Normal RustyRig application launching
continues to use `rustyrig-client.desktop`.

Example:

```text
rrr://tune-in/mode=lsb/freq=7200/type=kiwisdr
```

`freq` is in **kHz** (7200 means 7,200,000 Hz). Alternatively, use
`hz=7200000`. Supported receive modes initially are `usb`, `lsb`, `am`
and `cw`; `type=kiwisdr` (or `kiwi`) is required. Both path-style
`/freq=…/mode=…` and query-string `?freq=…&mode=…` parameters work.
Unknown or duplicate parameters, invalid frequencies, and other URI
actions/types are rejected. These URLs **never initiate transmission**.

When opened, the handler sends the URL through a user-private Unix-domain
socket to an existing running rrclient. A per-user startup lock is acquired
before GUI initialization, so simultaneous links cannot launch duplicate
clients: the second launcher waits briefly for the first client's socket,
forwards the request, and exits. If no client is running, the first invocation
starts rrclient normally and processes its link after initialization.
A selected, online local KiwiSDR is preferred, followed by another connected
Kiwi. Otherwise the client selects a random accessible, disconnected Kiwi
from its **cached receiver directory** (reservoir sampling, as in Random SDR),
preferring a receiver whose advertised coverage includes the frequency.
The directory is not refreshed implicitly, and no arbitrary public receiver
is contacted if the cached directory has no candidate. The link waits up to
30 seconds for a newly started bridge to become online before tuning.

The URL does not select a specific remote host, require rrserver, or change
another receiver type's VFO. A rejection or unavailable Kiwi is reported in
the client UI.

The desktop file advertises the handler on install. To choose it explicitly
as your XFCE default if another application owns the scheme:

```sh
xdg-mime default rustyrig-rrr.desktop x-scheme-handler/rrr
xdg-mime query default x-scheme-handler/rrr
```

You can also test without a browser:

```sh
rrclient --rrr 'rrr://tune-in/mode=lsb/freq=7200/type=kiwisdr'
```
