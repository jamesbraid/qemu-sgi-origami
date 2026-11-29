// SPDX-License-Identifier: BSD-3-Clause

//! SGI PIC1, the R3000 Indigo's memory and bus controller, after
//! docs/system/mips/sgi/hardware/pic1.rst, which lists what is not modelled.

use std::{
    ffi::{c_void, CStr},
    mem::{offset_of, size_of},
};

use bql::prelude::*;
use common::prelude::*;
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{dma, log_ln, AttrOps, AttrOpsBuilder};
use system::{
    bindings::{self as sys, hwaddr},
    prelude::*,
};
use util::prelude::*;

use crate::{
    banks::{self, Piece, MAX_PIECES, MAX_WINDOW, MIB},
    gdma::{self, Bus, Stop},
    regs,
    state::{Note, Pic1, Reject, WORDS},
};

::trace::include_trace!("hw_misc");

/// Every register is in the first 704 KiB of the page the board maps.
const WINDOW_SIZE: u64 = 0xb_0000;
/// The descriptors cover four banks; the board has sockets for three.
const BANKS: usize = 4;
/// Log lines for the device's whole life, so a looping guest cannot flood.
const LOG_CAP: u32 = 32;

/// Outputs: the bus-error interrupt, then the graphics reset line.
const OUT_COUNT: usize = 2;

/// A board's side of the graphics DMA, registered by the machine: the layout
/// of the MC's table, since one board answers either controller.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct SgiPic1GdmaOps {
    pub write: Option<unsafe extern "C" fn(*mut c_void, u32, *const u8, u32) -> bool>,
    pub read: Option<unsafe extern "C" fn(*mut c_void, u32, *mut u8, u32) -> bool>,
}

#[derive(Clone, Copy)]
struct Target {
    base: u32,
    size: u32,
    ops: SgiPic1GdmaOps,
    opaque: *mut c_void,
}

/// The most GIO windows boards can register.
const MAX_TARGETS: usize = 4;

// The C table is two pointers, write then read (`SGIMCGdmaOps`).
const _: () = {
    assert!(size_of::<SgiPic1GdmaOps>() == 2 * size_of::<usize>());
    assert!(offset_of!(SgiPic1GdmaOps, read) == size_of::<usize>());
};

/// A bank's view in the physical map: RAM pieces over an empty-bank fallback.
#[repr(C)]
struct Bank {
    view: MemoryRegion,
    empty: MemoryRegion,
    piece: [MemoryRegion; MAX_PIECES],
}

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Pic1State {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    banks: [Bank; BANKS],
    state: BqlRefCell<Pic1>,
    outs: [InterruptSource; OUT_COUNT],
    /// Bit `n` is the level last driven on `outs[n]`.
    driven: BqlCell<u8>,
    ram: BqlCell<*mut sys::MemoryRegion>,
    logged: BqlCell<u32>,
    saved: [BqlCell<u64>; WORDS],
    targets: BqlRefCell<Vec<Target>>,
    /// One descriptor's data, kept to save allocating for each.
    line: BqlRefCell<Vec<u8>>,
    #[property(rename = "bank0-mib", default = 0)]
    bank0_mib: u32,
    #[property(rename = "bank1-mib", default = 0)]
    bank1_mib: u32,
    #[property(rename = "bank2-mib", default = 0)]
    bank2_mib: u32,
}

/// Big-endian lane of a `size`-byte access at `addr` within its word.
fn lane_shift(addr: hwaddr, size: u32) -> u32 {
    8 * 4u32.saturating_sub((addr & 3) as u32 + size)
}

impl Pic1State {
    /// Fitted SIMM bytes per bank; the board has no socket for bank 3.
    fn fitted(&self) -> [u64; BANKS] {
        [self.bank0_mib, self.bank1_mib, self.bank2_mib, 0].map(|m| u64::from(m) * MIB)
    }

    fn log_cap(&self) -> bool {
        let n = self.logged.get();
        if n > LOG_CAP {
            return false;
        }
        self.logged.set(n + 1);
        if n == LOG_CAP {
            log_ln!(Log::Unimp, "sgi-pic1: further guest accesses are not logged");
            return false;
        }
        true
    }

    fn log_rejected(&self, what: &str, addr: hwaddr, why: Reject) {
        let kind = match why {
            Reject::Unmapped => Log::Unimp,
            Reject::ReadOnly | Reject::WriteOnly => Log::GuestError,
        };
        if self.log_cap() {
            log_ln!(kind, "sgi-pic1: {what} at {addr:#x} refused: {why:?}");
        }
    }

