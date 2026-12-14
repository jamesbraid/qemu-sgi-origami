// SPDX-License-Identifier: BSD-3-Clause
//! What every board's scan-out compose shares: the compute kernel's bind
//! layout and dispatch, and the worker thread that waits for the GPU and
//! then tells the C side (`done` runs there, never under the big lock).

use std::ffi::c_void;
use std::sync::mpsc::{channel, Receiver, Sender};
use std::thread::JoinHandle;

use sgi_gpu_core::Gpu;

pub(crate) fn storage(binding: u32, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only }, has_dynamic_offset: false, min_binding_size: None },
        count: None,
    }
}

/// One WGSL module's entry points over a single bind group of storage
/// buffers, `writable` of them read-write.
pub(crate) struct Kernel {
    label: &'static str,
    layout: wgpu::BindGroupLayout,
    pipelines: Vec<wgpu::ComputePipeline>,
}

impl Kernel {
    pub(crate) fn new(gpu: &Gpu, label: &'static str, source: &str, entries: &[&str], buffers: u32, writable: &[u32]) -> Kernel {
        let bindings: Vec<_> = (0..buffers).map(|b| storage(b, !writable.contains(&b))).collect();
        let layout = gpu.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: Some(label), entries: &bindings });
        let module = gpu.device.create_shader_module(wgpu::ShaderModuleDescriptor { label: Some(label), source: wgpu::ShaderSource::Wgsl(source.into()) });
        let playout = gpu.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: Some(label), bind_group_layouts: &[Some(&layout)], immediate_size: 0 });
        let pipelines = entries
            .iter()
            .map(|entry| {
                gpu.device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                    label: Some(label),
                    layout: Some(&playout),
                    module: &module,
                    entry_point: Some(entry),
                    compilation_options: Default::default(),
                    cache: None,
                })
            })
            .collect();
        Kernel { label, layout, pipelines }
    }

    /// Bind `buffers` in order and run each `(entry, groups_x, groups_y)` in
    /// one pass; the dispatches see each other's storage writes.
    pub(crate) fn run(&self, gpu: &Gpu, buffers: &[&wgpu::Buffer], dispatches: &[(usize, u32, u32)]) -> Result<wgpu::SubmissionIndex, String> {
        let entries: Vec<_> = buffers.iter().enumerate().map(|(i, b)| wgpu::BindGroupEntry { binding: i as u32, resource: b.as_entire_binding() }).collect();
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor { label: Some(self.label), layout: &self.layout, entries: &entries });
        let mut enc = gpu.encoder(self.label);
        {
            let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some(self.label), timestamp_writes: None });
            pass.set_bind_group(0, &group, &[]);
            for &(entry, x, y) in dispatches {
                pass.set_pipeline(&self.pipelines[entry]);
                pass.dispatch_workgroups(x, y, 1);
            }
        }
        let index = gpu.submit(enc);
        gpu.check()?;
        Ok(index)
    }
}

/// A C pointer the C side keeps alive until the job's `done` ran or the
/// compose's quiesce returned.
pub(crate) struct Raw<T>(pub *mut T);
// SAFETY: see above; the pointee is not touched from two threads at once.
unsafe impl<T> Send for Raw<T> {}

impl<T> Raw<T> {
    /// A method, so a closure captures the whole `Raw` and stays `Send`.
    pub(crate) fn get(&self) -> *mut T {
        self.0
    }
}

pub(crate) type DoneFn = unsafe extern "C" fn(opaque: *mut c_void, ok: bool);

enum Msg {
    Run(Box<dyn FnOnce() + Send>),
    Quiesce(Sender<()>),
}

/// The thread a board's composes run on, one at a time, in order.
pub(crate) struct Worker {
    jobs: Option<Sender<Msg>>,
    thread: Option<JoinHandle<()>>,
}

impl Worker {
    pub(crate) fn new(name: &str) -> Result<Worker, String> {
        let (tx, rx): (Sender<Msg>, Receiver<Msg>) = channel();
        let thread = std::thread::Builder::new()
            .name(name.into())
            .spawn(move || {
                for msg in rx {
                    match msg {
                        Msg::Run(f) => f(),
                        Msg::Quiesce(ack) => {
                            let _ = ack.send(());
                        }
                    }
                }
            })
            .map_err(|e| format!("{name}: {e}"))?;
        Ok(Worker { jobs: Some(tx), thread: Some(thread) })
    }

    /// False if the worker is gone and nothing was queued.
    pub(crate) fn run(&self, f: impl FnOnce() + Send + 'static) -> bool {
        self.jobs.as_ref().is_some_and(|j| j.send(Msg::Run(Box::new(f))).is_ok())
    }

    /// Returns when every job queued so far has finished.
    pub(crate) fn quiesce(&self) {
        let (ack, wait) = channel();
        if self.jobs.as_ref().is_some_and(|j| j.send(Msg::Quiesce(ack)).is_ok()) {
            let _ = wait.recv();
        }
    }
}

impl Drop for Worker {
    fn drop(&mut self) {
        self.jobs = None;
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

/// `work` as a worker job that then calls the C `done` with how it went.
pub(crate) fn compose_job(what: &'static str, done: DoneFn, opaque: Raw<c_void>, work: impl FnOnce() -> Result<(), String> + Send + 'static) -> impl FnOnce() + Send + 'static {
    move || {
        let ok = match std::panic::catch_unwind(std::panic::AssertUnwindSafe(work)) {
            Ok(Ok(())) => true,
            Ok(Err(e)) => {
                eprintln!("sgi-gpu: {what}: {e}");
                false
            }
            Err(_) => {
                eprintln!("sgi-gpu: {what} panicked");
                false
            }
        };
        // SAFETY: the C callback is valid for `opaque` until it has run.
        unsafe { done(opaque.get(), ok) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU32, Ordering};
    use std::time::Duration;

    unsafe extern "C" fn done(opaque: *mut c_void, ok: bool) {
        // SAFETY: the test keeps the counter until `quiesce` returns.
        unsafe { (*opaque.cast::<AtomicU32>()).fetch_add(if ok { 1 } else { 100 }, Ordering::SeqCst) };
    }

    /// A board's compose may still be out when the device is torn down: `quiesce` must not return
    /// before its `done` ran, whether the job worked, failed or panicked.
    #[test]
    fn quiesce_waits_for_every_compose_to_call_done() {
        let ran = AtomicU32::new(0);
        let opaque = || Raw((&raw const ran).cast_mut().cast::<c_void>());
        let w = Worker::new("test").unwrap();
        assert!(w.run(compose_job("slow", done, opaque(), || {
            std::thread::sleep(Duration::from_millis(100));
            Ok(())
        })));
        assert!(w.run(compose_job("failing", done, opaque(), || Err("device lost".into()))));
        assert!(w.run(compose_job("panicking", done, opaque(), || panic!("boom"))));
        w.quiesce();
        assert_eq!(ran.load(Ordering::SeqCst), 1 + 100 + 100, "done ran once for each, the slow one first");
        // Dropping the worker with a job queued also runs it to its done.
        assert!(w.run(compose_job("last", done, opaque(), || Ok(()))));
        drop(w);
        assert_eq!(ran.load(Ordering::SeqCst), 1 + 100 + 100 + 1);
    }
}
