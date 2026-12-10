// SPDX-License-Identifier: BSD-3-Clause
//! A pixel transfer for the kernel: `Xfer::new` and the geometry of
//! `xfer::line` and `xfer::triangle` replayed up to the pixels, then the
//! records. A transfer the CPU would log or note is left to the CPU.

use bytemuck::{Pod, Zeroable};

use super::raster::{
    BufCfg, Draw, Notes, Prepared, Reads, Rec, Slot, TexV, ALPHA, AREA_LIMIT, BLEND, LOGIC, MASK,
    NO_BUFFER, XFER,
};
use super::Why;
use crate::draw::{corner, origin, surface, xy};
use crate::draw3d::snap;
use crate::engine::State;
use crate::pixel::{colour_to_pixel, test_mask, texel_to_rgba, Depth};
use crate::regs::mode;
use crate::rendering_engine::{color_format, color_test_mode, logic_op, texgen_format};

type Vertex = [u32; 4];

/// As `xfer.rs`: the longest line, the widest triangle, the layouts a source
/// word keeps, and the colour types a converted texel can be stored in.
const MAX_LINE: u32 = 8192;
const MAX_SIDE: i64 = 4096 * 64;
const LAYOUT: [u32; 4] = [0, 2, 3, 4];
const DEPTH: [u32; 2] = [9, 10];
const COLOUR: [u32; 4] = [2, 3, 4, 5];
const EDGE: i64 = 4095;

/// `XferState` in tri.wgsl: the source, how a word becomes a pixel, and the
/// colour matrix in Q16.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Pod, Zeroable)]
pub(super) struct XferCfg {
    pub sid: u32,
    pub sflat: u32,
    pub sty: u32,
    pub sbytes: u32,
    pub raw: u32,
    pub dty: u32,
    pub matrix_on: u32,
    pub bias: [i32; 2],
    pub m: [i32; 20],
}

/// A coefficient or bias float in Q16, saturating: `q16` in xfer.rs.
fn q16(bits: u32) -> i64 {
    let f = f64::from(f32::from_bits(bits));
    (f * 65536.0 + 0.5)
        .floor()
        .clamp(-2147483648.0, 2147483647.0) as i64
}

/// What the state asks of every primitive of a transfer.
#[derive(Clone)]
struct Setup {
    slot: Slot,
    dst: BufCfg,
    flat: bool,
    bounds: [i64; 4],
    src: BufCfg,
    sbytes: u32,
    bias: [i64; 2],
    /// What the CPU reference notes of the state, which the draw carries.
    notes: Notes,
}

enum Skip {
    Refuse(Why),
    Nothing,
    /// The CPU reference draws nothing, as this says (with its notes).
    Drop(Prepared),
}

