/* generated from devices/mc/registers.toml by defs-gen - do not edit, change
 * the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 3b408061a3d742625865f62feb4bff9ac599d7951fda594be70158aaf68c6e28 */
/* SGI MC memory controller of the R4000 Indigo, Indy and Indigo2: CPU control,
 * GIO arbitration, memory configuration, error reporting and the graphics DMA
 * engine */
#ifndef MC_GEN_H
#define MC_GEN_H

#include <stdint.h>


/*
 * CPU control 0: refresh, parity reporting, watchdog enable, system and
 * graphics reset, interrupt enable, PROM-write bus error, warm resets, the
 * little-endian toggle, the MUX FIFO high-water mark and the bus-error data
 * stall. The Indigo PROM reads this register back after every store to any MC
 * register, as a write-buffer flush, and the kernel's first-revision workaround
 * is a dummy PROM read before each MC store. A qtest can check the reset value,
 * that the stall field and the high-water field read back what was written, and
 * that writing the warm-restart bit restarts the CPU without clearing memory.
 */
/* cpuctrl0: rw32, space mc, reset 0x100012; MC Chip Specification, section 5.1;
 * shipped code */
#define MC_CPUCTRL0_OFFSET                           0x4u /* established */
#define MC_CPUCTRL0_BUS_RATE_SHIFT                   28 /* established */
#define MC_CPUCTRL0_BUS_RATE_MASK                    0xfu
#define MC_CPUCTRL0_BUS_RATE_INPLACE (MC_CPUCTRL0_BUS_RATE_MASK << MC_CPUCTRL0_BUS_RATE_SHIFT)
#define MC_CPUCTRL0_BACK2_SHIFT                      27 /* established */
#define MC_CPUCTRL0_BACK2_MASK                       0x1u
#define MC_CPUCTRL0_BACK2_INPLACE (MC_CPUCTRL0_BACK2_MASK << MC_CPUCTRL0_BACK2_SHIFT)
#define MC_CPUCTRL0_R4K_CHK_PAR_N_SHIFT              26 /* established */
#define MC_CPUCTRL0_R4K_CHK_PAR_N_MASK               0x1u
#define MC_CPUCTRL0_R4K_CHK_PAR_N_INPLACE (MC_CPUCTRL0_R4K_CHK_PAR_N_MASK << MC_CPUCTRL0_R4K_CHK_PAR_N_SHIFT)
#define MC_CPUCTRL0_BAD_PAR_SHIFT                    25 /* established */
#define MC_CPUCTRL0_BAD_PAR_MASK                     0x1u
#define MC_CPUCTRL0_BAD_PAR_INPLACE (MC_CPUCTRL0_BAD_PAR_MASK << MC_CPUCTRL0_BAD_PAR_SHIFT)
#define MC_CPUCTRL0_MUX_HWM_SHIFT                    20 /* established */
#define MC_CPUCTRL0_MUX_HWM_MASK                     0x1fu
#define MC_CPUCTRL0_MUX_HWM_INPLACE (MC_CPUCTRL0_MUX_HWM_MASK << MC_CPUCTRL0_MUX_HWM_SHIFT)
#define MC_CPUCTRL0_WRST_SHIFT                       19 /* established */
#define MC_CPUCTRL0_WRST_MASK                        0x1u
#define MC_CPUCTRL0_WRST_INPLACE (MC_CPUCTRL0_WRST_MASK << MC_CPUCTRL0_WRST_SHIFT)
#define MC_CPUCTRL0_LITTLE_SHIFT                     18 /* established */
#define MC_CPUCTRL0_LITTLE_MASK                      0x1u
#define MC_CPUCTRL0_LITTLE_INPLACE (MC_CPUCTRL0_LITTLE_MASK << MC_CPUCTRL0_LITTLE_SHIFT)
#define MC_CPUCTRL0_WR_ST_SHIFT                      16 /* established */
#define MC_CPUCTRL0_WR_ST_MASK                       0x1u
#define MC_CPUCTRL0_WR_ST_INPLACE (MC_CPUCTRL0_WR_ST_MASK << MC_CPUCTRL0_WR_ST_SHIFT)
#define MC_CPUCTRL0_PROM_WR_EN_SHIFT                 15 /* established */
#define MC_CPUCTRL0_PROM_WR_EN_MASK                  0x1u
#define MC_CPUCTRL0_PROM_WR_EN_INPLACE (MC_CPUCTRL0_PROM_WR_EN_MASK << MC_CPUCTRL0_PROM_WR_EN_SHIFT)
#define MC_CPUCTRL0_SNOOP_EN_SHIFT                   14 /* established */
#define MC_CPUCTRL0_SNOOP_EN_MASK                    0x1u
#define MC_CPUCTRL0_SNOOP_EN_INPLACE (MC_CPUCTRL0_SNOOP_EN_MASK << MC_CPUCTRL0_SNOOP_EN_SHIFT)
#define MC_CPUCTRL0_INT_EN_SHIFT                     13 /* established */
#define MC_CPUCTRL0_INT_EN_MASK                      0x1u
#define MC_CPUCTRL0_INT_EN_INPLACE (MC_CPUCTRL0_INT_EN_MASK << MC_CPUCTRL0_INT_EN_SHIFT)
#define MC_CPUCTRL0_CMD_PAR_SHIFT                    12 /* established */
#define MC_CPUCTRL0_CMD_PAR_MASK                     0x1u
#define MC_CPUCTRL0_CMD_PAR_INPLACE (MC_CPUCTRL0_CMD_PAR_MASK << MC_CPUCTRL0_CMD_PAR_SHIFT)
#define MC_CPUCTRL0_EN_LOCK_SHIFT                    11 /* established */
#define MC_CPUCTRL0_EN_LOCK_MASK                     0x1u
#define MC_CPUCTRL0_EN_LOCK_INPLACE (MC_CPUCTRL0_EN_LOCK_MASK << MC_CPUCTRL0_EN_LOCK_SHIFT)
#define MC_CPUCTRL0_GRR_SHIFT                        10 /* established */
#define MC_CPUCTRL0_GRR_MASK                         0x1u
#define MC_CPUCTRL0_GRR_INPLACE (MC_CPUCTRL0_GRR_MASK << MC_CPUCTRL0_GRR_SHIFT)
#define MC_CPUCTRL0_SIN_SHIFT                        9 /* established */
#define MC_CPUCTRL0_SIN_MASK                         0x1u
#define MC_CPUCTRL0_SIN_INPLACE (MC_CPUCTRL0_SIN_MASK << MC_CPUCTRL0_SIN_SHIFT)
#define MC_CPUCTRL0_DOG_SHIFT                        8 /* established */
#define MC_CPUCTRL0_DOG_MASK                         0x1u
#define MC_CPUCTRL0_DOG_INPLACE (MC_CPUCTRL0_DOG_MASK << MC_CPUCTRL0_DOG_SHIFT)
#define MC_CPUCTRL0_CPR_SHIFT                        7 /* established */
#define MC_CPUCTRL0_CPR_MASK                         0x1u
#define MC_CPUCTRL0_CPR_INPLACE (MC_CPUCTRL0_CPR_MASK << MC_CPUCTRL0_CPR_SHIFT)
#define MC_CPUCTRL0_MPR_SHIFT                        6 /* established */
#define MC_CPUCTRL0_MPR_MASK                         0x1u
#define MC_CPUCTRL0_MPR_INPLACE (MC_CPUCTRL0_MPR_MASK << MC_CPUCTRL0_MPR_SHIFT)
#define MC_CPUCTRL0_GPR_SHIFT                        5 /* established */
#define MC_CPUCTRL0_GPR_MASK                         0x1u
#define MC_CPUCTRL0_GPR_INPLACE (MC_CPUCTRL0_GPR_MASK << MC_CPUCTRL0_GPR_SHIFT)
#define MC_CPUCTRL0_RFE_SHIFT                        4 /* established */
#define MC_CPUCTRL0_RFE_MASK                         0x1u
#define MC_CPUCTRL0_RFE_INPLACE (MC_CPUCTRL0_RFE_MASK << MC_CPUCTRL0_RFE_SHIFT)
#define MC_CPUCTRL0_REFS_SHIFT                       0 /* established */
#define MC_CPUCTRL0_REFS_MASK                        0xfu
#define MC_CPUCTRL0_REFS_INPLACE (MC_CPUCTRL0_REFS_MASK << MC_CPUCTRL0_REFS_SHIFT)

/*
 * CPU control 1: the CPU address/command FIFO high-water mark, GIO bus timeout
 * enable and the fixed-endianness selects for the HPC and the two GIO slots.
 * The HPC fixed bit must be set for an HPC1.5, which every Indigo uses, and
 * clear for an HPC3. A qtest can check the reset value and that bits outside
 * the defined ones read back as written or as zero (the source does not say
 * which).
 */
/* cpuctrl1: rw32, space mc, reset 0xc; MC Chip Specification, section 5.2;
 * shipped code */
