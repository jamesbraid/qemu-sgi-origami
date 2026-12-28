// SPDX-License-Identifier: BSD-3-Clause
//! The contract's rules through the command processor: the test thread is the vCPU.

use std::sync::atomic::{
    AtomicU32, AtomicU8,
    Ordering::{Relaxed, Release},
};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use super::*;
use crate::pipeline::{Dyn, Host, Pipeline};

/// The rig's memory on the processor's thread. A closed gate holds the processor at its next step.
pub(super) struct RamHost {
    ram: Arc<Mutex<SendRam>>,
    gate: Arc<(Mutex<bool>, Condvar)>,
    boom: Arc<std::sync::atomic::AtomicBool>,
}

pub(super) struct SendRam(Ram);

// SAFETY: the rig's memory is reached only under the mutex, by one thread at a time.
unsafe impl Send for SendRam {}

impl Host for RamHost {
    fn step(&mut self, eng: &mut Engine, f: &mut dyn FnMut(&mut Engine, &mut Dyn<'_>)) {
        let (g, cv) = &*self.gate;
        // Held through the step, so `hold(true)` returns only between steps.
        let g = g.lock().unwrap_or_else(|e| e.into_inner());
        let _step = cv
            .wait_while(g, |closed| *closed)
            .unwrap_or_else(|e| e.into_inner());
        let mut ram = self.ram.lock().unwrap_or_else(|e| e.into_inner());
        if self.boom.load(Relaxed) {
            f(eng, &mut Dyn(&mut Boom(&mut ram.0)));
        } else {
            f(eng, &mut Dyn(&mut ram.0));
        }
    }
}

struct Boom<'a>(&'a mut Ram);

impl Memory for Boom<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.0.read(addr, buf)
    }
    fn write(&mut self, _: u64, _: &[u8]) -> bool {
        panic!("boom")
    }
    fn log(&mut self, kind: LogKind, msg: &str) {
        self.0.log(kind, msg)
    }
}

pub(super) struct PipeRig {
    pub p: Pipeline,
    ram: Arc<Mutex<SendRam>>,
    gate: Arc<(Mutex<bool>, Condvar)>,
    boom: Arc<std::sync::atomic::AtomicBool>,
    next_node: u32,
    /// Opened when the rig drops, so a failed assertion does not leave the pool held.
    tile: Option<Arc<super::tiles::TestRam>>,
    /// A lent register page; after `p`, so the processor stops before it is freed.
    page: std::sync::OnceLock<Arc<[AtomicU32]>>,
}

impl Drop for PipeRig {
    fn drop(&mut self) {
        if let Some(t) = &self.tile {
            t.gate.store(false, Release);
            t.pool_gate.store(false, Release);
        }
        // Fields drop after this, and joining a held processor never returns.
        self.hold(false);
    }
}

const WAIT: Duration = Duration::from_secs(30);

impl From<Rig> for PipeRig {
    fn from(r: Rig) -> PipeRig {
        PipeRig::gated(r, false)
    }
}

impl PipeRig {
    fn gated(r: Rig, closed: bool) -> PipeRig {
        PipeRig::notified(r, closed, None)
    }

    fn notified(r: Rig, closed: bool, notify: Option<Box<dyn Fn() + Send + Sync>>) -> PipeRig {
        let tile = r.ram.tile.clone();
        let ram = Arc::new(Mutex::new(SendRam(r.ram)));
        let gate = Arc::new((Mutex::new(closed), Condvar::new()));
        let boom = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let host = RamHost {
            ram: ram.clone(),
            gate: gate.clone(),
            boom: boom.clone(),
        };
        let outbox = Arc::new(sgi_engine::Outbox::new(notify));
        PipeRig {
            tile,
            p: Pipeline::new(r.e, host, outbox, None),
            ram,
            gate,
            boom,
            next_node: r.next_node,
            page: Default::default(),
        }
    }
}

impl PipeRig {
    fn new() -> PipeRig {
        PipeRig::from(Rig::new())
    }

    pub(super) fn bytes<R>(&self, f: impl FnOnce(&mut Vec<u8>) -> R) -> R {
        f(&mut self.ram.lock().unwrap_or_else(|e| e.into_inner()).0.bytes)
    }

    pub(super) fn logs(&self) -> Vec<String> {
        let ram = self.ram.lock().unwrap_or_else(|e| e.into_inner());
        ram.0.log.iter().map(|(k, m)| format!("{k:?} {m}")).collect()
    }

    pub fn node(&mut self, packets: &[u32], flags: u32) -> u32 {
        let pos = self.next_node * 128;
        self.next_node += 1;
        let units = (packets.len() * 4).div_ceil(32) as u32;
        let link = LINK_OWNED | flags | (units << 3) | ((pos + 128) << 12);
        let base = POOL as usize + pos as usize * 32;
        self.bytes(|b| {
            for (i, w) in packets.iter().enumerate() {
                b[base + 0x20 + i * 4..][..4].copy_from_slice(&w.to_le_bytes());
            }
            b[base..base + 4].copy_from_slice(&link.to_le_bytes());
        });
        pos
    }

    pub fn word0(&self, pos: u32) -> u32 {
        let at = POOL as usize + pos as usize * 32;
        self.bytes(|b| u32::from_le_bytes(b[at..at + 4].try_into().unwrap()))
    }

    pub(super) fn owned(&self, pos: u32) -> bool {
        self.word0(pos) & 1 != 0
    }

    fn close(&self, pos: u32) {
        self.bytes(|b| b[POOL as usize + pos as usize * 32] &= !1);
    }

    /// The guest sets a node's owner bit with the trapped store.
    fn ring(&self, pos: u32) {
        self.bytes(|b| b[POOL as usize + pos as usize * 32] |= 1);
        self.p.front.doorbell(u64::from(pos) * 32);
    }

    fn write(&self, off: u64, v: u32) {
        self.p.front.write(off, v);
    }

    pub fn start(&self, pos: u32) {
        self.write(EXEC, (pos << 12) | EXEC_START);
    }

    pub fn settle(&self) {
        assert!(self.p.front.settle(WAIT), "the processor did not settle");
    }

    fn reg(&self, off: u64) -> u32 {
        self.settle();
        self.p.front.read(off)
    }