/// The state's side of `Xfer::new` and `Target::new`: the notes the CPU reference makes of it,
/// and `Drop` where it draws nothing, as it does.
fn setup(st: &State) -> Result<Setup, Skip> {
    let on = |bit: u32| st.mode & bit != 0;
    let mut notes = Notes::new();
    if on(mode::DEPTH_TEST | mode::STENCIL_TEST | mode::FOG) {
        notes.push((0x8_0500, "depth, stencil and fog tests"));
    }
    let logic = on(mode::LOGIC_OP);
    if on(mode::BLEND) && !logic {
        let (dst, src, eq) = (
            st.blend[0] >> 28,
            st.blend[0] >> 24 & 15,
            st.blend[0] >> 20 & 15,
        );
        if dst > 11 || src > 12 || eq > 4 {
            notes.push((0x8_0400, "blend factor or equation outside the known codes"));
        }
    }
    let drop = |notes: Notes, p: Prepared| Skip::Drop(p.noted(notes));
    if on(mode::COLOUR_DISCARD) {
        return Err(drop(notes, Prepared::Nothing));
    }
    let f = st.colour_fmt;
    let dst_id = color_format::desc_id::get(f) as usize;
    let found = Depth::from_field(color_format::buf_depth::get(f))
        .and_then(|d| Some((d, surface(st, dst_id, color_format::linear::get(f) != 0)?)));
    let Some((ddepth, dsurf)) = found else {
        return Err(drop(notes, Prepared::Log(NO_BUFFER)));
    };
    let flat = dsurf.is_flat();
    let Some(desc) = BufCfg::of_desc(dst_id, st.desc[dst_id] as u32) else {
        return Err(Skip::Refuse(Why::XferDest));
    };
    let dst = BufCfg {
        bpp: ddepth.bytes() as u32,
        flat: u32::from(flat),
        ..desc
    };
    let sf = st.tex_param[0];
    let sty = texgen_format::tex_type::get(sf);
    let dty = color_format::color_type::get(f);
    let matrix = on(mode::COLOUR_MATRIX);
    if matrix && (st.cmat[20], st.cmat[21]) != (0, u32::MAX) {
        notes.push((0x7_0010, "colour matrix clamp bounds"));
    }
    let sdepth = Depth::from_field(texgen_format::buf_depth::get(sf));
    let raw = !matrix
        && sdepth == Some(ddepth)
        && (DEPTH.contains(&sty)
            || (LAYOUT.contains(&sty) && (sty == dty || !COLOUR.contains(&dty))));
    let converts = texel_to_rgba(sty, 0).is_some() && COLOUR.contains(&dty);
    let Some(sdepth) = sdepth.filter(|_| raw || converts) else {
        notes.push((0x7_0000, "texture format"));
        return Err(drop(notes, Prepared::Nothing));
    };
    let src_id = texgen_format::desc_id::get(sf) as usize;
    let ssurf = surface(st, src_id, texgen_format::linear::get(sf) != 0);
    let Some((ssurf, sdesc)) = ssurf.zip(BufCfg::of_desc(src_id, st.desc[src_id] as u32)) else {
        let miss = Prepared::Log("sgi-cobalt-engine: draw outside the buffer's tiles");
        return Err(drop(notes, miss));
    };
    let src = BufCfg {
        flat: u32::from(ssurf.is_flat()),
        ..sdesc
    };

    let flags = XFER
        | if on(mode::COLOUR_TEST) { ALPHA } else { 0 }
        | if on(mode::BLEND) && !logic { BLEND } else { 0 }
        | if logic { LOGIC } else { 0 }
        | if on(mode::COLOUR_MASK) { MASK } else { 0 };
    let key = st.key[0];
    let reach = test_mask(color_test_mode::en_comp::get(key));
    let (lo, hi) = (corner(st.scissor[0]), corner(st.scissor[1]));
    let (ox, oy) = origin(st);
    // A flat host buffer is cut by nothing, so its draw has no scissor or window clip.
    let bounds = if flat {
        [0, 0, i64::MAX, i64::MAX]
    } else {
        let b = [lo.0 + ox, lo.1 + oy, hi.0 + ox, hi.1 + oy].map(i64::from);
        [b[0].max(0), b[1].max(0), b[2].min(EDGE), b[3].min(EDGE)]
    };
    let mut cfg = XferCfg {
        sid: src_id as u32,
        sflat: src.flat,
        sty,
        sbytes: sdepth.bytes() as u32,
        raw: u32::from(raw),
        dty,
        matrix_on: u32::from(matrix),
        bias: [q16(st.bias[0]) as i32, q16(st.bias[1]) as i32],
        m: [0; 20],
    };
    if matrix {
        for (m, w) in cfg.m.iter_mut().zip(&st.cmat) {
            *m = q16(*w) as i32;
        }
    }
    let mut clip = [[0; 4]; 5];
    let valid = if flat { 0 } else { st.clip[0] >> 27 };
    for (j, r) in clip.iter_mut().enumerate() {
        let (min, max) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
        *r = [min.0, min.1, max.0, max.1];
    }
    let slot = Slot {
        flags,
        bounds: [0, 0, EDGE as i32, EDGE as i32],
        clip_valid: valid,
        clip: if flat { [[0; 4]; 5] } else { clip },
        alpha: if flags & ALPHA != 0 {
            [color_test_mode::func::get(key), reach, st.key[1] & reach]
        } else {
            [0; 3]
        },
        blend: if flags & BLEND != 0 { st.blend } else { [0; 2] },
        logic: if flags & LOGIC != 0 {
            logic_op::op::get(st.logic)
        } else {
            0
        },
        cmask: if flags & MASK != 0 {
            colour_to_pixel(st.cmask, ddepth)
        } else {
            0
        },
        xf: cfg,
        ..Slot::default()
    };
    // The scissor is the slot's bounds on a tiled buffer.
    let slot = Slot {
        bounds: if flat {
            slot.bounds
        } else {
            bounds.map(|v| v as i32)
        },
        ..slot
    };
    Ok(Setup {
        slot,
        dst,
        flat,
        bounds,
        src,
        sbytes: cfg.sbytes,
        bias: [i64::from(cfg.bias[0]), i64::from(cfg.bias[1])],
        notes,
    })
}

