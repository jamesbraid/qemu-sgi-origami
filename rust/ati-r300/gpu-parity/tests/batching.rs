// SPDX-License-Identifier: BSD-3-Clause
//! Batches on a real device: fences and timeouts while one runs, and a draw past the work bound.

use std::time::{Duration, Instant};

use ati_r300::acceptance::{
    draw_list, floats, load_two_arrays, point_size, t0, t3, window, Bench, Scene, IB2, SCRATCH_WB,
    VRAM_BYTES,
};
use ati_r300::backend::{Backend, Cpu};
use ati_r300::gpu::{GpuContext, WgpuBackend};
use ati_r300::packet::op;
use ati_r300::regs::{
    CP_IB2_BASE, GEN_INT_CNTL, GEN_INT_STATUS, INT_SW, INT_SW_FIRE, RBBM_SOFT_RESET, RBBM_STATUS,
    SCRATCH_ADDR, SCRATCH_REG0, SOFT_RESET_CP,
};
use ati_r300_gpu_parity::contexts;

const FENCE: u32 = 7;
const POS: u32 = 0x4_0000;
const COL: u32 = 0x8_0000;

/// `points` white-to-blue points over the top left of the target, then a fence.
fn stream(b: &mut Bench, points: u32) -> Vec<u32> {
    stream_of(b, points, (1, 1))
}

fn stream_of(b: &mut Bench, points: u32, (w, h): (u32, u32)) -> Vec<u32> {
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(w, h)])];
    let at: Vec<(f32, f32)> = (0..points)
        .map(|i| ((i % 60) as f32 + 2.5, (i % 28) as f32 + 2.5))
        .collect();
    let col: Vec<f32> = (0..points)
        .flat_map(|i| [1.0, 1.0, (i % 251) as f32 / 255.0, 1.0])
        .collect();
    b.ram.put(POS, &floats(&window(&at)));
    b.ram.put(COL, &floats(&col));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(POS, COL));
    p.0.extend(draw_list(1, points));
    p.reg(SCRATCH_REG0, &[FENCE]);
    p.0
}

fn busy(b: &mut Bench) -> bool {
    b.rd(RBBM_STATUS) & 1 << 31 != 0
}

fn resident(ctx: &std::sync::Arc<GpuContext>) -> Bench {
    let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
    Bench::new(Box::new(be))
}

/// The scratch write-backs so far, as (register, value).
fn fences(b: &Bench) -> Vec<(u64, u32)> {
    let word = |d: Vec<u8>| u32::from_le_bytes(d.try_into().unwrap());
    let all = b.ram.writes().into_iter();
    all.map(|(a, d)| ((a - u64::from(SCRATCH_WB)) / 4, word(d)))
        .collect()
}

/// Run `b` until the engine owes nothing.
fn finish(b: &mut Bench) {
    let until = Instant::now() + Duration::from_secs(30);
    while busy(b) && Instant::now() < until {
        b.pump();
    }
    assert_eq!(b.fault(), None);
}

#[test]
fn fences_behind_two_batches_go_out_in_stream_order_and_not_before() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        let before = ctx.batch_count();
        let mut ib = stream(&mut b, 4);
        for (reg, v) in [(1, 11), (2, 12)] {
            ib.extend([t0(SCRATCH_REG0 + 4 * reg, 1), v]);
        }
        b.start_ib(&ib);
        let mut ib = stream(&mut b, 4);
        for (reg, v) in [(0, 21), (1, 22)] {
            ib.extend([t0(SCRATCH_REG0 + 4 * reg, 1), v]);
        }
        b.start_ib(&ib);
        assert_eq!(fences(&b), [], "{}", ctx.adapter());
        ctx.hold_batches(false);
        finish(&mut b);
        assert_eq!(ctx.batch_count() - before, 2, "{}", ctx.adapter());
        assert_eq!(
            fences(&b),
            [(0, FENCE), (1, 11), (2, 12), (0, 21), (1, 22)],
            "{}",
            ctx.adapter()
        );
    }
}

