// SPDX-License-Identifier: BSD-3-Clause

//! The clock's 32 registers, one byte in each 32-bit slot, after
//! docs/system/mips/sgi/hardware/dp8573a.rst.

use std::ffi::CStr;

use bql::prelude::*;
use common::prelude::*;
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{log_ln, AttrOps, AttrOpsBuilder};
use system::{bindings::hwaddr, prelude::*};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

use crate::state::Rtc;

::trace::include_trace!("hw_misc");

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
        DP8573A_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"dp8573a", WINDOW);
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

// A byte register is reached by accesses of one to four bytes.
static DP8573A_OPS: AttrOps<Dp8573aState> = AttrOpsBuilder::<Dp8573aState>::new()
    .read(&|s: &Dp8573aState, addr, size| Some(u64::from(s.access(addr, size, false, 0))))
    .write(&|s: &Dp8573aState, addr, data, size| {
        s.access(addr, size, true, data as u32);
        true
    })
    .valid_sizes(1, 4)
    .impl_sizes(1, 4)
    .build();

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
