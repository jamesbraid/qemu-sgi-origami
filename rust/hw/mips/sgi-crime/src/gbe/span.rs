// SPDX-License-Identifier: BSD-3-Clause

//! Span resolver for one GBE row: `resolve_row`'s output, with the dots that
//! need no log, latch or table lookup filled in bulk.

use super::*;

#[cfg(test)]
thread_local! {
    static MUTANT: std::cell::Cell<u8> = const { std::cell::Cell::new(0) };
    /// Dots filled in bulk, so a comparison can tell it exercised the fast path.
    static BULK_DOTS: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// Tests break one rule at a time to prove the comparison notices.
#[cfg(test)]
fn mutant(which: u8) -> bool {
    MUTANT.with(|m| m.get() == which)
}

/// The state of one row the per-dot code shares between its dots.
struct Row {
    xp: u32,
    producer: u32,
    ph: u32,
    py: u32,
    ry: u32,
    /// The DID row coordinate; only meaningful when `yp` is not zero.
    did_y: i32,
    cache: [PlaneRow; 2],
    did: DidRow,
    lut: Option<Box<Lut>>,
}

/// What one plane contributes to the dots of a span.
#[derive(Clone, Copy)]
enum Source {
    /// Every dot reads zero.
    Zero,
    /// Dot `i` is the `bpp` big-endian bytes at `at + i * bpp` of the cached tile row.
    Cached { at: usize, bpp: usize },
}

/// How a window ID turns a plane word into a colour, when that logs nothing.
struct Plan {
    mode: u32,
    cm: u32,
    shift: u32,
    mask: u32,
    bypass: bool,
}

fn color_map_clean(scan: &GbeScan, index: u32) -> Option<u32> {
    let index = index as usize;

    if index >= CMAP_COUNT {
        return None;
    }
    let unwritten = scan.cmap_written[index] & 3 == 0;
    #[cfg(test)]
    let unwritten = unwritten && !mutant(1);
    if unwritten {
        return None;
    }
    Some(scan.cmap[index] >> 8)
}

fn gamma_clean(scan: &GbeScan, color: u32) -> Option<u32> {
    let r = (color >> 16 & 255) as usize;
    let g = (color >> 8 & 255) as usize;
    let b = (color & 255) as usize;

    if [r, g, b].iter().any(|&c| scan.gmap_written[c] & 3 == 0) {
        return None;
    }
    #[cfg(test)]
    let (r, b) = if mutant(2) { (b, r) } else { (r, b) };
    Some(
        (scan.gmap[r] >> 8 & 0xff0000)
            | (scan.gmap[g] >> 8 & 0x00ff00)
            | (scan.gmap[b] >> 8 & 0x0000ff),
    )
}

/// The gamma map as three tables, built only when every entry has been written.
struct Lut {
    r: [u32; 256],
    g: [u32; 256],
    b: [u32; 256],
}

impl Lut {
    fn build(scan: &GbeScan) -> Option<Box<Self>> {
        if scan.gmap_written.iter().any(|&flags| flags & 3 == 0) {
            return None;
        }
        let mut lut = Box::new(Self {
            r: [0; 256],
            g: [0; 256],
            b: [0; 256],
        });
        for (i, &entry) in scan.gmap.iter().enumerate() {
            lut.r[i] = entry >> 8 & 0xff0000;
            lut.g[i] = entry >> 8 & 0x00ff00;
            lut.b[i] = entry >> 8 & 0x0000ff;
        }
        #[cfg(test)]
        if mutant(2) {
            std::mem::swap(&mut lut.r, &mut lut.b);
        }
        Some(lut)
    }

    #[inline(always)]
    fn map(&self, color: u32) -> u32 {
        self.r[(color >> 16 & 255) as usize]
            | self.g[(color >> 8 & 255) as usize]
            | self.b[(color & 255) as usize]
    }
}

/// `gamma_map` for dots that log nothing: the tables, or each entry checked.
struct Gamma<'a> {
    scan: &'a GbeScan,
    lut: Option<&'a Lut>,
}

