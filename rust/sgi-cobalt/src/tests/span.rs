// SPDX-License-Identifier: BSD-3-Clause
//! The borrowed-span path stores the words, and reports the dirty pages, the
//! bus path does: scenes and random draws run both ways and compared.

use std::collections::BTreeSet;
use std::ops::Range;
use std::sync::{Arc, Mutex};

use sgi_engine::{HostMem, MemFault, Swap};

use super::*;
use crate::span::{GuestRam, Span, Windows};

/// How the test host lends RAM: spans end at multiples of `section`, none at
/// all when it is 0, and addresses in `mmio` are reachable by the bus only.
#[derive(Clone, Default)]
pub(super) struct Lend {
    section: usize,
    mmio: Range<u64>,
}

impl Lend {
    pub(super) fn new(section: usize) -> Lend {
        Lend {
            section,
            mmio: 0..0,
        }
    }
}

/// What the host saw the engine do.
#[derive(Default)]
pub(super) struct Seen {
    /// Guest pages stored to, by either path.
    pub(super) dirty: BTreeSet<u64>,
    /// Stores that reached the MMIO range.
    mmio: Vec<(u64, Vec<u8>)>,
    bus_ops: usize,
    spans: usize,
    open: isize,
}

/// Host memory over a test's byte vector.
pub(super) struct HostRam {
    ptr: *mut u8,
    len: usize,
    lend: Lend,
    seen: Arc<Mutex<Seen>>,
}

// SAFETY: a test owns the vector and runs one engine call at a time.
unsafe impl Send for HostRam {}
unsafe impl Sync for HostRam {}

impl HostRam {
    /// Takes the `Vec`, not a slice: a slice borrow would invalidate the spans already lent.
    pub(super) fn over(bytes: &mut Vec<u8>, lend: &Lend, seen: &Arc<Mutex<Seen>>) -> HostRam {
        HostRam {
            ptr: bytes.as_mut_ptr(),
            len: bytes.len(),
            lend: lend.clone(),
            seen: seen.clone(),
        }
    }

    fn mark(&self, addr: u64, n: usize) {
        if n > 0 {
            let mut s = self.seen.lock().unwrap();
            s.dirty.extend(addr / 4096..=(addr + n as u64 - 1) / 4096);
        }
    }
}

impl HostMem for HostRam {
    fn ram_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        self.bus_read(addr, out, swap)
    }

    fn ram_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        self.bus_write(addr, data, swap)
    }

    fn bus_read(&self, addr: u64, out: &mut [u8], _: Swap) -> Result<(), MemFault> {
        let mut s = self.seen.lock().unwrap();
        s.bus_ops += 1;
        assert_eq!(s.open, 0, "a span stayed open across a bus access");
        for (i, b) in out.iter_mut().enumerate() {
            let a = addr + i as u64;
            *b = if self.lend.mmio.contains(&a) {
                0xa5
            } else if (a as usize) < self.len {
                // SAFETY: in range; the test's vector.
                unsafe { *self.ptr.add(a as usize) }
            } else {
                return Err(MemFault);
            };
        }
        Ok(())
    }

    fn bus_write(&self, addr: u64, data: &[u8], _: Swap) -> Result<(), MemFault> {
        {
            let mut s = self.seen.lock().unwrap();
            s.bus_ops += 1;
            assert_eq!(s.open, 0, "a span stayed open across a bus access");
        }
        for (i, b) in data.iter().enumerate() {
            let a = addr + i as u64;
            if self.lend.mmio.contains(&a) {
                self.seen.lock().unwrap().mmio.push((a, vec![*b]));
            } else if (a as usize) < self.len {
                // SAFETY: in range; the test's vector.
                unsafe { *self.ptr.add(a as usize) = *b };
                self.mark(a, 1);
            } else {
                return Err(MemFault);
            }
        }
        Ok(())
    }
}

