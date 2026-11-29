// SPDX-License-Identifier: BSD-3-Clause
//! Adapter support for the parity tests. The R300 GPU back end itself is
//! `ati_r300::gpu`; this package keeps the raw-wgpu helper the soft-float
//! kernel tests use.

#![allow(clippy::chunks_exact_to_as_chunks)]

pub mod common;
