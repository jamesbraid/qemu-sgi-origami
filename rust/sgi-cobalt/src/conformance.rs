// SPDX-License-Identifier: BSD-3-Clause
//! The interface's board-neutral clauses, run against the Cobalt engine.

use sgi_engine::conformance::{Subject, WriteLog};

use crate::board::CobaltEngine;
use crate::regs::{CAUSE, ENABLE};
use crate::span::GuestRam;

impl GuestRam for WriteLog {}

struct Cobalt;

impl Subject for Cobalt {
    type Engine = CobaltEngine<WriteLog>;

    fn engine(&self, notify: Option<Box<dyn Fn() + Send + Sync>>) -> Self::Engine {
        CobaltEngine::new(WriteLog::default(), None, 0, notify)
    }

    fn probe(&self) -> u32 {
        CAUSE as u32
    }

    fn store(&self) -> (u32, u64) {
        (ENABLE as u32, 0x6000_0000)
    }

    fn port(&self) -> u32 {
        0
    }

    fn region(&self) {}

    fn missing_width(&self) -> Option<(u32, u32)> {
        Some((8, ENABLE as u32))
    }

    fn holds_stores(&self) -> bool {
        false
    }

    fn credits(&self) -> bool {
        false
    }
}

sgi_engine::conformance_tests!(Cobalt);
