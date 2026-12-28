// SPDX-License-Identifier: BSD-3-Clause
//! Triangle and point setup and scan conversion. Screen coordinates are 28.4 fixed
//! point, a pixel is covered when its centre is, and a centre on a triangle's edge
//! belongs to the top and left edges. Interpolation is perspective-correct in
//! fp32 soft-float. *Approximation*: no public source gives the chip's
//! subpixel precision, tie rule (`SC_EDGERULE` is not read) or interpolation;
//! these are one fixed definition for the CPU and GPU paths alike.
//! No test distinguishes the 28.4 precision or the truncating interpolation from
//! alternatives: the coverage and colour tests use tolerances that both would meet.

use crate::convert::from_i64;
use crate::shader::float::{Format, FP32};

pub const F: Format = FP32;
pub const SUB: i64 = 16;
/// Fixed-point coordinates beyond this need clipping, which is not modelled.
pub const LIMIT: i64 = 1 << 24;

/// A vertex after the viewport transform.
#[derive(Clone, Debug)]
pub struct Vertex {
    pub x: i64,
    pub y: i64,
    pub z: u32,
    /// 1/w as an fp32 word.
    pub inv_w: u32,
    /// The rasterizer input packet: colours then texture components, fp32.
    pub packet: Vec<u32>,
}

/// What `Triangle::next` yields for one covered pixel.
pub struct Sample {
    pub x: i32,
    pub y: i32,
    pub z: u32,
    pub packet: Vec<u32>,
    /// Whether the triangle faces the viewer.
    pub front: bool,
    /// The packet one pixel across and one down, extrapolated by the same planes; empty unless
    /// the triangle was asked for them (mipmapped lookups measure the level of detail with them).
    pub dx: Vec<u32>,
    pub dy: Vec<u32>,
}

fn edge(a: (i64, i64), b: (i64, i64), p: (i64, i64)) -> i64 {
    (b.0 - a.0) * (p.1 - a.1) - (b.1 - a.1) * (p.0 - a.0)
}

/// Twice the signed area: positive when counter-clockwise on a y-up screen.
pub fn area(v: &[Vertex; 3]) -> i64 {
    edge((v[0].x, v[0].y), (v[1].x, v[1].y), (v[2].x, v[2].y))
}

fn top_left(a: (i64, i64), b: (i64, i64)) -> bool {
    let (dx, dy) = (b.0 - a.0, b.1 - a.1);
    (dy == 0 && dx > 0) || dy < 0
}

pub struct Triangle {
    v: [Vertex; 3],
    inc: [bool; 3],
    inv_area: u32,
    x0: i32,
    x1: i32,
    y1: i32,
    x: i32,
    y: i32,
    /// Set by the caller, which knows the winding convention; copied to each sample.
    pub front: bool,
    /// Set by the caller to have each sample carry its neighbours' packets.
    pub deriv: bool,
}

impl Triangle {
    /// `clip` is the inclusive pixel box to keep; None when nothing of the
    /// triangle can show or it has no area.
    pub fn new(mut v: [Vertex; 3], clip: (i32, i32, i32, i32)) -> Option<Triangle> {
        let a = area(&v);
        if a == 0 {
            return None;
        }
        if a < 0 {
            v.swap(1, 2);
        }
        let a = a.abs();
        let xs = v.iter().map(|p| p.x);
        let ys = v.iter().map(|p| p.y);
        // Pixel n is a candidate when its centre n + 1/2 lies in the vertices' box.
        let first = |lo: i64| (lo - SUB / 2 + SUB - 1).div_euclid(SUB) as i32;
        let last = |hi: i64| (hi - SUB / 2).div_euclid(SUB) as i32;
        let x0 = first(xs.clone().min()?).max(clip.0);
        let x1 = last(xs.max()?).min(clip.2);
        let y0 = first(ys.clone().min()?).max(clip.1);
        let y1 = last(ys.max()?).min(clip.3);
        if x0 > x1 || y0 > y1 {
            return None;
        }
        let inc = [0, 1, 2].map(|i| {
            top_left(
                (v[(i + 1) % 3].x, v[(i + 1) % 3].y),
                (v[(i + 2) % 3].x, v[(i + 2) % 3].y),
            )
        });
        let inv_area = F.rcp(from_i64(F, a));
        Some(Triangle {
            v,
            inc,
            inv_area,
            x0,
            x1,
            y1,
            x: x0,
            y: y0,
            front: true,
            deriv: false,
        })
    }

