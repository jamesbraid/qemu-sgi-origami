// SPDX-License-Identifier: BSD-3-Clause
//! Register offsets the command processor acts on, and the table of every
//! register the R300 definitions name. Offsets are bytes in BAR 2.
//!
//! Grades follow the definitions' own: `Established` is from AMD's R3xx or
//! R5xx guide, `Inferred` from public drivers or the shipped IRIX stack.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Grade {
    Established,
    Inferred,
    Unknown,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Access {
    R,
    W,
    Rw,
}

/// One register, or `count` of them `stride` bytes apart.
#[derive(Clone, Copy, Debug)]
pub struct Reg {
    pub unit: &'static str,
    pub name: &'static str,
    pub off: u32,
    pub count: u32,
    pub stride: u32,
    pub access: Access,
    pub grade: Grade,
    pub reset: Option<u32>,
}

pub use crate::regdefs::REGS;

pub const GEN_INT_CNTL: u32 = 0x40;
pub const GEN_INT_STATUS: u32 = 0x44;
pub const DAC_CNTL: u32 = 0x58;
/// `DAC_CNTL` bits 19 and 20 enable the DAC CRC; clearing bits 18 to 20 stops and clears it.
pub const DAC_CRC_EN: u32 = 3 << 19;
pub const DAC_CRC_BG: u32 = 0xd18;
pub const DAC_CRC_R: u32 = 0xd1c;
pub const CRTC_STATUS: u32 = 0x5c;
pub const DAC_CNTL2: u32 = 0x7c;
pub const CRTC2_STATUS: u32 = 0x3fc;
pub const CRTC_CRNT_FRAME: u32 = 0x214;
pub const CRTC2_CRNT_FRAME: u32 = 0x314;
pub const CRTC_OFFSET: u32 = 0x224;
pub const CRTC2_OFFSET: u32 = 0x324;
/// `CRTC_OFFSET` bits: the update lock a flip sets and the update-pending flag.
pub const OFFSET_LOCK: u32 = 1 << 31;
pub const OFFSET_PENDING: u32 = 1 << 30;
pub const CRTC_VLINE: u32 = 0x210;
pub const CRTC2_VLINE: u32 = 0x310;
pub const RBBM_SOFT_RESET: u32 = 0xf0;
pub const CONFIG_CNTL: u32 = 0xe0;
pub const CONFIG_MEMSIZE: u32 = 0xf8;
pub const CONFIG_APER_SIZE: u32 = 0x108;
pub const CLOCK_CNTL_INDEX: u32 = 0x8;
pub const CLOCK_CNTL_DATA: u32 = 0xc;
pub const MC_IND_INDEX: u32 = 0x1f8;
pub const MC_IND_DATA: u32 = 0x1fc;
pub const PALETTE_INDEX: u32 = 0xb0;
pub const PALETTE_DATA: u32 = 0xb4;
pub const CP_RB_BASE: u32 = 0x700;
pub const CP_RB_CNTL: u32 = 0x704;
pub const CP_RB_RPTR_ADDR: u32 = 0x70c;
pub const CP_RB_RPTR: u32 = 0x710;
pub const CP_RB_WPTR: u32 = 0x714;
pub const CP_RB_RPTR_WR: u32 = 0x71c;
pub const CP_IB2_BASE: u32 = 0x730;
pub const CP_IB2_BUFSZ: u32 = 0x734;
pub const CP_IB_BASE: u32 = 0x738;
pub const CP_IB_BUFSZ: u32 = 0x73c;
pub const CP_CSQ_CNTL: u32 = 0x740;
pub const CP_CSQ_MODE: u32 = 0x744;
pub const SCRATCH_UMSK: u32 = 0x770;
pub const SCRATCH_ADDR: u32 = 0x774;
pub const CP_STAT: u32 = 0x7c0;
pub const CP_ME_CNTL: u32 = 0x7d0;
pub const CP_ME_RAM_ADDR: u32 = 0x7d4;
pub const CP_ME_RAM_RADDR: u32 = 0x7d8;
pub const CP_ME_RAM_DATAH: u32 = 0x7dc;
pub const CP_ME_RAM_DATAL: u32 = 0x7e0;
pub const RBBM_STATUS: u32 = 0xe40;
pub const MC_STATUS: u32 = 0x150;
/// Offset 0x150 with no latency: `MEM_STR_CNTL` power-up complete (bits 3:0) and `MC_STATUS`
/// `MC_IDLE` (bit 2) and `R300_MC_IDLE` (bit 4), Linux `radeon_reg.h`.
pub const MC_STATUS_IDLE: u32 = 0x1f;
pub const SCRATCH_REG0: u32 = 0x15e0;
pub const WAIT_UNTIL: u32 = 0x1720;
pub const GA_SOFT_RESET: u32 = 0x429c;
pub const SU_REG_DEST: u32 = 0x42c8;
pub const VAP_PVS_VECTOR_INDX: u32 = 0x2200;
pub const VAP_PVS_VECTOR_DATA: u32 = 0x2204;
pub const VAP_PVS_VECTOR_DATA_128: u32 = 0x2208;

