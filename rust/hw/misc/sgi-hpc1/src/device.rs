// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1 window of the Indigo, after docs/system/mips/sgi/hardware/hpc1.rst.
//! A window with `present` clear is an empty slot: every access bus-errors.

use std::{
    collections::HashSet,
    ffi::{c_uint, c_void, CStr},
    sync::atomic::{AtomicBool, Ordering},
};

use bql::prelude::*;
use common::prelude::*;
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{log_ln, AttrOps, AttrOpsBuilder};
use system::{bindings::hwaddr, prelude::*};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

use crate::{
    dsp::{self, Dsp, Release, SRAM_WORDS},
    enet_dma::EnetDma,
    regs::{dsp_counter, dsp_dma_count, endian},
    scsi_dma::ScsiDma,
    state::{image_word, lane, Image, Note, Regs, WINDOW, WORDS},
};

::trace::include_trace!("hw_misc");

/// The most distinct accesses logged, so a polling loop cannot fill the log.
const LOG_LIMIT: usize = 256;

/// Whether a DSP transfer that wrapped past the DSP memory has been logged.
static DMA_WRAP_LOGGED: AtomicBool = AtomicBool::new(false);

/// The counter's period in picoseconds: the GIO clock, 33.3 MHz with no
/// graphics board or one LG1 and 25 MHz with two LG1s. A GR1's is not modelled.
const COUNTER_PS: u128 = 30030;
const COUNTER_SLOW_PS: u128 = 40000;

/// The host offset of the DSP's register @reg, which it addresses from
/// y:$ffe0 in steps of one.
fn dsp_offset(reg: u32) -> hwaddr {
    dsp_dma_count::OFFSET + 4 * hwaddr::from(reg)
}

/// The machine's hook for a word the guest programmed into the EEPROM.
#[derive(Clone, Copy)]
struct NvramSink {
    write: unsafe extern "C" fn(*mut c_void, c_uint, u16),
    opaque: *mut c_void,
}

/// Each refused access is logged once per word, direction and cause.
#[derive(Default)]
struct Logged {
    seen: HashSet<(u64, bool, Note)>,
    silenced: bool,
}

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Hpc1State {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    regs: Migratable<BqlRefCell<Regs>>,
    logged: BqlRefCell<Logged>,
    scsi: Migratable<BqlRefCell<ScsiDma>>,
    /// Sysbus interrupts: 0 holds the SCSI chip in reset, 1 says its DMA runs.
    scsi_out: [InterruptSource; 2],
    /// Where programmed EEPROM words are persisted, once the machine says.
    nvram: BqlCell<Option<NvramSink>>,
    enet: Migratable<BqlRefCell<EnetDma>>,
    /// Sysbus interrupts, after the SCSI two: 2 holds the Ethernet chip in
    /// reset, 3 says its transmit channel runs, 4 is the channel's interrupt.
    enet_out: [InterruptSource; 3],
    dsp: Migratable<BqlRefCell<Dsp>>,
    /// Sysbus interrupt 5, after the Ethernet three: the DSP's interrupt.
    dsp_out: InterruptSource,
    /// Sysbus interrupt 6: high while the DSP is held in reset.
    dsp_reset: InterruptSource,
    /// Sysbus interrupt 7: the DSP's IRQA input, high while one of its
    /// enabled status bits is set.
    dsp_irqa: InterruptSource,
    /// Sysbus interrupt 8: pulsed when a host access changes what the DSP can
    /// poll, so a DSP waiting without an interrupt gets another turn.
    dsp_wake: InterruptSource,
    /// Sysbus interrupt 9: pulsed by a store to a register this HPC1 lacks.
    absent_out: InterruptSource,
    /// A DSP core runs the DSP's program, so the model's stand-in replies
    /// stay silent.
    dsp_core: BqlCell<bool>,
    /// A pre-1.5 HPC1, the R3000 board's: it has no endian register.
    pre_1_5: BqlCell<bool>,
    slow_gio_clock: BqlCell<bool>,
    /// The DSP memory: 24-bit words in 32-bit slots.
    sram: [BqlCell<u32>; SRAM_WORDS],
    /// False for a slot with no controller in it.
    #[property(default = true)]
    present: bool,
    /// The strap the board revision word reads; the word is active low.
    #[property(rename = "board-rev", default = 0)]
    board_rev: u32,
}

