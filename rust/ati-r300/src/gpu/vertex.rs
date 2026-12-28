// SPDX-License-Identifier: BSD-3-Clause
//! Vertex fetch and the microcoded vertex unit on the device: one kernel, built once. A program is
//! expanded into scalar micro-operations, so no program is ever compiled.

use crate::mem::BufSwap;
use crate::shader::float::FP32;
use crate::shader::vertex::{DstFile, File, Inst, Kind, MathOp, Src, VecOp, VertexProgram, CONSTS};
use crate::shader::wgsl_lib::soft_float_lib;

/// Words of a vertex's record with `Record::Outputs`: the 32 output registers.
pub const OUTPUT_WORDS: usize = 128;
/// Words with `Record::Registers`: outputs, temporaries, alternates, A0, inputs.
pub const REGISTER_WORDS: usize = 468;

const HEADER: usize = 16;
const NONE: u32 = u32::MAX;

/// The kernel: the fp32 library, its additions and `vertex.wgsl`.
pub fn source() -> String {
    [
        &soft_float_lib("f32", FP32),
        include_str!("fp32.wgsl"),
        include_str!("vertex.wgsl"),
    ]
    .concat()
}

/// Opcodes of `uop` in `vertex.wgsl`.
#[derive(Clone, Copy)]
enum Uop {
    Mov,
    Add,
    Mul,
    Neg,
    Canon,
    Floor,
    Ex2,
    Lg2,
    Rcp,
    Sqrt,
    Lt,
    IsZero,
    IsNeg,
    Sel,
    XorSign,
    Exponent,
    Mantissa,
    Sat,
}

// Work slots: sources, results, scratch and constants.
const A: u32 = 0;
const B: u32 = 4;
const C: u32 = 8;
const M: u32 = 12;
const R: u32 = 16;
const MR: u32 = 20;
const T: u32 = 24;
const POW: u32 = 28;
const ZERO: u32 = 32;
const ONE: u32 = 33;
const LOG2E: u32 = 34;
const P128: u32 = 35;
const M128: u32 = 36;
const HALF: u32 = 37;
const MAXF: u32 = 38;
const MINF: u32 = 39;

#[derive(Default)]
struct Emit(Vec<u32>);

impl Emit {
    fn op(&mut self, op: Uop, d: u32, x: u32, y: u32, z: u32) {
        self.0
            .push(op as u32 | d << 5 | x << 11 | y << 17 | z << 23);
    }

    fn un(&mut self, op: Uop, d: u32, x: u32) {
        self.op(op, d, x, 0, 0);
    }

    fn bin(&mut self, op: Uop, d: u32, x: u32, y: u32) {
        self.op(op, d, x, y, 0);
    }

    fn sel(&mut self, d: u32, cond: u32, yes: u32, no: u32) {
        self.op(Uop::Sel, d, cond, yes, no);
    }

    /// `Format::max` or, with the comparison turned round, `Format::min`.
    fn pick(&mut self, d: u32, a: u32, b: u32, min: bool) {
        let (x, y) = if min { (b, a) } else { (a, b) };
        self.bin(Uop::Lt, T + 3, x, y);
        self.sel(d, T + 3, b, a);
        self.un(Uop::Canon, d, d);
    }

    /// `Format::pow`; uses the slots from `POW`.
    fn pow(&mut self, d: u32, x: u32, y: u32) {
        let [r, c, e] = [POW, POW + 1, POW + 2];
        self.un(Uop::Lg2, r, x);
        self.bin(Uop::Mul, r, y, r);
        self.un(Uop::Ex2, r, r);
        self.un(Uop::IsNeg, c, x);
        self.bin(Uop::XorSign, r, r, c);
        // A zero base: 1 for a zero power, else the largest value or zero by its sign.
        self.un(Uop::IsNeg, c, y);
        self.sel(c, c, MAXF, ZERO);
        self.un(Uop::IsZero, e, y);
        self.sel(c, e, ONE, c);
        self.sel(r, e, ONE, r);
        self.un(Uop::IsZero, e, x);
        self.sel(d, e, c, r);
    }

