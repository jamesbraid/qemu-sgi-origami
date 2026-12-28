// SPDX-License-Identifier: BSD-3-Clause
//! Board memory held on the device, in as many storage bindings as the adapter needs.

use sgi_gpu_core::GpuMemory;

use super::{sysmem, GpuContext};
use crate::backend::Failure;

/// The kernels bind this many slices: a 256 MiB board on lavapipe's 128 MiB bindings.
const SLICES: u64 = 2;

pub struct Resident {
    slices: Vec<GpuMemory>,
    /// A bit for each word the draws have stored since `take_written` (`rop.wgsl`).
    written: GpuMemory,
    /// The current draw's view of system memory, and buffers that stand in without one.
    system: Option<sysmem::Bound>,
    no_system: [wgpu::Buffer; 2],
    slice: u64,
    size: u64,
}

impl Resident {
    /// `size` zeroed bytes, cut at the adapter's largest binding.
    pub fn new(ctx: &GpuContext, size: u64) -> Result<Resident, String> {
        let caps = &ctx.gpu.caps;
        Resident::sliced(ctx, size, caps.max_storage_binding.min(caps.max_buffer))
    }

    /// `new` with slices of at most `limit` bytes, so a test can cut a small board.
    pub fn sliced(ctx: &GpuContext, size: u64, limit: u64) -> Result<Resident, String> {
        let slice = limit.min(size) & !4095;
        if !size.is_multiple_of(4096) || slice == 0 || size > slice * SLICES {
            return Err(format!(
                "board memory of {size} bytes does not fit {SLICES} bindings of {limit}"
            ));
        }
        let slices = (0..size.div_ceil(slice))
            .map(|i| {
                let len = slice.min(size - i * slice);
                GpuMemory::new(&ctx.gpu, "r300 board", len)
            })
            .collect::<Result<_, _>>()?;
        let written = GpuMemory::new(&ctx.gpu, "r300 board written", size / 32)?;
        let no_system = [0, 1].map(|_| {
            ctx.gpu
                .buffer("r300 no system memory", 16, wgpu::BufferUsages::STORAGE)
        });
        Ok(Resident {
            written,
            system: None,
            no_system,
            slices,
            slice,
            size,
        })
    }

    pub(super) fn system(&self) -> Option<&sysmem::Bound> {
        self.system.as_ref()
    }

    pub(super) fn set_system(&mut self, system: Option<sysmem::Bound>) {
        self.system = system;
    }

    /// The system-page words and their table, as `rop.wgsl` binds them.
    pub(super) fn system_buffers(&self) -> [&wgpu::Buffer; 2] {
        match &self.system {
            Some(s) => s.buffers(),
            None => self.no_system.each_ref(),
        }
    }

    pub fn size(&self) -> u64 {
        self.size
    }

    pub(super) fn slice_words(&self) -> u32 {
        (self.slice / 4) as u32
    }

    pub(super) fn written(&self) -> &wgpu::Buffer {
        &self.written.buffer
    }

    /// Give `sink` the runs of words the draws stored in the pages of `off..end`, and forget them.
    pub(super) fn take_written(
        &self,
        ctx: &GpuContext,
        off: u64,
        end: u64,
        sink: &mut dyn FnMut(u64, &[u8]),
    ) -> Result<(), Failure> {
        // A page is 1024 words: 128 bytes of bits.
        let (first, last) = (off / 4096, end.min(self.size).div_ceil(4096));
        if first >= last {
            return Ok(());
        }
        let mut bits = vec![0; ((last - first) * 128) as usize];
        ctx.read_bounded(self.written(), first * 128, &mut bits)?;
        let marked = |p: u64| bits[((p - first) * 128) as usize..][..128] != [0; 128];
        let mut at = first;
        while at < last {
            if !marked(at) {
                at += 1;
                continue;
            }
            let to = (at..last).find(|&p| !marked(p)).unwrap_or(last);
            let mut data = vec![0; ((to - at) * 4096) as usize];
            let mut done = 0;
            for (m, o, n) in self.parts(at * 4096, data.len() as u64) {
                ctx.read_bounded(&m.buffer, o, &mut data[done..done + n as usize])?;
                done += n as usize;
            }
            let base = ((at - first) * 128) as usize;
            let set = |w: usize| bits[base + w / 8] >> (w % 8) & 1 != 0;
            let words = data.len() / 4;
            let mut w = 0;
            while w < words {
                if !set(w) {
                    w += 1;
                    continue;
                }
                let e = (w..words).find(|&e| !set(e)).unwrap_or(words);
                sink(at * 4096 + 4 * w as u64, &data[4 * w..4 * e]);
                w = e;
            }
            at = to;
        }
        let mut enc = ctx.gpu.encoder("r300 board written");
        enc.clear_buffer(self.written(), first * 128, Some((last - first) * 128));
        ctx.gpu.submit(enc);
        Ok(())
    }

    /// The buffer behind binding `i`; a board of one slice binds it twice.
    pub(super) fn buffer(&self, i: usize) -> &wgpu::Buffer {
        &self.slices[i.min(self.slices.len() - 1)].buffer
    }

    /// The part of each slice that `off..off + len` covers: slice, offset in it, length.
    fn parts(&self, off: u64, len: u64) -> impl Iterator<Item = (&GpuMemory, u64, u64)> {
        assert!(off.checked_add(len).is_some_and(|e| e <= self.size));
        let end = off + len;
        self.slices.iter().enumerate().filter_map(move |(i, m)| {
            let base = i as u64 * self.slice;
            let (a, b) = (off.max(base), end.min(base + m.size()));
            (a < b).then(|| (m, a - base, b - a))
        })
    }

    /// Queue an upload, which lands before anything submitted after it. Offset and length are
    /// multiples of 4.
    pub fn write(&self, off: u64, bytes: &[u8]) {
        assert!(off.is_multiple_of(4) && bytes.len().is_multiple_of(4));
        let mut at = 0;
        for (m, o, n) in self.parts(off, bytes.len() as u64) {
            m.write(o, &bytes[at..at + n as usize]);
            at += n as usize;
        }
    }

    /// The bytes after every submission so far.
    pub fn read(&self, off: u64, len: u64) -> Result<Vec<u8>, String> {
        let mut out = Vec::with_capacity(len as usize);
        for (m, o, n) in self.parts(off, len) {
            out.extend(m.read(o, n)?);
        }
        Ok(out)
    }
}
