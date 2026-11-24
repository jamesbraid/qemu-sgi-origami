// SPDX-License-Identifier: BSD-3-Clause

//! HPC1, the Indigo's peripheral controller; contract in
//! docs/system/mips/sgi/hardware/hpc1.rst.

pub mod device;
pub mod dsp;
pub mod enet_dma;
pub mod regs;
pub mod scsi_dma;
pub mod state;

pub const TYPE_SGI_HPC1: &::std::ffi::CStr = c"sgi-hpc1";