    /// Lane `i` of a vector opcode into `R + i`.
    fn vector(&mut self, op: VecOp, i: u32) {
        let (a, b, c, d) = (A + i, B + i, C + i, R + i);
        match op {
            VecOp::Nop => self.un(Uop::Mov, d, ZERO),
            VecOp::Mul => self.bin(Uop::Mul, d, a, b),
            VecOp::Add => self.bin(Uop::Add, d, a, b),
            VecOp::Mad => {
                self.bin(Uop::Mul, T, a, b);
                self.bin(Uop::Add, d, T, c);
            }
            VecOp::Mad2x => {
                self.bin(Uop::Mul, T, a, b);
                self.bin(Uop::Add, T, T, T);
                self.bin(Uop::Add, d, T, c);
            }
            VecOp::Frc => {
                self.un(Uop::Floor, T, a);
                self.un(Uop::Neg, T, T);
                self.bin(Uop::Add, d, a, T);
            }
            VecOp::Max => self.pick(d, a, b, false),
            VecOp::Min => self.pick(d, a, b, true),
            VecOp::Sge => {
                self.bin(Uop::Lt, T, a, b);
                self.sel(d, T, ZERO, ONE);
            }
            VecOp::Slt => {
                self.bin(Uop::Lt, T, a, b);
                self.sel(d, T, ONE, ZERO);
            }
            VecOp::Flt2Fix => self.un(Uop::Floor, d, a),
            VecOp::Flt2FixRnd => {
                self.bin(Uop::Add, T, a, HALF);
                self.un(Uop::Floor, d, T);
            }
            VecOp::Dst => match i {
                0 => self.un(Uop::Mov, d, ONE),
                1 => self.bin(Uop::Mul, d, a, b),
                2 => self.un(Uop::Mov, d, a),
                _ => self.un(Uop::Mov, d, b),
            },
            // Whole-operand results, computed once by `vector_lanes`.
            VecOp::Dot | VecOp::MulClamp => unreachable!(),
        }
    }

    fn vector_lanes(&mut self, op: VecOp, live: [bool; 4]) {
        let lanes = (0..4).filter(|&i| live[i as usize]);
        let whole = match op {
            VecOp::Dot => {
                self.bin(Uop::Mul, T, A, B);
                for i in 1..4 {
                    self.bin(Uop::Mul, T + 1, A + i, B + i);
                    self.bin(Uop::Add, T, T, T + 1);
                }
                T
            }
            VecOp::MulClamp => {
                // c.w below a.w * b.w gives c.w, else the larger of a.x * b.x and c.x.
                self.bin(Uop::Mul, T, A + 3, B + 3);
                self.bin(Uop::Lt, T + 1, C + 3, T);
                self.bin(Uop::Mul, T, A, B);
                self.bin(Uop::Lt, T + 2, C, T);
                self.sel(T, T + 2, T, C);
                self.sel(T, T + 1, C + 3, T);
                T
            }
            _ => return lanes.for_each(|i| self.vector(op, i)),
        };
        lanes.for_each(|i| self.un(Uop::Mov, R + i, whole));
    }

