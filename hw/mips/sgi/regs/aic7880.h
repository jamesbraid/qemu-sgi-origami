/* generated from devices/aic7880/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 34d1cfef8c7bdfdef20a62dc33f43102e610ac0f7d949e0332efb7d84e29d41c */
/* Adaptec AIC-7880 SCSI controller on the O2: PCI configuration and device
 * registers */
/* Names are AIC7880_*; name source: public (Adaptec AIC-7870 Data Book,
 * register and bit mnemonics (register summary and register descriptions);
 * Linux drivers/scsi/aic7xxx/aic7xxx.reg). */
#ifndef HW_AIC7880_REGS_H
#define HW_AIC7880_REGS_H

#include "hw/core/registerfields.h"

REG8(AIC7880_SCSISEQ, 0x0) /* inferred */
#define AIC7880_SCSISEQ_RESET 0x0u /* inferred */
FIELD(AIC7880_SCSISEQ, TEMODEO, 7, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENSELO, 6, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENSELI, 5, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENRSELI, 4, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENAUTOATNO, 3, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENAUTOATNI, 2, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, ENAUTOATNP, 1, 1) /* inferred */
FIELD(AIC7880_SCSISEQ, SCSIRSTO, 0, 1) /* inferred */

REG8(AIC7880_SXFRCTL0, 0x1) /* inferred */
#define AIC7880_SXFRCTL0_RESET 0x0u /* inferred */
#define AIC7880_SXFRCTL0_RSVD 0x1u /* inferred */
FIELD(AIC7880_SXFRCTL0, DFON, 7, 1) /* inferred */
FIELD(AIC7880_SXFRCTL0, DFPEXP, 6, 1) /* inferred */
FIELD(AIC7880_SXFRCTL0, FAST20, 5, 1) /* established */
FIELD(AIC7880_SXFRCTL0, CLRSTCNT, 4, 1) /* inferred */
FIELD(AIC7880_SXFRCTL0, SPIOEN, 3, 1) /* inferred */
FIELD(AIC7880_SXFRCTL0, SCAMEN, 2, 1) /* inferred */
FIELD(AIC7880_SXFRCTL0, CLRCHN, 1, 1) /* inferred */

REG8(AIC7880_SXFRCTL1, 0x2) /* inferred */
#define AIC7880_SXFRCTL1_RESET 0x0u /* inferred */
FIELD(AIC7880_SXFRCTL1, BITBUCKET, 7, 1) /* inferred */
FIELD(AIC7880_SXFRCTL1, SWRAPEN, 6, 1) /* inferred */
FIELD(AIC7880_SXFRCTL1, ENSPCHK, 5, 1) /* inferred */
FIELD(AIC7880_SXFRCTL1, STIMESEL, 3, 2) /* inferred */
#define AIC7880_SXFRCTL1_STIMESEL_T256 0 /* inferred */
#define AIC7880_SXFRCTL1_STIMESEL_MS128 1 /* inferred */
#define AIC7880_SXFRCTL1_STIMESEL_MS64 2 /* inferred */
#define AIC7880_SXFRCTL1_STIMESEL_MS32 3 /* inferred */
FIELD(AIC7880_SXFRCTL1, ENSTIMER, 2, 1) /* inferred */
FIELD(AIC7880_SXFRCTL1, ACTNEGEN, 1, 1) /* inferred */
FIELD(AIC7880_SXFRCTL1, STPWEN, 0, 1) /* inferred */

REG8(AIC7880_SCSISIGI, 0x3) /* inferred */
#define AIC7880_SCSISIGI_RO 0xffu /* inferred */
FIELD(AIC7880_SCSISIGI, CDI, 7, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, IOI, 6, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, MSGI, 5, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, ATNI, 4, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, SELI, 3, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, BSYI, 2, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, REQI, 1, 1) /* inferred */
FIELD(AIC7880_SCSISIGI, ACKI, 0, 1) /* inferred */

REG8(AIC7880_SCSIRATE, 0x4) /* inferred */
#define AIC7880_SCSIRATE_RESET 0x0u /* inferred */
FIELD(AIC7880_SCSIRATE, WIDEXFER, 7, 1) /* inferred */
FIELD(AIC7880_SCSIRATE, SXFR, 4, 3) /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ10 0 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ8 1 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ6_7 2 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ5_7 3 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ5 4 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ4_4 5 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ4 6 /* inferred */
#define AIC7880_SCSIRATE_SXFR_MHZ3_6 7 /* inferred */
FIELD(AIC7880_SCSIRATE, SOFS, 0, 4) /* inferred */

REG8(AIC7880_SCSIID, 0x5) /* inferred */
#define AIC7880_SCSIID_RESET 0x0u /* inferred */
FIELD(AIC7880_SCSIID, TID, 4, 4) /* inferred */
FIELD(AIC7880_SCSIID, OID, 0, 4) /* inferred */

REG8(AIC7880_SCSIDATL, 0x6) /* inferred */

REG8(AIC7880_SCSIDATH, 0x7) /* inferred */

REG8(AIC7880_STCNT, 0x8) /* inferred */
#define AIC7880_STCNT_COUNT 3
#define AIC7880_STCNT_STRIDE 0x1
#define AIC7880_STCNT_RESET 0x0u /* inferred */

