#!/usr/bin/env python3
"""A synthetic 61-second WWV broadcast with 100-Hz BCD time code.

This exercises the real worker FD4 PCM path, not just the bit parser.
The clock must never be marked eligible for automatic synchronization.
"""
import json
import math
import os
import struct
import subprocess
import sys
import threading

worker = sys.argv[1] if len(sys.argv) > 1 else "./rrmodem-time"
rate = 16000
symbols = [0] * 60
for s in (9, 19, 29, 39, 49, 59):
    symbols[s] = 2

def set_bcd(positions, value):
    for i, s in enumerate(positions):
        symbols[s] = (value >> i) & 1

# 2026, day 338, 21:37 UTC.
set_bcd((4, 5, 6, 7), 6)
set_bcd((51, 52, 53, 54), 2)
set_bcd((10, 11, 12, 13), 7)
set_bcd((15, 16, 17), 3)
set_bcd((20, 21, 22, 23), 1)
set_bcd((25, 26), 2)
set_bcd((30, 31, 32, 33), 8)
set_bcd((35, 36, 37, 38), 3)
set_bcd((40, 41), 3)

def make_second(second, tone):
    # Low level 100-Hz subcarrier is continuous except at the minute mark.
    duration = {0: 0.20, 1: 0.50, 2: 0.80}[symbols[second]]
    buf = bytearray(rate * 2)
    for i in range(rate):
        t = i / rate
        sub = 0 if second == 0 else (
            (0.22 if 0.03 <= t < duration else 0.006)
            * math.sin(2 * math.pi * 100 * t)
        )
        if second == 0:
            tick = 0.65 * math.sin(2 * math.pi * tone * t) if t < 0.8 else 0
        elif second in (29, 59):
            tick = 0
        else:
            tick = 0.75 * math.sin(2 * math.pi * tone * t) if t < 0.005 else 0
        struct.pack_into("<h", buf, i * 2, round((sub + tick) * 32767))
    return bytes(buf)

def run(tone, invalid=False):
    rfd, wfd = os.pipe()
    if wfd == 4:
        replacement = os.dup(wfd)
        os.close(wfd)
        wfd = replacement
    os.dup2(rfd, 4, inheritable=True)
    if rfd != 4:
        os.close(rfd)
    proc = subprocess.Popen([worker, str(rate), str(tone)],
                            pass_fds=(4,), stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    os.close(4)
    writer_errors = []

    def feed():
        try:
            with os.fdopen(wfd, "wb") as pipe:
                for second in range(60):
                    if invalid and second == 19:
                        symbols[second] = 1  # corrupt required P2 marker
                    pipe.write(make_second(second, tone))
                    if invalid and second == 19:
                        symbols[second] = 2
                pipe.write(bytes(rate // 4))
        except Exception as exc:
            writer_errors.append(exc)

    thread = threading.Thread(target=feed, daemon=True)
    thread.start()
    try:
        stdout, stderr = proc.communicate(timeout=45)
        thread.join(timeout=5)
        assert not thread.is_alive(), "PCM writer hung"
        assert not writer_errors, writer_errors
        assert proc.returncode == 0, stderr.decode()
        events = [json.loads(line) for line in stdout.splitlines()]
        decoded = [v for v in events if v["type"] == "time.decode"]
        if invalid:
            rejected = [v for v in events if v["type"] == "time.frame_rejected"]
            assert not decoded and len(rejected) == 1, events
            print(f"PASS: {tone} Hz rejects malformed minute code")
            return
        assert len(decoded) == 1, (
            tone, [v for v in events if v["type"] in ("time.decode", "time.frame_rejected")])
        code = decoded[0]
        assert (code["year"], code["day_of_year"], code["hour"], code["minute"]) == (
            2026, 338, 21, 37), code
        assert not code["clock_eligible"] and not code["verified_utc"]
        print(f"PASS: {tone} Hz WWV/WWVH full minute BCD over FD4")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()

for frequency in (1000, 1200):
    run(frequency)
run(1000, invalid=True)
