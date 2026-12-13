// SPDX-License-Identifier: BSD-3-Clause
//! Window offsets, bit fields and packet addresses of the rendering engine,
//! as docs/system/i386/sgi/rendering-engine.rst rates them.

use crate::rendering_engine as g;

pub const WINDOW_SIZE: u64 = g::WINDOW_SIZE as u64;

pub const TLB_BASE: u64 = g::tlb_entry::OFFSET;
pub const TLB_ENTRIES: usize = g::tlb_entry::COUNT as usize;
pub const DESC_BASE: u64 = g::tlb_desc::OFFSET;
pub const DESC_ENTRIES: usize = g::tlb_desc::COUNT as usize;
/// Table entries and descriptors are 8 bytes apart; only the low dword is
/// ever written.
pub const ENTRY_STRIDE: u64 = g::tlb_entry::STRIDE;

pub const EXEC: u64 = g::exec_ctl::OFFSET;
pub const DOORBELL: u64 = g::doorbell::OFFSET;
pub const CAUSE: u64 = g::int_cause::OFFSET;
pub const ENABLE: u64 = g::int_enable::OFFSET;
pub const SCISSOR_MIN: u64 = g::scissor_min::OFFSET;
pub const SCISSOR_MAX: u64 = g::scissor_max::OFFSET;
pub const CHAIN_NEXT: u64 = g::chain_next::OFFSET;
pub const CHAIN_THIS: u64 = g::chain_this::OFFSET;
pub const TEX_ID: u64 = g::tex_id::OFFSET;
pub const CTX_DUMP: u64 = g::ctx_dump::OFFSET;
/// The rest of the register file window, kept as plain storage.
pub const FILE_BASE: u64 = 0x18000;

pub const EXEC_START: u32 = 1 << g::exec_ctl::start::SHIFT;
pub const EXEC_POS_SHIFT: u32 = g::exec_ctl::pkt_pos::SHIFT;
/// What start-up writes to say "no node": it is not a start.
pub const POS_NONE: u32 = 0xfffff;
pub const DOORBELL_KICK: u32 = 1 << g::doorbell::kick::SHIFT;

/// Set once the outgoing context's dump is done.
pub const CAUSE_DUMP_DONE: u32 = 1 << g::int_cause::ctx_wait::SHIFT;
/// A node that asked for an interrupt has completed.
pub const CAUSE_PACKET: u32 = 1 << g::int_cause::cause_30::SHIFT;
/// The engine ran out of owned nodes.
pub const CAUSE_IDLE: u32 = 1 << g::int_cause::cause_29::SHIFT;
pub const CAUSE_LINE_MASK: u32 = CAUSE_PACKET | CAUSE_IDLE;

/// A node is a 32-byte header unit, whose first dword is the link word, and
/// then `units` units of packets.
pub const NODE_LINK_OFFSET: u64 = 0;
pub const NODE_DATA_OFFSET: u64 = 0x20;
pub const UNIT: u64 = 32;
pub const LINK_OWNED: u32 = 1 << g::link_word::ready::SHIFT;
pub const LINK_INTERRUPT: u32 = 1 << g::link_word::intr::SHIFT;
pub const LINK_SYNC: u32 = 1 << g::link_word::sync::SHIFT;

/// Packet addresses: header bits 31:21.
pub mod addr {
    /// The geometry run, draw flags to bias: `B` 0x10 to 0x31, `A` 0x001 to 0x022.
    pub const GEOMETRY: std::ops::RangeInclusive<u32> = 0x001..=0x022;
    /// The lighting run: mode word, scene ambient, the eight material blocks,
    /// `B` 0x60 to 0x7f. The current colour follows at 0x049.
    pub const LIGHTING: std::ops::RangeInclusive<u32> = 0x029..=0x048;
    pub const DIFFUSE_FRONT: u32 = 0x036;
    pub const DIFFUSE_BACK: u32 = 0x03d;
    pub const CUR_COLOUR: u32 = 0x049;
    /// The three banked light blocks; the instance field picks the light.
    pub const LIGHT_VEC: u32 = 0x04d;
    pub const LIGHT_COL: u32 = 0x065;
    pub const LIGHT_SCALAR: u32 = 0x089;
    pub const SECOND: u32 = 0x0c8;
    pub const TEX_COORD: u32 = 0x0cc;
    pub const FOG_VALUE: u32 = 0x0c9;
    pub const NORMAL: u32 = 0x0cd;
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
    pub const DEPTH_BUF: u32 = 0x498;
    pub const POLY_OFFSET: u32 = 0x499;
    pub const DEPTH_TEST: u32 = 0x49b;
    pub const BACKGROUND: u32 = 0x48e;
    pub const TEX_ENV: u32 = 0x48f;
    pub const FOG_COLOUR: u32 = 0x491;
    pub const COLOUR_TEST: u32 = 0x492;
    pub const BLEND: u32 = 0x494;
    pub const LOGIC_OP: u32 = 0x496;
    pub const COLOUR_MASK: u32 = 0x497;
    pub const STENCIL: u32 = 0x49c;
    pub const TEX_PARAM: u32 = 0x49e;
    pub const COLOUR_MATRIX: u32 = 0x4a2;
    pub const CHAIN: u32 = 0x4b8;
    pub const TEX_ID: u32 = 0x4ba;
    pub const WINDOW_PARAMS: u32 = 0x4c1;
    pub const ORIGIN: u32 = 0x4c2;
    pub const CLIP_ID: u32 = 0x4c3;
    pub const FLUSH: u32 = 0x4c4;
    pub const CLEAR: u32 = 0x4ce;
    pub const CLEAR_BANK2: u32 = 0x4f3;
}

