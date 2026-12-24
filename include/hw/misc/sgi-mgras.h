/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI IMPACT (MGRAS) graphics board on an XIO slot: a shell around the
 * shared MGRAS engine (sgi-mgras). See hw/misc/sgi-mgras.c.
 */
#ifndef HW_MISC_SGI_MGRAS_H
#define HW_MISC_SGI_MGRAS_H

#include "hw/1wire/onewire.h"
#include "hw/core/resettable.h"
#include "hw/mips/sgi/xio-board.h"
#include "hw/misc/sgi-xio-widget.h"
#include "system/memory.h"
#include "qom/object.h"
#include "qemu/units.h"
#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi-gpu.h"

/*
 * The engine's types are in the Rust crate's headers, which only the shell
 * includes.
 */
struct IrisEngine;
struct SGIEngineHostCtx;

#define TYPE_SGI_MGRAS "sgi-mgras"
OBJECT_DECLARE_TYPE(SGIMgrasState, SGIMgrasClass, SGI_MGRAS)

#define SGI_MGRAS_MMIO_SIZE (2 * MiB)

/*
 * The option window a video option board answers in: an ID byte at 0x070008
 * and four 0x400-byte blocks at 0x072800, 0x073000, 0x073400 and 0x073800,
 * byte access only.
 */
#define SGI_MGRAS_OPTION_ID 0x070008
#define SGI_MGRAS_OPTION_BLOCK_SIZE 0x400

static inline bool sgi_mgras_option_window_claims(hwaddr addr)
{
    return addr == SGI_MGRAS_OPTION_ID ||
           (addr >= 0x072800 &&
            addr < 0x072800 + SGI_MGRAS_OPTION_BLOCK_SIZE) ||
           (addr >= 0x073000 &&
            addr < 0x073000 + 3 * SGI_MGRAS_OPTION_BLOCK_SIZE);
}

typedef struct SGIMgrasOptionWindowOps {
    uint8_t (*read)(void *opaque, hwaddr addr);
    void (*write)(void *opaque, hwaddr addr, uint8_t value);
    /* Optional: the head is about to be cleaned up. */
    void (*head_gone)(void *opaque);
} SGIMgrasOptionWindowOps;

/* GE11 program words a download slot holds: 59392 lines of three. */
#define SGI_MGRAS_GE_WORDS (59392 * 3)
/* Registers the front keeps and gives back: see mgras_plain_slot(). */
#define SGI_MGRAS_PLAIN_WORDS 90

/* One XIO IMPACT variant: what its identity reads answer, and its engine. */
typedef struct SGIMgrasBoard {
    const char *name;           /* the "product" property value */
    uint8_t ge_count;
    uint8_t re_count;
    uint8_t tram_count;         /* per raster path, as gfxinfo prints it */
    /* The screen the board shows before the guest programs the VC3. */
    uint16_t width;
    uint16_t height;
    uint8_t version1;           /* 0x072488 bits 31:24 */
    uint8_t version0;           /* 0x072408 bits 31:24 */
    uint8_t hq_revision;        /* 0x000000 bits 31:28 */
    uint8_t ge_revision;        /* 0x028004 bits 7:0, before any HQ query */
    uint8_t re4_revision;       /* 0x02c578 bits 7:4 */
    uint8_t pp1_revision;       /* captured; the engine reports 1 for all */
    uint8_t cmap_revision;      /* 0x071308 and 0x071708 bits 2:0 */
    uint8_t ra_revision;        /* 0x071708 bits 6:4 */
    bool video_option;          /* 0x071708 bit 7 clear */
    /* The serial-number chip's board record: name, part and revision. */
    const char *record_name;
    const char *record_part;
    const char *record_revision;
} SGIMgrasBoard;

struct SGIMgrasClass {
    SGIXioBoardClass parent_class;
    ResettablePhases parent_phases;
    DeviceUnrealize parent_unrealize;
};

struct SGIMgrasState {
    SGIXioBoardState parent_obj;
    MemoryRegion regs;
    MemoryRegion command_page;  /* the 4 KiB page of 0x120400, in regs */
    MemoryRegion *fabric;
    AddressSpace fabric_as;
    /* Bytes per DMA page-list entry, 8 or 4, chosen by the machine. */
    uint8_t page_list_entry_bytes;
    /* The master node's graphics credits (sgi-pi-gfx). */
    Object *pi;
    bool pi_unlinked_logged;
    void (*pi_return_credits)(Object *node, unsigned int widget,
                              uint32_t credits);
    unsigned int pi_widget;
    /* The board's serial-number chip behind the MicroLAN register. */
    OneWireBus *nic_bus;
    bool board_record;
    char *board_record_barcode;
    uint64_t board_record_serial;
    uint32_t revision;
    uint32_t part;
    uint32_t manufacturer;
    char *product;
    const SGIMgrasBoard *board;
    /* The option board on the option window, if any; set by its realize. */
    const SGIMgrasOptionWindowOps *option_window_ops;
    void *option_window_opaque;

