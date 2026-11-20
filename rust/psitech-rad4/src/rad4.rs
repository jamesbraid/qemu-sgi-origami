// SPDX-License-Identifier: BSD-3-Clause
//! RAD4 scan-out: a 32-bit framebuffer word, through its window ID, the
//! frame-buffer and overlay window attribute tables (WAT), the colour look-up
//! table and the gamma tables, to a displayed 0x00RRGGBB pixel, with the
//! hardware cursor composited afterwards. Page numbers are from IBM
//! Microelectronics, "RGB561 Architecture", Preliminary Rev. 1.1.

#![forbid(unsafe_code)]

pub const RGB_STORE_SIZE: usize = 0x10000;
pub const WAT_COUNT: usize = 256;
pub const GAMMA_COUNT: usize = 256;
pub const COLOR_LUT_COUNT: usize = 1024;
pub const CURSOR_LUT_COUNT: usize = 16;
pub const CURSOR_WIDTH: usize = 64;
pub const CURSOR_HEIGHT: usize = 64;

// Indexed single-cycle registers the scan-out reads.
const RGB_CONF1: usize = 0x0001;
const RGB_CONF4: usize = 0x0004;
const RGB_FB_WAT_SEGMENT: usize = 0x0006;
const RGB_OL_WAT_SEGMENT: usize = 0x0007;
const RGB_AUX_FB_WAT_SEGMENT: usize = 0x0008;
const RGB_AUX_OL_WAT_SEGMENT: usize = 0x0009;
const RGB_CHROMA_KEY0: usize = 0x0010;
const RGB_CHROMA_MASK0: usize = 0x0012;
const RGB_AUX_OL_WAT: usize = 0x0f00;
const RGB_AUX_FB_WAT: usize = 0x0e00;
const RGB_CURSOR_CONTROL: usize = 0x0030;
const RGB_CURSOR_HOTSPOT_X: usize = 0x0034;
const RGB_CURSOR_HOTSPOT_Y: usize = 0x0035;
const RGB_CURSOR_X_LOW: usize = 0x0036;
const RGB_CURSOR_X_HIGH: usize = 0x0037;
const RGB_CURSOR_Y_LOW: usize = 0x0038;
const RGB_CURSOR_Y_HIGH: usize = 0x0039;
const RGB_CURSOR_PIXMAP_BASE: usize = 0x2000;

const CURSOR_PIXMAP_STRIDE: usize = CURSOR_WIDTH / 4;
const CURSOR_CONTROL_CE: u8 = 1;
const CURSOR_HOTSPOT_MASK: u8 = 0x3f;

const CONF1_MUX_SHIFT: u8 = 5;
const CONF1_MUX_4TO1_BASIC: u8 = 1;
const CONF1_OVLY_SHIFT: u8 = 3;
const CONF1_OVLY_MASK: u8 = 3;
const CONF1_OVLY_NONE: u8 = 0;
const CONF1_OVLY_8BIT: u8 = 1;
const CONF1_LWID_MASK: u8 = 7;
const CONF4_FB_WID_SHIFT: u8 = 3;
const CONF4_FB_WID_MASK: u8 = 0xf;
const CONF4_SWE: u8 = 1 << 2;
const CONF4_AOW: u8 = 1 << 1;
const CONF4_AFW: u8 = 1;

const WAT_START_ADDR_SHIFT: u16 = 6;
const WAT_START_ADDR_MASK: u16 = 0xf;
const WAT_PIXFORM_SHIFT: u16 = 4;
const WAT_PIXFORM_MASK: u16 = 3;
const WAT_PIXFORM_8BPP: u16 = 0;
const WAT_PIXFORM_12BPP: u16 = 1;
const WAT_PIXFORM_16BPP: u16 = 2;
const WAT_PIXFORM_24BPP: u16 = 3;
const WAT_BS: u16 = 1 << 3;
const WAT_MODE_SHIFT: u16 = 1;
const WAT_MODE_MASK: u16 = 3;
const WAT_MODE_INDEX: u16 = 0;
const WAT_MODE_GREY: u16 = 1;
const WAT_MODE_TRUE: u16 = 3;
const WAT_TR: u16 = 1;
const OL_WAT_PIXFORM_8BIT: u16 = 0;
const OL_WAT_PIXFORM_4BIT: u16 = 3;

