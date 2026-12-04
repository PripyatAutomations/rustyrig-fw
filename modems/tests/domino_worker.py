#!/usr/bin/env python3
"""Independent DominoEX IFK+ synthetic waveforms -> native 18-tone RX.

This fixture generator uses only published protocol nibble sequences,
not the C table of the worker. PCM generation is a TEST artifact:
there is no modulator FD5/PTT/device path.
"""
import importlib.util
import pathlib
import tempfile
import wave as wavlib
import json
import math
import os
import random
import struct
import subprocess
import sys

WORKER = os.path.abspath(sys.argv[1])
CODES = {
    " ": (0,),
    "C": (3,12), "Q": (6,15), "T": (2,14), "E": (3,8),
    "S": (2,15), "5": (5,12), "9": (6,14),
    "D": (3,14), "K": (6,10), "1": (4,10),
    "A": (3,9), "B": (4,14), "\n": (2,8,10),
}
MESSAGE = "CQ TEST 599 DE K1ABC\n"

def symbol_stream(text):
    sequence=[0]*25
    for ch in text:
        sequence.extend(CODES[ch])
    sequence.extend([0]*5)
    tone=0
    out=[]
    for value in sequence:
        tone=(tone+2+value)%18
        out.append(tone)
    return out

def wave(symbols, mode, rate, reverse=False,offset=0,noise=120):
    configs={5:(11025/2048,2),11:(11025/1024,1),
             16:(8000/512,1),22:(11025/512,1)}
    baud,scale=configs[mode]
    spacing=baud*scale
    clock=phase=0.
    rng=random.Random(17)
    pcm=bytearray()
    for tone in symbols:
        hz=1500+(((17-tone) if reverse else tone)-8.5)*spacing+offset
        end=clock+rate/baud
        for i in range(round(clock),round(end)):
            phase+=2*math.pi*hz/rate
            v=int(14000*math.sin(phase)+rng.gauss(0,noise))
            pcm+=struct.pack("<h",max(-32768,min(32767,v)))
        clock=end
    return pcm

def decode(data,mode,rate,reverse=False):
    rd,wr=os.pipe()
    def fd4():
        if rd!=4:os.dup2(rd,4)
    name=f"DOMINOEX{mode}"+("R" if reverse else "")
    proc=subprocess.Popen([WORKER,name,"1500",str(rate)],
        stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,close_fds=False,preexec_fn=fd4)
    os.close(rd)
    try:
        for i in range(0,len(data),4093):
            os.write(wr,data[i:i+4093])
        os.close(wr);wr=-1
        out,err=proc.communicate(timeout=40)
        assert proc.returncode==0,(name,rate,err.decode()[-700:])
        rows=[json.loads(row) for row in out.splitlines()]
        assert all(row["type"]=="domino.decode" and
                   row["mode"]==f"DOMINOEX{mode}" and
                   row["locked"] is True and
                   row["reverse"]==reverse for row in rows),rows
        return "".join(row["text"] for row in rows)
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

for args in (["bad"],["DOMINOEX8"],["DOMINOEX32"],
             ["DOMINOEX16","100"],["DOMINOEX16","5001"],
             ["DOMINOEX16","1500","8000"],
             ["DOMINOEX16","1500","48000","extra"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)

symbols=symbol_stream(MESSAGE*3)
for mode,rate,reverse in (
     (16,16000,False),(16,48000,True),
     (11,16000,False),(22,44100,False),(5,16000,True)):
    received=decode(wave(symbols,mode,rate,reverse),mode,rate,reverse)
    assert MESSAGE in received,(mode,rate,reverse,repr(received))
# Decode the exact PCM WAV installed by rustyrig-testdata.
generator_file=pathlib.Path(__file__).resolve().parents[2]/"tools/generate-modem-testdata.py"
spec=importlib.util.spec_from_file_location("rr_domino_audio",generator_file)
generator=importlib.util.module_from_spec(spec)
spec.loader.exec_module(generator)
with tempfile.TemporaryDirectory() as folder:
    fixture=pathlib.Path(folder)/"dominoex16-cq-test.wav"
    generator.dominoex16(fixture)
    with wavlib.open(str(fixture),"rb") as source:
        assert (source.getframerate(),source.getnchannels(),
                source.getsampwidth())==(16000,1,2)
        audio=source.readframes(source.getnframes())
    decoded=decode(audio,16,16000)
    assert MESSAGE in decoded,("testdata",repr(decoded))

assert not decode(bytes(32000),16,16000)
print("PASS: DominoEX 5/11/16/22 IFK+ 18-tone RX varicode, 16/44.1/48k and reverse")
