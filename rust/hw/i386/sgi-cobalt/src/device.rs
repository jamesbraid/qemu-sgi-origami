// SPDX-License-Identifier: BSD-3-Clause

use std::{
    ffi::CStr,
    mem::offset_of,
    pin::Pin,
    ptr::{addr_of, null_mut, NonNull},
};

use bql::prelude::*;
use common::{prelude::*, Opaque, Zeroable};
use hwcore::{bindings::Property, prelude::*, DevicePropertiesImpl, QDevProp};
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{
        address_space_destroy, address_space_init, address_space_stl_le, AddressSpace,
        MemoryRegion as CMemoryRegion,
    },
    prelude::*,
    MEMTXATTRS_UNSPECIFIED,
};
use util::prelude::*;

const LINES: usize = 30;
const APIC_BASE: u64 = 0xfee0_0000;
const BLOCK_SIZE: u64 = 0x1000;

// Local APIC message layout (include/hw/i386/apic-msidef.h).
const MSI_ADDR_DEST_MODE_SHIFT: u32 = 2;
const MSI_ADDR_DEST_ID_SHIFT: u32 = 12;
const MSI_DATA_TRIGGER_SHIFT: u32 = 15;

/// Entry n is the words at 0x10 * n and 0x10 * n + 4.
const IC_ID: u64 = 0xffc;
const IC_VECTOR: u32 = 0xff;
const IC_MODE: u32 = 0x700;
const IC_LOGICAL: u32 = 1 << 11;
const IC_LEVEL: u32 = 1 << 15;
const IC_MASK: u32 = 1 << 16;
const IC_KEPT: u32 = IC_VECTOR | IC_MODE | IC_LOGICAL | IC_LEVEL | IC_MASK;
const IC_DEST_SHIFT: u32 = 24;
const ID_ENABLE: u32 = 1 << 8;
const ID_FIELD: u32 = 0x0f00_0000;

const PB_REVISION: u64 = 0x08;
const PB_CONTROL: u64 = 0x10;
const PB_RESET: u64 = 0x18;
const PB_STATUS: u64 = 0x20;
const PB_RELOAD: u64 = 0x30;
const PB_COUNT: u64 = 0x38;
const PB_CACHEOP: u64 = 0x40;
const PB_CACHEOP_ADDR: u64 = 0x48;
const PB_CACHEOP_BUSY: u64 = 0x50;
const CACHEOP_START: u32 = 1 << 16;
const REVISION: u32 = 0xa4;
const CTL_RUN: u32 = 1 << 2;
const CTL_TIMER_MASK: u32 = 1 << 3;
const STATUS_TIMER: u32 = 1 << 1;
const TIMER_LINE: usize = 28;
/// The timer counts at 100 MHz.
const TICK_NS: i64 = 10;

const MC_ECC: u64 = 0x00;
const MC_PERIOD: u64 = 0x08;
const MC_COUNTER: u64 = 0x10;
const MC_ERROR: u64 = 0x18;
const MC_ADDRESS: u64 = 0x28;
const MC_SYNDROME: u64 = 0x30;
/// Fixed on every revision, bit 16 reads 1.
const MC_SPEED: u64 = 0x48;
const MC_SPEED_VALUE: u64 = 1 << 16;
/// Revisions other than 0xa0 and 0xa8.
const MC_BANK: u64 = 0x50;
const MC_BANKS: usize = 16;
const MC_BANK_SPAN: u64 = 128 << 20;
const MC_PERIOD_TICKS: i64 = 0x0010_0000;
const MC_BANK_POPULATED: u32 = 3;

fn unimp(what: &str, addr: u64, size: u32, write: bool) {
    log_mask_ln!(
        Log::Unimp,
        "sgi-cobalt: {what} {} of {size} bytes at {addr:#x} is not modelled",
        if write { "write" } else { "read" }
    );
}

fn read_only(what: &str, addr: u64) {
    log_mask_ln!(
        Log::GuestError,
        "sgi-cobalt: write to the read-only {what} register {addr:#x}"
    );
}

/// The `apic-memory` link; QOM fills it in before realize.
#[repr(transparent)]
struct ApicLink(*mut CMemoryRegion);

// SAFETY: only read, under the BQL, after the link has been set.
unsafe impl Sync for ApicLink {}

/// An address space over the link, so that interrupt messages leave the
/// chip as bus writes; zeroed (and so empty) until realize.
#[repr(transparent)]
struct ApicSpace(Opaque<AddressSpace>);

// SAFETY: only used under the BQL.
unsafe impl Sync for ApicSpace {}

