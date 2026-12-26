/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions USP audio board: one of its four DSPs.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-usp.rst.
 */
#ifndef HW_MISC_SGI_SONIC_USP_H
#define HW_MISC_SGI_SONIC_USP_H

#include "qemu/timer.h"
#include "migration/vmstate.h"
#include "hw/coproc/dsp56300/dsp56300.h"

#define SONIC_USP_DSPS      4

#define USP_PRAM_WORDS      0x200       /* on-chip program RAM */
#define USP_XYRAM_WORDS     0x100       /* on-chip X and Y RAM, each */
#define USP_PEXT_BASE       USP_PRAM_WORDS  /* external program RAM */
#define USP_PEXT_WORDS      (0x10000 - USP_PEXT_BASE)
#define USP_SRAM_BASE       0x4000      /* external data RAM, X and Y alike */
#define USP_SRAM_WORDS      0x8000
#define USP_SRAM_FOLD       0x0800      /* below this, no RAM is modelled */

#define USP_SHARED_BASE     0xf000      /* RAM all four DSPs see, X and Y */
#define USP_SHARED_WORDS    0x800
#define USP_DRAM_ROW_BASE   0xd000      /* write latches the row */
#define USP_DRAM_COL_BASE   0xe000      /* cell at the latched row */
#define USP_SCSI_DATA       0xc000      /* X only, DSP 0 */
#define USP_SSRAM_BASE      0xc000      /* static RAM, X and Y, DSP 0 */
#define USP_SSRAM_WORDS     0x1000

struct SonicUspDsp;

/* What the DSPs share. */
typedef struct SonicUspShared {
    struct SonicUspDsp *dsps[SONIC_USP_DSPS];
    uint32_t ram[USP_SHARED_WORDS];
    uint32_t *dram;             /* dram_dim * dram_dim words */
    uint32_t dram_dim;          /* rows, and columns */
    /* The SCSI controller's pseudo-DMA port, which DSP 0 reaches. */
    uint32_t ssram[USP_SSRAM_WORDS];
    uint32_t (*scsi_read)(void *opaque);
    void (*scsi_dram)(void *opaque, uint32_t *cell);
    void (*scsi_write)(void *opaque, uint32_t val);
    void *scsi_opaque;
    bool drq;                   /* the controller's DMA request line */
    bool pb14;                  /* the line DSP 2's port B pin 14 drives */
    /* One frame of DSP 2's eight output slots, as 24-bit signed samples. */
    void (*audio_out)(void *opaque, const int32_t *slots);
    void *audio_opaque;
} SonicUspShared;

typedef struct SonicUspDsp {
    unsigned int index;
    SonicUspShared *shared;
    uint32_t dram_row;
    void (*pin_changed)(void *opaque);
    void *pin_opaque;
    QEMUTimer *timer;
    int64_t last_ns;

    /* The host's view of the host interface. */
    uint8_t icr, cvr, ivr;
    uint8_t txb[3], rxb[3];
    bool rxdf, txde;
    /* The DSP's view. */
    uint8_t hcr;
    bool hrdf, htde, hc;
    uint32_t hrx, htx;
    bool hc_raised;
    uint32_t hc_vec;

    /* Bootstrap: words taken from the host into P:0 until 512. */
    bool boot;
    bool running;
    uint32_t boot_count;

    /* On-chip peripherals the monitors touch. */
    uint32_t pbc, pcc, pbddr, pcddr, pbd, pcd, ipr, bcr, pctl;
    /* The serial port: control registers, data, and its two status flags. */
    uint32_t cra, crb, ssi_tx, ssi_rx, sci_scr, sci_sccr;
    bool tde, rdf, roe, rfs, box_cmd;
    QEMUTimer *ssi_timer, *slot_timer;
    /* DSP 2's free-running frame clock while it sends samples. */
    QEMUTimer *clk_timer;
    int64_t clk_base, clk_n;
    unsigned int clk_slot;
    int32_t clk_out[8];
    uint64_t run_cycles0;       /* core.cycles when the current run began */
    /* An IRQB edge from the line on DSPs 0 and 1 waits on this timer. */
    QEMUTimer *edge_timer;
    bool edge_pending;
    /* The on-chip timer: control and status, count, and its status flag. */
    uint32_t tcsr, tcr;
    bool ts;
    QEMUTimer *tmr_timer;

    DSP56300State core;
    uint32_t pram[USP_PRAM_WORDS];
    uint32_t xram[USP_XYRAM_WORDS];
    uint32_t yram[USP_XYRAM_WORDS];
    uint32_t pext[USP_PEXT_WORDS];
    uint32_t sram[USP_SRAM_WORDS];
    bool pctl_logged;
} SonicUspDsp;

extern const VMStateDescription vmstate_sonic_usp_dsp;

#define VMSTATE_SONIC_USP_DSP_ARRAY(_f, _s, _n, _v) \
    VMSTATE_STRUCT_ARRAY(_f, _s, _n, _v, vmstate_sonic_usp_dsp, SonicUspDsp)

/* @pin_changed runs when the DSP's interrupt request pin may have moved. */
void sonic_usp_dsp_init(SonicUspDsp *d, unsigned int index,
                        SonicUspShared *shared,
                        void (*pin_changed)(void *opaque), void *opaque);
void sonic_usp_dsp_finalize(SonicUspDsp *d);
/* Hold the DSP in reset, or release it into its bootstrap. */
void sonic_usp_dsp_set_reset(SonicUspDsp *d, bool held);
/* Host port register 0 to 7, one byte. */
uint8_t sonic_usp_dsp_host_read(SonicUspDsp *d, unsigned int reg);
void sonic_usp_dsp_host_write(SonicUspDsp *d, unsigned int reg, uint8_t val);
/* Whether the board is in the mode that sends commands to the audio boxes. */
void sonic_usp_dsp_set_command_mode(SonicUspDsp *d, bool on);
/* Whether the DSP drives its interrupt request pin (X:0xffe5 bit 2). */
bool sonic_usp_dsp_irq(const SonicUspDsp *d);
void sonic_usp_dsp_irqa(SonicUspDsp *d);

#endif
