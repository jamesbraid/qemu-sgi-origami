// SPDX-License-Identifier: BSD-3-Clause

//! SGI MC memory controller of the Indigo R4000 (see hardware/mc.rst): the
//! register window, the SIMM bank decode, the RPSS counter and the graphics DMA.

use std::{
    ffi::{c_uint, c_void, CStr},
    pin::Pin,
    ptr::{addr_of, NonNull},
};

use bql::prelude::*;
use common::{prelude::*, Zeroable};
use hwcore::prelude::*;
use migration::{self, prelude::*};
use qom::prelude::*;
use system::{
    bindings::{self as sys, device_endian, hwaddr, MemTxAttrs, MemTxResult},
    prelude::*,
    MEMTXATTRS_UNSPECIFIED,
};
use util::{
    prelude::*,
    timer::{Timer, CLOCK_VIRTUAL},
};

use crate::{
    banks::{self, Piece, Word, MAX_PIECES, MAX_WINDOW, MIB},
    gdma::{self, Bus, Engine, Outcome, Params},
    regs::{self, *},
    resets,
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

/// Physical base of the register window, for the address latched on an error.
const WINDOW_BASE: u64 = 0x1fa0_0000;
const WINDOW_SIZE: u64 = 0x10_0000;
/// The two main-memory windows of the physical map.
const LOW_WINDOW: (u64, u64) = (0x0800_0000, 0x1800_0000);
const HIGH_WINDOW: (u64, u64) = (0x2000_0000, 0x3000_0000);

/// One MC clock is 20 ns; the RPSS counter and refresh counters count it.
const MC_CLOCK_NS: u64 = 20;
const SYSID_REVISION_C: u32 = 3;

/// The `inc` and `div` fields, which fill the register.
const RPSS_DIVIDER_MASK: u32 = (rpss_divider::inc::MASK << rpss_divider::inc::SHIFT)
    | (rpss_divider::div::MASK << rpss_divider::div::SHIFT);

const OUT_CPU_IRQS: usize = 6;
const OUT_DMA_DONE: usize = 6;
const OUT_RESET_REQUEST: usize = 7;
const OUT_BUS_ERROR: usize = 8;
const OUT_GFX_RESET: usize = 9;
const OUT_COUNT: usize = 10;

/// Bits of a register the model stores; the rest read as zero.
macro_rules! mask {
    ($reg:ident: $($f:ident),+) => {
        0 $(| (regs::$reg::$f::MASK << regs::$reg::$f::SHIFT))+
    };
}

const CPUCTRL0_DEFINED: u32 = mask!(cpuctrl0: bus_rate, back2, r4k_chk_par_n, bad_par,
    mux_hwm, wrst, little, wr_st, prom_wr_en, snoop_en, int_en, cmd_par, en_lock, grr, sin,
    dog, cpr, mpr, gpr, rfe, refs);
/// Writing these starts a reset and they read back zero.
const CPUCTRL0_STROBES: u32 = mask!(cpuctrl0: wrst, wr_st, sin);
const CPUCTRL1_DEFINED: u32 = mask!(cpuctrl1: exp1_little, exp1_fx, exp0_little, exp0_fx,
    hpc_little, hpc_fx, abort_en, mc_hwm);
const EEROM_DEFINED: u32 = mask!(eerom: sdata_out, sck, cs, pre);
const GIO64_ARB_DEFINED: u32 = mask!(gio64_arb: exp1_piped, exp0_piped, exp1_mst, exp0_mst,
    grx_mst, one_gio, eisa_mst, exp1_rt, exp0_rt, grx_rt, hpc_exp_size_64, eisa_size_64,
    exp1_size_64, exp0_size_64, grx_size_64, hpc_size_64);
/// The revision D alias bit is not stored: the Indigo never has that part.
const CPU_MEMACC_DEFINED: u32 = mask!(cpu_memacc: cas_half, cbr, rasl, rcasl, rash, row, rd_col,
    wr_col);
const GIO_MEMACC_DEFINED: u32 = mask!(gio_memacc: addr_half, cas_half, rash, row, rd_col,
    wr_col);
const MEMCFG0_DEFINED: u32 = mask!(memcfg0: bnk0, vld0, msize0, base0, bnk1, vld1, msize1,
    base1);
const MEMCFG1_DEFINED: u32 = mask!(memcfg1: bnk2, vld2, msize2, base2, bnk3, vld3, msize3,
    base3);
const DMA_CAUSE_BITS: u32 = mask!(dma_cause: table_not_memory, phys_not_memory, complete, pte_not_dirty, tlb_miss, pte_invalid);

#[derive(Default, ToMigrationState)]
pub struct Regs {
    cpuctrl0: u32,
    cpuctrl1: u32,
    rpss_divider: u32,
    eerom: u32,
    ctrld: u32,
    gio64_arb: u32,
    cpu_time: u32,
    lb_time: u32,
    memcfg: [u32; 2],
    cpu_memacc: u32,
    gio_memacc: u32,
    cpu_err_addr: u32,
    cpu_err_stat: u32,
    gio_err_addr: u32,
    gio_err_stat: u32,
    sys_semaphore: u32,
    lock_memory: u32,
    eisa_lock: u32,
    dma_gio_mask: u32,
    dma_gio_sub: u32,
    dma_cause: u32,
    dma_ctl: u32,
    dma_tlb_hi: [u32; 4],
    dma_tlb_lo: [u32; 4],
    dma_memadr: u32,
    dma_size: u32,
    dma_stride: u32,
    dma_gio_adr: u32,
    dma_mode: u32,
    dma_count: u32,
    dma_stdma: u32,
    semaphore: [u32; 16],
    /// The RPSS counter is `rpss_base` plus the ticks since `rpss_t0`.
    rpss_base: u32,
    rpss_t0: u64,
    /// The watchdog counter counts refresh bursts since `dog_t0`.
    dog_t0: u64,
    /// INT2's six lines into the MC.
    int_in: u32,
    /// The graphics DMA engine: running, lines left, where the next starts.
    gdma_running: u32,
    gdma_lines: u32,
    gdma_addr: u32,
}

impl Regs {
    fn reset(&mut self, now: u64) {
        *self = Regs {
            cpuctrl0: resets::CPUCTRL0,
            cpuctrl1: resets::CPUCTRL1,
            rpss_divider: resets::RPSS_DIVIDER,
            eerom: resets::EEROM,
            ctrld: resets::CTRLD,
            gio64_arb: resets::GIO64_ARB,
            cpu_time: resets::CPU_TIME,
            lb_time: resets::LB_TIME,
            cpu_memacc: resets::CPU_MEMACC,
            gio_memacc: resets::GIO_MEMACC,
            lock_memory: resets::LOCK_MEMORY,
            eisa_lock: resets::EISA_LOCK,
            rpss_t0: now,
            dog_t0: now,
            ..Regs::default()
        };
    }

    /// The registers that store what is written, masked, and read it back.
    fn plain(&mut self, off: u64) -> Option<(&mut u32, u32)> {
        let slot = |n: u64, base: u64, stride: u64| -> Option<usize> {
            let rel = off.checked_sub(base)?;
            (rel % stride == 0 && rel / stride < n).then_some((rel / stride) as usize)
        };
        Some(match off {
            cpuctrl1::OFFSET => (&mut self.cpuctrl1, CPUCTRL1_DEFINED),
            eerom::OFFSET => (&mut self.eerom, EEROM_DEFINED),
            ctrld::OFFSET => (&mut self.ctrld, regs::ctrld::r#ref::MASK),
            gio64_arb::OFFSET => (&mut self.gio64_arb, GIO64_ARB_DEFINED),
            cpu_time::OFFSET => (&mut self.cpu_time, cpu_time::time::MASK),
            lb_time::OFFSET => (&mut self.lb_time, lb_time::time::MASK),
            cpu_memacc::OFFSET => (&mut self.cpu_memacc, CPU_MEMACC_DEFINED),
            gio_memacc::OFFSET => (&mut self.gio_memacc, GIO_MEMACC_DEFINED),
            lock_memory::OFFSET => (&mut self.lock_memory, lock_memory::lock_n::MASK),
            eisa_lock::OFFSET => (&mut self.eisa_lock, eisa_lock::lock::MASK),
            dma_gio_mask::OFFSET => (&mut self.dma_gio_mask, !0),
            dma_gio_sub::OFFSET => (&mut self.dma_gio_sub, !0),
            dma_ctl::OFFSET => (&mut self.dma_ctl, !0),
            dma_memadr::OFFSET => (&mut self.dma_memadr, !0),
            dma_size::OFFSET => (&mut self.dma_size, !0),
            dma_stride::OFFSET => (&mut self.dma_stride, !0),
            dma_gio_adr::OFFSET => (&mut self.dma_gio_adr, !0),
            dma_mode::OFFSET => (&mut self.dma_mode, !0),
            dma_count::OFFSET => (&mut self.dma_count, !0),
            dma_stdma::OFFSET => (&mut self.dma_stdma, !0),
            _ => {
                if let Some(n) = slot(4, dma_tlb_hi::OFFSET, dma_tlb_hi::STRIDE) {
                    (&mut self.dma_tlb_hi[n], !0)
                } else {
                    let n = slot(4, dma_tlb_lo::OFFSET, dma_tlb_lo::STRIDE)?;
                    (&mut self.dma_tlb_lo[n], !0)
                }
            }
        })
    }

    fn semaphore_slot(off: u64) -> Option<usize> {
        let rel = off.checked_sub(semaphore::OFFSET)?;
        (rel % semaphore::STRIDE == 0 && rel / semaphore::STRIDE < u64::from(semaphore::COUNT))
            .then_some((rel / semaphore::STRIDE) as usize)
    }

    fn engine(&self) -> Engine {
        Engine {
            running: self.gdma_running != 0,
            lines_left: self.gdma_lines,
            addr: self.gdma_addr,
        }
    }

    fn set_engine(&mut self, e: Engine) {
        self.gdma_running = u32::from(e.running);
        self.gdma_lines = e.lines_left;
        self.gdma_addr = e.addr;
    }

    fn gdma_params(&self) -> Params {
        let mut tlb = [(0, 0); 4];
        for (t, (hi, lo)) in tlb
            .iter_mut()
            .zip(self.dma_tlb_hi.iter().zip(&self.dma_tlb_lo))
        {
            *t = (*hi, *lo);
        }
        Params {
            ctl: self.dma_ctl,
            mode: self.dma_mode,
            size: self.dma_size,
            stride: self.dma_stride,
            gio_adr: self.dma_gio_adr,
            tlb,
        }
    }

    fn rpss(&self, now: u64) -> u32 {
        let div = u64::from(rpss_divider::div::get(self.rpss_divider)) + 1;
        let inc = u64::from(rpss_divider::inc::get(self.rpss_divider));
        let ticks = now.saturating_sub(self.rpss_t0) / (MC_CLOCK_NS * div);
        self.rpss_base.wrapping_add(ticks.wrapping_mul(inc) as u32)
    }

    fn dogc(&self, now: u64) -> u32 {
        let period = MC_CLOCK_NS * u64::from(self.ctrld.max(1));
        (now.saturating_sub(self.dog_t0) / period) as u32 & dogc::count::MASK
    }

    fn ref_ctr(&self, now: u64) -> u32 {
        let reload = u64::from(self.ctrld);
        (reload - (now / MC_CLOCK_NS) % (reload + 1)) as u32
    }
}

/// Decode one half of the two bank configuration registers.
fn bank_word(cfg: [u32; 2], bank: usize) -> Word {
    let (v, b) = (cfg[bank / 2], bank % 2);
    let (base, code, valid, two_sub) = match (bank / 2, b) {
        (0, 0) => (
            memcfg0::base0::get(v),
            memcfg0::msize0::get(v),
            memcfg0::vld0::get(v),
            memcfg0::bnk0::get(v),
        ),
        (0, _) => (
            memcfg0::base1::get(v),
            memcfg0::msize1::get(v),
            memcfg0::vld1::get(v),
            memcfg0::bnk1::get(v),
        ),
        (_, 0) => (
            memcfg1::base2::get(v),
            memcfg1::msize2::get(v),
            memcfg1::vld2::get(v),
            memcfg1::bnk2::get(v),
        ),
        _ => (
            memcfg1::base3::get(v),
            memcfg1::msize3::get(v),
            memcfg1::vld3::get(v),
            memcfg1::bnk3::get(v),
        ),
    };
    Word {
        base,
        code,
        valid: valid != 0,
        two_sub: two_sub != 0,
    }
}

/// A bank's view in the physical map: SIMM pieces over an empty-slot fallback.
#[repr(C)]
struct Bank {
    view: MemoryRegion,
    empty: MemoryRegion,
    piece: [MemoryRegion; MAX_PIECES],
}

/// Runs the next slice of a graphics DMA transfer.
pub struct GdmaTimer {
    timer: Timer,
    state: NonNull<SgiMcState>,
}

// SAFETY: `state` is only dereferenced to a shared reference.
unsafe impl Sync for GdmaTimer {}

fn gdma_timer_cb(t: &GdmaTimer) {
    // SAFETY: the device outlives its timer.
    unsafe { t.state.as_ref() }.gdma_slice();
}

/// A board's side of the engine's GIO transactions, registered by the machine.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct SgiMcGdmaOps {
    pub write: Option<unsafe extern "C" fn(*mut c_void, u32, *const u8, u32) -> bool>,
    pub read: Option<unsafe extern "C" fn(*mut c_void, u32, *mut u8, u32) -> bool>,
}

#[derive(Clone, Copy)]
struct Target {
    base: u32,
    size: u32,
    ops: SgiMcGdmaOps,
    opaque: *mut c_void,
}

/// The most GIO windows boards can register.
const MAX_TARGETS: usize = 4;
/// Delay before a started transfer's first slice.
const GDMA_START_NS: u64 = 1000;
/// DMA log lines for the device's whole life, so a looping guest cannot flood.
const DMA_LOG_CAP: u32 = 16;

#[repr(C)]
#[derive(qom::Object, hwcore::Device)]
pub struct SgiMcState {
    parent_obj: ParentField<SysBusDevice>,
    iomem: MemoryRegion,
    sink: [MemoryRegion; 2],
    banks: [Bank; 4],
    overlap: [MemoryRegion; 6],
    regs: Migratable<BqlRefCell<Regs>>,
    outs: [InterruptSource; OUT_COUNT],
    ram: BqlCell<*mut sys::MemoryRegion>,
    gdma_timer: GdmaTimer,
    targets: BqlRefCell<Vec<Target>>,
    /// One line of a transfer, kept to save allocating for each.
    line: BqlRefCell<Vec<u8>>,
    dma_logs: BqlCell<u32>,
    /// The graphics reset line as last driven; only a change reaches a board.
    gfx_reset: BqlCell<bool>,
    /// Set while the DMA engine writes memory, so its misses are not the CPU's.
    dma_active: BqlCell<bool>,
    #[property(rename = "bank0-mib", default = 0)]
    bank0_mib: u32,
    #[property(rename = "bank1-mib", default = 0)]
    bank1_mib: u32,
    #[property(rename = "bank2-mib", default = 0)]
    bank2_mib: u32,
    #[property(rename = "bank3-mib", default = 0)]
    bank3_mib: u32,
}

/// Bank pairs in the order of the `overlap` regions.
const PAIRS: [(usize, usize); 6] = [(0, 1), (0, 2), (0, 3), (1, 2), (1, 3), (2, 3)];

impl SgiMcState {
    fn bank_mib(&self) -> [u32; 4] {
        [
            self.bank0_mib,
            self.bank1_mib,
            self.bank2_mib,
            self.bank3_mib,
        ]
    }

    fn now() -> u64 {
        CLOCK_VIRTUAL.get_ns()
    }

    fn latch_error(&self, phys: u64) {
        let mut r = self.regs.borrow_mut();
        r.cpu_err_addr = phys as u32;
        r.cpu_err_stat = cpu_err_stat::addr::set(r.cpu_err_stat, 1);
    }

    /// The big-endian offset an access at `addr` selects, or None after the
    /// access was refused for using the other byte order's address.
    fn canonical(&self, addr: hwaddr) -> Option<u64> {
        let little = cpuctrl0::little::get(self.regs.borrow().cpuctrl0) != 0;
        if (addr & 4 != 0) == little {
            log_ln!(
                Log::GuestError,
                "sgi-mc: access at {addr:#x} uses the address of the other byte order"
            );
            self.latch_error(WINDOW_BASE + addr);
            return None;
        }
        Some(addr | 4)
    }

    fn read(&self, addr: hwaddr) -> Option<u32> {
        let off = self.canonical(addr)?;
        let now = Self::now();
        let mut r = self.regs.borrow_mut();
        let plain = r.plain(off).map(|(field, _)| *field);
        let value = if let Some(v) = plain {
            v
        } else if let Some(n) = Regs::semaphore_slot(off) {
            std::mem::replace(&mut r.semaphore[n], 1)
        } else {
            match off {
                cpuctrl0::OFFSET => r.cpuctrl0,
                dogc::OFFSET => r.dogc(now),
                sysid::OFFSET => SYSID_REVISION_C,
                rpss_divider::OFFSET => r.rpss_divider,
                ref_ctr::OFFSET => r.ref_ctr(now),
                memcfg0::OFFSET => r.memcfg[0],
                memcfg1::OFFSET => r.memcfg[1],
                cpu_err_addr::OFFSET => r.cpu_err_addr,
                cpu_err_stat::OFFSET => r.cpu_err_stat,
                gio_err_addr::OFFSET => r.gio_err_addr,
                gio_err_stat::OFFSET => r.gio_err_stat,
                sys_semaphore::OFFSET => std::mem::replace(&mut r.sys_semaphore, 1),
                dma_cause::OFFSET => r.dma_cause,
                rpss_ctr::OFFSET => r.rpss(now),
                dma_run::OFFSET => r.dma_cause | (r.gdma_running << 6),
                dma_memadrd::OFFSET | dma_gio_adrs::OFFSET | dma_memadrds::OFFSET => {
                    log_ln!(
                        Log::GuestError,
                        "sgi-mc: read of write-only register {off:#x}"
                    );
                    return None;
                }
                _ => {
                    log_ln!(Log::GuestError, "sgi-mc: read of unknown register {off:#x}");
                    return None;
                }
            }
        };
        trace::trace_sgi_mc_reg_read(off, value);
        Some(value)
    }

    fn write(&self, addr: hwaddr, value: u32) -> bool {
        let Some(off) = self.canonical(addr) else {
            return false;
        };
        trace::trace_sgi_mc_reg_write(off, value);
        let now = Self::now();
        let mut r = self.regs.borrow_mut();
        let stored = r
            .plain(off)
            .map(|(field, mask)| *field = value & mask)
            .is_some();
        if stored {
            drop(r);
            if off == eerom::OFFSET {
                log_ln!(
                    Log::Unimp,
                    "sgi-mc: no serial EEPROM behind eerom: {value:#x}"
                );
            } else if off == dma_stdma::OFFSET {
                self.gdma_stdma(value);
            } else if off == dma_ctl::OFFSET {
                self.update_dma_irq();
            }
        } else if let Some(n) = Regs::semaphore_slot(off) {
            r.semaphore[n] = value & 1;
        } else {
            match off {
                cpuctrl0::OFFSET => {
                    drop(r);
                    self.write_cpuctrl0(value);
                }
                rpss_divider::OFFSET => {
                    r.rpss_base = r.rpss(now);
                    r.rpss_t0 = now;
                    r.rpss_divider = value & RPSS_DIVIDER_MASK;
                }
                memcfg0::OFFSET | memcfg1::OFFSET => {
                    let n = usize::from(off == memcfg1::OFFSET);
                    r.memcfg[n] = value & [MEMCFG0_DEFINED, MEMCFG1_DEFINED][n];
                    let cfg = r.memcfg;
                    drop(r);
                    self.remap(cfg);
                }
                dogc::OFFSET => r.dog_t0 = now,
                cpu_err_stat::OFFSET => r.cpu_err_stat = 0,
                gio_err_stat::OFFSET => {
                    r.gio_err_stat = 0;
                    drop(r);
                    self.update_cpu_irqs();
                }
                sys_semaphore::OFFSET => r.sys_semaphore = value & 1,
                dma_cause::OFFSET => {
                    r.dma_cause = value & DMA_CAUSE_BITS;
                    drop(r);
                    self.update_dma_irq();
                }
                dma_gio_adrs::OFFSET => {
                    r.dma_gio_adr = value;
                    drop(r);
                    self.gdma_start();
                }
                dma_memadrd::OFFSET | dma_memadrds::OFFSET => {
                    log_ln!(
                        Log::Unimp,
                        "sgi-mc: DMA set-defaults write {off:#x} ignored"
                    );
                }
                sysid::OFFSET
                | ref_ctr::OFFSET
                | cpu_err_addr::OFFSET
                | gio_err_addr::OFFSET
                | rpss_ctr::OFFSET
                | dma_run::OFFSET => {
                    log_ln!(
                        Log::GuestError,
                        "sgi-mc: write to read-only register {off:#x}"
                    );
                }
                _ => {
                    log_ln!(
                        Log::GuestError,
                        "sgi-mc: write to unknown register {off:#x}"
                    );
                    return false;
                }
            }
        }
        true
    }

    fn write_cpuctrl0(&self, value: u32) {
        let int_en_before;
        {
            let mut r = self.regs.borrow_mut();
            int_en_before = cpuctrl0::int_en::get(r.cpuctrl0);
            r.cpuctrl0 = value & CPUCTRL0_DEFINED & !CPUCTRL0_STROBES;
        }
        if cpuctrl0::dog::get(value) != 0 {
            log_ln!(Log::Unimp, "sgi-mc: watchdog expiry is not modelled");
        }
        if cpuctrl0::int_en::get(value) != int_en_before {
            self.update_cpu_irqs();
        }
        self.update_gfx_reset();
        if value & CPUCTRL0_STROBES != 0 {
            self.outs[OUT_RESET_REQUEST].pulse();
        }
    }

    fn update_cpu_irqs(&self) {
        let r = self.regs.borrow();
        let enabled = cpuctrl0::int_en::get(r.cpuctrl0) != 0;
        let lines = r.int_in;
        let errors = r.gio_err_stat != 0;
        drop(r);
        trace::trace_sgi_mc_irqs(u64::from(lines), u64::from(enabled));
        for (i, out) in self.outs[..OUT_CPU_IRQS].iter().enumerate() {
            // INT2's lines pass whatever INT_EN says: the kernel clears it and
            // still expects the DMA interrupt in Cause.
            out.set(lines & (1 << i) != 0);
        }
        self.outs[OUT_BUS_ERROR].set(enabled && errors);
    }

    /// The graphics reset line is high while `grr` is clear, which asserts it.
    fn update_gfx_reset(&self) {
        let asserted = cpuctrl0::grr::get(self.regs.borrow().cpuctrl0) == 0;
        if self.gfx_reset.replace(asserted) != asserted {
            self.outs[OUT_GFX_RESET].set(asserted);
        }
    }

    /// A GIO access nothing answered timed out: latch it for the error interrupt.
    fn gio_timeout(&self, phys: u64) {
        let mut r = self.regs.borrow_mut();
        r.gio_err_addr = phys as u32;
        r.gio_err_stat = gio_err_stat::time::set(r.gio_err_stat, 1);
        drop(r);
        trace::trace_sgi_mc_gio_timeout(phys);
        self.update_cpu_irqs();
    }

    fn int_in(&self, line: u32, level: u32) {
        let mut r = self.regs.borrow_mut();
        r.int_in = (r.int_in & !(1 << line)) | (u32::from(level != 0) << line);
        drop(r);
        self.update_cpu_irqs();
    }

    fn update_dma_irq(&self) {
        let r = self.regs.borrow();
        let raise = r.dma_cause & DMA_CAUSE_BITS != 0 && dma_ctl::irq_enable::get(r.dma_ctl) != 0;
        drop(r);
        self.outs[OUT_DMA_DONE].set(raise);
    }

    fn dma_unimp(&self, what: &str) {
        let n = self.dma_logs.get();
        if n < DMA_LOG_CAP {
            self.dma_logs.set(n + 1);
            log_ln!(Log::Unimp, "sgi-mc: DMA with {what} is not modelled");
        }
    }

    fn gdma_arm(&self, ns: u64) {
        self.gdma_timer.timer.modify_ns(Self::now() + ns);
    }

    /// Start a transfer from the registers; a feature nothing models is refused.
    fn gdma_start(&self) {
        let mut r = self.regs.borrow_mut();
        let p = r.gdma_params();
        let mut e = Engine::default();
        if let Some(what) = p.unsupported() {
            r.set_engine(e);
            drop(r);
            self.gdma_timer.timer.delete();
            self.dma_unimp(what);
            return;
        }
        e.start(&p, r.dma_memadr);
        r.set_engine(e);
        drop(r);
        trace::trace_sgi_mc_dma_start(u64::from(p.mode), u64::from(p.size));
        self.gdma_arm(GDMA_START_NS);
    }

    /// Zero stops a running transfer, keeping its place; one resumes it, or
    /// starts one from the registers when none is waiting.
    fn gdma_stdma(&self, value: u32) {
        let mut r = self.regs.borrow_mut();
        let mut e = r.engine();
        if value & 1 == 0 {
            if e.running {
                e.running = false;
                r.set_engine(e);
                self.gdma_timer.timer.delete();
            }
        } else if !e.running {
            if e.lines_left > 0 {
                e.running = true;
                r.set_engine(e);
                drop(r);
                self.gdma_arm(GDMA_START_NS);
            } else {
                drop(r);
                self.gdma_start();
            }
        }
    }

    /// Move one slice of the running transfer and arm the next.
    fn gdma_slice(&self) {
        let (p, mut e) = {
            let r = self.regs.borrow();
            (r.gdma_params(), r.engine())
        };
        if !e.running {
            return;
        }
        self.dma_active.set(true);
        let (bytes, out) = e.slice(&p, &mut McBus(self), &mut self.line.borrow_mut());
        self.dma_active.set(false);
        let (cause, memadr) = match out {
            Outcome::More => (0, e.addr),
            Outcome::Done => (gdma::CAUSE_COMPLETE, e.addr),
            Outcome::Stopped { cause, addr } => (cause, addr),
        };
        trace::trace_sgi_mc_dma_slice(bytes, u64::from(cause));
        let mut r = self.regs.borrow_mut();
        r.set_engine(e);
        r.dma_memadr = memadr;
        r.dma_cause |= cause;
        drop(r);
        self.update_dma_irq();
        if e.running {
            self.gdma_arm(GDMA_START_NS.max(bytes * gdma::NS_PER_BYTE));
        }
    }

    fn target(&self, adr: u32) -> Option<Target> {
        self.targets
            .borrow()
            .iter()
            .find(|t| adr.checked_sub(t.base).is_some_and(|o| o < t.size))
            .copied()
    }

    fn enable(mr: &MemoryRegion, on: bool) {
        // SAFETY: `mr` is an initialised region owned by this device.
        unsafe { sys::memory_region_set_enabled(mr.as_mut_ptr(), on) }
    }

    /// Rebuild the bank views and overlap errors from the bank words.
    fn remap(&self, cfg: [u32; 2]) {
        let mibs = self.bank_mib();
        let mut ram_base = 0;
        let mut spans: [Option<(u64, u64)>; 4] = [None; 4];
        // SAFETY: every region touched below was initialised at realize.
        unsafe {
            sys::memory_region_transaction_begin();
        }
        for (n, bank) in self.banks.iter().enumerate() {
            let word = bank_word(cfg, n);
            let fitted = banks::geometry(mibs[n]);
            let view = bank.view.as_mut_ptr();
            for p in &bank.piece {
                Self::enable(p, false);
            }
            let start = word.start();
            let window = [LOW_WINDOW, HIGH_WINDOW]
                .into_iter()
                .find(|w| (w.0..w.1).contains(&start));
            let (true, Some(w)) = (word.valid, window) else {
                Self::enable(&bank.view, false);
                trace::trace_sgi_mc_bank_unmap(n as u64);
                ram_base += u64::from(mibs[n]) * MIB;
                continue;
            };
            let end = (start + word.window()).min(w.1);
            spans[n] = Some((start, end));
            // SAFETY: the view is initialised and mapped in system memory.
            unsafe {
                sys::memory_region_set_address(view, start);
                sys::memory_region_set_size(view, end - start);
            }
            Self::enable(&bank.view, true);
            let mut out = [Piece::default(); MAX_PIECES];
            let count = fitted.map_or(0, |g| banks::pieces(&word, word.window(), g, &mut out));
            for (p, piece) in bank.piece.iter().zip(&out[..count]) {
                // SAFETY: the piece aliases `ram`, which the bank's slice fits in.
                unsafe {
                    sys::memory_region_set_address(p.as_mut_ptr(), piece.at);
                    sys::memory_region_set_size(p.as_mut_ptr(), piece.len);
                    sys::memory_region_set_alias_offset(p.as_mut_ptr(), ram_base + piece.ram_off);
                }
                Self::enable(p, true);
            }
            trace::trace_sgi_mc_bank_map(n as u64, start, end);
            ram_base += u64::from(mibs[n]) * MIB;
        }
        for (ov, &(a, b)) in self.overlap.iter().zip(&PAIRS) {
            let hit = spans[a].zip(spans[b]).and_then(|(x, y)| {
                let (s, e) = (x.0.max(y.0), x.1.min(y.1));
                (s < e).then_some((s, e))
            });
            if let Some((s, e)) = hit {
                // SAFETY: the overlap region is initialised and mapped.
                unsafe {
                    sys::memory_region_set_address(ov.as_mut_ptr(), s);
                    sys::memory_region_set_size(ov.as_mut_ptr(), e - s);
                }
            }
            Self::enable(ov, hit.is_some());
        }
        // SAFETY: closes the transaction opened above.
        unsafe {
            sys::memory_region_transaction_commit();
        }
    }

    fn sink_access(&self, base: u64, addr: hwaddr) -> MemTxResult {
        if !self.dma_active.get() {
            log_ln!(
                Log::GuestError,
                "sgi-mc: access to memory with no valid bank at {:#x}",
                base + addr
            );
            self.latch_error(base + addr);
        }
        MEMTX_ERROR
    }

    fn init_regions(&self) -> util::Result<()> {
        let owner: *mut qom::bindings::Object = self.upcast::<Object>().as_mut_ptr();
        let opaque = (self as *const Self).cast_mut().cast::<c_void>();
        let ram = self.ram.get();
        let mibs = self.bank_mib();
        let fitted: u64 = mibs.iter().map(|&m| u64::from(m)).sum();
        ensure!(
            mibs.iter().all(|&m| m == 0 || banks::geometry(m).is_some()),
            "sgi-mc: a bank is 4, 8, 16, 32, 64 or 128 MiB"
        );
        ensure!(
            fitted == 0 || !ram.is_null(),
            "sgi-mc: banks are fitted but no RAM was attached"
        );
        // SAFETY: a non-null `ram` is an initialised region (sgi_mc_set_ram).
        ensure!(
            ram.is_null() || unsafe { sys::memory_region_size(ram) } == fitted * MIB,
            "sgi-mc: the fitted banks must add up to the RAM size"
        );
        // SAFETY: the system memory region always exists.
        let system = unsafe { sys::get_system_memory() };
        let name = |s: String| std::ffi::CString::new(s).unwrap();
        // SAFETY: each region lives in `self` and is initialised exactly once.
        unsafe {
            sys::memory_region_init_io(
                self.iomem.as_mut_ptr(),
                owner,
                &REG_OPS,
                opaque,
                c"sgi-mc.regs".as_ptr(),
                WINDOW_SIZE,
            );
            for (i, (mr, w)) in self.sink.iter().zip([LOW_WINDOW, HIGH_WINDOW]).enumerate() {
                let ops = if i == 0 {
                    &SINK_LOW_OPS
                } else {
                    &SINK_HIGH_OPS
                };
                sys::memory_region_init_io(
                    mr.as_mut_ptr(),
                    owner,
                    ops,
                    opaque,
                    name(format!("sgi-mc.nobank{i}")).as_ptr(),
                    w.1 - w.0,
                );
                sys::memory_region_add_subregion(system, w.0, mr.as_mut_ptr());
            }
            for (n, bank) in self.banks.iter().enumerate() {
                let view = bank.view.as_mut_ptr();
                sys::memory_region_init(
                    view,
                    owner,
                    name(format!("sgi-mc.bank{n}")).as_ptr(),
                    MAX_WINDOW,
                );
                sys::memory_region_set_enabled(view, false);
                sys::memory_region_add_subregion_overlap(system, 0, view, 1);
                sys::memory_region_init_io(
                    bank.empty.as_mut_ptr(),
                    owner,
                    &EMPTY_OPS,
                    opaque,
                    name(format!("sgi-mc.bank{n}-empty")).as_ptr(),
                    MAX_WINDOW,
                );
                sys::memory_region_add_subregion_overlap(view, 0, bank.empty.as_mut_ptr(), -1);
                for (i, p) in bank.piece.iter().enumerate() {
                    sys::memory_region_init_alias(
                        p.as_mut_ptr(),
                        owner,
                        name(format!("sgi-mc.bank{n}-piece{i}")).as_ptr(),
                        if ram.is_null() { system } else { ram },
                        0,
                        4 * MIB,
                    );
                    sys::memory_region_set_enabled(p.as_mut_ptr(), false);
                    sys::memory_region_add_subregion_overlap(view, 0, p.as_mut_ptr(), 0);
                }
            }
            for (i, ov) in self.overlap.iter().enumerate() {
                sys::memory_region_init_io(
                    ov.as_mut_ptr(),
                    owner,
                    &OVERLAP_OPS,
                    opaque,
                    name(format!("sgi-mc.overlap{i}")).as_ptr(),
                    4 * MIB,
                );
                sys::memory_region_set_enabled(ov.as_mut_ptr(), false);
                sys::memory_region_add_subregion_overlap(system, 0, ov.as_mut_ptr(), 2);
            }
        }
        Ok(())
    }

    unsafe fn init(mut this: ParentInit<Self>) {
        uninit_field_mut!(*this, regs).write(Default::default());
        uninit_field_mut!(*this, outs).write(Default::default());
        uninit_field_mut!(*this, targets).write(Default::default());
        uninit_field_mut!(*this, line).write(Default::default());
        let state = this.as_ptr();
        let mut gdma = uninit_field_mut!(*this, gdma_timer);
        let gdma = gdma.write(GdmaTimer {
            // SAFETY: initialized just below, before it can be armed.
            timer: unsafe { Timer::new() },
            state: NonNull::new(state.cast_mut()).unwrap(),
        });
        // SAFETY: the device is pinned in QOM memory.
        let gdma = unsafe { Pin::new_unchecked(gdma) };
        Timer::init_full(
            gdma,
            None,
            CLOCK_VIRTUAL,
            Timer::NS,
            0,
            gdma_timer_cb,
            |t| &mut t.timer,
        );
    }

    fn post_init(&self) {
        self.init_mmio(&self.iomem);
    }

    fn realize(&self) -> util::Result<()> {
        self.init_regions()?;
        self.init_gpio_in(OUT_CPU_IRQS as u32, Self::int_in);
        self.init_gpio_out(&self.outs);
        Ok(())
    }

    fn reset_hold(&self, _type: ResetType) {
        self.gdma_timer.timer.delete();
        let mut r = self.regs.borrow_mut();
        r.reset(Self::now());
        let cfg = r.memcfg;
        drop(r);
        self.remap(cfg);
        self.update_cpu_irqs();
        self.update_gfx_reset();
        self.update_dma_irq();
    }

    fn post_load(&self, _version_id: u8) -> Result<(), migration::Infallible> {
        let cfg = self.regs.borrow().memcfg;
        self.remap(cfg);
        self.update_cpu_irqs();
        let asserted = cpuctrl0::grr::get(self.regs.borrow().cpuctrl0) == 0;
        self.gfx_reset.set(asserted);
        self.update_dma_irq();
        if self.regs.borrow().gdma_running != 0 {
            self.gdma_arm(GDMA_START_NS);
        }
        Ok(())
    }

    fn class_init(klass: &mut <Self as ObjectType>::Class) {
        klass.class_init::<Self>();
        // The bindings do not wrap these DeviceClass fields yet.
        klass.parent_class.user_creatable = false;
        klass.parent_class.desc = c"SGI MC memory controller of the Indigo R4000".as_ptr();
    }
}

/// Register window: 32-bit big-endian accesses only; other widths are refused
/// by the memory core.
unsafe extern "C" fn reg_read(
    opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<SgiMcState>() };
    match s.read(addr) {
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

unsafe extern "C" fn reg_write(
    opaque: *mut c_void,
    addr: hwaddr,
    data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<SgiMcState>() };
    if s.write(addr, data as u32) {
        MEMTX_OK
    } else {
        MEMTX_ERROR
    }
}

unsafe extern "C" fn sink_read(
    opaque: *mut c_void,
    base: u64,
    addr: hwaddr,
    data: *mut u64,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    let s = unsafe { &*opaque.cast::<SgiMcState>() };
    // SAFETY: the memory core passes writable storage.
    unsafe {
        data.write(0);
    }
    s.sink_access(base, addr)
}

macro_rules! sink_ops {
    ($ops:ident, $read:ident, $write:ident, $window:expr) => {
        unsafe extern "C" fn $read(
            opaque: *mut c_void,
            addr: hwaddr,
            data: *mut u64,
            _size: c_uint,
            _attrs: MemTxAttrs,
        ) -> MemTxResult {
            // SAFETY: the region was created with the device as its opaque
            // and QEMU passes a valid data pointer.
            unsafe { sink_read(opaque, $window.0, addr, data) }
        }

        unsafe extern "C" fn $write(
            opaque: *mut c_void,
            addr: hwaddr,
            _data: u64,
            _size: c_uint,
            _attrs: MemTxAttrs,
        ) -> MemTxResult {
            // SAFETY: the region was created with the device as its opaque.
            unsafe { &*opaque.cast::<SgiMcState>() }.sink_access($window.0, addr)
        }

        static $ops: sys::MemoryRegionOps = ram_like_ops($read, $write);
    };
}

sink_ops!(SINK_LOW_OPS, sink_low_read, sink_low_write, LOW_WINDOW);
sink_ops!(SINK_HIGH_OPS, sink_high_read, sink_high_write, HIGH_WINDOW);

/// A valid bank window nothing is fitted behind: reads zero, drops writes.
unsafe extern "C" fn empty_read(
    _opaque: *mut c_void,
    addr: hwaddr,
    data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    trace::trace_sgi_mc_empty_access(addr, 0);
    // SAFETY: the memory core passes writable storage.
    unsafe {
        data.write(0);
    }
    MEMTX_OK
}

unsafe extern "C" fn empty_write(
    _opaque: *mut c_void,
    addr: hwaddr,
    _data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    trace::trace_sgi_mc_empty_access(addr, 1);
    MEMTX_OK
}

/// The overlap of two valid banks: no access completes.
unsafe extern "C" fn overlap_read(
    opaque: *mut c_void,
    addr: hwaddr,
    _data: *mut u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    if !unsafe { &*opaque.cast::<SgiMcState>() }.dma_active.get() {
        log_ln!(
            Log::GuestError,
            "sgi-mc: read in overlapping banks at {addr:#x}"
        );
    }
    MEMTX_ERROR
}

unsafe extern "C" fn overlap_write(
    opaque: *mut c_void,
    addr: hwaddr,
    _data: u64,
    _size: c_uint,
    _attrs: MemTxAttrs,
) -> MemTxResult {
    // SAFETY: the region was created with the device as its opaque.
    if !unsafe { &*opaque.cast::<SgiMcState>() }.dma_active.get() {
        log_ln!(
            Log::GuestError,
            "sgi-mc: write in overlapping banks at {addr:#x}"
        );
    }
    MEMTX_ERROR
}

const fn ram_like_ops(
    read: unsafe extern "C" fn(*mut c_void, hwaddr, *mut u64, c_uint, MemTxAttrs) -> MemTxResult,
    write: unsafe extern "C" fn(*mut c_void, hwaddr, u64, c_uint, MemTxAttrs) -> MemTxResult,
) -> sys::MemoryRegionOps {
    let mut ops = sys::MemoryRegionOps::ZERO;
    ops.read_with_attrs = Some(read);
    ops.write_with_attrs = Some(write);
    ops.endianness = device_endian::DEVICE_BIG_ENDIAN;
    ops.valid.min_access_size = 1;
    ops.valid.max_access_size = 8;
    ops.impl_.min_access_size = 1;
    ops.impl_.max_access_size = 4;
    ops
}

static REG_OPS: sys::MemoryRegionOps = {
    let mut ops = ram_like_ops(reg_read, reg_write);
    ops.valid.min_access_size = 4;
    ops.valid.max_access_size = 4;
    ops.impl_.min_access_size = 4;
    ops
};
static EMPTY_OPS: sys::MemoryRegionOps = ram_like_ops(empty_read, empty_write);
static OVERLAP_OPS: sys::MemoryRegionOps = ram_like_ops(overlap_read, overlap_write);

qom_isa!(SgiMcState: SysBusDevice, DeviceState, Object);

unsafe impl ObjectType for SgiMcState {
    type Class = <SysBusDevice as ObjectType>::Class;
    const TYPE_NAME: &'static CStr = crate::TYPE_SGI_MC;
}

impl ObjectImpl for SgiMcState {
    type ParentType = SysBusDevice;

    const INSTANCE_INIT: Option<unsafe fn(ParentInit<Self>)> = Some(Self::init);
    const INSTANCE_POST_INIT: Option<fn(&Self)> = Some(Self::post_init);
    const CLASS_INIT: fn(&mut Self::Class) = Self::class_init;
}

impl_vmstate_struct!(
    RegsMigration,
    VMStateDescriptionBuilder::<RegsMigration>::new()
        .name(c"sgi-mc/regs")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(RegsMigration, cpuctrl0),
            vmstate_of!(RegsMigration, cpuctrl1),
            vmstate_of!(RegsMigration, rpss_divider),
            vmstate_of!(RegsMigration, eerom),
            vmstate_of!(RegsMigration, ctrld),
            vmstate_of!(RegsMigration, gio64_arb),
            vmstate_of!(RegsMigration, cpu_time),
            vmstate_of!(RegsMigration, lb_time),
            vmstate_of!(RegsMigration, memcfg),
            vmstate_of!(RegsMigration, cpu_memacc),
            vmstate_of!(RegsMigration, gio_memacc),
            vmstate_of!(RegsMigration, cpu_err_addr),
            vmstate_of!(RegsMigration, cpu_err_stat),
            vmstate_of!(RegsMigration, gio_err_addr),
            vmstate_of!(RegsMigration, gio_err_stat),
            vmstate_of!(RegsMigration, sys_semaphore),
            vmstate_of!(RegsMigration, lock_memory),
            vmstate_of!(RegsMigration, eisa_lock),
            vmstate_of!(RegsMigration, dma_gio_mask),
            vmstate_of!(RegsMigration, dma_gio_sub),
            vmstate_of!(RegsMigration, dma_cause),
            vmstate_of!(RegsMigration, dma_ctl),
            vmstate_of!(RegsMigration, dma_tlb_hi),
            vmstate_of!(RegsMigration, dma_tlb_lo),
            vmstate_of!(RegsMigration, dma_memadr),
            vmstate_of!(RegsMigration, dma_size),
            vmstate_of!(RegsMigration, dma_stride),
            vmstate_of!(RegsMigration, dma_gio_adr),
            vmstate_of!(RegsMigration, dma_mode),
            vmstate_of!(RegsMigration, dma_count),
            vmstate_of!(RegsMigration, dma_stdma),
            vmstate_of!(RegsMigration, semaphore),
            vmstate_of!(RegsMigration, rpss_base),
            vmstate_of!(RegsMigration, rpss_t0),
            vmstate_of!(RegsMigration, dog_t0),
            vmstate_of!(RegsMigration, int_in),
            vmstate_of!(RegsMigration, gdma_running),
            vmstate_of!(RegsMigration, gdma_lines),
            vmstate_of!(RegsMigration, gdma_addr),
        })
        .build()
);