REG8(AIC7880_SSTAT0, 0xb) /* inferred */
#define AIC7880_SSTAT0_RESET 0x0u /* inferred */
#define AIC7880_SSTAT0_RO 0xffu /* inferred */
FIELD(AIC7880_SSTAT0, TARGET, 7, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SELDO, 6, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SELDI, 5, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SELINGO, 4, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SWRAP, 3, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SDONE, 2, 1) /* inferred */
FIELD(AIC7880_SSTAT0, SPIORDY, 1, 1) /* inferred */
FIELD(AIC7880_SSTAT0, DMADONE, 0, 1) /* inferred */

REG8(AIC7880_SSTAT1, 0xc) /* inferred */
#define AIC7880_SSTAT1_RESET 0x0u /* inferred */
#define AIC7880_SSTAT1_RO 0xffu /* inferred */
FIELD(AIC7880_SSTAT1, SELTO, 7, 1) /* inferred */
FIELD(AIC7880_SSTAT1, ATNTARG, 6, 1) /* inferred */
FIELD(AIC7880_SSTAT1, SCSIRSTI, 5, 1) /* inferred */
FIELD(AIC7880_SSTAT1, PHASEMIS, 4, 1) /* inferred */
FIELD(AIC7880_SSTAT1, BUSFREE, 3, 1) /* inferred */
FIELD(AIC7880_SSTAT1, SCSIPERR, 2, 1) /* inferred */
FIELD(AIC7880_SSTAT1, PHASECHG, 1, 1) /* inferred */
FIELD(AIC7880_SSTAT1, REQINIT, 0, 1) /* inferred */

REG8(AIC7880_SSTAT2, 0xd) /* inferred */
#define AIC7880_SSTAT2_RESET 0x0u /* inferred */
#define AIC7880_SSTAT2_RO 0xffu /* inferred */
#define AIC7880_SSTAT2_RSVD 0x60u /* inferred */
FIELD(AIC7880_SSTAT2, OVERRUN, 7, 1) /* inferred */
FIELD(AIC7880_SSTAT2, SFCNT, 0, 5) /* inferred */

REG8(AIC7880_SSTAT3, 0xe) /* inferred */
#define AIC7880_SSTAT3_RESET 0x0u /* inferred */
#define AIC7880_SSTAT3_RO 0xffu /* inferred */
FIELD(AIC7880_SSTAT3, SCSICNT, 4, 4) /* inferred */
FIELD(AIC7880_SSTAT3, OFFCNT, 0, 4) /* inferred */

REG8(AIC7880_SCSITEST, 0xf) /* inferred */
#define AIC7880_SCSITEST_RESET 0x0u /* inferred */
#define AIC7880_SCSITEST_RSVD 0xe8u /* inferred */
FIELD(AIC7880_SCSITEST, DATALOOP, 4, 1) /* inferred */
FIELD(AIC7880_SCSITEST, RQAKCNT, 2, 1) /* inferred */
FIELD(AIC7880_SCSITEST, CNTRTEST, 1, 1) /* inferred */
FIELD(AIC7880_SCSITEST, CMODE, 0, 1) /* inferred */

REG8(AIC7880_SIMODE0, 0x10) /* inferred */
#define AIC7880_SIMODE0_RESET 0x0u /* inferred */
#define AIC7880_SIMODE0_RSVD 0x80u /* inferred */
FIELD(AIC7880_SIMODE0, ENSELDO, 6, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENSELDI, 5, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENSELINGO, 4, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENSWRAP, 3, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENSDONE, 2, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENSPIORDY, 1, 1) /* inferred */
FIELD(AIC7880_SIMODE0, ENDMADONE, 0, 1) /* inferred */

REG8(AIC7880_SIMODE1, 0x11) /* inferred */
#define AIC7880_SIMODE1_RESET 0x0u /* inferred */
FIELD(AIC7880_SIMODE1, ENSELTIMO, 7, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENATNTARG, 6, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENSCSIRST, 5, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENPHASEMIS, 4, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENBUSFREE, 3, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENSCSIPERR, 2, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENPHASECHG, 1, 1) /* inferred */
FIELD(AIC7880_SIMODE1, ENREQINIT, 0, 1) /* inferred */

REG8(AIC7880_SCSIBUSL, 0x12) /* inferred */
#define AIC7880_SCSIBUSL_RO 0xffu /* inferred */

REG8(AIC7880_SCSIBUSH, 0x13) /* inferred */
#define AIC7880_SCSIBUSH_RO 0xffu /* inferred */

REG8(AIC7880_SHADDR, 0x14) /* inferred */
#define AIC7880_SHADDR_COUNT 4
#define AIC7880_SHADDR_STRIDE 0x1
#define AIC7880_SHADDR_RESET 0x0u /* inferred */
#define AIC7880_SHADDR_RO 0xffu /* inferred */

REG8(AIC7880_SELTIMER, 0x18) /* inferred */
#define AIC7880_SELTIMER_RESET 0x0u /* inferred */
#define AIC7880_SELTIMER_RO 0xffu /* inferred */
#define AIC7880_SELTIMER_RSVD 0x40u /* inferred */
FIELD(AIC7880_SELTIMER, CLKOUT, 7, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE6, 5, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE5, 4, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE4, 3, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE3, 2, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE2, 1, 1) /* inferred */
FIELD(AIC7880_SELTIMER, STAGE1, 0, 1) /* inferred */

