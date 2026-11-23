#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Replay a Cobalt rendering engine trace against the engine model.

A trace is what `-global sgi-cobalt-engine.trace=FILE` writes. This builds
the engine crate and rust/hw/i386/sgi/replay-tool.rs with rustc, which the
QEMU build image carries, and runs the tool:

    scripts/sgi-cobalt-replay.py BUILD_DIR TRACE [--ppm OUT.ppm --size WxH --bytes 1|2|4]

BUILD_DIR receives the two compiled files and is reused while they are
newer than the sources. Exit status is 1 when the replay stopped somewhere
the trace did not, 2 for a bad trace or arguments.
"""

import subprocess
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1]
CRATE = SOURCE / 'rust/hw/i386/sgi'


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    lib, tool = out / 'libsgi_cobalt_engine.rlib', out / 'sgi-cobalt-replay'
    sources = list(CRATE.glob('src/*.rs')) + [CRATE / 'replay-tool.rs']
    newest = max(p.stat().st_mtime for p in sources)
    if not (lib.exists() and tool.exists() and
            min(lib.stat().st_mtime, tool.stat().st_mtime) > newest):
        subprocess.run(['rustc', '--edition', '2021', '-O', '--crate-type',
                        'rlib', '--crate-name', 'sgi_cobalt_engine',
                        CRATE / 'src/lib.rs', '-o', lib], check=True)
        subprocess.run(['rustc', '--edition', '2021', '-O',
                        CRATE / 'replay-tool.rs', '--extern',
                        f'sgi_cobalt_engine={lib}', '-o', tool], check=True)
    return tool


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    tool = build(Path(sys.argv[1]))
    sys.exit(subprocess.run([tool, *sys.argv[2:]], check=False).returncode)


if __name__ == '__main__':
    main()