impl GuestRam for HostRam {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        let l = &self.lend;
        if l.section == 0 || addr as usize >= self.len || l.mmio.contains(&addr) {
            return None;
        }
        let mut n = len.min(l.section - addr as usize % l.section);
        n = n.min(self.len - addr as usize);
        if l.mmio.start > addr {
            n = n.min((l.mmio.start - addr) as usize);
        }
        let mut s = self.seen.lock().unwrap();
        s.spans += 1;
        s.open += 1;
        // SAFETY: in range of the test's vector, which outlives the span.
        Some(unsafe { Span::new(self.ptr.add(addr as usize), n, addr as usize) })
    }

    fn dirty(&self, span: &Span, off: usize, len: usize) {
        self.mark((span.token() + off) as u64, len);
    }

    fn unmap(&self, _: Span) {
        self.seen.lock().unwrap().open -= 1;
    }
}

/// A rig over a vector `size` bytes long, to try the spans on their own.
fn small(size: usize, lend: Lend) -> (Vec<u8>, Lend, Arc<Mutex<Seen>>) {
    (vec![0; size], lend, Arc::default())
}

#[test]
fn spans_are_borrowed_once_and_indexed_after() {
    let (mut v, lend, seen) = small(1 << 16, Lend::new(1 << 16));
    v[100..104].copy_from_slice(&[1, 2, 3, 4]);
    let h = HostRam::over(&mut v, &lend, &seen);
    let mut w = Windows::new();
    let mut b = [0u8; 4];
    for _ in 0..50 {
        assert!(w.read(&h, 100, &mut b));
        assert!(w.write(&h, 200, &b));
    }
    assert_eq!(b, [1, 2, 3, 4]);
    w.close(&h);
    let s = seen.lock().unwrap();
    assert_eq!((s.spans, s.open, s.bus_ops), (1, 0, 0));
    assert_eq!(s.dirty.iter().collect::<Vec<_>>(), [&0]);
    assert_eq!(&v[200..204], &[1, 2, 3, 4]);
}

#[test]
fn runs_of_one_page_are_written_in_one_borrow_and_only_they_are_reported() {
    let runs = [(0, 2), (100, 101), (3000, 3004)];
    for span in [1 << 20, 0x800] {
        let (mut v, lend, seen) = small(1 << 20, Lend::new(1 << 20));
        v.fill(7);
        let h = HostRam::over(&mut v, &lend, &seen);
        let mut w = Windows::sized(span, 4);
        assert!(w.write_runs(&h, 0x3000, &[9; 4096], &runs));
        // Runs that start inside an open span and end past it are written, not cut short.
        assert!(w.write_runs(&h, 0x3000, &[5; 4096], &[(1900, 1910), (2040, 2060)]));
        w.close(&h);
        drop(h);
        let at = |i: usize| v[0x3000 + i];
        assert_eq!(
            [at(0), at(1), at(2), at(99), at(100), at(101)],
            [9, 9, 7, 7, 9, 7]
        );
        assert_eq!([at(2999), at(3000), at(3003), at(3004)], [7, 9, 9, 7]);
        assert_eq!([at(1899), at(1900), at(1909), at(1910)], [7, 5, 5, 7]);
        assert_eq!([at(2039), at(2040), at(2059), at(2060)], [7, 5, 5, 7]);
        let s = seen.lock().unwrap();
        // One span holds the runs of the long case; the short one is written run by run.
        assert_eq!(s.bus_ops, 0);
        assert!(span <= 0x800 || s.spans == 1, "{} spans", s.spans);
        assert_eq!(s.dirty.iter().collect::<Vec<_>>(), [&3]);
    }
}

#[test]
fn an_access_across_the_end_of_a_span_continues_in_the_next() {
    let (mut v, lend, seen) = small(1 << 16, Lend::new(1000));
    let h = HostRam::over(&mut v, &lend, &seen);
    let mut w = Windows::sized(300, 2);
    let data: Vec<u8> = (0..700).map(|i| i as u8).collect();
    assert!(w.write(&h, 250, &data));
    let mut back = vec![0; 700];
    assert!(w.read(&h, 250, &mut back));
    assert_eq!(back, data);
    w.close(&h);
    drop(h);
    assert_eq!(&v[250..950], &data[..]);
    assert_eq!(seen.lock().unwrap().bus_ops, 0);
}