impl Gamma<'_> {
    #[inline(always)]
    fn apply(&self, color: u32) -> Option<u32> {
        match self.lut {
            Some(lut) => Some(lut.map(color)),
            None => gamma_clean(self.scan, color),
        }
    }
}

impl Plan {
    fn new(scan: &GbeScan, id: usize) -> Option<Self> {
        let wid = scan.wid[id];
        let (buffer, mode) = (wid & 3, wid >> 2 & 7);
        let depth = scan.frm[0] >> 13 & 3;
        let need = [8, 16, 8, 16, 16, 32];
        let mut bits = 8u32 << depth;

        if scan.wid_written[id] & 3 == 0 || mode >= 6 || buffer == 0 || depth == 3 {
            return None;
        }
        if buffer != 3 {
            bits /= 2;
        }
        if bits < need[mode as usize] {
            return None;
        }
        Some(Self {
            mode,
            cm: wid >> 5 & 31,
            // The upper half is the word's top bits; the lower is its low bits.
            shift: if buffer == 2 { bits } else { 0 },
            mask: if buffer == 1 {
                (1 << bits) - 1
            } else {
                u32::MAX
            },
            bypass: wid & (1 << 10) != 0,
        })
    }

    /// `MODE` is `self.mode`, a parameter so a loop over many dots does not test it per dot.
    #[inline(always)]
    fn color<const MODE: u32>(&self, scan: &GbeScan, gamma: &Gamma, word: u32) -> Option<u32> {
        let pixel = (word >> self.shift) & self.mask;
        let color = match MODE {
            0 => color_map_clean(scan, self.cm << 8 | (pixel & 255))?,
            1 => color_map_clean(scan, pixel & 4095)?,
            mode => {
                let (r, g, b) = match mode {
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
                if self.cm != 0 {
                    let red = color_map_clean(scan, self.cm << 8 | r)? & 0xff0000;
                    let green = color_map_clean(scan, self.cm << 8 | g)? & 0x00ff00;
                    let blue = color_map_clean(scan, self.cm << 8 | b)? & 0x0000ff;
                    red | green | blue
                } else {
                    r << 16 | g << 8 | b
                }
            }
        };
        if self.bypass {
            Some(color)
        } else {
            gamma.apply(color)
        }
    }
}

/// Colour the first dots of `out` from big-endian `BPP`-byte words; the
/// number done, which stops short at the first dot that is not clean.
#[inline(always)]
fn colors<const BPP: usize, const MODE: u32>(
    plan: &Plan,
    scan: &GbeScan,
    gamma: &Gamma,
    words: &[u8],
    out: &mut [u32],
) -> usize {
    for (i, (bytes, dot)) in words.chunks_exact(BPP).zip(out.iter_mut()).enumerate() {
        let word = match BPP {
            1 => u32::from(bytes[0]),
            2 => u32::from(u16::from_be_bytes([bytes[0], bytes[1]])),
            _ => u32::from_be_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]),
        };
        match plan.color::<MODE>(scan, gamma, word) {
            Some(color) => *dot = color,
            None => return i,
        }
    }
    out.len()
}

impl Plan {
    /// `color` for a mode known only at run time.
    fn color_of(&self, scan: &GbeScan, gamma: &Gamma, word: u32) -> Option<u32> {
        match self.mode {
            0 => self.color::<0>(scan, gamma, word),
            1 => self.color::<1>(scan, gamma, word),
            2 => self.color::<2>(scan, gamma, word),
            3 => self.color::<3>(scan, gamma, word),
            4 => self.color::<4>(scan, gamma, word),
            _ => self.color::<5>(scan, gamma, word),
        }
    }
}

