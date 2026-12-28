// SPDX-License-Identifier: BSD-3-Clause
//! One draw's configuration from the register state, and its vertex side. A bounded subset:
//! triangle lists, strips and fans; float and byte vertex components; textures, blending, stencil,
//! clipping, clip rectangles, the alpha test; ARGB8888, 16-bit, I8 and 64-bit colour, 16- or 24-bit depth. `Config::capture`
//! refuses what it reads and does not model (the fog blend, Hyper-Z, tiling, dither, ...) with a
//! reason the engine reports as a note. Fields are AMD's guides; undecided choices are *approximation*.

use crate::blend::Blend;
use crate::clip::ClipVertex;
use crate::convert::{from_i64, to_fixed, unorm_to_float};
use crate::mc::Mc;
use crate::raster::{Vertex, F, LIMIT};
use crate::rop::ColorFormat;
use crate::shader::float::FP24;
use crate::shader::fragment::{self, FragmentProgram, FragmentRegs, FragmentState, TexOp};
use crate::shader::vertex::{self, VertexProgram, VertexState};
use crate::state::{Chip, State, US_CODE_BANK, US_CODE_EXT};
use crate::texture::{Texture, UNITS};
use crate::tiling::{Layout, Micro};

const VAP_CNTL_STATUS: u32 = 0x2140;
const VAP_VTE_CNTL: u32 = 0x20b0;
const VAP_CNTL: u32 = 0x2080;
const VAP_CLIP_CNTL: u32 = 0x221c;
const VAP_VPORT: u32 = 0x2098;
const VAP_OUT_VTX_FMT_0: u32 = 0x2090;
const VAP_OUT_VTX_FMT_1: u32 = 0x2094;
const VAP_PSC_SGN_NORM_CNTL: u32 = 0x21dc;
const VAP_PROG_STREAM_CNTL: u32 = 0x2150;
const VAP_PROG_STREAM_CNTL_EXT: u32 = 0x21e0;
const VAP_PVS_CODE_CNTL_0: u32 = 0x22d0;
const VAP_PVS_CONST_CNTL: u32 = 0x22d4;
const VAP_VTX_SIZE: u32 = 0x20b4;
/// Constants share the code memory's index space, 0x200 octwords in.
const PVS_CONST_AT: u32 = 0x200;
const RS_INST_COUNT: u32 = 0x4304;
const RS_IP: u32 = 0x4310;
const RS_INST: u32 = 0x4330;
const SU_CULL_MODE: u32 = 0x42b8;
const SU_POLY_OFFSET_ENABLE: u32 = 0x42b4;
const GA_COLOR_CONTROL: u32 = 0x4278;
const GA_POLY_MODE: u32 = 0x4288;
const US_CONFIG: u32 = 0x4600;
const US_CODE_OFFSET: u32 = 0x4608;
const US_CODE_ADDR: u32 = 0x4610;
const US_TEX_INST: u32 = 0x4620;
const US_OUT_FMT: u32 = 0x46a4;
const US_ALU_RGB_ADDR: u32 = 0x46c0;
const US_ALU_ALPHA_ADDR: u32 = 0x47c0;
const US_ALU_RGB_INST: u32 = 0x48c0;
const US_ALU_ALPHA_INST: u32 = 0x49c0;
const US_ALU_CONST: u32 = 0x4c00;
const RB3D_CCTL: u32 = 0x4e00;
const RB3D_AARESOLVE_CTL: u32 = 0x4e88;
const GB_AA_CONFIG: u32 = 0x4020;
const RB3D_DITHER_CTL: u32 = 0x4e50;
const FG_ALPHA_FUNC: u32 = 0x4bd4;
const FG_FOG_BLEND: u32 = 0x4bc0;
const SC_HYPERZ_EN: u32 = 0x43a4;
const ZB_BW_CNTL: u32 = 0x4f1c;
const SC_CLIP_RULE: u32 = 0x43d0;
const SC_CLIP_0_A: u32 = 0x43b0;
const SC_CLIP_0_B: u32 = 0x43b4;
const SC_SCISSOR0: u32 = 0x43e0;
const SC_SCISSOR1: u32 = 0x43e4;
const RB3D_COLOR_CHANNEL_MASK: u32 = 0x4e0c;
const RB3D_ROPCNTL: u32 = 0x4e18;
const RB3D_COLOROFFSET: u32 = 0x4e28;
const RB3D_COLORPITCH: u32 = 0x4e38;
const ZB_CNTL: u32 = 0x4f00;
const ZB_ZSTENCILCNTL: u32 = 0x4f04;
const ZB_FORMAT: u32 = 0x4f10;
const ZB_STENCILREFMASK: u32 = 0x4f08;
const GB_ENABLE: u32 = 0x4008;
const GB_TILE_CONFIG: u32 = 0x4018;
const GB_SELECT: u32 = 0x401c;
const GA_POINT_SIZE: u32 = 0x421c;
const GA_POINT_MINMAX: u32 = 0x4230;
const GA_POINT_S0: u32 = 0x4200;
const VAP_GB_VERT_DISC_ADJ: u32 = 0x2224;
const VAP_GB_HORZ_DISC_ADJ: u32 = 0x222c;
const GA_LINE_CNTL: u32 = 0x4234;
const ZB_DEPTHOFFSET: u32 = 0x4f20;
const ZB_DEPTHPITCH: u32 = 0x4f24;
const ZB_DEPTHCLEARVALUE: u32 = 0x4f28;

/// One vertex-stream element (a field of `VAP_PROG_STREAM_CNTL`).
#[derive(Clone, Copy, Debug)]
struct Elem {
    ty: u32,
    skip: u32,
    dst: usize,
    last: bool,
    norm: bool,
    signed: bool,
    /// How a signed normalised value maps to float (`VAP_PSC_SGN_NORM_CNTL`).
    sgn: u32,
    swz: [u32; 4],
    wena: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ZFunc {
    Never,
    Less,
    LessEqual,
    Equal,
    GreaterEqual,
    Greater,
    NotEqual,
    Always,
}

#[derive(Clone, Copy, Debug)]
pub struct Depth {
    /// Byte offset of the depth buffer in board memory.
    pub offset: u64,
    pub layout: Layout,
    /// 16 or 24: format 2 is "24-bit Integer Z, 8 bit Stencil (LSBs)" (R3xx guide, `ZB_FORMAT`), so the
    /// stencil is the low byte and the depth bits 31:8 (the depth position is *inferred*).
    pub bits: u32,
    /// Whether the depth test (and so the depth write) is on.
    pub z_test: bool,
    pub func: ZFunc,
    pub write: bool,
    pub stencil: Option<Stencil>,
}

impl Stencil {
    /// Whether a stored stencil value passes the function. The reference is the left operand
    /// (OpenGL's convention: *inferred*, the guide does not say which side is which).
    pub fn test(&self, func: u32, stored: u32) -> bool {
        let (r, s) = (self.reference & self.mask, stored & self.mask);
        match func {
            0 => false,
            1 => r < s,
            2 => r <= s,
            3 => r == s,
            4 => r >= s,
            5 => r > s,
            6 => r != s,
            _ => true,
        }
    }

