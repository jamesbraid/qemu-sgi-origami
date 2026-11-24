// SPDX-License-Identifier: BSD-3-Clause

//! MMIO ops whose callbacks can bus-error an access: the safe builder has no
//! `MemTxAttrs` path to return `MEMTX_ERROR`.

use std::{
    ffi::{c_uint, c_void, CStr},
    marker::PhantomData,
};

use common::{callbacks::FnCall, uninit::MaybeUninitField, zeroable::Zeroable};
use qom::prelude::*;
use system::{
    bindings::{self, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};

/// The two `MemTxResult` values devices return; the bindings do not export them.
pub const MEMTX_OK: MemTxResult = 0;
pub const MEMTX_ERROR: MemTxResult = 1;

/// `MEMTX_OK` for success, `MEMTX_ERROR` for a failed access.
pub const fn tx_result(ok: bool) -> MemTxResult {
    if ok {
        MEMTX_OK
    } else {
        MEMTX_ERROR
    }
}

/// An ops table for devices `T`. A read callback returns `None` and a write
/// callback `false` to bus-error the access.
pub struct AttrOps<T>(bindings::MemoryRegionOps, PhantomData<fn(&T)>);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl<T> Sync for AttrOps<T> {}

pub struct AttrOpsBuilder<T>(bindings::MemoryRegionOps, PhantomData<fn(&T)>);

unsafe extern "C" fn read_cb<T, F: for<'a> FnCall<(&'a T, hwaddr, u32), Option<u64>>>(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with a `T` as its opaque.
    let value = F::call((unsafe { &*opaque.cast::<T>() }, addr, size));
    if let Some(v) = value {
        // SAFETY: the memory core passes writable storage.
        unsafe {
            data.write(v);
        }
    }
    tx_result(value.is_some())
}

unsafe extern "C" fn write_cb<T, F: for<'a> FnCall<(&'a T, hwaddr, u64, u32), bool>>(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with a `T` as its opaque.
    tx_result(F::call((unsafe { &*opaque.cast::<T>() }, addr, data, size)))
}

impl<T> AttrOpsBuilder<T> {
    /// The ops are big-endian, as every current user's device is.
    #[must_use]
    pub const fn new() -> Self {
        let mut ops = bindings::MemoryRegionOps::ZERO;
        ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
        Self(ops, PhantomData)
    }

    #[must_use]
    pub const fn read<F: for<'a> FnCall<(&'a T, hwaddr, u32), Option<u64>>>(
        mut self,
        _f: &F,
    ) -> Self {
        self.0.read_with_attrs = Some(read_cb::<T, F>);
        self
    }

    #[must_use]
    pub const fn write<F: for<'a> FnCall<(&'a T, hwaddr, u64, u32), bool>>(
        mut self,
        _f: &F,
    ) -> Self {
        self.0.write_with_attrs = Some(write_cb::<T, F>);
        self
    }

    /// The access sizes the bus accepts.
    #[must_use]
    pub const fn valid_sizes(mut self, min: u32, max: u32) -> Self {
        self.0.valid.min_access_size = min;
        self.0.valid.max_access_size = max;
        self
    }

    /// The access sizes the callbacks take; the memory core splits others.
    #[must_use]
    pub const fn impl_sizes(mut self, min: u32, max: u32) -> Self {
        self.0.impl_.min_access_size = min;
        self.0.impl_.max_access_size = max;
        self
    }

    #[must_use]
    pub const fn build(self) -> AttrOps<T> {
        AttrOps(self.0, PhantomData)
    }
}

impl<T> Default for AttrOpsBuilder<T> {
    fn default() -> Self {
        Self::new()
    }
}

impl<T> AttrOps<T> {
    /// The table, for `memory_region_init_io` calls the device makes itself.
    pub const fn raw(&'static self) -> &'static bindings::MemoryRegionOps {
        &self.0
    }
}

impl<T: IsA<Object>> AttrOps<T> {
    /// Initialise the device's own region `iomem`, with the device as its
    /// owner and opaque.
    pub fn init_io(
        &'static self,
        iomem: &mut MaybeUninitField<'_, T, MemoryRegion>,
        name: &'static CStr,
        size: u64,
    ) {
        let owner = MaybeUninitField::parent_mut(iomem).cast();
        // SAFETY: the device owns the region and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                owner,
                &self.0,
                owner.cast(),
                name.as_ptr(),
                size,
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Dev(u64);

    static OPS: AttrOps<Dev> = AttrOpsBuilder::<Dev>::new()
        .read(&|d: &Dev, addr, size| (addr < 8).then_some(d.0 + u64::from(size)))
        .write(&|_: &Dev, addr, _, _| addr < 8)
        .valid_sizes(1, 4)
        .impl_sizes(2, 4)
        .build();

    fn run_read(addr: hwaddr) -> (MemTxResult, u64) {
        let mut dev = Dev(0x10);
        let mut data = 0xffff_u64;
        let read = OPS.0.read_with_attrs.unwrap();
        // SAFETY: the opaque is a `Dev` and `data` is writable.
        let result = unsafe {
            read(
                (&mut dev as *mut Dev).cast(),
                addr,
                &mut data,
                4,
                MemTxAttrs::ZERO,
            )
        };
        (result, data)
    }

    #[test]
    fn read_stores_value_or_leaves_data_on_error() {
        assert_eq!(run_read(0), (MEMTX_OK, 0x14));
        assert_eq!(run_read(8), (MEMTX_ERROR, 0xffff));
    }

    #[test]
    fn write_maps_bool_to_result() {
        let mut dev = Dev(0);
        let write = OPS.0.write_with_attrs.unwrap();
        let mut at = |addr| {
            // SAFETY: the opaque is a `Dev`.
            unsafe { write((&mut dev as *mut Dev).cast(), addr, 1, 4, MemTxAttrs::ZERO) }
        };
        assert_eq!(at(7), MEMTX_OK);
        assert_eq!(at(8), MEMTX_ERROR);
    }

    #[test]
    fn sizes_and_endianness_are_kept() {
        let raw = OPS.0;
        assert_eq!(
            (raw.valid.min_access_size, raw.valid.max_access_size),
            (1, 4)
        );
        assert_eq!(
            (raw.impl_.min_access_size, raw.impl_.max_access_size),
            (2, 4)
        );
        assert_eq!(raw.endianness, device_endian::DEVICE_BIG_ENDIAN);
    }
}
