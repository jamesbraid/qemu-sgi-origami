// SPDX-License-Identifier: BSD-3-Clause

//! SGI Cobalt rendering engine, the Visual Workstation's 2D and 3D engine.
//!
//! The QEMU side of the engine in `rust/hw/i386/sgi`: it decodes the window,
//! lends the engine guest memory and carries the interrupt line. Rated in
//! `docs/system/i386/sgi/rendering-engine.rst`.

pub mod device;

pub const TYPE_SGI_COBALT_ENGINE: &::std::ffi::CStr = c"sgi-cobalt-engine";
