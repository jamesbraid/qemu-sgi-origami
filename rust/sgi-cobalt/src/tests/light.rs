// SPDX-License-Identifier: BSD-3-Clause
//! Lighting: the arithmetic `light.rs` documents, pinned by the pixel a lit
//! triangle leaves. The packets take the form of the OpenGL driver's lit
//! cube stream (cobalt readings, opengl-triangle-path.md).

use super::*;

const H_NMAT: u32 = 0x0242_1120;
const H_FLAGS: u32 = 0x0021_0020;
const H_MVP: u32 = 0x0041_1200;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_LIGHT_MODE: u32 = 0x0526_0020;
const H_SCENE: u32 = 0x0546_1060;
const H_EMISSION_FRONT: u32 = 0x05a6_4060;
const H_EMISSION_BACK: u32 = 0x0606_7060;
const H_AMB_DIFF_FRONT: u32 = 0x0666_a0e0;
const H_AMB_DIFF_BACK: u32 = 0x0747_10e0;
const H_DIFFUSE_FRONT: u32 = 0x06c6_d080;
const H_SPEC_FRONT: u32 = 0x0827_8080;
const H_SPEC_BACK: u32 = 0x08a7_c080;
const H_CUR_COLOUR: u32 = 0x0928_0080;
const H_LIGHT_VEC: u32 = 0x09a9_00c0;
const H_LIGHT_COL: u32 = 0x0ca9_6120;
const H_LIGHT_SCALAR: u32 = 0x1129_f020;
const H_CUR_NORMAL: u32 = 0x19a8_5060;
const H_PORT_B: u32 = 0x18c3_3060;
const TRIANGLES: u32 = 3 << 29;

/// Lighting-mode word with lighting on: the bits the OpenGL driver sets.
const LIGHTING: u32 = 1 << 23;
const SPECULAR: u32 = 1 << 25;
const NORMALISE: u32 = 1 << 26;
const LIGHT0: u32 = 1 << 27;
const LIGHT1: u32 = 1 << 28;
const TWO_SIDED: u32 = 1 << 31;

fn fl(v: &[f32]) -> impl Iterator<Item = u32> + '_ {
    v.iter().map(|x| x.to_bits())
}

#[derive(Clone)]
struct Material {
    emission: [f32; 3],
    ambient: [f32; 3],
    diffuse: [f32; 4],
    specular: [f32; 3],
    shine: f32,
}

#[derive(Clone, Copy)]
struct Light {
    l: [f32; 3],
    h: [f32; 3],
    ambient: [f32; 3],
    diffuse: [f32; 3],
    specular: [f32; 3],
    scalar: f32,
}

/// A light at the viewer's side, half way between the viewer and the light.
const KEY: Light = Light {
    l: [0.0, 0.0, 1.0],
    h: [0.6, 0.0, 0.8],
    ambient: [0.1; 3],
    diffuse: [1.0; 3],
    specular: [0.5; 3],
    scalar: 1.0,
};

const OFF: Light = Light {
    l: [0.0; 3],
    h: [0.0; 3],
    ambient: [0.0; 3],
    diffuse: [0.0; 3],
    specular: [0.0; 3],
    scalar: 0.0,
};

struct Lit {
    mode: u32,
    nmat: [f32; 9],
    scene: [f32; 3],
    front: Material,
    back: Material,
    lights: [Light; 4],
    /// The normal of every vertex, or none to take the current normal.
    normal: Option<[f32; 3]>,
    /// A colour for every vertex: the host colour of a lit vertex.
    colour: Option<[f32; 4]>,
    /// The viewport, and the vertices as x, y, z, w.
    viewport: [f32; 6],
    verts: [[f32; 4]; 3],
    /// The draw flags, the pixel-pipe mode word, and the pixel to read.
    flags: u32,
    pipe: u32,
    at: (u64, u64),
    /// A vector block for light 1 before each vertex.
    vec1: Option<[[f32; 6]; 3]>,
    /// Packets sent after the lighting state and before the vertices.
    extra: Vec<u32>,
}

