// SPDX-License-Identifier: BSD-3-Clause
//! MGRAS scan-out on the GPU: `sgi_mgras_display_resolve_row()` for a whole
//! frame into a `SgiGpuFrame`. The colour banks are GPU planes (rows
//! bottom-up); the overlay plane and the VC3's display-ID tables stay in the
//! board model, so each compose carries a table snapshot (colour map, XMAP
//! modes, gamma, cursor, VC3 SRAM) and the overlay rows that changed. The
//! kernel walks the SRAM's run lists itself.

use std::ffi::c_void;
use std::sync::Arc;

use sgi_gpu_core::Gpu;

use crate::device::{from_c, SgiGpu};
use crate::frame::SgiGpuFrame;
use crate::plane::SgiGpuPlane;
use crate::scanout_common::{compose_job, DoneFn, Kernel, Raw, Worker};

const XMAP: usize = 32;
const CMAP: usize = 8192;
const SRAM: usize = 0x8000;
const CURSOR_ROWS: usize = 32;

// Word offsets into the table buffer; scanout_mgras.wgsl has the same.
const PARAMS: usize = 32;
const T_MODE: usize = PARAMS;
const T_OMODE: usize = T_MODE + XMAP;
const T_LUT: usize = T_OMODE + XMAP;
const T_CURMASK: usize = T_LUT + 3 * 256;
const T_CURSEL: usize = T_CURMASK + CURSOR_ROWS;
const T_CMAP: usize = T_CURSEL + CURSOR_ROWS;
const T_SRAM: usize = T_CMAP + CMAP;
const TABLE_WORDS: usize = T_SRAM + SRAM;

const SHADER: &str = include_str!("shaders/scanout_mgras.wgsl");

/// The board state one compose reads besides the planes
/// (`SgiGpuMgrasTables` in include/hw/display/sgi-gpu-scanout.h).
#[repr(C)]
#[derive(Clone)]
pub struct SgiGpuMgrasTables {
    pub width: u32,
    pub height: u32,
    pub enabled: u32,
    pub cursor_on: u32,
    /// The glyph's top-left pixel.
    pub cursor_x: i32,
    pub cursor_y: i32,
    /// The cursor's colour after the gamma table, 0x00RRGGBB.
    pub cursor_ink: u32,
    /// VC3 registers 4 and 5: the main and overlay frame tables.
    pub main_entry: u32,
    pub overlay_entry: u32,
    pub buf_select: u32,
    pub mode: [u32; XMAP],
    pub overlay_mode: [u32; XMAP],
    pub cmap: [u32; CMAP],
    pub cursor_mask: [u32; CURSOR_ROWS],
    pub cursor_select: [u32; CURSOR_ROWS],
    pub sram: [u16; SRAM],
    /// The gamma table with the DAC's pixel mask folded in, per component.
    pub lut: [[u8; 256]; 3],
}

/// Rows of the overlay plane the CPU changed since the last compose.
pub struct OverlayRows {
    pub y: u32,
    pub bytes: Vec<u8>,
}

/// The GPU side of the board's scan-out: pipelines, tables, overlay and ID words.
pub struct MgrasCompose {
    gpu: Arc<Gpu>,
    kernel: Kernel,
    tables: wgpu::Buffer,
    work: wgpu::Buffer,
    width: u32,
    height: u32,
}

impl MgrasCompose {
    /// For banks of `width` x `height` pixels; the width a multiple of four.
    pub fn new(gpu: &Arc<Gpu>, width: u32, height: u32) -> Result<MgrasCompose, String> {
        if width == 0 || height == 0 || width % 4 != 0 {
            return Err(format!("mgras scanout: bad size {width} x {height}"));
        }
        let pixels = width as u64 * height as u64;
        let usage = wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST;
        Ok(MgrasCompose {
            gpu: Arc::clone(gpu),
            kernel: Kernel::new(gpu, "mgras scanout", SHADER, &["did_lines", "compose"], 8, &[1, 7]),
            tables: gpu.buffer("mgras scanout tables", TABLE_WORDS as u64 * 4, usage),
            work: gpu.buffer("mgras scanout work", pixels / 4 * 4 + pixels * 4, usage),
            width,
            height,
        })
    }