/// `CP_RB_CNTL` fields.
pub mod rb_cntl {
    pub const RB_RPTR_WR_ENA: u32 = 1 << 31;
    pub const RB_NO_UPDATE: u32 = 1 << 27;
    pub fn bufsz(v: u32) -> u32 {
        v & 0x3f
    }
    pub fn blksz(v: u32) -> u32 {
        v >> 8 & 0x3f
    }
    pub fn buf_swap(v: u32) -> u32 {
        v >> 16 & 3
    }
}

/// `GEN_INT_STATUS` bits the engine itself drives. Bit 26 fires the software
/// interrupt that appears as bit 25.
pub const INT_SW: u32 = 1 << 25;
pub const INT_SW_FIRE: u32 = 1 << 26;
/// The vertical-blank bits of `GEN_INT_CNTL` and `GEN_INT_STATUS`, head 1 and head 2.
pub const INT_CRTC_VBLANK: u32 = 1 << 0;
pub const INT_CRTC2_VBLANK: u32 = 1 << 9;

/// `RBBM_SOFT_RESET` bit that resets the command processor (Linux `radeon_reg.h`).
pub const SOFT_RESET_CP: u32 = 1;

/// Registers AMD's R3xx guide names that the generated table lacks (the GB enable and sample
/// registers and the fog unit), so the state block stores them and a draw can read and refuse them.
pub const EXTRA: &[u32] = &[
    0x4008, 0x4010, 0x4014, 0x401c, 0x4020, 0x4024, 0x4bc0, 0x4bc4, 0x4bc8, 0x4bcc, 0x4bd0, 0x4bd4,
    0x4bd8,
];

/// Registers the FireGL option ROM touches that the definitions lack (*software expectation*, see
/// the manual page), named from `radeon_reg.h` or "" where no source names them. Stored, no effect.
pub const ROM_REGS: &[(u32, &str)] = &[
    (0x10, "BIOS_0_SCRATCH"),
    (0x14, "BIOS_1_SCRATCH"),
    (0x18, "BIOS_2_SCRATCH"),
    (0x1c, "BIOS_3_SCRATCH"),
    (0x30, "BUS_CNTL"),
    (0x38, "window A position"),
    (0x3c, "window B position"),
    (0x60, "GPIO_VGA_DDC"),
    (0x64, "GPIO_DVI_DDC"),
    (0x90, "I2C_CNTL_0"),
    (0x94, "I2C_CNTL_1"),
    (0x98, "I2C_DATA"),
    (0xec, ""),
    (0x118, ""),
    (0x144, "MEM_TIMING_CNTL"),
    (0x154, "MEM_INIT_LAT_TIMER"),
    (0x158, "SDRAM_MODE_REG"),
    (0x168, ""),
    (0x180, ""),
    (0x184, ""),
    (0x188, ""),
    (0x18c, ""),
    (0x1c0, "SEPROM_CNTL1"),
    (0x230, "OVR_CLR"),
    (0x234, "OVR_WID_LEFT_RIGHT"),
    (0x238, "OVR_WID_TOP_BOTTOM"),
    (0x250, "FP_CRTC_H_TOTAL_DISP"),
    (0x254, "FP_CRTC_V_TOTAL_DISP"),
    (0x2a4, "TMDS_TRANSMITTER_CNTL"),
    (0x2a8, "TMDS_PLL_CNTL"),
    (0x2f0, "GRPH_BUFFER_CNTL"),
    (0x2f4, ""),
    (0x3e8, ""),
    (0x3f0, "GRPH2_BUFFER_CNTL"),
    (0x4dc, "OV0_FLAG_CNTL"),
    (0x888, "TV_PRE_DAC_MUX_CNTL"),
    (0x88c, "TV_DAC_CNTL"),
    (0x910, "FCP_CNTL"),
    (0xaa0, ""),
    (0xd10, ""),
    (0x1710, "FLUSH_4"),
    (0x3428, "RB2D_DSTCACHE_MODE"),
];

