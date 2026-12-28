// SPDX-License-Identifier: BSD-3-Clause
//! Test rig: a small host memory and a command processor programmed the way
//! the IRIX driver programs it (ring, write-back, scratch, bus-master mode).

mod aperture;
mod conformance;
mod cost;
mod draw;
mod engine;
mod faults;
mod formats;
mod formats_ib;
mod gate;
mod gtt;
mod linux;
mod linux_ib;
mod mesa;
mod mesa_ib;
mod monitor;
mod order;
mod points;
mod points_ib;
mod r420;
mod registers;
#[cfg(all(feature = "wgpu", feature = "acceptance"))]
mod reset;
mod stream;
mod surfaces;
mod texformats;
mod tile_ib;
mod tiled;
mod tiling;
mod tiling_vectors;
mod vblank;

use std::sync::{Arc, Mutex};

use crate::cp::{Cp, Op};
use crate::mem::{HostMem, MemFault, Swap};
use crate::regs::*;
use sgi_engine::{Event, Write};

pub const RING: u32 = 0x1000;
pub const RING_DWORDS: u32 = 64;
pub const RPTR_WB: u32 = 0x800;
pub const SCRATCH_WB: u32 = 0x900;

type Hook = Box<dyn Fn(u64) + Send + Sync>;

/// 64 KB of host memory at bus address 0. Anything else is a fault.
#[derive(Clone)]
pub struct Mem {
    bytes: Arc<Mutex<Vec<u8>>>,
    on_write: Arc<Mutex<Option<Hook>>>,
}

fn swapped(data: &[u8], swap: Swap) -> Vec<u8> {
    let unit = match swap {
        Swap::None => return data.to_vec(),
        Swap::U16 => 2,
        Swap::U32 => 4,
        Swap::U64 => 8,
    };
    data.chunks(unit)
        .flat_map(|c| c.iter().rev().copied())
        .collect()
}

impl Mem {
    pub fn new() -> Mem {
        Mem {
            bytes: Arc::new(Mutex::new(vec![0; 0x10000])),
            on_write: Arc::new(Mutex::new(None)),
        }
    }

    pub fn put(&self, addr: u32, words: &[u32]) {
        let mut b = self.bytes.lock().unwrap();
        for (i, w) in words.iter().enumerate() {
            b[addr as usize + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
        }
    }

    pub fn get(&self, addr: u32) -> u32 {
        u32::from_le_bytes(
            self.bytes.lock().unwrap()[addr as usize..][..4]
                .try_into()
                .unwrap(),
        )
    }

    /// Call `f` with the address of every write the engine makes, before it lands.
    pub fn on_write(&self, f: impl Fn(u64) + Send + Sync + 'static) {
        *self.on_write.lock().unwrap() = Some(Box::new(f));
    }
}

impl HostMem for Mem {
    fn ram_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        let b = self.bytes.lock().unwrap();
        let src = b
            .get(addr as usize..addr as usize + out.len())
            .ok_or(MemFault)?;
        out.copy_from_slice(&swapped(src, swap));
        Ok(())
    }

    fn ram_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        if let Some(f) = &*self.on_write.lock().unwrap() {
            f(addr);
        }
        let mut b = self.bytes.lock().unwrap();
        b.get_mut(addr as usize..addr as usize + data.len())
            .ok_or(MemFault)?
            .copy_from_slice(&swapped(data, swap));
        Ok(())
    }
}

pub struct Rig {
    pub cp: Cp<Mem>,
    pub mem: Mem,
    wptr: u32,
}

pub fn t0(reg: u32, n: u32) -> u32 {
    (n - 1) << 16 | reg >> 2
}

pub fn t0_one(reg: u32, n: u32) -> u32 {
    t0(reg, n) | 1 << 15
}

pub fn t3(opcode: u8, n: u32) -> u32 {
    3 << 30 | (n - 1) << 16 | (opcode as u32) << 8
}

pub const T2: u32 = 0x8000_0000;

impl Rig {
    pub fn new() -> Rig {
        let mem = Mem::new();
        let mut r = Rig {
            cp: Cp::new(mem.clone()),
            mem,
            wptr: 0,
        };
        // Ring of 64 dwords (bufsz 5), block size 0x3f as the driver sets it.
        r.wr(CP_RB_BASE, RING);
        r.wr(CP_RB_CNTL, 5 | 0x3f << 8);
        r.wr(CP_RB_RPTR_ADDR, RPTR_WB);
        r.wr(SCRATCH_ADDR, SCRATCH_WB);
        r.wr(SCRATCH_UMSK, 0x3f);
        r.wr(CP_CSQ_CNTL, 8 << 28);
        r
    }

    /// A rig whose card shows a monitor (`monitor::ON_VGA`, `ON_DVI`).
    pub fn with_monitor(flags: u64) -> Rig {
        let mut r = Rig::new();
        r.cp.attach_monitor(flags);
        r
    }

    pub fn wr(&mut self, off: u32, val: u32) {
        assert_eq!(self.cp.write(off, 32, val as u64), Write::Done);
    }

    pub fn rd(&mut self, off: u32) -> u32 {
        match self.cp.read(off, 32) {
            sgi_engine::Read::Value(v) => v as u32,
            other => panic!("read {off:#x}: {other:?}"),
        }
    }

    /// Put `words` in the ring after the last ones and move the write pointer.
    pub fn push(&mut self, words: &[u32]) {
        for &w in words {
            self.mem.put(RING + 4 * self.wptr, &[w]);
            self.wptr = (self.wptr + 1) % RING_DWORDS;
        }
        self.wr(CP_RB_WPTR, self.wptr);
    }

    /// Run the pump until it has nothing more to do.
    pub fn pump(&mut self) {
        self.cp.advance(0);
    }

    pub fn ops(&mut self) -> Vec<Op> {
        let mut v = Vec::new();
        self.cp.drain_ops(&mut v, usize::MAX);
        v
    }

    pub fn events(&mut self) -> Vec<Event> {
        let mut v = Vec::new();
        self.cp.drain_events(&mut v, usize::MAX);
        v
    }

    pub fn notes(&mut self) -> Vec<String> {
        self.events()
            .into_iter()
            .filter_map(|e| {
                if let Event::Note(t) = e {
                    Some(t)
                } else {
                    None
                }
            })
            .collect()
    }
}
