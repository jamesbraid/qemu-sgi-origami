/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions HDSP PCI audio card: the Intel i960 Rx I/O processor,
 * its flash, DRAM and board glue, and the four DSP56301 processors on its
 * private secondary bus, with their serial ports, DMA and timers, the link
 * to the converter box and the sample clock.
 *
 * The hardware reference is docs/system/mips/sgi/hardware/sonic-hdsp.rst.
 */

#ifndef HW_MISC_SGI_SONIC_HDSP_H
#define HW_MISC_SGI_SONIC_HDSP_H

#include "hw/pci/pci_device.h"
#include "hw/pci/pci_bridge.h"
#include "chardev/char-fe.h"
#include "hw/coproc/i960/i960.h"
#include "hw/coproc/dsp56300/dsp56300.h"
#include "qemu/timer.h"
#include "qemu/thread.h"
#include "qapi/qapi-types-common.h"
#include "system/runstate.h"
#include "qom/object.h"
#include "hw/misc/sgi-sonic-ada8824.h"

#define TYPE_SGI_SONIC_HDSP "sgi-sonic-hdsp"
OBJECT_DECLARE_SIMPLE_TYPE(SonicHDSPState, SGI_SONIC_HDSP)

#define TYPE_SGI_SONIC_HDSP_ATU "sgi-sonic-hdsp-atu"
OBJECT_DECLARE_SIMPLE_TYPE(SonicHDSPATUState, SGI_SONIC_HDSP_ATU)

#define TYPE_SGI_SONIC_HDSP_DSP "sgi-sonic-hdsp-dsp"
OBJECT_DECLARE_SIMPLE_TYPE(SonicHDSPDSPState, SGI_SONIC_HDSP_DSP)

#define SONIC_HDSP_NUM_DSP      4
#define SONIC_HDSP_FLASH_SIZE   (512 * 1024)
#define SONIC_HDSP_NV_WORD_DEFAULT 0x987603dfu

/* DSP56300 on-chip memory (default configuration) and external memory. */
#define SONIC_DSP_PMEM_WORDS    0x1000
#define SONIC_DSP_XMEM_WORDS    0x800
#define SONIC_DSP_YMEM_WORDS    0x800
#define SONIC_DSP_EXT_BASE      0x400000
#define SONIC_DSP_EXT_WORDS     0x40000     /* X, Y and P share it */
#define SONIC_DSP_IO_BASE       0xfff000
#define SONIC_DSP_IO_WORDS      0x1000
#define SONIC_DSP_HOLD_DEPTH    256
#define SONIC_DSP_FIFO_DEPTH    6
#define SONIC_DSP_NDMA          6
#define SONIC_DSP_NESSI         2
#define SONIC_DSP_NTIMER        3
#define SONIC_DSP_PERIPH_WORDS  128     /* X:$FFFF80 to X:$FFFFFF */

/* One ESSI: registers as the DSP56301 manual lists them, plus the slot. */
typedef struct SonicDspEssi {
    uint32_t cra, crb, tsma, tsmb, rsma, rsmb;
    uint32_t ssisr;
    uint32_t tx[3];
    uint32_t rx;
    uint32_t tx_written;        /* bit n: TXn written since the last slot */
    uint32_t tsr_skip;
    uint32_t sr_read;           /* SSISR read since ROE or TUE was set */
    uint32_t pcr, prr, pdr;
    uint32_t in_word;           /* chained peer's word, when in_valid */
    uint32_t in_valid;
    /* Network mode runs slot by slot; re-armed after a load (not migrated). */
    int64_t slot_next;          /* when the next slot starts: ns, or clocks */
    uint64_t slot_rem;          /* x-dsp-exact: and slot_rem / slot_den more */
    uint32_t slot_idx;
    uint32_t slot_armed;
    /* essi_slot_ns's last answer and the inputs it was for; not migrated. */
    int64_t slot_ns;
    uint64_t slot_q, slot_r, slot_den;  /* in clocks: q + r / den */
    uint32_t slot_ns_key[4];
} SonicDspEssi;

typedef struct SonicDspDma {
    uint32_t dsr, ddr, dco, dco_init, dcr;
    uint32_t blk_active;        /* a block transfer was triggered */
} SonicDspDma;

