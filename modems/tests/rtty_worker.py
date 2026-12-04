#!/usr/bin/env python3
"""Hardware-free ITA2 RTTY AFSK roundtrip: FD4 -> RX worker -> JSON events.
Generates fresh phase-continuous waveforms without fldigi or licensed assets.
"""
import testdata as rr_testdata
import importlib.util
import json
import math
import pathlib
import tempfile
import wave
import os
import random
import struct
import subprocess
import sys

WORKER = os.path.abspath(sys.argv[1])
TEXT = "CQ CQ TEST 599 DE K1ABC"
LTRS = {v: i for i, v in enumerate(
    ["", "E", "", "A", " ", "S", "I", "U", "", "D", "R", "J", "N",
     "F", "C", "K", "T", "Z", "L", "W", "H", "Y", "P", "Q", "O",
     "B", "G", "", "M", "X", "V", ""]) if v}
FIGS = {v: i for i, v in enumerate(
    ["", "3", "", "-", " ", "'", "8", "7", "", "$", "4", "", ",",
     "!", ":", "(", "5", '"', ")", "2", "#", "6", "0", "1", "9",
     "?", "&", "", ".", "/", ";", ""]) if v}

def encode(text):
    mode = "L"
    result = [31]
    for char in text.upper():
        if char in LTRS and (mode == "L" or char not in FIGS):
            target = "L"
        elif char in FIGS:
            target = "F"
        elif char in LTRS:
            target = "L"
        else:
            raise ValueError(char)
        if target != mode:
            result.append(31 if target == "L" else 27)
            mode = target
        result.append((LTRS if mode == "L" else FIGS)[char])
    return result

def synth(message, rate, baud, shift, mark=2125, reverse=False,
          noise=0, offset=0):
    # One SPACE start bit, five LSB-first data bits, 1.5 MARK stop bits.
    bits = [(1, 25.0)]
    for value in encode(message):
        bits.append((0, 1.0))
        bits.extend(((value >> j) & 1, 1.0) for j in range(5))
        bits.append((1, 1.5))
    bits.append((1, 45.0))
    period = rate / baud
    clock = phase = 0.0
    rng = random.Random(42)
    output = bytearray()
    for bit, width in bits:
        end = clock + period * width
        tone = (mark if bit else mark + shift) if not reverse else (
            mark + shift if bit else mark)
        for _ in range(round(clock), round(end)):
            phase += 2 * math.pi * (tone + offset) / rate
            sample = int(12000 * math.sin(phase) + rng.gauss(0, noise))
            output += struct.pack("<h", max(-32768, min(32767, sample)))
        clock = end
    return output

def decode(pcm, mode, rate, mark=2125):
    read_fd, write_fd = os.pipe()
    def bind_fd4():
        if read_fd != 4:
            os.dup2(read_fd, 4)
    proc = subprocess.Popen([WORKER, mode, str(mark), str(rate)],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, close_fds=False,
                            preexec_fn=bind_fd4)
    os.close(read_fd)
    try:
        # Variable sized chunks including odd byte splits verify PCM carry.
        pos, size = 0, 1733
        while pos < len(pcm):
            os.write(write_fd, pcm[pos:pos + size])
            pos += size
            size = 2045 if size == 1733 else 1733
        os.close(write_fd)
        write_fd = -1
        stdout, stderr = proc.communicate(timeout=20)
        assert proc.returncode == 0, (mode, rate, stderr)
        records = [json.loads(line) for line in stdout.splitlines()]
        assert records, (mode, rate, "no decoded records")
        assert all(r["type"] == "rtty.decode" for r in records), records
        assert all(r["reverse"] == ("R" in mode) for r in records)
        return "".join(r["text"] for r in records)
    finally:
        if write_fd >= 0:
            os.close(write_fd)
        if proc.poll() is None:
            proc.kill()
            proc.wait()

