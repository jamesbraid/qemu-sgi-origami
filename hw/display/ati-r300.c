/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * ATI R300 (FireGL X1), R350 (FireGL X2) and R420 (FireGL X3-256) PCI
 * graphics function: the shell around the ati-r300 engine (rust/ati-r300).
 * The shell owns the PCI identity, the three BARs, the option ROM, the
 * interrupt line and the consoles; the engine owns the command processor,
 * the register state, the shaders and the draw path. The facts are in
 * docs/system/mips/sgi/hardware/ati-r300.rst.
 *
 * A second type, ati-r300-secondary, is the card's function 1 (device 4e67):
 * identity only, plus the two empty BARs a Prism's R420 shows.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_ids.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "migration/blocker.h"
#include "migration/client-options.h"
#include "migration/misc.h"
#include "migration/postcopy-ram.h"
#include "migration/vmstate.h"
#include "system/physmem.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "ui/console.h"
#include "ui/vgafont.h"
#include "qom/object.h"
#include "hw/display/sgi/engine-host.h"
#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi-gpu-engine.h"
#include "ati_r300.h"
#include "vga_int.h"

#define TYPE_ATI_R300 "ati-r300"
#define TYPE_ATI_R300_SECONDARY "ati-r300-secondary"
typedef struct ATIR300State ATIR300State;
DECLARE_INSTANCE_CHECKER(ATIR300State, ATI_R300, TYPE_ATI_R300)

#define ATI_VENDOR_ID           0x1002
#define ATI_DEVICE_R300         0x4e47  /* FireGL X1 */
#define ATI_DEVICE_R350         0x4e4b  /* FireGL X2 */
#define ATI_DEVICE_SECONDARY    0x4e67  /* FireGL X1 (Secondary) */
#define ATI_DEVICE_R350_SECONDARY 0x4e6b /* FireGL X2 (Secondary) */
#define ATI_DEVICE_R420         0x4a4d  /* FireGL X3 */
#define ATI_DEVICE_R420_SECONDARY 0x4a6d /* FireGL X3 (Secondary) */
#define ATI_R420_REVISION       0x80
/* A Prism's R420 shows these for function 1; what they are for is unknown. */
#define R420_SECONDARY_BAR0     (128 * MiB)
#define R420_SECONDARY_BAR1     (64 * KiB)

#define R300_REG_SIZE           0x10000     /* BAR 2: the register window */
#define R300_IO_SIZE            0x100       /* BAR 1 */
#define R300_HEADS              2
#define R300_SLICE_NS           (2 * SCALE_MS)
#define R300_STILL_FRAMES       8   /* longest wait between looks */
#define R300_QUIESCE_NS         (10 * NANOSECONDS_PER_SECOND)
/* An access that waits this long for the engine stops the machine. */
#define R300_RETRIES            5000
#define R300_DAC_CNTL           0x58
#define R300_DAC_8BIT_EN        (1u << 8)
#define R300_DAC_VGA_ADR_EN     (1u << 13)
#define R300_TIMING_REG(a) \
    ((a) == 0x5c || (a) == 0x210 || (a) == 0x214 || (a) == 0x224 || \
     (a) == 0x310 || (a) == 0x314 || (a) == 0x324 || (a) == 0x3fc)
/* Writes that start, stop or time a vertical-blank event need the clock. */
#define R300_VBLANK_REG(a) \
    ((a) == 0x40 || (a) == 0x50 || (a) == 0x208 || (a) == 0x224 || \
     (a) == 0x308 || (a) == 0x324 || (a) == 0x3f8)
#define R300_MM_DATA            0x4
#define R300_PALETTE_INDEX      0xb0
#define R300_PALETTE_DATA       0xb4

#define R300_SURFACES 8

/* The AGP capability: 3.0, 8x and 4x, fast writes, SBA, 256 requests. */
#define R300_AGP_CAP            0x58
#define R300_AGP_CAP_SIZE       0x0c
/* The register that reads the status dword at its R420 address. */
#define R300_AGP_STATUS_MIRROR  0xf5c
#define R300_AGP_VERSION_3_0    0x30
#define R300_AGP_STATUS         0xff00021b
/* A Prism's card keeps 0x7d006302 of the 0x7d006322 the PROM writes. */
#define R300_AGP_COMMAND_WMASK  0xff00ff17

/* What both functions of a Prism's R420 have in common. */
#define R420_PM_CAP             0x50
#define R420_SUBSYSTEM          0x4a4d
#define R420_SECONDARY_SUBSYSTEM 0x4a4c
#define R420_SUBSYSTEM_COPY     0x4c    /* function 0 only */
#define R420_MIN_GNT            8

/* A trapped part of BAR 0 and the offset it starts at. */
typedef struct R300Trap {
    ATIR300State *owner;
    hwaddr base;
} R300Trap;

typedef struct R300Head {
    ATIR300State *owner;
    unsigned index;
    SGIScanout sc;
    uint32_t *pic;          /* what the head shows: w x h of 0x00RRGGBB */
    uint32_t *next;         /* the engine's newest picture */
    size_t cap;             /* words in each of pic and next */
    uint32_t w, h;
    uint32_t clock_hz;
    uint64_t frame_clocks;
    void (*done)(void *done_opaque);    /* a console update awaits a collect */
    void *done_opaque;
    unsigned look_every;    /* retraces between display-shm samples */
    unsigned unlooked;      /* retraces since the last one asked for */
} R300Head;

struct ATIR300State {
    PCIDevice parent_obj;

    MemoryRegion vram;      /* the board memory, lent to the engine */
    MemoryRegion fb;        /* BAR 0: the CPU's view of it */
    MemoryRegion fb_ram;    /* the board memory, where no surface says more */
    MemoryRegion fb_trap[R300_SURFACES];    /* the macro-tiled surfaces */
    R300Trap trap[R300_SURFACES];
    uint64_t fb_span[2 * R300_SURFACES];    /* what fb_trap covers now */
    MemoryRegion fb_own;    /* what GPU draws have made stale, over fb_trap */
    R300Trap own;
    uint64_t own_span[2];   /* what fb_own covers now */
    MemoryRegion regs;      /* BAR 2 */
    MemoryRegion io;        /* BAR 1 */
    char *product;
    char *monitor;
    uint32_t vram_mib;
    bool gpu_enabled;
    bool agp;
    bool vga_posted;
    bool secondary_function;
    SgiGpu *gpu;
    SgiGpuRelease release;

    IrisEngine *engine;
    SGIEngineHostCtx *host;
    QEMUBH *bh;
    QEMUBH *collect_bh;     /* unguarded: the collect drops the big lock */
    QEMUTimer *collect_timer;   /* qtest only: delays collect_bh */
    QEMUTimer *vblank;      /* the heads' next first blank line */
    QEMUBH *mode_bh;        /* a running CRTC whose head has no mode yet */
    IrisEngineRun *runs;
    size_t runs_cap;
    VMChangeStateEntry *vm_state;
    bool in_pump;
    bool collect_gate;      /* a doorbell holds the engine until a collect */
    bool collect_pending;   /* collect_bh has yet to collect and release */
    uint64_t collect_gen;   /* doorbells seen */
    uint64_t collects;
    uint64_t test_dirty_pages;  /* qtest only: pages the collects found dirty */
    bool test_collect_gate;
    uint64_t test_collect_delay_ns;
    bool test_gpu;
    bool fault_reported;
    Error *fault_blocker;   /* set while a fault leaves board memory torn */
    NotifierWithReturn migration;
    NotifierWithReturn postcopy;
    uint32_t io_index;
    uint32_t device_id;
    R300Head head[R300_HEADS];
    VGACommonState vga;     /* legacy VGA; shares head 0's console */
    MemoryRegion vga_legacy, vga_mem, vga_io, vga_io_lo, vga_io_hi;
    uint32_t dac_shadow[256];   /* the VGA palette as last given to the chip */
    bool dac_shadow_valid;

    uint32_t engine_version;
    uint32_t saved_len;
    uint8_t *saved_state;
};

static void r300_fb_remap(ATIR300State *s);
static void r300_own_remap(ATIR300State *s);
static void r300_compose(R300Head *h);

/* A faulted GPU leaves board memory incomplete, so nothing may save it. */
static void r300_block_migration(ATIR300State *s)
{
    Error *err = NULL;

    if (!s->gpu_enabled || s->fault_blocker) {
        return;
    }
    error_setg(&s->fault_blocker,
               "ati-r300: the GPU faulted; board memory is incomplete");
    /* A migration already running cannot be blocked: its pre_save fails. */
    if (migrate_add_blocker(&s->fault_blocker, &err) < 0) {
        error_report_err(err);
    }
}