    fn table_words(&self, t: &SgiGpuMgrasTables, frame: &SgiGpuFrame, plane_width: u32) -> Vec<u32> {
        let mut words = vec![0u32; TABLE_WORDS];
        let pixels = self.width * self.height;
        let params = [
            t.width.min(self.width).min(frame.width()),
            t.height.min(self.height).min(frame.height()),
            frame.stride_words(),
            plane_width,
            t.enabled,
            t.cursor_on,
            t.cursor_x as u32,
            t.cursor_y as u32,
            t.cursor_ink,
            t.main_entry,
            t.overlay_entry,
            t.buf_select,
            pixels / 4,
        ];
        words[..params.len()].copy_from_slice(&params);
        words[T_MODE..T_MODE + XMAP].copy_from_slice(&t.mode);
        words[T_OMODE..T_OMODE + XMAP].copy_from_slice(&t.overlay_mode);
        for (d, l) in words[T_LUT..T_LUT + 768].iter_mut().zip(t.lut.iter().flatten()) {
            *d = u32::from(*l);
        }
        words[T_CURMASK..T_CURMASK + CURSOR_ROWS].copy_from_slice(&t.cursor_mask);
        words[T_CURSEL..T_CURSEL + CURSOR_ROWS].copy_from_slice(&t.cursor_select);
        words[T_CMAP..T_CMAP + CMAP].copy_from_slice(&t.cmap);
        for (d, s) in words[T_SRAM..].iter_mut().zip(t.sram.iter()) {
            *d = u32::from(*s);
        }
        words
    }

    /// Upload the overlay rows and the tables, then compose into `frame` and
    /// submit. `planes` are the front colour, front format, back colour, back
    /// format and slot planes, `plane_width` words a row.
    pub fn compose(&self, t: &SgiGpuMgrasTables, rows: &[OverlayRows], planes: [&wgpu::Buffer; 5], plane_width: u32, frame: &SgiGpuFrame) -> Result<wgpu::SubmissionIndex, String> {
        for r in rows {
            let len = self.width as usize;
            if r.bytes.len() % len != 0 || r.y as usize + r.bytes.len() / len > self.height as usize {
                return Err("mgras scanout: overlay rows out of range".into());
            }
            self.gpu.write(&self.work, r.y as u64 * len as u64, &r.bytes);
        }
        let words = self.table_words(t, frame, plane_width);
        let (w, h) = (words[0], words[1]);
        self.gpu.write(&self.tables, 0, bytemuck::cast_slice(&words));
        let buffers = [&self.tables, frame.buffer(), planes[0], planes[1], planes[2], planes[3], planes[4], &self.work];
        self.kernel.run(&self.gpu, &buffers, &[(0, h.div_ceil(64), 1), (1, w.div_ceil(8), h.div_ceil(8))])
    }

    /// Compose and wait for the GPU: the host-fence mode.
    pub fn compose_wait(&self, t: &SgiGpuMgrasTables, rows: &[OverlayRows], planes: [&wgpu::Buffer; 5], plane_width: u32, frame: &SgiGpuFrame) -> Result<(), String> {
        let index = self.compose(t, rows, planes, plane_width, frame)?;
        self.gpu.wait(Some(index))
    }
}

// ---- the C interface (include/hw/display/sgi-gpu-scanout.h) ----

pub struct SgiGpuMgrasScanout {
    compose: Arc<MgrasCompose>,
    worker: Worker,
}

/// # Safety
/// `gpu` is a live `SgiGpu`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_mgras_scanout_new(gpu: *mut SgiGpu, width: u32, height: u32) -> *mut SgiGpuMgrasScanout {
    let Some(gpu) = from_c(gpu).and_then(|g| g.gpu()) else { return std::ptr::null_mut() };
    let made = MgrasCompose::new(&gpu, width, height).and_then(|c| Ok(SgiGpuMgrasScanout { compose: Arc::new(c), worker: Worker::new("sgi-gpu mgras scanout")? }));
    match made {
        Ok(sc) => Box::into_raw(Box::new(sc)),
        Err(e) => {
            eprintln!("sgi-gpu: {e}");
            std::ptr::null_mut()
        }
    }
}

/// Waits for every queued compose.
///
/// # Safety
/// `sc` is from `sgi_gpu_mgras_scanout_new`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_mgras_scanout_free(sc: *mut SgiGpuMgrasScanout) {
    if !sc.is_null() {
        drop(Box::from_raw(sc));
    }
}

/// Returns when every compose queued so far has called its `done`.
///
/// # Safety
/// `sc` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_mgras_scanout_quiesce(sc: *mut SgiGpuMgrasScanout) {
    if let Some(sc) = sc.as_ref() {
        sc.worker.quiesce();
    }
}