typedef struct SonicDspTimer {
    uint32_t tcsr, tlr, tcpr, tcr;
    uint32_t irq_out;           /* bit 0 compare, bit 1 overflow: raised */
} SonicDspTimer;

typedef enum SonicDspBoot {
    SONIC_DSP_BOOT_RUN = 0,     /* the program is running */
    SONIC_DSP_BOOT_COUNT,       /* the bootstrap wants a word count */
    SONIC_DSP_BOOT_ADDR,        /* then a start address */
    SONIC_DSP_BOOT_DATA,        /* then that many program words */
} SonicDspBoot;

/* x-dsp-workers: what a core on one thread does to a core on another. */
#define SONIC_DSP_MAIL_DEPTH    8
typedef struct SonicDspMail {
    uint64_t at;                /* the clock it happens at */
    uint16_t word;              /* a wake: the changed word; else ~0 */
} SonicDspMail;

/* A DSP's host-port function on the secondary bus. */
struct SonicHDSPDSPState {
    /*< private >*/
    PCIDevice parent_obj;
    /*< public >*/
    SonicHDSPState *hub;
    uint32_t index;
    MemoryRegion bar0;

    DSP56300State core;
    struct SonicDspJit *jit;    /* the JIT's core; NULL on the interpreter */
    void *adv;                  /* the advance the JIT is running, if any */
    Error *migration_blocker;
    uint32_t pmem[SONIC_DSP_PMEM_WORDS];
    uint32_t xmem[SONIC_DSP_XMEM_WORDS];
    uint32_t ymem[SONIC_DSP_YMEM_WORDS];
    uint32_t ext[SONIC_DSP_EXT_WORDS];

    /* HI32 host side, as the page lists it. */
    uint32_t hctr;
    uint32_t hcvr;
    uint32_t tx_fifo[SONIC_DSP_FIFO_DEPTH];     /* host to DSP */
    uint32_t tx_count;
    uint32_t unbacked_logged;   /* not migrated: log throttle */
    /* Writes the host made to the full FIFO, held as PCI wait states would. */
    uint32_t tx_hold[SONIC_DSP_HOLD_DEPTH];
    uint32_t tx_hold_count;
    uint32_t rx_fifo[SONIC_DSP_FIFO_DEPTH];     /* DSP to host */
    uint32_t rx_count;
    bool pci_mode;      /* HI32 in PCI target mode: answers config cycles */