REG8(AIC7880_SELID, 0x19) /* inferred */
#define AIC7880_SELID_RESET 0x0u /* inferred */
#define AIC7880_SELID_RO 0xffu /* inferred */
#define AIC7880_SELID_RSVD 0x7u /* inferred */
FIELD(AIC7880_SELID, SELID, 4, 4) /* inferred */
FIELD(AIC7880_SELID, ONEBIT, 3, 1) /* inferred */

REG8(AIC7880_SLEEPCTL, 0x1c) /* inferred */
#define AIC7880_SLEEPCTL_RESET 0x0u /* inferred */
#define AIC7880_SLEEPCTL_RSVD 0x7cu /* inferred */
FIELD(AIC7880_SLEEPCTL, SLEEPDIS, 7, 1) /* inferred */
FIELD(AIC7880_SLEEPCTL, SLP1, 1, 1) /* inferred */
FIELD(AIC7880_SLEEPCTL, SLP0, 0, 1) /* inferred */

REG8(AIC7880_BRDCTL, 0x1d) /* inferred */
#define AIC7880_BRDCTL_RESET 0x0u /* inferred */
#define AIC7880_BRDCTL_RO 0x3u /* inferred */
FIELD(AIC7880_BRDCTL, BRDDAT, 5, 3) /* inferred */
FIELD(AIC7880_BRDCTL, BRDSTB, 4, 1) /* inferred */
FIELD(AIC7880_BRDCTL, BRDCS, 3, 1) /* inferred */
FIELD(AIC7880_BRDCTL, BRDRW, 2, 1) /* inferred */
FIELD(AIC7880_BRDCTL, BRDCTL, 0, 2) /* inferred */

REG8(AIC7880_SEECTL, 0x1e) /* inferred */
#define AIC7880_SEECTL_RO 0xd1u /* inferred */
FIELD(AIC7880_SEECTL, EXTARBACK, 7, 1) /* inferred */
FIELD(AIC7880_SEECTL, EXTARBREQ, 6, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEEMS, 5, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEERDY, 4, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEECS, 3, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEECK, 2, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEEDO, 1, 1) /* inferred */
FIELD(AIC7880_SEECTL, SEEDI, 0, 1) /* inferred */

REG8(AIC7880_SBLKCTL, 0x1f) /* inferred */
#define AIC7880_SBLKCTL_RO 0x8u /* inferred */
#define AIC7880_SBLKCTL_RSVD 0x15u /* inferred */
FIELD(AIC7880_SBLKCTL, DIAGLEDEN, 7, 1) /* inferred */
FIELD(AIC7880_SBLKCTL, DIAGLEDON, 6, 1) /* inferred */
FIELD(AIC7880_SBLKCTL, AUTOFLUSHDIS, 5, 1) /* inferred */
FIELD(AIC7880_SBLKCTL, SELBUSB, 3, 1) /* inferred */
FIELD(AIC7880_SBLKCTL, SELWIDE, 1, 1) /* inferred */

REG8(AIC7880_SCRATCH, 0x20) /* inferred */
#define AIC7880_SCRATCH_COUNT 64
#define AIC7880_SCRATCH_STRIDE 0x1

REG8(AIC7880_SEQCTL, 0x60) /* inferred */
#define AIC7880_SEQCTL_RESET 0x90u /* inferred */
FIELD(AIC7880_SEQCTL, PERRORDIS, 7, 1) /* inferred */
FIELD(AIC7880_SEQCTL, PAUSEDIS, 6, 1) /* inferred */
FIELD(AIC7880_SEQCTL, FAILDIS, 5, 1) /* inferred */
FIELD(AIC7880_SEQCTL, FASTMODE, 4, 1) /* inferred */
FIELD(AIC7880_SEQCTL, BRKADRINTEN, 3, 1) /* inferred */
FIELD(AIC7880_SEQCTL, STEP, 2, 1) /* inferred */
FIELD(AIC7880_SEQCTL, SEQRESET, 1, 1) /* inferred */
FIELD(AIC7880_SEQCTL, LOADRAM, 0, 1) /* inferred */

REG8(AIC7880_SEQRAM, 0x61) /* inferred */

REG8(AIC7880_SEQADDR0, 0x62) /* inferred */
#define AIC7880_SEQADDR0_RESET 0x0u /* inferred */

REG8(AIC7880_SEQADDR1, 0x63) /* inferred */
#define AIC7880_SEQADDR1_RESET 0x0u /* inferred */
#define AIC7880_SEQADDR1_RSVD 0xfeu /* inferred */
FIELD(AIC7880_SEQADDR1, SEQADDR8, 0, 1) /* inferred */

REG8(AIC7880_ACCUM, 0x64) /* inferred */
#define AIC7880_ACCUM_RESET 0x0u /* inferred */

REG8(AIC7880_SINDEX, 0x65) /* inferred */
#define AIC7880_SINDEX_RESET 0x0u /* inferred */

REG8(AIC7880_DINDEX, 0x66) /* inferred */
#define AIC7880_DINDEX_RESET 0x0u /* inferred */

REG8(AIC7880_BRKADDR0, 0x67) /* inferred */
#define AIC7880_BRKADDR0_RESET 0x0u /* inferred */