/// Queue a compose of the planes into `frame`, copying `tables` and the
/// overlay rows now (`row_count` rows of the width from `row_y`, `overlay`
/// pointing at the first); false if nothing was queued. `done` runs on the
/// worker thread.
///
/// # Safety
/// All pointers are live; the planes and the frame stay until `done` ran.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn sgi_gpu_mgras_scanout_compose(
    sc: *mut SgiGpuMgrasScanout,
    tables: *const SgiGpuMgrasTables,
    row_y: u32,
    row_count: u32,
    overlay: *const u8,
    planes: *const *mut SgiGpuPlane,
    frame: *mut SgiGpuFrame,
    done: DoneFn,
    opaque: *mut c_void,
) -> bool {
    let (Some(sc), Some(tables)) = (sc.as_ref(), tables.as_ref()) else { return false };
    if planes.is_null() || frame.is_null() {
        return false;
    }
    let planes = [0, 1, 2, 3, 4].map(|i| Raw(*planes.add(i)));
    if planes.iter().any(|p| p.get().is_null()) {
        return false;
    }
    let mut rows = Vec::new();
    if row_count > 0 {
        if overlay.is_null() {
            return false;
        }
        rows.push(OverlayRows { y: row_y, bytes: std::slice::from_raw_parts(overlay, row_count as usize * sc.compose.width as usize).to_vec() });
    }
    let (tables, frame, compose) = (Box::new(tables.clone()), Raw(frame), Arc::clone(&sc.compose));
    sc.worker.run(compose_job("mgras scanout compose", done, Raw(opaque), move || {
        // SAFETY: the planes and the frame stay until `done` ran.
        let (p, frame) = unsafe { (planes.each_ref().map(|p| &*p.get()), &*frame.get()) };
        compose.compose_wait(&tables, &rows, p.map(|p| p.buffer()), p[0].width(), frame)
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_util::{open_gpu, plane_buffer, Rng};

    const W: u32 = 160;
    const H: u32 = 96;

    /// The board's arrays as the CPU reads them, rows top-down.
    struct Scene {
        front: Vec<u32>,
        back: Vec<u32>,
        slot: Vec<u32>,
        format: Vec<u8>,
        back_format: Vec<u8>,
        overlay: Vec<u8>,
    }

    /// mgras_did_line() in hw/misc/sgi-mgras-display.c.
    fn did_line(t: &SgiGpuMgrasTables, entry: u32, y: u32, did: &mut [u8]) {
        let mask = SRAM as u16 - 1;
        let columns = W as usize;
        let mut ptr = t.sram[((entry as u16).wrapping_add(y as u16) & mask) as usize];
        let mut run = t.sram[(ptr & mask) as usize];
        let mut current = (run & 0x1f) as u8;
        let (mut steps, mut x) = (0u32, 0usize);
        ptr = ptr.wrapping_add(1);
        run = t.sram[(ptr & mask) as usize];
        while x < columns {
            while (run >> 5) as usize == x && {
                steps += 1;
                steps - 1 < W
            } {
                current = (run & 0x1f) as u8;
                ptr = ptr.wrapping_add(1);
                run = t.sram[(ptr & mask) as usize];
            }
            let mut next = (run >> 5) as usize;
            next = if next > x { next.min(columns) } else { columns };
            did[x..next].fill(current);
            x = next;
        }
    }

    fn cmap_bgr(e: u32) -> u32 {
        ((e & 0xff00) << 8) | ((e >> 8) & 0xff00) | (e >> 24)
    }

    /// mgras_resolve_pixels(), mgras_cursor_row() and the row around them.
    fn reference_row(t: &SgiGpuMgrasTables, s: &Scene, y: u32, out: &mut [u32]) {
        if t.enabled == 0 {
            out.fill(0);
            return;
        }
        let (mut main, mut ovl) = ([0u8; W as usize], [0u8; W as usize]);
        did_line(t, t.main_entry, y, &mut main);
        did_line(t, t.overlay_entry, y, &mut ovl);
        let lut = |c: usize, i: u32| u32::from(t.lut[c][(i & 0xff) as usize]);
        let gamma_rgb = |bgr: u32| lut(0, bgr) << 16 | lut(1, bgr >> 8) << 8 | lut(2, bgr >> 16);
        let gamma_word = |w: u32| lut(0, w >> 16) << 16 | lut(1, w >> 8) << 8 | lut(2, w);
        for x in 0..W as usize {
            let k = (y * W) as usize + x;
            let (mdid, odid) = (main[x] as usize, ovl[x] as usize);
            let (omode, mode) = (t.overlay_mode[odid], t.mode[mdid & 0x1f]);
            let bits = if mode & 0x1f == 3 { 0xfff } else { 0xff };
            let base = ((mode >> 5) & 0x1f) * 256;
            let (mut word, mut format) = (s.front[k], s.format[k]);
            out[x] = if omode & 1 != 0 && s.overlay[k] != 0 {
                gamma_rgb(cmap_bgr(t.cmap[(((omode >> 3) & 0x1f) * 256) as usize + s.overlay[k] as usize]))
            } else {
                if (t.buf_select >> (mdid & 0x1f)) & 1 != 0 {
                    if s.slot[k] & 0x8000_0000 != 0 {
                        (word, format) = (s.slot[k], 1);
                    } else {
                        (word, format) = (s.back[k], s.back_format[k]);
                    }
                }
                if format == 1 {
                    gamma_word(word)
                } else if format == 2 {
                    gamma_rgb((((word >> 8) & 0xf) * 0x11) << 16 | (((word >> 4) & 0xf) * 0x11) << 8 | ((word & 0xf) * 0x11))
                } else {
                    gamma_rgb(cmap_bgr(t.cmap[((base + (word & bits)) % CMAP as u32) as usize]))
                }
            };
        }
        if t.cursor_on != 0 {
            let row = y as i32 - t.cursor_y;
            if (0..32).contains(&row) {
                for col in 0..32 {
                    let x = t.cursor_x + col;
                    let (m, sel) = ((t.cursor_mask[row as usize] >> (31 - col)) & 1, (t.cursor_select[row as usize] >> (31 - col)) & 1);
                    if x >= 0 && x < W as i32 && (m != 0 || sel != 0) {
                        out[x as usize] = if m != 0 { t.cursor_ink } else { 0x00ff_ffff };
                    }
                }
            }
        }
    }

    /// A frame table at `entry` for every line, each pointing at a run list
    /// stored from `*at` on: mostly ordered runs, some noise, some that never advance.
    fn random_tables_sram(r: &mut Rng, sram: &mut [u16], entry: usize, at: &mut usize) {
        for y in 0..H as usize {
            sram[entry + y] = *at as u16;
            if r.below(12) == 0 {
                for _ in 0..4 + r.below(6) {
                    sram[*at] = r.next() as u16;
                    *at += 1;
                }
                continue;
            }
            if r.below(14) == 0 {
                // A column that repeats past the walk's step bound.
                for _ in 0..W + 10 {
                    sram[*at] = r.below(32) as u16;
                    *at += 1;
                }
                continue;
            }
            let mut col = 0u32;
            for i in 0..1 + r.below(6) {
                sram[*at] = ((if i == 0 { 0 } else { col }) << 5 | r.below(32)) as u16;
                *at += 1;
                col += 1 + r.below(70);
            }
            sram[*at] = 0xffe0 | r.below(32) as u16;
            *at += 1;
        }
    }

    fn random_tables(r: &mut Rng, round: u32) -> SgiGpuMgrasTables {
        let mut t = SgiGpuMgrasTables {
            width: W,
            height: H,
            enabled: u32::from(round % 7 != 6),
            cursor_on: u32::from(r.below(3) != 0),
            cursor_x: r.below(W + 40) as i32 - 20,
            cursor_y: r.below(H + 40) as i32 - 20,
            cursor_ink: r.next() & 0x00ff_ffff,
            main_entry: 0x40,
            overlay_entry: 0x40 + H,
            buf_select: r.next(),
            mode: [0; XMAP],
            overlay_mode: [0; XMAP],
            cmap: [0; CMAP],
            cursor_mask: [0; CURSOR_ROWS],
            cursor_select: [0; CURSOR_ROWS],
            sram: [0; SRAM],
            lut: [[0; 256]; 3],
        };
        t.mode.iter_mut().for_each(|m| *m = (r.next() & !0x1f) | [1, 3, 5, 3, 0x1f][r.below(5) as usize]);
        t.overlay_mode.iter_mut().for_each(|m| *m = r.next());
        t.cmap.iter_mut().for_each(|c| *c = r.next());
        t.cursor_mask.iter_mut().for_each(|c| *c = r.next());
        t.cursor_select.iter_mut().for_each(|c| *c = r.next());
        for c in 0..3 {
            let identity = round % 4 == 3;
            for i in 0..256 {
                t.lut[c][i] = if identity { i as u8 } else { r.next() as u8 };
            }
        }
        let mut at = 0x40 + 2 * H as usize;
        random_tables_sram(r, &mut t.sram, t.main_entry as usize, &mut at);
        random_tables_sram(r, &mut t.sram, t.overlay_entry as usize, &mut at);
        t
    }

    fn random_scene(r: &mut Rng) -> Scene {
        let n = (W * H) as usize;
        let word = |r: &mut Rng| match r.below(4) {
            0 => r.next() & 0xfff,
            1 => r.next() & 0xff,
            _ => r.next() ^ (r.next() << 16),
        };
        let fmt = |r: &mut Rng| [0, 0, 1, 1, 2, 3][r.below(6) as usize];
        Scene {
            front: (0..n).map(|_| word(r)).collect(),
            back: (0..n).map(|_| word(r)).collect(),
            slot: (0..n).map(|_| if r.below(3) == 0 { word(r) | 0x8000_0000 } else { word(r) & 0x7fff_ffff }).collect(),
            format: (0..n).map(|_| fmt(r)).collect(),
            back_format: (0..n).map(|_| fmt(r)).collect(),
            overlay: (0..n).map(|_| if r.below(3) == 0 { r.next() as u8 } else { 0 }).collect(),
        }
    }

    /// Random banks, overlay and tables composed on the GPU and compared with
    /// the C resolve word for word. Returns (differing, total).
    fn compare(gpu: &Arc<Gpu>, rounds: u32, spoil: bool) -> (usize, usize) {
        let compose = MgrasCompose::new(&gpu, W, H).unwrap();
        let frame = SgiGpuFrame::new(gpu, W, H).unwrap();
        let planes: Vec<wgpu::Buffer> = (0..5).map(|i| plane_buffer(gpu, &format!("plane {i}"), (W * H) as usize)).collect();
        let mut r = Rng(0x9e37_79b9_7f4a_7c15);
        let (mut differing, mut total) = (0, 0);
        for round in 0..rounds {
            let mut t = random_tables(&mut r, round);
            let s = random_scene(&mut r);
            // The board's arrays count rows from the top, the planes from the bottom.
            let flip = |words: Vec<u32>| -> Vec<u32> { (0..H as usize).rev().flat_map(|y| words[y * W as usize..][..W as usize].to_vec()).collect() };
            let widen = |b: &[u8]| -> Vec<u32> { b.iter().map(|&v| u32::from(v)).collect() };
            for (p, data) in planes.iter().zip([flip(s.front.clone()), flip(widen(&s.format)), flip(s.back.clone()), flip(widen(&s.back_format)), flip(s.slot.clone())]) {
                gpu.write(p, 0, bytemuck::cast_slice(&data));
            }
            // Half the rounds upload the overlay in two pieces, as a partial change would.
            let half = (H / 2 * W) as usize;
            let rows = if round % 2 == 0 { vec![OverlayRows { y: 0, bytes: s.overlay.clone() }] } else { vec![OverlayRows { y: 0, bytes: s.overlay[..half].to_vec() }, OverlayRows { y: H / 2, bytes: s.overlay[half..].to_vec() }] };
            compose.compose_wait(&t, &rows, [&planes[0], &planes[1], &planes[2], &planes[3], &planes[4]], W, &frame).unwrap();
            let mut got = vec![0u32; (W * H) as usize];
            frame.read(&mut got, W as usize).unwrap();
            if spoil {
                // Negative control: the reference sees a different colour map.
                t.cmap.iter_mut().for_each(|w| *w ^= 0x0001_0000);
            }
            let mut want = vec![0u32; W as usize];
            for y in 0..H {
                reference_row(&t, &s, y, &mut want);
                for x in 0..W as usize {
                    let g = got[y as usize * W as usize + x];
                    total += 1;
                    if g != want[x] {
                        if differing < 3 {
                            eprintln!("round {round} ({x}, {y}): gpu {g:#08x} cpu {:#08x}", want[x]);
                        }
                        differing += 1;
                    }
                }
            }
        }
        (differing, total)
    }

    /// The size include/hw/display/sgi-gpu-scanout.h asserts for the C copy.
    #[test]
    fn the_tables_have_the_c_layout() {
        assert_eq!(std::mem::size_of::<SgiGpuMgrasTables>(), 99624);
    }

    #[test]
    fn matches_the_cpu_resolve_on_random_planes() {
        let Some(gpu) = open_gpu("mgras scanout") else { return };
        let (differing, total) = compare(&gpu, 21, false);
        assert_eq!(differing, 0, "{differing} of {total} words differ");
        let (spoiled, _) = compare(&gpu, 4, true);
        assert!(spoiled > 0, "the negative control found no difference: the comparison is not live");
    }
}
