// SPDX-License-Identifier: BSD-3-Clause
//! Video overlay windows over a lent frame, after a board's compose: what the CPU resolve draws.
//! The main loop copies the frames' data; a worker uploads it and draws.

use std::ffi::c_void;
use std::sync::Arc;

use parking_lot::Mutex;
use sgi_gpu_core::Gpu;

use crate::device::{from_c, SgiGpu};
use crate::frame::SgiGpuFrame;
use crate::scanout_common::{compose_job, DoneFn, Kernel, Raw, Worker};

pub const WINDOWS: usize = 3;
const MAX_DIM: u32 = 4096;
const HEAD_WORDS: usize = 8;
const DESC_WORDS: usize = 12;
const SHADER: &str = include_str!("shaders/overlay.wgsl");

/// One window as the C side hands it over (`SgiGpuOverlayWindow` in include/hw/display/sgi-gpu-overlay.h).
#[repr(C)]
pub struct SgiGpuOverlayWindow {
    pub generation: u64,
    pub data: *const u8,
    pub cb: *const u8,
    pub cr: *const u8,
    /// The frame pixel shown at each display column and line, or -1.
    pub xmap: *const i32,
    pub ymap: *const i32,
    pub format: u32,
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub depth: u32,
    pub left: u32,
    pub right: u32,
    pub top: u32,
    pub bottom: u32,
}

// Matches the C struct's size on any pointer width (the header asserts the same).
const _: () = assert!(
    std::mem::size_of::<SgiGpuOverlayWindow>() == (8 + 5 * std::mem::size_of::<usize>() + 9 * 4 + 7) / 8 * 8
);

const X8R8G8B8: u32 = 0;
const B8G8R8: u32 = 1;
const CBYCRY8: u32 = 2;
const YUV422P: u32 = 3;

/// What makes two uploads of a window the same pixels.
#[derive(Clone, PartialEq)]
struct Key {
    format: u32,
    width: u32,
    height: u32,
    stride: u32,
    depth: u32,
    generation: u64,
    data: usize,
}

/// A window's frame as copied from the caller: the pixels or Y plane, then Cb and Cr.
struct Staged {
    key: Key,
    bytes: Vec<u8>,
    cb: u32,
    cr: u32,
}

/// Bytes `len` at `ptr`, then zeros up to a multiple of four.
unsafe fn copy_into(out: &mut Vec<u8>, ptr: *const u8, len: usize) {
    out.extend_from_slice(std::slice::from_raw_parts(ptr, len));
    out.resize(out.len().next_multiple_of(4), 0);
}

/// # Safety
/// The window's pointers cover its frame, as the C side checked.
unsafe fn stage(w: &SgiGpuOverlayWindow) -> Option<Staged> {
    let (width, height, stride) = (w.width as usize, w.height as usize, w.stride as usize);
    let row = match w.format {
        X8R8G8B8 => width * 4,
        B8G8R8 => width * 3,
        CBYCRY8 | YUV422P => width * 2,
        _ => return None,
    };
    if w.width == 0 || w.height == 0 || w.width > MAX_DIM || w.height > MAX_DIM || w.data.is_null() || stride < row {
        return None;
    }
    let key = Key { format: w.format, width: w.width, height: w.height, stride: w.stride, depth: w.depth, generation: w.generation, data: w.data as usize };
    let mut bytes = Vec::new();
    copy_into(&mut bytes, w.data, stride * (height - 1) + row);
    let (mut cb, mut cr) = (0, 0);
    if w.format == YUV422P {
        if w.cb.is_null() || w.cr.is_null() || (w.depth != 8 && w.depth != 10) {
            return None;
        }
        let len = stride / 2 * (height - 1) + width;
        cb = bytes.len() as u32;
        copy_into(&mut bytes, w.cb, len);
        cr = bytes.len() as u32;
        copy_into(&mut bytes, w.cr, len);
    }
    Some(Staged { key, bytes, cb, cr })
}

/// A window's buffer on the GPU, from the upload that made it.
struct Uploaded {
    key: Key,
    buffer: wgpu::Buffer,
}

/// Everything one pass needs, copied on the main loop.
struct Job {
    width: u32,
    height: u32,
    params: Vec<u32>,
    staged: Vec<Arc<Staged>>,
}

/// The windows' frames as of the last pass, as the main loop copied them.
type Last = [Option<Arc<Staged>>; WINDOWS];

