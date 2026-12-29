// SPDX-License-Identifier: BSD-3-Clause
//! The command processor: it pulls PM4 packets from the ring and from up to
//! two levels of indirect buffer in host memory, applies register writes to
//! the state block and hands draws and clears on as `Op`s.
//!
//! Behaviour is established for the R5xx by AMD's R5xx Acceleration guide
//! (sections 5.4 to 5.11, 6.1 and the CP register tables) and is a software
//! expectation for the R300: the guide's introduction says much of it applies
//! to R3xx, and the IRIX driver's ring programming matches it. Where nothing
//! says, the engine refuses and reports it with an `Event::Note`, once per
//! cause. It never guesses.

use std::collections::{HashSet, VecDeque};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

use crate::mem::{read_dwords, write_dword, BufSwap, HostMem};
use crate::monitor::{self, Monitor};
use crate::packet::{self, op, Header};
use crate::regs::{self, rb_cntl};
use crate::scanout::Head;
use crate::snap::{Get, Put};
use crate::state::{Chip, State, WINDOW};
use crate::twod;
use sgi_engine::{Event, Idle, Pump, Read, Write};

/// Packets and dwords one call pulls before the rest waits for `run` or
/// `advance`, so a guest's long buffers cannot hold a vCPU.
const PULL_PACKETS: usize = 4096;
const PULL_DWORDS: u64 = 1 << 18;
/// Deferred groups held before parsing stops: a stream can add one every four dwords.
const DEFERRED_CAP: usize = 1024;
/// Draws held for the back end before the CP stops pulling, counted in ops and dwords.
const OPS_CAP: usize = 4096;
const QUEUED_CAP: u64 = 1 << 24;
const EVENT_CAP: usize = 256;
/// Distinct causes noted before further ones are dropped, so guest input cannot grow the set.
const NOTE_CAP: usize = 1024;

/// One frame of the fixed 60 Hz timing both heads keep.
const FRAME_NS: u64 = 1_000_000_000 / 60;
/// `CRTC_CRNT_FRAME` is 21 bits wide (Linux's `max_vblank_count` for these chips).
const FRAME_COUNT_MASK: u64 = 0x1f_ffff;

