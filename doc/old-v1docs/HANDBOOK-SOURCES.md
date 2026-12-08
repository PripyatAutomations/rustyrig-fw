> **HISTORICAL / DO NOT PUBLISH AS CURRENT.** Original proposed handbook source map, superseded by the new repository's source manifest. Archived December 8, 2026. Original at [source revision](https://github.com/PripyatAutomations/rustyrig-fw/blob/e951c7bc91324640ae162812262fcfe08efd9ebc/doc/HANDBOOK-SOURCES.md). Current documentation: [rustyrig-doc](https://github.com/PripyatAutomations/rustyrig-doc/blob/main/sources.json). Original relative links have been adjusted for this directory; old claims and examples are intentionally retained.

# RustyRig handbook source map

**Purpose:** Stable, maintained Markdown sources for generating a future
end-user **RustyRig User Handbook** and scripting developer reference.
**Status:** proposed publication structure; the handbook generator is not
implemented yet. This is a documentation manifest, not generated output.
For confirmed stale docs, correction history, unverified claims and the
planned `rustyrig-doc` destination, consult the
[December 8 cross-repository documentation audit](../DOCUMENTATION-AUDIT-2026-12-08.md).
No files have been moved to the future repository.

## Canonical documentation and ownership

Link to one canonical source per topic rather than copying the same
reference text into multiple chapters. Each source is owned by the
repository where the feature is implemented.

| Suggested chapter | Primary source | Audience | Content owner |
| --- | --- | --- | --- |
| 1. Getting started with scripting | [RustyScript: first script](../RUSTYSCRIPT-START-HERE.md) | Users, script authors | RustyRig |
| 2. Language syntax and VM | [RustyScript language and interpreter](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/README.md) | Script authors | librustyscript |
| 3. Widget objects and packing | [RustyScript UI API](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/UI-API.md) | Script authors | librustyscript + host |
| 4. UI controls, dialogs and events | [RustyRig UI scripting reference](../RUSTYSCRIPT-UI.md) | Script authors | RustyRig client |
| 5. Application-native scripting API | [RustyRig scripting API](../RUSTYSCRIPT.md) | Script authors | RustyRig client/server |
| 6. First-time server configuration | [Server setup quickstart](../server-setup-quickstart.md) | New operators | RustyRig |
| 7. Routing and reusable patchbay | [Routing script API](../routing-script-api.md) | Advanced users | RustyRig + RustyUI |
| 8. Scriptable patchbay blocks | [RustyScript block instances](https://github.com/PripyatAutomations/librustyaxe/blob/main/rustyscript/SCRIPT-BLOCKS.md) and [RustyRig block integration](../script-patchbay-blocks.md) | Script authors | librustyscript + RustyRig |
| 9. Audio and transport endpoints | [RustyScript audio endpoints](../rustyscript-audio-endpoints.md) | Advanced users | RustyRig |
| 10. Operational setup and troubleshooting | [Operator guide](../operator-guide.md) | Operators | RustyRig |

The [API review / compatibility gate](../RUSTYSCRIPT-API-REVIEW.md) is a
**developer appendix**, not normative user-facing API documentation.
The source of truth for exact signatures is the current C registration
code, verified by CI tests. Any text describing an unimplemented
interface must be clearly labeled as a proposal.

## Scripting docs: which file answers which question?

- **Can the language parse or evaluate this construct?** Use
  `librustyaxe/rustyscript/README.md` and `runtime.h`.
- **Does `widget` support this method/property?** Use
  `librustyaxe/rustyscript/UI-API.md`.
- **Which `ui.*` natives are registered, which controls exist, and what
  event fields are emitted?** Use `doc/RUSTYSCRIPT-UI.md` together with
  `rrclient/script.c` and `rrclient/gtk/gtk.script-gui.c`.
- **Can a script configure the server, rig or audio graph?** Use
  `doc/RUSTYSCRIPT.md` and the relevant specialized API document.
- **Why do two `ui.widget.create()` examples have different arguments?**
  The executable client accepts positional arguments; the shared
  declarative form loader accepts one descriptor `dict`. Both are
  documented together in the canonical UI API chapter.
- **Where are working examples?** See
  [bundled scripts](../../rrscripts/) and
  [wizard scripts](../../rrscripts/ui/cfgwizard/); run the relevant VM/GUI
  tests before treating them as verified examples.

## Future handbook generation contract

The generator should, when implemented:

1. Take the above primary sources as ordered chapter inputs using their
   canonical paths and Git revisions, recording the revision of
   `librustyaxe` alongside `rustyrig-fw`.
2. Preserve heading hierarchy, code fences, tables, relative anchors,
   required warnings and known limitations; resolve inter-repository
   links to the published handbook's stable references.
3. Include source attribution and license details. Do not silently
   relicense copied code or documents.
4. Separate **user tutorial**, **current API reference**, **developer
   internals**, **experimental API**, and **planned features**.
5. Run link checking and script syntax/VM tests on documented runnable
   examples. Flag references to functions absent from the current
   registration tables rather than guessing signatures.
6. Render reproducible outputs (HTML and PDF may be produced later);
   don't claim examples are integration-tested unless the associated
   test passed for the same revision.

## Editorial conventions

- Use one `#` document title, then `##` topic sections and `###`
  API subsections. Avoid duplicate heading IDs within a source.
- Use exact API names in code spans, e.g. `ui.widget.create`, and one
  small complete example per feature when possible.
- Note **host/context** (language runtime, executable client, server,
  RustyUI declarative layout) and **backend** (GTK/TUI) before documenting
  context-dependent native APIs.
- Explain return values, argument types, ownership/lifetime, events,
  security boundaries and failure modes. Distinguish documented calls
  from UI behavior that is merely proposed.
- Keep external URLs and local relative links valid; cross-link instead
  of copy/pasting reference text into every guide.
- Update this map whenever a new user-visible scripting API chapter is
  added or moved.

This map is designed to become a handbook build input; no automatic
handbook publishing is implied by its presence.
