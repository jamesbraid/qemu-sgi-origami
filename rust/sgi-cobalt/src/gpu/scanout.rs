// SPDX-License-Identifier: BSD-3-Clause
//! Arsenic's scan-out on the page pool: the plane the registers describe (`plane_word` in the
//! Arsenic crate), composed by a kernel from the pool's copy of the frame buffer, a strip of
//! lines at a time where its pages do not all fit.

use std::collections::BTreeSet;
use std::sync::Arc;

use sgi_gpu_core::{set_bind_group, Fragment, Gpu, Scanout, ScanoutPipeline, ScanoutShaders};

use super::{pool::PFN_LIMIT, Gpu3d, GpuCache};
use crate::mem::{LogKind, Memory};

const KERNEL: Fragment = Fragment::new("cobalt_scanout.wgsl", include_str!("shaders/scanout.wgsl"));

/// Words of a plane description: `PLANE_WORDS` in the Arsenic crate.
pub const PLANE_WORDS: usize = 1368;
const WORD_WIDTH: usize = 0;
const WORD_HEIGHT: usize = 1;
const WORD_BYTES: usize = 2;
const WORD_LINEAR: usize = 4;
const WORD_PITCH: usize = 5;
const WORD_BASE: usize = 6;
const WORD_COLUMNS: usize = 7;
const WORD_OVERLAY_SHOW: usize = 1104;
const WORD_OVERLAY_COLUMNS: usize = 1105;
const WORD_OVERLAY_BASE: usize = 1106;

/// Lines a strip holds at most: one bit each in the slot's row mask.
const STRIP_LINES: u64 = 4096;
const MASK_WORDS: usize = (STRIP_LINES / 32) as usize;
/// What follows the plane in the kernel's slot (`P_Y0` on in scanout.wgsl): the strip's first line,
/// its first tile row, the overlay list's start, the row mask, then the tile lists, plane's first.
const SLOT_Y0: usize = PLANE_WORDS;
const SLOT_TILE_ROW: usize = PLANE_WORDS + 1;
const SLOT_OVERLAY_AT: usize = PLANE_WORDS + 2;
const SLOT_GONE: usize = PLANE_WORDS + 3;
const SLOT_TILES: usize = SLOT_GONE + MASK_WORDS;

/// A tile is 512 bytes by 128 lines; its page frames follow one another.
const TILE_LINES: u64 = 128;
const TILE_ROW_BYTES: u64 = 512;
const PAGE: u64 = 4096;

struct CompiledScanout {
    layout: wgpu::BindGroupLayout,
    pipeline: ScanoutPipeline,
}

impl CompiledScanout {
    fn new(gpu: &Gpu, patch: Option<&(String, String)>) -> Result<Self, String> {
        let mut kernel = KERNEL;
        // The test that a changed kernel is caught replaces a piece of its text.
        if let Some((from, to)) = patch {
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
        Ok(Self { layout, pipeline })
    }
}

pub(super) struct Kernel {
    compiled: Arc<CompiledScanout>,
    group: wgpu::BindGroup,
    header: wgpu::Buffer,
    slot: wgpu::Buffer,
    slot_group: wgpu::BindGroup,
    /// The last range of a destination bound, in bytes from its start, and the group that binds it.
    frame: Option<(wgpu::Buffer, u64, u64, wgpu::BindGroup)>,
    /// A line outside RAM has been logged: once is what the CPU's scan-out does.
    noted: bool,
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

fn slot_buffer(gpu: &Gpu, words: usize) -> wgpu::Buffer {
    gpu.buffer(
        "cobalt scanout slot",
        words as u64 * 4,
        wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
    )
}

fn slot_binding(gpu: &Gpu, pipeline: &ScanoutPipeline, slot: &wgpu::Buffer) -> wgpu::BindGroup {
    gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("cobalt scanout slot"),
        layout: &pipeline.slot_layout,
        entries: &[wgpu::BindGroupEntry {
            binding: 0,
            resource: slot.as_entire_binding(),
        }],
    })
}

