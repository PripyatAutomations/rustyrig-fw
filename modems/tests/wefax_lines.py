#!/usr/bin/env python3
"""Offline 16-kHz PCM -> complete progressive raster-event regression."""
import math
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

worker = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./rrmodem-wefax")
with tempfile.TemporaryDirectory(prefix="rr-wefax-") as home:
    pcm = Path(home) / "known.fm16"
    phase = 0.0
    with pcm.open("wb") as f:
        for frequency in (1500, 2300, 1900, 1500):
            for _ in range(8000):
                phase += 2 * math.pi * frequency / 16000
                f.write(struct.pack("<h", round(24000 * math.cos(phase))))
    result = subprocess.run(
        ["sh", "-c", 'exec "$1" 576 120 4< "$2"', "sh", worker, str(pcm)],
        env=dict(os.environ, XDG_DATA_HOME=home),
        text=True, capture_output=True, timeout=15
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    events = result.stdout.splitlines()
    start = [v.split() for v in events if v.startswith("WEFAX_BEGIN ")]
    fragments = [v.split() for v in events if v.startswith("WEFAX_LINE ")]
    end = [v.split() for v in events if v.startswith("WEFAX_END ")]
    assert len(start) == len(end) == 1, events
    _, chart, width, height, ioc, lpm = start[0]
    assert (int(width), int(height), int(ioc), int(lpm)) == (
        round(math.pi * 576), 1200, 576, 120
    )
    assert end[0][1] == chart
    width = int(width)
    image = [bytearray(width) for _ in range(4)]
    coverage = [bytearray(width) for _ in range(4)]
    for event in fragments:
        assert len(" ".join(event).encode()) + 1 <= 256, "SEQPACKET truncation risk"
        assert len(event) == 7 and event[1] == chart, event
        _, _, row, full_width, offset, length, hex_data = event
        row, offset, length = int(row), int(offset), int(length)
        assert 0 <= row < 4 and int(full_width) == width
        assert 0 < length <= 96 and offset+length <= width
        decoded = bytes.fromhex(hex_data)
        assert len(decoded) == length
        image[row][offset:offset+length] = decoded
        coverage[row][offset:offset+length] = bytes([1])*length
    assert len(fragments) >= 4
    assert all(all(mask) for mask in coverage), "Missing scanline data"
    means = [sum(row)/width for row in image]
    assert means[0]+70 < means[1], means
    # No XDG image file is needed for transport (client or server).
    assert not list(Path(home).rglob("*.pgm"))
    # Opt-in archiving must not leave speculative, mostly-white pages
    # behind when only a few lines have been demodulated.
    archived = subprocess.run(
        ["sh", "-c", 'exec "$1" 576 120 4< "$2"', "sh", worker, str(pcm)],
        env=dict(os.environ, XDG_DATA_HOME=home, RR_WEFAX_ARCHIVE="1"),
        text=True, capture_output=True, timeout=15
    )
    assert archived.returncode == 0, (archived.stdout, archived.stderr)
    assert not list(Path(home).rglob("*.pgm")), "Unverified WEFAX raster persisted"
    assert "unverified" in archived.stdout
    print("PASS: WEFAX bounded raster events; no archive without sufficient image evidence")
