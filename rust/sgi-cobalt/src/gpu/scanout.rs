// SPDX-License-Identifier: BSD-3-Clause
//! Arsenic's scan-out on the page pool: the plane the registers describe (`plane_word` in the
//! Arsenic crate), composed by a kernel from the pool's copy of the frame buffer into a lent
//! buffer. The arithmetic is `Scanout::compose` there; this side brings its pages into the pool.

use std::collections::{BTreeSet, HashSet};

use sgi_gpu_core::{Fragment, Scanout, ScanoutPipeline, ScanoutShaders};

use super::{pool::PFN_LIMIT, Gpu3d};
use crate::mem::Memory;

const KERNEL: Fragment = Fragment::new("cobalt_scanout.wgsl", include_str!("shaders/scanout.wgsl"));

/// Words of a plane description and where the tile list follows: `PLANE_WORDS`
/// in the Arsenic crate and `P_TILES` in scanout.wgsl.
pub const PLANE_WORDS: usize = 1104;
const WORD_WIDTH: usize = 0;
const WORD_HEIGHT: usize = 1;
const WORD_BYTES: usize = 2;
const WORD_LINEAR: usize = 4;
const WORD_PITCH: usize = 5;
const WORD_BASE: usize = 6;
const WORD_COLUMNS: usize = 7;

/// A tile is 512 bytes by 128 lines; its page frames follow one another.
const TILE_LINES: u64 = 128;
const TILE_ROW_BYTES: u64 = 512;
const PAGE: u64 = 4096;
/// Largest plane drawn, in pixels each way, as the CPU's.
const MAX_DIM: u64 = 4096;

pub(super) struct Kernel {
    pipeline: ScanoutPipeline,
    group: wgpu::BindGroup,
    scan: Scanout,
    pixels: u32,
}

fn entry(binding: u32) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only: true },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

impl Kernel {
    /// Room for `pixels`: the output buffer the scan-out keeps for readback is that large.
    fn new(g: &Gpu3d, pixels: u32) -> Result<Kernel, String> {
        let gpu = g.pool.gpu();
        let mut kernel = KERNEL;
        // The test that a changed kernel is caught replaces a piece of its text.
        if let Some((from, to)) = &g.scan_patch {
            if !kernel.text.contains(from.as_str()) {
                return Err(format!("the kernel has no {from:?} to patch"));
            }
            let text = Box::leak(kernel.text.replacen(from.as_str(), to, 1).into_boxed_str());
            kernel = Fragment::new(kernel.name, text);
        }
        let layout = gpu
            .device
            .create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("cobalt scanout pool"),
                entries: &[entry(0), entry(1)],
            });
        let pipeline = ScanoutPipeline::new(
            gpu,
            &ScanoutShaders {
                label: "cobalt arsenic",
                body: &[kernel],
                library: &[],
                defines: &[],
                layouts: &[&layout],
            },
        )?;
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("cobalt scanout pool"),
            layout: &layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: g.pool.pages.buffer.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: g.pool.table.buffer.as_entire_binding(),
                },
            ],
        });
        // The plane's words, and a page frame for each tile of a plane 4096 pixels square.
        let slot = (PLANE_WORDS + 32 * 256) as u64 * 4;
        let scan = Scanout::new(gpu, &pipeline, pixels, slot);
        Ok(Kernel {
            pipeline,
            group,
            scan,
            pixels,
        })
    }
}

/// The page frames a plane reads, and the tile list that names them: `None`
/// where a page or the list is not guest RAM the pool can hold, which the
/// CPU's scan-out would show as zero and log.
struct Reads {
    pages: BTreeSet<u64>,
    tiles: Vec<u32>,
}