#[test]
fn a_reset_leaves_every_draw_the_stream_consumed() {
    for device in [false, true] {
        let run = |backend: Box<dyn Backend>, hold: Option<&GpuContext>| {
            let mut b = Bench::new(backend);
            if let Some(ctx) = hold {
                ctx.hold_batches(true);
            }
            // The first is submitted; the second stays in the open batch.
            let ib = stream(&mut b, 4);
            b.start_ib(&ib);
            let ib = stream(&mut b, 100);
            b.start_ib(&ib);
            if let Some(ctx) = hold {
                ctx.hold_batches(false);
            }
            if device {
                b.device_reset();
            } else {
                b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
                b.wr(RBBM_SOFT_RESET, 0);
            }
            if let Some((from, end)) = b.eng.owned_span() {
                let mut all = vec![0; (end - from) as usize];
                assert!(b.eng.aperture(from, &mut all, false));
            }
            assert_eq!(b.fault(), None);
            b.board.bytes()
        };
        let want = run(Box::new(Cpu), None);
        for ctx in contexts() {
            let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let got = run(Box::new(be), Some(&ctx));
            assert!(got == want, "device {device} on {}", ctx.adapter());
        }
    }
}

#[test]
fn a_reset_writes_the_fences_of_the_draws_it_leaves() {
    for device in [false, true] {
        let run = |backend: Box<dyn Backend>, hold: Option<&GpuContext>| {
            let mut b = Bench::new(backend);
            b.wr(GEN_INT_CNTL, INT_SW);
            if let Some(ctx) = hold {
                ctx.hold_batches(true);
            }
            let mut ib = stream(&mut b, 4);
            ib.extend([t0(GEN_INT_STATUS, 1), INT_SW_FIRE]);
            ib.extend(draw_list(1, 4));
            ib.extend([t0(SCRATCH_REG0 + 4, 1), 11]);
            ib.extend([t3(op::WAIT_FOR_IDLE, 1), 0]);
            ib.extend([t0(SCRATCH_REG0 + 8, 1), 12]);
            b.start_ib(&ib);
            if let Some(ctx) = hold {
                assert_eq!(fences(&b), []);
                ctx.hold_batches(false);
            }
            if device {
                b.device_reset();
            } else {
                b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
                b.wr(RBBM_SOFT_RESET, 0);
            }
            assert_eq!(b.fault(), None);
            let regs = [SCRATCH_REG0, SCRATCH_REG0 + 8, GEN_INT_STATUS].map(|r| b.rd(r));
            (fences(&b), regs, b.irq())
        };
        let want = run(Box::new(Cpu), None);
        assert_eq!(want.0, [(0, FENCE), (1, 11), (2, 12)]);
        for ctx in contexts() {
            let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let got = run(Box::new(be), Some(&ctx));
            assert_eq!(got, want, "device {device} on {}", ctx.adapter());
        }
    }
}

#[test]
fn a_soft_reset_in_the_stream_keeps_the_fences_ahead_of_it() {
    let run = |backend: Box<dyn Backend>, hold: Option<&GpuContext>| {
        let mut b = Bench::new(backend);
        b.wr(GEN_INT_CNTL, INT_SW);
        if let Some(ctx) = hold {
            ctx.hold_batches(true);
        }
        let mut ib = stream(&mut b, 4);
        ib.extend([t0(GEN_INT_STATUS, 1), INT_SW_FIRE]);
        ib.extend(draw_list(1, 4));
        ib.extend([t0(SCRATCH_REG0 + 4, 1), 11]);
        ib.extend([t0(RBBM_SOFT_RESET, 1), SOFT_RESET_CP]);
        b.start_ib(&ib);
        if let Some(ctx) = hold {
            assert_eq!(fences(&b), []);
            ctx.hold_batches(false);
        }
        let until = Instant::now() + Duration::from_secs(30);
        while fences(&b).len() < 2 && Instant::now() < until {
            b.pump();
        }
        assert_eq!(b.fault(), None);
        let regs = [SCRATCH_REG0, SCRATCH_REG0 + 4, GEN_INT_STATUS].map(|r| b.rd(r));
        (fences(&b), regs, b.irq())
    };
    let want = run(Box::new(Cpu), None);
    assert_eq!(want.0, [(0, FENCE), (1, 11)]);
    for ctx in contexts() {
        let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let got = run(Box::new(be), Some(&ctx));
        assert_eq!(got, want, "{}", ctx.adapter());
    }
}

#[test]
fn fences_that_share_a_word_land_in_stream_order_behind_a_draw() {
    let run = |backend: Box<dyn Backend>| {
        let mut b = Bench::new(backend);
        let mut ib = stream(&mut b, 4);
        // Register 1, then register 0 once SCRATCH_ADDR has moved it onto the same word.
        ib.extend([t0(SCRATCH_REG0 + 4, 1), 11]);
        ib.extend([t0(SCRATCH_ADDR, 1), SCRATCH_WB + 4]);
        ib.extend([t0(SCRATCH_REG0, 1), 22]);
        b.start_ib(&ib);
        finish(&mut b);
        b.ram.get(SCRATCH_WB + 4)
    };
    assert_eq!(run(Box::new(Cpu)), 22);
    for ctx in contexts() {
        let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        assert_eq!(run(Box::new(be)), 22, "{}", ctx.adapter());
    }
}

