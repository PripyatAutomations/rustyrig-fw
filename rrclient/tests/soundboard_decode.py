#!/usr/bin/env python3
"""Soundboard warm-cache decode smoke test: no server/radio/PTT required.

The cache worker and streaming fallback use the same GStreamer WAV-pipe
pipeline, preserving native mono/stereo at 16 kHz S16LE.
"""
import math
import shutil
import struct
import subprocess
import tempfile
import wave
from pathlib import Path

assert shutil.which("gst-launch-1.0"), "install gstreamer1.0-tools"


def wav_pipe_data(out: bytes):
    assert out[:4] == b"RIFF" and out[8:12] == b"WAVE"
    offset, fmt = 12, None
    while offset + 8 <= len(out):
        kind, size = struct.unpack_from("<4sI", out, offset)
        offset += 8
        if kind == b"data":
            assert fmt, "data appeared before fmt"
            return fmt, out[offset:]
        assert size < 65536, f"invalid WAV metadata chunk size {size}"
        body = out[offset:offset + size]
        assert len(body) == size
        if kind == b"fmt ":
            codec, channels, rate = struct.unpack_from("<HHI", body)
            bits = struct.unpack_from("<H", body, 14)[0]
            assert codec == 1 and channels in (1, 2)
            assert rate == 16000 and bits == 16
            fmt = channels
        offset += size + (size & 1)
    raise AssertionError("missing WAV data chunk")


with tempfile.TemporaryDirectory(prefix="rr-soundboard-") as td:
    for source_channels in (1, 2):
        path = Path(td) / f"sample {source_channels}ch with spaces.wav"
        frames = 3200
        samples = []
        for i in range(frames):
            left = round(6000 * math.sin(2 * math.pi * 440 * i / 16000))
            samples.append(left)
            if source_channels == 2:
                samples.append(round(4000 * math.sin(2 * math.pi * 660 * i / 16000)))
        with wave.open(str(path), "wb") as wav:
            wav.setnchannels(source_channels)
            wav.setsampwidth(2)
            wav.setframerate(16000)
            wav.writeframes(struct.pack("<" + "h" * len(samples), *samples))
        result = subprocess.run(
            ["gst-launch-1.0", "-q", "filesrc", f"location={path}", "!",
             "decodebin", "!", "audioconvert", "!", "audioresample", "!",
             "audio/x-raw,format=S16LE,channels=(int)[1,2],rate=16000",
             "!", "wavenc", "!", "fdsink", "fd=1"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20, check=False,
        )
        assert result.returncode == 0, result.stderr.decode(errors="replace")
        channels, pcm = wav_pipe_data(result.stdout)
        assert channels == source_channels, (source_channels, channels)
        assert len(pcm) == frames * channels * 2, (len(pcm), frames, channels)
        decoded = struct.unpack("<" + "h" * (frames * channels), pcm)
        assert max(abs(x) for x in decoded) > 3000, "decoder returned silent PCM"
    print("PASS: mono/stereo WAV files predecoded to reusable 16 kHz S16LE PCM")