const AUX_WAT_GAMMA_BYPASS: u8 = 1 << 2;
const AUX_OL_WAT_CK: u8 = 1 << 5;
const AUX_OL_WAT_OL: u8 = 1 << 3;
const AUX_OL_WAT_OT: u8 = 1;

/// The window-ID input is the top byte of the pixel word. The board's wiring
/// of it is undocumented; the shipped X server's WAT programming implies this.
const PIXEL_WID_SHIFT: u32 = 24;

/// Read-only views of the shell's register state. The shell owns, resets and
/// migrates all of it.
#[derive(Clone, Copy)]
pub struct Tables<'a> {
    /// The 16-bit-indexed register file.
    pub rgb: &'a [u8; RGB_STORE_SIZE],
    pub fb_wat: &'a [u16; WAT_COUNT],
    pub ol_wat: &'a [u16; WAT_COUNT],
    pub gamma: &'a [[u16; GAMMA_COUNT]; 3],
    pub color_lut: &'a [[u8; 3]; COLOR_LUT_COUNT],
    pub cursor_lut: &'a [[u8; 3]; CURSOR_LUT_COUNT],
}

/// A table entry the model does not implement, reported once per pass so the
/// shell can log it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Unimplemented {
    /// FB_WAT address and entry of the first frame-buffer layer that fell back.
    pub fb_wat: Option<(u8, u16)>,
    /// CONF/1, OL_WAT address and entry of the first overlay that fell back.
    pub overlay: Option<(u8, u8, u16)>,
}

/// How the window ID addresses the WAT, decoded once per pass from CONF/1,
/// CONF/4 and the segment registers (pages 15-17, 29, 32-34). Address bits a
/// table does not receive come from its segment register.
struct Layout {
    lwid_mask: u8,
    fb_bits: u8,
    ol_bits: u8,
    ol_shift: u8,
    fb_segment: u8,
    ol_segment: u8,
    aux_fb_segment: u8,
    aux_fb_msb: bool,
    aux_ol_segment: u8,
    aux_ol_msb: bool,
    overlay: u8,
    unimplemented: Unimplemented,
}

/// The low `bits` bits of a window ID; `bits` is 0 to 8.
fn wid_mask(bits: u8) -> u8 {
    ((1u32 << bits) - 1) as u8
}

/// Page 29: 000 to 011 select 0, 2, 4 and 6 bits; 1xx selects 8.
fn lwid_bits(conf1: u8) -> u8 {
    let lwid = conf1 & CONF1_LWID_MASK;
    if lwid >= 4 {
        8
    } else {
        lwid * 2
    }
}

impl Layout {
    fn new(rgb: &[u8; RGB_STORE_SIZE]) -> Layout {
        let conf1 = rgb[RGB_CONF1];
        let conf4 = rgb[RGB_CONF4];
        let lwid = lwid_bits(conf1);
        let (fb_bits, ol_bits, ol_shift);
        if conf4 & CONF4_SWE != 0 {
            // Page 32: 1xxx gives the frame buffer all 8 bits. What FB_WID
            // asking for more than LWID provides does is not documented; the
            // frame buffer takes all of LWID.
            let fb_wid = (conf4 >> CONF4_FB_WID_SHIFT) & CONF4_FB_WID_MASK;
            fb_bits = (if fb_wid >= 8 { 8 } else { fb_wid }).min(lwid);
            ol_bits = lwid - fb_bits;
            ol_shift = fb_bits;
        } else {
            fb_bits = lwid;
            ol_bits = lwid;
            ol_shift = 0;
        }
        let mut overlay = (conf1 >> CONF1_OVLY_SHIFT) & CONF1_OVLY_MASK;
        // Only the 4:1 basic serializer's pixel layout (page 9, Table 9) is
        // modelled; any other overlay port is reported, not read from the
        // wrong bits.
        if overlay != CONF1_OVLY_NONE && (conf1 >> CONF1_MUX_SHIFT) != CONF1_MUX_4TO1_BASIC {
            overlay = CONF1_OVLY_MASK + 1;
        }
        Layout {
            lwid_mask: wid_mask(lwid),
            fb_bits,
            ol_bits,
            ol_shift,
            fb_segment: rgb[RGB_FB_WAT_SEGMENT],
            ol_segment: rgb[RGB_OL_WAT_SEGMENT],
            aux_fb_segment: rgb[RGB_AUX_FB_WAT_SEGMENT] & 0xf,
            aux_fb_msb: conf4 & CONF4_AFW != 0,
            aux_ol_segment: rgb[RGB_AUX_OL_WAT_SEGMENT] & 0xf,
            aux_ol_msb: conf4 & CONF4_AOW != 0,
            overlay,
            unimplemented: Unimplemented::default(),
        }
    }
}

