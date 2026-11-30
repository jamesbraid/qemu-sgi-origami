// SPDX-License-Identifier: BSD-3-Clause

//! `resolve_row_spans` against `resolve_row`: every dot, the final `GbeScan`
//! bytes and the log must match, over named states and seeded random ones.

use std::{
    alloc::{alloc_zeroed, Layout},
    mem::size_of,
};

use super::*;

mod scenes;

const PAGE: usize = 0x10000;

struct Mem<'a> {
    ram: &'a [u8],
    log: Vec<&'static str>,
}

impl Env for Mem<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        let src = usize::try_from(addr)
            .ok()
            .and_then(|at| self.ram.get(at..at + buf.len()));
        // The C shell logs a failed read, so a repeated read shows in the log.
        let ok = src.map(|bytes| buf.copy_from_slice(bytes)).is_some();
        if !ok {
            self.log.push("dma outside RAM");
        }
        ok
    }

    fn unsupported(&mut self, what: &'static CStr) {
        self.log.push(what.to_str().unwrap());
    }
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ (z >> 31)
    }

    fn range(&mut self, lo: u32, hi: u32) -> u32 {
        lo + (self.next() % u64::from(hi - lo + 1)) as u32
    }

    fn chance(&mut self, percent: u32) -> bool {
        self.range(0, 99) < percent
    }

    fn word(&mut self) -> u32 {
        self.next() as u32
    }
}

fn blank() -> Box<GbeScan> {
    // SAFETY: an all-zero GbeScan is valid; the layout is its own.
    unsafe { Box::from_raw(alloc_zeroed(Layout::new::<GbeScan>()).cast::<GbeScan>()) }
}

fn dup(scan: &GbeScan) -> Box<GbeScan> {
    let mut copy = blank();
    // SAFETY: both are whole, distinct GbeScans of plain integers.
    unsafe {
        std::ptr::copy_nonoverlapping(scan, &mut *copy, 1);
    }
    copy
}

fn raw(scan: &GbeScan) -> &[u8] {
    // SAFETY: GbeScan is repr(C) integers; its padding is zero in both copies.
    unsafe { slice::from_raw_parts(std::ptr::from_ref(scan).cast::<u8>(), size_of::<GbeScan>()) }
}

struct Case {
    scan: Box<GbeScan>,
    ram: Vec<u8>,
    width: usize,
    rows: u32,
    clocked: bool,
    /// Pages of RAM; the page number just past them is beyond RAM.
    pages: u32,
    did_page: u32,
}

impl Case {
    /// A display like the O2's: one RGBA tile list, an 8-bit overlay, three
    /// window IDs and a cursor off, in a `width` by `height` dot window.
    fn new(width: usize, height: u32, depth: u32, seed: u64) -> Self {
        let mut rng = Rng(seed);
        let mut scan = blank();
        let per_tile = 512 >> depth;
        let whole = width.div_ceil(per_tile) as u32;
        let over_whole = width.div_ceil(512) as u32;
        let tile_rows = height.div_ceil(128);
        let (xp, yp) = (width as u32 + 80, height + 30);
        let mut ram = Vec::new();
        let mut pages = 1u32;
        let mut fill = |count: u32, zeros: u32, mem: &mut Vec<u8>, src: &mut Rng| {
            let first = pages;
            mem.resize((first + count) as usize * PAGE, 0);
            for byte in &mut mem[first as usize * PAGE..] {
                *byte = if src.chance(zeros) {
                    0
                } else {
                    src.word() as u8
                };
            }
            pages += count;
            first
        };

        scan.vt[1] = yp << 12 | xp;
        scan.vt[13] = width as u32 - 2;
        scan.vt[14] = height;
        scan.vt[15] = 19;
        scan.vt[17] = xp - 1;
        scan.frm = [depth << 13 | whole << 5, height << 16, 1, 0];
        scan.ovr = [over_whole << 5, 1, 1];
        for (plane, tiles, zeros) in [(0, whole, 3), (1, over_whole, 80)] {
            let count = tiles * tile_rows;
            let first = fill(count, zeros, &mut ram, &mut rng);
            scan.list_count[plane] = count;
            for i in 0..count {
                scan.lists[plane][i as usize] = (first + i) as u16;
            }
        }
        ram.resize((pages as usize + 1) * PAGE, 0);
        let did_page = pages;
        pages += 1;
        scan.fetched_did = did_page | 1 << 16;
        let table = &mut ram[did_page as usize * PAGE..];
        table[0..4].copy_from_slice(&(2047u32 | 1 << 19).to_be_bytes());
        for (i, (end, id)) in [(width as u32 / 3, 1), (width as u32 * 2 / 3, 2), (2047, 3)]
            .into_iter()
            .enumerate()
        {
            table[512 + i * 2..][..2].copy_from_slice(&((end | id << 11) as u16).to_be_bytes());
        }
        for id in 0..4 {
            // Mode 5 (RGBA), both buffers, gamma applied.
            scan.wid[id] = 5 << 2 | 3;
        }
        scan.wid_written = [1; 32];
        for entry in &mut scan.cmap {
            *entry = rng.word() & 0xffff_ff00;
        }
        for entry in &mut scan.gmap {
            *entry = rng.word() & 0xffff_ff00;
        }
        scan.cmap_written.fill(1);
        scan.gmap_written.fill(1);
        scan.crs[2..5].copy_from_slice(&[0x11_2233 << 8, 0x44_5566 << 8, 0x77_8899 << 8]);
        for g in &mut scan.glyph {
            *g = rng.word();
        }
        Self {
            scan,
            ram,
            width,
            rows: 6,
            clocked: true,
            pages,
            did_page,
        }
    }