    /// The next covered pixel in raster order, or None.
    #[allow(clippy::should_implement_trait)]
    pub fn next(&mut self) -> Option<Sample> {
        while self.y <= self.y1 {
            while self.x <= self.x1 {
                let p = (self.x as i64 * SUB + SUB / 2, self.y as i64 * SUB + SUB / 2);
                self.x += 1;
                if let Some(s) = self.cover(p) {
                    return Some(s);
                }
            }
            self.x = self.x0;
            self.y += 1;
        }
        None
    }

    /// Depth and rasterizer input packet at `p`, from the plane equations; outside the triangle
    /// this extrapolates.
    fn interpolate(&self, p: (i64, i64)) -> (u32, Vec<u32>) {
        let pt = |i: usize| (self.v[i].x, self.v[i].y);
        let e = [0, 1, 2].map(|i| edge(pt((i + 1) % 3), pt((i + 2) % 3), p));
        self.weigh(e)
    }

    fn weigh(&self, e: [i64; 3]) -> (u32, Vec<u32>) {
        // Barycentric weights, then the same weights over w for the perspective-correct ones.
        let b = e.map(|e| F.mul(from_i64(F, e), self.inv_area));
        let q = [0, 1, 2].map(|i| F.mul(b[i], self.v[i].inv_w));
        let qs = F.add(F.add(q[0], q[1]), q[2]);
        let inv_q = F.rcp(qs);
        let dot = |f: &dyn Fn(&Vertex) -> u32, w: &[u32; 3]| {
            let t = [0, 1, 2].map(|i| F.mul(f(&self.v[i]), w[i]));
            F.add(F.add(t[0], t[1]), t[2])
        };
        let z = dot(&|v| v.z, &b);
        let n = self.v[0].packet.len();
        let packet = (0..n)
            .map(|k| F.mul(dot(&|v| v.packet[k], &q), inv_q))
            .collect();
        (z, packet)
    }

    fn cover(&self, p: (i64, i64)) -> Option<Sample> {
        let pt = |i: usize| (self.v[i].x, self.v[i].y);
        let e = [0, 1, 2].map(|i| edge(pt((i + 1) % 3), pt((i + 2) % 3), p));
        if (0..3).any(|i| e[i] < 0 || (e[i] == 0 && !self.inc[i])) {
            return None;
        }
        let (z, packet) = self.weigh(e);
        let (dx, dy) = if self.deriv {
            (
                self.interpolate((p.0 + SUB, p.1)).1,
                self.interpolate((p.0, p.1 + SUB)).1,
            )
        } else {
            (vec![], vec![])
        };
        Some(Sample {
            x: self.x - 1,
            y: self.y,
            z,
            packet,
            front: self.front,
            dx,
            dy,
        })
    }
}

/// Texture coordinates the setup unit makes up for a point: the words at `slots` (S, T each) run
/// across the rectangle from `S0, T0` at its lower-left corner (larger y) to `S1, T1` at upper-right.
#[derive(Clone, Debug)]
pub struct Stuff {
    pub slots: Vec<usize>,
    pub corners: [u32; 4],
}

/// `from + (to - from) * at / span` in fp32 soft-float, which the GPU kernels repeat; `span` > 0.
fn stuffed(from: u32, to: u32, at: i64, span: i64) -> u32 {
    let across = F.mul(F.sub(to, from), F.from_i32(at as i32));
    F.add(from, over(across, span as u32))
}