for args in (
    ["evil"], ["45;echo"], ["45", "bad"], ["45", "0"], ["45", "9000"],
    ["45", "2125", "8000"], ["45", "2125", "96000"], ["45-123"],
    ["45", "2125", "48000", "EXTRA"], ["75XYZ"],
    ["45AA"], ["45AR"], ["50-425RR"],
):
    result = subprocess.run([WORKER, *args], capture_output=True, timeout=3)
    assert result.returncode == 2, (args, result.returncode)

# Three real PCM rates, four baud rates, both sideband polarities, and
# 170/425/850 Hz shifts. Injection of noise and mild tuning offset exercises
# the detector beyond an identical transmit/receive floating point loop.
modes = [
    ("45", 45.45454545454545, 170),
    ("50", 50., 170), ("75", 75., 170), ("100", 100., 170),
    ("45R", 45.45454545454545, 170),
    ("45-425", 45.45454545454545, 425),
    ("75-850R", 75., 850),
]
for rate in (16000, 44100, 48000):
    for mode, baud, shift in modes:
        pcm = synth(TEXT, rate, baud, shift, reverse=mode.endswith("R"),
                    noise=450, offset=4)
        actual = decode(pcm, mode, rate)
        assert actual == TEXT, (rate, mode, repr(actual), repr(TEXT))
# An optional A suffix performs initial coherent carrier acquisition.
# The manual decoder is not expected to survive these deliberately large
# frequency errors; it must not misrepresent arbitrary 16k data as HQ PCM.
for rate in (16000, 44100, 48000):
    for mode, baud, shift in (
        ("45A", 45.45454545454545, 170),
        ("45RA", 45.45454545454545, 170),
        ("50-425A", 50., 425),
        ("75-850RA", 75., 850),
    ):
        for offset in (-55, -30, 30, 55):
            pcm = synth(TEXT, rate, baud, shift, reverse="R" in mode,
                        noise=400, offset=offset)
            actual = decode(pcm, mode, rate)
            assert actual == TEXT, (rate, mode, offset, repr(actual))

# Changing to figures and back must preserve all punctuation correctly.
extra = "TEST 123 ? 599 DE K1ABC"
assert decode(synth(extra, 16000, 45.45454545454545, 170),
              "45", 16000) == extra
# Silent capture is not an ITA2 station.
rd, wr = os.pipe()
def bind_fd4():
    if rd != 4:
        os.dup2(rd, 4)
proc = subprocess.Popen([WORKER], stdin=subprocess.DEVNULL,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        preexec_fn=bind_fd4, close_fds=False)
os.close(rd)
os.write(wr, b"\0" * 32000)
os.close(wr)
out, err = proc.communicate(timeout=5)
assert proc.returncode == 0 and not out, (out, err)
# The installed rustyrig-testdata recording is a separately generated
# waveform; test the exact bytes the Recording Playback browser will load.
generator_file = rr_testdata.find_generator()
if generator_file is not None:
    generator = generator_file
    spec = importlib.util.spec_from_file_location("rrmodem_fixture", generator)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    with tempfile.TemporaryDirectory() as tmp:
        fixture = pathlib.Path(tmp) / "rtty-45-baudot-cq.wav"
        mod.rtty(fixture)
        with wave.open(str(fixture), "rb") as file:
            assert (file.getframerate(), file.getnchannels(), file.getsampwidth()) == (16000, 1, 2)
            audio = file.readframes(file.getnframes())
        assert decode(audio, "45", 16000) == "CQ CQ DE RUSTYRIG TEST 599 K1ABC"
        detuned = pathlib.Path(tmp) / "rtty-45-baudot-cq-detuned+55hz.wav"
        mod.rtty(detuned, offset_hz=55)
        with wave.open(str(detuned), "rb") as wav:
            pcm = wav.readframes(wav.getnframes())
        assert decode(pcm, "45A", 16000) == "CQ CQ DE RUSTYRIG TEST 599 K1ABC"

print("PASS: RTTY ITA2 45.45/50/75/100 baud, shifts, reverse, 16/44.1/48k, 55 Hz auto-acquisition, noisy WAV and RX-only")