    /// The math engine on scalar slots `a`, `b` and `c`, into the live lanes of `out`.
    fn math(&mut self, op: MathOp, [a, b, c]: [u32; 3], out: u32, live: [bool; 4]) {
        let lanes = (0..4).filter(|&i| live[i as usize]);
        let whole = match op {
            MathOp::Exp2Dx => return lanes.for_each(|i| self.exp2_lane(i, a, out + i)),
            MathOp::Log2Dx => return lanes.for_each(|i| self.log2_lane(i, a, out + i)),
            MathOp::LightCoeff => {
                return lanes.for_each(|i| self.light_lane(i, [a, b, c], out + i))
            }
            MathOp::Nop => ZERO,
            MathOp::ExpEFf => {
                self.bin(Uop::Mul, T, c, LOG2E);
                self.un(Uop::Ex2, T, T);
                T
            }
            MathOp::PowFf => {
                self.pow(T, a, c);
                T
            }
            MathOp::RcpDx | MathOp::RsqDx => {
                if op == MathOp::RsqDx {
                    self.un(Uop::Sqrt, T, a);
                    self.un(Uop::Rcp, T, T);
                } else {
                    self.un(Uop::Rcp, T, a);
                }
                T
            }
            MathOp::RcpFf | MathOp::RsqFf => {
                if op == MathOp::RsqFf {
                    self.un(Uop::Sqrt, T, a);
                    self.un(Uop::Rcp, T, T);
                } else {
                    self.un(Uop::Rcp, T, a);
                }
                self.un(Uop::IsZero, T + 1, a);
                self.sel(T, T + 1, ZERO, T);
                T
            }
            MathOp::Mul => {
                self.bin(Uop::Mul, T, a, b);
                T
            }
            MathOp::Exp2Full => {
                self.un(Uop::Ex2, T, a);
                T
            }
            MathOp::Log2Full => {
                self.un(Uop::Lg2, T, a);
                T
            }
            MathOp::PowClampB => {
                self.bin(Uop::Lt, T, a, b);
                self.pow(T + 1, a, c);
                self.sel(T, T, ZERO, T + 1);
                T
            }
            MathOp::PowClampB1 | MathOp::PowClamp01 => {
                self.pow(T + 2, a, c);
                self.bin(Uop::Lt, T + 1, ONE, a);
                self.sel(T + 2, T + 1, ONE, T + 2);
                if op == MathOp::PowClampB1 {
                    self.bin(Uop::Lt, T, a, b);
                    self.sel(T, T, ZERO, T + 2);
                } else {
                    // a <= 0 is the negation of 0 < a.
                    self.bin(Uop::Lt, T, ZERO, a);
                    self.sel(T, T, T + 2, ZERO);
                }
                T
            }
        };
        lanes.for_each(|i| self.un(Uop::Mov, out + i, whole));
    }

    fn exp2_lane(&mut self, lane: u32, a: u32, d: u32) {
        match lane {
            0 => {
                self.un(Uop::Floor, T, a);
                self.un(Uop::Ex2, d, T);
            }
            1 => {
                self.un(Uop::Floor, T, a);
                self.un(Uop::Neg, T, T);
                self.bin(Uop::Add, T, a, T);
                self.bin(Uop::Lt, T + 1, P128, a);
                self.sel(d, T + 1, ZERO, T);
            }
            2 => self.un(Uop::Ex2, d, a),
            _ => self.un(Uop::Mov, d, ONE),
        }
    }

    fn log2_lane(&mut self, lane: u32, a: u32, d: u32) {
        match lane {
            0 => self.un(Uop::Exponent, T, a),
            1 => self.un(Uop::Mantissa, T, a),
            2 => self.un(Uop::Lg2, T, a),
            _ => return self.un(Uop::Mov, d, ONE),
        }
        self.un(Uop::IsZero, T + 1, a);
        self.sel(d, T + 1, if lane == 1 { ONE } else { MINF }, T);
    }

    fn light_lane(&mut self, lane: u32, [a, b, c]: [u32; 3], d: u32) {
        match lane {
            1 => self.pick(d, b, ZERO, false),
            2 => {
                // c clamped to -128..128, then max(a, 0) to that power where b > 0.
                self.pick(T, c, M128, false);
                self.pick(T + 1, T, P128, true);
                self.pick(T + 2, a, ZERO, false);
                self.pow(T, T + 2, T + 1);
                self.bin(Uop::Lt, T + 1, ZERO, b);
                self.sel(d, T + 1, T, ZERO);
            }
            _ => self.un(Uop::Mov, d, ONE),
        }
    }

    fn saturate(&mut self, base: u32, live: [bool; 4]) {
        for i in (0..4).filter(|&i| live[i as usize]) {
            self.un(Uop::Sat, base + i, base + i);
        }
    }
}

