// SPDX-License-Identifier: BSD-3-Clause

//! The clock's 32 registers, one byte in each 32-bit slot, after
//! docs/system/mips/sgi/hardware/dp8573a.rst.

use std::ffi::{c_uint, c_void, CStr};

use bql::prelude::*;
use common::{prelude::*, zeroable::Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{self, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

use crate::state::Rtc;

::trace::include_trace!("hw_misc");

/// `log_mask_ln!` drops all but its first fragment, because `rust_fwrite`
/// returns 0 on success and `write_all` takes that for a failed write.
macro_rules! log_ln {
    ($mask:expr, $($arg:tt)*) => {{
        let _: Log = $mask;
        // SAFETY: qemu_loglevel is a plain flag word.
        if unsafe { util::bindings::qemu_loglevel & ($mask as std::os::raw::c_uint) } != 0 {
            if let Some(mut log) = util::log::LogGuard::new() {
                let line = format!("{}\n", format_args!($($arg)*));
                let _ = std::io::Write::write(&mut log, line.as_bytes());
            }
        }
    }};
}

const MEMTX_OK: MemTxResult = 0;
const WINDOW: u64 = 0x80;

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Dp8573aState {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    rtc: Migratable<BqlRefCell<Rtc>>,
    /// Bit `2n + write` is set once that access to slot `n` has been logged.
    logged: BqlCell<u64>,
    /// Unix seconds the calendar reads when the chip powers up.
    #[property(rename = "base-time", default = 0)]
    base_time: u64,
    /// Power up as a chip whose battery died: stopped, oscillator-fail set.
    #[property(rename = "battery-flat", default = false)]
    battery_flat: bool,
}

impl Dp8573aState {
    fn now() -> u64 {
        CLOCK_VIRTUAL.get_ns()
    }

    /// A narrow access reaches a register only if it ends at the slot's byte lane.
    fn access(&self, off: hwaddr, size: u32, write: bool, value: u32) -> u32 {
        let slot = (off >> 2 & 0x1f) as usize;
        if (off & 3) + u64::from(size) != 4 {
            self.log_once(
                slot,
                write,
                Log::GuestError,
                "an access that misses the byte lane",
            );
            return 0;
        }
        let (mut rtc, now) = (self.rtc.borrow_mut(), Self::now());
        let reply = if write {
            rtc.write(slot, value as u8, now).then_some(0)
        } else {
            rtc.read(slot, now).map(u32::from)
        };
        drop(rtc);
        trace::trace_dp8573a_access(write, slot as u32, reply.unwrap_or(value));
        reply.unwrap_or_else(|| {
            self.log_once(slot, write, Log::Unimp, "a register the chip does not have");
            0
        })
    }

    fn log_once(&self, slot: usize, write: bool, kind: Log, why: &str) {
        let bit = 1u64 << (2 * slot + usize::from(write));
        if self.logged.get() & bit == 0 {
            self.logged.set(self.logged.get() | bit);
            let what = if write { "write" } else { "read" };
            log_ln!(kind, "dp8573a: {what} of slot {slot}: {why}");
        }
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        let mut iomem = uninit_field_mut!(*this, iomem);
        // SAFETY: the device is the region's owner and opaque, and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                &DP8573A_OPS.0,
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                c"dp8573a".as_ptr(),
                WINDOW,
            );
        }
        uninit_field_mut!(*this, rtc).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
    }

    /// Powering up is not a reset: the chip has no reset input and a battery keeps it.
    fn realize(&self) -> util::Result<()> {
        self.rtc
            .borrow_mut()
            .power_up(self.base_time, self.battery_flat, Self::now());
        Ok(())
    }

    /// Save the counters as they stand, not as they were last read.
    fn pre_save(&self) -> Result<(), migration::Infallible> {
        self.rtc.borrow_mut().sync(Self::now());
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = false;
        klass.parent_class.desc = c"National DP8573A real-time clock".as_ptr();
    }
}

/// The memory API's raw ops: the builder cannot say that a byte register is
/// reached by accesses of one to four bytes.
struct RawOps(bindings::MemoryRegionOps);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl Sync for RawOps {}

static DP8573A_OPS: RawOps = RawOps({
    let mut ops = bindings::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(dp8573a_read);
    ops.write_with_attrs = Some(dp8573a_write);
    ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
    ops.valid.min_access_size = 1;
    ops.valid.max_access_size = 4;
    ops.impl_.min_access_size = 1;
    ops.impl_.max_access_size = 4;
    ops
});

unsafe extern "C" fn dp8573a_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Dp8573aState>() };
    // SAFETY: the memory core passes writable storage.
    unsafe {
        data.write(u64::from(s.access(addr, size, false, 0)));
    }
    MEMTX_OK
}

unsafe extern "C" fn dp8573a_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Dp8573aState>() };
    s.access(addr, size, true, data as u32);
    MEMTX_OK
}

qom_isa!(Dp8573aState: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Dp8573aState {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_DP8573A;
}

impl ObjectImpl for Dp8573aState {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_DP8573A: VMStateDescription<Dp8573aState> =
    VMStateDescriptionBuilder::<Dp8573aState>::new()
        .name(c"dp8573a")
        .version_id(1)
        .minimum_version_id(1)
        .pre_save(&Dp8573aState::pre_save)
        .fields(vmstate_fields! {
            vmstate_of!(Dp8573aState, rtc),
        })
        .build();

impl DeviceImpl for Dp8573aState {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_DP8573A);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Dp8573aState {}

impl SysBusDeviceImpl for Dp8573aState {}
