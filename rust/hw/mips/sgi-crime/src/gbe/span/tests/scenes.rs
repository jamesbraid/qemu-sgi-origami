// SPDX-License-Identifier: BSD-3-Clause

//! The 22 whole-frame scenes of the earlier iris comparison as register states
//! (640x480, the timing IRIX 6.5.30 programs), for the span differential.

use super::*;

const RAM: usize = 32 << 20;
const LIST: usize = 0x10000;
const OVERLAY_LIST: usize = 0x12000;
const DID_BASE: usize = 0x80 << 16;
/// The scene's frame, in dots.
const W: u32 = 640;
const H: u32 = 480;

/// A scene as the guest's register file, so each case edits registers.
#[derive(Clone)]
struct Scene {
    regs: Vec<u32>,
    ram: Vec<u8>,
}

impl Scene {
    fn set(&mut self, offset: u32, value: u32) {
        self.regs[(offset / 4) as usize] = value;
    }

    fn get(&self, offset: u32) -> u32 {
        self.regs[(offset / 4) as usize]
    }

    fn put16(&mut self, at: usize, value: u16) {
        self.ram[at..at + 2].copy_from_slice(&value.to_be_bytes());
    }

    fn put32(&mut self, at: usize, value: u32) {
        self.ram[at..at + 4].copy_from_slice(&value.to_be_bytes());
    }

    fn wid(&mut self, id: u32, buffer: u32, mode: u32, cm: u32, bypass: bool) {
        self.set(
            0x48000 + 4 * id,
            buffer | mode << 2 | cm << 5 | u32::from(bypass) << 10,
        );
    }

    /// The timing, an identity gamma map and a scrambled colour map.
    fn new() -> Self {
        let mut s = Self {
            regs: vec![0; 0x81000 / 4],
            ram: vec![0; RAM],
        };
        let (ht, hb0, hb1, vt, vb0, vb1) = (800u32, 640u32, 800u32, 525u32, 480u32, 525u32);
        let did_y = (0x1000 - (vb1 - vb0 + 1)) & 0xfff;
        let producer = hb1 - 0x13;

        s.set(0x10004, ht | vt << 12);
        s.set(0x10010, vb1 | vb0 << 12);
        s.set(0x1003c, hb1 | hb0 << 12);
        s.set(0x10040, vb1 | vb0 << 12);
        s.set(0x10044, (hb1 - 20) | did_y << 12);
        s.set(0x10048, (hb1 - 54) | ((did_y + 1) & 0xfff) << 12);
        s.set(0x10034, ((hb0 + producer - 2) % ht) | producer << 12);
        s.set(0x10038, vb0 | vb1 << 12);
        for i in 0..256u32 {
            s.set(0x60000 + 4 * i, i << 24 | i << 16 | i << 8);
        }
        for i in 0..6144u32 {
            s.set(0x50000 + 4 * i, i.wrapping_mul(0x9e37_79b1) & 0xffff_ff00);
        }
        s
    }

    /// A frame plane of `W` by `H` dots at `depth`, random words, tile
    /// pages from 0x20 and the tile list at `LIST`.
    fn frame(&mut self, rng: &mut Rng, width: u32, depth: u32) {
        let per_tile = 512 >> depth;
        let whole = width / per_tile;
        let rhs = (width % per_tile) * (1 << depth) / 32;
        let tiles = whole + u32::from(rhs != 0);

        self.set(0x30000, rhs | whole << 5 | depth << 13);
        self.set(0x30004, H << 16);
        for i in 0..tiles * H.div_ceil(128) {
            let page = 0x20 + i as usize;
            self.put16(LIST + 2 * i as usize, page as u16);
            for byte in &mut self.ram[page << 16..(page + 1) << 16] {
                *byte = rng.word() as u8;
            }
        }
        self.set(0x30008, LIST as u32 | 1);
        self.set(0x3000c, LIST as u32 | 1);
    }

    /// An overlay `width` wide whose bytes are zero four times in five.
    fn overlay(&mut self, rng: &mut Rng, width: u32) {
        let whole = width / 512;
        let rhs = (width % 512) / 32;
        let tiles = whole + u32::from(rhs != 0);

        self.set(0x20000, rhs | whole << 5);
        for i in 0..tiles * (self.get(0x30004) >> 16).div_ceil(128) {
            let page = 0x100 + i as usize;
            self.put16(OVERLAY_LIST + 2 * i as usize, page as u16);
            for byte in &mut self.ram[page << 16..(page + 1) << 16] {
                let word = rng.word();
                *byte = if word % 5 == 0 { (word >> 8) as u8 } else { 0 };
            }
        }
        self.set(0x20004, OVERLAY_LIST as u32 | 1);
    }

