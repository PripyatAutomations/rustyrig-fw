#!/usr/bin/env python3
"""Independent THOR IFK+ FEC/Varicode synthetic receive tests.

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
        out.append(binary)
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

def waveform(seq,rate,reverse=False,noise=100,baud=BAUD,spacing=None):
    rng=random.Random(17)
    spacing=baud if spacing is None else spacing
    out=bytearray()
    phase=clock=0.
    previous=0
    for nibble in seq:
        previous=(previous+2+nibble)%18
        tone=17-previous if reverse else previous
        hz=CENTER+(tone-8.5)*spacing
        end=clock+rate/baud
        for i in range(round(clock),round(end)):
            phase+=2*math.pi*hz/rate
            v=int(14500*math.sin(phase)+rng.gauss(0,noise))
            out+=struct.pack("<h",min(32767,max(-32768,v)))
        clock=end
    return out

def decode(wave,mode,rate,with_records=False):
    rd,wr=os.pipe()
    def set_fd():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,mode,"1500",str(rate)],
                          stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE,close_fds=False,
                          preexec_fn=set_fd,
                          env={**os.environ,"RR_THOR_DIAG":"1"})
    os.close(rd)
    try:
        for i in range(0,len(wave),2019):os.write(wr,wave[i:i+2019])
        os.close(wr);wr=-1
        output,err=proc.communicate(timeout=30)
        assert proc.returncode==0,(mode,rate,err.decode())
        if os.environ.get("RR_MFSK_DEBUG"):print(err.decode()[-4200:],file=sys.stderr)
        rows=[json.loads(line) for line in output.splitlines()]
        assert all(row["type"]=="thor.decode" for row in rows),rows
        assert all(row["mode"]==mode.rstrip("R") and row["center_hz"]==1500
                   and row["reverse"]==mode.endswith("R") for row in rows),rows
        return rows if with_records else "".join(row["text"] for row in rows)
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:
            proc.kill();proc.wait()


for args in (["bad"],["THOR32"],["THOR16X"],["THOR16","100"],
             ["THOR16","1500","8000"],["THOR16","1500","48000","extra"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)

seq=symbols(TEXT)
for mode,baud,spacing,rate,reverse in (
    ("THOR16",15.625,15.625,16000,False),
    ("THOR11",11025/1024,11025/1024,44100,True),
    ("THOR8",8000/1024,16000/1024,16000,False),
):
    audio=waveform(seq,rate,reverse=reverse,baud=baud,spacing=spacing)
    name=mode+("R" if reverse else "")
    decoded=decode(audio,name,rate)
    assert TEXT in decoded,(name,repr(decoded))
assert not decode(bytes(32000),"THOR16",16000)
print("PASS: THOR16/11/8 synthetic IFK+ K7 FEC RX, native-rate PCM and reverse")
