#!/usr/bin/env python3
"""Source-level regression: every reviewed decoder appears in Add Modem.

The dialog must show unavailable workers too, so an operator can see what
needs rebuilding/installation. This checks the common registry that feeds it,
not machine-specific installed binaries.
"""
import re
from pathlib import Path

root = Path(__file__).resolve().parents[2]
descriptors = (root / "inc/rrclient/modem.capabilities.h").read_text()
routing = (root / "rrclient/gtk/gtk.audio-routing.c").read_text()
entries = re.findall(
    r'\{"([a-z][a-z0-9-]*)","(rrmodem-[a-z0-9-]+)",\s*RR_MODEM_CAP_RX',
    descriptors,
)
assert len(entries) >= 22, f"Expected >=22 registered modes, got {len(entries)}"
assert len({name for name, _ in entries}) == len(entries), "Duplicate engine IDs"
assert "rr_local_modem_registry_count()" in routing
assert "if(!rr_local_modem_registry_at(i,&item))continue;" in routing
assert "[not installed]" in routing
assert "rr_local_modem_worker_available(selected)" in routing
assert "GTK_RESPONSE_ACCEPT,installed" in routing
for engine in ("wefax", "sstv", "ft8", "time", "pi4", "rsid", "ifkp", "fsq",
               "contestia", "domino", "throb", "thor", "olivia", "psk"):
    assert engine in dict(entries), f"Missing decoder registration: {engine}"
    assert f'{{"{engine}",' in routing, f"Missing Add Modem options: {engine}"
print(f"PASS: {len(entries)} registered decoder modes visible before install")
