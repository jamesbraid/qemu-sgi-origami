// SPDX-License-Identifier: BSD-3-Clause
//! Vertex unit (PVS): instruction decoder and CPU interpreter.
//!
//! Layouts and operation definitions are AMD's R5xx Acceleration guide, section
//! 7.5, which describes the R300 model plus R5xx additions; only the opcodes it
//! shares with the R300 are accepted. The source and destination bits it labels
//! "for R5xx VS3.0" (absolute value, the two saturates) are decoded for the R300
//! too: an *inferred* transfer.
//!
//! The unit runs on [`FP32`], truncating, with no infinities or NaNs. This is
//! *inferred*, not R300 evidence: AMD gives IEEE floats for PVS inputs and the
//! R3xx register guide's guard-band registers are 32-bit floats, but nothing
//! states the PVS's internal width or rounding (the "IEEE 23-bit 1/x" statement
//! is the viewport-transform reciprocal engine, not the `RCP` instruction).
//! Change [`F`] to run it on fp24 if R300 evidence says so.
//!
//! Not modelled, and reported as a decode error: flow control (jump, loop,
//! subroutine and the loop index), predication, sine and cosine, and the
//! R5xx-only opcodes.
//!
//! Choices the guide leaves open (all *approximation*):
//! - a source is swizzled, then absolute-valued, then negated;
//! - the three scalar operands of a math instruction are the w components of
//!   source operands 0, 1 and 2; the two of a dual-math instruction are its
//!   operand's swizzled x and y, with the second repeated as the third;
//! - a read outside a register file is zero, a write outside is dropped;
//! - writing A0 stores the floor (or rounded floor) clamped to -256..255;
//! - selects 6 and 7 are reserved, except on components no kept result lane reads (Mesa writes 7).

use super::float::{Format, FP32};

pub const F: Format = FP32;
pub const INSTS: usize = 256;
pub const CONSTS: usize = 256;
pub const INPUTS: usize = 32;
pub const TEMPS: usize = 32;
pub const ALT_TEMPS: usize = 20;
pub const OUTPUTS: usize = 32;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DecodeError {
    pub what: &'static str,
    pub index: usize,
    pub value: u32,
}

