// SPDX-License-Identifier: BSD-3-Clause

use std::{
    ffi::{c_int, c_void, CStr},
    mem::offset_of,
    pin::Pin,
    ptr::{addr_of, null_mut, NonNull},
    sync::{Mutex, MutexGuard},
};

use bql::prelude::*;
use common::{prelude::*, Opaque, Zeroable};
use hwcore::{bindings::Property, prelude::*, DevicePropertiesImpl, QDevProp};
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{
        address_space_destroy, address_space_init, address_space_stl_le,
        memory_region_add_coalescing, qemu_flush_coalesced_mmio_buffer, AddressSpace,
        MemoryRegion as CMemoryRegion,
    },
    prelude::*,
    MEMTXATTRS_UNSPECIFIED,
};
use util::prelude::*;

use crate::{
    cobalt::{
        apic_hi, apic_id, apic_lo, cpu_cacheop_addr, cpu_cacheop_busy, cpu_cacheop_ctl, cpu_ctrl,
        cpu_reset, cpu_rev, cpu_stat, cpu_timecur, cpu_timeval, APIC_CPU, APIC_LINES, TIME_HZ,
    },
    cobalt_mc::{
        bank, delay_counter, delay_period, dimm_speed_check, ecc_control, error_address,
        error_status, error_syndrome, BANK_ABSENT, BANK_FULL, BANK_SPAN,
    },
};

const LINES: usize = APIC_LINES as usize;
const APIC_BASE: u64 = 0xfee0_0000;
const BLOCK_SIZE: u64 = 0x1000;

// Local APIC message layout (include/hw/i386/apic-msidef.h).
const MSI_ADDR_DEST_MODE_SHIFT: u32 = 2;
const MSI_ADDR_DEST_ID_SHIFT: u32 = 12;
const MSI_DATA_TRIGGER_SHIFT: u32 = 15;

/// A generated field in place, like the C headers' `_INPLACE`.
const fn inplace(mask: u32, shift: u32) -> u32 {
    mask << shift
}

const IC_VECTOR: u32 = inplace(apic_lo::vector::MASK, apic_lo::vector::SHIFT);
const IC_MODE: u32 = inplace(apic_lo::delivery_mode::MASK, apic_lo::delivery_mode::SHIFT);
const IC_LOGICAL: u32 = inplace(apic_lo::dest_mode::MASK, apic_lo::dest_mode::SHIFT);
const IC_LEVEL: u32 = inplace(apic_lo::level::MASK, apic_lo::level::SHIFT);
const IC_MASK: u32 = inplace(apic_lo::mask::MASK, apic_lo::mask::SHIFT);
// The remote-IRR and bit 17 are not kept.
const IC_KEPT: u32 = IC_VECTOR | IC_MODE | IC_LOGICAL | IC_LEVEL | IC_MASK;
const ID_ENABLE: u32 = inplace(apic_id::enable::MASK, apic_id::enable::SHIFT);
const ID_FIELD: u32 = inplace(apic_id::id::MASK, apic_id::id::SHIFT);

const CACHEOP_START: u32 = inplace(cpu_cacheop_ctl::start::MASK, cpu_cacheop_ctl::start::SHIFT);
const REVISION: u32 = 0xa4;
const CTL_RUN: u32 = inplace(cpu_ctrl::timer_run::MASK, cpu_ctrl::timer_run::SHIFT);
const CTL_TIMER_MASK: u32 = inplace(cpu_ctrl::timer_mask::MASK, cpu_ctrl::timer_mask::SHIFT);
const STATUS_TIMER: u32 = inplace(cpu_stat::timer_intr::MASK, cpu_stat::timer_intr::SHIFT);
const TIMER_LINE: usize = APIC_CPU as usize;
const TICK_NS: i64 = 1_000_000_000 / TIME_HZ as i64;
/// The least time between two messages for one line, unless it is the timer's.
const RISE_SPACING_NS: i64 = 50_000;
/// The engine's entry, whose thread sets its wire without the BQL.
const ENGINE_LINE: usize = 25;
/// Ten seconds of 1 ms ticks; bounds the handler runs one late expiry can owe.
const OWED_MAX: i64 = 10_000;

