// SPDX-License-Identifier: BSD-3-Clause
//! Triangle setup and scan conversion. Screen coordinates are 28.4 fixed
//! point, a pixel is covered when its centre is, and a centre on an edge
//! belongs to the top and left edges. Interpolation is perspective-correct in
//! fp32 soft-float. *Approximation*: no public source gives the chip's
//! subpixel precision, tie rule (`SC_EDGERULE` is not read) or interpolation;
//! these are one fixed definition for the CPU and GPU paths alike.
//! No test distinguishes the 28.4 precision or the truncating interpolation from
//! alternatives: the coverage and colour tests use tolerances that both would meet.

use crate::convert::from_i64;
use crate::shader::float::{Format, FP32};

pub const F: Format = FP32;
const SUB: i64 = 16;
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

    #[test]
    fn a_degenerate_triangle_has_no_pixels() {
        assert!(Triangle::new([v(0, 0), v(2, 2), v(4, 4)], (0, 0, 9, 9)).is_none());
    }
}