/// A WAT address: the window-ID bits padded above by the segment register
/// (pages 4, 15 and 32; the note on page 29 says zeros, which agrees while
/// the segment register is zero, as the shipped X server leaves it).
fn wat_address(bits: u8, wid: u8, segment: u8) -> u8 {
    let mask = wid_mask(bits);
    (segment & !mask) | (wid & mask)
}

/// A 16-entry auxiliary WAT address (Figures 2 and 3, pages 16-17): padded by
/// the auxiliary segment register up to four bits, else the four least or
/// most significant bits as the alignment bit says.
fn aux_wat_address(bits: u8, wid: u8, segment: u8, msb: bool) -> u8 {
    if bits <= 4 {
        wat_address(bits, wid, segment) & 0xf
    } else if msb {
        (wid >> (bits - 4)) & 0xf
    } else {
        wid & 0xf
    }
}

fn pack(r: u8, g: u8, b: u8) -> u32 {
    (u32::from(r) << 16) | (u32::from(g) << 8) | u32::from(b)
}

fn lut_rgb(t: &Tables, wat: u16, index: u8) -> u32 {
    let start = (wat >> WAT_START_ADDR_SHIFT) & WAT_START_ADDR_MASK;
    let addr = (usize::from(start) * 64 + usize::from(index)) & (COLOR_LUT_COUNT - 1);
    let [r, g, b] = t.color_lut[addr];
    pack(r, g, b)
}

/// Widen a `bits`-wide component to 8 bits by repeating it from the most
/// significant end (page 21, Table 18): R2R1R0 becomes R2R1R0R2R1R0R2R1.
pub fn widen(value: u32, bits: u32) -> u8 {
    let value = value & ((1 << bits) - 1);
    let mut out = 0u32;
    let mut shift = 8 - bits as i32;
    while shift > -(bits as i32) {
        out |= if shift >= 0 {
            value << shift
        } else {
            value >> -shift
        };
        shift -= bits as i32;
    }
    (out & 0xff) as u8
}

/// The frame-buffer layer through its FB_WAT entry (pages 9, 19-21, 47; Table 1
/// for the LUT address). Combinations the model lacks show the word's low
/// bits and are reported.
fn fb_to_rgb(t: &Tables, l: &mut Layout, word: u32, fb_addr: u8) -> u32 {
    let wat = t.fb_wat[usize::from(fb_addr)];
    let mode = (wat >> WAT_MODE_SHIFT) & WAT_MODE_MASK;
    let pix_form = (wat >> WAT_PIXFORM_SHIFT) & WAT_PIXFORM_MASK;
    let buffer_b = wat & WAT_BS != 0;
    let mut pixel = match pix_form {
        WAT_PIXFORM_8BPP => (word >> if buffer_b { 8 } else { 0 }) & 0xff,
        WAT_PIXFORM_12BPP => (word >> if buffer_b { 12 } else { 0 }) & 0xfff,
        WAT_PIXFORM_16BPP => (word >> if buffer_b { 16 } else { 0 }) & 0xffff,
        _ => word & 0x00ff_ffff,
    };

    if (mode != WAT_MODE_TRUE && mode != WAT_MODE_INDEX && mode != WAT_MODE_GREY)
        || (mode != WAT_MODE_TRUE && pix_form != WAT_PIXFORM_8BPP)
        || (pix_form == WAT_PIXFORM_24BPP && buffer_b)
    {
        l.unimplemented.fb_wat.get_or_insert((fb_addr, wat));
    }

    if mode == WAT_MODE_TRUE {
        return match pix_form {
            WAT_PIXFORM_8BPP => pack(widen(pixel >> 5, 3), widen(pixel >> 2, 3), widen(pixel, 2)),
            WAT_PIXFORM_12BPP => pack(widen(pixel >> 8, 4), widen(pixel >> 4, 4), widen(pixel, 4)),
            WAT_PIXFORM_16BPP => pack(widen(pixel >> 11, 5), widen(pixel >> 5, 6), widen(pixel, 5)),
            _ => pixel,
        };
    }
    if mode != WAT_MODE_INDEX && mode != WAT_MODE_GREY {
        return word & 0x00ff_ffff;
    }
    pixel &= 0xff;
    if mode == WAT_MODE_GREY {
        let p = pixel as u8;
        return pack(p, p, p);
    }
    lut_rgb(t, wat, pixel as u8)
}