/// Bit 16 reads 1 on every revision.
const MC_SPEED_VALUE: u64 = inplace(
    dimm_speed_check::speed_ok::MASK,
    dimm_speed_check::speed_ok::SHIFT,
) as u64;
const MC_BANKS: usize = bank::COUNT as usize;
const MC_BANK_SPAN: u64 = BANK_SPAN as u64;
const MC_PERIOD_TICKS: i64 = 0x0010_0000;

/// The entry an interrupt controller address falls in, and the offset in it.
fn ic_entry(addr: hwaddr) -> (usize, u64) {
    ((addr / apic_lo::STRIDE) as usize, addr % apic_lo::STRIDE)
}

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

/// One message to the local APIC: its address and data.
type Msi = (u64, u32);

/// One fixed, level-triggered message to the local APIC the entry names.
fn message(lo: u32, hi: u32) -> Msi {
    let dest = apic_hi::dest::get(hi);
    // Destination 0 is the boot processor whatever the mode bit says.
    let logical = dest != 0 && lo & IC_LOGICAL != 0;
    let addr = APIC_BASE
        | u64::from(dest) << MSI_ADDR_DEST_ID_SHIFT
        | u64::from(logical) << MSI_ADDR_DEST_MODE_SHIFT;

    (addr, (lo & IC_VECTOR) | 1 << MSI_DATA_TRIGGER_SHIFT)
}

/// What `Direct::step` found to do.
#[derive(Debug, PartialEq)]
enum Step {
    Idle,
    /// A rise held back until this time.
    Hold(i64),
    Send(Msi),
}

/// The engine's entry as the BQL and the engine's thread share it, under one lock: its routing,
/// copied from the registers, and the wire and delivery state the other entries keep in cells.
struct Direct {
    lo: u32,
    hi: u32,
    enabled: bool,
    level: bool,
    active: bool,
    sent_ns: i64,
}

impl Direct {
    const RESET: Direct = Direct {
        lo: IC_MASK,
        hi: 0,
        enabled: false,
        level: false,
        active: false,
        sent_ns: i64::MIN,
    };

    fn on(&self) -> bool {
        self.level && self.enabled && self.lo & IC_MASK == 0
    }

