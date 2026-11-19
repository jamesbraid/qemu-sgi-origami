// SPDX-License-Identifier: BSD-3-Clause
//! The R300's programmable units: the vertex unit (PVS) and the fragment
//! unit (US), as a reference interpreter and a WGSL translation of it.
//!
//! The arithmetic is the integer soft-float in [`float`]. Where hardware
//! behaviour is unpublished (rounding, special values, transcendental
//! accuracy) the reference chooses and says so; each choice is graded
//! *approximation* against hardware.

pub mod float;
pub mod fragment;
pub mod vertex;
pub mod wgsl;
pub mod wgsl_lib;
