// SPDX-License-Identifier: BSD-3-Clause
//! The C interface, `include/psitech_rad4.h`. Every entry returns -1 for a
//! null pointer, a size that does not fit or a panic, and 0 otherwise.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::slice;

use crate::{rad1, rad4};

/// Pointers to the shell's register state, which keeps ownership.
#[repr(C)]
pub struct Rad4Tables {
    /// `RGB_STORE_SIZE` bytes.
    pub rgb: *const u8,
    /// `WAT_COUNT` entries.
    pub fb_wat: *const u16,
    /// `WAT_COUNT` entries.
    pub ol_wat: *const u16,
    /// 3 tables of `GAMMA_COUNT` entries.
    pub gamma: *const u16,
    /// `COLOR_LUT_COUNT` red, green, blue triples.
    pub color_lut: *const u8,
    /// `CURSOR_LUT_COUNT` red, green, blue triples.
    pub cursor_lut: *const u8,
}

/// What the conversion fell back on, for the shell to log. An address of -1
/// means nothing.
#[repr(C)]
pub struct Rad4Unimplemented {
    pub fb_wat_addr: i32,
    pub fb_wat: u16,
    pub overlay_ol_addr: i32,
    pub overlay_conf1: u8,
    pub overlay_wat: u16,
}

/// # Safety
/// Every pointer in `t` is null or valid for the sizes on `Rad4Tables`, and
/// stays so for `'a`.
unsafe fn tables<'a>(t: *const Rad4Tables) -> Option<rad4::Tables<'a>> {
    // SAFETY: the caller's contract above.
    unsafe {
        let t = t.as_ref()?;
        Some(rad4::Tables {
            rgb: t.rgb.cast::<[u8; rad4::RGB_STORE_SIZE]>().as_ref()?,
            fb_wat: t.fb_wat.cast::<[u16; rad4::WAT_COUNT]>().as_ref()?,
            ol_wat: t.ol_wat.cast::<[u16; rad4::WAT_COUNT]>().as_ref()?,
            gamma: t.gamma.cast::<[[u16; rad4::GAMMA_COUNT]; 3]>().as_ref()?,
            color_lut: t
                .color_lut
                .cast::<[[u8; 3]; rad4::COLOR_LUT_COUNT]>()
                .as_ref()?,
            cursor_lut: t
                .cursor_lut
                .cast::<[[u8; 3]; rad4::CURSOR_LUT_COUNT]>()
                .as_ref()?,
        })
    }
}

fn guard(f: impl FnOnce() -> Option<()>) -> i32 {
    match catch_unwind(AssertUnwindSafe(f)) {
        Ok(Some(())) => 0,
        _ => -1,
    }
}

/// The body of the conversion entries, over `convert`.
///
/// # Safety
/// `t` is valid as for `Rad4Tables`; `framebuffer` and `out` are valid for
/// `framebuffer_len` bytes and `out_len` pixels, the latter exclusively;
/// `report` is null or valid for writing.
unsafe fn convert_rows_with(
    convert: fn(&rad4::Tables, &[u8], &mut [u32], usize, usize, usize, usize) -> Result<rad4::Unimplemented, rad4::BadFrame>,
    t: *const Rad4Tables,
    framebuffer: *const u8,
    framebuffer_len: usize,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: u32,
    y_end: u32,
    report: *mut Rad4Unimplemented,
) -> i32 {
    guard(|| {
        if framebuffer.is_null() || out.is_null() {
            return None;
        }
        // SAFETY: the caller's contract above.
        let (t, fb, out) = unsafe {
            (
                tables(t)?,
                slice::from_raw_parts(framebuffer, framebuffer_len),
                slice::from_raw_parts_mut(out, out_len),
            )
        };
        let u = convert(
            &t,
            fb,
            out,
            width as usize,
            height as usize,
            y_start as usize,
            y_end as usize,
        )
        .ok()?;
        // SAFETY: as above.
        if let Some(report) = unsafe { report.as_mut() } {
            let (fb_addr, fb_wat) = u.fb_wat.map_or((-1, 0), |(a, w)| (i32::from(a), w));
            let (ol_addr, conf1, ol_wat) = u
                .overlay
                .map_or((-1, 0, 0), |(c, a, w)| (i32::from(a), c, w));
            *report = Rad4Unimplemented {
                fb_wat_addr: fb_addr,
                fb_wat,
                overlay_ol_addr: ol_addr,
                overlay_conf1: conf1,
                overlay_wat: ol_wat,
            };
        }
        Some(())
    })
}

/// Convert rows `y_start..=y_end` of a RAD4 frame; see `rad4::convert_rows`.
///
/// # Safety
/// As `convert_rows_with`.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_convert_rows(
    t: *const Rad4Tables,
    framebuffer: *const u8,
    framebuffer_len: usize,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: u32,
    y_end: u32,
    report: *mut Rad4Unimplemented,
) -> i32 {
    // SAFETY: the caller's contract.
    unsafe {
        convert_rows_with(
            rad4::convert_rows, t, framebuffer, framebuffer_len, out, out_len, width, height,
            y_start, y_end, report,
        )
    }
}