#[test]
fn written_pages_are_reported_exactly_when_a_span_is_evicted_or_closed() {
    let (mut v, lend, seen) = small(1 << 20, Lend::new(1 << 20));
    let h = HostRam::over(&mut v, &lend, &seen);
    let mut w = Windows::sized(0x4000, 2);
    // A store across a page boundary, one in the middle of another page.
    assert!(w.write(&h, 0xffe, &[1, 2, 3, 4]));
    assert!(w.write(&h, 0x2800, &[9]));
    // A read dirties nothing.
    assert!(w.read(&h, 0x3000, &mut [0; 8]));
    assert!(seen.lock().unwrap().dirty.is_empty());
    // Two more spans push the first out: its pages are reported then.
    assert!(w.write(&h, 0x10_0000 - 8, &[7; 4]));
    assert!(w.write(&h, 0x8_0000, &[8]));
    assert_eq!(
        seen.lock()
            .unwrap()
            .dirty
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        [0, 1, 2]
    );
    w.close(&h);
    assert_eq!(
        seen.lock()
            .unwrap()
            .dirty
            .iter()
            .copied()
            .collect::<Vec<_>>(),
        [0, 1, 2, 0x80, 0xff]
    );
}

#[test]
fn the_bus_serves_what_is_not_lent_and_nothing_stays_borrowed_across_it() {
    let lend = Lend {
        section: 1 << 16,
        mmio: 0x2000..0x3000,
    };
    let (mut v, lend, seen) = small(1 << 16, lend);
    let h = HostRam::over(&mut v, &lend, &seen);
    let mut w = Windows::new();
    assert!(w.write(&h, 0x100, &[5; 8]));
    // MMIO answers by the bus; the store before it is reported first.
    let mut b = [0u8; 4];
    assert!(w.read(&h, 0x2000, &mut b));
    assert_eq!(b, [0xa5; 4]);
    assert!(w.write(&h, 0x2004, &[6, 7]));
    assert_eq!(
        seen.lock().unwrap().mmio,
        [(0x2004, vec![6]), (0x2005, vec![7])]
    );
    assert_eq!(seen.lock().unwrap().dirty.len(), 1);
    // An access that starts in RAM and runs into MMIO is split.
    assert!(w.write(&h, 0x1ffe, &[1, 2, 3, 4]));
    assert_eq!(&v[0x1ffe..0x2000], &[1, 2]);
    // And one that runs off the end of memory fails after the part that is there.
    let h = HostRam::over(&mut v, &lend, &seen);
    assert!(!w.write(&h, 0xfffe, &[1, 2, 3, 4]));
    w.close(&h);
    drop(h);
    assert_eq!(&v[0xfffe..], &[1, 2]);
    assert_eq!(seen.lock().unwrap().open, 0);
}

type Scene<'a> = &'a dyn Fn(&mut Rig);

/// One run of a scene on a rig with the given way of reaching RAM.
pub(super) fn run(scene: &dyn Fn(&mut Rig), lend: Lend, windows: Windows) -> Rig {
    let mut r = Rig::lent(false, lend, windows);
    scene(&mut r);
    r.ram.finish();
    r
}

pub(super) fn words(r: &mut Rig) -> Vec<u32> {
    let mut w = vec![0; STATE_WORDS];
    r.e.export(&mut w);
    w
}

/// The first byte where two memories differ.
pub(super) fn first_difference(a: &[u8], b: &[u8]) -> Option<usize> {
    a.iter().zip(b).position(|(x, y)| x != y)
}

/// Run `scene` over the bus alone and over each way of lending RAM, and
/// require every stored word, the engine's state, its log and the pages and
/// MMIO stores the host saw to match.
fn same_both_ways(name: &str, scene: &dyn Fn(&mut Rig)) {
    same_with(name, scene, Lend::new(0));
}