/// `colors` for a word size and a mode known only at run time.
fn colors_of(
    plan: &Plan,
    scan: &GbeScan,
    gamma: &Gamma,
    bpp: usize,
    words: &[u8],
    out: &mut [u32],
) -> usize {
    macro_rules! by_mode {
        ($bpp:literal) => {
            match plan.mode {
                0 => colors::<$bpp, 0>(plan, scan, gamma, words, out),
                1 => colors::<$bpp, 1>(plan, scan, gamma, words, out),
                2 => colors::<$bpp, 2>(plan, scan, gamma, words, out),
                3 => colors::<$bpp, 3>(plan, scan, gamma, words, out),
                4 => colors::<$bpp, 4>(plan, scan, gamma, words, out),
                _ => colors::<$bpp, 5>(plan, scan, gamma, words, out),
            }
        };
    }
    match bpp {
        1 => by_mode!(1),
        2 => by_mode!(2),
        _ => by_mode!(4),
    }
}

impl Row {
    /// The per-dot code of `resolve_row`, unchanged.
    fn dot(&mut self, scan: &mut GbeScan, env: &mut dyn Env, y: u32, x: u32) -> u32 {
        let xp = self.xp;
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
        let color = if self.producer >= 3 && px < self.producer && self.py < self.ph {
            let stream = u64::from(self.py) * u64::from(self.producer) + u64::from(px);
            let normal = plane_pixel(scan, env, 0, stream, &mut self.cache[0]);
            let overlay = plane_pixel(scan, env, 1, stream, &mut self.cache[1]);
            let id = display_id(scan, env, &mut self.did, rx, self.ry);
            let color = normal_color(scan, env, normal, id);
            if overlay != 0 {
                let mapped = color_map(scan, env, 4352 + overlay);
                gamma_map(scan, env, mapped)
            } else {
                color
            }
        } else {
            let id = display_id(scan, env, &mut self.did, rx, self.ry);
            normal_color(scan, env, 0, id)
        };
        cursor_color(scan, env, x, y, color)
    }

    /// What `plane_pixel` returns for the dots from `stream`, or None if it would log or
    /// latch; narrows `left` to the dots that share it. A tile miss is read here.
    fn source(
        &mut self,
        scan: &mut GbeScan,
        env: &mut dyn Env,
        plane: usize,
        stream: u64,
        left: &mut usize,
    ) -> Option<Source> {
        let shape = if plane != 0 { scan.ovr[0] } else { scan.frm[0] };
        let ctl = if plane != 0 { scan.ovr[1] } else { scan.frm[2] };
        let depth = if plane != 0 { 0 } else { (shape >> 13) & 3 };
        let bpp = 1u32 << depth;
        let width = (((shape >> 5) & 255) * 512 + (shape & 31) * 32) / bpp;
        let tiles = u64::from(((shape >> 5) & 255) + u32::from(shape & 31 != 0));

        if plane_held(scan, plane) || ctl & 1 == 0 || scan.plane_fault[plane] != 0 {
            return Some(Source::Zero);
        }
        if scan.list_count[plane] == 0 {
            return Some(Source::Zero);
        }
        if width == 0 || depth == 3 {
            return None;
        }
        let per_tile = u64::from(512 / bpp);
        let x = stream % u64::from(width);
        let y = stream / u64::from(width);
        let index = (y / 128) * tiles + x / per_tile;
        if y >= u64::from(scan.frm[1] >> 16) || index >= u64::from(scan.list_count[plane]) {
            return None;
        }
        let entry = *scan.lists[plane].get(index as usize)?;
        let end = u64::from(width).min((x / per_tile + 1) * per_tile);
        *left = (*left).min(usize::try_from(end - x).ok()?);
        if entry == 0 {
            return Some(Source::Zero);
        }
        let addr = (u64::from(entry) << 16) + (y % 128) * 512;
        let cache = &mut self.cache[plane];
        if !cache.valid || cache.address != addr {
            if !env.read(addr, &mut cache.bytes) {
                scan.plane_fault[plane] = 1;
                return None;
            }
            cache.address = addr;
            cache.valid = true;
        }
        Some(Source::Cached {
            at: ((x % per_tile) * u64::from(bpp)) as usize,
            bpp: bpp as usize,
        })
    }

