// SPDX-License-Identifier: BSD-3-Clause

//! HPC1, the Indigo's peripheral controller: the endian byte, a parallel
//! pointer, the serial EEPROM and the board revision; the rest is logged.

pub mod device;
pub mod enet_dma;
pub mod regs;
pub mod scsi_dma;
pub mod state;

pub const TYPE_SGI_HPC1: &::std::ffi::CStr = c"sgi-hpc1";
