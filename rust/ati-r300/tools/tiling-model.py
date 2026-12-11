#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Reference model of the R300/R350 tiled surface address, and its self-checks.

Usage: python3 -I tiling-model.py            run the checks
       python3 -I tiling-model.py addr B P macro micro x y   print one address
       python3 -I tiling-model.py vectors     print the table of tiling_vectors.rs

macro: 0/1.  micro: 0 linear, 1 tiled, 2 square (16 bpp only).  B bytes per pixel.
P is the pitch in pixels.  Result is a byte offset from the surface base.
Grades are on the voyager page software/linux-sn2/r300-tiling.md (commit
0c8ae839): the micro-block geometry is established (AMD tables); the block order
inside a macro tile is the software expectation from the published page
tiled-scanout.md; neither is verified against silicon.
"""
import sys

LIN, TILED, SQUARE = 0, 1, 2
# (mw, mh) of one 32-byte micro block, by bytes per pixel and micro mode.
MICRO = {
    1: {LIN: (32, 1), TILED: (8, 4)},
    2: {LIN: (16, 1), TILED: (8, 2), SQUARE: (4, 4)},
    4: {LIN: (8, 1), TILED: (4, 2)},
    8: {LIN: (4, 1), TILED: (2, 2)},
    16: {LIN: (2, 1)},
}


def bit(v, i):
    return (v >> i) & 1


def block_dims(B, micro):
    return MICRO[B][micro]


def macro_dims(B, micro):
    mw, mh = block_dims(B, micro)
    return 8 * mw, 8 * mh


def blk_index(mbx, mby):
    """Index (0..63) of a micro block inside its 2 KiB macro tile (bank swizzle)."""
    return (bit(mbx, 0)
            | bit(mby, 0) << 1
            | (bit(mbx, 1) ^ bit(mby, 2)) << 2
            | (bit(mbx, 2) ^ bit(mby, 1)) << 3
            | (bit(mbx, 2) ^ bit(mby, 3)) << 4
            | (bit(mbx, 3) ^ bit(mby, 2)) << 5)


def addr(x, y, B, P, macro, micro):
    mw, mh = block_dims(B, micro)
    unit = "macro tiles" if macro else "micro blocks"
    assert P % ((8 if macro else 1) * mw) == 0, "pitch must be a whole number of " + unit
    mbx, mby = x // mw, y // mh
    if micro == LIN:
        inb = (x % mw) * B
    else:
        inb = ((y % mh) * mw + (x % mw)) * B
    if not macro:
        return (mby * (P // mw) + mbx) * 32 + inb
    tiles_per_row = P // (8 * mw)
    tile = (mby >> 3) * tiles_per_row + (mbx >> 3)
    return tile * 2048 + blk_index(mbx, mby) * 32 + inb


# --- checks -----------------------------------------------------------------

def check_published_examples():
    """The worked examples of devices/display/tiled-scanout.md (32 bpp, P=1280)."""
    lin = {(0, 0): 0x0, (7, 0): 0x1c, (8, 0): 0x20, (0, 1): 0x40, (0, 8): 0xa200,
           (31, 15): 0xa77c, (64, 0): 0xc00, (100, 37): 0x28bd0, (1279, 1023): 0x4ff87c}
    mic = {(0, 0): 0x0, (7, 0): 0x2c, (8, 0): 0x80, (0, 1): 0x10, (0, 8): 0x480,
           (31, 15): 0x67c, (64, 0): 0x1000, (100, 37): 0x29d30}
    for (x, y), want in lin.items():
        got = addr(x, y, 4, 1280, 1, LIN)
        assert got == want, (x, y, hex(got), hex(want))
    for (x, y), want in mic.items():
        got = addr(x, y, 4, 1280, 1, TILED)
        assert got == want, (x, y, hex(got), hex(want))


def check_bijective():
    """Every (B, micro, macro) maps a surface onto distinct, dense addresses."""
    n = 0
    for B, modes in MICRO.items():
        for micro in modes:
            for macro in (0, 1):
                mw, mh = macro_dims(B, micro) if macro else block_dims(B, micro)
                bh = block_dims(B, micro)[1]
                H = 2 * 8 * bh if macro else 4 * bh
                for tiles in (2, 3, 5):         # even and odd tile counts per row
                    P = tiles * mw
                    seen = set()
                    for y in range(H):
                        for x in range(P):
                            a = addr(x, y, B, P, macro, micro)
                            assert a % B == 0 and a not in seen, (B, micro, macro, x, y)
                            seen.add(a)
                    top = max(seen) + B
                    assert top == P * H * B, (B, micro, macro, top, P * H * B)
                    n += 1
    return n


def check_micro_block_contiguous():
    """All pixels of one micro block land in one aligned 32-byte block."""
    for B, modes in MICRO.items():
        for micro in modes:
            for macro in (0, 1):
                mw, mh = block_dims(B, micro)
                P = 16 * mw
                for by in range(0, 16 * mh, mh):
                    for bx in range(0, P, mw):
                        s = {addr(bx + i, by + j, B, P, macro, micro) // 32
                             for j in range(mh) for i in range(mw)}
                        assert len(s) == 1


def check_halves():
    """Rows [0, tile_h*k) sit below rows [tile_h*k, ...): the property the colour/Z
    split clear relies on (macro tile rows are contiguous in memory)."""
    for B, micro in ((4, TILED), (2, SQUARE), (4, LIN), (2, TILED)):
        mw, mh = macro_dims(B, micro)
        P = 4 * mw
        for k in (1, 2, 3):
            lo = max(addr(x, y, B, P, 1, micro) for y in range(mh * k) for x in range(P))
            hi = min(addr(x, y, B, P, 1, micro)
                     for y in range(mh * k, mh * (k + 2)) for x in range(P))
            assert lo < hi and hi == k * 4 * 2048, (B, micro, k, lo, hi)


def check_alignment_table():
    """Mesa's pixel-alignment table (r300_get_pixel_alignment) is the model's tiles."""
    mesa = {  # (B, micro): (macro-linear (w,h), macro-tiled (w,h))
        (1, LIN): ((32, 1), (256, 8)), (1, TILED): ((8, 4), (64, 32)),
        (2, LIN): ((16, 1), (128, 8)), (2, TILED): ((8, 2), (64, 16)),
        (2, SQUARE): ((4, 4), (32, 32)),
        (4, LIN): ((8, 1), (64, 8)), (4, TILED): ((4, 2), (32, 16)),
        (8, LIN): ((4, 1), (32, 8)), (8, TILED): ((2, 2), (16, 16)),
        (16, LIN): ((2, 1), (16, 8)),
    }
    for (B, micro), (ml, mt) in mesa.items():
        assert block_dims(B, micro) == ml and macro_dims(B, micro) == mt, (B, micro)


# --- closed forms for ARGB8888 and RGB565 (the formulas quoted in the page) ---

def b(v, i):
    return (v >> i) & 1


def argb8888(x, y, P, macro, micro):
    if not macro and micro == LIN:
        return (y * P + x) * 4
    if not macro:                                   # micro 4x2
        return ((y >> 1) * (P // 4) + (x >> 2)) * 32 + ((y & 1) * 4 + (x & 3)) * 4
    if micro == LIN:                                # macro 64x8
        tile = (y >> 3) * (P // 64) + (x >> 6)
        off = ((x & 7) << 2) | b(x, 3) << 5 | b(y, 0) << 6 \
            | (b(x, 4) ^ b(y, 2)) << 7 | (b(x, 5) ^ b(y, 1)) << 8 \
            | (b(x, 5) ^ b(y, 3)) << 9 | (b(x, 6) ^ b(y, 2)) << 10
    else:                                           # macro 32x16, micro 4x2
        tile = (y >> 4) * (P // 32) + (x >> 5)
        off = ((x & 3) << 2) | b(y, 0) << 4 | b(x, 2) << 5 | b(y, 1) << 6 \
            | (b(x, 3) ^ b(y, 3)) << 7 | (b(x, 4) ^ b(y, 2)) << 8 \
            | (b(x, 4) ^ b(y, 4)) << 9 | (b(x, 5) ^ b(y, 3)) << 10
    return tile * 2048 + off


def rgb565(x, y, P, macro, micro):
    if not macro and micro == LIN:
        return (y * P + x) * 2
    if not macro and micro == TILED:                # 8x2
        return ((y >> 1) * (P // 8) + (x >> 3)) * 32 + ((y & 1) * 8 + (x & 7)) * 2
    if not macro:                                   # square 4x4
        return ((y >> 2) * (P // 4) + (x >> 2)) * 32 + ((y & 3) * 4 + (x & 3)) * 2
    if micro == LIN:                                # macro 128x8
        tile = (y >> 3) * (P // 128) + (x >> 7)
        off = ((x & 31) << 1) | b(y, 0) << 6 | (b(x, 5) ^ b(y, 2)) << 7 \
            | (b(x, 6) ^ b(y, 1)) << 8 | (b(x, 6) ^ b(y, 3)) << 9 \
            | (b(x, 7) ^ b(y, 2)) << 10
    elif micro == TILED:                            # macro 64x16, micro 8x2
        tile = (y >> 4) * (P // 64) + (x >> 6)
        off = ((x & 7) << 1) | b(y, 0) << 4 | b(x, 3) << 5 | b(y, 1) << 6 \
            | (b(x, 4) ^ b(y, 3)) << 7 | (b(x, 5) ^ b(y, 2)) << 8 \
            | (b(x, 5) ^ b(y, 4)) << 9 | (b(x, 6) ^ b(y, 3)) << 10
    else:                                           # macro 32x32, square 4x4
        tile = (y >> 5) * (P // 32) + (x >> 5)
        off = ((x & 3) << 1) | b(y, 0) << 3 | b(y, 1) << 4 | b(x, 2) << 5 | b(y, 2) << 6 \
            | (b(x, 3) ^ b(y, 4)) << 7 | (b(x, 4) ^ b(y, 3)) << 8 \
            | (b(x, 4) ^ b(y, 5)) << 9 | (b(x, 5) ^ b(y, 4)) << 10
    return tile * 2048 + off


def check_closed_forms():
    import random
    rnd = random.Random(1)
    n = 0
    odd = 0
    for B, fn, micros in ((4, argb8888, (LIN, TILED)), (2, rgb565, (LIN, TILED, SQUARE))):
        for macro in (0, 1):
            for micro in micros:
                unit = macro_dims(B, micro)[0] if macro else block_dims(B, micro)[0]
                for _ in range(4000):
                    tiles = rnd.randint(1, 40)              # odd counts included
                    P = unit * tiles
                    x, y = rnd.randrange(P), rnd.randrange(300)
                    want = addr(x, y, B, P, macro, micro)
                    assert fn(x, y, P, macro, micro) == want, (B, macro, micro, x, y, P)
                    n += 1
                    odd += tiles & 1
    assert odd > 0
    return n


def vectors():
    """One line per (bytes, macro, micro, pitch, x, y, address): a few pixels of each
    layout at even and odd numbers of tiles per row, picked by a fixed generator."""
    import random
    rnd = random.Random(7)
    out = []
    for B, modes in MICRO.items():
        if B > 4:
            continue
        for micro in modes:
            for macro in (0, 1):
                unit = macro_dims(B, micro)[0] if macro else block_dims(B, micro)[0]
                rows = macro_dims(B, micro)[1] if macro else block_dims(B, micro)[1]
                for tiles in (2, 3):
                    P = unit * tiles
                    pts = [(P - 1, 3 * rows - 1), (1, 2 * rows + 1)]
                    pts += [(rnd.randrange(P), rnd.randrange(3 * rows))]
                    for x, y in pts:
                        a = addr(x, y, B, P, macro, micro)
                        out.append((B, macro, micro, P, x, y, a))
    return out


def main(argv):
    if argv[1:] == ["vectors"]:
        for v in vectors():
            print("    (%d, %d, %d, %d, %d, %d, %#x)," % v)
        return 0
    if len(argv) == 8 and argv[1] == "addr":
        B, P, macro, micro, x, y = (int(v) for v in argv[2:])
        print(hex(addr(x, y, B, P, macro, micro)))
        return 0
    check_published_examples()
    check_alignment_table()
    check_micro_block_contiguous()
    check_halves()
    n = check_bijective()
    m = check_closed_forms()
    print("ok: published examples, Mesa alignment table, micro-block contiguity, "
          "half-split, %d bijections, %d closed-form samples" % (n, m))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