    fn get(&self, x: u64, y: u64) -> u32 {
        let a = Rig::screen_at(x, y);
        self.bytes(|b| u32::from(b[a]))
    }

    fn colour(&self) -> u32 {
        self.p.front.call(|e, _| e.st.colour).unwrap()
    }

    pub(super) fn hold(&self, closed: bool) {
        *self.gate.0.lock().unwrap_or_else(|e| e.into_inner()) = closed;
        self.gate.1.notify_all();
    }
}

/// Three nodes filling one square, the engine parked at the first, which is not yet rung.
fn parked_fills(r: &mut PipeRig) -> [u32; 3] {
    let n = [1, 2, 3].map(|c| r.node(&fill(c, 1, 1), 0));
    for p in n {
        r.close(p);
    }
    r.start(n[0]);
    r.settle();
    n
}

#[test]
fn a_node_reused_the_moment_its_bit_reads_clear_is_drawn_as_it_was() {
    let mut r = PipeRig::new();
    let n = r.node(&fill(7, 1, 1), 0);
    let body: Vec<u8> = fill(9, 5, 5).iter().flat_map(|w| w.to_le_bytes()).collect();
    r.ram.lock().unwrap().0.reuse = Some((POOL + u64::from(n) * 32, body));
    r.start(n);
    r.settle();
    assert_eq!((r.get(1, 1), r.get(5, 5)), (7, 0));
}

#[test]
fn a_chain_rung_tail_first_is_drawn_in_link_order() {
    let mut r = PipeRig::new();
    let n = parked_fills(&mut r);
    r.ring(n[2]);
    r.ring(n[1]);
    r.settle();
    assert!(
        r.owned(n[1]) && r.owned(n[2]),
        "the engine has not reached them"
    );
    r.ring(n[0]);
    r.settle();
    assert!(n.iter().all(|&p| !r.owned(p)));
    assert_eq!(r.get(1, 1), 3, "the tail is drawn last");
}

#[test]
fn a_stopped_engine_consumes_nothing() {
    let mut r = PipeRig::new();
    let n = parked_fills(&mut r);
    r.write(DOORBELL, DOORBELL_KICK);
    r.settle();
    assert!(!r.p.front.parked());
    for p in n {
        r.ring(p);
        r.settle();
        assert!(r.owned(p), "a clear bit would read as consumed");
    }
    r.start(n[0]);
    r.settle();
    assert_eq!(r.get(1, 1), 3);
}

#[test]
fn a_finish_node_clears_after_the_draws_before_it_and_raises_the_line() {
    let mut r = PipeRig::new();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    let c = r.node(&fill(3, 9, 9), 0);
    r.start(a);
    assert_eq!(r.reg(CAUSE), CAUSE_PACKET);
    assert!(r.p.front.irq_level());
    assert!(!r.owned(b));
    assert_eq!((r.get(1, 1), r.get(5, 5)), (1, 2), "drawn at the clear");
    assert!(r.owned(c) && r.get(9, 9) == 0, "the stop leaves the rest");
    assert_eq!(r.reg(EXEC) >> 12, c);
}

/// The guest clears a bit and starts the next finish before the processor looks: both are one step.
#[test]
fn a_completion_in_the_step_that_applies_a_clear_still_raises_its_bit() {
    let mut r = PipeRig::new();
    let a = r.node(&fill(1, 1, 1), LINK_INTERRUPT);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    r.start(a);
    assert_eq!(r.reg(CAUSE), CAUSE_PACKET);
    r.hold(true);
    r.write(CAUSE, !CAUSE_PACKET);
    r.start(b);
    r.hold(false);
    assert_eq!(r.reg(CAUSE), CAUSE_PACKET);
    assert!(r.p.front.irq_level());
}

#[test]
fn a_sync_node_does_not_stop() {
    let mut r = PipeRig::new();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_SYNC);
    let c = r.node(&fill(3, 9, 9), 0);
    r.start(a);
    assert_eq!(r.reg(CAUSE), 0);
    assert!(!r.owned(b) && !r.owned(c));
    assert_eq!((r.get(1, 1), r.get(5, 5), r.get(9, 9)), (1, 2, 3));
}

#[test]
fn a_fault_publishes_no_completion_after_it() {
    let mut r = PipeRig::new();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    r.p.front.fail("the render side failed");
    r.start(a);
    r.settle();
    assert!(r.owned(a) && r.owned(b));
    assert_eq!(r.p.front.read(CAUSE), 0);
    assert!(!r.p.front.irq_level());
}

/// A tile worker that fails withholds the completion of every node after the draw it failed on,
/// where the completion waits for the draw.
#[test]
fn a_failing_tile_worker_withholds_the_next_completion() {
    for workers in [0, 2] {
        let mut rig = Rig::new();
        alias_screen(&mut rig);
        rig.draw_on_pool(workers);
        let tile = rig.ram.tile.clone().unwrap();
        let mut r = PipeRig::from(rig);
        let a = r.node(&fill(1, 1, 1), 0);
        let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
        tile.panic_on_map.store(true, Relaxed);
        r.start(a);
        r.settle();
        let why = r.p.front.fault();
        assert!(
            why.as_deref().is_some_and(|w| w.contains("tile worker")),
            "{workers} workers: fault {why:?}, owned {}",
            r.owned(b)
        );
        assert!(
            r.owned(b),
            "{workers} workers: the finish node was handed back"
        );
        assert_eq!(r.p.front.read(CAUSE), 0, "{workers} workers");
        assert!(!r.p.front.irq_level(), "{workers} workers");
    }
}

#[test]
fn a_panic_on_the_processor_faults_and_hands_back_nothing() {
    let mut r = PipeRig::new();
    let a = r.node(&fill(1, 1, 1), LINK_INTERRUPT);
    r.boom.store(true, Relaxed);
    r.start(a);
    r.settle();
    assert!(r.p.front.fault().unwrap().contains("boom"));
    assert_eq!(r.p.front.read(CAUSE), 0);
    r.boom.store(false, Relaxed);
    let (tx, rx) = std::sync::mpsc::channel();
    let f = r.p.front.clone();
    std::thread::spawn(move || {
        let _ = tx.send(f.call(|e, _| e.reset()));
    });
    assert!(
        rx.recv_timeout(Duration::from_secs(5)).is_ok(),
        "a call after the panic hangs"
    );
}