#[test]
fn a_wait_the_waiter_gives_up_wakes_the_shell_and_faults() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.set_waiter_timeout(Duration::ZERO);
        // Tens of millions of fragments: still running when the zero wait returns.
        let ib = stream_of(&mut b, 20_000, (60, 28));
        b.start_ib(&ib);
        let woken = b.notifications();
        let until = Instant::now() + Duration::from_secs(30);
        while b.notifications() == woken && b.fault().is_none() && Instant::now() < until {
            std::thread::sleep(Duration::from_millis(1));
        }
        b.pump();
        let fault = b.fault().unwrap_or_default();
        assert!(
            fault.contains("did not finish"),
            "{}: {fault:?}",
            ctx.adapter()
        );
    }
}

#[test]
fn a_batch_that_runs_delays_its_fence_and_no_register_read() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        let ib = stream(&mut b, 4);
        b.start_ib(&ib);
        let from = Instant::now();
        assert!(busy(&mut b));
        assert_eq!((b.rd(SCRATCH_REG0), b.ram.get(SCRATCH_WB)), (0, 0));
        assert!(from.elapsed() < Duration::from_secs(5), "{}", ctx.adapter());
        ctx.hold_batches(false);
        let until = Instant::now() + Duration::from_secs(30);
        while busy(&mut b) && Instant::now() < until {
            b.pump();
        }
        assert_eq!(b.ram.get(SCRATCH_WB), FENCE, "{}", ctx.adapter());
        assert_eq!(b.fault(), None);
    }
}

#[test]
fn a_batch_that_never_ends_faults_after_the_timeout() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        ctx.set_wait_timeout(Duration::from_millis(200));
        let ib = stream(&mut b, 4);
        b.start_ib(&ib);
        std::thread::sleep(Duration::from_millis(400));
        b.pump();
        let fault = b.fault().unwrap_or_default();
        assert!(
            fault.contains("did not finish"),
            "{}: {fault:?}",
            ctx.adapter()
        );
        assert_eq!(b.ram.get(SCRATCH_WB), 0);
    }
}

#[test]
fn a_read_of_memory_a_batch_holds_gives_up_at_the_timeout() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        ctx.set_wait_timeout(Duration::from_millis(200));
        let ib = stream(&mut b, 4);
        b.start_ib(&ib);
        let mut px = [0; 4];
        b.eng.aperture(0, &mut px, false);
        let fault = b.fault().unwrap_or_default();
        assert!(
            fault.contains("did not finish"),
            "{}: {fault:?}",
            ctx.adapter()
        );
    }
}

#[test]
fn a_panic_on_the_waiter_thread_faults_the_device() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.break_waiter();
        let ib = stream(&mut b, 4);
        b.start_ib(&ib);
        let until = Instant::now() + Duration::from_secs(30);
        while b.fault().is_none() && Instant::now() < until {
            std::thread::sleep(Duration::from_millis(1));
            b.pump();
        }
        let fault = b.fault().unwrap_or_default();
        assert!(
            fault.contains("waiter panicked"),
            "{}: {fault:?}",
            ctx.adapter()
        );
    }
}

/// More points over a whole 1 MiB target than the work bound lets into one submission.
#[test]
fn a_draw_cut_to_the_work_bound_matches_the_cpu() {
    const POINTS: u32 = 20_000;
    // 20,000 points over 262,144 pixels: more parts than batches in flight.
    let run = |backend: Box<dyn Backend>| {
        let mut b = Bench::new(backend);
        let ib = stream(&mut b, POINTS);
        b.submit_ib(&ib);
        assert_eq!(b.fault(), None);
        if let Some((from, end)) = b.eng.owned_span() {
            let mut all = vec![0; (end - from) as usize];
            b.eng.aperture(from, &mut all, false);
        }
        let s = b.eng.stats();
        (b.board.bytes(), s.fragments, b.ram.get(SCRATCH_WB))
    };
    let cpu = run(Box::new(Cpu));
    assert!(cpu.1 >= u64::from(POINTS), "{}", cpu.1);
    for ctx in contexts() {
        let before = ctx.batch_count();
        let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let gpu = run(Box::new(be));
        assert!(
            ctx.batch_count() - before > 4,
            "the draw did not wait for room"
        );
        assert!(gpu == cpu, "{}: {} {}", ctx.adapter(), gpu.1, cpu.1);
        println!("PARITY cut draw on {}: {POINTS} points", ctx.adapter());
    }
}