/// A draw or clear for the back end, in stream order. `generation` is the
/// state block's `generation()` when the packet was parsed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Op {
    pub opcode: u8,
    pub header: u32,
    pub body: Vec<u32>,
    /// What `INDX_BUFFER` fetched through the second indirect buffer.
    pub payload: Vec<u32>,
    pub generation: u64,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    pub packets: u64,
    pub dwords: u64,
    pub refused: u64,
    pub bus_faults: u64,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Level {
    Ring,
    Ib1,
    Ib2,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    Off,
    Pio,
    Bm,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Step {
    Ran,
    Empty,
    Blocked,
}

/// What the stream asked for behind draws the device has not finished.
struct Deferred {
    /// The newest batch that has to retire first.
    after: u64,
    /// Scratch register, value and where it is written back, as the fence was parsed.
    scratch: Vec<(usize, u32, Option<u64>)>,
    fire: u32,
    /// Where write-backs go has changed since: a later write is a group of its own.
    sealed: bool,
}

struct Ib {
    base: u64,
    len: u32,
    pos: u32,
}

// Keys for `Event::Note`.
const N_WIDTH: u8 = 0;
const N_UNDEFINED: u8 = 1;
const N_OPCODE: u8 = 2;
const N_UNMODELLED: u8 = 3;
const N_MODE: u8 = 4;
const N_IB: u8 = 5;
const N_WAIT: u8 = 6;
const N_PACKET: u8 = 7;
const N_STATUS: u8 = 8;
const N_ENGINE: u8 = 9;

/// Register writes that start something this part does not model.
const UNMODELLED: &[(u32, &str)] = &[
    (0x728, "a CP GUI DMA command"),
    (0x7cc, "a CP video DMA command"),
    (0x4f3c, "the Z-mask RAM data port"),
    (0x4f4c, "the Hi-Z RAM data port"),
    (0x4f5c, "the Z-pass counter write-back"),
];

fn scratch_index(off: u32) -> Option<usize> {
    (regs::SCRATCH_REG0..regs::SCRATCH_REG0 + 4 * regs::SCRATCH_COUNT)
        .contains(&off)
        .then(|| ((off - regs::SCRATCH_REG0) / 4) as usize)
}

pub struct Cp<M: HostMem> {
    mem: M,
    chip: Chip,
    ops_cap: usize,
    st: State,
    rptr: u32,
    wptr: u32,
    since_wb: u64,
    last_wb: Option<u32>,
    ib: [Option<Ib>; 2],
    me_ram: Box<[u64]>,
    me_addr: u32,
    me_hi: u32,
    int_status: u32,
    stalled: bool,
    hung: bool,
    hang_why: Option<String>,
    /// A GA_SOFT_RESET has reset the 3D state; the engine drops what it holds of it.
    reset_3d: bool,
    // Set while one packet executes.
    exec: Level,
    ib_start: Option<Level>,
    wait: bool,
    ops: VecDeque<Op>,
    queued: u64,
    issued: u64,
    retired: u64,
    rptr_wb: Option<u32>,
    scratch_wb: [Option<u32>; 8],
    fire: u32,
    deferred: VecDeque<Deferred>,
    /// The newest batch holding a draw the stream has passed, and the newest one retired.
    behind: u64,
    done: u64,
    /// What a scratch register reads while a write of it is deferred.
    shown: [u32; 8],
    /// A draw waits for room on the device: nothing past it is parsed.
    draw_waiting: bool,
    levels: Arc<AtomicU64>,
    events: VecDeque<Event>,
    noted: HashSet<(u8, u32)>,
    fault: Mutex<Option<String>>,
    fault_posted: bool,
    stats: Stats,
    /// Device time as of the last pump, for the head timing registers.
    now_ns: u64,
    /// Per head, the last frame whose first blank line is accounted for while the head runs and
    /// its vertical-blank interrupt is enabled; `None` while either is off.
    vb_seen: [Option<i64>; 2],
    /// Per head, a flip the driver started with the offset lock: `i64::MAX` while locked, else
    /// the frame whose first blank line was the last before the unlock.
    flip: [Option<i64>; 2],
    /// The monitor on the DDC pads, if the shell attached one.
    mon: Monitor,
    /// A doorbell holds the stream until the host collects (`set_gate`).
    gate: bool,
    /// Nothing is pulled: a doorbell has rung and the host has not yet collected.
    held: bool,
    /// The host's own hold, which a ring rebase does not end.
    trap_held: bool,
    /// A doorbell has rung since the host last asked.
    collect_wanted: bool,
}

impl<M: HostMem> Cp<M> {
    pub fn new(mem: M) -> Cp<M> {
        Cp::with_chip(mem, Chip::R3xx)
    }

    pub fn with_chip(mem: M, chip: Chip) -> Cp<M> {
        Cp {
            mem,
            chip,
            ops_cap: OPS_CAP,
            st: State::with_chip(chip),
            rptr: 0,
            wptr: 0,
            since_wb: 0,
            last_wb: None,
            ib: [None, None],
            me_ram: vec![0; 256].into_boxed_slice(),
            me_addr: 0,
            me_hi: 0,
            int_status: 0,
            stalled: false,
            hung: false,
            hang_why: None,
            reset_3d: false,
            exec: Level::Ring,
            ib_start: None,
            wait: false,
            ops: VecDeque::new(),
            queued: 0,
            issued: 0,
            retired: 0,
            rptr_wb: None,
            scratch_wb: [None; 8],
            fire: 0,
            deferred: VecDeque::new(),
            behind: 0,
            done: 0,
            shown: [0; 8],
            draw_waiting: false,
            levels: Arc::new(AtomicU64::new(0)),
            events: VecDeque::new(),
            noted: HashSet::new(),
            fault: Mutex::new(None),
            fault_posted: false,
            stats: Stats::default(),
            now_ns: 0,
            vb_seen: [None; 2],
            flip: [None; 2],
            mon: Monitor::new(0),
            gate: false,
            held: false,
            trap_held: false,
            collect_wanted: false,
        }
    }

    /// Attach a monitor (`monitor::ON_VGA`, `ON_DVI`) to a card that has none: its DDC pads then
    /// carry a slave and its extra registers exist. Before the first access.
    pub fn attach_monitor(&mut self, flags: u64) {
        self.mon = Monitor::new(flags);
        self.st.define(monitor::REGS.iter().map(|&(o, _)| o));
    }

    /// Power-on state; clears a fault. Posts `Event::Irq` if a line was up.
    pub fn reset(&mut self) {
        // Every field is named, so a new one cannot be missed here.
        let Cp {
            mem: _,
            chip,
            ops_cap: _,
            st,
            rptr,
            wptr,
            since_wb,
            last_wb,
            ib,
            me_ram,
            me_addr,
            me_hi,
            int_status,
            stalled,
            hung,
            hang_why,
            reset_3d,
            exec,
            ib_start,
            wait,
            ops,
            queued,
            issued,
            retired,
            rptr_wb,
            scratch_wb,
            fire,
            deferred,
            behind,
            done,
            shown,
            draw_waiting,
            levels: _,
            events,
            noted,
            fault,
            fault_posted,
            stats,
            now_ns: _,
            vb_seen,
            flip,
            mon,
            gate: _,
            held,
            trap_held,
            collect_wanted,
        } = self;
        let memory = st.memory();
        *st = State::with_chip(*chip);
        st.set_memory(memory);
        if mon.attached() {
            st.define(monitor::REGS.iter().map(|&(o, _)| o));
        }
        mon.restart([0; 2]);
        (*rptr, *wptr, *since_wb, *last_wb, *ib) = (0, 0, 0, None, [None, None]);
        me_ram.fill(0);
        (*me_addr, *me_hi, *int_status) = (0, 0, 0);
        (*vb_seen, *flip) = ([None; 2], [None; 2]);
        (*stalled, *hung, *exec, *ib_start, *wait) = (false, false, Level::Ring, None, false);
        (*hang_why, *reset_3d) = (None, false);
        ops.clear();
        (*queued, *issued, *retired) = (0, 0, 0);
        (*rptr_wb, *scratch_wb, *fire) = (None, [None; 8], 0);
        deferred.clear();
        // The batches still in flight carry nothing of the new stream.
        (*behind, *shown, *draw_waiting) = (*done, [0; 8], false);
        events.clear();
        noted.clear();
        *fault.get_mut().unwrap() = None;
        (*fault_posted, *stats) = (false, Stats::default());
        (*held, *trap_held, *collect_wanted) = (false, false, false);
        self.update_levels();
    }

    /// The interrupt line as a level, from an atomic, for a shell that reads it
    /// without the engine (`irq_levels` of the engine interface).
    pub fn irq_source(&self) -> Arc<AtomicU64> {
        self.levels.clone()
    }

    pub fn irq_levels(&self) -> u64 {
        self.levels.load(Ordering::Acquire)
    }

    /// The board memory size, for the configuration registers.
    pub fn set_memory(&mut self, bytes: u64) {
        self.st.set_memory(bytes);
    }

    pub fn mem(&self) -> &M {
        &self.mem
    }

    /// Draws held for the back end before the pull stops. A back end that reads the live
    /// state when it runs an op sets 1, so a later packet has not changed it by then.
    pub fn set_ops_cap(&mut self, n: usize) {
        self.ops_cap = n.clamp(1, OPS_CAP);
    }

    pub fn state(&self) -> &State {
        &self.st
    }

    pub fn stats(&self) -> Stats {
        self.stats
    }

    pub fn fault(&self) -> Option<String> {
        self.fault.lock().unwrap().clone()
    }

    /// Stop the engine from outside; the first fault stays.
    pub fn fail(&self, why: &str) {
        self.fault
            .lock()
            .unwrap()
            .get_or_insert_with(|| why.to_string());
    }

    /// Whether a 3D soft reset happened since the last call.
    pub fn take_reset_3d(&mut self) -> bool {
        std::mem::take(&mut self.reset_3d)
    }

    fn faulted(&self) -> bool {
        self.fault.lock().unwrap().is_some()
    }

    // `fail` takes `&self`, so its event is posted by the next call that can.
    fn post_fault(&mut self) {
        if !self.fault_posted {
            if let Some(why) = self.fault() {
                self.fault_posted = true;
                self.post(Event::DeviceFault(why));
            }
        }
    }

    /// The display raised interrupt status bits (a vertical sync, say).
    pub fn raise_status(&mut self, bits: u32) {
        self.int_status |= bits;
        self.update_levels();
    }

    /// Report something the engine refused or did not model, once per text.
    pub fn note_text(&mut self, text: String) {
        let key = text.bytes().fold(0x811c_9dc5u32, |h, b| {
            (h ^ b as u32).wrapping_mul(0x0100_0193)
        });
        self.note(N_ENGINE, key, || text);
    }

    #[cfg(test)]
    pub fn notes_recorded(&self) -> usize {
        self.noted.len()
    }

    /// Post an event the back end raised (a vertex fetch that reached no memory).
    pub fn post_event(&mut self, e: Event) {
        self.post(e);
    }

    /// Why the stream stopped for good (a failed fetch or a packet longer than the ring), if it did.
    pub fn hang_reason(&self) -> Option<String> {
        self.hung.then(|| {
            self.hang_why
                .clone()
                .unwrap_or_else(|| "the stream was stopped when the state was saved".into())
        })
    }

    /// Hold the stream at every doorbell until the host calls `release`: the host collects the
    /// guest's stores first. Off, nothing holds.
    pub fn set_gate(&mut self, on: bool) {
        self.gate = on;
        if !on {
            self.release();
        }
    }

    /// Whether a doorbell has rung since the last call; clears the answer.
    pub fn take_collect_wanted(&mut self) -> bool {
        std::mem::take(&mut self.collect_wanted)
    }

    /// Whether a hold is in force: nothing is pulled.
    pub fn held(&self) -> bool {
        self.held || self.trap_held
    }

    /// Hold the stream until `release`, with no doorbell to ask about.
    pub fn hold(&mut self) {
        self.trap_held = true;
    }

    /// End both holds, and forget a doorbell nobody has asked about.
    pub fn release(&mut self) {
        self.trap_held = false;
        self.release_doorbell();
    }

    fn release_doorbell(&mut self) {
        (self.held, self.collect_wanted) = (false, false);
    }

    /// Let a stream that waited for the back end go on once it has retired everything.
    pub fn resume_if_idle(&mut self) {
        if self.stalled && self.pending() == 0 && !self.behind_device() {
            self.stalled = false;
        }
    }

    /// A draw the stream has passed is in batch `serial`: what follows waits for it.
    pub fn draws_behind(&mut self, serial: u64) {
        self.behind = self.behind.max(serial);
    }

    /// Whether a draw the stream has passed has yet to retire.
    pub fn behind_device(&self) -> bool {
        self.behind > self.done
    }

    pub fn set_draw_waiting(&mut self, waiting: bool) {
        self.draw_waiting = waiting;
    }

    /// Batch `serial` retired: give the host what waited for it, in stream order.
    pub fn complete(&mut self, serial: u64) {
        self.done = self.done.max(serial);
        while !self.faulted() && self.deferred.front().is_some_and(|d| d.after <= self.done) {
            let d = self.deferred.pop_front().unwrap();
            // What was asked for before the draws goes first, so it cannot land on top.
            self.write_back();
            let mut scratch = d.scratch;
            // Register order within a group, as `write_back` stores.
            scratch.sort_by_key(|w| w.0);
            for (i, v, at) in scratch {
                self.shown[i] = v;
                if let Some(at) = at {
                    self.store(at, v, BufSwap::None);
                }
            }
            self.int_status |= d.fire;
            self.update_levels();
        }
    }

    /// Parse what a wait for work now finished held back, and write back what it asks for.
    pub fn pass_wait(&mut self) {
        if !self.stalled {
            return;
        }
        self.resume_if_idle();
        self.pull(PULL_PACKETS);
        self.write_back();
        if !self.faulted() {
            self.int_status |= std::mem::take(&mut self.fire);
        }
        self.update_levels();
    }

    /// Drop what waits for the batches in flight: a reset or a load took the stream away.
    pub fn forget_deferred(&mut self) {
        // A register whose write is dropped reads as it did before the write.
        for i in 0..self.shown.len() {
            if self.scratch_deferred(i) {
                self.st
                    .set(regs::SCRATCH_REG0 + 4 * i as u32, self.shown[i]);
            }
        }
        self.deferred.clear();
        self.behind = self.done;
        self.draw_waiting = false;
    }

    /// The group that waits for the newest batch the stream has passed.
    fn group(&mut self) -> &mut Deferred {
        let ends = |d: &Deferred| d.sealed || d.after != self.behind;
        if self.deferred.back().is_none_or(ends) {
            self.deferred.push_back(Deferred {
                after: self.behind,
                scratch: Vec::new(),
                fire: 0,
                sealed: false,
            });
        }
        self.deferred.back_mut().expect("pushed above")
    }

    /// The CP's state for a snapshot. Only with no op pending: the back end
    /// has retired everything, so no packet is half done.
    pub fn save(&self) -> Result<Vec<u8>, String> {
        if self.pending() > 0 || !self.ops.is_empty() || self.behind_device() {
            return Err("the command processor still holds ops".into());
        }
        let mut p = Put::default();
        self.st.save(&mut p);
        p.words(&[self.rptr, self.wptr]);
        p.u64(self.since_wb);
        p.opt32(self.last_wb);
        for ib in &self.ib {
            p.u32(ib.is_some() as u32);
            let (b, l, o) = ib.as_ref().map_or((0, 0, 0), |i| (i.base, i.len, i.pos));
            p.u64(b);
            p.words(&[l, o]);
        }
        self.me_ram.iter().for_each(|&w| p.u64(w));
        p.words(&[self.me_addr, self.me_hi, self.int_status, self.fire]);
        p.words(&[self.stalled as u32, self.hung as u32]);
        p.opt32(self.rptr_wb);
        self.scratch_wb.iter().for_each(|&w| p.opt32(w));
        Ok(p.0)
    }

    /// Take a state back; the caller resets on an error.
    pub fn load(&mut self, bytes: &[u8]) -> Result<(), String> {
        // Read and check everything into locals first: a refused state leaves this one untouched.
        let mut g = Get(bytes);
        let mut st = State::with_chip(self.chip);
        st.set_memory(self.st.memory());
        if self.mon.attached() {
            st.define(monitor::REGS.iter().map(|&(o, _)| o));
        }
        st.load(&mut g)?;
        let (rptr, wptr) = (g.u32()?, g.u32()?);
        let since_wb = g.u64()?;
        let last_wb = g.opt32()?;
        let mut ib = [None, None];
        for slot in ib.iter_mut() {
            let some = g.u32()? != 0;
            let (base, len, pos) = (g.u64()?, g.u32()?, g.u32()?);
            *slot = (some && pos <= len).then_some(Ib { base, len, pos });
        }
        let mut me_ram = vec![0u64; 256].into_boxed_slice();
        for w in me_ram.iter_mut() {
            *w = g.u64()?;
        }
        let (me_addr, me_hi, int_status, fire) = (g.u32()?, g.u32()?, g.u32()?, g.u32()?);
        if me_addr > 0xff || me_hi > 0xff {
            return Err("saved microcode RAM address is out of range".into());
        }
        let (stalled, hung) = (g.u32()? != 0, g.u32()? != 0);
        let rptr_wb = g.opt32()?;
        let mut scratch_wb = [None; 8];
        for w in scratch_wb.iter_mut() {
            *w = g.opt32()?;
        }
        g.end()?;
        let size = 2 << rb_cntl::bufsz(st.reg(regs::CP_RB_CNTL)).clamp(2, 22);
        if rptr >= size || wptr >= size {
            return Err("saved ring pointers are outside the ring".into());
        }
        self.mon
            .restart([st.reg(monitor::GPIO_VGA_DDC), st.reg(monitor::GPIO_DVI_DDC)]);
        self.st = st;
        (self.rptr, self.wptr, self.since_wb, self.last_wb) = (rptr, wptr, since_wb, last_wb);
        (self.ib, self.me_ram, self.me_addr, self.me_hi) = (ib, me_ram, me_addr, me_hi);
        (self.int_status, self.fire, self.stalled, self.hung) = (int_status, fire, stalled, hung);
        (self.rptr_wb, self.scratch_wb) = (rptr_wb, scratch_wb);
        (self.exec, self.ib_start, self.wait) = (Level::Ring, None, false);
        self.ops.clear();
        (self.queued, self.issued, self.retired) = (0, 0, 0);
        self.forget_deferred();
        // The next pump finds the frame the restored clock is in, without raising an event for it.
        (self.vb_seen, self.flip) = ([None; 2], [None; 2]);
        self.release();
        self.update_levels();
        Ok(())
    }

    // Back-end side.

    /// Move up to `max` ops out, oldest first.
    pub fn drain_ops(&mut self, out: &mut Vec<Op>, max: usize) {
        for _ in 0..max.min(self.ops.len()) {
            let op = self.ops.pop_front().unwrap();
            self.queued -= (op.body.len() + op.payload.len()) as u64;
            out.push(op);
        }
    }

    /// The back end finished `n` ops. What waits for idle goes on at the next
    /// `advance`.
    pub fn retire(&mut self, n: u64) {
        self.retired = (self.retired + n).min(self.issued);
    }

    /// Ops issued and not yet retired.
    pub fn pending(&self) -> u64 {
        self.issued - self.retired
    }

    // Engine interface.

    pub fn access_waits(&self, _off: u32, _bits: u32, _write: bool) -> bool {
        false
    }

    pub fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        match self.decode_write(off, bits, val) {
            Ok(to) => self.write_decoded(to),
            Err(refused) => refused,
        }
    }

    /// The register and whole value a host write reaches, through a narrow access or `MM_DATA`;
    /// `None` if it reaches none.
    pub fn decode_write(
        &mut self,
        off: u32,
        bits: u32,
        val: u64,
    ) -> Result<Option<(u32, u32)>, Write> {
        if self.faulted() {
            return Err(Write::Fault);
        }
        let (off, val) = match self.merge_part(off, bits, val) {
            Some(whole) => whole,
            None if bits < 32 => return Err(Write::Fault),
            None if !self.access_ok(off, bits) => return Err(Write::Fault),
            None => (off, val),
        };
        Ok(self.reach(off).map(|off| (off, val as u32)))
    }

    /// The host write `decode_write` gave.
    pub fn write_decoded(&mut self, to: Option<(u32, u32)>) -> Write {
        if self.faulted() {
            return Write::Fault;
        }
        if let Some((off, val)) = to {
            self.write_reg(off, val, false, false);
        }
        self.pull(PULL_PACKETS);
        Write::Done
    }

    pub fn read(&mut self, off: u32, bits: u32) -> Read {
        if self.faulted() {
            return Read::Fault;
        }
        let Some((whole, shift)) = self.part(off, bits) else {
            return Read::Fault;
        };
        if !self.st.defined(whole) {
            self.note(N_UNDEFINED, whole, || {
                format!("R300: read of undefined register {whole:#x}")
            });
            return Read::Value(0);
        }
        let v = self.reg_value(whole) >> shift;
        Read::Value(if bits < 32 {
            v as u64 & ((1 << bits) - 1)
        } else {
            v as u64
        })
    }

    /// The register `MM_DATA` reaches: the one `MM_INDEX` names. Bit 31, the form for board memory
    /// through the window, and the port's own offsets are refused and noted.
    fn mm_target(&mut self) -> Option<u32> {
        let idx = self.st.reg(monitor::MM_INDEX);
        let t = idx & 0xfffc;
        if idx >> 16 != 0 || t == monitor::MM_INDEX || t == monitor::MM_DATA {
            self.note(N_UNMODELLED, monitor::MM_INDEX, || {
                format!("R300: MM_DATA with MM_INDEX {idx:#x} is not modelled; it reaches nothing")
            });
            return None;
        }
        Some(t)
    }

    /// The register a write at `off` lands in: `MM_DATA` stands for the one `MM_INDEX` names.
    pub(crate) fn reach(&mut self, off: u32) -> Option<u32> {
        if off == monitor::MM_DATA && self.mon.attached() {
            self.mm_target()
        } else {
            Some(off)
        }
    }

    /// A register as a read gives it.
    fn reg_value(&mut self, off: u32) -> u32 {
        match off {
            regs::CP_RB_RPTR => self.rptr,
            regs::CP_RB_WPTR => self.wptr,
            regs::GEN_INT_STATUS => self.int_status,
            regs::CP_STAT => self.cp_stat(),
            regs::RBBM_STATUS => self.rbbm_status(),
            regs::MC_STATUS => regs::MC_STATUS_IDLE,
            regs::CRTC_STATUS => self.head_timing(Head::One).1,
            regs::CRTC2_STATUS => self.head_timing(Head::Two).1,
            regs::CRTC_CRNT_FRAME => self.frame_count(Head::One),
            regs::CRTC2_CRNT_FRAME => self.frame_count(Head::Two),
            regs::CRTC_OFFSET => self.offset_value(Head::One),
            regs::CRTC2_OFFSET => self.offset_value(Head::Two),
            regs::CRTC_VLINE => self.head_timing(Head::One).0,
            regs::CRTC2_VLINE => self.head_timing(Head::Two).0,
            regs::VAP_PVS_VECTOR_INDX => self.st.pvs_position().0,
            monitor::MM_DATA if self.mon.attached() => match self.mm_target() {
                Some(t) => match self.read(t, 32) {
                    Read::Value(v) => v as u32,
                    _ => 0,
                },
                None => 0,
            },
            o if scratch_index(o).is_some_and(|i| self.scratch_deferred(i)) => {
                self.shown[scratch_index(o).expect("checked above")]
            }
            _ => self.mon.read(off, self.st.readback(off)),
        }
    }

    fn scratch_deferred(&self, i: usize) -> bool {
        self.deferred
            .iter()
            .any(|d| d.scratch.iter().any(|w| w.0 == i))
    }

    /// A running head's lines a frame and shown lines.
    fn head_lines(&self, head: Head) -> Option<(u64, u64)> {
        let (gen, vtd) = match head {
            Head::One => (0x50, 0x208),
            Head::Two => (0x3f8, 0x308),
        };
        if self.st.reg(gen) >> 25 & 1 == 0 {
            return None;
        }
        let v = self.st.reg(vtd);
        Some((u64::from(v & 0x7ff) + 1, u64::from(v >> 16 & 0x7ff) + 1))
    }

    /// A head's line counter and vertical blank bit at the last pump. *Approximation*: a fixed
    /// 60 Hz frame, phase from device time, not the enable edge.
    fn head_timing(&self, head: Head) -> (u32, u32) {
        let Some((total, disp)) = self.head_lines(head) else {
            return (0, 0);
        };
        let line = self.now_ns % FRAME_NS * total / FRAME_NS;
        ((line as u32) << 16, u32::from(line >= disp))
    }

    /// `CRTC_CRNT_FRAME`: frames of device time, stepping where the line counter wraps.
    /// *Approximation*: no source says where it starts or what it reads while stopped.
    fn frame_count(&self, head: Head) -> u32 {
        match self.head_lines(head) {
            Some(_) => ((self.now_ns / FRAME_NS) & FRAME_COUNT_MASK) as u32,
            None => 0,
        }
    }

    /// When in a frame a running head's first blank line comes: the instant `head_timing`'s
    /// blank bit rises. None for a stopped head and one that shows every line.
    fn blank_start(&self, head: Head) -> Option<u64> {
        let (total, disp) = self.head_lines(head)?;
        (disp < total).then(|| (disp * FRAME_NS).div_ceil(total))
    }

    /// The frame (-1 before the first) whose first blank line is the latest at or before now.
    fn latest_blank(&self, start: u64) -> i64 {
        let frame = (self.now_ns / FRAME_NS) as i64;
        frame - i64::from(self.now_ns % FRAME_NS < start)
    }

    /// `CRTC_OFFSET` as read: bit 30 is "update pending" from a locked store until the first blank
    /// line after the unlock. *Approximation*: the new offset shows at once, not at that line.
    fn offset_value(&self, head: Head) -> u32 {
        let i = head as usize;
        let pending = self.flip[i].is_some_and(|f| {
            self.blank_start(head)
                .is_some_and(|start| self.latest_blank(start) <= f)
        });
        let off = if i == 0 {
            regs::CRTC_OFFSET
        } else {
            regs::CRTC2_OFFSET
        };
        self.st.readback(off) & !regs::OFFSET_PENDING
            | if pending { regs::OFFSET_PENDING } else { 0 }
    }

    fn flip_write(&mut self, head: Head, val: u32) {
        let i = head as usize;
        if val & regs::OFFSET_LOCK != 0 {
            self.flip[i] = Some(i64::MAX);
        } else if self.flip[i] == Some(i64::MAX) {
            self.flip[i] = self.blank_start(head).map(|s| self.latest_blank(s));
        }
    }

    /// Raise a head's vertical-blank status once for the first blank lines since the last look.
    /// Only a running head with its enable set is watched (*approximation*, see the manual page).
    fn vblank_sync(&mut self) {
        let cntl = self.st.reg(regs::GEN_INT_CNTL);
        for (i, head, bit) in [
            (0, Head::One, regs::INT_CRTC_VBLANK),
            (1, Head::Two, regs::INT_CRTC2_VBLANK),
        ] {
            let latest = self
                .blank_start(head)
                .filter(|_| cntl & bit != 0)
                .map(|start| self.latest_blank(start));
            match (latest, self.vb_seen[i]) {
                (Some(l), Some(seen)) if l <= seen => continue,
                (Some(_), Some(_)) => self.int_status |= bit,
                _ => {}
            }
            self.vb_seen[i] = latest;
        }
        self.update_levels();
    }

    /// The next first blank line of a head that is waiting for one.
    fn next_blank(&self) -> Option<u64> {
        [Head::One, Head::Two]
            .into_iter()
            .zip(self.vb_seen)
            .filter_map(|(head, seen)| {
                let start = self.blank_start(head).filter(|_| seen.is_some())?;
                Some((self.latest_blank(start) + 1) as u64 * FRAME_NS + start)
            })
            .min()
    }

    /// The aligned register an 8-, 16- or 32-bit access at `off` lies in and its first bit.
    fn part(&mut self, off: u32, bits: u32) -> Option<(u32, u32)> {
        if matches!(bits, 8 | 16) && off.is_multiple_of(bits / 8) && off < WINDOW {
            return Some((off & !3, (off & 3) * 8));
        }
        self.access_ok(off, bits).then_some((off, 0))
    }

    /// A byte or halfword store as the whole register it changes. A register with a write effect
    /// or a computed value takes whole words only, as merging would repeat or lose the effect.
    fn merge_part(&mut self, off: u32, bits: u32, val: u64) -> Option<(u32, u64)> {
        if bits >= 32 {
            return None;
        }
        let (whole, shift) = self.part(off, bits)?;
        let aperture = (0x1000..0x1400).contains(&whole);
        let scratch =
            (regs::SCRATCH_REG0..regs::SCRATCH_REG0 + 4 * regs::SCRATCH_COUNT).contains(&whole);
        let effect = matches!(
            whole,
            regs::GEN_INT_STATUS
                | regs::GEN_INT_CNTL
                | regs::CP_RB_WPTR
                | regs::CP_RB_RPTR_WR
                | regs::CP_CSQ_CNTL
                | regs::CP_ME_RAM_ADDR
                | regs::RBBM_SOFT_RESET
                | regs::GA_SOFT_RESET
                | regs::WAIT_UNTIL
                | regs::PALETTE_DATA
                | monitor::PALETTE_30_DATA
                | monitor::MM_DATA
                | regs::CP_ME_RAM_DATAH
                | regs::CP_ME_RAM_DATAL
                | regs::CP_IB_BUFSZ
                | regs::CP_IB2_BUFSZ
                | regs::VAP_PVS_VECTOR_DATA
                | regs::VAP_PVS_VECTOR_DATA_128
        ) || UNMODELLED.iter().any(|(o, _)| *o == whole);
        if !self.st.defined(whole) || aperture || scratch || effect {
            self.note(N_WIDTH, off ^ bits << 24, || {
                format!("R300: {bits}-bit write at {off:#x}; this register takes whole words only")
            });
            return None;
        }
        let mask = ((1u32 << bits) - 1) << shift;
        let old = self.reg_value(whole);
        Some((
            whole,
            ((old & !mask) | ((val as u32) << shift & mask)) as u64,
        ))
    }

    /// Pull up to `max_ops` packets; the number run.
    pub fn run(&mut self, max_ops: usize) -> usize {
        self.pull(max_ops)
    }

    /// The pump: resume a wait for idle, pull what the stream still holds, then
    /// the write-backs, then the interrupts that follow from them.
    pub fn advance(&mut self, now_ns: u64) -> Pump {
        self.now_ns = now_ns;
        self.post_fault();
        self.resume_if_idle();
        self.pull(PULL_PACKETS);
        self.write_back();
        if !self.faulted() {
            self.int_status |= std::mem::take(&mut self.fire);
        }
        self.vblank_sync();
        Pump {
            idle: self.idle(),
            events: !self.events.is_empty(),
            next_deadline: self.next_blank(),
            irq_levels: self.irq_levels(),
        }
    }

    /// Move device time for a register that reads it, without running anything.
    pub fn set_time(&mut self, now_ns: u64) {
        self.now_ns = now_ns;
        self.vblank_sync();
    }

    pub fn wait_idle(&mut self, now_ns: u64, _budget_ns: u64) -> Idle {
        self.advance(now_ns).idle
    }

    pub fn drain_events(&mut self, out: &mut Vec<Event>, max: usize) {
        self.post_fault();
        for _ in 0..max.min(self.events.len()) {
            out.push(self.events.pop_front().unwrap());
        }
    }

    pub fn idle(&self) -> Idle {
        if self.faulted() {
            Idle::Faulted
        } else if self.pending() > 0
            || self.behind_device()
            || !self.ops.is_empty()
            || self.rptr_wb.is_some()
            || self.scratch_wb.iter().any(Option::is_some)
            || self.fire != 0
        {
            Idle::Working
        } else if self.hung {
            Idle::Stopped
        } else if self.cp_active() {
            Idle::Working
        } else {
            Idle::Yes
        }
    }

    // Registers.

    fn access_ok(&mut self, off: u32, bits: u32) -> bool {
        if bits == 32 && off.is_multiple_of(4) && off < WINDOW {
            return true;
        }
        self.note(N_WIDTH, off ^ bits << 24, || {
            format!("R300: {bits}-bit access at {off:#x}; only aligned 32-bit access is taken")
        });
        false
    }

    /// `ring` is true for a write a packet makes; `last` that it is the final
    /// register write of its packet.
    fn write_reg(&mut self, off: u32, val: u32, ring: bool, last: bool) {
        let Some(off) = self.reach(off) else {
            return;
        };
        // A fence already parsed goes where these pointed then.
        if matches!(off, regs::SCRATCH_ADDR | regs::SCRATCH_UMSK) {
            self.write_back();
            if let Some(d) = self.deferred.back_mut() {
                d.sealed = true;
            }
        }
        let before = self.st.readback(off);
        if !self.st.write(off, val) {
            self.note(N_UNDEFINED, off, || {
                format!("R300: write of {val:#x} to undefined register {off:#x}")
            });
            return;
        }
        self.mon.write(off, val);
        // Queued with the draws, so the two engines' stores keep the stream's order.
        if let Some(blit) = twod::write(&mut self.st, off, val) {
            self.emit(0, twod::OP, &blit, Vec::new());
        }
        if off == twod::UNNAMED_1700 {
            self.note(N_UNMODELLED, off, || {
                format!("R300: write of {val:#x} to {off:#x}, whose role is unknown, is kept")
            });
        }
        if regs::is_unnamed_rom_reg(off) {
            self.note(N_UNMODELLED, off, || {
                format!(
                    "R300: write to {off:#x}, which no source names, is stored and has no effect"
                )
            });
        }
        if let Some((_, what)) = UNMODELLED.iter().find(|(o, _)| *o == off) {
            self.note(N_UNMODELLED, off, || {
                format!("R300: write to {off:#x} starts {what}, which is not modelled")
            });
        } else if (0x1000..0x1400).contains(&off) {
            self.note(N_UNMODELLED, 0x1000, || {
                "R300: write to a CP PIO aperture is dropped; push mode is not modelled".into()
            });
        }
        match off {
            regs::CP_RB_WPTR => {
                if self.st.reg(regs::CP_RB_CNTL) & rb_cntl::RB_RPTR_WR_ENA != 0 {
                    self.rptr = self.st.reg(regs::CP_RB_RPTR_WR) & 0x7f_ffff;
                }
                self.wptr = val & 0x7f_ffff;
                // The doorbell: hold before anything is pulled, however the host's write
                // arrived. A packet's own write is the CP's, with no host store to collect.
                if self.gate && !ring {
                    (self.held, self.collect_wanted) = (true, true);
                }
            }
            // The ring the doorbell's hold guarded is gone.
            regs::CP_RB_BASE => self.release_doorbell(),
            regs::CP_IB_BUFSZ | regs::CP_IB2_BUFSZ if ring => {
                self.ib_start = Some(if off == regs::CP_IB_BUFSZ {
                    Level::Ib1
                } else {
                    Level::Ib2
                });
                if !last {
                    self.note(N_PACKET, off, || {
                        format!(
                            "R300: write to {off:#x} is not the last register write of its packet"
                        )
                    });
                }
            }
            regs::CP_IB_BUFSZ | regs::CP_IB2_BUFSZ => {
                self.note(N_IB, off, || format!("R300: host write to {off:#x} would start an indirect buffer in push mode, which is not modelled"));
            }
            regs::CP_CSQ_CNTL if (9..=14).contains(&(val >> 28)) => {
                self.note(N_MODE, val >> 28, || {
                    format!(
                        "R300: CP_CSQ_CNTL mode {} is reserved; the CP stays off",
                        val >> 28
                    )
                });
            }
            regs::GEN_INT_CNTL | 0x50 | 0x3f8 | 0x208 | 0x308 => self.vblank_sync(),
            regs::CRTC_OFFSET => self.flip_write(Head::One, val),
            regs::CRTC2_OFFSET => self.flip_write(Head::Two, val),
            regs::GEN_INT_STATUS => {
                // Write one to clear; bit 26 fires the software interrupt, shown as bit 25 (Linux r100).
                self.int_status &= !(val & !regs::INT_SW_FIRE);
                if val & regs::INT_SW_FIRE != 0 {
                    if ring && self.behind_device() {
                        self.group().fire |= regs::INT_SW;
                    } else {
                        self.fire |= regs::INT_SW;
                    }
                }
                self.update_levels();
            }
            regs::WAIT_UNTIL if ring => self.wait_until(val),
            regs::GA_SOFT_RESET => {
                // The guide's sequences write 0x100 or more (10.2.1, 10.4.1); a shorter pulse is not
                // documented to clear the pipe, so it is left alone.
                if val & 0xffff >= 0x100 {
                    self.st.reset_3d();
                    self.reset_3d = true;
                } else {
                    self.note(N_UNMODELLED, off, || {
                        format!("R300: GA_SOFT_RESET count {val:#x} is below 0x100; no source says it resets the 3D pipe")
                    });
                }
            }
            regs::RBBM_SOFT_RESET if val & regs::SOFT_RESET_CP != 0 => {
                // The queue goes with the stream: its ops would otherwise never retire.
                self.ops.clear();
                (self.queued, self.issued, self.retired) = (0, 0, 0);
                (self.rptr, self.wptr, self.since_wb, self.last_wb) = (0, 0, 0, None);
                (self.ib, self.stalled, self.hung) = ([None, None], false, false);
                self.hang_why = None;
                // Draws the stream passed still run, so their fences stay queued. A register
                // write has had its wait, and what is left is behind a dropped draw.
                if !ring {
                    self.forget_deferred();
                }
                self.release();
            }
            regs::CP_ME_RAM_ADDR => self.me_addr = val & 0xff,
            regs::CP_ME_RAM_DATAH => self.me_hi = val & 0xff,
            regs::CP_ME_RAM_DATAL => {
                self.me_ram[self.me_addr as usize] = (self.me_hi as u64) << 32 | val as u64;
                self.me_addr = (self.me_addr + 1) & 0xff;
            }
            o => {
                if let Some(i) = scratch_index(o) {
                    if ring && self.behind_device() {
                        if !self.scratch_deferred(i) {
                            self.shown[i] = before;
                        }
                        let on = self.st.reg(regs::SCRATCH_UMSK) >> i & 1 != 0;
                        let at = on.then(|| self.scratch_at(i));
                        let group = &mut self.group().scratch;
                        match group.iter_mut().find(|w| w.0 == i) {
                            Some(w) => w.1 = val,
                            None => group.push((i, val, at)),
                        }
                    } else {
                        self.deferred
                            .iter_mut()
                            .for_each(|d| d.scratch.retain(|w| w.0 != i));
                        if self.st.reg(regs::SCRATCH_UMSK) >> i & 1 != 0 {
                            self.scratch_wb[i] = Some(val);
                        }
                    }
                }
            }
        }
    }

    // The idle-class waits stall the stream until the back end is idle; the DMA
    // waits are met because no DMA runs. Display waits are not modelled.
    fn wait_until(&mut self, val: u32) {
        const IDLE: u32 = 1 << 14 | 1 << 15 | 1 << 16 | 1 << 17 | 1 << 18 | 1 << 28;
        const DMA: u32 = 1 << 8 | 1 << 9;
        self.wait |= val & IDLE != 0;
        let rest = val & !(IDLE | DMA);
        if rest != 0 {
            self.note(N_WAIT, rest, || {
                format!(
                    "R300: WAIT_UNTIL {val:#x}: bits {rest:#x} are not modelled and do not wait"
                )
            });
        }
    }

    fn modes(&self) -> [Mode; 3] {
        use Mode::*;
        let (p, i) = match self.st.reg(regs::CP_CSQ_CNTL) >> 28 {
            1 => (Pio, Off),
            2 => (Bm, Off),
            3 | 5 | 7 => (Pio, Bm),
            4 | 6 | 8 => (Bm, Bm),
            15 => (Pio, Pio),
            _ => (Off, Off),
        };
        let alt = self.st.reg(regs::CP_CSQ_MODE);
        let pick = |en: u32, cur: Mode| match (alt & 1 << en != 0, alt & 1 << (en - 1) != 0) {
            (true, true) => Bm,
            (true, false) => Pio,
            _ => cur,
        };
        [pick(31, p), pick(29, i), pick(27, i)]
    }

    fn me_running(&self) -> bool {
        self.st.reg(regs::CP_ME_CNTL) >> 30 & 1 != 0
    }

    // Status.

    fn cp_active(&self) -> bool {
        self.hung
            || self.stalled
            || self.ib.iter().any(Option::is_some)
            || (self.ring_avail() > 0 && self.modes()[0] == Mode::Bm && self.me_running())
    }

    fn cp_stat(&self) -> u32 {
        let mut s = 0;
        if self.cp_active() {
            s |= 1 << 31 | 1 << 30;
        }
        if self.hung || (self.ring_avail() > 0 && self.modes()[0] == Mode::Bm) {
            s |= 1 << 9;
        }
        if self.ib[0].is_some() || self.hung {
            s |= 1 << 10;
        }
        if self.ib[1].is_some() || self.hung {
            s |= 1 << 14;
        }
        s
    }

    // Approximation: no source says which blocks the register shows busy
    // when. GUI_ACTIVE (31) and CP_CMDSTRM_BUSY (16) are field names from the
    // definitions; the IRIX driver polls bits 16 and 9 for idle. The FIFO
    // count (6:0, a field the definitions establish) has no known value.
    fn rbbm_status(&mut self) -> u32 {
        self.note(N_STATUS, 0, || {
            "R300: RBBM_STATUS busy bits and FIFO count are an approximation".into()
        });
        let mut s = 0x40;
        if self.cp_active() {
            s |= 1 << 31 | 1 << 16;
        }
        if self.pending() > 0 || self.behind_device() {
            s |= 1 << 31;
        }
        s
    }

    // Interrupts and events.

    fn update_levels(&mut self) {
        let up = self.int_status & self.st.reg(regs::GEN_INT_CNTL) != 0;
        if self.levels.swap(up as u64, Ordering::AcqRel) != up as u64 {
            self.post(Event::Irq);
        }
    }

    fn post(&mut self, e: Event) {
        if (e == Event::Irq && self.events.contains(&e)) || self.events.len() >= EVENT_CAP {
            return;
        }
        self.events.push_back(e);
    }

    fn note(&mut self, kind: u8, key: u32, what: impl FnOnce() -> String) {
        if self.events.len() >= EVENT_CAP || self.noted.len() >= NOTE_CAP {
            return;
        }
        if self.noted.insert((kind, key)) {
            let text = what();
            log::warn!("{text}");
            self.post(Event::Note(text));
        }
    }

    fn bus_fault(&mut self, addr: u64, write: bool) {
        self.stats.bus_faults += 1;
        self.post(Event::BusFault { addr, write });
        // No source says what the CP does after a master abort. A fetch cannot
        // go on without its data, so the stream stops until a CP reset.
        if !write && !self.hung {
            self.hung = true;
            self.hang_why = Some(format!("a fetch at {addr:#x} reached no memory"));
        }
    }

    // Host-memory writes: the read pointer, then each scratch register at
    // SCRATCH_ADDR + 4n (Linux; the guide says "plus the number"). A pending
    // value is the latest; no host sees the ones between.
    fn write_back(&mut self) {
        // A fault may mean the draws behind a fence were never drawn.
        if self.faulted() {
            return;
        }
        let cntl = self.st.reg(regs::CP_RB_CNTL);
        if let Some(v) = self.rptr_wb.take() {
            if cntl & rb_cntl::RB_NO_UPDATE == 0 {
                let a = self.st.reg(regs::CP_RB_RPTR_ADDR);
                self.store(a as u64 & !3, v, BufSwap::from_bits(a));
            }
            self.last_wb = Some(v);
        }
        for i in 0..self.scratch_wb.len() {
            if let Some(v) = self.scratch_wb[i].take() {
                self.store(self.scratch_at(i), v, BufSwap::None);
            }
        }
    }

    fn scratch_at(&self, i: usize) -> u64 {
        (self.st.reg(regs::SCRATCH_ADDR) & !3) as u64 + 4 * i as u64
    }

    fn store(&mut self, addr: u64, val: u32, swap: BufSwap) {
        if write_dword(&self.mem, addr, val, swap).is_err() {
            self.bus_fault(addr, true);
        }
    }

    // The stream.

    fn ring_dwords(&self) -> u32 {
        2 << rb_cntl::bufsz(self.st.reg(regs::CP_RB_CNTL)).clamp(2, 22)
    }

    fn ring_avail(&self) -> u32 {
        self.wptr.wrapping_sub(self.rptr) & (self.ring_dwords() - 1)
    }

    fn active(&self) -> Level {
        match (&self.ib[0], &self.ib[1]) {
            (_, Some(_)) => Level::Ib2,
            (Some(_), None) => Level::Ib1,
            _ => Level::Ring,
        }
    }

    fn avail(&self, l: Level) -> u32 {
        match l {
            Level::Ring => self.ring_avail(),
            Level::Ib1 | Level::Ib2 => self.ib[l as usize - 1]
                .as_ref()
                .map_or(0, |ib| ib.len - ib.pos),
        }
    }

    fn pull(&mut self, max: usize) -> usize {
        let (mut ran, start) = (0, self.stats.dwords);
        while ran < max && self.stats.dwords - start < PULL_DWORDS {
            let room = self.ops.len() < self.ops_cap && self.queued < QUEUED_CAP;
            if self.faulted()
                || self.held()
                || self.hung
                || self.stalled
                || self.draw_waiting
                || self.deferred.len() >= DEFERRED_CAP
                || !self.me_running()
                || !room
            {
                break;
            }
            match self.step() {
                Step::Ran => ran += 1,
                Step::Empty => {
                    // The ring is drained: tell the host where the read pointer is.
                    if self.last_wb != Some(self.rptr) {
                        self.rptr_wb = Some(self.rptr);
                    }
                    self.since_wb = 0;
                    break;
                }
                Step::Blocked => break,
            }
        }
        ran
    }

    fn step(&mut self) -> Step {
        for i in [1, 0] {
            if self.ib[i].as_ref().is_some_and(|ib| ib.pos >= ib.len)
                && (i == 1 || self.ib[1].is_none())
            {
                self.ib[i] = None;
            }
        }
        let lvl = self.active();
        if lvl == Level::Ring && self.modes()[0] != Mode::Bm {
            if self.modes()[0] == Mode::Pio && self.ring_avail() > 0 {
                self.note(N_MODE, 100, || {
                    "R300: the primary stream is in push mode, which is not modelled".into()
                });
            }
            return Step::Blocked;
        }
        let avail = self.avail(lvl);
        if avail == 0 {
            return Step::Empty;
        }
        let mut h = [0u32];
        if !self.fetch(lvl, 0, &mut h) {
            return Step::Blocked;
        }
        let hd = packet::decode(h[0]);
        let n = hd.body();
        if avail < 1 + n {
            if lvl == Level::Ring {
                // A ring holds at most size - 1 dwords, so a longer packet
                // never completes. The chip would stream it; this engine
                // cannot, so it stops until a CP reset and says why.
                if 1 + n >= self.ring_dwords() {
                    self.hung = true;
                    self.hang_why = Some(format!("packet {:#010x} is longer than the ring", h[0]));
                    self.stats.refused += 1;
                    self.note(N_PACKET, h[0], || {
                        format!("R300: packet {:#010x} is longer than the ring; the CP stops until reset", h[0])
                    });
                }
                return Step::Blocked; // the host has not written the rest yet
            }
            self.ib[lvl as usize - 1] = None;
            self.stats.refused += 1;
            self.note(N_PACKET, h[0], || {
                format!(
                    "R300: indirect buffer ends inside the packet {:#010x}",
                    h[0]
                )
            });
            return Step::Ran;
        }
        let mut body = vec![0u32; n as usize];
        if !self.fetch(lvl, 1, &mut body) {
            return Step::Blocked;
        }
        self.consume(lvl, 1 + n);
        self.exec = lvl;
        self.stats.packets += 1;
        self.run_packet(h[0], hd, &body);
        Step::Ran
    }

    // Read `out.len()` dwords `skip` past the stream's position, without consuming them.
    fn fetch(&mut self, l: Level, skip: u32, out: &mut [u32]) -> bool {
        let swap = BufSwap::from_bits(rb_cntl::buf_swap(self.st.reg(regs::CP_RB_CNTL)));
        let r = match l {
            Level::Ring => {
                let size = self.ring_dwords();
                let base = (self.st.reg(regs::CP_RB_BASE) & !3) as u64;
                let start = (self.rptr + skip) & (size - 1);
                let first = ((size - start) as usize).min(out.len());
                read_dwords(&self.mem, base + 4 * start as u64, &mut out[..first], swap).and_then(
                    |_| {
                        if first < out.len() {
                            read_dwords(&self.mem, base, &mut out[first..], swap)
                        } else {
                            Ok(())
                        }
                    },
                )
            }
            Level::Ib1 | Level::Ib2 => {
                let ib = self.ib[l as usize - 1].as_ref().unwrap();
                read_dwords(&self.mem, ib.base + 4 * (ib.pos + skip) as u64, out, swap)
            }
        };
        r.map_err(|addr| self.bus_fault(addr, false)).is_ok()
    }

    fn consume(&mut self, l: Level, k: u32) {
        self.stats.dwords += k as u64;
        match l {
            Level::Ring => {
                self.rptr = (self.rptr + k) & (self.ring_dwords() - 1);
                // The CP writes the read pointer back every `blksz` quadwords.
                self.since_wb += k as u64;
                if self.since_wb >= 2u64 << rb_cntl::blksz(self.st.reg(regs::CP_RB_CNTL)).min(40) {
                    self.rptr_wb = Some(self.rptr);
                    self.since_wb = 0;
                }
            }
            _ => self.ib[l as usize - 1].as_mut().unwrap().pos += k,
        }
    }

    fn run_packet(&mut self, h: u32, hd: Header, body: &[u32]) {
        match hd {
            Header::Type0 { reg, one_reg, .. } => {
                for (i, &v) in body.iter().enumerate() {
                    let off = if one_reg { reg } else { reg + 4 * i as u32 };
                    self.write_reg(off, v, true, i + 1 == body.len());
                }
            }
            Header::Type1 { reg1, reg2 } => {
                self.write_reg(reg1, body[0], true, false);
                self.write_reg(reg2, body[1], true, true);
            }
            Header::Type2 => {}
            Header::Type3 { opcode, .. } => self.type3(h, opcode, body),
        }
        if let Some(l) = self.ib_start.take() {
            self.start_ib(l);
        }
        if std::mem::take(&mut self.wait) && (self.pending() > 0 || self.behind_device()) {
            self.stalled = true;
        }
    }

    fn refuse(&mut self, kind: u8, key: u32, why: impl FnOnce() -> String) {
        self.stats.refused += 1;
        self.note(kind, key, why);
    }

    fn type3(&mut self, h: u32, opcode: u8, body: &[u32]) {
        if (body.len() as u32) < op::min_body(opcode) {
            return self.refuse(N_PACKET, h, || {
                format!("R300: type-3 packet {h:#010x} is shorter than its layout")
            });
        }
        match opcode {
            op::NOP => {}
            op::WAIT_FOR_IDLE => self.wait = true,
            op::INDX_BUFFER => self.indx_buffer(h, body),
            op::BITBLT_MULTI => match twod::packet(&self.st, body) {
                Ok(blits) => {
                    for blit in blits {
                        self.emit(h, twod::OP, &blit, Vec::new());
                    }
                }
                Err(why) => self.refuse(N_OPCODE, opcode as u32, || {
                    format!("R300: refused BITBLT_MULTI: {why}")
                }),
            },
            op::SET_SCISSORS
            | op::DRAW_VBUF
            | op::DRAW_IMMD
            | op::DRAW_INDX
            | op::LOAD_VBPNTR
            | op::CLEAR_ZMASK
            | op::DRAW_VBUF_2
            | op::DRAW_IMMD_2
            | op::DRAW_INDX_2
            | op::CLEAR_HIZ
            | op::CLEAR_CMASK => self.emit(h, opcode, body, Vec::new()),
            _ => self.refuse(N_OPCODE, opcode as u32, || {
                let why = op::unmodelled(opcode).unwrap_or("no source names it");
                format!("R300: refused type-3 opcode {opcode:#04x} (header {h:#010x}): {why}")
            }),
        }
    }

    fn emit(&mut self, header: u32, opcode: u8, body: &[u32], payload: Vec<u32>) {
        self.queued += (body.len() + payload.len()) as u64;
        self.issued += 1;
        let generation = self.st.generation();
        self.ops.push_back(Op {
            opcode,
            header,
            body: body.to_vec(),
            payload,
            generation,
        });
    }

    // Fetch an index buffer through the second indirect buffer; its dwords go
    // with the op (AMD R5xx guide 6.2.3.11). The base and size land in the
    // IB2 registers, as the guide says, without starting a command stream.
    fn indx_buffer(&mut self, h: u32, body: &[u32]) {
        self.st.write(regs::CP_IB2_BASE, body[1]);
        self.st.write(regs::CP_IB2_BUFSZ, body[2]);
        if self.modes()[2] != Mode::Bm {
            return self.refuse(N_IB, h, || {
                "R300: INDX_BUFFER with the indirect streams not in bus-master mode".into()
            });
        }
        let (base, size, skip) = (
            (body[1] & !3) as u64,
            (body[2] & 0x7f_ffff) as usize,
            (body[0] >> 16 & 7) as usize,
        );
        let mut data = vec![0u32; size];
        let swap = BufSwap::from_bits(rb_cntl::buf_swap(self.st.reg(regs::CP_RB_CNTL)));
        if let Err(addr) = read_dwords(&self.mem, base, &mut data, swap) {
            return self.bus_fault(addr, false);
        }
        data.drain(..skip.min(size));
        self.emit(h, op::INDX_BUFFER, body, data);
    }

    // A type-0 write of an IB's size starts its fetch: the next packet is the
    // buffer's first (guide 5.10). Only the ring starts the first level and
    // only the first level starts the second (5.6).
    fn start_ib(&mut self, l: Level) {
        let (bsz, bs) = if l == Level::Ib1 {
            (regs::CP_IB_BASE, regs::CP_IB_BUFSZ)
        } else {
            (regs::CP_IB2_BASE, regs::CP_IB2_BUFSZ)
        };
        let from = if l == Level::Ib1 {
            Level::Ring
        } else {
            Level::Ib1
        };
        let (base, len) = ((self.st.reg(bsz) & !3) as u64, self.st.reg(bs) & 0x7f_ffff);
        if self.exec != from {
            return self.refuse(N_IB, bs, || format!("R300: write to {bs:#x} from the wrong stream; the CP starts no indirect buffer"));
        }
        if self.modes()[l as usize] != Mode::Bm {
            return self.refuse(N_IB, bs, || {
                format!("R300: write to {bs:#x} with that stream not in bus-master mode")
            });
        }
        if len != 0 {
            self.ib[l as usize - 1] = Some(Ib { base, len, pos: 0 });
        }
    }
}
