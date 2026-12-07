# RustyRig scripts (source tree)

This directory contains the scripts shipped with RustyRig.

- `*.rrs`: client script examples, optional scripts, and packaged autoload scripts
- `ui/`: packaged UI definitions and theme
- `rackbay/`: packaged RackBay block scripts

Build and Debian packaging now read these files from `rrscripts/` rather than
`doc/examples/scripts/`. **Installed locations are unchanged**, including
`/usr/share/rustyrig/scripts/client/autoload/`,
`/usr/share/rustyrig/scripts/client/ui/` and
`/usr/share/rustyrig/scripts/client/rackbay/`.

This is a repository-only source move. Operator scripts and files in user
configuration directories are not migrated or modified. Some optional scripts
must still be loaded explicitly; moving them does not enable autoload.
