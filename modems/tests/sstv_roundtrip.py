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
    env = dict(os.environ, XDG_DATA_HOME=tmp, RR_SSTV_ARCHIVE="1")
    # The worker must receive the same persistent fd 4 provided by
    # rr_dsp_worker_spawn; stdout carries only decoded image notifications.
    result = subprocess.run(
        ["sh", "-c", 'exec 4< "$1"; exec "$2"', "sh", str(stream), worker],
        env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        timeout=180, check=False,
    )
    print(result.stderr, end="", file=sys.stderr)
    assert result.returncode == 0, f"worker exited {result.returncode}"
    # Validate the self-contained stream and compare it to the optional
    # local PPM archive. The viewer must not open that archive.
    events = result.stdout.splitlines()
    begins = [line.split() for line in events if line.startswith("SSTV_BEGIN ")]
    assert begins, "worker produced no SSTV_BEGIN event"
    lines = [line.split() for line in events if line.startswith("SSTV_LINE ")]
    ends = [line.split() for line in events if line.startswith("SSTV_END ")]
    assert ends and len(ends) == len(begins), "incomplete SSTV image sequence"
    assert not any(line.startswith("SSTV_IMAGE ") for line in events)
    levels = [line.split() for line in events if line.startswith("SSTV_LEVEL ")]
    assert levels, "missing live SSTV PCM level telemetry"
    assert all(len(row) == 4 for row in levels), "malformed SSTV_LEVEL packet"
    progress = [line.split() for line in events if line.startswith("SSTV_PROGRESS ")]
    assert progress, "missing SSTV_PROGRESS packets"
    for start in begins:
        picture_id, height = start[1], int(start[3])
        rows = [int(evt[2]) for evt in progress if evt[1] == picture_id]
        assert rows and rows[-1] == height, ("SSTV did not finish image progress", start, rows[-8:], [e for e in events if e.startswith(("SSTV_ERROR ", "SSTV_END ", "SSTV_BEGIN "))])
        assert rows == sorted(set(rows)), "SSTV progress not increasing"
        assert any(0 < row < height for row in rows), "SSTV did not preview before completion"
    assert not any(line.startswith("SSTV_ERROR ") for line in events), (
        "SSTV worker reported a decode failure"
    )
    archive = sorted((Path(tmp) / "rustyrig" / "sstv").glob("*.ppm"))
    assert len(archive) == len(begins), "optional PPM archive mismatch"
    for start, image_file in zip(begins, archive):
        _, picture_id, width, height, vis, mode = start
        width, height = int(width), int(height)
        reconstructed = bytearray(width * height * 3)
        seen = bytearray(width * height)
        for fields in lines:
            _, cid, row, line_width, offset, count, pixels = fields
            if cid != picture_id:
                continue
            row, line_width, offset, count = map(int, (row, line_width, offset, count))
            assert line_width == width and row < height and 0 <= offset < width
            assert 1 <= count <= 32 and offset + count <= width
            assert len(pixels) == count * 6, "bad RGB hex packet"
            chunk = bytes.fromhex(pixels)
            pos = row * width + offset
            assert not any(seen[pos:pos + count]), "duplicate SSTV pixels"
            seen[pos:pos + count] = bytes([1]) * count
            reconstructed[pos * 3:(pos + count) * 3] = chunk
        assert all(seen), "missing SSTV RGB fragments"
        assert any(item == ["SSTV_END", picture_id] for item in ends)
        raw = image_file.read_bytes()
        header = ("P6" + chr(10) + f"{width} {height}" + chr(10) + "255" + chr(10)).encode()
        assert raw.startswith(header), "invalid PPM header"
        assert raw[len(header):] == reconstructed, "RGB event/archive mismatch"
    print(f"PASS: SSTV RGB events reconstruct {len(begins)} picture(s)")