fn same_with(name: &str, scene: &dyn Fn(&mut Rig), base: Lend) {
    // The pool's lender maps every byte as RAM, so the runs over MMIO would differ by design.
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    let mmio = base.mmio.clone();
    let mut bus = run(scene, base, Windows::new());
    assert_eq!(
        bus.ram.seen.lock().unwrap().spans,
        0,
        "{name}: the bus run borrowed"
    );
    for (how, section, windows) in [
        ("one span", 1 << 24, Windows::new()),
        ("cut at 8 KB", 8192, Windows::sized(16384, 4)),
        ("cut at 1000", 1000, Windows::sized(300, 2)),
    ] {
        let lend = Lend {
            section,
            mmio: mmio.clone(),
        };
        let mut r = run(scene, lend, windows);
        let what = format!("{name}, {how}");
        assert_eq!(
            first_difference(&bus.ram.bytes, &r.ram.bytes),
            None,
            "{what}"
        );
        assert_eq!(words(&mut bus), words(&mut r), "{what}: engine state");
        assert_eq!(bus.ram.log, r.ram.log, "{what}: log");
        let (a, b) = (bus.ram.seen.lock().unwrap(), r.ram.seen.lock().unwrap());
        assert_eq!(a.dirty, b.dirty, "{what}: dirty pages");
        assert_eq!(a.mmio, b.mmio, "{what}: MMIO stores");
        assert_eq!(b.open, 0, "{what}: spans left open");
        if a.bus_ops > 0 {
            assert!(b.spans > 0, "{what}: nothing was borrowed");
            assert_eq!(b.bus_ops, 0, "{what}: the bus served RAM");
        }
    }
}

fn some_nonzero(r: &Rig, range: Range<usize>) -> usize {
    r.ram.bytes[range].iter().filter(|b| **b != 0).count()
}

fn textured_quad(r: &mut Rig) {
    texture::texture4(r);
    for (filter, wrap) in [(0, 0), (1, 0), (1, 1), (1, 2)] {
        let tex = texture::tex_words(filter, filter, wrap, 2, 0, 0x1122_3344);
        let (a, b) = ([0.0, 0.0, -0.5], [1.5, 1.5, 1.5]);
        // One quad is two triangles.
        for (x, y) in [(0.0, 0.0), (40.0, 40.0)] {
            let off = |v: [[f32; 5]; 3]| v.map(|[vx, vy, s, t, w]| [vx + x, vy + y, s, t, w]);
            texture::draw(
                r,
                tex,
                texture::REPLACE,
                false,
                texture::WHITE,
                off(texture::tri(a, 0.4, [1.0; 3])),
            );
            texture::draw(
                r,
                tex,
                texture::REPLACE,
                false,
                texture::WHITE,
                off(texture::tri(b, 0.9, [1.0; 3])),
            );
        }
    }
}

/// A host buffer to the screen, then the screen back into a flat buffer by textured lines.
fn transfer(r: &mut Rig) {
    xfer::host_buffer(r);
    let host: Vec<u8> = (0..4096).map(|i| (i * 7 + 3) as u8).collect();
    xfer::put_host(r, 0, &host);
    r.run(&xfer::xfer(
        FMT32 | FRONT,
        xfer::host_tex(5, 2),
        0,
        &[],
        &[
            [4, 36, 1, 0, 32, 0],
            [4, 36, 2, 0, 32, 1],
            [200, 232, 3, 0, 32, 2],
        ],
    ));
    // Read the screen back into the flat buffer a row at a time.
    let lines = [[4, 36, 4, 36], [200, 232, 200, 232]];
    r.run(&texel_lines(FMT32, FMT32, &lines));
}

fn flat_readback(r: &mut Rig) {
    xfer::host_buffer(r);
    for y in 0..6u64 {
        for x in 0..40u64 {
            r.put(1, 4 + x, 20 + y, (x * 3 + y) as u32);
        }
    }
    r.run(&texel_lines(FMT8, FMT8, &[[4, 44, 4, 44]]));
    r.run(&texel_lines(FMT8, FMT8, &[[4, 44, 4, 44], [8, 40, 8, 40]]));
}