    /// The new stencil value after operation `op` on `old`, under the write mask.
    pub fn apply(&self, op: u32, old: u32) -> u32 {
        let new = match op {
            0 => old,
            1 => 0,
            2 => self.reference,
            3 => (old + 1).min(255),
            4 => old.saturating_sub(1),
            5 => !old & 0xff,
            6 => (old + 1) & 0xff,
            _ => old.wrapping_sub(1) & 0xff,
        };
        (old & !self.write_mask) | (new & self.write_mask)
    }
}

/// The operations of one face: function, then the stencil value to write on a stencil
/// failure, a depth failure and a pass (guide codes 0 to 7 for each).
#[derive(Clone, Copy, Debug)]
pub struct StencilFace {
    pub func: u32,
    pub fail: u32,
    pub zfail: u32,
    pub zpass: u32,
}

#[derive(Clone, Copy, Debug)]
pub struct Stencil {
    pub front: StencilFace,
    pub back: StencilFace,
    /// Whether back faces use `back`.
    pub two_sided: bool,
    pub reference: u32,
    pub mask: u32,
    pub write_mask: u32,
}

#[derive(Clone, Copy, Debug)]
pub struct Color {
    pub offset: u64,
    pub layout: Layout,
    /// Bytes of the dword the four shader components go to (C0..C3 select).
    pub sel: [u32; 4],
    /// Write enables per stored lane: bit k gates lane Ck, whatever channel feeds it.
    pub mask: u32,
    pub format: ColorFormat,
}

/// `ZB_BW_CNTL.ZB_CB_CLEAR`: the Z unit writes each fragment's clear value into colour memory laid
/// out as its own surface (`offset`, `layout`), as Mesa's colour-only clear of a tiled buffer does.
#[derive(Clone, Copy, Debug)]
pub struct CbClear {
    pub offset: u64,
    pub layout: Layout,
    pub value: u32,
}

/// Everything one draw reads from the register state.
pub struct Config {
    pub mc: Mc,
    pub vprog: VertexProgram,
    pub vconsts: Box<[[u32; 4]; vertex::CONSTS]>,
    pub fprog: FragmentProgram,
    pub fconsts: [[u32; 4]; fragment::CONSTS],
    pub tex: [Option<Texture>; UNITS],
    elems: Vec<Elem>,
    pub swap: u32,
    fmt0: u32,
    fmt1: u32,
    vte: u32,
    vport: [u32; 6],
    rs_ip: [u32; 8],
    rs_inst: Vec<u32>,
    pub cull_front: bool,
    pub cull_back: bool,
    pub front_cw: bool,
    pub color: Color,
    pub blend: Option<Blend>,
    /// The alpha test: compare function (guide codes 0 to 7) and the 8-bit reference.
    pub alpha_test: Option<(u32, u32)>,
    pub depth: Option<Depth>,
    pub cb_clear: Option<CbClear>,
    pub vtx_dwords: u32,
    /// Whether primitives are clipped to the view volume, and which volume.
    pub clip: bool,
    pub dx_clip: bool,
    /// The four user clip rectangles, the 16-bit rule that picks visibility from which of them
    /// hold a pixel, and the scissor when its registers were programmed.
    pub clip_rects: [(i32, i32, i32, i32); 4],
    pub clip_rule: u32,
    pub scissor: Option<(i32, i32, i32, i32)>,
    /// Half the point size (width, height), half the line width and the line end type, in
    /// subpixels of 1/`subpixel` pixel, and `GB_ENABLE`'s point and line texture stuffing bits.
    pub point_half: (u32, u32),
    /// `GA_POINT_MINMAX`: the smallest and largest half size of a point whose size the vertex gives.
    pub point_minmax: u32,
    /// The guard band adjusts a point's centre is tested against: horizontal, vertical, fp32 words.
    pub disc: (u32, u32),
    pub line_half: u32,
    pub line_end: u32,
    pub subpixel: i64,
    pub stuff: u32,
    /// `GB_ENABLE`'s source field of each texture (2 bits from bit 16): 0 takes the vertex program's
    /// coordinates, 1 and 2 stuff S and T. And `GA_POINT_S0`, `T0`, `S1`, `T1`, as fp32 words.
    pub stuff_src: [u32; 8],
    pub point_st: [u32; 4],
}

/// The clip rectangle and 3D scissor bias: top-left is (1440, 1440), edges inclusive
/// (*software expectation*: the IRIX R300 driver, see the manual page; Linux `R300_CLIPRECT_OFFSET`).
pub const CLIP_BIAS: i32 = 1440;

/// A rectangle from the `A` (left, top) and `B` (right, bottom) register words, bias removed.
fn rect(a: u32, b: u32, bias: i32) -> (i32, i32, i32, i32) {
    let f = |v: u32, s: u32| (v >> s & 0x1fff) as i32 - bias;
    (f(a, 0), f(a, 13), f(b, 0), f(b, 13))
}

impl Config {
    /// Whether the user clip rectangles and their rule leave the pixel visible. The rule's reset
    /// value is 0, which hides every pixel (R3xx guide), so a draw needs a driver's 0xffff.
    pub fn clip_rule_passes(&self, x: i32, y: i32) -> bool {
        let flags = self
            .clip_rects
            .iter()
            .enumerate()
            .fold(0, |m, (i, &(x0, y0, x1, y1))| {
                m | ((x >= x0 && x <= x1 && y >= y0 && y <= y1) as u32) << i
            });
        self.clip_rule >> flags & 1 != 0
    }
}

type R<T> = Result<T, String>;

fn need(ok: bool, what: &str) -> R<()> {
    ok.then_some(()).ok_or_else(|| what.to_string())
}

/// What a `COLORFORMAT` value this model does not draw to is, for the refusal's note.
fn format_name(code: u32) -> &'static str {
    match code {
        0 => "ARGB10101010, R5xx only",
        1 => "UV1010, R5xx only",
        2 => "CI8, R5xx only",
        5 => "ARGB2101010, R5xx only",
        7 => "ARGB32323232",
        8 => "reserved",
        14 => "I10, R5xx only",
        11 | 12 => "YUV422",
        13 => "UV88",
        _ => "not a colour format",
    }
}