    /// Fill the dots from `x0` that `dot` would resolve with no log, latch or
    /// lookup, and return how many; zero if the dot at `x0` is not one.
    fn span(
        &mut self,
        scan: &mut GbeScan,
        env: &mut dyn Env,
        cursor: Option<(i32, i32)>,
        y: u32,
        x0: usize,
        dst: &mut [u32],
    ) -> usize {
        let xp = self.xp;
        let rx = (lo(scan.vt[15]) + x0 as u32) % xp;
        let px = distance(rx, (hi(scan.vt[13]) + 19) % xp, xp);
        let visible = self.producer >= 3 && self.py < self.ph && px < self.producer;
        let mut left = (dst.len() - x0).min((xp - px) as usize);
        let did = scan.fetched_did & (1 << 16) != 0 && scan.did_fault == 0;
        let dd = distance(rx, lo(scan.vt[17]), xp);
        let dx = dd as i32 - 20;
        let mut sources = None;

        if did && (xp <= 20 || !(0..=2047).contains(&dx) || !(0..=2047).contains(&self.did_y)) {
            return 0;
        }
        if visible {
            // The order of `dot`: both planes, then the window ID.
            let stream = u64::from(self.py) * u64::from(self.producer) + u64::from(px);
            left = left.min((self.producer - px) as usize);
            let Some(normal) = self.source(scan, env, 0, stream, &mut left) else {
                return 0;
            };
            let Some(overlay) = self.source(scan, env, 1, stream, &mut left) else {
                return 0;
            };
            sources = Some((normal, overlay));
        }
        let mut id = 0;
        if did {
            if !self
                .did
                .run
                .is_some_and(|(first, last, _)| (first..=last).contains(&dx))
            {
                display_id(scan, env, &mut self.did, rx, self.ry);
            }
            let Some((first, last, run_id)) = self.did.run else {
                return 0;
            };
            if !(first..=last).contains(&dx) {
                return 0;
            }
            id = run_id;
            #[cfg(test)]
            let last = last + i32::from(mutant(4));
            let run_left = (last - dx + 1) as usize;
            left = left.min(run_left).min((xp - dd) as usize);
        }
        let Some(plan) = Plan::new(scan, id) else {
            return 0;
        };
        let over = matches!(sources, Some((_, Source::Cached { .. })));
        if self.lut.is_none() && (!plan.bypass || over) {
            self.lut = Lut::build(scan);
        }
        let gamma = Gamma {
            scan,
            lut: self.lut.as_deref(),
        };
        let out = &mut dst[x0..x0 + left];
        let done = match sources {
            Some((normal, overlay)) => self.fill(scan, &plan, &gamma, normal, overlay, out),
            None => match plan.color_of(scan, &gamma, 0) {
                Some(color) => {
                    out.fill(color);
                    left
                }
                None => 0,
            },
        };
        let out = &mut out[..done];
        apply_cursor(scan, cursor, y, x0, out);
        done
    }

    /// Colour the dots of a visible span; stops at the first one that is not clean.
    fn fill(
        &self,
        scan: &GbeScan,
        plan: &Plan,
        gamma: &Gamma,
        normal: Source,
        overlay: Source,
        out: &mut [u32],
    ) -> usize {
        let done = match normal {
            Source::Zero => match plan.color_of(scan, gamma, 0) {
                Some(color) => {
                    out.fill(color);
                    out.len()
                }
                None => 0,
            },
            Source::Cached { at, bpp } => {
                let words = &self.cache[0].bytes[at..at + out.len() * bpp];
                colors_of(plan, scan, gamma, bpp, words, out)
            }
        };
        let Source::Cached { at, .. } = overlay else {
            return done;
        };
        // Overlay words are bytes; nearly all of them are zero.
        let bytes = &self.cache[1].bytes[at..at + done];
        let mut i = 0;
        while i < done {
            if i + 8 <= done && bytes[i..i + 8] == [0; 8] {
                i += 8;
                continue;
            }
            if bytes[i] != 0 {
                match color_map_clean(scan, 4352 + u32::from(bytes[i])).and_then(|m| gamma.apply(m))
                {
                    Some(color) => out[i] = color,
                    None => return i,
                }
            }
            i += 1;
        }
        done
    }
}