#define MC_CPUCTRL1_OFFSET                           0xcu /* established */
#define MC_CPUCTRL1_EXP1_LITTLE_SHIFT                17 /* established */
#define MC_CPUCTRL1_EXP1_LITTLE_MASK                 0x1u
#define MC_CPUCTRL1_EXP1_LITTLE_INPLACE (MC_CPUCTRL1_EXP1_LITTLE_MASK << MC_CPUCTRL1_EXP1_LITTLE_SHIFT)
#define MC_CPUCTRL1_EXP1_FX_SHIFT                    16 /* established */
#define MC_CPUCTRL1_EXP1_FX_MASK                     0x1u
#define MC_CPUCTRL1_EXP1_FX_INPLACE (MC_CPUCTRL1_EXP1_FX_MASK << MC_CPUCTRL1_EXP1_FX_SHIFT)
#define MC_CPUCTRL1_EXP0_LITTLE_SHIFT                15 /* established */
#define MC_CPUCTRL1_EXP0_LITTLE_MASK                 0x1u
#define MC_CPUCTRL1_EXP0_LITTLE_INPLACE (MC_CPUCTRL1_EXP0_LITTLE_MASK << MC_CPUCTRL1_EXP0_LITTLE_SHIFT)
#define MC_CPUCTRL1_EXP0_FX_SHIFT                    14 /* established */
#define MC_CPUCTRL1_EXP0_FX_MASK                     0x1u
#define MC_CPUCTRL1_EXP0_FX_INPLACE (MC_CPUCTRL1_EXP0_FX_MASK << MC_CPUCTRL1_EXP0_FX_SHIFT)
#define MC_CPUCTRL1_HPC_LITTLE_SHIFT                 13 /* established */
#define MC_CPUCTRL1_HPC_LITTLE_MASK                  0x1u
#define MC_CPUCTRL1_HPC_LITTLE_INPLACE (MC_CPUCTRL1_HPC_LITTLE_MASK << MC_CPUCTRL1_HPC_LITTLE_SHIFT)
#define MC_CPUCTRL1_HPC_FX_SHIFT                     12 /* established */
#define MC_CPUCTRL1_HPC_FX_MASK                      0x1u
#define MC_CPUCTRL1_HPC_FX_INPLACE (MC_CPUCTRL1_HPC_FX_MASK << MC_CPUCTRL1_HPC_FX_SHIFT)
#define MC_CPUCTRL1_ABORT_EN_SHIFT                   4 /* established */
#define MC_CPUCTRL1_ABORT_EN_MASK                    0x1u
#define MC_CPUCTRL1_ABORT_EN_INPLACE (MC_CPUCTRL1_ABORT_EN_MASK << MC_CPUCTRL1_ABORT_EN_SHIFT)
#define MC_CPUCTRL1_MC_HWM_SHIFT                     0 /* established */
#define MC_CPUCTRL1_MC_HWM_MASK                      0xfu
#define MC_CPUCTRL1_MC_HWM_INPLACE (MC_CPUCTRL1_MC_HWM_MASK << MC_CPUCTRL1_MC_HWM_SHIFT)

/*
 * Watchdog timer. A read returns the 20-bit counter, which counts refresh
 * bursts and so wraps in about 67 seconds at the 62 microsecond refresh
 * interval; any write clears it. When CPUCTRL0 enables the watchdog, a wrap
 * resets the machine. The shipped code names the read and the write DOGC and
 * DOGR.
 */
/* dogc: rw32, space mc, reset 0x0; MC Chip Specification, section 5.3; shipped
 * code */
#define MC_DOGC_OFFSET                               0x14u /* established */
#define MC_DOGC_COUNT_SHIFT                          0 /* established */
#define MC_DOGC_COUNT_MASK                           0xfffffu
#define MC_DOGC_COUNT_INPLACE (MC_DOGC_COUNT_MASK << MC_DOGC_COUNT_SHIFT)

/*
 * MC revision and EISA-present bit. The specification gives revision A as 0 and
 * revision B as 1; shipped code treats revisions 0 and 1 specially and refers
 * to a 'revision C' part for large DRAM, which is inferred to read 3.
 */
/* sysid: r32, space mc, reset unknown; MC Chip Specification, section 5.4;
 * shipped code */
#define MC_SYSID_OFFSET                              0x1cu /* established */
#define MC_SYSID_EISA_SHIFT                          4 /* established */
#define MC_SYSID_EISA_MASK                           0x1u
#define MC_SYSID_EISA_INPLACE (MC_SYSID_EISA_MASK << MC_SYSID_EISA_SHIFT)
#define MC_SYSID_CHIP_REV_SHIFT                      0 /* established */
#define MC_SYSID_CHIP_REV_MASK                       0xfu
#define MC_SYSID_CHIP_REV_INPLACE (MC_SYSID_CHIP_REV_MASK << MC_SYSID_CHIP_REV_SHIFT)

/*
 * Divider and increment for the RPSS counter. The counter adds the increment
 * each time the CPU clock has been divided by the divider plus one. At a 50 MHz
 * CPU clock the reset value (divide by five, add one) counts every 100
 * nanoseconds; for a 33 MHz clock the specification says divide by ten and add
 * three. The shipped kernels write a different value (divide by two, add one).
 */
/* rpss_divider: rw32, space mc, reset 0x104; MC Chip Specification, section
 * 5.5; shipped code */
#define MC_RPSS_DIVIDER_OFFSET                       0x2cu /* established */
#define MC_RPSS_DIVIDER_INC_SHIFT                    8 /* established */
#define MC_RPSS_DIVIDER_INC_MASK                     0xffu
#define MC_RPSS_DIVIDER_INC_INPLACE (MC_RPSS_DIVIDER_INC_MASK << MC_RPSS_DIVIDER_INC_SHIFT)
#define MC_RPSS_DIVIDER_DIV_SHIFT                    0 /* established */
#define MC_RPSS_DIVIDER_DIV_MASK                     0xffu
#define MC_RPSS_DIVIDER_DIV_INPLACE (MC_RPSS_DIVIDER_DIV_MASK << MC_RPSS_DIVIDER_DIV_SHIFT)

/*
 * Bit-banged serial interface to the 93C56-class EEPROM that holds the R4000
 * mode stream. The first three EEPROM bits are read by the MC itself at reset:
 * byte order, HPC bus width and a reserved bit. Software rewrites the EEPROM
 * through this register and then restarts the CPU to change byte order. The
 * data-in bit cannot be written. A qtest can check that data-in follows the
 * modelled EEPROM and that chip-select and clock read back.
 */
/* eerom: rw32, space mc, reset 0x0; MC Chip Specification, section 5.6; shipped
 * code */
#define MC_EEROM_OFFSET                              0x34u /* established */
#define MC_EEROM_SDATA_IN_SHIFT                      4 /* established */
#define MC_EEROM_SDATA_IN_MASK                       0x1u
#define MC_EEROM_SDATA_IN_INPLACE (MC_EEROM_SDATA_IN_MASK << MC_EEROM_SDATA_IN_SHIFT)
#define MC_EEROM_SDATA_OUT_SHIFT                     3 /* established */
#define MC_EEROM_SDATA_OUT_MASK                      0x1u
#define MC_EEROM_SDATA_OUT_INPLACE (MC_EEROM_SDATA_OUT_MASK << MC_EEROM_SDATA_OUT_SHIFT)
#define MC_EEROM_SCK_SHIFT                           2 /* established */
#define MC_EEROM_SCK_MASK                            0x1u
#define MC_EEROM_SCK_INPLACE (MC_EEROM_SCK_MASK << MC_EEROM_SCK_SHIFT)
#define MC_EEROM_CS_SHIFT                            1 /* established */
#define MC_EEROM_CS_MASK                             0x1u
#define MC_EEROM_CS_INPLACE (MC_EEROM_CS_MASK << MC_EEROM_CS_SHIFT)
#define MC_EEROM_PRE_SHIFT                           0 /* inferred */
#define MC_EEROM_PRE_MASK                            0x1u
#define MC_EEROM_PRE_INPLACE (MC_EEROM_PRE_MASK << MC_EEROM_PRE_SHIFT)

/*
 * Refresh counter preload. The counter counts down at the CPU clock and, on
 * reaching zero, reloads from this register and requests a refresh burst. It
 * should hold the number of CPU clocks in 62.5 microseconds.
 */
/* ctrld: rw32, space mc, reset 0xc30; MC Chip Specification, section 5.7;
 * shipped code */
#define MC_CTRLD_OFFSET                              0x44u /* established */
#define MC_CTRLD_REF_SHIFT                           0 /* established */
#define MC_CTRLD_REF_MASK                            0xffffu
#define MC_CTRLD_REF_INPLACE (MC_CTRLD_REF_MASK << MC_CTRLD_REF_SHIFT)

/*
 * Current value of the refresh counter.
 */
/* ref_ctr: r32, space mc, reset unknown; MC Chip Specification, section 5.8;
 * shipped code */
#define MC_REF_CTR_OFFSET                            0x4cu /* established */
#define MC_REF_CTR_REFC_SHIFT                        0 /* established */
#define MC_REF_CTR_REFC_MASK                         0xffffu
#define MC_REF_CTR_REFC_INPLACE (MC_REF_CTR_REFC_MASK << MC_REF_CTR_REFC_SHIFT)

/*
 * GIO arbitration parameters: per-device bus width, real-time or long-burst
 * class, bus-master ability and pipelining. Real-time devices are served in
 * fixed priority; long-burst devices round-robin with the CPU between each. The
 * shipped kernel comments that reads of this register and of the two time
 * registers can return corrupted values, so it writes from a software copy and
 * never reads back. A qtest can check the reset value and that every defined
 * bit stores.
 */
/* gio64_arb: rw32, space mc, reset 0x400; MC Chip Specification, section 5.9;
 * shipped code */
