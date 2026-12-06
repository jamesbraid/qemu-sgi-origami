#!/usr/bin/env -S uv run --script
# SPDX-License-Identifier: BSD-3-Clause
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Cut renderer register writes out of a QEMU trace of memory_region_ops_write
into the stream sgi-crime-ram-test replays with -m perf.

usage: sgi-crime-stream.py gl|x TRACE[.gz] FIRST COUNT OUT
       sgi-crime-stream.py --selftest

gl: PrBoom GL; a frame ends at the buffer swap, and frames FIRST to
FIRST+COUNT-1 are kept. Writes before FIRST come first, without their
STARTs, so the state the frames draw with is set.
x: software Quake through the X server; each START is a frame, and the
first FIRST of them are skipped.
Texture and linear-buffer page entries are renumbered onto a small arena.
"""
import gzip
import re
import sys

WRITE = re.compile(r"addr 0x([0-9a-f]+) value 0x([0-9a-f]+) size (\d+) "
                   r"name '([^']*)'")
RENDERER, RENDERER_END = 0x15000000, 0x15003000
TEXTURE_TLB, TEXTURE_TLB_END = 0x15001600, 0x150016e0
LINEAR_TLB, LINEAR_TLB_END = 0x15001700, 0x15001800
SWAP = 0x1604802c
START = 0x15002800
# Arena layout: bytes of RAM the replay sets up with the directives below.
COLOR, DEPTH, TEXTURE, TILED, LINEAR = 0x100000, 0x500000, 0x900000, \
    0x1000000, 0x2000000
LINEAR_PAGES = 4096


def convert(mode, trace, first, count, out):
    opener = gzip.open if trace.endswith(".gz") else open
    pages, linear = {}, {}
    frame = 0
    body = []

    def renumber(table, page, base, limit=None):
        n = table.setdefault(page, base + len(table))
        return n if limit is None else base + (n - base) % limit

    with opener(trace, "rt", errors="replace") as f:
        for line in f:
            m = WRITE.search(line)
            if not m:
                continue
            addr, value, size, name = int(m[1], 16), int(m[2], 16), \
                int(m[3]), m[4]
            if mode == "gl" and name == "sgi-o2-gbe" and addr == SWAP:
                if first <= frame < first + count:
                    body += ["frame", f"memset {DEPTH:#x} {64 << 16:#x} 255"]
                frame += 1
                if frame == first:
                    body.append("begin")
                if frame >= first + count:
                    break
                continue
            if name != "sgi-crime.registers" or \
                    not RENDERER <= addr < RENDERER_END:
                continue
            if TEXTURE_TLB <= addr < TEXTURE_TLB_END:
                assert size == 8
                entries = []
                for shift in (48, 32, 16, 0):
                    e = (value >> shift) & 0xffff
                    if e & 0x8000:
                        e = 0x8000 | renumber(pages, e & 0x7fff,
                                              TEXTURE >> 16)
                    entries.append(e)
                value = sum(e << s for e, s in zip(entries, (48, 32, 16, 0)))
            if LINEAR_TLB <= addr < LINEAR_TLB_END:
                assert size == 8
                words = []
                for shift in (32, 0):
                    e = (value >> shift) & 0xffffffff
                    if e & 0x80000000:
                        e = 0x80000000 | renumber(
                            linear, e & 0xfffff, LINEAR >> 12, LINEAR_PAGES)
                    words.append(e)
                value = words[0] << 32 | words[1]
            is_start = START <= addr < START + 0x800
            if mode == "gl" and frame < first and is_start:
                addr -= 0x800
            if mode == "x" and is_start:
                if frame < first:
                    addr -= 0x800
                    body.append(f"{size} {addr - RENDERER:#x} {value:#x}")
                    frame += 1
                    if frame == first:
                        body.append("begin")
                    continue
                else:
                    body.append(f"{size} {addr - RENDERER:#x} {value:#x}")
                    body.append("frame")
                    frame += 1
                    if frame == first + count:
                        break
                    continue
            body.append(f"{size} {addr - RENDERER:#x} {value:#x}")
    setup = []
    if mode == "gl":
        # The window origin, which the trace window began after.
        setup = ["4 0x2058 0xf020f020",
                 f"map 0 {COLOR >> 16:#x} 64", f"map 2 {DEPTH >> 16:#x} 64",
                 f"fill {TEXTURE:#x} {len(pages) << 16:#x}"]
        digest = [f"digest {COLOR:#x} {64 << 16:#x}",
                  f"digest {DEPTH:#x} {64 << 16:#x}"]
    else:
        setup = [f"map 0 {TILED >> 16:#x} 256",
                 f"fill {LINEAR:#x} {LINEAR_PAGES << 12:#x}"]
        digest = [f"digest {TILED:#x} {256 << 16:#x}"]
    with open(out, "w") as o:
        o.write("\n".join(setup + body + digest) + "\n")


def selftest():
    """Convert a three-write trace: a page entry is renumbered onto the arena,
    a START before FIRST loses its start bit, and the frame is kept."""
    import os
    import tempfile

    def line(addr, value, size, name="sgi-crime.registers"):
        return f"addr {addr:#x} value {value:#x} size {size} name '{name}'\n"

    with tempfile.TemporaryDirectory() as work:
        trace, out = os.path.join(work, "trace"), os.path.join(work, "out")
        with open(trace, "w") as t:
            t.write(line(TEXTURE_TLB, 0x9234, 8))
            t.write(line(START, 1, 4))
            t.write(line(SWAP, 0, 4, "sgi-o2-gbe"))
            t.write(line(START, 2, 4))
            t.write(line(SWAP, 0, 4, "sgi-o2-gbe"))
        convert("gl", trace, 1, 1, out)
        got = open(out).read().splitlines()
    assert "8 0x1600 0x8090" in got, got
    assert "4 0x2000 0x1" in got and "4 0x2800 0x2" in got, got
    assert got.index("begin") < got.index("frame") < len(got) - 2, got
    assert got[-2].startswith("digest ") and got[-1].startswith("digest "), got
    print("sgi-crime-stream selftest ok")


def main():
    if sys.argv[1:] == ["--selftest"]:
        selftest()
        return
    convert(sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]),
            sys.argv[5])


if __name__ == "__main__":
    main()
