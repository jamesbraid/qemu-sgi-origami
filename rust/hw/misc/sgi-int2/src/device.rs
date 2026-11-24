// SPDX-License-Identifier: BSD-3-Clause

use std::ffi::CStr;

use bql::prelude::*;
use common::prelude::*;
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{log_ln, AttrOps, AttrOpsBuilder, DeviceTimer};
use system::{bindings::hwaddr, prelude::*};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

use crate::state::{Int2, Reject, WORDS};

::trace::include_trace!("hw_misc");

/// Registers and the 8254, 16 slots of four bytes.
const WINDOW: u64 = 0x40;
/// Source lines: local 0, local 1 and VME status, eight bits each.
const LINES: u32 = 24;

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Int2State {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    state: BqlRefCell<Int2>,
    /// IP2, IP3, IP4 and IP5, as sysbus interrupts 0 to 3.
    out: [InterruptSource; 4],
    /// Bit `n` is the level last driven on `out[n]`.
    driven: BqlCell<u8>,
    /// Fires when a counter 0 or 1 output next rises.
    edge: DeviceTimer<Int2State>,
    saved: [BqlCell<u64>; WORDS],
}

// Every register is a byte; a wider access bus-errors.
static INT2_OPS: AttrOps<Int2State> = AttrOpsBuilder::<Int2State>::new()
    .read(&|s: &Int2State, addr, _| s.read(addr).map(u64::from))
    .write(&|s: &Int2State, addr, data, _| {
        s.write(addr, data as u8);
        true
    })
    .valid_sizes(1, 1)
    .impl_sizes(1, 1)
    .build();

impl Int2State {
    fn now() -> u64 {
        CLOCK_VIRTUAL.get_ns()
    }

    fn read(&self, offset: hwaddr) -> Option<u8> {
        let result = self.state.borrow_mut().read(offset, Self::now());
        self.refresh();
        match result {
            Ok(v) => {
                trace::trace_sgi_int2_access(false, offset, v);
                Some(v)
            }
            Err(why) => {
                Self::log_rejected("read", offset, why);
                None
            }
        }
    }

    fn write(&self, offset: hwaddr, value: u8) {
        trace::trace_sgi_int2_access(true, offset, value);
        let why = self.state.borrow_mut().write(offset, value, Self::now());
        self.refresh();
        if let Some(why) = why {
            Self::log_rejected("write", offset, why);
        }
    }

    fn log_rejected(what: &str, offset: hwaddr, why: Reject) {
        let kind = match why {
            Reject::ReadOnly | Reject::WriteOnly | Reject::ReservedBits => Log::GuestError,
            _ => Log::Unimp,
        };
        log_ln!(kind, "sgi-int2: {what} at {offset:#x} refused: {why:?}");
    }

    fn line_in(&self, line: u32, level: u32) {
        self.state
            .borrow_mut()
            .set_line((line / 8) as usize, line % 8, level != 0);
        self.refresh();
    }

    /// Latch timer edges, drive the CPU lines and arm the next edge.
    fn refresh(&self) {
        let now = Self::now();
        let (rose, outputs, next) = {
            let mut s = self.state.borrow_mut();
            let rose = s.timer.sync(now);
            (rose, s.outputs(), s.timer.next_rise_ns(now))
        };
        for (i, _) in rose.iter().enumerate().filter(|(_, r)| **r) {
            trace::trace_sgi_int2_timer_edge(i as u32);
        }
        let mut driven = self.driven.get();
        for (i, level) in outputs.into_iter().enumerate() {
            if (driven >> i & 1 != 0) != level {
                trace::trace_sgi_int2_output(i as u32, level);
                self.out[i].set(level);
                driven = driven & !(1 << i) | u8::from(level) << i;
            }
        }
        self.driven.set(driven);
        match next {
            Some(ns) => self.edge.modify_ns(ns),
            None => self.edge.delete(),
        }
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        INT2_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"sgi-int2", WINDOW);
        uninit_field_mut!(*this, state).write(Default::default());
        uninit_field_mut!(*this, out).write(Default::default());
        uninit_field_mut!(*this, driven).write(Default::default());
        uninit_field_mut!(*this, saved).write(Default::default());
        // SAFETY: the device is pinned in QOM memory.
        unsafe {
            DeviceTimer::init(uninit_field_mut!(*this, edge), Self::refresh);
        }
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
        for irq in &self.out {
            self.init_irq(irq);
        }
        self.init_gpio_in(LINES, Self::line_in);
    }

    fn reset_hold(&self, _type: ResetType) {
        self.state.borrow_mut().reset();
        self.refresh();
    }

    fn pre_save(&self) -> Result<(), migration::Infallible> {
        for (cell, w) in self.saved.iter().zip(self.state.borrow().to_words()) {
            cell.set(w);
        }
        Ok(())
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        let mut words = [0u64; WORDS];
        for (w, cell) in words.iter_mut().zip(&self.saved) {
            *w = cell.get();
        }
        let loaded = Int2::from_words(&words).ok_or(migration::InvalidError)?;
        *self.state.borrow_mut() = loaded;
        self.refresh();
        Ok(())
    }
}

impl Int2State {
    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap this DeviceClass field yet.
        klass.parent_class.user_creatable = false;
    }
}

qom_isa!(Int2State: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Int2State {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_INT2;
}

impl ObjectImpl for Int2State {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_INT2: VMStateDescription<Int2State> = VMStateDescriptionBuilder::<Int2State>::new()
    .name(c"sgi-int2")
    .version_id(1)
    .minimum_version_id(1)
    .pre_save(&Int2State::pre_save)
    .post_load(&Int2State::post_load)
    .fields(vmstate_fields! {
        vmstate_of!(Int2State, saved),
    })
    .build();

impl DeviceImpl for Int2State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_INT2);
}

impl ResettablePhasesImpl for Int2State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Int2State {}
