#!/usr/bin/env python3
"""End-to-end real multimon-ng DTMF test from the generated recording fixture.
This test needs the distro multimon-ng executable; it never uses RF or TX.
"""
import testdata as rr_testdata
import importlib.util
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import wave

worker = os.path.abspath(sys.argv[1])
generator = rr_testdata.find_generator()
if generator is None:
    sys.exit(0)
spec = importlib.util.spec_from_file_location("modem_testdata", generator)
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)

with tempfile.TemporaryDirectory() as tmp:
    for rate in (16000, 44100, 48000):
        mod.RATE = rate
        wav = pathlib.Path(tmp) / ("dtmf-" + str(rate) + ".wav")
        mod.dtmf(wav)
        with wave.open(str(wav), "rb") as w:
            assert (w.getnchannels(), w.getsampwidth(), w.getframerate()) == (1, 2, rate)
            audio = w.readframes(w.getnframes())
        read_fd, write_fd = os.pipe()
        def bind_fd4():
            if read_fd != 4:
                os.dup2(read_fd, 4)
        proc = subprocess.Popen([worker, "DTMF", str(rate)], stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                preexec_fn=bind_fd4, close_fds=False)
        os.close(read_fd)
        try:
            for i in range(0, len(audio), 2048):
                os.write(write_fd, audio[i:i + 2048])
            os.close(write_fd)
            write_fd = -1
            output, errors = proc.communicate(timeout=20)
            assert proc.returncode == 0, (rate, errors.decode(errors="replace"))
            events = [json.loads(line) for line in output.splitlines()]
            decoded = " ".join(e["text"] for e in events if e.get("mode") == "DTMF")
            assert "1" in decoded and "2" in decoded and "3" in decoded, (
                rate, decoded, errors.decode(errors="replace"))
        finally:
            if write_fd >= 0:
                os.close(write_fd)
            if proc.poll() is None:
                proc.kill()
                proc.wait()
print("PASS: real multimon-ng decoded DTMF from 16/44.1/48k FD4 sources")