    /// `ic_update` for this entry: one message per rise, held until `RISE_SPACING_NS` after the
    /// last one.
    fn step(&mut self, now: i64) -> Step {
        let on = self.on();

        if on == self.active {
            return Step::Idle;
        }
        if on {
            let ready = self.sent_ns.saturating_add(RISE_SPACING_NS);

            if now < ready {
                return Step::Hold(ready);
            }
            self.sent_ns = now;
            self.active = true;
            return Step::Send(message(self.lo, self.hi));
        }
        self.active = false;
        Step::Idle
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

fn respace_handler(t: &CobaltTimer) {
    // SAFETY: the chip outlives its timer.
    unsafe { t.state.as_ref() }.ic_update();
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
    /// When each entry last sent a message.
    sent_ns: [BqlCell<i64>; LINES],
    /// Sends the messages that `RISE_SPACING_NS` held back.
    respace: CobaltTimer,
    /// The engine's entry: its wire, state and routing live here, not in the cells above.
    direct: Mutex<Direct>,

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
    /// Expired periods the guest has not been given a tick for.
    owed: BqlCell<u32>,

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

    fn deliver(&self, n: usize) {
        let (addr, data) = message(self.lo[n].get(), self.hi[n].get());

        self.apic_as.write_le32(addr, data);
        self.sent_ns[n].set(now_ns());
        if n == TIMER_LINE {
            self.timer_line.set(false);
        }
    }

    fn entry_on(&self, n: usize) -> bool {
        self.lines().extract(n as u32, 1) != 0
            && self.id.get() & ID_ENABLE != 0
            && self.lo[n].get() & IC_MASK == 0
    }

    /// Delivery follows the line level and the mask: one message per rise,
    /// held until `RISE_SPACING_NS` after the line's last message.
    fn ic_update(&self) {
        let mut due: Option<i64> = None;

        for n in 0..LINES {
            if n == ENGINE_LINE {
                if let Some(ready) = self.direct_update() {
                    due = due.map_or(Some(ready), |d| Some(d.min(ready)));
                }
                continue;
            }
            let mut on = self.entry_on(n);

            if on == (self.active.get().extract(n as u32, 1) != 0) {
                continue;
            }
            if on {
                let ready = self.sent_ns[n].get().saturating_add(RISE_SPACING_NS);

                if n != TIMER_LINE && now_ns() < ready {
                    due = due.map_or(Some(ready), |d| Some(d.min(ready)));
                    continue;
                }
                self.deliver(n);
                on = self.entry_on(n);
            }
            self.active
                .set(self.active.get().deposit(n as u32, 1, u32::from(on)));
        }
        match due {
            Some(ns) => self.respace.timer.modify_ns(ns as u64),
            None => self.respace.timer.delete(),
        }
    }

    fn set_line(&self, n: u32, level: u32) {
        if n as usize == ENGINE_LINE {
            self.direct().level = level != 0;
        } else {
            self.level
                .set(self.level.get().deposit(n, 1, u32::from(level != 0)));
        }
        self.ic_update();
    }

    fn direct(&self) -> MutexGuard<'_, Direct> {
        self.direct.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// Copy the registers' routing of the engine's entry for its thread.
    fn direct_route(&self, d: &mut Direct) {
        d.lo = self.lo[ENGINE_LINE].get();
        d.hi = self.hi[ENGINE_LINE].get();
        d.enabled = self.id.get() & ID_ENABLE != 0;
    }

    /// `ic_update` for the engine's entry; the time a held rise is due, if one is.
    fn direct_update(&self) -> Option<i64> {
        let step = {
            let mut d = self.direct();
            self.direct_route(&mut d);
            d.step(now_ns())
        };
        match step {
            Step::Idle => None,
            Step::Hold(ready) => Some(ready),
            Step::Send((addr, data)) => {
                self.apic_as.write_le32(addr, data);
                None
            }
        }
    }

    /// Set the engine's wire from its own thread, without the BQL, and send what a rise owes.
    /// False: a rise the spacing holds, which needs the BQL's timer, so `set_line` must see it.
    fn set_engine_line(&self, level: bool, send: impl FnOnce(Msi)) -> bool {
        let step = {
            let mut d = self.direct();
            d.level = level;
            d.step(now_ns())
        };
        match step {
            Step::Hold(_) => false,
            Step::Send(msi) => {
                send(msi);
                true
            }
            Step::Idle => true,
        }
    }

    /// The vmstate fields hold the engine's entry with the others'.
    fn ic_pre_save(&self) -> Result<(), migration::Infallible> {
        // Queued stores to the processor block belong in the saved registers.
        // SAFETY: migration saves under the BQL.
        unsafe { qemu_flush_coalesced_mmio_buffer() };
        let d = self.direct();
        let bit = |v: u32, on: bool| v & !(1 << ENGINE_LINE) | u32::from(on) << ENGINE_LINE;

        self.level.set(bit(self.level.get(), d.level));
        self.active.set(bit(self.active.get(), d.active));
        self.sent_ns[ENGINE_LINE].set(d.sent_ns);
        Ok(())
    }

    fn ic_post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        let mut d = self.direct();
        let bit = |v: u32| v >> ENGINE_LINE & 1 != 0;

        d.level = bit(self.level.get());
        d.active = bit(self.active.get());
        d.sent_ns = self.sent_ns[ENGINE_LINE].get();
        self.direct_route(&mut d);
        Ok(())
    }

    fn ic_read(&self, addr: hwaddr, size: u32) -> u64 {
        let (n, word) = ic_entry(addr);

        if size == 4 && addr == apic_id::OFFSET {
            return u64::from(self.id.get());
        }
        if size == 4 && n < LINES {
            match word {
                apic_lo::OFFSET => return u64::from(self.lo[n].get()),
                apic_hi::OFFSET => return u64::from(self.hi[n].get()),
                _ => {}
            }
        }
        // The firmware tests a byte of an entry's high word.
        if size == 1 && n < LINES && (apic_hi::OFFSET..apic_hi::OFFSET + 4).contains(&word) {
            let byte = (word - apic_hi::OFFSET) as u32;
            return u64::from(self.hi[n].get().extract(byte * 8, 8));
        }
        unimp("interrupt controller", addr, size, false);
        0
    }

    fn ic_write(&self, addr: hwaddr, val: u64, size: u32) {
        let (n, word) = ic_entry(addr);

        if size == 4 && addr == apic_id::OFFSET {
            self.id.set(val as u32 & (ID_ENABLE | ID_FIELD));
        } else if size == 4 && n < LINES && word == apic_lo::OFFSET {
            self.lo[n].set(val as u32 & IC_KEPT);
        } else if size == 4 && n < LINES && word == apic_hi::OFFSET {
            self.hi[n].set(val as u32);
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

    /// Whether a timer interrupt could reach a processor now.
    fn tick_deliverable(&self) -> bool {
        self.control.get() & CTL_TIMER_MASK == 0
            && self.id.get() & ID_ENABLE != 0
            && self.lo[TIMER_LINE].get() & IC_MASK == 0
    }

    /// The write of 0 to the pending bit; an owed period sets it again.
    fn timer_ack(&self) {
        let owed = self.owed.get();
        let again = owed > 0 && self.tick_deliverable();

        self.owed.set(if again { owed - 1 } else { 0 });
        self.pending.set(again);
        self.timer_line.set(again);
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
        // A queued acknowledge came before this expiry.
        // SAFETY: under the BQL, like every timer callback.
        unsafe { qemu_flush_coalesced_mmio_buffer() };
        let span = i64::from(self.period.get()) * TICK_NS;
        let load_ns = self.load_ns.get();

        let missed = (now_ns() - load_ns) / span;

        // This expiry is one tick; the periods a late callback missed are owed.
        self.load_ns.set(load_ns + missed * span);
        if self.tick_deliverable() {
            let owed = i64::from(self.owed.get()) + (missed - 1).max(0);
            self.owed.set(owed.min(OWED_MAX) as u32);
        }
        self.period.set(self.reload.get());
        self.pending.set(true);
        self.timer_line.set(true);
        self.timer_arm();
        self.ic_update();
    }

    fn owed_needed(&self) -> bool {
        self.owed.get() != 0
    }

    /// An incoming stream cannot owe more than the model would.
    fn owed_post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        self.owed.set(self.owed.get().min(OWED_MAX as u32));
        Ok(())
    }

    fn timer_start(&self) {
        self.period.set(self.reload.get());
        self.load_ns.set(now_ns());
        self.owed.set(0);
        self.timer.timer.delete();
        self.timer_arm();
    }

    fn set_control(&self, val: u32) {
        let was = self.control.get() & CTL_RUN != 0;
        let run = val & CTL_RUN != 0;

        if was && !run {
            self.held.set(self.timer_count());
            self.owed.set(0);
            self.timer.timer.delete();
        }
        self.control.set(val);
        if !was && run {
            self.timer_start();
        }
    }

    fn cpu_read(&self, addr: hwaddr, size: u32) -> u64 {
        // The PROM reads the revision a byte at a time.
        if addr >= cpu_rev::OFFSET && addr + u64::from(size) <= cpu_rev::OFFSET + 4 {
            let shift = (addr - cpu_rev::OFFSET) as u32 * 8;
            return u64::from(REVISION.extract(shift, size * 8));
        }
        if size == 4 {
            match addr {
                cpu_ctrl::OFFSET => return u64::from(self.control.get()),
                cpu_reset::OFFSET => return u64::from(self.reset_reg.get()),
                cpu_stat::OFFSET => {
                    return if self.pending.get() {
                        u64::from(STATUS_TIMER)
                    } else {
                        0
                    }
                }
                cpu_timeval::OFFSET => return u64::from(self.reload.get()),
                cpu_timecur::OFFSET => return u64::from(self.timer_count()),
                cpu_cacheop_ctl::OFFSET => return u64::from(self.cacheop.get()),
                cpu_cacheop_addr::OFFSET => return u64::from(self.cacheop_addr.get()),
                cpu_cacheop_busy::OFFSET => return 0,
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
            cpu_rev::OFFSET | cpu_timecur::OFFSET | cpu_cacheop_busy::OFFSET => {
                read_only("processor block", addr);
                return;
            }
            cpu_ctrl::OFFSET => self.set_control(val),
            // An operation does nothing and is over at once.
            cpu_cacheop_ctl::OFFSET => {
                self.cacheop.set(val & !CACHEOP_START);
                return;
            }
            cpu_cacheop_addr::OFFSET => {
                self.cacheop_addr.set(val);
                return;
            }
            // A write of 1 resets the real machine; the model only keeps it.
            cpu_reset::OFFSET => {
                self.reset_reg.set(val);
                return;
            }
            // Only a 0 written to the timer bit has an effect.
            cpu_stat::OFFSET => {
                if val & STATUS_TIMER == 0 {
                    self.timer_ack();
                }
            }
            // The calibration writes a running timer and expects it to take.
            cpu_timeval::OFFSET => {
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
        let off = addr.checked_sub(bank::OFFSET)?;

        (off < u64::from(bank::COUNT) * bank::STRIDE && off % bank::STRIDE == 0)
            .then_some((off / bank::STRIDE) as usize)
    }

    fn mc_read(&self, addr: hwaddr, size: u32) -> u64 {
        if size == 4 {
            match addr {
                ecc_control::OFFSET => return u64::from(self.mc_ecc.get()),
                delay_period::OFFSET => return MC_PERIOD_TICKS as u64,
                delay_counter::OFFSET => return u64::from(self.mc_counter()),
                error_status::OFFSET => return u64::from(self.mc_error.get()),
                dimm_speed_check::OFFSET => return MC_SPEED_VALUE,
                // The model never reports a memory error.
                error_address::OFFSET | error_syndrome::OFFSET => return 0,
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
                ecc_control::OFFSET => {
                    self.mc_ecc.set(val as u32);
                    return;
                }
                error_status::OFFSET => {
                    self.mc_error.set(val as u32);
                    return;
                }
                delay_period::OFFSET
                | delay_counter::OFFSET
                | dimm_speed_check::OFFSET
                | error_address::OFFSET
                | error_syndrome::OFFSET => {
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
        let mut slot = uninit_field_mut!(*this, direct);
        slot.write(Mutex::new(Direct::RESET));
        let mut slot = uninit_field_mut!(*this, respace);
        let respace = slot.write(CobaltTimer {
            // SAFETY: initialized just below, before any use.
            timer: unsafe { Timer::new() },
            state: NonNull::new(state.cast_mut()).unwrap(),
        });
        Timer::init_full(
            // SAFETY: the chip is pinned in its QOM allocation.
            unsafe { Pin::new_unchecked(respace) },
            None,
            CLOCK_VIRTUAL,
            Timer::NS,
            0,
            respace_handler,
            |t| &mut t.timer,
        );
    }

    fn post_init(&self) {
        self.init_mmio(&self.ic_mr);
        self.init_mmio(&self.cpu_mr);
        // KVM queues these stores for the block's next access, which applies them first.
        for reg in [
            cpu_stat::OFFSET,
            cpu_cacheop_ctl::OFFSET,
            cpu_cacheop_addr::OFFSET,
        ] {
            // SAFETY: `cpu_mr` is initialised and lives as long as the chip.
            unsafe { memory_region_add_coalescing(self.cpu_mr.as_mut_ptr(), reg, 4) };
        }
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
        for sent in &self.sent_ns {
            sent.set(i64::MIN);
        }
        let mut d = self.direct();
        *d = Direct {
            level: d.level,
            ..Direct::RESET
        };
        drop(d);
        self.respace.timer.delete();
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
        self.owed.set(0);
        self.mc_ecc.set(0);
        self.mc_error.set(0);
        for (i, slot) in self.bank.iter().enumerate() {
            let populated = i as u64 * MC_BANK_SPAN < self.ram_size;
            slot.set(if populated { BANK_FULL } else { BANK_ABSENT });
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

static VMSTATE_COBALT_OWED: VMStateDescription<CobaltState> =
    VMStateDescriptionBuilder::<CobaltState>::new()
        .name(c"sgi-cobalt/owed")
        .version_id(1)
        .minimum_version_id(1)
        .needed(&CobaltState::owed_needed)
        .post_load(&CobaltState::owed_post_load)
        .fields(vmstate_fields! {
            vmstate_of!(CobaltState, owed),
        })
        .build();

const VMSTATE_COBALT: VMStateDescription<CobaltState> =
    VMStateDescriptionBuilder::<CobaltState>::new()
        .name(c"sgi-cobalt")
        .version_id(1)
        .minimum_version_id(1)
        .pre_save(&CobaltState::ic_pre_save)
        .post_load(&CobaltState::ic_post_load)
        .fields(vmstate_fields! {
            vmstate_of!(CobaltState, lo),
            vmstate_of!(CobaltState, hi),
            vmstate_of!(CobaltState, id),
            vmstate_of!(CobaltState, level),
            vmstate_of!(CobaltState, active),
            vmstate_of!(CobaltState, sent_ns),
            vmstate_of!(CobaltState, respace.timer),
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
        .subsections(vmstate_subsections! {
            VMSTATE_COBALT_OWED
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

/// Sends one message, with the caller's `opaque`.
type SendFn = unsafe extern "C" fn(opaque: *mut c_void, addr: u64, data: u32);

/// Set entry `n`'s wire, with or without the BQL held, and send what it owes with `send`. Nonzero:
/// done. Zero: the caller uses `qemu_set_irq` (not this entry, or the spacing holds a rise).
///
/// # Safety
/// `chip` is a realized sgi-cobalt device; `send` may be called with `opaque` and must not need
/// the BQL.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_set_line_direct(
    chip: *const c_void,
    n: c_int,
    level: c_int,
    send: SendFn,
    opaque: *mut c_void,
) -> c_int {
    if n != ENGINE_LINE as c_int {
        return 0;
    }
    // SAFETY: only the lock-guarded `direct` is touched; the chip outlives its callers.
    let chip = unsafe { &*chip.cast::<CobaltState>() };

    // SAFETY: the contract of `send`.
    c_int::from(chip.set_engine_line(level != 0, |(addr, data)| unsafe {
        send(opaque, addr, data)
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    const ROUTE: u32 = 0x30;

    fn on() -> Direct {
        Direct {
            lo: ROUTE,
            enabled: true,
            ..Direct::RESET
        }
    }

    #[test]
    fn a_rise_sends_one_message_and_a_held_one_waits() {
        let mut d = on();
        d.level = true;
        let msi = message(ROUTE, 0);

        assert_eq!(d.step(0), Step::Send(msi));
        assert_eq!(d.step(1), Step::Idle, "on and delivered");
        d.level = false;
        assert_eq!(d.step(2), Step::Idle);
        d.level = true;
        assert_eq!(d.step(RISE_SPACING_NS - 1), Step::Hold(RISE_SPACING_NS));
        assert!(!d.active, "a held rise is not marked delivered");
        assert_eq!(d.step(RISE_SPACING_NS), Step::Send(msi));
    }

    #[test]
    fn a_mask_or_a_disabled_controller_holds_the_rise_until_it_lifts() {
        let mut d = on();
        d.level = true;
        d.lo |= IC_MASK;
        assert_eq!(d.step(0), Step::Idle);
        d.lo &= !IC_MASK;
        d.enabled = false;
        assert_eq!(d.step(0), Step::Idle);
        d.enabled = true;
        assert_eq!(d.step(0), Step::Send(message(ROUTE, 0)));
    }

    #[test]
    fn a_fall_clears_the_delivered_state_without_a_message() {
        let mut d = on();
        d.level = true;
        d.step(0);
        d.level = false;
        assert_eq!(d.step(1), Step::Idle);
        assert!(!d.active);
    }
}
