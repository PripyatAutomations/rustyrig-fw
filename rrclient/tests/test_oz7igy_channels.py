#!/usr/bin/env python3
"""Validate OZ7IGY factory memories independently of GTK/receiver hardware."""
import json
from pathlib import Path

channels=json.loads(Path("config/radio.channels.json").read_text())["groups"]
expected=[
    (28271000, "10m"), (40071000, "8m"), (50471000, "6m"),
    (70071000, "4m"), (144471000, "2m"), (432471000, "70cm"),
    (1296930000, "23cm"), (2400930000, "13cm"),
    (3400930000, "9cm"), (5760930000, "6cm"),
    (10368930000, "3cm"), (24048930000, "1.2cm")
]
group=channels["OZ7IGY"]
assert len(group)==len(expected)
for slot,(rf,band) in enumerate(expected):
    item=group[str(slot)]
    assert item["freq"]==rf-800 and item["tx_power"]==0
    assert item["mode"]=="USB" and item["bandwidth"]=="2400"
    assert f"OZ7IGY {band}" in item["name"]
    assert f"{rf/1e6:.3f}" in item["name"]
    assert f"Nominal RF {rf/1e6:.3f} MHz" in item["notes"]
    assert "JO55WM54" in item["notes"] and "RX only" in item["notes"]
    assert len(item["name"].encode())<128
    assert len(item["notes"].encode())<256
assert "BEACON" in channels and "CALLING" in channels
assert channels["BEACON"]["0"]["freq"]==2500000
print("PASS: 12 OZ7IGY official receive-only channels, -800 Hz USB dial, 64-bit microwave frequencies and field limits")
