> **HISTORICAL / DO NOT PUBLISH AS CURRENT.** Historical documentation audit before the documentation repository was populated. Archived December 8, 2026. Original at [source revision](https://github.com/PripyatAutomations/rustyrig-fw/blob/e951c7bc91324640ae162812262fcfe08efd9ebc/doc/DOCUMENTATION-AUDIT-2026-12-08.md). Current documentation: [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/verification.md). Original relative links have been adjusted for this directory; old claims and examples are intentionally retained.

# Documentation currency audit — December 8, 2026

**Scope:** source/documentation cross-check and recent commit-history review
of `rustyrig-fw` (main), `librustyaxe` (main), `librrprotocol` (main),
and `rrpk` (**master**). This is an **initial targeted audit**, not a claim
that every Markdown/text file or every API has been exhaustively reviewed.
The future `rustyrig-doc` repository does **not** exist in this audit's
source manifest and no files have been moved to it.

**Audited revision anchors (before this report):**

| Repository | Branch | Reference revision |
| --- | --- | --- |
| [rustyrig-fw](https://github.com/PripyatAutomations/rustyrig-fw) | main | `faf851c27a27b59029fcb786cbaf32de537876ba` |
| [librustyaxe](https://github.com/PripyatAutomations/librustyaxe) | main | `d34114ab6a758a1376ef6277434af5f678a1e266` |
| [librrprotocol](https://github.com/PripyatAutomations/librrprotocol) | main | `2940957ebaea47922eb22edc197cad4c54e5cda7` |
| [rrpk](https://github.com/PripyatAutomations/rrpk) | master | `efa3b0ec929a157bf367341badbb30fbc3941435` |

These are source snapshots, **not** pinned requirements for end users.
Document dates are not sufficient evidence of currency. In particular,
RustyRig's December 7–8 changes to runtime UI widgets, setup wizards,
native SDR providers, audio graphs and protocol capabilities supersede
numerous earlier design notes.

## High-priority contradictions corrected

| Source(s) | Evidence from code/history | Disposition |
| --- | --- | --- |
| `QUICKSTART.txt`, `doc/QUICKSTART.txt` | `librrprotocol/wire-schema.json` and generated `wire-version.h` declare wire **v2 / `rustyrig.v2`**; December 8 commits added v2 required features and optional metadata | Updated canonical quickstart; converted duplicate `doc/QUICKSTART.txt` into a documented pointer rather than maintaining conflicting instructions |
| `README.md`, `doc/operator-guide.md` | Protocol v2 rollout does not imply independently maintained browser WebUI has passed v2 CAP/media end-to-end tests | Corrected current interface/support description and added user setup references |
| `doc/client-parity.md` | Its `rustyrig.v1` parity rows are historical; WebUI v2 parity is listed as unfinished in `librrprotocol/doc/wire-v2.md` | Marked as **historical feature parity matrix**, not an assertion of current browser compatibility |
| `doc/SERVER_SETUP.md` | `rrpk` maintains the root `reinstall.sh` frontend and `packaging/build-debs.sh`; maintained `rrpk` release branch is **master** | Corrected install command and branch guidance; linked the script-driven setup wizard and current package scopes |
| `librrprotocol/README.txt` | Strict compact wire schema/registry exists; the previously cited `rustyrig-fw/doc/EVENT_REGISTRY` reference is not authoritative | Replaced outdated prose with v2 wire, security, source-of-truth and API navigation |
| `librrprotocol/API.md` | Library C API draft version is not a network protocol major | Clarified that the C API and v2 wire protocol are distinct |
| `librrprotocol/doc/wire-v2.md` | December 8 schema commits added version minimum/feature masks, optional metadata, and descriptor capability fields, but this is not proof of complete peer implementation | Updated milestone wording; retains **live negotiation, failover and browser parity** as unverified release gates |
| `doc/RUSTYSCRIPT-UI.md`, `doc/RUSTYSCRIPT.md`, `doc/RUSTYSCRIPT-START-HERE.md` | December 8 `librustyaxe/rustyscript/runtime.c`, `rrclient/script.c`, and `librustyui/core/layout.c` now implement typed widget IDs with different host factory signatures | Added/linked the [canonical UI API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md), updated examples and removed an obsolete “not yet supported” first-class handle statement |
| `rrscripts/ui/README.md` | The executable setup page VM differs from the shared declarative UI layout VM; `ui.widget.create` uses positional vs. descriptor arguments | Added explicit distinction, fixed unbraced `if` in sample and linked the canonical UI API |
| `doc/RUSTYSCRIPT-API-REVIEW.md` | Original December 4 audit predates typed widget and packing commits | Marked historical; open audit issues remain open until separately verified |
| `doc/RUSTYSCRIPT.md` | Its example references `doc/examples/scripts/*.rrs` did not exist in tree | Corrected two broken links to the actual bundled `rrscripts/*.rrs` files |

### Additional corrections in this review

- `doc/INSTALLING`: fixed a literal escaped newline, linked the rrpk
  installer/wizard, distinguished systemd from Devuan/SysVinit operation,
  and removed unsupported assumptions about browser WebUI compatibility.
- `doc/object-property-protocol.md`: labeled the old `multirig`
  / `rustyrig.v1` Phase 4 notes historical and linked the current v2
  schema and compatibility reference.
- `doc/wire-protocol-review.md`: marked the October design proposal
  historical now that the compact v2 wire implementation exists.
- `doc/compact-wire-codec.md`: stopped describing browser wire parity
  as live/verified merely because there is a separate JS codec.
- `doc/audio-backend-modules.md`: corrected `rrpk` Debian builder
  path after its `packaging/` move.
- `doc/remote-sdr-providers.md`: included UberSDR and FM-DX native
  modules in its implementation inventory with experimental/live-test
  qualifications.
- `doc/WARNING_DOCS.txt`: replaced the obsolete generic warning and
  application-version speculation with canonical docs and the audit.
- `rrscripts/ui/README.md`: clarified that executable wizard page scripts
  and restricted RustyUI layout descriptors have different native APIs.

**Link check:** manually cross-checked relative Markdown targets in the
principal README, scripting docs, operator/server setup docs, receiver
directory, Rackbay, patchbay and first-QSO guides against the current
`rustyrig-fw` tree. Two missing paths were found in
`doc/RUSTYSCRIPT.md` and fixed. This is **not** a full cross-repository
anchor/link-crawl; remote pages, moved anchors and dynamically generated
documents require a future automated link checker.

## Needs a focused source and live-behavior revalidation

These are **candidates** for staleness, not proven defects. Preserve
their technical details until the relevant code owners validate them.

| Priority | Documentation | Why review before handbook publication |
| --- | --- | --- |
| P0 | `doc/SERVER_SETUP.md`, `doc/server-setup-quickstart.md`, `doc/first-qso-server-audio.md` | Test end-to-end fresh rrserver + wizard, saved audio devices, rig backends, account privileges, graph CAS revisions and re-opened persistence. Current CI parser/VM tests are not a live GTK setup certification |
| P0 | `doc/receiver-directory.md`, `doc/remote-sdr-providers.md`, `doc/receiver-transport-backlog.md`, `doc/remote-sdr-architecture.md` | Receiver directories and native transports changed quickly in December. Check current provider enumeration, transport availability, waterfalls, offline cache, supported backend versions and distinction between “listed”, “native RX”, and “browser only” |
| P0 | `doc/patchbay-pages.md`, `doc/RACKBAY.md`, `doc/shared-patchbay-renderer.md` | Shared renderer, SrvRouting parity, trunk/page moving, shadows, rig frames and common canvas controls changed. Verify every screenshot and UI path against current GTK before publishing |
| P0 | `doc/client-parity.md`, `librrprotocol/doc/wire-v2.md` | Capture actual v2 CAP/media/mesh cross-version integration results before reclassifying browser parity or rolling upgrade support |
| P1 | `doc/digital-decoder-roadmap.md`, `doc/modem-events.md`, `doc/rustyscript-audio-endpoints.md` | Snapshot enumerations and decoder test status may predate new workers/registry additions; distinguish code present, offline verified and RF verified |
| P1 | `doc/KNOWN-ISSUES.md`, `doc/release-checklist.md`, `doc/release-v1.0.md` | Old open issues may be fixed or reintroduced; close issues only after tests and retain release-gate evidence |
| P1 | `doc/RUSTYSCRIPT.md`, `doc/RUSTYSCRIPT-UI.md`, `librustyaxe/rustyscript/UI-API.md` | Cross-check documented examples in the **executable client host** and **declarative RustyUI form host** independently against registered natives; validate documented failure handling and lifetime semantics |
| P1 | `doc/platform-support.md`, `README.macos.md`, `librustyaxe/PORTABILITY.md` | Native Linux/Devuan, macOS and Windows capability claims need platform-specific clean builds before being marked supported |
| P1 | `rrpk/doc/PACKAGE-SCOPES.md`, `rrpk/packaging/README.md`, `doc/debian-archive-readiness.md` | Check new Debian testing/unstable CI artifacts, package contents and role-scoped installs; do not infer package availability from successful source compilation |
| P2 | `doc/OLD/*`, `doc/raj-docs/*`, dated internal audits, handoff notes, and `doc/LIBRUSTYGUI-TODO.md` | Classify as archival/developer records. Do not extract as current operator instructions without explicit review |

## Proposed `rustyrig-doc` migration

**No move, rename, redirect or duplicate repository has been created.**
The planned destination should have a stable, generator-friendly structure:

```text
rustyrig-doc/
  README.md
  handbook/
    01-getting-started.md
    02-operating.md
    03-server-setup.md
    04-receivers.md
    05-routing.md
    06-scripting.md
  reference/
    scripting/
      language.md
      ui.md
      native-api.md
    protocol/
      wire-v2.md
  developer/
    architecture/
    testing/
    release/
  archive/
  sources.yml
```

**Migration policy:**

1. Build `sources.yml` from the current [HANDBOOK-SOURCES.md](../HANDBOOK-SOURCES.md):
   each source needs `source_repo`, `source_path`, `source_ref`,
   `canonical_topic`, `audience`, `status`, `license`, and
   `destination_path`. A generated handbook must record upstream
   revisions and cannot silently merge contradictory duplicates.
2. Begin with current **user/handbook** documentation, followed by
   **reference** chapters. Move historical design plans to `archive/`
   only with an explicit historical banner, and keep library-specific
   C/API docs discoverable from their source repositories.
3. Preserve old URLs through stub Markdown redirects in each source
   repository, or re-export generated docs to their old paths. Do not
   delete existing documentation paths until links in READMEs, build
   scripts, issue templates and `rrscripts` examples have been updated.
4. Use relative links **within** a destination repo. For source links
   spanning repos, use stable commit URLs or canonical repository URLs,
   not fragile relative traversals.
5. Validate all examples and both script hosts. Keep feature status
   labels explicit: **implemented**, **offline tested**, **hardware
   tested**, **experimental**, **planned**, **obsolete**.
6. Add a link checker and source-history drift checker to CI. A new
   user-facing native API or protocol change should require either a
   canonical docs update or a review task referencing the changed API.
7. Before any published handbook, ensure claims about browser parity,
   TX/PTT, server authorization, networking and receiver support are
   supported by current end-to-end tests. Never infer safety from a
   schematic or parser-only test.

## Ongoing review workflow

- Compare docs with the actual declarations and registered operations in
  the same code revision, not just comments or commit messages.
- Start with high-risk, user-visible change areas: protocol, installer,
  first-run setup, permissions, radio/audio safety, local/remote
  routing, SDR discovery and script host behavior.
- Use `git log --name-status` or GitHub commit history to identify code
  changes newer than a feature's last documentation review.
- Record review results as **verified**, **corrected**, **pending test**,
  **historical**, or **unreviewed**. A file being old does not prove it
  wrong, and a recent edit does not prove it accurate.
- Maintain a single canonical API chapter per domain and cross-link
  tutorials. The forthcoming handbook should be composed from those
  chapters rather than diverging copies.

This audit is an input to the future documentation split, not a release
certification or a replacement for current feature tests.