impl ApicSpace {
    fn init(&self, root: NonNull<CMemoryRegion>) {
        // SAFETY: `root` is kept alive by the link property; the name is copied.
        unsafe {
            address_space_init(
                self.0.as_mut_ptr(),
                root.as_ptr(),
                c"sgi-cobalt.apic".as_ptr(),
            );
        }
    }

    fn write_le32(&self, addr: u64, data: u32) {
        // SAFETY: only called once `init` has run.
        unsafe {
            address_space_stl_le(
                self.0.as_mut_ptr(),
                addr,
                data,
                MEMTXATTRS_UNSPECIFIED,
                null_mut(),
            );
        }
    }
}

impl Drop for ApicSpace {
    fn drop(&mut self) {
        // SAFETY: a nonzero root means `init` ran.
        unsafe {
            if !(*self.0.as_ptr()).root.is_null() {
                address_space_destroy(self.0.as_mut_ptr());
            }
        }
    }
}

/// The timer, with the chip it belongs to for its expiry callback.
struct CobaltTimer {
    timer: Timer,
    state: NonNull<CobaltState>,
}

// SAFETY: `state` is only dereferenced to a shared reference.
unsafe impl Sync for CobaltTimer {}

fn timer_handler(t: &CobaltTimer) {
    // SAFETY: the chip outlives its timer.
    unsafe { t.state.as_ref() }.timer_expire();
}

#[repr(C)]
#[derive(qom::Object)]
pub struct CobaltState {
    parent_obj: ParentField<SysBusDevice>,
    ic_mr: MemoryRegion,
    cpu_mr: MemoryRegion,
    mc_mr: MemoryRegion,
    apic_mr: ApicLink,
    apic_as: ApicSpace,

    lo: [BqlCell<u32>; LINES],
    hi: [BqlCell<u32>; LINES],
    id: BqlCell<u32>,
    /// The wires, by entry.
    level: BqlCell<u32>,
    /// Entries already delivered while still on.
    active: BqlCell<u32>,

    timer: CobaltTimer,
    control: BqlCell<u32>,
    reset_reg: BqlCell<u32>,
    cacheop: BqlCell<u32>,
    cacheop_addr: BqlCell<u32>,
    reload: BqlCell<u32>,
    /// The count while the timer is stopped.
    held: BqlCell<u32>,
    /// The reload value of the count in progress.
    period: BqlCell<u32>,
    /// When that count started.
    load_ns: BqlCell<i64>,
    /// The status bit, until software writes 0.
    pending: BqlCell<bool>,
    /// The interrupt, until the controller delivers it.
    timer_line: BqlCell<bool>,

    ram_size: u64,
    mc_ecc: BqlCell<u32>,
    mc_error: BqlCell<u32>,
    bank: [BqlCell<u32>; MC_BANKS],
    /// The counter's last reload.
    mc_epoch_ns: BqlCell<i64>,
}

fn now_ns() -> i64 {
    CLOCK_VIRTUAL.get_ns() as i64
}

impl CobaltState {
    /// The timer drives entry 28 while its interrupt is pending and unmasked.
    fn lines(&self) -> u32 {
        let timer = self.timer_line.get() && self.control.get() & CTL_TIMER_MASK == 0;

        self.level.get() | if timer { 1 << TIMER_LINE } else { 0 }
    }

    /// One fixed, level-triggered message to the local APIC the entry names.
    fn deliver(&self, n: usize) {
        let dest = self.hi[n].get() >> IC_DEST_SHIFT;
        let lo = self.lo[n].get();
        // Destination 0 is the boot processor whatever the mode bit says.
        let logical = dest != 0 && lo & IC_LOGICAL != 0;
        let addr = APIC_BASE
            | u64::from(dest) << MSI_ADDR_DEST_ID_SHIFT
            | u64::from(logical) << MSI_ADDR_DEST_MODE_SHIFT;
        let data = (lo & IC_VECTOR) | 1 << MSI_DATA_TRIGGER_SHIFT;

        self.apic_as.write_le32(addr, data);
        if n == TIMER_LINE {
            self.timer_line.set(false);
        }
    }

    fn entry_on(&self, n: usize) -> bool {
        self.lines().extract(n as u32, 1) != 0
            && self.id.get() & ID_ENABLE != 0
            && self.lo[n].get() & IC_MASK == 0
    }

    /// Delivery follows the line level and the mask: one message per rise.
    fn ic_update(&self) {
        for n in 0..LINES {
            let mut on = self.entry_on(n);

            if on == (self.active.get().extract(n as u32, 1) != 0) {
                continue;
            }
            if on {
                self.deliver(n);
                on = self.entry_on(n);
            }
            self.active
                .set(self.active.get().deposit(n as u32, 1, u32::from(on)));
        }
    }