impl Kernel {
    fn new(g: &Gpu3d) -> Result<Kernel, String> {
        static CACHE: GpuCache<CompiledScanout> = GpuCache::new();
        let gpu = g.pool.gpu();
        let compiled = match &g.scan_patch {
            Some(patch) => Arc::new(CompiledScanout::new(gpu, Some(patch))?),
            None => CACHE.get_or_try_init(gpu, || CompiledScanout::new(gpu, None))?,
        };
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("cobalt scanout pool"),
            layout: &compiled.layout,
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
        // Room for the tile list of a strip of 4096 lines of a plane 4096 pixels wide; a plane
        // that needs more makes a larger one.
        let slot = slot_buffer(gpu, SLOT_TILES + 33 * 64);
        let slot_group = slot_binding(gpu, &compiled.pipeline, &slot);
        let header = gpu.buffer(
            "cobalt scanout header",
            16,
            wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        );
        Ok(Kernel {
            compiled,
            group,
            header,
            slot,
            slot_group,
            frame: None,
            noted: false,
        })
    }

    /// Submit the pass that draws `rows` lines of `width` pixels, `stride` words apart, into `dst`
    /// from byte `at`, as the words of `slot` say.
    fn draw(
        &mut self,
        gpu: &Gpu,
        slot: &[u32],
        dst: &wgpu::Buffer,
        at: u64,
        (width, rows, stride): (u32, u32, u32),
    ) {
        if self.slot.size() < slot.len() as u64 * 4 {
            self.slot = slot_buffer(gpu, slot.len() * 2);
            self.slot_group = slot_binding(gpu, &self.compiled.pipeline, &self.slot);
        }
        // The binding stops at the strip's last pixel: what follows is another strip's.
        let size = ((u64::from(rows) - 1) * u64::from(stride) + u64::from(width)) * 4;
        if self
            .frame
            .as_ref()
            .is_none_or(|(b, o, s, _)| b != dst || *o != at || *s != size)
        {
            let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("cobalt scanout frame"),
                layout: &self.compiled.pipeline.frame_layout,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 0,
                        resource: self.header.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 1,
                        resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding {
                            buffer: dst,
                            offset: at,
                            size: wgpu::BufferSize::new(size),
                        }),
                    },
                ],
            });
            self.frame = Some((dst.clone(), at, size, group));
        }
        // The driver's header: width, rows, stride, and 1 for the board's own 0x00RRGGBB.
        let header: Vec<u8> = [width, rows, stride, 1]
            .iter()
            .flat_map(|v| v.to_le_bytes())
            .collect();
        gpu.write(&self.header, 0, &header);
        let words: Vec<u8> = slot.iter().flat_map(|v| v.to_le_bytes()).collect();
        gpu.write(&self.slot, 0, &words);
        let mut enc = gpu.encoder("cobalt scanout");
        {
            let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("cobalt scanout"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.compiled.pipeline.pipeline);
            set_bind_group(&mut pass, 0, &self.frame.as_ref().expect("set above").3);
            set_bind_group(&mut pass, 1, &self.slot_group);
            set_bind_group(&mut pass, 2, &self.group);
            pass.dispatch_workgroups(width.div_ceil(8), rows.div_ceil(8), 1);
        }
        gpu.submit(enc);
    }
}

/// The overlay's tile for a tile row whose list is not RAM, which the kernel reads as clear.
const NO_TILE: u32 = u32::MAX;

/// What a strip of a plane reads: the page frames, and the tile list of the tile rows it is in.
struct Strip {
    y0: u64,
    rows: u64,
    pages: BTreeSet<u64>,
    tiles: Vec<u32>,
    /// The overlay's tile lists of the same tile rows, `NO_TILE` where a list is not RAM.
    overlay_tiles: Vec<u32>,
    /// For each tile row from the strip's first, the address of its list if that is not RAM.
    list_gone: Vec<Option<u64>>,
    /// The first address, in the CPU's reading order, the strip reads that is not RAM.
    gone: Option<u64>,
}

