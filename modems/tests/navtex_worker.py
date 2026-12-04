#!/usr/bin/env python3
"""Independent CCIR-476/SITOR-B FEC time-diversity waveform -> NAVTEX JSON.

These test-only character tables are independently specified; the worker's
CCIR header is NOT imported into the test generator. Transmit paths/FD5/PTT
are never opened. Known CCIR-476 letter/figure codepoints are pinned.
"""
import testdata as rr_testdata
import importlib.util
import pathlib
import tempfile
import wave
import json
import math
import os
import random
import struct
import subprocess
import sys

WORKER=os.path.abspath(sys.argv[1])
LTRS={
 "J":0x17,"F":0x1b,"C":0x1d,"K":0x1e,
 "W":0x27,"Y":0x2b,"P":0x2d,"Q":0x2e,
 "G":0x35,"M":0x39,"X":0x3a,"V":0x3c,
 "A":0x47,"S":0x4b,"I":0x4d,"U":0x4e,
 "D":0x53,"R":0x55,"E":0x56,"N":0x59,
 "Z":0x63,"L":0x65,"H":0x69,"\n":0x6c,
 "O":0x71,"B":0x72,"T":0x74,"\r":0x78,
 " ":0x5c
}
FIGS={"0":0x2d,"1":0x2e,"2":0x27,"3":0x56,"4":0x55,
      "5":0x74,"6":0x2b,"7":0x4e,"8":0x4d,"9":0x71}
ALPHA,REP,FIGS_SHIFT,LTRS_SHIFT=0x0f,0x66,0x36,0x5a
TEXT="ZCZC AB01\nTEST NAVTEX MESSAGE\nNNNN"
assert all(code.bit_count()==4 for code in
           list(LTRS.values())+list(FIGS.values())+
           [ALPHA,REP,FIGS_SHIFT,LTRS_SHIFT])

def encode(text):
    codes=[LTRS_SHIFT]
    figures=False
    for ch in text:
        if ch in LTRS and (ch not in FIGS or not figures):
            if figures:codes.append(LTRS_SHIFT);figures=False
            codes.append(LTRS[ch])
        elif ch in FIGS:
            if not figures:codes.append(FIGS_SHIFT);figures=True
            codes.append(FIGS[ch])
        else:
            raise ValueError(ch)
    return codes

def transmission(text,broken_dx=None):
    codes=encode(text)
    output=[ALPHA,REP]*8
    for i in range(len(codes)+2):
        dx=codes[i] if i<len(codes) else ALPHA
        if broken_dx==i:dx^=1 # invalid 3- or 5-of-7 word
        output.append(dx)
        output.append(codes[i-2] if i>=2 else REP)
    return output

def waveform(codes,rate,reverse=False,noise=200):
    rng=random.Random(426)
    pcm=bytearray()
    phase=0.
    clock=0.
    for code in codes:
        for bit in range(7):
            mark=bool(code&(1<<bit))
            hz=(1785 if mark else 1615) if reverse else (1615 if mark else 1785)
            end=clock+rate/100
            for _ in range(round(clock),round(end)):
                phase+=2*math.pi*hz/rate
                value=14000*math.sin(phase)+rng.gauss(0,noise)
                pcm.extend(struct.pack("<h",max(-32768,min(32767,round(value)))))
            clock=end
    return bytes(pcm)

def run(wave,rate,reverse=False,amtor=False):
    rd,wr=os.pipe()
    def source():
        if rd!=4:os.dup2(rd,4)
    mode=("AMTOR-BR" if reverse else "AMTOR-B") if amtor else (
          "SITOR-BR" if reverse else "SITOR-B")
    proc=subprocess.Popen([WORKER,mode,
                           "1615",str(rate)],stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE,stderr=subprocess.PIPE,env={**os.environ,"RR_NAVTEX_DIAG":"1"},
                          preexec_fn=source,close_fds=False)
    os.close(rd)
    try:
        for i in range(0,len(wave),2019):os.write(wr,wave[i:i+2019])
        os.close(wr);wr=-1
        result,err=proc.communicate(timeout=25)
        assert proc.returncode==0,(rate,reverse,err.decode())
        global diagnostics
        diagnostics=err.decode(errors="replace")
        return [json.loads(row) for row in result.splitlines()]
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

