// SPDX-License-Identifier: BSD-3-Clause

//! The Entry board on the GIO graphics slot (hardware/lg1.rst), shown on a
//! console through the shared scanout (hw/display/sgi-lg1-scanout.c).

use std::{
    collections::HashSet,
    ffi::{c_char, c_int, c_uint, c_void, CStr},
    ptr::addr_of,
};

use bql::prelude::*;
use common::prelude::*;
use hwcore::{prelude::*, QDevProp};
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{log_ln, AttrOps, AttrOpsBuilder, DeviceTimer};
use sgi_lg1_engine::{Board, Config, Unimp, FB_BYTES, HEIGHT, STATE_BYTES, WIDTH, WINDOW};
use system::{bindings::hwaddr, prelude::*};
use util::{prelude::*, timer::CLOCK_VIRTUAL};

::trace::include_trace!("hw_misc");

/// The host-data port, RWAUX1's GO alias, where the pixel DMA's lines land.
const HOST_DATA: u64 = 0x870;

/// One retrace pulse for each frame, at 60 Hz: no source gives the monitor's rate.
const RETRACE_NS: u64 = 1_000_000_000 / 60;

/// The most distinct refused accesses logged, so a polling loop cannot fill the log.
const LOG_LIMIT: usize = 256;

extern "C" {
    // hw/display/sgi-lg1-scanout.c
    fn sgi_lg1_scanout_new(
        dev: *mut c_void,
        resolve: unsafe extern "C" fn(*mut c_void, c_uint, *mut u32),
        opaque: *mut c_void,
    ) -> *mut c_void;
    fn sgi_lg1_scanout_invalidate(scanout: *mut c_void, first: c_int, count: c_int);
    fn sgi_lg1_scanout_cursor(scanout: *mut c_void, shown: bool, x: c_int, y: c_int);
}

/// A string property QEMU owns: `-device` sets it, the machine's catalogue
/// check reads it, and the board never does.
#[repr(transparent)]
pub struct StrProp(*mut c_char);

// SAFETY: qdev_prop_string is the property type of a `char *` field.
unsafe impl QDevProp for StrProp {
    const BASE_INFO: *const hwcore::bindings::PropertyInfo =
        addr_of!(hwcore::bindings::qdev_prop_string);
}

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Lg1State {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    board: BqlRefCell<Board>,
    /// `Board::save`'s image, filled just before migration. A cell per
    /// byte, because a migrated array's elements are the cells.
    snapshot: [BqlCell<u8>; STATE_BYTES],
    /// The overlay planes' image, for a section of its own.
    overlay: [BqlCell<u8>; FB_BYTES],
    scanout: BqlCell<*mut c_void>,
    logged: BqlRefCell<HashSet<(bool, Unimp)>>,
    /// Sysbus interrupts: 0 is the FIFO (a level), 1 the retrace (a pulse).
    out: [InterruptSource; 2],
    fifo_high: BqlCell<bool>,
    next_retrace: BqlCell<u64>,
    /// Fires when the FIFO interrupt falls or the next retrace is due.
    tick: DeviceTimer<Lg1State>,
    #[property(rename = "board-rev", default = 1)]
    board_rev: u32,
    #[property(rename = "monitor-type", default = 0)]
    monitor_type: u32,
    #[property(rename = "vc1-rev", default = 2)]
    vc1_rev: u32,
    /// The catalogue slot and product of the machine's graphics record.
    #[property(rename = "slot")]
    slot: StrProp,
    #[property(rename = "product")]
    product: StrProp,
}

impl Lg1State {
    fn log(&self, write: bool, what: Unimp) {
        let mut logged = self.logged.borrow_mut();
        if logged.len() < LOG_LIMIT && logged.insert((write, what)) {
            let dir = if write { "write" } else { "read" };
            log_ln!(Log::Unimp, "sgi-lg1: {dir}: {what:x?} is not modelled");
        }
    }

    /// Pass the lines the last access changed to the console.
    fn flush(&self, board: &mut Board) {
        let scanout = self.scanout.get();
        if let Some((first, count)) = board.take_dirty() {
            // SAFETY: the scanout was made at realize and lives with the device.
            unsafe {
                sgi_lg1_scanout_invalidate(scanout, first as c_int, count as c_int);
            }
        }
    }

    fn read(&self, off: hwaddr) -> u32 {
        let mut board = self.board.borrow_mut();
        board.set_time(CLOCK_VIRTUAL.get_ns());
        let (value, unimp) = board.read(off);
        if let Some(u) = unimp {
            self.log(false, u);
        }
        trace::trace_sgi_lg1_access(false, off, value);
        self.flush(&mut board);
        drop(board);
        self.refresh();
        value
    }