    /* The engine, and what the shell runs it with. */
    struct IrisEngine *engine;
    struct SGIEngineHostCtx *host;
    struct SGIEngineHostCtx *host_fabric;   /* the same, on the fabric */
    int (*host_ram_read)(void *user, uint64_t addr, uint8_t *buf, size_t len,
                         uint32_t swap);
    int (*host_ram_write)(void *user, uint64_t addr, const uint8_t *buf,
                          size_t len, uint32_t swap);
    QEMUBH *bh;
    VMChangeStateEntry *vm_state;
    bool engine_inline;         /* x-engine-inline: no engine threads */
    bool lockless_plain;        /* x-lockless-plain: plain words, no BQL */
    bool posted_command;        /* x-posted-command: posted command stores */
    bool gpu_enabled;           /* x-gpu: the engine draws on a host GPU */
    bool test_option_window;    /* x-test-option-window */
    uint8_t test_option[16];
    SGIOverlayProvider test_overlay; /* x-test-option-window */
    bool in_pump;
    bool fault_reported;
    unsigned progress;          /* the engine's notifications, for a stall */
    QemuCond wake;
    QemuMutex engine_lock;      /* around every engine call, after the BQL */
    bool irq_level;             /* the engine's general line, last seen */
    uint32_t engine_version;
    uint32_t saved_len;
    uint8_t *saved_state;

    /* The HQ4 front. */
    uint32_t control;
    uint32_t int_dest_upper;
    uint32_t int_dest_lower;
    uint32_t context_word;
    bool context_word_written;
    uint32_t entry;
    uint32_t pending;
    uint32_t status_extra;
    uint32_t irq_mask;
    uint32_t hq_enable;
    uint32_t hq_vector_dest_upper;
    uint32_t hq_vector_dest_lower;
    uint32_t hq_vectors;
    uint32_t plain[SGI_MGRAS_PLAIN_WORDS];
    uint64_t mapping;
    uint32_t flag_shadow;
    uint32_t nic_control;
    uint32_t error;
    uint32_t error_addr;
    uint32_t error_width;
    bool entry_selected;
    uint32_t protocol;
    bool first_ack;
    bool second_ack;
    uint32_t context_words;
    bool ready;
    bool cfifo_open;            /* ready, not mid-switch; atomic */
    /* HQ flag 16 as last seen, to latch its source once. */
    bool dma_done;
    bool lowater_asserted;
    bool general_asserted;
    bool error_asserted;
    bool retrace_no_dest_logged;
    /* GE11 program download slots 0 and 1, kept without interpretation. */
    uint32_t *ge[2];
    uint32_t ge_write_ptr[2];
    uint32_t ge_read_ptr[2];
    uint32_t ge_words[2];
    uint32_t ge_active_slot;
    bool ge_read_odd[2];
    bool ge_load_mode[2];
    uint64_t retraces;
    uint64_t trace_sequence;
    uint64_t swaps_dropped_seen;
    uint64_t swaps_seen;        /* swap events drained, for qom-get */

    /* The picture the engine composes, and how the shell paces it. */
    SGIScanout scanout;
    int width;
    int height;
    uint32_t *frame;
    size_t frame_cap;
    bool composing;             /* a compose runs with the big lock dropped */
    bool recompose;             /* a row was marked in it: again after */
    bool redo;                  /* so the bottom half marks them all */
    struct MgrasCompose *compose; /* a compose on a pool thread, until done */
    /* Under x-gpu, the GPU-composed frame lent to viewers that import it. */
    struct SgiGpu *gpu;
    struct SgiGpuEngineLend *engine_lend;
    struct SgiGpuLend *lend;
    SgiGpuRelease release;
    bool lend_resize;           /* a compose found the engine at another size */
    uint64_t cpu_frames;        /* CPU scan-outs (x-test-cpu-frames) */
    uint64_t timing_clocks;     /* the frame last given the scan-out */
    uint32_t timing_hz;
    bool engine_timing_valid;   /* the engine's frame as last seen */
    uint64_t engine_timing_clocks;
    uint32_t engine_timing_hz;
    uint32_t engine_timing_lines;

    /* Host-only qtest introspection. Not guest state and not migrated. */
    uint64_t test_last_interrupt_addr;
    uint64_t test_last_interrupt_value;
    uint32_t test_pixel_x;
    uint32_t test_pixel_y;
    uint64_t test_composed_rows;
    bool test_mark_in_compose;
    bool test_mark_after_wait;
    uint32_t test_compose_delay_ms; /* x-test-compose-delay-ms: slow compose */
    bool test_hold_bh;          /* x-test-hold-bh: no pump from the BH */
    uint64_t test_fast_polls;   /* polls answered without the BQL */
    uint64_t test_fast_plain;   /* plain and identity words, no BQL */
    uint64_t test_fast_stores;  /* command words staged without the BQL */
    uint64_t test_slow_stores;  /* command words that took the BQL */
    uint64_t test_slow_accesses; /* accesses at any offset that took the BQL */
    uint64_t test_bh_runs;      /* runs of the bottom half */
    uint32_t test_queue_ops;    /* x-test-queue-ops: engine queue limit */
    uint64_t test_refused;      /* calls the engine refused: lock missing */
};

/* Whether `name` is a board the "product" property accepts. */
bool sgi_mgras_board_known(const char *name);

/* False if another board already holds the window. */
bool sgi_mgras_attach_option_window(SGIMgrasState *s,
                                    const SGIMgrasOptionWindowOps *ops,
                                    void *opaque);
void sgi_mgras_detach_option_window(SGIMgrasState *s, void *opaque);
/* Head 0's scan-out for a video board's overlay; NULL until it is realized. */
SGIScanout *sgi_mgras_scanout(SGIMgrasState *s);

#endif