static void r300_fault(ATIR300State *s, const char *why)
{
    if (s->fault_reported) {
        return;
    }
    s->fault_reported = true;
    r300_block_migration(s);
    error_report("ati-r300: %s; stopping the machine", why);
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

static void r300_check_fault(ATIR300State *s)
{
    const char *why = iris_engine_fault(s->engine);

    if (why) {
        r300_fault(s, why);
    }
}

static void r300_update_irq(ATIR300State *s)
{
    pci_set_irq(&s->parent_obj, iris_engine_irq_levels(s->engine) & 1);
}

static void r300_drain(ATIR300State *s)
{
    IrisEngineEvent ev[32];
    size_t n;

    while ((n = iris_engine_drain_events(s->engine, ev, ARRAY_SIZE(ev)))) {
        for (size_t i = 0; i < n; i++) {
            const IrisEngineEvent *e = &ev[i];

            switch (e->kind) {
            case IRIS_ENGINE_EVENT_BUS_FAULT:
                qemu_log_mask(LOG_GUEST_ERROR, "ati-r300: DMA %s at "
                              "0x%" PRIx64 " reached no memory\n",
                              e->data.bus_fault.write ? "write" : "read",
                              e->data.bus_fault.addr);
                break;
            case IRIS_ENGINE_EVENT_NOTE:
                qemu_log_mask(LOG_GUEST_ERROR | LOG_UNIMP, "ati-r300: %s\n",
                              e->data.text);
                break;
            case IRIS_ENGINE_EVENT_DEVICE_FAULT:
            case IRIS_ENGINE_EVENT_GPU_LOST:
                r300_fault(s, e->data.text);
                break;
            default:
                break;
            }
        }
    }
}

/* Never in an MMIO handler or a guarded bottom half: the sync drops the BQL. */
static void r300_collect(ATIR300State *s)
{
    uint64_t size = memory_region_size(&s->vram);
    DirtyBitmapSnapshot *snap =
        memory_region_snapshot_and_clear_dirty(&s->vram, 0, size,
                                               DIRTY_MEMORY_VGA);

    for (uint64_t at = 0, run = 0; at <= size; at += 4 * KiB) {
        if (at < size &&
            memory_region_snapshot_get_dirty(&s->vram, snap, at, 1)) {
            run += 4 * KiB;
            s->test_dirty_pages++;
        } else if (run) {
            ati_r300_guest_stores(s->engine, at - run, run);
            run = 0;
        }
    }
    g_free(snap);
    s->collects++;
}

static bool r300_update_waits(ATIR300State *s)
{
    for (unsigned i = 0; i < R300_HEADS; i++) {
        if (s->head[i].done) {
            return true;
        }
    }
    return false;
}

/* Every store made before these updates is in: compose and finish them. */
static void r300_updates_done(ATIR300State *s)
{
    for (unsigned i = 0; i < R300_HEADS; i++) {
        R300Head *h = &s->head[i];
        void (*done)(void *) = h->done;

        if (done) {
            h->done = NULL;
            r300_compose(h);
            done(h->done_opaque);
        }
    }
}

/* The collect bottom half: collect, release the engine, then let it run. */
static void r300_collect_bh(void *opaque)
{
    ATIR300State *s = opaque;
    uint64_t gen = s->collect_gen;

    if (!s->engine || (!s->collect_pending && !r300_update_waits(s))) {
        return;
    }
    r300_collect(s);
    if (gen != s->collect_gen) {
        /* A doorbell or a new trap came during the sync: it has its own. */
        return;
    }
    s->collect_pending = false;
    ati_r300_release(s->engine);
    qemu_bh_schedule(s->bh);
    r300_updates_done(s);
}

static void r300_collect_timer(void *opaque)
{
    ATIR300State *s = opaque;

    qemu_bh_schedule(s->collect_bh);
}

static void r300_collect_schedule(ATIR300State *s)
{
    s->collect_pending = true;
    if (!s->test_collect_delay_ns) {
        qemu_bh_schedule(s->collect_bh);
    } else if (!timer_pending(s->collect_timer)) {
        timer_mod(s->collect_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  s->test_collect_delay_ns);
    }
}

/* Drop a scheduled collect, and the hold with it, without collecting. */
static void r300_collect_cancel(ATIR300State *s)
{
    s->collect_pending = false;
    if (s->collect_bh) {
        qemu_bh_cancel(s->collect_bh);
    }
    if (s->collect_timer) {
        timer_del(s->collect_timer);
    }
    if (s->engine && s->collect_gate) {
        ati_r300_release(s->engine);
    }
    /* A console update still waits: finish it from the bottom half. */
    if (s->collect_bh && r300_update_waits(s)) {
        qemu_bh_schedule(s->collect_bh);
    }
}

/*
 * Engine writes must not set the collect's client, or the next collect
 * would upload them.
 */
static void r300_sync_dirty(ATIR300State *s)
{
    uint8_t mask;
    size_t n;

    if (!s->collect_gate) {
        sgi_engine_sync_dirty(s->engine, &s->vram, s->runs, s->runs_cap);
        return;
    }
    mask = memory_region_get_dirty_log_mask(&s->vram) &
           ~(1 << DIRTY_MEMORY_VGA);
    n = iris_engine_drain_dirty(s->engine, s->runs, s->runs_cap);
    for (size_t i = 0; i < n; i++) {
        physical_memory_set_dirty_range(memory_region_get_ram_addr(&s->vram) +
                                        s->runs[i].offset, s->runs[i].len,
                                        mask);
    }
}

/* From the main loop (not a register access): do a scheduled collect now. */
static void r300_collect_now(ATIR300State *s)
{
    if (!s->engine || !s->collect_pending) {
        return;
    }
    r300_collect(s);
    r300_collect_cancel(s);
}

/* Quiesce the engine: a doorbell's hold lifts only by a collect. */
static bool r300_quiesce(ATIR300State *s, Error **errp)
{
    r300_collect_now(s);
    return sgi_engine_quiesce(s->engine, R300_QUIESCE_NS, errp);
}

/* Tell the shared-memory display where each head's hardware cursor is. */
static void r300_publish_cursor(ATIR300State *s)
{
    for (unsigned i = 0; i < R300_HEADS; i++) {
        int32_t x, y;
        uint32_t on;

        if (!s->head[i].sc.con ||
            ati_r300_cursor(s->engine, i, &x, &y, &on) != IRIS_ENGINE_OK) {
            continue;
        }
        if (on) {
            sgi_scanout_cursor_report(&s->head[i].sc, x, y);
        } else {
            sgi_scanout_cursor_hide(&s->head[i].sc);
        }
    }
}

/* CRTC_EXT_DISP_EN (CRTC_GEN_CNTL bit 24) clear, as the model resets: VGA. */
static bool r300_vga_selected(ATIR300State *s)
{
    uint64_t cntl = 0;

    return iris_engine_read(s->engine, 0x50, 32, &cntl) == IRIS_ENGINE_OK &&
           !(cntl & (1u << 24));
}

/* Whether head i shows its CRTC: GEN_CNTL bit 25, and head 0 not in VGA. */
static bool r300_crtc_enabled(ATIR300State *s, unsigned i)
{
    uint64_t cntl = 0;

    return iris_engine_read(s->engine, i ? 0x3f8 : 0x50, 32, &cntl) ==
           IRIS_ENGINE_OK && cntl & (1u << 25) &&
           (i || !r300_vga_selected(s));
}

/*
 * Run the engine's queued work for a slice, collect its events and levels,
 * and ask for another slice while work remains.
 */
static void r300_pump(ATIR300State *s)
{
    IrisEngineIdle idle;
    IrisEnginePump pump;
    uint64_t now;

    if (!s->engine || s->in_pump) {
        return;
    }
    if (s->collect_pending) {
        /* The collect bottom half pumps once it has released the engine. */
        return;
    }
    s->in_pump = true;
    now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    iris_engine_wait_idle(s->engine, now, R300_SLICE_NS, &idle);
    /* Before advance: it can write the fence that tells the guest to look. */
    r300_own_remap(s);
    /* A held stream parses nothing here; what it did parse is written back. */
    iris_engine_advance(s->engine, now, &pump);
    r300_fb_remap(s);
    r300_drain(s);
    r300_sync_dirty(s);
    r300_publish_cursor(s);
    r300_update_irq(s);
    /* A viewer samples no head without a mode, so look for the first here. */
    for (unsigned i = 0; i < R300_HEADS; i++) {
        if (!s->head[i].w && r300_crtc_enabled(s, i)) {
            qemu_bh_schedule(s->mode_bh);
        }
    }
    /* A head waiting for its vertical blank is woken by virtual time. */
    if (pump.has_deadline) {
        timer_mod(s->vblank, pump.next_deadline);
    } else {
        timer_del(s->vblank);
    }
    if (idle.state == IRIS_ENGINE_FAULTED ||
        pump.idle.state == IRIS_ENGINE_FAULTED) {
        r300_check_fault(s);
    } else if ((idle.state == IRIS_ENGINE_WORKING ||
                pump.idle.state == IRIS_ENGINE_WORKING) &&
               ati_r300_gpu_waiting(s->engine) != 1) {
        /* The engine's notify schedules the pump when a batch ends. */
        qemu_bh_schedule(s->bh);
    }
    s->in_pump = false;
}

/*
 * The card's DMA goes through the bus address space, which may reach MMIO, so
 * it is not plain RAM: the engine calls these on the calling thread, inside
 * a call, with the big lock held.
 */
static int r300_bus_read(void *opaque, uint64_t addr, uint8_t *buf, size_t len)
{
    ATIR300State *s = opaque;

    return pci_dma_read(&s->parent_obj, addr, buf, len) != MEMTX_OK;
}

static int r300_bus_write(void *opaque, uint64_t addr, const uint8_t *buf,
                          size_t len)
{
    ATIR300State *s = opaque;

    return pci_dma_write(&s->parent_obj, addr, buf, len) != MEMTX_OK;
}

/* Ask the bridge with IOMMU_NONE, which is no access, so nothing latches. */
static int r300_bus_probe(void *opaque, uint64_t addr)
{
    ATIR300State *s = opaque;
    AddressSpace *as = pci_device_iommu_address_space(&s->parent_obj);
    IOMMUMemoryRegion *iommu = memory_region_get_iommu(as->root);

    if (!iommu) {
        return 1;
    }
    return memory_region_get_iommu_class_nocheck(iommu)->translate(
        iommu, addr, IOMMU_NONE, 0).perm != IOMMU_NONE;
}

static void r300_notify(void *opaque)
{
    ATIR300State *s = opaque;

    qemu_bh_schedule(s->bh);
}

static void r300_bh(void *opaque)
{
    r300_pump(opaque);
}

static void r300_vblank_tick(void *opaque)
{
    r300_pump(opaque);
}

/*
 * One access to the engine. A write or read the engine would answer BUSY to
 * (the queue is full, or queued work could change the answer) runs the
 * engine for a slice and asks again.
 */
static bool r300_access(ATIR300State *s, bool write, uint32_t off,
                        unsigned bits, uint64_t *val)
{
    for (unsigned tries = 0; tries < R300_RETRIES; tries++) {
        int r = write ? iris_engine_write(s->engine, off, bits, *val) :
                iris_engine_read(s->engine, off, bits, val);

        if (r == IRIS_ENGINE_OK) {
            if (write && s->collect_gate &&
                ati_r300_collect_wanted(s->engine) == 1) {
                s->collect_gen++;
                r300_collect_schedule(s);
            }
            qemu_bh_schedule(s->bh);
            return true;
        }
        if (r != IRIS_ENGINE_BUSY) {
            r300_check_fault(s);
            return false;
        }
        r300_pump(s);
    }
    r300_fault(s, "an access waited too long for the engine");
    return false;
}

/* The register the checks below are about, MM_DATA's target included. */
static hwaddr r300_reg(ATIR300State *s, hwaddr addr)
{
    if ((addr & ~3) != R300_MM_DATA) {
        return addr & ~3;
    }
    return ati_r300_reach(s->engine, R300_MM_DATA);
}

static uint64_t r300_regs_read(void *opaque, hwaddr addr, unsigned size)
{
    ATIR300State *s = opaque;
    uint64_t val = 0;

    if (s->agp && (r300_reg(s, addr) & ~3) == R300_AGP_STATUS_MIRROR) {
        return extract32(R300_AGP_STATUS, (addr & 3) * 8, size * 8);
    }
    if (R300_TIMING_REG(r300_reg(s, addr))) {
        /* These read device time. Not a pump, which can wait on the GPU. */
        ati_r300_set_time(s->engine, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    if (!s->fault_reported && r300_access(s, false, addr, size * 8, &val)) {
        r300_update_irq(s);
        return val;
    }
    return 0;
}

static void r300_regs_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    ATIR300State *s = opaque;

    if (!s->fault_reported) {
        hwaddr reg = r300_reg(s, addr);

        if (R300_VBLANK_REG(reg)) {
            r300_pump(s);
        }
        r300_access(s, true, addr, size * 8, &val);
        r300_update_irq(s);
        /* SURFACE_CNTL and the eight surfaces' bounds and info words. */
        if (reg >= 0xb00 && reg < 0xb80) {
            r300_fb_remap(s);
        }
    }
}

static const MemoryRegionOps r300_regs_ops = {
    .read = r300_regs_read,
    .write = r300_regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/*
 * BAR 0 is the board memory, except the macro-tiled surfaces, whose accesses
 * go through the engine so the surface registers lay them out.
 */
static uint64_t r300_fb_read(void *opaque, hwaddr addr, unsigned size)
{
    R300Trap *t = opaque;
    uint8_t buf[8] = {};

    if (!t->owner->fault_reported &&
        ati_r300_aperture(t->owner->engine, t->base + addr, buf, size, 0) !=
        IRIS_ENGINE_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "ati-r300: BAR 0 read of %u bytes at "
                      "0x%" PRIx64 " reached no board memory\n", size,
                      t->base + addr);
    }
    return ldn_le_p(buf, size);
}

static void r300_fb_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    R300Trap *t = opaque;
    uint8_t buf[8];

    stn_le_p(buf, size, val);
    if (!t->owner->fault_reported) {
        if (ati_r300_aperture(t->owner->engine, t->base + addr, buf, size, 1) !=
            IRIS_ENGINE_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, "ati-r300: BAR 0 write of %u bytes "
                          "at 0x%" PRIx64 " reached no board memory\n", size,
                          t->base + addr);
        }
    }
}

