// SPDX-License-Identifier: BSD-3-Clause
//! Scenes drawn by a fixed generator and hashed. The expected hashes come
//! from the C functions this crate replaced (psitech-rad4.c at 88acbaa21d7,
//! built standalone with the same generator), so a mismatch means the
//! displayed pixels, the reported fallbacks or the cursor span changed.

use crate::rad4::{self, Tables};

const W: usize = 41;
const H: usize = 23;
const SCENES: u64 = 3000;
const GROUP: u64 = 250;

const GROUPS: [u64; 12] = [
    0xbf79_e1ca_5001_01f7,
    0x8049_f5a8_d506_21f3,
    0x381b_a961_b847_d055,
    0xa38b_5ff4_f6c9_a6f1,
    0xc74c_ce99_c746_c4a3,
    0x317c_a9e1_f5aa_0e88,
    0x0e52_73c9_5ed5_7f68,
    0x41b6_9234_23bd_f219,
    0xfacc_8814_c3a6_2ff7,
    0x897a_c426_2671_8579,
    0x8690_9d84_3add_1f38,
    0xe0fe_11b1_3eec_9ab7,
];
const ALL: u64 = 0xf510_ffa3_6381_60de;

const FNV_BASIS: u64 = 0xcbf2_9ce4_8422_2325;

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ (z >> 31)
    }

    fn below(&mut self, n: u32) -> u32 {
        (self.next() % u64::from(n)) as u32
    }
}

fn fnv(mut h: u64, v: u64) -> u64 {
    for i in 0..8 {
        h ^= (v >> (8 * i)) & 0xff;
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    h
}

struct State {
    rgb: Box<[u8; rad4::RGB_STORE_SIZE]>,
    fb_wat: [u16; 256],
    ol_wat: [u16; 256],
    gamma: [[u16; 256]; 3],
    color_lut: Box<[[u8; 3]; 1024]>,
    cursor_lut: [[u8; 3]; 16],
}

impl State {
    fn tables(&self) -> Tables<'_> {
        Tables {
            rgb: &self.rgb,
            fb_wat: &self.fb_wat,
            ol_wat: &self.ol_wat,
            gamma: &self.gamma,
            color_lut: &self.color_lut,
            cursor_lut: &self.cursor_lut,
        }
    }
}