    fn wid(&mut self, id: usize, mode: u32, buffer: u32, cm: u32, bypass: bool) {
        self.scan.wid[id] = cm << 5 | u32::from(bypass) << 10 | mode << 2 | buffer;
    }
}

/// Resolve every row both ways; the number of dots the span code filled.
fn compare(case: &Case) -> Result<usize, String> {
    let mut reference = dup(&case.scan);
    let mut spans = dup(&case.scan);
    let mut env_a = Mem {
        ram: &case.ram,
        log: vec![],
    };
    let mut env_b = Mem {
        ram: &case.ram,
        log: vec![],
    };

    BULK_DOTS.with(|c| c.set(0));
    for y in 0..case.rows {
        let mut want = vec![0xa5a5_a5a5; case.width];
        let mut got = want.clone();

        resolve_row(&mut reference, &mut env_a, y, case.clocked, &mut want);
        resolve_row_spans(&mut spans, &mut env_b, y, case.clocked, &mut got);
        if let Some(x) = (0..case.width).find(|&x| want[x] != got[x]) {
            return Err(format!(
                "row {y} dot {x}: {:#x}, wanted {:#x}",
                got[x], want[x]
            ));
        }
        if env_a.log != env_b.log {
            let at = (0..env_a.log.len().max(env_b.log.len()))
                .find(|&i| env_a.log.get(i) != env_b.log.get(i))
                .unwrap_or(0);
            return Err(format!(
                "row {y} log entry {at}: {:?}, wanted {:?}",
                env_b.log.get(at),
                env_a.log.get(at)
            ));
        }
        if raw(&reference) != raw(&spans) {
            return Err(format!("row {y} left different state"));
        }
    }
    Ok(BULK_DOTS.with(std::cell::Cell::get))
}