static const MemoryRegionOps r300_fb_ops = {
    .read = r300_fb_read,
    .write = r300_fb_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* Trap what the GPU has drawn and the mirror does not hold yet. */
static void r300_own_remap(ATIR300State *s)
{
    uint64_t span[2];
    bool grew;

    if (!s->engine || ati_r300_owned_span(s->engine, span) != IRIS_ENGINE_OK ||
        !memcmp(span, s->own_span, sizeof(span))) {
        return;
    }
    grew = span[1] > span[0] &&
           (span[0] < s->own_span[0] || span[1] > s->own_span[1]);
    memcpy(s->own_span, span, sizeof(span));
    memory_region_transaction_begin();
    if (span[1] > span[0]) {
        s->own.base = span[0];
        memory_region_set_size(&s->fb_own, span[1] - span[0]);
        memory_region_set_address(&s->fb_own, span[0]);
    }
    memory_region_set_enabled(&s->fb_own, span[1] > span[0]);
    memory_region_transaction_commit();
    /* The TLB flush is only queued; a collect waits for every vCPU. */
    if (grew) {
        s->collect_gen++;
        ati_r300_hold(s->engine);
        r300_collect_schedule(s);
    }
}

/* The first access to drawn memory brings all of it home and lifts the trap. */
static void r300_own_done(ATIR300State *s)
{
    r300_check_fault(s);
    r300_sync_dirty(s);
    r300_own_remap(s);
}

static uint64_t r300_own_read(void *opaque, hwaddr addr, unsigned size)
{
    R300Trap *t = opaque;
    uint64_t val = r300_fb_read(opaque, addr, size);

    r300_own_done(t->owner);
    return val;
}

static void r300_own_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    R300Trap *t = opaque;

    r300_fb_write(opaque, addr, val, size);
    r300_own_done(t->owner);
}