/// Read tile row `ty`'s list at `base` into `tiles`, adding the pages the first `used` columns read
/// for lines `first..last` to `pages`. Err with the list's address if it is not RAM.
fn tile_row<M: Memory>(
    mem: &mut M,
    (base, columns, used): (u64, u64, u64),
    ty: u64,
    (first, last): (u64, u64),
    (tiles, pages): (&mut Vec<u32>, &mut BTreeSet<u64>),
) -> Result<(), u64> {
    let mut list = vec![0u8; columns as usize * 2];
    let at = base + ty * columns * 2;
    if !mem.read(at, &mut list) {
        return Err(at);
    }
    // The strip's lines in this tile row are 512 bytes each in the tile: eight to a page.
    let from = (first - ty * TILE_LINES) * TILE_ROW_BYTES / PAGE;
    let to = ((last - ty * TILE_LINES) * TILE_ROW_BYTES).div_ceil(PAGE);
    for (c, e) in list.chunks_exact(2).enumerate() {
        // A tile is 16 pages from `tile << 4`; the whole line gives a tile row's columns.
        let pfn = u64::from(u16::from_le_bytes([e[0], e[1]])) << 4;
        tiles.push(pfn as u32);
        if (c as u64) < used {
            pages.extend(pfn + from..pfn + to);
        }
    }
    Ok(())
}

/// The pages lines `y0..y1` of the plane read, and the tile list that names them. Lines whose tile
/// list is not RAM read none.
fn strip<M: Memory>(mem: &mut M, plane: &[u32], y0: u64, y1: u64) -> Strip {
    let row = u64::from(plane[WORD_WIDTH]) * u64::from(plane[WORD_BYTES]);
    let mut out = Strip {
        y0,
        rows: y1 - y0,
        pages: BTreeSet::new(),
        tiles: Vec::new(),
        overlay_tiles: Vec::new(),
        list_gone: Vec::new(),
        gone: None,
    };
    let tile_rows = y0 / TILE_LINES..=(y1 - 1) / TILE_LINES;
    let lines = |ty: u64| (y0.max(ty * TILE_LINES), y1.min((ty + 1) * TILE_LINES));
    if plane[WORD_OVERLAY_SHOW] != 0 {
        // One byte a pixel, and no wider than the overlay's own columns.
        let columns = u64::from(plane[WORD_OVERLAY_COLUMNS]);
        let used = u64::from(plane[WORD_WIDTH]).min(columns * TILE_ROW_BYTES);
        let list = (u64::from(plane[WORD_OVERLAY_BASE]), columns, used.div_ceil(TILE_ROW_BYTES));
        for ty in tile_rows.clone() {
            let got = tile_row(mem, list, ty, lines(ty), (&mut out.overlay_tiles, &mut out.pages));
            if got.is_err() {
                out.overlay_tiles.extend((0..columns).map(|_| NO_TILE));
            }
        }
    }
    if plane[WORD_LINEAR] != 0 {
        let (base, pitch) = (u64::from(plane[WORD_BASE]), u64::from(plane[WORD_PITCH]));
        for y in y0..y1 {
            let first = base + y * pitch;
            out.pages.extend(first / PAGE..=(first + row - 1) / PAGE);
        }
        return out;
    }
    let columns = u64::from(plane[WORD_COLUMNS]);
    let list = (u64::from(plane[WORD_BASE]), columns, row.div_ceil(TILE_ROW_BYTES));
    for ty in tile_rows {
        match tile_row(mem, list, ty, lines(ty), (&mut out.tiles, &mut out.pages)) {
            Ok(()) => out.list_gone.push(None),
            Err(at) => {
                out.list_gone.push(Some(at));
                out.tiles.extend((0..columns).map(|_| 0));
            }
        }
    }
    out
}