/// The layout of a colour or depth surface from its pitch register's tile bits (macro bit 16,
/// micro bits 18:17), or why the chip does not define it. `micros` are the micro blocks the unit takes.
fn tile_layout(what: &str, bytes: u32, pitch_px: u32, reg: u32, micros: &[Micro]) -> R<Layout> {
    let micro = Micro::from_bits(reg >> 17 & 3)
        .ok_or(format!("a {what} with the reserved micro tile field"))?;
    need(
        micros.contains(&micro),
        &format!("a {what} with {micro:?} micro tiling at {bytes} bytes per pixel"),
    )?;
    Layout::new(bytes, pitch_px, reg >> 16 & 1 != 0, micro)
        .map_err(|e| format!("a {what} with {e}"))
}

impl Config {
    pub fn capture(st: &State, array_sizes: &[u32]) -> R<Config> {
        let num_arrays = array_sizes.len() as u32;
        let r = |o| st.reg(o);
        let mc = Mc::capture(st);
        let place = |a: u32| mc.place(a).map_err(|e| format!("a buffer {e}"));

        // Fixed-function state the subset does not model.
        need(
            r(GA_POLY_MODE) & 3 == 0,
            "polygon mode other than filled triangles",
        )?;
        need(r(SU_POLY_OFFSET_ENABLE) == 0, "polygon offset")?;
        let af = r(FG_ALPHA_FUNC);
        need(af >> 16 & 1 == 0, "alpha to mask")?;
        need(
            af & (1 << 24 | 1 << 28) == 0,
            "the alpha offset or the FP16 alpha compare",
        )?;
        let alpha_test = (af >> 11 & 1 != 0).then_some((af >> 8 & 7, af & 0xff));
        need(
            r(FG_FOG_BLEND) & 1 == 0,
            "the fixed-function fog blend (no source gives its equations or the blend direction)",
        )?;
        need(
            r(SC_HYPERZ_EN) & 1 == 0 && r(ZB_BW_CNTL) & 0x1d == 0,
            "Hyper-Z (Hi-Z)",
        )?;
        need(
            r(GB_AA_CONFIG) & 1 == 0,
            "multisample anti-aliasing (GB_AA_CONFIG.AA_ENABLE)",
        )?;
        need(
            r(RB3D_AARESOLVE_CTL) & 1 == 0,
            "a multisample resolve (RB3D_AARESOLVE_CTL.AARESOLVE_MODE)",
        )?;
        need(
            r(FG_ALPHA_FUNC) >> 20 & 1 == 0,
            "RGB dithering (FG_ALPHA_FUNC.DITH_EN)",
        )?;
        let clip_rects =
            [0, 1, 2, 3].map(|i| rect(r(SC_CLIP_0_A + 8 * i), r(SC_CLIP_0_B + 8 * i), CLIP_BIAS));
        let scissor = (r(SC_SCISSOR0) != 0 || r(SC_SCISSOR1) != 0)
            .then(|| rect(r(SC_SCISSOR0), r(SC_SCISSOR1), CLIP_BIAS));
        need(r(RB3D_DITHER_CTL) & 15 == 0, "dithering")?;
        let blend = Blend::capture(st)?;
        need(r(RB3D_ROPCNTL) & 4 == 0, "raster operations")?;
        need(
            r(RB3D_CCTL) & (3 << 5 | 1 << 7 | 1 << 9 | 1 << 10) == 0,
            "multiple colour buffers, colour compare or colour compression",
        )?;

        // Vertex program.
        let c0 = r(VAP_PVS_CODE_CNTL_0);
        let (first, last) = (c0 & 0x3ff, c0 >> 20 & 0x3ff);
        need(
            first <= last && last - first < vertex::INSTS as u32,
            "vertex program bounds",
        )?;
        let words: Vec<[u32; 4]> = (first..=last).map(|i| st.pvs_octword(i)).collect();
        let vprog = VertexProgram::decode(&words)
            .map_err(|e| format!("vertex program: {} at {}", e.what, e.index))?;
        let base = r(VAP_PVS_CONST_CNTL) & 0xff;
        let mut vconsts = Box::new([[0u32; 4]; vertex::CONSTS]);
        for (i, c) in vconsts.iter_mut().enumerate() {
            *c = st.pvs_octword(PVS_CONST_AT + base + i as u32);
        }

        // Fragment program: no texture fetches.
        let mut fr = if st.chip() == Chip::R420 {
            FragmentRegs::banked()
        } else {
            FragmentRegs::default()
        };
        fr.config = r(US_CONFIG);
        fr.code_offset = r(US_CODE_OFFSET);
        for i in 0..4 {
            fr.code_addr[i] = r(US_CODE_ADDR + 4 * i as u32);
        }
        if fr.extended {
            // The registers are a window onto the bank; the unit holds all of them.
            (fr.code_ext, fr.r390) = (r(US_CODE_EXT), r(US_CODE_BANK) >> 4 & 1 != 0);
            for i in 0..fragment::ALU_BANKED {
                [fr.alu_rgb_addr[i], fr.alu_alpha_addr[i]] = [st.alu_word(i, 0), st.alu_word(i, 1)];
                [fr.alu_rgb_inst[i], fr.alu_alpha_inst[i]] = [st.alu_word(i, 2), st.alu_word(i, 3)];
                fr.alu_ext_addr[i] = st.alu_word(i, 4);
            }
            for i in 0..fragment::TEX_BANKED {
                fr.tex_inst[i] = st.tex_word(i);
            }
        } else {
            for i in 0..fragment::TEX_MAX {
                fr.tex_inst[i] = r(US_TEX_INST + 4 * i as u32);
            }
            for i in 0..fragment::ALU_MAX {
                let o = 4 * i as u32;
                fr.alu_rgb_addr[i] = r(US_ALU_RGB_ADDR + o);
                fr.alu_alpha_addr[i] = r(US_ALU_ALPHA_ADDR + o);
                fr.alu_rgb_inst[i] = r(US_ALU_RGB_INST + o);
                fr.alu_alpha_inst[i] = r(US_ALU_ALPHA_INST + o);
            }
        }
        let fprog = FragmentProgram::decode(&fr)
            .map_err(|e| format!("fragment program: {} at {}", e.what, e.index))?;
        let mut tex: [Option<Texture>; UNITS] = Default::default();
        for t in fprog.levels.iter().flat_map(|l| &l.tex) {
            if t.op != TexOp::Nop && tex[t.tex_id as usize].is_none() {
                tex[t.tex_id as usize] = Some(Texture::capture(st, t.tex_id as usize, &mc)?);
            }
        }
        for (l, level) in fprog.levels.iter().enumerate() {
            for t in level.tex.iter().filter(|t| t.op != TexOp::Nop) {
                let mip = tex[t.tex_id as usize]
                    .as_ref()
                    .is_some_and(|x| x.mipmapped());
                need(
                    !mip || l == 0,
                    "a mipmapped texture read after the first indirection level (the level of detail needs the interpolated coordinate)",
                )?;
                need(
                    !mip || t.op != TexOp::LodBias,
                    "a LODBIAS lookup of a mipmapped texture (the bias operand is not documented)",
                )?;
            }
        }
        let mut fconsts = [[0u32; 4]; fragment::CONSTS];
        for (i, c) in fconsts.iter_mut().enumerate() {
            *c = [0, 1, 2, 3].map(|k| r(US_ALU_CONST + 16 * i as u32 + 4 * k) & 0xff_ffff);
        }

        // Render target 0: the shader's components, stored in the buffer's own width.
        let of = r(US_OUT_FMT);
        let pitch = r(RB3D_COLORPITCH);
        let code = pitch >> 21 & 15;
        let format = ColorFormat::from_code(code)
            .ok_or_else(|| format!("colour buffer format {code} ({})", format_name(code)))?;
        need(
            of & 0x1f == format.out_fmt(),
            "render target 0 output format other than the buffer's own (C4_8, or C4_16 at 64 bits)",
        )?;
        need(of >> 16 & 15 == 0, "a signed render target output")?;
        let sel = [8, 10, 12, 14].map(|s| of >> s & 3);
        let lanes = format.lanes();
        need(
            (0..4).all(|a| (0..a).all(|b| lanes >> a & lanes >> b & 1 == 0 || sel[a] != sel[b])),
            "render target component selects that repeat",
        )?;
        need(pitch >> 19 & 3 == 0, "a byte-swapped colour buffer")?;
        need(
            blend.is_none() || format.blendable(),
            "blending into an 8-bit or 64-bit colour buffer",
        )?;
        let bytes = format.bytes();
        let color = Color {
            offset: place(r(RB3D_COLOROFFSET) & !0x1f)?,
            layout: tile_layout(
                "colour buffer",
                bytes,
                (pitch >> 1 & 0x1fff) * 2,
                pitch,
                &[Micro::Linear, Micro::Tiled, Micro::Square],
            )?,
            sel,
            mask: r(RB3D_COLOR_CHANNEL_MASK) & 15,
            format,
        };
        need(
            !color.layout.macro_tiled() || color.offset & 0x7ff == 0,
            "a macro-tiled colour buffer whose base is not 2 KB aligned",
        )?;

        let zc = r(ZB_CNTL);
        need(
            r(GB_ENABLE) >> 4 & 3 == 0,
            "automatic stencil increment and decrement",
        )?;
        need(
            r(GB_SELECT) >> 3 & 3 == 0,
            "a depth or 1/w select other than Z and 1/w (GB_SELECT)",
        )?;
        let (z_on, s_on) = (zc & 2 != 0, zc & 1 != 0);
        let cb_on = r(ZB_BW_CNTL) >> 5 & 1 != 0;
        let surface = if z_on || s_on || cb_on {
            let (fmt, dp) = (r(ZB_FORMAT) & 15, r(ZB_DEPTHPITCH));
            need(
                fmt == 0 || fmt == 2,
                "depth format other than 16-bit or 24-bit integer",
            )?;
            need(
                !s_on || fmt == 2,
                "stencil without the 24-bit depth and 8-bit stencil format",
            )?;
            need(dp >> 19 & 3 == 0, "a byte-swapped depth buffer")?;
            need(zc & 8 == 0, "signed depth compare")?;
            need(dp >> 2 & 0xfff != 0, "a depth buffer pitch of zero")?;
            // The Z unit takes the square block at 16 bits and the 4 by 2 block at 32.
            let (bytes, micros) = if fmt == 0 {
                (2, [Micro::Linear, Micro::Square])
            } else {
                (4, [Micro::Linear, Micro::Tiled])
            };
            let layout = tile_layout("depth buffer", bytes, (dp >> 2 & 0xfff) * 4, dp, &micros)?;
            let offset = place(r(ZB_DEPTHOFFSET) & !0x1f)?;
            need(
                !layout.macro_tiled() || offset & 0x7ff == 0,
                "a macro-tiled depth buffer whose base is not 2 KB aligned",
            )?;
            Some((fmt, layout, offset))
        } else {
            None
        };
        let cb_clear = match surface {
            Some((_, layout, offset)) if cb_on => {
                need(
                    !(z_on || s_on),
                    "a colour clear through the Z unit (ZB_CB_CLEAR) with the depth or stencil test on",
                )?;
                Some(CbClear {
                    offset,
                    layout,
                    value: r(ZB_DEPTHCLEARVALUE),
                })
            }
            _ => None,
        };
        let depth = if let Some((fmt, layout, offset)) = surface.filter(|_| z_on || s_on) {
            use ZFunc::*;
            let sc = r(ZB_ZSTENCILCNTL);
            let func = [
                Never,
                Less,
                LessEqual,
                Equal,
                GreaterEqual,
                Greater,
                NotEqual,
                Always,
            ][(sc & 7) as usize];
            let (rm, face) = (r(ZB_STENCILREFMASK), |s: u32| StencilFace {
                func: sc >> s & 7,
                fail: sc >> (s + 3) & 7,
                zpass: sc >> (s + 6) & 7,
                zfail: sc >> (s + 9) & 7,
            });
            Some(Depth {
                offset,
                layout,
                bits: if fmt == 0 { 16 } else { 24 },
                z_test: z_on,
                func,
                write: z_on && zc & 4 != 0,
                stencil: s_on.then(|| Stencil {
                    front: face(3),
                    back: StencilFace {
                        func: sc >> 15 & 7,
                        fail: sc >> 18 & 7,
                        zpass: sc >> 21 & 7,
                        zfail: sc >> 24 & 7,
                    },
                    two_sided: zc >> 4 & 1 != 0,
                    reference: rm & 0xff,
                    mask: rm >> 8 & 0xff,
                    write_mask: rm >> 16 & 0xff,
                }),
            })
        } else {
            None
        };

        // Which stream elements feed which vertex-program inputs.
        let mut elems = Vec::new();
        let mut lasts = 0;
        'streams: for k in 0..8u32 {
            let (c, e) = (
                r(VAP_PROG_STREAM_CNTL + 4 * k),
                r(VAP_PROG_STREAM_CNTL_EXT + 4 * k),
            );
            for h in 0..2 {
                let (c, e) = (c >> (16 * h), e >> (16 * h));
                let el = Elem {
                    ty: c & 15,
                    skip: c >> 4 & 15,
                    dst: (c >> 8 & 31) as usize,
                    last: c >> 13 & 1 != 0,
                    norm: c >> 15 & 1 != 0,
                    signed: c >> 14 & 1 != 0,
                    sgn: r(VAP_PSC_SGN_NORM_CNTL) >> (2 * (2 * k + h)) & 3,
                    swz: [0, 3, 6, 9].map(|s| e >> s & 7),
                    wena: e >> 12 & 15,
                };
                need(el.ty <= 7, "a packed or reserved vertex component type")?;
                need(
                    el.ty < 4 || !(el.signed && el.norm) || el.sgn < 3,
                    "a reserved signed normalise method",
                )?;
                need(
                    el.swz.iter().all(|&s| s <= 5),
                    "a reserved vertex swizzle select",
                )?;
                lasts += el.last as u32;
                elems.push(el);
                if lasts == num_arrays.max(1) {
                    break 'streams;
                }
            }
        }
        if let Some(cut) = cut_by_size(&elems, array_sizes) {
            (elems, lasts) = (cut, num_arrays);
        }
        need(
            lasts == num_arrays.max(1),
            "a vertex stream program with fewer ends than arrays",
        )?;