#define MC_GIO64_ARB_OFFSET                          0x84u /* established */
#define MC_GIO64_ARB_EXP1_PIPED_SHIFT                15 /* established */
#define MC_GIO64_ARB_EXP1_PIPED_MASK                 0x1u
#define MC_GIO64_ARB_EXP1_PIPED_INPLACE (MC_GIO64_ARB_EXP1_PIPED_MASK << MC_GIO64_ARB_EXP1_PIPED_SHIFT)
#define MC_GIO64_ARB_EXP0_PIPED_SHIFT                14 /* established */
#define MC_GIO64_ARB_EXP0_PIPED_MASK                 0x1u
#define MC_GIO64_ARB_EXP0_PIPED_INPLACE (MC_GIO64_ARB_EXP0_PIPED_MASK << MC_GIO64_ARB_EXP0_PIPED_SHIFT)
#define MC_GIO64_ARB_EXP1_MST_SHIFT                  13 /* established */
#define MC_GIO64_ARB_EXP1_MST_MASK                   0x1u
#define MC_GIO64_ARB_EXP1_MST_INPLACE (MC_GIO64_ARB_EXP1_MST_MASK << MC_GIO64_ARB_EXP1_MST_SHIFT)
#define MC_GIO64_ARB_EXP0_MST_SHIFT                  12 /* established */
#define MC_GIO64_ARB_EXP0_MST_MASK                   0x1u
#define MC_GIO64_ARB_EXP0_MST_INPLACE (MC_GIO64_ARB_EXP0_MST_MASK << MC_GIO64_ARB_EXP0_MST_SHIFT)
#define MC_GIO64_ARB_GRX_MST_SHIFT                   11 /* established */
#define MC_GIO64_ARB_GRX_MST_MASK                    0x1u
#define MC_GIO64_ARB_GRX_MST_INPLACE (MC_GIO64_ARB_GRX_MST_MASK << MC_GIO64_ARB_GRX_MST_SHIFT)
#define MC_GIO64_ARB_ONE_GIO_SHIFT                   10 /* established */
#define MC_GIO64_ARB_ONE_GIO_MASK                    0x1u
#define MC_GIO64_ARB_ONE_GIO_INPLACE (MC_GIO64_ARB_ONE_GIO_MASK << MC_GIO64_ARB_ONE_GIO_SHIFT)
#define MC_GIO64_ARB_EISA_MST_SHIFT                  9 /* established */
#define MC_GIO64_ARB_EISA_MST_MASK                   0x1u
#define MC_GIO64_ARB_EISA_MST_INPLACE (MC_GIO64_ARB_EISA_MST_MASK << MC_GIO64_ARB_EISA_MST_SHIFT)
#define MC_GIO64_ARB_EXP1_RT_SHIFT                   8 /* established */
#define MC_GIO64_ARB_EXP1_RT_MASK                    0x1u
#define MC_GIO64_ARB_EXP1_RT_INPLACE (MC_GIO64_ARB_EXP1_RT_MASK << MC_GIO64_ARB_EXP1_RT_SHIFT)
#define MC_GIO64_ARB_EXP0_RT_SHIFT                   7 /* established */
#define MC_GIO64_ARB_EXP0_RT_MASK                    0x1u
#define MC_GIO64_ARB_EXP0_RT_INPLACE (MC_GIO64_ARB_EXP0_RT_MASK << MC_GIO64_ARB_EXP0_RT_SHIFT)
#define MC_GIO64_ARB_GRX_RT_SHIFT                    6 /* established */
#define MC_GIO64_ARB_GRX_RT_MASK                     0x1u
#define MC_GIO64_ARB_GRX_RT_INPLACE (MC_GIO64_ARB_GRX_RT_MASK << MC_GIO64_ARB_GRX_RT_SHIFT)
#define MC_GIO64_ARB_HPC_EXP_SIZE_64_SHIFT           5 /* established */
#define MC_GIO64_ARB_HPC_EXP_SIZE_64_MASK            0x1u
#define MC_GIO64_ARB_HPC_EXP_SIZE_64_INPLACE (MC_GIO64_ARB_HPC_EXP_SIZE_64_MASK << MC_GIO64_ARB_HPC_EXP_SIZE_64_SHIFT)
#define MC_GIO64_ARB_EISA_SIZE_64_SHIFT              4 /* established */
#define MC_GIO64_ARB_EISA_SIZE_64_MASK               0x1u
#define MC_GIO64_ARB_EISA_SIZE_64_INPLACE (MC_GIO64_ARB_EISA_SIZE_64_MASK << MC_GIO64_ARB_EISA_SIZE_64_SHIFT)
#define MC_GIO64_ARB_EXP1_SIZE_64_SHIFT              3 /* established */
#define MC_GIO64_ARB_EXP1_SIZE_64_MASK               0x1u
#define MC_GIO64_ARB_EXP1_SIZE_64_INPLACE (MC_GIO64_ARB_EXP1_SIZE_64_MASK << MC_GIO64_ARB_EXP1_SIZE_64_SHIFT)
#define MC_GIO64_ARB_EXP0_SIZE_64_SHIFT              2 /* established */
#define MC_GIO64_ARB_EXP0_SIZE_64_MASK               0x1u
#define MC_GIO64_ARB_EXP0_SIZE_64_INPLACE (MC_GIO64_ARB_EXP0_SIZE_64_MASK << MC_GIO64_ARB_EXP0_SIZE_64_SHIFT)
#define MC_GIO64_ARB_GRX_SIZE_64_SHIFT               1 /* established */
#define MC_GIO64_ARB_GRX_SIZE_64_MASK                0x1u
#define MC_GIO64_ARB_GRX_SIZE_64_INPLACE (MC_GIO64_ARB_GRX_SIZE_64_MASK << MC_GIO64_ARB_GRX_SIZE_64_SHIFT)
#define MC_GIO64_ARB_HPC_SIZE_64_SHIFT               0 /* established */
#define MC_GIO64_ARB_HPC_SIZE_64_MASK                0x1u
#define MC_GIO64_ARB_HPC_SIZE_64_INPLACE (MC_GIO64_ARB_HPC_SIZE_64_MASK << MC_GIO64_ARB_HPC_SIZE_64_SHIFT)

/*
 * Length of the CPU's arbitration slot in GIO clocks. The CPU holds the bus for
 * the whole period even if idle. The shipped code writes 43 (about 1.3
 * microseconds at 33 MHz).
 */
/* cpu_time: rw32, space mc, reset 0x100; MC Chip Specification, section 5.10;
 * shipped code */
#define MC_CPU_TIME_OFFSET                           0x8cu /* established */
#define MC_CPU_TIME_TIME_SHIFT                       0 /* established */
#define MC_CPU_TIME_TIME_MASK                        0xffffu
#define MC_CPU_TIME_TIME_INPLACE (MC_CPU_TIME_TIME_MASK << MC_CPU_TIME_TIME_SHIFT)

/*
 * Length of the long-burst devices' arbitration slot in GIO clocks. Unlike the
 * CPU's, a long-burst slot ends when the device stops using the bus. The
 * shipped code writes 847 (about 25 microseconds at 33 MHz).
 */
/* lb_time: rw32, space mc, reset 0x200; MC Chip Specification, section 5.11;
 * shipped code */
#define MC_LB_TIME_OFFSET                            0x9cu /* established */
#define MC_LB_TIME_TIME_SHIFT                        0 /* established */
#define MC_LB_TIME_TIME_MASK                         0xffffu
#define MC_LB_TIME_TIME_INPLACE (MC_LB_TIME_TIME_MASK << MC_LB_TIME_TIME_SHIFT)

/*
 * Memory configuration for banks 0 (high half) and 1 (low half). Each bank is
 * four 36-bit SIMMs of one size. The base is compared with physical address
 * bits 29 to 22, so it is in 4 MiB units and must be a multiple of the bank
 * size; larger banks go at lower bases. A zero half means no usable bank. The
 * specification gives only the valid bits a reset value of 0. If two valid
 * banks overlap, accesses raise a bus error and do not complete.
 */
/* memcfg0: rw32, space mc, reset unknown; MC Chip Specification, section 5.12;
 * shipped code */
#define MC_MEMCFG0_OFFSET                            0xc4u /* established */
#define MC_MEMCFG0_BNK0_SHIFT                        30 /* established */
#define MC_MEMCFG0_BNK0_MASK                         0x1u
#define MC_MEMCFG0_BNK0_INPLACE (MC_MEMCFG0_BNK0_MASK << MC_MEMCFG0_BNK0_SHIFT)
#define MC_MEMCFG0_VLD0_SHIFT                        29 /* established */
#define MC_MEMCFG0_VLD0_MASK                         0x1u
#define MC_MEMCFG0_VLD0_INPLACE (MC_MEMCFG0_VLD0_MASK << MC_MEMCFG0_VLD0_SHIFT)
#define MC_MEMCFG0_MSIZE0_SHIFT                      24 /* established */
#define MC_MEMCFG0_MSIZE0_MASK                       0x1fu
#define MC_MEMCFG0_MSIZE0_INPLACE (MC_MEMCFG0_MSIZE0_MASK << MC_MEMCFG0_MSIZE0_SHIFT)
#define MC_MEMCFG0_BASE0_SHIFT                       16 /* established */
#define MC_MEMCFG0_BASE0_MASK                        0xffu
#define MC_MEMCFG0_BASE0_INPLACE (MC_MEMCFG0_BASE0_MASK << MC_MEMCFG0_BASE0_SHIFT)
#define MC_MEMCFG0_BNK1_SHIFT                        14 /* established */
#define MC_MEMCFG0_BNK1_MASK                         0x1u
#define MC_MEMCFG0_BNK1_INPLACE (MC_MEMCFG0_BNK1_MASK << MC_MEMCFG0_BNK1_SHIFT)
#define MC_MEMCFG0_VLD1_SHIFT                        13 /* established */
#define MC_MEMCFG0_VLD1_MASK                         0x1u
#define MC_MEMCFG0_VLD1_INPLACE (MC_MEMCFG0_VLD1_MASK << MC_MEMCFG0_VLD1_SHIFT)
#define MC_MEMCFG0_MSIZE1_SHIFT                      8 /* established */
#define MC_MEMCFG0_MSIZE1_MASK                       0x1fu
#define MC_MEMCFG0_MSIZE1_INPLACE (MC_MEMCFG0_MSIZE1_MASK << MC_MEMCFG0_MSIZE1_SHIFT)
#define MC_MEMCFG0_BASE1_SHIFT                       0 /* established */
#define MC_MEMCFG0_BASE1_MASK                        0xffu
#define MC_MEMCFG0_BASE1_INPLACE (MC_MEMCFG0_BASE1_MASK << MC_MEMCFG0_BASE1_SHIFT)

/*
 * Memory configuration for banks 2 (high half) and 3 (low half); the layout is
 * that of the first configuration register.
 */
