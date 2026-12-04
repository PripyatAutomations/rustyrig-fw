#!/usr/bin/env python3
"""Independent MFSK16 FEC/Varicode signal synth and native FD4 decode tests.

The transmitter is a TEST DATA generator only; no radio, PTT or fd5 support.
The small on-air alphabet here is independent of the C decoder table.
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

WORKER=os.path.abspath(sys.argv[1])
# IZ8BLY MFSK varicode codewords (include trailing "00"). Known ASCII only.
VARICODE={
    " ":"100", "C":"11010100", "Q":"110110000",
    "T":"10110000", "E":"10111000", "S":"10110100",
    "5":"101100000", "9":"110101100", "D":"11011100",
    "K":"101111100", "1":"11110000", "A":"10111100",
    "B":"100000000", "H":"101011000", "R":"11011000",
}
TEXT="CQ TEST 599"
BAUD=15.625
CENTER=1500.
POLY1,POLY2=0x6d,0x4f

def interleave(bits):
    table=[[[0]*4 for _ in range(4)] for _ in range(10)]
    out=[]
    while len(bits)%4:bits.append(0)
    for offset in range(0,len(bits),4):
        sym=bits[offset:offset+4]
        for stage in range(10):
            for row in range(4):
                table[stage][row]=table[stage][row][1:]+[sym[row]]
            sym=[table[stage][row][3-row] for row in range(4)]
        binary=0
        for bit in sym:binary=(binary<<1)|bit
        out.append(binary^(binary>>1))
    return out

def symbols(text):
    source=[0]*360
    for ch in text:source.extend(int(c) for c in VARICODE[ch])
    source.extend([1]+[0]*360)  # terminate final codeword with a following one
    shift=0
    coded=[]
    for bit in source:
        shift=((shift<<1)|bit)&127
        coded.extend(((shift&POLY1).bit_count()&1,
                      (shift&POLY2).bit_count()&1))
    return interleave(coded)

def waveform(seq,rate,reverse=False,noise=0,offset_hz=0,
             drift_hz_s=0,clock_ppm=0,lead_fraction=0,fade=False,baud=BAUD):
    """Independent continuous-phase radio signal, intentionally imperfect:
    arbitrary burst onset, oscillator ppm, frequency offset and linear drift.
    These are physical waveform errors, not modified decoded bits."""
    rng=random.Random(17)
    lead=round(rate/baud*lead_fraction)
    out=bytearray(b"\0"*(lead*2))
    phase=0.
    clock=float(lead)
    symbol_samples=rate/baud*(1.+clock_ppm*1e-6)
    for symbol in seq:
        tone=(15-symbol) if reverse else symbol
        finish=clock+symbol_samples
        for i in range(round(clock),round(finish)):
            t=i/rate
            hz=CENTER+(tone-7.5)*baud+offset_hz+drift_hz_s*t
            phase+=2*math.pi*hz/rate
            level=14500*(0.75+0.25*math.sin(t*0.41)) if fade else 14500
            x=int(level*math.sin(phase)+rng.gauss(0,noise))
            out+=struct.pack("<h",min(32767,max(-32768,x)))
        clock=finish
    return out

def decode(wave,mode,rate,with_records=False):
    rd,wr=os.pipe()
    def set_fd():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,mode,"1500",str(rate)],
                          stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE,close_fds=False,
                          preexec_fn=set_fd,
                          env={**os.environ,"RR_MFSK_DIAG":"1"})
    os.close(rd)
    try:
        for i in range(0,len(wave),2019):os.write(wr,wave[i:i+2019])
        os.close(wr);wr=-1
        output,err=proc.communicate(timeout=30)
        assert proc.returncode==0,(mode,rate,err.decode())
        if os.environ.get("RR_MFSK_DEBUG"):print(err.decode()[-4200:],file=sys.stderr)
        rows=[json.loads(line) for line in output.splitlines()]
        assert all(row["type"]=="mfsk.decode" for row in rows),rows
        assert all(row["mode"]==mode.rstrip("R") and row["center_hz"]==1500
                   and row["reverse"]==mode.endswith("R") for row in rows),rows
        return rows if with_records else "".join(row["text"] for row in rows)
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:
            proc.kill();proc.wait()

for args in (["bad"],["MFSK16X"],["MFSK16","299"],
             ["MFSK16","5001"],["MFSK16","1500","8000"],
             ["MFSK16","1500","96000"],
             ["MFSK16","1500","48000","extra"],
             ["MFSK16","1500.1"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)

seq=symbols(TEXT)
for rate in (16000,44100,48000):
    for reverse in (False,True):
        mode="MFSK16R" if reverse else "MFSK16"
        audio=waveform(seq,rate,reverse=reverse,noise=200)
        got=decode(audio,mode,rate)
        assert TEXT in got,(rate,mode,repr(got),repr(TEXT))
# MFSK32 and MFSK64 retain sixteen tones and the FEC/Varicode
# framing, with baud (and tone spacing) doubled/quadrupled.
# Exercise independent modulated PCM and the real 64-state decoder.
for size in (32,64):
    for rate,reverse,offset,lead,ppm in (
        (16000,False,0,0.,0),
        (44100,True,0,0.,0),
        (48000,False,+12,0.37,400),
    ):
        mode=f"MFSK{size}"+("R" if reverse else "")
        audio=waveform(seq,rate,reverse=reverse,noise=120,
                       baud=size*0.9765625,offset_hz=offset,
                       lead_fraction=lead,clock_ppm=ppm)
        records=decode(audio,mode,rate,with_records=True)
        recovered="".join(row["text"] for row in records)
        assert TEXT in recovered,(mode,rate,offset,repr(recovered),records)

# Robust acquisition at offset centers, arbitrary onset and receiver clock
# mismatch. The synthesized modulation remains independent of decoder DSP.
# Check full text and actual correction metadata (not tone-only detection).
for rate,reverse,offset,ppm,lead,drift in (
    (16000,False,+28,800,0.37,+0.055),
    (16000,True,-24,-800,0.63,-0.045),
    (44100,False,-30,700,0.40,+0.055),
    (48000,True,+32,-700,0.73,-0.055),
):
    mode="MFSK16R" if reverse else "MFSK16"
    distorted_pcm=waveform(seq,rate,reverse=reverse,noise=240,
                  offset_hz=offset,drift_hz_s=drift,
                  clock_ppm=ppm,lead_fraction=lead,fade=True)
    records=decode(distorted_pcm,mode,rate,with_records=True)
    output="".join(row["text"] for row in records)
    assert TEXT in output,("tracking",rate,mode,offset,ppm,repr(output))
    assert all(row.get("locked") is True for row in records)
    assert all(abs(row.get("afc_hz",0)) <= 60 for row in records)
    assert any(abs(row["afc_hz"]-offset) < 9 for row in records), (
        "AFC",rate,mode,offset,[r.get("afc_hz") for r in records])

# Long-running AFC must track a moving tone, not merely lock a constant
# offset at startup. The tone moves >6 Hz during this independent stream.
for reverse in (False,True):
    drifting=waveform(seq,16000,reverse=reverse,noise=240,
        offset_hz=22 if reverse else -27,drift_hz_s=0.39,
        clock_ppm=1200 if reverse else -1200,lead_fraction=0.41,fade=True)
    rows=decode(drifting,"MFSK16R" if reverse else "MFSK16",
                16000,with_records=True)
    got="".join(r["text"] for r in rows)
    assert TEXT in got,("long AFC/clock",reverse,repr(got))
    assert abs(rows[-1]["afc_hz"]-(22 if reverse else -27))>2.,(
        "AFC should track drifting audio",reverse,rows[-1])

# A receiver can be started before a transmission. The first startup
# buffer is all silence and must not lock or produce fake text.
quiet_prefix=b"\0"*(round(16000*0.9)*2)
after_idle=quiet_prefix+waveform(seq,16000,noise=180,offset_hz=18)
assert TEXT in decode(after_idle,"MFSK16",16000)

# Disconnect/burst gaps must reset the interleaver and reacquire a later
# message rather than retaining the preceding burst's FEC state.
first=waveform(seq,16000,noise=180,offset_hz=-18)
second=waveform(seq,16000,noise=180,offset_hz=26)
between=b"\0"*(round(16000*1.2)*2)
twice=decode(first+between+second,"MFSK16",16000)
assert twice.count(TEXT)==2,("reacquisition",repr(twice))

# Use the exact synthesized 16 kHz WAV installed by rustyrig-testdata.
# This independently authored fixture must yield actual decoded TEXT.
generator_file = rr_testdata.find_generator()
if generator_file is not None:
    generator_file = generator_file
    spec=importlib.util.spec_from_file_location("rr_modem_fixtures",generator_file)
    generator=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    with tempfile.TemporaryDirectory() as folder:
        for mode,baud in ((16,15.625),(32,31.25),(64,62.5)):
            path=pathlib.Path(folder)/f"mfsk{mode}-cq-test-599.wav"
            generator.mfsk16(path,baud=baud)
            with wave.open(str(path),"rb") as wav:
                assert (wav.getframerate(),wav.getnchannels(),wav.getsampwidth())==(16000,1,2)
                audio=wav.readframes(wav.getnframes())
            assert TEXT in decode(audio,f"MFSK{mode}",16000),(mode,"testdata")

assert not decode(b"\0"*32000,"MFSK16",16000)
print("PASS: MFSK16/32/64 FEC/Varicode text, 16/44.1/48k, reverse, AFC/drift and timing")
