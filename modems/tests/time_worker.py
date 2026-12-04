#!/usr/bin/env python3
"""Synthetic WWV/WWVH 5-ms second ticks through the public FD4 worker ABI."""
import json
import math
import os
import struct
import subprocess
import sys

worker = sys.argv[1] if len(sys.argv) > 1 else "./rrmodem-time"
for rate in (16000, 44100, 48000):
 for frequency in (1000, 1200):
    samples = bytearray()
    # Three short second markers, plus a long continuous tone that must
    # not be misclassified as a 5-ms tick.
    for i in range(rate * 4):
        t = i / rate
        phase = t % 1
        pulse = phase < 0.005 if t < 3 else phase < 0.8
        amp = 0.80 * math.sin(2 * math.pi * frequency * t) if pulse else 0
        samples.extend(struct.pack("<h", int(amp * 32767)))
    rfd, wfd = os.pipe()
    # Set up FD4 in the parent before spawning: subprocess closes non-passed
    # descriptors around preexec_fn, making a child-only dup2 unreliable.
    if wfd == 4:
        other = os.dup(wfd)
        os.close(wfd)
        wfd = other
    os.dup2(rfd, 4, inheritable=True)
    if rfd != 4:
        os.close(rfd)
    try:
        proc = subprocess.Popen([worker, str(rate), str(frequency)],
                                pass_fds=(4,), stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        os.close(4)
        with os.fdopen(wfd, "wb") as stream:
            stream.write(samples)
        stdout, stderr = proc.communicate(timeout=10)
        assert proc.returncode == 0, stderr.decode()
        events = [json.loads(line) for line in stdout.splitlines()]
        ticks = [m for m in events if m["type"] == "time.marker"]
        minutes = [m for m in events if m["type"] == "time.minute_marker"]
        assert len(ticks) >= 2, (frequency, events)
        assert len(minutes) == 1, (frequency, events)
        assert all(not m["clock_eligible"] and not m["verified_utc"] for m in events)
        assert all(3 <= m["width_ms"] <= 30 for m in ticks)
        assert 720 <= minutes[0]["width_ms"] <= 880
        assert any(m["consecutive_seconds"] >= 1 for m in ticks[1:])
        print(f"PASS: {rate} Hz PCM / {frequency} Hz ticks, consistency and minute marker")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