/* Unlike a surface's trap, this stands in for RAM: every access size. */
static const MemoryRegionOps r300_own_ops = {
    .read = r300_own_read,
    .write = r300_own_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* Trap the surfaces' pages and nothing else; call after they may change. */
static void r300_fb_remap(ATIR300State *s)
{
    uint64_t spans[2 * R300_SURFACES];
    uint64_t mem = memory_region_size(&s->vram);

    r300_own_remap(s);
    if (!s->engine || ati_r300_aperture_spans(s->engine, spans) !=
        IRIS_ENGINE_OK) {
        return;
    }
    for (unsigned i = 0; i < R300_SURFACES; i++) {
        uint64_t start = QEMU_ALIGN_DOWN(spans[2 * i], 4 * KiB);
        uint64_t end = MIN(QEMU_ALIGN_UP(spans[2 * i + 1], 4 * KiB), mem);

        if (spans[2 * i + 1] <= spans[2 * i] || start >= end) {
            start = end = 0;
        }
        spans[2 * i] = start;
        spans[2 * i + 1] = end;
    }
    if (!memcmp(spans, s->fb_span, sizeof(spans))) {
        return;
    }
    memcpy(s->fb_span, spans, sizeof(spans));
    memory_region_transaction_begin();
    for (unsigned i = 0; i < R300_SURFACES; i++) {
        bool on = spans[2 * i + 1] > spans[2 * i];

        if (on) {
            s->trap[i].base = spans[2 * i];
            memory_region_set_size(&s->fb_trap[i],
                                   spans[2 * i + 1] - spans[2 * i]);
            memory_region_set_address(&s->fb_trap[i], spans[2 * i]);
        }
        memory_region_set_enabled(&s->fb_trap[i], on);
    }
    memory_region_transaction_commit();
}

/*
 * The I/O BAR as the option ROM and radeon reach it: index port 0, data port 4,
 * and registers 8..0xff direct (software expectation; see the manual page).
 */
static uint64_t r300_io_read(void *opaque, hwaddr addr, unsigned size)
{
    ATIR300State *s = opaque;

    if (addr < 4) {
        return extract64(s->io_index, addr * 8, size * 8);
    }
    if (addr < 8) {
        return r300_regs_read(s, (s->io_index & (R300_REG_SIZE - 1)) +
                              addr - 4, size);
    }
    return r300_regs_read(s, addr, size);
}

static void r300_io_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    ATIR300State *s = opaque;

    if (addr < 4) {
        s->io_index = deposit64(s->io_index, addr * 8, size * 8, val);
    } else if (addr < 8) {
        r300_regs_write(s, (s->io_index & (R300_REG_SIZE - 1)) + addr - 4,
                        val, size);
    } else {
        r300_regs_write(s, addr, val, size);
    }
}

