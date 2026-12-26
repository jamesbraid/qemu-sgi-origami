// SPDX-License-Identifier: BSD-3-Clause

//! CRIME anti-aliased GL lines: state words and coverage fragments.
//!
//! The coverage rule and table are ported from iris crates/sgi-crime-re
//! (re/pipe.rs, re/line.rs), Copyright (c) 2026, Dominik Behr, BSD-3-Clause,
//! who measured them on a real O2 (test/gltest/aatest.c): crime RE 95ff995.

use crate::color::WORDS;
use crate::gl_line::{Fragment, Line, MAX_FRAGMENTS};
use crate::gl_native::BAD_PRODUCER;
use crate::mte::try_push;
use crate::render::{Refused, WINOFFSET_DST};
use crate::two_d::PLAN_ALLOCATION;

const AA: usize = 0x190 / 4;
const COVERAGE: usize = 0x194 / 4;

/// Coverage by the top three bits of |slope| and the distance from the ideal
/// line in sixteenths of a pixel.
#[rustfmt::skip]
const TABLE: [[u32; 16]; 8] = [
    [198, 197, 193, 187, 179, 168, 156, 142, 127, 112, 97, 83, 70, 58, 47, 37],
    [198, 197, 193, 187, 179, 169, 157, 143, 128, 113, 99, 85, 71, 59, 48, 38],
    [198, 197, 194, 188, 180, 170, 158, 145, 131, 116, 102, 88, 74, 62, 51, 41],
    [198, 197, 194, 188, 181, 172, 160, 148, 134, 120, 106, 92, 79, 67, 55, 45],
    [198, 197, 194, 189, 182, 174, 163, 151, 139, 125, 111, 98, 85, 73, 62, 51],
    [198, 197, 195, 190, 184, 176, 167, 156, 144, 131, 118, 105, 93, 81, 70, 59],
    [198, 198, 195, 191, 186, 179, 170, 161, 150, 139, 127, 114, 102, 91, 80, 69],
    [198, 198, 196, 192, 188, 182, 174, 166, 157, 147, 136, 125, 114, 102, 92, 82],
];

/// The ideal line: its minor position `start` (1/16384 pixel) at the first
/// sample `first`, and the last sample `last` along the major axis.
#[derive(Default)]
pub(crate) struct Aa {
    slope: i64,
    start: i64,
    first: i64,
    last: i64,
    step: i64,
    ends: [u32; 2],
}

fn floor(value: i64, divisor: i64) -> i64 {
    value.div_euclid(divisor)
}

impl Line {
    /// The anti-aliased state of this line, or `None` if the words are
    /// outside what the engine models.
    pub(crate) fn aa(&self, p: &[u64; WORDS]) -> Option<Aa> {
        let (aa, cov) = (p[AA] as u32, p[COVERAGE] as u32);
        let slope = i64::from((aa >> 16) as i16);
        let ends = [(cov >> 8) & 127, cov & 127];

        if !(-16384..=16384).contains(&slope)
            || cov & !0x7f7f != 0
            || ends.iter().any(|end| !(1..=64).contains(end))
        {
            return None;
        }
        let major = usize::from(!self.xmajor());
        let minor = 1 - major;
        let (a, b) = (self.vertex[0][major], self.vertex[1][major]);
        let d = if b > a { 1 } else { -1 };
        let origin = i64::from((p[WINOFFSET_DST] >> if minor == 1 { 0 } else { 16 }) as i16);
        // The driver's samples: each end rounded along the direction of travel.
        let first = d * floor(d * a + 32, 64);
        let last = d * (-floor(-(d * b + 32), 64) - 1);
        // The start word gives the ideal line modulo four pixels.
        let reference = self.vertex[0][minor] * 16384 + slope * (64 * first - a);
        let low = i64::from(aa & 0xffff);
        let base = 64 * (low + 16384 * origin);
        let mut k = floor(reference - base, 4_194_304);

        k += i64::from((reference - base - k * 4_194_304) * 2 > 4_194_304);
        Some(Aa {
            slope,
            start: low + 16384 * origin + 65536 * k,
            first,
            last,
            step: d,
            ends,
        })
    }

    /// The line's pixels in drawing order, alpha scaled by coverage; skipped if
    /// a pixel's colour leaves its range.
    pub(crate) fn aa_fragments(&self, p: &[u64; WORDS], aa: &Aa) -> Result<Vec<Fragment>, Refused> {
        let mut out = Vec::new();
        let d = aa.step;

        // A line inside one sample's interval has its last behind its first.
        if self.empty() || d * (aa.last - aa.first) < 0 {
            return Ok(out);
        }
        let slope = aa.slope.unsigned_abs() as usize;
        let table = &TABLE[(slope >> 11).min(7)];

        for i in 0..=d * (aa.last - aa.first) {
            let m = aa.first + d * i;
            let ideal = aa.start + aa.slope * (m - aa.first);
            let mut end = 64;

            if m == aa.first {
                end = end * aa.ends[0] / 64;
            }
            if m == aa.last {
                end = end * aa.ends[1] / 64;
            }
            // Two short ends can truncate to nothing: draw no pixel.
            if end == 0 {
                continue;
            }
            for n in floor(ideal, 16384) - 1..=floor(ideal, 16384) + 2 {
                // The distance in sixteenths, rounded up; an exact one was not measured.
                let q = -floor(ideal - n * 16384, 1024);

                if !(-15..=16).contains(&q) {
                    continue;
                }
                let coverage = (table[q.unsigned_abs().min(15) as usize], end);
                let (x, y) = if self.xmajor() { (m, n) } else { (n, m) };
                let (Ok(x), Ok(y)) = (i32::try_from(x), i32::try_from(y)) else {
                    return Err(Refused::Skip(BAD_PRODUCER));
                };
                let color = self
                    .color(p, x, y, Some(coverage))
                    .ok_or(Refused::Skip(BAD_PRODUCER))?;

                if (0..2048).contains(&x) && (0..2048).contains(&y) {
                    if out.len() >= MAX_FRAGMENTS {
                        return Err(Refused::Skip(BAD_PRODUCER));
                    }
                    try_push(
                        &mut out,
                        Fragment {
                            x,
                            y,
                            color,
                            depth: 0,
                        },
                    )
                    .ok_or(Refused::Fail(PLAN_ALLOCATION))?;
                }
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_sloped_line_reads_its_slopes_row_of_the_table() {
        // (0, 4) to (8, 8), slope one half, white; half and quarter ends.
        let mut p = [0u64; WORDS];

        p[crate::render::PRIMITIVE] = 1 << 24 | 32;
        p[crate::color::DRAWMODE] = 0x40_1000;
        p[crate::render::FG_COLOR] = 0xffff_ffff;
        for (i, v) in [0, 4 * 64, 8 * 64, 8 * 64].into_iter().enumerate() {
            p[crate::gl_transfer::VERTEX_GL + i] = v;
        }
        p[AA] = 8192 << 16;
        p[COVERAGE] = 0x2010;
        let line = Line::new(&p).unwrap();
        let drawn = line.aa_fragments(&p, &line.aa(&p).unwrap()).unwrap();
        let column = |x| -> Vec<(i32, u32)> {
            let of_x = drawn.iter().filter(|f| f.x == x);

            of_x.map(|f| (f.y, f.color & 255)).collect()
        };

        assert_eq!(column(0), [(4, 99), (5, 25)]);
        assert_eq!(column(2), [(5, 198), (6, 51)]);
        assert_eq!(column(3), [(5, 139), (6, 139)]);
        assert_eq!(column(8), [(8, 49), (9, 12)]);
    }
}
