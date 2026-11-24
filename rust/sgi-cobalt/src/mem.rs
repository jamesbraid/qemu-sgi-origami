// SPDX-License-Identifier: BSD-3-Clause
//! What the engine needs from the machine: guest physical memory and a log.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LogKind {
    /// Guest behaviour the model does not implement.
    Unimp,
    /// The guest did something the hardware would not accept.
    GuestError,
}

pub trait Memory {
    /// Read `buf.len()` bytes at physical address `addr`; false on a fault.
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool;
    /// Write `data` at physical address `addr`; false on a fault.
    fn write(&mut self, addr: u64, data: &[u8]) -> bool;
    fn log(&mut self, kind: LogKind, msg: &str);
    /// Whether the machine wants a trace: one line for each guest write to
    /// the window, each node walked and each stop.
    fn tracing(&self) -> bool {
        false
    }
    fn trace(&mut self, _line: &str) {}
}