/// The overlay layer, or `None` where the frame buffer shows through (pages
/// 19-21, 46, 48). The documents do not say how a 4-bit overlay compares
/// against all ones; this uses the 4-bit all-ones value.
fn overlay_to_rgb(t: &Tables, l: &mut Layout, word: u32, ol_addr: u8, aux_addr: u8) -> Option<u32> {
    let aux = t.rgb[RGB_AUX_OL_WAT + usize::from(aux_addr)];
    let wat = t.ol_wat[usize::from(ol_addr)];
    let pix_form = (wat >> WAT_PIXFORM_SHIFT) & WAT_PIXFORM_MASK;
    let mode = (wat >> WAT_MODE_SHIFT) & WAT_MODE_MASK;
    let byte = (word >> PIXEL_WID_SHIFT) as u8;

    if l.overlay == CONF1_OVLY_NONE || aux & AUX_OL_WAT_OL == 0 {
        return None;
    }
    if l.overlay != CONF1_OVLY_8BIT
        || (pix_form != OL_WAT_PIXFORM_8BIT && pix_form != OL_WAT_PIXFORM_4BIT)
        || (pix_form == OL_WAT_PIXFORM_8BIT && wat & WAT_BS != 0)
        || mode != WAT_MODE_INDEX
    {
        l.unimplemented
            .overlay
            .get_or_insert((t.rgb[RGB_CONF1], ol_addr, wat));
        return None;
    }

    let (data, ones) = if pix_form == OL_WAT_PIXFORM_4BIT {
        (
            if wat & WAT_BS != 0 {
                byte >> 4
            } else {
                byte & 0xf
            },
            0xf,
        )
    } else {
        (byte, 0xff)
    };
    if wat & WAT_TR != 0 {
        let key =
            (if aux & AUX_OL_WAT_CK != 0 { 2 } else { 0 }) | u8::from(aux & AUX_OL_WAT_OT != 0);
        let transparent = match key {
            0 => data == 0,
            1 => data == ones,
            _ => {
                let chroma = t.rgb[RGB_CHROMA_KEY0 + usize::from(key) - 2];
                let mask = t.rgb[RGB_CHROMA_MASK0 + usize::from(key) - 2];
                (data ^ chroma) & mask == 0
            }
        };
        if transparent {
            return None;
        }
    }
    Some(lut_rgb(t, wat, data))
}

/// Each component addresses its own 256x10 gamma table; the display carries
/// the entry's upper 8 bits (page 3), which equals the bypass path.
fn gamma_rgb(t: &Tables, rgb: u32) -> u32 {
    let c =
        |table: usize, shift: u32| u32::from(t.gamma[table][((rgb >> shift) & 0xff) as usize] >> 2);
    (c(0, 16) << 16) | (c(1, 8) << 8) | c(2, 0)
}