/// `a / d` truncated, for a flushed fp32 `a` and `0 < d < 2^24`; a reciprocal would round twice.
fn over(a: u32, d: u32) -> u32 {
    let (sign, exp) = (a & 0x8000_0000, (a >> 23 & 0xff) as i32);
    let k = d.leading_zeros() - 8;
    let d = d << k;
    let mut r = a & 0x007f_ffff | 0x0080_0000;
    let mut exp = exp - 23 + k as i32;
    if r < d {
        (r, exp) = (r << 1, exp - 1);
    }
    let mut q = 0;
    for _ in 0..24 {
        q <<= 1;
        if r >= d {
            r -= d;
            q |= 1;
        }
        r <<= 1;
    }
    if exp <= 0 || a & 0x7f80_0000 == 0 {
        return sign;
    }
    sign | (exp as u32) << 23 | q & 0x007f_ffff
}

/// A point: the rectangle `half` (28.4 units) either side of its vertex. A centre on the left or
/// bottom edge is out, on the right or top edge in (`SC_EDGERULE.ER_POINT` 9; "top" is the smaller y).
pub struct PointRect {
    v: Vertex,
    /// The edges in 28.4 units: left, right, top, bottom.
    edge: (i64, i64, i64, i64),
    stuff: Option<Stuff>,
    x0: i32,
    x1: i32,
    y1: i32,
    x: i32,
    y: i32,
    /// Set by the caller, as for `Triangle`.
    pub front: bool,
    pub deriv: bool,
}

impl PointRect {
    /// None when the rectangle covers no pixel centre inside `clip`, the inclusive pixel box.
    pub fn new(
        v: Vertex,
        (hx, hy): (i64, i64),
        stuff: Option<Stuff>,
        clip: (i32, i32, i32, i32),
    ) -> Option<PointRect> {
        let edge = (v.x - hx, v.x + hx, v.y - hy, v.y + hy);
        // Pixel n's centre is 16 n + 8: the first one right of the left edge, the last one at or
        // left of the right edge, the first one at or below the top edge, the last one above the bottom.
        let x0 = ((edge.0 - SUB / 2).div_euclid(SUB) + 1).max(clip.0 as i64);
        let x1 = (edge.1 - SUB / 2).div_euclid(SUB).min(clip.2 as i64);
        let y0 = (edge.2 + SUB / 2 - 1).div_euclid(SUB).max(clip.1 as i64);
        let y1 = ((edge.3 + SUB / 2 - 1).div_euclid(SUB) - 1).min(clip.3 as i64);
        if x0 > x1 || y0 > y1 {
            return None;
        }
        Some(PointRect {
            v,
            edge,
            stuff,
            x0: x0 as i32,
            x1: x1 as i32,
            y1: y1 as i32,
            x: x0 as i32,
            y: y0 as i32,
            front: true,
            deriv: false,
        })
    }

    /// The inclusive pixel box still to scan: left, top, right, bottom.
    pub fn bounds(&self) -> (i32, i32, i32, i32) {
        (self.x0, self.y, self.x1, self.y1)
    }

    /// The vertex's packet with the stuffed words for the sample point (cx, cy), in 28.4 units.
    fn packet_at(&self, cx: i64, cy: i64) -> Vec<u32> {
        let mut p = self.v.packet.clone();
        if let Some(s) = &self.stuff {
            let (l, r, t, b) = self.edge;
            let c = s.corners;
            let st = [
                stuffed(c[0], c[2], cx - l, r - l),
                stuffed(c[3], c[1], cy - t, b - t),
            ];
            for &at in &s.slots {
                [p[at], p[at + 1]] = st;
            }
        }
        p
    }

    #[allow(clippy::should_implement_trait)]
    pub fn next(&mut self) -> Option<Sample> {
        if self.y > self.y1 {
            return None;
        }
        let (x, y) = (self.x, self.y);
        self.x += 1;
        if self.x > self.x1 {
            (self.x, self.y) = (self.x0, self.y + 1);
        }
        let (cx, cy) = (x as i64 * SUB + SUB / 2, y as i64 * SUB + SUB / 2);
        let packet = self.packet_at(cx, cy);
        let (dx, dy) = if self.deriv {
            (self.packet_at(cx + SUB, cy), self.packet_at(cx, cy + SUB))
        } else {
            (vec![], vec![])
        };
        Some(Sample {
            x,
            y,
            z: self.v.z,
            packet,
            front: self.front,
            dx,
            dy,
        })
    }
}