/// Copies whose source and destination overlap, and one that combines them with a ROP.
fn overlapping_copies(r: &mut Rig) {
    for y in 0..40u64 {
        for x in 0..40u64 {
            r.put(4, x, y, (y * 40 + x + 1).wrapping_mul(0x0101_0101) as u32);
        }
    }
    for (s, d) in [
        ((0, 0), (3, 2)),
        ((10, 10), (4, 4)),
        ((0, 5), (130, 5)),
        ((20, 20), (21, 20)),
    ] {
        let mut p = copy_setup(FMT32, 0);
        p.extend(copy(0x8000_0000, 24, 16, s, d));
        r.run(&p);
    }
    let mut p = copy_setup(FMT32, mode::LOGIC_OP);
    p.extend([H_LOGIC, 6 << 28]);
    p.extend(copy(0x8000_0000, 30, 10, (2, 2), (12, 6)));
    r.run(&p);
}

/// A textured draw into the screen from a texture that is the screen's own memory.
fn feedback(r: &mut Rig) {
    for i in 0..0x8000usize {
        r.ram.bytes[SCREEN as usize + i] = ((i * 31) >> 3) as u8;
    }
    r.set_tlb(40, SCREEN >> 12);
    for n in 0..6 {
        let tex = texture::tex_words(n & 1, n & 1, 0, 2, 0, 0);
        let v = texture::tri([0.0, 4.0, 0.0], 1.0, [1.0; 3]);
        texture::draw(
            r,
            tex,
            texture::REPLACE,
            false,
            texture::WHITE,
            v.map(|[x, y, s, t, w]| [x + n as f32 * 3.0, y, s, t, w]),
        );
    }
}

#[test]
fn the_catalogue_scenes_store_the_same_words_both_ways() {
    let scenes: [(&str, Scene); 6] = [
        ("lit cube", &light::lit_cube),
        ("textured quad", &textured_quad),
        ("transfer", &transfer),
        ("flat buffer readback", &flat_readback),
        ("overlapping copies", &overlapping_copies),
        ("feedback", &feedback),
    ];
    for (name, scene) in scenes {
        let r = run(scene, Lend::new(0), Windows::new());
        // A scene that draws nothing would pass for the wrong reason.
        assert!(
            some_nonzero(&r, SCREEN as usize..SCREEN as usize + 0x30_0000) > 100,
            "{name}"
        );
        same_both_ways(name, scene);
    }
}

#[test]
fn a_flat_buffer_past_the_ram_and_mmio_in_the_middle_of_a_draw_are_the_buses_to_serve() {
    // Ten bytes in the middle of a readback's row are MMIO: the row splits around them.
    let mmio = (xfer::HOST + 20)..(xfer::HOST + 30);
    same_with_mmio("readback into MMIO", &flat_readback, mmio);
}

fn same_with_mmio(name: &str, scene: &dyn Fn(&mut Rig), mmio: Range<u64>) {
    let mut bus = run(
        scene,
        Lend {
            section: 0,
            mmio: mmio.clone(),
        },
        Windows::new(),
    );
    for section in [1 << 24, 4096, 1000] {
        let mut r = run(
            scene,
            Lend {
                section,
                mmio: mmio.clone(),
            },
            Windows::sized(2048, 3),
        );
        assert_eq!(
            first_difference(&bus.ram.bytes, &r.ram.bytes),
            None,
            "{name} {section}"
        );
        assert_eq!(words(&mut bus), words(&mut r), "{name} {section}");
        let (a, b) = (bus.ram.seen.lock().unwrap(), r.ram.seen.lock().unwrap());
        assert_eq!(a.mmio, b.mmio, "{name} {section}");
        assert_eq!(a.dirty, b.dirty, "{name} {section}");
        // Three readback lines cross the ten MMIO bytes.
        assert_eq!(a.mmio.len(), 30, "{name}: the MMIO range was not reached");
    }
}

pub(super) struct Rng(u64);

impl Rng {
    pub(super) fn new(seed: u64) -> Rng {
        Rng(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1)
    }

