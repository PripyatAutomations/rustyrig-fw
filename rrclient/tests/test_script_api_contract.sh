#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Prevent API capability typos and undocumented slash commands from reaching users.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 - <<'PY'
import pathlib
import re

root = pathlib.Path(".")
api = (root / "rrclient/script.api.inc").read_text()
start = api.index("script_api_capabilities[]")
end = api.index("};", start)
advertised = re.findall(r'"([^"]+)"', api[start:end])

sources = [
    root / "rrclient/script.c",
    root / "rrclient/script.rackbay.inc",
    root / "rrclient/script.graph.inc",
]
registrations = set()
for path in sources:
    if path.exists():
        registrations.update(re.findall(
            r'rrs_vm_register_native\s*\(\s*vm\s*,\s*"([^"]+)"',
            path.read_text(),
        ))
missing = [name for name in advertised if name not in registrations]
if missing:
    raise SystemExit("Advertised but unregistered RustyScript API(s): " + ", ".join(missing))

# The language parser performs authoritative checking; this guard provides
# a fast actionable error for packaged scripts before the C runtime is built.
legacy = []
for path in sorted((root / "doc/examples/scripts").rglob("*.rrs")):
    source = path.read_text()
    if re.search(r'script\s*\(\s*"/[^"]+"\s*,\s*\{', source):
        legacy.append(str(path))
if legacy:
    raise SystemExit("Missing script(command, description, body): " + ", ".join(legacy))
print(f"PASS: {len(advertised)} public RustyScript API names are registered; packaged command descriptions present")
PY