/// Linux radeon and radeonfb registers the definitions lack (`radeon_reg.h`; `TMDS_CRC` from
/// `include/video/radeon.h`): stored, no effect, except `CONFIG_APER_SIZE`. *Software expectation*.
pub const LINUX_REGS: &[(u32, &str)] = &[
    (0x68, "GPIO_MONID"),
    (0x6c, "GPIO_CRT2_DDC"),
    (CONFIG_CNTL, "CONFIG_CNTL"),
    (CONFIG_APER_SIZE, "CONFIG_APER_SIZE"),
    (0x2a0, "TMDS_CRC"),
    (0x2d0, "LVDS_GEN_CNTL"),
    (0x2d4, "LVDS_PLL_CNTL"),
    (0x33c, "CRTC2_DISPLAY_BASE_ADDR"),
    (0x350, "R300_CRTC_TILE_X0_Y0"),
    (0x358, "R300_CRTC2_TILE_X0_Y0"),
];

/// Eight surfaces of lower bound, upper bound and info words, 0x10 apart (`radeon_reg.h`).
/// Stored, no effect: the model does not tile.
pub const SURFACE_BASE: u32 = 0xb04;
pub const SURFACES: u32 = 8;

pub fn is_surface_reg(off: u32) -> bool {
    (SURFACE_BASE..SURFACE_BASE + 0x10 * SURFACES).contains(&off)
        && (off - SURFACE_BASE) % 0x10 < 12
}

/// The registers of `ROM_REGS` that no source names.
pub fn is_unnamed_rom_reg(off: u32) -> bool {
    ROM_REGS.iter().any(|&(o, n)| o == off && n.is_empty())
}

/// Whether a 3D pipe soft reset returns this register to its reset value. The R5xx guide (10.2.1)
/// loses every block but the setup ones (GA, SU), and says the tile configuration survives (10.3).
pub fn clears_on_3d_reset(r: &Reg) -> bool {
    const BLOCKS: [&str; 7] = ["vap", "rs", "sc", "tx", "us", "rb3d", "zb"];
    r.off >= 0x2000 && (BLOCKS.contains(&r.unit) || r.unit == "pipes" && r.name.starts_with("zb_"))
}

/// The fog unit's registers, which `EXTRA` holds from 0x4bc0.
pub fn is_fog_extra(off: u32) -> bool {
    (0x4bc0..=0x4bd8).contains(&off)
}

/// The viewport's six registers as Linux and Mesa write them (`SE_VPORT_*`) and as the draw reads
/// them (`VAP_VPORT_*`): AMD's R3xx guide names one register file at both offsets.
pub fn vport_twin(off: u32) -> Option<u32> {
    const AT: u32 = 0x1d98;
    const TWIN: u32 = 0x2098;
    const LEN: u32 = 24;
    match off {
        o if (AT..AT + LEN).contains(&o) => Some(o - AT + TWIN),
        o if (TWIN..TWIN + LEN).contains(&o) => Some(o - TWIN + AT),
        _ => None,
    }
}

/// Number of scratch registers the CP mirrors to host memory.
pub const SCRATCH_COUNT: u32 = 8;

/// Find a register by unit and name.
pub fn find(unit: &str, name: &str) -> Option<&'static Reg> {
    REGS.iter().find(|r| r.unit == unit && r.name == name)
}

#[cfg(test)]
mod tests {
    use std::collections::HashSet;

    use super::*;