REG8(AIC7880_BRKADDR1, 0x68) /* inferred */
#define AIC7880_BRKADDR1_RESET 0x80u /* inferred */
#define AIC7880_BRKADDR1_RSVD 0x7eu /* inferred */
FIELD(AIC7880_BRKADDR1, BRKDIS, 7, 1) /* inferred */
FIELD(AIC7880_BRKADDR1, BRKADDR8, 0, 1) /* inferred */

REG8(AIC7880_ALLONES, 0x69) /* inferred */
#define AIC7880_ALLONES_RESET 0xffu /* inferred */
#define AIC7880_ALLONES_RO 0xffu /* inferred */

REG8(AIC7880_ALLZEROS, 0x6a) /* inferred */
#define AIC7880_ALLZEROS_RESET 0x0u /* inferred */
#define AIC7880_ALLZEROS_RO 0xffu /* inferred */

REG8(AIC7880_FLAGS, 0x6b) /* inferred */
#define AIC7880_FLAGS_RESET 0x0u /* inferred */
#define AIC7880_FLAGS_RO 0xffu /* inferred */
#define AIC7880_FLAGS_RSVD 0xfcu /* inferred */
FIELD(AIC7880_FLAGS, ZERO, 1, 1) /* inferred */
FIELD(AIC7880_FLAGS, CARRY, 0, 1) /* inferred */

REG8(AIC7880_SINDIR, 0x6c) /* inferred */
#define AIC7880_SINDIR_RESET 0x0u /* inferred */
#define AIC7880_SINDIR_RO 0xffu /* inferred */

REG8(AIC7880_FUNCTION1, 0x6e) /* inferred */
FIELD(AIC7880_FUNCTION1, FUN1DAT, 4, 3) /* inferred */

REG8(AIC7880_STACK, 0x6f) /* inferred */
#define AIC7880_STACK_RESET 0x0u /* inferred */
#define AIC7880_STACK_RO 0xffu /* inferred */

REG8(AIC7880_DSVENDID0, 0x80) /* inferred */
#define AIC7880_DSVENDID0_RESET 0x4u /* inferred */
#define AIC7880_DSVENDID0_RO 0xffu /* inferred */

REG8(AIC7880_DSVENDID1, 0x81) /* inferred */
#define AIC7880_DSVENDID1_RESET 0x90u /* inferred */
#define AIC7880_DSVENDID1_RO 0xffu /* inferred */

REG8(AIC7880_DSDEVID0, 0x82) /* inferred */
#define AIC7880_DSDEVID0_RESET 0x78u /* inferred */
#define AIC7880_DSDEVID0_RO 0xffu /* inferred */

REG8(AIC7880_DSDEVID1, 0x83) /* inferred */
#define AIC7880_DSDEVID1_RESET 0x80u /* inferred */
#define AIC7880_DSDEVID1_RO 0xffu /* inferred */

REG8(AIC7880_DSCOMMAND, 0x84) /* inferred */
#define AIC7880_DSCOMMAND_RESET 0x0u /* inferred */
#define AIC7880_DSCOMMAND_RO 0xfu /* inferred */
FIELD(AIC7880_DSCOMMAND, CACHETHEN, 7, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, DPARCKEN, 6, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, MPARCKEN, 5, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, EXTREQLCK, 4, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, DSSERRESPEN, 3, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, DSPERRESPEN, 2, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, DSMWRICEN, 1, 1) /* inferred */
FIELD(AIC7880_DSCOMMAND, DSMASTEREN, 0, 1) /* inferred */

REG8(AIC7880_DSLATTIME, 0x85) /* inferred */
#define AIC7880_DSLATTIME_RESET 0x0u /* inferred */
#define AIC7880_DSLATTIME_RO 0xfcu /* inferred */
FIELD(AIC7880_DSLATTIME, DSLATT, 2, 6) /* inferred */
FIELD(AIC7880_DSLATTIME, HADDLDSEL, 0, 2) /* inferred */
#define AIC7880_DSLATTIME_HADDLDSEL_LOW 0 /* inferred */
#define AIC7880_DSLATTIME_HADDLDSEL_HIGH 1 /* inferred */

REG8(AIC7880_DSPCISTATUS, 0x86) /* inferred */
#define AIC7880_DSPCISTATUS_RESET 0x0u /* inferred */
#define AIC7880_DSPCISTATUS_RO 0x3fu /* inferred */
FIELD(AIC7880_DSPCISTATUS, DFTHRSH, 6, 2) /* inferred */
#define AIC7880_DSPCISTATUS_DFTHRSH_BYTES16 0 /* inferred */
#define AIC7880_DSPCISTATUS_DFTHRSH_PCT50 1 /* inferred */
#define AIC7880_DSPCISTATUS_DFTHRSH_PCT75 2 /* inferred */
#define AIC7880_DSPCISTATUS_DFTHRSH_PCT100 3 /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSDPR, 5, 1) /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSDPE, 4, 1) /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSSSE, 3, 1) /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSRMA, 2, 1) /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSRTA, 1, 1) /* inferred */
FIELD(AIC7880_DSPCISTATUS, DSSTA, 0, 1) /* inferred */

