#!/usr/bin/env python3
"""Synthetic WWV/WWVH 5-ms second ticks through the public FD4 worker ABI."""
import json
import math
import os
import struct
import subprocess
import sys

worker = sys.argv[1] if len(sys.argv) > 1 else "./rrmodem-time"
rate = 16000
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
    try:
        def run():
            return subprocess.Popen([worker, "16000", str(frequency)],
                                    pass_fds=(rfd,), stdin=subprocess.DEVNULL,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    preexec_fn=lambda: os.dup2(rfd, 4))
        # FD4 is always the worker's PCM input. preexec needs FD4 to survive
        # exec; mapping the parent read-end onto FD4 avoids descriptor guessing.
        os.dup2(rfd, 4, inheritable=True)
        proc = subprocess.Popen([worker, "16000", str(frequency)],
                                pass_fds=(4,), stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        os.close(rfd)
        with os.fdopen(wfd, "wb") as stream:
            stream.write(samples)
        stdout, stderr = proc.communicate(timeout=10)
        assert proc.returncode == 0, stderr.decode()
        markers = [json.loads(line) for line in stdout.splitlines()]
        assert len(markers) >= 2, (frequency, markers)
        assert all(m["type"] == "time.marker" and not m["clock_eligible"]
                   and not m["verified_utc"] for m in markers)
        assert all(3 <= m["width_ms"] <= 30 for m in markers)
        print(f"PASS: {frequency} Hz WWV/WWVH candidate markers ({len(markers)})")
    finally:
        if os.path.exists("/proc/self/fd/4"):
            os.close(4)