for args in (["broken"],["SITOR-B","abc"],["SITOR-B","5001"],
             ["SITOR-B","1615","8000"],["SITOR-B","1615","192000"],
             ["SITOR-B","1615","48000","extra"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)

for rate,reverse in ((16000,False),(16000,True),
                     (44100,False),(48000,False)):
    rows=run(waveform(transmission(TEXT),rate,reverse),rate,reverse)
    combined="".join(row["text"] for row in rows)
    assert "ZCZC AB01" in combined and "TEST NAVTEX MESSAGE" in combined, (
        rate,reverse,repr(combined),rows,diagnostics[-4000:])
    assert "NNNN" in combined and rows[-1]["complete"] is True,rows
    assert all(row["station"]=="A" and row["subject"]=="B" and
               row["serial"]==1 and row["type"]=="navtex.decode"
               for row in rows),rows

# AMTOR-B shares SITOR-B FEC and phasing but is general text,
# not NAVTEX: it needs no ZCZC header or station/subject metadata.
for rate,reverse in ((16000,False),(44100,False),(48000,True)):
    clean=transmission("CQ TEST 599\n")
    rows=run(waveform(clean,rate,reverse),rate,reverse,amtor=True)
    output="".join(row["text"] for row in rows)
    assert "CQ TEST 599" in output,(rate,reverse,repr(output))
    assert all(row["type"]=="amtor.decode" and
               row["mode"]=="AMTOR-B" for row in rows),rows
broken_amtor=run(
    waveform(transmission("CQ TEST 599\n",broken_dx=8),16000),
    16000,amtor=True)
assert "CQ TEST 599" in "".join(r["text"] for r in broken_amtor),broken_amtor
assert any(r["repaired"]>0 for r in broken_amtor),broken_amtor

# Corrupt the *direct* copy of a printable character. The transmitted
# diversity repeat 5 code slots later must repair it.
damaged=run(waveform(transmission(TEXT,broken_dx=17),16000),16000)
combined="".join(row["text"] for row in damaged)
assert "TEST NAVTEX MESSAGE" in combined,(repr(combined),damaged)
assert any(row["repaired"]>=1 for row in damaged),damaged
# Decode the exact standalone recording staged by rustyrig-testdata.
generator_file = rr_testdata.find_generator()
if generator_file is not None:
    generator_path = generator_file
    spec=importlib.util.spec_from_file_location("rr_test_recordings",generator_path)
    generator=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    with tempfile.TemporaryDirectory() as temp:
        wavpath=pathlib.Path(temp)/"navtex-sitor-b-ab01.wav"
        generator.navtex(wavpath)
        with wave.open(str(wavpath),"rb") as wav:
            assert (wav.getframerate(),wav.getnchannels(),wav.getsampwidth())==(16000,1,2)
            pcm=wav.readframes(wav.getnframes())
        output="".join(r["text"] for r in run(pcm,16000))
        assert "ZCZC AB01" in output and "TEST NAVTEX MESSAGE" in output,(repr(output))
        amtorpath=pathlib.Path(temp)/"amtor-b-cq-test-599.wav"
        generator.navtex(amtorpath,message="CQ TEST 599\n")
        with wave.open(str(amtorpath),"rb") as wav:
            assert (wav.getframerate(),wav.getnchannels(),wav.getsampwidth())==(16000,1,2)
            pcm=wav.readframes(wav.getnframes())
        output="".join(r["text"] for r in run(pcm,16000,amtor=True))
        assert "CQ TEST 599" in output,("amtor-testdata",repr(output))

assert not run(b"\0"*32000,16000)
print("PASS: NAVTEX + raw AMTOR-B CCIR476/SITOR-B diversity, 16/44.1/48k, reverse, FEC repair")