REG8(AIC7880_HCNTRL, 0x87) /* inferred */
#define AIC7880_HCNTRL_RESET 0x5u /* inferred */
#define AIC7880_HCNTRL_RSVD 0xa0u /* inferred */
FIELD(AIC7880_HCNTRL, POWRDN, 6, 1) /* inferred */
FIELD(AIC7880_HCNTRL, SWINT, 4, 1) /* inferred */
FIELD(AIC7880_HCNTRL, HCNTRL3, 3, 1) /* inferred */
FIELD(AIC7880_HCNTRL, PAUSE, 2, 1) /* inferred */
FIELD(AIC7880_HCNTRL, INTEN, 1, 1) /* inferred */
FIELD(AIC7880_HCNTRL, CHIPRST, 0, 1) /* inferred */

REG8(AIC7880_LHADDR, 0x88) /* inferred */
#define AIC7880_LHADDR_COUNT 4
#define AIC7880_LHADDR_STRIDE 0x1
#define AIC7880_LHADDR_RESET 0x0u /* inferred */

REG8(AIC7880_HCNT, 0x8c) /* inferred */
#define AIC7880_HCNT_COUNT 3
#define AIC7880_HCNT_STRIDE 0x1
#define AIC7880_HCNT_RESET 0x0u /* inferred */

REG8(AIC7880_RSVD_8F, 0x8f) /* inferred; name source: ours */
#define AIC7880_RSVD_8F_RESET 0x0u /* inferred */
#define AIC7880_RSVD_8F_RO 0xffu /* inferred */

REG8(AIC7880_SCBPTR, 0x90) /* inferred */
#define AIC7880_SCBPTR_RESET 0x0u /* inferred */
FIELD(AIC7880_SCBPTR, SCBVAL, 0, 8) /* inferred */

REG8(AIC7880_INTSTAT, 0x91) /* inferred */
#define AIC7880_INTSTAT_RESET 0x0u /* inferred */
FIELD(AIC7880_INTSTAT, INTCODE, 4, 4) /* inferred */
FIELD(AIC7880_INTSTAT, BRKADRINT, 3, 1) /* inferred */
FIELD(AIC7880_INTSTAT, SCSIINT, 2, 1) /* inferred */
FIELD(AIC7880_INTSTAT, CMDCMPLT, 1, 1) /* inferred */
FIELD(AIC7880_INTSTAT, SEQINT, 0, 1) /* inferred */

REG8(AIC7880_ERROR, 0x92) /* inferred */
#define AIC7880_ERROR_RESET 0x0u /* inferred */
#define AIC7880_ERROR_RO 0xffu /* inferred */
#define AIC7880_ERROR_RSVD 0x83u /* inferred */
FIELD(AIC7880_ERROR, PCIERRSTAT, 6, 1) /* inferred */
FIELD(AIC7880_ERROR, MPARERR, 5, 1) /* inferred */
FIELD(AIC7880_ERROR, DPARERR, 4, 1) /* inferred */
FIELD(AIC7880_ERROR, SQPARERR, 3, 1) /* inferred */
FIELD(AIC7880_ERROR, ILLOPCODE, 2, 1) /* inferred */

REG8(AIC7880_DFCNTRL, 0x93) /* inferred */
#define AIC7880_DFCNTRL_RESET 0x0u /* inferred */
#define AIC7880_DFCNTRL_RSVD 0x80u /* inferred */
FIELD(AIC7880_DFCNTRL, WIDEODD, 6, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, SCSIEN, 5, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, SDMAEN, 4, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, HDMAEN, 3, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, DIRECTION, 2, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, FIFOFLUSH, 1, 1) /* inferred */
FIELD(AIC7880_DFCNTRL, FIFORESET, 0, 1) /* inferred */

REG8(AIC7880_DFSTATUS, 0x94) /* inferred */
#define AIC7880_DFSTATUS_RESET 0x21u /* inferred */
#define AIC7880_DFSTATUS_RO 0xffu /* inferred */
#define AIC7880_DFSTATUS_RSVD 0x80u /* inferred */
FIELD(AIC7880_DFSTATUS, DFCACHETH, 6, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, FIFOQWDEMP, 5, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, MREQPEND, 4, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, HDONE, 3, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, DFTHRSH, 2, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, FIFOFULL, 1, 1) /* inferred */
FIELD(AIC7880_DFSTATUS, FIFOEMP, 0, 1) /* inferred */

REG8(AIC7880_DFWADDR, 0x95) /* inferred */
#define AIC7880_DFWADDR_RESET 0x0u /* inferred */
#define AIC7880_DFWADDR_RO 0x80u /* inferred */
#define AIC7880_DFWADDR_RSVD 0x40u /* inferred */
FIELD(AIC7880_DFWADDR, CACHETHLA, 7, 1) /* inferred */
FIELD(AIC7880_DFWADDR, DFWADDR, 0, 6) /* inferred */

REG8(AIC7880_RSVD_96, 0x96) /* inferred; name source: ours */
#define AIC7880_RSVD_96_RO 0xffu /* inferred */

REG8(AIC7880_DFRADDR, 0x97) /* inferred */
#define AIC7880_DFRADDR_RESET 0x0u /* inferred */
#define AIC7880_DFRADDR_RO 0x80u /* inferred */
#define AIC7880_DFRADDR_RSVD 0x40u /* inferred */
FIELD(AIC7880_DFRADDR, DFSDH, 7, 1) /* inferred */
FIELD(AIC7880_DFRADDR, DFRADDR, 0, 6) /* inferred */

REG8(AIC7880_RSVD_98, 0x98) /* inferred; name source: ours */
#define AIC7880_RSVD_98_RO 0xffu /* inferred */

