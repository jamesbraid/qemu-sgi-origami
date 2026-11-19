// SPDX-License-Identifier: BSD-3-Clause
//! Primitive assembly beyond triangle lists. Quads, quad strips and polygons become triangles; a
//! point or line becomes the two triangles of the rectangle or parallelogram it covers, which the
//! triangle rasteriser then fills. *Approximation*: no source says which diagonal the chip cuts a
//! quad on (it matters only for attributes that vary across it), how it covers a point or line
//! (here: the pixels whose centres fall inside, tie rule of triangles), or where line ends fall.
//! The R5xx guide records that the chip's own lines double-hit or skip pixels with subpixel
//! precision on, so no clean rule is the chip's; and Mesa gives points a clip discard distance,
//! so the chip keeps a point whose centre is outside the volume by up to its size, where this drops it.

use crate::raster::Vertex;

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

/// A point as the rectangle `half` = (x, y) 28.4 units either side of it, every corner carrying
/// the point's own attributes.
pub fn point(v: &Vertex, (hx, hy): (i64, i64)) -> [[Vertex; 3]; 2] {
    quad([
        at(v, -hx, -hy),
        at(v, hx, -hy),
        at(v, hx, hy),
        at(v, -hx, hy),
    ])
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
        // Exact in f64 for the 28.4 range, so the CPU and GPU runs agree.
        let len = ((dx * dx + dy * dy) as f64).sqrt();
        (
            (-dy as f64 / len * h as f64).round() as i64,
            (dx as f64 / len * h as f64).round() as i64,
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
    fn a_point_is_the_rectangle_around_it_and_a_square_line_offsets_across_its_major_axis() {
        let p = point(&v(100, 200), (8, 4));
        let xs: Vec<_> = p.iter().flatten().map(|c| (c.x, c.y)).collect();
        assert!(xs.contains(&(92, 196)) && xs.contains(&(108, 204)));
        let l = line(&v(0, 0), &v(100, 30), 6, true).unwrap();
        let ys: Vec<_> = l.iter().flatten().map(|c| (c.x, c.y)).collect();
        assert!(ys.contains(&(0, 6)) && ys.contains(&(0, -6)) && ys.contains(&(100, 36)));
        let steep = line(&v(0, 0), &v(10, 90), 6, true).unwrap();
        assert!(steep.iter().flatten().any(|c| (c.x, c.y) == (6, 0)));
        assert!(line(&v(5, 5), &v(5, 5), 6, true).is_none());
    }

    #[test]
    fn a_computed_line_is_offset_perpendicular_to_its_slope() {
        let l = line(&v(0, 0), &v(30, 40), 10, false).unwrap();
        let c: Vec<_> = l.iter().flatten().map(|c| (c.x, c.y)).collect();
        // The normal of (3, 4) is (-4, 3) / 5, times 10.
        assert!(c.contains(&(-8, 6)) && c.contains(&(8, -6)) && c.contains(&(22, 46)));
    }
}