/// The pages of the texels `s` (x then y, Q16 each end) can reach, and the
/// source descriptor: the interpolated coordinate stays between the corners'.
fn reads(st: &State, su: &Setup, q: [(i64, i64); 2], bbox: [i32; 4]) -> Reads {
    let tex = |v: i64, bias: i64| (v + bias) >> 16;
    let lo = [tex(q[0].0, su.bias[0]), tex(q[0].1, su.bias[1])];
    let hi = [tex(q[1].0, su.bias[0]), tex(q[1].1, su.bias[1])];
    let n = i64::from(su.sbytes);
    let mut out = Reads {
        pages: Vec::new(),
        descs: vec![(su.src.id as usize, su.src)],
        apart: false,
        reach: [lo[0], lo[1], hi[0], hi[1]],
    };
    if hi[0] >= 0 && hi[1] >= 0 {
        // A texel left of or above the source is skipped, so only the rest can be read.
        let (x0, y0) = (lo[0].max(0), lo[1].max(0));
        let last = |v: i64| v.min(i64::from(u32::MAX >> 4)) as u32;
        su.src.pages(
            &st.tlb,
            (last(x0) * n as u32, last(hi[0]) * n as u32 + n as u32 - 1),
            (last(y0), last(hi[1])),
            |slot, entry, pfn| out.pages.push((slot, entry, pfn)),
        );
    }
    // A flat destination's band rows overlap its box, so only tiled ones are told apart.
    let d = i64::from(su.dst.bpp);
    let [bx0, by0, bx1, by1] = bbox.map(i64::from);
    out.apart = su.dst.flat == 0
        && (hi[0] < 0
            || hi[1] < 0
            || super::raster::bytes_apart(
                &st.tlb,
                &su.dst,
                [bx0 * d, by0, (bx1 + 1) * d - 1, by1],
                &su.src,
                [lo[0].max(0) * n, lo[1].max(0), (hi[0] + 1) * n - 1, hi[1]],
            ));
    out
}

/// The pixels of `reach` the draw can touch, as the batch bins them: nothing,
/// or beyond the 4096 square grid the batch covers. A flat buffer's pixel past byte 2048 of its
/// row is binned where its memory is: `2048 / bpp` pixels left and a row down for each band.
fn grid(su: &Setup, reach: [i64; 4]) -> Result<[i32; 4], Skip> {
    let [x0, y0, x1, y1] = [
        reach[0].max(su.bounds[0]),
        reach[1].max(su.bounds[1]),
        reach[2].min(su.bounds[2]),
        reach[3].min(su.bounds[3]),
    ];
    if x0 > x1 || y0 > y1 {
        return Err(Skip::Nothing);
    }
    if x1 > EDGE || y1 > EDGE {
        return Err(Skip::Refuse(Why::XferEdge));
    }
    if !su.flat {
        return Ok([x0, y0, x1, y1].map(|v| v as i32));
    }
    let band = 2048 / i64::from(su.dst.bpp);
    let (b0, b1) = (x0 / band, x1 / band);
    if y1 + b1 > EDGE {
        return Err(Skip::Refuse(Why::XferEdge));
    }
    let (c0, c1) = if b0 == b1 {
        (x0 % band, x1 % band)
    } else {
        (0, band - 1)
    };
    Ok([c0, y0 + b0, c1, y1 + b1].map(|v| v as i32))
}

fn finish(st: &State, su: Setup, rec: Rec, reach: [i64; 4], q: [(i64, i64); 2]) -> Prepared {
    let bbox = match grid(&su, reach) {
        Ok(b) => b,
        Err(Skip::Refuse(why)) => return Prepared::Refuse(why),
        Err(Skip::Nothing) => return Prepared::Nothing.noted(su.notes),
        Err(Skip::Drop(p)) => return p,
    };
    let reads = reads(st, &su, q, bbox);
    Prepared::Draw(Box::new(Draw {
        rec,
        slot: su.slot,
        colour: Some(su.dst),
        depth: None,
        bbox,
        tex: None,
        reads: Some(reads),
    }))
    .noted(su.notes)
}

