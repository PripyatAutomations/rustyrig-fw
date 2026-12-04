#!/usr/bin/env python3
"""Independent audio keying fixtures for THROB and THROBX receive-only worker.
No modem TX endpoint, FD5 or PTT is used. These waveforms are only tests.
"""
import json,math,os,random,struct,subprocess,sys
WORKER=os.path.abspath(sys.argv[1])
NORMAL={
 "C":(1,3),"Q":(2,9),"T":(1,9),"E":(9,9),"S":(3,5),
 "5":(5,7),"9":(6,8),"D":(1,4),"K":(2,3),"1":(3,9),
 "A":(4,5),"B":(1,2)," ":(2,7)
}
EXTENDED={
 "C":(2,7),"Q":(3,8),"T":(6,7),"E":(5,6),"S":(6,8),
 "5":(1,7),"9":(2,3),"D":(2,8),"K":(3,4),"1":(1,2),
 "A":(2,6),"B":(2,5)," ":(1,6)
}
MESSAGE="CQ TEST 599 DE K1ABC"
def keyed_audio(msg,mode,rate,reverse=False):
    is_x=mode.startswith("THROBX")
    baud=int(mode[-1])
    tones=11 if is_x else 9
    spacing=(15.625 if baud==4 else 7.8125) if is_x else (16 if baud==4 else 8)
    codes=EXTENDED if is_x else NORMAL
    samples=bytearray(b"\0"*(2*round(rate*0.23)))
    cursor=round(rate*0.23)
    rng=random.Random(91)
    for ch in msg:
        a,b=codes[ch]
        if reverse:a,b=tones+1-a,tones+1-b
        f1=1500+(a-1-0.5*(tones-1))*spacing
        f2=1500+(b-1-0.5*(tones-1))*spacing
        n=round(rate/baud)
        for i in range(n):
            # Raised cosine amplitude window, independent of decoder.
            envelope=0.3+0.7*math.sin(math.pi*i/n)**2
            time=(cursor+i)/rate
            v=14000*envelope*math.sin(2*math.pi*f1*time)
            if a!=b:v=0.5*v+7000*envelope*math.sin(2*math.pi*f2*time)
            v+=rng.gauss(0,22)
            samples.extend(struct.pack("<h",max(-32768,min(32767,int(v)))))
        cursor+=n
    samples.extend(bytes(2*round(rate*2.6/baud)))
    return samples

def decode(data,mode,rate):
    rd,wr=os.pipe()
    def remap():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,mode,"1500",str(rate)],
        stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
        close_fds=False,preexec_fn=remap)
    os.close(rd)
    try:
        for j in range(0,len(data),4093):os.write(wr,data[j:j+4093])
        os.close(wr);wr=-1
        out,err=proc.communicate(timeout=70)
        assert proc.returncode==0,(mode,rate,err[-1000:])
        rows=[json.loads(line) for line in out.splitlines()]
        assert all(row["type"]=="throb.decode" and row["mode"]==mode.rstrip("R")
                   and row["reverse"]==mode.endswith("R")
                   and row["center_hz"]==1500 for row in rows),rows
        return "".join(row["text"] for row in rows)
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

for bad in (["bad"],["THROB3"],["THROBX5"],["THROB2X"],
            ["THROB2","100"],["THROB2","5001"],
            ["THROBX4","1500","22050"],
            ["THROB2","1500","16000","extra"]):
    p=subprocess.run([WORKER,*bad],capture_output=True,timeout=3)
    assert p.returncode==2,(bad,p.returncode)

for mode,rate,reverse in (
   ("THROB1",16000,False),("THROB2",44100,True),
   ("THROB4",48000,False),("THROBX1",16000,True),
   ("THROBX2",44100,False),("THROBX4",48000,True)
):
    text=decode(keyed_audio(MESSAGE,mode,rate,reverse),
                mode+("R" if reverse else ""),rate)
    assert MESSAGE in text,(mode,rate,reverse,repr(text))
assert not decode(bytes(32000),"THROB2",16000)
print("PASS: THROB1/2/4 and THROBX1/2/4, reverse, dual tone PCM 16/44.1/48k")