/// Copy what the pass reads of `wins` (in drawing order) now; the caller's data is good for no longer.
///
/// # Safety
/// The windows' pointers are valid, the maps for `width` columns and `height` lines.
unsafe fn prepare(last: &mut Last, width: u32, height: u32, wins: &[SgiGpuOverlayWindow]) -> Option<Job> {
    if wins.is_empty() || wins.len() > WINDOWS || width == 0 || height == 0 {
        return None;
    }
    let (mut x0, mut y0, mut x1, mut y1) = (width, height, 0, 0);
    let mut params = vec![0u32; HEAD_WORDS + WINDOWS * DESC_WORDS];
    let mut staged = Vec::new();
    for (i, w) in wins.iter().enumerate() {
        let s = match last[i].take() {
            Some(s) if s.key == (Key { format: w.format, width: w.width, height: w.height, stride: w.stride, depth: w.depth, generation: w.generation, data: w.data as usize }) => s,
            _ => Arc::new(stage(w)?),
        };
        last[i] = Some(Arc::clone(&s));
        x0 = x0.min(w.left);
        x1 = x1.max(w.right.min(width));
        y0 = y0.min(w.top);
        y1 = y1.max(w.bottom.min(height));
        let d = HEAD_WORDS + i * DESC_WORDS;
        let maps = params.len() as u32;
        params[d..d + 10].copy_from_slice(&[w.format, w.width, w.height, w.stride, w.depth, (w.width > 720) as u32, s.cb, s.cr, maps, maps + width]);
        params.extend(std::slice::from_raw_parts(w.xmap as *const u32, width as usize));
        params.extend(std::slice::from_raw_parts(w.ymap as *const u32, height as usize));
        staged.push(s);
    }
    for slot in &mut last[wins.len()..] {
        *slot = None;
    }
    params[3..8].copy_from_slice(&[x0, y0, x1, y1, wins.len() as u32]);
    Some(Job { width, height, params, staged })
}

pub struct Overlay {
    gpu: Arc<Gpu>,
    kernel: Kernel,
    /// The GPU's uploads of those frames.
    uploaded: Mutex<[Option<Uploaded>; WINDOWS]>,
    idle: wgpu::Buffer,
}

impl Overlay {
    pub fn new(gpu: &Arc<Gpu>) -> Overlay {
        let kernel = Kernel::new(gpu, "overlay", SHADER, &["main"], 2 + WINDOWS as u32, &[1]);
        Overlay { gpu: Arc::clone(gpu), kernel, uploaded: Mutex::new(Default::default()), idle: gpu.buffer("overlay idle", 4, wgpu::BufferUsages::STORAGE) }
    }

    /// Upload what changed, then draw the windows into `frame` and submit.
    fn run(&self, job: &Job, frame: &SgiGpuFrame) -> Result<wgpu::SubmissionIndex, String> {
        let (w, h) = (job.width.min(frame.width()), job.height.min(frame.height()));
        let mut params = job.params.clone();
        params[..3].copy_from_slice(&[w, h, frame.stride_words()]);
        params[5] = params[5].min(w);
        params[6] = params[6].min(h);
        let (bw, bh) = (params[5].saturating_sub(params[3]), params[6].saturating_sub(params[4]));
        let mut uploaded = self.uploaded.lock();
        for (i, s) in job.staged.iter().enumerate() {
            if uploaded[i].as_ref().is_none_or(|u| u.key != s.key) {
                let buffer = self.gpu.buffer("overlay window", s.bytes.len() as u64, wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST);
                self.gpu.write(&buffer, 0, &s.bytes);
                uploaded[i] = Some(Uploaded { key: s.key.clone(), buffer });
            }
        }
        for slot in &mut uploaded[job.staged.len()..] {
            *slot = None;
        }
        let table = self.gpu.buffer("overlay params", params.len() as u64 * 4, wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST);
        self.gpu.write(&table, 0, bytemuck::cast_slice(&params));
        let win = |i: usize| uploaded[i].as_ref().map_or(&self.idle, |u| &u.buffer);
        self.kernel.run(&self.gpu, &[&table, frame.buffer(), win(0), win(1), win(2)], &[(0, bw.div_ceil(8), bh.div_ceil(8))])
    }

    fn run_wait(&self, job: &Job, frame: &SgiGpuFrame) -> Result<(), String> {
        let index = self.run(job, frame)?;
        self.gpu.wait(Some(index))
    }
}

// ---- the C interface (include/hw/display/sgi-gpu-overlay.h) ----

pub struct SgiGpuOverlay {
    overlay: Arc<Overlay>,
    last: Mutex<Last>,
    worker: Worker,
}

/// One pass's copied data, from `sgi_gpu_overlay_prepare` until `sgi_gpu_overlay_run`.
pub struct SgiGpuOverlayJob(Job);

