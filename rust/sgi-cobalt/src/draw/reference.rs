// SPDX-License-Identifier: BSD-3-Clause
//! Test only: the 2D draws as they were before their allocations were bounded, and the tests that
//! hold the bounded draws to them (same bytes and log for every input the old ones finished).

use super::*;

/// `fill` as it was, with a row buffer as wide as the part.
fn old_fill<M: Memory>(
    st: &State,
    mem: &mut M,
    r: &Rect,
    cover: Option<&dyn Fn(i32, i32) -> bool>,
) {
    let Some(d) = dest(st, mem) else { return };
    let op = logic_op(st);
    let fg = foreground(st, d.depth);
    let bg = colour_to_pixel(st.background, d.depth);
    let stipple = st.mode & mode::POLY_STIPPLE != 0;
    let opaque = st.mode & mode::OPAQUE_STIPPLE != 0;
    let pattern = u64::from(st.poly_stipple[0]) | u64::from(st.poly_stipple[1]) << 32;
    let bpp = d.depth.bytes();
    for part in visible(st, r, d.surf.is_flat()) {
        let mut row = vec![0u8; part.width() * bpp];
        for y in part.y0..part.y1 {
            let Some(at) = (part.x0 as u32).checked_mul(bpp as u32) else {
                return fault(mem);
            };
            if (op.is_some() || (stipple && !opaque) || cover.is_some())
                && !read_span(mem, &d.surf, at, y as u32, &mut row)
            {
                return fault(mem);
            }
            for (i, px) in row.chunks_exact_mut(bpp).enumerate() {
                let x = part.x0 + i as i32;
                if cover.is_some_and(|c| !c(x, y)) {
                    continue;
                }
                let src = if stipple {
                    let bit = pattern >> (8 * (y & 7) + (x & 7)) & 1 != 0;
                    match (bit, opaque) {
                        (true, _) => fg,
                        (false, true) => bg,
                        (false, false) => continue,
                    }
                } else {
                    fg
                };
                d.depth
                    .store(combine(op, d.depth, src, d.depth.load(px)), px);
            }
            if !write_span(mem, &d.surf, at, y as u32, &row) {
                return fault(mem);
            }
        }
    }
}

/// `line` as it was: one step at a time from the first pixel in 32 bits, stopping after
/// `faults_max` faulting pixels where given one; the stipple shift masks its amount as release does.
fn old_line<M: Memory>(st: &State, mem: &mut M, v0: &Vertex, v1: &Vertex, faults_max: u32) {
    let Some(d) = dest(st, mem) else { return };
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    let fg = foreground(st, d.depth);
    let bg = colour_to_pixel(st.background, d.depth);
    let stipple = st.mode & mode::LINE_STIPPLE != 0;
    let opaque = st.mode & mode::OPAQUE_STIPPLE != 0;
    let len = ((st.line_repeat >> 8) & 0xff) + 1;
    let phase = st.line_repeat & 0xff;
    let (sx, sy) = (if x0 < x1 { 1 } else { -1 }, if y0 < y1 { 1 } else { -1 });
    let open = prim_mode::closed_line::get(st.prim) == 0;
    let x1 = if open && y0 == y1 && x0 != x1 {
        x1 - sx
    } else {
        x1
    };
    let (dx, dy) = ((x1 - x0).abs(), -(y1 - y0).abs());
    let (mut x, mut y, mut err, mut k) = (x0, y0, dx + dy, 0u32);
    let mut faults = 0;
    loop {
        let on = !stipple || st.line_pattern.wrapping_shr((phase + k) % len) & 1 != 0;
        if on {
            faults += u32::from(put_pixel(st, mem, x, y, fg));
        } else if opaque {
            faults += u32::from(put_pixel(st, mem, x, y, bg));
        }
        if faults >= faults_max || (x, y) == (x1, y1) {
            return;
        }
        let e2 = 2 * err;
        if e2 >= dy {
            err += dy;
            x += sx;
        }
        if e2 <= dx {
            err += dx;
            y += sy;
        }
        k += 1;
    }
}