impl Lit {
    fn new(mode: u32) -> Lit {
        let front = Material {
            emission: [0.0; 3],
            ambient: [0.2, 0.4, 0.6],
            diffuse: [0.5, 0.25, 0.125, 1.0],
            specular: [1.0; 3],
            shine: 10.0,
        };
        let back = Material {
            ambient: [0.1; 3],
            diffuse: [0.0, 0.5, 0.0, 0.75],
            specular: [0.0; 3],
            shine: 1.0,
            ..front.clone()
        };
        Lit {
            mode: mode | LIGHTING,
            nmat: [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0],
            scene: [0.0; 3],
            front,
            back,
            lights: [KEY, OFF, OFF, OFF],
            normal: Some([0.0, 0.0, 1.0]),
            colour: None,
            viewport: [1.0, 1.0, 1.0, 0.0, 0.0, 0.0],
            verts: [
                [2.0, 2.0, 0.0, 1.0],
                [30.0, 2.0, 0.0, 1.0],
                [2.0, 30.0, 0.0, 1.0],
            ],
            flags: 0x8000_0000,
            pipe: 0,
            at: (8, 8),
            vec1: None,
            extra: Vec::new(),
        }
    }

    fn state(&self) -> Vec<u32> {
        let mut p = vec![H_NMAT];
        p.extend(fl(&self.nmat));
        p.extend([H_LIGHT_MODE, self.mode, H_SCENE]);
        p.extend(fl(&self.scene));
        for (m, e, ad, sp) in [
            (
                &self.front,
                H_EMISSION_FRONT,
                H_AMB_DIFF_FRONT,
                H_SPEC_FRONT,
            ),
            (&self.back, H_EMISSION_BACK, H_AMB_DIFF_BACK, H_SPEC_BACK),
        ] {
            p.push(e);
            p.extend(fl(&m.emission));
            p.push(ad);
            p.extend(fl(&m.ambient));
            p.extend(fl(&m.diffuse));
            p.push(sp);
            p.extend(fl(&m.specular));
            p.extend(fl(&[m.shine]));
        }
        for (i, l) in self.lights.iter().enumerate() {
            let i = i as u32;
            p.push(H_LIGHT_VEC | i);
            p.extend(fl(&l.l).chain(fl(&l.h)));
            p.push(H_LIGHT_COL | i);
            p.extend(fl(&l.ambient).chain(fl(&l.diffuse)).chain(fl(&l.specular)));
            p.extend([H_LIGHT_SCALAR | i, l.scalar.to_bits()]);
        }
        p
    }

    /// Draw the triangle, front facing or, with its last two vertices
    /// swapped, back facing, and return the pixel `at`.
    fn draw(&self, r: &mut Rig, back_facing: bool) -> u32 {
        let mut p = setup(FMT32, self.pipe);
        p.push(H_VIEWPORT);
        p.extend(fl(&self.viewport));
        p.extend([H_FLAGS, self.flags]);
        p.extend(self.state());
        p.extend(&self.extra);
        p.extend([H_PRIM, TRIANGLES]);
        let mut order = [0, 1, 2];
        if back_facing {
            order.swap(1, 2);
        }
        for k in order {
            if let Some(v) = &self.vec1 {
                p.push(H_LIGHT_VEC | 1);
                p.extend(fl(&v[k]));
            }
            let (mut mask, mut words) = (0, Vec::new());
            if let Some(c) = self.colour {
                mask |= 2;
                words.extend(fl(&c));
            }
            if let Some(n) = self.normal {
                mask |= 4;
                words.extend(fl(&n));
            }
            let [x, y, z, w] = self.verts[k];
            if self.flags >> 30 & 1 == 0 {
                mask |= 0x10;
                words.push(w.to_bits());
            }
            words.extend(fl(&[x, y, z]));
            p.push(H_PORT_B | mask);
            p.extend(words);
        }
        r.run(&p);
        r.get(4, self.at.0, self.at.1)
    }

    fn pixel(&self, back_facing: bool) -> u32 {
        self.draw(&mut Rig::new(), back_facing)
    }
}

