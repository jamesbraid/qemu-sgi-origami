// SPDX-License-Identifier: BSD-3-Clause
//! Clipping in homogeneous clip space before the divide: the six frustum planes (R5xx guide 7.1;
//! `VAP_CNTL.DX_CLIP_SPACE_DEF` picks -w < z < w or 0 < z < w) plus w >= 2^-16 so a cut vertex
//! divides (*approximation*). Guard bands are ignored (`point_kept` tests a point's centre); user
//! planes are refused. Cut attributes are the fp32 linear interpolation of the clip-space ends (*approximation*).

use crate::raster::F;

/// A vertex before the divide: clip position and the rasterizer input packet.
#[derive(Clone, Debug)]
pub struct ClipVertex {
    pub pos: [u32; 4],
    pub packet: Vec<u32>,
}

pub enum Clipped {
    /// Entirely inside: the triangle goes on as it is.
    Inside,
    /// Entirely outside one plane: nothing draws.
    Outside,
    /// The clipped polygon, three or more vertices, in the original winding.
    Polygon(Vec<ClipVertex>),
}

const PLANES: usize = 7;
/// 2^-16 as an fp32 word: the seventh plane is w >= 2^-16, so a cut vertex can be divided.
const W_MIN: u32 = 0x3780_0000;

fn distance(plane: usize, p: &[u32; 4], dx: bool) -> u32 {
    let (x, y, z, w) = (p[0], p[1], p[2], p[3]);
    match plane {
        0 => F.add(w, x),
        1 => F.sub(w, x),
        2 => F.add(w, y),
        3 => F.sub(w, y),
        4 if dx => z,
        4 => F.add(w, z),
        5 => F.sub(w, z),
        _ => F.sub(w, W_MIN),
    }
}

fn inside(_plane: usize, d: u32) -> bool {
    !F.is_neg(d)
}

fn outcode(p: &[u32; 4], dx: bool) -> u32 {
    (0..PLANES).fold(0, |m, k| m | (!inside(k, distance(k, p, dx)) as u32) << k)
}

fn lerp(a: &ClipVertex, b: &ClipVertex, t: u32) -> ClipVertex {
    let mix = |x: u32, y: u32| F.add(x, F.mul(t, F.sub(y, x)));
    ClipVertex {
        pos: [0, 1, 2, 3].map(|i| mix(a.pos[i], b.pos[i])),
        packet: a
            .packet
            .iter()
            .zip(&b.packet)
            .map(|(&x, &y)| mix(x, y))
            .collect(),
    }
}

pub fn clip(tri: &[&ClipVertex; 3], dx: bool) -> Clipped {
    let codes = tri.map(|v| outcode(&v.pos, dx));
    if codes[0] & codes[1] & codes[2] != 0 {
        return Clipped::Outside;
    }
    if codes[0] | codes[1] | codes[2] == 0 {
        return Clipped::Inside;
    }
    let mut poly: Vec<ClipVertex> = tri.iter().map(|&v| v.clone()).collect();
    for plane in 0..PLANES {
        let mut out = Vec::with_capacity(poly.len() + 1);
        for i in 0..poly.len() {
            let (a, b) = (&poly[i], &poly[(i + 1) % poly.len()]);
            let (da, db) = (distance(plane, &a.pos, dx), distance(plane, &b.pos, dx));
            let (ia, ib) = (inside(plane, da), inside(plane, db));
            if ia {
                out.push(a.clone());
            }
            if ia != ib {
                // The plane's distance runs from da to db: it is zero a fraction da / (da - db) along.
                let t = F.mul(da, F.rcp(F.sub(da, db)));
                out.push(lerp(a, b, t));
            }
        }
        poly = out;
        if poly.len() < 3 {
            return Clipped::Outside;
        }
    }
    Clipped::Polygon(poly)
}

/// Whether a point's centre keeps its draw: in front of the eye, in the depth range and inside the
/// guard band `disc` (horizontal, vertical adjust; 0 is no test). The sides are left to the scissor.
pub fn point_kept(v: &ClipVertex, dx: bool, disc: (u32, u32)) -> bool {
    let within =
        |c: u32, adj: u32| F.is_zero(adj) || !F.is_neg(F.sub(F.mul(adj, v.pos[3]), F.abs(c)));
    (4..PLANES).all(|k| inside(k, distance(k, &v.pos, dx)))
        && within(v.pos[0], disc.0)
        && within(v.pos[1], disc.1)
}