    /* DSP-side peripherals (sgi-sonic-hdsp-dsp.c). */
    uint32_t ipr_c, ipr_p, dctr;
    uint32_t dor[4];
    uint32_t dtd;
    uint32_t boot_count, boot_next, boot_start;
    uint32_t hc_raised;
    uint32_t dma_busy;          /* inside the DMA loop; not migrated */
    uint32_t cyc_rem;           /* core cycles not yet a timer count */
    /* x-dsp-exact: the core's position in clocks; not migrated (JIT only). */
    uint64_t clk_pos;           /* clocks run, or the target while stopped */
    uint64_t timer_clk;         /* position the timers are counted to */
    uint64_t frame_clk;         /* next frame sync: frame_clk + */
    uint64_t frame_rem;         /* frame_rem / sample_rate clocks */
    uint64_t run_pos0;          /* position when the current run began */
    uint32_t run_cc0;           /* the JIT's cycle count then */
    bool exact_running;         /* inside run(): peers must not re-enter */
    bool in_access;             /* in a JIT call out: its clock is exact */
    bool exact_timer_read;      /* a run read a timer: its time shows */
    bool exact_post;            /* in the peripherals after a stretch */
    uint64_t exact_at;          /* time of the event being delivered, or 0 */
    uint16_t watch[8];          /* shared words its loop reads */
    uint32_t watch_cc[8];       /* each one's last read, in core cycles */
    uint32_t timer_read_cc;     /* ... of its last timer read, and */
    uint32_t periph_cc;         /* ... of its last peripheral read */
    uint32_t periph_cc2;        /* ... of the last read of another one */
    uint32_t periph_addr;       /* the register of its last peripheral read */
    uint32_t park_off;          /* clocks into a parked pass of that read */
    uint8_t nwatch;
    bool watch_all;             /* read more than eight: any change wakes it */
    bool read_periph;           /* the run read a peripheral register */
    bool read_periph2;          /* ... and before that another one */
    bool park_events;           /* its own events must wake it */
    struct Coroutine *sched_co; /* the core's run, suspended at accesses */
    uint64_t sched_want;        /* clock of the access it waits to make */
    uint64_t sched_need;        /* ... which waits for every peer past this */
    bool sched_wait;            /* suspended before a shared access */
    bool sched_quit;            /* reset: leave the run and end */
    bool sched_entered;         /* its coroutine is running on some thread */
    /* What peers on other worker threads poll, alone on a cache line. */
    uint64_t sched_pub QEMU_ALIGNED(64);    /* bound << 1 | parked */
    bool in_reset;              /* with boot, dsp_alive's inputs */
    uint32_t boot;              /* a SonicDspBoot */
    /* (clock, core) its run last resumed at */
    uint64_t seen_stamp QEMU_ALIGNED(64);
    QemuSpin mail_lock;         /* sched_pub's parked bit, and the mail */
    SonicDspMail mail[SONIC_DSP_MAIL_DEPTH];    /* peers' wakes and edges */
    uint32_t mail_n;
    bool exact_ev_init;         /* frame count and slots placed on the clock */
    uint64_t exact_goal;        /* clock the current run is to reach */
    uint64_t gate_at;           /* DSP 3: past here only while IRQC is masked */
    int32_t gate_ipl;           /* IRQC's level from IPR_C, or -1 */
    bool gate_held;             /* stopped where IRQC could be taken */
    bool gate_owed;             /* ... before arbitrating there */
    bool gate_late;             /* an edge for after that arbitration */
    uint64_t gate_prev;         /* edges up to here come before it */
    uint64_t gate_late_at;      /* ... and its time */
    bool exact_parked;          /* waiting in an idle poll, no events */
    uint64_t park_pos;          /* where its poll loop was found */
    uint64_t park_until;        /* when a timer event wakes it, or ~0 */
    uint32_t park_period;       /* clocks in one pass of the loop */
    uint32_t irq_key;           /* inputs of the last level update; no migr */
    int8_t irq_level[64];       /* last level sent per vector / 2; -1 unknown */
    SonicDspDma dma[SONIC_DSP_NDMA];
    SonicDspEssi essi[SONIC_DSP_NESSI];
    SonicDspTimer timer[SONIC_DSP_NTIMER];
    uint32_t periph[SONIC_DSP_PERIPH_WORDS];    /* stored-only registers */

    /* dsp-threads: the lock covers all above; peers read t_ns unlocked. */
    QemuThread thread;
    bool thread_live;
    bool parked;                /* waiting on wake; peers ignore its time */
    QemuMutex lock;
    QemuCond wake;
    int lock_waiters;           /* main-loop callers queued for the lock */
    int64_t t_ns;
    uint64_t t_ns_rem;
    uint64_t frame_count;
};

/* Function 1: the primary ATU and its messaging unit. */
struct SonicHDSPATUState {
    /*< private >*/
    PCIDevice parent_obj;
    /*< public >*/
    SonicHDSPState *hub;
    MemoryRegion bar0;
};

typedef struct SonicHDSPDMA {
    uint32_t ccr, csr, dar, ndar, padr, puadr, ladr, bcr, dcr;
} SonicHDSPDMA;

typedef struct SonicHDSPTimer {
    uint32_t trr;
    uint32_t tcr;           /* count as of start_ns */
    uint32_t tmr;
    int64_t start_ns;
} SonicHDSPTimer;

/* Function 0: the bridge unit, and the owner of everything on the board. */
struct SonicHDSPState {
    /*< private >*/
    PCIBridge parent_obj;
    /*< public >*/
    SonicHDSPATUState *atu;
    SonicHDSPDSPState *dsp[SONIC_HDSP_NUM_DSP];