/// A call made while the processor is still faulting from a panic is answered.
#[test]
fn a_call_made_during_a_panic_fault_is_answered() {
    let front = Arc::new(std::sync::OnceLock::<Arc<crate::pipeline::Front>>::new());
    let (f, once) = (front.clone(), std::sync::atomic::AtomicBool::new(true));
    // The fault's notify holds the processor until the call waits.
    let notify = Box::new(move || {
        if let Some(f) = f
            .get()
            .filter(|f| f.fault().is_some() && once.swap(false, Relaxed))
        {
            assert!(wait_until(|| f.call_waiting()));
        }
    });
    let mut r = PipeRig::notified(Rig::new(), true, Some(notify));
    let _ = front.set(r.p.front.clone());
    let a = r.node(&fill(1, 1, 1), LINK_INTERRUPT);
    r.boom.store(true, Relaxed);
    r.start(a);
    r.hold(false);
    assert!(wait_until(|| r.p.front.fault().is_some()));
    let (tx, rx) = std::sync::mpsc::channel();
    let f = r.p.front.clone();
    std::thread::spawn(move || tx.send(f.call(|_, _| ())));
    assert_eq!(rx.recv_timeout(WAIT), Ok(Some(())), "the call was lost");
}

#[test]
fn a_reset_drops_what_is_queued() {
    let mut r = PipeRig::new();
    let n = r.node(&fill(7, 1, 1), 0);
    r.hold(true);
    r.start(n);
    // The reset engine would take the start and draw nothing; this write it would keep.
    r.write(SCISSOR_MAX, 5);
    let f = r.p.front.clone();
    let p = std::thread::scope(|s| {
        let t = s.spawn(|| r.p.reset());
        let end = Instant::now() + WAIT;
        while !f.settled() && !f.call_waiting() && Instant::now() < end {
            std::thread::yield_now();
        }
        r.hold(false);
        t.join().is_ok()
    });
    assert!(p);
    r.settle();
    assert!(r.owned(n), "the start queued before the reset ran");
    assert_eq!(r.get(1, 1), 0);
    // A call is answered only after the step that ran the reset has published.
    r.colour();
    assert_ne!(r.reg(SCISSOR_MAX), 5, "a write queued before the reset ran");
}

/// A caller that makes its next call the moment one answers is never left waiting for it.
#[test]
fn back_to_back_calls_are_all_answered() {
    let r = PipeRig::new();
    let f = r.p.front.clone();
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        let n = (0..50_000)
            .filter(|_| f.call(|e, _| e.st.colour).is_some())
            .count();
        let _ = tx.send(n);
    });
    assert_eq!(
        rx.recv_timeout(WAIT),
        Ok(50_000),
        "a call was never answered"
    );
    drop(r);
}

#[test]
fn a_save_after_settling_has_every_register_the_draws_set() {
    let mut r = PipeRig::new();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    r.settle();
    assert_eq!(r.get(1, 1), 7);
    let words = r.p.export().unwrap();
    let mut other = Engine::new();
    other.import(&words);
    assert_eq!(other.st.colour, 7);
    assert_eq!(other.st.exec_pos, r.reg(EXEC) >> 12);
    let r2 = PipeRig::new();
    r2.p.import(words);
    assert_eq!(r2.colour(), 7);
}

#[test]
fn a_dump_saves_what_the_draws_set_and_raises_its_cause() {
    let mut r = PipeRig::new();
    let n = r.node(&[H_COLOUR, 0x1234_5600], 0);
    r.start(n);
    r.write(CTX_DUMP, 601);
    assert_ne!(
        r.reg(CAUSE) & CAUSE_DUMP_DONE,
        0,
        "the driver spins on this bit"
    );
    assert_eq!(r.reg(CTX_DUMP), 601);
    let at = (POOL + 601 * 32) as usize;
    let saved: Vec<u32> = r.bytes(|b| {
        b[at..at + 26 * 32]
            .chunks_exact(4)
            .map(|b| u32::from_le_bytes(b.try_into().unwrap()))
            .collect()
    });
    assert!(saved.contains(&0x1234_5600));
}

#[test]
fn registers_the_packets_set_are_read_as_published() {
    let mut r = PipeRig::new();
    let n = r.node(&[H_CHAIN, 0x3000, 0x2000], 0);
    r.start(n);
    assert_eq!((r.reg(CHAIN_NEXT), r.reg(CHAIN_THIS)), (0x3000, 0x2000));
    let n = r.node(&[0xc000_0000 | ((0x1000 + 100) << 16) | 1, 0x1111], 0);
    r.start(n);
    assert_eq!(r.reg(TLB_BASE + 100 * 8), 0x1111);
}

#[test]
fn a_register_write_is_ordered_with_the_nodes_before_it() {
    let mut r = PipeRig::new();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    r.write(SCISSOR_MAX, 0);
    r.settle();
    assert_eq!(r.get(1, 1), 7);
    assert_eq!(r.reg(SCISSOR_MAX), 0);
}

#[test]
fn a_register_file_write_reads_back_at_once() {
    let r = PipeRig::new();
    r.hold(true);
    r.write(FILE_BASE + 8, 0xabcd);
    assert_eq!(r.p.front.read(FILE_BASE + 8), 0xabcd);
    r.hold(false);
}

#[test]
fn a_parked_engine_stays_parked_across_a_save() {
    let mut r = PipeRig::new();
    let n = r.node(&fill(7, 1, 1), 0);
    r.close(n);
    r.start(n);
    r.settle();
    assert!(r.p.front.parked());
    let words = r.p.export().unwrap();
    let mut other = Engine::new();
    other.import(&words);
    assert_ne!(other.st.parked, 0);
}

#[test]
fn an_engine_at_an_unowned_link_waits_and_looks_again_on_a_start_or_kick() {
    for kick in [false, true] {
        let mut r = PipeRig::new();
        let a = r.node(&[H_COLOUR, 1], 0);
        let b = r.node(&[H_COLOUR, 2], 0);
        r.close(b);
        r.start(a);
        for _ in 0..100 {
            r.p.front.look();
        }
        r.settle();
        assert!(r.owned(a) == false && r.p.front.parked());
        assert_eq!((r.reg(EXEC) >> 12, r.reg(CAUSE)), (b, 0));
        // The guest closes the node with no trapped store.
        r.bytes(|m| m[POOL as usize + b as usize * 32] |= 1);
        if kick {
            r.write(DOORBELL, DOORBELL_KICK);
        } else {
            r.start(b);
        }
        r.settle();
        assert!(!r.owned(b));
        assert_eq!(r.colour(), 2);
    }
}

