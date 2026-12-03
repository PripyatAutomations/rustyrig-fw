#!/usr/bin/env python3
"""RF-free APRS packet demodulation through actual Dire Wolf and rrmodem-aprs.
gen_packets produces a valid AX.25 test waveform; no soundcard/PTT required."""
import array
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time
import wave

worker=os.path.abspath(sys.argv[1])
generator=os.environ.get("GEN_PACKETS") or shutil.which("gen_packets")
direwolf=shutil.which("direwolf")
missing=([name for name,found in (("gen_packets",generator),
                                  ("direwolf",direwolf)) if not found])
if missing:
    reason=", ".join(missing)
    detail=("APRS waveform test requires Dire Wolf's test utility "
            "'gen_packets' as well as 'direwolf'. Install the direwolf "
            "package or set GEN_PACKETS=/path/to/gen_packets.")
    if os.environ.get("APRS_REQUIRE_WAVE_TOOLS")=="1":
        sys.exit("FAIL: missing " + reason + ". " + detail)
    print("SKIP: missing " + reason + ". " + detail)
    sys.exit(0)
if not os.path.isfile(worker) or not os.access(worker,os.X_OK):
    sys.exit("FAIL: APRS worker not found/executable: " + worker)
message=b"N0CALL>APRS:!4903.50N/07201.75W-RustyRig test\n"
with tempfile.TemporaryDirectory() as temp:
    for baud in ("300","1200","9600"):
        path=pathlib.Path(temp)/(baud+".wav")
        subprocess.run([generator,"-B",baud,"-r","48000",
                        "-o",str(path),"-"],input=message,
                       check=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        with wave.open(str(path),"rb") as wav:
            assert wav.getnchannels()==1 and wav.getsampwidth()==2
            assert wav.getframerate()==48000
            samples=array.array("h")
            samples.frombytes(wav.readframes(wav.getnframes()))
        if sys.byteorder!="little":
            samples.byteswap()
        # The 300/1200 worker's ingress contract is genuinely 16k PCM.
        # This synthetic signal is band-limited below 8k; decimate the
        # original 48k reference by three before the worker's FIR SRC.
        if baud!="9600":
            samples=array.array("h",samples[::3])
        if sys.byteorder!="little":
            samples.byteswap()
        fd,send_fd=os.pipe()
        def bind_fd4():
            if fd!=4:
                os.dup2(fd,4)
        cmd=[worker,baud]+(["48000"] if baud=="9600" else [])
        proc=subprocess.Popen(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                              close_fds=False,preexec_fn=bind_fd4)
        os.close(fd)
        try:
            chunksize=320 if baud!="9600" else 960
            for start in range(0,len(samples),chunksize):
                block=samples[start:start+chunksize].tobytes()
                os.write(send_fd,block)
                time.sleep(.016)
            # Add postamble audio to let the demodulator deliver its result.
            os.write(send_fd,b"\0"*chunksize*2*4)
        except BrokenPipeError:
            pass
        finally:
            os.close(send_fd)
        try:
            out,err=proc.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill();out,err=proc.communicate()
            raise AssertionError((baud,"timeout",out[-500:],err[-500:]))
        if proc.returncode!=0 or b"RustyRig test" not in out:
            raise AssertionError((baud,proc.returncode,out[-1500:],err[-1500:]))
        print("PASS:",baud,"baud actual Dire Wolf decoded APRS packet")