/// `in_triangle` as it was, in plain 32-bit arithmetic that panics in debug where it wraps.
fn old_in_triangle(v0: (i32, i32), v1: (i32, i32), v2: (i32, i32), x: i32, y: i32) -> bool {
    let twice = |p: (i32, i32)| (2 * p.0, 2 * p.1);
    let cross = |p: (i32, i32), q: (i32, i32), r: (i32, i32)| {
        (q.0 - p.0) * (r.1 - p.1) - (q.1 - p.1) * (r.0 - p.0)
    };
    let (a, mut b, mut c) = (twice(v0), twice(v1), twice(v2));
    match cross(a, b, c) {
        0 => return false,
        n if n < 0 => std::mem::swap(&mut b, &mut c),
        _ => {}
    }
    let centre = (2 * x + 1, 2 * y + 1);
    [(a, b), (b, c), (c, a)].into_iter().all(|(from, to)| {
        let (dx, dy) = (to.0 - from.0, to.1 - from.1);
        match cross(from, to, centre) {
            n if n > 0 => true,
            0 => dy < 0 || (dy == 0 && dx > 0),
            _ => false,
        }
    })
}

mod harness {
    use super::*;
    use crate::regs::TLB_ENTRIES;
    use crate::rendering_engine::{color_format, logic_op as logic_reg, tlb_desc};
    use crate::surface::take_wide_flat;
    use std::sync::Arc;

    pub const RAM: usize = 1 << 18;
    pub const PAGES: u64 = (RAM / 4096) as u64;
    pub const DEST: usize = 2;
    pub const SRC: usize = 3;

    /// Guest memory in a vector: an address past it faults, as a physical address no RAM holds does.
    #[derive(Clone, PartialEq, Eq, Debug)]
    pub struct Mem {
        pub bytes: Vec<u8>,
        pub log: Vec<(LogKind, String)>,
    }

    impl Memory for Mem {
        fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
            let at = addr as usize;
            match self.bytes.get(at..at + buf.len()) {
                Some(b) => {
                    buf.copy_from_slice(b);
                    true
                }
                None => false,
            }
        }

        fn write(&mut self, addr: u64, data: &[u8]) -> bool {
            let at = addr as usize;
            match self.bytes.get_mut(at..at + data.len()) {
                Some(b) => {
                    b.copy_from_slice(data);
                    true
                }
                None => false,
            }
        }

