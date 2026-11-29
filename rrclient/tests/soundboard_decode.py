#!/usr/bin/env python3
"""Standalone soundboard decode smoke test: no server/radio/PTT required."""
import math
import shutil
import struct
import subprocess
import tempfile
import wave
from pathlib import Path

assert shutil.which("gst-launch-1.0"), "install gstreamer1.0-tools"
with tempfile.TemporaryDirectory(prefix="rr-soundboard-") as td:
    path = Path(td) / "sample with spaces.wav"
    samples = [round(6000 * math.sin(2 * math.pi * 440 * i / 16000))
               for i in range(3200)]
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(16000)
        wav.writeframes(struct.pack("<" + "h" * len(samples), *samples))
    result = subprocess.run(
        ["gst-launch-1.0", "-q", "filesrc", f"location={path}", "!",
         "decodebin", "!", "audioconvert", "!", "audioresample", "!",
         "audio/x-raw,format=S16LE,channels=1,rate=16000", "!",
         "fdsink", "fd=1"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20,
        check=False,
    )
    assert result.returncode == 0, result.stderr.decode(errors="replace")
    assert len(result.stdout) >= 3200 * 2, (
        f"decoded only {len(result.stdout)} bytes; expected 6400"
    )
    decoded = struct.unpack("<" + "h" * 3200, result.stdout[:6400])
    assert max(abs(x) for x in decoded) > 3000, "decoder returned silent PCM"
    print("PASS: WAV decoded to soundboard 16 kHz mono S16LE stdout")