/* memcfg1: rw32, space mc, reset unknown; MC Chip Specification, section 5.12;
 * shipped code */
#define MC_MEMCFG1_OFFSET                            0xccu /* established */
#define MC_MEMCFG1_BNK2_SHIFT                        30 /* established */
#define MC_MEMCFG1_BNK2_MASK                         0x1u
#define MC_MEMCFG1_BNK2_INPLACE (MC_MEMCFG1_BNK2_MASK << MC_MEMCFG1_BNK2_SHIFT)
#define MC_MEMCFG1_VLD2_SHIFT                        29 /* established */
#define MC_MEMCFG1_VLD2_MASK                         0x1u
#define MC_MEMCFG1_VLD2_INPLACE (MC_MEMCFG1_VLD2_MASK << MC_MEMCFG1_VLD2_SHIFT)
#define MC_MEMCFG1_MSIZE2_SHIFT                      24 /* established */
#define MC_MEMCFG1_MSIZE2_MASK                       0x1fu
#define MC_MEMCFG1_MSIZE2_INPLACE (MC_MEMCFG1_MSIZE2_MASK << MC_MEMCFG1_MSIZE2_SHIFT)
#define MC_MEMCFG1_BASE2_SHIFT                       16 /* established */
#define MC_MEMCFG1_BASE2_MASK                        0xffu
#define MC_MEMCFG1_BASE2_INPLACE (MC_MEMCFG1_BASE2_MASK << MC_MEMCFG1_BASE2_SHIFT)
#define MC_MEMCFG1_BNK3_SHIFT                        14 /* established */
#define MC_MEMCFG1_BNK3_MASK                         0x1u
#define MC_MEMCFG1_BNK3_INPLACE (MC_MEMCFG1_BNK3_MASK << MC_MEMCFG1_BNK3_SHIFT)
#define MC_MEMCFG1_VLD3_SHIFT                        13 /* established */
#define MC_MEMCFG1_VLD3_MASK                         0x1u
#define MC_MEMCFG1_VLD3_INPLACE (MC_MEMCFG1_VLD3_MASK << MC_MEMCFG1_VLD3_SHIFT)
#define MC_MEMCFG1_MSIZE3_SHIFT                      8 /* established */
#define MC_MEMCFG1_MSIZE3_MASK                       0x1fu
#define MC_MEMCFG1_MSIZE3_INPLACE (MC_MEMCFG1_MSIZE3_MASK << MC_MEMCFG1_MSIZE3_SHIFT)
#define MC_MEMCFG1_BASE3_SHIFT                       0 /* established */
#define MC_MEMCFG1_BASE3_MASK                        0xffu
#define MC_MEMCFG1_BASE3_INPLACE (MC_MEMCFG1_BASE3_MASK << MC_MEMCFG1_BASE3_SHIFT)

/*
 * DRAM timing used for CPU accesses, in CPU clocks. The Indigo PROM writes
 * 0x11453433 and tests the register by walking a one bit through the low 28
 * bits, then restoring the old value. A qtest can check the reset value and
 * that bits 27 to 0 store.
 */
/* cpu_memacc: rw32, space mc, reset 0x1454333; MC Chip Specification, section
 * 5.13; shipped code */
#define MC_CPU_MEMACC_OFFSET                         0xd4u /* established */
#define MC_CPU_MEMACC_ALIAS_512M_SHIFT               29 /* established */
#define MC_CPU_MEMACC_ALIAS_512M_MASK                0x1u
#define MC_CPU_MEMACC_ALIAS_512M_INPLACE (MC_CPU_MEMACC_ALIAS_512M_MASK << MC_CPU_MEMACC_ALIAS_512M_SHIFT)
#define MC_CPU_MEMACC_CAS_HALF_SHIFT                 28 /* established */
#define MC_CPU_MEMACC_CAS_HALF_MASK                  0x1u
#define MC_CPU_MEMACC_CAS_HALF_INPLACE (MC_CPU_MEMACC_CAS_HALF_MASK << MC_CPU_MEMACC_CAS_HALF_SHIFT)
#define MC_CPU_MEMACC_CBR_SHIFT                      24 /* established */
#define MC_CPU_MEMACC_CBR_MASK                       0xfu
#define MC_CPU_MEMACC_CBR_INPLACE (MC_CPU_MEMACC_CBR_MASK << MC_CPU_MEMACC_CBR_SHIFT)
#define MC_CPU_MEMACC_RASL_SHIFT                     20 /* established */
#define MC_CPU_MEMACC_RASL_MASK                      0xfu
#define MC_CPU_MEMACC_RASL_INPLACE (MC_CPU_MEMACC_RASL_MASK << MC_CPU_MEMACC_RASL_SHIFT)
#define MC_CPU_MEMACC_RCASL_SHIFT                    16 /* established */
#define MC_CPU_MEMACC_RCASL_MASK                     0xfu
#define MC_CPU_MEMACC_RCASL_INPLACE (MC_CPU_MEMACC_RCASL_MASK << MC_CPU_MEMACC_RCASL_SHIFT)
#define MC_CPU_MEMACC_RASH_SHIFT                     12 /* established */
#define MC_CPU_MEMACC_RASH_MASK                      0xfu
#define MC_CPU_MEMACC_RASH_INPLACE (MC_CPU_MEMACC_RASH_MASK << MC_CPU_MEMACC_RASH_SHIFT)
#define MC_CPU_MEMACC_ROW_SHIFT                      8 /* established */
#define MC_CPU_MEMACC_ROW_MASK                       0xfu
#define MC_CPU_MEMACC_ROW_INPLACE (MC_CPU_MEMACC_ROW_MASK << MC_CPU_MEMACC_ROW_SHIFT)
#define MC_CPU_MEMACC_RD_COL_SHIFT                   4 /* established */
#define MC_CPU_MEMACC_RD_COL_MASK                    0xfu
#define MC_CPU_MEMACC_RD_COL_INPLACE (MC_CPU_MEMACC_RD_COL_MASK << MC_CPU_MEMACC_RD_COL_SHIFT)
#define MC_CPU_MEMACC_WR_COL_SHIFT                   0 /* established */
#define MC_CPU_MEMACC_WR_COL_MASK                    0xfu
#define MC_CPU_MEMACC_WR_COL_INPLACE (MC_CPU_MEMACC_WR_COL_MASK << MC_CPU_MEMACC_WR_COL_SHIFT)

/*
 * DRAM timing used for GIO accesses, in GIO clocks. The specification
 * recommends write and read column 2, row 3 and precharge 2; the Indigo PROM
 * writes read column 3, the Indy and Indigo2 PROMs read column 2.
 */
/* gio_memacc: rw32, space mc, reset 0x4333; MC Chip Specification, section
 * 5.13; shipped code */
#define MC_GIO_MEMACC_OFFSET                         0xdcu /* established */
#define MC_GIO_MEMACC_ALIAS_512M_SHIFT               29 /* established */
#define MC_GIO_MEMACC_ALIAS_512M_MASK                0x1u
#define MC_GIO_MEMACC_ALIAS_512M_INPLACE (MC_GIO_MEMACC_ALIAS_512M_MASK << MC_GIO_MEMACC_ALIAS_512M_SHIFT)
#define MC_GIO_MEMACC_ADDR_HALF_SHIFT                17 /* established */
#define MC_GIO_MEMACC_ADDR_HALF_MASK                 0x1u
#define MC_GIO_MEMACC_ADDR_HALF_INPLACE (MC_GIO_MEMACC_ADDR_HALF_MASK << MC_GIO_MEMACC_ADDR_HALF_SHIFT)
#define MC_GIO_MEMACC_CAS_HALF_SHIFT                 16 /* established */
#define MC_GIO_MEMACC_CAS_HALF_MASK                  0x1u
#define MC_GIO_MEMACC_CAS_HALF_INPLACE (MC_GIO_MEMACC_CAS_HALF_MASK << MC_GIO_MEMACC_CAS_HALF_SHIFT)
#define MC_GIO_MEMACC_RASH_SHIFT                     12 /* established */
#define MC_GIO_MEMACC_RASH_MASK                      0xfu
#define MC_GIO_MEMACC_RASH_INPLACE (MC_GIO_MEMACC_RASH_MASK << MC_GIO_MEMACC_RASH_SHIFT)
#define MC_GIO_MEMACC_ROW_SHIFT                      8 /* established */
#define MC_GIO_MEMACC_ROW_MASK                       0xfu
#define MC_GIO_MEMACC_ROW_INPLACE (MC_GIO_MEMACC_ROW_MASK << MC_GIO_MEMACC_ROW_SHIFT)
#define MC_GIO_MEMACC_RD_COL_SHIFT                   4 /* established */
#define MC_GIO_MEMACC_RD_COL_MASK                    0xfu
#define MC_GIO_MEMACC_RD_COL_INPLACE (MC_GIO_MEMACC_RD_COL_MASK << MC_GIO_MEMACC_RD_COL_SHIFT)
#define MC_GIO_MEMACC_WR_COL_SHIFT                   0 /* established */
#define MC_GIO_MEMACC_WR_COL_MASK                    0xfu
#define MC_GIO_MEMACC_WR_COL_INPLACE (MC_GIO_MEMACC_WR_COL_MASK << MC_GIO_MEMACC_WR_COL_SHIFT)

/*
 * Address of the last CPU parity or bus error; valid only while an error bit is
 * set in the CPU error status. For a parity error the low three bits are
 * meaningless and the status byte field gives the failing byte lane. The
 * specification's revision B fix list says revision A could latch the wrong
 * address when a write follows a read that failed parity.
 */
/* cpu_err_addr: r32, space mc, reset 0x0; MC Chip Specification, section 5.14;
 * shipped code */