        fn log(&mut self, kind: LogKind, msg: &str) {
            self.log.push((kind, msg.to_string()));
        }
    }

    pub struct Rng(pub u64);

    impl Rng {
        pub fn next(&mut self) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0
        }

        pub fn below(&mut self, n: u64) -> u64 {
            self.next() % n
        }

        pub fn range(&mut self, lo: i32, hi: i32) -> i32 {
            lo + self.below((hi - lo + 1) as u64) as i32
        }

        pub fn one_in(&mut self, n: u64) -> bool {
            self.below(n) == 0
        }
    }

    /// A tile table whose pages mostly lie in the vector and descriptor `id` over it, tiled with 1
    /// to 4 tiles a row or flat; sometimes its first slot is so late that later tiles have none.
    pub fn random_surface(g: &mut Rng, st: &mut State, id: usize) -> bool {
        let flat = g.one_in(3);
        let first = if g.one_in(4) {
            TLB_ENTRIES as u32 - 1 - g.below(6) as u32
        } else {
            g.below(40) as u32
        };
        let mut word = tlb_desc::offset::set(0, first);
        word = tlb_desc::tiles_per_row::set(word, 1 + g.below(4) as u32);
        word = tlb_desc::tile_width::set(word, g.below(2) as u32);
        word = tlb_desc::page_type::set(word, 0);
        st.desc[id] = u64::from(word);
        let tlb = Arc::make_mut(&mut st.tlb);
        for e in tlb.iter_mut() {
            *e = g.below(PAGES + PAGES / 5);
        }
        flat
    }

    /// The colour format word for descriptor `DEST` at depth field `depth` (0, 1, 2: 8, 16, 32 bits).
    pub fn dest_format(flat: bool, depth: u32) -> u32 {
        let mut f = color_format::desc_id::set(0, DEST as u32);
        f = color_format::buf_depth::set(f, depth);
        color_format::linear::set(f, u32::from(flat))
    }

    /// The modes, colours and window clips the fills and lines read.
    pub fn draw_state(g: &mut Rng, st: &mut State) {
        let mut m = 0;
        for bit in [
            mode::LOGIC_OP,
            mode::POLY_STIPPLE,
            mode::OPAQUE_STIPPLE,
            mode::LINE_STIPPLE,
        ] {
            if g.one_in(3) {
                m |= bit;
            }
        }
        st.mode = m;
        st.logic = logic_reg::op::set(0, g.below(16) as u32);
        st.colour = g.next() as u32;
        st.background = g.next() as u32;
        st.poly_stipple = [g.next() as u32, g.next() as u32];
        // Window rectangles, in a third of the draws: corners are y << 16 | x, inclusive.
        if g.one_in(3) {
            let mut enable = 0;
            for j in 0..5 {
                if g.one_in(2) {
                    enable |= 1 << j;
                }
                let (x0, y0) = (g.range(-6, 60), g.range(-6, 40));
                let (x1, y1) = (x0 + g.range(0, 60), y0 + g.range(0, 40));
                let word = |x: i32, y: i32| (y as u16 as u32) << 16 | x as u16 as u32;
                st.clip[1 + 2 * j] = word(x0, y0);
                st.clip[2 + 2 * j] = word(x1, y1);
            }
            st.clip[0] = enable << 27;
        }
    }

    pub fn memory(g: &mut Rng) -> Mem {
        Mem {
            bytes: (0..RAM).map(|_| g.next() as u8).collect(),
            log: Vec::new(),
        }
    }

    /// Run `old` and `new` on copies of the same memory: the bytes, the log and the note of a flat
    /// row run wide must agree. Returns what happened: bytes written, a fault logged, a wide note.
    pub fn same(
        what: &str,
        st: &State,
        mem: &Mem,
        old: impl FnOnce(&State, &mut Mem),
        new: impl FnOnce(&State, &mut Mem),
    ) -> Seen {
        let (mut a, mut b) = (mem.clone(), mem.clone());
        take_wide_flat();
        old(st, &mut a);
        let wide_old = take_wide_flat();
        new(st, &mut b);
        let wide_new = take_wide_flat();
        assert!(a.bytes == b.bytes, "{what}: memory differs");
        assert_eq!(a.log, b.log, "{what}: log differs");
        assert_eq!(wide_old, wide_new, "{what}: the wide-row note differs");
        Seen {
            wrote: a.bytes != mem.bytes,
            logged: !a.log.is_empty(),
            wide: wide_old,
        }
    }

    /// What one compared draw did, to count that every kind of draw was compared.
    #[derive(Default, Clone, Copy, Debug)]
    pub struct Seen {
        pub wrote: bool,
        pub logged: bool,
        pub wide: bool,
    }

    #[derive(Default, Debug)]
    pub struct Tally {
        pub draws: u32,
        pub wrote: u32,
        pub logged: u32,
        /// Wrote some and then faulted: the prefix of a row that ran out of tiles.
        pub partial: u32,
        pub wide: u32,
    }

    impl Tally {
        pub fn add(&mut self, s: Seen) {
            self.draws += 1;
            self.wrote += u32::from(s.wrote);
            self.logged += u32::from(s.logged);
            self.partial += u32::from(s.wrote && s.logged);
            self.wide += u32::from(s.wide);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::harness::*;
    use super::*;
    use crate::rendering_engine::{logic_op as logic_reg, texgen_format, texgen_mode, tlb_desc};
    use crate::surface::take_wide_flat;
    use std::sync::Arc;

    /// A random fill: a rectangle (often cut by the origin, the window rectangles or the surface's
    /// tiles), a depth, modes and a cover, drawn by `fill_in` and by the old `fill`.
    fn random_fills(seed: u64, runs: u32, row_max: impl Fn(&mut Rng) -> usize) -> Tally {
        let mut g = Rng(seed);
        let mut tally = Tally::default();
        let mem = memory(&mut g);
        for n in 0..runs {
            let mut st = State::new();
            let flat = random_surface(&mut g, &mut st, DEST);
            let depth = g.below(3) as u32;
            st.colour_fmt = dest_format(flat, depth);
            draw_state(&mut g, &mut st);
            // A flat row can run past byte 2048, which is a note of its own.
            let (reach, span) = if flat && g.one_in(2) {
                (600, 700)
            } else {
                (60, 100)
            };
            let x0 = g.range(-12, reach);
            let y0 = g.range(-5, 40);
            let r = Rect {
                x0,
                y0,
                x1: x0 + g.range(1, span),
                y1: y0 + g.range(1, 40),
            };
            let (k, m) = (g.range(1, 9), g.range(2, 7));
            let cover = |x: i32, y: i32| (x * k + y * 3) % m != 0;
            let cover: Option<&dyn Fn(i32, i32) -> bool> = g.one_in(4).then_some(&cover);
            let limit = row_max(&mut g);
            let tile = if g.one_in(4) {
                let (a, b) = (g.range(-3, 30), g.range(-3, 20));
                [a, b, a + g.range(0, 70), b + g.range(0, 30)].map(i64::from)
            } else {
                crate::draw3d::tile_clip()
            };
            let what =
                format!("fill {n} seed {seed:#x} {r:?} depth {depth} flat {flat} limit {limit}");
            let wrote = crate::draw3d::with_clip(tile, || {
                same(
                    &what,
                    &st,
                    &mem,
                    |st, m| old_fill(st, m, &r, cover),
                    |st, m| fill_in(st, m, &r, cover, limit),
                )
            });
            tally.add(wrote);
        }
        tally
    }

    #[test]
    fn a_fill_leaves_the_bytes_and_the_log_the_unbounded_fill_does() {
        let t = random_fills(0x2545_f491_4f6c_dd1d, 6000, |_| ROW_MAX);
        // Every kind of draw must happen, or the comparison proves little.
        eprintln!("{t:?}");
        assert!(
            t.wrote > 2000 && t.logged > 500 && t.partial > 100 && t.wide > 50,
            "{t:?}"
        );
    }

    #[test]
    fn a_fill_held_in_pieces_leaves_what_the_whole_row_does() {
        // Rows of one to many pieces, cut mid-run and across tile seams, stored or read first.
        for seed in [1u64, 2, 3] {
            let t = random_fills(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15), 3000, |g| {
                [4, 7, 16, 100, 301][g.below(5) as usize]
            });
            assert!(t.wrote > 1000 && t.partial > 400 && t.wide > 30, "{t:?}");
        }
    }

    /// Every tile of a flat buffer on one page: a row read first and then stored in pieces would
    /// read what an earlier piece stored, so a read-first row must be read whole before any store.
    #[test]
    fn a_read_first_row_over_tiles_on_one_page_is_read_before_it_is_stored() {
        let mut g = Rng(0x1234_5678_9abc_def1);
        let mem = memory(&mut g);
        let mut differs = 0;
        for n in 0..400 {
            let mut st = State::new();
            // 4 KiB tiles from slot 0, every slot on page 3, rows read as a flat run.
            st.desc[DEST] = 0;
            Arc::make_mut(&mut st.tlb).fill(3);
            st.colour_fmt = dest_format(true, 2);
            st.mode = mode::LOGIC_OP;
            st.logic = logic_reg::op::set(0, 6);
            st.colour = g.next() as u32;
            let r = Rect {
                x0: g.range(0, 40),
                y0: g.range(0, 5),
                x1: 0,
                y1: 0,
            };
            // One row: with more, the same bytes are stored by rows two apart and cancel.
            let r = Rect {
                x1: r.x0 + g.range(1, 3000),
                y1: r.y0 + 1,
                ..r
            };
            let limit = [8, 64, 1000][g.below(3) as usize];
            let seen = same(
                &format!("aliased {n} {r:?}"),
                &st,
                &mem,
                |st, m| old_fill(st, m, &r, None),
                |st, m| fill_in(st, m, &r, None, limit),
            );
            differs += u32::from(seen.wrote);
        }
        assert!(differs > 380, "{differs}");
    }

    /// A tile longer than the row's tail, the last page of memory: reading the whole run instead
    /// of the bytes asked runs off the end of memory and faults.
    #[test]
    fn a_wide_row_read_stops_at_its_end_inside_a_longer_run() {
        let mut g = Rng(0x0123_4567_89ab_cdef);
        let mem = memory(&mut g);
        for width in [300, 500, 1000] {
            let mut st = State::new();
            // Flat, 64 KiB tiles, every slot on the last 4 KiB page of memory.
            st.desc[DEST] = u64::from(tlb_desc::page_size::set(0, 2));
            Arc::make_mut(&mut st.tlb).fill(PAGES - 1);
            st.colour_fmt = dest_format(true, 2);
            st.mode = mode::LOGIC_OP;
            st.logic = logic_reg::op::set(0, 6);
            st.colour = 0x5a5a_5a5a;
            let r = Rect {
                x0: 0,
                y0: 0,
                x1: width,
                y1: 1,
            };
            let seen = same(
                &format!("long run {width}"),
                &st,
                &mem,
                |st, m| old_fill(st, m, &r, None),
                |st, m| fill_in(st, m, &r, None, 8),
            );
            assert!(seen.wrote && !seen.logged, "{width}: {seen:?}");
        }
    }

    /// A random textured rectangle `r` of the screen: a copy, stretch, pattern fill or glyph, plain
    /// or under a logic operation, colour key or blend, from a source surface of its own.
    fn random_textured(g: &mut Rng, st: &mut State, r: &Rect) -> [Vertex; 4] {
        let flat = random_surface(g, st, DEST);
        let src_flat = random_surface(g, st, SRC);
        let depth = g.below(3) as u32;
        let kind = [0, 2, 4, crate::regs::TYPE_GLYPH][g.below(4) as usize];
        let sdepth = if kind == crate::regs::TYPE_GLYPH && g.one_in(2) {
            g.below(3) as u32
        } else {
            depth
        };
        st.colour_fmt = dest_format(flat, depth);
        let mut f = texgen_format::linear::set(0, u32::from(src_flat));
        f = texgen_format::tex_type::set(f, kind);
        f = texgen_format::buf_depth::set(f, sdepth);
        st.tex_param[0] = texgen_format::desc_id::set(f, SRC as u32);
        let map = texgen_mode::map_width::set(0, g.below(5) as u32);
        st.tex_param[1] = texgen_mode::map_height::set(map, g.below(5) as u32);
        draw_state(g, st);
        st.mode &= !mode::LINE_STIPPLE;
        st.mode |= mode::TEXTURE;
        for bit in [
            mode::PIXEL_XFER,
            mode::PIXEL_XFER,
            mode::COLOUR_TEST,
            mode::BLEND,
        ] {
            if g.one_in(3) {
                st.mode |= bit;
            }
        }
        st.key = [g.next() as u32, g.next() as u32];
        st.blend = [g.next() as u32, g.next() as u32];
        st.bias = [0.5f32.to_bits(), (g.below(3) as f32 * 0.25).to_bits()];
        // Texel coordinates: a 1:1 copy, a stretch or a squeeze, from near the corner of the source.
        let far = if src_flat && g.one_in(2) { 600 } else { 0 };
        let (sx, sy) = ((g.range(-3, 30) + far) as f32, g.range(-3, 30) as f32);
        let scale = [1.0, 1.0, 0.5, 2.0, 0.0][g.below(5) as usize];
        let (w, h) = ((r.x1 - r.x0) as f32, (r.y1 - r.y0) as f32);
        let s = [sx, sx + w * scale];
        let t = [sy, sy + h * scale];
        let v = |x: i32, y: i32, s: f32, t: f32| {
            [
                (x as f32).to_bits(),
                (y as f32).to_bits(),
                s.to_bits(),
                t.to_bits(),
            ]
        };
        [
            v(r.x0, r.y0, s[0], t[0]),
            v(r.x1, r.y0, s[1], t[0]),
            v(r.x1, r.y1, s[1], t[1]),
            v(r.x0, r.y1, s[0], t[1]),
        ]
    }

    #[test]
    fn a_textured_rectangle_is_drawn_as_before_up_to_the_texel_limit_and_noted_beyond_it() {
        let mut g = Rng(0x7f4a_7c15_9e37_79b9);
        let (mut drawn, mut refused, mut wrote, mut faulted, mut wide) = (0, 0, 0, 0, 0);
        let mem = memory(&mut g);
        for n in 0..4000 {
            let mut st = State::new();
            let x0 = g.range(-12, 60);
            let y0 = g.range(-5, 40);
            let r = Rect {
                x0,
                y0,
                x1: x0 + g.range(1, 70),
                y1: y0 + g.range(1, 40),
            };
            let q = random_textured(&mut g, &mut st, &r);
            let area = (r.width() * (r.y1 - r.y0) as usize) as u64;
            let limit = [area, area - 1, area + 1, 1 << 26][g.below(4) as usize];
            let (mut old, mut new) = (mem.clone(), mem.clone());
            take_wide_flat();
            draw_textured(&st, &mut old, &r, &q);
            let wide_old = take_wide_flat();
            let skipped = textured_in(&st, &mut new, &r, &q, limit);
            let wide_new = take_wide_flat();
            if area <= limit {
                drawn += 1;
                assert!(skipped.is_none(), "{n}");
                assert!(old.bytes == new.bytes, "{n}: memory differs {r:?}");
                assert_eq!((&old.log, wide_old), (&new.log, wide_new), "{n}");
                wrote += u32::from(old.bytes != mem.bytes);
                faulted += u32::from(!old.log.is_empty());
                wide += u32::from(wide_old);
            } else {
                refused += 1;
                assert_eq!(skipped, Some(TEXTURED_HUGE), "{n}");
                assert!(new == mem && !wide_new, "{n}: a refused draw left a trace");
            }
        }
        assert!(
            drawn > 2500 && refused > 800 && wrote > 1000 && faulted > 500 && wide > 20,
            "{drawn} {refused} {wrote} {faulted} {wide}"
        );
    }

    #[test]
    fn the_closed_form_of_a_line_is_where_stepping_arrives() {
        let mut g = Rng(0x2c1b_3c6d_5851_f42d);
        let mut pairs: Vec<(i64, i64)> = (0..=24)
            .flat_map(|a| (0..=24).map(move |b| (a, b)))
            .collect();
        pairs.extend((0..3000).map(|_| (g.range(0, 5000).into(), g.range(0, 5000).into())));
        pairs.extend([
            (7, 0),
            (0, 7),
            (1000, 999),
            (999, 1000),
            (4999, 2500),
            (2500, 4999),
        ]);
        for (a, b) in pairs {
            let (mut x, mut y, mut err) = (0i64, 0i64, a - b);
            for n in 0..=a.max(b) {
                assert_eq!(line_at(a, b, n), (x, y, err), "a {a} b {b} n {n}");
                if n == a.max(b) {
                    // Only the last step ends on the last pixel.
                    assert_eq!((x, y), (a, b), "a {a} b {b}");
                }
                let e2 = 2 * err;
                if e2 >= -b {
                    err -= b;
                    x += 1;
                }
                if e2 <= a {
                    err += a;
                    y += 1;
                }
            }
        }
    }

    /// A random line near the surfaces' pixels, in every mode a line reads: stipple, opaque
    /// background, logic operation, open or closed, window rectangles, tile.
    fn random_line(g: &mut Rng, st: &mut State, far: i32) -> [Vertex; 2] {
        let flat = random_surface(g, st, DEST);
        st.colour_fmt = dest_format(flat, g.below(3) as u32);
        draw_state(g, st);
        st.line_pattern = g.next() as u32;
        st.line_repeat = g.next() as u32 & 0xffff;
        st.prim = prim_mode::closed_line::set(0, g.below(2) as u32);
        let span = if flat && g.one_in(3) { far } else { 90 };
        let mut c = || (g.range(-30, span) as f32).to_bits();
        let (a, b) = ([c(), c(), 0, 0], [c(), c(), 0, 0]);
        [a, b]
    }

    fn random_lines(seed: u64, runs: u32, faults_max: u32) -> Tally {
        let mut g = Rng(seed);
        let mut tally = Tally::default();
        let mem = memory(&mut g);
        for n in 0..runs {
            let mut st = State::new();
            let [a, mut b] = random_line(&mut g, &mut st, 900);
            // Some lines are horizontal or vertical or a point, where the cases differ.
            match g.below(6) {
                0 => b[1] = a[1],
                1 => b[0] = a[0],
                2 => b = a,
                _ => {}
            }
            let tile = if g.one_in(4) {
                let (x, y) = (g.range(-3, 30), g.range(-3, 20));
                [x, y, x + g.range(0, 70), y + g.range(0, 30)].map(i64::from)
            } else {
                crate::draw3d::tile_clip()
            };
            let what = format!("line {n} seed {seed:#x} {a:?} {b:?} cap {faults_max}");
            let seen = crate::draw3d::with_clip(tile, || {
                same(
                    &what,
                    &st,
                    &mem,
                    |st, m| old_line(st, m, &a, &b, faults_max),
                    |st, m| {
                        line_in(st, m, &a, &b, faults_max);
                    },
                )
            });
            tally.add(seen);
        }
        tally
    }

    #[test]
    fn a_line_leaves_the_bytes_and_the_log_the_stepping_loop_does() {
        let t = random_lines(0x5851_f42d_4c95_7f2d, 8000, u32::MAX);
        assert!(
            t.wrote > 2500 && t.logged > 1500 && t.partial > 800 && t.wide > 80,
            "{t:?}"
        );
    }

    #[test]
    fn a_line_stops_after_the_faults_it_is_allowed_where_the_stepping_loop_goes_on() {
        for cap in [1, 2, 5, 40] {
            let t = random_lines(0x1405_7b7e_f767_814f ^ u64::from(cap), 3000, cap);
            assert!(t.logged > 800 && t.partial > 300, "{cap} {t:?}");
        }
    }

    #[test]
    fn the_wrapping_triangle_test_is_the_old_one_where_that_did_not_wrap() {
        let mut g = Rng(0x6a09_e667_f3bc_c908);
        let mut inside = 0;
        for _ in 0..200_000 {
            let mut p = || (g.range(-4000, 4000), g.range(-4000, 4000));
            let (a, b, c) = (p(), p(), p());
            let (x, y) = (g.range(-4000, 4000), g.range(-4000, 4000));
            let want = old_in_triangle(a, b, c, x, y);
            assert_eq!(
                in_triangle(a, b, c, x, y),
                want,
                "{a:?} {b:?} {c:?} {x} {y}"
            );
            inside += u32::from(want);
        }
        assert!(inside > 10_000, "{inside}");
        // Vertices at the ends of the range wrap, which panicked in debug.
        let far = [i32::MIN, i32::MAX, 0, -1];
        for &a in &far {
            for &b in &far {
                in_triangle((a, b), (b, a), (a, a), b, a);
            }
        }
    }
}