    fn log_note(&self, note: Note) {
        let what = match note {
            Note::ParityWrite => "parity is neither generated nor checked",
            Note::SysReset => "the VME system reset line is not driven",
            Note::Watchdog => "the watchdog never expires",
            Note::ThreeWay => "the three-way transfer is not modelled",
            Note::RefreshTimer => "the refresh timer is not modelled",
            Note::VmeRmw => "the VME locked cycle is not modelled",
        };
        if self.log_cap() {
            log_ln!(Log::Unimp, "sgi-pic1: {what}");
        }
    }

    fn read(&self, addr: hwaddr, size: u32) -> Option<u64> {
        let word = addr & !3;
        let value = match self.state.borrow().read(word) {
            Ok(v) => v,
            Err(why) => {
                self.log_rejected("read", addr, why);
                0
            }
        };
        trace::trace_sgi_pic1_access(false, word, value);
        let mask = if size >= 4 { u32::MAX } else { (1 << (8 * size)) - 1 };
        Some(u64::from(value >> lane_shift(addr, size) & mask))
    }

    fn write(&self, addr: hwaddr, data: u64, size: u32) -> bool {
        let word = addr & !3;
        let shift = lane_shift(addr, size);
        let mask = if size >= 4 { u32::MAX } else { ((1 << (8 * size)) - 1) << shift };
        let (result, before, after) = {
            let mut s = self.state.borrow_mut();
            let old = s.read(word).unwrap_or(0);
            let new = (old & !mask) | ((data as u32) << shift) & mask;
            trace::trace_sgi_pic1_access(true, word, new);
            let before = s.memcfg;
            let result = s.write(word, new);
            (result, before, s.memcfg)
        };
        match result {
            Ok(Some(n)) => self.log_note(n),
            Ok(None) if word == regs::gdma_start::OFFSET => self.gdma_start(),
            Ok(None) => {}
            Err(why) => self.log_rejected("write", addr, why),
        }
        if before != after {
            self.remap(after);
        }
        self.update_outputs();
        true
    }

    /// Run the chain at dabr to its end; `sysid` reports how it ended.
    fn gdma_start(&self) {
        let first = self.state.borrow().dabr();
        // QEMU's re-entrancy guard stops a descriptor aimed at this device's own
        // registers from starting a second run while `line` is borrowed.
        let result = gdma::run(first, &mut Pic1Bus(self), &mut self.line.borrow_mut());
        trace::trace_sgi_pic1_gdma(first, result.is_ok());
        if let Err(stop) = &result {
            self.log_stop(stop);
        }
        self.state.borrow_mut().gdma_end(result.is_ok());
    }

    fn log_stop(&self, stop: &Stop) {
        if !self.log_cap() {
            return;
        }
        match stop {
            Stop::Unimplemented(what) => {
                log_ln!(Log::Unimp, "sgi-pic1: graphics DMA with {what} is not modelled");
            }
            Stop::Memory(at) => {
                log_ln!(
                    Log::GuestError,
                    "sgi-pic1: graphics DMA: no memory answers at {at:#x}"
                );
            }
            Stop::Board(at) => {
                log_ln!(
                    Log::GuestError,
                    "sgi-pic1: graphics DMA: no board took the transfer at {at:#x}"
                );
            }
            Stop::TooLong => {
                log_ln!(
                    Log::GuestError,
                    "sgi-pic1: graphics DMA: a chain or a descriptor is too long"
                );
            }
        }
    }

    fn target(&self, adr: u32) -> Option<Target> {
        self.targets
            .borrow()
            .iter()
            .find(|t| adr.checked_sub(t.base).is_some_and(|o| o < t.size))
            .copied()
    }

    /// A GIO access nothing answered: latch the bus-error interrupt.
    fn gio_timeout(&self, _line: u32, level: u32) {
        if level != 0 {
            self.state.borrow_mut().int5 = true;
            self.update_outputs();
        }
    }

    /// Drive the bus-error interrupt and the graphics reset line.
    fn update_outputs(&self) {
        let s = self.state.borrow();
        let levels = [s.int5, s.gfx_reset()];
        drop(s);
        let mut driven = self.driven.get();
        for (i, level) in levels.into_iter().enumerate() {
            if (driven >> i & 1 != 0) != level {
                trace::trace_sgi_pic1_output(i as u32, level);
                self.outs[i].set(level);
                driven = driven & !(1 << i) | u8::from(level) << i;
            }
        }
        self.driven.set(driven);
    }

    fn enable(mr: &MemoryRegion, on: bool) {
        // SAFETY: `mr` is an initialised region owned by this device.
        unsafe { sys::memory_region_set_enabled(mr.as_mut_ptr(), on) }
    }

