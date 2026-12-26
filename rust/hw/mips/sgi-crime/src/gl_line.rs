// SPDX-License-Identifier: BSD-3-Clause

//! CRIME GL lines that are not anti-aliased: the fragments a line covers, in
//! drawing order, with colour and depth (major-axis walk, diamond-exit rule).

use crate::color::{DRAWMODE, WORDS};
use crate::gl_depth::Depth;
use crate::gl_native::{index_output, stepped_index, BAD_PRODUCER};
use crate::gl_transfer::gl_field;
use crate::mte::try_push;
use crate::render::{
    Refused, BUFMODE_DST, FG_COLOR, PRIMITIVE, STIPPLE_MODE, STIPPLE_PATTERN, WINOFFSET_DST,
};
use crate::two_d::PLAN_ALLOCATION;

const VERTEX: usize = 0x80 / 4;
const DRAW_SHADE: u32 = 1 << 16;
const DRAW_STIPPLE: u32 = 1 << 19;
const SHADE_START: usize = 0xe0 / 4;
const SHADE_DX: [usize; 4] = [0xf0 / 4, 0xf4 / 4, 0x100 / 4, 0x104 / 4];
const SHADE_DY: [usize; 4] = [0xf8 / 4, 0xfc / 4, 0x108 / 4, 0x10c / 4];
/// Coordinates and lengths a fragment's arithmetic admits.
const COORDINATE_LIMIT: i32 = 1 << 18;
/// The most fragments one line may produce: the framebuffer.
pub(crate) const MAX_FRAGMENTS: usize = 2048 * 2048;

/// One pixel of a line.
#[derive(Clone, Copy)]
pub(crate) struct Fragment {
    pub(crate) x: i32,
    pub(crate) y: i32,
    pub(crate) color: u32,
    pub(crate) depth: u32,
}

/// A line's end points in 64ths of a pixel, after the window origin.
pub(crate) struct Line {
    pub(crate) vertex: [[i64; 2]; 2],
    width: i64,
    xmajor: bool,
    empty: bool,
}

impl Line {
    /// `None` if a vertex field is outside the three encodings.
    pub(crate) fn new(p: &[u64; WORDS]) -> Option<Self> {
        let primitive = p[PRIMITIVE] as u32;
        let mut vertex = [[0i64; 2]; 2];

        for (v, point) in vertex.iter_mut().enumerate() {
            for (axis, coordinate) in point.iter_mut().enumerate() {
                let origin = (p[WINOFFSET_DST] >> if axis == 0 { 16 } else { 0 }) as i16;

                *coordinate = gl_field(p[VERTEX + 2 * v + axis])? + 64 * i64::from(origin);
            }
        }
        let (dx, dy) = (vertex[1][0] - vertex[0][0], vertex[1][1] - vertex[0][1]);

        Some(Self {
            vertex,
            width: i64::from(((primitive & 0xffff) + 16) / 32).max(1),
            xmajor: dx.abs() >= dy.abs(),
            empty: dx == 0 && dy == 0,
        })
    }

    pub(crate) fn empty(&self) -> bool {
        self.empty
    }

    pub(crate) fn xmajor(&self) -> bool {
        self.xmajor
    }

    /// Whether the pixel `(x, y)` is on the line: the line, shifted by the
    /// width, leaves the pixel's diamond (of half a pixel) on its way out.
    fn diamond(&self, x: i32, y: i32) -> bool {
        let rel = |v: [i64; 2]| {
            let (mut dx, mut dy) = (v[0] - 64 * i64::from(x), 64 * i64::from(y) - v[1]);

            if self.xmajor {
                dy -= 32 * (self.width - 1);
            } else {
                dx -= 32 * (self.width - 1);
            }
            (dx, dy)
        };
        let (a, b) = (rel(self.vertex[0]), rel(self.vertex[1]));
        // The parameter range of the line inside the diamond, as fractions
        // `[n0, n1, n2] / d` compared lexicographically.
        let mut lower = Bound { n: [0, 0, 0], d: 1 };
        let mut upper = Bound { n: [1, 0, 0], d: 1 };
        let mut final_inside = true;

        for plane in 0..4 {
            let sx: i64 = if plane & 1 != 0 { 1 } else { -1 };
            let sy: i64 = if plane & 2 != 0 { 1 } else { -1 };
            let da = sx * a.0 + sy * a.1;
            let db = sx * b.0 + sy * b.1;
            let mut bound = Bound {
                n: [32 - da, 64 * sx, 64 * sy],
                d: db - da,
            };

            final_inside &= 32 - db > 0 || (32 - db == 0 && sx > 0);
            if bound.d == 0 {
                if !(32 - da > 0 || (32 - da == 0 && sx > 0)) {
                    return false;
                }
                continue;
            }
            if bound.d < 0 {
                bound.d = -bound.d;
                bound.n = bound.n.map(|n| -n);
                if lower.compare(&bound) < 0 {
                    lower = bound;
                }
            } else if upper.compare(&bound) > 0 {
                upper = bound;
            }
        }
        !final_inside && lower.compare(&upper) < 0
    }

