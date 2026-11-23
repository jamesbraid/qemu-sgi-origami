// SPDX-License-Identifier: BSD-3-Clause

use std::{
    ffi::{c_char, c_void, CStr},
    fs::File,
    io::Write,
    mem::offset_of,
    ptr::{addr_of, NonNull},
};

use bql::prelude::*;
use common::{prelude::*, Opaque, Zeroable};
use hwcore::{bindings::Property, prelude::*, DevicePropertiesImpl, QDevProp};
use migration::{self, prelude::*};
use qom::prelude::*;
use sgi_cobalt_engine::{fault::Fault, Engine, LogKind, Memory, STATE_WORDS, WINDOW_SIZE};
use system::{
    bindings::{
        address_space_destroy, address_space_init, address_space_rw, AddressSpace, MemTxResult,
        MemoryRegion as CMemoryRegion,
    },
    prelude::*,
    MEMTXATTRS_UNSPECIFIED,
};
use util::prelude::*;

const APERTURE_SIZE: u64 = 16 << 20;
/// The `MemTxResult` of a transaction that worked; the bindings do not
/// export it.
const MEMTX_OK: MemTxResult = 0;

/// The `dma-memory` link; QOM fills it in before realize.
#[repr(transparent)]
struct DmaLink(*mut CMemoryRegion);

// SAFETY: only read, under the BQL, after the link has been set.
unsafe impl Sync for DmaLink {}

/// The `trace` property, a C string or null.
#[repr(transparent)]
struct TracePath(*mut c_char);

// SAFETY: only read, under the BQL, once, at realize.
unsafe impl Sync for TracePath {}

/// An address space over the link: the engine's view of guest memory;
/// zeroed (and so empty) until realize.
#[repr(transparent)]
struct DmaSpace(Opaque<AddressSpace>);

// SAFETY: only used under the BQL.
unsafe impl Sync for DmaSpace {}

impl DmaSpace {
    fn init(&self, root: NonNull<CMemoryRegion>) {
        // SAFETY: `root` is kept alive by the link property; the name is copied.
        unsafe {
            address_space_init(
                self.0.as_mut_ptr(),
                root.as_ptr(),
                c"sgi-cobalt-engine.dma".as_ptr(),
            );
        }
    }

    fn access(&self, addr: u64, buf: *mut c_void, len: usize, write: bool) -> bool {
        // SAFETY: only called once `init` has run, with a buffer of `len`.
        unsafe {
            address_space_rw(
                self.0.as_ptr(),
                addr,
                MEMTXATTRS_UNSPECIFIED,
                buf,
                len as u64,
                write,
            ) == MEMTX_OK
        }
    }
}

impl Drop for DmaSpace {
    fn drop(&mut self) {
        // SAFETY: a nonzero root means `init` ran.
        unsafe {
            if !(*self.0.as_ptr()).root.is_null() {
                address_space_destroy(self.0.as_mut_ptr());
            }
        }
    }
}

/// What the engine sees of the machine for the length of one call.
struct Guest<'a> {
    space: &'a DmaSpace,
    trace: &'a BqlRefCell<Option<Box<File>>>,
}

impl Memory for Guest<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.space
            .access(addr, buf.as_mut_ptr().cast(), buf.len(), false)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        // The buffer is only read when writing.
        self.space
            .access(addr, data.as_ptr().cast_mut().cast(), data.len(), true)
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        match kind {
            LogKind::Unimp => log_mask_ln!(Log::Unimp, "{msg}"),
            LogKind::GuestError => log_mask_ln!(Log::GuestError, "{msg}"),
        }
    }

    fn tracing(&self) -> bool {
        self.trace.borrow().is_some()
    }

    fn trace(&mut self, line: &str) {
        if let Some(file) = self.trace.borrow_mut().as_mut() {
            // A trace that cannot be written is lost, not a guest error.
            let _ = writeln!(file, "{line}");
        }
    }
}

#[repr(C)]
#[derive(qom::Object)]
pub struct EngineState {
    parent_obj: ParentField<SysBusDevice>,
    regs_mr: MemoryRegion,
    /// Windows onto the packet pool, the front buffer and the overlay and
    /// its back buffer, then the pool's second view.
    pool_mr: MemoryRegion,
    front_mr: MemoryRegion,
    overlay_mr: MemoryRegion,
    overlay_back_mr: MemoryRegion,
    pool_flush_mr: MemoryRegion,
    dma_mr: DmaLink,
    dma_as: DmaSpace,
    trace_path: TracePath,
    aperture_values: u32,
    irq: InterruptSource,