    /// Rebuild the bank views from the two descriptor words.
    fn remap(&self, cfg: [u32; 2]) {
        let fitted = self.fitted();
        let mut ram_base = 0;
        // SAFETY: every region touched below was initialised at realize.
        unsafe {
            sys::memory_region_transaction_begin();
        }
        for (n, bank) in self.banks.iter().enumerate() {
            let half = cfg[n / 2] >> if n % 2 == 0 { 16 } else { 0 };
            for p in &bank.piece {
                Self::enable(p, false);
            }
            let Some(w) = banks::window(half) else {
                Self::enable(&bank.view, false);
                trace::trace_sgi_pic1_bank_unmap(n as u64);
                ram_base += fitted[n];
                continue;
            };
            // SAFETY: the view is initialised and mapped in system memory.
            unsafe {
                sys::memory_region_set_address(bank.view.as_mut_ptr(), w.start);
                sys::memory_region_set_size(bank.view.as_mut_ptr(), w.len);
            }
            Self::enable(&bank.view, true);
            let mut out = [Piece::default(); MAX_PIECES];
            let count = banks::pieces(w.len, fitted[n], &mut out);
            for (p, piece) in bank.piece.iter().zip(&out[..count]) {
                // SAFETY: the piece aliases `ram`, which the bank's slice fits in.
                unsafe {
                    sys::memory_region_set_address(p.as_mut_ptr(), piece.at);
                    sys::memory_region_set_size(p.as_mut_ptr(), piece.len);
                    sys::memory_region_set_alias_offset(p.as_mut_ptr(), ram_base);
                }
                Self::enable(p, true);
            }
            trace::trace_sgi_pic1_bank_map(n as u64, w.start, w.start + w.len);
            ram_base += fitted[n];
        }
        // SAFETY: closes the transaction opened above.
        unsafe {
            sys::memory_region_transaction_commit();
        }
    }

    fn init_regions(&self) -> util::Result<()> {
        let owner: *mut qom::bindings::Object = self.upcast::<Object>().as_mut_ptr();
        let opaque = (self as *const Self).cast_mut().cast::<c_void>();
        let ram = self.ram.get();
        let fitted = self.fitted();
        ensure!(
            fitted.iter().all(|&b| matches!(b / MIB, 0 | 4 | 8 | 16 | 32)),
            "sgi-pic1: a bank is 4, 8, 16 or 32 MiB"
        );
        let total: u64 = fitted.iter().sum();
        ensure!(
            total == 0 || !ram.is_null(),
            "sgi-pic1: banks are fitted but no RAM was attached"
        );
        // SAFETY: a non-null `ram` is an initialised region (sgi_pic1_set_ram).
        ensure!(
            ram.is_null() || unsafe { sys::memory_region_size(ram) } == total,
            "sgi-pic1: the fitted banks must add up to the RAM size"
        );
        // SAFETY: the system memory region always exists.
        let system = unsafe { sys::get_system_memory() };
        let name = |s: String| std::ffi::CString::new(s).unwrap();
        // SAFETY: each region lives in `self` and is initialised exactly once.
        unsafe {
            for (n, bank) in self.banks.iter().enumerate() {
                let view = bank.view.as_mut_ptr();
                sys::memory_region_init(
                    view,
                    owner,
                    name(format!("sgi-pic1.bank{n}")).as_ptr(),
                    MAX_WINDOW,
                );
                sys::memory_region_set_enabled(view, false);
                // Where windows overlap, the lower bank answers.
                sys::memory_region_add_subregion_overlap(system, 0, view, 4 - n as i32);
                sys::memory_region_init_io(
                    bank.empty.as_mut_ptr(),
                    owner,
                    EMPTY_OPS.raw(),
                    opaque,
                    name(format!("sgi-pic1.bank{n}-empty")).as_ptr(),
                    MAX_WINDOW,
                );
                sys::memory_region_add_subregion_overlap(view, 0, bank.empty.as_mut_ptr(), -1);
                for (i, p) in bank.piece.iter().enumerate() {
                    sys::memory_region_init_alias(
                        p.as_mut_ptr(),
                        owner,
                        name(format!("sgi-pic1.bank{n}-piece{i}")).as_ptr(),
                        if ram.is_null() { system } else { ram },
                        0,
                        4 * MIB,
                    );
                    sys::memory_region_set_enabled(p.as_mut_ptr(), false);
                    sys::memory_region_add_subregion_overlap(view, 0, p.as_mut_ptr(), 0);
                }
            }
        }
        Ok(())
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        REG_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"sgi-pic1", WINDOW_SIZE);
        uninit_field_mut!(*this, state).write(Default::default());
        uninit_field_mut!(*this, outs).write(Default::default());
        uninit_field_mut!(*this, driven).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
        uninit_field_mut!(*this, saved).write(Default::default());
        uninit_field_mut!(*this, targets).write(Default::default());
        uninit_field_mut!(*this, line).write(Default::default());
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
    }

    fn realize(&self) -> util::Result<()> {
        self.init_regions()?;
        self.init_gpio_in(1, Self::gio_timeout);
        self.init_gpio_out(&self.outs);
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        self.state.borrow_mut().reset();
        let cfg = self.state.borrow().memcfg;
        self.remap(cfg);
        self.update_outputs();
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
        let loaded = Pic1::from_words(&words).ok_or(migration::InvalidError)?;
        let cfg = loaded.memcfg;
        *self.state.borrow_mut() = loaded;
        self.remap(cfg);
        // The line levels were not migrated: drive them from the state.
        self.driven.set(0);
        self.update_outputs();
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = false;
        klass.parent_class.desc = c"SGI PIC1 memory and bus controller of the R3000 Indigo".as_ptr();
    }
}

