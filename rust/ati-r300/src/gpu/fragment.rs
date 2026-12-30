// SPDX-License-Identifier: BSD-3-Clause
//! The fragment program as one interpreter over the compact fp24 library. It gives
//! `FragmentProgram::run`'s words; the frame kernel takes programs without texture instructions.

use crate::shader::{
    float::FP24,
    fragment::{FragmentProgram, FragmentState, TexOp, HIGH_TEMPS, TEMPS},
    wgsl_lib::soft_float_lib,
};

/// Words per frame of the frame kernel: 64 temporaries, 4 outputs, depth, the written-component
/// mask, the depth-written flag and one of padding.
pub const FRAME_WORDS: usize = 276;

const OUT: usize = 4 * (TEMPS + HIGH_TEMPS);

/// Words of one texture unit (`texture.wgsl`'s `TEX_UNIT`).
pub(super) const UNIT_WORDS: usize = 44;

/// The f24 library and the interpreter, without bindings: the including kernel defines
/// `fs_code`, `fs_const` and `fs_sample`, sets `fs_r`, and calls `fs_reset` and `fs_exec`.
pub fn alu_wgsl() -> String {
    soft_float_lib("f24", FP24) + include_str!("fragment.wgsl")
}

/// Level count, offset of `units`, each level's counted texture words and counted five-word ALU
/// instructions, then `units`. Without `units` a texture instruction is refused.
pub fn encode(
    prog: &FragmentProgram,
    units: &[[u32; UNIT_WORDS]],
) -> Result<Vec<u32>, &'static str> {
    let mut code = vec![prog.levels.len() as u32, 0];
    for level in &prog.levels {
        let tex = level.tex.iter().filter(|t| t.op != TexOp::Nop);
        let count = tex.clone().count();
        if count > 0 && units.is_empty() {
            return Err("a texture instruction in a fragment program");
        }
        code.push(count as u32);
        code.extend(tex.map(|t| {
            t.op as u32 | u32::from(t.src) << 4 | u32::from(t.dst) << 10 | u32::from(t.tex_id) << 16
        }));
        code.push(level.alu.len() as u32);
        for a in &level.alu {
            let high = |h: [bool; 3], dest: bool| {
                (0..3).fold((dest as u32) << 3, |x, i| x | (h[i] as u32) << i)
            };
            code.extend(a.words);
            code.push(
                high(a.rgb.high, a.rgb.dest_high) | high(a.alpha.high, a.alpha.dest_high) << 4,
            );
        }
    }
    code[1] = code.len() as u32;
    code.extend(units.iter().flatten());
    Ok(code)
}

/// `st` as a frame of the frame kernel.
pub fn frame(st: &FragmentState) -> [u32; FRAME_WORDS] {
    let mut f = [0; FRAME_WORDS];
    for (d, r) in f.iter_mut().zip(st.regs.iter().chain(&st.hi).flatten()) {
        *d = *r;
    }
    for (d, o) in f[OUT..].iter_mut().zip(st.out.iter().flatten()) {
        *d = *o;
    }
    f[OUT + 16] = st.w;
    f[OUT + 17] = (0..4).fold(0, |a, t| a | (st.out_written[t] as u32) << (4 * t));
    f[OUT + 18] = st.w_written as u32;
    f
}

/// The state a frame holds. The ALU sets no kill flag.
pub fn state(f: &[u32]) -> FragmentState {
    let mut st = FragmentState::default();
    for (d, r) in st.regs.iter_mut().chain(&mut st.hi).flatten().zip(f) {
        *d = *r;
    }
    for (d, o) in st.out.iter_mut().flatten().zip(&f[OUT..]) {
        *d = *o;
    }
    st.w = f[OUT + 16];
    for t in 0..4 {
        st.out_written[t] = (f[OUT + 17] >> (4 * t)) as u8 & 15;
    }
    st.w_written = f[OUT + 18] != 0;
    st
}

/// Bindings: 0 the constants, 1 the frames, 2 the encoded program, 3 a uniform whose x is the
/// pixel count.
const FRAME_ENTRY: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<storage, read> code: array<u32>;
@group(0) @binding(3) var<uniform> params: vec4<u32>;

fn fs_code(i: u32) -> u32 { return code[i]; }
fn fs_sample(id: u32, coord: vec4<u32>, proj: bool, src: u32) -> vec4<u32> { return vec4<u32>(0u); }
fn fs_const(i: u32) -> vec4<u32> {
    return vec4<u32>(consts[4u * i], consts[4u * i + 1u], consts[4u * i + 2u], consts[4u * i + 3u]);
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x >= params.x) { return; }
    let base = gid.x * 276u;
    fs_reset();
    for (var i = 0u; i < 256u; i = i + 1u) { fs_r[i >> 2u][i & 3u] = frames[base + i]; }
    for (var i = 0u; i < 16u; i = i + 1u) { fs_o[i >> 2u][i & 3u] = frames[base + 256u + i]; }
    fs_w = frames[base + 272u];
    fs_ow = frames[base + 273u];
    fs_ww = frames[base + 274u];
    fs_exec();
    for (var i = 0u; i < 256u; i = i + 1u) { frames[base + i] = fs_r[i >> 2u][i & 3u]; }
    for (var i = 0u; i < 16u; i = i + 1u) { frames[base + 256u + i] = fs_o[i >> 2u][i & 3u]; }
    frames[base + 272u] = fs_w;
    frames[base + 273u] = fs_ow;
    frames[base + 274u] = fs_ww;
}
";

/// The frame kernel's source.
pub fn frame_wgsl() -> String {
    alu_wgsl() + FRAME_ENTRY
}

/// The interpreter over frames, built once at device open for every program.
pub struct FragmentKernel {
    pub layout: wgpu::BindGroupLayout,
    pub pipeline: wgpu::ComputePipeline,
}

impl FragmentKernel {
    pub fn new(
        device: &wgpu::Device,
        cache: Option<&wgpu::PipelineCache>,
    ) -> Result<FragmentKernel, String> {
        FragmentKernel::from_source(device, cache, &frame_wgsl())
    }

    /// `new` for another source, so a test can build a mutant.
    pub fn from_source(
        device: &wgpu::Device,
        cache: Option<&wgpu::PipelineCache>,
        source: &str,
    ) -> Result<FragmentKernel, String> {
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("r300 fragment alu"),
            source: wgpu::ShaderSource::Wgsl(source.into()),
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("r300 fragment alu"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache,
        });
        if let Some(e) = pollster::block_on(scope.pop()) {
            return Err(format!("fragment kernel: {e}"));
        }
        let layout = pipeline.get_bind_group_layout(0);
        Ok(FragmentKernel { layout, pipeline })
    }
}
