// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt 2D kernel: the operations of src/draw.rs on the page pool. `Rec.kind` names
// the operation and gpu/twod.rs says which words of `Rec` each kind uses.

const KIND_CLEAR: u32 = 2u;
const KIND_LINE: u32 = 3u;
const KIND_FILL: u32 = 4u;

// Rec.z0 of a line or fill: see gpu/twod.rs.
const F_OP: u32 = 1u;
const F_STIPPLE: u32 = 2u;
const F_OPAQUE: u32 = 4u;
const F_MULTI: u32 = 8u;

// A clear: the word at (px, py) takes the value's bytes the 32-byte column's mask names.
// The mask has the bit of byte b % 32 and the value repeats every 4 bytes, so a word
// reads four mask bits from its own offset.
fn clear_word(r: Rec, px: i32, py: i32) {
    if px < r.x0 || px > r.x1 || py < r.y0 || py > r.y1 {
        return;
    }
    let at = locate(board.colour, px, py);
    if at == NONE {
        atomicOr(&flags[0], 1u);
        return;
    }
    let bits = (r.c1 >> ((u32(px) * 4u) % 32u)) & 15u;
    var bm = 0u;
    for (var j = 0u; j < 4u; j++) {
        if ((bits >> j) & 1u) != 0u {
            bm |= 0xffu << (j * 8u);
        }
    }
    if bm == 0u {
        return;
    }
    var out = r.c0;
    if bm != 0xffffffffu {
        out = (load_pixel(at, 4u) & ~bm) | (r.c0 & bm);
    }
    store_pixel(at, 4u, out);
    colour_dirty = true;
}

// The pixel of the colour buffer takes `src`, combined with what is there by the logic
// operation if there is one, as `draw.rs` `combine`.
fn put_pixel(r: Rec, px: i32, py: i32, src: u32) {
    let bpp = board.colour.bpp;
    let at = locate(board.colour, px, py);
    if at == NONE {
        atomicOr(&flags[0], 1u);
        return;
    }
    var out = src;
    if (r.z0 & F_OP) != 0u {
        out = rop(r.z0 >> 8u, src, load_pixel(at, bpp));
    }
    if bpp == 1u {
        out &= 0xffu;
    } else if bpp == 2u {
        out &= 0xffffu;
    }
    store_pixel(at, bpp, out);
    colour_dirty = true;
}

// How many valid window rectangles hold the pixel; one where none is valid.
fn visible_count(s: Slot, px: i32, py: i32) -> u32 {
    if s.clip_valid == 0u {
        return 1u;
    }
    var n = 0u;
    for (var j = 0u; j < 5u; j++) {
        let c = s.clip[j];
        if ((s.clip_valid >> j) & 1u) != 0u && px >= c.x && px <= c.z && py >= c.y && py <= c.w {
            n++;
        }
    }
    return n;
}

// A fill draws a pixel once for each window rectangle that holds it, a point once if any does.
fn fill_pixel(r: Rec, s: Slot, px: i32, py: i32) {
    if px < r.x0 || px > r.x1 || py < r.y0 || py > r.y1 {
        return;
    }
    let n = visible_count(s, px, py);
    if n == 0u {
        return;
    }
    var src = r.c0;
    if (r.z0 & F_STIPPLE) != 0u {
        let i = 8u * (u32(py) & 7u) + (u32(px) & 7u);
        var w = r.z1;
        if i >= 32u {
            w = r.z2;
        }
        if ((w >> (i & 31u)) & 1u) == 0u {
            if (r.z0 & F_OPAQUE) == 0u {
                return;
            }
            src = r.c1;
        }
    }
    var times = 1u;
    if (r.z0 & F_MULTI) != 0u {
        times = n;
    }
    for (var k = 0u; k < times; k++) {
        put_pixel(r, px, py, src);
    }
}

// The pixel of a line of Bresenham's steps: along the longer axis step k is k pixels from the
// start, and the other axis has moved by the rounded-half-up k * shorter / longer.
fn line_pixel(r: Rec, s: Slot, px: i32, py: i32) {
    var sx = -1;
    if r.x0 < r.x1 {
        sx = 1;
    }
    var sy = -1;
    if r.y0 < r.y1 {
        sy = 1;
    }
    let dx = u32(abs(r.x1 - r.x0));
    let dy = u32(abs(r.y1 - r.y0));
    var k = 0u;
    if dx >= dy {
        let o = (px - r.x0) * sx;
        if o < 0 || u32(o) > dx {
            return;
        }
        k = u32(o);
        var m = 0u;
        if dx != 0u {
            m = (2u * dy * k + dx) / (2u * dx);
        }
        if py != r.y0 + sy * i32(m) {
            return;
        }
    } else {
        let o = (py - r.y0) * sy;
        if o < 0 || u32(o) > dy {
            return;
        }
        k = u32(o);
        let m = (2u * dx * k + dy) / (2u * dy);
        if px != r.x0 + sx * i32(m) {
            return;
        }
    }
    if visible_count(s, px, py) == 0u {
        return;
    }
    var src = r.c0;
    if (r.z0 & F_STIPPLE) != 0u && ((r.z1 >> ((r.sec1 + k) % r.sec0)) & 1u) == 0u {
        if (r.z0 & F_OPAQUE) == 0u {
            return;
        }
        src = r.c1;
    }
    put_pixel(r, px, py, src);
}

fn twod_pixel(r: Rec, s: Slot, px: i32, py: i32) {
    if r.kind == KIND_CLEAR {
        clear_word(r, px, py);
    } else if r.kind == KIND_FILL {
        fill_pixel(r, s, px, py);
    } else if r.kind == KIND_LINE {
        line_pixel(r, s, px, py);
    }
}