#define MC_CPU_ERR_ADDR_OFFSET                       0xe4u /* established */
#define MC_CPU_ERR_ADDR_ADDR_SHIFT                   0 /* established */
#define MC_CPU_ERR_ADDR_ADDR_MASK                    0xffffffffu
#define MC_CPU_ERR_ADDR_ADDR_INPLACE (MC_CPU_ERR_ADDR_ADDR_MASK << MC_CPU_ERR_ADDR_ADDR_SHIFT)

/*
 * CPU error status. Any write clears it (the PROM and the kernel write zero).
 * The bits are sticky. A qtest can check that a write of any value clears every
 * bit and that a CPU read of an unmapped address sets the address-error bit.
 */
/* cpu_err_stat: rw32, space mc, reset 0x0; MC Chip Specification, section 5.15;
 * shipped code */
#define MC_CPU_ERR_STAT_OFFSET                       0xecu /* established */
#define MC_CPU_ERR_STAT_BAD_DATA_SHIFT               13 /* established */
#define MC_CPU_ERR_STAT_BAD_DATA_MASK                0x1u
#define MC_CPU_ERR_STAT_BAD_DATA_INPLACE (MC_CPU_ERR_STAT_BAD_DATA_MASK << MC_CPU_ERR_STAT_BAD_DATA_SHIFT)
#define MC_CPU_ERR_STAT_SYSCMD_PAR_SHIFT             12 /* established */
#define MC_CPU_ERR_STAT_SYSCMD_PAR_MASK              0x1u
#define MC_CPU_ERR_STAT_SYSCMD_PAR_INPLACE (MC_CPU_ERR_STAT_SYSCMD_PAR_MASK << MC_CPU_ERR_STAT_SYSCMD_PAR_SHIFT)
#define MC_CPU_ERR_STAT_SYSAD_PAR_SHIFT              11 /* established */
#define MC_CPU_ERR_STAT_SYSAD_PAR_MASK               0x1u
#define MC_CPU_ERR_STAT_SYSAD_PAR_INPLACE (MC_CPU_ERR_STAT_SYSAD_PAR_MASK << MC_CPU_ERR_STAT_SYSAD_PAR_SHIFT)
#define MC_CPU_ERR_STAT_ADDR_SHIFT                   10 /* established */
#define MC_CPU_ERR_STAT_ADDR_MASK                    0x1u
#define MC_CPU_ERR_STAT_ADDR_INPLACE (MC_CPU_ERR_STAT_ADDR_MASK << MC_CPU_ERR_STAT_ADDR_SHIFT)
#define MC_CPU_ERR_STAT_PAR_SHIFT                    9 /* established */
#define MC_CPU_ERR_STAT_PAR_MASK                     0x1u
#define MC_CPU_ERR_STAT_PAR_INPLACE (MC_CPU_ERR_STAT_PAR_MASK << MC_CPU_ERR_STAT_PAR_SHIFT)
#define MC_CPU_ERR_STAT_RD_SHIFT                     8 /* established */
#define MC_CPU_ERR_STAT_RD_MASK                      0x1u
#define MC_CPU_ERR_STAT_RD_INPLACE (MC_CPU_ERR_STAT_RD_MASK << MC_CPU_ERR_STAT_RD_SHIFT)
#define MC_CPU_ERR_STAT_BYTE_SHIFT                   0 /* established */
#define MC_CPU_ERR_STAT_BYTE_MASK                    0xffu
#define MC_CPU_ERR_STAT_BYTE_INPLACE (MC_CPU_ERR_STAT_BYTE_MASK << MC_CPU_ERR_STAT_BYTE_SHIFT)

/*
 * Address of the last GIO parity or bus error, valid while a GIO error bit is
 * set. Low two bits are meaningless for 32-bit devices, low three for 64-bit.
 */
/* gio_err_addr: r32, space mc, reset 0x0; MC Chip Specification, section 5.16;
 * shipped code */
#define MC_GIO_ERR_ADDR_OFFSET                       0xf4u /* established */
#define MC_GIO_ERR_ADDR_ADDR_SHIFT                   0 /* established */
#define MC_GIO_ERR_ADDR_ADDR_MASK                    0xffffffffu
#define MC_GIO_ERR_ADDR_ADDR_INPLACE (MC_GIO_ERR_ADDR_ADDR_MASK << MC_GIO_ERR_ADDR_ADDR_SHIFT)

/*
 * GIO error status. Any write clears it. The bits are sticky.
 */
/* gio_err_stat: rw32, space mc, reset 0x0; MC Chip Specification, section 5.17;
 * shipped code */
#define MC_GIO_ERR_STAT_OFFSET                       0xfcu /* established */
#define MC_GIO_ERR_STAT_PIO_WR_PAR_SHIFT             15 /* established */
#define MC_GIO_ERR_STAT_PIO_WR_PAR_MASK              0x1u
#define MC_GIO_ERR_STAT_PIO_WR_PAR_INPLACE (MC_GIO_ERR_STAT_PIO_WR_PAR_MASK << MC_GIO_ERR_STAT_PIO_WR_PAR_SHIFT)
#define MC_GIO_ERR_STAT_PIO_RD_PAR_SHIFT             14 /* established */
#define MC_GIO_ERR_STAT_PIO_RD_PAR_MASK              0x1u
#define MC_GIO_ERR_STAT_PIO_RD_PAR_INPLACE (MC_GIO_ERR_STAT_PIO_RD_PAR_MASK << MC_GIO_ERR_STAT_PIO_RD_PAR_SHIFT)
#define MC_GIO_ERR_STAT_BC_SHIFT                     13 /* established */
#define MC_GIO_ERR_STAT_BC_MASK                      0x1u
#define MC_GIO_ERR_STAT_BC_INPLACE (MC_GIO_ERR_STAT_BC_MASK << MC_GIO_ERR_STAT_BC_SHIFT)
#define MC_GIO_ERR_STAT_ADDR_SHIFT                   12 /* established */
#define MC_GIO_ERR_STAT_ADDR_MASK                    0x1u
#define MC_GIO_ERR_STAT_ADDR_INPLACE (MC_GIO_ERR_STAT_ADDR_MASK << MC_GIO_ERR_STAT_ADDR_SHIFT)
#define MC_GIO_ERR_STAT_PROM_SHIFT                   11 /* established */
#define MC_GIO_ERR_STAT_PROM_MASK                    0x1u
#define MC_GIO_ERR_STAT_PROM_INPLACE (MC_GIO_ERR_STAT_PROM_MASK << MC_GIO_ERR_STAT_PROM_SHIFT)
#define MC_GIO_ERR_STAT_TIME_SHIFT                   10 /* established */
#define MC_GIO_ERR_STAT_TIME_MASK                    0x1u
#define MC_GIO_ERR_STAT_TIME_INPLACE (MC_GIO_ERR_STAT_TIME_MASK << MC_GIO_ERR_STAT_TIME_SHIFT)
#define MC_GIO_ERR_STAT_WR_PAR_SHIFT                 9 /* established */
#define MC_GIO_ERR_STAT_WR_PAR_MASK                  0x1u
#define MC_GIO_ERR_STAT_WR_PAR_INPLACE (MC_GIO_ERR_STAT_WR_PAR_MASK << MC_GIO_ERR_STAT_WR_PAR_SHIFT)
#define MC_GIO_ERR_STAT_RD_PAR_SHIFT                 8 /* established */
#define MC_GIO_ERR_STAT_RD_PAR_MASK                  0x1u
#define MC_GIO_ERR_STAT_RD_PAR_INPLACE (MC_GIO_ERR_STAT_RD_PAR_MASK << MC_GIO_ERR_STAT_RD_PAR_SHIFT)
#define MC_GIO_ERR_STAT_BYTE_SHIFT                   0 /* established */
#define MC_GIO_ERR_STAT_BYTE_MASK                    0xffu
#define MC_GIO_ERR_STAT_BYTE_INPLACE (MC_GIO_ERR_STAT_BYTE_MASK << MC_GIO_ERR_STAT_BYTE_SHIFT)

/*
 * System semaphore, in the privileged register page. A read returns the bit and
 * sets it to one; a write stores bit 0.
 */
/* sys_semaphore: rw32, space mc, reset 0x0; MC Chip Specification, sections
 * 2.6.1 and 5.18; shipped code */
#define MC_SYS_SEMAPHORE_OFFSET                      0x104u /* established */
#define MC_SYS_SEMAPHORE_SEM_SHIFT                   0 /* established */
#define MC_SYS_SEMAPHORE_SEM_MASK                    0x1u
#define MC_SYS_SEMAPHORE_SEM_INPLACE (MC_SYS_SEMAPHORE_SEM_MASK << MC_SYS_SEMAPHORE_SEM_SHIFT)

/*
 * Writing 0 locks every device except the CPU out of main memory, for a locked
 * CPU sequence; 1 releases.
 */
/* lock_memory: rw32, space mc, reset 0x1; MC Chip Specification, section 5.19;
 * shipped code */
#define MC_LOCK_MEMORY_OFFSET                        0x10cu /* established */
#define MC_LOCK_MEMORY_LOCK_N_SHIFT                  0 /* established */
#define MC_LOCK_MEMORY_LOCK_N_MASK                   0x1u
#define MC_LOCK_MEMORY_LOCK_N_INPLACE (MC_LOCK_MEMORY_LOCK_N_MASK << MC_LOCK_MEMORY_LOCK_N_SHIFT)

/*
 * Writing 0 asserts the EISA lock output. The Indigo has no EISA bus, so the
 * register has no effect there (inferred from the absent bus).
 */
/* eisa_lock: rw32, space mc, reset 0x1; MC Chip Specification, section 5.20;
 * shipped code */
#define MC_EISA_LOCK_OFFSET                          0x114u /* established */
#define MC_EISA_LOCK_LOCK_SHIFT                      0 /* established */
#define MC_EISA_LOCK_LOCK_MASK                       0x1u
#define MC_EISA_LOCK_LOCK_INPLACE (MC_EISA_LOCK_LOCK_MASK << MC_EISA_LOCK_LOCK_SHIFT)

