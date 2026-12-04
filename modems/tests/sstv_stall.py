#!/usr/bin/env python3
"""SSTV must abort a stalled PCM stream without closing FD4.

Feed a valid VIS/picture prefix, pause delivery for >8 seconds, and
feed a second complete image over the very same child stdin/FD4 stream.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import wave

if len(sys.argv) != 3:
    sys.exit("usage: sstv_stall.py <worker> <16k_mono_test.wav>")
worker = str(Path(sys.argv[1]).resolve())
with wave.open(sys.argv[2], "rb") as audio:
    assert audio.getnchannels() == 1
    assert audio.getsampwidth() == 2
    assert audio.getframerate() == 16000
    complete = audio.readframes(audio.getnframes())

prefix = complete[:8 * 16000 * 2]
assert len(prefix) == 8 * 16000 * 2
with tempfile.TemporaryFile(mode="w+b") as output:
    proc = subprocess.Popen(
        ["sh", "-c", 'exec 4<&0; exec "$1"', "sh", worker],
        stdin=subprocess.PIPE, stdout=output, stderr=subprocess.PIPE,
        env=dict(os.environ, RR_SSTV_ARCHIVE="0"))
    try:
        proc.stdin.write(prefix)
        proc.stdin.flush()
        # Allow the worker to observe an 8-second no-PCM interval without
        # closing the pipe; the caller can still send subsequent audio.
        time.sleep(9.5)
        proc.stdin.write(complete)
        proc.stdin.close()
        stderr = proc.stderr.read().decode(errors="replace")
        proc.wait(timeout=180)
        assert proc.returncode == 0, stderr
        output.seek(0)
        events = output.read().decode(errors="replace").splitlines()
        starts = [line.split() for line in events if line.startswith("SSTV_BEGIN ")]
        ends = [line.split() for line in events if line.startswith("SSTV_END ")]
        errors = [line for line in events if line.startswith("SSTV_ERROR ")]
        progress = [line.split() for line in events if line.startswith("SSTV_PROGRESS ")]
        assert len(starts) == 2 and len(ends) == 2, (starts, ends, errors, stderr)
        assert any("No PCM" in line for line in errors), errors
        final_id = starts[-1][1]
        height = int(starts[-1][3])
        rows = [int(row[2]) for row in progress if row[1] == final_id]
        assert rows and rows[-1] == height, (rows[-5:], errors)
        assert not any(e.split()[1] == final_id for e in errors), errors
        print("PASS: SSTV no-PCM stall aborts and recovers on the same FD4 stream")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