    pub(super) fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    pub(super) fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    pub(super) fn unit(&mut self) -> f32 {
        (self.next() >> 40) as f32 / (1 << 24) as f32
    }
}

/// Random screens (tile shapes and rows, tiles that overlap), textures that
/// may be the screen's memory, and a run of triangles, copies and transfers.
fn random_scene(seed: u64) -> impl Fn(&mut Rig) {
    move |r: &mut Rig| {
        let mut g = Rng(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1);
        for i in (0..0x8_0000).step_by(8) {
            let v = g.next().to_le_bytes();
            r.ram.bytes[SCREEN as usize + i..SCREEN as usize + i + 8].copy_from_slice(&v);
        }
        let (per_row, wide, pages) = (1 + g.below(3), g.below(2), g.below(3));
        r.set_desc(
            2,
            ((16 << 21) | (per_row << 14) | (wide << 13) | (pages << 10)) as u32,
        );
        for i in 0..24 {
            r.set_tlb(16 + i, (SCREEN >> 12) + g.below(96));
        }
        // Half the textures are the screen's memory.
        let tex_page = if g.below(2) == 0 {
            TEXTURE >> 12
        } else {
            (SCREEN >> 12) + g.below(96)
        };
        r.set_desc(12, (40 << 21) | (1 << 14));
        r.set_tlb(40, tex_page);
        xfer::host_buffer(r);
        for _ in 0..8 + g.below(8) {
            match g.below(4) {
                0 | 1 => {
                    let (min, mag, wrap) =
                        (g.below(2) as u32, g.below(2) as u32, g.below(3) as u32);
                    let tex = texture::tex_words(min, mag, wrap, 2, 0, g.next() as u32);
                    let (x, y) = (g.unit() * 300.0, g.unit() * 200.0);
                    let mut v = [[0.0f32; 5]; 3];
                    for p in &mut v {
                        *p = [
                            x + g.unit() * 60.0,
                            y + g.unit() * 60.0,
                            g.unit() * 2.0 - 0.5,
                            g.unit() * 2.0 - 0.5,
                            1.0,
                        ];
                    }
                    let c = [g.unit(), g.unit(), g.unit(), 1.0];
                    texture::draw(r, tex, texture::REPLACE, false, c, v);
                }
                2 => {
                    let mut p = copy_setup(FMT32, 0);
                    let at = |g: &mut Rng| (g.below(300) as i32, g.below(120) as i32);
                    p.extend(copy(
                        0x8000_0000,
                        1 + g.below(40) as i32,
                        1 + g.below(30) as i32,
                        at(&mut g),
                        at(&mut g),
                    ));
                    r.run(&p);
                }
                _ => {
                    let x0 = g.below(200) as i32;
                    let lines = [[
                        x0,
                        x0 + 1 + g.below(60) as i32,
                        g.below(100) as i32,
                        x0,
                        x0 + 40,
                        0,
                    ]];
                    r.run(&xfer::xfer(
                        FMT32 | FRONT,
                        xfer::host_tex(5, 2),
                        0,
                        &[],
                        &lines,
                    ));
                }
            }
        }
    }
}

#[test]
fn random_draws_over_random_surfaces_store_the_same_words_both_ways() {
    for seed in 1..=60 {
        same_both_ways(&format!("seed {seed}"), &random_scene(seed));
    }
}

#[test]
fn accesses_that_alternate_between_buffers_through_few_spans_see_the_bytes_the_bus_does() {
    let mut r = 0x2545_f491_4f6c_dd1du64;
    let mut next = move || {
        r ^= r << 13;
        r ^= r >> 7;
        r ^= r << 17;
        r
    };
    let mut ram = vec![0u8; 0x1_0000];
    let mut shadow = ram.clone();
    let (lend, seen) = (Lend::new(64), Arc::default());
    // Two 64-byte spans open over four regions: every other access misses one of them.
    let mut windows = Windows::sized(64, 2);
    for _ in 0..40_000 {
        let at = [0x0000u64, 0x4000, 0x8000, 0xc000][(next() % 4) as usize] + next() % 0x200;
        let n = 1 + (next() % 8) as usize;
        let host = HostRam::over(&mut ram, &lend, &seen);
        if next() % 2 == 0 {
            let data: Vec<u8> = (0..n).map(|_| next() as u8).collect();
            assert!(windows.write(&host, at, &data));
            shadow[at as usize..at as usize + n].copy_from_slice(&data);
        } else {
            let mut got = vec![0; n];
            assert!(windows.read(&host, at, &mut got));
            assert_eq!(got, shadow[at as usize..at as usize + n], "{at:x}");
        }
    }
    let host = HostRam::over(&mut ram, &lend, &seen);
    windows.close(&host);
    assert_eq!(ram, shadow);
}

