/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions USP audio board: one of its four DSPs.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-usp.rst.
 */
#ifndef HW_MISC_SGI_SONIC_USP_H
#define HW_MISC_SGI_SONIC_USP_H

#include "qemu/thread.h"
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
#define USP_DRAM_COLS       0x1000
#define USP_SCSI_DATA       0xc000      /* X only, DSP 0: for host commands */
#define USP_SCSI_DATA_HI    0xcfff      /* the same, for transfers */
#define USP_SSRAM_BASE      0xc000      /* static RAM, X and Y, DSP 0 */
#define USP_SSRAM_WORDS     0x1000

struct SonicUspDsp;

/* What can happen on a DSP; at one time, in this order. */
typedef enum SonicUspEvent {
    USP_EV_CLK,         /* a slot of DSP 2's 48 kHz frame clock */
    USP_EV_SSI,         /* the serial port has sent a word */
    USP_EV_SLOT,        /* the next slot wakes a DSP that waits for TFS */
    USP_EV_SCI,         /* the serial communication interface sends */
    USP_EV_TIMER,       /* the on-chip timer */
    USP_EV_EDGE,        /* the pin 14 line has fallen */
    USP_EV_HC,          /* a host command arrives after the word before it */
    USP_EV_RUN,         /* a DSP that waits looks again */
    USP_EVENTS
} SonicUspEvent;

/* A thread that runs one DSP, or on a small host all of them. */
typedef struct SonicUspThread {
    QemuThread thread;
    struct SonicUspShared *shared;
    unsigned int first, n;
    bool parked;                /* not in a step: the host may have the board */
    bool pause;                 /* the host wants this one alone */
} SonicUspThread;

/* What the DSPs share. */
typedef struct SonicUspShared {
    struct SonicUspDsp *dsps[SONIC_USP_DSPS];
    uint32_t ram[USP_SHARED_WORDS];
    uint32_t *dram;             /* dram_dim * dram_dim words */
    uint32_t dram_dim;          /* rows, and columns */
    /* The SCSI controller's pseudo-DMA port, which DSP 0 reaches. */
    uint32_t ssram[USP_SSRAM_WORDS];
    uint32_t (*scsi_read)(void *opaque);
    bool (*scsi_dram)(void *opaque, uint32_t *cell);
    void (*scsi_write)(void *opaque, uint32_t val);
    void *scsi_opaque;
    bool irqa;                  /* DSP 0's IRQA line, from the SCSI FIFO */
    bool pb14;                  /* the line DSP 2's port B pin 14 drives */
    /* One frame of DSP 2's eight output slots, as 24-bit signed samples. */
    void (*audio_out)(void *opaque, const int32_t *slots);
    void *audio_opaque;
    /* The board's time, how far it lags the virtual clock, and its timer. */
    int64_t now, slip;
    int64_t host_ns;            /* get_clock() at the last host command */
    QEMUTimer *timer;
    bool busy;
    /* Covers what one DSP tells another: see "scheduling" in the source. */
    QemuSpin sched;
    /*
     * With @threaded the board runs on its own threads instead of the timer.
     * @pause stops them for the main loop and the CPUs, which hold the BQL,
     * so the threads never take the BQL. What the DSPs need done under the
     * BQL goes to @bh.
     */
    bool threaded;
    SonicUspThread threads[SONIC_USP_DSPS];
    unsigned int n_threads;
    int64_t until;              /* the board time the threads may run up to */
    bool pause, stop, halted;
    unsigned int depth;         /* the BQL holder's nested locks */
    QEMUBH *bh;
} SonicUspShared;

/* What the scheduler shows the other DSPs of one, and what they tell it. */
typedef struct QEMU_ALIGNED(64) SonicUspLink {
    int64_t bound;              /* it does nothing they can see before this */
    bool stepping, waits;
    bool taken;                 /* a thread steps it, or the host has it */
    bool late;                  /* it stops for a write that came too soon */
    bool told;                  /* there is something at told_ns or fell_ns */
    uint8_t hold;               /* the DSPs that have to look at a cell yet */
    uint8_t owes;               /* the DSPs that this one holds up so */
    int64_t told_ns;            /* their first write, INT64_MAX for none */
    int64_t fell_ns;            /* when the pin 14 line fell, or INT64_MAX */
} SonicUspLink;