/*
 * GIO address mask of the graphics DMA. Each bit set here takes that bit of the
 * address the engine drives onto the GIO bus from the substitution register
 * instead of from the programmed GIO address: the diagnostic programs a GIO
 * address with the mask bits cleared and the substitution register holding the
 * same bits, and the DMA reaches the same slave. Software that does not use the
 * feature writes zero to both registers (kernel start-up and the diagnostic
 * setup do; the 4.0.5G PROM zeroes them in its DMA test setup and the 4.0.5D
 * PROM never touches them), which leaves the address as programmed. Whether the
 * replacement applies to every address the engine generates while a line
 * advances, or only to the programmed start address, is not shown by any held
 * source. The reset value is unknown. A qtest can check that the register
 * stores all 32 bits and that a transfer with mask 0 and substitution 0 reaches
 * the programmed GIO address unchanged.
 */
/* dma_gio_mask: rw32, space mc, reset unknown */
#define MC_DMA_GIO_MASK_OFFSET                       0x154u /* established */

/*
 * GIO address substitution bits: the values the mask register's set bits take
 * in the GIO address of a graphics DMA. The diagnostic loads it with the
 * physical address of its target register ANDed with the mask. The reset value
 * is unknown. A qtest can check readback and, with a mask of 0xffffffff, that a
 * transfer programmed with GIO address 0 lands on the substitution address.
 */
/* dma_gio_sub: rw32, space mc, reset unknown */
#define MC_DMA_GIO_SUB_OFFSET                        0x15cu /* established */

/*
 * Sticky cause bits of the graphics DMA engine. The engine sets a bit when a
 * transfer stops for that reason; the low six bits of dma_run show the same
 * bits. The register is ordinary read and write storage: software clears all
 * causes and drops the DMA-done interrupt by writing zero (kernel, Indigo
 * PROM), the diagnostic clears one bit by writing back the value it read with
 * that bit cleared, and the context-switch diagnostic saves the register and
 * writes it back. With dma_ctl.irq_enable set, the engine raises its interrupt
 * output (int_dma_done, INT2 local-0 bit 4) when it stops on any of these
 * causes, errors included: the diagnostic receives an interrupt for each of its
 * five error cases and for completion. A stop with an error cause can also show
 * the complete bit, in which case the kernel believes complete and ignores the
 * error bits. The reset value is unknown. A qtest can check that a write of
 * zero clears every cause and deasserts the interrupt output, that a write of a
 * value stores it, and that a finished DMA sets bit 3.
 */
/* dma_cause: rw32, space mc, reset unknown */
#define MC_DMA_CAUSE_OFFSET                          0x164u /* established */
#define MC_DMA_CAUSE_TABLE_NOT_MEMORY_SHIFT          5 /* established */
#define MC_DMA_CAUSE_TABLE_NOT_MEMORY_MASK           0x1u
#define MC_DMA_CAUSE_TABLE_NOT_MEMORY_INPLACE (MC_DMA_CAUSE_TABLE_NOT_MEMORY_MASK << MC_DMA_CAUSE_TABLE_NOT_MEMORY_SHIFT)
#define MC_DMA_CAUSE_PHYS_NOT_MEMORY_SHIFT           4 /* established */
#define MC_DMA_CAUSE_PHYS_NOT_MEMORY_MASK            0x1u
#define MC_DMA_CAUSE_PHYS_NOT_MEMORY_INPLACE (MC_DMA_CAUSE_PHYS_NOT_MEMORY_MASK << MC_DMA_CAUSE_PHYS_NOT_MEMORY_SHIFT)
#define MC_DMA_CAUSE_COMPLETE_SHIFT                  3 /* established */
#define MC_DMA_CAUSE_COMPLETE_MASK                   0x1u
#define MC_DMA_CAUSE_COMPLETE_INPLACE (MC_DMA_CAUSE_COMPLETE_MASK << MC_DMA_CAUSE_COMPLETE_SHIFT)
#define MC_DMA_CAUSE_PTE_NOT_DIRTY_SHIFT             2 /* inferred */
#define MC_DMA_CAUSE_PTE_NOT_DIRTY_MASK              0x1u
#define MC_DMA_CAUSE_PTE_NOT_DIRTY_INPLACE (MC_DMA_CAUSE_PTE_NOT_DIRTY_MASK << MC_DMA_CAUSE_PTE_NOT_DIRTY_SHIFT)
#define MC_DMA_CAUSE_TLB_MISS_SHIFT                  1 /* established */
#define MC_DMA_CAUSE_TLB_MISS_MASK                   0x1u
#define MC_DMA_CAUSE_TLB_MISS_INPLACE (MC_DMA_CAUSE_TLB_MISS_MASK << MC_DMA_CAUSE_TLB_MISS_SHIFT)
#define MC_DMA_CAUSE_PTE_INVALID_SHIFT               0 /* established */
#define MC_DMA_CAUSE_PTE_INVALID_MASK                0x1u
#define MC_DMA_CAUSE_PTE_INVALID_INPLACE (MC_DMA_CAUSE_PTE_INVALID_MASK << MC_DMA_CAUSE_PTE_INVALID_SHIFT)

/*
 * Graphics DMA control. Field positions are the diagnostic's own definitions;
 * the kernel start-up writes 0x2000410c for 4 KiB pages and 4-byte page-table
 * entries ([binary]; 0x2000410e for 16 KiB pages is [source] only), which
 * decodes to a time limit of 512, a slave limit of 4, cache line 32 words,
 * 4-byte entries, 4 KiB pages, interrupt off and translation ON (bit 8 is set
 * in that constant). Each transfer then sets or clears the bits [binary]: the
 * virtual path sets bit 8 and sets bit 4 only for a caller that wants the
 * interrupt; the kernel physical path and the revision-0 descriptor path clear
 * bits 8 and 4. The 4.0.5G PROM DMA test and the Diagnostics 5.2 standalone
 * diagnostic image (ide) write 0x2000400d (8-byte entries, translation off,
 * interrupt off) and their decoding text reports two limits of 512 and 4,
 * translation off, interrupt off, a 32-word cache line, 4 KiB pages and 8-byte
 * entries; the 6.5 ide writes 0x2000400c (4-byte entries). That text confirms
 * the positions of pte_width, page_16k (0 = 4 KiB), cache_line_words (3 = 32
 * words), irq_enable, tlb_translate, slave_limit and tlb_limit [binary]. Both
 * Indigo PROMs write zero before their memory-clear fill [binary] (translation
 * off, 4-byte entries, 4 KiB pages, cache line 4 words and both limits 0 by the
 * field layout). What the two limit fields and the cache-line field do inside
 * the engine is not stated by any held source (the names say a TLB-side limit
 * and a slave-side limit; the cache-line size presumably sets the coherency
 * granularity for snooped transfers). The reset value is unknown. A qtest can
 * check that all defined fields store, that clearing tlb_translate makes the
 * memory address physical, and that irq_enable gates the interrupt output.
 */
/* dma_ctl: rw32, space mc, reset unknown */
#define MC_DMA_CTL_OFFSET                            0x16cu /* established */
#define MC_DMA_CTL_TLB_LIMIT_SHIFT                   20 /* unknown */
#define MC_DMA_CTL_TLB_LIMIT_MASK                    0x3ffu
#define MC_DMA_CTL_TLB_LIMIT_INPLACE (MC_DMA_CTL_TLB_LIMIT_MASK << MC_DMA_CTL_TLB_LIMIT_SHIFT)
#define MC_DMA_CTL_SLAVE_LIMIT_SHIFT                 12 /* unknown */
#define MC_DMA_CTL_SLAVE_LIMIT_MASK                  0x1fu
#define MC_DMA_CTL_SLAVE_LIMIT_INPLACE (MC_DMA_CTL_SLAVE_LIMIT_MASK << MC_DMA_CTL_SLAVE_LIMIT_SHIFT)
#define MC_DMA_CTL_SLAVE_COUNT_DOWN_SHIFT            9 /* inferred */
#define MC_DMA_CTL_SLAVE_COUNT_DOWN_MASK             0x1u
#define MC_DMA_CTL_SLAVE_COUNT_DOWN_INPLACE (MC_DMA_CTL_SLAVE_COUNT_DOWN_MASK << MC_DMA_CTL_SLAVE_COUNT_DOWN_SHIFT)
#define MC_DMA_CTL_TLB_TRANSLATE_SHIFT               8 /* established */
#define MC_DMA_CTL_TLB_TRANSLATE_MASK                0x1u
#define MC_DMA_CTL_TLB_TRANSLATE_INPLACE (MC_DMA_CTL_TLB_TRANSLATE_MASK << MC_DMA_CTL_TLB_TRANSLATE_SHIFT)
#define MC_DMA_CTL_IRQ_ENABLE_SHIFT                  4 /* established */
#define MC_DMA_CTL_IRQ_ENABLE_MASK                   0x1u
#define MC_DMA_CTL_IRQ_ENABLE_INPLACE (MC_DMA_CTL_IRQ_ENABLE_MASK << MC_DMA_CTL_IRQ_ENABLE_SHIFT)
#define MC_DMA_CTL_CACHE_LINE_WORDS_SHIFT            2 /* unknown */
#define MC_DMA_CTL_CACHE_LINE_WORDS_MASK             0x3u
#define MC_DMA_CTL_CACHE_LINE_WORDS_INPLACE (MC_DMA_CTL_CACHE_LINE_WORDS_MASK << MC_DMA_CTL_CACHE_LINE_WORDS_SHIFT)
#define MC_DMA_CTL_CACHE_LINE_WORDS_WORDS_4          0 /* unknown */
#define MC_DMA_CTL_CACHE_LINE_WORDS_WORDS_8          1 /* unknown */
#define MC_DMA_CTL_CACHE_LINE_WORDS_WORDS_16         2 /* unknown */
#define MC_DMA_CTL_CACHE_LINE_WORDS_WORDS_32         3 /* established */
#define MC_DMA_CTL_PAGE_16K_SHIFT                    1 /* unknown */
#define MC_DMA_CTL_PAGE_16K_MASK                     0x1u
#define MC_DMA_CTL_PAGE_16K_INPLACE (MC_DMA_CTL_PAGE_16K_MASK << MC_DMA_CTL_PAGE_16K_SHIFT)
#define MC_DMA_CTL_PAGE_16K_FOUR_KIB                 0 /* established */
#define MC_DMA_CTL_PAGE_16K_SIXTEEN_KIB              1 /* unknown */
#define MC_DMA_CTL_PTE_WIDTH_SHIFT                   0 /* established */
#define MC_DMA_CTL_PTE_WIDTH_MASK                    0x1u
#define MC_DMA_CTL_PTE_WIDTH_INPLACE (MC_DMA_CTL_PTE_WIDTH_MASK << MC_DMA_CTL_PTE_WIDTH_SHIFT)