    #[test]
    fn the_offsets_the_engine_acts_on_are_the_definitions_offsets() {
        let named = [
            ("crtc", "palette_index", PALETTE_INDEX),
            ("crtc", "palette_data", PALETTE_DATA),
            ("display", "gen_int_cntl", GEN_INT_CNTL),
            ("display", "gen_int_status", GEN_INT_STATUS),
            ("display", "crtc_status", CRTC_STATUS),
            ("crtc", "crtc2_status", CRTC2_STATUS),
            ("crtc", "crtc_vline_crnt_vline", CRTC_VLINE),
            ("crtc", "crtc2_vline_crnt_vline", CRTC2_VLINE),
            ("display", "rbbm_soft_reset", RBBM_SOFT_RESET),
            ("display", "cp_rb_base", CP_RB_BASE),
            ("display", "cp_rb_cntl", CP_RB_CNTL),
            ("display", "cp_rb_rptr_addr", CP_RB_RPTR_ADDR),
            ("display", "cp_rb_rptr", CP_RB_RPTR),
            ("display", "cp_rb_wptr", CP_RB_WPTR),
            ("cp", "rb_rptr_wr", CP_RB_RPTR_WR),
            ("cp", "ib2_base", CP_IB2_BASE),
            ("cp", "ib2_bufsz", CP_IB2_BUFSZ),
            ("cp", "ib_base", CP_IB_BASE),
            ("cp", "ib_bufsz", CP_IB_BUFSZ),
            ("display", "cp_csq_cntl", CP_CSQ_CNTL),
            ("cp", "csq_mode", CP_CSQ_MODE),
            ("display", "scratch_umsk", SCRATCH_UMSK),
            ("display", "scratch_addr", SCRATCH_ADDR),
            ("display", "cp_stat", CP_STAT),
            ("display", "cp_me_cntl", CP_ME_CNTL),
            ("display", "cp_me_ram_addr", CP_ME_RAM_ADDR),
            ("cp", "me_ram_raddr", CP_ME_RAM_RADDR),
            ("display", "cp_me_ram_datah", CP_ME_RAM_DATAH),
            ("display", "cp_me_ram_datal", CP_ME_RAM_DATAL),
            ("display", "rbbm_status", RBBM_STATUS),
            ("display", "scratch_reg5", SCRATCH_REG0 + 20),
            ("display", "wait_until", WAIT_UNTIL),
            ("display", "ga_soft_reset", GA_SOFT_RESET),
            ("pipes", "su_reg_dest", SU_REG_DEST),
            ("vap", "pvs_vector_indx_reg", VAP_PVS_VECTOR_INDX),
            ("vap", "pvs_vector_data_reg", VAP_PVS_VECTOR_DATA),
            ("vap", "pvs_vector_data_reg_128", VAP_PVS_VECTOR_DATA_128),
        ];
        for (unit, name, off) in named {
            assert_eq!(
                find(unit, name)
                    .unwrap_or_else(|| panic!("{unit}.{name}"))
                    .off,
                off,
                "{unit}.{name}"
            );
        }
    }

    #[test]
    fn the_option_rom_registers_are_outside_the_definitions_and_the_extras() {
        let mut seen = HashSet::new();
        for &(off, _) in ROM_REGS {
            assert!(
                REGS.iter()
                    .all(|r| (0..r.count).all(|i| r.off + i * r.stride != off)),
                "{off:#x} is in the definitions"
            );
            assert!(!EXTRA.contains(&off), "{off:#x} is an extra");
            assert!(
                ![CLOCK_CNTL_INDEX, CLOCK_CNTL_DATA, MC_IND_INDEX, MC_IND_DATA].contains(&off),
                "{off:#x} is a port"
            );
            assert!(seen.insert(off), "{off:#x} repeats");
        }
    }

    #[test]
    fn the_linux_registers_are_outside_every_other_list() {
        for &(off, _) in LINUX_REGS {
            assert!(
                REGS.iter()
                    .all(|r| (0..r.count).all(|i| r.off + i * r.stride != off)),
                "{off:#x} is in the definitions"
            );
            assert!(!EXTRA.contains(&off), "{off:#x} is an extra");
            assert!(
                ROM_REGS.iter().all(|&(o, _)| o != off),
                "{off:#x} is an option ROM register"
            );
        }
        for r in REGS {
            for i in 0..r.count {
                assert!(!is_surface_reg(r.off + i * r.stride), "{}", r.name);
            }
        }
    }

    #[test]
    fn no_two_registers_share_an_offset_and_all_fit_the_window() {
        let mut seen = HashSet::new();
        for r in REGS {
            for i in 0..r.count {
                let off = r.off + i * r.stride;
                assert!(
                    !EXTRA.contains(&off),
                    "{}.{} is also an extra",
                    r.unit,
                    r.name
                );
                assert!(
                    off % 4 == 0 && off < crate::state::WINDOW,
                    "{}.{} at {off:#x}",
                    r.unit,
                    r.name
                );
                assert!(seen.insert(off), "{}.{} repeats {off:#x}", r.unit, r.name);
            }
        }
    }
}
