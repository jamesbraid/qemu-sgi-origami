#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Replay a Cobalt rendering engine trace against the engine model.

A trace is what `-global sgi-cobalt-engine.trace=FILE` writes. This runs the
replay example of rust/cobalt-engine-pending with cargo:

    scripts/sgi-cobalt-replay.py TARGET_DIR TRACE [--ppm OUT.ppm --size WxH --bytes 1|2|4]

TARGET_DIR is cargo's target directory and is reused. Exit status is 1 when
the replay stopped somewhere the trace did not, 2 for a bad trace or
arguments.
"""

import subprocess
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1]
CRATE = SOURCE / 'rust/cobalt-engine-pending'


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sys.exit(subprocess.run(
        ['cargo', 'run', '--release', '--locked', '--quiet',
         '--manifest-path', CRATE / 'Cargo.toml',
         '--target-dir', sys.argv[1], '--example', 'replay', '--',
         *sys.argv[2:]], check=False).returncode)


if __name__ == '__main__':
    main()