    /// The minor position of the line at major position `m`, floored; the width
    /// shifts the line, not the pixel, so wide lines widen the diamond's pixels.
    fn center(&self, m: i32) -> i32 {
        let (major, minor) = if self.xmajor { (0, 1) } else { (1, 0) };
        let a = self.vertex[0][major];
        let delta = self.vertex[1][major] - a;
        let minor_delta = self.vertex[1][minor] - self.vertex[0][minor];
        let minor_start =
            self.vertex[0][minor] + if self.xmajor { 32 } else { -32 } * (self.width - 1);
        let mut numerator = minor_start * delta + minor_delta * (64 * i64::from(m) - a);
        let mut denominator = delta * 64;

        if denominator < 0 {
            (numerator, denominator) = (-numerator, -denominator);
        }
        numerator.div_euclid(denominator) as i32
    }

    /// Call `emit(x, y, drawn)` for every candidate pixel in drawing order, stopping
    /// and returning false if it does; `drawn` is false where the stipple is off.
    fn walk(&self, p: &[u64; WORDS], mut emit: impl FnMut(i32, i32, bool) -> bool) -> bool {
        if self.empty {
            return true;
        }
        let major = usize::from(!self.xmajor);
        let (a, b) = (self.vertex[0][major], self.vertex[1][major]);
        let stipple = p[DRAWMODE] as u32 & DRAW_STIPPLE != 0;
        let mode = p[STIPPLE_MODE] as u32;
        let (start_bit, last_bit) = ((mode >> 24) & 31, (mode >> 16) & 31);
        let (mut bit, mut repeat, max_repeat) = (start_bit, (mode >> 8) & 255, mode & 255);
        let (first, last) = (
            (a.min(b).div_euclid(64) - 1) as i32,
            (a.max(b).div_euclid(64) + 1) as i32,
        );

        for k in 0..=last - first {
            let m = if b > a { first + k } else { last - k };
            let drawn = !stipple || p[STIPPLE_PATTERN] & (1 << (31 - bit)) != 0;
            let (mut lo, mut hi) = (i32::MAX, i32::MIN);

            let center = self.center(m);

            for n in center - 2..=center + 2 {
                let (x, y) = if self.xmajor { (m, n) } else { (n, m) };

                if !self.diamond(x, y) {
                    continue;
                }
                let width = self.width as i32;
                let (begin, end) = if self.xmajor {
                    (n - width + 1, n)
                } else {
                    (n, n + width - 1)
                };

                if lo != i32::MAX && begin > hi + 1 {
                    if !self.band(m, (lo, hi), drawn, &mut emit) {
                        return false;
                    }
                    lo = i32::MAX;
                }
                lo = lo.min(begin);
                hi = hi.max(end);
            }
            if lo != i32::MAX && !self.band(m, (lo, hi), drawn, &mut emit) {
                return false;
            }
            if lo != i32::MAX && stipple {
                if repeat < max_repeat {
                    repeat += 1;
                } else {
                    repeat = 0;
                    bit = if bit == last_bit { start_bit } else { bit + 1 };
                }
            }
        }
        true
    }

    /// The pixels of one band of the line at major position `m`, from the
    /// high minor end down for an x-major line and up otherwise.
    fn band(
        &self,
        m: i32,
        (first, last): (i32, i32),
        drawn: bool,
        emit: &mut impl FnMut(i32, i32, bool) -> bool,
    ) -> bool {
        for k in 0..=last - first {
            let n = if self.xmajor { last - k } else { first + k };
            let (x, y) = if self.xmajor { (m, n) } else { (n, m) };

            if !emit(x, y, drawn) {
                return false;
            }
        }
        true
    }

    /// The on-screen pixels the stipple leaves on, with colour and depth; skipped if
    /// any candidate is out of the arithmetic's range.
    pub(crate) fn fragments(
        &self,
        p: &[u64; WORDS],
        depth: &Depth,
    ) -> Result<Vec<Fragment>, Refused> {
        let mut out = Vec::new();
        let mut out_of_memory = false;

        let walked = self.walk(p, |x, y, drawn| {
            let Some(color) = self.color(p, x, y, None) else {
                return false;
            };
            let depth = depth.at_line(self.vertex[0], (x, y));

            if drawn && (0..2048).contains(&x) && (0..2048).contains(&y) {
                if out.len() >= MAX_FRAGMENTS {
                    return false;
                }
                out_of_memory = try_push(&mut out, Fragment { x, y, color, depth }).is_none();
                return !out_of_memory;
            }
            true
        });

        if out_of_memory {
            return Err(Refused::Fail(PLAN_ALLOCATION));
        }
        walked.then_some(out).ok_or(Refused::Skip(BAD_PRODUCER))
    }