#[test]
fn a_cp_soft_reset_drops_the_parts_of_a_cut_draw_still_waiting() {
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        let ib = stream(&mut b, 20_000);
        b.start_ib(&ib);
        assert!(busy(&mut b));
        // The reset waits for the recorded parts.
        ctx.hold_batches(false);
        b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
        b.wr(RBBM_SOFT_RESET, 0);
        // The fence behind the cut draw goes with the parts not recorded.
        assert_eq!(b.ram.get(SCRATCH_WB), 0, "{}", ctx.adapter());
        b.program_cp();
        // Reading what they drew retires the recorded parts.
        let (from, end) = b.eng.owned_span().expect("parts were recorded");
        b.eng
            .aperture(from, &mut vec![0; (end - from) as usize], false);
        // The next draw starts at its own first part.
        let cut = b.eng.stats().fragments;
        let ib = stream(&mut b, 4);
        b.submit_ib(&ib);
        assert_eq!(b.eng.stats().fragments - cut, 4, "{}", ctx.adapter());
        assert_eq!((b.fault(), b.ram.get(SCRATCH_WB)), (None, FENCE));
        assert!(!busy(&mut b), "{}", ctx.adapter());
    }
}

#[test]
fn scratch_moves_behind_a_draw_stop_parsing_at_a_bound_and_submit_it() {
    const GA_POINT_SIZE: u32 = 0x421c;
    const MARKER: u32 = 0x0012_0034;
    const PAIRS: u32 = 4096;
    for ctx in contexts() {
        let mut b = resident(&ctx);
        ctx.hold_batches(true);
        let before = ctx.batch_count();
        let mut ib = stream(&mut b, 4);
        for i in 0..PAIRS {
            ib.extend([t0(SCRATCH_ADDR, 1), SCRATCH_WB + 4 * (i & 1)]);
            ib.extend([t0(SCRATCH_REG0, 1), i]);
        }
        ib.extend([t0(GA_POINT_SIZE, 1), MARKER]);
        b.start_ib(&ib);
        for _ in 0..8 {
            b.pump();
        }
        assert_ne!(b.rd(GA_POINT_SIZE), MARKER, "{}", ctx.adapter());
        assert_eq!(ctx.batch_count() - before, 1, "{}", ctx.adapter());
        assert_eq!(fences(&b), []);
        ctx.hold_batches(false);
        finish(&mut b);
        assert_eq!(b.rd(GA_POINT_SIZE), MARKER);
        // The scene's own fence, then each pair's.
        let pairs = (0..PAIRS).map(|i| (u64::from(i & 1), i));
        let all: Vec<_> = std::iter::once((0, FENCE)).chain(pairs).collect();
        assert_eq!(fences(&b), all, "{}", ctx.adapter());
    }
}

#[test]
fn a_stream_that_never_goes_dry_still_gets_its_fences_out() {
    const GA_POINT_SIZE: u32 = 0x421c;
    const MARKER: u32 = 0x0012_0034;
    const REWRITES: u32 = 8192;
    for ctx in contexts() {
        let mut b = resident(&ctx);
        let again: Vec<u32> = (0..REWRITES)
            .flat_map(|i| [t0(SCRATCH_REG0 + 4, 1), i])
            .collect();
        b.ram.put(IB2, &again);
        // Once first, so a cold shader cache's compile is not timed against the stream.
        let first = stream(&mut b, 4);
        b.start_ib(&first);
        finish(&mut b);
        b.ram.put(SCRATCH_WB, &[0]);
        let mut ib = stream(&mut b, 4);
        for _ in 0..128 {
            ib.extend([t0(CP_IB2_BASE, 2), IB2, again.len() as u32]);
        }
        ib.extend([t0(GA_POINT_SIZE, 1), MARKER]);
        b.ring_ib(&ib);
        while b.ram.get(SCRATCH_WB) != FENCE && b.rd(GA_POINT_SIZE) != MARKER {
            b.slice();
            std::thread::sleep(Duration::from_millis(2));
        }
        assert_ne!(b.rd(GA_POINT_SIZE), MARKER, "{}", ctx.adapter());
        assert_eq!(b.ram.get(SCRATCH_WB), FENCE, "{}", ctx.adapter());
        finish(&mut b);
        assert_eq!(b.rd(SCRATCH_REG0 + 4), REWRITES - 1);
    }
}
