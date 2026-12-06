// SPDX-License-Identifier: BSD-3-Clause

//! A board for the unit tests: 1 MiB of RAM seen through three bus windows,
//! as an unbanked board decodes it, with failures injected on request.

use crate::mte::{DirectRam, Note, NoteSink, RamPort};

pub const RAM: usize = 1 << 20;
pub const WINDOWS: [u64; 3] = [0, 0x4000_0000, 0x8000_0000];

pub struct Board {
    pub ram: Vec<u8>,
    pub writes: Vec<(u64, Vec<u8>)>,
    pub notes: Vec<(Note, [u64; 3])>,
    pub reads: usize,
    pub resolves: usize,
    /// Calls past this many fail.
    pub fail_read_at: Option<usize>,
    pub fail_write_at: Option<usize>,
    pub fail_resolve_at: Option<usize>,
    /// Offer RAM in place; stores made that way are listed in `marks`.
    pub direct: bool,
    pub marks: Vec<(u64, u64)>,
    /// The bytes of RAM offered in place, if fewer than there are.
    pub direct_limit: Option<u64>,
}

impl Board {
    pub fn new() -> Self {
        Self {
            ram: (0..RAM).map(|i| (i * 7 + i / 251) as u8).collect(),
            writes: Vec::new(),
            notes: Vec::new(),
            reads: 0,
            resolves: 0,
            fail_read_at: None,
            fail_write_at: None,
            fail_resolve_at: None,
            direct: false,
            marks: Vec::new(),
            direct_limit: None,
        }
    }

    fn decode(bus: u64, len: usize) -> Option<usize> {
        WINDOWS.iter().find_map(|w| {
            let at = usize::try_from(bus.checked_sub(*w)?).ok()?;
            (at + len <= RAM).then_some(at)
        })
    }

    pub fn lengths(&self) -> Vec<(u64, usize)> {
        self.writes.iter().map(|(a, d)| (*a, d.len())).collect()
    }
}

impl RamPort for Board {
    fn resolve(&mut self, bus: u64, len: u32) -> Option<u64> {
        self.resolves += 1;
        if self.fail_resolve_at.is_some_and(|n| self.resolves > n) {
            return None;
        }
        Self::decode(bus, len as usize).map(|at| at as u64)
    }

    fn read(&mut self, bus: u64, data: &mut [u8]) -> bool {
        self.reads += 1;
        let Some(at) = Self::decode(bus, data.len()) else {
            return false;
        };
        if self.fail_read_at.is_some_and(|n| self.reads > n) {
            return false;
        }
        data.copy_from_slice(&self.ram[at..at + data.len()]);
        true
    }

    fn write(&mut self, bus: u64, data: &[u8]) -> bool {
        let Some(at) = Self::decode(bus, data.len()) else {
            return false;
        };
        if self.fail_write_at.is_some_and(|n| self.writes.len() >= n) {
            return false;
        }
        self.ram[at..at + data.len()].copy_from_slice(data);
        self.writes.push((bus, data.to_vec()));
        true
    }

    fn ram(&mut self) -> Option<DirectRam> {
        // SAFETY: `ram` is not resized or dropped while a command runs.
        self.direct.then(|| unsafe {
            DirectRam::new(
                self.ram.as_mut_ptr(),
                self.direct_limit.unwrap_or(RAM as u64),
            )
        })
    }

    fn mark(&mut self, ram: u64, len: u64) {
        self.marks.push((ram, len));
    }
}

impl NoteSink for Board {
    fn note(&mut self, note: Note, args: [u64; 3]) {
        self.notes.push((note, args));
    }
}

/// Marked byte ranges as sorted runs, whatever calls made them.
pub fn merged_marks(marks: &[(u64, u64)]) -> Vec<(u64, u64)> {
    let mut sorted = marks.to_vec();
    let mut out: Vec<(u64, u64)> = Vec::new();

    sorted.sort_unstable();
    for (at, len) in sorted {
        match out.last_mut() {
            Some(last) if at <= last.0 + last.1 => last.1 = (at + len - last.0).max(last.1),
            _ => out.push((at, len)),
        }
    }
    out
}
