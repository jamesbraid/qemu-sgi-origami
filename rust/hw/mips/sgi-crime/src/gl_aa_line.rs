// SPDX-License-Identifier: BSD-3-Clause

//! CRIME anti-aliased GL lines: state words, per-pixel area and coverage fragments.
//! Plain f64 arithmetic gives the bits the C softfloat did. Register names follow crime 5008c3d.

use std::cell::Cell;

use crate::color::WORDS;
use crate::gl_line::{Fragment, Line, MAX_FRAGMENTS};
use crate::mte::try_push;
use crate::render::WINOFFSET_DST;

const AA: usize = 0x190 / 4;
const COVERAGE: usize = 0x194 / 4;
/// Scale of the line's fixed-point plane coordinates.
const SCALE: i64 = 1 << 20;

/// The caps `p` and `q` (lower first, `SCALE` units), the reduced direction `(u, v)`
/// and its length, and the slope and offset that find the pixels near the line.
#[derive(Default)]
pub(crate) struct Aa {
    p: [i64; 2],
    q: [i64; 2],
    u: i64,
    v: i64,
    j14: i64,
    k0: i64,
    slope: i64,
    normal: f64,
}

fn product(a: i64, b: i64) -> i128 {
    i128::from(a) * i128::from(b)
}

/// `value` as a 64-bit constant, if it fits the 54 bits the arithmetic allows.
fn constant(value: i128) -> Option<i64> {
    (value > -(1 << 54) && value < (1 << 54)).then_some(value as i64)
}

fn floor(value: i64, divisor: i64) -> i64 {
    value.div_euclid(divisor)
}

fn gcd(mut a: u64, mut b: u64) -> u64 {
    while b != 0 {
        (a, b) = (b, a % b);
    }
    a
}

impl Line {
    /// The anti-aliased state of this line, or `None` if the words or the
    /// geometry are outside what the engine models.
    pub(crate) fn aa(&self, p: &[u64; WORDS]) -> Option<Aa> {
        let (aa, cov) = (p[AA] as u32, p[COVERAGE] as u32);
        let slope = i64::from((aa >> 16) as i16);
        let (cs, ce) = (i64::from((cov >> 8) & 127), i64::from(cov & 127));

        if !(-16384..=16384).contains(&slope)
            || cov & !0x7f7f != 0
            || !(1..=64).contains(&ce)
            || !(1..=64).contains(&cs)
        {
            return None;
        }
        if self.empty() {
            return Some(Aa {
                slope,
                ..Aa::default()
            });
        }
        let major = usize::from(!self.xmajor());
        let minor = 1 - major;
        let (a, b) = (self.vertex[0][major], self.vertex[1][major]);
        let d = if b > a { 1 } else { -1 };
        let origin = i64::from((p[WINOFFSET_DST] >> if minor == 1 { 0 } else { 16 }) as i16);
        let k0 = d * floor(d * a + 32, 64);
        let k1 = d * (-floor(-(d * b + 32), 64) - 1);
        let start = 64 * k0 + d * (32 - cs);
        let end = 64 * k1 + d * (ce - 32);

        if d * (end - start) <= 0 {
            return None;
        }
        let reference = self.vertex[0][minor] * 16384 + slope * (64 * k0 - a);
        let low = i64::from(aa & 0xffff);
        let base = 64 * (low + 16384 * origin);
        let mut k = floor(reference - base, 4_194_304);
        let remainder = reference - base - k * 4_194_304;

        k += i64::from(remainder * 2 > 4_194_304);
        let j14 = low + 16384 * origin + 65536 * k;
        let (mut cap_p, mut cap_q) = ([0i64; 2], [0i64; 2]);

        cap_p[major] = 16384 * start;
        cap_q[major] = 16384 * end;
        cap_p[minor] = 64 * j14 + slope * (start - 64 * k0);
        cap_q[minor] = 64 * j14 + slope * (end - 64 * k0);
        if (0..2).any(|axis| cap_p[axis].abs() >= 1 << 38 || cap_q[axis].abs() >= 1 << 38) {
            return None;
        }
        if cap_p[0] > cap_q[0] || (cap_p[0] == cap_q[0] && cap_p[1] > cap_q[1]) {
            std::mem::swap(&mut cap_p, &mut cap_q);
        }
        let delta = [cap_q[0] - cap_p[0], cap_q[1] - cap_p[1]];
        let divisor = gcd(delta[0].unsigned_abs(), delta[1].unsigned_abs()) as i64;
        let (u, v) = (delta[0] / divisor, delta[1] / divisor);
        let r = constant(product(u, u) + product(v, v))?;

        if u.abs() > 16384 || v.abs() > 16384 || r <= 0 || r > 1 << 29 {
            return None;
        }
        Some(Aa {
            p: cap_p,
            q: cap_q,
            u,
            v,
            j14,
            k0,
            slope,
            normal: (r as f64).sqrt(),
        })
    }