static const MemoryRegionOps r300_io_ops = {
    .read = r300_io_read,
    .write = r300_io_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* Display. The heads compose the engine's picture and show what changed. */

static void r300_head_size(R300Head *h, size_t words)
{
    if (words > h->cap) {
        h->pic = g_renew(uint32_t, h->pic, words);
        h->next = g_renew(uint32_t, h->next, words);
        memset(h->pic + h->cap, 0, (words - h->cap) * sizeof(uint32_t));
        h->cap = words;
    }
}

/* The VGA palette as the chip holds it when DAC_VGA_ADR_EN is set. */
static bool r300_vga_palette(ATIR300State *s, uint32_t pal[256])
{
    uint64_t cntl = 0;
    bool wide;

    if (!r300_access(s, false, R300_DAC_CNTL, 32, &cntl) ||
        !(cntl & R300_DAC_VGA_ADR_EN)) {
        return false;
    }
    wide = cntl & R300_DAC_8BIT_EN;
    for (unsigned i = 0; i < 256; i++) {
        uint32_t rgb = 0;

        for (unsigned c = 0; c < 3; c++) {
            uint8_t v = s->vga.palette[i * 3 + c];

            rgb = rgb << 8 | (wide ? v : (v & 0x3f) << 2);
        }
        pal[i] = rgb;
    }
    return true;
}

/* Give the chip the VGA palette if it changed, leaving the guest's index. */
static void r300_sync_dac(ATIR300State *s)
{
    uint32_t pal[256];
    uint64_t index = 0;

    if (!r300_vga_palette(s, pal) ||
        (s->dac_shadow_valid && !memcmp(pal, s->dac_shadow, sizeof(pal)))) {
        return;
    }
    memcpy(s->dac_shadow, pal, sizeof(pal));
    s->dac_shadow_valid = true;
    r300_access(s, false, R300_PALETTE_INDEX, 32, &index);
    r300_access(s, true, R300_PALETTE_INDEX, 32, &(uint64_t){ 0 });
    for (unsigned i = 0; i < 256; i++) {
        uint64_t v = pal[i];

        r300_access(s, true, R300_PALETTE_DATA, 32, &v);
    }
    r300_access(s, true, R300_PALETTE_INDEX, 32, &index);
}

static void r300_set_mode(R300Head *h, uint32_t w, uint32_t hgt,
                          uint32_t clock_hz, uint64_t frame_clocks)
{
    h->w = w;
    h->h = hgt;
    h->clock_hz = clock_hz;
    h->frame_clocks = frame_clocks;
    sgi_scanout_set_mode(&h->sc, &(SGIScanoutMode) {
        .width = w, .height = hgt,
        .clock_hz = clock_hz, .frame_clocks = frame_clocks,
    });
}

/* The fences and interrupts of what the stream has parsed. */
static void r300_write_back(ATIR300State *s, uint64_t now)
{
    IrisEnginePump pump;

    iris_engine_advance(s->engine, now, &pump);
    r300_drain(s);
    r300_sync_dirty(s);
    r300_update_irq(s);
}

/*
 * Before an update resolves lines: compose the head's picture, and mark the
 * lines that differ from what it shows. A new size is a new mode. A head
 * the guest has not set up keeps its last picture.
 */
static void r300_compose(R300Head *h)
{
    ATIR300State *s = h->owner;
    uint32_t w = 0, hgt = 0, clock_hz = 0;
    uint64_t frame_clocks = 0;
    bool changed = false;
    int r;

    if (!s->engine || s->fault_reported ||
        (!h->index && r300_vga_selected(s))) {
        return;
    }
    r300_sync_dac(s);
    r = iris_engine_scanout(s->engine, h->index, h->next, h->cap, &w, &hgt);
    if (r == IRIS_ENGINE_ERROR && w && hgt && (uint64_t)w * hgt <= 1u << 26) {
        r300_head_size(h, (size_t)w * hgt);
        /* The first call may have trapped a draw: hold before running on. */
        r300_fb_remap(s);
        r = iris_engine_scanout(s->engine, h->index, h->next, h->cap, &w,
                                &hgt);
    }
    /* The refresh ran queued work, which may have set a surface. */
    r300_fb_remap(s);
    if (s->collect_pending) {
        /* It may have trapped one: write back what it parsed before that. */
        r300_write_back(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    if (r == IRIS_ENGINE_FAULT) {
        r300_check_fault(s);
        return;
    }
    if (r != IRIS_ENGINE_OK || !w || !hgt) {
        return;
    }
    ati_r300_timing(s->engine, h->index, &clock_hz, &frame_clocks);
    if (w != h->w || hgt != h->h || clock_hz != h->clock_hz ||
        frame_clocks != h->frame_clocks) {
        memcpy(h->pic, h->next, (size_t)w * hgt * sizeof(uint32_t));
        r300_set_mode(h, w, hgt, clock_hz, frame_clocks);
        h->look_every = 1;
        return;
    }
    for (uint32_t y = 0; y < hgt; y++) {
        size_t at = (size_t)y * w;

        if (memcmp(h->pic + at, h->next + at, w * sizeof(uint32_t))) {
            memcpy(h->pic + at, h->next + at, w * sizeof(uint32_t));
            sgi_scanout_invalidate(&h->sc, y, 1);
            changed = true;
        }
    }
    h->look_every = changed ? 1 :
                    MIN(MAX(h->look_every, 1) * 2, R300_STILL_FRAMES);
}

/* A tap's frame is not deferred: stores show in the one after it. */
static void r300_pre_update(void *opaque)
{
    R300Head *h = opaque;
    ATIR300State *s = h->owner;

    r300_compose(h);
    if (s->engine && s->collect_gate && !s->fault_reported &&
        !s->collect_pending) {
        r300_collect_schedule(s);
    }
}

/* A console update shows every store made before it: collect, then compose. */
static bool r300_pre_update_async(void *opaque, void (*done)(void *),
                                  void *done_opaque)
{
    R300Head *h = opaque;
    ATIR300State *s = h->owner;

    if (!s->engine || !s->collect_gate || s->fault_reported) {
        return false;
    }
    h->done = done;
    h->done_opaque = done_opaque;
    r300_collect_schedule(s);
    return true;
}

static void r300_resolve_row(void *opaque, unsigned y, uint32_t *dst)
{
    R300Head *h = opaque;

    if (y < h->h) {
        memcpy(dst, h->pic + (size_t)y * h->w, h->w * sizeof(uint32_t));
    }
}

static bool r300_vga_update(void *opaque)
{
    R300Head *h = opaque;
    ATIR300State *s = h->owner;

    if (h->index || !s->engine || !r300_vga_selected(s)) {
        return false;
    }
    if (h->w) {
        /* Both sides must rebuild their surface after the other drew. */
        sgi_scanout_release_frame(&h->sc);
        /* Black until the core draws: one never set up draws nothing. */
        qemu_console_set_surface(h->sc.con,
                                 qemu_create_displaysurface(h->w, h->h));
        h->w = h->h = 0;
        s->vga.hw_ops->invalidate(&s->vga);
    }
    s->vga.hw_ops->gfx_update(&s->vga);
    return true;
}

/* Guest stores mark nothing: a waiting viewer looks, less often when still. */
static void r300_retrace(void *opaque)
{
    R300Head *h = opaque;

    if (dshm_head_active(h->sc.dshm) && ++h->unlooked >= h->look_every) {
        h->unlooked = 0;
        dshm_head_marked(h->sc.dshm);
    }
}

static const SGIHeadOps r300_head_ops = {
    .resolve_row = r300_resolve_row,
    .pre_update = r300_pre_update,
    .vga_update = r300_vga_update,
    .pre_update_async = r300_pre_update_async,
    .async_console = true,
    .retrace = r300_retrace,
};

static void r300_add_head(R300Head *h)
{
    if (!h->sc.con) {
        sgi_scanout_init_head(&h->sc, DEVICE(h->owner), h->index,
                              &r300_head_ops, h);
    }
}

static void r300_mode_bh(void *opaque)
{
    ATIR300State *s = opaque;

    for (unsigned i = 0; i < R300_HEADS; i++) {
        R300Head *h = &s->head[i];
        uint32_t w = 0, hgt = 0, clock_hz = 0;
        uint64_t frame_clocks = 0;
        int r;

        if (!s->engine || s->fault_reported || s->head[i].w ||
            !r300_crtc_enabled(s, i)) {
            continue;
        }
        r300_add_head(h);
        /* Size only: a refresh also loads the palette and may collect. */
        r = iris_engine_scanout(s->engine, i, NULL, 0, &w, &hgt);
        r300_fb_remap(s);
        if (s->collect_pending) {
            r300_write_back(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
        }
        if (r == IRIS_ENGINE_FAULT) {
            r300_check_fault(s);
        } else if (r == IRIS_ENGINE_ERROR && w && hgt &&
                   (uint64_t)w * hgt <= 1u << 26) {
            ati_r300_timing(s->engine, i, &clock_hz, &frame_clocks);
            r300_head_size(h, (size_t)w * hgt);
            r300_set_mode(h, w, hgt, clock_hz, frame_clocks);
        }
    }
}

/* Lifecycle. */

static void r300_vm_state(void *opaque, bool running, RunState state)
{
    ATIR300State *s = opaque;
    Error *err = NULL;

    if (running) {
        /* A fault while stopped had nothing to stop: stop again on resume. */
        if (s->fault_reported) {
            qemu_system_vmstop_request_prepare();
            qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
        }
        r300_collect_now(s);
        iris_engine_resume(s->engine);
        r300_pump(s);
        return;
    }
    /* Queued draws would write lent memory after migration's RAM pass. */
    if (!r300_quiesce(s, &err)) {
        error_report_err(err);
    }
    r300_pump(s);
}

/* A cleared colour text mode 3 as a ROM's mode set leaves it, QEMU's font. */
static void r300_vga_post(ATIR300State *s)
{
    static const uint8_t seq[] = { 0x03, 0x00, 0x03, 0x00, 0x02 };
    static const uint8_t gc[] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0e,
                                  0x0f, 0xff };
    static const uint8_t crtc[] = {
        0x5f, 0x4f, 0x50, 0x82, 0x55, 0x81, 0xbf, 0x1f, 0x00, 0x4f, 0x0d,
        0x0e, 0x00, 0x00, 0x00, 0x00, 0x9c, 0x0e, 0x8f, 0x28, 0x1f, 0x96,
        0xb9, 0xa3, 0xff,
    };
    static const uint8_t attr[] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07, 0x38, 0x39, 0x3a,
        0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x0c, 0x00, 0x0f, 0x08, 0x00,
    };
    VGACommonState *vs = &s->vga;

    vga_ioport_write(vs, 0x3c2, 0x67);
    for (unsigned i = 0; i < ARRAY_SIZE(seq); i++) {
        vga_ioport_write(vs, 0x3c4, i);
        vga_ioport_write(vs, 0x3c5, seq[i]);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(gc); i++) {
        vga_ioport_write(vs, 0x3ce, i);
        vga_ioport_write(vs, 0x3cf, gc[i]);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(crtc); i++) {
        vga_ioport_write(vs, 0x3d4, i);
        vga_ioport_write(vs, 0x3d5, crtc[i]);
    }
    vga_ioport_read(vs, 0x3da);     /* the next 0x3c0 write is an index */
    for (unsigned i = 0; i < ARRAY_SIZE(attr); i++) {
        vga_ioport_write(vs, 0x3c0, i);
        vga_ioport_write(vs, 0x3c0, attr[i]);
    }
    vga_ioport_write(vs, 0x3c0, 0x20);
    /* The 64 colours the attribute controller picks from: rgbRGB. */
    vga_ioport_write(vs, 0x3c6, 0xff);
    vga_ioport_write(vs, 0x3c8, 0);
    for (unsigned i = 0; i < 64; i++) {
        for (int c = 2; c >= 0; c--) {
            vga_ioport_write(vs, 0x3c9, (i >> c & 1) * 0x2a +
                                        (i >> (c + 3) & 1) * 0x15);
        }
    }
    /* The 8 by 16 font in plane 2, 32 bytes a character. */
    for (unsigned i = 0; i < 256 * FONT_HEIGHT; i++) {
        unsigned at = i / FONT_HEIGHT * 32 + i % FONT_HEIGHT;

        vs->vram_ptr[at * 4 + 2] = vgafont16[i];
    }
    /* Blank the 32 KiB text window: grey-on-black spaces in planes 0, 1. */
    for (unsigned i = 0; i < 16 * KiB; i++) {
        vs->vram_ptr[i * 4] = ' ';
        vs->vram_ptr[i * 4 + 1] = 0x07;
    }
}

/* Legacy VGA, decoded only while the command register enables it; no VBE. */
static void r300_realize_vga(PCIDevice *dev)
{
    ATIR300State *s = ATI_R300(dev);
    VGACommonState *vs = &s->vga;
    const MemoryRegionPortio *vga_ports, *vbe_ports;
    MemoryRegion *lowmem = vga_init_io(vs, OBJECT(dev), &vga_ports,
                                       &vbe_ports);

    /* The VGA core maps its chain-4 alias at absolute legacy addresses. */
    memory_region_init(&s->vga_legacy, OBJECT(dev), "ati-r300.vga-legacy",
                       0x100000);
    memory_region_add_subregion_overlap(&s->vga_legacy, 0xa0000, lowmem, 1);
    memory_region_set_coalescing(lowmem);
    memory_region_init_alias(&s->vga_mem, OBJECT(dev), "ati-r300.vga-mem",
                             &s->vga_legacy, 0xa0000, QEMU_PCI_VGA_MEM_SIZE);
    vs->legacy_address_space = &s->vga_legacy;
    vs->bank_offset = 0;

    memory_region_init(&s->vga_io, OBJECT(dev), "ati-r300.vga-io", 0x400);
    portio_list_init(&vs->vga_port_list, OBJECT(dev), vga_ports, vs, "vga");
    portio_list_set_flush_coalesced(&vs->vga_port_list);
    portio_list_add(&vs->vga_port_list, &s->vga_io, 0x3b0);
    memory_region_init_alias(&s->vga_io_lo, OBJECT(dev), "ati-r300.vga-io-lo",
                             &s->vga_io, QEMU_PCI_VGA_IO_LO_BASE,
                             QEMU_PCI_VGA_IO_LO_SIZE);
    memory_region_init_alias(&s->vga_io_hi, OBJECT(dev), "ati-r300.vga-io-hi",
                             &s->vga_io, QEMU_PCI_VGA_IO_HI_BASE,
                             QEMU_PCI_VGA_IO_HI_SIZE);
    pci_register_vga(dev, &s->vga_mem, &s->vga_io_lo, &s->vga_io_hi);
}

/* Before the GPU closes, and from exit: free the engine, which holds it. */
static void r300_gpu_release(void *opaque)
{
    ATIR300State *s = opaque;

    if (s->engine) {
        if (s->gpu) {
            sgi_gpu_unwatch_engine(s->gpu, s->engine);
        }
        iris_engine_free(s->engine);
        s->engine = NULL;
    }
    s->collect_pending = false;
    if (s->bh) {
        qemu_bh_cancel(s->bh);
        qemu_bh_cancel(s->mode_bh);
    }
    if (s->collect_bh) {
        qemu_bh_cancel(s->collect_bh);
    }
    if (s->collect_timer) {
        timer_del(s->collect_timer);
    }
}

static void r300_exit(PCIDevice *dev);

/* The configuration words a Prism's R420 shows in both its functions. */
static bool r420_config(PCIDevice *dev, uint16_t subsystem, Error **errp)
{
    int cap = pci_pm_init(dev, R420_PM_CAP, errp);

    if (cap < 0) {
        return false;
    }
    /* Version 2, D1 and D2, no PME. */
    pci_set_word(dev->config + cap + PCI_PM_PMC,
                 2 | PCI_PM_CAP_D1 | PCI_PM_CAP_D2);
    pci_set_word(dev->wmask + cap + PCI_PM_CTRL, PCI_PM_CTRL_STATE_MASK);
    pci_set_word(dev->config + PCI_SUBSYSTEM_VENDOR_ID, ATI_VENDOR_ID);
    pci_set_word(dev->config + PCI_SUBSYSTEM_ID, subsystem);
    pci_word_test_and_set_mask(dev->config + PCI_STATUS, PCI_STATUS_66MHZ |
                               PCI_STATUS_FAST_BACK |
                               PCI_STATUS_DEVSEL_MEDIUM);
    dev->config[PCI_MIN_GNT] = R420_MIN_GNT;
    dev->config[PCI_REVISION_ID] = ATI_R420_REVISION;
    return true;
}

/* secondary-function=on: function 1 of this card, which must be function 0. */
static bool r300_add_secondary(PCIDevice *dev, const char *product,
                               Error **errp)
{
    PCIDevice *secondary;
    bool ok;

    if (PCI_FUNC(dev->devfn)) {
        error_setg(errp, "ati-r300: secondary-function needs function 0");
        return false;
    }
    dev->cap_present |= QEMU_PCI_CAP_MULTIFUNCTION;
    dev->config[PCI_HEADER_TYPE] |= PCI_HEADER_TYPE_MULTI_FUNCTION;
    secondary = pci_new(dev->devfn + 1, TYPE_ATI_R300_SECONDARY);
    /* Part of this card: it is no more hot-plugged than the card is. */
    DEVICE(secondary)->hotplugged = DEVICE(dev)->hotplugged;
    qdev_prop_set_string(DEVICE(secondary), "product", product);
    ok = qdev_realize(DEVICE(secondary), BUS(pci_get_bus(dev)), errp);
    if (!ok) {
        object_unparent(OBJECT(secondary));
    }
    object_unref(OBJECT(secondary));
    return ok;
}

static void r300_engine_error(ATIR300State *s, Error **errp)
{
    char why[1024];

    if (s->gpu_enabled && ati_r300_take_kernel_error(why, sizeof(why)) == 1) {
        error_setg(errp, "x-gpu: a GPU kernel does not build on this adapter: "
                   "%s", why);
    } else {
        sgi_gpu_realize_error(s->gpu, "ati-r300", errp);
    }
}

/* GPU mode refuses both: they track guest writes by page protection. */
static int r300_migration_notify(NotifierWithReturn *n, MigrationEvent *e,
                                 Error **errp)
{
    if (e->type == MIG_EVENT_SETUP &&
        (migrate_postcopy_ram() || migrate_background_snapshot())) {
        error_setg(errp, "ati-r300: x-gpu=on refuses postcopy and "
                   "background snapshot");
        return -EINVAL;
    }
    return 0;
}

/* Incoming postcopy is refused while the source still runs the guest. */
static int r300_postcopy_notify(NotifierWithReturn *n, void *data,
                                Error **errp)
{
    struct PostcopyNotifyData *pnd = data;

    if (pnd->reason == POSTCOPY_NOTIFY_INBOUND_ADVISE) {
        error_setg(errp, "ati-r300: x-gpu=on refuses incoming postcopy");
        return -EINVAL;
    }
    return 0;
}

static void r300_realize(PCIDevice *dev, Error **errp)
{
    ATIR300State *s = ATI_R300(dev);
    AtiR300Config cfg;
    IrisEngineHost host;
    uint64_t bytes, monitor;
    uint32_t mib;
    Error *local_err = NULL;

    if (!g_strcmp0(s->product, "x1")) {
        s->device_id = ATI_DEVICE_R300;
        mib = 128;
    } else if (!g_strcmp0(s->product, "x2")) {
        s->device_id = ATI_DEVICE_R350;
        mib = 256;
    } else if (!g_strcmp0(s->product, "x3")) {
        s->device_id = ATI_DEVICE_R420;
        mib = 256;
    } else {
        error_setg(errp, "ati-r300: product must be x1, x2 or x3");
        return;
    }
    if (s->vram_mib) {
        mib = s->vram_mib;
    }
    if (!is_power_of_2(mib) || mib < 16 || mib > 1024) {
        error_setg(errp, "ati-r300: vram-mib must be a power of two from 16 "
                   "to 1024");
        return;
    }
    if (!s->monitor) {
        monitor = 0;
    } else if (!strcmp(s->monitor, "vga")) {
        if (s->device_id == ATI_DEVICE_R420) {
            error_setg(errp, "ati-r300: product=x3 has only DVI-I connectors: "
                       "use monitor=dvi");
            return;
        }
        monitor = ATI_R300_MONITOR_VGA;
    } else if (!strcmp(s->monitor, "dvi")) {
        /*
         * The X3's option ROM puts its first DVI-I on the primary DAC. With
         * no ROM a driver guesses a VGA connector there and the DVI-I on the
         * second DAC: match the guess, or the one monitor shows up twice.
         */
        monitor = s->device_id == ATI_DEVICE_R420 && dev->romfile &&
                  *dev->romfile ? ATI_R300_MONITOR_DVI_DAC1
                                : ATI_R300_MONITOR_DVI;
    } else {
        error_setg(errp, "ati-r300: monitor must be vga or dvi");
        return;
    }
    if ((s->test_collect_gate || s->test_collect_delay_ns || s->test_gpu) &&
        !qtest_enabled()) {
        error_setg(errp, "ati-r300: the x-test properties are for qtests only");
        return;
    }
    if (s->gpu_enabled && !s->test_gpu) {
        /* Open limits of the GPU mode remain (see the manual); no hybrid. */
        error_setg(errp, "ati-r300: the GPU pipeline is not complete; "
                   "use x-gpu=off");
        return;
    }
    if (s->gpu_enabled) {
        if (s->test_gpu && g_getenv("ATI_R300_TEST_BAD_KERNEL")) {
            ati_r300_test_break_kernels();
        }
        /* The process-wide device, shared by every GPU-backed card. */
        s->gpu = sgi_gpu_open();
        if (!s->gpu) {
            error_setg(errp, "x-gpu: the GPU back end is disabled "
                       "(SGI_GPU=off)");
            return;
        }
    }
    bytes = (uint64_t)mib * MiB;
    sgi_engine_log_init();

    /* The ROM's VGA set-up needs only the register file and the aperture. */
    s->vga.vram_size_mb = 1;
    if (!vga_common_init(&s->vga, OBJECT(dev), errp)) {
        return;
    }
    pci_set_word(&dev->config[PCI_DEVICE_ID], s->device_id);
    if (s->device_id == ATI_DEVICE_R420) {
        if (!r420_config(dev, R420_SUBSYSTEM, errp)) {
            return;
        }
        pci_set_long(dev->config + R420_SUBSYSTEM_COPY,
                     R420_SUBSYSTEM << 16 | ATI_VENDOR_ID);
    }
    pci_config_set_class(dev->config, PCI_CLASS_DISPLAY_VGA);
    dev->config[PCI_INTERRUPT_PIN] = 1;
    if (s->agp) {
        int cap = pci_add_capability(dev, PCI_CAP_ID_AGP, R300_AGP_CAP,
                                     R300_AGP_CAP_SIZE, errp);

        if (cap < 0) {
            return;
        }
        dev->config[cap + PCI_AGP_VERSION] = R300_AGP_VERSION_3_0;
        pci_set_long(dev->config + cap + PCI_AGP_STATUS, R300_AGP_STATUS);
        pci_set_long(dev->wmask + cap + PCI_AGP_COMMAND,
                     R300_AGP_COMMAND_WMASK);
    }

    memory_region_init_ram(&s->vram, OBJECT(dev), "ati-r300.vram", bytes,
                           &local_err);
    if (local_err) {
        error_propagate(errp, local_err);
        return;
    }
    memory_region_init(&s->fb, OBJECT(dev), "ati-r300.fb", bytes);
    memory_region_init_alias(&s->fb_ram, OBJECT(dev), "ati-r300.fb-ram",
                             &s->vram, 0, bytes);
    memory_region_add_subregion(&s->fb, 0, &s->fb_ram);
    for (unsigned i = 0; i < R300_SURFACES; i++) {
        s->trap[i].owner = s;
        memory_region_init_io(&s->fb_trap[i], OBJECT(dev), &r300_fb_ops,
                              &s->trap[i], "ati-r300.fb-surface", 4 * KiB);
        memory_region_add_subregion_overlap(&s->fb, 0, &s->fb_trap[i], 1);
        memory_region_set_enabled(&s->fb_trap[i], false);
    }
    s->own.owner = s;
    memory_region_init_io(&s->fb_own, OBJECT(dev), &r300_own_ops, &s->own,
                          "ati-r300.fb-drawn", 4 * KiB);
    memory_region_add_subregion_overlap(&s->fb, 0, &s->fb_own, 2);
    memory_region_set_enabled(&s->fb_own, false);
    memory_region_init_io(&s->regs, OBJECT(dev), &r300_regs_ops, s,
                          "ati-r300.regs", R300_REG_SIZE);
    memory_region_init_io(&s->io, OBJECT(dev), &r300_io_ops, s,
                          "ati-r300.io", R300_IO_SIZE);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY |
                     PCI_BASE_ADDRESS_MEM_PREFETCH, &s->fb);
    pci_register_bar(dev, 1, PCI_BASE_ADDRESS_SPACE_IO, &s->io);
    pci_register_bar(dev, 2, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->regs);

    cfg = (AtiR300Config) {
        .common = {
            .abi_version = IRIS_ENGINE_ABI_VERSION,
            .struct_size = sizeof(AtiR300Config),
            .gpu = IRIS_ENGINE_GPU_NONE,
            .lent_ptr = memory_region_get_ram_ptr(&s->vram),
            .lent_len = bytes,
        },
        .monitor = monitor,
        .bus_probe = r300_bus_probe,
        .probe_user = s,
        .chip = s->device_id == ATI_DEVICE_R420 ? ATI_R300_CHIP_R420
                : s->device_id == ATI_DEVICE_R300 ? ATI_R300_CHIP_R300
                : ATI_R300_CHIP_R3XX,
    };
    s->runs_cap = bytes / (16 * KiB) + 1;
    s->runs = g_new(IrisEngineRun, s->runs_cap);
    s->host = g_new0(SGIEngineHostCtx, 1);
    *s->host = (SGIEngineHostCtx) {
        .as = pci_get_address_space(dev),
        .notify = r300_notify,
        .bus_read = r300_bus_read,
        .bus_write = r300_bus_write,
        .opaque = s,
    };
    sgi_engine_host_init(&host, s->host);
    s->bh = qemu_bh_new_guarded(r300_bh, s, &DEVICE(dev)->mem_reentrancy_guard);
    s->mode_bh = qemu_bh_new_guarded(r300_mode_bh, s,
                                     &DEVICE(dev)->mem_reentrancy_guard);
    s->collect_bh = qemu_bh_new(r300_collect_bh, s);
    s->collect_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, r300_collect_timer, s);
    s->vblank = timer_new_ns(QEMU_CLOCK_VIRTUAL, r300_vblank_tick, s);
    if (s->gpu_enabled) {
        s->engine = sgi_gpu_ati_r300_engine_new(&cfg, &host, s->gpu);
    } else {
        s->engine = ati_r300_new(&cfg, &host);
    }
    if (!s->engine) {
        qemu_bh_delete(s->bh);
        qemu_bh_delete(s->mode_bh);
        qemu_bh_delete(s->collect_bh);
        timer_free(s->collect_timer);
        timer_free(s->vblank);
        g_free(s->runs);
        g_free(s->host);
        s->bh = NULL;
        s->mode_bh = NULL;
        s->collect_bh = NULL;
        s->collect_timer = NULL;
        s->vblank = NULL;
        s->runs = NULL;
        s->host = NULL;
        r300_engine_error(s, errp);
        return;
    }
    s->engine_version = iris_engine_state_version(s->engine);
    /* The CPU engine reads board memory directly: only GPU mode collects. */
    s->collect_gate = s->gpu_enabled || s->test_collect_gate;
    if (s->collect_gate) {
        ati_r300_set_collect_gate(s->engine, 1);
        memory_region_set_log(&s->vram, true, DIRTY_MEMORY_VGA);
        /* New RAM starts dirty: only guest stores from here on count. */
        g_free(memory_region_snapshot_and_clear_dirty(&s->vram, 0, bytes,
                                                      DIRTY_MEMORY_VGA));
    }

    for (unsigned i = 0; i < R300_HEADS; i++) {
        s->head[i].owner = s;
        s->head[i].index = i;
    }
    /* CRTC2's head waits for the guest to use it, so no viewer lists it. */
    r300_add_head(&s->head[0]);
    s->vga.con = s->head[0].sc.con;
    r300_realize_vga(dev);
    s->vm_state = qemu_add_vm_change_state_handler(r300_vm_state, s);
    if (s->gpu_enabled) {
        migration_add_notifier(&s->migration, r300_migration_notify);
        s->postcopy.notify = r300_postcopy_notify;
        postcopy_add_notifier(&s->postcopy);
        sgi_gpu_add_release(&s->release, r300_gpu_release, s);
    }
    r300_pump(s);
    /* A failed realize does not call exit, so undo what is set up above. */
    if (s->secondary_function && !r300_add_secondary(dev, s->product, errp)) {
        r300_exit(dev);
    }
}

