// SPDX-License-Identifier: BSD-3-Clause
//! A 3D triangle as the kernel takes it: the CPU reference's set-up (cull,
//! winding, back colours) done here in the same order, then the records.

use bytemuck::{Pod, Zeroable};

use super::tex::{self, TexCfg};
use super::xfer::XferCfg;
use super::Why;
use crate::draw::{corner, origin, surface};
use crate::draw3d::{polygon_offset, Win, WIN};
use crate::engine::State;
use crate::pixel::{colour_to_pixel, test_mask, Depth};
use crate::regs::{mode, TLB_ENTRIES};
use crate::rendering_engine::{
    color_format, color_test_mode, depth_test, logic_op, prim_mode, sz_format, tlb_desc,
};

// The `Win` layout `draw3d::window` writes.
const COLOUR: usize = 3;
const BACK: usize = 4;
const SECOND: usize = 5;
const FOG: usize = 6;
const VALID: usize = 7;
const S: usize = 8;
const T: usize = 9;
const W: usize = 10;
const _: () = assert!(WIN == 11);

/// Largest pixel coordinate drawn, as the CPU reference's `EDGE`.
pub(super) const EDGE: i64 = 4095;
/// A transfer's doubled areas from here up are refused.
pub(super) const AREA_LIMIT: i64 = 1 << 34;
/// A 3D triangle's: its depth is interpolated on 128 bits from 2^34, and the 64-bit weights and
/// the colour's division stop at 2^54 or at a vertex 2^21 pixels out.
const TRIANGLE_LIMIT: i64 = 1 << 54;
const REACH_LIMIT: i64 = 1 << 27;

/// State bits a triangle must not have for the kernel to draw it. Polygon
/// stipple is a no-op in the CPU reference, which only notes it, so the
/// kernel draws it and the engine adds the note.
const CPU_ONLY: u32 = mode::PIXEL_XFER;

pub(super) const SMOOTH: u32 = 1;
pub(super) const TEST: u32 = 2;
pub(super) const WRITE: u32 = 4;
pub(super) const COLOUR_ON: u32 = 8;
pub(super) const SUM: u32 = 16;
pub(super) const FOG_ON: u32 = 32;
pub(super) const ALPHA: u32 = 64;
pub(super) const BLEND: u32 = 128;
pub(super) const LOGIC: u32 = 256;
pub(super) const MASK: u32 = 512;
pub(super) const STENCIL: u32 = 1024;
pub(super) const TEX: u32 = 2048;
pub(super) const XFER: u32 = 4096;
pub(super) const DITHER: u32 = 8192;
/// A 2D operation of `twod.rs`.
pub(super) const TWOD: u32 = 16384;

/// A vertex's 1/w in Q28 and texture coordinates in Q16, `TexV` in tri.wgsl.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Pod, Zeroable)]
pub(super) struct TexV {
    pub q: [u32; 2],
    pub s: i32,
    pub t: i32,
}

/// One triangle, vertices in drawing order (`a`, `b`, `c` positive area),
/// `repr(C)` as `Rec` in tri.wgsl.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Pod, Zeroable)]
pub(super) struct Rec {
    pub xy: [i32; 6],
    pub z: [u32; 3],
    pub rgba: [u32; 3],
    pub flat: u32,
    pub area: [u32; 2],
    pub slot: u32,
    /// Secondary colours, the flat one, and the three fog bytes (a, b, c from the low byte).
    pub sec: [u32; 3],
    pub flat_sec: u32,
    pub fog: u32,
    /// 1 for a transfer's line, whose `xy` are its end pixels.
    pub kind: u32,
    /// The triangle's polygon offset in window z, added to each fragment's.
    pub zoff: i32,
    pub tex: [TexV; 3],
}