/// One scene's hash. The draw order is the generator's; do not reorder.
fn scene(n: u64) -> u64 {
    let mut r = Rng(0x5ca1_ab1e_0000_0000 + n);
    let flavor = n % 6;
    let mut s = State {
        rgb: Box::new([0; rad4::RGB_STORE_SIZE]),
        fb_wat: [0; 256],
        ol_wat: [0; 256],
        gamma: [[0; 256]; 3],
        color_lut: Box::new([[0; 3]; 1024]),
        cursor_lut: [[0; 3]; 16],
    };
    for i in 0..0x40 {
        s.rgb[i] = r.below(256) as u8;
    }
    if flavor != 5 {
        let ovly = if flavor < 4 {
            u32::from(r.below(4) != 0)
        } else {
            r.below(3)
        };
        let lwid = r.below(8);
        s.rgb[0x0001] = ((1 << 5) | (ovly << 3) | lwid) as u8;
        s.rgb[0x0004] = r.below(256) as u8;
    }
    for i in 0..16 {
        s.rgb[0x0e00 + i] = r.below(256) as u8;
        s.rgb[0x0f00 + i] = r.below(256) as u8;
    }
    for i in 0..256 {
        s.fb_wat[i] = r.below(0x400) as u16;
        s.ol_wat[i] = r.below(0x400) as u16;
        if flavor < 4 {
            let start = r.below(16) << 6;
            let mut bs = r.below(2) << 3;
            let tr = r.below(2);
            let kind = r.below(4);
            if kind < 2 {
                s.fb_wat[i] = (start | bs | if kind != 0 { 0x2 } else { 0 } | tr) as u16;
            } else {
                let pf = r.below(4);
                if pf == 3 {
                    bs = 0;
                }
                s.fb_wat[i] = (start | (pf << 4) | bs | (3 << 1) | tr) as u16;
            }
            let opf = if r.below(2) != 0 { 0 } else { 3 };
            let ostart = r.below(16) << 6;
            let obs = if opf == 3 { r.below(2) << 3 } else { 0 };
            let otr = r.below(2);
            s.ol_wat[i] = (ostart | (opf << 4) | obs | otr) as u16;
        }
        for t in 0..3 {
            s.gamma[t][i] = if flavor == 0 {
                ((i << 2) | (i >> 6)) as u16
            } else {
                r.below(0x400) as u16
            };
        }
    }
    for e in s.color_lut.iter_mut() {
        for c in e.iter_mut() {
            *c = r.below(256) as u8;
        }
    }
    for e in s.cursor_lut.iter_mut() {
        for c in e.iter_mut() {
            *c = r.below(256) as u8;
        }
    }
    for i in 0..1024 {
        s.rgb[0x2000 + i] = r.below(256) as u8;
    }
    s.rgb[0x0030] = u8::from(r.below(5) != 0);
    s.rgb[0x0034] = r.below(256) as u8;
    s.rgb[0x0035] = r.below(256) as u8;
    let cx = r.below(400) as i32 - 200;
    let cy = r.below(300) as i32 - 150;
    s.rgb[0x0036] = cx as u8;
    s.rgb[0x0037] = (cx >> 8) as u8;
    s.rgb[0x0038] = cy as u8;
    s.rgb[0x0039] = (cy >> 8) as u8;
    let fb: Vec<u8> = (0..W * H * 4).map(|_| r.below(256) as u8).collect();
    let mut disp = vec![0xa5a5_a5a5u32; W * H];

    let mut ys = r.below(H as u32);
    let mut ye = ys + r.below(H as u32 - ys);
    if n.is_multiple_of(7) {
        ys = 0;
        ye = H as u32 - 1;
    }
    let t = s.tables();
    let un = rad4::convert_rows(&t, &fb, &mut disp, W, H, ys as usize, ye as usize).unwrap();
    let shown = rad4::compose_cursor(&t, &mut disp, W, H, ys as i32, ye as i32)
        .unwrap()
        .unwrap_or((H as i32, -1));

    let mut h = FNV_BASIS;
    for p in &disp {
        h = fnv(h, u64::from(*p));
    }
    h = fnv(h, u64::from(shown.0 as u32));
    h = fnv(h, u64::from(shown.1 as u32));
    h = fnv(
        h,
        u64::from(un.fb_wat.is_some()) + u64::from(un.overlay.is_some()),
    );
    if let Some((addr, wat)) = un.fb_wat {
        let m = format!(
            "psitech-rad4: FB_WAT entry 0x{addr:02x} = 0x{wat:03x} is unimplemented; showing its low bits as 24-bit or 8-bit data\n"
        );
        m.bytes().for_each(|b| h = fnv(h, u64::from(b)));
    }
    if let Some((conf1, addr, wat)) = un.overlay {
        let m = format!(
            "psitech-rad4: overlay with CONF/1 0x{conf1:02x} and OL_WAT entry 0x{addr:02x} = 0x{wat:03x} is unimplemented; showing the frame buffer\n"
        );
        m.bytes().for_each(|b| h = fnv(h, u64::from(b)));
    }
    let origin = rad4::cursor_origin(&s.rgb);
    let (lx, ly) = origin.unwrap_or_else(|| {
        // The C reported the corner even with the cursor off.
        let (x, y) = rad4::cursor_location(&s.rgb);
        (
            x - i32::from(s.rgb[0x0034] & 0x3f),
            y - i32::from(s.rgb[0x0035] & 0x3f),
        )
    });
    h = fnv(h, u64::from(origin.is_some()));
    h = fnv(h, u64::from(lx as u32));
    h = fnv(h, u64::from(ly as u32));
    h
}

#[test]
fn scenes_match_the_c_functions_they_replaced() {
    let mut all = FNV_BASIS;
    let mut group = FNV_BASIS;
    let mut groups = Vec::new();
    for n in 0..SCENES {
        let h = scene(n);
        group = fnv(group, h);
        all = fnv(all, h);
        if n % GROUP == GROUP - 1 {
            groups.push(group);
            group = FNV_BASIS;
        }
    }
    assert_eq!(groups, GROUPS);
    assert_eq!(all, ALL);
}