REG8(AIC7880_DFDAT, 0x99) /* inferred */

REG8(AIC7880_SCBCNT, 0x9a) /* inferred */
#define AIC7880_SCBCNT_RESET 0x0u /* inferred */
#define AIC7880_SCBCNT_RSVD 0x60u /* inferred */
FIELD(AIC7880_SCBCNT, SCBAUTO, 7, 1) /* inferred */
FIELD(AIC7880_SCBCNT, SCBCNT, 0, 5) /* inferred */

REG8(AIC7880_QINFIFO, 0x9b) /* inferred */
FIELD(AIC7880_QINFIFO, QIN, 0, 8) /* inferred */

REG8(AIC7880_QINCNT, 0x9c) /* inferred */
#define AIC7880_QINCNT_RESET 0x0u /* inferred */
#define AIC7880_QINCNT_RO 0xffu /* inferred */
FIELD(AIC7880_QINCNT, QINCNT, 0, 8) /* inferred */

REG8(AIC7880_QOUTFIFO, 0x9d) /* inferred */
#define AIC7880_QOUTFIFO_RESET 0x0u /* inferred */
#define AIC7880_QOUTFIFO_RO 0xffu /* inferred */
FIELD(AIC7880_QOUTFIFO, QOUT, 0, 8) /* inferred */

REG8(AIC7880_QOUTCNT, 0x9e) /* inferred */
#define AIC7880_QOUTCNT_RESET 0x0u /* inferred */
#define AIC7880_QOUTCNT_RO 0xffu /* inferred */
FIELD(AIC7880_QOUTCNT, QOUTCNT, 0, 8) /* inferred */

REG8(AIC7880_SFUNCT, 0x9f) /* inferred */
#define AIC7880_SFUNCT_RESET 0x0u /* inferred */
FIELD(AIC7880_SFUNCT, SFUNCT, 5, 3) /* inferred */
FIELD(AIC7880_SFUNCT, TESTRAM, 4, 1) /* inferred */
FIELD(AIC7880_SFUNCT, TESTHOST, 3, 1) /* inferred */
FIELD(AIC7880_SFUNCT, TESTSEQ, 2, 1) /* inferred */
FIELD(AIC7880_SFUNCT, TESTFIFO, 1, 1) /* inferred */
FIELD(AIC7880_SFUNCT, TESTSCSI, 0, 1) /* inferred */

REG8(AIC7880_SCB, 0xa0) /* inferred */
#define AIC7880_SCB_COUNT 32
#define AIC7880_SCB_STRIDE 0x1

REG8(AIC7880_HHADDR, 0x88) /* inferred */
#define AIC7880_HHADDR_COUNT 4
#define AIC7880_HHADDR_STRIDE 0x1
#define AIC7880_HHADDR_RESET 0x0u /* inferred */

REG16(AIC7880_VENDORID, 0x0) /* inferred */
#define AIC7880_VENDORID_RESET 0x9004u /* inferred */
#define AIC7880_VENDORID_RO 0xffffu /* inferred */

REG16(AIC7880_DEVICEID, 0x2) /* inferred */
#define AIC7880_DEVICEID_RESET 0x8078u /* inferred */
#define AIC7880_DEVICEID_RO 0xffffu /* inferred */

REG16(AIC7880_COMMAND, 0x4) /* inferred */
#define AIC7880_COMMAND_RESET 0x0u /* inferred */
#define AIC7880_COMMAND_RO 0x2a8u /* inferred */
#define AIC7880_COMMAND_RSVD 0xfc00u /* inferred */
FIELD(AIC7880_COMMAND, MFBTBEN, 9, 1) /* inferred */
FIELD(AIC7880_COMMAND, SERRESPEN, 8, 1) /* inferred */
FIELD(AIC7880_COMMAND, WAITCTLEN, 7, 1) /* inferred */
FIELD(AIC7880_COMMAND, PERRESPEN, 6, 1) /* inferred */
FIELD(AIC7880_COMMAND, VSNOOPEN, 5, 1) /* inferred */
FIELD(AIC7880_COMMAND, MWRICEN, 4, 1) /* inferred */
FIELD(AIC7880_COMMAND, SPCYCEN, 3, 1) /* inferred */
FIELD(AIC7880_COMMAND, MASTEREN, 2, 1) /* inferred */
FIELD(AIC7880_COMMAND, MSPACEEN, 1, 1) /* inferred */
FIELD(AIC7880_COMMAND, ISPACEEN, 0, 1) /* inferred */

REG16(AIC7880_STATUS, 0x6) /* inferred */
#define AIC7880_STATUS_RO 0x680u /* inferred */
#define AIC7880_STATUS_W1C 0xf900u /* inferred */
#define AIC7880_STATUS_RSVD 0x7fu /* inferred */
FIELD(AIC7880_STATUS, DPE, 15, 1) /* inferred */
FIELD(AIC7880_STATUS, SSE, 14, 1) /* inferred */
FIELD(AIC7880_STATUS, RMA, 13, 1) /* inferred */
FIELD(AIC7880_STATUS, RTA, 12, 1) /* inferred */
FIELD(AIC7880_STATUS, STA, 11, 1) /* inferred */
FIELD(AIC7880_STATUS, DST, 9, 2) /* inferred */
FIELD(AIC7880_STATUS, DPR, 8, 1) /* inferred */
FIELD(AIC7880_STATUS, TFBTBC, 7, 1) /* inferred */