        // Rasterizer routing and shading.
        let fmt0 = r(VAP_OUT_VTX_FMT_0);
        let fmt1 = r(VAP_OUT_VTX_FMT_1);
        need(fmt0 & 1 != 0, "no output position")?;
        let gc = r(GA_COLOR_CONTROL);
        for c in 0..4 {
            if fmt0 >> (1 + c) & 1 != 0 {
                need(
                    gc >> (4 * c) & 15 == 0b1010,
                    "a colour that is not Gouraud shaded",
                )?;
            }
        }
        let count = (r(RS_INST_COUNT) & 15) + 1;
        let rs_inst = (0..count).map(|i| r(RS_INST + 4 * i)).collect();
        let rs_ip = [0, 1, 2, 3, 4, 5, 6, 7].map(|i| r(RS_IP + 4 * i));

        let clip_cntl = r(VAP_CLIP_CNTL);
        need(
            clip_cntl >> 16 & 1 == 1 || r(VAP_VTE_CNTL) >> 8 & 3 == 0,
            "clipping with x, y or z already divided by w (VTX_XY_FMT, VTX_Z_FMT); set CLIP_DISABLE",
        )?;
        need(clip_cntl & 0x3f == 0, "user clip planes")?;
        need(clip_cntl >> 17 & 1 == 0, "culling against user clip planes")?;
        let cull = r(SU_CULL_MODE);
        Ok(Config {
            mc,
            vprog,
            vconsts,
            fprog,
            fconsts,
            tex,
            elems,
            swap: r(VAP_CNTL_STATUS) & 3,
            fmt0,
            fmt1,
            vte: r(VAP_VTE_CNTL),
            vport: [0, 1, 2, 3, 4, 5].map(|i| r(VAP_VPORT + 4 * i)),
            rs_ip,
            rs_inst,
            cull_front: cull & 1 != 0,
            cull_back: cull & 2 != 0,
            front_cw: cull & 4 != 0,
            color,
            blend,
            alpha_test,
            point_half: (r(GA_POINT_SIZE) >> 16, r(GA_POINT_SIZE) & 0xffff),
            point_minmax: r(GA_POINT_MINMAX),
            disc: (r(VAP_GB_HORZ_DISC_ADJ), r(VAP_GB_VERT_DISC_ADJ)),
            line_half: r(GA_LINE_CNTL) & 0xffff,
            line_end: r(GA_LINE_CNTL) >> 16 & 3,
            subpixel: if r(GB_TILE_CONFIG) >> 16 & 1 != 0 {
                16
            } else {
                12
            },
            stuff: r(GB_ENABLE) & 3,
            stuff_src: [0, 1, 2, 3, 4, 5, 6, 7].map(|t| r(GB_ENABLE) >> (16 + 2 * t) & 3),
            point_st: [0, 1, 2, 3].map(|i| r(GA_POINT_S0 + 4 * i)),
            depth,
            cb_clear,
            vtx_dwords: r(VAP_VTX_SIZE) & 0x7f,
            clip: clip_cntl >> 16 & 1 == 0,
            dx_clip: r(VAP_CNTL) >> 22 & 1 != 0,
            clip_rects,
            clip_rule: r(SC_CLIP_RULE) & 0xffff,
            scissor,
        })
    }

    /// The stream elements as the device's vertex fetch takes them.
    #[cfg(feature = "wgpu")]
    pub fn stream_elements(&self) -> Vec<crate::gpu::vertex::Element> {
        self.elems
            .iter()
            .map(|e| crate::gpu::vertex::Element {
                ty: e.ty,
                skip: e.skip,
                dst: e.dst,
                last: e.last,
                norm: e.norm,
                signed: e.signed,
                sgn: e.sgn,
                swz: e.swz,
                wena: e.wena,
            })
            .collect()
    }

    /// Dwords a vertex takes from one array: the elements up to the next end of vertex.
    fn elems_of(&self, array: usize) -> &[Elem] {
        let mut n = 0;
        let mut start = 0;
        for (i, e) in self.elems.iter().enumerate() {
            if e.last {
                if n == array {
                    return &self.elems[start..=i];
                }
                n += 1;
                start = i + 1;
            }
        }
        &[]
    }
}

