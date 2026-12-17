// SPDX-License-Identifier: BSD-3-Clause
//! Fragment unit (US): instruction decoder and CPU interpreter, over fp24.
//!
//! Layouts are AMD's R3xx 3D Register Reference (US_ALU_*, US_TEX_INST,
//! US_CODE_*, US_CONFIG, pages 58 to 68). Where that text and Mesa disagree
//! the decoder follows Mesa, which is what drivers write: a segment's size
//! field is the instruction count minus one.
//!
//! Choices the documents leave open (all *approximation*):
//! - the pre-subtract value `srcp` has rgb from the colour half's SRCP_OP over
//!   the colour sources, and a from the alpha half's SRCP_OP over the alpha
//!   sources' alpha components;
//! - the alpha half's `DP` result and the colour half's `SOP` result are the
//!   other half's result before its output modifier and clamp;
//! - a dot product sums its products left to right, each product truncated;
//! - alpha selects 0 to 8 (the sources' x, y, z) read the colour half's addresses (R3xx guide pp.
//!   59 to 60), as Mesa packs alpha constants; the guest's `fs-const` result agrees;
//! - TEXKILL kills when any of the four components is negative;
//! - a reserved opcode, modifier or select is a decode error, not a no-op.

use super::float::{Format, FP24};

pub const F: Format = FP24;
/// The R300's code store; `FragmentRegs::banked` holds the R420's `ALU_BANKED` and `TEX_BANKED`.
pub const ALU_MAX: usize = 64;
pub const TEX_MAX: usize = 32;
pub const ALU_BANKED: usize = 512;
pub const TEX_BANKED: usize = 512;
pub const TEMPS: usize = 32;
/// Temporaries 32 to 63, which the R420's R390 mode reaches through the extension address bit.
pub const HIGH_TEMPS: usize = 32;
pub const CONSTS: usize = 32;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DecodeError {
    pub what: &'static str,
    pub index: usize,
    pub value: u32,
}

fn err<T>(what: &'static str, index: usize, value: u32) -> Result<T, DecodeError> {
    Err(DecodeError { what, index, value })
}

/// The register images the command processor writes, as the unit holds them.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FragmentRegs {
    pub config: u32,
    pub code_offset: u32,
    pub code_addr: [u32; 4],
    pub tex_inst: Vec<u32>,
    pub alu_rgb_addr: Vec<u32>,
    pub alu_alpha_addr: Vec<u32>,
    pub alu_rgb_inst: Vec<u32>,
    pub alu_alpha_inst: Vec<u32>,
    /// The R420's code store: the high bits of the node fields (`US_CODE_EXT`) and the extension
    /// address words, which the R390 mode alone reads. The R300's code leaves all three off.
    pub extended: bool,
    pub code_ext: u32,
    pub r390: bool,
    pub alu_ext_addr: Vec<u32>,
}

impl Default for FragmentRegs {
    fn default() -> Self {
        FragmentRegs::sized(ALU_MAX, TEX_MAX, false)
    }
}

impl FragmentRegs {
    fn sized(alu: usize, tex: usize, extended: bool) -> FragmentRegs {
        FragmentRegs {
            config: 0,
            code_offset: 0,
            code_addr: [0; 4],
            tex_inst: vec![0; tex],
            alu_rgb_addr: vec![0; alu],
            alu_alpha_addr: vec![0; alu],
            alu_rgb_inst: vec![0; alu],
            alu_alpha_inst: vec![0; alu],
            extended,
            code_ext: 0,
            r390: false,
            alu_ext_addr: vec![0; alu],
        }
    }

