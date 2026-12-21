// SPDX-License-Identifier: BSD-3-Clause

//! GBE scan-out resolver: one row of pixels from the register state and RAM.

use std::{
    ffi::{c_char, c_int, c_uint, c_void, CStr},
    slice,
};

mod span;

pub use span::resolve_row_spans;

pub const CMAP_COUNT: usize = 4608;
pub const LIST_ENTRIES: usize = 4096;

/// Mirror of `GBEScan` in `include/hw/display/sgi/gbe-scan.h`.
#[repr(C)]
pub struct GbeScan {
    pub vt: [u32; 20],
    pub ovr: [u32; 3],
    pub frm: [u32; 4],
    pub did: [u32; 2],
    pub invalid_timing_reported: u32,
    pub wid: [u32; 32],
    pub cmap: [u32; CMAP_COUNT],
    pub gmap: [u32; 256],
    pub crs: [u32; 5],
    pub glyph: [u32; 64],
    pub wid_written: [u8; 32],
    pub cmap_written: [u8; CMAP_COUNT],
    pub gmap_written: [u8; 256],
    pub crs_written: [u8; 3],
    pub glyph_written: [u8; 64],
    pub lists: [[u16; LIST_ENTRIES]; 2],
    pub list_count: [u32; 2],
    /// C `bool`s, kept as bytes so a stray value is not undefined behaviour.
    pub plane_fault: [u8; 2],
    pub did_fault: u8,
    pub did_cache: [u8; 65536],
    pub did_valid: [u8; 65536],
    pub fetched_did: u32,
}

const _: () = assert!(std::mem::size_of::<GbeScan>() == 172416);
const _: () = assert!(std::mem::offset_of!(GbeScan, lists) == 24944);
const _: () = assert!(std::mem::offset_of!(GbeScan, did_valid) == 106875);

/// What the resolver needs besides the state: guest RAM and the log.
pub trait Env {
    /// Read `buf.len()` bytes of RAM at a bus address; false if out of range.
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool;
    /// Log an unsupported-feature line (`LOG_UNIMP` in the C shell).
    fn unsupported(&mut self, what: &'static CStr);
}

struct PlaneRow {
    address: u64,
    valid: bool,
    bytes: [u8; 512],
}

impl PlaneRow {
    const EMPTY: Self = Self {
        address: 0,
        valid: false,
        bytes: [0; 512],
    };
}

fn lo(value: u32) -> u32 {
    value & 4095
}

fn hi(value: u32) -> u32 {
    (value >> 12) & 4095
}

fn sext12(value: u32) -> i32 {
    ((value >> 12 & 0xfff) as i32 ^ 0x800) - 0x800
}

/// A 12-bit two's complement field in the low bits, as IRIX packs the cursor position.
fn low12(value: u32) -> i32 {
    ((value & 0xfff) as i32 ^ 0x800) - 0x800
}

// The C code divides by zero here; a zero period has no rows to resolve.
fn distance(point: u32, start: u32, period: u32) -> u32 {
    if period == 0 {
        return 0;
    }
    (point + period - start % period) % period
}

/// Endpoints equal to the period alias zero; larger comparators never match.
fn interval(
    scan: &mut GbeScan,
    env: &mut dyn Env,
    index: u32,
    start: u32,
    end: u32,
    period: u32,
) -> u32 {
    if period == 0 || start > period || end > period {
        if scan.invalid_timing_reported & (1 << index) == 0 {
            env.unsupported(c"timing interval");
            scan.invalid_timing_reported |= 1 << index;
        }
        return 0;
    }
    (end % period + period - start % period) % period
}

fn plane_held(scan: &GbeScan, plane: usize) -> bool {
    if plane != 0 {
        scan.ovr[0] & (1 << 13) != 0
    } else {
        scan.frm[0] & (1 << 15) != 0
    }
}

/// Bit zero records initialization; bit one suppresses repeated reports.
fn table_input(flags: &mut u8, env: &mut dyn Env, name: &'static CStr) {
    if *flags & 3 == 0 {
        env.unsupported(name);
        *flags |= 2;
    }
}

fn plane_pixel(
    scan: &mut GbeScan,
    env: &mut dyn Env,
    plane: usize,
    stream: u64,
    cache: &mut PlaneRow,
) -> u32 {
    let shape = if plane != 0 { scan.ovr[0] } else { scan.frm[0] };
    let ctl = if plane != 0 { scan.ovr[1] } else { scan.frm[2] };
    let depth = if plane != 0 { 0 } else { (shape >> 13) & 3 };
    let bpp = 1u32 << depth;
    let width = (((shape >> 5) & 255) * 512 + (shape & 31) * 32) / bpp;
    let tiles = u64::from(((shape >> 5) & 255) + u32::from(shape & 31 != 0));

    if plane_held(scan, plane) || ctl & 1 == 0 || scan.plane_fault[plane] != 0 {
        return 0;
    }
    if scan.list_count[plane] == 0 {
        return 0;
    }
    if width == 0 || depth == 3 {
        scan.plane_fault[plane] = 1;
        env.unsupported(c"plane depth or storage width");
        return 0;
    }
    let x = stream % u64::from(width);
    let y = stream / u64::from(width);
    let index = (y / 128) * tiles + x / u64::from(512 / bpp);
    if y >= u64::from(scan.frm[1] >> 16) || index >= u64::from(scan.list_count[plane]) {
        env.unsupported(c"pixel stream beyond storage height");
        scan.plane_fault[plane] = 1;
        return 0;
    }
    // list_count is at most LIST_ENTRIES: fetch and vmstate load enforce it.
    let Some(&entry) = scan.lists[plane].get(index as usize) else {
        return 0;
    };
    if entry == 0 {
        return 0;
    }
    let addr = (u64::from(entry) << 16) + (y % 128) * 512;
    if !cache.valid || cache.address != addr {
        if !env.read(addr, &mut cache.bytes) {
            scan.plane_fault[plane] = 1;
            return 0;
        }
        cache.address = addr;
        cache.valid = true;
    }
    let offset = ((x % u64::from(512 / bpp)) * u64::from(bpp)) as usize;
    let bytes = &cache.bytes[offset..];
    match bpp {
        1 => u32::from(bytes[0]),
        2 => u32::from(u16::from_be_bytes([bytes[0], bytes[1]])),
        _ => u32::from_be_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]),
    }
}