/// Pixel-pipe flag word.
pub mod mode {
    use crate::rendering_engine::draw_mode as f;

    pub const LOGIC_OP: u32 = 1 << f::en_logic_op::SHIFT;
    pub const COLOUR_TEST: u32 = 1 << f::en_color_test::SHIFT;
    pub const COLOUR_MATRIX: u32 = 1 << f::en_color_matrix::SHIFT;
    pub const PIXEL_XFER: u32 = 1 << f::en_pixel_xfer::SHIFT;
    pub const TEXTURE: u32 = 1 << f::en_texture::SHIFT;
    pub const OPAQUE_STIPPLE: u32 = 1 << f::en_opaq_stipple::SHIFT;
    pub const POLY_STIPPLE: u32 = 1 << f::en_poly_stipple::SHIFT;
    pub const LINE_STIPPLE: u32 = 1 << f::en_line_stipple::SHIFT;
    pub const DEPTH_TEST: u32 = 1 << f::en_depth_test::SHIFT;
    pub const DEPTH_WRITE: u32 = 1 << f::en_depth_mask::SHIFT;
    pub const DEPTH_OFFSET: u32 = 1 << f::en_depth_offset::SHIFT;
    pub const COLOUR_DISCARD: u32 = 1 << f::en_color_discard::SHIFT;
    pub const SMOOTH: u32 = 1 << f::en_smooth_shade::SHIFT;
    pub const SECOND_COLOUR: u32 = 1 << f::en_second_color::SHIFT;
    pub const FOG: u32 = 1 << f::en_fog::SHIFT;
    pub const BLEND: u32 = 1 << f::en_blend::SHIFT;
    pub const STENCIL_TEST: u32 = 1 << f::en_stencil_test::SHIFT;
    pub const COLOUR_MASK: u32 = 1 << f::en_color_mask::SHIFT;
    pub const DITHER: u32 = 1 << f::en_dither::SHIFT;
}

/// Primitive types, bits 31:29 of the primitive mode word.
pub mod prim {
    pub const POINT: u32 = 0;
    pub const LINE: u32 = 1;
    pub const LINE_STRIP: u32 = 2;
    pub const TRIANGLES: u32 = 3;
    pub const STRIP: u32 = 4;
    pub const FAN: u32 = 5;
    pub const SPANS: u32 = 6;
}

pub const TYPE_GLYPH: u32 = 8;
/// The colour type of the draw buffer for cached glyph text at 8 bpp.
pub const COLOUR_TYPE_LUMINANCE8: u32 = 6;

/// The descriptor the display driver draws the screen with.
pub const FRONT_BUFFER_ID: usize = 2;
/// The CPU's windows onto buffers: 16 MiB each, rows this many bytes apart.
pub const APERTURE_PITCH: u64 = 0x2000;
/// Bytes of the pool window, which the shell aliases tile by tile as RAM (`SGI_COBALT_ENGINE_APERTURE_SIZE`).
pub const POOL_WINDOW: u64 = 16 << 20;

/// The saved-state node holds 208 dwords: the model's state as packets, then
/// the texture-window bias packet at dwords 199 to 201 and the long chain
/// packet at 202 to 205, which the driver writes.
pub const SAVED_STATE_DWORDS: usize = 202;
pub const BIAS_DWORD: usize = 199;

/// Whole packet headers, for the saved state.
pub mod header {
    pub const DRAW_FLAGS: u32 = 0x0021_0020;
    pub const MVP: u32 = 0x0041_1200;
    pub const NORMAL_MATRIX: u32 = 0x0242_1120;
    pub const VIEWPORT: u32 = 0x0362_a0c0;
    pub const BIAS: u32 = 0x0423_0040;
    pub const POLY_STIPPLE: u32 = 0x04a4_2040;
    pub const LINE_PATTERN: u32 = 0x0484_1020;
    pub const LINE_REPEAT: u32 = 0x0464_0020;
    pub const PRIM_MODE: u32 = 0x1800_2020;
    pub const COLOUR: u32 = 0x18e8_4020;
    pub const CUR_COLOUR: u32 = 0x0928_0080;
    pub const MODE: u32 = 0x8000_3020;
    pub const SCISSOR: u32 = 0x84e4_4040;
    pub const COLOUR_FORMAT: u32 = 0x91aa_0020;
    pub const DEPTH_BUF: u32 = 0x930a_b020;
    pub const POLY_OFFSET: u32 = 0x932a_c040;
    pub const DEPTH_TEST: u32 = 0x936a_e020;
    pub const BACKGROUND: u32 = 0x91ca_1020;
    pub const TEX_ENV: u32 = 0x91ea_2040;
    pub const COLOUR_TEST: u32 = 0x924a_5040;
    pub const LOGIC_OP: u32 = 0x92ca_9020;
    pub const TEX_PARAM: u32 = 0x93cc_0080;
}