    /// The part of pixel `(x, y)`'s square the line covers, from 0 to 1;
    /// `None` if the arithmetic leaves its range.
    pub(crate) fn area(&self, aa: &Aa, x: i32, y: i32) -> Option<f64> {
        if self.empty() {
            return Some(0.0);
        }
        if !(-(1 << 18) + 1..1 << 18).contains(&x) || !(-(1 << 18) + 1..1 << 18).contains(&y) {
            return None;
        }
        let (mut a, mut b) = ([0i64; 2], [0i64; 2]);

        for (axis, at) in [x, y].into_iter().enumerate() {
            let center = i64::from(at) * SCALE;

            (a[axis], b[axis]) = (aa.p[axis] - center, aa.q[axis] - center);
            if a[axis].abs() >= 1 << 39 || b[axis].abs() >= 1 << 39 {
                return None;
            }
        }
        let (u, v) = (aa.u, aa.v);
        let ia = product(u, a[0]) + product(v, a[1]);
        let ib = product(u, b[0]) + product(v, b[1]);
        let ih = product(u, a[1]) - product(v, a[0]);
        let (ka, kb, h) = (constant(ia)?, constant(ib)?, constant(ih)?);
        let (skip_a, empty_a) = cap(ia, u, v);

        if empty_a {
            return Some(0.0);
        }
        let (skip_b, empty_b) = cap(-ib, -u, -v);

        if empty_b {
            return Some(0.0);
        }
        let scale = |k: i64| k as f64 * (1.0 / SCALE as f64);
        let fpu = Fpu::default();
        let (fu, fv) = (u as f64, v as f64);
        let (fa, fb, fh) = (scale(ka), scale(kb), scale(h));
        let planes = [
            Plane::new(fu, fv, -fa, skip_a),
            Plane::new(-fu, -fv, fb, skip_b),
            Plane::new(fv, -fu, fpu.add(aa.normal, fh), false),
            Plane::new(-fv, fu, fpu.sub(aa.normal, fh), false),
        ];
        let mut polygon = [Point::default(); 12];
        let mut count = 4;

        polygon[..4].copy_from_slice(&[
            Point { x: -0.5, y: -0.5 },
            Point { x: 0.5, y: -0.5 },
            Point { x: 0.5, y: 0.5 },
            Point { x: -0.5, y: 0.5 },
        ]);
        for plane in &planes {
            if count == 0 {
                break;
            }
            let mut next = [Point::default(); 12];
            let mut n = 0;
            let mut previous = polygon[count - 1];
            let mut fp = fpu.evaluate(plane, previous);
            let mut previous_inside = 0.0 <= fp;

            if plane.skip {
                continue;
            }
            for &current in &polygon[..count] {
                let fc = fpu.evaluate(plane, current);
                let inside = 0.0 <= fc;

                if previous_inside != inside {
                    let t = fpu.div(fp, fpu.sub(fp, fc));
                    let (dx, dy) = (
                        fpu.sub(current.x, previous.x),
                        fpu.sub(current.y, previous.y),
                    );

                    if n >= next.len() {
                        return None;
                    }
                    next[n] = Point {
                        x: fpu.add(previous.x, fpu.mul(t, dx)),
                        y: fpu.add(previous.y, fpu.mul(t, dy)),
                    };
                    n += 1;
                }
                if inside {
                    if n >= next.len() {
                        return None;
                    }
                    next[n] = current;
                    n += 1;
                }
                (previous, fp, previous_inside) = (current, fc, inside);
            }
            polygon = next;
            count = n;
        }
        let mut total = 0.0;

        for i in 1..count.saturating_sub(1) {
            let (ax, ay) = (
                fpu.sub(polygon[i].x, polygon[0].x),
                fpu.sub(polygon[i].y, polygon[0].y),
            );
            let (bx, by) = (
                fpu.sub(polygon[i + 1].x, polygon[0].x),
                fpu.sub(polygon[i + 1].y, polygon[0].y),
            );
            let cross = fpu.sub(fpu.mul(ax, by), fpu.mul(ay, bx));

            total = fpu.add(total, cross.abs());
        }
        total = fpu.div(total, 2.0);
        if fpu.bad.get() || !total.is_finite() {
            return None;
        }
        Some(total.clamp(0.0, 1.0))
    }