#[cfg(test)]
thread_local!(static DID_READS: std::cell::Cell<u32> = const { std::cell::Cell::new(0) });

fn did_read(scan: &mut GbeScan, env: &mut dyn Env, offset: u32, size: u32) -> Option<u32> {
    #[cfg(test)]
    DID_READS.with(|n| n.set(n.get() + 1));
    if offset > 65536 - size {
        scan.did_fault = 1;
        env.unsupported(c"DID table extent");
        return None;
    }
    let end = offset + size;
    let mut pos = offset;
    while pos < end {
        let first = pos;
        if scan.did_valid[pos as usize] != 0 {
            pos += 1;
            continue;
        }
        while pos < end && scan.did_valid[pos as usize] == 0 {
            pos += 1;
        }
        let addr = (u64::from(scan.fetched_did & 65535) << 16) + u64::from(first);
        let run = first as usize..pos as usize;
        if !env.read(addr, &mut scan.did_cache[run.clone()]) {
            scan.did_fault = 1;
            env.unsupported(c"DID table extent");
            return None;
        }
        scan.did_valid[run].fill(1);
    }
    let at = offset as usize;
    Some(if size == 4 {
        u32::from_be_bytes([
            scan.did_cache[at],
            scan.did_cache[at + 1],
            scan.did_cache[at + 2],
            scan.did_cache[at + 3],
        ])
    } else {
        u32::from(u16::from_be_bytes([
            scan.did_cache[at],
            scan.did_cache[at + 1],
        ]))
    })
}

/// What one display row has learned from the DID table: it is read-only for
/// the frame and the row's table `y` is fixed, so each lookup is done once.
#[derive(Default)]
struct DidRow {
    /// Offset of the run list for the row's `y`.
    runs: Option<u32>,
    /// The last run found: dots `lo..=hi` share an ID.
    run: Option<(i32, i32, usize)>,
}