fn err<T>(what: &'static str, index: usize, value: u32) -> Result<T, DecodeError> {
    Err(DecodeError { what, index, value })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum File {
    Temp,
    Input,
    Const,
    AltTemp,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Src {
    pub file: File,
    pub offset: u16,
    /// Component of A0 added to the offset, if the operand is relative.
    pub relative: Option<u8>,
    pub swz: [u8; 4],
    pub abs: bool,
    pub neg: [bool; 4],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DstFile {
    Temp,
    A0,
    Out,
    OutReplX,
    AltTemp,
    Input,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Dst {
    pub file: DstFile,
    pub offset: u8,
    pub relative: Option<u8>,
    pub mask: u8,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VecOp {
    Nop,
    Dot,
    Mul,
    Add,
    Mad,
    Dst,
    Frc,
    Max,
    Min,
    Sge,
    Slt,
    Mad2x,
    MulClamp,
    Flt2Fix,
    Flt2FixRnd,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MathOp {
    Nop,
    Exp2Dx,
    Log2Dx,
    ExpEFf,
    LightCoeff,
    PowFf,
    RcpDx,
    RcpFf,
    RsqDx,
    RsqFf,
    Mul,
    Exp2Full,
    Log2Full,
    PowClampB,
    PowClampB1,
    PowClamp01,
}

impl VecOp {
    /// The opcode field value.
    pub fn code(self) -> u32 {
        self as u32
    }
}

impl MathOp {
    /// The opcode field value.
    pub fn code(self) -> u32 {
        self as u32
    }
}

/// The second engine of a dual-math instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DualMath {
    pub op: MathOp,
    pub src: Src,
    /// Alternate temporary 0 to 3 the result goes to, and the component.
    pub dst: u8,
    pub comp: u8,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Vector(VecOp),
    Math(MathOp),
    Dual(VecOp, DualMath),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Inst {
    pub kind: Kind,
    pub dst: Dst,
    pub src: [Src; 3],
    pub ve_sat: bool,
    pub me_sat: bool,
    pub words: [u32; 4],
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VertexProgram {
    pub insts: Vec<Inst>,
    /// The program's words, and FNV-1a of them; the translation cache key.
    pub key: Vec<u32>,
    pub hash: u64,
}

fn decode_vec_op(code: u32, index: usize) -> Result<VecOp, DecodeError> {
    Ok(match code {
        0 => VecOp::Nop,
        1 => VecOp::Dot,
        2 => VecOp::Mul,
        3 => VecOp::Add,
        4 => VecOp::Mad,
        5 => VecOp::Dst,
        6 => VecOp::Frc,
        7 => VecOp::Max,
        8 => VecOp::Min,
        9 => VecOp::Sge,
        10 => VecOp::Slt,
        11 => VecOp::Mad2x,
        12 => VecOp::MulClamp,
        13 => VecOp::Flt2Fix,
        14 => VecOp::Flt2FixRnd,
        v => return err("opcode not on the R300 vector engine", index, v),
    })
}

fn decode_math_op(code: u32, index: usize) -> Result<MathOp, DecodeError> {
    Ok(match code {
        0 => MathOp::Nop,
        1 => MathOp::Exp2Dx,
        2 => MathOp::Log2Dx,
        3 => MathOp::ExpEFf,
        4 => MathOp::LightCoeff,
        5 => MathOp::PowFf,
        6 => MathOp::RcpDx,
        7 => MathOp::RcpFf,
        8 => MathOp::RsqDx,
        9 => MathOp::RsqFf,
        10 => MathOp::Mul,
        11 => MathOp::Exp2Full,
        12 => MathOp::Log2Full,
        13 => MathOp::PowClampB,
        14 => MathOp::PowClampB1,
        15 => MathOp::PowClamp01,
        16 | 17 => return err("sine and cosine are not modelled", index, code),
        v => return err("opcode not on the R300 math engine", index, v),
    })
}

fn decode_src(w: u32, index: usize) -> Result<Src, DecodeError> {
    let mode = ((w >> 31) & 1) << 1 | ((w >> 4) & 1);
    let relative = match mode {
        0 => None,
        1 => Some(((w >> 29) & 3) as u8),
        _ => return err("loop-index addressing is not modelled", index, w),
    };
    let swz = [(w >> 13) & 7, (w >> 16) & 7, (w >> 19) & 7, (w >> 22) & 7];
    Ok(Src {
        file: match w & 3 {
            0 => File::Temp,
            1 => File::Input,
            2 => File::Const,
            _ => File::AltTemp,
        },
        offset: ((w >> 5) & 0xff) as u16,
        relative,
        swz: swz.map(|s| s as u8),
        abs: (w >> 3) & 1 != 0,
        neg: [
            (w >> 25) & 1 != 0,
            (w >> 26) & 1 != 0,
            (w >> 27) & 1 != 0,
            (w >> 28) & 1 != 0,
        ],
    })
}

/// Selects 6 and 7 are reserved. Mesa writes 7 for components the destination mask drops, so only a
/// component the instruction reads into a kept result lane must name 0 to 5.
fn check_selects(s: &Src, live: [bool; 4], index: usize) -> Result<(), DecodeError> {
    match (0..4).find(|&i| live[i] && s.swz[i] > 5) {
        Some(i) => err("reserved swizzle select", index, s.swz[i] as u32),
        None => Ok(()),
    }
}

/// The source components a result can depend on: lane by lane for the arithmetic that works that
/// way, the whole operand for the rest (dot, distance, clamped multiply), w for the math engine.
fn live_lanes(kind: &Kind, dst: &Dst) -> [bool; 4] {
    let per_lane = |op: &VecOp| !matches!(op, VecOp::Dot | VecOp::Dst | VecOp::MulClamp);
    match kind {
        Kind::Vector(op) if per_lane(op) => {
            let m = dst.mask | (dst.file == DstFile::OutReplX) as u8;
            [0, 1, 2, 3].map(|i| m >> i & 1 != 0)
        }
        Kind::Math(_) => [false, false, false, true],
        _ => [true; 4],
    }
}

fn decode_inst(words: [u32; 4], index: usize) -> Result<Inst, DecodeError> {
    let d = words[0];
    let mode = ((d >> 12) & 1) << 1 | (d >> 31);
    let relative = match mode {
        0 => None,
        1 => Some(((d >> 29) & 3) as u8),
        _ => return err("loop-index addressing is not modelled", index, d),
    };
    if (d >> 26) & 1 != 0 {
        return err("predication is not modelled", index, d);
    }
    let file = match (d >> 8) & 15 {
        0 => DstFile::Temp,
        1 => DstFile::A0,
        2 => DstFile::Out,
        3 => DstFile::OutReplX,
        4 => DstFile::AltTemp,
        5 => DstFile::Input,
        v => return err("reserved destination file", index, v),
    };
    let dst = Dst {
        file,
        offset: ((d >> 13) & 0x7f) as u8,
        relative,
        mask: ((d >> 20) & 15) as u8,
    };
    if matches!(file, DstFile::Out | DstFile::OutReplX)
        && dst.offset as usize >= OUTPUTS
        && relative.is_none()
    {
        return err(
            "output offset past the output file",
            index,
            dst.offset as u32,
        );
    }
    let code = d & 63;
    let kind = if (d >> 28) & 1 != 0 {
        // Dual math: the third source word carries the math engine's operand.
        let m = words[3];
        let vop = decode_vec_op(code, index)?;
        let keep = 3 | 1 << 3 | 1 << 4 | 0xff << 5 | 0x3f << 13 | 3 << 25 | 3 << 29 | 1 << 31;
        let mut src = decode_src(m & keep, index)?;
        check_selects(&src, [true; 4], index)?;
        // Only the x and y swizzles exist; the others repeat.
        src.swz = [src.swz[0], src.swz[1], 4, 4];
        src.neg = [src.neg[0], src.neg[1], false, false];
        Kind::Dual(
            vop,
            DualMath {
                op: decode_math_op(((m >> 2) & 1) << 4 | ((m >> 21) & 15), index)?,
                src,
                dst: ((m >> 19) & 3) as u8,
                comp: ((m >> 27) & 3) as u8,
            },
        )
    } else if (d >> 6) & 1 != 0 {
        Kind::Math(decode_math_op(code, index)?)
    } else if (d >> 7) & 1 != 0 {
        match code {
            0 => Kind::Vector(VecOp::Mad),
            1 => Kind::Vector(VecOp::Mad2x),
            v => return err("reserved macro opcode", index, v),
        }
    } else {
        Kind::Vector(decode_vec_op(code, index)?)
    };
    let dual = matches!(kind, Kind::Dual(..));
    let mut src = [
        decode_src(words[1], index)?,
        decode_src(words[2], index)?,
        decode_src(words[3] & if dual { 0 } else { !0 }, index)?,
    ];
    if dual {
        // The operand slot is the math engine's; give the vector engine a harmless one.
        src[2] = src[1];
    }
    let live = live_lanes(&kind, &dst);
    for s in &src {
        check_selects(s, live, index)?;
    }
    Ok(Inst {
        kind,
        dst,
        src,
        ve_sat: (d >> 24) & 1 != 0,
        me_sat: (d >> 25) & 1 != 0,
        words,
    })
}

impl VertexProgram {
    pub fn decode(words: &[[u32; 4]]) -> Result<VertexProgram, DecodeError> {
        if words.len() > INSTS {
            return err("program longer than the code store", words.len(), 0);
        }
        let mut key = Vec::with_capacity(words.len() * 4);
        let mut insts = Vec::with_capacity(words.len());
        for (i, w) in words.iter().enumerate() {
            key.extend_from_slice(w);
            insts.push(decode_inst(*w, i)?);
        }
        let hash = super::fragment::fnv_words(&key);
        Ok(VertexProgram { insts, key, hash })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VertexState {
    pub input: [[u32; 4]; INPUTS],
    pub temp: [[u32; 4]; TEMPS],
    pub alt: [[u32; 4]; ALT_TEMPS],
    pub a0: [i32; 4],
    pub out: [[u32; 4]; OUTPUTS],
}

impl Default for VertexState {
    fn default() -> Self {
        VertexState {
            input: [[0; 4]; INPUTS],
            temp: [[0; 4]; TEMPS],
            alt: [[0; 4]; ALT_TEMPS],
            a0: [0; 4],
            out: [[0; 4]; OUTPUTS],
        }
    }
}

fn read(st: &VertexState, consts: &[[u32; 4]; CONSTS], s: &Src) -> [u32; 4] {
    let idx = s.offset as i32 + s.relative.map_or(0, |c| st.a0[c as usize]);
    let (arr, n): (&[[u32; 4]], usize) = match s.file {
        File::Temp => (&st.temp, TEMPS),
        File::Input => (&st.input, INPUTS),
        File::Const => (consts, CONSTS),
        File::AltTemp => (&st.alt, ALT_TEMPS),
    };
    let v = if idx >= 0 && (idx as usize) < n {
        arr[idx as usize]
    } else {
        [0; 4]
    };
    let one = F.one();
    let mut out = [0; 4];
    for i in 0..4 {
        let x = match s.swz[i] {
            0..=3 => F.canon(v[s.swz[i] as usize]),
            4 => 0,
            _ => one,
        };
        let x = if s.abs { F.abs(x) } else { x };
        out[i] = if s.neg[i] { F.neg(x) } else { x };
    }
    out
}

fn dot4(a: [u32; 4], b: [u32; 4]) -> u32 {
    let mut s = F.mul(a[0], b[0]);
    for i in 1..4 {
        s = F.add(s, F.mul(a[i], b[i]));
    }
    s
}

pub fn vector_op(op: VecOp, a: [u32; 4], b: [u32; 4], c: [u32; 4]) -> [u32; 4] {
    let each = |f: &dyn Fn(usize) -> u32| [f(0), f(1), f(2), f(3)];
    let one = F.one();
    match op {
        VecOp::Nop => [0; 4],
        VecOp::Dot => [dot4(a, b); 4],
        VecOp::Mul => each(&|i| F.mul(a[i], b[i])),
        VecOp::Add => each(&|i| F.add(a[i], b[i])),
        VecOp::Mad => each(&|i| F.mad(a[i], b[i], c[i])),
        VecOp::Dst => [one, F.mul(a[1], b[1]), a[2], b[3]],
        VecOp::Frc => each(&|i| F.frac(a[i])),
        VecOp::Max => each(&|i| F.max(a[i], b[i])),
        VecOp::Min => each(&|i| F.min(a[i], b[i])),
        VecOp::Sge => each(&|i| if F.le(b[i], a[i]) { one } else { 0 }),
        VecOp::Slt => each(&|i| if F.lt(a[i], b[i]) { one } else { 0 }),
        VecOp::Mad2x => each(&|i| F.add(F.scale(F.mul(a[i], b[i]), 1), c[i])),
        VecOp::MulClamp => {
            let r = if F.lt(c[3], F.mul(a[3], b[3])) {
                c[3]
            } else {
                let p = F.mul(a[0], b[0]);
                if F.le(p, c[0]) {
                    c[0]
                } else {
                    p
                }
            };
            [r; 4]
        }
        VecOp::Flt2Fix => each(&|i| F.floor(a[i])),
        VecOp::Flt2FixRnd => each(&|i| F.floor(F.add(a[i], F.scale(one, -1)))),
    }
}

/// Math engine on its three scalar operands (A, B, C), result in all four lanes.
pub fn math_op(op: MathOp, a: u32, b: u32, c: u32) -> [u32; 4] {
    let one = F.one();
    let log2e = F.from_f32_bits(0x3fb8_aa3b);
    match op {
        MathOp::Nop => [0; 4],
        MathOp::Exp2Dx => [
            F.ex2(F.floor(a)),
            if F.lt(F.from_i32(128), a) {
                0
            } else {
                F.frac(a)
            },
            F.ex2(a),
            one,
        ],
        MathOp::Log2Dx => {
            if F.is_zero(a) {
                [F.max_finite(1), one, F.max_finite(1), one]
            } else {
                // Unbiased exponent as a float, mantissa in [1, 2), log2|a|.
                let e = (F.abs(a) >> F_MAN) as i32 - F.bias;
                let m = (F.abs(a) & ((1 << F_MAN) - 1)) | one;
                [F.from_i32(e), m, F.lg2(a), one]
            }
        }
        MathOp::ExpEFf => [F.ex2(F.mul(c, log2e)); 4],
        MathOp::LightCoeff => {
            let zero = 0;
            let y = F.max(b, zero);
            let z = if F.lt(zero, b) {
                let p = F.min(F.max(c, F.from_i32(-128)), F.from_i32(128));
                F.pow(F.max(a, zero), p)
            } else {
                zero
            };
            [one, y, z, one]
        }
        MathOp::PowFf => [F.pow(a, c); 4],
        MathOp::RcpDx => [F.rcp(a); 4],
        MathOp::RcpFf => [if F.is_zero(a) { 0 } else { F.rcp(a) }; 4],
        MathOp::RsqDx => [F.rsq(a); 4],
        MathOp::RsqFf => [if F.is_zero(a) { 0 } else { F.rsq(a) }; 4],
        MathOp::Mul => [F.mul(a, b); 4],
        MathOp::Exp2Full => [F.ex2(a); 4],
        MathOp::Log2Full => [F.lg2(a); 4],
        MathOp::PowClampB => [if F.lt(a, b) { 0 } else { F.pow(a, c) }; 4],
        MathOp::PowClampB1 => {
            [if F.lt(a, b) {
                0
            } else if F.lt(one, a) {
                one
            } else {
                F.pow(a, c)
            }; 4]
        }
        MathOp::PowClamp01 => {
            [if F.le(a, 0) {
                0
            } else if F.lt(one, a) {
                one
            } else {
                F.pow(a, c)
            }; 4]
        }
    }
}

const F_MAN: u32 = F.man_bits;

fn clamp_a0(x: u32) -> i32 {
    // x is already floored; convert the integer-valued float.
    let neg = F.is_neg(x);
    let v = F.abs(x);
    let e = (v >> F_MAN) as i32 - F.bias;
    let mag: i64 = if F.is_zero(v) || e < 0 {
        0
    } else if e >= 20 {
        1 << 20
    } else {
        (((1u32 << F_MAN) | (v & ((1 << F_MAN) - 1))) >> (F_MAN as i32 - e).max(0)) as i64
    };
    let n = if neg { -mag } else { mag };
    n.clamp(-256, 255) as i32
}

fn write(st: &mut VertexState, d: &Dst, v: [u32; 4], a0_ok: bool) {
    let idx = d.offset as i32 + d.relative.map_or(0, |c| st.a0[c as usize]);
    if idx < 0 {
        return;
    }
    let idx = idx as usize;
    let mut v = v;
    if d.file == DstFile::OutReplX {
        v = [v[0]; 4];
    }
    let arr: &mut [[u32; 4]] = match d.file {
        DstFile::Temp => &mut st.temp,
        DstFile::Out | DstFile::OutReplX => &mut st.out,
        DstFile::AltTemp => &mut st.alt,
        DstFile::Input => &mut st.input,
        DstFile::A0 => {
            if a0_ok {
                for (c, a) in st.a0.iter_mut().enumerate() {
                    if d.mask >> c & 1 != 0 {
                        *a = clamp_a0(v[c]);
                    }
                }
            }
            return;
        }
    };
    if idx >= arr.len() {
        return;
    }
    for (c, x) in arr[idx].iter_mut().enumerate() {
        if d.mask >> c & 1 != 0 {
            *x = v[c];
        }
    }
}

fn sat4(v: [u32; 4]) -> [u32; 4] {
    v.map(|x| F.sat(x))
}

impl Inst {
    pub fn run(&self, st: &mut VertexState, consts: &[[u32; 4]; CONSTS]) {
        let a = read(st, consts, &self.src[0]);
        let b = read(st, consts, &self.src[1]);
        match self.kind {
            Kind::Vector(op) => {
                let c = read(st, consts, &self.src[2]);
                let mut r = vector_op(op, a, b, c);
                if self.ve_sat {
                    r = sat4(r);
                }
                write(
                    st,
                    &self.dst,
                    r,
                    matches!(op, VecOp::Flt2Fix | VecOp::Flt2FixRnd),
                );
            }
            Kind::Math(op) => {
                let c = read(st, consts, &self.src[2]);
                let mut r = math_op(op, a[3], b[3], c[3]);
                if self.me_sat {
                    r = sat4(r);
                }
                write(st, &self.dst, r, false);
            }
            Kind::Dual(op, m) => {
                let mut r = vector_op(op, a, b, [0; 4]);
                if self.ve_sat {
                    r = sat4(r);
                }
                let s = read(st, consts, &m.src);
                let (s0, s1) = (s[0], s[1]);
                let (ma, mb, mc) = if arity(m.op) == 2 {
                    (s0, s1, s1)
                } else {
                    (s0, s0, s0)
                };
                let mut mr = math_op(m.op, ma, mb, mc);
                if self.me_sat {
                    mr = sat4(mr);
                }
                write(
                    st,
                    &self.dst,
                    r,
                    matches!(op, VecOp::Flt2Fix | VecOp::Flt2FixRnd),
                );
                let mut v = [0; 4];
                v[m.comp as usize] = mr[m.comp as usize];
                let d = Dst {
                    file: DstFile::AltTemp,
                    offset: m.dst,
                    relative: None,
                    mask: 1 << m.comp,
                };
                write(st, &d, v, false);
            }
        }
    }
}

/// How many scalar operands a math op reads.
pub fn arity(op: MathOp) -> u32 {
    match op {
        MathOp::PowFf | MathOp::Mul | MathOp::PowClamp01 => 2,
        MathOp::LightCoeff | MathOp::PowClampB | MathOp::PowClampB1 => 3,
        _ => 1,
    }
}

impl VertexProgram {
    pub fn run(&self, st: &mut VertexState, consts: &[[u32; 4]; CONSTS]) {
        for i in &self.insts {
            i.run(st, consts);
        }
    }
}

#[cfg(test)]
#[allow(clippy::identity_op, clippy::field_reassign_with_default)]
mod tests {
    use super::*;

    fn c(v: f32) -> u32 {
        v.to_bits()
    }

    fn v4(a: f32, b: f32, cc: f32, d: f32) -> [u32; 4] {
        [c(a), c(b), c(cc), c(d)]
    }

    /// Source operand word.
    fn src(file: u32, offset: u32, swz: [u32; 4], neg: u32) -> u32 {
        file | offset << 5 | swz[0] << 13 | swz[1] << 16 | swz[2] << 19 | swz[3] << 22 | neg << 25
    }

    const XYZW: [u32; 4] = [0, 1, 2, 3];

    /// Opcode and destination word: file 0 temp, 2 output.
    fn dst(op: u32, math: bool, file: u32, offset: u32, mask: u32) -> u32 {
        op | (math as u32) << 6 | file << 8 | offset << 13 | mask << 20
    }

    fn run(words: &[[u32; 4]], st: &mut VertexState, consts: &[[u32; 4]; CONSTS]) {
        VertexProgram::decode(words).unwrap().run(st, consts);
    }

    fn consts() -> [[u32; 4]; CONSTS] {
        let mut k = [[0; 4]; CONSTS];
        k[0] = v4(1.0, 2.0, 3.0, 4.0);
        k[1] = v4(0.5, 0.25, -2.0, 8.0);
        k[2] = v4(10.0, 20.0, 30.0, 40.0);
        k
    }

    fn vec1(op: u32, ops: [u32; 3]) -> [u32; 4] {
        [dst(op, false, 0, 0, 15), ops[0], ops[1], ops[2]]
    }

    #[test]
    fn vector_ops_by_hand() {
        let k = consts();
        let a = src(2, 0, XYZW, 0);
        let b = src(2, 1, XYZW, 0);
        let cc = src(2, 2, XYZW, 0);
        let go = |op| {
            let mut st = VertexState::default();
            run(&[vec1(op, [a, b, cc])], &mut st, &k);
            st.temp[0]
        };
        assert_eq!(go(1), [c(0.5 + 0.5 - 6.0 + 32.0); 4]);
        assert_eq!(go(2), v4(0.5, 0.5, -6.0, 32.0));
        assert_eq!(go(3), v4(1.5, 2.25, 1.0, 12.0));
        assert_eq!(go(4), v4(10.5, 20.5, 24.0, 72.0));
        assert_eq!(go(5), v4(1.0, 0.5, 3.0, 8.0));
        assert_eq!(go(6), v4(0.0, 0.0, 0.0, 0.0));
        assert_eq!(go(7), v4(1.0, 2.0, 3.0, 8.0));
        assert_eq!(go(8), v4(0.5, 0.25, -2.0, 4.0));
        assert_eq!(go(9), v4(1.0, 1.0, 1.0, 0.0));
        assert_eq!(go(10), v4(0.0, 0.0, 0.0, 1.0));
    }

    #[test]
    fn mad2x_and_multiply_clamp_and_flt2fix() {
        let k = consts();
        let a = src(2, 0, XYZW, 0);
        let b = src(2, 1, XYZW, 0);
        let cc = src(2, 2, XYZW, 0);
        let go = |op, ops: [u32; 3]| {
            let mut st = VertexState::default();
            run(&[vec1(op, ops)], &mut st, &k);
            st
        };
        // 2 * (a*b) + c = 2 * (0.5, 0.5, -6, 32) + (10, 20, 30, 40).
        assert_eq!(go(11, [a, b, cc]).temp[0], v4(11.0, 21.0, 18.0, 104.0));
        // The macro form (bit 7) of opcodes 0 and 1 is the same pair.
        let mut st = VertexState::default();
        run(&[[0 | 1 << 7 | 15 << 20, a, b, cc]], &mut st, &k);
        assert_eq!(st.temp[0], v4(10.5, 20.5, 24.0, 72.0));
        let mut st = VertexState::default();
        run(&[[1 | 1 << 7 | 15 << 20, a, b, cc]], &mut st, &k);
        assert_eq!(st.temp[0], v4(11.0, 21.0, 18.0, 104.0));
        // MULTIPLY_CLAMP: c.w = 40 < a.w*b.w = 32? no; c.x=10 >= a.x*b.x=0.5 -> c.x = 10 everywhere.
        assert_eq!(go(12, [a, b, cc]).temp[0], [c(10.0); 4]);
        // With c.w below the product the result is c.w.
        let small = src(2, 0, [3, 3, 3, 3], 0); // 4.0 everywhere
        assert_eq!(go(12, [a, b, small]).temp[0], [c(4.0); 4]);
        // FLT2FIX of (-1.5 -> -2, 0.5 -> 0) and the rounding form (-1.5 -> -1, 0.5 -> 1).
        let mut k2 = k;
        k2[3] = v4(-1.5, 0.5, 2.5, -0.25);
        let f = src(2, 3, XYZW, 0);
        let mut st = VertexState::default();
        run(&[vec1(13, [f, f, f])], &mut st, &k2);
        assert_eq!(st.temp[0], v4(-2.0, 0.0, 2.0, -1.0));
        run(&[vec1(14, [f, f, f])], &mut st, &k2);
        assert_eq!(st.temp[0], v4(-1.0, 1.0, 3.0, 0.0));
        // Writing A0: -1.5 floors to -2, clamp keeps it.
        let mut st = VertexState::default();
        run(&[[dst(13, false, 1, 0, 15), f, f, f]], &mut st, &k2);
        assert_eq!(st.a0, [-2, 0, 2, -1]);
        let mut k3 = k;
        k3[3] = v4(1000.0, -1000.0, 255.0, 0.0);
        let mut st = VertexState::default();
        run(&[[dst(13, false, 1, 0, 15), f, f, f]], &mut st, &k3);
        assert_eq!(st.a0, [255, -256, 255, 0]);
    }

    #[test]
    fn swizzle_negate_abs_and_force() {
        let k = consts();
        let go = |s: u32| {
            let mut st = VertexState::default();
            // ADD s + 0 (0 from force-zero swizzles).
            let z = src(2, 0, [4, 4, 4, 4], 0);
            run(&[vec1(3, [s, z, z])], &mut st, &k);
            st.temp[0]
        };
        assert_eq!(go(src(2, 1, [3, 2, 1, 0], 0)), v4(8.0, -2.0, 0.25, 0.5));
        assert_eq!(go(src(2, 1, [5, 5, 4, 3], 0)), v4(1.0, 1.0, 0.0, 8.0));
        assert_eq!(go(src(2, 1, XYZW, 0b0101)), v4(-0.5, 0.25, 2.0, 8.0));
        // abs first, then negate: -|x| on lane z.
        assert_eq!(
            go(src(2, 1, XYZW, 0b0100) | 1 << 3),
            v4(0.5, 0.25, -2.0, 8.0)
        );
    }

    #[test]
    fn math_ops_by_hand() {
        let mut k = consts();
        k[4] = v4(0.0, 0.0, 0.0, 4.0);
        k[5] = v4(0.0, 0.0, 0.0, 3.0);
        k[6] = v4(0.0, 0.0, 0.0, 0.0);
        k[7] = v4(0.0, 0.0, 0.0, 2.5);
        k[8] = v4(0.0, 0.0, 0.0, 8.0);
        k[9] = v4(0.0, 0.0, 0.0, 2.0);
        k[10] = v4(0.0, 0.0, 0.0, 1.0);
        let w4 = src(2, 4, XYZW, 0);
        let w3 = src(2, 5, XYZW, 0);
        let w0 = src(2, 6, XYZW, 0);
        let w25 = src(2, 7, XYZW, 0);
        let w8 = src(2, 8, XYZW, 0);
        let go = |op: u32, ops: [u32; 3]| {
            let mut st = VertexState::default();
            run(
                &[[dst(op, true, 0, 0, 15), ops[0], ops[1], ops[2]]],
                &mut st,
                &k,
            );
            st.temp[0]
        };
        assert_eq!(go(1, [w3, w3, w3]), v4(8.0, 0.0, 8.0, 1.0)); // 2^floor, frac, 2^x, 1
        assert_eq!(
            go(1, [w25, w25, w25]),
            [c(4.0), c(0.5), F.ex2(c(2.5)), c(1.0)]
        );
        assert_eq!(go(2, [w8, w8, w8]), v4(3.0, 1.0, 3.0, 1.0)); // exponent, mantissa, log2, 1
        assert_eq!(
            go(2, [w0, w0, w0]),
            [F.max_finite(1), c(1.0), F.max_finite(1), c(1.0)]
        );
        assert_eq!(go(6, [w4, w4, w4]), [c(0.25); 4]);
        assert_eq!(go(6, [w0, w0, w0]), [F.max_finite(0); 4]);
        assert_eq!(go(7, [w0, w0, w0]), [0; 4]);
        assert_eq!(go(8, [w4, w4, w4]), [c(0.5); 4]);
        assert_eq!(go(9, [w0, w0, w0]), [0; 4]);
        assert_eq!(go(10, [w3, w4, w4]), [c(12.0); 4]);
        assert_eq!(go(11, [w3, w3, w3]), [c(8.0); 4]);
        assert_eq!(go(12, [w8, w8, w8]), [c(3.0); 4]);
        // POW: base on A, power on C. 2^3.
        let w2 = src(2, 9, XYZW, 0);
        let go2 = go;
        assert_eq!(go2(5, [w2, w3, w3]), [c(8.0); 4]);
        // Light coefficients: (1, max(b,0), b > 0 ? max(a,0)^c : 0, 1) with a = 2, b = 3, c = 3.
        assert_eq!(go2(4, [w2, w3, w3]), [c(1.0), c(3.0), c(8.0), c(1.0)]);
        // POW clamps: a < b gives 0; a > 1 gives 1 for B1; a <= 0 gives 0 for 01.
        assert_eq!(go2(13, [w2, w3, w3]), [0; 4]);
        assert_eq!(go2(14, [w2, w0, w3]), [c(1.0); 4]);
        assert_eq!(go2(15, [w0, w0, w3]), [0; 4]);
        // EXP_E on 1.0 (power operand C): 2^(1.0 * log2 e) within an ulp of e.
        let w1 = src(2, 10, XYZW, 0);
        let mut st = VertexState::default();
        run(&[[dst(3, true, 0, 0, 15), w1, w1, w1]], &mut st, &k);
        assert!((f32::from_bits(st.temp[0][0]) - std::f32::consts::E).abs() < 3e-7);
        // EXP_E: e^0 = 1 for a zero operand.
        assert_eq!(go2(3, [w0, w0, w0]), [c(1.0); 4]);
    }

    #[test]
    fn dual_math_writes_alt_temp() {
        let k = consts();
        // Vector ADD of consts 0 and 1 to temp 0, and in the same instruction RCP of
        // constant 2's x (10) into alt temp 2, component y.
        let a = src(2, 0, XYZW, 0);
        let b = src(2, 1, XYZW, 0);
        let m = 2 | 2 << 5 | 0 << 13 | 0 << 16 | 6 << 21 | 2 << 19 | 1 << 27; // file const, offset 2, swz x y, op 6 (RCP DX), dst 2, comp y
        let mut st = VertexState::default();
        run(&[[dst(3, false, 0, 0, 15) | 1 << 28, a, b, m]], &mut st, &k);
        assert_eq!(st.temp[0], v4(1.5, 2.25, 1.0, 12.0));
        assert_eq!(st.alt[2][1], F.rcp(c(10.0)));
        assert_eq!(st.alt[2][0], 0);
        // The math opcode MSB (bit 2) selects 16 and up, none of which is modelled.
        assert!(
            VertexProgram::decode(&[[dst(3, false, 0, 0, 15) | 1 << 28, a, b, m | 1 << 2]])
                .is_err()
        );
    }

    #[test]
    fn relative_addressing_and_output_files() {
        let mut k = consts();
        k[10] = v4(7.0, 7.0, 7.0, 7.0);
        let mut st = VertexState::default();
        st.a0 = [8, 0, 0, 0];
        // MOV (ADD with zero) constant[2 + a0.x] to output 3 with X replicated, mask all.
        let rel = src(2, 2, XYZW, 0) | 1 << 4;
        let z = src(2, 0, [4, 4, 4, 4], 0);
        run(&[[dst(3, false, 3, 3, 15), rel, z, z]], &mut st, &k);
        assert_eq!(st.out[3], [c(7.0); 4]);
        // Out of range relative reads are zero.
        st.a0 = [250, 0, 0, 0];
        run(&[[dst(3, false, 2, 4, 15), rel, z, z]], &mut st, &k);
        assert_eq!(st.out[4], [0; 4]);
        // Write mask: only y and w.
        let mut st = VertexState::default();
        run(
            &[[dst(3, false, 2, 0, 0b1010), src(2, 0, XYZW, 0), z, z]],
            &mut st,
            &k,
        );
        assert_eq!(st.out[0], [0, c(2.0), 0, c(4.0)]);
    }

    #[test]
    fn saturate_per_engine() {
        let k = consts();
        let a = src(2, 0, XYZW, 0);
        let mut st = VertexState::default();
        let z = src(2, 0, [4, 4, 4, 4], 0);
        run(&[[dst(3, false, 0, 0, 15) | 1 << 24, a, z, z]], &mut st, &k);
        assert_eq!(st.temp[0], [c(1.0); 4]);
        // Math engine saturate leaves a vector op alone.
        let mut st = VertexState::default();
        run(&[[dst(3, false, 0, 0, 15) | 1 << 25, a, z, z]], &mut st, &k);
        assert_eq!(st.temp[0], v4(1.0, 2.0, 3.0, 4.0));
    }

    #[test]
    fn decode_rejects_unmodelled_features() {
        let a = src(2, 0, XYZW, 0);
        let e = |w: [u32; 4]| VertexProgram::decode(&[w]).unwrap_err().what;
        assert_eq!(
            e(vec1(15, [a, a, a])),
            "opcode not on the R300 vector engine"
        );
        assert_eq!(
            e([dst(18, true, 0, 0, 15), a, a, a]),
            "opcode not on the R300 math engine"
        );
        assert_eq!(
            e([dst(16, true, 0, 0, 15), a, a, a]),
            "sine and cosine are not modelled"
        );
        assert_eq!(
            e([dst(3, false, 0, 0, 15) | 1 << 26, a, a, a]),
            "predication is not modelled"
        );
        assert_eq!(
            e([dst(3, false, 0, 0, 15), a | 1 << 31, a, a]),
            "loop-index addressing is not modelled"
        );
        assert_eq!(
            e([dst(3, false, 0, 0, 15), src(2, 0, [6, 0, 0, 0], 0), a, a]),
            "reserved swizzle select"
        );
        assert_eq!(
            e([dst(3, false, 6, 0, 15), a, a, a]),
            "reserved destination file"
        );
        assert_eq!(
            e([dst(2, false, 2, 40, 15), a, a, a]),
            "output offset past the output file"
        );
        assert!(VertexProgram::decode(&vec![[0; 4]; 257]).is_err());
    }

    #[test]
    fn mesas_unused_select_is_legal_only_on_a_component_the_mask_drops() {
        // Mesa 26.2.4 on the Prism: a vec2 varying (mask xy, z and w select 7) and gl_PointSize
        // (mask x, y to w select 7); the instruction is an add with a zero second operand.
        let zero = 0x0124_8000;
        let vec2 = [0x0030_2203, 0x01f9_0021, zero | 0x21, zero | 0x21];
        let size = [0x0010_2203, 0x01ff_0002, zero | 2, zero | 2];
        let mut st = VertexState::default();
        st.input[1] = v4(0.25, 0.5, 0.75, 1.0);
        run(&[vec2], &mut st, &consts());
        assert_eq!(
            st.out[1],
            v4(0.25, 0.5, 0.0, 0.0),
            "z and w are not written"
        );
        let mut k = consts();
        k[0] = v4(6.0, 7.0, 8.0, 9.0);
        run(&[size], &mut st, &k);
        assert_eq!(st.out[1][0], c(6.0));
        // The same operands into a mask that keeps a select 7 component are still reserved.
        for w in [
            [vec2[0] | 4 << 20, vec2[1], zero, zero],
            [size[0] | 2 << 20, size[1], zero, zero],
        ] {
            assert_eq!(
                VertexProgram::decode(&[w]).unwrap_err().what,
                "reserved swizzle select"
            );
        }
    }

    #[test]
    fn selects_6_and_7_stay_reserved_where_the_instruction_reads_every_component() {
        let reserved = |w: [u32; 4]| VertexProgram::decode(&[w]).unwrap_err().what;
        let seven = src(2, 0, [0, 7, 7, 7], 0);
        let (a, z) = (src(2, 0, XYZW, 0), src(2, 0, [4; 4], 0));
        // A dot product reads all four lanes whatever the mask says.
        assert_eq!(
            reserved([dst(1, false, 0, 0, 1), seven, a, z]),
            "reserved swizzle select"
        );
        // So does a clamped multiply, and the math engine reads w of every operand.
        assert_eq!(
            reserved([dst(12, false, 0, 0, 1), seven, a, a]),
            "reserved swizzle select"
        );
        let w7 = src(2, 0, [0, 1, 2, 7], 0);
        assert_eq!(
            reserved([dst(7, true, 0, 0, 1), w7, z, z]),
            "reserved swizzle select"
        );
        assert!(VertexProgram::decode(&[[
            dst(7, true, 0, 0, 1),
            src(2, 0, [7, 7, 7, 3], 0),
            z,
            z
        ]])
        .is_ok());
        // The replicate-x output keeps x whatever the mask is.
        let x7 = src(2, 0, [7, 1, 2, 3], 0);
        assert_eq!(
            reserved([dst(3, false, 3, 0, 2), x7, z, z]),
            "reserved swizzle select"
        );
    }

    #[test]
    fn hash_follows_the_program() {
        let a = src(2, 0, XYZW, 0);
        let p = |op| VertexProgram::decode(&[vec1(op, [a, a, a])]).unwrap().hash;
        assert_eq!(p(3), p(3));
        assert_ne!(p(3), p(2));
    }
}
