// SPDX-License-Identifier: BSD-3-Clause

//! One Z85C30 as the Indigo's HPC1 wires it: sixteen bytes, one register to a
//! 32-bit slot in the byte lane at offset 3, channel B at the low addresses.

use std::ffi::CStr;

use bql::prelude::*;
use chardev::prelude::*;
use common::prelude::*;
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_dev_common::{log_ln, AttrOps, AttrOpsBuilder, BackRef};
use system::{bindings::hwaddr, prelude::*};
use util::prelude::*;

use crate::state::{Scc, A, B};

::trace::include_trace!("hw_char");

const BLOCK: u64 = 0x10;
/// The byte lane of a register slot the controller answers in.
const LANE: hwaddr = 3;
/// Bit of `logged` for a lane other than the register's.
const LOGGED_LANE: u32 = 1 << 16;

/// Hands a chardev's callbacks the chip and the channel they belong to.
pub struct Port {
    chip: BackRef<Z85c30State>,
    channel: usize,
}

impl Port {
    fn chip(&self) -> &Z85c30State {
        self.chip.get()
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
        Z85C30_OPS.init_io(&mut uninit_field_mut!(*this, iomem), c"z85c30", BLOCK);
        uninit_field_mut!(*this, state).write(Default::default());
        uninit_field_mut!(*this, irq).write(Default::default());
        uninit_field_mut!(*this, driven).write(Default::default());
        uninit_field_mut!(*this, logged).write(Default::default());
        let chip = this.as_ptr();
        // SAFETY: the chip owns its ports and outlives its chardev handlers.
        let port = |channel| Port {
            chip: unsafe { BackRef::new(chip) },
            channel,
        };
        uninit_field_mut!(*this, ports).write([port(B), port(A)]);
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

// Every shipped access is a byte; a wider one bus-errors.
static Z85C30_OPS: AttrOps<Z85c30State> = AttrOpsBuilder::<Z85c30State>::new()
    .read(&|s: &Z85c30State, addr, _| Some(u64::from(s.read(addr))))
    .write(&|s: &Z85c30State, addr, data, _| {
        s.write(addr, data as u8);
        true
    })
    .valid_sizes(1, 1)
    .impl_sizes(1, 1)
    .build();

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