fn display_id(
    scan: &mut GbeScan,
    env: &mut dyn Env,
    row: &mut DidRow,
    raster_x: u32,
    raster_y: u32,
) -> usize {
    let (xp, yp) = (lo(scan.vt[1]), hi(scan.vt[1]));

    if scan.fetched_did & (1 << 16) == 0 || scan.did_fault != 0 {
        return 0;
    }
    if xp <= 20 {
        env.unsupported(c"DID horizontal alignment");
        return 0;
    }
    let x = distance(raster_x, lo(scan.vt[17]), xp) as i32 - 20;
    let y = (sext12(scan.vt[17]) + distance(raster_y, hi(scan.vt[4]), yp) as i32 + 1) & 4095;
    if !(0..=2047).contains(&x) || y > 2047 {
        env.unsupported(c"DID coordinate");
        return 0;
    }
    match find_run(scan, env, row, x, y) {
        Run::Found(id) => return id,
        // The table read has already logged and latched its own fault.
        Run::Unreadable => return 0,
        Run::Malformed => {}
    }
    scan.did_fault = 1;
    env.unsupported(c"malformed DID runs");
    0
}

enum Run {
    Found(usize),
    Unreadable,
    Malformed,
}

/// Walk the row table for `y`, then that row's runs for `x`.
fn find_run(scan: &mut GbeScan, env: &mut dyn Env, cached: &mut DidRow, x: i32, y: i32) -> Run {
    if let Some((lo, hi, id)) = cached.run {
        if (lo..=hi).contains(&x) {
            return Run::Found(id);
        }
    }
    let mut last = -1;
    let mut row = cached.runs;

    if row.is_none() {
        for i in 0..16384 {
            let Some(entry) = did_read(scan, env, i * 4, 4) else {
                return Run::Unreadable;
            };
            let end = (entry & 2047) as i32;
            if end <= last {
                break;
            }
            if y <= end {
                row = Some(((entry >> 19) & 127) * 512 + ((entry >> 11) & 255) * 2);
                break;
            }
            last = end;
        }
    }
    let Some(mut offset) = row else {
        return Run::Malformed;
    };
    cached.runs = row;
    let limit = (offset & !511) + 512;
    last = -1;
    while offset + 2 <= limit {
        let Some(entry) = did_read(scan, env, offset, 2) else {
            return Run::Unreadable;
        };
        let end = (entry & 2047) as i32;
        if end <= last {
            break;
        }
        if x <= end {
            let id = (entry >> 11) as usize;
            cached.run = Some((last + 1, end, id));
            return Run::Found(id);
        }
        last = end;
        offset += 2;
    }
    Run::Malformed
}

fn color_map(scan: &mut GbeScan, env: &mut dyn Env, index: u32) -> u32 {
    let index = index as usize;
    if index >= CMAP_COUNT {
        env.unsupported(c"color-map index");
        return 0;
    }
    table_input(
        &mut scan.cmap_written[index],
        env,
        c"uninitialized color-map entry",
    );
    scan.cmap[index] >> 8
}

fn gamma_map(scan: &mut GbeScan, env: &mut dyn Env, color: u32) -> u32 {
    let r = (color >> 16 & 255) as usize;
    let g = (color >> 8 & 255) as usize;
    let b = (color & 255) as usize;

    for channel in [r, g, b] {
        table_input(
            &mut scan.gmap_written[channel],
            env,
            c"uninitialized gamma entry",
        );
    }
    (scan.gmap[r] >> 8 & 0xff0000) | (scan.gmap[g] >> 8 & 0x00ff00) | (scan.gmap[b] >> 8 & 0x0000ff)
}

fn expand(value: u32, bits: u32) -> u32 {
    match bits {
        2 => value * 85,
        3 => value << 5 | value << 2 | value >> 1,
        4 => value * 17,
        5 => value << 3 | value >> 2,
        _ => unreachable!(),
    }
}

