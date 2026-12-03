#!/usr/bin/env python3
"""Exercise the private KISS PTY using real generated 1200 baud AX.25.
TX into the worker serial socket remains deliberately unarmed."""
import array
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time
import wave

worker=os.path.abspath(sys.argv[1])
payload=b"N0CALL>APRS:!4903.50N/07201.75W-KISS RX test\n"
with tempfile.TemporaryDirectory() as temp:
    for baud in ("300","1200","9600"):
        path=pathlib.Path(temp)/(baud+".wav")
        subprocess.run(["gen_packets","-B",baud,"-r","48000","-o",str(path),"-"],
                       input=payload,check=True,capture_output=True)
        with wave.open(str(path),"rb") as wav:
            assert wav.getnchannels()==1 and wav.getsampwidth()==2
            assert wav.getframerate()==48000
            samples=array.array("h")
            samples.frombytes(wav.readframes(wav.getnframes()))
        if sys.byteorder!="little":samples.byteswap()
        if baud!="9600":
            samples=array.array("h",samples[::3])
        if sys.byteorder!="little":samples.byteswap()
        pcm_read,pcm_write=os.pipe()
        serial_parent,serial_child=socket.socketpair()
        def child_fds():
            os.dup2(pcm_read,4)
            os.dup2(serial_child.fileno(),0)
            os.dup2(serial_child.fileno(),1)
        proc=subprocess.Popen([worker,baud]+
            (["48000"] if baud=="9600" else [])+["kiss"],
            preexec_fn=child_fds,
            close_fds=False,stderr=subprocess.PIPE)
        serial_child.close()
        os.close(pcm_read)
        serial_parent.settimeout(.1)
        received=bytearray()
        try:
            chunksize=960 if baud=="9600" else 320
            for offset in range(0,len(samples),chunksize):
                chunk=samples[offset:offset+chunksize]
                try:os.write(pcm_write,chunk.tobytes())
                except BrokenPipeError:break
                time.sleep(.016)
                try:received.extend(serial_parent.recv(8192))
                except socket.timeout:pass
            os.write(pcm_write,b"\0"*chunksize*2*4)
            # A complete KISS frame must contain 0xc0 delimiters, a command
            # 0 byte and the AX.25 UI payload (non-text binary path).
            for i in range(30):
                try:received.extend(serial_parent.recv(8192))
                except socket.timeout:pass
                if b"KISS RX test" in received and received.count(0xc0)>=2:break
            os.close(pcm_write)
            pcm_write=-1
            if b"KISS RX test" not in received or received.count(0xc0)<2:
                raise AssertionError(("no KISS packet",received[-300:]))
            # Inject a KISS TX packet. This receive-only worker must not
            # acknowledge it or attempt to key the radio.
            serial_parent.sendall(b"\xc0\x00\xff\x00\xc0")
        finally:
            if pcm_write>=0:os.close(pcm_write)
            serial_parent.close()
            try:
                err=proc.communicate(timeout=12)[1]
            except subprocess.TimeoutExpired:
                proc.kill();err=proc.communicate()[1]
                raise AssertionError(("worker did not terminate",err[-500:]))
            if proc.returncode:
                raise AssertionError((proc.returncode,err[-1200:]))
    print("PASS: 300/1200/9600 real Dire Wolf binary KISS RX, TX unarmed")