impl Hpc1State {
    fn log(&self, what: &str, off: hwaddr, note: Option<Note>) {
        let Some(note) = note else { return };
        let kind = match note {
            Note::ReadOnly | Note::ReservedBits => Log::GuestError,
            Note::Unimplemented | Note::EepromOp(_) => Log::Unimp,
        };
        let mut logged = self.logged.borrow_mut();
        if !logged
            .seen
            .insert((off & !3, what.ends_with("write"), note))
        {
            return;
        }
        if logged.seen.len() > LOG_LIMIT {
            if !logged.silenced {
                logged.silenced = true;
                log_ln!(kind, "sgi-hpc1: further refused accesses are not logged");
            }
            return;
        }
        log_ln!(kind, "sgi-hpc1: {what} at {off:#x}: {note:x?}");
    }

    /// Drive the DSP's two interrupt lines from its status registers. Never
    /// call it with a borrow of `dsp` held: the DSP's input may run the DSP.
    fn dsp_lines(&self) {
        let (host, irqa) = {
            let dsp = self.dsp.borrow();
            (dsp.irq(self.dsp_core.get()), dsp.irqa())
        };
        self.dsp_out.set(host);
        self.dsp_irqa.set(irqa);
    }

    /// Like `dsp_lines`, for a host access: the DSP may be polling what it
    /// changed.
    fn dsp_host_access(&self) {
        self.dsp_lines();
        self.dsp_wake.pulse();
    }

    fn dsp_reg_read(&self, reg: u32) -> u32 {
        let (value, note) = self.dsp.borrow_mut().dsp_read(reg);
        self.dsp_lines();
        self.log("DSP read", dsp_offset(reg), note);
        value
    }

    fn dsp_reg_write(&self, reg: u32, value: u32) {
        let (transfer, note) = self.dsp.borrow_mut().dsp_write(reg, value);
        if let Some(t) = transfer {
            let little = self.regs.borrow().dsp_little();
            trace::trace_sgi_hpc1_dsp_dma(t.to_dsp, t.gio, t.first, t.count);
            if t.first as usize + t.count as usize > dsp::SRAM_WORDS
                && !DMA_WRAP_LOGGED.swap(true, Ordering::Relaxed)
            {
                log_ln!(
                    Log::GuestError,
                    "sgi-hpc1: DSP DMA runs past the DSP memory and wraps to its start"
                );
            }
            if let Err(why) = dsp::transfer(&self.sram, &t, little) {
                log_ln!(Log::GuestError, "sgi-hpc1: DSP DMA: {why}");
            }
            self.dsp.borrow_mut().end_of_dma();
        }
        self.dsp_lines();
        self.log("DSP write", dsp_offset(reg), note);
    }

    /// Run @f on the SCSI channel, then drive its lines from what changed.
    fn scsi_edit<R>(&self, f: impl FnOnce(&mut ScsiDma) -> R) -> R {
        let before = self.scsi.borrow().lines();
        let result = f(&mut self.scsi.borrow_mut());
        let after = self.scsi.borrow().lines();
        for (n, (was, now)) in [(before.0, after.0), (before.1, after.1)]
            .into_iter()
            .enumerate()
        {
            if was != now {
                self.scsi_out[n].set(now);
            }
        }
        result
    }

    /// Run @f on the Ethernet channels, then drive their lines from what changed.
    fn enet_edit<R>(&self, f: impl FnOnce(&mut EnetDma) -> R) -> R {
        let before = self.enet.borrow().lines();
        let result = f(&mut self.enet.borrow_mut());
        let after = self.enet.borrow().lines();
        for (n, (was, now)) in [
            (before.0, after.0),
            (before.1, after.1),
            (before.2, after.2),
        ]
        .into_iter()
        .enumerate()
        {
            if was != now {
                self.enet_out[n].set(now);
            }
        }
        result
    }

    /// Hand every EEPROM word that differs from @before, or all of them for
    /// None, to the machine.
    fn persist(&self, before: Option<&Image>) {
        let Some(sink) = self.nvram.get() else {
            return;
        };
        let after = self.regs.borrow().image();
        for addr in 0..WORDS {
            if before.is_none_or(|b| image_word(b, addr) != image_word(&after, addr)) {
                // SAFETY: the machine gave a hook that takes its own opaque.
                unsafe { (sink.write)(sink.opaque, addr as c_uint, image_word(&after, addr)) }
            }
        }
    }

    /// The pre-1.5 part's 24-bit counter at +0x194: virtual time in GIO clocks,
    /// so a reset does not restart it and migration needs nothing from it.
    fn counter(&self) -> u32 {
        let ps = if self.slow_gio_clock.get() {
            COUNTER_SLOW_PS
        } else {
            COUNTER_PS
        };

        (u128::from(CLOCK_VIRTUAL.get_ns()) * 1000 / ps) as u32 & 0xff_ffff
    }