    /// The `GbeScan` the device holds after one vertical blank's list fetch.
    fn case(&self) -> Case {
        let mut scan = blank();
        let reg = |at: u32| self.get(at);

        for i in 0..20 {
            scan.vt[i] = reg(0x10000 + 4 * i as u32);
        }
        for i in 0..3 {
            scan.ovr[i] = reg(0x20000 + 4 * i as u32);
        }
        for i in 0..4 {
            scan.frm[i] = reg(0x30000 + 4 * i as u32);
        }
        scan.did[0] = reg(0x40000);
        scan.did[1] = reg(0x40004);
        scan.wid_written = [1; 32];
        for i in 0..32 {
            scan.wid[i] = reg(0x48000 + 4 * i as u32);
        }
        for i in 0..CMAP_COUNT {
            scan.cmap[i] = reg(0x50000 + 4 * i as u32) & 0xffff_ff00;
        }
        scan.cmap_written.fill(1);
        for i in 0..256 {
            scan.gmap[i] = reg(0x60000 + 4 * i as u32) & 0xffff_ff00;
        }
        scan.gmap_written.fill(1);
        for i in 0..5 {
            scan.crs[i] = reg(0x70000 + 4 * i as u32);
        }
        for i in 0..64 {
            scan.glyph[i] = reg(0x78000 + 4 * i as u32);
        }
        for plane in 0..2 {
            let shape = if plane == 1 { scan.ovr[0] } else { scan.frm[0] };
            let control = if plane == 1 { scan.ovr[1] } else { scan.frm[2] };
            let (rhs, whole) = (shape & 31, (shape >> 5) & 255);
            let height = scan.frm[1] >> 16;
            let count = (whole + u32::from(rhs != 0)) * height.div_ceil(128);
            let held = shape & if plane == 1 { 1 << 13 } else { 1 << 15 } != 0;

            if held || control & 1 == 0 {
                continue;
            }
            if rhs > 15 || (whole | rhs) == 0 || height == 0 || (plane == 0 && shape >> 13 & 3 == 3)
            {
                scan.plane_fault[plane] = 1;
                continue;
            }
            let at = (control & !31) as usize;
            for i in 0..count as usize {
                scan.lists[plane][i] =
                    u16::from_be_bytes([self.ram[at + 2 * i], self.ram[at + 2 * i + 1]]);
            }
            scan.list_count[plane] = count;
        }
        scan.fetched_did = scan.did[0];
        Case {
            scan,
            ram: self.ram.clone(),
            width: W as usize,
            rows: H,
            clocked: true,
            pages: 0,
            did_page: 0,
        }
    }
}

fn check(name: &str, scene: &Scene) -> usize {
    compare(&scene.case()).unwrap_or_else(|why| panic!("{name}: {why}"))
}