/// `cursor_color` over a filled span, given the cursor position found once for the row.
fn apply_cursor(scan: &GbeScan, cursor: Option<(i32, i32)>, y: u32, x0: usize, out: &mut [u32]) {
    let Some((cx, cy)) = cursor else {
        return;
    };
    let y = y as i32;
    #[cfg(test)]
    let cx = cx + i32::from(mutant(3));
    // Index of the glyph's or crosshair's first dot within the span.
    let first = i64::from(cx) - x0 as i64;
    let size = out.len() as i64;
    let clip = |len: i64| {
        let from = first.max(0);
        let to = (first + len).min(size);
        if to > from {
            from as usize..to as usize
        } else {
            0..0
        }
    };

    if scan.crs[1] & 2 != 0 {
        let color = scan.crs[2] >> 8;
        if y == cy {
            out.fill(color);
        } else {
            out[clip(1)].fill(color);
        }
        return;
    }
    let gy = y - cy;
    if !(0..32).contains(&gy) {
        return;
    }
    let range = clip(32);
    let skip = range.start as i64 - first;
    for (gx, dot) in (skip..).zip(&mut out[range]) {
        let index =
            scan.glyph[(gy * 2 + gx as i32 / 16) as usize] >> (30 - (gx as i32 % 16) * 2) & 3;
        if index != 0 {
            *dot = scan.crs[index as usize + 1] >> 8;
        }
    }
}

/// Resolve display row `y` into `dst`, one word per dot: `resolve_row`, faster.
pub fn resolve_row_spans(
    scan: &mut GbeScan,
    env: &mut dyn Env,
    y: u32,
    clocked: bool,
    dst: &mut [u32],
) {
    let (xp, yp) = (lo(scan.vt[1]), hi(scan.vt[1]));
    let mut producer = interval(scan, env, 13, hi(scan.vt[13]), lo(scan.vt[13]), xp);
    let ph = interval(scan, env, 14, hi(scan.vt[14]), lo(scan.vt[14]), yp);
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

    if !clocked {
        dst.fill(0);
        return;
    }
    if producer != 0 && producer + 2 <= xp {
        producer += 2;
    } else {
        producer = 0;
    }
    let did_y = if yp != 0 {
        (sext12(scan.vt[17]) + distance(ry, hi(scan.vt[4]), yp) as i32 + 1) & 4095
    } else {
        0
    };
    let mut row = Row {
        xp,
        producer,
        ph,
        py,
        ry,
        did_y,
        cache: [PlaneRow::EMPTY, PlaneRow::EMPTY],
        did: DidRow::default(),
        lut: None,
    };
    // A cursor with no position logs on every dot, so that row stays per dot.
    let cursor = if scan.crs[1] & 1 != 0 {
        cursor_position(scan)
    } else {
        None
    };
    let bulk = xp != 0 && yp != 0 && (scan.crs[1] & 1 == 0 || cursor.is_some());
    let mut x = 0;
    // A dot the span code refuses usually has neighbours it refuses too, so
    // each refusal doubles the wait before it tries again.
    let (mut retry, mut wait) = (0, 1);

    while x < dst.len() {
        if bulk && x >= retry {
            let n = row.span(scan, env, cursor, y, x, dst);
            #[cfg(test)]
            BULK_DOTS.with(|c| c.set(c.get() + n));
            if n != 0 {
                x += n;
                wait = 1;
                continue;
            }
            retry = x + wait;
            wait = (wait * 2).min(128);
        }
        dst[x] = row.dot(scan, env, y, x as u32);
        x += 1;
    }
}

#[cfg(test)]
mod tests;