/// As `psitech_rad4_convert_rows`, to x2r10g10b10 pixels
/// (`rad4::convert_rows10`).
///
/// # Safety
/// As `psitech_rad4_convert_rows`.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_convert_rows10(
    t: *const Rad4Tables,
    framebuffer: *const u8,
    framebuffer_len: usize,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: u32,
    y_end: u32,
    report: *mut Rad4Unimplemented,
) -> i32 {
    // SAFETY: the caller's contract.
    unsafe {
        convert_rows_with(
            rad4::convert_rows10, t, framebuffer, framebuffer_len, out, out_len, width, height,
            y_start, y_end, report,
        )
    }
}

/// The body of the cursor entries, over `compose`.
///
/// # Safety
/// `t` is valid as for `Rad4Tables`; `out` is valid and exclusive for
/// `out_len` pixels; the two outputs are valid for writing.
unsafe fn compose_cursor_with(
    compose: fn(&rad4::Tables, &mut [u32], usize, usize, i32, i32) -> Result<Option<(i32, i32)>, rad4::BadFrame>,
    t: *const Rad4Tables,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: i32,
    y_end: i32,
    shown_start: *mut i32,
    shown_end: *mut i32,
) -> i32 {
    guard(|| {
        if out.is_null() || shown_start.is_null() || shown_end.is_null() {
            return None;
        }
        // SAFETY: the caller's contract above.
        let (t, out) = unsafe { (tables(t)?, slice::from_raw_parts_mut(out, out_len)) };
        let shown = compose(&t, out, width as usize, height as usize, y_start, y_end).ok()?;
        let (start, end) = shown.unwrap_or((height as i32, -1));
        // SAFETY: as above.
        unsafe {
            *shown_start = start;
            *shown_end = end;
        }
        Some(())
    })
}

/// Overlay the cursor on rows `y_start..=y_end`, and set `shown_start` and
/// `shown_end` to the rows the sprite covers: `height` and -1 when it is off.
///
/// # Safety
/// As `compose_cursor_with`.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_compose_cursor(
    t: *const Rad4Tables,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: i32,
    y_end: i32,
    shown_start: *mut i32,
    shown_end: *mut i32,
) -> i32 {
    // SAFETY: the caller's contract.
    unsafe {
        compose_cursor_with(
            rad4::compose_cursor, t, out, out_len, width, height, y_start, y_end, shown_start,
            shown_end,
        )
    }
}

/// As `psitech_rad4_compose_cursor`, onto x2r10g10b10 pixels
/// (`rad4::compose_cursor10`).
///
/// # Safety
/// As `psitech_rad4_compose_cursor`.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_compose_cursor10(
    t: *const Rad4Tables,
    out: *mut u32,
    out_len: usize,
    width: u32,
    height: u32,
    y_start: i32,
    y_end: i32,
    shown_start: *mut i32,
    shown_end: *mut i32,
) -> i32 {
    // SAFETY: the caller's contract.
    unsafe {
        compose_cursor_with(
            rad4::compose_cursor10, t, out, out_len, width, height, y_start, y_end, shown_start,
            shown_end,
        )
    }
}

/// The cursor location registers as a signed pair.
///
/// # Safety
/// `rgb` is valid for `RGB_STORE_SIZE` bytes; `x` and `y` for writing.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_cursor_location(
    rgb: *const u8,
    x: *mut i32,
    y: *mut i32,
) -> i32 {
    guard(|| {
        // SAFETY: the caller's contract above.
        let (rgb, x, y) = unsafe {
            (
                rgb.cast::<[u8; rad4::RGB_STORE_SIZE]>().as_ref()?,
                x.as_mut()?,
                y.as_mut()?,
            )
        };
        (*x, *y) = rad4::cursor_location(rgb);
        Some(())
    })
}

/// The top-left corner of the cursor's pixel map in `x0` and `y0`, with
/// `enabled` set to whether the cursor is on.
///
/// # Safety
/// `rgb` is valid for `RGB_STORE_SIZE` bytes; the outputs for writing.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad4_cursor_origin(
    rgb: *const u8,
    enabled: *mut bool,
    x0: *mut i32,
    y0: *mut i32,
) -> i32 {
    guard(|| {
        // SAFETY: the caller's contract above.
        let (rgb, enabled, x0, y0) = unsafe {
            (
                rgb.cast::<[u8; rad4::RGB_STORE_SIZE]>().as_ref()?,
                enabled.as_mut()?,
                x0.as_mut()?,
                y0.as_mut()?,
            )
        };
        *enabled = rad4::cursor_enabled(rgb);
        (*x0, *y0) = rad4::cursor_origin(rgb).unwrap_or((0, 0));
        Some(())
    })
}

/// Convert `pixels` big-endian RAD1 framebuffer words.
///
/// # Safety
/// `framebuffer` is valid for `framebuffer_len` bytes; `out` for `pixels`
/// pixels, exclusively.
#[no_mangle]
pub unsafe extern "C" fn psitech_rad1_convert(
    framebuffer: *const u8,
    framebuffer_len: usize,
    out: *mut u32,
    pixels: usize,
) -> i32 {
    guard(|| {
        if framebuffer.is_null() || out.is_null() {
            return None;
        }
        // SAFETY: the caller's contract above.
        let (fb, out) = unsafe {
            (
                slice::from_raw_parts(framebuffer, framebuffer_len),
                slice::from_raw_parts_mut(out, pixels),
            )
        };
        rad1::convert(fb, out)
    })
}
