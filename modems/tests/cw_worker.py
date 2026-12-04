#!/usr/bin/env python3
"""Independent Morse keying PCM fixtures for native CW FD4 decoder.
Test code synthesizes RX input only; no transmitter, FD5, or PTT.
"""
import json, math, os, random, struct, subprocess, sys
WORKER=os.path.abspath(sys.argv[1])
CODES={"C":"-.-.","Q":"--.-","T":"-","E":".","S":"...","5":".....",
       "9":"----.","D":"-..","K":"-.-","1":".----","A":".-","B":"-..."}
TEXT="CQ TEST 599 DE K1ABC"

def waveform(text,wpm,rate,center=700,noise=20):
    dot=1.2/wpm
    spans=[(False,0.3)]
    for n,ch in enumerate(text):
        if ch==" ":
            continue
        code=CODES[ch]
        for j,sym in enumerate(code):
            spans.append((True,dot*(3 if sym=="-" else 1)))
            if j+1<len(code):spans.append((False,dot))
        if n+1<len(text):
            spans.append((False,dot*(7 if text[n+1]==" " else 3)))
        elif n+1==len(text):
            spans.append((False,dot*9))
    spans.append((False,0.3))
    out=bytearray(); rng=random.Random(48)
    sample_cursor=0.;phase=0.
    for key,seconds in spans:
        stop=sample_cursor+seconds*rate
        n=round(stop)-round(sample_cursor)
        ramp=max(1,int(rate*0.005))
        for i in range(n):
            amp=min(1.,i/ramp,(n-1-i)/ramp) if key else 0.
            phase+=2*math.pi*center/rate
            v=int(amp*14000*math.sin(phase)+rng.gauss(0,noise))
            out.extend(struct.pack("<h",max(-32768,min(32767,v))))
        sample_cursor=stop
    return out

def decode(data,wpm,rate,center=700):
    rd,wr=os.pipe()
    def setfd():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,str(wpm),str(center),str(rate)],
        stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
        close_fds=False,preexec_fn=setfd)
    os.close(rd)
    try:
        for i in range(0,len(data),4021):os.write(wr,data[i:i+4021])
        os.close(wr);wr=-1
        out,err=proc.communicate(timeout=30)
        assert proc.returncode==0,(proc.returncode,err)
        records=[json.loads(line) for line in out.splitlines()]
        assert all(row["type"]=="cw.decode" and row["mode"]=="CW" and
                   row["wpm"]==wpm and row["center_hz"]==center
                   for row in records),records
        return "".join(row["text"] for row in records)
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

for args in (["0"],["4"],["61"],["20","299"],["20","5001"],
             ["20","700","22050"],["20","700","48000","extra"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)
for wpm,rate in ((15,16000),(20,44100),(30,48000)):
    audio=waveform(TEXT,wpm,rate,noise=30)
    got=decode(audio,wpm,rate)
    assert TEXT in got,(wpm,rate,repr(got))
assert not decode(bytes(64000),20,16000)
print("PASS: CW 15/20/30 WPM Morse text at native 16/44.1/48k PCM; invalid args and silence")
