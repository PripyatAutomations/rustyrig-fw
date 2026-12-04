#!/usr/bin/env python3
"""Mock multimon-ng: validates FD4 PCM->22,050-Hz conversion and event framing.
No radio, multimon package, or third-party test fixtures required.
"""
import json
import math
import os
import pathlib
import subprocess
import sys
import tempfile

worker = os.path.abspath(sys.argv[1])
for args in ([], ["bogus"], ["FSK9600"], ["DTMF", "EAS"]):
    assert subprocess.run([worker, *args], capture_output=True).returncode == 2, args
with tempfile.TemporaryDirectory() as tmp:
    root = pathlib.Path(tmp)
    mock = root / "multimon-ng"
    mock.write_text(
        "#!/usr/bin/env python3\n"
        "import os,sys\n"
        "args=sys.argv[1:]\n"
        "assert args[:3]==['-q','-t','raw'],args\n"
        "assert args[-1]=='-' and args[3:-1:2]==['-a']*len(args[4:-1:2]),args\n"
        "assert args[4:-1:2]==os.environ['EXPECT_DEMODS'].split(','),args\n"
        "pcm=sys.stdin.buffer.read()\n"
        "open(os.environ['PCM_FILE'],'wb').write(pcm)\n"
        "print('DTMF: 123#',flush=True)\n"
        "print('POCSAG1200: Address: 456 Message: TEST',flush=True)\n"
    )
    mock.chmod(0o755)
    for mode, demods in (("DTMF", "DTMF"),
                         ("POCSAG", "POCSAG512,POCSAG1200,POCSAG2400")):
        rd, wr = os.pipe()
        target = root / ("pcm-" + mode)
        env = dict(os.environ, PATH=str(root) + os.pathsep + os.environ.get("PATH", ""),
                   EXPECT_DEMODS=demods, PCM_FILE=str(target))
        def bind_fd4():
            if rd != 4:
                os.dup2(rd, 4)
        proc = subprocess.Popen([worker, mode], close_fds=False,
                                preexec_fn=bind_fd4, env=env,
                                stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        os.close(rd)
        try:
            # One second of a 1 kHz test tone, 16 kHz S16LE.
            src = bytearray()
            for i in range(16000):
                v = round(14000 * math.sin(2 * math.pi * i / 16))
                src += int(v).to_bytes(2, 'little', signed=True)
            for i in range(0, len(src), 2048):
                os.write(wr, src[i:i+2048])
            os.close(wr)
            wr = -1
            stdout, stderr = proc.communicate(timeout=10)
            assert proc.returncode == 0, stderr
            messages = [json.loads(line) for line in stdout.splitlines()]
            assert [m['mode'] for m in messages] == ['DTMF', 'POCSAG1200'], messages
            assert all(m['type']=='multimon.decode' for m in messages)
            samples = target.read_bytes()
            assert abs(len(samples)//2 - 22050) < 30, len(samples)
            assert any(samples), "Signal disappeared during resampling"
        finally:
            if wr>=0:os.close(wr)
            if proc.poll() is None:proc.kill();proc.wait()
print("PASS: multimon RX-only worker modes, 16k->22050 FIR, JSON events")
