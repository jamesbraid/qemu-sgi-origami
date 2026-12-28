// SPDX-License-Identifier: BSD-3-Clause
//! Primitive assembly beyond triangle lists: quads, quad strips and polygons become triangles, a line
//! two, a point one rectangle (`raster::PointRect`). *Approximation*: no source gives a quad's diagonal.

use crate::raster::{Stuff, Vertex};

pub const POINTS: u32 = 1;
pub const LINES: u32 = 2;
pub const LINE_STRIP: u32 = 3;
pub const TRI_LIST: u32 = 4;
pub const TRI_FAN: u32 = 5;
pub const TRI_STRIP: u32 = 6;
pub const LINE_LOOP: u32 = 12;
pub const QUADS: u32 = 13;
pub const QUAD_STRIP: u32 = 14;
pub const POLYGON: u32 = 15;

/// Whether the primitive type is one the engine assembles.
pub fn supported(prim: u32) -> bool {
    matches!(
        prim,
        POINTS | LINES | LINE_STRIP | TRI_LIST..=TRI_STRIP | LINE_LOOP..=POLYGON
    )
}

pub fn is_line(prim: u32) -> bool {
    matches!(prim, LINES | LINE_STRIP | LINE_LOOP)
}

/// The vertex triples of a triangle-forming primitive of `n` vertices; None for points and lines.
/// A quad (a, b, c, d) is (a, b, c) and (a, c, d); strip quad `i` is (2i, 2i+1, 2i+3, 2i+2).
pub fn triangles(prim: u32, n: usize) -> Option<Vec<[usize; 3]>> {
    Some(match prim {
        TRI_LIST => (0..n / 3).map(|i| [3 * i, 3 * i + 1, 3 * i + 2]).collect(),
        TRI_FAN | POLYGON => (1..n.saturating_sub(1)).map(|i| [0, i, i + 1]).collect(),
        TRI_STRIP => (0..n.saturating_sub(2))
            .map(|i| {
                if i % 2 == 0 {
                    [i, i + 1, i + 2]
                } else {
                    [i + 1, i, i + 2]
                }
            })
            .collect(),
        QUADS => (0..n / 4)
            .flat_map(|i| [[4 * i, 4 * i + 1, 4 * i + 2], [4 * i, 4 * i + 2, 4 * i + 3]])
            .collect(),
        QUAD_STRIP => (0..n.saturating_sub(2) / 2)
            .flat_map(|i| [[2 * i, 2 * i + 1, 2 * i + 3], [2 * i, 2 * i + 3, 2 * i + 2]])
            .collect(),
        _ => return None,
    })
}

/// The vertex pairs of a line primitive of `n` vertices; None for the other types.
pub fn segments(prim: u32, n: usize) -> Option<Vec<[usize; 2]>> {
    Some(match prim {
        LINES => (0..n / 2).map(|i| [2 * i, 2 * i + 1]).collect(),
        LINE_STRIP => (1..n).map(|i| [i - 1, i]).collect(),
        LINE_LOOP if n >= 2 => (0..n).map(|i| [i, (i + 1) % n]).collect(),
        LINE_LOOP => vec![],
        _ => return None,
    })
}

fn at(v: &Vertex, dx: i64, dy: i64) -> Vertex {
    Vertex {
        x: v.x + dx,
        y: v.y + dy,
        ..v.clone()
    }
}

fn quad([a, b, c, d]: [Vertex; 4]) -> [[Vertex; 3]; 2] {
    [[a.clone(), b, c.clone()], [a, c, d]]
}

/// One thing to rasterise: a triangle, or a point as the rectangle `half` (x, y in 28.4 units)
/// around it, with the texture coordinates the setup unit makes up for it, if any.
#[derive(Clone)]
pub enum Work {
    Tri([Vertex; 3]),
    Point(Vertex, (i64, i64), Option<Stuff>),
}

/// A vertex-written size (fp32 pixels) as a half size in subsamples, truncated like Mesa's clamp
/// values (*approximation*), raised to the smallest, then held to the largest (unknown order).
pub fn vertex_half(size: u32, subpixel: i64, minmax: u32) -> u32 {
    let half = scaled(size, (subpixel / 2) as u32);
    (half.max((minmax & 0xffff) as i64)).min((minmax >> 16) as i64) as u32
}

