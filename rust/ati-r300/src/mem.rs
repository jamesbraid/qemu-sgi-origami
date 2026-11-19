// SPDX-License-Identifier: BSD-3-Clause
//! Host memory as the shell lends it to the engine: `HostMem` comes from
//! `sgi-engine`; the chip's own byte-swap controls are here.

pub use sgi_engine::{HostMem, MemFault, Swap};

/// `CP_RB_CNTL.BUF_SWAP` and the swap field of `CP_RB_RPTR_ADDR`: the chip's
/// own endian control, applied to the dword it loads or stores.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BufSwap {
    None,
    Bytes16,
    Bytes32,
    HalfDword,
}

impl BufSwap {
    pub fn from_bits(v: u32) -> BufSwap {
        [
            BufSwap::None,
            BufSwap::Bytes16,
            BufSwap::Bytes32,
            BufSwap::HalfDword,
        ][(v & 3) as usize]
    }

    fn mem(self) -> Swap {
        match self {
            BufSwap::Bytes16 => Swap::U16,
            BufSwap::Bytes32 => Swap::U32,
            _ => Swap::None,
        }
    }

    // 0xAABBCCDD becomes 0xCCDDAABB: a 16-bit rotate, which `Swap` cannot say.
    fn fix(self, w: u32) -> u32 {
        if self == BufSwap::HalfDword {
            w.rotate_left(16)
        } else {
            w
        }
    }
}

/// Read `out.len()` dwords at `addr`. The chip is little-endian on the bus; a
/// bridge's byte swap is the shell's, below this trait. `Err` carries the
/// address of the first dword that faulted.
pub fn read_dwords<M: HostMem>(
    m: &M,
    addr: u64,
    out: &mut [u32],
    swap: BufSwap,
) -> Result<(), u64> {
    let mut bytes = [0u8; 1024];
    let mut done = 0;
    while done < out.len() {
        let n = (out.len() - done).min(256);
        let at = addr + 4 * done as u64;
        if m.bus_read(at, &mut bytes[..4 * n], swap.mem()).is_err() {
            // Retry one dword at a time to name the address that faulted.
            for i in 0..n {
                let a = at + 4 * i as u64;
                m.bus_read(a, &mut bytes[..4], swap.mem()).map_err(|_| a)?;
            }
            return Err(at);
        }
        for i in 0..n {
            let w = u32::from_le_bytes(bytes[4 * i..4 * i + 4].try_into().unwrap());
            out[done + i] = swap.fix(w);
        }
        done += n;
    }
    Ok(())
}

pub fn write_dword<M: HostMem>(m: &M, addr: u64, val: u32, swap: BufSwap) -> Result<(), MemFault> {
    m.bus_write(addr, &swap.fix(val).to_le_bytes(), swap.mem())
}