    /// The line's pixels in drawing order, colour scaled by coverage. `None` if a
    /// pixel's arithmetic leaves its range or memory runs out.
    pub(crate) fn aa_fragments(&self, p: &[u64; WORDS], aa: &Aa) -> Option<Vec<Fragment>> {
        let mut out = Vec::new();

        if self.empty() {
            return Some(out);
        }
        let major = usize::from(!self.xmajor());
        let (low, high) = (aa.p[major].min(aa.q[major]), aa.p[major].max(aa.q[major]));
        let (first, last) = (floor(low, SCALE) as i32 - 2, floor(high, SCALE) as i32 + 2);

        for m in first..=last {
            let center = floor(aa.j14 + aa.slope * (i64::from(m) - aa.k0), 16384) as i32;

            // The normal band and the pixel square fit this minor range.
            for n in center - 4..=center + 4 {
                let (x, y) = if self.xmajor() { (m, n) } else { (n, m) };
                let area = self.area(aa, x, y)?;

                if 0.0 < area {
                    let coverage = ((area * 256.0) as u32).min(255);
                    let color = self.color(p, x, y, Some(coverage))?;

                    if (0..2048).contains(&x) && (0..2048).contains(&y) {
                        if out.len() >= MAX_FRAGMENTS {
                            return None;
                        }
                        try_push(
                            &mut out,
                            Fragment {
                                x,
                                y,
                                color,
                                depth: 0,
                            },
                        )?;
                    }
                }
            }
        }
        Some(out)
    }
}

/// Whether every corner of the pixel square is on or inside the plane (`skip`),
/// and whether every one is on or outside it (`empty`).
fn cap(constant: i128, u: i64, v: i64) -> (bool, bool) {
    let corners = [(-1, -1), (1, -1), (-1, 1), (1, 1)]
        .map(|(sx, sy)| product(u, sx * SCALE / 2) + product(v, sy * SCALE / 2) - constant);
    let low = corners.into_iter().min().unwrap_or(0);
    let high = corners.into_iter().max().unwrap_or(0);

    (low >= 0, high <= 0)
}

#[derive(Clone, Copy, Default)]
struct Point {
    x: f64,
    y: f64,
}

struct Plane {
    x: f64,
    y: f64,
    constant: f64,
    skip: bool,
}

impl Plane {
    fn new(x: f64, y: f64, constant: f64, skip: bool) -> Self {
        Self {
            x,
            y,
            constant,
            skip,
        }
    }
}

/// binary64 arithmetic that remembers a result that is not finite, as the C
/// engine's accumulated invalid, divide-by-zero and overflow flags did.
#[derive(Default)]
struct Fpu {
    bad: Cell<bool>,
}

impl Fpu {
    fn check(&self, v: f64) -> f64 {
        self.bad.set(self.bad.get() | !v.is_finite());
        v
    }

    fn add(&self, a: f64, b: f64) -> f64 {
        self.check(a + b)
    }

    fn sub(&self, a: f64, b: f64) -> f64 {
        self.check(a - b)
    }

    fn mul(&self, a: f64, b: f64) -> f64 {
        self.check(a * b)
    }

    fn div(&self, a: f64, b: f64) -> f64 {
        self.check(a / b)
    }

    /// The plane's value at `p`, `(x a + y b) + c`, each step rounded.
    fn evaluate(&self, plane: &Plane, p: Point) -> f64 {
        let (a, b) = (self.mul(plane.x, p.x), self.mul(plane.y, p.y));
        let sum = self.add(a, b);

        self.add(sum, plane.constant)
    }
}