fn src_word(s: &Src) -> u32 {
    let file = match s.file {
        File::Temp => 0,
        File::Input => 1,
        File::Const => 2,
        File::AltTemp => 3,
    };
    let rel = s.relative.map_or(0, |c| 1 | u32::from(c) << 1);
    let neg = (0..4).fold(0, |n, i| n | u32::from(s.neg[i]) << i);
    let swz = (0..4).fold(0, |n, i| n | u32::from(s.swz[i]) << (3 * i));
    file | u32::from(s.offset) << 2 | rel << 10 | u32::from(s.abs) << 13 | neg << 14 | swz << 18
}

fn dst_word(file: DstFile, offset: u8, relative: Option<u8>, mask: u8) -> u32 {
    let file = match file {
        DstFile::Temp => 0,
        DstFile::A0 => 1,
        DstFile::Out => 2,
        DstFile::OutReplX => 3,
        DstFile::AltTemp => 4,
        DstFile::Input => 5,
    };
    let rel = relative.map_or(0, |c| 1 | u32::from(c) << 1);
    file | u32::from(offset) << 3 | rel << 10 | u32::from(mask) << 13
}

fn lanes(mask: u8) -> [bool; 4] {
    [0, 1, 2, 3].map(|i| mask >> i & 1 != 0)
}

/// A program expanded for the kernel. It depends on the program alone, so a caller keeps it
/// until the guest writes the vertex program store.
#[derive(PartialEq, Eq)]
pub struct Program {
    insts: Vec<u32>,
    uops: Vec<u32>,
}

impl Program {
    pub fn expand(prog: &VertexProgram) -> Program {
        let mut e = Emit::default();
        let mut insts = Vec::with_capacity(prog.insts.len() * 8);
        for i in &prog.insts {
            let first = e.0.len() as u32;
            let head = expand_inst(&mut e, i);
            insts.extend(head);
            insts.extend([first, e.0.len() as u32 - first]);
        }
        Program { insts, uops: e.0 }
    }

    pub fn micro_ops(&self) -> usize {
        self.uops.len()
    }

    /// Words the parameter buffer of a run holds for this program.
    pub(super) fn words(&self) -> usize {
        self.insts.len() + self.uops.len()
    }
}

/// The four source words and the two destination words of one instruction.
fn expand_inst(e: &mut Emit, i: &Inst) -> [u32; 6] {
    let d = &i.dst;
    let (op, math, dual) = match &i.kind {
        Kind::Vector(op) => (Some(*op), None, None),
        Kind::Math(op) => (None, Some(*op), None),
        Kind::Dual(op, m) => (Some(*op), None, Some(m)),
    };
    // Only the float-to-fixed opcodes write the address register.
    let writes = d.file != DstFile::A0 || matches!(op, Some(VecOp::Flt2Fix | VecOp::Flt2FixRnd));
    let mask = if writes { d.mask } else { 0 };
    let live = if d.file == DstFile::OutReplX {
        [mask != 0, false, false, false]
    } else {
        lanes(mask)
    };
    if let Some(op) = op {
        e.vector_lanes(op, live);
        if i.ve_sat {
            e.saturate(R, live);
        }
    }
    if let Some(op) = math {
        e.math(op, [A + 3, B + 3, C + 3], R, live);
        if i.me_sat {
            e.saturate(R, live);
        }
    }
    let mut srcs = [
        src_word(&i.src[0]),
        src_word(&i.src[1]),
        src_word(&i.src[2]),
        NONE,
    ];
    let mut dsts = [NONE; 2];
    if mask != 0 {
        dsts[0] = dst_word(d.file, d.offset, d.relative, mask);
    }
    if let Some(m) = dual {
        // The vector engine's third operand is zero; the math engine has its own.
        (srcs[2], srcs[3]) = (NONE, src_word(&m.src));
        let (x, y) = (M, M + 1);
        let abc = if crate::shader::vertex::arity(m.op) == 2 {
            [x, y, y]
        } else {
            [x, x, x]
        };
        let live = lanes(1 << m.comp);
        e.math(m.op, abc, MR, live);
        if i.me_sat {
            e.saturate(MR, live);
        }
        dsts[1] = dst_word(DstFile::AltTemp, m.dst, None, 1 << m.comp);
    }
    [srcs[0], srcs[1], srcs[2], srcs[3], dsts[0], dsts[1]]
}