REG8(AIC7880_DEVREVID, 0x8) /* inferred */
#define AIC7880_DEVREVID_RO 0xffu /* inferred */

REG8(AIC7880_PROGINFC, 0x9) /* inferred */
#define AIC7880_PROGINFC_RESET 0x0u /* inferred */
#define AIC7880_PROGINFC_RO 0xffu /* inferred */

REG8(AIC7880_SUBCLASS, 0xa) /* inferred */
#define AIC7880_SUBCLASS_RESET 0x0u /* inferred */
#define AIC7880_SUBCLASS_RO 0xffu /* inferred */

REG8(AIC7880_BASECLASS, 0xb) /* inferred */
#define AIC7880_BASECLASS_RESET 0x1u /* inferred */
#define AIC7880_BASECLASS_RO 0xffu /* inferred */

REG8(AIC7880_CACHESIZE, 0xc) /* inferred */
#define AIC7880_CACHESIZE_RESET 0x0u /* inferred */
#define AIC7880_CACHESIZE_RO 0x3u /* inferred */
#define AIC7880_CACHESIZE_RSVD 0xc0u /* inferred */
FIELD(AIC7880_CACHESIZE, CDWDSIZE, 0, 6) /* inferred */

REG8(AIC7880_LATTIME, 0xd) /* inferred */
#define AIC7880_LATTIME_RESET 0x0u /* inferred */
#define AIC7880_LATTIME_RO 0x3u /* inferred */
FIELD(AIC7880_LATTIME, LATT, 0, 8) /* inferred */

REG8(AIC7880_HDRTYPE, 0xe) /* inferred */
#define AIC7880_HDRTYPE_RESET 0x0u /* inferred */
#define AIC7880_HDRTYPE_RO 0xffu /* inferred */
FIELD(AIC7880_HDRTYPE, MFDEV, 7, 1) /* inferred */
FIELD(AIC7880_HDRTYPE, HTYPE, 0, 7) /* inferred */

REG32(AIC7880_BASEADR0, 0x10) /* inferred */
#define AIC7880_BASEADR0_RESET 0x1u /* inferred */
#define AIC7880_BASEADR0_RO 0xffu /* inferred */
#define AIC7880_BASEADR0_RSVD 0x2u /* inferred */
FIELD(AIC7880_BASEADR0, IBMADR, 8, 24) /* inferred */
FIELD(AIC7880_BASEADR0, ISPACEIND, 0, 1) /* inferred */

REG32(AIC7880_BASEADR1, 0x14) /* inferred */
#define AIC7880_BASEADR1_RESET 0x0u /* inferred */
#define AIC7880_BASEADR1_RO 0xfffu /* inferred */
FIELD(AIC7880_BASEADR1, MBMADR, 12, 20) /* inferred */
FIELD(AIC7880_BASEADR1, PREFETCH, 3, 1) /* inferred */
FIELD(AIC7880_BASEADR1, MSPACTYP, 1, 2) /* inferred */
#define AIC7880_BASEADR1_MSPACTYP_ANYWHERE32 0 /* inferred */
#define AIC7880_BASEADR1_MSPACTYP_BELOW1M 1 /* inferred */
#define AIC7880_BASEADR1_MSPACTYP_ANYWHERE64 2 /* inferred */
FIELD(AIC7880_BASEADR1, MSPACEIND, 0, 1) /* inferred */

REG32(AIC7880_EXROMCTL, 0x30) /* inferred */
#define AIC7880_EXROMCTL_RESET 0x0u /* inferred */
#define AIC7880_EXROMCTL_RO 0xf800u /* inferred */
#define AIC7880_EXROMCTL_RSVD 0x7feu /* inferred */
FIELD(AIC7880_EXROMCTL, MBAXROM, 16, 16) /* inferred */
FIELD(AIC7880_EXROMCTL, EXROMEN, 0, 1) /* inferred */

REG8(AIC7880_INTLINSEL, 0x3c) /* inferred */
#define AIC7880_INTLINSEL_RESET 0x0u /* inferred */
FIELD(AIC7880_INTLINSEL, INTLS, 0, 8) /* inferred */

REG8(AIC7880_INTPINSEL, 0x3d) /* inferred */
#define AIC7880_INTPINSEL_RESET 0x1u /* inferred */
#define AIC7880_INTPINSEL_RO 0xffu /* inferred */

REG8(AIC7880_MINGNT, 0x3e) /* inferred */
#define AIC7880_MINGNT_RESET 0x8u /* inferred */
#define AIC7880_MINGNT_RO 0xffu /* inferred */

REG8(AIC7880_MAXLAT, 0x3f) /* inferred */
#define AIC7880_MAXLAT_RESET 0x8u /* inferred */
#define AIC7880_MAXLAT_RO 0xffu /* inferred */

REG8(AIC7880_DEVCONFIG, 0x40) /* inferred */
#define AIC7880_DEVCONFIG_RESET 0x0u /* inferred */
FIELD(AIC7880_DEVCONFIG, DECONFIG7, 7, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, MRDCEN, 6, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, EXTSCBTIME, 5, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, EXTSCBPEN, 4, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, BERREN, 3, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, DACEN, 2, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, STPWLEVEL, 1, 1) /* inferred */
FIELD(AIC7880_DEVCONFIG, DIFACTNEGEN, 0, 1) /* inferred */

