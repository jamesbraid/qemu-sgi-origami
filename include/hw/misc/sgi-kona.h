/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA (InfiniteReality) graphics pipe on an XIO slot: a shell around
 * the shared KONA engine (sgi-kona). See hw/misc/sgi-kona.c.
 */
#ifndef HW_MISC_SGI_KONA_H
#define HW_MISC_SGI_KONA_H

#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi-gpu.h"
#include "hw/mips/sgi/xio-board.h"
#include "system/memory.h"
#include "qemu/thread.h"
#include "qom/object.h"
#include "ui/console.h"

/* The engine's types are in the Rust crate's headers, used by the shell. */
struct IrisEngine;
struct SGIEngineHostCtx;

#define TYPE_SGI_KONA "sgi-kona"
OBJECT_DECLARE_TYPE(SGIKonaState, SGIKonaClass, SGI_KONA)

/* The Hubs that can send a store: the engine returns credits by number. */
#define SGI_KONA_SOURCES 64

/* One head for each running channel: the display board's eight, at most. */
#define SGI_KONA_HEADS 8

struct SGIKonaGvoState;

/* A range the pipe programmed in its flash, waiting for the big lock. */
typedef struct KonaFlashWrite {
    QSIMPLEQ_ENTRY(KonaFlashWrite) next;
    uint32_t offset;
    size_t len;
    uint8_t data[];
} KonaFlashWrite;

/* One scan-out head: the engine's picture of one running channel. */
typedef struct SGIKonaHead {
    SGIKonaState *kona;
    unsigned index;             /* the engine's head number */
    bool live;
    SGIScanout scanout;
    uint32_t *frame;
    size_t frame_cap;           /* pixels */
    uint32_t frame_width, frame_height;
    /* The timing the engine last gave the head, if it holds one. */
    SGIVideoTiming timing;
    uint64_t generation;
    bool timed;
    uint32_t *wide_frame;       /* the 10-bit frame a tap asked for */
    size_t wide_cap;            /* pixels */
    bool wide_stale;            /* the CPU frame changed since the wide one */
    bool wide_fresh;            /* a compose off the main loop made it */
    struct KonaCompose *compose; /* that compose, until its done has run */
    uint32_t late_first, late_end; /* rows marked while it was out */
} SGIKonaHead;

struct SGIKonaState {
    SGIXioBoardState parent_obj;

    /* One widget's worth of crosstalk address space. */
    MemoryRegion regs;
    /* The crosstalk fabric the board's DMA and interrupt packets travel. */
    MemoryRegion *fabric;
    AddressSpace fabric_as;
    /* The node whose processor interfaces count a qtest's credits. */
    Object *pi;

    /* Properties. */
    uint32_t fabric_hub_widget;
    uint32_t probe_value;
    uint32_t pool_threads;
    uint32_t pool_tile;
    uint8_t identity_index;
    uint8_t shared_identity_index;
    uint64_t geometry_serial;
    bool ktown2;
    bool gpu_enabled;           /* x-gpu: the engine draws on a host GPU */
    bool engine_inline;         /* x-engine-inline: no worker thread */
    char *product;
    char *geometry;
    char *rm_type;
    char *display;
    char *pixel_depth;
    char *record;
    char *board_part;
    strList *other_identity_parts;
    uint32_t rm_count;
    uint32_t managed_width, managed_height;
    uint32_t texture_mb;
    uint32_t channels;
    BlockBackend *flash_blk;
    uint8_t *flash;             /* the image read from the drive, until realize ends */
    bool flash_sync_failed;
    QemuMutex flash_lock;       /* the worker queues, the big lock writes */
    QSIMPLEQ_HEAD(, KonaFlashWrite) flash_queue;

    /* The engine. */
    struct IrisEngine *engine;
    struct SGIEngineHostCtx *host;
    /* The engine host's RAM callbacks, wrapped to add the widget. */
    int (*host_ram_read)(void *user, uint64_t addr, uint8_t *buf, size_t len,
                         uint32_t swap);
    int (*host_ram_write)(void *user, uint64_t addr, const uint8_t *buf,
                          size_t len, uint32_t swap);
    QEMUBH *bh;
    VMChangeStateEntry *vm_state;
    bool in_pump;
    bool fault_reported;
    unsigned progress;          /* events from the engine, for the stall limit */
    QemuCond wake;
    /* The widget the engine's DMA goes to, from the widget control register. */
    uint32_t dma_widget;        /* the worker reads it: qatomic */
    /* The nodes that sent stores, by the number the engine echoes. */
    Object *sources[SGI_KONA_SOURCES];
    bool unlinked_logged;
    bool sources_full_logged;
    /* The last MMIO access's number, for tagging DMA reads in a trace. */
    uint64_t trace_sequence;

    /* The scan-out: a head for each channel of the display board. */
    SGIKonaHead heads[SGI_KONA_HEADS];
    unsigned live_heads;
    bool stored;                /* a store since the last retrace */
    /* Under x-gpu, head 0's GPU-composed frame lent to viewers that import it. */
    struct SgiGpu *gpu;
    struct SgiGpuEngineLend *engine_lend;
    struct SgiGpuLend *lend;
    SgiGpuRelease release;
    bool lend_dirty;            /* the lent frame is stale */
    bool lend_busy;             /* the engine had work after the last compose */
    bool lend_resize;           /* a compose found the engine at another size */
    bool lend_verify;           /* SGI_GPU_SCANOUT_VERIFY: CPU frame too */
    uint64_t lend_gen;          /* its frame_generation at that compose */
    uint64_t cpu_frames;        /* CPU scan-outs (x-test-cpu-frames) */
    uint64_t wide_frames;       /* wide scan-outs (x-test-wide-frames) */
    uint64_t test_composed_rows;
    uint32_t test_compose_delay_ms;
    uint32_t test_compose_reads;  /* composes past their read: qatomic */

    /* The GVO board of a display=dg5-2-gvo pipe, and the tap on its head. */
    struct SGIKonaGvoState *gvo;
    /* The TVO board of a display=dg5-2-tvo pipe: no head of its own. */
    struct SGIKonaTvoState *tvo;
    char *video_sink;
    Notifier ready;             /* machine ready: the sink is looked up */
    bool ready_armed;
    SGIScanoutTap gvo_tap;
    int gvo_tap_head;           /* the head the tap is on, or -1 */

    /* The engine's state, held between pre_save and the stream. */
    uint8_t *saved_state;
    uint32_t saved_len;
    uint32_t engine_version;
    /* The nodes behind the engine's credit sources, as their object paths. */
    uint8_t *saved_sources;
    uint32_t saved_sources_len;

    /* Host-only qtest state. */
    uint8_t test_counted_stores;
    uint32_t test_pixel_x, test_pixel_y;
    uint64_t test_last_interrupt_addr;
    uint64_t test_last_interrupt_value;
};

struct SGIKonaClass {
    SGIXioBoardClass parent_class;

    DeviceRealize parent_realize;
    DeviceUnrealize parent_unrealize;
};

#endif /* HW_MISC_SGI_KONA_H */