/// Register window: byte to word accesses, the byte lanes of 32-bit registers.
static REG_OPS: AttrOps<Pic1State> = AttrOpsBuilder::<Pic1State>::new()
    .read(&|s: &Pic1State, addr, size| s.read(addr, size))
    .write(&|s: &Pic1State, addr, data, size| s.write(addr, data, size))
    .valid_sizes(1, 4)
    .impl_sizes(1, 4)
    .build();

/// A bank window with no SIMMs behind it: reads zero, drops writes.
static EMPTY_OPS: AttrOps<Pic1State> = AttrOpsBuilder::<Pic1State>::new()
    .read(&|_: &Pic1State, addr, _| {
        trace::trace_sgi_pic1_empty_access(addr, false);
        Some(0)
    })
    .write(&|_: &Pic1State, addr, _, _| {
        trace::trace_sgi_pic1_empty_access(addr, true);
        true
    })
    .valid_sizes(1, 8)
    .impl_sizes(1, 4)
    .build();

qom_isa!(Pic1State: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Pic1State {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_PIC1;
}

impl ObjectImpl for Pic1State {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_PIC1: VMStateDescription<Pic1State> = VMStateDescriptionBuilder::<Pic1State>::new()
    .name(c"sgi-pic1")
    .version_id(1)
    .minimum_version_id(1)
    .pre_save(&Pic1State::pre_save)
    .post_load(&Pic1State::post_load)
    .fields(vmstate_fields! {
        vmstate_of!(Pic1State, saved),
    })
    .build();

impl DeviceImpl for Pic1State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_PIC1);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Pic1State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Pic1State {}

/// Give the controller the RAM its banks are cut from; call before realize.
///
/// # Safety
///
/// `s` must point to an unrealized PIC1 and `ram` to an initialised region
/// that outlives it.
#[no_mangle]
pub unsafe extern "C" fn sgi_pic1_set_ram(s: *const Pic1State, ram: *mut sys::MemoryRegion) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.ram.set(ram);
}

/// The transfer's view of the machine: main memory, and the boards' windows.
struct Pic1Bus<'a>(&'a Pic1State);

impl Bus for Pic1Bus<'_> {
    fn read(&mut self, phys: u64, buf: &mut [u8]) -> bool {
        dma::read(phys, buf)
    }

    fn write(&mut self, phys: u64, buf: &[u8]) -> bool {
        dma::write(phys, buf)
    }

    fn gio_write(&mut self, adr: u32, data: &[u8]) -> bool {
        let Some(t) = self.0.target(adr) else {
            return false;
        };
        // SAFETY: the board registered the callback with this opaque.
        t.ops
            .write
            .is_some_and(|f| unsafe { f(t.opaque, adr, data.as_ptr(), data.len() as u32) })
    }

    fn gio_read(&mut self, adr: u32, data: &mut [u8]) -> bool {
        let Some(t) = self.0.target(adr) else {
            return false;
        };
        // SAFETY: the board registered the callback with this opaque.
        t.ops
            .read
            .is_some_and(|f| unsafe { f(t.opaque, adr, data.as_mut_ptr(), data.len() as u32) })
    }
}

/// Register a board's GIO window with the graphics DMA; false if it is refused.
///
/// # Safety
///
/// `s` must point to a PIC1 and `ops` to a table whose callbacks stay valid
/// with `opaque` for the machine's life.
#[no_mangle]
pub unsafe extern "C" fn sgi_pic1_gdma_register_target(
    s: *const Pic1State,
    base: u32,
    size: u32,
    ops: *const SgiPic1GdmaOps,
    opaque: *mut c_void,
) -> bool {
    // SAFETY: the caller passes a valid device and table.
    let (s, ops) = unsafe { (&*s, *ops) };
    let mut targets = s.targets.borrow_mut();
    let end = u64::from(base) + u64::from(size);
    let clash = targets.iter().any(|t| {
        u64::from(base) < u64::from(t.base) + u64::from(t.size) && u64::from(t.base) < end
    });
    if size == 0 || clash || targets.len() >= MAX_TARGETS {
        return false;
    }
    targets.push(Target {
        base,
        size,
        ops,
        opaque,
    });
    true
}
