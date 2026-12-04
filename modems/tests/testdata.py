"""Locate optional RustyRig modem test data without bundling it in the core.

The generator is provided only by rustyrig-testdata. Unit tests remain
self-contained; optional integration fixtures are run when available.
"""
import os
import pathlib
import sys

def find_generator():
    core = pathlib.Path(__file__).resolve().parents[2]
    optional = os.environ.get("RUSTYRIG_TESTDATA_GENERATOR")
    candidates = [
        pathlib.Path(optional) if optional else None,
        core.parent / "rustyrig-testdata" / "tools" / "generate-modem-testdata.py",
        core / "rustyrig-testdata" / "tools" / "generate-modem-testdata.py",
        pathlib.Path("/usr/share/rustyrig/testdata/tools/generate-modem-testdata.py"),
    ]
    for candidate in candidates:
        if candidate is not None and candidate.is_file():
            return candidate
    print("SKIP: optional rustyrig-testdata recording integration "
          "(install rustyrig-testdata or set RUSTYRIG_TESTDATA_GENERATOR)",
          file=sys.stderr)
    return None