static void r300_exit(PCIDevice *dev)
{
    ATIR300State *s = ATI_R300(dev);

    pci_unregister_vga(dev);
    sgi_gpu_remove_release(&s->release);
    qemu_del_vm_change_state_handler(s->vm_state);
    migration_remove_notifier(&s->migration);
    if (s->postcopy.notify) {
        postcopy_remove_notifier(&s->postcopy);
        s->postcopy.notify = NULL;
    }
    migrate_del_blocker(&s->fault_blocker);
    for (unsigned i = 0; i < R300_HEADS; i++) {
        if (s->head[i].sc.con) {
            sgi_scanout_cleanup(&s->head[i].sc);
        }
        g_free(s->head[i].pic);
        g_free(s->head[i].next);
    }
    r300_gpu_release(s);
    qemu_bh_delete(s->bh);
    qemu_bh_delete(s->mode_bh);
    qemu_bh_delete(s->collect_bh);
    timer_free(s->collect_timer);
    timer_free(s->vblank);
    g_free(s->runs);
    g_free(s->host);
    g_free(s->saved_state);
}

static void r300_reset_hold(Object *obj, ResetType type)
{
    ATIR300State *s = ATI_R300(obj);
    Error *err = NULL;

    s->io_index = 0;
    if (s->agp) {
        PCIDevice *dev = PCI_DEVICE(obj);

        /* The guest-written AGP command goes back to its reset value. */
        pci_set_long(dev->config + pci_find_capability(dev, PCI_CAP_ID_AGP) +
                     PCI_AGP_COMMAND, 0);
    }
    vga_common_reset(&s->vga);
    if (s->vga_posted) {
        r300_vga_post(s);
    }
    s->dac_shadow_valid = false;
    if (!s->engine) {
        return;
    }
    r300_collect_cancel(s);
    if (!sgi_engine_quiesce(s->engine, R300_QUIESCE_NS, &err)) {
        error_report_err(err);
    }
    iris_engine_reset(s->engine);
    iris_engine_resume(s->engine);
    s->fault_reported = false;
    /* A fault the engine kept is found again by the pump below. */
    if (!iris_engine_fault(s->engine)) {
        migrate_del_blocker(&s->fault_blocker);
    }
    for (unsigned i = 0; i < R300_HEADS; i++) {
        if (s->head[i].sc.con) {
            sgi_scanout_reset(&s->head[i].sc);
        }
    }
    r300_pump(s);
}

