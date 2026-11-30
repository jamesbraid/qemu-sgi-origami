/* SPDX-License-Identifier: BSD-3-Clause */
/* Each generated O2 register value must equal the literal the old code used. */
#include "qemu/osdep.h"

/* begin crime */
#include "hw/mips/sgi/regs/crime.h"

#define PIN_CRIME(reg, off) \
    _Static_assert(A_CRIME_##reg == (off), "CRIME_" #reg)
#define PIN_MASK(reg, field, mask) \
    _Static_assert(R_CRIME_##reg##_##field##_MASK == (mask), \
                   "CRIME_" #reg "_" #field)

PIN_CRIME(ID, 0x0000);
PIN_CRIME(CONTROL, 0x0008);
PIN_CRIME(INTSTAT, 0x0010);
PIN_CRIME(INTMASK, 0x0018);
PIN_CRIME(SOFTINT, 0x0020);
PIN_CRIME(HARDINT, 0x0028);
PIN_CRIME(WATCHDOG, 0x0030);
PIN_CRIME(TIMER, 0x0038);
PIN_CRIME(CPU_ERROR_ADDR, 0x0040);
PIN_CRIME(CPU_ERROR_STAT, 0x0048);
PIN_CRIME(CPU_ERROR_STAT_15, 0x4048);
PIN_CRIME(CPU_ERROR_ENA, 0x0050);
PIN_CRIME(VICE_ERROR_ADDR, 0x0058);
PIN_CRIME(MEM_CONTROL, 0x0200);
PIN_CRIME(MEM_BANK_CONTROL, 0x0208);
PIN_CRIME(MEM_ERROR_STAT, 0x0250);
PIN_CRIME(MEM_ERROR_ADDR, 0x0258);
PIN_CRIME(MEM_ERROR_ECC_SYN, 0x0260);
PIN_CRIME(MEM_ERROR_ECC_CHK, 0x0268);
PIN_CRIME(MEM_ERROR_ECC_REPL, 0x0270);

/* The registers are doublewords: R_ is the offset over eight. */
_Static_assert(R_CRIME_ID * 8 == 0x0000 && R_CRIME_CONTROL * 8 == 0x0008 &&
               R_CRIME_MEM_CONTROL * 8 == 0x0200 &&
               R_CRIME_MEM_ERROR_STAT * 8 == 0x0250,
               "CRIME registers are 64 bits wide");

/* The bank control window is eight doublewords from 0x208 to 0x240. */
_Static_assert(CRIME_MEM_BANK_CONTROL_COUNT == 8, "SGI_CRIME_BANK_COUNT");
_Static_assert(CRIME_MEM_BANK_CONTROL_STRIDE == 8, "bank control stride");

_Static_assert(CRIME_BLOCK_ADDR == 0x14000000, "CRIME bus base");
_Static_assert(CRIME_PHYS_LOW_ALIAS_BYTES == 256ull * 1024 * 1024,
               "CRIME_LOW_RAM_SIZE");
_Static_assert(CRIME_PHYS_HIGH_ALIAS_BASE == 0x20000000ull,
               "CRIME_HIGH_RAM");
_Static_assert(CRIME_PHYS_HIGH_ALIAS_BYTES == 512ull * 1024 * 1024,
               "CRIME_HIGH_RAM_SIZE");
_Static_assert(CRIME_PHYS_FULL_MEM_BASE == 0x40000000ull, "CRIME_FULL_RAM");
_Static_assert(CRIME_PHYS_NOECC_MEM_BASE == 0x80000000ull,
               "CRIME_NO_ECC_RAM");

/* CRIME_BANK_FIELDS is the union of both fields. */
_Static_assert((R_CRIME_MEM_BANK_CONTROL_SDRAM_GEOMETRY_MASK |
                R_CRIME_MEM_BANK_CONTROL_BASE_MATCH_MASK) == 0x11f,
               "CRIME_BANK_FIELDS");
/* CRIME_BANK_64_MBIT tests the geometry bit. */
PIN_MASK(MEM_BANK_CONTROL, SDRAM_GEOMETRY, 0x100);
PIN_MASK(MEM_BANK_CONTROL, BASE_MATCH, 0x1f);
PIN_MASK(MEM_ERROR_STAT, INVALID_ADDR_READ, 1u << 25);
PIN_MASK(MEM_ERROR_STAT, INVALID_ADDR_WRITE, 1u << 26);
PIN_MASK(MEM_ERROR_STAT, INVALID_ADDR_RMW, 1u << 27);
PIN_MASK(MEM_ERROR_ADDR, ADDRESS, 0x3fffffff);
PIN_MASK(MEM_CONTROL, USE_REPL_CHECK, 0x2);
PIN_MASK(MEM_CONTROL, ECC_ENABLE, 0x1);
PIN_MASK(CONTROL, COLD_RESET, 1u << 11);
PIN_MASK(CONTROL, ENDIAN, 0x100);
_Static_assert((R_CRIME_CONTROL_SYSADC_GEN_ENABLE_MASK |
                R_CRIME_CONTROL_SYSADC_CHECK_ENABLE_MASK) == 0x3000,
               "legacy control check bits");
_Static_assert(CRIME_CONTROL_RESET == 0x20, "non-legacy control read");

/* The default ID read stays 0xb1 (CRIME_ID_REVISION); legacy reads 0xa1. */
_Static_assert(CRIME_ID_LOW_BYTE_DRAFT == 0xb1, "CRIME_ID_REVISION");
_Static_assert(CRIME_ID_LOW_BYTE_SHIPPED == 0xa1, "legacy ID");

/* The compound masks are rebuilt here; crime.c composes its own. */
PIN_MASK(INTBIT, MACE, 0xffff);
_Static_assert((R_CRIME_INTBIT_SOFT0_MASK | R_CRIME_INTBIT_SOFT1_MASK) ==
               0x30000000, "CRIME_SOFTWARE_MASK");
_Static_assert((R_CRIME_INTBIT_SOFT0_MASK | R_CRIME_INTBIT_SOFT1_MASK |
                R_CRIME_INTBIT_SYSCORERR_MASK) == 0x70000000,
               "CRIME_LEGACY_SOFTWARE_MASK");
#define CRIME_LATCHED_PINS (R_CRIME_INTBIT_RE_IDLE_EDGE_MASK | \
                            R_CRIME_INTBIT_RE_FULL_EDGE_MASK | \
                            R_CRIME_INTBIT_RE_EMPTY_EDGE_MASK | \
                            R_CRIME_INTBIT_GBE0_MASK | \
                            R_CRIME_INTBIT_GBE1_MASK | \
                            R_CRIME_INTBIT_GBE2_MASK | \
                            R_CRIME_INTBIT_GBE3_MASK)
_Static_assert((CRIME_LATCHED_PINS | R_CRIME_INTBIT_SYSCORERR_MASK) ==
               0x41cf0000u, "CRIME_LATCH_MASK");
_Static_assert((CRIME_LATCHED_PINS | R_CRIME_INTBIT_VICE_MASK) == 0x81cf0000u,
               "CRIME_LEGACY_LATCH_MASK");
_Static_assert(CRIME_IP2_CAUSES == 0x8fc00038u, "CRIME_IP2_MASK");
_Static_assert(CRIME_IP3_CAUSES == 0x000fff07u, "CRIME_IP3_MASK");
_Static_assert(CRIME_IP4_CAUSES == (1u << 28), "CRIME_IP4_MASK");
_Static_assert(CRIME_IP5_CAUSES == ((1u << 6) | (1u << 29)),
               "CRIME_IP5_MASK");
_Static_assert(CRIME_IP6_CAUSES == 0x40300080u, "CRIME_IP6_MASK");
/* end crime */

/* begin mte-re */
#include "hw/mips/sgi/regs/mte.h"
#include "hw/mips/sgi/regs/re.h"

/* The old code takes the render engine block to start at 0x1000000. */
#define PIN_ABS(reg, off) \
    _Static_assert(0x1000000 + (reg) == (off), #reg)
#define PIN_MTE(reg, off, width) \
    _Static_assert(A_CRIME_MTE_##reg - A_CRIME_MTE_MODE == (off) && \
                   R_CRIME_MTE_##reg * (width) == A_CRIME_MTE_##reg, \
                   "CRIME_MTE_" #reg)
/* A render table entry: offset from 0x2000, access width, register. */
#define PIN_RE(off, width, reg) \
    _Static_assert(A_CRIME_RE_##reg - 0x2000 == (off) && \
                   R_CRIME_RE_##reg * (width) == A_CRIME_RE_##reg, \
                   "CRIME_RE_" #reg)
#define PIN_REA(off, width, reg, n) \
    _Static_assert(A_CRIME_RE_##reg + (n) * CRIME_RE_##reg##_STRIDE - \
                   0x2000 == (off) && \
                   R_CRIME_RE_##reg * (width) == A_CRIME_RE_##reg, \
                   "CRIME_RE_" #reg "[" #n "]")

PIN_ABS(A_CRIME_RE_STATUS, 0x1004000);
PIN_ABS(A_CRIME_RE_TLB_CID, 0x10016e0);
PIN_ABS(A_CRIME_RE_TLB_LIN_A, 0x1001700);
PIN_ABS(A_CRIME_MTE_MODE, 0x1003000);
PIN_ABS(A_CRIME_RE_TLB_FB_A, 0x1001000);
PIN_ABS(A_CRIME_RE_TLB_TEX, 0x1001600);
PIN_ABS(A_CRIME_RE_IB_DATA, 0x1000000);
PIN_ABS(A_CRIME_RE_IB_ADDR, 0x1000200);
PIN_ABS(A_CRIME_RE_IB_CTL, 0x1000400);
PIN_ABS(A_CRIME_RE_IB_RESET, 0x1000408);
PIN_ABS(A_CRIME_RE_BUFMODE_SRC, 0x1002000);
PIN_ABS(A_CRIME_RE_PIXPIPE_NULL, 0x10021f0);
PIN_ABS(A_CRIME_RE_PIXPIPE_FLUSH, 0x10021f8);

/* CRIME_EMPTY_RENDER_STATUS */
_Static_assert((R_CRIME_RE_STATUS_IDLE_MASK |
                R_CRIME_RE_STATUS_SETUP_IDLE_MASK |
                R_CRIME_RE_STATUS_PIXPIPE_IDLE_MASK |
                R_CRIME_RE_STATUS_MTE_IDLE_MASK) == 0x1e000000,
               "CRIME_EMPTY_RENDER_STATUS");

/* Interface buffer, translation tables and linear windows. */
_Static_assert(CRIME_RE_IB_DATA_COUNT == 64 && CRIME_RE_IB_DATA_STRIDE == 8 &&
               CRIME_RE_IB_ADDR_COUNT == 64 && CRIME_RE_IB_ADDR_STRIDE == 8,
               "interface buffer entries");
_Static_assert(R_CRIME_RE_IB_CTL * 4 == A_CRIME_RE_IB_CTL &&
               R_CRIME_RE_IB_RESET * 4 == A_CRIME_RE_IB_RESET,
               "interface buffer control words are 32 bits");
_Static_assert(CRIME_RE_TLB_FB_A_COUNT == 64 && CRIME_RE_TLB_FB_B_COUNT == 64 &&
               CRIME_RE_TLB_FB_C_COUNT == 64 &&
               A_CRIME_RE_TLB_FB_B - A_CRIME_RE_TLB_FB_A == 0x200 &&
               A_CRIME_RE_TLB_FB_C - A_CRIME_RE_TLB_FB_B == 0x200,
               "render TLB words");
_Static_assert(CRIME_RE_TLB_TEX_COUNT == 28 && CRIME_RE_TLB_CID_COUNT == 4,
               "texture and clip-ID TLB words");
_Static_assert(CRIME_RE_TLB_LIN_A_COUNT + CRIME_RE_TLB_LIN_B_COUNT == 32 &&
               CRIME_RE_TLB_LIN_A_STRIDE == 8 &&
               A_CRIME_RE_TLB_LIN_B == A_CRIME_RE_TLB_LIN_A + 0x80,
               "linear TLB window of 256 bytes");
_Static_assert(R_CRIME_RE_PIXPIPE_NULL * 4 == A_CRIME_RE_PIXPIPE_NULL &&
               R_CRIME_RE_PIXPIPE_FLUSH * 4 == A_CRIME_RE_PIXPIPE_FLUSH,
               "pixel pipe words are 32 bits");

/* Memory transfer engine words, offsets from CRIME_TRANSFER. */
PIN_MTE(MODE, 0x00, 4);
PIN_MTE(BYTEMASK, 0x08, 4);
PIN_MTE(STIPPLEMASK, 0x10, 4);
PIN_MTE(FG, 0x18, 4);
PIN_MTE(SRC0, 0x20, 4);
PIN_MTE(SRC1, 0x28, 4);
PIN_MTE(DST0, 0x30, 4);
PIN_MTE(DST1, 0x38, 4);
PIN_MTE(SRC_YSTEP, 0x40, 4);
PIN_MTE(DST_YSTEP, 0x48, 4);
PIN_MTE(NULL, 0x70, 4);
PIN_MTE(FLUSH, 0x78, 4);

/* Draw mode, primitive and buffer mode fields the engine tests. */
_Static_assert(A_CRIME_RE_DRAWMODE - 0x2000 == 0x18, "draw mode word");
_Static_assert(R_CRIME_RE_DRAWMODE_GL_MASK == 0x400000, "point test bit");
_Static_assert(R_CRIME_RE_DRAWMODE_PIXEL_XFER_MASK == 0x200000,
               "copy test bit");
_Static_assert((R_CRIME_RE_DRAWMODE_GL_MASK |
                R_CRIME_RE_DRAWMODE_PIXEL_XFER_MASK) == 0x600000,
               "upload test bits");
_Static_assert(R_CRIME_RE_PRIMITIVE_OP_SHIFT == 24 &&
               R_CRIME_RE_PRIMITIVE_OP_LENGTH == 8 &&
               A_CRIME_RE_PRIMITIVE - 0x2000 == 0x60, "primitive opcode");
_Static_assert(CRIME_RE_PRIMITIVE_OP_POINT == 0 &&
               CRIME_RE_PRIMITIVE_OP_RECT == 3, "primitive opcodes");
_Static_assert(R_CRIME_RE_BUFMODE_BUF_TYPE_SHIFT == 10 &&
               R_CRIME_RE_BUFMODE_BUF_TYPE_LENGTH == 3 &&
               CRIME_RE_BUFMODE_BUF_TYPE_LIN_A == 4 &&
               CRIME_RE_BUFMODE_BUF_TYPE_LIN_B == 5, "source buffer type");
/* The ignored upper bits of a buffer mode are the complement of its fields. */
_Static_assert((R_CRIME_RE_BUFMODE_BUF_TYPE_MASK |
                R_CRIME_RE_BUFMODE_BUF_DEPTH_MASK |
                R_CRIME_RE_BUFMODE_PIX_TYPE_MASK |
                R_CRIME_RE_BUFMODE_PIX_DEPTH_MASK |
                R_CRIME_RE_BUFMODE_DOUBLE_PIX_MASK |
                R_CRIME_RE_BUFMODE_DOUBLE_PIX_SEL_MASK) == 0x1fff,
               "buffer mode fields");
_Static_assert(A_CRIME_RE_DEPTH_FUNC - 0x2000 == 0x1c0, "depth function");

PIN_RE(0x0, 4, BUFMODE_SRC);
PIN_RE(0x8, 4, BUFMODE_DST);
PIN_RE(0x10, 4, CLIPMODE);
PIN_RE(0x18, 4, DRAWMODE);
PIN_REA(0x20, 8, SCRMASK, 0);
PIN_REA(0x28, 8, SCRMASK, 1);
PIN_REA(0x30, 8, SCRMASK, 2);
PIN_REA(0x38, 8, SCRMASK, 3);
PIN_REA(0x40, 8, SCRMASK, 4);
PIN_RE(0x48, 8, SCISSOR);
PIN_RE(0x50, 4, WINOFFSET_SRC);
PIN_RE(0x58, 4, WINOFFSET_DST);
PIN_RE(0x60, 4, PRIMITIVE);
PIN_REA(0x70, 4, VERTEX_X, 0);
PIN_REA(0x74, 4, VERTEX_X, 1);
PIN_REA(0x78, 4, VERTEX_X, 2);
PIN_RE(0xa0, 4, XFER_SRC_ADDR);
PIN_RE(0xa8, 4, XFER_SRC_XSTEP);
PIN_RE(0xac, 4, XFER_SRC_YSTEP);
PIN_RE(0xb0, 4, XFER_DST_ADDR);
PIN_RE(0xb4, 4, XFER_DST_STRIDE);
PIN_RE(0xc0, 4, STIPPLE_MODE);
PIN_RE(0xc4, 4, STIPPLE_PATTERN);
PIN_RE(0xd0, 4, FG_COLOR);
PIN_RE(0xd8, 4, BG_COLOR);
PIN_RE(0x1b0, 4, LOGICOP);
PIN_RE(0x1b8, 4, COLORMASK);
PIN_REA(0x80, 4, VERTEX_GL, 0);
PIN_REA(0x84, 4, VERTEX_GL, 1);
PIN_REA(0x88, 4, VERTEX_GL, 2);
PIN_REA(0x8c, 4, VERTEX_GL, 3);
PIN_REA(0x90, 4, VERTEX_GL, 4);
PIN_REA(0x94, 4, VERTEX_GL, 5);
PIN_REA(0xe0, 4, SHADE_START, 0);
PIN_REA(0xe4, 4, SHADE_START, 1);
PIN_REA(0xe8, 4, SHADE_START, 2);
PIN_REA(0xec, 4, SHADE_START, 3);
PIN_RE(0xf0, 4, SHADE_DRDX);
PIN_RE(0xf4, 4, SHADE_DGDX);
PIN_RE(0xf8, 4, SHADE_DRDY);
PIN_RE(0xfc, 4, SHADE_DGDY);
PIN_RE(0x100, 4, SHADE_DBDX);
PIN_RE(0x104, 4, SHADE_DADX);
PIN_RE(0x108, 4, SHADE_DBDY);
PIN_RE(0x10c, 4, SHADE_DADY);
PIN_RE(0x110, 4, TEX_MODE);
PIN_RE(0x118, 8, TEX_FORMAT);
PIN_RE(0x120, 8, TEX_SQS);
PIN_RE(0x128, 8, TEX_TQS);
PIN_RE(0x130, 4, TEX_QS);
PIN_RE(0x134, 4, TEX_STFLAGS);
PIN_RE(0x138, 8, TEX_DSQDX);
PIN_RE(0x140, 8, TEX_DSQDY);
PIN_RE(0x148, 8, TEX_DTQDX);
PIN_RE(0x150, 8, TEX_DTQDY);
PIN_RE(0x158, 4, TEX_DQDX);
PIN_RE(0x15c, 4, TEX_DQDY);
PIN_RE(0x160, 4, TEX_BORDER);
PIN_RE(0x168, 4, TEX_ENVCOLOR);
PIN_RE(0x170, 4, FOG_COLOR);
PIN_RE(0x178, 4, FOG_FS);
PIN_RE(0x180, 4, FOG_DFDX);
PIN_RE(0x188, 4, FOG_DFDY);
PIN_RE(0x190, 4, AA_LINE);
PIN_RE(0x194, 4, AA_COV);
PIN_RE(0x198, 4, ALPHATEST);
PIN_RE(0x1a0, 4, BLEND_COLOR);
PIN_RE(0x1a8, 4, BLEND_FUNC);
PIN_RE(0x1c0, 4, DEPTH_FUNC);
PIN_RE(0x1c8, 8, DEPTH_ZS);
PIN_RE(0x1d0, 8, DEPTH_DZDX);
PIN_RE(0x1d8, 8, DEPTH_DZDY);
PIN_RE(0x1e0, 4, STENCIL_MODE);
PIN_RE(0x1e8, 4, STENCIL_MASK);
/* end mte-re */

/* begin gbe */
/* end gbe */

/* begin mace-pci-periph-timer */
/* end mace-pci-periph-timer */

/* begin mace-serial-dma-i2c */
/* end mace-serial-dma-i2c */

/* begin mace-audio-ad1843 */
/* end mace-audio-ad1843 */

/* begin mace-video */
/* end mace-video */

/* begin mace-ethernet-ics1890 */
/* end mace-ethernet-ics1890 */

/* begin aic7880 */
/* end aic7880 */

/* begin ds1685 */
/* end ds1685 */

/* begin ds2502 */
/* end ds2502 */

/* begin at29c040a */
/* end at29c040a */

static void test_pins_compiled(void)
{
    /* The assertions are at file scope; this gives TAP one result. */
    g_assert_true(true);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sgi/o2-regs/pins-compiled", test_pins_compiled);
    return g_test_run();
}