    /* Properties. */
    char *flash_image;
    bool flash_writable;
    bool flash_persist;
    uint64_t dram_size;
    CharFrontend iop_console;
    uint32_t nv_word;
    uint32_t iop_clock;
    uint32_t dsp_clock;
    uint32_t sample_rate;
    char *dsp_engine;           /* interp (default) or jit */
    bool dsp_jit;
    bool essi1_chain;
    OnOffAuto dsp_threads_prop;
    uint64_t dsp_skew_ns;
    bool dsp_sync;
    bool dsp_exact;             /* x-dsp-exact: order shared accesses */
    bool dsp_idle_skip;         /* off: the JIT runs every pass of a poll */
    uint64_t exact_target;      /* clocks every core is to have reached */
    uint32_t dsp_workers;       /* x-dsp-workers: threads running the cores */
    char *worker_map;           /* x-dsp-worker-map */
    uint8_t worker_of[SONIC_HDSP_NUM_DSP];
    struct SonicDspWorker *workers;
    uint32_t order_window;      /* x-dsp-order-window: a checked word's lead */
    uint64_t order_hold_ns;     /* x-dsp-order-hold-ns, test only */
    uint32_t order_slack;       /* x-dsp-order-slack: clocks a peer may trail */
    struct SonicDspOrder *order;    /* per-word order state, with a window */
    uint32_t slice_seq;         /* bumped to start the helpers on a slice */
    uint32_t workers_busy;      /* helpers still in the slice */
    bool workers_quit;
    bool xint_deferred;         /* a helper changed the i960's inputs */
    /* Bumped when a peer lowers a core's bound; waiting cores poll it. */
    uint64_t sched_gen QEMU_ALIGNED(64);
    /* Written at shared writes: off the lines waiting cores poll. */
    uint64_t io_wmax QEMU_ALIGNED(64);  /* stamp of the last changing write */
    uint64_t io_seq;            /* with slack: changing writes, in host order */
    uint64_t dsp_order_slips;   /* accesses found out of core-time order */
    uint64_t dsp_order_checked; /* accesses made without waiting */
    OnOffAuto card_thread_prop QEMU_ALIGNED(64);
    bool card_thread;           /* x-dsp-exact slices run on hdsp-i960 */
    bool dsp_due;               /* a DSP slice for that thread, as iop_due */
    uint64_t card_dsp_slices;   /* DSP slices it ran */
    SonicAda8824State *box;

    /* One host thread per DSP core (sgi-sonic-hdsp-dsp.c). */
    bool dsp_threads;
    bool threads_run;           /* the VM runs: cores may advance */
    bool threads_quit;
    bool main_holds_all;        /* the main loop runs the cores itself */
    uint64_t dsp_inline_cycles; /* core cycles the main loop ran */
    uint32_t dsp_late;          /* slices in a row that ended at the bound */
    uint64_t dsp_bound_fallbacks;   /* slices that ran on, unbounded */
    uint64_t dsp_access_waits;  /* accesses that waited for a core's thread */
    uint64_t dsp_level_updates; /* interrupt level recomputes, all cores */
    uint64_t dsp_word_wakes;    /* ... of them by a write that changed a word */
    uint64_t dsp_park_timer_refused; /* idle exits refused for a timer read */
    uint64_t dsp_parks_all;     /* parks on any change: over 8 words read */
    uint64_t dsp_wakes;         /* x-dsp-exact: parked cores woken */
    uint64_t dsp_parks;         /* x-dsp-exact: pollers parked */
    uint64_t dsp_refills;       /* times the JIT asked for more stretches */
    uint64_t dsp_steps;         /* x-dsp-exact: instructions run one by one */
    uint64_t iop_max_lead_ns;   /* most the i960 got past the slowest core */
    int64_t dsp_horizon;        /* the cores run up to this clock reading */
    VMChangeStateEntry *vmse;
    Error *threads_blocker;

    /* DSP scheduling: one timer runs the four cores and the sample clock. */
    QEMUTimer *dsp_timer;
    int64_t dsp_last_ns;
    int64_t frame_epoch_ns;
    uint64_t frame_count;
    uint64_t dsp_ns_rem;
    int64_t mig_dsp_age, mig_frame_epoch_age;
    /* The four DSPs' shared memory, X and Y at SONIC_DSP_IO_BASE. */
    uint32_t io_ram[SONIC_DSP_IO_WORDS];
    uint8_t io_watch[0x800];    /* x-dsp-exact: cores parked on each word */
    uint64_t io_wlast[0x800];   /* (clock << 2 | core) of its last change */
    uint8_t io_watch_all;       /* cores parked on any change */