/// The area bits of the line `parameter` describes at pixel `(x, y)`; false if
/// it describes none or the area is out of range.
///
/// # Safety
/// `parameter` points to 128 words and `bits` is writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_aa_line_area(
    parameter: *const u64,
    x: i32,
    y: i32,
    bits: *mut u64,
) -> bool {
    // SAFETY: guaranteed by the caller.
    let p = unsafe { &*parameter.cast::<[u64; WORDS]>() };
    let primitive = p[crate::render::PRIMITIVE] as u32;
    let draw = p[crate::color::DRAWMODE] as u32;
    let area =
        (primitive >> 24 == 1 && primitive & 0x00f8_0000 == 0 && draw & 0x40_1000 == 0x40_1000)
            .then(|| Line::new(p))
            .flatten()
            .and_then(|line| {
                let aa = line.aa(p)?;

                line.area(&aa, x, y)
            });

    area.is_some_and(|area| {
        // SAFETY: as above.
        unsafe {
            *bits = area.to_bits();
        }
        true
    })
}

#[cfg(test)]
mod tests {
    use std::hint::black_box;

    use super::*;

    #[test]
    fn a_result_that_is_not_finite_is_remembered() {
        let cases: [fn(&Fpu) -> f64; 4] = [
            |f| f.mul(black_box(f64::MAX), 2.0),
            |f| f.add(black_box(f64::MAX), f64::MAX),
            |f| f.div(black_box(1.0), 0.0),
            |f| f.sub(black_box(f64::INFINITY), f64::INFINITY),
        ];

        for case in cases {
            let fpu = Fpu::default();

            case(&fpu);
            assert!(fpu.bad.get());
        }
    }

    #[test]
    fn denormals_are_kept_and_do_not_count_as_a_flag() {
        let fpu = Fpu::default();
        let half = fpu.mul(black_box(f64::MIN_POSITIVE), 0.5);

        assert_eq!(half.to_bits(), 1 << 51);
        assert_eq!(fpu.div(half, 2.0).to_bits(), 1 << 50);
        assert!(!fpu.bad.get());
    }

    #[test]
    fn arithmetic_rounds_to_nearest_even() {
        let one = black_box(1.0);
        let ulp = f64::EPSILON;

        assert_eq!(one + ulp / 2.0, 1.0);
        assert_eq!((one + ulp) + ulp / 2.0, 1.0 + 2.0 * ulp);
        assert_eq!(black_box((1i64 << 53) + 1) as f64 as i64, 1 << 53);
        assert_eq!(black_box((1i64 << 53) + 3) as f64 as i64, (1 << 53) + 4);
    }

    /// Words for a line from `from` to `to` (64ths of a pixel), the slope
    /// that follows its shape, an offset and a coverage word.
    fn words(from: [i64; 2], to: [i64; 2], offset: u64, coverage: u64) -> [u64; WORDS] {
        let mut p = [0u64; WORDS];
        let (along, across) = if (to[0] - from[0]).abs() >= (to[1] - from[1]).abs() {
            (to[0] - from[0], to[1] - from[1])
        } else {
            (to[1] - from[1], to[0] - from[0])
        };
        let slope = if along == 0 {
            0
        } else {
            across * 16384 / along
        };

        p[crate::render::PRIMITIVE] = 1 << 24 | 32;
        p[crate::color::DRAWMODE] = 0x40_1000;
        for (i, v) in [from[0], from[1], to[0], to[1]].into_iter().enumerate() {
            p[crate::gl_transfer::VERTEX_GL + i] = v as u64;
        }
        p[AA] = (u64::from(slope as u16) << 16) | offset;
        p[COVERAGE] = coverage;
        p
    }

    fn area_at(p: &[u64; WORDS], x: i32, y: i32) -> Option<f64> {
        let line = Line::new(p)?;

        line.area(&line.aa(p)?, x, y)
    }

    #[test]
    fn an_offset_halfway_between_two_lines_takes_the_lower() {
        // Row 0 with offset 0x8000 is 2 rows above row 0 or 2 below, exactly.
        let p = words([64, 0], [576, 0], 0x8000, 0x2020);

        assert_eq!(area_at(&p, 5, -2), Some(1.0));
        assert_eq!(area_at(&p, 5, 2), Some(0.0));
    }

