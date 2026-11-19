// SPDX-License-Identifier: BSD-3-Clause
//! Primitive assembly beyond triangle lists. Quads, quad strips and polygons become triangles.
//! *Approximation*: no source says which diagonal the chip cuts a quad on; it matters only for
//! attributes that vary across the quad, and GL's order is used.

pub const TRI_LIST: u32 = 4;
pub const TRI_FAN: u32 = 5;
pub const TRI_STRIP: u32 = 6;
pub const QUADS: u32 = 13;
pub const QUAD_STRIP: u32 = 14;
pub const POLYGON: u32 = 15;

/// Whether the primitive type is one the engine assembles.
pub fn supported(prim: u32) -> bool {
    matches!(prim, TRI_LIST..=TRI_STRIP | QUADS..=POLYGON)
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

#[cfg(test)]
mod tests {
    use super::*;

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
    fn a_polygon_is_a_fan_and_other_primitives_are_not_triangles() {
        assert_eq!(triangles(POLYGON, 5), triangles(TRI_FAN, 5));
        assert!(triangles(2, 2).is_none() && !supported(7) && !supported(11));
    }
}