REG8(AIC7880_DEVSTATUS, 0x41) /* inferred */
#define AIC7880_DEVSTATUS_RO 0xffu /* inferred */
#define AIC7880_DEVSTATUS_RSVD 0xf8u /* inferred */
FIELD(AIC7880_DEVSTATUS, MPORTMODE, 2, 1) /* inferred */
FIELD(AIC7880_DEVSTATUS, RAMPSM, 1, 1) /* inferred */
FIELD(AIC7880_DEVSTATUS, VOLSENSE, 0, 1) /* inferred */

REG8(AIC7880_SCSISIGO, 0x3) /* inferred */
#define AIC7880_SCSISIGO_RESET 0x0u /* inferred */
FIELD(AIC7880_SCSISIGO, CDO, 7, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, IOO, 6, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, MSGO, 5, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, ATNO, 4, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, SELO, 3, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, BSYO, 2, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, REQO, 1, 1) /* inferred */
FIELD(AIC7880_SCSISIGO, ACKO, 0, 1) /* inferred */

REG8(AIC7880_CLRSINT0, 0xb) /* inferred */
#define AIC7880_CLRSINT0_RSVD 0x85u /* inferred */
FIELD(AIC7880_CLRSINT0, CLRSELDO, 6, 1) /* inferred */
FIELD(AIC7880_CLRSINT0, CLRSELDI, 5, 1) /* inferred */
FIELD(AIC7880_CLRSINT0, CLRSELINGO, 4, 1) /* inferred */
FIELD(AIC7880_CLRSINT0, CLRSWRAP, 3, 1) /* inferred */
FIELD(AIC7880_CLRSINT0, CLRSPIORDY, 1, 1) /* inferred */

REG8(AIC7880_CLRSINT1, 0xc) /* inferred */
#define AIC7880_CLRSINT1_RSVD 0x10u /* inferred */
FIELD(AIC7880_CLRSINT1, CLRSELTIMO, 7, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRATNO, 6, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRSCSIRSTI, 5, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRBUSFREE, 3, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRSCSIPERR, 2, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRPHASECHG, 1, 1) /* inferred */
FIELD(AIC7880_CLRSINT1, CLRREQINIT, 0, 1) /* inferred */

REG8(AIC7880_NONE, 0x6a) /* inferred */

REG8(AIC7880_DINDIR, 0x6d) /* inferred */

REG8(AIC7880_CLRINT, 0x92) /* inferred */
#define AIC7880_CLRINT_RSVD 0xe0u /* inferred */
FIELD(AIC7880_CLRINT, CLRPARERR, 4, 1) /* inferred */
FIELD(AIC7880_CLRINT, CLRBRKADRINT, 3, 1) /* inferred */
FIELD(AIC7880_CLRINT, CLRSCSIINT, 2, 1) /* inferred */
FIELD(AIC7880_CLRINT, CLRCMDINT, 1, 1) /* inferred */
FIELD(AIC7880_CLRINT, CLRSEQINT, 0, 1) /* inferred */

/* inferred; name source: ours; word */
#define AIC7880_SEQ_ALU_INSTRUCTION_WIDTH 32
FIELD(AIC7880_SEQ_ALU_INSTRUCTION, OPCODE, 25, 4) /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_OR 0 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_AND 1 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_XOR 2 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_ADD 3 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_ADC 4 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_ROL 5 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_BMOV 6 /* inferred */
#define AIC7880_SEQ_ALU_INSTRUCTION_OPCODE_MVI16 7 /* inferred */
FIELD(AIC7880_SEQ_ALU_INSTRUCTION, RET, 24, 1) /* inferred */
FIELD(AIC7880_SEQ_ALU_INSTRUCTION, DESTINATION, 16, 8) /* inferred */
FIELD(AIC7880_SEQ_ALU_INSTRUCTION, SOURCE, 8, 8) /* inferred */
FIELD(AIC7880_SEQ_ALU_INSTRUCTION, IMMEDIATE, 0, 8) /* inferred */

/* inferred; name source: ours; word */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_WIDTH 32
FIELD(AIC7880_SEQ_BRANCH_INSTRUCTION, OPCODE, 25, 4) /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JMP 8 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JC 9 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNC 10 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_CALL 11 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNE 12 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNZ 13 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JE 14 /* inferred */
#define AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JZ 15 /* inferred */
FIELD(AIC7880_SEQ_BRANCH_INSTRUCTION, ADDRESS, 16, 9) /* inferred */
FIELD(AIC7880_SEQ_BRANCH_INSTRUCTION, SOURCE, 8, 8) /* inferred */
FIELD(AIC7880_SEQ_BRANCH_INSTRUCTION, IMMEDIATE, 0, 8) /* inferred */

#define AIC7880_PHASE_MASK 0xe0u /* inferred */
#define AIC7880_P_COMMAND 0x80u /* inferred */
#define AIC7880_P_DATAIN 0x40u /* inferred */
#define AIC7880_P_DATAOUT 0x0u /* inferred */
#define AIC7880_P_MESGIN 0xe0u /* inferred */
#define AIC7880_P_MESGOUT 0xa0u /* inferred */
#define AIC7880_P_STATUS 0xc0u /* inferred */
#define AIC7880_STACK_SIZE 0x4u /* inferred */

#endif /* HW_AIC7880_REGS_H */
