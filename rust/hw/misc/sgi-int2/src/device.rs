// SPDX-License-Identifier: BSD-3-Clause

use std::{
    ffi::{c_uint, c_void, CStr, CString},
    pin::Pin,
    ptr::NonNull,
};

use bql::prelude::*;
use common::{prelude::*, zeroable::Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{self, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

use crate::state::{Int2, Reject, WORDS};

::trace::include_trace!("hw_misc");

/// The two `MemTxResult` values used here; the bindings do not export them.
const MEMTX_OK: MemTxResult = 0;
const MEMTX_ERROR: MemTxResult = 1;

/// Registers and the 8254, 16 slots of four bytes.
const WINDOW: u64 = 0x40;
/// Source lines: local 0, local 1 and VME status, eight bits each.
const LINES: u32 = 24;

/// Fires when a counter 0 or 1 output next rises.
pub struct EdgeTimer {
    timer: Timer,
    state: NonNull<Int2State>,
}

// SAFETY: `state` is only dereferenced to a shared reference.
unsafe impl Sync for EdgeTimer {}

fn edge_timer_cb(t: &EdgeTimer) {
    // SAFETY: the device outlives its timer.
    unsafe { t.state.as_ref() }.refresh();
}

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
    edge: EdgeTimer,
    saved: [BqlCell<u64>; WORDS],
}

/// The memory API's raw ops: the builder cannot return `MEMTX_ERROR`.
struct RawOps(bindings::MemoryRegionOps);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl Sync for RawOps {}

static INT2_OPS: RawOps = RawOps({
    let mut ops = bindings::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(int2_read);
    ops.write_with_attrs = Some(int2_write);
    ops.endianness = bindings::device_endian::DEVICE_BIG_ENDIAN;
    // Every register is a byte; a wider access bus-errors.
    ops.valid.min_access_size = 1;
    ops.valid.max_access_size = 1;
    ops.impl_.min_access_size = 1;
    ops.impl_.max_access_size = 1;
    ops
});

unsafe extern "C" fn int2_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Int2State>() };
    match s.read(addr) {
        Some(v) => {
            // SAFETY: the memory API passes writable storage.
            unsafe {
                data.write(u64::from(v));
            }
            MEMTX_OK
        }
        None => MEMTX_ERROR,
    }
}

unsafe extern "C" fn int2_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Int2State>() };
    s.write(addr, data as u8);
    MEMTX_OK
}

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
        // log_mask_ln! drops all but its first fragment: rust_fwrite returns 0 on success.
        // SAFETY: qemu_log takes a printf format; the argument is a C string.
        unsafe {
            if util::bindings::qemu_loglevel & (kind as c_uint) != 0 {
                let msg = format!("sgi-int2: {what} at {offset:#x} refused: {why:?}");
                util::bindings::qemu_log(c"%s\n".as_ptr(), CString::new(msg).unwrap().as_ptr());
            }
        }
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
            Some(ns) => self.edge.timer.modify_ns(ns),
            None => self.edge.timer.delete(),
        }
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        let mut iomem = uninit_field_mut!(*this, iomem);
        // SAFETY: the device is the region's owner and opaque, and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                &INT2_OPS.0,
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                c"sgi-int2".as_ptr(),
                WINDOW,
            );
        }
        uninit_field_mut!(*this, state).write(Default::default());
        uninit_field_mut!(*this, out).write(Default::default());
        uninit_field_mut!(*this, driven).write(Default::default());
        uninit_field_mut!(*this, saved).write(Default::default());

        let state = this.as_ptr();
        let mut edge = uninit_field_mut!(*this, edge);
        let edge = edge.write(EdgeTimer {
            // SAFETY: initialized just below, before it can be armed.
            timer: unsafe { Timer::new() },
            state: NonNull::new(state.cast_mut()).unwrap(),
        });
        // SAFETY: the device is pinned in QOM memory.
        let edge = unsafe { Pin::new_unchecked(edge) };
        Timer::init_full(
            edge,
            None,
            CLOCK_VIRTUAL,
            Timer::NS,
            0,
            edge_timer_cb,
            |t| &mut t.timer,
        );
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
