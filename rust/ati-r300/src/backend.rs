// SPDX-License-Identifier: BSD-3-Clause
//! Where the shader units and scan-out run. `Cpu` is the reference; the GPU
//! back end (feature `wgpu`) must return the same words.

use crate::mc::{SystemBus, SystemReport};
use crate::pipeline::Config;
use crate::scanout::{self, Mode};
use crate::shader::fragment::{self, FragmentProgram, FragmentState};
use crate::shader::vertex::{self, VertexProgram, VertexState};

/// Why a back end could not do a call. Its outputs are untouched either way.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Failure {
    /// This call does not fit (a size limit): the engine refuses and logs it, or faults if resident.
    Unsupported(String),
    /// The back end is not usable: the engine faults and the machine stops.
    Device(String),
}

/// What a draw's fragments did: the engine's fragment count, clip rule note and dropped-access notes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RopCounters {
    pub stored: u32,
    pub outside: u32,
    pub seen: u32,
    pub hidden: u32,
    pub texture_missed: bool,
    pub depth_output: bool,
}

/// A device draw's primitives, as indices into its vertex states.
#[derive(Clone, Copy, Debug)]
pub enum Prims<'a> {
    Points(&'a [u32]),
    /// Three a triangle, before clip and cull.
    Triangles(&'a [u32]),
    /// Two a line, before clip.
    Lines(&'a [u32]),
}

/// A batch that has run.
#[derive(Clone, Debug)]
pub struct Retired {
    pub serial: u64,
    /// What each draw that ended in it did, in order.
    pub draws: Vec<DrawCounts>,
}

/// Called from any thread once a batch has something to retire.
pub type Wake = std::sync::Arc<dyn Fn() + Send + Sync>;

/// What one draw did on the device.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DrawCounts {
    pub stored: u32,
    pub outside: u32,
    pub seen: u32,
    pub hidden: u32,
    pub depth_output: bool,
    /// As `DrawStats::triangles` counts them.
    pub triangles: u32,
    /// A primitive was at w <= 0 or past setup's range.
    pub dropped: bool,
    /// A primitive reached rows where the draw's surfaces share pages.
    pub overlapped: bool,
    pub clip_overflow: bool,
}

pub trait Backend: Send {
    fn name(&self) -> String;
    /// Board memory is held by the back end, fed by `upload`.
    fn resident(&self) -> bool {
        false
    }
    /// Board bytes at `off` changed behind the back end's copy.
    fn upload(&mut self, _off: u64, _bytes: &[u8]) -> Result<(), Failure> {
        Ok(())
    }
    /// The vertex program over `states`; a back end without a board copy.
    fn vertices(
        &mut self,
        _prog: &VertexProgram,
        _consts: &[[u32; 4]; vertex::CONSTS],
        _states: &mut [VertexState],
    ) -> Result<(), Failure> {
        Err(Failure::Device("the back end draws whole".into()))
    }
    /// Run the ALU instructions of indirection level `level` (the texture
    /// phase before it is the engine's).
    fn fragments(
        &mut self,
        _prog: &FragmentProgram,
        _level: usize,
        _consts: &[[u32; 4]; fragment::CONSTS],
        _states: &mut [FragmentState],
    ) -> Result<(), Failure> {
        Err(Failure::Device("the back end draws whole".into()))
    }
    /// Record a draw: vertex program, setup and shading of `prims` into the board copy inside
    /// `clip`. False if the device has no room until a batch retires; resident back ends only.
    fn draw(
        &mut self,
        _cfg: &Config,
        _states: &[VertexState],
        _prims: Prims,
        _clip: (i32, i32, i32, i32),
    ) -> Result<bool, Failure> {
        Err(Failure::Device("no board copy".into()))
    }
    /// `draw` for a draw that touches system memory: it runs alone, and its stores are on the bus
    /// when this returns.
    fn draw_system(
        &mut self,
        _cfg: &Config,
        _states: &[VertexState],
        _prims: Prims,
        _clip: (i32, i32, i32, i32),
        _bus: &dyn SystemBus,
    ) -> Result<SystemReport, Failure> {
        Err(Failure::Unsupported("a surface in system memory".into()))
    }
    /// Submit the draws recorded so far, unless an earlier batch is still in flight.
    fn submit(&mut self) -> Result<(), Failure> {
        Ok(())
    }
    /// The batches that have run, oldest first. With `upto`, submit and wait for every batch up to
    /// that serial; without, never wait.
    fn retire(&mut self, _upto: Option<u64>) -> Result<Vec<Retired>, Failure> {
        Ok(Vec::new())
    }
    /// The serial of the newest batch holding a draw.
    fn newest(&self) -> u64 {
        0
    }
    /// Drop the draws not yet submitted.
    fn discard(&mut self) {}
    /// Give up what is left of a draw that `draw` has asked to be called with again.
    fn abandon_cut(&mut self) {}
    fn set_wake(&mut self, _wake: Wake) {}
    /// Give `sink` the words draws have stored in `off..end`, and forget them.
    fn resolve(
        &mut self,
        _off: u64,
        _end: u64,
        _sink: &mut dyn FnMut(u64, &[u8]),
    ) -> Result<(), Failure> {
        Err(Failure::Device("no board copy".into()))
    }
    /// The picture of `mode` from the board copy; only a resident back end is asked.
    fn compose(&mut self, _mode: &Mode, _out: &mut [u32]) -> Result<(), Failure> {
        Err(Failure::Device("no board copy".into()))
    }
    /// `src` is `mode.source_len()` bytes, `out` is `width * height` words.
    fn scanout(&mut self, _mode: &Mode, _src: &[u8], _out: &mut [u32]) -> Result<(), Failure> {
        Err(Failure::Device("the back end draws whole".into()))
    }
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