/// The CPU notes a line whose texel is at or past byte 2048 of a flat source
/// row, wherever the pixel lands, even off the buffer: the kernel only sees
/// the pixels it draws, so the note is made here, in the CPU's order.
fn note_wide_source(su: &Setup, a: &Vertex, b: &Vertex, n: i32) {
    if su.src.flat == 0 {
        return;
    }
    let at = |a: u32, b: u32, bias: i64, k: i32| {
        let (n, k) = (i64::from(n), i64::from(k));
        ((q16(a) * (n - k) + q16(b) * k).div_euclid(n) + bias) >> 16
    };
    let wide = |k: i32| {
        let (s, t) = (at(a[2], b[2], su.bias[0], k), at(a[3], b[3], su.bias[1], k));
        s >= 0 && t >= 0 && s * i64::from(su.sbytes) >= 2048
    };
    // The coordinate is monotone along the line, so the ends bound it.
    let ends = [0, n - 1].map(|k| at(a[2], b[2], su.bias[0], k) * i64::from(su.sbytes) >= 2048);
    if ends.contains(&true) && (0..n).any(wide) {
        crate::surface::note_wide_flat();
    }
}

/// A line of the transfer: a row of texels, the end pixel left out.
pub(super) fn line(st: &State, a: &Vertex, b: &Vertex) -> Prepared {
    let mut su = match setup(st) {
        Ok(s) => s,
        Err(Skip::Refuse(why)) => return Prepared::Refuse(why),
        Err(Skip::Nothing) => return Prepared::Nothing,
        Err(Skip::Drop(p)) => return p,
    };
    let ((x0, y0), (x1, y1)) = (xy(st, a), xy(st, b));
    let n = x1.abs_diff(x0).max(y1.abs_diff(y0));
    if n > MAX_LINE {
        su.notes.push((0x7_0001, "line over 8192 pixels"));
        return Prepared::Nothing.noted(su.notes);
    }
    if n == 0 {
        return Prepared::Nothing.noted(su.notes);
    }
    note_wide_source(&su, a, b, n as i32);
    let (qa, qb) = ([q16(a[2]), q16(a[3])], [q16(b[2]), q16(b[3])]);
    let rec = Rec {
        xy: [x0, y0, x1, y1, 0, 0],
        kind: 1,
        tex: [
            TexV {
                s: qa[0] as i32,
                t: qa[1] as i32,
                ..TexV::default()
            },
            TexV {
                s: qb[0] as i32,
                t: qb[1] as i32,
                ..TexV::default()
            },
            TexV::default(),
        ],
        ..Rec::default()
    };
    let reach = [
        x0.min(x1) as i64,
        y0.min(y1) as i64,
        x0.max(x1) as i64,
        y0.max(y1) as i64,
    ];
    let q = [
        (qa[0].min(qb[0]), qa[1].min(qb[1])),
        (qa[0].max(qb[0]), qa[1].max(qb[1])),
    ];
    finish(st, su, rec, reach, q)
}

fn ceil64(v: i64) -> i64 {
    -(-v).div_euclid(64)
}

/// A triangle, two of which copy a rectangle.
pub(super) fn triangle(st: &State, t: &[Vertex; 3]) -> Prepared {
    let mut su = match setup(st) {
        Ok(s) => s,
        Err(Skip::Refuse(why)) => return Prepared::Refuse(why),
        Err(Skip::Nothing) => return Prepared::Nothing,
        Err(Skip::Drop(p)) => return p,
    };
    let (ox, oy) = origin(st);
    let pts = t.map(|v| {
        Some((
            snap(f32::from_bits(v[0]), ox)?,
            snap(f32::from_bits(v[1]), oy)?,
        ))
    });
    let [Some(p0), Some(p1), Some(p2)] = pts else {
        return Prepared::Nothing.noted(su.notes);
    };
    let wide = |p: (i32, i32)| (i64::from(p.0), i64::from(p.1));
    let (p0, p1, p2) = (wide(p0), wide(p1), wide(p2));
    let area = (p1.0 - p0.0) * (p2.1 - p0.1) - (p1.1 - p0.1) * (p2.0 - p0.0);
    if area == 0 {
        return Prepared::Nothing.noted(su.notes);
    }
    let span = |a: i64, b: i64, c: i64| a.max(b).max(c) - a.min(b).min(c);
    if span(p0.0, p1.0, p2.0) > MAX_SIDE || span(p0.1, p1.1, p2.1) > MAX_SIDE {
        su.notes.push((0x7_0002, "triangle over 4096 pixels"));
        return Prepared::Nothing.noted(su.notes);
    }
    if area.abs() >= AREA_LIMIT {
        return Prepared::Refuse(Why::XferSize);
    }
    let (a, b, c) = if area > 0 { (0, 1, 2) } else { (0, 2, 1) };
    let pts = [p0, p1, p2];
    let q = t.map(|v| [q16(v[2]), q16(v[3])]);
    let vert = |i: usize| TexV {
        s: q[i][0] as i32,
        t: q[i][1] as i32,
        ..TexV::default()
    };
    let rec = Rec {
        xy: [a, b, c]
            .map(|i| [pts[i].0 as i32, pts[i].1 as i32])
            .concat()
            .try_into()
            .unwrap_or([0; 6]),
        area: [
            area.unsigned_abs() as u32,
            (area.unsigned_abs() >> 32) as u32,
        ],
        kind: 0,
        tex: [vert(a), vert(b), vert(c)],
        ..Rec::default()
    };
    let xs = [p0.0, p1.0, p2.0];
    let ys = [p0.1, p1.1, p2.1];
    let reach = [
        ceil64(xs.into_iter().min().unwrap_or(0)),
        ceil64(ys.into_iter().min().unwrap_or(0)),
        xs.into_iter().max().unwrap_or(0).div_euclid(64),
        ys.into_iter().max().unwrap_or(0).div_euclid(64),
    ];
    let range = |axis: usize| {
        (
            q.iter().map(|v| v[axis]).min().unwrap_or(0),
            q.iter().map(|v| v[axis]).max().unwrap_or(0),
        )
    };
    let (sx, sy) = (range(0), range(1));
    // The offset from a pixel to its texel, where every vertex has the same.
    let off = |axis: usize| {
        let d = |i: usize| q[i][axis] - [pts[i].0, pts[i].1][axis] * 1024;
        (d(0) == d(1) && d(1) == d(2)).then(|| (d(0) + su.bias[axis]) >> 16)
    };
    if let (Some(ox), Some(oy)) = (off(0), off(1)) {
        if let Some(p) = strips(st, &su, &rec, reach, (ox, oy)) {
            return p;
        }
    }
    finish(st, su, rec, reach, [(sx.0, sy.0), (sx.1, sy.1)])
}