    // `None` is the zero the allocation leaves; realize fills them in.
    engine: BqlRefCell<Option<Box<Engine>>>,
    trace: BqlRefCell<Option<Box<File>>>,
    fault: Fault,
    /// The engine's state as migration carries it.
    state: [BqlCell<u32>; STATE_WORDS],
}

impl EngineState {
    /// Run `f` on the engine, catching a panic: the device then stops, as
    /// the graphics plan requires of every entry of an engine.
    fn run<R>(&self, f: impl FnOnce(&mut Engine, &mut Guest<'_>) -> R) -> Option<R> {
        let r = self.fault.guard(
            || {
                log_mask_ln!(
                    Log::GuestError,
                    "sgi-cobalt-engine: internal error, the engine is stopped"
                );
                self.irq.lower();
            },
            || {
                let mut engine = self.engine.borrow_mut();
                let engine = engine.as_mut().expect("the engine is realized");
                let mut guest = Guest {
                    space: &self.dma_as,
                    trace: &self.trace,
                };
                f(engine, &mut guest)
            },
        );
        r
    }

    fn update_irq(&self) {
        let level = self.run(|e, _| e.irq_level()).unwrap_or(false);
        self.irq.set(level);
    }

    /// A stopped device reads all ones.
    fn regs_read(&self, addr: hwaddr, _size: u32) -> u64 {
        self.run(|e, _| u64::from(e.read(addr)))
            .unwrap_or_else(|| u64::from(u32::MAX))
    }

    /// Any work the write starts is done, and its interrupt raised, before
    /// it returns.
    fn regs_write(&self, addr: hwaddr, val: u64, _size: u32) {
        self.run(|e, guest| e.write(guest, addr, val as u32));
        self.update_irq();
    }

    /// The buffer with descriptor `ID`, as the CPU sees it.
    fn aperture_read<const ID: usize>(&self, addr: hwaddr, size: u32) -> u64 {
        let mut buf = [0u8; 8];
        self.run(|e, guest| e.aperture(guest, ID, addr, &mut buf[..size as usize], false));
        u64::from_le_bytes(buf)
    }

    fn aperture_write<const ID: usize>(&self, addr: hwaddr, val: u64, size: u32) {
        let mut buf = val.to_le_bytes();
        self.run(|e, guest| e.aperture(guest, ID, addr, &mut buf[..size as usize], true));
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        static REGS_OPS: MemoryRegionOps<EngineState> =
            MemoryRegionOpsBuilder::<EngineState>::new()
                .read(&EngineState::regs_read)
                .write(&EngineState::regs_write)
                .little_endian()
                .valid_sizes(4, 8)
                .impl_sizes(4, 4)
                .build();
        macro_rules! aperture_ops {
            ($id:literal) => {
                MemoryRegionOpsBuilder::<EngineState>::new()
                    .read(&EngineState::aperture_read::<$id>)
                    .write(&EngineState::aperture_write::<$id>)
                    .little_endian()
                    .valid_sizes(1, 8)
                    .valid_unaligned()
                    .impl_sizes(1, 8)
                    .impl_unaligned()
                    .build()
            };
        }
        static POOL_OPS: MemoryRegionOps<EngineState> = aperture_ops!(0);
        static FRONT_OPS: MemoryRegionOps<EngineState> = aperture_ops!(2);
        static OVERLAY_OPS: MemoryRegionOps<EngineState> = aperture_ops!(5);
        static OVERLAY_BACK_OPS: MemoryRegionOps<EngineState> = aperture_ops!(6);

        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, regs_mr),
            &REGS_OPS,
            "sgi-cobalt-engine",
            WINDOW_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, pool_mr),
            &POOL_OPS,
            "sgi-cobalt-engine.pool",
            APERTURE_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, front_mr),
            &FRONT_OPS,
            "sgi-cobalt-engine.front",
            APERTURE_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, overlay_mr),
            &OVERLAY_OPS,
            "sgi-cobalt-engine.overlay",
            APERTURE_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, overlay_back_mr),
            &OVERLAY_BACK_OPS,
            "sgi-cobalt-engine.overlay-back",
            APERTURE_SIZE,
        );
        MemoryRegion::init_io(
            &mut uninit_field_mut!(*this, pool_flush_mr),
            &POOL_OPS,
            "sgi-cobalt-engine.pool-flush",
            APERTURE_SIZE,
        );
    }

    fn post_init(&self) {
        self.init_mmio(&self.regs_mr);
        self.init_mmio(&self.pool_mr);
        self.init_mmio(&self.front_mr);
        self.init_mmio(&self.overlay_mr);
        self.init_mmio(&self.overlay_back_mr);
        self.init_mmio(&self.pool_flush_mr);
        self.init_irq(&self.irq);
    }

    fn realize(&self) -> util::Result<()> {
        let Some(dma) = NonNull::new(self.dma_mr.0) else {
            return Err(util::Error::msg(
                "sgi-cobalt-engine: the dma-memory link is not set",
            ));
        };
        if !self.trace_path.0.is_null() {
            // SAFETY: a set string property is a valid C string.
            let path = unsafe { CStr::from_ptr(self.trace_path.0) }.to_string_lossy();
            let mut file = File::create(&*path).map_err(|e| {
                util::Error::msg(format!("sgi-cobalt-engine: cannot open {path}: {e}"))
            })?;
            // A failure here only loses the header line.
            let _ = writeln!(file, "# sgi-cobalt-engine trace 1");
            *self.trace.borrow_mut() = Some(Box::new(file));
        }
        self.dma_as.init(dma);
        let mut engine = Box::new(Engine::new());
        engine.aperture_values = self.aperture_values;
        *self.engine.borrow_mut() = Some(engine);
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        // A reset does not revive a stopped engine.
        self.run(|e, guest| {
            e.flush_trace(guest);
            e.reset();
        });
        self.update_irq();
    }

    fn pre_save(&self) -> Result<(), migration::Infallible> {
        let mut words = vec![0u32; STATE_WORDS];
        self.run(|e, _| e.export(&mut words));
        for (cell, word) in self.state.iter().zip(&words) {
            cell.set(*word);
        }
        Ok(())
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::Infallible> {
        let words: Vec<u32> = self.state.iter().map(BqlCell::get).collect();
        self.run(|e, _| e.import(&words));
        self.update_irq();
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap this DeviceClass field yet.
        klass.parent_class.desc = c"SGI Cobalt rendering engine".as_ptr();
    }
}