/// Each state is named for the behaviour it puts on the fast path or off it.
fn named() -> Vec<(&'static str, Case)> {
    let mut cases: Vec<(&str, Case)> = vec![];
    let mut add = |name, case: Case| cases.push((name, case));
    let base = |depth| Case::new(300, 8, depth, 1);

    add("rgb8 32bpp gamma", base(2));
    add("rgb8 gamma bypassed", {
        let mut c = base(2);
        c.wid(0, 5, 3, 0, true);
        c
    });
    add("direct colour through a colour-map bank", {
        let mut c = base(2);
        c.wid(1, 5, 3, 7, false);
        c
    });
    add("i8 in 32bpp, bank 3, no gamma", {
        let mut c = base(2);
        c.wid(1, 0, 3, 3, true);
        c
    });
    add("i8 bank 20 is past the colour map", {
        let mut c = base(2);
        c.wid(1, 0, 3, 20, true);
        c
    });
    add("rgb5 32bpp upper half", {
        let mut c = base(2);
        c.wid(1, 4, 2, 0, false);
        c
    });
    add("mode 6 is refused", {
        let mut c = base(2);
        c.wid(1, 6, 3, 0, false);
        c
    });
    add("rgb5 16bpp", {
        let mut c = base(1);
        c.wid(1, 4, 3, 0, false);
        c
    });
    add("rgb4 16bpp", {
        let mut c = base(1);
        c.wid(1, 3, 3, 0, true);
        c
    });
    add("i12 16bpp", {
        let mut c = base(1);
        c.wid(1, 1, 3, 0, false);
        c
    });
    add("i8 16bpp low half", {
        let mut c = base(1);
        c.wid(1, 0, 1, 2, false);
        c
    });
    add("rg3b2 16bpp high half", {
        let mut c = base(1);
        c.wid(1, 2, 2, 0, true);
        c
    });
    add("i8 8bpp", {
        let mut c = base(0);
        c.wid(1, 0, 3, 0, false);
        c
    });
    add("rg3b2 8bpp through a bank", {
        let mut c = base(0);
        c.wid(1, 2, 3, 5, true);
        c
    });
    add("overlay replaces colours", {
        let mut c = Case::new(300, 8, 2, 2);
        c.wid(2, 5, 3, 0, true);
        c
    });
    add("overlay held", {
        let mut c = base(2);
        c.scan.ovr[0] |= 1 << 13;
        c
    });
    add("overlay disabled", {
        let mut c = base(2);
        c.scan.ovr[1] = 0;
        c
    });
    add("overlay tile entry zero", {
        let mut c = base(2);
        c.scan.lists[1][0] = 0;
        c
    });
    add("frame plane disabled", {
        let mut c = base(2);
        c.scan.frm[2] = 0;
        c
    });
    add("glyph cursor", {
        let mut c = base(2);
        c.scan.crs[1] = 1;
        c.scan.crs[0] = (35 + 100) | (2 << 16);
        c
    });
    add("glyph cursor off the left and top", {
        let mut c = base(2);
        c.scan.crs[1] = 1;
        c.scan.crs[0] = ((35 - 10) & 0xffff) | (0xfff9 << 16);
        c
    });
    add("glyph cursor on the right edge", {
        let mut c = base(2);
        c.scan.crs[1] = 1;
        c.scan.crs[0] = (35 + 290) | (4 << 16);
        c
    });
    add("crosshair", {
        let mut c = base(2);
        c.scan.crs[1] = 3;
        c.scan.crs[0] = (35 + 100) | (3 << 16);
        c
    });
    add("cursor without a position", {
        let mut c = base(2);
        c.scan.crs[1] = 3;
        c.scan.vt[1] = 30 << 12 | 54;
        c
    });
    add("DID runs of three window IDs", {
        let mut c = base(2);
        c.wid(1, 3, 3, 0, true);
        c.wid(2, 1, 3, 0, false);
        c.wid(3, 5, 3, 4, false);
        c
    });
    add("DID run with no buffer", {
        let mut c = base(2);
        c.wid(2, 5, 0, 0, false);
        c
    });
    add("malformed DID runs latch the table", {
        let mut c = base(2);
        let at = c.did_page as usize * PAGE + 512;
        c.ram[at + 2..at + 4].copy_from_slice(&0u16.to_be_bytes());
        c
    });
    add("DID table not terminated", {
        let mut c = base(2);
        let at = c.did_page as usize * PAGE;
        c.ram[at..at + 4].copy_from_slice(&0u32.to_be_bytes());
        c
    });
    add("DID table beyond RAM", {
        let mut c = base(2);
        c.scan.fetched_did = c.pages | 1 << 16;
        c
    });
    add("DID off", {
        let mut c = base(2);
        c.scan.fetched_did &= !(1 << 16);
        c
    });
    add("DID line period of 20 dots", {
        let mut c = base(2);
        c.scan.vt[1] = 38 << 12 | 20;
        c
    });
    add("DID start puts dot 0 out of range", {
        let mut c = base(2);
        c.scan.vt[17] = 5;
        c
    });
    add("DID row past 2047", {
        let mut c = base(2);
        c.scan.vt[17] = 2047 << 12 | (c.scan.vt[17] & 4095);
        c
    });
    add("producer window moved 16 dots", {
        let mut c = base(2);
        c.scan.vt[13] |= 16 << 12;
        c.scan.vt[13] += 16;
        c
    });
    add("producer window wider than the line", {
        let mut c = base(2);
        c.scan.vt[13] = 5000;
        c
    });
    add("raster start inside the window", {
        let mut c = base(2);
        c.scan.vt[15] = 150;
        c
    });
    add("depth field 3", {
        let mut c = base(2);
        c.scan.frm[0] |= 3 << 13;
        c
    });
    add("zero storage width", {
        let mut c = base(2);
        c.scan.frm[0] &= !(0xff << 5);
        c
    });
    add("stream beyond the storage height", {
        let mut c = base(2);
        c.scan.frm[1] = 4 << 16;
        c
    });
    add("tile list shorter than the stream", {
        let mut c = base(2);
        c.scan.list_count[0] = 2;
        c
    });
    add("tile beyond RAM", {
        let mut c = base(2);
        c.scan.lists[0][1] = c.pages as u16;
        c
    });
    add("overlay tile beyond RAM", {
        let mut c = base(2);
        c.scan.lists[1][0] = c.pages as u16;
        c
    });
    add("frame plane held", {
        let mut c = base(2);
        c.scan.frm[0] |= 1 << 15;
        c
    });
    add("plane already faulted", {
        let mut c = base(2);
        c.scan.plane_fault = [1, 0];
        c
    });
    add("tables never written", {
        let mut c = base(2);
        c.scan.wid_written = [0; 32];
        c.scan.cmap_written.fill(0);
        c.scan.gmap_written.fill(0);
        c.wid(1, 0, 3, 2, false);
        c
    });
    add("some tables written", {
        let mut c = base(2);
        for i in (0..CMAP_COUNT).step_by(3) {
            c.scan.cmap_written[i] = 0;
        }
        for i in (0..256).step_by(7) {
            c.scan.gmap_written[i] = 0;
        }
        c.wid(0, 5, 3, 3, false);
        c.wid(1, 0, 3, 3, false);
        c
    });
    add("stale DID cache", {
        let mut c = base(2);
        for i in 0..4096usize {
            c.scan.did_cache[i * 13] = 0xff;
            c.scan.did_valid[i * 13] = 1;
        }
        c
    });
    add("zero line period", {
        let mut c = base(2);
        c.scan.vt[1] = 38 << 12;
        c
    });
    add("zero frame period", {
        let mut c = base(2);
        c.scan.vt[1] = 300;
        c
    });
    add("no pixel clock", {
        let mut c = base(2);
        c.clocked = false;
        c
    });
    add("timing already reported", {
        let mut c = base(2);
        c.scan.vt[13] = 5000;
        c.scan.invalid_timing_reported = 3 << 13;
        c
    });
    add("partial last tile", {
        let mut c = base(2);
        c.scan.frm[0] = 2 << 13 | 2 << 5 | 3;
        c
    });
    add("rows across tile rows", {
        let mut c = Case::new(300, 300, 2, 3);
        c.rows = 300;
        c
    });
    add("a full 1280 dot row", {
        let mut c = Case::new(1280, 4, 2, 4);
        c.rows = 3;
        c
    });
    // The dot past the producer window must not read the next tile row.
    add("dots past the producer window, next tile row beyond RAM", {
        let mut c = Case::new(384, 140, 2, 5);
        let beyond = c.pages as u16;
        c.scan.lists[0][3..6].fill(beyond);
        c.rows = 130;
        c.width = 450;
        c
    });
    // A glyph's last row, which a short frame never reaches.
    add("glyph cursor with rows below its last line", {
        let mut c = Case::new(300, 64, 2, 31);
        c.scan.crs[1] = 1;
        c.scan.crs[0] = 135 | 2 << 16;
        c.rows = 40;
        c
    });
    add("a full 1600 dot row", {
        let mut c = Case::new(1600, 140, 2, 1600);
        c.rows = 140;
        c
    });
    add("a full 1280 dot row across tile rows", {
        let mut c = Case::new(1280, 140, 2, 1280);
        c.rows = 140;
        c
    });
    add("wide 8bpp row, one tile", {
        let mut c = Case::new(500, 4, 0, 5);
        for id in 0..4 {
            c.wid(id, 0, 3, 0, false);
        }
        c
    });
    cases
}

