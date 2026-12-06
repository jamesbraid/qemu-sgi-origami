// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt 2D kernel: the operations of src/draw.rs on the page pool. `Rec.kind` names
// the operation and gpu/twod.rs says which words of `Rec` each kind uses.

const KIND_CLEAR: u32 = 2u;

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

fn twod_pixel(r: Rec, s: Slot, px: i32, py: i32) {
    if r.kind == KIND_CLEAR {
        clear_word(r, px, py);
    }
}