    /* dsp-threads: the i960's own thread, which owns card_lock. */
    QemuThread iop_thread;
    bool iop_thread_live;
    OnOffAuto iop_sync_prop;
    bool iop_sync;              /* the slice timer waits for each slice */
    QemuMutex card_lock;        /* before the BQL, then the cores' locks */
    int card_owner;             /* thread id holding card_lock, or 0 */
    unsigned card_depth;
    int card_waiters;
    uint64_t card_bql_drops;    /* lock waits that let the BQL go */
    QemuMutex iop_wake_lock;    /* a leaf: guards the flags below */
    QemuCond iop_wake;
    bool iop_due, iop_kicked, iop_quit, iop_done;
    bool iop_busy;              /* the thread has taken work and not slept */
    QemuCond iop_done_cond;     /* waited on with the BQL */
    bool xint_dirty;            /* a core thread changed the i960's inputs */

    /* The processor. */
    I960State cpu;
    QEMUTimer *iop_timer;
    int64_t iop_last_ns;
    /*
     * Card time is virtual time less card_lag: what a slice could not run
     * within x-card-max-step-ns waits for the next one, i960 and DSPs alike.
     */
    uint64_t card_lag;
    int64_t card_hold_ns;       /* a piece's end, card time stops there */
    uint64_t card_step_ns;
    bool card_defer_access;     /* x-card-defer-access */
    bool card_behind;           /* the card thread's last slice lagged */
    /* While the i960 runs a slice: where it started, for local time. */
    int64_t iop_slice_ns;
    uint64_t iop_slice_cycles;
    int64_t iop_end_ns;             /* the i960's time at its last slice end */
    bool iop_in_slice;
    QemuThread iop_runner;          /* that slice's thread: card lock held */
    bool dma_running;               /* inside dma_run, not saved */
    MemoryRegion dram;
    uint8_t *dram_ptr;
    uint8_t flash[SONIC_HDSP_FLASH_SIZE];
    int flash_fd;

    /* AT29C040A programming model. */
    bool fl_loading;
    bool fl_committing;
    bool fl_protect;
    bool fl_arm_protect;
    bool fl_armed;
    uint8_t fl_seq;
    uint32_t fl_sector;
    uint32_t fl_last;
    uint32_t fl_count;
    uint8_t fl_data[256];
    uint8_t fl_loaded[32];
    int64_t fl_deadline_ns;
    int64_t fl_busy_until_ns;
    bool fl_toggle;

    /* ATU registers that are not in the host-visible configuration space. */
    uint32_t atu_x[(0xb8 - 0x40) / 4];

    /* Messaging unit. */
    uint32_t imr[2], omr[2];
    uint32_t idr, iisr, iimr, odr, oisr, oimr;
    uint32_t mucr, qbar;
    uint32_t qptr[8];               /* IFH IFT IPH IPT OFH OFT OPH OPT */
    uint32_t iar, arsr, awr;
    bool nmi_latched;

    SonicHDSPDMA dma[3];
    uint32_t mc[(0x40) / 4];        /* memory controller 0x1500-0x153f */
    uint32_t lba[2];
    uint32_t reg_1610;
    SonicHDSPTimer timer[2];
    uint32_t i2c[5];                /* ICR ISR ISAR IDBR ICCR */
    uint32_t lmcon[16];
    uint32_t core_mmr[64];          /* bus configuration and breakpoints */

    /* Board glue and byte-wide registers. */
    uint8_t glue_reset;
    uint8_t glue_cmd;
    uint8_t glue_intreq;
    uint8_t glue_enable[2];
    uint8_t glue_080000;
    uint8_t glue_038000;
    uint8_t uart_regs[16];
    uint8_t board_reg;
    uint8_t uart_rx[16];
    uint8_t uart_rx_n;

    /* The I2C EEPROM (24C08 class, 1 KiB) and its transfer state. */
    uint8_t eeprom[1024];
    uint8_t i2c_state;
    uint16_t i2c_ptr;

    /* Host-visible state. */
    uint64_t config_retries;
    /* Virtual-time stamps as ages, for a destination whose clock restarts. */
    int64_t mig_timer_age[2];
    int64_t mig_deadline_left;
    int64_t mig_busy_left;
    bool iop_access;                /* a config cycle from the i960 itself */
    bool irq_level;
};