#[test]
fn named_states_match_the_per_dot_resolver() {
    let cases = named();

    assert!(cases.len() >= 50);
    for (name, case) in &cases {
        compare(case).unwrap_or_else(|why| panic!("{name}: {why}"));
    }
}

#[test]
fn clean_states_run_mostly_in_bulk() {
    for (name, depth, ratio) in [
        ("rgb8 32bpp gamma", 2, 90),
        ("rgb5 16bpp", 1, 90),
        ("i8 8bpp", 0, 90),
    ] {
        let mut case = Case::new(300, 8, depth, 7);
        for id in 0..4 {
            match depth {
                1 => case.wid(id, 4, 3, 0, false),
                0 => case.wid(id, 0, 3, 0, false),
                _ => {}
            }
        }
        let dots = compare(&case).unwrap();
        let total = case.width * case.rows as usize;

        assert!(dots * 100 >= total * ratio, "{name}: {dots} of {total}");
    }
}

fn random_timing(rng: &mut Rng, scan: &mut GbeScan, clean: bool) {
    let xp = rng.range(if clean { 120 } else { 0 }, 300);
    let yp = rng.range(30, 64);
    let hi13 = rng.range(0, xp / 4);
    let hi14 = rng.range(0, yp / 4);
    let producer = rng.range(50, 100);

    scan.vt[1] = yp << 12 | xp;
    scan.vt[4] = rng.range(0, yp - 1) << 12;
    scan.vt[13] = hi13 << 12 | (hi13 + producer).min(xp);
    scan.vt[14] = hi14 << 12 | (hi14 + rng.range(4, 24)).min(yp);
    scan.vt[15] = rng.range(0, 40);
    scan.vt[16] = rng.range(0, 6);
    scan.vt[17] = rng.range(0, 5) << 12 | rng.range(0, 40);
    scan.vt[18] = rng.range(0, 5) << 12 | rng.range(0, 20);
    if !clean && rng.chance(5) {
        scan.vt[13] = rng.word() & 0xff_ffff;
    }
    if !clean && rng.chance(5) {
        scan.vt[14] = rng.word() & 0xff_ffff;
    }
    if !clean && rng.chance(20) {
        scan.invalid_timing_reported = rng.word() & 0xf_ffff;
    }
}