#[test]
fn the_22_scenes_match_the_per_dot_resolver() {
    let mut rng = Rng(0x2545_f491_4f6c_dd1d);

    let mut s1 = Scene::new();
    s1.frame(&mut rng, W, 2);
    for (name, buffer, mode, cm, bypass) in [
        ("01 rgb8 32bpp buf3 gamma", 3, 5, 0, false),
        ("02 rgb8 32bpp direct colour cm=7", 3, 5, 7, false),
        ("03 i8 in 32bpp buf3 cm=3 no gamma", 3, 0, 3, true),
        ("04 i8 cm=20, past the colour map", 3, 0, 20, true),
        ("05 rgb5 32bpp buf2 upper half", 2, 4, 0, false),
        ("06 mode 6", 3, 6, 0, false),
    ] {
        s1.wid(0, buffer, mode, cm, bypass);
        let dots = check(name, &s1);
        if name.starts_with("01") {
            assert!(dots > 0, "{name}: the span code filled no dots");
        }
    }

    let mut s2 = Scene::new();
    s2.frame(&mut rng, W, 1);
    for (name, buffer, mode, bypass) in [
        ("07 rgb5 16bpp buf3", 3, 4, false),
        ("08 rgb4 16bpp buf3", 3, 3, false),
        ("09 i12 16bpp buf3", 3, 1, true),
        ("10 i8 16bpp buf1 low half", 1, 0, true),
        ("11 rg3b2 16bpp buf2 high half", 2, 2, false),
    ] {
        s2.wid(0, buffer, mode, 0, bypass);
        check(name, &s2);
    }

    let mut s3 = Scene::new();
    s3.frame(&mut rng, W, 0);
    s3.wid(0, 3, 0, 0, false);
    check("12 i8 8bpp", &s3);
    s3.wid(0, 3, 2, 0, false);
    check("13 rg3b2 8bpp", &s3);

    let mut s4 = Scene::new();
    s4.frame(&mut rng, W, 2);
    s4.wid(0, 3, 5, 0, false);
    s4.overlay(&mut rng, 640);
    assert!(check("14 overlay 640 wide over rgb8", &s4) > 0);
    let mut s5 = Scene::new();
    s5.frame(&mut rng, W, 2);
    s5.wid(0, 3, 5, 0, false);
    s5.overlay(&mut rng, 1024);
    check("15 overlay 1024 wide on a 640 dot display", &s5);

    let mut s6 = Scene::new();
    s6.frame(&mut rng, W, 2);
    s6.wid(0, 3, 5, 0, false);
    for i in 0..64 {
        let word = rng.word() << 16 | rng.word() & 0xffff;
        s6.set(0x78000 + 4 * i, word);
    }
    s6.set(0x70008, 0xff00_0000);
    s6.set(0x7000c, 0x00ff_0000);
    s6.set(0x70010, 0x0000_ff00);
    s6.set(0x70000, 100 | 50 << 16);
    s6.set(0x70004, 1);
    check("16 cursor glyph at (100, 50)", &s6);
    s6.set(
        0x70000,
        (-10i32 as u32 & 0xffff) | ((-7i32 as u32 & 0xffff) << 16),
    );
    check("17 cursor glyph at (-10, -7)", &s6);
    s6.set(0x70000, 100 | 50 << 16);
    s6.set(0x70004, 3);
    check("18 crosshair at (100, 50)", &s6);

    let mut s7 = Scene::new();
    s7.frame(&mut rng, W, 2);
    s7.wid(0, 3, 5, 0, false);
    s7.wid(5, 3, 0, 2, false);
    s7.put32(DID_BASE, 1 << 19 | 2047);
    s7.put16(DID_BASE + 512, 5 << 11 | 299);
    s7.put16(DID_BASE + 514, 2047);
    s7.set(0x40000, 0x80 | 1 << 16);
    check("19 DID runs 5 then 0, ended at 2047", &s7);
    s7.put16(DID_BASE + 514, 400);
    for k in 2..256 {
        s7.put16(DID_BASE + 512 + 2 * k, 0);
    }
    check("20 DID runs ended at dot 400", &s7);

    let mut s8 = Scene::new();
    s8.frame(&mut rng, W, 2);
    s8.wid(0, 3, 5, 0, false);
    let shape = s8.get(0x30000);
    s8.set(0x30000, shape | 3 << 13);
    check("21 depth field 3", &s8);

    let mut s9 = Scene::new();
    s9.frame(&mut rng, W, 2);
    s9.wid(0, 3, 5, 0, false);
    let window = s9.get(0x10034);
    let (on, off) = ((window >> 12) & 0xfff, window & 0xfff);
    s9.set(0x10034, ((off + 16) % 800) | (((on + 16) % 800) << 12));
    check("22 VT_13 window 16 dots later", &s9);
}

#[test]
fn a_broken_span_rule_fails_a_scene() {
    let mut rng = Rng(5);
    let mut plain = Scene::new();
    let mut runs = Scene::new();

    plain.frame(&mut rng, W, 2);
    plain.wid(0, 3, 5, 0, false);
    runs.frame(&mut rng, W, 2);
    runs.wid(0, 3, 5, 0, false);
    runs.wid(5, 3, 0, 2, false);
    runs.put32(DID_BASE, 1 << 19 | 2047);
    runs.put16(DID_BASE + 512, 5 << 11 | 299);
    runs.put16(DID_BASE + 514, 2047);
    runs.set(0x40000, 0x80 | 1 << 16);
    // The gamma channel order, and the length of a window ID run.
    for (which, scene) in [(2, &plain), (4, &runs)] {
        MUTANT.with(|m| m.set(which));
        let result = compare(&scene.case());
        MUTANT.with(|m| m.set(0));
        assert!(result.is_err(), "mutant {which} was not caught");
    }
}