/// The layer a pixel shows, 8 bits a component, and whether its AUX WAT entry
/// bypasses gamma (page 46).
fn pixel_layer(t: &Tables, l: &mut Layout, word: u32) -> (u32, bool) {
    let wid = ((word >> PIXEL_WID_SHIFT) as u8) & l.lwid_mask;
    let ol_wid = (u32::from(wid) >> l.ol_shift) as u8 & wid_mask(l.ol_bits);
    let fb_addr = wat_address(l.fb_bits, wid, l.fb_segment);
    let ol_addr = wat_address(l.ol_bits, ol_wid, l.ol_segment);
    let aux_ol = aux_wat_address(l.ol_bits, ol_wid, l.aux_ol_segment, l.aux_ol_msb);
    let (rgb, aux) = match overlay_to_rgb(t, l, word, ol_addr, aux_ol) {
        Some(rgb) => (rgb, t.rgb[RGB_AUX_OL_WAT + usize::from(aux_ol)]),
        None => {
            let aux_fb = aux_wat_address(l.fb_bits, wid, l.aux_fb_segment, l.aux_fb_msb);
            let aux = t.rgb[RGB_AUX_FB_WAT + usize::from(aux_fb)];
            (fb_to_rgb(t, l, word, fb_addr), aux)
        }
    };
    (rgb, aux & AUX_WAT_GAMMA_BYPASS != 0)
}

/// One displayed pixel: the overlay layer where it shows, else the
/// frame-buffer layer, then gamma unless that layer's AUX WAT entry bypasses
/// it (page 46). The cursor is composited later and never passes through gamma.
fn pixel_to_rgb(t: &Tables, l: &mut Layout, word: u32) -> u32 {
    let (rgb, bypass) = pixel_layer(t, l, word);
    if bypass {
        rgb
    } else {
        gamma_rgb(t, rgb)
    }
}

/// An 8-bit component as a 10-bit one, its top bits repeated below: the
/// linear ramp the gamma tables hold after reset.
fn widen10(c: u32) -> u32 {
    ((c & 0xff) << 2) | ((c & 0xff) >> 6)
}

/// Three 10-bit components as x2r10g10b10.
fn pack10(r: u32, g: u32, b: u32) -> u32 {
    (r << 20) | (g << 10) | b
}

/// `pixel_to_rgb` keeping the ten bits the gamma tables hold (the display
/// carries them to the DAC, page 3); a bypassed layer has eight, widened.
/// The top 8 bits of each component are `pixel_to_rgb`'s.
fn pixel_to_rgb10(t: &Tables, l: &mut Layout, word: u32) -> u32 {
    let (rgb, bypass) = pixel_layer(t, l, word);
    let c = |table: usize, shift: u32| {
        if bypass {
            widen10(rgb >> shift)
        } else {
            u32::from(t.gamma[table][((rgb >> shift) & 0xff) as usize]) & 0x3ff
        }
    };
    pack10(c(0, 16), c(1, 8), c(2, 0))
}

/// Why a conversion was refused: the shell passed a buffer or row range that
/// does not fit the frame.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BadFrame;

fn check(
    width: usize,
    height: usize,
    rows: (usize, usize),
    fb: usize,
    out: usize,
) -> Result<(), BadFrame> {
    let pixels = width.checked_mul(height).ok_or(BadFrame)?;
    if (rows.0 <= rows.1 && rows.1 >= height) || fb < pixels * 4 || out < pixels {
        return Err(BadFrame);
    }
    Ok(())
}

/// Convert rows `y_start..=y_end` of the big-endian framebuffer (rows
/// `width * 4` bytes apart) into `out` (rows `width` pixels apart). An empty
/// range converts nothing.
pub fn convert_rows(
    t: &Tables,
    framebuffer: &[u8],
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: usize,
    y_end: usize,
) -> Result<Unimplemented, BadFrame> {
    convert_rows_with(t, framebuffer, out, width, height, y_start, y_end, pixel_to_rgb)
}

/// `convert_rows` to x2r10g10b10 pixels.
pub fn convert_rows10(
    t: &Tables,
    framebuffer: &[u8],
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: usize,
    y_end: usize,
) -> Result<Unimplemented, BadFrame> {
    convert_rows_with(t, framebuffer, out, width, height, y_start, y_end, pixel_to_rgb10)
}

#[allow(clippy::too_many_arguments)]
fn convert_rows_with(
    t: &Tables,
    framebuffer: &[u8],
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: usize,
    y_end: usize,
    pixel: fn(&Tables, &mut Layout, u32) -> u32,
) -> Result<Unimplemented, BadFrame> {
    check(
        width,
        height,
        (y_start, y_end),
        framebuffer.len(),
        out.len(),
    )?;
    let mut layout = Layout::new(t.rgb);
    for y in y_start..=y_end.min(height.saturating_sub(1)) {
        let (src, _) = framebuffer[y * width * 4..(y + 1) * width * 4].as_chunks::<4>();
        let dst = &mut out[y * width..(y + 1) * width];
        for (d, s) in dst.iter_mut().zip(src) {
            *d = pixel(t, &mut layout, u32::from_be_bytes(*s));
        }
    }
    Ok(layout.unimplemented)
}

