#!/usr/bin/env python3
"""Independent MFSK16 FEC/Varicode signal synth and native FD4 decode tests.

The transmitter is a TEST DATA generator only; no radio, PTT or fd5 support.
The small on-air alphabet here is independent of the C decoder table.
"""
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

def waveform(seq,rate,reverse=False,noise=0):
    rng=random.Random(17)
    out=bytearray()
    phase=clock=0.
    for symbol in seq:
        tone=(15-symbol) if reverse else symbol
        hz=CENTER+(tone-7.5)*BAUD
        finish=clock+rate/BAUD
        for _ in range(round(clock),round(finish)):
            phase+=2*math.pi*hz/rate
            x=int(14500*math.sin(phase)+rng.gauss(0,noise))
            out+=struct.pack("<h",min(32767,max(-32768,x)))
        clock=finish
    return out

def decode(wave,mode,rate):
    rd,wr=os.pipe()
    def set_fd():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,mode,"1500",str(rate)],
                          stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE,close_fds=False,
                          preexec_fn=set_fd)
    os.close(rd)
    try:
        for i in range(0,len(wave),2019):os.write(wr,wave[i:i+2019])
        os.close(wr);wr=-1
        output,err=proc.communicate(timeout=30)
        assert proc.returncode==0,(mode,rate,err.decode())
        rows=[json.loads(line) for line in output.splitlines()]
        assert all(row["type"]=="mfsk.decode" for row in rows),rows
        assert all(row["mode"]=="MFSK16" and row["center_hz"]==1500
                   and row["reverse"]==mode.endswith("R") for row in rows),rows
        return "".join(row["text"] for row in rows)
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
# Use the exact synthesized 16 kHz WAV installed by rustyrig-testdata.
# This independently authored fixture must yield actual decoded TEXT.
generator_file=pathlib.Path(__file__).resolve().parents[2] / "tools/generate-modem-testdata.py"
spec=importlib.util.spec_from_file_location("rr_modem_fixtures",generator_file)
generator=importlib.util.module_from_spec(spec)
spec.loader.exec_module(generator)
with tempfile.TemporaryDirectory() as folder:
    path=pathlib.Path(folder)/"mfsk16-cq-test-599.wav"
    generator.mfsk16(path)
    with wave.open(str(path),"rb") as wav:
        assert (wav.getframerate(),wav.getnchannels(),wav.getsampwidth())==(16000,1,2)
        audio=wav.readframes(wav.getnframes())
    assert TEXT in decode(audio,"MFSK16",16000)

assert not decode(b"\0"*32000,"MFSK16",16000)
print("PASS: real MFSK16 Varicode/FEC/10-depth interleave/Gray, 16/44.1/48k, reverse, silence")
