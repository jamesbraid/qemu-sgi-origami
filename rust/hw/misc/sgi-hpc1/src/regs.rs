// @generated from devices/hpc1/registers.toml by defs-gen - do not edit, change the source
// SPDX-License-Identifier: BSD-3-Clause
// defs-gen 5
// input sha256 4f11fc35a7a4c3253da1a0ff34a4c0c46cbb2afd1d9dcc1656a51bb19bbaf504
// SGI HPC1 peripheral controller (Indigo, R3000 and R4000 boards)
#![allow(dead_code)]
#![allow(clippy::doc_markdown)]
#![cfg_attr(rustfmt, rustfmt_skip)]

pub mod enums {
    pub mod scsi_direction {
        pub const TO_DEVICE: u32 = 0; // established
        pub const TO_MEMORY: u32 = 1; // established
        #[derive(Debug, Clone, Copy, PartialEq, Eq)]
        pub enum Value {
            ToDevice,
            ToMemory,
            Other(u32),
        }
        impl Value {
            pub const fn from_raw(v: u32) -> Self {
                match v {
                    0 => Self::ToDevice,
                    1 => Self::ToMemory,
                    _ => Self::Other(v),
                }
            }
            pub const fn raw(self) -> u32 {
                match self {
                    Self::ToDevice => 0,
                    Self::ToMemory => 1,
                    Self::Other(v) => v,
                }
            }
        }
    }
}