typedef struct SonicUspDsp {
    unsigned int index;
    SonicUspShared *shared;
    uint32_t dram_row;
    void (*pin_changed)(void *opaque);
    void *pin_opaque;
    int64_t ev[USP_EVENTS];     /* when each is due, INT64_MAX for never */
    int64_t ev_when;            /* the first of them, and which it is */
    SonicUspEvent ev_next;
    int64_t last_ns;
    int64_t now;                /* its own time, ahead of the board's */
    /* What it did in this step that the others are told after it. */
    bool wakes, fell;
    int64_t fell_at;            /* when the pin 14 line fell */
    /* Its last writes of what the others may poll, and when. */
    struct {
        const void *cell;
        int64_t ns;
    } wrote[8];
    unsigned int n_wrote;
    /* What it read last of that, and when it began to wait. */
    const void *polls;
    int64_t poll_ns;
    int64_t go_ns;              /* until when it may handle events meanwhile */
    bool in_core;               /* in a run that is to end at run_end */
    int64_t run_end;
    const void *waits;          /* what it last waited on */
    /* The DSPs that wait on what it wrote in this step, and on which cell. */
    uint8_t shows;
    const uint32_t *showed[SONIC_USP_DSPS];
    /* Writes to a cell that one of them has still to look at. */
    struct {
        uint32_t *cell;
        uint32_t val;
    } late[16];
    unsigned int n_late;
    bool ran;                   /* its program ran in this step */
    SonicUspLink link;

    /* The host's view of the host interface. */
    uint8_t icr, cvr, ivr;
    uint8_t txb[3], rxb[3];
    bool rxdf, txde;
    uint32_t host_shown;        /* ISR, and CVR << 8, for the host to poll */
    bool host_polled;           /* its last access was a read of ISR */
    /* The DSP's view. */
    uint8_t hcr;
    bool hrdf, htde, hc;
    uint32_t hrx, htx;
    bool hc_raised;
    bool hc_after;              /* it arrives a bus write after that word */
    uint32_t hc_vec;

    /* Bootstrap: words taken from the host into P:0 until 512. */
    bool boot;
    bool running;
    bool polling;               /* the JIT's last run ended in a wait loop */
    uint32_t boot_count;

    /* On-chip peripherals the monitors touch. */
    uint32_t pbc, pcc, pbddr, pcddr, pbd, pcd, ipr, bcr, pctl;
    /* The serial port: control registers, data, and its two status flags. */
    uint32_t cra, crb, ssi_tx, ssi_rx, sci_scr, sci_sccr;
    bool tde, rdf, roe, rfs, box_cmd;
    /* Its transmitter: no byte waits, one goes out and may be followed. */
    bool sci_tdre, sci_shift, sci_taken;
    int64_t ssi_due;            /* when the last word sent has gone */
    /* DSP 2's free-running frame clock while it sends samples. */
    int64_t clk_base, clk_n;
    unsigned int clk_slot;
    int32_t clk_out[8];
    uint64_t run_cycles0;       /* core.cycles when the current run began */
    /* An IRQB edge from the line on DSPs 0 and 1 waits for its event. */
    bool edge_pending;
    /* The on-chip timer: control and status, count, and its status flag. */
    uint32_t tcsr, tcr;
    bool ts;

    DSP56300State core;
    struct SonicDspJit *jit;    /* runs the program instead, if not NULL */
    uint8_t irq_level[0x20];    /* level requests held in the JIT, IPL + 1 */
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

void sonic_usp_shared_init(SonicUspShared *sh);
void sonic_usp_shared_finalize(SonicUspShared *sh);
/* Run the board on its own thread, once its DSPs are there; and end that. */
void sonic_usp_halt(SonicUspShared *sh, bool halt);
void sonic_usp_thread_start(SonicUspShared *sh);
void sonic_usp_thread_stop(SonicUspShared *sh);
/* Hold the board still, with the BQL held. They nest. */
void sonic_usp_lock(SonicUspShared *sh);
void sonic_usp_unlock(SonicUspShared *sh);
/* Before a host access: run the board up to the present. */
void sonic_usp_sync(SonicUspShared *sh);
/* After one: wake the board for its next event. */
void sonic_usp_arm(SonicUspShared *sh);

/* @pin_changed runs when the DSP's interrupt request pin may have moved. */
void sonic_usp_dsp_init(SonicUspDsp *d, unsigned int index,
                        SonicUspShared *shared, bool jit,
                        void (*pin_changed)(void *opaque), void *opaque);
void sonic_usp_dsp_finalize(SonicUspDsp *d);
/* With the machine stopped, before its memory is saved. */
void sonic_usp_dsp_flush(SonicUspDsp *d);
/* Hold the DSP in reset, or release it into its bootstrap. */
void sonic_usp_dsp_set_reset(SonicUspDsp *d, bool held);
/* Before a read of @reg: give a command the host waits for some time. */
void sonic_usp_dsp_host_wait(SonicUspDsp *d, unsigned int reg);
/* Access a host port register if that needs no thread to stop. */
bool sonic_usp_dsp_host_peek(SonicUspDsp *d, unsigned int reg, uint8_t *val);
bool sonic_usp_dsp_host_poke(SonicUspDsp *d, unsigned int reg, uint8_t val);
/* Stop only this DSP's thread, if that is enough for the register. */
bool sonic_usp_dsp_lock(SonicUspDsp *d, unsigned int reg);
void sonic_usp_dsp_unlock(SonicUspDsp *d);
/* Host port register 0 to 7, one byte. */
uint8_t sonic_usp_dsp_host_read(SonicUspDsp *d, unsigned int reg);
void sonic_usp_dsp_host_write(SonicUspDsp *d, unsigned int reg, uint8_t val);
/* Whether the board is in the mode that sends commands to the audio boxes. */
void sonic_usp_dsp_set_command_mode(SonicUspDsp *d, bool on);
/* Whether the DSP drives its interrupt request pin (X:0xffe5 bit 2). */
bool sonic_usp_dsp_irq(const SonicUspDsp *d);
void sonic_usp_dsp_irqa(SonicUspDsp *d);

#endif