/// # Safety
/// `gpu` is a live `SgiGpu`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_new(gpu: *mut SgiGpu) -> *mut SgiGpuOverlay {
    let Some(gpu) = from_c(gpu).and_then(|g| g.gpu()) else { return std::ptr::null_mut() };
    match Worker::new("sgi-gpu overlay") {
        Ok(worker) => Box::into_raw(Box::new(SgiGpuOverlay { overlay: Arc::new(Overlay::new(&gpu)), last: Default::default(), worker })),
        Err(e) => {
            eprintln!("sgi-gpu: {e}");
            std::ptr::null_mut()
        }
    }
}

/// Waits for every queued pass.
///
/// # Safety
/// `ov` is from `sgi_gpu_overlay_new`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_free(ov: *mut SgiGpuOverlay) {
    if !ov.is_null() {
        drop(Box::from_raw(ov));
    }
}

/// Returns when every pass queued so far has called its `done`.
///
/// # Safety
/// `ov` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_quiesce(ov: *mut SgiGpuOverlay) {
    if let Some(ov) = ov.as_ref() {
        ov.worker.quiesce();
    }
}

/// Copy what a pass over `count` windows (in drawing order) reads, now: the caller's data is good
/// for no longer. NULL if the windows cannot be drawn.
///
/// # Safety
/// `wins` has `count` windows whose pointers are valid, the maps for `width` columns and `height` lines.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_prepare(ov: *mut SgiGpuOverlay, width: u32, height: u32, wins: *const SgiGpuOverlayWindow, count: u32) -> *mut SgiGpuOverlayJob {
    let Some(ov) = ov.as_ref() else { return std::ptr::null_mut() };
    if wins.is_null() {
        return std::ptr::null_mut();
    }
    match prepare(&mut ov.last.lock(), width, height, std::slice::from_raw_parts(wins, count as usize)) {
        Some(job) => Box::into_raw(Box::new(SgiGpuOverlayJob(job))),
        None => std::ptr::null_mut(),
    }
}

/// # Safety
/// `job` is from `sgi_gpu_overlay_prepare` and not run.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_job_free(job: *mut SgiGpuOverlayJob) {
    if !job.is_null() {
        drop(Box::from_raw(job));
    }
}