/// Twelve lit triangles, two to a face of a cube with a normal each, side by side.
pub(super) fn lit_cube(r: &mut Rig) {
    let normals = [
        [0.0, 0.0, 1.0],
        [0.0, 0.0, -1.0],
        [1.0, 0.0, 0.0],
        [-1.0, 0.0, 0.0],
        [0.0, 1.0, 0.0],
        [0.0, -1.0, 0.0],
    ];
    for (i, n) in normals.iter().enumerate() {
        for k in 0..2 {
            let mut l = Lit::new(SPECULAR | NORMALISE | LIGHT0);
            let o = 20.0 * (2 * i + k) as f32;
            l.normal = Some(*n);
            l.verts = [
                [2.0 + o, 2.0, 0.0, 1.0],
                [60.0 + o, 10.0, 0.0, 1.0],
                [10.0 + o, 60.0, 0.0, 1.0],
            ];
            l.draw(r, k == 1);
        }
    }
}

fn front(l: &Lit) -> u32 {
    l.pixel(false)
}

#[test]
fn a_light_adds_ambient_diffuse_and_specular_terms() {
    // Light 0 head on, half vector 0.8 from the normal, shininess 10.
    let all = front(&Lit::new(LIGHT0 | NORMALISE | SPECULAR));
    assert_eq!(all, 0x9258_3dff);
    // Without the specular bit the same light has no specular term.
    assert_eq!(front(&Lit::new(LIGHT0 | NORMALISE)), 0x854a_2fff);
    // A light edge-on to the surface adds no specular term, whatever its half vector.
    let mut edge = Lit::new(LIGHT0 | NORMALISE | SPECULAR);
    edge.lights[0].l = [1.0, 0.0, 0.0];
    assert_eq!(
        front(&edge),
        front(&Lit {
            mode: edge.mode & !SPECULAR,
            ..edge
        })
    );
}

#[test]
fn the_specular_exponent_is_the_shininess_rounded_to_an_integer() {
    let with = |shine: f32| {
        let mut l = Lit::new(LIGHT0 | NORMALISE | SPECULAR);
        l.lights[0].h = [0.0, 0.0, 0.5];
        l.lights[0].specular = [1.0; 3];
        l.front.shine = shine;
        front(&l)
    };
    // 0.5 cubed against 0.5 squared; an exponent of 0 gives the full light.
    assert_eq!(with(2.5), 0xa46a_4fff);
    assert_eq!(with(2.4), 0xc48a_6fff);
    assert_eq!(with(0.0), 0xffff_ffff);
}

#[test]
fn the_scalar_scales_the_light_and_a_negative_one_switches_it_off() {
    let mut l = Lit::new(LIGHT0 | NORMALISE | SPECULAR);
    l.lights[0].scalar = 0.5;
    assert_eq!(front(&l), 0x492c_1eff);
    // Scene ambient alone is what is left, as with no light enabled.
    l.scene = [0.25; 3];
    let alone = front(&Lit {
        scene: [0.25; 3],
        ..Lit::new(NORMALISE)
    });
    l.lights[0].scalar = -1.0;
    assert_eq!(front(&l), alone);
}

#[test]
fn the_normal_is_scaled_to_unit_length_only_when_the_mode_word_says_so() {
    let mut l = Lit::new(LIGHT0 | NORMALISE | SPECULAR);
    l.normal = Some([0.0, 0.0, 2.0]);
    assert_eq!(front(&l), 0x9258_3dff);
    l.mode &= !NORMALISE;
    assert_eq!(front(&l), 0xffff_cfff);
}

#[test]
fn the_eye_normal_is_floored_not_rounded() {
    // Multiples of 1/512 leave a half in the last Q16 place of some products;
    // from a separate restatement of the arithmetic. Rounding gives 0x140e18ff.
    let mut l = Lit::new(LIGHT0);
    l.nmat = [
        -0.425_781_25,
        -0.367_187_5,
        0.621_093_75,
        -0.394_531_25,
        0.628_906_25,
        -0.101_562_5,
        0.636_718_75,
        0.949_218_75,
        -0.796_875,
    ];
    l.normal = Some([-0.367_187_5, -0.029_296_875, -229.0 / 512.0]);
    l.lights[0] = Light {
        l: [0.375, 0.375, 0.875],
        diffuse: [1.0; 3],
        scalar: 1.0,
        ..OFF
    };
    l.front.diffuse = [0.75, 0.5, 0.875, 1.0];
    assert_eq!(front(&l), 0x140d_18ff);
}

