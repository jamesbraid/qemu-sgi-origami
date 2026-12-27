// SPDX-License-Identifier: BSD-3-Clause
//! PM4 packet headers (AMD R5xx Acceleration, section 6.1) and the type-3
//! opcodes this engine accepts.

/// A decoded header. `body` counts the dwords that follow it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Header {
    /// `count + 1` register writes from byte offset `reg`, to consecutive
    /// registers or, with `one_reg`, all to the same one.
    Type0 {
        reg: u32,
        body: u32,
        one_reg: bool,
    },
    /// One write each to two registers.
    Type1 {
        reg1: u32,
        reg2: u32,
    },
    /// Filler; only the type bits matter.
    Type2,
    Type3 {
        opcode: u8,
        body: u32,
    },
}

pub fn decode(h: u32) -> Header {
    let count = h >> 16 & 0x3fff;
    match h >> 30 {
        0 => Header::Type0 {
            reg: (h & 0x1fff) << 2,
            body: count + 1,
            one_reg: h & 1 << 15 != 0,
        },
        1 => Header::Type1 {
            reg1: (h & 0x7ff) << 2,
            reg2: (h >> 11 & 0x7ff) << 2,
        },
        2 => Header::Type2,
        _ => Header::Type3 {
            opcode: (h >> 8) as u8,
            body: count + 1,
        },
    }
}

impl Header {
    pub fn body(&self) -> u32 {
        match *self {
            Header::Type0 { body, .. } | Header::Type3 { body, .. } => body,
            Header::Type1 { .. } => 2,
            Header::Type2 => 0,
        }
    }
}

/// Type-3 opcodes the IRIX R300 driver emits with a public name (AMD R5xx guide, Linux headers);
/// four more have none (`unmodelled`). Layouts: *software expectation*, see the manual page.
pub mod op {
    pub const NOP: u8 = 0x10;
    pub const SET_SCISSORS: u8 = 0x1e;
    pub const WAIT_FOR_IDLE: u8 = 0x26;
    pub const DRAW_VBUF: u8 = 0x28;
    pub const DRAW_IMMD: u8 = 0x29;
    pub const DRAW_INDX: u8 = 0x2a;
    pub const LOAD_VBPNTR: u8 = 0x2f;
    pub const CLEAR_ZMASK: u8 = 0x32;
    pub const INDX_BUFFER: u8 = 0x33;
    pub const DRAW_VBUF_2: u8 = 0x34;
    pub const DRAW_IMMD_2: u8 = 0x35;
    pub const DRAW_INDX_2: u8 = 0x36;
    pub const CLEAR_HIZ: u8 = 0x37;
    pub const CLEAR_CMASK: u8 = 0x38;
    pub const BITBLT_MULTI: u8 = 0x9b;
    pub const UNNAMED_1B: u8 = 0x1b;
    pub const UNNAMED_2B: u8 = 0x2b;
    pub const UNNAMED_2D: u8 = 0x2d;
    pub const UNNAMED_30: u8 = 0x30;

    /// The fewest body dwords a packet needs, where a document gives its
    /// layout; the others take whatever the header says.
    pub fn min_body(opcode: u8) -> u32 {
        match opcode {
            SET_SCISSORS => 2,
            DRAW_VBUF | DRAW_IMMD | DRAW_INDX => 2,
            DRAW_VBUF_2 | DRAW_IMMD_2 | DRAW_INDX_2 | LOAD_VBPNTR => 1,
            INDX_BUFFER | CLEAR_ZMASK | CLEAR_HIZ | CLEAR_CMASK => 3,
            BITBLT_MULTI => 4,
            _ => 0,
        }
    }

    /// Why the engine refuses an opcode the IRIX driver emits: what it carries, and that no public
    /// source gives its meaning (*unknown*), so a model would invent behaviour.
    pub fn unmodelled(opcode: u8) -> Option<&'static str> {
        Some(match opcode {
            UNNAMED_1B => {
                "the IRIX driver sends three dwords after its 2D blit set-up, a source position, a destination position and a size, but no source gives the packet a meaning"
            }
            UNNAMED_2B => {
                "the IRIX driver sends six dwords per vertex, position and normal, for immediate-mode arrays, but no source gives the packet a meaning"
            }
            UNNAMED_2D => {
                "the IRIX driver sends three dwords per vertex, a position, for immediate-mode arrays, but no source gives the packet a meaning"
            }
            UNNAMED_30 => {
                "the IRIX driver builds the header in its embedded immediate-mode set-up, and no source gives it a layout or a meaning"
            }
            _ => return None,
        })
    }
}