/// One vertex-stream element, a field of `VAP_PROG_STREAM_CNTL` as `pipeline::Config` holds it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Element {
    /// 0 to 3: one to four floats; 4 and 5: four bytes, in the two colour orders; 6 and 7:
    /// two and four 16-bit values.
    pub ty: u32,
    /// Dwords skipped after the element.
    pub skip: u32,
    pub dst: usize,
    /// Ends an array's elements.
    pub last: bool,
    pub norm: bool,
    pub signed: bool,
    /// The signed normalise method, 0 to 2.
    pub sgn: u32,
    pub swz: [u32; 4],
    pub wena: u32,
}

/// Where an array's dwords are: board memory, or the buffer of host words (system pages and
/// immediate vertices).
#[derive(Clone, Copy, Debug)]
pub struct Array {
    pub board: bool,
    /// Dword offset of vertex 0.
    pub word: u32,
    /// Dwords a record holds and the dwords from one record to the next.
    pub dwords: u32,
    pub stride: u32,
    pub swap: BufSwap,
}

/// A draw's arrays and the elements read from each, with those past a record left out.
#[derive(Clone, Debug, Default)]
pub struct Fetch {
    arrays: Vec<[u32; 4]>,
    elements: Vec<[u32; 4]>,
}

impl Fetch {
    /// `pipeline::inputs` of `Source::Arrays`: each array takes the elements up to the next
    /// `last`. The caller has checked that every record it names is inside its buffer.
    pub fn arrays(elems: &[Element], arrays: &[Array]) -> Fetch {
        let mut fetch = Fetch::default();
        let mut rest = elems;
        for a in arrays {
            let Some(end) = rest.iter().position(|e| e.last) else {
                fetch.array(a, &[], 0);
                rest = &[];
                continue;
            };
            fetch.array(a, &rest[..=end], a.dwords.min(128));
            rest = &rest[end + 1..];
        }
        fetch
    }

    /// `Source::Immediate`: every element over records of `dwords` at `word` of the host words.
    pub fn immediate(elems: &[Element], word: u32, dwords: u32) -> Fetch {
        let mut fetch = Fetch::default();
        let array = Array {
            board: false,
            word,
            dwords,
            stride: dwords,
            swap: BufSwap::None,
        };
        fetch.array(&array, elems, dwords);
        fetch
    }

    fn array(&mut self, a: &Array, elems: &[Element], limit: u32) {
        let index = self.arrays.len() as u32;
        let swap = match a.swap {
            BufSwap::None => 0,
            BufSwap::Bytes16 => 1,
            BufSwap::Bytes32 => 2,
            BufSwap::HalfDword => 3,
        };
        self.arrays
            .push([a.word, a.stride, u32::from(a.board) | swap << 1, 0]);
        let mut at = 0;
        for e in elems {
            let dwords = [1, 2, 3, 4, 1, 1, 1, 2][e.ty as usize];
            if at + dwords <= limit && e.dst < 32 {
                let desc = e.ty
                    | (e.dst as u32) << 4
                    | u32::from(e.norm) << 9
                    | (e.wena & 15) << 10
                    | u32::from(e.signed) << 14
                    | e.sgn << 15;
                let swz = (0..4).fold(0, |n, i| n | e.swz[i] << (3 * i));
                self.elements.push([index, at, desc, swz]);
            }
            at += dwords + e.skip;
        }
    }
}

/// Which vertices a draw shades: invocation `n` takes `first + n`, or the id at that word of
/// the host words.
#[derive(Clone, Copy, Debug)]
pub enum Ids {
    Sequential(u32),
    List(u32),
}

/// Where a vertex's registers come from.
#[derive(Clone, Copy, Debug)]
pub enum Load {
    Fetch,
    /// Whole register files (`Record::Registers` layout) at this host word: for parity tests.
    Registers(u32),
    /// The 32 input registers, fetched by the caller, at this host word.
    Inputs(u32),
}

/// What each vertex leaves in the output buffer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Record {
    Outputs,
    Registers,
}

