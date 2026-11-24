// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1 window of the Indigo, after docs/system/mips/sgi/hardware/hpc1.rst.
//! A window with `present` clear is an empty slot: every access bus-errors.

use std::{
    collections::HashSet,
    ffi::{c_uint, c_void, CStr},
};

use bql::prelude::*;
use common::{prelude::*, zeroable::Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{self, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};
use util::prelude::*;

use crate::{
    dsp::{self, Dsp, Release, SRAM_WORDS},
    enet_dma::EnetDma,
    scsi_dma::ScsiDma,
    state::{image_word, Image, Note, Regs, WINDOW, WORDS},
};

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
const MEMTX_ERROR: MemTxResult = 1;
/// The most distinct accesses logged, so a polling loop cannot fill the log.
const LOG_LIMIT: usize = 256;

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
        if !logged.seen.insert((off & !3, what == "write", note)) {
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

    fn read(&self, off: hwaddr, size: u32) -> Option<u32> {
        if !self.present {
            trace::trace_sgi_hpc1_empty_slot(off, false);
            return None;
        }
        if dsp::in_sram(off) {
            return Some(dsp::sram_read(&self.sram, off, size));
        }
        if Dsp::handles(off) {
            let (value, note) = self.dsp.borrow().read(off, size);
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
        if Dsp::handles(off) {
            let word0 = self.sram[0].get();
            let (who, note) = self.dsp.borrow_mut().write(off, size, value, word0);
            if who == Release::Prom {
                dsp::probe_response(&self.sram);
            }
            self.dsp_out.set(self.dsp.borrow().irq());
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
        let mut iomem = uninit_field_mut!(*this, iomem);
        // SAFETY: the device is the region's owner and opaque, and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                &HPC1_OPS.0,
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                c"sgi-hpc1".as_ptr(),
                WINDOW,
            );
        }
        uninit_field_mut!(*this, regs).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
        uninit_field_mut!(*this, scsi).write(Default::default());
        uninit_field_mut!(*this, scsi_out).write(Default::default());
        uninit_field_mut!(*this, nvram).write(Default::default());
        uninit_field_mut!(*this, enet).write(Default::default());
        uninit_field_mut!(*this, enet_out).write(Default::default());
        uninit_field_mut!(*this, dsp).write(Default::default());
        uninit_field_mut!(*this, dsp_out).write(Default::default());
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
        self.sram.iter().for_each(|w| w.set(0));
    }

    /// Drive the lines to what the loaded state says.
    fn post_load(&self, _version_id: u8) -> Result<(), migration::Infallible> {
        let (reset, run, int) = self.enet.borrow().lines();
        for (out, level) in self.enet_out.iter().zip([reset, run, int]) {
            out.set(level);
        }
        self.dsp_out.set(self.dsp.borrow().irq());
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

/// The memory API's raw ops: the builder cannot return `MEMTX_ERROR`.
struct RawOps(bindings::MemoryRegionOps);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl Sync for RawOps {}

static HPC1_OPS: RawOps = RawOps({
    let mut ops = bindings::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(hpc1_read);
    ops.write_with_attrs = Some(hpc1_write);
    ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
    // Registers are 32-bit slots, with byte and halfword lanes inside them.
    ops.valid.min_access_size = 1;
    ops.valid.max_access_size = 4;
    ops.impl_.min_access_size = 1;
    ops.impl_.max_access_size = 4;
    ops
});

unsafe extern "C" fn hpc1_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Hpc1State>() };
    match s.read(addr, size) {
        Some(v) => {
            // SAFETY: the memory core passes writable storage.
            unsafe {
                data.write(u64::from(v));
            }
            MEMTX_OK
        }
        None => MEMTX_ERROR,
    }
}

unsafe extern "C" fn hpc1_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Hpc1State>() };
    if s.write(addr, size, data as u32) {
        MEMTX_OK
    } else {
        MEMTX_ERROR
    }
}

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

/// Put the station address in the EEPROM's Ethernet address bytes.
///
/// # Safety
///
/// `s` must point to an HPC1 and `mac` to six bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_set_eaddr(s: *const Hpc1State, mac: *const u8) {
    // SAFETY: the caller passes a valid device and six bytes.
    let (s, mac) = unsafe { (&*s, &*mac.cast::<[u8; 6]>()) };
    let before = s.regs.borrow().image();
    s.regs.borrow_mut().set_eaddr(mac);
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

/// Read the station address out of the EEPROM's bytes 250 to 255.
///
/// # Safety
///
/// `s` must point to an HPC1 and `mac` to six writable bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_hpc1_get_eaddr(s: *const Hpc1State, mac: *mut u8) {
    // SAFETY: the caller passes a valid device and six bytes.
    let (s, mac) = unsafe { (&*s, &mut *mac.cast::<[u8; 6]>()) };
    *mac = s.regs.borrow().eaddr();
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