#[test]
fn a_vertex_without_a_normal_takes_the_current_normal() {
    let mut l = Lit::new(LIGHT0 | NORMALISE | SPECULAR);
    l.normal = None;
    l.extra = vec![H_CUR_NORMAL, 0, 0, 1.0f32.to_bits()];
    assert_eq!(front(&l), 0x9258_3dff);
}

#[test]
fn emission_the_host_colour_and_the_alpha_sum_reach_the_colour() {
    let mut l = Lit::new(0);
    l.front.emission = [0.1, 0.2, 0.3];
    l.front.diffuse = [0.0, 0.0, 0.0, 0.5];
    assert_eq!(front(&l), 0x1933_4c80);
    // The host colour comes from the current colour, and its alpha adds to the
    // diffuse alpha. Red is 1.4 less 0.3, above 1; clamping first would leave 0.7.
    let mut l = Lit::new(0);
    l.front.diffuse[3] = 0.5;
    l.scene = [2.0, 0.5, 0.5];
    l.front.ambient = [0.7; 3];
    l.extra = vec![H_CUR_COLOUR];
    l.extra.extend(fl(&[-0.3, 0.25, 0.0, 0.25]));
    assert_eq!(front(&l), 0xff99_59bf);
    // A vertex's own colour is the host colour too.
    let mut l = Lit::new(0);
    l.scene = [1.0; 3];
    l.front.ambient = [0.25, 0.5, 0.75];
    l.colour = Some([0.125, 0.25, 0.0, 0.0]);
    assert_eq!(front(&l), 0x60bf_bfff);
}

#[test]
fn instance_one_on_the_diffuse_block_makes_the_ambient_follow_it() {
    let mut l = Lit::new(0);
    l.scene = [1.0; 3];
    l.extra = vec![H_DIFFUSE_FRONT | 1];
    l.extra.extend(fl(&[0.25, 0.5, 0.75, 1.0]));
    assert_eq!(front(&l), 0x40_80_bf_ff);
    // Instance 0 leaves the ambient colour as it was.
    l.extra[0] = H_DIFFUSE_FRONT;
    assert_eq!(front(&l), 0x33_66_99_ff);
}

#[test]
fn two_sided_lighting_lights_a_back_facing_triangle_with_the_back_material() {
    // The light is behind the surface: only a reversed normal meets it.
    let behind = Light {
        l: [0.0, 0.0, -1.0],
        h: [0.0, 0.0, -1.0],
        ..KEY
    };
    let mut l = Lit::new(LIGHT0 | NORMALISE | TWO_SIDED | SPECULAR);
    l.lights[0] = behind;
    assert_eq!(l.pixel(false), 0x050a_0fff);
    assert_eq!(l.pixel(true), 0x0382_03bf);
    // One-sided lighting gives a back-facing triangle the front colour.
    l.mode &= !TWO_SIDED;
    assert_eq!(l.pixel(true), 0x050a_0fff);
}

#[test]
fn the_specular_only_bit_is_logged_once_and_ignored() {
    let l = Lit::new(LIGHT0 | NORMALISE | 1 << 24);
    let mut r = Rig::new();
    let drawn = [l.draw(&mut r, false), l.draw(&mut r, false)];
    let lines = r
        .ram
        .log
        .iter()
        .filter(|(k, m)| *k == LogKind::Unimp && m.contains("specular-only"))
        .count();
    assert_eq!(lines, 1);
    assert_eq!(drawn, [front(&Lit::new(LIGHT0 | NORMALISE)); 2]);
}

#[test]
fn light_one_takes_its_vector_from_the_packet_before_each_vertex() {
    // The driver's form for a positional light: flat shading takes the last
    // vertex, whose vector faces the normal; the first two face away.
    let away = [0.0, 0.0, -1.0, 0.0, 0.0, 0.0];
    let toward = [0.0, 0.0, 1.0, 0.0, 0.0, 0.0];
    let mut l = Lit::new(LIGHT1 | NORMALISE);
    l.lights = [
        OFF,
        Light {
            diffuse: [1.0; 3],
            scalar: 1.0,
            ..OFF
        },
        OFF,
        OFF,
    ];
    l.vec1 = Some([away, away, toward]);
    let lit = l.pixel(false);
    l.vec1 = Some([toward, toward, away]);
    assert_ne!(lit, l.pixel(false));
    assert_eq!(lit, 0x8040_20ff);
}

