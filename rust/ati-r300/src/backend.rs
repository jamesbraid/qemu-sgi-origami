// SPDX-License-Identifier: BSD-3-Clause
//! Where the shader units and scan-out run. `Cpu` is the reference; the GPU
//! back end (feature `wgpu`) must return the same words.

use crate::scanout::{self, Mode};
use crate::shader::fragment::{self, FragmentProgram, FragmentState};
use crate::shader::vertex::{self, VertexProgram, VertexState};

pub trait Backend: Send {
    fn name(&self) -> String;
    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vertex::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), String>;
    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), String>;
    /// `src` is `mode.source_len()` bytes, `out` is `width * height` words.
    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), String>;
}

pub struct Cpu;

impl Backend for Cpu {
    fn name(&self) -> String {
        "cpu".into()
    }

    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vertex::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), String> {
        states.iter_mut().for_each(|s| prog.run(s, consts));
        Ok(())
    }

    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), String> {
        states
            .iter_mut()
            .for_each(|s| prog.run(s, consts, &mut fragment::NoTextures));
        Ok(())
    }

    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), String> {
        scanout::convert(mode, src, out);
        Ok(())
    }
}