    fn read(&self, off: hwaddr, size: u32) -> Option<u32> {
        if !self.present {
            trace::trace_sgi_hpc1_empty_slot(off, false);
            return None;
        }
        if self.pre_1_5.get() && off & !3 == dsp_counter::OFFSET {
            let (mask, shift) = lane(off, size);
            let value = (self.counter() & mask) >> shift;
            trace::trace_sgi_hpc1_access(false, off, size, value);
            return Some(value);
        }
        if dsp::in_sram(off) {
            return Some(dsp::sram_read(&self.sram, off, size));
        }
        if Dsp::handles(off) {
            let core = self.dsp_core.get();
            let (value, note) = self.dsp.borrow_mut().read(off, size, core);
            if core {
                self.dsp_host_access();
            }
            trace::trace_sgi_hpc1_access(false, off, size, value);
            self.log("read", off, note);
            return Some(value);
        }
        if ScsiDma::handles(off) {
            return Some(self.scsi.borrow().read(off, size));
        }
        if EnetDma::handles(off) {
            return Some(self.enet.borrow().read(off, size));
        }
        let (value, note) = self.regs.borrow().read(off, size, self.board_rev);
        trace::trace_sgi_hpc1_access(false, off, size, value);
        self.log("read", off, note);
        Some(value)
    }

    fn write(&self, off: hwaddr, size: u32, value: u32) -> bool {
        if !self.present {
            trace::trace_sgi_hpc1_empty_slot(off, true);
            return false;
        }
        trace::trace_sgi_hpc1_access(true, off, size, value);
        if dsp::in_sram(off) {
            dsp::sram_write(&self.sram, off, size, value);
            return true;
        }
        if self.pre_1_5.get() && off & !3 == endian::OFFSET {
            self.absent_out.pulse();
            self.log("write", off, Some(Note::Unimplemented));
            return true;
        }
        if Dsp::handles(off) {
            let word0 = self.sram[0].get();
            let core = self.dsp_core.get();
            let (who, note) = self.dsp.borrow_mut().write(off, size, value, word0, core);
            if who == Release::Prom && !core {
                dsp::probe_response(&self.sram);
            }
            self.dsp_host_access();
            // The line's handler may run the DSP, so let go of the borrow first.
            let held = self.dsp.borrow().held();
            self.dsp_reset.set(held);
            self.log("write", off, note);
            return true;
        }
        if ScsiDma::handles(off) {
            let little = self.regs.borrow().scsi_little();
            if let Some(why) = self.scsi_edit(|d| d.write(off, size, value, little)) {
                log_ln!(Log::GuestError, "sgi-hpc1: SCSI channel at {off:#x}: {why}");
            }
            return true;
        }
        if EnetDma::handles(off) {
            self.enet_edit(|d| d.write(off, size, value));
            return true;
        }
        let mut regs = self.regs.borrow_mut();
        let led = regs.led();
        let before = regs.image();
        let note = regs.write(off, size, value);
        if regs.led() != led {
            trace::trace_sgi_hpc1_led(regs.led());
        }
        drop(regs);
        self.persist(Some(&before));
        self.log("write", off, note);
        true
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        HPC1_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"sgi-hpc1", WINDOW);
        uninit_field_mut!(*this, regs).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
        uninit_field_mut!(*this, scsi).write(Default::default());
        uninit_field_mut!(*this, scsi_out).write(Default::default());
        uninit_field_mut!(*this, nvram).write(Default::default());
        uninit_field_mut!(*this, enet).write(Default::default());
        uninit_field_mut!(*this, enet_out).write(Default::default());
        uninit_field_mut!(*this, dsp).write(Default::default());
        uninit_field_mut!(*this, dsp_out).write(Default::default());
        uninit_field_mut!(*this, dsp_reset).write(Default::default());
        uninit_field_mut!(*this, dsp_irqa).write(Default::default());
        uninit_field_mut!(*this, dsp_wake).write(Default::default());
        uninit_field_mut!(*this, absent_out).write(Default::default());
        uninit_field_mut!(*this, dsp_core).write(Default::default());
        uninit_field_mut!(*this, pre_1_5).write(Default::default());
        uninit_field_mut!(*this, slow_gio_clock).write(Default::default());
        uninit_field_mut!(*this, sram).write([const { BqlCell::new(0) }; SRAM_WORDS]);
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
        for irq in &self.scsi_out {
            self.init_irq(irq);
        }
        for irq in &self.enet_out {
            self.init_irq(irq);
        }
        self.init_irq(&self.dsp_out);
        self.init_irq(&self.dsp_reset);
        self.init_irq(&self.dsp_irqa);
        self.init_irq(&self.dsp_wake);
        self.init_irq(&self.absent_out);
    }

    fn realize(&self) -> util::Result<()> {
        ensure!(self.board_rev <= 7, "sgi-hpc1: board-rev must be 0 to 7");
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        self.regs.borrow_mut().reset();
        self.scsi_edit(ScsiDma::reset);
        self.enet_edit(EnetDma::reset);
        self.dsp.borrow_mut().reset();
        self.dsp_out.set(false);
        self.dsp_reset.set(false);
        self.dsp_irqa.set(false);
        self.sram.iter().for_each(|w| w.set(0));
    }

    /// Drive the lines to what the loaded state says.
    fn post_load(&self, _version_id: u8) -> Result<(), migration::Infallible> {
        let (reset, run, int) = self.enet.borrow().lines();
        for (out, level) in self.enet_out.iter().zip([reset, run, int]) {
            out.set(level);
        }
        self.dsp_lines();
        let held = self.dsp.borrow().held();
        self.dsp_reset.set(held);
        // The store must agree with the EEPROM that came across.
        self.persist(None);
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = false;
        klass.parent_class.desc = c"SGI HPC1 peripheral controller of the Indigo".as_ptr();
    }
}