/// The cursor location as written: a 16-bit two's complement pair (page 38).
/// Bits 14-11 should read back the sign; the model does not force that.
pub fn cursor_location(rgb: &[u8; RGB_STORE_SIZE]) -> (i32, i32) {
    let pair = |hi: usize, lo: usize| i32::from(i16::from_be_bytes([rgb[hi], rgb[lo]]));
    (
        pair(RGB_CURSOR_X_HIGH, RGB_CURSOR_X_LOW),
        pair(RGB_CURSOR_Y_HIGH, RGB_CURSOR_Y_LOW),
    )
}

/// Whether the cursor is enabled (page 37, CE).
pub fn cursor_enabled(rgb: &[u8; RGB_STORE_SIZE]) -> bool {
    rgb[RGB_CURSOR_CONTROL] & CURSOR_CONTROL_CE != 0
}

/// Where the 64x64 pixel map's top-left corner lands: the location registers
/// position the hot spot (page 38). `None` when the cursor is disabled.
pub fn cursor_origin(rgb: &[u8; RGB_STORE_SIZE]) -> Option<(i32, i32)> {
    let (x, y) = cursor_location(rgb);
    cursor_enabled(rgb).then(|| {
        (
            x - i32::from(rgb[RGB_CURSOR_HOTSPOT_X] & CURSOR_HOTSPOT_MASK),
            y - i32::from(rgb[RGB_CURSOR_HOTSPOT_Y] & CURSOR_HOTSPOT_MASK),
        )
    })
}

/// Overlay the sprite (leftmost pixel in bits 7:6, page 3 Table 4) on rows
/// `y_start..=y_end`. Returns the rows it covers whatever range was painted.
/// Blinking and the cross-hair are not modelled.
pub fn compose_cursor(
    t: &Tables,
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: i32,
    y_end: i32,
) -> Result<Option<(i32, i32)>, BadFrame> {
    compose_cursor_with(t, out, width, height, y_start, y_end, pack)
}

/// `compose_cursor` onto x2r10g10b10 rows, the sprite's 8-bit colours widened.
pub fn compose_cursor10(
    t: &Tables,
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: i32,
    y_end: i32,
) -> Result<Option<(i32, i32)>, BadFrame> {
    let wide = |r: u8, g: u8, b: u8| pack10(widen10(r.into()), widen10(g.into()), widen10(b.into()));
    compose_cursor_with(t, out, width, height, y_start, y_end, wide)
}

fn compose_cursor_with(
    t: &Tables,
    out: &mut [u32],
    width: usize,
    height: usize,
    y_start: i32,
    y_end: i32,
    colour: fn(u8, u8, u8) -> u32,
) -> Result<Option<(i32, i32)>, BadFrame> {
    if out.len() < width.checked_mul(height).ok_or(BadFrame)? {
        return Err(BadFrame);
    }
    let Some((x0, y0)) = cursor_origin(t.rgb) else {
        return Ok(None);
    };
    for row in 0..CURSOR_HEIGHT {
        let y = y0 + row as i32;
        if y < y_start || y > y_end || y < 0 || y >= height as i32 {
            continue;
        }
        let dst = &mut out[y as usize * width..(y as usize + 1) * width];
        for col in 0..CURSOR_WIDTH {
            let x = x0 + col as i32;
            let byte = t.rgb[RGB_CURSOR_PIXMAP_BASE + row * CURSOR_PIXMAP_STRIDE + col / 4];
            let val = usize::from((byte >> (6 - (col % 4) * 2)) & 3);
            if val == 0 || x < 0 || x >= width as i32 {
                continue;
            }
            let [r, g, b] = t.cursor_lut[val];
            dst[x as usize] = colour(r, g, b);
        }
    }
    Ok(Some((
        y0.max(0),
        (y0 + CURSOR_HEIGHT as i32 - 1).min(height as i32 - 1),
    )))
}