static int r300_pre_save(void *opaque)
{
    ATIR300State *s = opaque;
    g_autoptr(GByteArray) blob = g_byte_array_new();
    Error *err = NULL;

    if (!r300_quiesce(s, &err) || !sgi_engine_save(s->engine, blob, &err)) {
        error_report_err(err);
        return -EINVAL;
    }
    s->saved_len = blob->len;
    s->saved_state = g_byte_array_free(g_steal_pointer(&blob), false);
    return 0;
}

static void r300_post_save(void *opaque)
{
    ATIR300State *s = opaque;

    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
}

static int r300_post_load(void *opaque, int version_id)
{
    ATIR300State *s = opaque;
    Error *err = NULL;
    int ret = 0;

    /* Every page is stale after a load: no collect is owed. */
    r300_collect_cancel(s);
    if (s->engine_version != iris_engine_state_version(s->engine)) {
        error_report("ati-r300: the stream's engine state is version %u, "
                     "this build's is %u", s->engine_version,
                     iris_engine_state_version(s->engine));
        ret = -EINVAL;
    } else if (!sgi_engine_quiesce(s->engine, R300_QUIESCE_NS, &err) ||
               !sgi_engine_load(s->engine, s->saved_state, s->saved_len,
                                &err)) {
        error_report_err(err);
        iris_engine_reset(s->engine);
        ret = -EINVAL;
    }
    g_free(s->saved_state);
    s->saved_state = NULL;
    s->saved_len = 0;
    /* The loaded chip palette stands: shadow the VGA one without writing. */
    s->dac_shadow_valid = r300_vga_palette(s, s->dac_shadow);
    for (unsigned i = 0; i < R300_HEADS; i++) {
        if (s->head[i].sc.con) {
            sgi_scanout_invalidate_all(&s->head[i].sc);
        }
    }
    r300_pump(s);
    return ret;
}

