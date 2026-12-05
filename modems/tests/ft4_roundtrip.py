#!/usr/bin/env python3
"""Offline FT4 pack/encode/waveform/decode interoperability smoke test.

Uses the pinned MIT-licensed ft8_lib, not a rig, PTT or TX output.
"""
import pathlib
import subprocess
import sys
import tempfile


def main() -> int:
    upstream = pathlib.Path(sys.argv[1]).resolve()
    generator = upstream / "gen_ft8"
    decoder = upstream / "decode_ft8"
    message = "CQ K1ABC FN42"
    with tempfile.TemporaryDirectory(prefix="rr-ft4-") as temporary:
        wav = pathlib.Path(temporary) / "ft4.wav"
        subprocess.run(
            [str(generator), message, str(wav), "1000", "-ft4"],
            check=True, capture_output=True, text=True, timeout=30,
        )
        decoded = subprocess.run(
            [str(decoder), "-ft4", str(wav)],
            check=True, capture_output=True, text=True, timeout=45,
        )
        if message not in decoded.stdout:
            print(decoded.stdout, file=sys.stderr)
            print(decoded.stderr, file=sys.stderr)
            raise AssertionError("FT4 offline round trip lost the message")
    print("PASS: FT4 payload -> tones -> WAV -> decoder (RX only)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