/// The word at the window base. Software probes it with a guarded read to find out whether a controller is present at the slot; what the word holds is no (inferred)
pub mod enet_presence {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x0;
}
/// Transmit count register. The driver's register dump prints it and nothing writes it; its meaning is not settled. (unknown)
pub mod enet_xmit_count {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x8;
}
/// Current transmit buffer pointer, by the dump label. Read by the register dump only; no driver writes it. (unknown)
pub mod enet_xmit_cur_buf {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xc;
}
/// Next transmit buffer descriptor pointer: the physical address of the descriptor the transmit channel fetches next. Software writes the first posted de (established)
pub mod enet_xmit_next_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x10;
}
/// Transmit byte count of the descriptor in progress. Named by the dump and by the public driver; no driver reads it in a decision. (inferred)
pub mod enet_xbc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x14;
}
/// Transmit FIFO pointer, by the dump label. Only dumped. (unknown)
pub mod enet_xmit_fifo_ptr {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x18;
}
/// Transmit FIFO data port, by the dump label. Only dumped. (unknown)
pub mod enet_xmit_fifo_data {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1c;
}
/// Current transmit buffer descriptor pointer. The drivers load it with the same address as the next-descriptor pointer when they start or restart the ch (established)
pub mod enet_xmit_cur_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x20;
}
/// Current first transmit buffer descriptor pointer: the first descriptor of the frame being sent. Written with the first posted descriptor at a restart. (established)
pub mod enet_xmit_cur_first_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x24;
}
/// Previous first transmit buffer descriptor pointer: the first descriptor of the frame before the one in progress. The shipped code reads it as a second (inferred)
pub mod enet_xmit_prev_first_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x28;
}
/// Receive interrupt delay count. Bit 24 set (0x01000000) disables the delay; the shipped driver writes that value at initialisation and writes its tunab (established)
pub mod enet_intdelay {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x2c;
}
/// Transmit status and channel start. Bit 22 starts the transmit channel when written one and reads one while the channel is running. The bits above it c (established)
pub mod enet_xmit_status {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x34;
    pub mod seeq_tx_status_high { // bits 23:23, inferred
        pub const SHIFT: u32 = 23;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod tx_active { // bits 22:22, established
        pub const SHIFT: u32 = 22;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod seeq_tx_status_low { // bits 21:16, inferred
        pub const SHIFT: u32 = 16;
        pub const MASK: u32 = 0x3f;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Receive status and channel start. Bit 14 starts the receive channel when written one and reads one while it runs; the other bits of the upper byte car (established)
pub mod enet_rcv_status {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x38;
    pub mod seeq_rx_status_high { // bits 15:15, inferred
        pub const SHIFT: u32 = 15;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod rx_active { // bits 14:14, established
        pub const SHIFT: u32 = 14;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod seeq_rx_status_low { // bits 13:8, inferred
        pub const SHIFT: u32 = 8;
        pub const MASK: u32 = 0x3f;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Ethernet channel control: reset, interrupt clear and loopback. Reading bit 1 reports a pending interrupt. (established)
pub mod enet_ctl {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x3c;
    pub mod clear_overflow { // bits 3:3, inferred
        pub const SHIFT: u32 = 3;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod bit2 { // bits 2:2, unknown
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod clear_int { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod reset { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Receive count register, by the dump label. Only dumped. (unknown)
pub mod enet_rcv_count {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x44;
}
/// Receive byte count of the descriptor in progress. (inferred)
pub mod enet_rbc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x48;
}
/// Current receive buffer pointer, by the dump label. (inferred)
pub mod enet_rcv_cur_buf {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x4c;
}
/// Next receive buffer descriptor pointer: physical address of the first descriptor the receive channel fetches. Software writes the head of the ring her (established)
pub mod enet_rcv_next_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x50;
}
/// Current receive buffer descriptor pointer. The shipped driver loads it with the ring head at start and its watchdog reads it to see whether the channe (established)
pub mod enet_rcv_cur_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x54;
}
/// Receive FIFO pointer, by the dump label. The PROM's early test stores the byte 0x5a to its low byte lane and reads the register after it, without a re (unknown)
pub mod enet_rcv_fifo_ptr {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x58;
}
/// Receive FIFO data port, by the dump label. (unknown)
pub mod enet_rcv_fifo_data {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x5c;
}
/// SCSI channel byte count of the descriptor being moved. The channel loads it from the descriptor; software does not write it in normal operation. (established)
pub mod scsi_bc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x88;
}
/// SCSI channel current buffer pointer: the physical address of the data being moved, loaded from a descriptor. (established)
pub mod scsi_cbp {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x8c;
}
/// SCSI next descriptor pointer. Software writes the physical address of the first descriptor, then the control register with the start bit; the channel  (established)
pub mod scsi_next_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x90;
}
/// SCSI channel control. The reset bit holds the WD33C93 chip in reset while set. The flush bit drains the channel FIFO and the start bit reads one while (established)
pub mod scsi_ctrl {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x94;
    pub mod start { // bits 7:7, established
        pub const SHIFT: u32 = 7;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod direction { // bits 4:4, established
        pub const SHIFT: u32 = 4;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
        #[allow(unused_imports)]
        pub use super::super::enums::scsi_direction::Value;
    }
    pub mod flush { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod reset { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// SCSI FIFO pointer. The flush routine reads it as a halfword and takes bits 22:16 as the byte count left in the channel FIFO. The kernel's DMA routines (established)
pub mod scsi_fifo_ptr {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x98;
}
/// SCSI FIFO data port. When one to three bytes are left in the channel FIFO, the flush routine reads one word here and copies those bytes out of it. The (established)
pub mod scsi_fifo {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x9c;
}
/// Parallel port byte count with the strobe timing fields. The header gives three seven-bit timing fields at bits 30:24, 22:16 and 14:8; the driver store (established)
pub mod par_bc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xa8;
    pub mod strobe_min { // bits 30:24, inferred
        pub const SHIFT: u32 = 24;
        pub const MASK: u32 = 0x7f;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod strobe_lead { // bits 22:16, inferred
        pub const SHIFT: u32 = 16;
        pub const MASK: u32 = 0x7f;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod strobe_trail { // bits 14:8, inferred
        pub const SHIFT: u32 = 8;
        pub const MASK: u32 = 0x7f;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Parallel current buffer pointer. The PROM's power-on test writes a walking one from bit 27 down to bit 0 and reads each value back, so at least the lo (established)
pub mod par_cbp {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xac;
}
/// Parallel next descriptor pointer: the physical address of the first descriptor, written before the control register. (established)
pub mod par_next_desc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xb0;
}
/// Parallel port control. (established)
pub mod par_ctrl {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xb4;
    pub mod start { // bits 7:7, established
        pub const SHIFT: u32 = 7;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod flush { // bits 6:6, established
        pub const SHIFT: u32 = 6;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod ignore_ack { // bits 5:5, inferred
        pub const SHIFT: u32 = 5;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod to_memory { // bits 4:4, established
        pub const SHIFT: u32 = 4;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod soft_ack { // bits 3:3, established
        pub const SHIFT: u32 = 3;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod polarity { // bits 2:2, inferred
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod interrupt { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod reset { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Parallel FIFO status. Bits 22:16 hold the number of bytes still in the port FIFO; the stop routine drains that many bytes by hand when the count is un (inferred)
pub mod par_fifo {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xb8;
}
/// Parallel DMA configuration, named by the NetBSD header only. No shipped object touches it. (unknown)
pub mod par_dmacfg {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xbc;
}
/// DMA byte order of each channel and the controller revision. A set bit makes that channel's DMA words and descriptors little-endian; clear leaves them  (established)
pub mod endian {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xc0;
    pub mod revision { // bits 7:6, inferred
        pub const SHIFT: u32 = 6;
        pub const MASK: u32 = 0x3;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod dsp_little { // bits 4:4, established
        pub const SHIFT: u32 = 4;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod par_little { // bits 3:3, established
        pub const SHIFT: u32 = 3;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod scsi_little { // bits 2:2, established
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod enet_little { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod cpu_little { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// The Ethernet chip's eight registers, one per 32-bit slot with the byte in bits 7:0; register n is at 0x100 plus 4n. Registers 0 to 5 hold the station  (established)
pub mod seeq {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x100;
    pub const COUNT: u32 = 8;
    pub const STRIDE: u64 = 4;
}
/// The WD33C93's address/auxiliary-status port. The chip sits on the 15:8 byte lane of the word: a big-endian byte access is at +2 and a little-endian on (established)
pub mod wd33c93_address {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x120;
    pub mod data { // bits 15:8, established
        pub const SHIFT: u32 = 8;
        pub const MASK: u32 = 0xff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// The WD33C93's data port, on the same byte lane. (established)
pub mod wd33c93_data {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x124;
    pub mod data { // bits 15:8, established
        pub const SHIFT: u32 = 8;
        pub const MASK: u32 = 0xff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Parallel port external status and remote register, one byte in bits 23:16 of the word. A DMA read start stores 1 and a write start stores 3; the reset (established)
pub mod par_status {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x134;
}
/// DSP DMA transfer length in DSP words (the shipped header says SRAM words and 16 bits; the microcode never exceeds 1024, the diagnostics use 48). The D (established)
pub mod dsp_dma_count {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x180;
}
/// Bits 15:0 of the memory-side DMA byte address. A DSP store at y:$ffe1 of a 24-bit value must keep only bits 15:0: the shipped microcode writes an accu (established)
pub mod dsp_gio_low {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x184;
}
/// Bits 27:16 of the memory-side DMA byte address (28 bits in all): the diagnostic writes 0x840 for 0x08400000 and masks the host value with 0xfff; the s (established)
pub mod dsp_gio_high {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x188;
}
/// Start address of the DMA in the DSP's Y-space view of the SRAM, in DSP words, counting up one per word. The diagnostic's host test programs 0xc030, th (established)
pub mod dsp_pbus_addr {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x18c;
}
/// DSP DMA control. (established)
pub mod dsp_dma_ctrl {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x190;
    pub mod folded { // bits 2:2, inferred
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod direction { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod go { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// A free-running 24-bit counter, read only. The shipped microcode timestamps sample times with it and times its own instruction rate against it; the pub (inferred)
pub mod dsp_counter {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x194;
}
/// Handshake transmit word, written by the DSP for the host. A DSP store sets host status bit 1; a host read of this word sets the DSP's own status bit 5 (established)
pub mod dsp_hand_tx {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x198;
}
/// Handshake receive word, written by the host for the DSP. A host store sets the DSP's status bit 6; a DSP read of it sets host status bit 2. (established)
pub mod dsp_hand_rx {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x19c;
}
/// DSP-to-CPU interrupt status: bit 0 end of DMA, bit 1 the DSP wrote the transmit word, bit 2 the DSP read the receive word. A set bit stays set until s (established)
pub mod dsp_int_status {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1a0;
}
/// Enable bits for the three DSP interrupt sources: 1 enables (the shipped header's comment). Both shipped drivers store 6 once the interrupt is hooked,  (established)
pub mod dsp_int_mask {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1a4;
}
/// DSP miscellaneous control, shared with the DSP, which stores 8 or 0x48 through it before each DMA. The PROM stores 9 (reset with 32K SRAM) at start-up (inferred)
pub mod dsp_misc {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1b0;
    pub mod pbus_extend { // bits 6:4, established
        pub const SHIFT: u32 = 4;
        pub const MASK: u32 = 0x7;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod sram_32k { // bits 3:3, established
        pub const SHIFT: u32 = 3;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod irqa_high { // bits 2:2, inferred
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod irqa { // bits 1:1, inferred
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod reset { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// A 16-bit DMA register; the fields are not stated. The microcode and both diagnostics' DSP programs write 0x4100 once at start-up and never read it (th (inferred)
pub mod dsp_burst {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1b4;
}
/// The auxiliary byte: the console LED and the four wires of the serial EEPROM. Bit 0 is shared by the LED and the EEPROM protect-register enable. (established)
pub mod aux {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1bc;
    pub mod eeprom_do { // bits 4:4, established
        pub const SHIFT: u32 = 4;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod eeprom_di { // bits 3:3, established
        pub const SHIFT: u32 = 3;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod eeprom_sk { // bits 2:2, established
        pub const SHIFT: u32 = 2;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod eeprom_cs { // bits 1:1, established
        pub const SHIFT: u32 = 1;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod led_pre { // bits 0:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// The interrupt controller window, 64 bytes at 0x1c0. The registers are in the interrupt controller's own unit; the controller is not part of the HPC1. (established)
pub mod int2_window {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x1c0;
    pub const COUNT: u32 = 16;
    pub const STRIDE: u64 = 4;
}
/// Four 16-byte blocks of 8-bit registers at 0xd00, 0xd10, 0xd20, 0xd30, each register in its own slot with the byte in bits 7:0 (offset +3 big-endian).  (established)
pub mod serial_window {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xd00;
    pub const COUNT: u32 = 16;
    pub const STRIDE: u64 = 4;
}
/// The battery-backed real-time clock window, one 8-bit register per 32-bit slot, accessed by word at the slot. The chip's registers are in its own unit. (established)
pub mod clock_window {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0xe00;
    pub const COUNT: u32 = 32;
    pub const STRIDE: u64 = 4;
}
/// Board revision word, in the modem SRAM space. The kernel inverts the word and takes bits 14:12; bit 15 is the header's marker for the HP1 base board. (established)
pub mod board_rev {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x50000;
    pub mod hp1_marker { // bits 15:15, inferred
        pub const SHIFT: u32 = 15;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod revision_inverted { // bits 14:12, established
        pub const SHIFT: u32 = 12;
        pub const MASK: u32 = 0x7;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// The DSP SRAM, one 24-bit word per 32-bit slot, 128 KB. (established)
pub mod dsp_sram {
    pub const WIDTH: u32 = 32;
    pub const OFFSET: u64 = 0x60000;
    pub const COUNT: u32 = 32768;
    pub const STRIDE: u64 = 4;
}
/// Word 0 of the Ethernet DMA descriptor: flags and byte count. The HPC3 puts the buffer address first and the flags second; the HPC1 order is the revers (established)
pub mod enet_desc_w0 {
    pub const WIDTH: u32 = 32;
    pub mod eop { // bits 31:31, inferred
        pub const SHIFT: u32 = 31;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod own { // bits 30:30, inferred
        pub const SHIFT: u32 = 30;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod intr { // bits 15:15, inferred
        pub const SHIFT: u32 = 15;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod byte_count { // bits 12:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1fff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Word 1 of the Ethernet DMA descriptor: the buffer address with the end-of-chain flag. (established)
pub mod enet_desc_w1 {
    pub const WIDTH: u32 = 32;
    pub mod eochain { // bits 31:31, established
        pub const SHIFT: u32 = 31;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod buffer { // bits 27:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0xfffffff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Word 2 of the Ethernet DMA descriptor. (established)
pub mod enet_desc_w2 {
    pub const WIDTH: u32 = 32;
    pub mod next { // bits 27:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0xfffffff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Word 0 of the SCSI and parallel DMA descriptor. A descriptor is three hardware words in a 16-byte slot; the fourth word is software-only. The words ar (established)
pub mod scsi_desc_w0 {
    pub const WIDTH: u32 = 32;
    pub mod byte_count { // bits 12:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0x1fff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Word 1 of the SCSI and parallel DMA descriptor. (established)
pub mod scsi_desc_w1 {
    pub const WIDTH: u32 = 32;
    pub mod eochain { // bits 31:31, established
        pub const SHIFT: u32 = 31;
        pub const MASK: u32 = 0x1;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
    pub mod buffer { // bits 27:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0xfffffff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
/// Word 2 of the SCSI and parallel DMA descriptor. (established)
pub mod scsi_desc_w2 {
    pub const WIDTH: u32 = 32;
    pub mod next { // bits 27:0, established
        pub const SHIFT: u32 = 0;
        pub const MASK: u32 = 0xfffffff;
        pub const fn get(v: u32) -> u32 {
            (v >> SHIFT) & MASK
        }
        pub const fn set(v: u32, x: u32) -> u32 {
            (v & !(MASK << SHIFT)) | ((x & MASK) << SHIFT)
        }
    }
}
pub const EEPROM_OP_PROTECT_CLEAR: u32 = 0xffff; // established
pub const EEPROM_OP_READ: u32 = 0xc000; // established
pub const EEPROM_OP_WRITE: u32 = 0xa000; // established
pub const EEPROM_OP_WRITE_ALL: u32 = 0x8800; // established
pub const EEPROM_OP_WRITE_DISABLE: u32 = 0x8000; // established
pub const EEPROM_OP_WRITE_ENABLE: u32 = 0x9800; // established
pub const NVRAM_ENET_OFFSET: u32 = 0xfa; // established
pub const NVRAM_REVISION: u32 = 0x6; // established
pub const NVRAM_SIZE: u32 = 0x100; // established
pub const SCSI_START_DMA: u32 = 0x80; // established
pub const SCSI_START_DMA_TO_MEM: u32 = 0x90; // established
