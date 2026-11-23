// SPDX-License-Identifier: BSD-3-Clause
//! Window offsets, bit fields and packet addresses of the rendering engine,
//! as docs/system/i386/sgi/rendering-engine.rst rates them.

pub const WINDOW_SIZE: u64 = 0x19000;

pub const TLB_BASE: u64 = 0x8000;
pub const TLB_ENTRIES: usize = 2048;
pub const DESC_BASE: u64 = 0xc000;
pub const DESC_ENTRIES: usize = 64;
/// Table entries and descriptors are 8 bytes apart; only the low dword is
/// ever written.
pub const ENTRY_STRIDE: u64 = 8;

pub const EXEC: u64 = 0x10000;
pub const DOORBELL: u64 = 0x10008;
pub const CAUSE: u64 = 0x10018;
pub const ENABLE: u64 = 0x10020;
pub const SCISSOR_MIN: u64 = 0x18138;
pub const SCISSOR_MAX: u64 = 0x18140;
pub const CHAIN_NEXT: u64 = 0x185c0;
pub const CHAIN_THIS: u64 = 0x185c8;
pub const TEX_ID: u64 = 0x185d0;
pub const CTX_DUMP: u64 = 0x18800;
/// The rest of the register file window, kept as plain storage.
pub const FILE_BASE: u64 = 0x18000;

pub const EXEC_START: u32 = 1 << 11;
pub const EXEC_POS_SHIFT: u32 = 12;
/// What start-up writes to say "no node": it is not a start.
pub const POS_NONE: u32 = 0xfffff;
pub const DOORBELL_KICK: u32 = 1 << 10;

/// Set once the outgoing context's dump is done.
pub const CAUSE_DUMP_DONE: u32 = 1 << 31;
/// A node that asked for an interrupt has completed.
pub const CAUSE_PACKET: u32 = 1 << 30;
/// The engine ran out of owned nodes.
pub const CAUSE_IDLE: u32 = 1 << 29;
pub const CAUSE_LINE_MASK: u32 = CAUSE_PACKET | CAUSE_IDLE;

/// A node is a 32-byte header unit, whose first dword is the link word, and
/// then `units` units of packets.
pub const NODE_LINK_OFFSET: u64 = 0;
pub const NODE_DATA_OFFSET: u64 = 0x20;
pub const UNIT: u64 = 32;
pub const LINK_OWNED: u32 = 1;
pub const LINK_INTERRUPT: u32 = 1 << 1;
pub const LINK_SYNC: u32 = 1 << 2;

/// Packet addresses: header bits 31:21.
pub mod addr {
    pub const DRAW_FLAGS: u32 = 0x001;
    pub const BIAS: u32 = 0x021;
    pub const LINE_REPEAT: u32 = 0x023;
    pub const LINE_PATTERN: u32 = 0x024;
    pub const POLY_STIPPLE: u32 = 0x025;
    pub const PRIM_MODE: u32 = 0x0c0;
    pub const PORT_A: u32 = 0x0c5;
    pub const PORT_B: u32 = 0x0c6;
    pub const COLOUR: u32 = 0x0c7;
    pub const MODE: u32 = 0x400;
    pub const SCISSOR: u32 = 0x427;
    pub const COLOUR_FORMAT: u32 = 0x48d;
    pub const BACKGROUND: u32 = 0x48e;
    pub const TEX_ENV: u32 = 0x48f;
    pub const COLOUR_TEST: u32 = 0x492;
    pub const LOGIC_OP: u32 = 0x496;
    pub const TEX_PARAM: u32 = 0x49e;
    pub const CHAIN: u32 = 0x4b8;
    pub const TEX_ID: u32 = 0x4ba;
    pub const CLIP_MASK: u32 = 0x4c1;
    pub const ORIGIN: u32 = 0x4c2;
    pub const CLIP_ID: u32 = 0x4c3;
    pub const FLUSH: u32 = 0x4c4;
    pub const CLEAR: u32 = 0x4ce;
    pub const CLEAR_BANK2: u32 = 0x4f3;
}

/// Pixel-pipe mode word.
pub mod mode {
    pub const LOGIC_OP: u32 = 1 << 24;
    pub const COLOUR_TEST: u32 = 1 << 22;
    pub const PIXEL_XFER: u32 = 1 << 19;
    pub const TEXTURE: u32 = 1 << 18;
    pub const OPAQUE_STIPPLE: u32 = 1 << 15;
    pub const POLY_STIPPLE: u32 = 1 << 14;
    pub const LINE_STIPPLE: u32 = 1 << 13;
}

/// Primitive types, bits 31:29 of the primitive mode word.
pub mod prim {
    pub const POINT: u32 = 0;
    pub const LINE: u32 = 1;
    pub const LINE_STRIP: u32 = 2;
    pub const STRIP: u32 = 4;
    pub const FAN: u32 = 5;
}

/// Colour, depth and texture format words.
pub const FORMAT_LINEAR: u32 = 1 << 31;
pub const TYPE_GLYPH: u32 = 8;

/// The descriptor the display driver draws the screen with.
pub const FRONT_BUFFER_ID: usize = 2;
/// The CPU's windows onto buffers: 16 MiB each, rows this many bytes apart.
pub const APERTURE_PITCH: u64 = 0x2000;

/// The saved-state node holds 208 dwords: the model's state as packets, then
/// the texture-window bias packet at dwords 199 to 201 and the long chain
/// packet at 202 to 205, which the driver writes.
pub const SAVED_STATE_DWORDS: usize = 202;
pub const BIAS_DWORD: usize = 199;

/// Whole packet headers, for the saved state.
pub mod header {
    pub const DRAW_FLAGS: u32 = 0x0021_0020;
    pub const BIAS: u32 = 0x0423_0040;
    pub const POLY_STIPPLE: u32 = 0x04a4_2040;
    pub const LINE_PATTERN: u32 = 0x0484_1020;
    pub const LINE_REPEAT: u32 = 0x0464_0020;
    pub const PRIM_MODE: u32 = 0x1800_2020;
    pub const COLOUR: u32 = 0x18e8_4020;
    pub const MODE: u32 = 0x8000_3020;
    pub const SCISSOR: u32 = 0x84e4_4040;
    pub const COLOUR_FORMAT: u32 = 0x91aa_0020;
    pub const BACKGROUND: u32 = 0x91ca_1020;
    pub const TEX_ENV: u32 = 0x91ea_2040;
    pub const COLOUR_TEST: u32 = 0x924a_5040;
    pub const LOGIC_OP: u32 = 0x92ca_9020;
    pub const TEX_PARAM: u32 = 0x93cc_0080;
    pub const ORIGIN: u32 = 0x9845_b020;
}