fn random_planes(rng: &mut Rng, case: &mut Case, clean: bool) {
    let scan = &mut case.scan;
    let whole = rng.range(0, 2);
    let rhs = rng.range(0, 3);
    let deep = !clean && rng.chance(4);
    let depth = rng.range(0, if deep { 3 } else { 2 });

    scan.frm[0] = depth << 13 | whole.max(u32::from(rhs == 0)) << 5 | rhs;
    scan.frm[1] = rng.range(if clean { 8 } else { 1 }, 40) << 16;
    scan.frm[2] = 1;
    let over_rhs = rng.range(0, 3);
    scan.ovr[0] = rng.range(0, 1).max(u32::from(over_rhs == 0)) << 5 | over_rhs;
    scan.ovr[1] = u32::from(rng.chance(50));
    if !clean && rng.chance(4) {
        scan.frm[0] |= 1 << 15;
    }
    if !clean && rng.chance(4) {
        scan.frm[2] = 0;
    }
    if !clean && rng.chance(5) {
        scan.ovr[0] |= 1 << 13;
    }
    let last = case.pages - 2;
    for plane in 0..2 {
        let shape = if plane == 0 { scan.frm[0] } else { scan.ovr[0] };
        let tiles = ((shape >> 5) & 255) + u32::from(shape & 31 != 0);
        let mut count = tiles * (scan.frm[1] >> 16).div_ceil(128);
        if !clean && rng.chance(8) {
            count = rng.range(0, count);
        }
        scan.list_count[plane] = count;
        for entry in &mut scan.lists[plane][..count as usize] {
            *entry = if rng.chance(8) {
                0
            } else {
                rng.range(1, last) as u16
            };
            if !clean && rng.chance(3) {
                *entry = case.pages as u16;
            }
        }
    }
    scan.plane_fault[0] = u8::from(!clean && rng.chance(3));
}