fn normal_color(scan: &mut GbeScan, env: &mut dyn Env, pixel: u32, id: usize) -> u32 {
    let wid = scan.wid[id];
    let (buffer, mode, cm) = (wid & 3, wid >> 2 & 7, wid >> 5 & 31);
    let depth = scan.frm[0] >> 13 & 3;
    let need = [8, 16, 8, 16, 16, 32];
    let mut bits = 8u32 << depth;
    let mut pixel = pixel;

    table_input(&mut scan.wid_written[id], env, c"uninitialized WID");
    if mode >= 6 || buffer == 0 || depth == 3 {
        env.unsupported(c"normal pixel mode or buffer depth");
        return 0;
    }
    if buffer != 3 {
        bits /= 2;
        pixel = if buffer == 2 {
            pixel >> bits
        } else {
            pixel & ((1u32 << bits) - 1)
        };
    }
    if bits < need[mode as usize] {
        env.unsupported(c"normal pixel mode or buffer depth");
        return 0;
    }
    let (r, g, b) = match mode {
        0 => {
            let color = color_map(scan, env, cm << 8 | (pixel & 255));
            return finish(scan, env, wid, color);
        }
        1 => {
            let color = color_map(scan, env, pixel & 4095);
            return finish(scan, env, wid, color);
        }
        2 => (
            expand(pixel >> 5 & 7, 3),
            expand(pixel >> 2 & 7, 3),
            expand(pixel & 3, 2),
        ),
        3 => (
            expand(pixel >> 12 & 15, 4),
            expand(pixel >> 8 & 15, 4),
            expand(pixel >> 4 & 15, 4),
        ),
        4 => (
            expand(pixel >> 10 & 31, 5),
            expand(pixel >> 5 & 31, 5),
            expand(pixel & 31, 5),
        ),
        _ => (pixel >> 24, pixel >> 16 & 255, pixel >> 8 & 255),
    };
    let color = if cm != 0 {
        let red = color_map(scan, env, cm << 8 | r) & 0xff0000;
        let green = color_map(scan, env, cm << 8 | g) & 0x00ff00;
        let blue = color_map(scan, env, cm << 8 | b) & 0x0000ff;
        red | green | blue
    } else {
        r << 16 | g << 8 | b
    };
    finish(scan, env, wid, color)
}

/// WID bit 10 bypasses the gamma map.
fn finish(scan: &mut GbeScan, env: &mut dyn Env, wid: u32, color: u32) -> u32 {
    if wid & (1 << 10) != 0 {
        color
    } else {
        gamma_map(scan, env, color)
    }
}

/// Where `CRS_0` puts the glyph's top-left corner on the display; `None` if the
/// line period is too short for the 54-dot lead or the frame has no lines.
pub fn cursor_position(scan: &GbeScan) -> Option<(i32, i32)> {
    let (xp, yp) = (lo(scan.vt[1]), hi(scan.vt[1]));

    if xp <= 54 || yp == 0 {
        return None;
    }
    let cx = low12(scan.crs[0])
        + distance(lo(scan.vt[15]) % xp, lo(scan.vt[18]), xp) as i32
        - 54;
    let cy = low12(scan.crs[0] >> 16)
        + sext12(scan.vt[18])
        + distance(lo(scan.vt[16]) % yp, hi(scan.vt[4]), yp) as i32;
    Some((cx, cy))
}

fn cursor_color(scan: &GbeScan, env: &mut dyn Env, x: u32, y: u32, under: u32) -> u32 {
    if scan.crs[1] & 1 == 0 {
        return under;
    }
    let Some((cx, cy)) = cursor_position(scan) else {
        env.unsupported(c"cursor horizontal alignment");
        return under;
    };
    let (x, y) = (x as i32, y as i32);
    if scan.crs[1] & 2 != 0 {
        return if x == cx || y == cy {
            scan.crs[2] >> 8
        } else {
            under
        };
    }
    let (gx, gy) = (x - cx, y - cy);
    if !(0..32).contains(&gx) || !(0..32).contains(&gy) {
        return under;
    }
    let index = scan.glyph[(gy * 2 + gx / 16) as usize] >> (30 - (gx % 16) * 2) & 3;
    if index != 0 {
        scan.crs[index as usize + 1] >> 8
    } else {
        under
    }
}

