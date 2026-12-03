#!/usr/bin/env python3
"""Smoke-check APRS worker FD4 -> Dire Wolf stdin and line decode output.
No radio hardware or installed Dire Wolf required: a fake TNC validates
the child argv and records the actual PCM byte stream."""
import os
import pathlib
import subprocess
import sys
import tempfile
import time

worker = os.path.abspath(sys.argv[1])
assert subprocess.run([worker, "9600"], capture_output=True).returncode == 2
assert subprocess.run([worker, "bogus"], capture_output=True).returncode == 2

with tempfile.TemporaryDirectory() as tmp:
    path = pathlib.Path(tmp)
    fake = path / "direwolf"
    fake.write_text(
        "#!/usr/bin/env python3\n"
        "import os,sys,time\n"
        "assert sys.argv[1:] == ['-t','0','-n','1','-r','48000',"
        "'-b','16','-B',os.environ['EXPECT_BAUD'],'-']\n"
        "data=os.read(0,65536)\n"
        "open(os.environ['PCM_FILE'],'wb').write(data)\n"
        "print('TEST>APRS: synthetic decoded packet',flush=True)\n"
        "time.sleep(.2)\n"
    )
    fake.chmod(0o755)
    for baud in ("300", "1200"):
        read_fd, write_fd = os.pipe()
        def bind_fd4():
            if read_fd != 4:
                os.dup2(read_fd, 4)
        env = dict(os.environ, EXPECT_BAUD=baud,
                   PCM_FILE=str(path / ("audio-" + baud)),
                   PATH=str(path) + os.pathsep + os.environ.get("PATH", ""))
        proc = subprocess.Popen([worker, baud], env=env,
                                pass_fds=(read_fd,), preexec_fn=bind_fd4,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        os.close(read_fd)
        try:
            # 320 samples of constant mono PCM at 16kHz.
            os.write(write_fd, b"\x00\x20" * 320)
            time.sleep(.15)
            os.close(write_fd)
            write_fd = -1
            stdout, stderr = proc.communicate(timeout=4)
            if b"synthetic decoded packet" not in stdout:
                raise AssertionError((baud, stdout, stderr))
            data = (path / ("audio-" + baud)).read_bytes()
            if len(data) < 320 * 3 * 2:
                raise AssertionError((baud, len(data)))
        finally:
            if write_fd >= 0:
                os.close(write_fd)
            if proc.poll() is None:
                proc.kill()
                proc.wait()
print("PASS: APRS 300/1200 bridge forwards 16k PCM at 48k and decoded text")