/*
 * DMA TLB entry high word, four entries (the pairs sit 0x10 apart, high word
 * first). Holds the virtual address of one segment, the span that one page of
 * page-table entries maps (4 MiB for 4 KiB pages with 4-byte entries), with the
 * low bits clear. An entry matches when its high word equals the segment of the
 * DMA address and its low word is valid. Software clears unused entries by
 * writing zero and fills a spare entry for the segment after the last one: the
 * 6.5 kernel does this on every virtual transfer that uses fewer than four
 * entries, not only for negative strides ([binary]: high word = last segment
 * plus 4 MiB, low word = 2, valid with table address 0), and clears the high
 * words of the remaining entries. The reason (the engine looks up the following
 * segment even when it never reads from it) is [source] only. With 8-byte
 * entries the segment is 2 MiB (the Diagnostics 5.2 standalone diagnostic image
 * (ide) masks the address with 0xffe00000, the 6.5 ide with 0xffc00000 for
 * 4-byte entries) [binary]. The reset value is unknown. A qtest can check that
 * each of the four pairs stores independently and that a DMA whose segment
 * matches no pair stops with the TLB-miss cause.
 */
/* dma_tlb_hi: rw32, space mc, reset unknown */
#define MC_DMA_TLB_HI_OFFSET                         0x184u /* established */
#define MC_DMA_TLB_HI_COUNT                          4
#define MC_DMA_TLB_HI_STRIDE                         16

/*
 * DMA TLB entry low word, four entries. Names the page of page-table entries
 * that covers the segment in the matching high word, in the same layout as a
 * R4000 EntryLo register: the physical address of the table divided by 64 in
 * bits 25 to 6 (so the table is 4 KiB aligned) and a valid bit at bit 1. The
 * engine reads the page-table entry for each page it touches from main memory
 * at that table address plus the page index times the entry size, so the
 * entries must have reached memory (the kernel flushes its cache before
 * starting). The reset value is unknown.
 */
/* dma_tlb_lo: rw32, space mc, reset unknown */
#define MC_DMA_TLB_LO_OFFSET                         0x18cu /* established */
#define MC_DMA_TLB_LO_COUNT                          4
#define MC_DMA_TLB_LO_STRIDE                         16
#define MC_DMA_TLB_LO_PT_ADDR_SHIFT                  6 /* established */
#define MC_DMA_TLB_LO_PT_ADDR_MASK                   0xfffffu
#define MC_DMA_TLB_LO_PT_ADDR_INPLACE (MC_DMA_TLB_LO_PT_ADDR_MASK << MC_DMA_TLB_LO_PT_ADDR_SHIFT)
#define MC_DMA_TLB_LO_VALID_SHIFT                    1 /* established */
#define MC_DMA_TLB_LO_VALID_MASK                     0x1u
#define MC_DMA_TLB_LO_VALID_INPLACE (MC_DMA_TLB_LO_VALID_MASK << MC_DMA_TLB_LO_VALID_SHIFT)

/*
 * RPSS counter: 32 bits, read only, rolls over without an interrupt. It
 * advances by the divider register's increment every divider-plus-one CPU
 * clocks; at reset that is one every 100 nanoseconds at 50 MHz. The page is
 * mappable by user processes. A qtest can check that two reads differ and that
 * a write is ignored.
 */
/* rpss_ctr: r32, space mc, reset 0x0; MC Chip Specification, sections 2.6.2 and
 * 5.21; shipped code */
#define MC_RPSS_CTR_OFFSET                           0x1004u /* established */

/*
 * DMA memory address in bytes, virtual or physical according to
 * dma_ctl.tlb_translate. Any byte alignment is accepted for the start. It
 * advances as the DMA runs: after a stop or fault it holds an address in the
 * page that stopped the engine (the kernel uses it to find the faulting page)
 * and the engine resumes from it, so a context switch can save and restore it.
 * With the mode increment bit clear the diagnostic starts at the last byte of
 * the buffer and the address counts down. The reset value is unknown. A qtest
 * can check readback, and that after a physical-mode DMA it has moved by the
 * bytes transferred (inferred for the exact value).
 */
/* dma_memadr: rw32, space mc, reset unknown */
#define MC_DMA_MEMADR_OFFSET                         0x2004u /* established */

/*
 * Writes dma_memadr and loads default values into the other parameters.
 * Established: the write sets the memory address, and one comment in the
 * diagnostic says the write turns snooping on in the mode register. Inferred
 * from the diagnostic's use: a default transfer of one line of 12 bytes (the
 * diagnostic writes dma_size only when it wants another length), zoom 1 and
 * stride 0, host-to-graphics with the increment bit set (the diagnostic ORs in
 * the graphics-to-host bit afterwards to read back, and ORs in the sync bit).
 * The header lists the register write-only; the specification lists it
 * read-write. Which registers the defaults cover (the GIO address and the
 * working count are not known to be among them) is unknown. A qtest can check
 * that after a write the memory address reads back, that mode reads back with
 * snoop set and graphics-to-host clear, and that dma_size reads back one line
 * of 12 bytes.
 */
/* dma_memadrd: w32, space mc, reset unknown */
#define MC_DMA_MEMADRD_OFFSET                        0x200cu /* inferred */

/*
 * DMA line width in bytes and line count. The width is in bytes with no
 * alignment requirement (the diagnostic fills two bytes that straddle a word
 * boundary and reads back exactly those two bytes changed); a width above 65535
 * does not fit, so the kernel splits a long linear transfer into lines of 32768
 * bytes plus a remainder. The count is the number of lines; a height of one
 * with a stride of zero is the linear case. After a stop the register is saved
 * and restored as part of the engine state. The reset value is unknown. A qtest
 * can check readback and that a fill of N lines of W bytes writes exactly N * W
 * bytes when the stride is zero.
 */
/* dma_size: rw32, space mc, reset unknown */
#define MC_DMA_SIZE_OFFSET                           0x2014u /* established */
#define MC_DMA_SIZE_HEIGHT_SHIFT                     16 /* established */
#define MC_DMA_SIZE_HEIGHT_MASK                      0xffffu
#define MC_DMA_SIZE_HEIGHT_INPLACE (MC_DMA_SIZE_HEIGHT_MASK << MC_DMA_SIZE_HEIGHT_SHIFT)
#define MC_DMA_SIZE_WIDTH_SHIFT                      0 /* established */
#define MC_DMA_SIZE_WIDTH_MASK                       0xffffu
#define MC_DMA_SIZE_WIDTH_INPLACE (MC_DMA_SIZE_WIDTH_MASK << MC_DMA_SIZE_WIDTH_SHIFT)

/*
 * Memory-side line stride and vertical zoom. The stride is the signed byte
 * distance from the end of one line to the start of the next (positive for
 * lines separated by padding, negative to walk the image bottom to top: the
 * diagnostic starts at the last line and uses minus the sum of line width and
 * frame width). The zoom is how many times each line is sent before the engine
 * moves on; the header says at most 1023. The diagnostic sends one line with
 * zoom N and gets N identical lines on the graphics side. Whether the stride is
 * applied between zoom repeats (inferred: no, the line is re-read from its
 * start) is not shown. The kernel forces the stride to zero when the transfer
 * has one line, to avoid an occasional TLB-miss error. The reset value is
 * unknown. A qtest can check readback of both halves and that a one-line zoom-N
 * transfer sends N copies.
 */
/* dma_stride: rw32, space mc, reset unknown */
#define MC_DMA_STRIDE_OFFSET                         0x201cu /* established */
#define MC_DMA_STRIDE_ZOOM_SHIFT                     16 /* inferred */
#define MC_DMA_STRIDE_ZOOM_MASK                      0x3ffu
#define MC_DMA_STRIDE_ZOOM_INPLACE (MC_DMA_STRIDE_ZOOM_MASK << MC_DMA_STRIDE_ZOOM_SHIFT)
#define MC_DMA_STRIDE_STRIDE_SHIFT                   0 /* established */
#define MC_DMA_STRIDE_STRIDE_MASK                    0xffffu
#define MC_DMA_STRIDE_STRIDE_INPLACE (MC_DMA_STRIDE_STRIDE_MASK << MC_DMA_STRIDE_STRIDE_SHIFT)

/*
 * GIO slave address of the DMA, or the constant to store in fill mode. Writing
 * it does not start the DMA. The context-switch diagnostic reads it after
 * stopping a transfer and restarts through dma_gio_adrs with the value it read,
 * so the register holds the address the engine would use next (inferred: it
 * advances for a slave that takes incrementing addresses). The graphics board's
 * command port takes every beat at the same address; the engine's GIO
 * transactions carry the start address and a byte count and the slave counts
 * addresses itself. The reset value is unknown. A qtest can check that a write
 * does not start a transfer and that dma_run.running stays 0.
 */