/// The first face of the driver's lit cube as its stream sends it: a
/// directional light and a positional one, vectors per vertex for the second.
fn cube_face() -> Lit {
    let bits = f32::from_bits;
    let mut l = Lit::new(LIGHT0 | LIGHT1 | NORMALISE | SPECULAR);
    l.nmat = [
        0x3f78_47d9,
        0x3cf7_04de,
        0x3e77_a626,
        0x3cf7_04de,
        0x3f78_47d9,
        0xbe77_a626,
        0xbe77_a626,
        0x3e77_a626,
        0x3f70_8fb2,
    ]
    .map(bits);
    l.scene = [0.15; 3];
    for m in [&mut l.front, &mut l.back] {
        (m.ambient, m.diffuse) = ([0.8, 0.5, 0.2], [0.8, 0.5, 0.2, 1.0]);
        m.shine = 30.0;
    }
    l.lights[0] = Light {
        l: [0x3ef8_5b39, 0x3ef8_5b39, 0x3f3a_446b].map(bits),
        h: [0x3e85_9c13, 0x3e85_9c13, 0x3f6d_edd5].map(bits),
        ambient: [0.0; 3],
        diffuse: [1.0, 0.9, 0.8],
        specular: [1.0; 3],
        scalar: 1.0,
    };
    l.lights[1] = Light {
        diffuse: [0.2, 0.4, 1.0],
        scalar: 1.0,
        ..OFF
    };
    l.normal = Some([1.0, 0.0, 0.0]);
    l.viewport = [160.0, -120.0, 0.5, 160.0, 120.0, 0.5];
    l.verts = [
        [-1.30783, -1.3478, 4.67962, 6.13871],
        [-1.19136, 2.39846, 4.25194, 5.75175],
        [-0.257172, 1.46428, 2.59017, 4.24825],
    ];
    let half = [0.0; 3];
    let v = |a: [u32; 3]| [a.map(bits), half].concat().try_into().unwrap();
    l.vec1 = Some([
        v([0xbe4a_d1dc, 0x3e13_2fe6, 0x3f78_373c]),
        v([0xbe5e_6fd6, 0xbd91_b8f3, 0x3f79_38f7]),
        v([0xbead_b9f4, 0xbc9c_60a7, 0x3f70_c364]),
    ]);
    l.at = (135, 100);
    l
}

#[test]
fn the_lit_cube_face_of_the_catalogue_takes_its_eye_normal_from_the_matrix() {
    let l = cube_face();
    assert_eq!(front(&l), 0x5e37_14ff);
    // A matrix read by columns turns the normal the other way, towards the light.
    let mut t = cube_face();
    t.nmat = [
        t.nmat[0], t.nmat[3], t.nmat[6], t.nmat[1], t.nmat[4], t.nmat[7], t.nmat[2], t.nmat[5],
        t.nmat[8],
    ];
    assert_ne!(front(&t), front(&l));
}

#[test]
fn object_coordinates_get_eye_normals_from_the_same_matrix() {
    // Flags 11 with an identity matrix place the divided vertices as clip
    // coordinates do; the lit colour must not depend on the mode.
    let clip = cube_face();
    let mut l = cube_face();
    l.flags = 0xc000_0000;
    l.verts = clip.verts.map(|[x, y, z, w]| [x / w, y / w, z / w, 1.0]);
    l.extra = vec![H_MVP];
    l.extra.extend(fl(&[
        1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0,
    ]));
    assert_eq!(front(&l), front(&clip));
}

#[test]
fn separate_specular_adds_the_hosts_secondary_colour_after_the_lighting() {
    // The driver clears lighting bit 25, sets pixel-pipe bit 17 and sends the
    // specular sum itself before each vertex.
    let plain = front(&Lit::new(LIGHT0 | NORMALISE));
    let mut l = Lit::new(LIGHT0 | NORMALISE);
    l.pipe = 1 << 17;
    l.extra = vec![0x190b_1020, 0x2040_6000];
    assert_eq!(plain, 0x854a_2fff);
    assert_eq!(front(&l), 0xa58a_8fff);
}