    fn set_line(&self, n: u32, level: u32) {
        self.level
            .set(self.level.get().deposit(n, 1, u32::from(level != 0)));
        self.ic_update();
    }

    fn ic_read(&self, addr: hwaddr, size: u32) -> u64 {
        let n = (addr >> 4) as usize;

        if size == 4 && addr == IC_ID {
            return u64::from(self.id.get());
        }
        if size == 4 && n < LINES && addr & 0xb == 0 {
            let word = if addr & 4 != 0 {
                &self.hi[n]
            } else {
                &self.lo[n]
            };
            return u64::from(word.get());
        }
        // The firmware tests a byte of an entry's high word.
        if size == 1 && n < LINES && addr & 0xc == 4 {
            return u64::from(self.hi[n].get().extract((addr as u32 & 3) * 8, 8));
        }
        unimp("interrupt controller", addr, size, false);
        0
    }

    fn ic_write(&self, addr: hwaddr, val: u64, size: u32) {
        let n = (addr >> 4) as usize;

        if size == 4 && addr == IC_ID {
            self.id.set(val as u32 & (ID_ENABLE | ID_FIELD));
        } else if size == 4 && n < LINES && addr & 0xb == 0 {
            if addr & 4 != 0 {
                self.hi[n].set(val as u32);
            } else {
                self.lo[n].set(val as u32 & IC_KEPT);
            }
        } else {
            unimp("interrupt controller", addr, size, true);
            return;
        }
        self.ic_update();
    }

    fn timer_arm(&self) {
        let period = self.period.get();

        if period != 0 {
            self.timer
                .timer
                .modify_ns((self.load_ns.get() + i64::from(period) * TICK_NS) as u64);
        }
    }

    fn timer_count(&self) -> u32 {
        let period = i64::from(self.period.get());

        if self.control.get() & CTL_RUN == 0 {
            return self.held.get();
        }
        if period == 0 {
            return 0;
        }
        let ticks = (now_ns() - self.load_ns.get()) / TICK_NS;
        (period - ticks % period) as u32
    }

    /// The count reloads on reaching zero and sets the pending bit.
    fn timer_expire(&self) {
        let span = i64::from(self.period.get()) * TICK_NS;
        let load_ns = self.load_ns.get();

        // Whole periods missed while the clock jumped are one pending bit.
        self.load_ns
            .set(load_ns + (now_ns() - load_ns) / span * span);
        self.period.set(self.reload.get());
        self.pending.set(true);
        self.timer_line.set(true);
        self.timer_arm();
        self.ic_update();
    }

    fn timer_start(&self) {
        self.period.set(self.reload.get());
        self.load_ns.set(now_ns());
        self.timer.timer.delete();
        self.timer_arm();
    }

    fn set_control(&self, val: u32) {
        let was = self.control.get() & CTL_RUN != 0;
        let run = val & CTL_RUN != 0;

        if was && !run {
            self.held.set(self.timer_count());
            self.timer.timer.delete();
        }
        self.control.set(val);
        if !was && run {
            self.timer_start();
        }
    }

    fn cpu_read(&self, addr: hwaddr, size: u32) -> u64 {
        // The PROM reads the revision a byte at a time.
        if addr >= PB_REVISION && addr + u64::from(size) <= PB_REVISION + 4 {
            let shift = (addr - PB_REVISION) as u32 * 8;
            return u64::from(REVISION.extract(shift, size * 8));
        }
        if size == 4 {
            match addr {
                PB_CONTROL => return u64::from(self.control.get()),
                PB_RESET => return u64::from(self.reset_reg.get()),
                PB_STATUS => {
                    return if self.pending.get() {
                        u64::from(STATUS_TIMER)
                    } else {
                        0
                    }
                }
                PB_RELOAD => return u64::from(self.reload.get()),
                PB_COUNT => return u64::from(self.timer_count()),
                PB_CACHEOP => return u64::from(self.cacheop.get()),
                PB_CACHEOP_ADDR => return u64::from(self.cacheop_addr.get()),
                PB_CACHEOP_BUSY => return 0,
                _ => {}
            }
        }
        unimp("processor block", addr, size, false);
        0
    }