#[test]
fn a_page_merge_stores_only_the_changed_bytes_and_keeps_the_guests_other_stores() {
    let (mut v, lend, seen) = small(1 << 20, Lend::new(1 << 20));
    assert_eq!(v.as_ptr() as usize % 8, 0);
    v.fill(7);
    let was = vec![7u8; 4096];
    let mut now = was.clone();
    // Pixels of three bytes with an unchanged fourth, a whole word and a lone byte.
    for px in 0..40 {
        now[200 + 4 * px..203 + 4 * px].fill(9);
    }
    now[1000..1008].fill(3);
    now[4095] = 1;
    // The guest stores to an unchanged byte between the runs after the batch read.
    v[0x3000 + 203] = 5;
    let h = HostRam::over(&mut v, &lend, &seen);
    let mut w = Windows::new();
    assert_eq!(w.merge(&h, 0x3000, &was, &now), Some(120 + 8 + 1));
    // A page nothing changed in stores nothing and is not reported.
    assert_eq!(w.merge(&h, 0x5000, &was, &was), Some(0));
    // Not words, or past the end of what is lent: the caller writes the runs.
    assert_eq!(w.merge(&h, 0x3000, &was[..12], &now[..12]), None);
    assert_eq!(w.merge(&h, (1 << 20) - 2048, &was, &now), None);
    w.close(&h);
    drop(h);
    let at = |i: usize| v[0x3000 + i];
    assert_eq!(
        [at(199), at(200), at(202), at(203), at(204)],
        [7, 9, 9, 5, 9]
    );
    assert_eq!([at(358), at(359)], [9, 7]);
    assert_eq!([at(999), at(1000), at(1007), at(1008)], [7, 3, 3, 7]);
    assert_eq!([at(4094), at(4095)], [7, 1]);
    assert_eq!(seen.lock().unwrap().dirty.iter().collect::<Vec<_>>(), [&3]);
}

#[test]
fn a_page_merge_agrees_with_writing_the_runs() {
    let mut seed = 0x9e37_79b9_7f4a_7c15u64;
    let mut next = move || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed
    };
    for _ in 0..200 {
        let was: Vec<u8> = (0..4096).map(|_| next() as u8).collect();
        let mut now = was.clone();
        for _ in 0..next() % 300 {
            let at = next() as usize % 4096;
            now[at] = next() as u8;
        }
        let guest: Vec<u8> = (0..4096).map(|_| next() as u8).collect();
        let mut by_runs = guest.clone();
        let mut by_merge = guest;
        let (lend, seen) = (Lend::new(1 << 16), Arc::<Mutex<Seen>>::default());
        let mut changed = 0;
        for (v, merge) in [(&mut by_runs, false), (&mut by_merge, true)] {
            let h = HostRam::over(v, &lend, &seen);
            let mut w = Windows::new();
            if merge {
                changed = w.merge(&h, 0, &was, &now).unwrap();
            } else {
                let runs: Vec<(usize, usize)> = (0..4096)
                    .filter(|&i| was[i] != now[i])
                    .map(|i| (i, i + 1))
                    .collect();
                assert!(w.write_runs(&h, 0, &now, &runs));
            }
            w.close(&h);
        }
        assert_eq!(by_runs, by_merge);
        assert_eq!(
            changed,
            (0..4096).filter(|&i| was[i] != now[i]).count() as u64
        );
    }
}
