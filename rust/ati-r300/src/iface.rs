// SPDX-License-Identifier: BSD-3-Clause
//! The engine-interface types this part uses, ported from
//! crates/sgi-engine/src/engine.rs in jamesbraid/iris, commit 0661bb9dd,
//! trimmed to what is used here. Adopting that crate deletes this file.

/// Outcome of a register write.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Write {
    Done,
    Busy,
    Fault,
}

/// Outcome of a register read.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Read {
    Value(u64),
    Busy,
    Fault,
}

/// What a stalled engine waits for; only the shell can give it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StallOn {
    Frame,
    Time(u64),
}

/// Whether the engine has work and, if it cannot go on, why.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Idle {
    Yes,
    Working,
    Stalled(StallOn),
    Faulted,
}

/// What `advance` tells the shell's pump.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pump {
    pub idle: Idle,
    pub events: bool,
    pub next_deadline: Option<u64>,
    pub irq_levels: u64,
}

/// What the engine signals. `Irq` coalesces; `Note` and `BusFault` repeat
/// once only.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Event {
    /// The interrupt levels may have changed: read `irq_levels()`.
    Irq,
    /// Something unmodelled or refused, once per distinct cause.
    Note(String),
    /// A pulled read or a write-back reached no RAM.
    BusFault {
        addr: u64,
        write: bool,
    },
    DeviceFault(String),
}