    #[test]
    fn a_short_vertical_line_going_up_cuts_the_caps_in_the_c_engines_order() {
        // Found by the differential: the two caps cut one pixel, and the
        // last bit of the area depends on which is cut first.
        let p = words([0x7c0, 0x700], [0x7c0, 0x6fd], 0x3018, 0x311f);

        assert_eq!(
            area_at(&p, 34, 28).map(f64::to_bits),
            Some(0x3fb0_1800_0000_0000)
        );
    }

    #[test]
    fn caps_that_meet_leave_no_line() {
        // A line inside one pixel with both caps at the pixel's middle.
        let meet = words([64, 256], [72, 256], 0, 0x2020);

        assert!(area_at(&meet, 1, 4).is_none());
        // One unit longer and it is a line.
        let line = words([64, 256], [72, 256], 0, 0x2120);

        assert!(area_at(&line, 1, 4).is_some());
    }

    /// The pixels `aa_fragments` visits are enough: the pixels just outside
    /// them never have any area, so the padding there is only the C engine's.
    #[test]
    fn nothing_is_covered_outside_the_pixels_the_walk_visits() {
        let mut seed = 0x2545_f491_4f6c_dd1d_u64;
        let mut next = |n: u64| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed % n
        };
        let mut covered = 0;

        for _ in 0..4000 {
            let from = [
                (20 * 64 + next(20 * 64)) as i64,
                (20 * 64 + next(20 * 64)) as i64,
            ];
            let (dx, dy) = (
                next(48 * 64) as i64 - 24 * 64,
                next(48 * 64) as i64 - 24 * 64,
            );
            let to = match next(4) {
                0 => [from[0] + dx, from[1]],
                1 => [from[0], from[1] + dy],
                _ => [from[0] + dx, from[1] + dy],
            };
            let offset = if next(2) == 0 {
                next(1 << 14)
            } else {
                next(1 << 16)
            };
            let coverage = (1 + next(64)) << 8 | (1 + next(64));
            let mut p = words(from, to, offset, coverage);

            if next(4) == 0 {
                p[AA] = (next(1 << 16) << 16) | offset;
            }
            let Some(line) = Line::new(&p) else { continue };
            let Some(aa) = line.aa(&p) else { continue };

            if line.empty() {
                continue;
            }
            let major = usize::from(!line.xmajor());
            let (low, high) = (aa.p[major].min(aa.q[major]), aa.p[major].max(aa.q[major]));
            let (first, last) = (floor(low, SCALE) as i32 - 2, floor(high, SCALE) as i32 + 2);

            for m in first - 4..=last + 4 {
                let center = floor(aa.j14 + aa.slope * (i64::from(m) - aa.k0), 16384) as i32;

                for n in center - 8..=center + 8 {
                    let (x, y) = if line.xmajor() { (m, n) } else { (n, m) };

                    if line.area(&aa, x, y).is_some_and(|a| a > 0.0) {
                        covered += 1;
                        assert!(first < m && m <= last && (n - center).abs() <= 3);
                    }
                }
            }
        }
        assert!(covered > 10_000);
    }

    #[test]
    fn only_pixels_on_the_screen_are_fragments() {
        // Runs along row 0 from x = -3 to 4 (the window origin is -3), so
        // the walk visits x < 0.
        let mut p = words([0, 0], [448, 0], 0, 0x2020);

        p[WINOFFSET_DST] = u64::from((-3i16) as u16) << 16;
        let line = Line::new(&p).unwrap();
        let fragments = line.aa_fragments(&p, &line.aa(&p).unwrap()).unwrap();

        assert!(fragments.len() > 4);
        assert!(fragments.iter().all(|f| f.x >= 0 && f.y >= 0));
    }

    #[test]
    fn a_constant_must_fit_54_bits() {
        assert_eq!(constant((1 << 54) - 1), Some((1 << 54) - 1));
        assert_eq!(constant(-(1 << 54) + 1), Some(-(1 << 54) + 1));
        assert_eq!(constant(1 << 54), None);
        assert_eq!(constant(-(1 << 54)), None);
    }
}
