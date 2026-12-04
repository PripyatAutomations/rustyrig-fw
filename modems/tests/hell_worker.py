#!/usr/bin/env python3
"""Self-contained synthetic Feld-Hell RX test: no external fonts or codecs."""
import testdata as rr_testdata
import importlib.util
import math
import os
import pathlib
import tempfile
import wave
import random
import struct
import subprocess
import sys

WORKER=os.path.abspath(sys.argv[1])
FONT={
    "C":("01110","10001","10000","10000","10000","10001","01110"),
    "Q":("01110","10001","10001","10001","10101","10010","01101"),
    "T":("11111","00100","00100","00100","00100","00100","00100"),
    "E":("11111","10000","10000","11110","10000","10000","11111"),
    "S":("01111","10000","10000","01110","00001","00001","11110"),
    " ":("00000",)*7,
}
def payload(text):
    bits=[0]*35
    for char in text:
        rows=FONT[char]
        for x in range(7):
            for y in range(6,-1,-1):  # Feld-Hell bottom-to-top
                bits.append(int(rows[y][x-1]) if 1<=x<=5 else 0)
    bits += [0]*280
    return bits

def waveform(bits,rate,center,noise):
    rng=random.Random(71)
    duration=rate/122.5
    phase=0.;clock=0.
    out=bytearray()
    for bit in bits:
        next_clock=clock+duration
        for _ in range(round(clock),round(next_clock)):
            phase+=2*math.pi*center/rate
            signal=12500*math.sin(phase) if bit else 0
            v=round(signal+rng.gauss(0,noise))
            out.extend(struct.pack("<h",max(-32768,min(32767,v))))
        clock=next_clock
    return out

def run(data,args):
    rd,wr=os.pipe()
    def bind_fd4():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,*args],stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                          close_fds=False,preexec_fn=bind_fd4)
    os.close(rd)
    try:
        for i in range(0,len(data),2037):
            os.write(wr,data[i:i+2037])
        os.close(wr);wr=-1
        stdout,stderr=proc.communicate(timeout=25)
        assert proc.returncode==0,(args,stderr)
        return stdout.decode().splitlines()
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

for args in (["0"],["299"],["5001"],["evil"],["980","8000"],
             ["980","96000"],["980","16000","extra"],["980.0"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)
assert not run(b"\x00"*32000,[]),"Silence must not produce image pages"

bits=payload("CQ TEST")
for rate in (16000,44100,48000):
    for noise in (0,350):
        result=run(waveform(bits,rate,980,noise),["980",str(rate)])
        heads=[r.split() for r in result if r.startswith("HELL_BEGIN ")]
        cols=[r.split() for r in result if r.startswith("HELL_COLUMN ")]
        ends=[r.split() for r in result if r.startswith("HELL_END ")]
        assert len(heads)==len(ends)==1,(rate,noise,result[:5],result[-5:])
        assert heads[0][2:]==["700","14","980"],heads[0]
        assert len(cols)>45,(rate,noise,len(cols))
        symbols=[]
        for i,c in enumerate(cols):
            assert len(c)==4 and int(c[2])==i,(rate,noise,c)
            assert len(c[3])==28,c
            grayscale=bytes.fromhex(c[3])
            assert all(grayscale[y]==grayscale[y+1] for y in range(0,14,2))
            # The transmitted dot order is bottom-to-top. Raster events
            # display top-to-bottom, so reverse row order before scoring.
            symbols.extend(1 if grayscale[y]==0 else 0 for y in range(12,-1,-2))
        # The unframed analog raster begins at the first visible mark,
        # not a fixed byte boundary. Compare after searching phase/offset.
        expected=bits
        active=[i for i,b in enumerate(expected) if b]
        assert active
        assert sum(symbols)>20, (rate,noise,"missing keyed glyph pixels")
        best=0.
        for shift in range(active[0]-15,active[0]+45):
            if shift<0:continue
            n=min(len(symbols),len(expected)-shift,350)
            if n<80:continue
            score=sum(symbols[i]==expected[shift+i] for i in range(n))/n
            best=max(best,score)
        assert best>0.77,(rate,noise,best,len(cols))
# Also feed the exact freely generated rustyrig-testdata WAV used by the
# Recording Playback browser; this catches accidental fixture-format drift.
generator_file = rr_testdata.find_generator()
if generator_file is not None:
    script = generator_file
    spec=importlib.util.spec_from_file_location("rr_feld_fixture",script)
    generator=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    with tempfile.TemporaryDirectory() as folder:
        path=pathlib.Path(folder) / "feldhell-cq-test.wav"
        generator.feldhell(path)
        with wave.open(str(path),"rb") as wav:
            assert (wav.getframerate(),wav.getnchannels(),wav.getsampwidth())==(16000,1,2)
            samples=wav.readframes(wav.getnframes())
        events=run(samples,["980","16000"])
        assert sum(line.startswith("HELL_BEGIN ") for line in events)==1
        assert sum(line.startswith("HELL_END ") for line in events)==1
        assert sum(line.startswith("HELL_COLUMN ") for line in events)>45

print("PASS: Feld Hell 122.5 baud / 17.5 columns/s, 16/44.1/48k PCM, bitmap events, noise, silence, invalid args")
