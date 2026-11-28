#!/usr/bin/env python3
"""Offline end-to-end smoke test for the opt-in sstv-ref C worker."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import wave

if len(sys.argv) != 3:
    sys.exit("usage: sstv_roundtrip.py <worker> <wav>")
worker = str(Path(sys.argv[1]).resolve())
wav = Path(sys.argv[2]).resolve()

with wave.open(str(wav), "rb") as source:
    assert source.getnchannels() == 1, "expected mono test audio"
    assert source.getsampwidth() == 2, "expected 16-bit PCM test audio"
    assert source.getframerate() == 16000, "expected 16 kHz test audio"
    pcm = source.readframes(source.getnframes())

with tempfile.TemporaryDirectory(prefix="rustyrig-sstv-test-") as tmp:
    stream = Path(tmp) / "rx.pcm"
    stream.write_bytes(pcm)
    env = dict(os.environ, XDG_DATA_HOME=tmp)
    # The worker must receive the same persistent fd 4 provided by
    # rr_dsp_worker_spawn; stdout carries only decoded image notifications.
    result = subprocess.run(
        ["sh", "-c", 'exec 4< "$1"; exec "$2"', "sh", str(stream), worker],
        env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=180, check=False,
    )
    print(result.stderr, end="", file=sys.stderr)
    assert result.returncode == 0, f"worker exited {result.returncode}"
    images = [line[11:] for line in result.stdout.splitlines()
              if line.startswith("SSTV_IMAGE ")]
    assert images, "worker produced no decoded images"
    for image in images:
        path = Path(image)
        assert path.is_file(), f"missing image: {image}"
        assert path.read_bytes().startswith(b"P6\n"), "expected binary RGB PPM"
    print(f"PASS: SSTV worker produced {len(images)} decoded picture(s)")
