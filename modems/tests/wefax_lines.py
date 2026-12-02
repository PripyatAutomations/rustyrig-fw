#!/usr/bin/env python3
"""WEFAX 16 kHz PCM -> incremental PGM regression, no radio needed."""
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

worker = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./rrmodem-wefax")
with tempfile.TemporaryDirectory(prefix="rr-wefax-") as home:
    pcm = Path(home) / "known.fm16"
    phase = 0.0
    with pcm.open("wb") as f:
        # Four 0.5-second WEFAX lines: dark, light, mid, dark.
        for frequency in (1500, 2300, 1900, 1500):
            for _ in range(8000):
                phase += 2 * math.pi * frequency / 16000
                f.write(struct.pack("<h", round(24000 * math.cos(phase))))
    env = dict(os.environ)
    env["XDG_DATA_HOME"] = home
    # Worker FD4 is the same native S16LE PCM port as FT8/PSK/SSTV.
    result = subprocess.run(
        ["sh", "-c", 'exec "$1" 576 120 4< "$2"', "sh", worker, str(pcm)],
        env=env, text=True, capture_output=True, timeout=15
    )
    assert result.returncode == 0, (result.stdout, result.stderr)
    lines = [s[11:] for s in result.stdout.splitlines()
             if s.startswith("WEFAX_LINE ")]
    finals = [s[12:] for s in result.stdout.splitlines()
              if s.startswith("WEFAX_IMAGE ")]
    assert len(lines) == 4, result.stdout
    assert len(finals) == 1, result.stdout
    filename = Path(finals[0])
    assert filename.is_file()
    width = round(math.pi * 576)
    with filename.open("rb") as f:
        assert f.readline() == b"P5\n"
        assert f.readline() == f"{width} 1200\n".encode()
        assert f.readline() == b"255\n"
        data = f.read()
    assert len(data) == width * 1200
    means = [sum(data[i*width:(i+1)*width])/width for i in range(4)]
    assert means[0] + 70 < means[1], means
    for i, value in enumerate(lines):
        path, row, row_width = value.rsplit(" ", 2)
        assert path == str(filename)
        assert int(row) == i
        assert int(row_width) == width
    print("PASS: WEFAX 16 kHz PCM worker emits four incremental lines and one image")