const VMSTATE_SGI_MC: VMStateDescription<SgiMcState> =
    VMStateDescriptionBuilder::<SgiMcState>::new()
        .name(c"sgi-mc")
        .version_id(1)
        .minimum_version_id(1)
        .post_load(&SgiMcState::post_load)
        .fields(vmstate_fields! {
            vmstate_of!(SgiMcState, regs),
        })
        .build();

impl DeviceImpl for SgiMcState {
    const VMSTATE: Option<VMStateDescription<Self>> = Some(VMSTATE_SGI_MC);
    const REALIZE: Option<fn(&Self) -> util::Result<()>> = Some(Self::realize);
}

impl ResettablePhasesImpl for SgiMcState {
    const HOLD: Option<fn(&Self, ResetType)> = Some(Self::reset_hold);
}

impl SysBusDeviceImpl for SgiMcState {}

/// Give the controller the RAM its banks are cut from; call before realize.
///
/// # Safety
///
/// `s` must point to an unrealized MC and `ram` to an initialised region that
/// outlives it.
#[no_mangle]
pub unsafe extern "C" fn sgi_mc_set_ram(s: *const SgiMcState, ram: *mut sys::MemoryRegion) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.ram.set(ram);
}

/// A GIO access nothing answered: latch the address, raise the error interrupt.
///
/// # Safety
///
/// `s` must point to a realized MC.
#[no_mangle]
pub unsafe extern "C" fn sgi_mc_gio_timeout(s: *const SgiMcState, addr: u64) {
    // SAFETY: the caller passes a valid device.
    unsafe { &*s }.gio_timeout(addr);
}

