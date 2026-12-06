// SPDX-License-Identifier: BSD-3-Clause
//! Keeps the card at boost clocks while the back end is in use: one small kernel at a time on the
//! back end's own queue, so there is no second context to switch to. Off unless asked for.

use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use sgi_gpu_core::Gpu;

/// No batch for this long and the spin stops until the next one.
const IDLE: Duration = Duration::from_secs(1);
/// `used` before the first batch and after a rest.
const NEVER: u64 = u64::MAX;

/// One workgroup of dependent integer work, about 0.1 ms at boost clocks: a batch submitted
/// behind it waits less than the card needs to wake from idle.
const SPIN: &str = "
@group(0) @binding(0) var<storage, read_write> o: array<u32>;
@compute @workgroup_size(32)
fn main(@builtin(local_invocation_index) i: u32) {
    var x = i + 1u;
    for (var k = 0u; k < 5000u; k++) { x = x * 1664525u + 1013904223u; }
    o[i] = x;
}";

struct Shared {
    epoch: Instant,
    /// Milliseconds after `epoch` of the last batch, and whether the spin is stopped for want of
    /// one, or told to end.
    used: AtomicU64,
    asleep: AtomicBool,
    /// Kernels submitted, for the test.
    spins: AtomicU64,
    quit: AtomicBool,
    lock: Mutex<()>,
    wake: Condvar,
}

impl Shared {
    /// No batch for `IDLE`, or none since a rest.
    fn stale(&self) -> bool {
        let used = self.used.load(Ordering::SeqCst);
        used == NEVER
            || (self.epoch.elapsed().as_millis() as u64).saturating_sub(used)
                > IDLE.as_millis() as u64
    }
}

pub(super) struct KeepWarm {
    shared: Arc<Shared>,
    thread: Option<JoinHandle<()>>,
}

impl KeepWarm {
    pub fn new(gpu: &Arc<Gpu>) -> KeepWarm {
        let shared = Arc::new(Shared {
            epoch: Instant::now(),
            used: AtomicU64::new(NEVER),
            asleep: AtomicBool::new(false),
            spins: AtomicU64::new(0),
            quit: AtomicBool::new(false),
            lock: Mutex::new(()),
            wake: Condvar::new(),
        });
        let (g, s) = (Arc::clone(gpu), Arc::clone(&shared));
        let thread = std::thread::Builder::new()
            .name("cobalt-warm".into())
            .spawn(move || spin(&g, &s))
            .ok();
        KeepWarm { shared, thread }
    }

    /// A batch is going to the GPU: start the spin if it stopped.
    pub fn touch(&self) {
        let s = &self.shared;
        s.used
            .store(s.epoch.elapsed().as_millis() as u64, Ordering::SeqCst);
        if s.asleep.load(Ordering::SeqCst) {
            let _g = s.lock.lock().unwrap_or_else(|e| e.into_inner());
            s.wake.notify_one();
        }
    }

    /// Stop the spin now (a pause or reset); the next `touch` starts it again.
    pub fn rest(&self) {
        self.shared.used.store(NEVER, Ordering::SeqCst);
    }
}

impl Drop for KeepWarm {
    fn drop(&mut self) {
        self.shared.quit.store(true, Ordering::Release);
        {
            let _g = self.shared.lock.lock().unwrap_or_else(|e| e.into_inner());
            self.shared.wake.notify_one();
        }
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

fn spin(gpu: &Gpu, s: &Shared) {
    let module = gpu
        .device
        .create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("cobalt warm"),
            source: wgpu::ShaderSource::Wgsl(SPIN.into()),
        });
    let pipeline = gpu
        .device
        .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("cobalt warm"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
    let buf = gpu.buffer("cobalt warm", 128, wgpu::BufferUsages::STORAGE);
    let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry {
            binding: 0,
            resource: buf.as_entire_binding(),
        }],
    });
    let (mut sent, done) = (0u64, Arc::new(AtomicU64::new(0)));
    while !s.quit.load(Ordering::Acquire) {
        if s.stale() {
            let g = s.lock.lock().unwrap_or_else(|e| e.into_inner());
            s.asleep.store(true, Ordering::SeqCst);
            // A touch since the check above set `used` before it looked at `asleep`.
            if s.stale() && !s.quit.load(Ordering::Acquire) {
                drop(s.wake.wait(g));
            }
            s.asleep.store(false, Ordering::Release);
            continue;
        }
        // A blocking wait here would hold the device's fence lock against the batches' submits.
        if sent > done.load(Ordering::Acquire) {
            gpu.poll();
            if gpu.check().is_err() {
                return;
            }
            std::thread::sleep(Duration::from_micros(20));
            continue;
        }
        let mut enc = gpu.encoder("cobalt warm");
        {
            let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(1, 1, 1);
        }
        gpu.queue.submit([enc.finish()]);
        sent += 1;
        s.spins.fetch_add(1, Ordering::Relaxed);
        let (d, n) = (Arc::clone(&done), sent);
        gpu.on_done(move || {
            d.fetch_max(n, Ordering::AcqRel);
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gpu::tests::adapter;

    fn settle(w: &KeepWarm, pause: Duration) -> u64 {
        std::thread::sleep(pause);
        w.shared.spins.load(Ordering::Relaxed)
    }

    #[test]
    fn the_spin_runs_after_a_batch_and_stops_when_rested_or_idle() {
        let Some(a) = adapter() else { return };
        let w = KeepWarm::new(&a);
        assert_eq!(
            settle(&w, Duration::from_millis(300)),
            0,
            "no spin before a batch"
        );
        w.touch();
        let first = settle(&w, Duration::from_millis(500));
        assert!(first > 0, "touch starts the spin");
        w.rest();
        let at_rest = settle(&w, Duration::from_millis(300));
        assert_eq!(
            settle(&w, Duration::from_millis(300)),
            at_rest,
            "a rested spin stops"
        );
        w.touch();
        assert!(
            settle(&w, Duration::from_millis(500)) > at_rest,
            "the next batch restarts it"
        );
        let live = settle(&w, Duration::from_millis(100));
        let idle = settle(&w, IDLE + Duration::from_millis(600));
        let after = settle(&w, Duration::from_millis(300));
        assert!(idle >= live);
        assert_eq!(after, idle, "an idle second stops the spin");
        drop(w);
    }
}