impl Record {
    pub fn words(self) -> usize {
        match self {
            Record::Outputs => OUTPUT_WORDS,
            Record::Registers => REGISTER_WORDS,
        }
    }
}

pub struct Draw<'a> {
    pub program: &'a Program,
    pub consts: &'a [[u32; 4]; CONSTS],
    pub fetch: &'a Fetch,
    pub ids: Ids,
    pub count: u32,
    pub record: Record,
    pub load: Load,
}

impl Draw<'_> {
    /// The parameter block: header, constants, instructions, micro-ops, elements, arrays.
    fn params(&self, slice_words: u32) -> Vec<u32> {
        let p = self.program;
        let consts_at = HEADER;
        let inst_at = consts_at + CONSTS * 4;
        let uop_at = inst_at + p.insts.len();
        let elem_at = uop_at + p.uops.len();
        let array_at = elem_at + self.fetch.elements.len() * 4;
        let (list, id) = match self.ids {
            Ids::Sequential(first) => (0, first),
            Ids::List(word) => (1, word),
        };
        let (load, load_at) = match self.load {
            Load::Fetch => (0, 0),
            Load::Registers(word) => (1, word),
            Load::Inputs(word) => (2, word),
        };
        let mut out = vec![
            self.count,
            u32::from(self.record == Record::Registers),
            (p.insts.len() / 8) as u32,
            self.fetch.elements.len() as u32,
            list,
            id,
            load,
            load_at,
            slice_words,
            consts_at as u32,
            inst_at as u32,
            uop_at as u32,
            elem_at as u32,
            array_at as u32,
            0,
            0,
        ];
        out.extend(self.consts.iter().flatten());
        out.extend(&p.insts);
        out.extend(&p.uops);
        out.extend(self.fetch.elements.iter().flatten());
        out.extend(self.fetch.arrays.iter().flatten());
        // A draw of no arrays still binds a whole buffer.
        out.push(0);
        out
    }
}

/// The buffers a draw reads and writes; all are storage buffers.
pub struct Buffers<'a> {
    /// Board memory's two bindings and the words in the first.
    pub board: [&'a wgpu::Buffer; 2],
    pub slice_words: u32,
    pub mem: &'a wgpu::Buffer,
    /// At least `count * record.words()` words.
    pub out: &'a wgpu::Buffer,
}

pub struct VertexStage {
    pipeline: wgpu::ComputePipeline,
}

impl VertexStage {
    /// Compile the kernel: once, at device open.
    pub fn new(
        device: &wgpu::Device,
        cache: Option<&wgpu::PipelineCache>,
    ) -> Result<VertexStage, String> {
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("r300 vertex"),
            source: wgpu::ShaderSource::Wgsl(source().into()),
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("r300 vertex"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache,
        });
        match pollster::block_on(scope.pop()) {
            Some(e) => Err(format!("vertex kernel: {e}")),
            None => Ok(VertexStage { pipeline }),
        }
    }

    /// Record the draw's dispatch in `pass`.
    pub fn record(
        &self,
        device: &wgpu::Device,
        pass: &mut wgpu::ComputePass,
        draw: &Draw,
        buffers: &Buffers,
    ) {
        let words = draw.params(buffers.slice_words);
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("r300 vertex params"),
            size: (words.len() * 4) as u64,
            usage: wgpu::BufferUsages::STORAGE,
            mapped_at_creation: true,
        });
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        params
            .slice(..)
            .get_mapped_range_mut()
            .expect("mapped at creation")
            .copy_from_slice(&bytes);
        params.unmap();
        let entries = [
            buffers.board[0],
            buffers.board[1],
            buffers.mem,
            &params,
            buffers.out,
        ];
        let entries: Vec<_> = entries
            .iter()
            .enumerate()
            .map(|(i, b)| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: b.as_entire_binding(),
            })
            .collect();
        let group = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &self.pipeline.get_bind_group_layout(0),
            entries: &entries,
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, &group, &[]);
        pass.dispatch_workgroups(draw.count.div_ceil(64), 1, 1);
    }
}