/// The engine's view of the machine: main memory behind the banks, and GIO.
struct McBus<'a>(&'a SgiMcState);

impl Bus for McBus<'_> {
    fn backed(&self, phys: u64, len: u64) -> bool {
        let end = phys.saturating_add(len);
        [LOW_WINDOW, HIGH_WINDOW]
            .iter()
            .any(|w| phys >= w.0 && end <= w.1)
    }

    fn read(&mut self, phys: u64, buf: &mut [u8]) -> bool {
        // SAFETY: `buf` is valid for its length for the call.
        let res = unsafe {
            sys::address_space_read_full(
                addr_of!(sys::address_space_memory),
                phys,
                MEMTXATTRS_UNSPECIFIED,
                buf.as_mut_ptr().cast::<c_void>(),
                buf.len() as hwaddr,
            )
        };
        res == MEMTX_OK
    }

    fn write(&mut self, phys: u64, buf: &[u8]) -> bool {
        // SAFETY: `buf` is valid for its length for the call.
        let res = unsafe {
            sys::address_space_write(
                addr_of!(sys::address_space_memory),
                phys,
                MEMTXATTRS_UNSPECIFIED,
                buf.as_ptr().cast::<c_void>(),
                buf.len() as hwaddr,
            )
        };
        res == MEMTX_OK
    }

    fn gio_write(&mut self, adr: u32, data: &[u8]) -> bool {
        let Some(t) = self.0.target(adr) else {
            self.0.gio_timeout(u64::from(adr));
            return false;
        };
        // SAFETY: the board registered the callback with this opaque.
        t.ops
            .write
            .is_some_and(|f| unsafe { f(t.opaque, adr, data.as_ptr(), data.len() as u32) })
    }

    fn gio_read(&mut self, adr: u32, data: &mut [u8]) -> bool {
        let Some(t) = self.0.target(adr) else {
            self.0.gio_timeout(u64::from(adr));
            return false;
        };
        // SAFETY: the board registered the callback with this opaque.
        t.ops
            .read
            .is_some_and(|f| unsafe { f(t.opaque, adr, data.as_mut_ptr(), data.len() as u32) })
    }
}

/// Register a board's GIO window with the DMA engine; false if it is refused.
///
/// # Safety
///
/// `s` must point to an MC and `ops` to a table whose callbacks stay valid
/// with `opaque` for the machine's life.
#[no_mangle]
pub unsafe extern "C" fn sgi_mc_gdma_register_target(
    s: *const SgiMcState,
    base: u32,
    size: u32,
    ops: *const SgiMcGdmaOps,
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