    fn cpu_write(&self, addr: hwaddr, val: u64, size: u32) {
        if size != 4 {
            unimp("processor block", addr, size, true);
            return;
        }
        let val = val as u32;

        match addr {
            PB_REVISION | PB_COUNT | PB_CACHEOP_BUSY => {
                read_only("processor block", addr);
                return;
            }
            PB_CONTROL => self.set_control(val),
            // An operation does nothing and is over at once.
            PB_CACHEOP => {
                self.cacheop.set(val & !CACHEOP_START);
                return;
            }
            PB_CACHEOP_ADDR => {
                self.cacheop_addr.set(val);
                return;
            }
            // A write of 1 resets the real machine; the model only keeps it.
            PB_RESET => {
                self.reset_reg.set(val);
                return;
            }
            // Only a 0 written to the timer bit has an effect.
            PB_STATUS => {
                if val & STATUS_TIMER == 0 {
                    self.pending.set(false);
                    self.timer_line.set(false);
                }
            }
            // The calibration writes a running timer and expects it to take.
            PB_RELOAD => {
                self.reload.set(val);
                if self.control.get() & CTL_RUN != 0 {
                    self.timer_start();
                }
                return;
            }
            _ => {
                unimp("processor block", addr, size, true);
                return;
            }
        }
        self.ic_update();
    }

    /// The counter pair is only a delay for the firmware's memory self-test.
    fn mc_counter(&self) -> u32 {
        let ticks = (now_ns() - self.mc_epoch_ns.get()) / TICK_NS;

        (MC_PERIOD_TICKS - ticks % MC_PERIOD_TICKS) as u32
    }

    fn mc_bank(addr: hwaddr) -> Option<usize> {
        let off = addr.checked_sub(MC_BANK)?;

        (off < MC_BANKS as u64 * 8 && off & 7 == 0).then_some((off / 8) as usize)
    }

    fn mc_read(&self, addr: hwaddr, size: u32) -> u64 {
        if size == 4 {
            match addr {
                MC_ECC => return u64::from(self.mc_ecc.get()),
                MC_PERIOD => return MC_PERIOD_TICKS as u64,
                MC_COUNTER => return u64::from(self.mc_counter()),
                MC_ERROR => return u64::from(self.mc_error.get()),
                MC_SPEED => return MC_SPEED_VALUE,
                // The model never reports a memory error.
                MC_ADDRESS | MC_SYNDROME => return 0,
                _ => {}
            }
            if let Some(i) = Self::mc_bank(addr) {
                return u64::from(self.bank[i].get());
            }
        }
        unimp("memory controller", addr, size, false);
        0
    }

    fn mc_write(&self, addr: hwaddr, val: u64, size: u32) {
        if size == 4 {
            match addr {
                MC_ECC => {
                    self.mc_ecc.set(val as u32);
                    return;
                }
                MC_ERROR => {
                    self.mc_error.set(val as u32);
                    return;
                }
                MC_PERIOD | MC_COUNTER | MC_SPEED | MC_ADDRESS | MC_SYNDROME => {
                    read_only("memory controller", addr);
                    return;
                }
                _ => {}
            }
            if let Some(i) = Self::mc_bank(addr) {
                self.bank[i].set(val as u32);
                return;
            }
        }
        unimp("memory controller", addr, size, true);
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        static IC_OPS: MemoryRegionOps<CobaltState> = MemoryRegionOpsBuilder::<CobaltState>::new()
            .read(&CobaltState::ic_read)
            .write(&CobaltState::ic_write)
            .little_endian()
            .valid_sizes(1, 8)
            .valid_unaligned()
            .impl_sizes(1, 8)
            .impl_unaligned()
            .build();
        static CPU_OPS: MemoryRegionOps<CobaltState> = MemoryRegionOpsBuilder::<CobaltState>::new()
            .read(&CobaltState::cpu_read)
            .write(&CobaltState::cpu_write)
            .little_endian()
            .valid_sizes(1, 8)
            .valid_unaligned()
            .impl_sizes(1, 8)
            .impl_unaligned()
            .build();
        static MC_OPS: MemoryRegionOps<CobaltState> = MemoryRegionOpsBuilder::<CobaltState>::new()
            .read(&CobaltState::mc_read)
            .write(&CobaltState::mc_write)
            .little_endian()
            .valid_sizes(1, 8)
            .valid_unaligned()
            .impl_sizes(1, 8)
            .impl_unaligned()
            .build();

        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, ic_mr),
            &IC_OPS,
            "sgi-cobalt.ic",
            BLOCK_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, cpu_mr),
            &CPU_OPS,
            "sgi-cobalt.cpu",
            BLOCK_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, mc_mr),
            &MC_OPS,
            "sgi-cobalt.mc",
            BLOCK_SIZE,
        );

        // The other fields are zero, as the allocation leaves them.
        let state = this.as_ptr();
        let mut slot = uninit_field_mut!(*this, timer);
        let timer = slot.write(CobaltTimer {
            // SAFETY: initialized just below, before any use.
            timer: unsafe { Timer::new() },
            state: NonNull::new(state.cast_mut()).unwrap(),
        });
        Timer::init_full(
            // SAFETY: the chip is pinned in its QOM allocation.
            unsafe { Pin::new_unchecked(timer) },
            None,
            CLOCK_VIRTUAL,
            Timer::NS,
            0,
            timer_handler,
            |t| &mut t.timer,
        );
    }

    fn post_init(&self) {
        self.init_mmio(&self.ic_mr);
        self.init_mmio(&self.cpu_mr);
        self.init_mmio(&self.mc_mr);
        self.init_gpio_in(LINES as u32, CobaltState::set_line);
    }

    fn realize(&self) -> util::Result<()> {
        ensure!(
            self.ram_size != 0
                && self.ram_size % MC_BANK_SPAN == 0
                && self.ram_size <= MC_BANKS as u64 * MC_BANK_SPAN,
            "sgi-cobalt: ram-size must be a multiple of 128 MiB from 128 MiB to 2 GiB"
        );
        let Some(apic) = NonNull::new(self.apic_mr.0) else {
            return Err(util::Error::msg(
                "sgi-cobalt: the apic-memory link is not set",
            ));
        };
        self.apic_as.init(apic);
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        for n in 0..LINES {
            self.lo[n].set(IC_MASK);
            self.hi[n].set(0);
        }
        self.id.set(0);
        self.active.set(0);
        self.timer.timer.delete();
        self.control.set(0);
        self.reset_reg.set(0);
        self.cacheop.set(0);
        self.cacheop_addr.set(0);
        self.reload.set(0);
        self.held.set(0);
        self.period.set(0);
        self.load_ns.set(0);
        self.pending.set(false);
        self.timer_line.set(false);
        self.mc_ecc.set(0);
        self.mc_error.set(0);
        for (i, bank) in self.bank.iter().enumerate() {
            let populated = i as u64 * MC_BANK_SPAN < self.ram_size;
            bank.set(if populated { MC_BANK_POPULATED } else { 0 });
        }
        self.mc_epoch_ns.set(now_ns());
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap this DeviceClass field yet.
        klass.parent_class.desc = c"SGI Cobalt system chip".as_ptr();
    }
}