fn reads<M: Memory>(mem: &mut M, plane: &[u32]) -> Option<Reads> {
    let (w, h, bytes) = (
        u64::from(plane[WORD_WIDTH]),
        u64::from(plane[WORD_HEIGHT]),
        u64::from(plane[WORD_BYTES]),
    );
    let mut out = Reads {
        pages: BTreeSet::new(),
        tiles: Vec::new(),
    };
    let row = w * bytes;
    if plane[WORD_LINEAR] != 0 {
        let (base, pitch) = (u64::from(plane[WORD_BASE]), u64::from(plane[WORD_PITCH]));
        for y in 0..h {
            let first = base + y * pitch;
            out.pages.extend(first / PAGE..=(first + row - 1) / PAGE);
        }
    } else {
        let columns = u64::from(plane[WORD_COLUMNS]);
        let used = row.div_ceil(TILE_ROW_BYTES);
        for ty in 0..h.div_ceil(TILE_LINES) {
            let mut list = vec![0u8; columns as usize * 2];
            if !mem.read(u64::from(plane[WORD_BASE]) + ty * columns * 2, &mut list) {
                return None;
            }
            let lines = (h - ty * TILE_LINES).min(TILE_LINES);
            let pages = (lines * TILE_ROW_BYTES).div_ceil(PAGE);
            for (c, e) in list.chunks_exact(2).enumerate() {
                // A tile is 16 pages from `tile << 4`; the whole line gives a tile row's columns.
                let pfn = u64::from(u16::from_le_bytes([e[0], e[1]])) << 4;
                out.tiles.push(pfn as u32);
                if (c as u64) < used {
                    out.pages.extend(pfn..pfn + pages);
                }
            }
        }
    }
    (out.pages.last().is_none_or(|&p| p < PFN_LIMIT)).then_some(out)
}

impl Gpu3d {
    /// Compose the plane `plane` describes into `dst` as 0x00RRGGBB, `stride`
    /// words a row: its size, or `None` where the CPU's scan-out has to draw it
    /// (the plane's size is not drawn, or a page of it is not RAM). Closes the
    /// open batch first, so the frame buffer is whole in guest memory, and
    /// uploads the pages whose contents changed since the last frame. A GPU
    /// failure faults the device, as in a batch; a destination the kernel
    /// refuses (too small for the plane) is the caller's, and does not.
    pub fn compose<M: Memory>(
        &mut self,
        mem: &mut M,
        plane: &[u32],
        dst: &wgpu::Buffer,
        stride: u32,
    ) -> Result<Option<(u32, u32)>, String> {
        if self.broken("in a scan-out compose") || plane.len() != PLANE_WORDS {
            return Ok(None);
        }
        let (w, h) = (plane[WORD_WIDTH], plane[WORD_HEIGHT]);
        if w == 0 || h == 0 || u64::from(w) > MAX_DIM || u64::from(h) > MAX_DIM {
            return Ok(None);
        }
        self.flush(mem);
        if self.faulted() {
            return Ok(None);
        }
        self.injected()
            .inspect_err(|e| self.lose("in a scan-out compose", e))?;
        let Some(r) = reads(mem, plane) else {
            return Ok(None);
        };
        if r.pages.len() > self.pool.capacity() {
            return Ok(None);
        }
        let needed: Vec<u64> = r.pages.iter().copied().collect();
        let loaded = self.pool.load(mem, &needed, &HashSet::new());
        let (loaded, reused) = loaded.inspect_err(|e| self.lose("in a scan-out compose", e))?;
        self.stats.loaded += loaded as u64;
        self.stats.reused += reused as u64;
        if !needed.iter().all(|&p| self.pool.resident(p)) {
            return Ok(None);
        }
        let pixels = w * h;
        if self.scanout.as_ref().is_none_or(|k| k.pixels < pixels) {
            let k = Kernel::new(self, pixels.max(1280 * 1024));
            self.scanout = Some(k.inspect_err(|e| self.lose("in a scan-out compose", e))?);
        }
        let k = self.scanout.as_mut().expect("made above");
        let slot: Vec<u8> = plane
            .iter()
            .chain(&r.tiles)
            .flat_map(|v| v.to_le_bytes())
            .collect();
        let done = k
            .scan
            .compose_into(&k.pipeline, w, h, &slot, &[&k.group], dst, stride);
        if let Err(e) = done {
            if let Err(device) = self.pool.gpu().check() {
                self.lose("in a scan-out compose", &device);
            }
            return Err(e);
        }
        self.stats.composed += 1;
        Ok(Some((w, h)))
    }
}