    /// The colour of pixel `(x, y)`: the foreground, or the shade planes
    /// evaluated at it.
    pub(crate) fn color(
        &self,
        p: &[u64; WORDS],
        x: i32,
        y: i32,
        coverage: Option<(u32, u32)>,
    ) -> Option<u32> {
        if x <= -COORDINATE_LIMIT
            || x >= COORDINATE_LIMIT
            || y <= -COORDINATE_LIMIT
            || y >= COORDINATE_LIMIT
        {
            return None;
        }
        let mut color = p[FG_COLOR] as u32;

        // A colour index steps on the alpha planes alone, with no clamp.
        let index = index_output(p[BUFMODE_DST] as u32);

        if p[DRAWMODE] as u32 & DRAW_SHADE != 0 {
            let word = |w: usize| i64::from(((p[w] as u32) << 11) as i32 >> 11);

            color = 0;
            for k in if index.is_some() { 3..4 } else { 0..4 } {
                let n = 64 * word(SHADE_START + k)
                    + word(SHADE_DX[k]) * (64 * i64::from(x) - self.vertex[0][0])
                    + word(SHADE_DY[k]) * (64 * i64::from(y) - self.vertex[0][1]);
                let value = n.div_euclid(64);

                if !(-(1 << 20)..1 << 20).contains(&value) {
                    return None;
                }
                color |= match &index {
                    Some(o) => stepped_index(value, o),
                    None => (value.div_euclid(4096).clamp(0, 255) as u32) << (24 - 8 * k),
                };
            }
        }
        // Coverage, then the end's 64ths, scale the alpha byte alone; each truncates.
        Some(coverage.map_or(color, |(c, end)| {
            (color & 0xffff_ff00) | (((color & 255) * c / 255 * end) >> 6)
        }))
    }
}

/// A bound `n[0] + n[1] a + n[2] b` over `d`, in the order of the diamond's
/// own comparison.
struct Bound {
    n: [i64; 3],
    d: i64,
}

impl Bound {
    fn compare(&self, other: &Self) -> i32 {
        for i in 0..3 {
            let difference = self.n[i] * other.d - other.n[i] * self.d;

            if difference != 0 {
                return if difference > 0 { 1 } else { -1 };
            }
        }
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A line from `from` to `to` (64ths of a pixel) of `width` 32nds.
    fn line(from: [i64; 2], to: [i64; 2], width: i64) -> Line {
        Line {
            vertex: [from, to],
            width: width.max(1),
            xmajor: (to[0] - from[0]).abs() >= (to[1] - from[1]).abs(),
            empty: from == to,
        }
    }

    /// The pixels of column or row `m` that pass the diamond test, as
    /// offsets from the line's centre there, searching `reach` either way.
    fn accepted(l: &Line, m: i32, reach: i32) -> Vec<i32> {
        let center = l.center(m);

        (center - reach..=center + reach)
            .filter(|&n| {
                if l.xmajor {
                    l.diamond(m, n)
                } else {
                    l.diamond(n, m)
                }
            })
            .map(|n| n - center)
            .collect()
    }

    /// Lines of every slope, width and direction from a fixed sequence.
    fn lines() -> impl Iterator<Item = Line> {
        let mut state = 0x2545_f491_4f6c_dd1du64;
        let mut next = move |range: i64| {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            (state % range as u64) as i64
        };

        (0..40_000).map(move |i| {
            let reach = if i % 4 == 0 { 30 } else { 600 };
            let from = [next(4000) + 640, next(4000) + 640];
            let to = [
                from[0] + next(2 * reach) - reach,
                from[1] + next(2 * reach) - reach,
            ];

            line(from, to, 1 + next(260) * i64::from(i % 3 == 0) + next(40))
        })
    }

    #[test]
    fn the_walk_looks_at_no_more_pixels_than_the_line_can_cover() {
        // Five candidates and a range padded above the span cover the at most
        // three pixels the diamond test keeps; nothing below the span is needed.
        let mut padded_above = false;

        for l in lines().filter(|l| !l.empty) {
            let major = usize::from(!l.xmajor);
            let (a, b) = (l.vertex[0][major], l.vertex[1][major]);
            let (low, high) = (
                a.min(b).div_euclid(64) as i32,
                a.max(b).div_euclid(64) as i32,
            );

            for m in low - 3..=high + 3 {
                let found = accepted(&l, m, 4);

                assert!(found.iter().all(|n| (-1..=1).contains(n)), "{found:?}");
                if m < low || m > high + 1 {
                    assert!(found.is_empty(), "column {m} of {low}..{high}");
                }
                padded_above |= m == high + 1 && !found.is_empty();
            }
        }
        assert!(padded_above);
    }
}
