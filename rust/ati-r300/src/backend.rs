// SPDX-License-Identifier: BSD-3-Clause
//! Where the shader units and scan-out run. `Cpu` is the reference; the GPU
//! back end (feature `wgpu`) must return the same words.

use crate::scanout::{self, Mode};
use crate::shader::fragment::{self, FragmentProgram, FragmentState};
use crate::shader::vertex::{self, VertexProgram, VertexState};

/// Why a back end could not do a call. Its outputs are untouched either way.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Failure {
    /// This call does not fit (a size limit): the engine refuses it and logs why.
    Unsupported(String),
    /// The back end is not usable: the engine faults and the machine stops.
    Device(String),
}

pub trait Backend: Send {
    fn name(&self) -> String;
    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vertex::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), Failure>;
    /// Run the ALU instructions of indirection level `level` (the texture
    /// phase before it is the engine's).
    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        level: usize,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), Failure>;
    /// `src` is `mode.source_len()` bytes, `out` is `width * height` words.
    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure>;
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
    ) -> Result<(), Failure> {
        states.iter_mut().for_each(|s| prog.run(s, consts));
        Ok(())
    }

    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        level: usize,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), Failure> {
        for s in states.iter_mut() {
            for a in &prog.levels[level].alu {
                a.run(s, consts);
            }
        }
        Ok(())
    }

    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        scanout::convert(mode, src, out);
        Ok(())
    }
}
