/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI Odyssey (VPro) graphics board on an XIO slot: a shell around the
 * shared VPro engine (sgi-odyssey). See hw/misc/sgi-odyssey.c.
 */
#ifndef HW_MISC_SGI_ODYSSEY_H
#define HW_MISC_SGI_ODYSSEY_H

#include "qemu/thread.h"
#include "hw/display/sgi/pixel-dma.h"
#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi-gpu.h"
#include "hw/mips/sgi/xio-board.h"
#include "migration/misc.h"
#include "system/memory.h"
#include "qom/object.h"
#include "ui/console.h"

/* The engine's types are in the Rust crate's headers, which only the shell includes. */
struct IrisEngine;
struct IrisEngineRun;
struct SGIEngineHostCtx;
struct SgiGpu;
struct SgiGpuEngineLend;
struct SgiGpuLend;

#define TYPE_SGI_ODYSSEY "sgi-odyssey"
OBJECT_DECLARE_TYPE(SGIOdysseyState, SGIOdysseyClass, SGI_ODYSSEY)

struct SGIOdysseyState {
    SGIXioBoardState parent_obj;

    /* The aperture, and the two command-FIFO pages whose stores are posted. */
    MemoryRegion regs;
    MemoryRegion fifo_page[2];
    /* The crosstalk fabric the board's interrupt packets travel. */
    MemoryRegion *fabric;
    AddressSpace fabric_as;
    /* Master node receiving credits for counted processor stores. */
    Object *pi;

    /* Properties. */
    uint32_t revision;
    uint32_t memory_size;       /* megabytes */
    uint32_t memory_banks;
    uint32_t cas_latency;
    uint32_t backend_version;   /* bits 2:0 of 0x23380c */
    char *product;
    uint64_t nic_serial;
    char *nic_record;
    bool gpu_enabled;           /* x-gpu: the engine draws on a host GPU */
    bool posted_fifo;           /* the FIFO pages' stores are posted */
    bool engine_inline;         /* x-engine-inline: no engine threads */

    /* The engine, and the board memory the shell owns and lends it. */
    struct IrisEngine *engine;
    struct SGIEngineHostCtx *host;
    MemoryRegion vram;
    struct IrisEngineRun *runs;
    size_t runs_cap;
    QEMUBH *bh;
    QEMUTimer *pump_timer;
    VMChangeStateEntry *vm_state;
    NotifierWithReturn migration;
    bool in_pump;
    bool fault_reported;
    /* The last MMIO access's number, for tagging DMA reads in a trace. */
    uint64_t trace_sequence;

    /* The scan-out: the engine's composed frame, handed to SGIScanout. */
    SGIScanout scanout;
    uint32_t *frame;
    size_t frame_cap;           /* pixels */
    uint32_t frame_width, frame_height;
    bool frame_dirty;           /* the CPU frame is stale */
    /* Which lines: every one, or the runs the engine named (first, end). */
    bool damage_all;
    unsigned damage_runs;
    uint32_t damage[8][2];
    /* The timing the engine last gave head 0, if it holds one. */
    SGIVideoTiming head_timing;
    int64_t head_epoch;
    uint64_t head_generation;
    bool head_timed;
    uint32_t *wide_frame;       /* the 10-bit frame a tap asked for */
    size_t wide_cap;            /* pixels */
    bool wide_stale;            /* the CPU frame changed since the wide one */
    uint64_t wide_frames;       /* wide scan-outs (x-test-wide-frames) */
    /* Under x-gpu, the GPU-composed frame lent to viewers that import it. */
    struct SgiGpu *gpu;
    struct SgiGpuEngineLend *engine_lend;
    struct SgiGpuLend *lend;
    SgiGpuRelease release;
    bool lend_dirty;            /* the lent frame is stale */
    bool lend_busy;             /* the engine had work after the last compose */
    bool lend_resize;           /* a compose found the engine at another size */
    uint64_t lend_gen;          /* its frame_generation at that compose */
    bool lend_verify;           /* SGI_GPU_SCANOUT_VERIFY: CPU frame too */
    uint64_t cpu_frames;        /* CPU scan-outs (x-test-cpu-frames) */
    struct OdysseyReadback *readback; /* a frame being read back, until done */
    struct OdysseyCompose *compose; /* a CPU frame on a pool thread */
    /* The CPU compose's own reader; one compose at a time uses it. */
    struct IrisVproComposer *composer;
    bool composed_busy;         /* the board was drawing at the last compose */
    bool mem_moved;             /* the board wrote its memory since */
    QEMUTimer *busy_timer;      /* watches a picture composed mid-draw */
    bool busy_on;               /* x-test-busy-timing */
    uint64_t busy_base, busy_acc; /* the engine's busy ns at on; summed */

    /* The engine's state, held between pre_save and the stream. */
    uint8_t *saved_state;
    uint32_t saved_len;
    uint32_t engine_version;

    /* Events the engine has raised, and what a waiting access sleeps on. */
    unsigned progress;
    QemuCond wake;
    QemuMutex engine_lock;      /* around every engine call, after the BQL */
    QEMUBH *change_bh;          /* marks the picture for a store with no BQL */
    bool change_pending;

    /* Host-only qtest state. */
    uint8_t test_counted_stores;
    uint64_t test_fast_stores;  /* FIFO words queued without the BQL */
    uint64_t test_slow_stores;  /* FIFO words that took the BQL */
    uint64_t test_fast_polls;   /* status reads answered without the BQL */
    uint64_t test_refused;      /* accesses the engine refused or faulted */
    uint32_t test_pixel_x, test_pixel_y;
    uint64_t test_busy_polls;   /* busy timer firings */
    uint32_t test_compose_delay_ms; /* a compose waits this long to scan */
    uint8_t test_mark_in_compose;   /* the next compose is marked meanwhile */
    uint8_t test_compose_fault;     /* the next compose finds the engine gone */
    uint64_t test_board_writes; /* dirty runs the engine reported */
    /* The cursor position last reported to the shared-memory display. */
    int32_t cursor_x, cursor_y;
    uint64_t test_last_interrupt_addr;
    uint64_t test_last_interrupt_value;
};

struct SGIOdysseyClass {
    SGIXioBoardClass parent_class;

    DeviceRealize parent_realize;
    DeviceUnrealize parent_unrealize;
};

/*
 * Publish one aligned big-endian completion scalar to direct writable RAM
 * under the BQL. The scalar must fit entirely in the initial translated
 * memory section. Earlier payload stores precede this release store.
 * Returns 0, or SGI_FAIL_BOUNDS for address alignment/range errors,
 * SGI_FAIL_BUS for composition or mapping failures. Every failure leaves
 * guest memory intact.
 */
int sgi_odyssey_publish_be16(const SGIDMABus *bus, uint64_t addr,
                             uint16_t value);
int sgi_odyssey_publish_be32(const SGIDMABus *bus, uint64_t addr,
                             uint32_t value);

#endif /* HW_MISC_SGI_ODYSSEY_H */