qom_isa!(EngineState: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for EngineState {
    // No class of its own, like OBJECT_DECLARE_SIMPLE_TYPE in C.
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_COBALT_ENGINE;
}

impl ObjectImpl for EngineState {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

// SAFETY: both entries name fields of the right type; the link and string
// properties have no derive support, so the table is written out.
unsafe impl DevicePropertiesImpl for EngineState {
    const PROPERTIES: &'static [Property] = &[
        Property {
            name: c"dma-memory".as_ptr(),
            info: addr_of!(hwcore::bindings::qdev_prop_link),
            offset: offset_of!(EngineState, dma_mr) as isize,
            link_type: <MemoryRegion as ObjectType>::TYPE_NAME.as_ptr(),
            ..Zeroable::ZERO
        },
        // How many writes of each CPU window run the trace shows the value of.
        Property {
            name: c"trace-aperture-values".as_ptr(),
            info: <u32 as QDevProp>::BASE_INFO,
            offset: offset_of!(EngineState, aperture_values) as isize,
            ..Zeroable::ZERO
        },
        // A file that gets every guest write, node and stop, for the replay tool.
        Property {
            name: c"trace".as_ptr(),
            info: addr_of!(hwcore::bindings::qdev_prop_string),
            offset: offset_of!(EngineState, trace_path) as isize,
            ..Zeroable::ZERO
        },
    ];
}

const VMSTATE_ENGINE: VMStateDescription<EngineState> =
    VMStateDescriptionBuilder::<EngineState>::new()
        .name(c"sgi-cobalt-engine")
        .version_id(1)
        .minimum_version_id(1)
        .pre_save(&EngineState::pre_save)
        .post_load(&EngineState::post_load)
        .fields(vmstate_fields! {
            vmstate_of!(EngineState, state),
        })
        .build();

impl DeviceImpl for EngineState {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_ENGINE);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for EngineState {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for EngineState {}