static const VMStateDescription vmstate_ati_r300 = {
    .name = TYPE_ATI_R300,
    .version_id = 2,
    .minimum_version_id = 2,
    .pre_save = r300_pre_save,
    .post_save = r300_post_save,
    .post_load = r300_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, ATIR300State),
        VMSTATE_UINT32(io_index, ATIR300State),
        VMSTATE_STRUCT(vga, ATIR300State, 0, vmstate_vga_common,
                       VGACommonState),
        VMSTATE_UINT32(engine_version, ATIR300State),
        VMSTATE_UINT32(saved_len, ATIR300State),
        VMSTATE_VBUFFER_ALLOC_UINT32(saved_state, ATIR300State, 0, NULL,
                                     saved_len),
        VMSTATE_END_OF_LIST()
    },
};

static const Property r300_properties[] = {
    DEFINE_PROP_STRING("product", ATIR300State, product),
    DEFINE_PROP_STRING("monitor", ATIR300State, monitor),
    DEFINE_PROP_UINT32("vram-mib", ATIR300State, vram_mib, 0),
    DEFINE_PROP_BOOL("x-gpu", ATIR300State, gpu_enabled, false),
    /* qtests only: the collect gate without the GPU, and a slow collect. */
    DEFINE_PROP_BOOL("x-test-collect-gate", ATIR300State, test_collect_gate,
                     false),
    DEFINE_PROP_UINT64("x-test-collect-delay-ns", ATIR300State,
                       test_collect_delay_ns, 0),
    /* qtests only: open the unfinished GPU back end that x-gpu=on refuses. */
    DEFINE_PROP_BOOL("x-test-gpu", ATIR300State, test_gpu, false),
    DEFINE_PROP_BOOL("agp", ATIR300State, agp, false),
    DEFINE_PROP_BOOL("vga-posted", ATIR300State, vga_posted, false),
    DEFINE_PROP_BOOL("secondary-function", ATIR300State, secondary_function,
                     false),
};

/* qtests only: a console update is waiting for its collect. */
static bool r300_get_update_waits(Object *obj, Error **errp)
{
    return r300_update_waits(ATI_R300(obj));
}

static void r300_instance_init(Object *obj)
{
    ATIR300State *s = ATI_R300(obj);

    s->product = g_strdup("x1");
    object_property_add_bool(obj, "x-test-update-waits",
                             r300_get_update_waits, NULL);
    object_property_add_uint64_ptr(obj, "x-test-collects", &s->collects,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint64_ptr(obj, "x-test-collect-dirty-pages",
                                   &s->test_dirty_pages, OBJ_PROP_FLAG_READ);
}

static void r300_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    k->vendor_id = ATI_VENDOR_ID;
    k->device_id = ATI_DEVICE_R300;
    k->class_id = PCI_CLASS_DISPLAY_VGA;
    k->realize = r300_realize;
    k->exit = r300_exit;
    rc->phases.hold = r300_reset_hold;
    dc->desc = "ATI R300, R350 or R420 (FireGL X1, X2 or X3-256) PCI graphics "
               "function";
    dc->vmsd = &vmstate_ati_r300;
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    device_class_set_props(dc, r300_properties);
}

/* Function 1: identity only. */

typedef struct ATIR300SecondaryState {
    PCIDevice parent_obj;
    char *product;
    MemoryRegion bar0, bar1;    /* the R420's: nothing behind them is known */
} ATIR300SecondaryState;

DECLARE_INSTANCE_CHECKER(ATIR300SecondaryState, ATI_R300_SECONDARY,
                         TYPE_ATI_R300_SECONDARY)

static uint64_t r300_secondary_bar_read(void *opaque, hwaddr addr,
                                        unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "ati-r300-secondary: read of %u bytes at "
                  "0x%" HWADDR_PRIx " of a BAR with nothing behind it\n",
                  size, addr);
    return 0;
}

static void r300_secondary_bar_write(void *opaque, hwaddr addr, uint64_t val,
                                     unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "ati-r300-secondary: write of %u bytes at "
                  "0x%" HWADDR_PRIx " of a BAR with nothing behind it\n",
                  size, addr);
}

static const MemoryRegionOps r300_secondary_bar_ops = {
    .read = r300_secondary_bar_read,
    .write = r300_secondary_bar_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void r300_secondary_realize(PCIDevice *dev, Error **errp)
{
    ATIR300SecondaryState *s = ATI_R300_SECONDARY(dev);

    if (!g_strcmp0(s->product, "x2")) {
        pci_set_word(dev->config + PCI_DEVICE_ID, ATI_DEVICE_R350_SECONDARY);
    } else if (!g_strcmp0(s->product, "x3")) {
        pci_set_word(dev->config + PCI_DEVICE_ID, ATI_DEVICE_R420_SECONDARY);
        if (!r420_config(dev, R420_SECONDARY_SUBSYSTEM, errp)) {
            return;
        }
        memory_region_init_io(&s->bar0, OBJECT(dev), &r300_secondary_bar_ops,
                              s, "ati-r300-secondary.bar0",
                              R420_SECONDARY_BAR0);
        memory_region_init_io(&s->bar1, OBJECT(dev), &r300_secondary_bar_ops,
                              s, "ati-r300-secondary.bar1",
                              R420_SECONDARY_BAR1);
        pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY |
                         PCI_BASE_ADDRESS_MEM_PREFETCH, &s->bar0);
        pci_register_bar(dev, 1, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->bar1);
    } else if (g_strcmp0(s->product, "x1")) {
        error_setg(errp, "ati-r300-secondary: product must be x1, x2 or x3");
        return;
    }
    /* The R420's second function has no interrupt pin. */
    dev->config[PCI_INTERRUPT_PIN] = !!g_strcmp0(s->product, "x3");
}

static const Property r300_secondary_properties[] = {
    DEFINE_PROP_STRING("product", ATIR300SecondaryState, product),
};

static void r300_secondary_instance_init(Object *obj)
{
    ATI_R300_SECONDARY(obj)->product = g_strdup("x1");
}

static void r300_secondary_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    k->vendor_id = ATI_VENDOR_ID;
    k->device_id = ATI_DEVICE_SECONDARY;
    k->class_id = PCI_CLASS_DISPLAY_OTHER;
    k->realize = r300_secondary_realize;
    dc->desc = "ATI R300, R350 or R420 secondary function";
    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    device_class_set_props(dc, r300_secondary_properties);
}

static const TypeInfo r300_types[] = {
    {
        .name = TYPE_ATI_R300,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(ATIR300State),
        .instance_init = r300_instance_init,
        .class_init = r300_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { },
        },
    },
    {
        .name = TYPE_ATI_R300_SECONDARY,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(ATIR300SecondaryState),
        .instance_init = r300_secondary_instance_init,
        .class_init = r300_secondary_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { },
        },
    },
};

DEFINE_TYPES(r300_types)
