# UI status reporting and diagnostics

A status or validation message displayed in a GTK window, dialog, or
tab **must be logged on change**. Tester logs must be sufficient to
reconstruct failures without screenshots.

GTK labels: include `<rrclient/gtk.status-log.h>`, then call

```c
status = gtk_label_new("");
rr_gtk_status_watch(status, "gtk.feature", LOG_INFO);
```

before any asynchronous update. The watch handles all subsequent
`gtk_label_set_text()` calls, deduplicates unchanged text, and
automatically elevates failure messages to `LOG_WARN`. For high-rate
state/measurement fields choose `LOG_CRAZY`, and for clock/throughput
or other per-frame/per-second telemetry choose `LOG_BLITZKREIG`.
These levels prevent normal log floods while retaining detailed
profiling when enabled.

For non-label widgets (e.g. the sign-on Cairo panel) log when the
underlying status actually changes. For core/TUI-originated statuses
log at the model setter or event source so no GTK instance is needed.
Do not log user secrets or raw passwords; log the *result* of operations
instead. Never log again from a redraw function, a per-frame renderer,
or `receiver_directory_info()`.

The SDR Directory additionally prints the independent provider cache
state for Kiwi/AetherSDR, OpenWebRX, SpyServer, FM-DX, UberSDR, SDR List,
Receiverbook and SDRx.io. Logs record provider imports and cluster
status replies, including whether the server has a valid cache,
upstream HTTP result and refresh schedule. Reading the Directory
does not force an upstream download. A standalone client still owns
its private manual/User SDR entries and provider cache.