/// Resolve display row `y` into `dst`, one word per dot.
pub fn resolve_row(scan: &mut GbeScan, env: &mut dyn Env, y: u32, clocked: bool, dst: &mut [u32]) {
    let (xp, yp) = (lo(scan.vt[1]), hi(scan.vt[1]));
    let mut producer = interval(scan, env, 13, hi(scan.vt[13]), lo(scan.vt[13]), xp);
    let ph = interval(scan, env, 14, hi(scan.vt[14]), lo(scan.vt[14]), yp);
    let mut cache = [PlaneRow::EMPTY, PlaneRow::EMPTY];
    let mut did = DidRow::default();
    let ry = if yp != 0 {
        (lo(scan.vt[16]) + y) % yp
    } else {
        0
    };
    let py = if yp != 0 {
        distance(ry, hi(scan.vt[14]), yp)
    } else {
        0
    };

    // Approximation: with no pixel clock the console shows no picture.
    // What a monitor shows without one is not established.
    if !clocked {
        dst.fill(0);
        return;
    }
    if producer != 0 && producer + 2 <= xp {
        producer += 2;
    } else {
        producer = 0;
    }
    for (x, out) in (0u32..).zip(dst.iter_mut()) {
        let rx = if xp != 0 {
            (lo(scan.vt[15]) + x) % xp
        } else {
            0
        };
        let px = if xp != 0 {
            distance(rx, (hi(scan.vt[13]) + 19) % xp, xp)
        } else {
            0
        };
        let color = if producer >= 3 && px < producer && py < ph {
            let stream = u64::from(py) * u64::from(producer) + u64::from(px);
            let normal = plane_pixel(scan, env, 0, stream, &mut cache[0]);
            let overlay = plane_pixel(scan, env, 1, stream, &mut cache[1]);
            let id = display_id(scan, env, &mut did, rx, ry);
            let color = normal_color(scan, env, normal, id);
            if overlay != 0 {
                let mapped = color_map(scan, env, 4352 + overlay);
                gamma_map(scan, env, mapped)
            } else {
                color
            }
        } else {
            let id = display_id(scan, env, &mut did, rx, ry);
            normal_color(scan, env, 0, id)
        };
        *out = cursor_color(scan, env, x, y, color);
    }
}

/// Mirror of `GBEScanHost` in `include/hw/display/sgi/gbe-scan.h`.
#[repr(C)]
pub struct GbeHost {
    pub dma_read: Option<unsafe extern "C" fn(*mut c_void, u64, *mut c_void, usize) -> bool>,
    pub unsupported: Option<unsafe extern "C" fn(*mut c_void, *const c_char)>,
    pub opaque: *mut c_void,
    pub width: c_uint,
    pub clocked: bool,
}

struct HostEnv<'a>(&'a GbeHost);

impl Env for HostEnv<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        match self.0.dma_read {
            // SAFETY: the caller of sgi_crime_gbe_resolve_row vouches for the host.
            Some(read) => unsafe { read(self.0.opaque, addr, buf.as_mut_ptr().cast(), buf.len()) },
            None => false,
        }
    }

    fn unsupported(&mut self, what: &'static CStr) {
        if let Some(log) = self.0.unsupported {
            // SAFETY: as above.
            unsafe { log(self.0.opaque, what.as_ptr()) }
        }
    }
}

/// # Safety
/// `scan` and `host` must be valid and `dst` must have room for `host.width`
/// words. The host callbacks must not touch `scan`.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_gbe_resolve_row(
    scan: *mut GbeScan,
    host: *const GbeHost,
    y: c_uint,
    dst: *mut u32,
) {
    // SAFETY: guaranteed by the caller.
    let (scan, host) = unsafe { (&mut *scan, &*host) };
    let dst = unsafe { slice::from_raw_parts_mut(dst, host.width as usize) };

    resolve_row_spans(scan, &mut HostEnv(host), y, host.clocked, dst);
}

/// # Safety
/// `scan` must be valid; `cx` and `cy` must be writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_gbe_cursor_position(
    scan: *const GbeScan,
    cx: *mut c_int,
    cy: *mut c_int,
) -> bool {
    // SAFETY: guaranteed by the caller.
    let Some((x, y)) = cursor_position(unsafe { &*scan }) else {
        return false;
    };
    unsafe {
        *cx = x;
        *cy = y;
    }
    true
}

