// SPDX-License-Identifier: BSD-3-Clause

//! The Entry board on the GIO graphics slot (hardware/lg1.rst), shown on a
//! console through the shared scanout (hw/display/sgi-lg1-scanout.c).

use std::{
    collections::HashSet,
    ffi::{c_int, c_uint, c_void, CStr},
};

use bql::prelude::*;
use common::{prelude::*, zeroable::Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_lg1_engine::{Board, Config, Unimp, HEIGHT, STATE_BYTES, WIDTH, WINDOW};
use system::{
    bindings::{self, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};
use util::prelude::*;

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
    scanout: BqlCell<*mut c_void>,
    logged: BqlRefCell<HashSet<(bool, Unimp)>>,
    #[property(rename = "board-rev", default = 1)]
    board_rev: u32,
    #[property(rename = "monitor-type", default = 0)]
    monitor_type: u32,
    #[property(rename = "vc1-rev", default = 2)]
    vc1_rev: u32,
    /// False sets the "no video board" bit the clock port reports.
    #[property(rename = "video-board", default = true)]
    video_board: bool,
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
        let (value, unimp) = board.read(off);
        if let Some(u) = unimp {
            self.log(false, u);
        }
        trace::trace_sgi_lg1_access(false, off, value);
        self.flush(&mut board);
        value
    }

    fn write(&self, off: hwaddr, value: u32) {
        let mut board = self.board.borrow_mut();
        trace::trace_sgi_lg1_access(true, off, value);
        if let Err(u) = board.write(off, value) {
            self.log(true, u);
        }
        self.flush(&mut board);
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        let mut iomem = uninit_field_mut!(*this, iomem);
        // SAFETY: the device is the region's owner and opaque, and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                &LG1_OPS.0,
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                c"sgi-lg1".as_ptr(),
                WINDOW,
            );
        }
        uninit_field_mut!(*this, snapshot).write([const { BqlCell::new(0) }; STATE_BYTES]);
        uninit_field_mut!(*this, board)
            .write(BqlRefCell::new(Board::new(Self::config(0, 0, 0, true))));
        uninit_field_mut!(*this, scanout).write(BqlCell::new(std::ptr::null_mut()));
        uninit_field_mut!(*this, logged).write(Default::default());
    }

    fn config(rev: u32, monitor: u32, vc1_rev: u32, video_board: bool) -> Config {
        Config {
            rev: rev as u8,
            monitor: monitor as u8,
            video_board,
            vc1_rev: vc1_rev as u8,
        }
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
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
        let cfg = Self::config(
            self.board_rev,
            self.monitor_type,
            self.vc1_rev,
            self.video_board,
        );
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
        Ok(())
    }

    /// The memory controller asserting the graphics reset line clears the board.
    fn graphics_reset(&self, _line: u32, level: u32) {
        if level != 0 {
            let mut board = self.board.borrow_mut();
            board.reset();
            self.flush(&mut board);
        }
    }

    fn reset_hold(&self, _type: ResetType) {
        let mut board = self.board.borrow_mut();
        board.reset();
        self.flush(&mut board);
    }

    fn pre_save(&self) -> Result<(), migration::Infallible> {
        let mut image = vec![0; STATE_BYTES];
        self.board.borrow().save(&mut image);
        self.snapshot
            .iter()
            .zip(&image)
            .for_each(|(cell, &b)| cell.set(b));
        Ok(())
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        let mut board = self.board.borrow_mut();
        let image: Vec<u8> = self.snapshot.iter().map(BqlCell::get).collect();
        let loaded = board.load(&image);
        self.flush(&mut board);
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

/// The memory API's raw ops, in 32-bit big-endian accesses only: shipped
/// software never touches the board with another width.
struct RawOps(bindings::MemoryRegionOps);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl Sync for RawOps {}

static LG1_OPS: RawOps = RawOps({
    let mut ops = bindings::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(lg1_read);
    ops.write_with_attrs = Some(lg1_write);
    ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
    ops.valid.min_access_size = 4;
    ops.valid.max_access_size = 4;
    ops.impl_.min_access_size = 4;
    ops.impl_.max_access_size = 4;
    ops
});

unsafe extern "C" fn lg1_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Lg1State>() };
    // SAFETY: the memory core passes writable storage.
    unsafe {
        data.write(u64::from(s.read(addr)));
    }
    MEMTX_OK
}

unsafe extern "C" fn lg1_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Lg1State>() };
    s.write(addr, data as u32);
    MEMTX_OK
}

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

const VMSTATE_SGI_LG1: VMStateDescription<Lg1State> = VMStateDescriptionBuilder::<Lg1State>::new()
    .name(c"sgi-lg1")
    .version_id(1)
    .minimum_version_id(1)
    .pre_save(&Lg1State::pre_save)
    .post_load(&Lg1State::post_load)
    .fields(vmstate_fields! {
        vmstate_of!(Lg1State, snapshot),
    })
    .build();

impl DeviceImpl for Lg1State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_SGI_LG1);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Lg1State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Lg1State {}