/// The lines of the strip the CPU shows as zeros: a linear line with a page that is not RAM, a
/// tiled line whose tile list is not. The kernel zeroes a missing tile of a drawn line itself.
/// `s.gone` gets the address the CPU's first failed read has; tiles are looked for only if `scan`.
fn lines_gone(pool: &super::pool::Pool, plane: &[u32], s: &mut Strip, scan: bool) -> Vec<u64> {
    let row = u64::from(plane[WORD_WIDTH]) * u64::from(plane[WORD_BYTES]);
    let used = row.div_ceil(TILE_ROW_BYTES);
    let columns = u64::from(plane[WORD_COLUMNS]);
    let absent = |p: u64| p >= PFN_LIMIT || !pool.resident(p);
    let mut gone = Vec::new();
    for i in 0..s.rows {
        let y = s.y0 + i;
        // Whether the whole line reads as zeros, and the address of the read that failed.
        let (bad, at) = if plane[WORD_LINEAR] != 0 {
            let first = u64::from(plane[WORD_BASE]) + y * u64::from(plane[WORD_PITCH]);
            let missing = (first / PAGE..=(first + row - 1) / PAGE).any(absent);
            (missing, missing.then_some(first))
        } else {
            let tile_row = (y / TILE_LINES - s.y0 / TILE_LINES) as usize;
            let list = s.list_gone[tile_row];
            let tile = |c: u64| {
                let pfn = u64::from(s.tiles[tile_row * columns as usize + c as usize]);
                let chunk = pfn * PAGE + (y % TILE_LINES) * TILE_ROW_BYTES;
                absent(chunk / PAGE).then_some(chunk)
            };
            let first = (list.is_none() && scan && s.gone.is_none())
                .then(|| (0..used).find_map(tile))
                .flatten();
            (list.is_some(), list.or(first))
        };
        if let Some(at) = at {
            s.gone.get_or_insert(at);
        }
        if bad {
            gone.push(i);
        }
    }
    gone
}

/// What bounds a strip besides the 4096 lines of the row mask.
struct Limits {
    /// Pages the pool holds.
    pages: usize,
    /// Lines a strip that is not the last is a multiple of, so the next starts at an offset of the
    /// destination the adapter binds.
    unit: u64,
    /// Lines of the destination one binding holds.
    binding_rows: u64,
}