/// What a draw's primitive is being scan converted as.
pub enum Shape {
    Tri(Triangle),
    Rect(PointRect),
}

impl Shape {
    #[allow(clippy::should_implement_trait)]
    pub fn next(&mut self) -> Option<Sample> {
        match self {
            Shape::Tri(t) => t.next(),
            Shape::Rect(r) => r.next(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(x: i64, y: i64) -> Vertex {
        Vertex {
            x: x * SUB,
            y: y * SUB,
            z: F.one(),
            inv_w: F.one(),
            packet: vec![],
        }
    }

    fn covered(t: [Vertex; 3]) -> Vec<(i32, i32)> {
        let mut t = Triangle::new(t, (0, 0, 100, 100)).unwrap();
        std::iter::from_fn(|| t.next().map(|s| (s.x, s.y))).collect()
    }

    #[test]
    fn a_right_triangle_covers_the_pixels_whose_centres_it_contains() {
        // Legs of 4 pixels: centres (i + .5, j + .5) with i + j + 1 < 4 are inside, none on the diagonal.
        let c = covered([v(0, 0), v(4, 0), v(0, 4)]);
        assert_eq!(c.len(), 6);
        assert!(c.contains(&(0, 0)) && c.contains(&(2, 0)) && !c.contains(&(3, 0)));
    }

    #[test]
    fn a_shared_edge_is_drawn_once_whichever_way_the_triangles_wind() {
        // Two triangles of a square share the diagonal exactly through pixel centres' lattice.
        let a = covered([v(0, 0), v(4, 0), v(4, 4)]);
        let b = covered([v(0, 0), v(4, 4), v(0, 4)]);
        let c = covered([v(0, 0), v(0, 4), v(4, 4)]);
        let mut all: Vec<_> = a.iter().chain(&b).copied().collect();
        all.sort();
        let mut want: Vec<_> = (0..4).flat_map(|y| (0..4).map(move |x| (x, y))).collect();
        want.sort();
        assert_eq!(all, want, "the square is covered once each");
        assert_eq!(
            c.len(),
            b.len(),
            "reversing the winding covers the same pixels"
        );
    }

    #[test]
    fn perspective_weights_follow_one_over_w() {
        let mk = |x, inv_w: f32, c: f32| Vertex {
            x: x * SUB,
            y: 0,
            z: F.one(),
            inv_w: inv_w.to_bits(),
            packet: vec![c.to_bits()],
        };
        let mut t = Triangle::new(
            [
                mk(0, 1.0, 0.0),
                mk(16, 0.25, 1.0),
                Vertex {
                    y: 16 * SUB,
                    ..mk(0, 1.0, 0.0)
                },
            ],
            (0, 0, 15, 15),
        )
        .unwrap();
        let s = std::iter::from_fn(|| t.next())
            .find(|s| (s.x, s.y) == (7, 0))
            .unwrap();
        // At x = 7.5 of 16 the weight of vertex 1 is 0.46875; with w 1 and 4: (0.46875/4) / (0.53125 + 0.46875/4).
        let got = f32::from_bits(s.packet[0]);
        let want = (0.46875f64 / 4.0) / (0.53125 + 0.46875 / 4.0);
        assert!((got as f64 - want).abs() < 1e-5, "{got} vs {want}");
    }

    #[test]
    fn a_sample_can_carry_the_packet_one_pixel_across_and_down() {
        // The attribute is x / 16 + y / 8 in pixels, so a step across adds 1/16 and a step down 1/8.
        let mk = |x: i64, y: i64| Vertex {
            x: x * SUB,
            y: y * SUB,
            z: F.one(),
            inv_w: F.one(),
            packet: vec![(x as f32 / 16.0 + y as f32 / 8.0).to_bits()],
        };
        let mut t = Triangle::new([mk(0, 0), mk(16, 0), mk(0, 16)], (0, 0, 15, 15)).unwrap();
        t.deriv = true;
        let s = std::iter::from_fn(|| t.next())
            .find(|s| (s.x, s.y) == (3, 2))
            .unwrap();
        let f = |v: &[u32]| f32::from_bits(v[0]);
        assert!((f(&s.dx) - f(&s.packet) - 1.0 / 16.0).abs() < 1e-5);
        assert!((f(&s.dy) - f(&s.packet) - 1.0 / 8.0).abs() < 1e-5);
        let mut t = Triangle::new([mk(0, 0), mk(16, 0), mk(0, 16)], (0, 0, 15, 15)).unwrap();
        assert!(t.next().unwrap().dx.is_empty(), "not asked for, not made");
    }

    /// A point at (x, y) pixels with half sizes in sixteenths, every sample it covers.
    fn point(x: f64, y: f64, half: (i64, i64), stuff: Option<Stuff>) -> Vec<Sample> {
        let v = Vertex {
            x: (x * 16.0) as i64,
            y: (y * 16.0) as i64,
            z: F.one(),
            inv_w: F.one(),
            packet: vec![0, 0],
        };
        match PointRect::new(v, half, stuff, (-10, -10, 2000, 2000)) {
            Some(mut r) => std::iter::from_fn(|| r.next()).collect(),
            None => vec![],
        }
    }

    fn span(s: &[Sample], pos: fn(&Sample) -> i32) -> (i32, i32) {
        (
            s.iter().map(pos).min().unwrap(),
            s.iter().map(pos).max().unwrap(),
        )
    }

    #[test]
    fn the_clears_mesa_issues_cover_exactly_their_buffers() {
        // GA_POINT_SIZE 0x18001200, 0x01800180 and 0x018000c0 are half sizes of 6144 by 4608, 384 by
        // 384 and 384 by 192 twelfths of a pixel: 8192 by 6144, 512 by 512 and 512 by 256 sixteenths.
        for ((cx, cy), half, (w, h)) in [
            ((512.0, 384.0), (8192, 6144), (1024, 768)),
            ((32.0, 32.0), (512, 512), (64, 64)),
            ((32.0, 16.0), (512, 256), (64, 32)),
        ] {
            let s = point(cx, cy, half, None);
            assert_eq!(s.len(), (w * h) as usize);
            assert_eq!(span(&s, |s| s.x), (0, w - 1));
            assert_eq!(span(&s, |s| s.y), (0, h - 1));
            assert!(s.iter().all(|s| s.z == F.one()), "one depth over the point");
        }
    }

    #[test]
    fn a_point_with_a_centre_on_an_edge_keeps_the_right_and_top_and_loses_the_left_and_bottom() {
        // Size 2 at a pixel centre covers columns 10, 11 and rows 9, 10. Top as the smaller y is
        // inferred; the edge rule's polarity (right and top in) is unknown.
        let s = point(10.5, 10.5, (16, 16), None);
        assert_eq!((span(&s, |s| s.x), span(&s, |s| s.y)), ((10, 11), (9, 10)));
        // Size 3 at a pixel corner: columns 9 to 11, rows 8 to 10.
        let s = point(10.0, 10.0, (24, 24), None);
        assert_eq!((span(&s, |s| s.x), span(&s, |s| s.y)), ((9, 11), (8, 10)));
        assert!(point(10.5, 10.5, (0, 0), None).is_empty());
        assert!(point(10.5, 10.5, (0, 16), None).is_empty(), "no width");
        assert!(point(10.5, 10.5, (16, 0), None).is_empty(), "no height");
    }

    #[test]
    fn stuffed_coordinates_run_from_the_lower_left_corner_to_the_upper_right() {
        // A 4 by 4 point: S0, T0 = 0, 1 at the corner with the larger y, S1, T1 = 1, 0 at the other.
        let stuff = |c: [f32; 4]| Stuff {
            slots: vec![0],
            corners: c.map(f32::to_bits),
        };
        let at = |s: &[Sample], x, y| {
            let p = &s.iter().find(|s| (s.x, s.y) == (x, y)).unwrap().packet;
            (f32::from_bits(p[0]), f32::from_bits(p[1]))
        };
        let s = point(2.0, 2.0, (32, 32), Some(stuff([0.0, 1.0, 1.0, 0.0])));
        assert_eq!(at(&s, 0, 0), (0.125, 0.125));
        assert_eq!(at(&s, 3, 3), (0.875, 0.875));
        assert_eq!(at(&s, 3, 0), (0.875, 0.125));
        let s = point(2.0, 2.0, (32, 32), Some(stuff([0.0, 0.0, 1.0, 1.0])));
        assert_eq!(
            (at(&s, 0, 0), at(&s, 3, 3)),
            ((0.125, 0.875), (0.875, 0.125))
        );
    }

    /// The old `f64` form of one stuffed coordinate.
    fn old_stuffed(from: u32, to: u32, at: i64, span: i64) -> f64 {
        let (x, y) = (f32::from_bits(from) as f64, f32::from_bits(to) as f64);
        x + at as f64 / span as f64 * (y - x)
    }

    #[test]
    fn stuffing_stays_within_four_ulp_of_the_scale_of_the_f64_one() {
        // Corner words as guests write them, then seeded random ones of exponents 2^-27 to 2^27.
        let words = [
            0.0f32,
            1.0,
            -1.0,
            0.5,
            1.0 / 3.0,
            0.999,
            63.0 / 64.0,
            1024.0,
        ];
        let mut seed = 0x9e37_79b9_7f4a_7c15_u64;
        let mut random = move |n: u64| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed % n
        };
        let mut cases = Vec::new();
        for (&a, &b) in words.iter().flat_map(|a| words.iter().map(move |b| (a, b))) {
            for span in [1i64, 16, 24, 176, 1024, 1600, 174_760] {
                for at in [-16, 0, 1, 8, span / 3, span - 8, span, span + 16] {
                    cases.push((a.to_bits(), b.to_bits(), at, span));
                }
            }
        }
        for _ in 0..400_000 {
            let mut word = || (random(2) << 31 | (100 + random(55)) << 23 | random(1 << 23)) as u32;
            let (a, b) = (word(), word());
            let span = 1 + random(174_760) as i64;
            let at = random(span as u64 + 32) as i64 - 16;
            cases.push((a, b, at, span));
        }
        for (a, b, at, span) in cases {
            let got = f32::from_bits(stuffed(a, b, at, span)) as f64;
            let want = old_stuffed(a, b, at, span);
            let (x, y) = (f32::from_bits(a) as f64, f32::from_bits(b) as f64);
            let scale = x.abs() + ((y - x) * at as f64 / span as f64).abs();
            assert!(
                (got - want).abs() <= scale * 2.0f64.powi(-21),
                "{a:08x} to {b:08x} at {at}/{span}: {got} against {want}"
            );
        }
    }

    #[test]
    fn stuffed_texel_boundaries_take_the_texel_the_f64_form_took() {
        // Point coordinate sprites of every whole size, both ways round, over a 64 texel texture.
        let texel = |s: f64| (s * 64.0).floor() as i64;
        for size in 1..=1024i64 {
            for k in 0..size {
                let (at, span) = (16 * k + 8, 16 * size);
                for (a, b) in [(0.0f32, 1.0f32), (1.0, 0.0)] {
                    let (a, b) = (a.to_bits(), b.to_bits());
                    let got = f32::from_bits(stuffed(a, b, at, span)) as f64;
                    let want = old_stuffed(a, b, at, span) as f32 as f64;
                    assert_eq!(texel(got), texel(want), "size {size} pixel {k}");
                }
            }
        }
    }

    #[test]
    fn a_degenerate_triangle_has_no_pixels() {
        assert!(Triangle::new([v(0, 0), v(2, 2), v(4, 4)], (0, 0, 9, 9)).is_none());
    }
}