/// The state a triangle is drawn under, `Slot` in tri.wgsl.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Pod, Zeroable)]
pub(super) struct Slot {
    pub flags: u32,
    pub func: u32,
    pub pad: [u32; 2],
    /// First and last pixel of each axis: scissor, origin and the 4k edge.
    pub bounds: [i32; 4],
    /// The window clip's valid mask (bits 4:0), then five rectangles, last pixels included.
    pub clip_valid: u32,
    pub pad2: [u32; 3],
    pub clip: [[i32; 4]; 5],
    /// The fog colour, the alpha test's function, mask and masked reference.
    pub fog_colour: u32,
    pub alpha: [u32; 3],
    /// The blend word and constant colour, the logic operation, and the
    /// colour write mask as pixel bits.
    pub blend: [u32; 2],
    pub logic: u32,
    pub cmask: u32,
    /// The stencil words.
    pub stencil: [u32; 2],
    pub pad3: [u32; 2],
    pub tex: TexCfg,
    pub xf: XferCfg,
    pub pad4: [u32; 3],
}

const _: () = assert!(std::mem::size_of::<Slot>() % 16 == 0);

/// A buffer descriptor decoded, with the pixel size: the buffers a batch
/// draws into, and each descriptor a texture or transfer source reads.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct BufCfg {
    pub id: u32,
    pub word: u32,
    pub first_slot: u32,
    pub tiles_per_row: u32,
    pub row_bytes: u32,
    pub tile_bytes: u32,
    pub bpp: u32,
    /// Depth only: 1 for the 16-bit code, 2 for 24 bits.
    pub fmt: u32,
    /// A flat run of 2048-byte rows rather than tiles.
    pub flat: u32,
}

/// What a textured triangle or a transfer reads besides the buffers it
/// draws into: table slots, entries and page frames, and descriptors.
#[derive(Default)]
pub(super) struct Reads {
    pub pages: Vec<(usize, u64, u64)>,
    pub descs: Vec<(usize, BufCfg)>,
    /// The bytes it reads are none that it stores, though they share pages with them.
    pub apart: bool,
    /// The texels a transfer or rectangle reads: first and last column and row, for a fault's message.
    pub reach: [i64; 4],
}

/// A box of bytes: first and last byte column, first and last row.
pub(super) type Bytes = [i64; 4];

/// The physical byte runs of a box of bytes (columns `x`, rows `y`) of the buffer `b`, as
/// (first, one past the last); a part no table entry backs holds none. None for a box too tall to
/// walk or off the buffer's start.
fn runs(b: &BufCfg, tlb: &[u64; TLB_ENTRIES], bx: Bytes) -> Option<Vec<(u64, u64)>> {
    let [x0, y0, x1, y1] = bx;
    if x0 < 0 || y0 < 0 || y1 - y0 >= 4096 || b.row_bytes == 0 {
        return None;
    }
    let (tile, row) = (i64::from(b.tile_bytes), i64::from(b.row_bytes));
    let mut out = Vec::new();
    for y in y0..=y1 {
        let mut x = x0;
        while x <= x1 {
            let (slot, at, room) = if b.flat != 0 {
                let off = y * 2048 + x;
                (
                    i64::from(b.first_slot) + off / tile,
                    off % tile,
                    (x1 - x + 1).min(tile - off % tile),
                )
            } else {
                let (tx, per) = (x / row, tile / row);
                // A column past the descriptor's last tile is memory it does not back.
                let slot = if tx < i64::from(b.tiles_per_row) {
                    i64::from(b.first_slot) + y / per * i64::from(b.tiles_per_row) + tx
                } else {
                    -1
                };
                (slot, y % per * row + x % row, (x1 - x + 1).min(row - x % row))
            };
            if let Some(e) = usize::try_from(slot).ok().and_then(|s| tlb.get(s)) {
                let phys = (e & 0xff_ffff) as i64 * 4096 + at;
                out.push((phys as u64, (phys + room) as u64));
            }
            x += room;
        }
    }
    out.sort_unstable();
    Some(out)
}

/// Whether the byte boxes `a` of `dst` and `b` of `src` share no byte of memory, though they may
/// share pages.
pub(super) fn bytes_apart(
    tlb: &[u64; TLB_ENTRIES],
    dst: &BufCfg,
    a: Bytes,
    src: &BufCfg,
    b: Bytes,
) -> bool {
    let (Some(p), Some(q)) = (runs(dst, tlb, a), runs(src, tlb, b)) else {
        return false;
    };
    let mut j = 0;
    p.iter().all(|&(lo, hi)| {
        while j < q.len() && q[j].1 <= lo {
            j += 1;
        }
        q.get(j).is_none_or(|&(qlo, _)| qlo >= hi)
    })
}

