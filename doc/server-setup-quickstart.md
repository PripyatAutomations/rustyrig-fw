> **Documentation status (2026-12-08):** Retained source-tree working/reference notes, not a reviewed current handbook chapter. See [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md) for reviewed guidance and verification limits. Detailed claims and examples need individual source/live revalidation. Do not automatically publish this file in the handbook.

# First-time rrserver setup (GTK wizard)

Use the configuration wizard when bringing a new RustyRig server online.
The wizard is written in RustyScript; configuration changes still go through
the server's authenticated, revision-checked APIs. It never keys PTT for you.

## Start

1. Connect rrclient to the rrserver with a **local owner account**. TLS
   trust and login must already work. Open **SrvRouting → Setup Wizard**
   or run `/server-setup`. A newly unconfigured server may offer it
   automatically on owner login.
2. **Soundcards:** add the server's physical RX capture and TX playback
   devices (ALSA/Pulse URI, not your computer's devices unless you run
   Desktop Mode). Choose a sample rate and channels, then press **Add
   and apply sound device**. Wait for the confirmation. If devices are
   not detected, check the server audio backend and Log tab first.
3. **Rigs:** click **Add Rig**, choose a unique alias and backend, then
   save. For a Hamlib `rigctld` connection use model **2** and a
   `host:port` endpoint (commonly `127.0.0.1:4532`). For flrig
   use model **4** and its configured endpoint. For direct serial CAT,
   use the relevant backend and device path. Select the saved RX and
   TX card numbers if you want the wizard to connect the default lanes.
   Keep **TX disabled** until receiving and CAT readback work.
4. **Users:** create separate operator accounts and grant only needed
   privileges. The server sends an initial password privately; the
   operator should change it. Use Admin for advanced grants.
5. **Settings and Modules:** save changed values individually. Settings
   marked next-start do **not** apply until rrserver is restarted.
6. **Review:** inspect the summary, then test CAT and RX audio from
   SrvRouting. **Finish** closes the wizard without silently applying
   any unsaved changes. Reopen with `/server-setup` to read current
   saved values.

The client configuration wizard is separate: run `/client-setup` to
see the client-side guidance. It does not configure remote server audio.

## When something fails

- **No catalog / request denied:** check that the account is a local
  owner and that the server is connected. The catalog is deliberately
  private.
- **No devices:** the device list describes hardware on rrserver. Check
  server ALSA/Pulse plugins, permissions and logs.
- **Save rejected or stale revision:** another change may have occurred.
  Close and reopen the wizard, review the current values, then retry.
  Do not repeatedly submit an unacknowledged save.
- **No acknowledgment:** the wizard times out rather than guessing.
  Reopen to verify what actually persisted; export the **Log** tab
  alongside the server log for troubleshooting.
- **File-managed server:** when `core.dynamic-config=false`, some
  wizard settings are read-only. Edit the server configuration file
  with administrator access instead.
- **Rig exists but no audio:** a backend and physical card alone do
  not guarantee a functioning PCM path. Verify graph wiring, live
  capture/playback, and rig status in SrvRouting.

The workflow is intentionally receive-first; an accepted Save response
does not certify that a physical radio, CAT cable or audio card works.

## Developer checks

Run `bash rrclient/tests/test_script_examples.sh` with an installed
`librustyscript` development package. It parses each shipped page and
runs mocked page initialization and Add Rig events. The GitHub
`script-native-audio.yml` workflow also compiles the C bindings and
runs a standalone RustyScript VM check. The full setup still needs a
GTK client connected to a fresh, test rrserver.

New page examples live under `rrscripts/ui/cfgwizard/`. Pages are
ordered by the numeric prefix and can be overridden in user/system
UI script directories without recompiling the client.