// Registers are 32-bit slots, with byte and halfword lanes inside them.
static HPC1_OPS: AttrOps<Hpc1State> = AttrOpsBuilder::<Hpc1State>::new()
    .read(&|s: &Hpc1State, addr, size| s.read(addr, size).map(u64::from))
    .write(&|s: &Hpc1State, addr, data, size| s.write(addr, size, data as u32))
    .valid_sizes(1, 4)
    .impl_sizes(1, 4)
    .build();

/// Move up to `len` bytes of the SCSI chip's data through the channel and
/// return how many moved; fewer means the channel stopped.
///
/// # Safety
///
/// `s` must point to an HPC1 and `buf` to `len` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_scsi_dma(
    s: *const Hpc1State,
    buf: *mut u8,
    len: u32,
    to_memory: bool,
) -> u32 {
    // SAFETY: the caller passes a valid device and buffer.
    let (s, buf) = unsafe { (&*s, std::slice::from_raw_parts_mut(buf, len as usize)) };
    let little = s.regs.borrow().scsi_little();
    let (moved, note) = s.scsi_edit(|d| d.transfer(little, buf, to_memory));
    if let Some(why) = note {
        log_ln!(Log::GuestError, "sgi-hpc1: SCSI DMA: {why}");
    }
    moved as u32
}

/// Gather the next frame the transmit channel holds into `buf` and return its
/// length; 0 when the channel has stopped.
///
/// # Safety
///
/// `s` must point to an HPC1 and `buf` to `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_enet_tx_fetch(
    s: *const Hpc1State,
    buf: *mut u8,
    cap: u32,
) -> u32 {
    // SAFETY: the caller passes a valid device and buffer.
    let (s, buf) = unsafe { (&*s, std::slice::from_raw_parts_mut(buf, cap as usize)) };
    let little = s.regs.borrow().enet_little();
    let (len, note) = s.enet_edit(|d| d.tx_fetch(little, buf));
    if let Some(why) = note {
        log_ln!(Log::GuestError, "sgi-hpc1: Ethernet DMA: {why}");
    }
    len as u32
}

/// Record the chip's status for the frame just sent.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_enet_tx_done(s: *const Hpc1State, status: u8, interrupt: bool) {
    // SAFETY: the caller passes a valid device.
    let s = unsafe { &*s };
    s.enet_edit(|d| d.tx_done(status, interrupt));
}

/// Put a received frame and the chip's status into the receive chain; false
/// when it was dropped.
///
/// # Safety
///
/// `s` must point to an HPC1 and `frame` to `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_enet_rx(
    s: *const Hpc1State,
    frame: *const u8,
    len: u32,
    status: u8,
    interrupt: bool,
) -> bool {
    // SAFETY: the caller passes a valid device and frame.
    let (s, frame) = unsafe { (&*s, std::slice::from_raw_parts(frame, len as usize)) };
    let little = s.regs.borrow().enet_little();
    let (taken, note) = s.enet_edit(|d| d.rx(little, frame, status, interrupt));
    if let Some(why) = note {
        log_ln!(Log::GuestError, "sgi-hpc1: Ethernet DMA: {why}");
    }
    taken
}

