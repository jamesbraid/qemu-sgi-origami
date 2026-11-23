// SPDX-License-Identifier: BSD-3-Clause

//! One Z85C30 as the Indigo's HPC1 wires it: sixteen bytes, one register to a
//! 32-bit slot in the byte lane at offset 3, channel B at the low addresses.

use std::{
    ffi::{c_uint, c_void, CStr},
    ptr::NonNull,
};

use bql::prelude::*;
use chardev::prelude::*;
use common::{prelude::*, zeroable::Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{self, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
};
use util::prelude::*;

use crate::state::{Scc, A, B};

::trace::include_trace!("hw_char");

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
const BLOCK: u64 = 0x10;
/// The byte lane of a register slot the controller answers in.
const LANE: hwaddr = 3;
/// Bit of `logged` for a lane other than the register's.
const LOGGED_LANE: u32 = 1 << 16;

/// Hands a chardev's callbacks the chip and the channel they belong to.
pub struct Port {
    chip: NonNull<Z85c30State>,
    channel: usize,
}

// SAFETY: `chip` is only dereferenced to a shared reference.
unsafe impl Sync for Port {}

impl Port {
    fn chip(&self) -> &Z85c30State {
        // SAFETY: the chip owns its ports and outlives its chardev handlers.
        unsafe { self.chip.as_ref() }
    }

    fn can_receive(&self) -> u32 {
        self.chip().state.borrow().rx_room(self.channel)
    }

    fn receive(&self, buf: &[u8]) {
        let chip = self.chip();
        let mut scc = chip.state.borrow_mut();
        for &byte in buf {
            scc.receive(self.channel, byte);
        }
        drop(scc);
        chip.update();
    }

    fn event(&self, _event: Event) {}
}

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct Z85c30State {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    /// Channel A's line, for the keyboard device or a serial port.
    #[property(rename = "chrA")]
    chr_a: CharFrontend,
    /// Channel B's line.
    #[property(rename = "chrB")]
    chr_b: CharFrontend,
    state: Migratable<BqlRefCell<Scc>>,
    irq: InterruptSource,
    /// The level last put on `irq`; a reset that changes nothing stays quiet.
    driven: BqlCell<bool>,
    ports: [Port; 2],
    /// Bit n: a read of register n the model lacks was logged; not migrated.
    logged: BqlCell<u32>,
}

impl Z85c30State {
    fn frontend(&self, channel: usize) -> &CharFrontend {
        if channel == A {
            &self.chr_a
        } else {
            &self.chr_b
        }
    }

    fn update(&self) {
        let level = self.state.borrow().irq();
        if level != self.driven.get() {
            trace::trace_z85c30_irq(level);
            self.driven.set(level);
            self.irq.set(level);
        }
    }

    /// Tell a chardev its receiver has room again; `before` is each
    /// channel's room ahead of the access.
    fn update_room(&self, before: [u32; 2]) {
        self.update();
        let now = self.room();
        for (channel, was) in before.into_iter().enumerate() {
            if was == 0 && now[channel] > 0 {
                self.frontend(channel).accept_input();
            }
        }
    }

    fn log_once(&self, bit: u32, what: &str, off: hwaddr) {
        if self.logged.get() & bit == 0 {
            self.logged.set(self.logged.get() | bit);
            log_ln!(Log::Unimp, "z85c30: {what} at {off:#x} is not modelled");
        }
    }

    fn room(&self) -> [u32; 2] {
        let scc = self.state.borrow();
        [scc.rx_room(B), scc.rx_room(A)]
    }

    fn read(&self, off: hwaddr) -> u8 {
        if off & 3 != LANE {
            self.log_once(LOGGED_LANE, "read", off);
            return 0;
        }
        let before = self.room();
        let result = self
            .state
            .borrow_mut()
            .read(usize::from(off & 8 != 0), off & 4 != 0);
        let value = result.unwrap_or_else(|reg| {
            self.log_once(1u32 << reg, "read of a register", off);
            0
        });
        trace::trace_z85c30_access(false, off, value);
        self.update_room(before);
        value
    }

    fn write(&self, off: hwaddr, value: u8) {
        if off & 3 != LANE {
            self.log_once(LOGGED_LANE, "write", off);
            return;
        }
        trace::trace_z85c30_access(true, off, value);
        let channel = usize::from(off & 8 != 0);
        let before = self.room();
        let sent = self.state.borrow_mut().write(channel, off & 4 != 0, value);
        if let Some(byte) = sent {
            // The chardev may call back into the receiver: no borrow is held.
            // A failed write loses the byte, as on a line with no listener.
            let _ = self.frontend(channel).write_all(&[byte]);
        }
        self.update_room(before);
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        let mut iomem = uninit_field_mut!(*this, iomem);
        // SAFETY: the device is the region's owner and opaque, and outlives it.
        unsafe {
            bindings::memory_region_init_io(
                iomem.as_mut_ptr().cast(),
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                &Z85C30_OPS.0,
                MaybeUninitField::parent_mut(&mut iomem).cast(),
                c"z85c30".as_ptr(),
                BLOCK,
            );
        }
        uninit_field_mut!(*this, state).write(Default::default());
        uninit_field_mut!(*this, irq).write(Default::default());
        uninit_field_mut!(*this, driven).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
        let chip = NonNull::new(this.as_ptr().cast_mut()).unwrap();
        uninit_field_mut!(*this, ports)
            .write([Port { chip, channel: B }, Port { chip, channel: A }]);
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
        self.init_irq(&self.irq);
    }

    fn realize(&self) -> util::Result<()> {
        for channel in [B, A] {
            self.frontend(channel).enable_handlers(
                &self.ports[channel],
                Port::can_receive,
                Port::receive,
                Port::event,
            );
        }
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        *self.state.borrow_mut() = Scc::default();
        self.update();
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::InvalidError> {
        self.update();
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = false;
        klass.parent_class.desc = c"Zilog Z85C30 serial controller of the SGI Indigo".as_ptr();
    }
}

/// The memory API's raw ops: the builder cannot return `MEMTX_ERROR`.
struct RawOps(bindings::MemoryRegionOps);

// SAFETY: the table holds only function pointers and plain numbers.
unsafe impl Sync for RawOps {}

static Z85C30_OPS: RawOps = RawOps({
    let mut ops = bindings::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(z85c30_read);
    ops.write_with_attrs = Some(z85c30_write);
    ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
    // Every shipped access is a byte; a wider one bus-errors.
    ops.valid.min_access_size = 1;
    ops.valid.max_access_size = 1;
    ops.impl_.min_access_size = 1;
    ops.impl_.max_access_size = 1;
    ops
});

unsafe extern "C" fn z85c30_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Z85c30State>() };
    // SAFETY: the memory core passes writable storage.
    unsafe {
        data.write(u64::from(s.read(addr)));
    }
    MEMTX_OK
}

unsafe extern "C" fn z85c30_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<Z85c30State>() };
    s.write(addr, data as u8);
    MEMTX_OK
}

qom_isa!(Z85c30State: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for Z85c30State {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_Z85C30;
}

impl ObjectImpl for Z85c30State {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

const VMSTATE_Z85C30: VMStateDescription<Z85c30State> =
    VMStateDescriptionBuilder::<Z85c30State>::new()
        .name(c"z85c30")
        .version_id(1)
        .minimum_version_id(1)
        .post_load(&Z85c30State::post_load)
        .fields(vmstate_fields! {
            vmstate_of!(Z85c30State, state),
        })
        .build();

impl DeviceImpl for Z85c30State {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_Z85C30);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for Z85c30State {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for Z85c30State {}