#[test]
fn the_doorbell_stops_an_engine_at_an_unowned_link_once_with_cause_bit_29() {
    let mut r = PipeRig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    r.close(a);
    r.start(a);
    r.write(DOORBELL, DOORBELL_KICK);
    assert_eq!(r.reg(CAUSE), CAUSE_IDLE);
    assert!(!r.p.front.parked() && r.p.front.irq_level());
    r.write(CAUSE, 0);
    assert!(!r.p.front.irq_level(), "the clear lowers the line at once");
    r.write(DOORBELL, DOORBELL_KICK);
    assert_eq!(r.reg(CAUSE), 0);
}

/// The vCPU never waits for the processor: writes, doorbells and reads return while it is held.
#[test]
fn the_vcpu_side_returns_while_the_processor_is_held() {
    let mut r = PipeRig::new();
    let n: Vec<u32> = (0..8).map(|i| r.node(&fill(i + 1, 1, 1), 0)).collect();
    r.hold(true);
    let t = Instant::now();
    for &p in &n {
        r.start(p);
        r.p.front.doorbell(u64::from(p) * 32);
        let _ = r.p.front.read(EXEC);
        let _ = r.p.front.read(CAUSE);
    }
    let took = t.elapsed();
    assert!(!r.p.front.settled());
    r.hold(false);
    r.settle();
    assert!(took < Duration::from_secs(1), "{took:?}");
    assert!(n.iter().all(|&p| !r.owned(p)));
}

/// A whole ring of writes behind a held processor makes the vCPU wait, and only then.
#[test]
fn a_full_ring_makes_the_vcpu_wait() {
    let r = PipeRig::new();
    r.hold(true);
    for _ in 0..crate::pipeline::RING - 1 {
        r.write(SCISSOR_MAX, 5);
    }
    assert_eq!(r.p.front.stats.full_waits.load(Relaxed), 0);
    std::thread::scope(|s| {
        let w = s.spawn(|| r.write(SCISSOR_MAX, 6));
        while r.p.front.stats.full_waits.load(Relaxed) == 0 {
            std::thread::yield_now();
        }
        r.hold(false);
        w.join().unwrap();
    });
    assert_eq!(r.reg(SCISSOR_MAX), 6);
}

/// Doorbells coalesce into one: many rings before the processor looks are one look.
#[test]
fn doorbells_coalesce() {
    let mut r = PipeRig::new();
    let n = parked_fills(&mut r);
    r.hold(true);
    for &p in n.iter().rev() {
        r.ring(p);
    }
    r.hold(false);
    r.settle();
    let s = &r.p.front.stats;
    assert_eq!(s.bells.load(Relaxed), 3);
    assert_eq!(s.bells_taken.load(Relaxed), 1);
    assert!(n.iter().all(|&p| !r.owned(p)));
    assert_eq!(r.get(1, 1), 3);
}

/// Random rings, kicks, starts and looks over five nodes: whatever the order, a node whose bit
/// reads clear is drawn once the processor settles, and a node still owned is not.
#[test]
fn random_schedules_never_clear_an_undrawn_node() {
    random_schedules(None);
}

/// The same with the pool, and a sync and a finish node among the five: a node is cleared once
/// its draw is queued behind the draws before it and its completion has come.
#[test]
fn random_schedules_with_markers_clear_a_node_exactly_when_it_is_consumed() {
    random_schedules(Some(&[0, 2]));
}

fn random_schedules(pools: Option<&[usize]>) {
    let mut seed = 0x1234_5678_9abc_def1u64;
    let mut rnd = move |n: u64| {
        seed = seed
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        (seed >> 33) % n
    };
    for round in 0..3000 {
        let mut r = match pools {
            Some(w) => pooled(w[round % w.len()]).0,
            None => PipeRig::new(),
        };
        let flags = [0, 0, LINK_SYNC, 0, LINK_INTERRUPT];
        let n: Vec<u32> = (0..5u32)
            .map(|i| {
                let f = if pools.is_some() { flags[i as usize] } else { 0 };
                r.node(&fill(i + 1, 1 + 3 * i as i32, 1), f)
            })
            .collect();
        for &p in &n {
            r.close(p);
        }
        let mut rung = [false; 5];
        r.start(n[0]);
        for _ in 0..rnd(14) + 2 {
            match rnd(5) {
                0 | 1 => {
                    let i = rnd(5) as usize;
                    if !rung[i] {
                        rung[i] = true;
                        r.ring(n[i]);
                    }
                }
                2 => r.write(DOORBELL, DOORBELL_KICK),
                3 => r.start(n[rnd(5) as usize]),
                _ => r.p.front.look(),
            }
        }
        r.settle();
        for i in 0..5 {
            let drawn = r.get(1 + 3 * i as u64, 1) == i as u32 + 1;
            if rung[i] {
                assert_eq!(
                    drawn,
                    !r.owned(n[i]),
                    "round {round} node {i}: cleared and drawn disagree"
                );
            } else {
                assert!(
                    !drawn && !r.owned(n[i]),
                    "round {round} node {i} never rung"
                );
            }
        }
    }
}

/// A rig drawing on `workers` pool threads, and the lender whose gate holds them. The pool window
/// also maps the screen's first tile, so completions behind a fill there wait for it.
fn pooled(workers: usize) -> (PipeRig, Arc<super::tiles::TestRam>) {
    let mut rig = Rig::new();
    alias_screen(&mut rig);
    rig.draw_on_pool(workers);
    rig.e.no_help();
    let tile = rig.ram.tile.clone().unwrap();
    (PipeRig::from(rig), tile)
}

/// Map the screen's first tile into the pool window too.
fn alias_screen(rig: &mut Rig) {
    rig.set_tlb(1, SCREEN >> 12);
}