#[cfg(test)]
mod tests {
    use std::alloc::{alloc_zeroed, Layout};

    use super::*;

    struct TestEnv {
        ram: Vec<u8>,
        log: Vec<&'static str>,
    }

    impl Env for TestEnv {
        fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
            let src = usize::try_from(addr)
                .ok()
                .and_then(|at| self.ram.get(at..at + buf.len()));
            src.map(|bytes| buf.copy_from_slice(bytes)).is_some()
        }

        fn unsupported(&mut self, what: &'static CStr) {
            self.log.push(what.to_str().unwrap());
        }
    }

    const TILE: usize = 0x10000;
    const DID_PAGE: usize = 0x20000;
    const COLOR: u32 = 0xff00ff;

    /// 128x8 dots of 32-bit RGBA at tile 1: dot (x, y) is x, y, 0x40.
    fn scene() -> (Box<GbeScan>, TestEnv) {
        // SAFETY: an all-zero GbeScan is valid; the layout is its own.
        let mut scan =
            unsafe { Box::from_raw(alloc_zeroed(Layout::new::<GbeScan>()).cast::<GbeScan>()) };
        let mut ram = vec![0; 0x30000];

        scan.vt[1] = 16 << 12 | 200;
        scan.vt[13] = 126;
        scan.vt[14] = 8;
        scan.vt[15] = 19;
        scan.frm = [2 << 13 | 1 << 5, 8 << 16, 1, 0];
        scan.list_count[0] = 1;
        scan.lists[0][0] = 1;
        // Mode 5 (RGBA), both buffers, gamma bypassed.
        scan.wid[0] = 5 << 2 | 3 | 1 << 10;
        scan.wid_written = [1; 32];
        for y in 0..8 {
            for x in 0..128 {
                let at = TILE + y * 512 + x * 4;
                ram[at..at + 4].copy_from_slice(&[x as u8, y as u8, 0x40, 0]);
            }
        }
        (scan, TestEnv { ram, log: vec![] })
    }

    fn row(scan: &mut GbeScan, env: &mut TestEnv, y: u32, width: usize) -> Vec<u32> {
        let mut dst = vec![0xa5a5_a5a5; width];
        resolve_row(scan, env, y, true, &mut dst);
        dst
    }

    #[test]
    fn rgba_dots_and_the_blank_after_the_producer() {
        let (mut scan, mut env) = scene();
        let dst = row(&mut scan, &mut env, 3, 130);

        assert_eq!(dst[5], 5 << 16 | 3 << 8 | 0x40);
        assert_eq!(dst[127], 127 << 16 | 3 << 8 | 0x40);
        assert_eq!(dst[128..], [0, 0]);
        assert!(env.log.is_empty());
    }

    #[test]
    fn gamma_map_applies_unless_bypassed_and_reports_each_entry_once() {
        let (mut scan, mut env) = scene();
        scan.wid[0] &= !(1 << 10);
        for (i, entry) in scan.gmap.iter_mut().enumerate() {
            let inverse = 255 - i as u32;
            *entry = inverse << 24 | inverse << 16 | inverse << 8;
        }
        let dst = row(&mut scan, &mut env, 3, 4);
        assert_eq!(dst[2], 253 << 16 | 252 << 8 | 0xbf);
        // Entries 0 to 3 and 0x40 were never written; each is reported once.
        assert_eq!(env.log, ["uninitialized gamma entry"; 5]);

        row(&mut scan, &mut env, 3, 4);
        assert_eq!(env.log.len(), 5);

        scan.wid[0] |= 1 << 10;
        assert_eq!(row(&mut scan, &mut env, 3, 4)[2], 2 << 16 | 3 << 8 | 0x40);
    }

    #[test]
    fn a_stream_past_the_tile_list_latches_the_plane() {
        let (mut scan, mut env) = scene();
        scan.frm[1] = 4 << 16;

        assert_eq!(row(&mut scan, &mut env, 2, 4)[1], 1 << 16 | 2 << 8 | 0x40);
        assert_eq!(row(&mut scan, &mut env, 5, 4), [0; 4]);
        assert_eq!(env.log, ["pixel stream beyond storage height"]);
        assert_eq!(scan.plane_fault[0], 1);
        // Latched: later rows are blank and silent until the state is rebuilt.
        assert_eq!(row(&mut scan, &mut env, 1, 4), [0; 4]);
        assert_eq!(env.log.len(), 1);
    }

    #[test]
    fn a_tile_beyond_ram_blanks_the_row_without_a_report() {
        let (mut scan, mut env) = scene();
        scan.lists[0][0] = 0x40;

        assert_eq!(row(&mut scan, &mut env, 1, 4), [0; 4]);
        assert_eq!(scan.plane_fault[0], 1);
        assert!(env.log.is_empty());
    }

    #[test]
    fn a_zero_storage_width_refuses_the_plane() {
        let (mut scan, mut env) = scene();
        scan.frm[0] = 3 << 13 | 1 << 5;
        assert_eq!(row(&mut scan, &mut env, 1, 1), [0]);
        assert_eq!(
            env.log,
            [
                "plane depth or storage width",
                "normal pixel mode or buffer depth"
            ]
        );
    }

    #[test]
    fn zero_periods_do_not_divide() {
        let (mut scan, mut env) = scene();
        scan.vt[1] = 0;
        assert_eq!(row(&mut scan, &mut env, 0, 4), [0; 4]);
        assert_eq!(env.log, ["timing interval"; 2]);
        // An empty row still checks the timing, once.
        scan.invalid_timing_reported = 0;
        row(&mut scan, &mut env, 0, 0);
        assert_eq!(scan.invalid_timing_reported, 3 << 13);
        assert_eq!(env.log.len(), 4);
    }

    #[test]
    fn no_pixel_clock_blanks_the_row() {
        let (mut scan, mut env) = scene();
        let mut dst = [7; 4];
        resolve_row(&mut scan, &mut env, 0, false, &mut dst);
        assert_eq!(dst, [0; 4]);
    }

    #[test]
    fn crosshair_is_clipped_to_the_row() {
        let (mut scan, mut env) = scene();
        scan.crs[1] = 3;
        scan.crs[2] = COLOR << 8;
        // Position 3,2 (the 54 dot lead and the 19 dot raster start cancel).
        scan.crs[0] = 2 << 16 | (3 + 35);
        assert_eq!(cursor_position(&scan), Some((3, 2)));

        let dst = row(&mut scan, &mut env, 0, 8);
        assert_eq!(dst.iter().filter(|&&dot| dot == COLOR).count(), 1);
        assert_eq!(dst[3], COLOR);
        assert!(row(&mut scan, &mut env, 2, 8)
            .iter()
            .all(|&dot| dot == COLOR));

        // Left of the display: no vertical bar, the horizontal bar remains.
        scan.crs[0] = 2 << 16 | (35 - 5);
        assert_eq!(cursor_position(&scan), Some((-5, 2)));
        assert!(!row(&mut scan, &mut env, 0, 8).contains(&COLOR));
        assert!(row(&mut scan, &mut env, 2, 8)
            .iter()
            .all(|&dot| dot == COLOR));
    }

    #[test]
    fn cursor_position_is_two_12_bit_fields() {
        let (mut scan, _) = scene();
        // IRIX packs x less the hot spot in 11:0 and y less it in 27:16, both masked to 12 bits.
        scan.crs[0] = 0xffd << 16 | 0xffb;
        assert_eq!(cursor_position(&scan), Some((-5 - 35, -3)));
    }

    #[test]
    fn glyph_is_clipped_at_both_edges() {
        let (mut scan, mut env) = scene();
        scan.crs[1] = 1;
        scan.crs[2] = 0x11_2233 << 8;
        scan.crs[3] = 0x44_5566 << 8;
        // Top glyph row: dot 0 is colour 1, dot 1 is colour 2.
        scan.glyph[0] = 1 << 30 | 2 << 28;

        scan.crs[0] = 35 + 3;
        let dst = row(&mut scan, &mut env, 0, 8);
        assert_eq!((dst[3], dst[4]), (0x11_2233, 0x44_5566));

        // Glyph dot 0 is off the left edge; dot 1 is the first on screen.
        scan.crs[0] = 35 - 1;
        let left = row(&mut scan, &mut env, 0, 8);
        assert_eq!(left[0], 0x44_5566);
        assert_eq!(left[1], 1 << 16 | 0x40);

        // Dot 0 is the last on screen; dot 1 is off the right edge.
        scan.crs[0] = 35 + 7;
        let right = row(&mut scan, &mut env, 0, 8);
        assert_eq!(right[7], 0x11_2233);
        assert_eq!(right[6], 6 << 16 | 0x40);
    }

    #[test]
    fn cursor_needs_a_line_longer_than_its_lead() {
        let (mut scan, mut env) = scene();
        scan.crs[1] = 3;
        scan.vt[1] = 16 << 12 | 54;
        assert_eq!(cursor_position(&scan), None);
        row(&mut scan, &mut env, 0, 2);
        assert!(env.log.contains(&"cursor horizontal alignment"));
    }

    /// Row 1 is x 0..=63 with id 1 and the rest id 2; both end in 2047.
    fn did_table(env: &mut TestEnv, scan: &mut GbeScan, second_end: u16) {
        scan.fetched_did = 1 << 16 | (DID_PAGE >> 16) as u32;
        scan.vt[17] = 199;
        scan.wid[1] = scan.wid[0];
        let table = &mut env.ram[DID_PAGE..];
        table[0..4].copy_from_slice(&(2047u32 | 1 << 19).to_be_bytes());
        table[512..514].copy_from_slice(&(63u16 | 1 << 11).to_be_bytes());
        table[514..516].copy_from_slice(&(second_end | 2 << 11).to_be_bytes());
    }

    #[test]
    fn did_runs_pick_the_window_id() {
        let (mut scan, mut env) = scene();
        did_table(&mut env, &mut scan, 2047);
        scan.wid[2] = 0;

        let dst = row(&mut scan, &mut env, 2, 128);
        assert_eq!(dst[10], 10 << 16 | 2 << 8 | 0x40);
        // Id 2 has no buffer: refused dot by dot.
        assert_eq!(dst[64..], [0; 64]);
        assert_eq!(env.log, ["normal pixel mode or buffer depth"; 64]);
    }

    #[test]
    fn did_runs_repeat_along_a_row() {
        let (mut scan, mut env) = scene();
        did_table(&mut env, &mut scan, 2047);
        // Id 1 on dots 0..=9 and from 50, id 2 (4-4-4 colour) on 10..=49.
        let table = &mut env.ram[DID_PAGE + 512..];
        table[0..2].copy_from_slice(&(9u16 | 1 << 11).to_be_bytes());
        table[2..4].copy_from_slice(&(49u16 | 2 << 11).to_be_bytes());
        table[4..6].copy_from_slice(&(2047u16 | 1 << 11).to_be_bytes());
        scan.wid[2] = 3 | 3 << 2 | 1 << 10;

        DID_READS.with(|n| n.set(0));
        let dst = row(&mut scan, &mut env, 2, 128);
        // Uncached, every dot walks the row table and the run list.
        assert!(DID_READS.with(|n| n.get()) < 32);
        for (x, dot) in dst.iter().enumerate() {
            let expected = if (10..50).contains(&x) {
                0x44_0000
            } else {
                (x as u32) << 16 | 2 << 8 | 0x40
            };
            assert_eq!(*dot, expected, "dot {x}");
        }
        assert!(env.log.is_empty());
    }

    #[test]
    fn a_malformed_did_run_latches_the_table() {
        let (mut scan, mut env) = scene();
        did_table(&mut env, &mut scan, 63);

        let dst = row(&mut scan, &mut env, 2, 128);
        assert_eq!(dst[63], 63 << 16 | 2 << 8 | 0x40);
        // Dots 64 on fall back to id 0, which is the same mode here.
        assert_eq!(dst[64], 64 << 16 | 2 << 8 | 0x40);
        assert_eq!(env.log, ["malformed DID runs"]);
        assert_eq!(scan.did_fault, 1);
    }
}