impl Gpu3d {
    /// Compose the plane into `dst` as 0x00RRGGBB in strips of lines, each loaded from the pool:
    /// its size, or `None` where none is drawn. A failure or a strip the pool cannot hold faults.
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
        if w == 0 || h == 0 || !matches!(plane[WORD_BYTES], 1 | 2 | 4) {
            return Ok(None);
        }
        Scanout::check_into(w, h, dst, stride)?;
        self.flush(mem);
        if self.faulted() {
            return Ok(None);
        }
        self.injected()
            .inspect_err(|e| self.lose("in a scan-out compose", e))?;
        let gpu = self.pool.gpu().clone();
        let device = gpu.device.limits();
        if w.div_ceil(8) > device.max_compute_workgroups_per_dimension {
            self.unsupported(&format!(
                "a scan-out plane {w} pixels wide, past what one pass draws"
            ));
            return Ok(None);
        }
        let align = u64::from(device.min_storage_buffer_offset_alignment);
        let line_bytes = u64::from(stride) * 4;
        let unit = align / gcd(align, line_bytes);
        let limit = Limits {
            pages: self.pool.capacity(),
            unit,
            binding_rows: u64::from(device.max_storage_buffer_binding_size) / line_bytes / unit
                * unit,
        };
        if self.scanout.is_none() {
            let k = Kernel::new(self);
            self.scanout = Some(k.inspect_err(|e| self.lose("in a scan-out compose", e))?);
        }
        let mut y0 = 0;
        while y0 < u64::from(h) {
            let Some((s, gone)) = self.strip_to_draw(mem, plane, y0, &limit) else {
                return Ok(None);
            };
            if let Err(e) = self.draw_strip(mem, plane, &s, &gone, (dst, stride)) {
                if let Err(device) = gpu.check() {
                    self.lose("in a scan-out compose", &device);
                }
                return Err(e);
            }
            self.stats.strips += 1;
            y0 += s.rows;
        }
        self.stats.composed += 1;
        Ok(Some((w, h)))
    }

    /// The longest strip from line `y0` that the pool and destination take, loaded, and its lines
    /// that read as zeros. `None` where not even the least strip fits, which faults the device.
    fn strip_to_draw<M: Memory>(
        &mut self,
        mem: &mut M,
        plane: &[u32],
        y0: u64,
        limit: &Limits,
    ) -> Option<(Strip, Vec<u64>)> {
        let left = u64::from(plane[WORD_HEIGHT]) - y0;
        let mut rows = left;
        if rows > STRIP_LINES.min(limit.binding_rows) {
            rows = STRIP_LINES.min(limit.binding_rows) / limit.unit * limit.unit;
        }
        let mut s;
        loop {
            if rows == 0 {
                let least = strip(mem, plane, y0, y0 + limit.unit.min(left));
                self.unsupported(&format!(
                    "a scan-out strip of {} lines that reads {} pages, more than the pool's {}",
                    least.rows,
                    least.pages.len(),
                    limit.pages
                ));
                return None;
            }
            s = strip(mem, plane, y0, y0 + rows);
            let pages = s.pages.iter().filter(|&&p| p < PFN_LIMIT).count();
            if pages <= limit.pages {
                break;
            }
            // Proportionally fewer lines, and a multiple of the unit: this is not the last strip.
            rows = rows * limit.pages as u64 / pages as u64 / limit.unit * limit.unit;
        }
        let needed: Vec<u64> = s.pages.iter().copied().collect();
        let (loaded, reused) = self
            .pool
            .load(mem, &needed, None)
            .inspect_err(|e| self.lose("in a scan-out compose", e))
            .ok()?;
        self.stats.loaded += loaded as u64;
        self.stats.reused += reused as u64;
        let scan = !self.scanout.as_ref().is_some_and(|k| k.noted);
        let gone = lines_gone(&self.pool, plane, &mut s, scan);
        Some((s, gone))
    }

    /// Draw a strip into `dst`, and say once if the plane reads what is not RAM.
    fn draw_strip<M: Memory>(
        &mut self,
        mem: &mut M,
        plane: &[u32],
        s: &Strip,
        gone: &[u64],
        (dst, stride): (&wgpu::Buffer, u32),
    ) -> Result<(), String> {
        let mut slot = plane.to_vec();
        slot.resize(SLOT_TILES, 0);
        slot[SLOT_Y0] = s.y0 as u32;
        slot[SLOT_TILE_ROW] = (s.y0 / TILE_LINES) as u32;
        for &i in gone {
            slot[SLOT_GONE + i as usize / 32] |= 1 << (i % 32);
        }
        slot.extend_from_slice(&s.tiles);
        slot[SLOT_OVERLAY_AT] = slot.len() as u32;
        slot.extend_from_slice(&s.overlay_tiles);
        let k = self.scanout.as_mut().expect("made by compose");
        if let (Some(at), false) = (s.gone, k.noted) {
            k.noted = true;
            mem.log(
                LogKind::GuestError,
                &format!("sgi-arsenic: scan-out of {at:#x} is not RAM"),
            );
        }
        k.draw(
            self.pool.gpu(),
            &slot,
            dst,
            s.y0 * u64::from(stride) * 4,
            (plane[WORD_WIDTH], s.rows as u32, stride),
        );
        self.pool.gpu().check()
    }
}

fn gcd(a: u64, b: u64) -> u64 {
    if b == 0 {
        a
    } else {
        gcd(b, a % b)
    }
}