/// Wait until the walk has reached position `pos`, which `call` sees though the pool is held.
fn walked_to(r: &PipeRig, pos: u32) {
    for _ in 0..30_000 {
        if r.p.front.call(|e, _| e.st.exec_pos) == Some(pos) {
            return;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    panic!("the walk did not reach {pos}");
}

/// A finish node behind a draw the CPU could see unfinished hands back, with status and cause, once
/// the jobs before it retire; the walk goes on and the processor answers meanwhile.
#[test]
fn a_finish_marker_completes_when_the_jobs_before_it_retire() {
    let (mut r, tile) = pooled(2);
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    let c = r.node(&fill(3, 9, 9), 0);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, c);
    assert!(r.owned(b), "handed back before the draws before it retired");
    assert_eq!(r.p.front.read(CAUSE), 0);
    assert_ne!(r.p.front.read(EXEC) >> 12, c, "status published ahead of it");
    assert!(!r.p.front.settle(Duration::from_millis(50)), "settled with jobs held");
    tile.gate.store(false, Release);
    r.settle();
    assert_eq!(r.p.front.read(CAUSE), CAUSE_PACKET);
    assert!(r.p.front.irq_level());
    assert!(!r.owned(b) && r.owned(c));
    assert_eq!((r.get(1, 1), r.get(5, 5), r.get(9, 9)), (1, 2, 0));
    assert_eq!(r.p.front.read(EXEC) >> 12, c);
}

/// Both pool workers are held, each on the tile it took first: the processor runs the tile nobody
/// has taken while it waits, so a third tile is drawn.
#[test]
fn the_processor_runs_a_ready_tile_while_the_workers_are_held() {
    let mut rig = Rig::new();
    rig.draw_on_pool(2);
    rig.e.no_help();
    let tile = rig.ram.tile.clone().unwrap();
    tile.pool_gate.store(true, Release);
    let mut r = PipeRig::from(rig);
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 70, 1), 0);
    r.node(&fill(3, 140, 1), 0);
    let end = r.node(&fill(4, 210, 1), 0);
    r.close(end);
    r.start(a);
    // Both workers hold a tile before the processor may take one, so the third is left to it.
    assert!(
        wait_until(|| tile.pool_held.load(Relaxed) == 2),
        "a worker took no tile"
    );
    r.p.front.call(|e, _| e.help_again()).unwrap();
    let a = Rig::screen_at(140, 1);
    let mut drawn = false;
    for _ in 0..20_000 {
        // Atomic: the pool may be storing the byte this polls.
        // SAFETY: a byte of the rig's RAM, held by the lock `bytes` takes.
        drawn = r.bytes(|b| unsafe { AtomicU8::from_ptr(&mut b[a]) }.load(Relaxed) == 3);
        if drawn {
            break;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    tile.pool_gate.store(false, Release);
    assert!(drawn, "the third tile waited for the held workers");
    r.settle();
    assert_eq!((r.get(1, 1), r.get(70, 1)), (1, 2));
    assert!(!r.owned(b));
}

/// A sync node does not stop the walk and waits for the jobs before it. Nodes hand back in stream
/// order: a plain node before it does not wait, one after it waits for it.
#[test]
fn a_sync_marker_waits_for_the_jobs_before_it_and_a_plain_node_after_it_waits_for_it() {
    let (mut r, tile) = pooled(2);
    let a = r.node(&fill(1, 1, 1), 0);
    let s = r.node(&fill(2, 5, 5), LINK_SYNC);
    let p = r.node(&fill(3, 9, 9), 0);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, p + 128);
    assert!(!r.owned(a), "a plain node waited with no marker ahead of it");
    assert!(r.owned(s), "a sync node handed back with its draws pending");
    assert!(r.owned(p), "a plain node handed back ahead of the sync node before it");
    assert_eq!(r.get(1, 1), 0);
    tile.gate.store(false, Release);
    r.settle();
    assert!(!r.owned(s));
    assert_eq!((r.get(1, 1), r.get(5, 5), r.get(9, 9)), (1, 2, 3));
}

/// The idle stop of a kick and a context dump are markers too.
#[test]
fn the_idle_stop_and_the_context_dump_wait_for_the_jobs_before_them() {
    let (mut r, tile) = pooled(2);
    let a = r.node(&fill(0xab, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), 0);
    r.close(b);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, b);
    r.write(DOORBELL, DOORBELL_KICK);
    r.write(CTX_DUMP, 601);
    // Applied in order: the walk has seen both once a later call is answered.
    let _ = r.p.front.call(|e, _| e.st.dump);
    assert_eq!(r.p.front.read(CAUSE), 0, "a cause bit ahead of the jobs");
    let at = (POOL + 601 * 32) as usize;
    assert_eq!(r.bytes(|m| m[at..at + 16].iter().all(|&x| x == 0)), true);
    tile.gate.store(false, Release);
    r.settle();
    assert_eq!(r.p.front.read(CAUSE), CAUSE_IDLE | CAUSE_DUMP_DONE);
    assert!(r.bytes(|m| m[at..at + 26 * 32]
        .chunks_exact(4)
        .any(|w| w == 0xabu32.to_le_bytes())));
}

/// A ring that comes round to a node whose hand-back waits does not run it again.
#[test]
fn a_ring_that_comes_round_to_a_waiting_node_runs_it_once() {
    let (mut r, tile) = pooled(2);
    let a = r.node(&fill(1, 1, 1), LINK_SYNC);
    // The node links to itself.
    r.bytes(|m| {
        let at = POOL as usize + a as usize * 32;
        let link = u32::from_le_bytes(m[at..at + 4].try_into().unwrap());
        m[at..at + 4].copy_from_slice(&((link & 0xfff) | (a << 12)).to_le_bytes());
    });
    tile.gate.store(true, Release);
    let f = r.p.front.clone();
    let open = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(100));
        tile.gate.store(false, Release);
        drop(f);
    });
    r.start(a);
    r.settle();
    open.join().unwrap();
    let jobs = r.p.front.call(|e, _| e.tile_stats()[0]).unwrap();
    assert_eq!(jobs, 1, "the node ran {jobs} times");
    assert!(!r.owned(a) && r.p.front.parked());
}

