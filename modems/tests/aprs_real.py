#!/usr/bin/env python3
"""Check the actual packaged Dire Wolf CLI with RustyRig's RX-only worker.
This does not validate over-the-air decoding or transmit; it verifies flags,
private configuration, device-less PCM input and clean process shutdown."""
import os
import subprocess
import sys

worker=os.path.abspath(sys.argv[1])
for baud,rate in (("1200",None),("9600","48000")):
    reader,writer=os.pipe()
    def fd4():
        if reader!=4:
            os.dup2(reader,4)
    args=[worker,baud]+([rate] if rate else [])
    proc=subprocess.Popen(args,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                          close_fds=False,preexec_fn=fd4)
    os.close(reader)
    try:
        os.write(writer,b"\x00\x00"*1024)
    except BrokenPipeError:
        pass
    finally:
        os.close(writer)
    try:
        out,err=proc.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        proc.kill()
        out,err=proc.communicate()
        raise AssertionError((baud,"timed out",out,err))
    if proc.returncode:
        raise AssertionError((baud,proc.returncode,out[-1000:],err[-1000:]))
print("PASS: actual Dire Wolf CLI accepts 1200 and 9600 RX-only PCM startup")
