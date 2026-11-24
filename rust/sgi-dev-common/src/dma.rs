// SPDX-License-Identifier: BSD-3-Clause

//! Guest memory as a DMA master sees it, through the global system address
//! space.

use std::{ffi::c_void, ptr::addr_of};

use system::{
    bindings::{address_space_memory, address_space_read_full, address_space_write, hwaddr},
    MEMTXATTRS_UNSPECIFIED,
};

use crate::MEMTX_OK;

/// Bytes of a three-word descriptor.
pub const DESCRIPTOR: usize = 12;

/// Fill `buf` from guest memory at `addr`; true when the access completed.
pub fn read(addr: hwaddr, buf: &mut [u8]) -> bool {
    // SAFETY: `buf` is valid for its length for the call.
    let res = unsafe {
        address_space_read_full(
            addr_of!(address_space_memory),
            addr,
            MEMTXATTRS_UNSPECIFIED,
            buf.as_mut_ptr().cast::<c_void>(),
            buf.len() as hwaddr,
        )
    };
    res == MEMTX_OK
}

/// Store `buf` to guest memory at `addr`; true when the access completed.
pub fn write(addr: hwaddr, buf: &[u8]) -> bool {
    // SAFETY: `buf` is valid for its length for the call.
    let res = unsafe {
        address_space_write(
            addr_of!(address_space_memory),
            addr,
            MEMTXATTRS_UNSPECIFIED,
            buf.as_ptr().cast::<c_void>(),
            buf.len() as hwaddr,
        )
    };
    res == MEMTX_OK
}

/// The 32-bit word in the first four bytes of `bytes`.
pub fn word(bytes: &[u8], little: bool) -> u32 {
    let b = [bytes[0], bytes[1], bytes[2], bytes[3]];
    if little {
        u32::from_le_bytes(b)
    } else {
        u32::from_be_bytes(b)
    }
}

/// The three words of the descriptor at `addr`, or `None` if it is unreadable.
pub fn descriptor(addr: hwaddr, little: bool) -> Option<[u32; 3]> {
    let mut raw = [0u8; DESCRIPTOR];
    read(addr, &mut raw).then(|| [0, 4, 8].map(|i| word(&raw[i..], little)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn word_follows_the_descriptor_byte_order() {
        let bytes = [0x12, 0x34, 0x56, 0x78, 0xff];
        assert_eq!(word(&bytes, false), 0x1234_5678);
        assert_eq!(word(&bytes, true), 0x7856_3412);
    }
}