/// Mesa marks LAST_VEC once, on the program's last element, and gives each element its own array.
/// Cut the program up to its first LAST_VEC into arrays by size, if that fills exactly `sizes`.
fn cut_by_size(elems: &[Elem], sizes: &[u32]) -> Option<Vec<Elem>> {
    let mut out = elems[..=elems.iter().position(|e| e.last)?].to_vec();
    let (mut array, mut taken) = (0, 0);
    for e in &mut out {
        taken += dwords_of(e.ty) + e.skip as usize;
        let size = *sizes.get(array)? as usize;
        e.last = taken == size;
        if e.last {
            (array, taken) = (array + 1, 0);
        }
    }
    (array == sizes.len()).then_some(out)
}

fn dwords_of(ty: u32) -> usize {
    [1, 2, 3, 4, 1, 1, 1, 2][ty as usize]
}

/// A fixed-point component of `bits` bits as fp32 (the R3xx guide's `NORMALIZE` table).
fn fixed(e: &Elem, raw: u32, bits: u32) -> u32 {
    let max = (1u32 << bits) - 1;
    if !e.signed {
        return if e.norm {
            unorm_to_float(F, raw, max)
        } else {
            from_i64(F, i64::from(raw))
        };
    }
    let v = (raw << (32 - bits)) as i32 >> (32 - bits);
    if !e.norm {
        return from_i64(F, i64::from(v));
    }
    // Method 2 has no zero; 1 holds the lowest value at -1.
    let (num, den) = match e.sgn {
        2 => (2 * v + 1, max),
        1 => (v.max(-((max >> 1) as i32)), max >> 1),
        _ => (v, max >> 1),
    };
    let magnitude = unorm_to_float(F, num.unsigned_abs(), den);
    magnitude | u32::from(num < 0) << 31
}