qom_isa!(CobaltState: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for CobaltState {
    // No class of its own, like OBJECT_DECLARE_SIMPLE_TYPE in C.
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_COBALT;
}

impl ObjectImpl for CobaltState {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

// SAFETY: both entries name fields of the right type; the link property has
// no derive support, so the table is written out.
unsafe impl DevicePropertiesImpl for CobaltState {
    const PROPERTIES: &'static [Property] = &[
        Property {
            name: c"ram-size".as_ptr(),
            info: <u64 as QDevProp>::BASE_INFO,
            offset: offset_of!(CobaltState, ram_size) as isize,
            ..Zeroable::ZERO
        },
        Property {
            name: c"apic-memory".as_ptr(),
            info: addr_of!(hwcore::bindings::qdev_prop_link),
            offset: offset_of!(CobaltState, apic_mr) as isize,
            link_type: <MemoryRegion as ObjectType>::TYPE_NAME.as_ptr(),
            ..Zeroable::ZERO
        },
    ];
}

const VMSTATE_COBALT: VMStateDescription<CobaltState> =
    VMStateDescriptionBuilder::<CobaltState>::new()
        .name(c"sgi-cobalt")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(CobaltState, lo),
            vmstate_of!(CobaltState, hi),
            vmstate_of!(CobaltState, id),
            vmstate_of!(CobaltState, level),
            vmstate_of!(CobaltState, active),
            vmstate_of!(CobaltState, timer.timer),
            vmstate_of!(CobaltState, control),
            vmstate_of!(CobaltState, reset_reg),
            vmstate_of!(CobaltState, cacheop),
            vmstate_of!(CobaltState, cacheop_addr),
            vmstate_of!(CobaltState, reload),
            vmstate_of!(CobaltState, held),
            vmstate_of!(CobaltState, period),
            vmstate_of!(CobaltState, load_ns),
            vmstate_of!(CobaltState, pending),
            vmstate_of!(CobaltState, timer_line),
            vmstate_of!(CobaltState, mc_ecc),
            vmstate_of!(CobaltState, mc_error),
            vmstate_of!(CobaltState, bank),
            vmstate_of!(CobaltState, mc_epoch_ns),
        })
        .build();

impl DeviceImpl for CobaltState {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_COBALT);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for CobaltState {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for CobaltState {}