/* sgi-sonic-hdsp-iop.c */
void sonic_hdsp_iop_realize(SonicHDSPState *h, Error **errp);
void sonic_hdsp_iop_reset(SonicHDSPState *h);
void sonic_hdsp_iop_unrealize(SonicHDSPState *h);
void sonic_hdsp_iop_kick(SonicHDSPState *h);
void sonic_hdsp_iop_catch_up(SonicHDSPState *h);
void sonic_hdsp_iop_thread_start(SonicHDSPState *h);
void sonic_hdsp_iop_thread_stop(SonicHDSPState *h);
void sonic_hdsp_card_slice(SonicHDSPState *h);
bool sonic_hdsp_iop_idle(SonicHDSPState *h);
void sonic_hdsp_card_lock(SonicHDSPState *h);
void sonic_hdsp_card_unlock(SonicHDSPState *h);
bool sonic_hdsp_card_held(SonicHDSPState *h);
bool sonic_hdsp_iop_caller(SonicHDSPState *h);
void sonic_hdsp_xint_changed(SonicHDSPState *h);
bool sonic_hdsp_dram_access(SonicHDSPState *h, uint32_t addr, uint32_t *val,
                            unsigned size, bool write);
int64_t sonic_hdsp_local_ns(SonicHDSPState *h);
int64_t sonic_hdsp_card_ns(SonicHDSPState *h);
int64_t sonic_hdsp_card_step(SonicHDSPState *h, int64_t last, int64_t now);
void sonic_hdsp_dsp_sync(SonicHDSPState *h);
void sonic_hdsp_dsp_wait_present(SonicHDSPState *h, SonicHDSPDSPState *only);
bool sonic_hdsp_dsp_bound(SonicHDSPState *h, int64_t t);
int64_t sonic_hdsp_dsp_lead(SonicHDSPState *h, int64_t t);
SonicHDSPDSPState *sonic_hdsp_dsp_at(SonicHDSPState *h, uint64_t pci_addr);
bool sonic_hdsp_dsp_tx_room(SonicHDSPDSPState *s);
bool sonic_hdsp_dsp_rx_ready(SonicHDSPDSPState *s);
bool sonic_hdsp_iop_state_valid(SonicHDSPState *h);
void sonic_hdsp_iop_pre_save(SonicHDSPState *h);
void sonic_hdsp_iop_post_load(SonicHDSPState *h);
uint32_t sonic_hdsp_local_read(SonicHDSPState *h, uint32_t addr,
                               unsigned size);
void sonic_hdsp_local_write(SonicHDSPState *h, uint32_t addr, uint32_t val,
                            unsigned size);
uint32_t sonic_hdsp_mu_host_read(SonicHDSPState *h, hwaddr off, unsigned size);
void sonic_hdsp_mu_host_write(SonicHDSPState *h, hwaddr off, uint32_t val,
                              unsigned size);
void sonic_hdsp_update_irq(SonicHDSPState *h);
bool sonic_hdsp_dsp_visible(SonicHDSPState *h, unsigned slot);

/* sgi-sonic-hdsp-dsp.c */
bool sonic_hdsp_dsp_realize(SonicHDSPState *h, Error **errp);
void sonic_hdsp_dsp_unrealize(SonicHDSPState *h);
void sonic_hdsp_dsp_board_reset(SonicHDSPState *h);
void sonic_hdsp_dsp_pre_save(SonicHDSPState *h);
void sonic_hdsp_dsp_post_load(SonicHDSPState *h);
void sonic_hdsp_dsp_reset_line(SonicHDSPState *h, unsigned n, bool held);
void sonic_hdsp_dsp_slice_run(SonicHDSPState *h);

/* sgi-sonic-hdsp.c */
bool sonic_hdsp_retry(SonicHDSPState *h);
uint32_t sonic_hdsp_secondary_config_read(SonicHDSPState *h, uint32_t addr,
                                          unsigned byte, unsigned len);
void sonic_hdsp_secondary_config_write(SonicHDSPState *h, uint32_t addr,
                                       unsigned byte, unsigned len,
                                       uint32_t val);

#endif /* HW_MISC_SGI_SONIC_HDSP_H */