    fn write(&self, off: hwaddr, value: u32) {
        let mut board = self.board.borrow_mut();
        board.set_time(CLOCK_VIRTUAL.get_ns());
        trace::trace_sgi_lg1_access(true, off, value);
        if let Err(u) = board.write(off, value) {
            self.log(true, u);
        }
        self.flush(&mut board);
        drop(board);
        self.refresh();
    }

    /// One line of the memory controller's graphics DMA: the board's host-data
    /// port, four pixels to a word as a run of RWAUX1 GO accesses.
    fn dma(&self, off: u64, buf: &mut [u8], to_board: bool) -> bool {
        if off != HOST_DATA || buf.len() % 4 != 0 {
            log_ln!(
                Log::GuestError,
                "sgi-lg1: graphics DMA of {} bytes at {off:#x} refused",
                buf.len()
            );
            return false;
        }
        for chunk in buf.chunks_exact_mut(4) {
            if to_board {
                self.write(
                    off,
                    u32::from_be_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]),
                );
            } else {
                chunk.copy_from_slice(&self.read(off).to_be_bytes());
            }
        }
        true
    }

    /// Drive the FIFO level, pulse the retrace if it is due, and arm the next event.
    fn refresh(&self) {
        let now = CLOCK_VIRTUAL.get_ns();
        let mut board = self.board.borrow_mut();
        board.set_time(now);
        let (video, fall) = (board.video_on(), board.fifo_irq());
        let cursor = board.cursor_position();
        drop(board);
        let (x, y) = cursor.unwrap_or_default();
        let scanout = self.scanout.get();
        if !scanout.is_null() {
            // SAFETY: the scanout was made at realize and lives with the device.
            unsafe { sgi_lg1_scanout_cursor(scanout, cursor.is_some(), x, y) };
        }
        if self.fifo_high.get() != fall.is_some() {
            self.fifo_high.set(fall.is_some());
            self.out[0].set(fall.is_some());
        }
        if now >= self.next_retrace.get() {
            self.next_retrace.set(now + RETRACE_NS);
            if video {
                self.out[1].set(true);
                self.out[1].set(false);
            }
        }
        let next = fall.map_or_else(
            || self.next_retrace.get(),
            |f| f.min(self.next_retrace.get()),
        );
        self.tick.modify_ns(next);
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        LG1_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"sgi-lg1", WINDOW);
        uninit_field_mut!(*this, snapshot).write([const { BqlCell::new(0) }; STATE_BYTES]);
        uninit_field_mut!(*this, overlay).write([const { BqlCell::new(0) }; FB_BYTES]);
        let blank = Board::new(Self::config(0, 0, 0));
        uninit_field_mut!(*this, board).write(BqlRefCell::new(blank));
        uninit_field_mut!(*this, scanout).write(BqlCell::new(std::ptr::null_mut()));
        uninit_field_mut!(*this, logged).write(Default::default());
        uninit_field_mut!(*this, out).write(Default::default());
        uninit_field_mut!(*this, fifo_high).write(Default::default());
        uninit_field_mut!(*this, next_retrace).write(Default::default());
        // SAFETY: the device is pinned in QOM memory.
        unsafe {
            DeviceTimer::init(uninit_field_mut!(*this, tick), Self::refresh);
        }
    }

    fn config(rev: u32, monitor: u32, vc1_rev: u32) -> Config {
        Config {
            rev: rev as u8,
            monitor: monitor as u8,
            vc1_rev: vc1_rev as u8,
        }
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
        for irq in &self.out {
            self.init_irq(irq);
        }
    }

    fn realize(&self) -> util::Result<()> {
        ensure!(self.board_rev <= 7, "sgi-lg1: board-rev must be 0 to 7");
        ensure!(
            self.monitor_type <= 7,
            "sgi-lg1: monitor-type must be 0 to 7"
        );
        // Software subtracts one from the value's low three bits; 0 means no VC1.
        ensure!(
            (2..=7).contains(&self.vc1_rev),
            "sgi-lg1: vc1-rev must be 2 to 7"
        );
        let cfg = Self::config(self.board_rev, self.monitor_type, self.vc1_rev);
        self.board.borrow_mut().set_config(cfg);
        // SAFETY: the opaque is this device, which outlives its console.
        let scanout = unsafe {
            sgi_lg1_scanout_new(
                self.as_mut_ptr::<DeviceState>().cast(),
                lg1_resolve,
                std::ptr::from_ref(self).cast_mut().cast(),
            )
        };
        self.scanout.set(scanout);
        self.init_gpio_in(1, Self::graphics_reset);
        self.refresh();
        Ok(())
    }

    /// The memory controller asserting the graphics reset line clears the board.
    fn graphics_reset(&self, _line: u32, level: u32) {
        if level != 0 {
            let mut board = self.board.borrow_mut();
            board.reset();
            self.flush(&mut board);
            drop(board);
            self.refresh();
        }
    }

    fn reset_hold(&self, _type: ResetType) {
        let mut board = self.board.borrow_mut();
        board.reset();
        self.flush(&mut board);
        drop(board);
        self.refresh();
    }

    fn pre_save(&self) -> Result<(), migration::Infallible> {
        let mut image = vec![0; STATE_BYTES];
        let board = self.board.borrow();
        board.save(&mut image);
        let fill = |cells: &[BqlCell<u8>], bytes: &[u8]| {
            cells.iter().zip(bytes).for_each(|(cell, &b)| cell.set(b));
        };
        fill(&self.snapshot, &image);
        fill(&self.overlay, board.overlay());
        Ok(())
    }

    /// A saved state without the overlay section has nothing in those planes.
    fn pre_load(&self) -> Result<(), migration::Infallible> {
        self.overlay.iter().for_each(|cell| cell.set(0));
        Ok(())
    }

    fn is_overlay_needed(&self) -> bool {
        self.overlay.iter().any(|cell| cell.get() != 0)
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        let mut board = self.board.borrow_mut();
        let image: Vec<u8> = self.snapshot.iter().map(BqlCell::get).collect();
        let loaded = board.load(&image);
        board.load_overlay(self.overlay.iter().map(BqlCell::get));
        self.flush(&mut board);
        drop(board);
        self.refresh();
        if let Err(why) = loaded {
            log_ln!(
                Log::GuestError,
                "sgi-lg1: refusing the migrated state: {why}"
            );
            return Err(migration::InvalidError);
        }
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = true;
        klass.parent_class.desc = c"SGI Indigo Entry (LG1) graphics board".as_ptr();
    }
}