/// Unpack one element to four fp32 words; missing components are 0, 0, 0, 1
/// (the guide says so for `SHORT_2`, *inferred* for the floats).
fn unpack(e: &Elem, w: &[u32]) -> [u32; 4] {
    let one = F.one();
    let mut v = [0, 0, 0, one];
    match e.ty {
        0..=3 => w
            .iter()
            .take(e.ty as usize + 1)
            .enumerate()
            .for_each(|(i, &x)| v[i] = F.from_f32_bits(x)),
        _ => {
            let (bits, n) = match e.ty {
                6 => (16, 2),
                7 => (16, 4),
                _ => (8, 4),
            };
            for (i, c) in v.iter_mut().enumerate().take(n) {
                // D3DCOLOR swaps X and Z.
                let k = if e.ty == 5 && i != 3 { 2 - i } else { i } as u32;
                let word = w[(k * bits / 32) as usize] >> (k * bits % 32);
                *c = fixed(e, word & ((1 << bits) - 1), bits);
            }
        }
    }
    let src = [v[0], v[1], v[2], v[3], 0, one];
    let mut out = [0; 4];
    for c in 0..4 {
        out[c] = src[e.swz[c] as usize];
    }
    out
}

/// Where a draw's vertices come from.
pub enum Source<'a> {
    /// Arrays in memory: (address, dwords per record, stride in dwords).
    Arrays(&'a [(u64, u32, u32)]),
    Immediate(&'a [u32]),
}

/// Build the vertex program's inputs for vertex `id`. `read` fetches dwords
/// from memory; Err is the address that faulted.
pub fn inputs(
    cfg: &Config,
    src: &Source,
    id: u32,
    mut read: impl FnMut(u64, &mut [u32]) -> Result<(), u64>,
) -> Result<VertexState, u64> {
    let mut st = VertexState::default();
    for i in 0..vertex::INPUTS {
        st.input[i] = [0, 0, 0, F.one()];
    }
    let put = |st: &mut VertexState, e: &Elem, w: &[u32]| {
        let v = unpack(e, w);
        for (c, &x) in v.iter().enumerate() {
            if e.wena >> c & 1 != 0 && e.dst < vertex::INPUTS {
                st.input[e.dst][c] = x;
            }
        }
    };
    match src {
        Source::Arrays(arrays) => {
            for (a, &(addr, count, stride)) in arrays.iter().enumerate() {
                let mut buf = [0u32; 128];
                let n = (count as usize).min(128);
                read(addr + 4 * (id as u64 * stride as u64), &mut buf[..n])?;
                let mut at = 0;
                for e in cfg.elems_of(a) {
                    let d = dwords_of(e.ty);
                    if at + d <= n {
                        put(&mut st, e, &buf[at..at + d]);
                    }
                    at += d + e.skip as usize;
                }
            }
        }
        Source::Immediate(data) => {
            let rec = &data[id as usize * cfg.vtx_dwords as usize..][..cfg.vtx_dwords as usize];
            let mut at = 0;
            for e in &cfg.elems {
                let d = dwords_of(e.ty);
                if at + d <= rec.len() {
                    put(&mut st, e, &rec[at..at + d]);
                }
                at += d + e.skip as usize;
            }
        }
    }
    Ok(st)
}

/// The vertex as the clipper takes it: the clip-space position and the rasterizer input packet.
/// `stuffed` (a point draw with `GB_ENABLE` bit 0) leaves two zero words for each texture whose
/// vertex output is empty and whose source is not 0; `stuff_slots` says where.
pub fn clip_vertex(cfg: &Config, out: &VertexState, stuffed: bool) -> ClipVertex {
    // The output registers are packed: position, point size, colours, textures.
    let mut at = 1 + (cfg.fmt0 >> 16 & 1) as usize;
    let mut packet = Vec::new();
    for c in 0..4 {
        if cfg.fmt0 >> (1 + c) & 1 != 0 {
            packet.extend_from_slice(&out.out[at]);
            at += 1;
        }
    }
    for t in 0..8 {
        let n = (cfg.fmt1 >> (3 * t) & 7) as usize;
        if n > 0 {
            packet.extend_from_slice(&out.out[at][..n.min(4)]);
            at += 1;
        } else if stuffed && cfg.stuff_src[t] != 0 {
            packet.extend([0, 0]);
        }
    }
    // VTX_W0_FMT clear means the incoming w is 1/w: the clipper works in w.
    let mut pos = out.out[0];
    if cfg.vte >> 10 & 1 == 0 {
        pos[3] = F.rcp(pos[3]);
    }
    ClipVertex { pos, packet }
}

/// Where `clip_vertex` leaves the stuffed words of a point's packet: S's index for each texture
/// that the vertex does not supply and whose source is not 0 (a vertex texture wins).
pub fn stuff_slots(cfg: &Config) -> Vec<usize> {
    let mut at = 4 * colors(cfg);
    let mut slots = Vec::new();
    for t in 0..8 {
        let n = (cfg.fmt1 >> (3 * t) & 7) as usize;
        if n > 0 {
            at += n.min(4);
        } else if cfg.stuff_src[t] != 0 {
            slots.push(at);
            at += 2;
        }
    }
    slots
}

/// Perspective divide and viewport. None when the vertex is at or behind the eye or off
/// screen by more than setup's range, which clipping (when on) keeps from happening.
pub fn project(cfg: &Config, cv: &ClipVertex) -> Option<Vertex> {
    let pos = cv.pos;
    let w = pos[3];
    if F.is_zero(w) || F.is_neg(w) {
        return None;
    }
    let inv_w = F.rcp(w);
    let xy = if cfg.vte >> 8 & 1 != 0 {
        [pos[0], pos[1]]
    } else {
        [F.mul(pos[0], inv_w), F.mul(pos[1], inv_w)]
    };
    let z = if cfg.vte >> 9 & 1 != 0 {
        pos[2]
    } else {
        F.mul(pos[2], inv_w)
    };
    let vp = |v: u32, i: usize| {
        let (scale, offset) = (cfg.vport[2 * i], cfg.vport[2 * i + 1]);
        let v = if cfg.vte >> (2 * i) & 1 != 0 {
            F.mul(v, scale)
        } else {
            v
        };
        if cfg.vte >> (2 * i + 1) & 1 != 0 {
            F.add(v, offset)
        } else {
            v
        }
    };
    let (x, y, z) = (
        to_fixed(F, vp(xy[0], 0), 4),
        to_fixed(F, vp(xy[1], 1), 4),
        vp(z, 2),
    );
    if x.abs() > LIMIT || y.abs() > LIMIT {
        return None;
    }
    Some(Vertex {
        x,
        y,
        z,
        inv_w,
        packet: cv.packet.clone(),
    })
}

impl Config {
    /// Whether any texture the draw reads has mipmap levels.
    pub fn mipmapped(&self) -> bool {
        self.tex.iter().flatten().any(|t| t.mipmapped())
    }

    /// Subpixel units as 28.4 fixed point, to the nearest (*approximation*: the rasteriser's
    /// 1/16 grid stands in for the chip's 1/12 or 1/16).
    pub fn subpixels(&self, v: u32) -> i64 {
        (v as i64 * 16 + self.subpixel / 2) / self.subpixel
    }

    /// The words of a vertex's rasterizer input packet, without point stuffing.
    #[cfg(feature = "wgpu")]
    pub(crate) fn packet_words(&self) -> u32 {
        let texels: u32 = (0..8).map(|t| (self.fmt1 >> (3 * t) & 7).min(4)).sum();
        4 * colors(self) as u32 + texels
    }

    #[cfg(feature = "wgpu")]
    pub(crate) fn vte(&self) -> u32 {
        self.vte
    }

    #[cfg(feature = "wgpu")]
    pub(crate) fn vport(&self) -> [u32; 6] {
        self.vport
    }

    #[cfg(feature = "wgpu")]
    /// The header of `point_setup.wgsl`, all but the count, the clip box and the row limit; `points`
    /// says whether the draw's texture coordinates may be stuffed.
    pub(crate) fn point_setup(&self, points: bool) -> [u32; SETUP_WORDS] {
        let mut w = [0u32; SETUP_WORDS];
        w[2] = u32::from(self.clip) | u32::from(self.dx_clip) << 1 | u32::from(self.front_cw) << 2;
        (w[3], w[4], w[5]) = (self.vte, self.fmt0, self.fmt1);
        w[10..16].copy_from_slice(&self.vport);
        (w[16], w[17]) = self.disc;
        (w[20], w[21]) = (self.subpixel as u32, self.point_minmax);
        w[23] = self.rs_inst.len() as u32;
        w[24..24 + self.rs_inst.len()].copy_from_slice(&self.rs_inst);
        w[40..48].copy_from_slice(&self.rs_ip);
        if points && self.stuff & 1 != 0 {
            // The textures to stuff: `stuff_slots` leaves out those the vertex supplies.
            w[48] = (0..8).fold(0, |m, t| m | u32::from(self.stuff_src[t] != 0) << t);
        }
        w[49..53].copy_from_slice(&self.point_st);
        w
    }

    /// Whether the vertices carry a point size of their own (the output format's point size bit).
    pub fn per_vertex_point_size(&self) -> bool {
        self.fmt0 >> 16 & 1 != 0
    }

    /// The columns and rows of pixels the colour buffer (and the depth buffer, when on) hold
    /// inside their memory: the board's, or the AGP window for a surface in system memory.
    pub fn extent(&self) -> (u32, u32) {
        let rows = |offset: u64, l: &Layout| l.rows_in(self.mc.room(offset)).min(1 << 16) as u32;
        let color = &self.color;
        let mut r = rows(color.offset, &color.layout);
        let mut c = color.layout.pitch();
        let others = self.depth.map(|d| (d.offset, d.layout));
        for (offset, l) in others
            .into_iter()
            .chain(self.cb_clear.map(|z| (z.offset, z.layout)))
        {
            r = r.min(rows(offset, &l));
            c = c.min(l.pitch());
        }
        (c, r)
    }
}

/// Words of `Config::point_setup`.
#[cfg(feature = "wgpu")]
pub(crate) const SETUP_WORDS: usize = 53;

/// Number of colour vectors at the front of the packet.
pub fn colors(cfg: &Config) -> usize {
    (cfg.fmt0 >> 1 & 15).count_ones() as usize
}

/// A fragment's pixel-stack registers, loaded as the rasterizer instructions say.
pub fn fragment_regs(cfg: &Config, packet: &[u32]) -> FragmentState {
    let ncol = colors(cfg);
    let tex = &packet[(4 * ncol).min(packet.len())..];
    let mut st = FragmentState::default();
    let h = |w: u32| FP24.from_f32_bits(w);
    let one = FP24.one();
    for &inst in &cfg.rs_inst {
        let (tex_id, tex_cn, tex_addr) = (
            (inst & 7) as usize,
            inst >> 3 & 7,
            (inst >> 6 & 31) as usize,
        );
        let (col_id, col_cn, col_addr) = (
            (inst >> 11 & 7) as usize,
            inst >> 14 & 7,
            (inst >> 17 & 31) as usize,
        );
        if col_cn != 0 {
            let ip = cfg.rs_ip[col_id];
            let (ptr, fmt) = ((ip >> 6 & 7) as usize, ip >> 9 & 15);
            let src = packet
                .get(4 * ptr..4 * ptr + 4)
                .map_or([0; 4], |s| [h(s[0]), h(s[1]), h(s[2]), h(s[3])]);
            let rgb = |i: usize| match fmt >> 2 {
                0 => src[i],
                1 => 0,
                _ => one,
            };
            let a = match fmt & 3 {
                0 => src[3],
                1 => 0,
                _ => one,
            };
            st.regs[col_addr] = [rgb(0), rgb(1), rgb(2), a];
        }
        if tex_cn != 0 {
            let ip = cfg.rs_ip[tex_id];
            let ptr = (ip & 63) as usize;
            let comp = |sel: u32| match sel {
                0..=3 => tex.get(ptr + sel as usize).map_or(0, |&w| h(w)),
                4 => 0,
                _ => one,
            };
            st.regs[tex_addr] = [13, 16, 19, 22].map(|s| comp(ip >> s & 7));
        }
    }
    st
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unsigned_bytes_unpack_in_either_colour_order() {
        let mk = |ty, norm| Elem {
            ty,
            skip: 0,
            dst: 0,
            last: true,
            norm,
            signed: false,
            sgn: 0,
            swz: [0, 1, 2, 3],
            wena: 15,
        };
        let w = [0x80_40_20_ffu32];
        let n = unpack(&mk(4, true), &w);
        assert_eq!(n[0], F.one());
        let a = f32::from_bits(n[3]);
        assert!(a <= 128.0 / 255.0 && a > 0.5019, "{a}");
        let d = unpack(&mk(5, false), &w);
        assert_eq!(d.map(f32::from_bits), [64.0, 32.0, 255.0, 128.0]);
    }

    #[test]
    fn missing_components_are_zero_zero_zero_one_and_swizzle_selects_constants() {
        let e = Elem {
            ty: 1,
            skip: 0,
            dst: 0,
            last: true,
            norm: false,
            signed: false,
            sgn: 0,
            swz: [1, 0, 4, 5],
            wena: 15,
        };
        let v = unpack(&e, &[2.0f32.to_bits(), 3.0f32.to_bits()]);
        assert_eq!(v.map(f32::from_bits), [3.0, 2.0, 0.0, 1.0]);
    }
}

#[cfg(test)]
mod stencil_tests {
    use super::*;

    fn st(reference: u32, mask: u32, write_mask: u32) -> Stencil {
        let f = StencilFace {
            func: 7,
            fail: 0,
            zfail: 0,
            zpass: 0,
        };
        Stencil {
            front: f,
            back: f,
            two_sided: false,
            reference,
            mask,
            write_mask,
        }
    }

    #[test]
    fn the_tests_compare_the_masked_reference_with_the_masked_stored_value() {
        let s = st(0b1010_0001, 0x0f, 0xff);
        assert!(s.test(3, 0xf1) && s.test(3, 0x01) && !s.test(3, 0x02));
        assert!(s.test(1, 0x05) && !s.test(1, 0x01) && s.test(2, 0x01));
        assert!(s.test(4, 0x01) && s.test(5, 0x00) && !s.test(5, 0x01) && s.test(6, 0x02));
        assert!(!s.test(0, 0) && s.test(7, 9));
    }

    #[test]
    fn the_operations_clamp_wrap_invert_replace_and_respect_the_write_mask() {
        let s = st(0x2a, 0xff, 0xff);
        assert_eq!([0, 1, 2].map(|o| s.apply(o, 0x77)), [0x77, 0, 0x2a]);
        assert_eq!(
            [s.apply(3, 255), s.apply(3, 4), s.apply(4, 0), s.apply(4, 4)],
            [255, 5, 0, 3]
        );
        assert_eq!(
            [s.apply(5, 0x0f), s.apply(6, 255), s.apply(7, 0)],
            [0xf0, 0, 255]
        );
        // Only the masked planes change.
        let s = st(0xff, 0xff, 0x0f);
        assert_eq!(s.apply(2, 0xa0), 0xaf);
        assert_eq!(s.apply(1, 0xff), 0xf0);
    }

    #[test]
    fn fixed_point_vertex_components_follow_the_guides_normalize_table() {
        let elem = |ty, signed, norm, sgn| Elem {
            ty,
            skip: 0,
            dst: 0,
            last: true,
            norm,
            signed,
            sgn,
            swz: [0, 1, 2, 3],
            wena: 15,
        };
        let got = |e: Elem, w: &[u32]| unpack(&e, w).map(f32::from_bits);
        // SHORT_2 holds -2 and 3; the other components are 0 and 1.
        let pair = [0x0003_fffe];
        assert_eq!(got(elem(6, true, false, 0), &pair), [-2.0, 3.0, 0.0, 1.0]);
        assert_eq!(
            got(elem(6, false, false, 0), &pair),
            [65534.0, 3.0, 0.0, 1.0]
        );
        let four = [0x7fff_8000, 0x0000_ffff];
        assert_eq!(
            got(elem(7, true, false, 0), &four),
            [-32768.0, 32767.0, -1.0, 0.0]
        );
        assert_eq!(got(elem(7, false, true, 0), &four)[2], 1.0);
        // The three signed normalise methods on -128, 127 and 0 bytes.
        let bytes = [0x0000_7f80];
        assert_eq!(got(elem(4, true, true, 0), &bytes)[1..], [1.0, 0.0, 0.0]);
        assert!(got(elem(4, true, true, 0), &bytes)[0] < -1.0);
        assert_eq!(got(elem(4, true, true, 1), &bytes), [-1.0, 1.0, 0.0, 0.0]);
        let third = got(elem(4, true, true, 2), &bytes);
        assert_eq!(third[..2], [-1.0, 1.0]);
        assert_eq!(third[2], f32::from_bits(unorm_to_float(F, 1, 255)));
    }
}