impl BufCfg {
    fn new(id: usize, word: u32, bpp: u32, fmt: u32) -> BufCfg {
        BufCfg {
            id: id as u32,
            word,
            first_slot: tlb_desc::offset::get(word),
            tiles_per_row: tlb_desc::tiles_per_row::get(word),
            row_bytes: if tlb_desc::tile_width::get(word) != 0 {
                512
            } else {
                128
            },
            tile_bytes: 4096 << (2 * tlb_desc::page_size::get(word)),
            bpp,
            fmt,
            flat: 0,
        }
    }

    /// The descriptor `id` holds `word`, or None where the CPU cannot decode it.
    pub fn of_desc(id: usize, word: u32) -> Option<BufCfg> {
        (tlb_desc::page_size::get(word) <= 4).then(|| BufCfg {
            flat: u32::from(tlb_desc::page_type::get(word) != 0),
            ..BufCfg::new(id, word, 0, 0)
        })
    }

    pub fn words(&self) -> [u32; 9] {
        [
            self.id,
            self.word,
            self.first_slot,
            self.tiles_per_row,
            self.row_bytes,
            self.tile_bytes,
            self.bpp,
            self.fmt,
            self.flat,
        ]
    }

    /// Every page of byte columns `bx.0..=bx.1`, rows `y.0..=y.1` that the
    /// table backs, as (table slot, table entry, page frame). A page holds
    /// `4096 / row_bytes` whole rows, so an 8 by 8 pixel tile is on one page.
    /// A flat buffer's rows are 2048 bytes apart, one after the other.
    pub fn pages(
        &self,
        tlb: &[u64; TLB_ENTRIES],
        bx: (u32, u32),
        y: (u32, u32),
        mut f: impl FnMut(usize, u64, u64),
    ) {
        let tile = u64::from(self.tile_bytes);
        if self.flat != 0 {
            let at = |row: u32, x: u32| u64::from(row) * 2048 + u64::from(x);
            for page in at(y.0, bx.0) >> 12..=at(y.1, bx.1) >> 12 {
                let slot = u64::from(self.first_slot) + (page << 12) / tile;
                let Some(entry) = tlb.get(slot as usize) else {
                    break;
                };
                f(
                    slot as usize,
                    entry & 0xff_ffff,
                    (entry & 0xff_ffff) + (((page << 12) % tile) >> 12),
                );
            }
            return;
        }
        let rows_per_page = 4096 / self.row_bytes;
        let rows_per_tile = self.tile_bytes / self.row_bytes;
        // Tile rows past the table's end back nothing.
        let last = (TLB_ENTRIES as u32 / self.tiles_per_row.max(1) + 1) * (self.tile_bytes / 4096);
        for tx in bx.0 / self.row_bytes..=bx.1 / self.row_bytes {
            if tx >= self.tiles_per_row {
                break;
            }
            for g in y.0 / rows_per_page..=(y.1 / rows_per_page).min(last) {
                let row = g * rows_per_page;
                let slot = self.first_slot + row / rows_per_tile * self.tiles_per_row + tx;
                let Some(entry) = tlb.get(slot as usize) else {
                    continue;
                };
                let at = u64::from(row % rows_per_tile) * u64::from(self.row_bytes);
                f(
                    slot as usize,
                    entry & 0xff_ffff,
                    (entry & 0xff_ffff) + (at >> 12),
                );
            }
        }
    }
}

/// What a triangle needs of the batch around it.
pub(super) struct Draw {
    pub rec: Rec,
    pub slot: Slot,
    pub colour: Option<BufCfg>,
    pub depth: Option<BufCfg>,
    /// First and last pixel of each axis the triangle can reach.
    pub bbox: [i32; 4],
    /// The sampler's state, or what a transfer reads.
    pub tex: Option<TexCfg>,
    pub reads: Option<Reads>,
}