/// One display line of the console, called from its update.
unsafe extern "C" fn lg1_resolve(opaque: *mut c_void, line: c_uint, dst: *mut u32) {
    // SAFETY: the opaque is the device, and the scanout passes a line of WIDTH pixels.
    let (s, out) = unsafe {
        (
            &*opaque.cast::<Lg1State>(),
            std::slice::from_raw_parts_mut(dst, WIDTH),
        )
    };
    s.board
        .borrow()
        .resolve_row((line as usize).min(HEIGHT), out);
}

/// 32-bit big-endian accesses only: shipped software never touches the board
/// with another width.
static LG1_OPS: AttrOps<Lg1State> = AttrOpsBuilder::<Lg1State>::new()
    .read(&|s: &Lg1State, addr, _| Some(u64::from(s.read(addr))))
    .write(&|s: &Lg1State, addr, data, _| {
        s.write(addr, data as u32);
        true
    })
    .valid_sizes(4, 4)
    .impl_sizes(4, 4)
    .build();

qom_isa!(Lg1State: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Lg1State {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_LG1;
}

impl ObjectImpl for Lg1State {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_SGI_LG1_OVERLAY: VMStateDescription<Lg1State> =
    VMStateDescriptionBuilder::<Lg1State>::new()
        .name(c"sgi-lg1/overlay")
        .version_id(1)
        .minimum_version_id(1)
        .needed(&Lg1State::is_overlay_needed)
        .fields(vmstate_fields! {
            vmstate_of!(Lg1State, overlay),
        })
        .build();

const VMSTATE_SGI_LG1: VMStateDescription<Lg1State> = VMStateDescriptionBuilder::<Lg1State>::new()
    .name(c"sgi-lg1")
    .version_id(1)
    .minimum_version_id(1)
    .pre_load(&Lg1State::pre_load)
    .pre_save(&Lg1State::pre_save)
    .post_load(&Lg1State::post_load)
    .fields(vmstate_fields! {
        vmstate_of!(Lg1State, snapshot),
    })
    .subsections(vmstate_subsections!(VMSTATE_SGI_LG1_OVERLAY))
    .build();

impl DeviceImpl for Lg1State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_SGI_LG1);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Lg1State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Lg1State {}

/// One line of the MC's graphics DMA at @off; false if the board does not answer.
///
/// # Safety
///
/// `dev` must point to an Entry board and `data` to `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_lg1_gdma(
    dev: *const Lg1State,
    off: u32,
    data: *mut u8,
    len: u32,
    to_board: bool,
) -> bool {
    // SAFETY: the caller passes a valid device and buffer.
    let (dev, buf) = unsafe { (&*dev, std::slice::from_raw_parts_mut(data, len as usize)) };
    dev.dma(u64::from(off), buf, to_board)
}