/// A line cut to the clipping volume, ends and attributes cut by the same rule as polygons; None
/// when none of it shows.
pub fn clip_line(a: &ClipVertex, b: &ClipVertex, dx: bool) -> Option<[ClipVertex; 2]> {
    let (mut a, mut b) = (a.clone(), b.clone());
    for plane in 0..PLANES {
        let (da, db) = (distance(plane, &a.pos, dx), distance(plane, &b.pos, dx));
        match (inside(plane, da), inside(plane, db)) {
            (true, true) => {}
            (false, false) => return None,
            (ia, _) => {
                let t = F.mul(da, F.rcp(F.sub(da, db)));
                let cut = lerp(&a, &b, t);
                if ia {
                    b = cut;
                } else {
                    a = cut;
                }
            }
        }
    }
    Some([a, b])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(x: f32, y: f32, z: f32, w: f32, c: f32) -> ClipVertex {
        ClipVertex {
            pos: [x, y, z, w].map(|a| a.to_bits()),
            packet: vec![c.to_bits()],
        }
    }

    fn f(x: u32) -> f32 {
        f32::from_bits(x)
    }

    #[test]
    fn a_triangle_inside_passes_and_one_wholly_outside_one_plane_is_dropped() {
        let t = [
            v(0.0, 0.0, 0.0, 1.0, 0.0),
            v(0.5, 0.0, 0.0, 1.0, 0.0),
            v(0.0, 0.5, 0.0, 1.0, 0.0),
        ];
        assert!(matches!(
            clip(&[&t[0], &t[1], &t[2]], false),
            Clipped::Inside
        ));
        let o = [
            v(2.0, 0.0, 0.0, 1.0, 0.0),
            v(3.0, 0.0, 0.0, 1.0, 0.0),
            v(2.0, 0.5, 0.0, 1.0, 0.0),
        ];
        assert!(matches!(
            clip(&[&o[0], &o[1], &o[2]], false),
            Clipped::Outside
        ));
        // Behind the eye: w < 0 on all three.
        let e = [
            v(0.0, 0.0, 0.0, -1.0, 0.0),
            v(0.1, 0.0, 0.0, -1.0, 0.0),
            v(0.0, 0.1, 0.0, -1.0, 0.0),
        ];
        assert!(matches!(
            clip(&[&e[0], &e[1], &e[2]], false),
            Clipped::Outside
        ));
    }

    #[test]
    fn crossing_x_equals_w_cuts_the_triangle_and_interpolates_the_attribute() {
        // One vertex at x = 3, the others inside: a quad with two new vertices on x = 1.
        let t = [
            v(0.0, 0.0, 0.0, 1.0, 0.0),
            v(3.0, 0.0, 0.0, 1.0, 3.0),
            v(0.0, 1.0, 0.0, 1.0, 0.0),
        ];
        let Clipped::Polygon(p) = clip(&[&t[0], &t[1], &t[2]], false) else {
            panic!("expected a polygon");
        };
        assert_eq!(p.len(), 4);
        for q in &p {
            assert!(f(q.pos[0]) <= 1.0 + 1e-6);
        }
        let cut: Vec<_> = p
            .iter()
            .filter(|q| (f(q.pos[0]) - 1.0).abs() < 1e-6)
            .collect();
        assert_eq!(cut.len(), 2);
        // The attribute equals x along the first edge, so it is 1 where that edge is cut.
        assert!(cut.iter().any(|q| (f(q.packet[0]) - 1.0).abs() < 1e-5));
    }

    #[test]
    fn the_direct_x_volume_cuts_at_z_equals_zero() {
        let t = [
            v(0.0, 0.0, -1.0, 2.0, 0.0),
            v(0.5, 0.0, 1.0, 2.0, 0.0),
            v(0.0, 0.5, 1.0, 2.0, 0.0),
        ];
        assert!(
            matches!(clip(&[&t[0], &t[1], &t[2]], false), Clipped::Inside),
            "OpenGL: -w < z < w"
        );
        let Clipped::Polygon(p) = clip(&[&t[0], &t[1], &t[2]], true) else {
            panic!("DirectX volume must cut at z = 0");
        };
        assert!(p.iter().all(|q| f(q.pos[2]) >= -1e-6));
    }

    #[test]
    fn a_vertex_behind_the_eye_is_cut_at_w_greater_than_zero() {
        let t = [
            v(0.0, 0.0, 0.0, 1.0, 0.0),
            v(0.2, 0.0, 0.0, 1.0, 0.0),
            v(0.0, 0.0, 0.0, -1.0, 0.0),
        ];
        let Clipped::Polygon(p) = clip(&[&t[0], &t[1], &t[2]], false) else {
            panic!("expected a polygon");
        };
        assert!(p.iter().all(|q| f(q.pos[3]) > 0.0));
    }

    #[test]
    fn a_point_is_kept_by_its_depth_and_its_guard_band_not_by_the_sides_of_the_volume() {
        let one = 1.0f32.to_bits();
        let (a, out) = (v(0.0, 0.0, 0.0, 1.0, 0.0), v(2.0, 0.0, 0.0, 1.0, 0.0));
        assert!(point_kept(&a, false, (0, 0)) && point_kept(&out, false, (0, 0)));
        assert!(point_kept(&a, false, (one, one)) && !point_kept(&out, false, (one, one)));
        // The test form is inferred; whether the boundary is strict, and the sign of w, are unknown.
        assert!(point_kept(&out, false, (2.0f32.to_bits(), one)));
        let w2 = |x| point_kept(&v(x, 0.0, 0.0, 2.0, 0.0), false, (one, one));
        assert!(w2(2.0) && !w2(2.5), "the limit scales with w");
        assert!(
            !point_kept(&v(0.0, 0.0, 2.0, 1.0, 0.0), false, (0, 0)),
            "past the far plane"
        );
        assert!(
            !point_kept(&v(0.0, 0.0, 0.0, -1.0, 0.0), false, (0, 0)),
            "behind the eye"
        );
    }

    #[test]
    fn a_line_is_cut_where_it_leaves_the_volume_with_its_attribute_interpolated() {
        let a = v(0.0, 0.0, 0.0, 1.0, 0.0);
        let b = v(3.0, 0.0, 0.0, 1.0, 3.0);
        let [p, q] = clip_line(&a, &b, false).unwrap();
        assert_eq!(f(p.pos[0]), 0.0);
        assert!((f(q.pos[0]) - 1.0).abs() < 1e-5);
        assert!((f(q.packet[0]) - 1.0).abs() < 1e-5);
        let out = v(2.0, 0.0, 0.0, 1.0, 0.0);
        assert!(clip_line(&out, &v(3.0, 1.0, 0.0, 1.0, 0.0), false).is_none());
        // Crossing the eye plane: the end behind it is cut at w = 2^-16.
        let behind = v(0.0, 0.0, 0.0, -1.0, 0.0);
        let [_, q] = clip_line(&a, &behind, false).unwrap();
        assert!(f(q.pos[3]) > 0.0);
    }
}
