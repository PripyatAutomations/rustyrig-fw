#!/usr/bin/env python3
"""Hardware-free Contestia RX smoke against Jalocha's native 6-bit mode.

The test-only waveform generator uses the upstream modulator explicitly,
NOT an invented tone sequence. It never opens TX/PTT/FD5.
"""
import json
import os
import subprocess
import sys
import struct
import math

WORKER=os.path.abspath(sys.argv[1])
GENERATOR=os.path.abspath(sys.argv[2])

for args in (["3","250"],["8","333"],["8","250","extra"],
             ["abc","250"],["8","5001"]):
    p=subprocess.run([WORKER,*args],capture_output=True,timeout=3)
    assert p.returncode==2,(args,p.returncode)

for tones,bandwidth in ((8,250),(16,500),(32,1000)):
    generated=subprocess.run([GENERATOR,str(tones),str(bandwidth)],
        capture_output=True,timeout=40,check=True)
    sample=generated.stdout
    direct_log=generated.stderr.decode(errors="replace")
    assert len(sample)>32000,(tones,bandwidth,len(sample))
    waveform_samples=struct.unpack_from("<"+str(min(len(sample)//2,100000))+"h",sample)
    peak=max(abs(v) for v in waveform_samples)
    rms=math.sqrt(sum(v*v for v in waveform_samples)/len(waveform_samples))
    assert peak>500 and rms>100,(tones,bandwidth,peak,rms)
    rd,wr=os.pipe()
    def fd4():
        if rd!=4:os.dup2(rd,4)
    proc=subprocess.Popen([WORKER,str(tones),str(bandwidth)],
        stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,preexec_fn=fd4,close_fds=False,
        env={**os.environ,"RR_CONTESTIA_DIAG":"1"})
    os.close(rd)
    try:
        for i in range(0,len(sample),4096):os.write(wr,sample[i:i+4096])
        os.close(wr);wr=-1
        stdout,stderr=proc.communicate(timeout=40)
        assert proc.returncode==0,(tones,bandwidth,stderr.decode()[-600:])
        rows=[json.loads(row) for row in stdout.splitlines()]
        assert all(r["type"]=="contestia.decode" and
                   r["tones"]==tones and r["bandwidth_hz"]==bandwidth
                   for r in rows),rows
        msg=" ".join(row["text"] for row in rows)
        assert "CQ" in msg and "TEST" in msg,(
            tones,bandwidth,len(sample),peak,round(rms,1),repr(msg[:400]),direct_log[-300:],stderr.decode()[-900:])
        assert all(abs(row["frequency_offset_hz"])<bandwidth for row in rows),rows
    finally:
        if wr>=0:os.close(wr)
        if proc.poll() is None:proc.kill();proc.wait()

print("PASS: native Contestia Walsh/FHT 6-bit text, 8/250 16/500 32/1000, RX-only FD4")