/// A reset with jobs in flight lets them finish but completes nothing.
#[test]
fn a_reset_with_jobs_in_flight_completes_nothing() {
    let (mut r, tile) = pooled(2);
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, b + 128);
    let open = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(100));
        tile.gate.store(false, Release);
    });
    r.p.reset();
    open.join().unwrap();
    r.settle();
    assert!(r.owned(b), "a completion after the reset");
    assert_eq!(r.p.front.read(CAUSE), 0);
    assert!(!r.p.front.irq_level());
    assert_eq!(r.p.front.read(EXEC) >> 12, crate::regs::POS_NONE);
}

#[test]
fn the_processors_memory_lends_what_the_shells_lends() {
    let mut r = Rig::new();
    let mut d = Dyn(&mut r.ram);
    assert!(d.lend(POOL, 64, true).is_some(), "the borrow was dropped");
    d.unlend();
}

#[test]
fn the_processors_memory_forwards_the_stores_of_runs() {
    struct Runs(bool);
    impl Memory for Runs {
        fn read(&mut self, _: u64, _: &mut [u8]) -> bool {
            true
        }
        fn write(&mut self, _: u64, _: &[u8]) -> bool {
            true
        }
        fn write_runs(&mut self, _: u64, _: &[u8], _: &[(usize, usize)]) -> bool {
            self.0 = true;
            true
        }
        fn write_diff(&mut self, _: u64, _: &[u8], _: &[u8]) -> Option<u64> {
            Some(7)
        }
        fn log(&mut self, _: LogKind, _: &str) {}
    }
    let mut m = Runs(false);
    let mut d = Dyn(&mut m);
    assert!(d.write_runs(0, &[0; 8], &[(0, 8)]));
    assert_eq!(d.write_diff(0, &[0; 8], &[1; 8]), Some(7));
    assert!(m.0, "write_runs fell back to write");
}

/// A transfer row whose pages meet no queued draw's lands while the fill before it is held up; one
/// over the fill's pixels, or copying them, waits and lands after the fill.
#[test]
fn a_transfer_line_waits_for_the_pool_only_where_its_pages_meet_a_queued_draw() {
    use super::xfer::{host_buffer, host_tex, xfer, HOST};
    // The screen as a 32-bit source: descriptor 2, tiled.
    let screen = 4 << 27 | 2 << 25 | 2 << 19;
    for (y, src, waits) in [
        (200, host_tex(4, 2), false),
        (1, host_tex(4, 2), true),
        (200, screen, true),
    ] {
        let mut rig = Rig::new();
        host_buffer(&mut rig);
        rig.ram.bytes[HOST as usize + 2048..][..32].fill(0x5a);
        rig.draw_on_pool(2);
        rig.e.no_help();
        let tile = rig.ram.tile.clone().unwrap();
        tile.delay_ms.store(300, Relaxed);
        let mut r = PipeRig::from(rig);
        r.node(&fill(1, 1, 1), 0);
        let b = r.node(&xfer(FMT32 | FRONT, src, 0, &[], &[[0, 8, y, 0, 8, 1]]), 0);
        let c = r.node(&[0, 0], 0);
        r.close(c);
        r.start(b - 128);
        if !waits {
            walked_to(&r, c);
            assert_eq!(r.bytes(|m| m[Rig::screen_at(4, 200)]), 0x5a);
            assert_eq!(r.get(1, 1), 0, "the row waited for a fill it does not meet");
        }
        r.settle();
        assert!(!r.owned(b));
        let want = if src == screen { 1 } else { 0x5a };
        assert_eq!(
            r.get(1, y as u64),
            want,
            "row {y}: drawn before the fill it meets"
        );
    }
}