fn random_tables(rng: &mut Rng, scan: &mut GbeScan, clean: bool) {
    for id in 0..32 {
        let mode = rng.range(0, if clean { 5 } else { 7 });
        let buffer = rng.range(u32::from(clean), 3);
        let cm = rng.range(0, if clean { 17 } else { 31 });
        scan.wid[id] = cm << 5 | rng.range(0, 1) << 10 | mode << 2 | buffer;
        scan.wid_written[id] = u8::from(rng.chance(90));
    }
    for flag in &mut scan.cmap_written {
        *flag = u8::from(clean || rng.chance(90));
    }
    for flag in &mut scan.gmap_written {
        *flag = u8::from(clean || rng.chance(90));
    }
    scan.crs[0] = rng.range(0, 0x60) | rng.range(0, 20) << 16;
    scan.crs[1] = rng.range(0, 3);
    scan.did_fault = u8::from(!clean && rng.chance(3));
    if !clean && rng.chance(8) {
        scan.fetched_did &= !(1 << 16);
    }
}

/// DID rows and runs sized to the dots of the rows.
fn random_did(rng: &mut Rng, case: &mut Case, clean: bool) {
    let at = case.did_page as usize * PAGE;
    let table = &mut case.ram[at..at + PAGE];
    let rows = rng.range(1, 6);
    let mut end = 0;

    table.fill(0);
    for i in 0..rows {
        let runs = rng.range(1, 4);
        let mut x_end = 0;
        let list = (i as usize + 1) * 512;
        end = if i == rows - 1 {
            2047
        } else {
            (end + rng.range(1, 6)).min(2046)
        };
        table[i as usize * 4..][..4].copy_from_slice(&(end | (i + 1) << 19).to_be_bytes());
        for j in 0..runs {
            x_end = if j == runs - 1 {
                2047
            } else {
                (x_end + rng.range(1, 60)).min(2046)
            };
            let run = (x_end | rng.range(0, 31) << 11) as u16;
            table[list + j as usize * 2..][..2].copy_from_slice(&run.to_be_bytes());
        }
        if !clean && rng.chance(4) {
            let slot = if runs > 1 { 2 } else { 0 };
            table[list + slot..][..2].fill(0);
        }
    }
    if !clean && rng.chance(4) {
        table[..4].fill(0);
    }
}

/// A state like the C unit test's: any register may be wrong.
fn random_case(rng: &mut Rng, clean: bool) -> Case {
    let width = rng.range(40, 200) as usize;
    let mut case = Case::new(width, rng.range(8, 40), rng.range(0, 2), rng.next());

    case.rows = rng.range(4, 12);
    random_timing(rng, &mut case.scan, clean);
    random_planes(rng, &mut case, clean);
    random_tables(rng, &mut case.scan, clean);
    random_did(rng, &mut case, clean);
    case.clocked = clean || !rng.chance(5);
    case
}

#[test]
fn random_states_match_the_per_dot_resolver() {
    let mut rng = Rng(0x6762_6531);
    let mut dots = 0;
    let mut total = 0;

    for i in 0..4000 {
        let case = random_case(&mut rng, i % 2 == 0);
        dots += compare(&case).unwrap_or_else(|why| panic!("state {i}: {why}"));
        total += case.width * case.rows as usize;
    }
    // The comparison must have used the fast path on a good share of dots.
    assert!(dots * 5 > total, "bulk {dots} of {total}");
}

#[test]
fn a_broken_span_rule_is_caught() {
    let named = named();
    let mut rng = Rng(0x6762_6532);
    let random: Vec<_> = (0..300)
        .map(|i| random_case(&mut rng, i % 2 == 0))
        .collect();

    for which in 1..=4 {
        MUTANT.with(|m| m.set(which));
        let caught = named.iter().any(|(_, case)| compare(case).is_err())
            || random.iter().any(|case| compare(case).is_err());
        MUTANT.with(|m| m.set(0));
        assert!(caught, "mutant {which} was not caught");
    }
}