/// A copy within one buffer whose texel is `off` from its pixel and whose source overlaps its
/// destination. The CPU reads each texel just before it stores a pixel, in row order, so a source
/// below (or, on one row, right of) its pixel is never one already stored: the copy is the same
/// as one that reads every texel first. Parallel tiles cannot do that in one batch, so it is
/// drawn in bands as tall (or wide) as the offset, each in a batch of its own after the one
/// before. A source above or left of its pixel reads what the walk has stored, which the tiles
/// do not keep: None, and the draw is refused.
fn strips(st: &State, su: &Setup, rec: &Rec, reach: [i64; 4], off: (i64, i64)) -> Option<Prepared> {
    let same = su.src.id == su.dst.id && su.src.flat == 0 && su.dst.flat == 0;
    let [gx0, gy0, gx1, gy1] = grid(su, reach).ok()?.map(i64::from);
    let (ox, oy) = off;
    let bytes = |x0: i64, y0: i64, x1: i64, y1: i64, n: i64| [x0 * n, y0, (x1 + 1) * n - 1, y1];
    let (d, n) = (i64::from(su.dst.bpp), i64::from(su.sbytes));
    let whole = super::raster::bytes_apart(
        &st.tlb,
        &su.dst,
        bytes(gx0, gy0, gx1, gy1, d),
        &su.src,
        bytes(gx0 + ox, gy0 + oy, gx1 + ox, gy1 + oy, n),
    );
    if !same || whole {
        return None;
    }
    // Rows when the source is below the pixel, columns on one row when it is right of it.
    let (rows, step) = match (oy, ox) {
        (oy, _) if oy > 0 => (true, oy),
        (0, ox) if ox > 0 && d == n => (false, ox),
        _ => return None,
    };
    let last = if rows { gy1 } else { gx1 };
    let mut band = Vec::new();
    let mut at = if rows { gy0 } else { gx0 };
    while at <= last {
        let end = (at + step - 1).min(last);
        let b = if rows {
            [gx0, at, gx1, end]
        } else {
            [at, gy0, end, gy1]
        };
        let mut one = su.clone();
        one.bounds = [
            one.bounds[0].max(b[0]),
            one.bounds[1].max(b[1]),
            one.bounds[2].min(b[2]),
            one.bounds[3].min(b[3]),
        ];
        one.slot.bounds = one.bounds.map(|v| v as i32);
        if !band.is_empty() {
            one.notes.clear();
        }
        let q = |x: i64, y: i64| ((x + ox) * 65536 - su.bias[0], (y + oy) * 65536 - su.bias[1]);
        band.push(finish(st, one, *rec, b, [q(b[0], b[1]), q(b[2], b[3])]));
        at = end + 1;
    }
    Some(Prepared::Many(band))
}
