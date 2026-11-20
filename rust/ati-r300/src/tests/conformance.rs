// SPDX-License-Identifier: BSD-3-Clause
//! The interface's board-neutral clauses, run against the R300 engine.

use sgi_engine::conformance::Subject;
use sgi_engine::Rect;

use crate::acceptance::{Board, Ram};
use crate::backend::Cpu;
use crate::engine::R300Engine;

struct R300;

impl Subject for R300 {
    type Engine = R300Engine<Ram>;

    fn engine(&self, notify: Option<Box<dyn Fn() + Send + Sync>>) -> Self::Engine {
        // The lent memory must live as long as the engine; a test leaks it.
        let board: &'static mut Board = Box::leak(Box::new(Board::new()));
        R300Engine::new(Ram::new(), board.lend(), Box::new(Cpu), notify)
    }

    fn probe(&self) -> u32 {
        crate::regs::CP_RB_RPTR
    }

    fn store(&self) -> (u32, u64) {
        (crate::regs::SCRATCH_UMSK, 0x3f)
    }

    fn port(&self) -> u32 {
        0
    }

    fn region(&self) -> Rect {
        Rect::new(0, 0, 15, 15)
    }

    fn missing_width(&self) -> Option<(u32, u32)> {
        Some((64, crate::regs::SCRATCH_UMSK))
    }

    fn holds_stores(&self) -> bool {
        false
    }

    fn credits(&self) -> bool {
        false
    }
}

sgi_engine::conformance_tests!(R300);