/// Queue `job` over `frame` from any thread, spending it; false: nothing queued, `done` will not
/// run. `done` runs on the worker thread.
///
/// # Safety
/// All pointers are live; the frame stays until `done` ran.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_overlay_run(ov: *mut SgiGpuOverlay, job: *mut SgiGpuOverlayJob, frame: *mut SgiGpuFrame, done: DoneFn, opaque: *mut c_void) -> bool {
    if job.is_null() {
        return false;
    }
    let job = Box::from_raw(job).0;
    let Some(ov) = ov.as_ref() else { return false };
    if frame.is_null() {
        return false;
    }
    let (overlay, frame) = (Arc::clone(&ov.overlay), Raw(frame));
    ov.worker.run(compose_job("overlay", done, Raw(opaque), move || {
        // SAFETY: the frame stays until `done` ran.
        overlay.run_wait(&job, unsafe { &*frame.get() })
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_util::{open_gpu, Rng};

    const W: u32 = 128;
    const H: u32 = 32;

    struct Video {
        format: u32,
        width: u32,
        height: u32,
        stride: u32,
        depth: u32,
        y: Vec<u8>,
        cb: Vec<u8>,
        cr: Vec<u8>,
        xmap: Vec<i32>,
        ymap: Vec<i32>,
    }

    /// sgi_video_yuv_rgb() in hw/display/sgi/video-port.c.
    fn yuv_rgb(y: i32, cb: i32, cr: i32, hd: bool) -> u32 {
        let (rv, gu, gv, bu) = if hd { (459, 55, 136, 541) } else { (409, 100, 208, 516) };
        let (l, u, v) = (298 * (y - 16), cb - 128, cr - 128);
        let c = |v: i32| (v >> 8).clamp(0, 255) as u32;
        c(l + rv * v + 128) << 16 | c(l - gu * u - gv * v + 128) << 8 | c(l + bu * u + 128)
    }

    /// sgi_overlay_frame_row() in hw/display/sgi/scanout.c for one pixel.
    fn reference_pixel(v: &Video, x: usize, y: usize, flip_hd: bool) -> u32 {
        let row = &v.y[y * v.stride as usize..];
        let hd = (v.width > 720) != flip_hd;
        let half = |p: &[u8], i: usize| u16::from_le_bytes([p[i], p[i + 1]]) as i32;
        match v.format {
            X8R8G8B8 => u32::from_le_bytes([row[x * 4], row[x * 4 + 1], row[x * 4 + 2], 0]),
            B8G8R8 => (row[x * 3 + 2] as u32) << 16 | (row[x * 3 + 1] as u32) << 8 | row[x * 3] as u32,
            CBYCRY8 => {
                let p = &row[(x & !1) * 2..];
                yuv_rgb(p[1 + (x & 1) * 2] as i32, p[0] as i32, p[2] as i32, hd)
            }
            _ => {
                let shift = v.depth - 8;
                let (cs, c) = (v.stride as usize / 2, (x >> 1) * 2);
                yuv_rgb(half(row, x * 2) >> shift, half(&v.cb[y * cs..], c) >> shift, half(&v.cr[y * cs..], c) >> shift, hd)
            }
        }
    }

    fn random_video(r: &mut Rng, format: u32, width: u32, depth: u32) -> Video {
        let height = 5;
        let row = width * [4, 3, 2, 2][format as usize];
        let stride = row + r.below(4);
        let mut bytes = |n: u32| (0..n).map(|_| r.next() as u8).collect::<Vec<u8>>();
        let (y, cb, cr) = (bytes(stride * height), bytes(stride / 2 * height + 2), bytes(stride / 2 * height + 2));
        let mut maps = |n: u32, lim: u32| (0..n).map(|_| if r.below(5) == 0 { -1 } else { r.below(lim) as i32 }).collect::<Vec<i32>>();
        let (xmap, ymap) = (maps(W, width), maps(H, height));
        Video { format, width, height, stride, depth, y, cb, cr, xmap, ymap }
    }

    /// Rounds of three random windows drawn over a random picture, compared with the CPU
    /// resolve written out again. Returns (differing, total).
    fn compare(gpu: &Arc<Gpu>, spoil: bool) -> (usize, usize) {
        let ov = Overlay::new(gpu);
        let frame = SgiGpuFrame::new(gpu, W, H).unwrap();
        let mut last = Last::default();
        let mut r = Rng(0x2545_f491_4f6c_dd1d);
        let formats = [(X8R8G8B8, 37, 0), (B8G8R8, 37, 0), (CBYCRY8, 36, 0), (YUV422P, 36, 8), (YUV422P, 36, 10), (YUV422P, 730, 10), (CBYCRY8, 726, 0)];
        let (mut differing, mut total) = (0, 0);
        for round in 0..8usize {
            let vids: Vec<Video> = (0..3).map(|i| {
                let (f, w, d) = formats[(round * 3 + i) % formats.len()];
                random_video(&mut r, f, w, d)
            }).collect();
            let wins: Vec<SgiGpuOverlayWindow> = vids.iter().map(|v| SgiGpuOverlayWindow {
                generation: round as u64, data: v.y.as_ptr(), cb: v.cb.as_ptr(), cr: v.cr.as_ptr(), xmap: v.xmap.as_ptr(), ymap: v.ymap.as_ptr(),
                format: v.format, width: v.width, height: v.height, stride: v.stride, depth: v.depth, left: 0, right: W, top: 0, bottom: H,
            }).collect();
            let words: Vec<u32> = (0..frame.stride_words() * H).map(|_| r.next() & 0xff_ffff).collect();
            gpu.write(frame.buffer(), 0, bytemuck::cast_slice(&words));
            // SAFETY: the Vecs outlive the call; the maps cover W columns and H lines.
            let job = unsafe { prepare(&mut last, W, H, &wins) }.unwrap();
            ov.run_wait(&job, &frame).unwrap();
            let mut got = vec![0u32; (W * H) as usize];
            frame.read(&mut got, W as usize).unwrap();
            for y in 0..H as usize {
                for x in 0..W as usize {
                    let mut want = words[y * frame.stride_words() as usize + x];
                    for v in vids.iter().rev() {
                        let (sx, sy) = (v.xmap[x], v.ymap[y]);
                        if sx >= 0 && sy >= 0 {
                            want = reference_pixel(v, sx as usize, sy as usize, spoil);
                            break;
                        }
                    }
                    total += 1;
                    if got[y * W as usize + x] != want {
                        if differing < 3 {
                            eprintln!("round {round} ({x}, {y}): gpu {:#08x} cpu {want:#08x}", got[y * W as usize + x]);
                        }
                        differing += 1;
                    }
                }
            }
        }
        (differing, total)
    }

    #[test]
    fn matches_the_cpu_resolve_in_every_format() {
        let Some(gpu) = open_gpu("overlay") else { return };
        let (differing, total) = compare(&gpu, false);
        assert_eq!(differing, 0, "{differing} of {total} words differ");
        let (spoiled, _) = compare(&gpu, true);
        assert!(spoiled > 0, "the negative control found no difference: the comparison is not live");
    }
}