/// A finish node behind draws the CPU reaches only through windows completes when walked, with the
/// draw held; a window access to the draw's page finds it stale until the pool has drawn it.
#[test]
fn a_finish_marker_completes_at_submission_and_the_windows_see_the_pages_pending() {
    let mut rig = Rig::new();
    rig.draw_on_pool(2);
    rig.e.no_help();
    let map = rig.e.share_map();
    let tile = rig.ram.tile.clone().unwrap();
    let mut r = PipeRig::from(rig);
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, b + 128);
    for _ in 0..30_000 {
        if !r.owned(b) {
            break;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    assert!(!r.owned(b), "the finish node waited for its draws");
    assert_eq!(r.p.front.read(CAUSE), CAUSE_PACKET);
    assert_eq!(r.get(5, 5), 0, "drawn with the pool held");
    let at = APERTURE_PITCH * 5 + 5;
    assert!(map.stale_hit(2, at, 1), "a pending page read as current");
    assert!(
        !map.stale_hit(2, APERTURE_PITCH * 300, 1),
        "an untouched page read as stale"
    );
    tile.gate.store(false, Release);
    r.settle();
    assert_eq!((r.get(1, 1), r.get(5, 5)), (1, 2));
    assert!(!map.stale_hit(2, at, 1), "a drawn page still stale");
}

/// A completion behind a draw that samples a texture level the machine keeps no decoded copy of
/// waits for it: once the node is back the guest may rewrite the texels the draw still reads.
#[test]
fn a_completion_waits_for_a_draw_reading_the_guests_texels() {
    let mut rig = super::texture::rig4();
    // No decoded copies: every level is read from the guest's bytes.
    rig.e.texcache.off = true;
    rig.draw_on_pool(2);
    rig.e.no_help();
    let tile = rig.ram.tile.clone().unwrap();
    let mut r = PipeRig::from(rig);
    let a = r.node(&super::tiles::sample(FMT32, 0.0), 0);
    let b = r.node(&[0, 0], LINK_INTERRUPT);
    tile.gate.store(true, Release);
    r.start(a);
    walked_to(&r, b + 128);
    assert!(
        r.owned(b),
        "handed back while a draw reads the guest's texels"
    );
    tile.gate.store(false, Release);
    r.settle();
    assert!(!r.owned(b));
}

/// An upload into a texture a queued draw samples does not wait for it: the draw keeps its decoded
/// copy and shows the texels it was queued with.
#[test]
fn an_upload_into_a_sampled_texture_does_not_wait_for_the_draw_sampling_it() {
    use super::xfer::{host_buffer, host_tex, xfer, HOST};
    let screen = |r: &PipeRig| r.bytes(|m| m[SCREEN as usize..][..0x30000].to_vec());
    let mut want = super::texture::rig4();
    want.run(&super::tiles::sample(FMT32, 0.0));
    let want = want.ram.bytes[SCREEN as usize..][..0x30000].to_vec();
    let mut rig = super::texture::rig4();
    host_buffer(&mut rig);
    rig.ram.bytes[HOST as usize + 2048..][..16].fill(0x5a);
    rig.draw_on_pool(2);
    rig.e.no_help();
    let tile = rig.ram.tile.clone().unwrap();
    tile.delay_ms.store(300, Relaxed);
    let mut r = PipeRig::from(rig);
    let a = r.node(&super::tiles::sample(FMT32, 0.0), 0);
    let tex = FMT32 | 12 << 19;
    r.node(
        &xfer(tex, host_tex(4, 2), 0, &[], &[[0, 4, 26, 0, 4, 1]]),
        0,
    );
    let c = r.node(&[0, 0], 0);
    r.close(c);
    r.start(a);
    walked_to(&r, c);
    let texel = (super::TEXTURE + 26 * 128) as usize;
    assert_eq!(
        r.bytes(|m| m[texel]),
        0x5a,
        "the upload waited for the draw"
    );
    assert!(
        screen(&r).iter().all(|&b| b == 0),
        "the draw ran before the upload"
    );
    r.settle();
    assert!(screen(&r) == want, "the draw sampled the uploaded texels");
}

/// Arsenic's CPU compose reads guest RAM with no window: its settle waits while the stale record
/// holds pages, so the queued pixels are there when it returns.
#[test]
fn a_scan_out_settle_waits_for_the_pixels_a_completed_marker_left_queued() {
    let mut rig = Rig::new();
    rig.draw_on_pool(2);
    rig.e.no_help();
    let map = rig.e.share_map();
    let tile = rig.ram.tile.clone().unwrap();
    let mut r = PipeRig::from(rig);
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    tile.gate.store(true, Release);
    r.start(a);
    for _ in 0..30_000 {
        if !r.owned(b) {
            break;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    assert!(
        !r.owned(b) && r.get(5, 5) == 0,
        "no completion with its draw queued"
    );
    let (f, stale) = (r.p.front.clone(), map.stale());
    let compose = std::thread::spawn(move || f.settle_stale(&stale, WAIT));
    std::thread::sleep(Duration::from_millis(50));
    assert!(
        !compose.is_finished(),
        "the settle returned with pixels queued"
    );
    tile.gate.store(false, Release);
    assert!(compose.join().unwrap());
    assert_eq!((r.get(1, 1), r.get(5, 5)), (1, 2));
}

/// An upload into a texture a queued draw reads from the guest's bytes (no decoded copy) waits for
/// that draw, which shows the texels it was queued with.
#[test]
fn an_upload_waits_for_a_queued_draw_reading_the_guests_texels() {
    use super::xfer::{host_buffer, host_tex, xfer, HOST};
    let screen = |r: &Rig| r.ram.bytes[SCREEN as usize..][..0x30000].to_vec();
    let mut want = super::texture::rig4();
    want.e.texcache.off = true;
    want.run(&super::tiles::sample(FMT32, 0.0));
    let want = screen(&want);
    let mut rig = super::texture::rig4();
    rig.e.texcache.off = true;
    host_buffer(&mut rig);
    rig.ram.bytes[HOST as usize + 2048..][..16].fill(0x5a);
    rig.draw_on_pool(2);
    rig.e.no_help();
    rig.ram.tile.clone().unwrap().delay_ms.store(300, Relaxed);
    let mut r = PipeRig::from(rig);
    let a = r.node(&super::tiles::sample(FMT32, 0.0), 0);
    // The triangle samples texel row 2, row 26 of the texture's tile.
    let upload = [[0, 4, 26, 0, 4, 1]];
    r.node(&xfer(FMT32 | 12 << 19, host_tex(4, 2), 0, &[], &upload), 0);
    r.start(a);
    r.settle();
    let got = r.bytes(|m| m[SCREEN as usize..][..0x30000].to_vec());
    assert!(got == want, "the draw sampled the uploaded texels");
}

/// A table write that maps the screen into the pool window between two fills, by a slot or by
/// descriptor 0, holds the second fill's completion behind it: the window's frames are found again.
#[test]
fn a_window_remapped_between_draws_holds_the_next_completion() {
    // Slot 1 at the screen's first tile, or quarter-size pool tiles reaching the screen's slots.
    for (off, v) in [(TLB_BASE + 8, (SCREEN >> 12) as u32), (DESC_BASE, 0x4e00)] {
        let mut rig = Rig::new();
        rig.draw_on_pool(2);
        rig.e.no_help();
        let _map = rig.e.share_map();
        rig.ram.tile.clone().unwrap().delay_ms.store(400, Relaxed);
        let mut r = PipeRig::from(rig);
        let wait = |r: &PipeRig, f: u32| {
            for _ in 0..30_000 {
                if !r.owned(f) {
                    break;
                }
                std::thread::sleep(Duration::from_millis(1));
            }
            assert!(!r.owned(f));
        };
        let a = r.node(&fill(1, 1, 1), 0);
        let f1 = r.node(&[0, 0], LINK_INTERRUPT);
        r.start(a);
        wait(&r, f1);
        r.settle();
        r.write(off, v);
        r.settle();
        let b = r.node(&fill(2, 5, 5), 0);
        let f2 = r.node(&[0, 0], LINK_INTERRUPT);
        r.start(b);
        wait(&r, f2);
        assert_eq!(
            r.get(5, 5),
            2,
            "{off:#x}: completed before a window-mapped draw"
        );
        r.settle();
    }
}

/// A table-load packet that points the pool window at a page a queued fill stores to, or rewrites
/// descriptor 0, drains the pool first: the CPU reads that window as RAM once it has the stop.
#[test]
fn a_table_load_over_a_pending_page_drains_the_pool_first() {
    let words = [
        [
            0xc000_0000 | ((TLB_BASE / 8 + 1) as u32) << 16 | 1,
            (SCREEN >> 12) as u32,
        ],
        [0xc000_0000 | ((DESC_BASE / 8) as u32) << 16 | 1, 0x5200],
    ];
    for w in words {
        let mut rig = Rig::new();
        rig.draw_on_pool(2);
        rig.e.no_help();
        let _map = rig.e.share_map();
        rig.ram.tile.clone().unwrap().delay_ms.store(400, Relaxed);
        let mut r = PipeRig::from(rig);
        let a = r.node(&fill(1, 1, 1), 0);
        r.node(&w, 0);
        let b = r.node(&[0, 0], LINK_INTERRUPT);
        r.start(a);
        for _ in 0..30_000 {
            if !r.owned(b) {
                break;
            }
            std::thread::sleep(Duration::from_millis(1));
        }
        assert!(!r.owned(b));
        assert_eq!(
            r.get(1, 1),
            1,
            "{w:x?}: the stop came before the fill under the window"
        );
        r.settle();
    }
}

/// A page for the register window, as the shell lends one.
struct Page(Arc<[AtomicU32]>);

impl Page {
    fn on(r: &PipeRig, poll: bool) -> Page {
        let page = Page((0..WINDOW_SIZE / 4).map(|_| AtomicU32::new(0)).collect());
        assert!(r.page.set(page.0.clone()).is_ok(), "one page per rig");
        r.p.front.set_page(page.0.as_ptr() as *mut u32, poll);
        page
    }

    fn word(&self, off: u64) -> u32 {
        self.0[(off / 4) as usize].load(Relaxed)
    }

    /// Every word of the page is what a read returns.
    fn matches_reads(&self, r: &PipeRig, when: &str) {
        for off in (0..WINDOW_SIZE).step_by(4) {
            assert_eq!(self.word(off), r.p.front.read(off), "{when}: {off:#x}");
        }
    }
}

fn wait_until(f: impl Fn() -> bool) -> bool {
    let end = Instant::now() + WAIT;
    while !f() {
        if Instant::now() > end {
            return false;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    true
}

#[test]
fn a_new_pipeline_reads_back_the_engine_before_its_processor_runs() {
    let r = PipeRig::gated(Rig::new(), true);
    let page = Page::on(&r, false);
    let got = [TLB_BASE + 30 * 8, SCISSOR_MIN].map(|o| (page.word(o), r.p.front.read(o)));
    r.hold(false);
    assert_eq!(got, [(1248, 1248), (0xf000_f000, 0xf000_f000)]);
}

#[test]
fn the_page_holds_what_a_read_returns_after_each_kind_of_change() {
    let mut r = PipeRig::new();
    let page = Page::on(&r, false);
    page.matches_reads(&r, "at once");
    r.write(TLB_BASE + 24, 0x1234);
    r.write(DESC_BASE + 8, 0x5200);
    r.write(0x18100, 0xcafe);
    r.write(ENABLE, CAUSE_PACKET | CAUSE_IDLE);
    page.matches_reads(&r, "after the vCPU's writes");
    assert_eq!(page.word(0x18100), 0xcafe);
    let n = r.node(&fill(7, 1, 1), LINK_INTERRUPT);
    r.start(n);
    r.settle();
    page.matches_reads(&r, "after a stop");
    assert_eq!(page.word(CAUSE), CAUSE_PACKET);
    assert_eq!(page.word(EXEC), r.p.front.read(EXEC));
    r.write(CAUSE, 0);
    assert_eq!(page.word(CAUSE), 0, "a clear shows at once");
    r.write(CTX_DUMP, 0x1234);
    r.settle();
    page.matches_reads(&r, "after a context dump");
    assert_eq!(page.word(CAUSE), CAUSE_DUMP_DONE);
}

/// The vCPU clears the cause the handler saw while the processor raises the next stop's: the
/// page ends at the same word as a read, whichever finished last.
#[test]
fn the_page_cause_survives_a_clear_racing_a_raise() {
    for _ in 0..30 {
        let mut r = PipeRig::new();
        let page = Page::on(&r, false);
        r.write(ENABLE, CAUSE_PACKET | CAUSE_IDLE);
        let n: Vec<u32> = (0..20).map(|i| r.node(&[H_COLOUR, i], LINK_INTERRUPT)).collect();
        std::thread::scope(|s| {
            s.spawn(|| {
                for _ in 0..100 {
                    r.p.front.write(CAUSE, !CAUSE_PACKET);
                }
            });
            for &p in &n {
                r.start(p);
                r.settle();
            }
        });
        r.settle();
        assert_eq!(page.word(CAUSE), r.p.front.read(CAUSE));
    }
}

#[test]
fn a_fault_turns_the_page_to_ones_and_a_reset_brings_the_registers_back() {
    let r = PipeRig::new();
    let page = Page::on(&r, false);
    r.write(0x18100, 0xcafe);
    r.settle();
    r.p.front.fail("test");
    assert!((0..WINDOW_SIZE).step_by(4).all(|o| page.word(o) == !0));
    r.p.reset();
    page.matches_reads(&r, "after the reset");
    assert_eq!((page.word(EXEC), page.word(0x18100)), (0xfffff000, 0));
}

/// The parked engine is started at a node nobody has closed yet; three nodes follow it.
fn parked_for_poll(r: &mut PipeRig) -> [u32; 3] {
    let n = parked_fills(r);
    assert!(wait_until(|| r.p.front.parked()));
    n
}

/// A store that closes the node a parked engine waits at runs it with no doorbell, also from
/// the timed sleep the processor has settled into.
#[test]
fn a_plain_store_that_closes_a_parked_node_is_seen_by_the_processor() {
    let mut r = PipeRig::new();
    let _page = Page::on(&r, true);
    let n = parked_for_poll(&mut r);
    assert!(wait_until(|| r.p.front.stats.parks.load(Relaxed) > 0), "it never napped");
    r.bytes(|b| b[POOL as usize + n[0] as usize * 32] |= 1);
    assert!(wait_until(|| !r.owned(n[0])), "the node was not run");
    assert_eq!(r.get(1, 1), 1);
}

/// With no polling a plain store is not seen: the contract's doorbell or timed look is needed.
#[test]
fn without_polling_a_plain_store_waits_for_a_doorbell() {
    let mut r = PipeRig::new();
    let _page = Page::on(&r, false);
    let n = parked_for_poll(&mut r);
    r.bytes(|b| b[POOL as usize + n[0] as usize * 32] |= 1);
    std::thread::sleep(Duration::from_millis(200));
    assert!(r.owned(n[0]));
    r.p.front.doorbell(u64::from(n[0]) * 32);
    assert!(wait_until(|| !r.owned(n[0])));
}
