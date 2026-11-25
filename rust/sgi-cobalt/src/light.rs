// SPDX-License-Identifier: BSD-3-Clause
//! The lighting registers: where each block of the lighting run sits in
//! `State::lt`, a word per float, as `B` 0x60 onward lays the run out.

/// Indices into `State::lt`.
pub mod word {
    pub const AMBIENT_FRONT: usize = 10;
    pub const DIFFUSE_FRONT: usize = 13;
    pub const AMBIENT_BACK: usize = 17;
    pub const DIFFUSE_BACK: usize = 20;
}