/* dma_gio_adr: rw32, space mc, reset unknown */
#define MC_DMA_GIO_ADR_OFFSET                        0x2024u /* established */

/*
 * Writes the GIO address (or fill constant) and starts the DMA with the
 * parameters now in the other registers. The kernel and diagnostics write it
 * last. It also restarts a stopped transfer after a software fix (the
 * diagnostic rewrites it after repairing a TLB entry or a page-table entry).
 * The header lists it write-only; the specification lists it read-write, and no
 * held code reads it. The reset value is unknown. A qtest can check that a
 * write sets dma_run.running (or completes at once for a small physical
 * transfer) and that the transfer uses the registers' contents at the time of
 * the write.
 */
/* dma_gio_adrs: w32, space mc, reset unknown */
#define MC_DMA_GIO_ADRS_OFFSET                       0x202cu /* established */

/*
 * DMA mode. The Indigo PROM's memory clear writes 0x5a (long burst, increment,
 * fill, graphics-to-host). The shipped 6.5 GR2 kernel driver writes 0x54 for
 * host-to-graphics pixel transfers (long burst, increment, sync) and 0x56 for
 * graphics-to-host. The snoop and long-burst bits are never set together in any
 * held code. Bit 0 and bits 31:7 are not described. The reset value is unknown.
 * A qtest can check readback and that fill mode writes the constant in
 * dma_gio_adrs over the range.
 */
/* dma_mode: rw32, space mc, reset unknown */
#define MC_DMA_MODE_OFFSET                           0x2034u /* established */
#define MC_DMA_MODE_LONG_BURST_SHIFT                 6 /* inferred */
#define MC_DMA_MODE_LONG_BURST_MASK                  0x1u
#define MC_DMA_MODE_LONG_BURST_INPLACE (MC_DMA_MODE_LONG_BURST_MASK << MC_DMA_MODE_LONG_BURST_SHIFT)
#define MC_DMA_MODE_SNOOP_SHIFT                      5 /* inferred */
#define MC_DMA_MODE_SNOOP_MASK                       0x1u
#define MC_DMA_MODE_SNOOP_INPLACE (MC_DMA_MODE_SNOOP_MASK << MC_DMA_MODE_SNOOP_SHIFT)
#define MC_DMA_MODE_INCREMENT_SHIFT                  4 /* inferred */
#define MC_DMA_MODE_INCREMENT_MASK                   0x1u
#define MC_DMA_MODE_INCREMENT_INPLACE (MC_DMA_MODE_INCREMENT_MASK << MC_DMA_MODE_INCREMENT_SHIFT)
#define MC_DMA_MODE_FILL_SHIFT                       3 /* inferred */
#define MC_DMA_MODE_FILL_MASK                        0x1u
#define MC_DMA_MODE_FILL_INPLACE (MC_DMA_MODE_FILL_MASK << MC_DMA_MODE_FILL_SHIFT)
#define MC_DMA_MODE_SYNC_SHIFT                       2 /* inferred */
#define MC_DMA_MODE_SYNC_MASK                        0x1u
#define MC_DMA_MODE_SYNC_INPLACE (MC_DMA_MODE_SYNC_MASK << MC_DMA_MODE_SYNC_SHIFT)
#define MC_DMA_MODE_GFX_TO_HOST_SHIFT                1 /* inferred */
#define MC_DMA_MODE_GFX_TO_HOST_MASK                 0x1u
#define MC_DMA_MODE_GFX_TO_HOST_INPLACE (MC_DMA_MODE_GFX_TO_HOST_MASK << MC_DMA_MODE_GFX_TO_HOST_SHIFT)

/*
 * Working counters of the running transfer: the remaining zoom count and the
 * remaining byte count of the current line. Established: the register reads and
 * writes, the diagnostic saves and restores it with the other state across a
 * stop, and the Indigo PROM writes 1 in bits 31:16 before a fill, commenting
 * that this is the zoom factor of one. Inferred: the high half is the zoom
 * count and the low half the bytes left in the line; the kernel never writes
 * the register and starts transfers correctly ([binary]: the 6.5 kernel VDMA
 * object has no write to this register), so the start write must reload it from
 * dma_size and dma_stride (the PROM write is then redundant). The reset value
 * is unknown. A qtest can check readback and that it is reloaded when a
 * transfer starts.
 */
/* dma_count: rw32, space mc, reset unknown */
#define MC_DMA_COUNT_OFFSET                          0x203cu /* inferred */

/*
 * Start or resume the transfer. A write of 1 resumes a stopped transfer from
 * the saved state (kernel after a page-fault fix; a diagnostic uses it to start
 * after programming dma_gio_adr), a write of 0 stops a running transfer (kernel
 * after a timeout, diagnostics for a stop and restart test); dma_run.running
 * then clears after the engine drains, and the complete cause is not set unless
 * the transfer had already finished. The header marks it readable; the value
 * read is not described. The reset value is unknown. A qtest can check that a
 * write of 0 stops a long fill with dma_run.complete clear and that a write of
 * 1 finishes it with the correct final contents.
 */
/* dma_stdma: rw32, space mc, reset unknown */
#define MC_DMA_STDMA_OFFSET                          0x2044u /* established */

/*
 * DMA status: the cause bits plus a running bit. The PROM polls the running bit
 * to wait for its memory clear; the kernel polls bit 6 up to 500000 times with
 * a one microsecond delay each, about half a second, and restarts the count
 * after each repaired fault ([binary] vdma_wait; the 4.0.5G PROM and ide
 * diagnostics use the same count). A write is ignored. The reset value is
 * unknown. A qtest can check that bit 6 reads 1 while a long fill runs and 0
 * afterwards, and that bits 5:0 equal dma_cause.
 */
/* dma_run: r32, space mc, reset unknown */
#define MC_DMA_RUN_OFFSET                            0x204cu /* established */
#define MC_DMA_RUN_RUNNING_SHIFT                     6 /* established */
#define MC_DMA_RUN_RUNNING_MASK                      0x1u
#define MC_DMA_RUN_RUNNING_INPLACE (MC_DMA_RUN_RUNNING_MASK << MC_DMA_RUN_RUNNING_SHIFT)
#define MC_DMA_RUN_TABLE_NOT_MEMORY_SHIFT            5 /* established */
#define MC_DMA_RUN_TABLE_NOT_MEMORY_MASK             0x1u
#define MC_DMA_RUN_TABLE_NOT_MEMORY_INPLACE (MC_DMA_RUN_TABLE_NOT_MEMORY_MASK << MC_DMA_RUN_TABLE_NOT_MEMORY_SHIFT)
#define MC_DMA_RUN_PHYS_NOT_MEMORY_SHIFT             4 /* established */
#define MC_DMA_RUN_PHYS_NOT_MEMORY_MASK              0x1u
#define MC_DMA_RUN_PHYS_NOT_MEMORY_INPLACE (MC_DMA_RUN_PHYS_NOT_MEMORY_MASK << MC_DMA_RUN_PHYS_NOT_MEMORY_SHIFT)
#define MC_DMA_RUN_COMPLETE_SHIFT                    3 /* established */
#define MC_DMA_RUN_COMPLETE_MASK                     0x1u
#define MC_DMA_RUN_COMPLETE_INPLACE (MC_DMA_RUN_COMPLETE_MASK << MC_DMA_RUN_COMPLETE_SHIFT)
#define MC_DMA_RUN_PTE_NOT_DIRTY_SHIFT               2 /* inferred */
#define MC_DMA_RUN_PTE_NOT_DIRTY_MASK                0x1u
#define MC_DMA_RUN_PTE_NOT_DIRTY_INPLACE (MC_DMA_RUN_PTE_NOT_DIRTY_MASK << MC_DMA_RUN_PTE_NOT_DIRTY_SHIFT)
#define MC_DMA_RUN_TLB_MISS_SHIFT                    1 /* established */
#define MC_DMA_RUN_TLB_MISS_MASK                     0x1u
#define MC_DMA_RUN_TLB_MISS_INPLACE (MC_DMA_RUN_TLB_MISS_MASK << MC_DMA_RUN_TLB_MISS_SHIFT)
#define MC_DMA_RUN_PTE_INVALID_SHIFT                 0 /* established */
#define MC_DMA_RUN_PTE_INVALID_MASK                  0x1u
#define MC_DMA_RUN_PTE_INVALID_INPLACE (MC_DMA_RUN_PTE_INVALID_MASK << MC_DMA_RUN_PTE_INVALID_SHIFT)

/*
 * Writes dma_memadr, loads the same defaults as dma_memadrd and starts the
 * transfer: with dma_gio_adr already written, the one write runs a default
 * transfer (the diagnostic sends three words to a slave with only this register
 * and dma_gio_adr). The header lists it write-only. Which parameters the
 * defaults cover is unknown, as for dma_memadrd. A qtest can check that one
 * write after dma_gio_adr runs a default 12-byte transfer to completion.
 */
/* dma_memadrds: w32, space mc, reset unknown */
#define MC_DMA_MEMADRDS_OFFSET                       0x2074u /* inferred */

/*
 * Sixteen user semaphores, each in its own 4 KiB page so a page can be mapped
 * into a user process. A read returns the bit and sets it to one; a write
 * stores bit 0.
 */
/* semaphore: rw32, space mc, reset 0x0; MC Chip Specification, sections 2.6.1
 * and 5.18; shipped code */
#define MC_SEMAPHORE_OFFSET                          0x10004u /* established */
#define MC_SEMAPHORE_COUNT                           16
#define MC_SEMAPHORE_STRIDE                          4096
#define MC_SEMAPHORE_SEM_SHIFT                       0 /* established */
#define MC_SEMAPHORE_SEM_MASK                        0x1u
#define MC_SEMAPHORE_SEM_INPLACE (MC_SEMAPHORE_SEM_MASK << MC_SEMAPHORE_SEM_SHIFT)

#endif /* MC_GEN_H */