    /// The R420's registers: 512 ALU and 512 texture instructions.
    pub fn banked() -> FragmentRegs {
        FragmentRegs::sized(ALU_BANKED, TEX_BANKED, true)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RgbOp {
    Mad,
    Dp3,
    Dp4,
    D2a,
    Min,
    Max,
    Cnd,
    Cmp,
    Frc,
    Sop,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AlphaOp {
    Mad,
    Dp,
    Min,
    Max,
    Cnd,
    Cmp,
    Frc,
    Ex2,
    Ln2,
    Rcp,
    Rsq,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RgbInst {
    pub op: RgbOp,
    pub sel: [u8; 3],
    /// Bit 5 of each source's temporary index (R390 mode).
    pub high: [bool; 3],
    pub dest_high: bool,
    /// 0 none, 1 negate, 2 absolute value, 3 negated absolute value.
    pub modi: [u8; 3],
    pub srcp_op: u8,
    pub omod: u8,
    pub clamp: bool,
    pub addr: [u8; 3],
    pub dest: u8,
    pub wmask: u8,
    pub omask: u8,
    pub target: u8,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AlphaInst {
    pub op: AlphaOp,
    pub sel: [u8; 3],
    pub high: [bool; 3],
    pub dest_high: bool,
    pub modi: [u8; 3],
    pub srcp_op: u8,
    pub omod: u8,
    pub clamp: bool,
    pub addr: [u8; 3],
    pub dest: u8,
    pub wmask: bool,
    pub omask: bool,
    pub target: u8,
    pub omask_w: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AluInst {
    pub rgb: RgbInst,
    pub alpha: AlphaInst,
    pub words: [u32; 4],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TexOp {
    Nop,
    Ld,
    Kill,
    Proj,
    LodBias,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TexInst {
    pub op: TexOp,
    /// Temporary indexes: 5 bits, and a sixth on the R420.
    pub src: u8,
    pub dst: u8,
    pub tex_id: u8,
    pub word: u32,
}

/// One indirection level: texture fetches, then ALU instructions.
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Level {
    pub tex: Vec<TexInst>,
    pub alu: Vec<AluInst>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FragmentProgram {
    pub levels: Vec<Level>,
    /// Whether an instruction names a temporary above 31, which the GPU kernels do not hold.
    pub high_temps: bool,
    /// The executed words, level by level: what the translation depends on.
    pub key: Vec<u32>,
    /// FNV-1a of `key`; the translation cache is keyed on it.
    pub hash: u64,
}

fn decode_rgb(addr: u32, inst: u32, index: usize, x: u32) -> Result<RgbInst, DecodeError> {
    let op = match (inst >> 23) & 15 {
        0 => RgbOp::Mad,
        1 => RgbOp::Dp3,
        2 => RgbOp::Dp4,
        3 => RgbOp::D2a,
        4 => RgbOp::Min,
        5 => RgbOp::Max,
        7 => RgbOp::Cnd,
        8 => RgbOp::Cmp,
        9 => RgbOp::Frc,
        10 => RgbOp::Sop,
        v => return err("reserved colour opcode", index, v),
    };
    let omod = ((inst >> 27) & 7) as u8;
    if omod == 7 {
        return err("reserved output modifier", index, 7);
    }
    Ok(RgbInst {
        op,
        high: [x & 1 != 0, x >> 1 & 1 != 0, x >> 2 & 1 != 0],
        dest_high: x >> 3 & 1 != 0,
        sel: [
            (inst & 31) as u8,
            ((inst >> 7) & 31) as u8,
            ((inst >> 14) & 31) as u8,
        ],
        modi: [
            ((inst >> 5) & 3) as u8,
            ((inst >> 12) & 3) as u8,
            ((inst >> 19) & 3) as u8,
        ],
        srcp_op: ((inst >> 21) & 3) as u8,
        omod,
        clamp: (inst >> 30) & 1 != 0,
        addr: [
            (addr & 63) as u8,
            ((addr >> 6) & 63) as u8,
            ((addr >> 12) & 63) as u8,
        ],
        dest: ((addr >> 18) & 31) as u8,
        wmask: ((addr >> 23) & 7) as u8,
        omask: ((addr >> 26) & 7) as u8,
        target: ((addr >> 29) & 3) as u8,
    })
}

fn decode_alpha(addr: u32, inst: u32, index: usize, x: u32) -> Result<AlphaInst, DecodeError> {
    let op = match (inst >> 23) & 15 {
        0 => AlphaOp::Mad,
        1 => AlphaOp::Dp,
        2 => AlphaOp::Min,
        3 => AlphaOp::Max,
        5 => AlphaOp::Cnd,
        6 => AlphaOp::Cmp,
        7 => AlphaOp::Frc,
        8 => AlphaOp::Ex2,
        9 => AlphaOp::Ln2,
        10 => AlphaOp::Rcp,
        11 => AlphaOp::Rsq,
        v => return err("reserved alpha opcode", index, v),
    };
    let omod = ((inst >> 27) & 7) as u8;
    if omod == 7 {
        return err("reserved output modifier", index, 7);
    }
    let sel = [
        (inst & 31) as u8,
        ((inst >> 7) & 31) as u8,
        ((inst >> 14) & 31) as u8,
    ];
    for s in sel {
        if s > 18 {
            return err("reserved alpha operand select", index, s as u32);
        }
    }
    Ok(AlphaInst {
        op,
        high: [x & 1 != 0, x >> 1 & 1 != 0, x >> 2 & 1 != 0],
        dest_high: x >> 3 & 1 != 0,
        sel,
        modi: [
            ((inst >> 5) & 3) as u8,
            ((inst >> 12) & 3) as u8,
            ((inst >> 19) & 3) as u8,
        ],
        srcp_op: ((inst >> 21) & 3) as u8,
        omod,
        clamp: (inst >> 30) & 1 != 0,
        addr: [
            (addr & 63) as u8,
            ((addr >> 6) & 63) as u8,
            ((addr >> 12) & 63) as u8,
        ],
        dest: ((addr >> 18) & 31) as u8,
        wmask: (addr >> 23) & 1 != 0,
        omask: (addr >> 24) & 1 != 0,
        target: ((addr >> 25) & 3) as u8,
        omask_w: (addr >> 27) & 1 != 0,
    })
}

fn decode_tex(word: u32, index: usize, extended: bool) -> Result<TexInst, DecodeError> {
    let op = match (word >> 15) & 7 {
        0 => TexOp::Nop,
        1 => TexOp::Ld,
        2 => TexOp::Kill,
        3 => TexOp::Proj,
        4 => TexOp::LodBias,
        v => return err("reserved texture opcode", index, v),
    };
    // Bits 19 and 20 are the R420's sixth bit of the source and destination temporary.
    let high = |bit: u32| if extended { (word >> bit & 1) << 5 } else { 0 };
    Ok(TexInst {
        op,
        src: ((word & 31) | high(19)) as u8,
        dst: (((word >> 6) & 31) | high(20)) as u8,
        tex_id: ((word >> 11) & 15) as u8,
        word,
    })
}

const FNV_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
const FNV_PRIME: u64 = 0x100_0000_01b3;

pub(crate) fn fnv_words(words: &[u32]) -> u64 {
    let mut h = FNV_BASIS;
    for w in words {
        for i in 0..4 {
            h ^= ((w >> (8 * i)) & 0xff) as u64;
            h = h.wrapping_mul(FNV_PRIME);
        }
    }
    h
}

/// The `US_CODE_EXT` group of slot `l` in an `nlevel + 1` node program, as Mesa pairs them
/// (an *approximation*: the chip's pairing is *unknown*). The one place to change it.
fn ext_group(l: usize, nlevel: usize) -> usize {
    6 - l - nlevel
}

impl FragmentProgram {
    /// Decode what the registers describe: the valid indirection levels, in
    /// order, each with its texture and ALU segments.
    pub fn decode(r: &FragmentRegs) -> Result<FragmentProgram, DecodeError> {
        let nlevel = r.config & 7;
        if nlevel > 3 {
            return err("indirection level count", 0, nlevel);
        }
        let (alu_max, tex_max) = (r.alu_rgb_addr.len(), r.tex_inst.len());
        let first_tex = (r.config >> 3) & 1 != 0;
        // The R420 widens each field of a node to nine bits: the high bits are in `US_CODE_EXT`
        // (ALU) and in the top nibbles of `US_CODE_ADDR` and `US_CODE_OFFSET` (texture).
        let ext = if r.extended { r.code_ext } else { 0 };
        let tex_hi = |w: u32, at: u32| {
            if r.extended {
                ((w >> at) & 15) as usize
            } else {
                0
            }
        };
        let alu_off = (r.code_offset & 63) as usize | ((ext & 7) as usize) << 6;
        let tex_off = ((r.code_offset >> 13) & 31) as usize | tex_hi(r.code_offset, 24) << 5;
        let mut key = vec![r.config & 15];
        if r.extended && (ext != 0 || r.code_offset >> 24 != 0) {
            key.extend([0xB2B2_0000 | ext & 0xffff, ext >> 16, r.code_offset >> 24]);
        }
        let mut levels = Vec::new();
        let mut high_temps = false;
        for (n, l) in ((3 - nlevel as usize)..4).enumerate() {
            let ca = r.code_addr[l];
            let g = ext_group(l, nlevel as usize);
            let alu_start = (ca & 63) as usize + ((ext >> (6 + 6 * g) & 7) as usize) * 64 + alu_off;
            let alu_n = ((ca >> 6) & 63) as usize + ((ext >> (9 + 6 * g) & 7) as usize) * 64 + 1;
            let tex_start = ((ca >> 12) & 31) as usize + tex_hi(ca, 24) * 32 + tex_off;
            let tex_n = ((ca >> 17) & 31) as usize + tex_hi(ca, 28) * 32 + 1;
            if alu_start + alu_n > alu_max {
                return err("ALU segment past the code store", l, ca);
            }
            let mut level = Level::default();
            key.push(0xA1A1_0000 | l as u32);
            if n > 0 || first_tex {
                if tex_start + tex_n > tex_max {
                    return err("texture segment past the code store", l, ca);
                }
                for (i, &w) in r.tex_inst.iter().enumerate().skip(tex_start).take(tex_n) {
                    key.push(w & if r.extended { 0x1f_ffff } else { 0x7_ffff });
                    let t = decode_tex(w, i, r.extended)?;
                    high_temps |= t.src > 31 || t.dst > 31;
                    level.tex.push(t);
                }
            }
            for i in alu_start..alu_start + alu_n {
                let words = [
                    r.alu_rgb_addr[i],
                    r.alu_alpha_addr[i],
                    r.alu_rgb_inst[i],
                    r.alu_alpha_inst[i],
                ];
                // Bit 31 of the colour word only asks for a NOP slot.
                let masked = [words[0], words[1], words[2] & 0x7fff_ffff, words[3]];
                key.extend_from_slice(&masked);
                let x = if r.extended && r.r390 {
                    r.alu_ext_addr[i]
                } else {
                    0
                };
                if x != 0 {
                    key.push(0xE0E0_0000 | x);
                }
                let (rgb, alpha) = (
                    decode_rgb(words[0], words[2], i, x & 15)?,
                    decode_alpha(words[1], words[3], i, x >> 4 & 15)?,
                );
                high_temps |= rgb.high.iter().chain(&alpha.high).any(|&h| h)
                    || rgb.dest_high
                    || alpha.dest_high;
                level.alu.push(AluInst {
                    rgb,
                    alpha,
                    words: masked,
                });
            }
            levels.push(level);
        }
        let hash = fnv_words(&key);
        Ok(FragmentProgram {
            levels,
            high_temps,
            key,
            hash,
        })
    }
}

/// The texture unit as the shader sees it: coordinates in, a texel out.
pub trait TextureUnit {
    fn sample(&mut self, op: TexOp, tex_id: u8, coord: [u32; 4]) -> [u32; 4];
}

/// A unit with no textures: every fetch returns zeros.
pub struct NoTextures;

impl TextureUnit for NoTextures {
    fn sample(&mut self, _: TexOp, _: u8, _: [u32; 4]) -> [u32; 4] {
        [0; 4]
    }
}

/// Everything one pixel carries through the unit.
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct FragmentState {
    /// Pixel stack frame, fp24 words.
    pub regs: [[u32; 4]; TEMPS],
    /// Temporaries 32 to 63 (R390 mode).
    pub hi: [[u32; 4]; HIGH_TEMPS],
    /// Output fifo per render target, last write wins per component.
    pub out: [[u32; 4]; 4],
    pub out_written: [u8; 4],
    pub w: u32,
    pub w_written: bool,
    pub kill: bool,
}

impl FragmentState {
    /// Temporary `i`, 0 to 63.
    pub fn temp(&self, i: u8) -> [u32; 4] {
        match self.hi.get((i as usize).wrapping_sub(TEMPS)) {
            Some(r) => *r,
            None => self.regs[i as usize],
        }
    }

    pub fn temp_mut(&mut self, i: u8) -> &mut [u32; 4] {
        match (i as usize).checked_sub(TEMPS) {
            Some(h) => &mut self.hi[h],
            None => &mut self.regs[i as usize],
        }
    }
}

pub fn half() -> u32 {
    F.scale(F.one(), -1)
}

fn modify(m: u8, x: u32) -> u32 {
    match m {
        0 => x,
        1 => F.neg(x),
        2 => F.abs(x),
        _ => F.neg(F.abs(x)),
    }
}

/// Selects 12 to 14 are the alpha sources' w (`ap`), as the alpha half's 9 to 11 are.
fn rgb_src(sel: u8, p: [[u32; 4]; 3], ap: [[u32; 4]; 3], sp: [u32; 4]) -> [u32; 3] {
    let v = |r: [u32; 4]| [r[0], r[1], r[2]];
    let splat = |x: u32| [x, x, x];
    match sel {
        0 => v(p[0]),
        1 => splat(p[0][0]),
        2 => splat(p[0][1]),
        3 => splat(p[0][2]),
        4 => v(p[1]),
        5 => splat(p[1][0]),
        6 => splat(p[1][1]),
        7 => splat(p[1][2]),
        8 => v(p[2]),
        9 => splat(p[2][0]),
        10 => splat(p[2][1]),
        11 => splat(p[2][2]),
        12 => splat(ap[0][3]),
        13 => splat(ap[1][3]),
        14 => splat(ap[2][3]),
        15 => v(sp),
        16 => splat(sp[0]),
        17 => splat(sp[1]),
        18 => splat(sp[2]),
        19 => splat(sp[3]),
        20 => splat(0),
        21 => splat(F.one()),
        22 => splat(half()),
        23 => [p[0][1], p[0][2], p[0][0]],
        24 => [p[1][1], p[1][2], p[1][0]],
        25 => [p[2][1], p[2][2], p[2][0]],
        26 => [p[0][2], p[0][0], p[0][1]],
        27 => [p[1][2], p[1][0], p[1][1]],
        28 => [p[2][2], p[2][0], p[2][1]],
        29 => [p[0][3], p[0][2], p[0][1]],
        30 => [p[1][3], p[1][2], p[1][1]],
        _ => [p[2][3], p[2][2], p[2][1]],
    }
}

/// Selects 0 to 8 are the colour sources' x, y and z (`rp`, fetched with the colour addresses),
/// 9 to 11 the alpha sources' w (`ap`).
fn alpha_src(sel: u8, rp: [[u32; 4]; 3], ap: [[u32; 4]; 3], sp: [u32; 4]) -> u32 {
    match sel {
        0..=8 => rp[(sel / 3) as usize][(sel % 3) as usize],
        9..=11 => ap[(sel - 9) as usize][3],
        12..=15 => sp[(sel - 12) as usize],
        16 => 0,
        17 => F.one(),
        _ => half(),
    }
}

fn presub(op: u8, a0: u32, a1: u32) -> u32 {
    match op {
        0 => F.sub(F.one(), F.scale(a0, 1)),
        1 => F.sub(a1, a0),
        2 => F.add(a1, a0),
        _ => F.sub(F.one(), a0),
    }
}

fn omod_clamp(x: u32, omod: u8, clamp: bool) -> u32 {
    let k = match omod {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 3,
        4 => -1,
        5 => -2,
        _ => -3,
    };
    let y = F.scale(x, k);
    if clamp {
        F.sat(y)
    } else {
        y
    }
}

fn dot(a: &[u32], b: &[u32]) -> u32 {
    let mut s = F.mul(a[0], b[0]);
    for i in 1..a.len() {
        s = F.add(s, F.mul(a[i], b[i]));
    }
    s
}

/// A scalar of the alpha half before its output modifier and clamp.
pub fn alpha_raw(op: AlphaOp, a: u32, b: u32, c: u32, rgb_dot: u32) -> u32 {
    let ge0 = |x: u32| F.le(0, x);
    match op {
        AlphaOp::Mad => F.mad(a, b, c),
        AlphaOp::Dp => rgb_dot,
        AlphaOp::Min => F.min(a, b),
        AlphaOp::Max => F.max(a, b),
        AlphaOp::Cnd => {
            if F.lt(half(), c) {
                a
            } else {
                b
            }
        }
        AlphaOp::Cmp => {
            if ge0(c) {
                a
            } else {
                b
            }
        }
        AlphaOp::Frc => F.frac(a),
        AlphaOp::Ex2 => F.ex2(a),
        AlphaOp::Ln2 => F.lg2(a),
        AlphaOp::Rcp => F.rcp(a),
        AlphaOp::Rsq => F.rsq(a),
    }
}

/// The colour half's dot result, when its opcode is one; else 0.
pub fn rgb_dot(op: RgbOp, a: [u32; 3], b: [u32; 3], c: [u32; 3], aa: u32, ba: u32) -> u32 {
    match op {
        RgbOp::Dp3 => dot(&a, &b),
        RgbOp::Dp4 => F.add(dot(&a, &b), F.mul(aa, ba)),
        RgbOp::D2a => F.add(dot(&a[..2], &b[..2]), c[2]),
        _ => 0,
    }
}

pub fn rgb_raw(op: RgbOp, a: [u32; 3], b: [u32; 3], c: [u32; 3], dp: u32, alpha: u32) -> [u32; 3] {
    let each = |f: &dyn Fn(usize) -> u32| [f(0), f(1), f(2)];
    let ge0 = |x: u32| F.le(0, x);
    match op {
        RgbOp::Mad => each(&|i| F.mad(a[i], b[i], c[i])),
        RgbOp::Dp3 | RgbOp::Dp4 | RgbOp::D2a => [dp; 3],
        RgbOp::Min => each(&|i| F.min(a[i], b[i])),
        RgbOp::Max => each(&|i| F.max(a[i], b[i])),
        RgbOp::Cnd => each(&|i| if F.lt(half(), c[i]) { a[i] } else { b[i] }),
        RgbOp::Cmp => each(&|i| if ge0(c[i]) { a[i] } else { b[i] }),
        RgbOp::Frc => each(&|i| F.frac(a[i])),
        RgbOp::Sop => [alpha; 3],
    }
}

fn fetch(st: &FragmentState, consts: &[[u32; 4]; CONSTS], addr: u8, high: bool) -> [u32; 4] {
    let canon = |v: [u32; 4]| [F.canon(v[0]), F.canon(v[1]), F.canon(v[2]), F.canon(v[3])];
    if addr < 32 {
        st.temp(addr | (high as u8) << 5)
    } else {
        canon(consts[addr as usize - 32])
    }
}

impl AluInst {
    /// Run one instruction: both halves read the state as it was on entry.
    pub fn run(&self, st: &mut FragmentState, consts: &[[u32; 4]; CONSTS]) {
        let (rg, al) = (&self.rgb, &self.alpha);
        let rp = [0, 1, 2].map(|i| fetch(st, consts, rg.addr[i], rg.high[i]));
        let ap = [0, 1, 2].map(|i| fetch(st, consts, al.addr[i], al.high[i]));
        let srcp = [
            presub(rg.srcp_op, rp[0][0], rp[1][0]),
            presub(rg.srcp_op, rp[0][1], rp[1][1]),
            presub(rg.srcp_op, rp[0][2], rp[1][2]),
            presub(al.srcp_op, ap[0][3], ap[1][3]),
        ];
        let ra = [0, 1, 2].map(|i| {
            let v = rgb_src(rg.sel[i], rp, ap, srcp);
            [
                modify(rg.modi[i], v[0]),
                modify(rg.modi[i], v[1]),
                modify(rg.modi[i], v[2]),
            ]
        });
        let aa = [0, 1, 2].map(|i| modify(al.modi[i], alpha_src(al.sel[i], rp, ap, srcp)));
        let dp = rgb_dot(rg.op, ra[0], ra[1], ra[2], aa[0], aa[1]);
        let araw = alpha_raw(al.op, aa[0], aa[1], aa[2], dp);
        let rraw = rgb_raw(rg.op, ra[0], ra[1], ra[2], dp, araw);
        let rres = rraw.map(|x| omod_clamp(x, rg.omod, rg.clamp));
        let ares = omod_clamp(araw, al.omod, al.clamp);

        for (c, &r) in rres.iter().enumerate() {
            if rg.wmask >> c & 1 != 0 {
                st.temp_mut(rg.dest | (rg.dest_high as u8) << 5)[c] = r;
            }
            if rg.omask >> c & 1 != 0 {
                st.out[rg.target as usize][c] = r;
                st.out_written[rg.target as usize] |= 1 << c;
            }
        }
        if al.wmask {
            st.temp_mut(al.dest | (al.dest_high as u8) << 5)[3] = ares;
        }
        if al.omask {
            st.out[al.target as usize][3] = ares;
            st.out_written[al.target as usize] |= 8;
        }
        if al.omask_w {
            st.w = ares;
            st.w_written = true;
        }
    }
}

impl TexInst {
    pub fn run(&self, st: &mut FragmentState, tex: &mut dyn TextureUnit) {
        let src = st.temp(self.src);
        match self.op {
            TexOp::Nop => {}
            TexOp::Kill => {
                if src.iter().any(|&x| F.is_neg(x)) {
                    st.kill = true;
                }
            }
            op => *st.temp_mut(self.dst) = tex.sample(op, self.tex_id, src),
        }
    }
}

impl Level {
    pub fn run(
        &self,
        st: &mut FragmentState,
        consts: &[[u32; 4]; CONSTS],
        tex: &mut dyn TextureUnit,
    ) {
        for t in &self.tex {
            t.run(st, tex);
        }
        for a in &self.alu {
            a.run(st, consts);
        }
    }
}

impl FragmentProgram {
    pub fn run(
        &self,
        st: &mut FragmentState,
        consts: &[[u32; 4]; CONSTS],
        tex: &mut dyn TextureUnit,
    ) {
        for l in &self.levels {
            l.run(st, consts, tex);
        }
    }
}

#[cfg(test)]
#[allow(clippy::identity_op, clippy::field_reassign_with_default)]
mod tests {
    use super::*;

    fn c(v: f32) -> u32 {
        F.from_f32_bits(v.to_bits())
    }

    fn v4(a: f32, b: f32, cc: f32, d: f32) -> [u32; 4] {
        [c(a), c(b), c(cc), c(d)]
    }

    /// Instruction word builders, from the field layouts.
    #[derive(Clone, Copy)]
    struct Rgb {
        op: u32,
        sel: [u32; 3],
        modi: [u32; 3],
        srcp: u32,
        omod: u32,
        clamp: u32,
    }

    impl Rgb {
        fn new(op: u32, sel: [u32; 3]) -> Rgb {
            Rgb {
                op,
                sel,
                modi: [0; 3],
                srcp: 0,
                omod: 0,
                clamp: 0,
            }
        }
        fn word(self) -> u32 {
            self.sel[0]
                | self.modi[0] << 5
                | self.sel[1] << 7
                | self.modi[1] << 12
                | self.sel[2] << 14
                | self.modi[2] << 19
                | self.srcp << 21
                | self.op << 23
                | self.omod << 27
                | self.clamp << 30
        }
    }

    fn addr(a0: u32, a1: u32, a2: u32, d: u32, wmask: u32) -> u32 {
        a0 | a1 << 6 | a2 << 12 | d << 18 | wmask << 23
    }

    /// A one-instruction program with the colour half given and the alpha half
    /// a no-op reading zeros, writing nothing.
    fn run1(
        rgb_addr: u32,
        rgb: Rgb,
        alpha_addr: u32,
        alpha_word: u32,
        init: &[(usize, [u32; 4])],
        k: &[(usize, [u32; 4])],
    ) -> FragmentState {
        let mut r = FragmentRegs::default();
        r.config = 0;
        r.code_addr[3] = 0;
        r.alu_rgb_addr[0] = rgb_addr;
        r.alu_alpha_addr[0] = alpha_addr;
        r.alu_rgb_inst[0] = rgb.word();
        r.alu_alpha_inst[0] = alpha_word;
        let p = FragmentProgram::decode(&r).unwrap();
        let mut st = FragmentState::default();
        for (i, v) in init {
            st.regs[*i] = *v;
        }
        let mut consts = [[0; 4]; CONSTS];
        for (i, v) in k {
            consts[*i] = *v;
        }
        p.run(&mut st, &consts, &mut NoTextures);
        st
    }

    #[test]
    fn mad_dp3_dp4_by_hand() {
        // r2 = r0 * r1 + k0 (sources 0, 1, 2 at addresses 0, 1 and constant 0).
        let r0 = v4(1.0, 2.0, 3.0, 4.0);
        let r1 = v4(0.5, 0.25, 2.0, 8.0);
        let k0 = [c(10.0), c(20.0), c(30.0), c(40.0)];
        let mad = Rgb::new(0, [0, 4, 8]);
        let st = run1(
            addr(0, 1, 32, 2, 7),
            mad,
            0,
            0,
            &[(0, r0), (1, r1)],
            &[(0, k0)],
        );
        assert_eq!(&st.regs[2][..3], &[c(10.5), c(20.5), c(36.0)]);
        // DP3: 1*.5 + 2*.25 + 3*2 = 7 in every colour lane.
        let dp3 = Rgb::new(1, [0, 4, 8]);
        let st = run1(addr(0, 1, 0, 2, 7), dp3, 0, 0, &[(0, r0), (1, r1)], &[]);
        assert_eq!(&st.regs[2][..3], &[c(7.0); 3]);
        // DP4 adds the alpha operands' product: sel a = src0.a (9), sel b = src1.a (10) -> 4*8 = 32.
        let dp4 = Rgb::new(2, [0, 4, 8]);
        let alpha_word = 9 | 10 << 7; // op MAD, operands src0.a, src1.a
        let st = run1(
            addr(0, 1, 0, 2, 7),
            dp4,
            addr(0, 1, 0, 3, 0) | 1 << 23,
            alpha_word | 1 << 23,
            &[(0, r0), (1, r1)],
            &[],
        );
        assert_eq!(&st.regs[2][..3], &[c(39.0); 3]);
        // The alpha half's DP (op 1) takes the same sum and writes r3.a.
        assert_eq!(st.regs[3][3], c(39.0));
    }

    #[test]
    fn colour_selects_12_to_14_read_the_alpha_half_addresses() {
        // out.rgb = srcN.a * 1: source N's colour address is r0 and its alpha address r1.
        let (r0, r1) = (v4(1.0, 2.0, 3.0, 4.0), v4(5.0, 6.0, 7.0, 8.0));
        for n in 0..3u32 {
            let (mut colour, mut alpha) = ([0; 3], [0; 3]);
            (colour[n as usize], alpha[n as usize]) = (0, 1);
            let mad = Rgb::new(0, [12 + n, 21, 20]);
            let st = run1(
                addr(colour[0], colour[1], colour[2], 2, 7),
                mad,
                addr(alpha[0], alpha[1], alpha[2], 3, 0),
                0,
                &[(0, r0), (1, r1)],
                &[],
            );
            assert_eq!(&st.regs[2][..3], &[c(8.0); 3], "select {}", 12 + n);
        }
    }

    #[test]
    fn d2a_min_max_cnd_cmp_frc() {
        let r0 = v4(1.5, -2.0, 0.25, 0.0);
        let r1 = v4(2.0, 3.0, -1.0, 0.0);
        let r2 = v4(0.75, 0.25, 0.6, 0.0);
        let init = [(0, r0), (1, r1), (2, r2)];
        let go = |op: u32, sel: [u32; 3]| {
            run1(addr(0, 1, 2, 3, 7), Rgb::new(op, sel), 0, 0, &init, &[]).regs[3]
        };
        // D2A: a.r*b.r + a.g*b.g + c.b = 3 - 6 + 0.6 (c.b is the third lane of src2).
        let want = F.add(F.add(c(3.0), c(-6.0)), c(0.6));
        assert_eq!(&go(3, [0, 4, 8])[..3], &[want; 3]);
        assert_eq!(&go(4, [0, 4, 8])[..3], &[c(1.5), c(-2.0), c(-1.0)]);
        assert_eq!(&go(5, [0, 4, 8])[..3], &[c(2.0), c(3.0), c(0.25)]);
        // CND: (c > 0.5) ? a : b with c = src2 = (0.75, 0.25, 0.6).
        assert_eq!(&go(7, [0, 4, 8])[..3], &[c(1.5), c(3.0), c(0.25)]);
        // CMP: (c >= 0) ? a : b, a = src1, b = src2, c = src0 = (1.5, -2.0, 0.25).
        assert_eq!(&go(8, [4, 8, 0])[..3], &[c(2.0), c(0.25), c(-1.0)]);
        // FRC of src0 = (0.5, 0.0, 0.25).
        assert_eq!(&go(9, [0, 4, 8])[..3], &[c(0.5), 0, c(0.25)]);
    }

    #[test]
    fn modifiers_swizzles_constants_and_omod() {
        let r0 = v4(1.0, -2.0, 3.0, -4.0);
        let init = [(0, r0)];
        let mut w = Rgb::new(0, [0, 21, 20]); // a = src0.rgb, b = 1.0, c = 0.0
        let go = |w: Rgb| run1(addr(0, 0, 0, 1, 7), w, 0, 0, &init, &[]).regs[1];
        assert_eq!(&go(w)[..3], &[c(1.0), c(-2.0), c(3.0)]);
        w.modi[0] = 1;
        assert_eq!(&go(w)[..3], &[c(-1.0), c(2.0), c(-3.0)]);
        w.modi[0] = 2;
        assert_eq!(&go(w)[..3], &[c(1.0), c(2.0), c(3.0)]);
        w.modi[0] = 3;
        assert_eq!(&go(w)[..3], &[c(-1.0), c(-2.0), c(-3.0)]);
        w.modi[0] = 0;
        for (sel, want) in [
            (1, [1.0, 1.0, 1.0]),
            (2, [-2.0; 3]),
            (3, [3.0; 3]),
            (12, [-4.0; 3]),
            (23, [-2.0, 3.0, 1.0]),
            (26, [3.0, 1.0, -2.0]),
            (29, [-4.0, 3.0, -2.0]),
        ] {
            w.sel[0] = sel;
            assert_eq!(&go(w)[..3], &want.map(c), "sel {sel}");
        }
        // 0.5 select, then output modifiers x2 x4 x8 /2 /4 /8, then clamp.
        w.sel = [22, 21, 20];
        for (omod, want) in [
            (0, 0.5),
            (1, 1.0),
            (2, 2.0),
            (3, 4.0),
            (4, 0.25),
            (5, 0.125),
            (6, 0.0625),
        ] {
            w.omod = omod;
            assert_eq!(go(w)[0], c(want), "omod {omod}");
        }
        w.omod = 3;
        w.clamp = 1;
        assert_eq!(go(w)[0], c(1.0));
        w.sel = [0, 21, 20];
        w.clamp = 1;
        w.omod = 0;
        assert_eq!(&go(w)[..3], &[c(1.0), 0, c(1.0)]);
    }

    #[test]
    fn presubtract_variants() {
        let r0 = v4(0.25, 0.5, 1.0, 0.0);
        let r1 = v4(0.5, 0.5, 0.5, 0.0);
        let init = [(0, r0), (1, r1)];
        // srcp.rgb is operand a (sel 15), b = 1.0, c = 0.0: result is srcp itself.
        let go = |srcp: u32| {
            let mut w = Rgb::new(0, [15, 21, 20]);
            w.srcp = srcp;
            run1(addr(0, 1, 0, 2, 7), w, 0, 0, &init, &[]).regs[2]
        };
        assert_eq!(&go(0)[..3], &[c(0.5), c(0.0), c(-1.0)]); // 1 - 2*rgb0
        assert_eq!(&go(1)[..3], &[c(0.25), c(0.0), c(-0.5)]); // rgb1 - rgb0
        assert_eq!(&go(2)[..3], &[c(0.75), c(1.0), c(1.5)]); // rgb1 + rgb0
        assert_eq!(&go(3)[..3], &[c(0.75), c(0.5), c(0.0)]); // 1 - rgb0
    }

    #[test]
    fn alpha_transcendentals_and_sop() {
        // Alpha half: op EX2 on src0.r writes r1.a; colour half SOP copies it to rgb of r2.
        let sop = Rgb::new(10, [20, 20, 20]);
        let al = |op: u32, sel0: u32| sel0 | op << 23;
        for (op, input, want) in [
            (8, 3.0, 8.0),
            (9, 8.0, 3.0),
            (10, 4.0, 0.25),
            (11, 4.0, 0.5),
        ] {
            let st = run1(
                addr(0, 0, 0, 2, 7),
                sop,
                addr(0, 0, 0, 1, 0) | 1 << 23,
                al(op, 0),
                &[(0, v4(input, 0.0, 0.0, 0.0))],
                &[],
            );
            assert_eq!(st.regs[1][3], c(want), "alpha op {op}");
            assert_eq!(&st.regs[2][..3], &[c(want); 3], "sop {op}");
        }
    }

    #[test]
    fn alpha_arithmetic_ops() {
        // Alpha operands a, b, c are src0.r, src1.r, src2.r, read through the colour addresses
        // (r0, r1, r2); the alpha addresses (r6 to r8, junk here) are for the alpha selects 9 to 11.
        let go = |op: u32, cv: f32| {
            let init = [
                (0, v4(1.5, 0.0, 0.0, 0.0)),
                (1, v4(-2.0, 0.0, 0.0, 0.0)),
                (2, v4(cv, 0.0, 0.0, 0.0)),
                (6, v4(9.0, 9.0, 9.0, 9.0)),
                (7, v4(9.0, 9.0, 9.0, 9.0)),
                (8, v4(9.0, 9.0, 9.0, 9.0)),
            ];
            let word = 0 | 3 << 7 | 6 << 14 | op << 23;
            let mad = Rgb::new(0, [20, 20, 20]);
            run1(
                addr(0, 1, 2, 0, 0),
                mad,
                addr(6, 7, 8, 5, 0) | 1 << 23,
                word,
                &init,
                &[],
            )
            .regs[5][3]
        };
        assert_eq!(go(0, 0.75), c(-2.25));
        assert_eq!(go(2, 0.75), c(-2.0));
        assert_eq!(go(3, 0.75), c(1.5));
        assert_eq!(go(5, 0.75), c(1.5));
        assert_eq!(go(5, 0.25), c(-2.0));
        assert_eq!(go(5, 0.5), c(-2.0));
        assert_eq!(go(6, 0.75), c(1.5));
        assert_eq!(go(6, 0.0), c(1.5));
        assert_eq!(go(6, -1.0), c(-2.0));
        assert_eq!(go(7, 0.0), c(0.5));
    }

    #[test]
    fn alpha_selects_0_to_8_read_the_colour_side_sources() {
        // Mesa 26.2.4 "fs-const", v * vec4(.5, 1, .5, 1) + vec4(.25, 0, 0, 0), as the guest sent it:
        // alpha operands v.a (select 9, alpha address r0) and the constants' y (selects 4 and 7).
        let mut r = FragmentRegs::default();
        r.alu_rgb_addr[0] = 0x1c02_1880;
        r.alu_alpha_addr[0] = 0x0100_0000;
        r.alu_rgb_inst[0] = 0x0002_0200;
        r.alu_alpha_inst[0] = 0x0001_c209;
        let mut st = FragmentState::default();
        st.regs[0] = v4(0.5, 0.25, 1.0, 1.0);
        let mut k = [[0; 4]; CONSTS];
        k[1] = v4(0.25, 0.0, 0.0, 0.0);
        k[2] = v4(0.5, 1.0, 0.5, 0.0);
        FragmentProgram::decode(&r)
            .unwrap()
            .run(&mut st, &k, &mut NoTextures);
        assert_eq!(st.out[0], v4(0.5, 0.25, 0.5, 1.0));
    }

    #[test]
    fn each_alpha_select_names_its_register_file_side() {
        // The colour sources sit in r0 to r2, the alpha sources in r3 to r5; a MAD by 1.0 plus 0.0
        // passes the selected operand through to r6.a.
        let init = [
            (0, v4(1.0, 2.0, 3.0, 4.0)),
            (1, v4(5.0, 6.0, 7.0, 8.0)),
            (2, v4(9.0, 10.0, 11.0, 12.0)),
            (3, v4(21.0, 22.0, 23.0, 24.0)),
            (4, v4(25.0, 26.0, 27.0, 28.0)),
            (5, v4(29.0, 30.0, 31.0, 32.0)),
        ];
        let want = [1, 2, 3, 5, 6, 7, 9, 10, 11, 24, 28, 32];
        for (sel, w) in want.into_iter().enumerate() {
            let word = sel as u32 | 17 << 7 | 16 << 14;
            let st = run1(
                addr(0, 1, 2, 0, 0),
                Rgb::new(0, [20, 20, 20]),
                addr(3, 4, 5, 6, 0) | 1 << 23,
                word,
                &init,
                &[],
            );
            assert_eq!(st.regs[6][3], c(w as f32), "select {sel}");
        }
    }

    #[test]
    fn outputs_and_depth() {
        let r0 = v4(0.25, 0.5, 0.75, 1.0);
        let mad = Rgb::new(0, [0, 21, 20]);
        // rgb out mask RGB to target 2, alpha out to target 1, alpha depth.
        let rgb_a = addr(0, 0, 0, 0, 0) | 7 << 26 | 2 << 29;
        let alpha_a = 1 << 24 | 1 << 25 | 1 << 27;
        let st = run1(rgb_a, mad, alpha_a, 9 | 17 << 7 | 16 << 14, &[(0, r0)], &[]);
        assert_eq!(&st.out[2][..3], &[c(0.25), c(0.5), c(0.75)]);
        assert_eq!(st.out_written[2], 7);
        assert_eq!(st.out[1][3], c(1.0));
        assert_eq!(st.out_written[1], 8);
        assert!(st.w_written && st.w == c(1.0));
    }

    #[test]
    fn constants_are_canonicalised() {
        // Constant slot 33 with a zero exponent and a mantissa reads as zero.
        let mad = Rgb::new(0, [0, 21, 20]);
        let st = run1(
            addr(33, 0, 0, 1, 7),
            mad,
            0,
            0,
            &[],
            &[(1, [0x00_1234, c(2.0), 0x80_0001, 0])],
        );
        assert_eq!(&st.regs[1][..3], &[0, c(2.0), 0]);
    }

    struct Probe;
    impl TextureUnit for Probe {
        fn sample(&mut self, op: TexOp, id: u8, coord: [u32; 4]) -> [u32; 4] {
            let k = match op {
                TexOp::Ld => 1.0,
                TexOp::Proj => 2.0,
                _ => 3.0,
            };
            [coord[0], coord[1], c(id as f32), c(k)]
        }
    }

    #[test]
    fn levels_texture_and_kill() {
        // Two levels (NLEVEL 1 -> code_addr[2] and [3]), first texture phase enabled.
        let mut r = FragmentRegs::default();
        r.config = 1 | 8;
        // Level 2: 1 tex (index 0), 1 alu (index 0). Level 3: 1 tex (index 1), 1 alu (index 1).
        r.code_addr[2] = 0 | 0 << 6 | 0 << 12 | 0 << 17;
        r.code_addr[3] = 1 | 0 << 6 | 1 << 12 | 0 << 17;
        // tex 0: LD from r0 into r1 with texture 5; tex 1: PROJ from r1 into r2 with texture 7.
        r.tex_inst[0] = 0 | 1 << 6 | 5 << 11 | 1 << 15;
        r.tex_inst[1] = 1 | 2 << 6 | 7 << 11 | 3 << 15;
        let mov = Rgb::new(0, [0, 21, 20]).word();
        r.alu_rgb_addr[0] = addr(1, 0, 0, 3, 7);
        r.alu_rgb_inst[0] = mov;
        r.alu_rgb_addr[1] = addr(2, 0, 0, 4, 7);
        r.alu_rgb_inst[1] = mov;
        let p = FragmentProgram::decode(&r).unwrap();
        assert_eq!(p.levels.len(), 2);
        let mut st = FragmentState::default();
        st.regs[0] = v4(0.1, 0.2, 0.3, 0.4);
        p.run(&mut st, &[[0; 4]; CONSTS], &mut Probe);
        assert_eq!(st.regs[1], [c(0.1), c(0.2), c(5.0), c(1.0)]);
        assert_eq!(&st.regs[3][..3], &[c(0.1), c(0.2), c(5.0)]);
        assert_eq!(st.regs[2], [c(0.1), c(0.2), c(7.0), c(2.0)]);
        assert_eq!(&st.regs[4][..3], &[c(0.1), c(0.2), c(7.0)]);
        // With FIRST_TEX clear the first level skips its fetch.
        r.config = 1;
        let p = FragmentProgram::decode(&r).unwrap();
        assert!(p.levels[0].tex.is_empty() && p.levels[1].tex.len() == 1);
        // TEXKILL: any negative component.
        let mut r = FragmentRegs::default();
        r.config = 8;
        r.tex_inst[0] = 0 | 2 << 15;
        let p = FragmentProgram::decode(&r).unwrap();
        let mut st = FragmentState::default();
        st.regs[0] = v4(1.0, 1.0, 1.0, 1.0);
        p.run(&mut st, &[[0; 4]; CONSTS], &mut NoTextures);
        assert!(!st.kill);
        st.regs[0] = v4(1.0, 1.0, 1.0, -1.0);
        p.run(&mut st, &[[0; 4]; CONSTS], &mut NoTextures);
        assert!(st.kill);
    }

    #[test]
    fn decode_rejects_reserved_fields() {
        let mut r = FragmentRegs::default();
        r.alu_rgb_inst[0] = 6 << 23;
        assert_eq!(
            FragmentProgram::decode(&r).unwrap_err().what,
            "reserved colour opcode"
        );
        r.alu_rgb_inst[0] = 7 << 27;
        assert_eq!(
            FragmentProgram::decode(&r).unwrap_err().what,
            "reserved output modifier"
        );
        r.alu_rgb_inst[0] = 0;
        r.alu_alpha_inst[0] = 4 << 23;
        assert_eq!(
            FragmentProgram::decode(&r).unwrap_err().what,
            "reserved alpha opcode"
        );
        r.alu_alpha_inst[0] = 19;
        assert_eq!(
            FragmentProgram::decode(&r).unwrap_err().what,
            "reserved alpha operand select"
        );
        r.alu_alpha_inst[0] = 0;
        r.config = 4;
        assert!(FragmentProgram::decode(&r).is_err());
        r.config = 8;
        r.tex_inst[0] = 5 << 15;
        assert_eq!(
            FragmentProgram::decode(&r).unwrap_err().what,
            "reserved texture opcode"
        );
        r.tex_inst[0] = 0;
        r.config = 0;
        r.code_addr[3] = 63 << 6 | 1;
        assert!(FragmentProgram::decode(&r).is_err());
    }

    #[test]
    fn hash_follows_the_program() {
        let mut r = FragmentRegs::default();
        let h0 = FragmentProgram::decode(&r).unwrap().hash;
        assert_eq!(FragmentProgram::decode(&r).unwrap().hash, h0);
        // Words outside the executed segment do not matter; the NOP bit does not.
        r.alu_rgb_inst[5] = 1;
        r.alu_rgb_inst[0] = 1 << 31;
        assert_eq!(FragmentProgram::decode(&r).unwrap().hash, h0);
        r.alu_rgb_inst[0] = 1;
        assert_ne!(FragmentProgram::decode(&r).unwrap().hash, h0);
    }
}