/// Program EEPROM word @word as the machine does when it seeds the part.
///
/// # Safety
///
/// `s` must point to an HPC1; `word` is checked against the part's size.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_set_nvram_word(s: *const Hpc1State, word: c_uint, value: u16) {
    // SAFETY: the caller passes a valid device.
    let s = unsafe { &*s };
    assert!((word as usize) < WORDS);
    let before = s.regs.borrow().image();
    s.regs.borrow_mut().set_word(word as usize, value);
    s.persist(Some(&before));
}

/// Replace the EEPROM with the 256 bytes of the machine's store.
///
/// # Safety
///
/// `s` must point to an HPC1 and `bytes` to 256 bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_load_nvram(s: *const Hpc1State, bytes: *const u8) {
    // SAFETY: the caller passes a valid device and 256 bytes.
    let (s, bytes) = unsafe { (&*s, &*bytes.cast::<[u8; 2 * WORDS]>()) };
    s.regs.borrow_mut().load_nvram(bytes);
}

/// Give the EEPROM a hook that persists each word the guest programs.
///
/// # Safety
///
/// `s` must point to an HPC1 and `write` must accept `opaque` for as long as
/// the device lives.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_set_nvram_writer(
    s: *const Hpc1State,
    write: unsafe extern "C" fn(*mut c_void, c_uint, u16),
    opaque: *mut c_void,
) {
    // SAFETY: the caller passes a valid device.
    let s = unsafe { &*s };
    s.nvram.set(Some(NvramSink { write, opaque }));
}

/// Hand the persistence hook every EEPROM word.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_flush_nvram(s: *const Hpc1State) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.persist(None);
}

/// EEPROM word @word.
///
/// # Safety
///
/// `s` must point to an HPC1; `word` is checked against the part's size.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_nvram_word(s: *const Hpc1State, word: c_uint) -> u16 {
    // SAFETY: the caller passes a valid device.
    let s = unsafe { &*s };
    assert!((word as usize) < WORDS);
    s.regs.borrow().word(word as usize)
}

/// Tell the controller a DSP core runs the program, so the stand-in replies stop.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_dsp_attach(s: *const Hpc1State) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.dsp_core.set(true);
}

/// Make this a pre-1.5 HPC1: no endian register, and +0x194 counts.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_set_pre_1_5(s: *const Hpc1State) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.pre_1_5.set(true);
}

/// Run the pre-1.5 counter's GIO clock at 25 MHz when `slow`, else 33.3 MHz.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_set_slow_gio_clock(s: *const Hpc1State, slow: bool) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.slow_gio_clock.set(slow);
}

/// The 24 bits of DSP memory word `word` (0 to 32767).
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_dsp_sram_load(s: *const Hpc1State, word: u32) -> u32 {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.sram[word as usize % SRAM_WORDS].get()
}

/// Store the low 24 bits of `value` in DSP memory word `word` (0 to 32767).
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_dsp_sram_store(s: *const Hpc1State, word: u32, value: u32) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.sram[word as usize % SRAM_WORDS].set(value & dsp::WORD_MASK);
}

/// Read the DSP's register @reg (0 to 13), as the DSP sees y:$ffe0 + @reg;
/// the DSP model answers the counter at 5 itself.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_dsp_reg_read(s: *const Hpc1State, reg: u32) -> u32 {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.dsp_reg_read(reg)
}

/// Store to the DSP's register @reg; a control store with the go bit moves
/// the DMA's words before it returns.
///
/// # Safety
///
/// `s` must point to an HPC1.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_dsp_reg_write(s: *const Hpc1State, reg: u32, value: u32) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.dsp_reg_write(reg, value);
}

qom_isa!(Hpc1State: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Hpc1State {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_HPC1;
}

impl ObjectImpl for Hpc1State {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_SGI_HPC1: VMStateDescription<Hpc1State> =
    VMStateDescriptionBuilder::<Hpc1State>::new()
        .name(c"sgi-hpc1")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(Hpc1State, regs),
            vmstate_of!(Hpc1State, scsi),
            vmstate_of!(Hpc1State, enet),
            vmstate_of!(Hpc1State, dsp),
            vmstate_of!(Hpc1State, sram),
        })
        .post_load(&Hpc1State::post_load)
        .build();

impl DeviceImpl for Hpc1State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_SGI_HPC1);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Hpc1State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Hpc1State {}