/// fp32 `bits` times `k` (under 256), truncated toward zero, in integers so the GPU kernels can
/// repeat it. NaN and negatives give 0, anything past `u32::MAX` gives that.
fn scaled(bits: u32, k: u32) -> i64 {
    let (exp, frac) = (bits >> 23 & 0xff, bits & 0x7f_ffff);
    if bits >> 31 != 0 || exp == 0xff && frac != 0 {
        return 0;
    }
    let product = u64::from(if exp == 0 { frac } else { frac | 0x80_0000 }) * u64::from(k);
    // The value is product * 2^(exp - 150); a subnormal's exponent counts as 1.
    let shift = exp.max(1) as i32 - 150;
    let value = match shift {
        32.. => u64::from(u32::MAX),
        0.. => product << shift,
        _ => product >> (-shift).min(63),
    };
    value.min(u64::from(u32::MAX)) as i64
}

/// `h * |d| / sqrt(n)` rounded to the nearest, halves up, in integers so the GPU kernels can repeat it.
fn along(h: i64, d: i64, n: u128) -> i64 {
    let twice = 2 * h as u128 * u128::from(d.unsigned_abs());
    ((twice * twice / n).isqrt() as i64 + 1) / 2
}

/// A line of half width `h` as the parallelogram between its ends: offset across the major axis
/// when `square`, else perpendicular to the line. None when the ends coincide.
pub fn line(a: &Vertex, b: &Vertex, h: i64, square: bool) -> Option<[[Vertex; 3]; 2]> {
    let (dx, dy) = (b.x - a.x, b.y - a.y);
    if dx == 0 && dy == 0 {
        return None;
    }
    let (ox, oy) = if square {
        if dx.abs() >= dy.abs() {
            (0, h)
        } else {
            (h, 0)
        }
    } else {
        let n = (dx * dx + dy * dy) as u128;
        (
            -dy.signum() * along(h, dy, n),
            dx.signum() * along(h, dx, n),
        )
    };
    Some(quad([
        at(a, ox, oy),
        at(a, -ox, -oy),
        at(b, -ox, -oy),
        at(b, ox, oy),
    ]))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(x: i64, y: i64) -> Vertex {
        Vertex {
            x,
            y,
            z: 0,
            inv_w: 0,
            packet: vec![(x + y) as u32],
        }
    }

    /// The old `f64` definition, kept to compare against.
    fn old_half(size: u32, k: u32) -> i64 {
        ((f32::from_bits(size) as f64 * f64::from(k)) as i64).clamp(0, i64::from(u32::MAX))
    }

    #[test]
    fn the_integer_point_size_matches_the_f64_one() {
        let edges = [
            0u32,
            1,
            0x7f_ffff,
            0x80_0000,
            0x3f80_0000,
            0x4f80_0000,
            0x7f7f_ffff,
            0x7f80_0000,
            0x7fc0_0000,
        ];
        let spread = (0..=u32::MAX).step_by(4099);
        for size in spread.chain(
            edges
                .into_iter()
                .flat_map(|e| [e.wrapping_sub(1), e, e + 1, e | 1 << 31]),
        ) {
            for k in [6, 8, 255] {
                assert_eq!(
                    scaled(size, k),
                    old_half(size, k),
                    "size {size:#010x} times {k}"
                );
            }
        }
    }

    /// Every fp32 pattern, for the two sub-pixel grids in use.
    #[test]
    #[ignore]
    fn the_integer_point_size_matches_the_f64_one_on_every_pattern() {
        for size in 0..=u32::MAX {
            for k in [6, 8] {
                assert_eq!(
                    scaled(size, k),
                    old_half(size, k),
                    "size {size:#010x} times {k}"
                );
            }
        }
        println!("POINTSIZE compared {} patterns times 2 grids", 1u64 << 32);
    }

    #[test]
    fn a_quad_list_cuts_each_quad_on_its_first_to_third_corner_and_keeps_its_winding() {
        let t = triangles(QUADS, 9).unwrap();
        assert_eq!(t, [[0, 1, 2], [0, 2, 3], [4, 5, 6], [4, 6, 7]]);
    }

    #[test]
    fn a_quad_strip_joins_each_pair_to_the_next_in_gl_order() {
        let t = triangles(QUAD_STRIP, 6).unwrap();
        assert_eq!(t, [[0, 1, 3], [0, 3, 2], [2, 3, 5], [2, 5, 4]]);
        assert!(triangles(QUAD_STRIP, 3).unwrap().is_empty());
    }

    #[test]
    fn a_polygon_is_a_fan_and_a_loop_closes_on_its_first_vertex() {
        assert_eq!(triangles(POLYGON, 5), triangles(TRI_FAN, 5));
        assert_eq!(segments(LINE_LOOP, 3).unwrap(), [[0, 1], [1, 2], [2, 0]]);
        assert_eq!(segments(LINE_STRIP, 3).unwrap(), [[0, 1], [1, 2]]);
        assert_eq!(segments(LINES, 5).unwrap(), [[0, 1], [2, 3]]);
        assert!(segments(LINE_LOOP, 1).unwrap().is_empty());
        assert!(segments(TRI_LIST, 3).is_none() && triangles(LINES, 2).is_none());
    }

    #[test]
    fn a_vertex_size_is_truncated_to_subsamples_and_clamped_with_the_largest_last() {
        // points-model.py `per_vertex_radius` with GA_POINT_MINMAX from `pack_minmax`. Truncation
        // is an approximation of an unknown rounding; the order of a minimum above the maximum is unknown.
        let (none, one) = (0x3c00_0000, 0x3c00_0006);
        let px = |p: f32| p.to_bits();
        assert_eq!(vertex_half(px(8.0), 12, none), 48);
        assert_eq!(vertex_half(px(5000.0), 12, none), 15360);
        assert_eq!(vertex_half(px(8.0), 12, one), 48);
        assert_eq!(vertex_half(px(0.25), 12, one), 6);
        assert_eq!(vertex_half(px(8.0), 16, none), 64, "sixteenths");
        assert_eq!(
            vertex_half(px(1.99), 12, none),
            11,
            "truncated, not rounded"
        );
        assert_eq!(vertex_half(px(-3.0), 12, none), 0);
        assert_eq!(vertex_half(f32::NAN.to_bits(), 12, none), 0);
        assert_eq!(
            vertex_half(px(8.0), 12, 18 << 16 | 72),
            18,
            "smallest above largest"
        );
    }

    #[test]
    fn a_square_line_offsets_across_its_major_axis() {
        let l = line(&v(0, 0), &v(100, 30), 6, true).unwrap();
        let ys: Vec<_> = l.iter().flatten().map(|c| (c.x, c.y)).collect();
        assert!(ys.contains(&(0, 6)) && ys.contains(&(0, -6)) && ys.contains(&(100, 36)));
        let steep = line(&v(0, 0), &v(10, 90), 6, true).unwrap();
        assert!(steep.iter().flatten().any(|c| (c.x, c.y) == (6, 0)));
        assert!(line(&v(5, 5), &v(5, 5), 6, true).is_none());
    }

    /// The old `f64` offset of one end along `d` of a line (`dx`, `dy`).
    fn old_along(h: i64, d: i64, (dx, dy): (i64, i64)) -> i64 {
        let len = ((dx * dx + dy * dy) as f64).sqrt();
        (d as f64 / len * h as f64).round() as i64
    }

    #[test]
    fn the_integer_line_offset_matches_the_f64_one() {
        // A grid of sub-pixel directions, the coordinate limit and a seeded spread of both.
        let edge = 2 * crate::raster::LIMIT;
        let grid: Vec<i64> = (-24..=24)
            .chain([-edge, 1 - edge, edge - 1, edge])
            .collect();
        let mut seed = 0x9e37_79b9_7f4a_7c15_u64;
        let mut random = |side: i64| {
            seed = seed.wrapping_mul(0x2545_f491_4f6c_dd1d).wrapping_add(1);
            (seed >> 17) as i64 % side
        };
        let spread: Vec<(i64, i64)> = (0..200_000)
            .map(|i| {
                let side = [64, 4096, edge][i % 3];
                (random(2 * side + 1), random(2 * side + 1))
            })
            .collect();
        let grid = grid.iter().flat_map(|&x| grid.iter().map(move |&y| (x, y)));
        for (dx, dy) in grid.chain(spread).filter(|&d| d != (0, 0)) {
            let n = (dx * dx + dy * dy) as u128;
            for h in [1, 5, 8, 13, 87_380] {
                let got = (dx.signum() * along(h, dx, n), dy.signum() * along(h, dy, n));
                let want = (old_along(h, dx, (dx, dy)), old_along(h, dy, (dx, dy)));
                assert_eq!(got, want, "({dx}, {dy}) at half width {h}");
            }
        }
    }

    #[test]
    fn a_computed_line_is_offset_perpendicular_to_its_slope() {
        let l = line(&v(0, 0), &v(30, 40), 10, false).unwrap();
        let c: Vec<_> = l.iter().flatten().map(|c| (c.x, c.y)).collect();
        // The normal of (3, 4) is (-4, 3) / 5, times 10.
        assert!(c.contains(&(-8, 6)) && c.contains(&(8, -6)) && c.contains(&(22, 46)));
    }
}