pub(super) enum Prepared {
    /// Nothing to draw: culled, degenerate, off the buffer or no output.
    Nothing,
    /// The kernels do not draw it: the device stops, naming the reason.
    Refuse(Why),
    /// Nothing is drawn, and the guest error the CPU reference logs for it is.
    Log(&'static str),
    /// Nothing is drawn, and the engine notes once what the CPU reference notes for it.
    Unimp((u32, &'static str)),
    /// The kernels do not draw it by design: a device fault names it.
    Unsupported(&'static str),
    /// The notes the CPU reference makes for the draw, then the draw itself.
    Noted(Notes, Box<Prepared>),
    /// These draws, each after the batch before it has run.
    Many(Vec<Prepared>),
    Draw(Box<Draw>),
}

/// The notes the CPU reference makes, as key and text: the engine says each once.
pub(super) type Notes = Vec<(u32, &'static str)>;

impl Prepared {
    /// `self` after the notes `n`.
    pub(super) fn noted(self, mut n: Notes) -> Prepared {
        match self {
            Prepared::Noted(m, p) => {
                n.extend(m);
                Prepared::Noted(n, p)
            }
            p if n.is_empty() => p,
            p => Prepared::Noted(n, Box::new(p)),
        }
    }
}

/// The guest error the CPU reference logs for a draw buffer it cannot decode.
pub(super) const NO_BUFFER: &str = "sgi-cobalt-engine: draw buffer descriptor is not usable";

struct V {
    x: i64,
    y: i64,
    z: u32,
    rgba: u32,
    sec: u32,
    fog: u32,
    tex: TexV,
}

fn ceil64(v: i64) -> i64 {
    -(-v).div_euclid(64)
}

/// The buffers a 3D draw goes to, what the CPU reference notes of the state (and goes on to draw
/// without), and whether the stencil test runs.
struct Buffers {
    colour: Option<BufCfg>,
    depth: Option<BufCfg>,
    stencil: bool,
    notes: Notes,
}

/// The buffers the state draws into, as `Target::new` finds them: the notes it makes and draws
/// on from (a blend code outside the tables, a depth or stencil test it cannot hold), or the
/// outcome where it draws nothing (a buffer it cannot decode, an 8-bit one) or the kernels do
/// not reach (a flat buffer).
fn buffers(st: &State) -> Result<Buffers, Prepared> {
    if st.mode & CPU_ONLY != 0 {
        return Err(Prepared::Refuse(Why::XferMode));
    }
    let mut notes = Notes::new();
    if st.mode & mode::BLEND != 0 && st.mode & mode::LOGIC_OP == 0 {
        let w = st.blend[0];
        if w >> 28 > 11 || w >> 24 & 15 > 12 || w >> 20 & 15 > 4 {
            notes.push((0x8_0400, "blend factor or equation outside the known codes"));
        }
    }
    let f = st.colour_fmt;
    let colour = if st.mode & mode::COLOUR_DISCARD != 0 {
        None
    } else {
        let found = Depth::from_field(color_format::buf_depth::get(f)).and_then(|d| {
            let id = color_format::desc_id::get(f) as usize;
            Some((d, id, surface(st, id, color_format::linear::get(f) != 0)?))
        });
        let Some((depth, id, s)) = found else {
            return Err(Prepared::Log(NO_BUFFER).noted(notes));
        };
        let bpp = match depth {
            Depth::B16 => 2,
            Depth::B32 => 4,
            Depth::B8 => {
                notes.push((0x8_0100, "drawing into an 8-bit buffer"));
                return Err(Prepared::Nothing.noted(notes));
            }
        };
        if s.is_flat() {
            return Err(Prepared::Refuse(Why::ColourFlat));
        }
        Some(BufCfg::new(id, st.desc[id] as u32, bpp, 0))
    };
    let (test, stencil_on) = (
        st.mode & (mode::DEPTH_TEST | mode::DEPTH_WRITE) != 0,
        st.mode & mode::STENCIL_TEST != 0,
    );
    let (mut depth, mut stencil) = (None, false);
    if test || stencil_on {
        let w = st.depth_fmt;
        let fmt = match w >> 29 {
            1 => Some((1, 2)),
            6 => Some((2, 4)),
            _ => None,
        };
        let id = sz_format::desc_id::get(w) as usize;
        match fmt.zip(surface(st, id, false)) {
            Some(((fmt, bpp), s)) => {
                if s.is_flat() {
                    return Err(Prepared::Refuse(Why::DepthFlat));
                }
                depth = Some(BufCfg::new(id, st.desc[id] as u32, bpp, fmt));
                // Only the 24-bit word has a stencil byte.
                stencil = stencil_on && fmt == 2;
            }
            None => notes.push((0x8_0101, "depth test without a depth buffer")),
        }
        if stencil_on && !stencil {
            notes.push((0x8_0102, "stencil test without a 24-bit depth buffer"));
        }
    }
    Ok(Buffers {
        colour,
        depth,
        stencil,
        notes,
    })
}

/// Replays `draw3d::triangle` up to its raster loop, then reports what the
/// kernel needs. Every early return there is `Nothing` here, and every
/// state it would log about is `Refuse`.
pub(super) fn prepare(st: &State, tri: &[Win; 3]) -> Prepared {
    // The CPU notes a texture state it cannot sample and draws untextured.
    let mut tex_note = Notes::new();
    let tex = if st.mode & mode::TEXTURE != 0 {
        match tex::config(st) {
            Some(c) => Some(c),
            None => match crate::texture::Sampler::new(st) {
                Err(what) => {
                    tex_note.push((0x8_0600, what));
                    None
                }
                Ok(_) => return Prepared::Refuse(Why::TexState),
            },
        }
    } else {
        None
    };
    let textured = tex.is_some();
    let vs = tri.map(|w| {
        (w[VALID] == 1).then(|| V {
            x: i64::from(w[0] as i32),
            y: i64::from(w[1] as i32),
            z: w[2],
            rgba: w[COLOUR],
            sec: w[SECOND],
            fog: w[FOG],
            tex: if textured {
                tex::vertex(w[S], w[T], w[W])
            } else {
                TexV::default()
            },
        })
    });
    let [Some(mut v0), Some(mut v1), Some(mut v2)] = vs else {
        return Prepared::Nothing;
    };
    let area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
    if area == 0 {
        return Prepared::Nothing;
    }
    let front = (area < 0) == (prim_mode::front_face::get(st.prim) != 0);
    if prim_mode::cull_face::get(st.prim) & if front { 1 } else { 2 } != 0 {
        return Prepared::Nothing;
    }
    if !front {
        for (v, w) in [&mut v0, &mut v1, &mut v2].into_iter().zip(tri) {
            v.rgba = w[BACK];
        }
    }
    let (flat, flat_sec) = (v2.rgba, v2.sec);
    let (a, b, c) = if area > 0 { (v0, v1, v2) } else { (v0, v2, v1) };
    let area = area.abs();
    let Buffers {
        colour,
        depth,
        stencil: stencil_on,
        mut notes,
    } = match buffers(st) {
        Ok(b) => b,
        Err(p) => return p.noted(tex_note),
    };
    notes.extend(tex_note);
    if area >= TRIANGLE_LIMIT || [&a, &b, &c].iter().any(|v| v.x.abs().max(v.y.abs()) >= REACH_LIMIT) {
        return Prepared::Refuse(Why::AreaLimit);
    }
    if colour.is_none() && depth.is_none() {
        // The CPU still samples, and logs a texel nothing backs.
        return if textured {
            Prepared::Refuse(Why::TexNoOutput)
        } else {
            Prepared::Nothing.noted(notes)
        };
    }
    let (lo, hi) = (corner(st.scissor[0]), corner(st.scissor[1]));
    let (ox, oy) = origin(st);
    let bounds = [lo.0 + ox, lo.1 + oy, hi.0 + ox, hi.1 + oy].map(i64::from);
    let bounds = [
        bounds[0].max(0),
        bounds[1].max(0),
        bounds[2].min(EDGE),
        bounds[3].min(EDGE),
    ];
    let xs = [a.x, b.x, c.x];
    let ys = [a.y, b.y, c.y];
    let reach = |v: &[i64; 3], lo: i64, hi: i64| {
        (
            ceil64(*v.iter().min().unwrap_or(&0)).max(lo),
            v.iter().max().unwrap_or(&0).div_euclid(64).min(hi),
        )
    };
    let (x0, x1) = reach(&xs, bounds[0], bounds[2]);
    let (y0, y1) = reach(&ys, bounds[1], bounds[3]);
    if x0 > x1 || y0 > y1 {
        return Prepared::Nothing.noted(notes);
    }
    let on = |bit: u32| st.mode & bit != 0;
    let logic = on(mode::LOGIC_OP);
    // The colour stages matter to a fragment that stores a colour or is tested by it.
    let shaded = colour.is_some() || on(mode::COLOUR_TEST);
    let stages = [
        (on(mode::SMOOTH), SMOOTH),
        (depth.is_some() && on(mode::DEPTH_TEST), TEST),
        (depth.is_some() && on(mode::DEPTH_WRITE), WRITE),
        (colour.is_some(), COLOUR_ON),
        (shaded && on(mode::SECOND_COLOUR), SUM),
        (shaded && on(mode::FOG), FOG_ON),
        (on(mode::COLOUR_TEST), ALPHA),
        (colour.is_some() && on(mode::BLEND) && !logic, BLEND),
        (colour.is_some() && logic, LOGIC),
        (colour.is_some() && on(mode::COLOUR_MASK), MASK),
        (depth.is_some() && stencil_on, STENCIL),
        (textured, TEX),
        // Only a 16-bit colour buffer is dithered, as the CPU reference does.
        (
            colour.is_some_and(|b| b.bpp == 2) && on(mode::DITHER),
            DITHER,
        ),
    ];
    let flags = stages
        .iter()
        .filter(|(set, _)| *set)
        .fold(0, |f, (_, bit)| f | bit);
    let has = |bit: u32| flags & bit != 0;
    let mut clip = [[0; 4]; 5];
    let valid = st.clip[0] >> 27;
    for (j, r) in clip.iter_mut().enumerate() {
        let (min, max) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
        *r = [min.0, min.1, max.0, max.1];
    }
    let rec = Rec {
        xy: [a.x, a.y, b.x, b.y, c.x, c.y].map(|v| v as i32),
        z: [a.z, b.z, c.z],
        rgba: [a.rgba, b.rgba, c.rgba],
        flat,
        area: [area as u32, (area >> 32) as u32],
        slot: 0,
        sec: [a.sec, b.sec, c.sec],
        flat_sec,
        fog: (a.fog & 0xff) | (b.fog & 0xff) << 8 | (c.fog & 0xff) << 16,
        kind: 0,
        zoff: polygon_offset(st, [&a, &b, &c].map(|v| [v.x, v.y, i64::from(v.z)])),
        tex: [a.tex, b.tex, c.tex],
    };
    // State a stage is off for stays zero, so a stale register does not make a new slot.
    let key = st.key[0];
    let reach = test_mask(color_test_mode::en_comp::get(key));
    let pixel = |c: u32| {
        colour.map_or(0, |b| {
            colour_to_pixel(c, if b.bpp == 2 { Depth::B16 } else { Depth::B32 })
        })
    };
    let slot = Slot {
        flags,
        func: depth_test::func::get(st.depth_test),
        bounds: bounds.map(|v| v as i32),
        clip_valid: valid,
        clip,
        fog_colour: if has(FOG_ON) { st.fog_colour } else { 0 },
        alpha: if has(ALPHA) {
            [color_test_mode::func::get(key), reach, st.key[1] & reach]
        } else {
            [0; 3]
        },
        blend: if has(BLEND) { st.blend } else { [0; 2] },
        logic: if has(LOGIC) {
            logic_op::op::get(st.logic)
        } else {
            0
        },
        cmask: if has(MASK) { pixel(st.cmask) } else { 0 },
        stencil: if has(STENCIL) { st.stencil } else { [0; 2] },
        tex: tex.unwrap_or_default(),
        ..Slot::default()
    };
    Prepared::Draw(Box::new(Draw {
        rec,
        slot,
        colour,
        depth,
        bbox: [x0, y0, x1, y1].map(|v| v as i32),
        tex,
        reads: None,
    }))
    .noted(notes)
}
