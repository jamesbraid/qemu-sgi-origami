/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * SGI CRIME processor interfaces and MACE interrupts.
 * The default 1.5 interface has an explicit legacy software alternative.
 * An opt-in standalone profile decodes eight logical 128 MiB RAM banks.
 * An opt-in synchronous linear transfer approximation uses healthy RAM.
 * The legacy profile includes synchronous 2D and bounded GL color/SZ commands.
 * Physical ECC is not modeled.
 * With a rendering engine, what it cannot do is logged and skipped, and only
 * its own failures stop the VM. Without one, a renderer access is a bus error,
 * and the legacy profile stops the VM too.
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "hw/mips/sgi/crime-state.h"
#include "hw/mips/sgi/crime.h"
#include "hw/mips/sgi/sgi-clock.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/rcu.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "exec/target_page.h"
#include "hw/core/cpu.h"
#include "monitor/monitor.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "system/watchdog.h"
#include "trace.h"

#define CRIME_REGISTER_SIZE 0x2000000
#define CRIME_RESOLVE_PAGE 4096
#define CRIME_FITTED_RAM (64 * MiB)
#define CRIME_OPTIONAL_RAM (128 * MiB)
#define CRIME_BANK_SIZE (128 * MiB)
#define CRIME_SMALL_BANK_SIZE (32 * MiB)
#define CRIME_BANKED_RAM (1 * GiB)
#define CRIME_LOW_RAM_SIZE CRIME_PHYS_LOW_ALIAS_BYTES
#define CRIME_HIGH_RAM CRIME_PHYS_HIGH_ALIAS_BASE
#define CRIME_HIGH_RAM_SIZE CRIME_PHYS_HIGH_ALIAS_BYTES
#define CRIME_BANK_FIELDS \
    ((uint32_t)(R_CRIME_MEM_BANK_CONTROL_SDRAM_GEOMETRY_MASK | \
                R_CRIME_MEM_BANK_CONTROL_BASE_MATCH_MASK))
#define CRIME_BANK_64_MBIT 0x100U
#define CRIME_ERROR_CPU R_CRIME_MEM_ERROR_STAT_CPU_ACCESS_MASK
#define CRIME_ERROR_READ R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_READ_MASK
#define CRIME_ERROR_WRITE R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_WRITE_MASK
#define CRIME_ERROR_RMW R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_RMW_MASK
/* CPU error status bit 2, "CPU illegal address" (1.5 spec Table 5-17). */
#define CRIME_CPU_ERROR_ADDRESS (1U << 2)
#define CRIME_FULL_RAM CRIME_PHYS_FULL_MEM_BASE
#define CRIME_NO_ECC_RAM CRIME_PHYS_NOECC_MEM_BASE
#define CRIME_NO_ECC_REPEAT (CRIME_NO_ECC_RAM + CRIME_FULL_RAM)
#define CRIME_CARRIER_SPAN (CRIME_NO_ECC_RAM + CRIME_BANKED_RAM)
#define CRIME_MACE_MASK R_CRIME_INTBIT_MACE_MASK
/* Bits 31:28 and 24:0; the rendering engine levels, 27:25, have none. */
#define CRIME_SOFTWARE_MASK 0xf1ffffffU
/* Raised only through the software register; the raw inputs show nowhere. */
#define CRIME_SOFTWARE_ONLY \
    (R_CRIME_INTBIT_SOFT0_MASK | R_CRIME_INTBIT_SOFT1_MASK)
#define CRIME_CONTROL_STORED \
    ((uint32_t)(R_CRIME_CONTROL_SYSADC_GEN_ENABLE_MASK | \
                R_CRIME_CONTROL_SYSADC_CHECK_ENABLE_MASK | \
                R_CRIME_CONTROL_WATCHDOG_ENABLE_MASK | \
                R_CRIME_CONTROL_JUICE_MODE_MASK))
#define CRIME_MEM_CONTROL_STORED \
    (R_CRIME_MEM_CONTROL_ECC_ENABLE_MASK | \
     R_CRIME_MEM_CONTROL_USE_REPL_CHECK_MASK)
#define CRIME_REFRESH_MASK 0x7ffU
/* One watchdog count is 64 timer ticks; reaching bit 19 is a timeout. */
#define CRIME_WATCHDOG_TICKS 64U
#define CRIME_WATCHDOG_TIMEOUT (1U << 19)
/* The invalid-address and ECC causes, the bits that interrupt. */
#define CRIME_MEM_ERROR_CAUSES 0x0ff00000U
/* Bits 27:20 and 18:0; bit 19 is reserved. */
#define CRIME_MEM_ERROR_STORED 0x0ff7ffffU
#define CRIME_LATCHED_INPUTS \
    (R_CRIME_INTBIT_RE_IDLE_EDGE_MASK | R_CRIME_INTBIT_RE_FULL_EDGE_MASK | \
     R_CRIME_INTBIT_RE_EMPTY_EDGE_MASK | R_CRIME_INTBIT_GBE0_MASK | \
     R_CRIME_INTBIT_GBE1_MASK | R_CRIME_INTBIT_GBE2_MASK | \
     R_CRIME_INTBIT_GBE3_MASK)
#define CRIME_LATCH_MASK (CRIME_LATCHED_INPUTS | R_CRIME_INTBIT_SYSCORERR_MASK)
#define CRIME_IB_CTL CRIME_RE_ABS(CRIME_RE_IB_CTL)
/* Every shipped writer stores 0 here, then programs the word again. */
#define CRIME_IB_RESET (CRIME_IB_CTL + 8)
/* Inputs 25 to 27; each latched form is three bits below. */
#define CRIME_RENDERER_LEVELS \
    (R_CRIME_INTBIT_RE_EMPTY_MASK | R_CRIME_INTBIT_RE_FULL_MASK | \
     R_CRIME_INTBIT_RE_IDLE_MASK)
#define CRIME_ID_REVISION 0xb1U
#define CRIME_TIMER_HZ 66666666U
/* Half the shortest idle bound in the poll-site trace (4 ms at init). */
#define CRIME_DRAIN_DEADLINE_NS (2 * SCALE_MS)
#define CRIME_BANK_BASE R_CRIME_MEM_BANK_CONTROL_BASE_MATCH_MASK
#define CRIME_BANK_LAST (A_CRIME_MEM_BANK_CONTROL + \
                         (CRIME_MEM_BANK_CONTROL_COUNT - 1) * \
                         CRIME_MEM_BANK_CONTROL_STRIDE)
#define CRIME_BANK_INDEX(offset) \
    (((offset) - A_CRIME_MEM_BANK_CONTROL) / CRIME_MEM_BANK_CONTROL_STRIDE)

static const char *const crime_drain_names[CRIME_DRAIN_REASONS] = {
    [CRIME_DRAIN_REGISTER_READ] = "register-read",
    [CRIME_DRAIN_TLB_WRITE] = "tlb-write",
    [CRIME_DRAIN_BANK_WRITE] = "bank-write",
    [CRIME_DRAIN_CPU_TAKEOVER] = "cpu-takeover",
    [CRIME_DRAIN_RESET] = "reset",
    [CRIME_DRAIN_MIGRATION] = "migration",
    [CRIME_DRAIN_DEADLINE] = "deadline",
    [CRIME_DRAIN_SCAN_OUT] = "scan-out",
};

/* Report the pending marks dirty; every engine entry ends with this. */
static void crime_flush_marks(SGICrimeState *s)
{
    if (s->mark_end) {
        sgi_ram_mark_written(s->ram_provider, s->mark_start,
                             s->mark_end - s->mark_start);
        s->mark_end = 0;
    }
}

/* One dirty report per run of stores in a page, sent after the last store. */
static void crime_mark(SGICrimeState *s, uint64_t ram, uint64_t length)
{
    if (!length) {
        return;
    }
    if (s->mark_end && ram >= s->mark_start &&
        ram >> TARGET_PAGE_BITS == (s->mark_end - 1) >> TARGET_PAGE_BITS) {
        s->mark_end = MAX(s->mark_end, ram + length);
        return;
    }
    crime_flush_marks(s);
    s->mark_start = ram;
    s->mark_end = ram + length;
}

static void crime_deadline_arm(SGICrimeState *s);

/* Drawing is on engine threads: only a bank write or CPU takeover waits. */
static void crime_iris_drain(SGICrimeState *s, CrimeDrainReason reason)
{
    bool wait = reason == CRIME_DRAIN_BANK_WRITE ||
                reason == CRIME_DRAIN_CPU_TAKEOVER;
    bool idle = sgi_crime_iris_idle(s->iris);

    trace_sgi_crime_drain(crime_drain_names[reason], !idle);
    /* A halted engine never drains, so waiting for it would only time out. */
    if (wait && !idle && !s->iris_halted) {
        idle = sgi_crime_iris_drain(s->iris, 10 * NANOSECONDS_PER_SECOND);
        if (!idle) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-crime: renderer still busy after 10 s at %s\n",
                          crime_drain_names[reason]);
        }
    }
    sgi_crime_iris_publish(s->iris);
    if (!idle && reason == CRIME_DRAIN_DEADLINE) {
        timer_del(&s->drain_deadline);
        crime_deadline_arm(s);
    }
}

/* Every drain point goes through here; the trace shows it while empty. */
static void crime_drain(SGICrimeState *s, CrimeDrainReason reason)
{
    bool pending;

    if (s->iris) {
        crime_iris_drain(s, reason);
        return;
    }
    pending = crime_engine_pending(&s->engine);
    trace_sgi_crime_drain(crime_drain_names[reason], pending);
    if (pending) {
        s->resolve_valid = false;
        crime_engine_drain(&s->engine, &s->engine_host, reason);
        crime_flush_marks(s);
        timer_del(&s->drain_deadline);
    }
}

/* Called when drawing is queued; the first queued command sets the bound. */
static void crime_deadline_arm(SGICrimeState *s)
{
    if (!timer_pending(&s->drain_deadline)) {
        int64_t when = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                       CRIME_DRAIN_DEADLINE_NS;

        trace_sgi_crime_drain_arm(when);
        timer_mod(&s->drain_deadline, when);
    }
}

static void crime_deadline_expire(void *opaque)
{
    crime_drain(opaque, CRIME_DRAIN_DEADLINE);
}

/* GBE reaches the renderer through the QOM tree: it has no link to CRIME. */
SGICrimeState *sgi_crime_find(void)
{
    Object *crime = object_resolve_path_type("", TYPE_SGI_CRIME, NULL);

    trace_sgi_crime_drain_resolve(crime != NULL);
    return crime ? SGI_CRIME(crime) : NULL;
}

void sgi_crime_drain_scan_out(SGICrimeState *crime)
{
    if (crime) {
        crime_drain(crime, CRIME_DRAIN_SCAN_OUT);
    }
}

static MemTxResult crime_transfer_fail(hwaddr offset, const char *reason)
{
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: not drawn at 0x%" HWADDR_PRIx ": %s\n",
                  (hwaddr)(CRIME_BLOCK_ADDR + offset), reason);
    vm_stop(RUN_STATE_INTERNAL_ERROR);
    return MEMTX_ERROR;
}

/* Resolve the existing decoder's FlatView without invoking its error MMIO. */
static bool crime_find_ram(SGICrimeState *s, uint64_t physical,
                           unsigned length, uint64_t *identity)
{
    uint64_t available;
    MemoryRegionSection section;
    bool valid;

    if (!(physical < CRIME_LOW_RAM_SIZE ||
          (physical >= CRIME_HIGH_RAM && physical < CRIME_FULL_RAM) ||
          (physical >= CRIME_FULL_RAM && physical < 0xc0000000ULL))) {
        return false;
    }
    section = memory_region_find(get_system_memory(), physical, length);
    available = int128_get64(section.size);
    valid = section.mr == s->ram && !section.readonly && available >= length;
    if (valid) {
        *identity = section.offset_within_region;
    }
    memory_region_unref(section.mr);
    return valid;
}

/*
 * A page that resolved whole answers every range inside it, until the next
 * engine entry: only a guest access can change the memory map.
 */
static bool crime_host_resolve(void *opaque, uint64_t physical,
                               unsigned length, uint64_t *identity)
{
    SGICrimeState *s = opaque;
    uint64_t page = physical & ~(CRIME_RESOLVE_PAGE - 1);
    uint64_t at = physical - page;

    if (!length || length > CRIME_RESOLVE_PAGE - at) {
        return crime_find_ram(s, physical, length, identity);
    }
    if (!s->resolve_valid || s->resolve_bus != page) {
        if (!crime_find_ram(s, page, CRIME_RESOLVE_PAGE,
                            &s->resolve_identity)) {
            return crime_find_ram(s, physical, length, identity);
        }
        s->resolve_bus = page;
        s->resolve_valid = true;
    }
    *identity = s->resolve_identity + at;
    return true;
}

static bool crime_host_read(void *opaque, uint64_t address, void *data,
                            unsigned length)
{
    return address_space_read(&address_space_memory, address,
                              MEMTXATTRS_UNSPECIFIED, data, length) ==
           MEMTX_OK;
}

static bool crime_host_write(void *opaque, uint64_t address, const void *data,
                             unsigned length)
{
    return address_space_write(&address_space_memory, address,
                               MEMTXATTRS_UNSPECIFIED, data, length) ==
           MEMTX_OK;
}

/*
 * A run that the provider can serve: wholly one writable RAM section, so its
 * bytes are contiguous at the RAM identity resolve returns.
 */
static bool crime_host_run(SGICrimeState *s, uint64_t bus, unsigned length,
                           SGIRamSpan *span)
{
    uint64_t identity;

    return s->ram_provider && crime_host_resolve(s, bus, length, &identity) &&
           sgi_ram_span(s->ram_provider, identity, length, span);
}

static bool crime_host_read_run(void *opaque, uint64_t bus, void *data,
                                unsigned length)
{
    SGIRamSpan span;

    if (!crime_host_run(opaque, bus, length, &span)) {
        return false;
    }
    memcpy(data, span.host, length);
    return true;
}

static bool crime_host_write_run(void *opaque, uint64_t bus, const void *data,
                                 unsigned length)
{
    SGICrimeState *s = opaque;
    SGIRamSpan span;

    if (!crime_host_run(s, bus, length, &span)) {
        return false;
    }
    memcpy(span.host, data, length);
    crime_mark(s, span.ram, length);
    return true;
}

static uint8_t *crime_host_ram_base(void *opaque, uint64_t *size)
{
    SGICrimeState *s = opaque;
    SGIRamSpan span;

    if (!s->ram_provider || !sgi_ram_span(s->ram_provider, 0, 1, &span)) {
        return NULL;
    }
    *size = memory_region_size(s->ram);
    return span.host;
}

static void crime_host_mark(void *opaque, uint64_t ram, uint64_t length)
{
    crime_mark(opaque, ram, length);
}

/* True the first time for each key, until reset. */
static bool crime_log_new(CrimeEngine *engine, uint64_t key)
{
    for (unsigned i = 0; i < engine->note_count; i++) {
        if (engine->note_seen[i] == key) {
            return false;
        }
    }
    if (engine->note_count == ARRAY_SIZE(engine->note_seen)) {
        return false;
    }
    engine->note_seen[engine->note_count++] = key;
    if (engine->note_count == ARRAY_SIZE(engine->note_seen)) {
        qemu_log_mask(LOG_UNIMP, "sgi-crime: repeated-value log full, "
                      "further values are not shown\n");
    }
    return true;
}

static void crime_host_note(void *opaque, CrimeNote note, uint64_t a,
                            uint64_t b, uint64_t c)
{
    hwaddr bus = (hwaddr)(CRIME_BLOCK_ADDR + a);

    switch (note) {
    case CRIME_NOTE_HEALTHY_MEMORY:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: healthy-memory approximation: coherent "
                      "RAM without ECC check bits or correction\n");
        break;
    case CRIME_NOTE_LINEAR_CLEAR_SUPPRESSED:
        /* The PROM's memory clear leaves every even entry 0xffffffff. */
        if (!crime_log_new(&((SGICrimeState *)opaque)->engine,
                           (uint64_t)note << 56 | a << 32 | b << 16 | c)) {
            break;
        }
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: LINEAR CLEAR suppressed %u destination pages "
                      "(validity-bit-clear=%u, outside-mask=%u)\n",
                      (unsigned)a, (unsigned)b, (unsigned)c);
        break;
    case CRIME_NOTE_GL_TRANSFER_RESERVED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: GL transfer primitive raw 0x%08x "
                      "ignores reserved bits 0x%08x\n",
                      (uint32_t)a, (uint32_t)b);
        break;
    case CRIME_NOTE_MODE_RESERVED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: %s buffer mode raw 0x%08x "
                      "ignores reserved upper bits 0x%08x\n",
                      a ? "destination" : "source", (uint32_t)b, (uint32_t)c);
        break;
    case CRIME_NOTE_FRAGMENTS_SUPPRESSED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: %s suppressed %u invalid destination "
                      "fragments\n", a == 0 ? "point" : a == 1 ? "line" :
                      a == 2 ? "triangle" : "rectangle", (unsigned)b);
        break;
    case CRIME_NOTE_TRIANGLE_UNSTIPPLED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: 2D triangle drawn unstippled, draw 0x%08x\n",
                      (uint32_t)a);
        break;
    case CRIME_NOTE_AA_LINE_WIDTH:
        if (crime_log_new(&((SGICrimeState *)opaque)->engine,
                          (uint64_t)note << 56)) {
            qemu_log_mask(LOG_UNIMP, "sgi-crime: anti-aliased line width is "
                          "not implemented, drawn two pixels wide\n");
        }
        break;
    case CRIME_NOTE_CLIP_PLANE_UNMAPPED: {
        CrimeEngine *engine = &((SGICrimeState *)opaque)->engine;

        if (!engine->clip_unmapped_reported) {
            qemu_log_mask(LOG_UNIMP, "sgi-crime: clip plane row with no "
                          "tile, treated as clipped\n");
            engine->clip_unmapped_reported = true;
        }
        break;
    }
    case CRIME_NOTE_RENDERER_WRITE_UNSUPPORTED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: unsupported renderer %u-byte write "
                      "at 0x%" HWADDR_PRIx " value 0x%" PRIx64 "\n",
                      (unsigned)b, bus, c);
        break;
    case CRIME_NOTE_RENDERER_READ_UNSUPPORTED:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: unsupported renderer %u-byte read "
                      "at 0x%" HWADDR_PRIx "\n", (unsigned)b, bus);
        break;
    case CRIME_NOTE_RENDERER_WRITE_REJECTED:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-crime: rejected renderer %u-byte write at "
                      "0x%" HWADDR_PRIx " value 0x%" PRIx64 "\n",
                      (unsigned)b, bus, c);
        break;
    case CRIME_NOTE_IFB_DIAGNOSTIC_READ:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: undefined interface-buffer diagnostic "
                      "%u-byte read at 0x%" HWADDR_PRIx "\n", (unsigned)b,
                      bus);
        break;
    case CRIME_NOTE_IFB_CONTROL_WRITE:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: opaque empty interface-buffer control "
                      "(unimplemented fields) %u-byte write at "
                      "0x%" HWADDR_PRIx " value 0x%" PRIx64 "\n",
                      (unsigned)b, bus, c);
        break;
    case CRIME_NOTE_ZERO_WRITE_NOOP:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: renderer 4-byte zero write at "
                      "0x%" HWADDR_PRIx " accepted as a no-op "
                      "(inferred reset or enable role not modeled)\n", bus);
        break;
    case CRIME_NOTE_STATUS_BANK_WRITE:
        /* IRIX stores 0 here after table loads; nothing to apply. */
        if (bus == CRIME_BLOCK_ADDR + CRIME_RE_ABS(CRIME_RE_SET_STARTPTR) &&
            b == 4 && !c) {
            break;
        }
        if (!crime_log_new(&((SGICrimeState *)opaque)->engine,
                           (uint64_t)note << 56 ^ bus << 32 ^ b << 24 ^ c)) {
            break;
        }
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: opaque engine-status-bank "
                      "(undefined semantics) %u-byte write at "
                      "0x%" HWADDR_PRIx " value 0x%" PRIx64 "\n",
                      (unsigned)b, bus, c);
        break;
    }
}

static bool crime_iris_resolve(void *opaque, uint64_t bus, uint32_t length,
                               uint64_t *ram)
{
    return crime_find_ram(opaque, bus, length, ram);
}

static void crime_iris_mark(void *opaque, uint64_t ram, uint64_t length)
{
    SGICrimeState *s = opaque;

    sgi_ram_mark_written(s->ram_provider, ram, length);
}

static void crime_iris_thread_enter(void *opaque)
{
    rcu_register_thread();
}

static void crime_iris_thread_exit(void *opaque)
{
    rcu_unregister_thread();
}

/* On an engine thread: the BH raises the idle edge from the BQL. */
static void crime_iris_busy(void *opaque, bool busy)
{
    SGICrimeState *s = opaque;

    if (busy) {
        qatomic_set(&s->iris_active, true);
    }
    qemu_bh_schedule(s->iris_bh);
}

static void crime_iris_note(void *opaque, const char *text)
{
    qemu_log_mask(LOG_UNIMP, "sgi-crime: renderer: %s\n", text);
}

static void crime_update_hardware(SGICrimeState *s);

static void crime_iris_edge(void *opaque)
{
    SGICrimeState *s = opaque;

    if (qatomic_xchg(&s->iris_active, false)) {
        if (!sgi_crime_iris_idle(s->iris)) {
            /* It went busy again: the next idle schedules this again. */
            qatomic_set(&s->iris_active, true);
        } else {
            sgi_crime_iris_publish(s->iris);
        }
    }
    crime_update_hardware(s);
}

static void crime_healthy_memory_notice(SGICrimeState *s)
{
    if (!s->engine.healthy_memory_reported) {
        crime_host_note(s, CRIME_NOTE_HEALTHY_MEMORY, 0, 0, 0);
        s->engine.healthy_memory_reported = true;
    }
}

/* Log a skipped command, or stop the VM on a failed access. */
static MemTxResult crime_engine_result(MemTxResult result,
                                       const CrimeRefusal *refusal)
{
    const uint64_t *p = refusal->params;
    char detail[256];
    char snapshot[4096];
    size_t used;

    if (!refusal->skipped) {
        if (result == MEMTX_OK || !refusal->reason) {
            return result;
        }
        return crime_transfer_fail(refusal->offset, refusal->reason);
    }
    g_snprintf(detail, sizeof(detail),
               "%s (renderer offset 0x%04x size %u value 0x%" PRIx64
               " draw 0x%08x primitive 0x%08x clip 0x%08x)",
               refusal->reason, (unsigned)(refusal->offset - CRIME_RE_BASE),
               refusal->size, refusal->value,
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_DRAWMODE)],
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_PRIMITIVE)],
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_CLIPMODE)]);
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: not drawn at 0x%" HWADDR_PRIx ": %s\n",
                  (hwaddr)(CRIME_BLOCK_ADDR + refusal->offset), detail);

    used = g_snprintf(snapshot, sizeof(snapshot),
                      "sgi-crime: skipped command's parameters "
                      "(4-byte slot offsets, 64-bit model values):\n");
    for (unsigned i = 0; i < 128; i++) {
        if (i % 8 == 0) {
            used += g_snprintf(snapshot + used, sizeof(snapshot) - used,
                               "  ");
        }
        used += g_snprintf(snapshot + used, sizeof(snapshot) - used,
                           "%s%03x=0x%016" PRIx64,
                           i % 8 ? " " : "", i * 4, p[i]);
        if (i % 8 == 7) {
            used += g_snprintf(snapshot + used, sizeof(snapshot) - used,
                               "\n");
        }
    }
    qemu_log_mask(LOG_UNIMP, "%s", snapshot);
    return result;
}

static void crime_update_irq(SGICrimeState *s)
{
    uint32_t pending = (s->hardware | s->software) & s->enable;

    if (s->legacy_software) {
        for (unsigned i = 0; i < ARRAY_SIZE(s->cpu_ip); i++) {
            qemu_set_irq(s->cpu_ip[i], i == 0 && pending);
        }
        return;
    }
    qemu_set_irq(s->cpu_ip[0], !!(pending & CRIME_IP2_CAUSES));
    qemu_set_irq(s->cpu_ip[1], !!(pending & CRIME_IP3_CAUSES));
    qemu_set_irq(s->cpu_ip[2], !!(pending & CRIME_IP4_CAUSES));
    qemu_set_irq(s->cpu_ip[3], !!(pending & CRIME_IP5_CAUSES));
    qemu_set_irq(s->cpu_ip[4], !!(pending & CRIME_IP6_CAUSES));
}

/* The error interrupts are levels, held until software clears the status. */
static uint32_t crime_error_causes(uint32_t memory_status, uint32_t cpu_status)
{
    return (memory_status & CRIME_MEM_ERROR_CAUSES ?
            R_CRIME_INTBIT_MEM_ERROR_MASK : 0) |
           (cpu_status ? R_CRIME_INTBIT_CPU_ERROR_MASK : 0);
}

/* Both engines' inputs come from the buffer level and whether they work. */
static uint32_t crime_renderer_levels(SGICrimeState *s)
{
    uint32_t level = 0;
    bool idle = true;

    /* All read 0 at reset, before software has set the thresholds. */
    if (!s->ib_programmed) {
        return 0;
    }
    if (s->iris && !sgi_crime_iris_idle(s->iris)) {
        level = sgi_crime_iris_level(s->iris);
        idle = false;
    }
    return (level <= extract32(s->ib_control, 14, 7) ?
            R_CRIME_INTBIT_RE_EMPTY_MASK : 0) |
           (level > extract32(s->ib_control, 21, 7) ?
            R_CRIME_INTBIT_RE_FULL_MASK : 0) |
           (idle ? R_CRIME_INTBIT_RE_IDLE_MASK : 0);
}

static void crime_update_hardware(SGICrimeState *s)
{
    uint32_t renderer = crime_renderer_levels(s);

    s->latched |= (s->inputs & CRIME_LATCH_MASK) | renderer >> 3;
    s->hardware = (s->inputs & ~(CRIME_LATCH_MASK | CRIME_SOFTWARE_ONLY)) |
                  s->latched | renderer |
                  crime_error_causes(s->memory_error_status,
                                     s->cpu_error_status);
    crime_update_irq(s);
}

void sgi_crime_update_mace_inputs(DeviceState *dev, uint16_t mask,
                                  uint16_t value)
{
    SGICrimeState *s = SGI_CRIME(dev);

    s->inputs = (s->inputs & ~(uint32_t)mask) | (value & mask);
    crime_update_hardware(s);
}

static void crime_mace_input(void *opaque, int n, int level)
{
    SGICrimeState *s = opaque;

    if (level) {
        s->inputs |= 1U << n;
    } else {
        s->inputs &= ~(1U << n);
    }
    crime_update_hardware(s);
}

static void crime_external_input(void *opaque, int n, int level)
{
    crime_mace_input(opaque, n + 16, level);
}

/* A level: CRIME holds a registered copy of the VICE interrupt pin. */
static void crime_vice_input(void *opaque, int n, int level)
{
    crime_mace_input(opaque, R_CRIME_INTBIT_VICE_SHIFT, level);
}

static void crime_timer_snapshot(SGICrimeState *s, int64_t now,
                                 uint32_t *count, uint32_t *fraction)
{
    int64_t elapsed_ns = now - s->timer_epoch_ns;
    uint64_t whole_seconds;
    uint64_t partial;

    if (elapsed_ns < 0) {
        elapsed_ns = 0;
    }
    whole_seconds = elapsed_ns / NANOSECONDS_PER_SECOND;
    partial = (elapsed_ns % NANOSECONDS_PER_SECOND) * CRIME_TIMER_HZ +
              s->timer_fraction;
    *count = s->timer_base + whole_seconds * CRIME_TIMER_HZ +
             partial / NANOSECONDS_PER_SECOND;
    *fraction = partial % NANOSECONDS_PER_SECOND;
}

static uint32_t crime_timer_value(SGICrimeState *s)
{
    uint32_t count, fraction;

    crime_timer_snapshot(s, sgi_clock_read_timer(),
                         &count, &fraction);
    return count;
}

static bool crime_watchdog_running(const SGICrimeState *s)
{
    return s->control & R_CRIME_CONTROL_WATCHDOG_ENABLE_MASK;
}

static uint64_t crime_watchdog_elapsed(const SGICrimeState *s)
{
    return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
                    s->watchdog_epoch_ns, CRIME_TIMER_HZ,
                    NANOSECONDS_PER_SECOND) / CRIME_WATCHDOG_TICKS;
}

/* Saving must not act on a timeout: the destination's timer takes it. */
static uint32_t crime_watchdog_saved(const SGICrimeState *s)
{
    uint32_t count = s->watchdog & R_CRIME_WATCHDOG_COUNT_MASK;

    if (!crime_watchdog_running(s)) {
        return s->watchdog;
    }
    return (s->watchdog & R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK) |
           MIN(count + crime_watchdog_elapsed(s), CRIME_WATCHDOG_TIMEOUT);
}

/* Bring the count up to now and act on the timeouts it crossed. */
static void crime_watchdog_sync(SGICrimeState *s)
{
    uint32_t count = s->watchdog & R_CRIME_WATCHDOG_COUNT_MASK;
    uint64_t steps, sum;

    if (!crime_watchdog_running(s)) {
        return;
    }
    steps = crime_watchdog_elapsed(s);
    s->watchdog_epoch_ns += muldiv64(steps * CRIME_WATCHDOG_TICKS,
                                     NANOSECONDS_PER_SECOND, CRIME_TIMER_HZ);
    sum = count + steps;
    /* The first timeout flags and restarts the count; the second resets. */
    while (sum >= CRIME_WATCHDOG_TIMEOUT) {
        sum -= CRIME_WATCHDOG_TIMEOUT;
        if (s->watchdog & R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK) {
            sum %= CRIME_WATCHDOG_TIMEOUT;
            watchdog_perform_action();
            break;
        }
        s->watchdog |= R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK;
        /* CRIME 1.1 soft-resets the processor here; 1.5 only flags it. */
        if (s->legacy_software) {
            qemu_irq_pulse(s->cpu_soft_reset);
        }
    }
    s->watchdog = (s->watchdog & R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK) |
                  sum;
}

static void crime_watchdog_arm(SGICrimeState *s)
{
    uint32_t count = s->watchdog & R_CRIME_WATCHDOG_COUNT_MASK;
    uint32_t left = count < CRIME_WATCHDOG_TIMEOUT ?
                    CRIME_WATCHDOG_TIMEOUT - count : 0;

    if (!crime_watchdog_running(s)) {
        timer_del(&s->watchdog_timer);
        return;
    }
    timer_mod(&s->watchdog_timer, s->watchdog_epoch_ns +
              muldiv64_round_up((uint64_t)left * CRIME_WATCHDOG_TICKS,
                                NANOSECONDS_PER_SECOND, CRIME_TIMER_HZ));
}

static void crime_watchdog_expire(void *opaque)
{
    SGICrimeState *s = opaque;

    crime_watchdog_sync(s);
    crime_watchdog_arm(s);
}

static bool crime_small_bank(const SGICrimeState *s, unsigned bank)
{
    return bank >= s->big_banks && bank < s->banks;
}

static void crime_update_bank_mapping(SGICrimeState *s)
{
    if (!s->alias_profile || !s->ram_aliases_initialized) {
        return;
    }

    memory_region_transaction_begin();
    for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
        memory_region_set_enabled(&s->wrong_geometry[bank], false);
        if (bank >= s->banks) {
            memory_region_set_enabled(&s->empty_bank[bank], false);
            continue;
        }
        memory_region_set_enabled(&s->bank_ram[bank], false);
        for (unsigned part = 0; crime_small_bank(s, bank) && part < 3;
             part++) {
            memory_region_set_enabled(&s->bank_wrap[bank][part], false);
        }
    }
    memory_region_set_enabled(&s->reset_low_ram, false);
    for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
        uint16_t control = s->bank_control[bank];
        bool small = crime_small_bank(s, bank);
        bool big = control & CRIME_BANK_64_MBIT;
        hwaddr address = big ? ((control >> 2) & 7) * CRIME_BANK_SIZE :
                               (control & CRIME_BANK_BASE) *
                               CRIME_SMALL_BANK_SIZE;

        if (bank >= s->banks) {
            memory_region_set_size(&s->empty_bank[bank],
                                   big ? CRIME_BANK_SIZE :
                                         CRIME_SMALL_BANK_SIZE);
            memory_region_set_address(&s->empty_bank[bank], address);
            memory_region_set_enabled(&s->empty_bank[bank], true);
        } else if (big || small) {
            memory_region_set_address(&s->bank_ram[bank], address);
            memory_region_set_enabled(&s->bank_ram[bank], true);
        } else {
            memory_region_set_address(&s->wrong_geometry[bank], address);
            memory_region_set_enabled(&s->wrong_geometry[bank],
                                      bank != 0 || !s->reset_low_ram_active);
        }
        /* A 32 MiB part under the 128 MiB geometry repeats four times. */
        for (unsigned part = 0; big && small && part < 3; part++) {
            memory_region_set_address(&s->bank_wrap[bank][part], address +
                                      (part + 1) * CRIME_SMALL_BANK_SIZE);
            memory_region_set_enabled(&s->bank_wrap[bank][part], true);
        }
    }
    memory_region_set_enabled(&s->reset_low_ram, s->reset_low_ram_active);
    memory_region_transaction_commit();
    /* After the commit, so a window that sees the bump sees the new map. */
    qatomic_inc(&s->map_generation);
}

/* The bank matches, so nothing is flagged; what it reads is unknown. */
static MemTxResult crime_unsupported_geometry(void *opaque, hwaddr offset)
{
    const uint16_t *control = opaque;
    hwaddr address = (*control & CRIME_BANK_BASE) * CRIME_SMALL_BANK_SIZE +
                      offset;

    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: unsupported 16 Mbit bank geometry at "
                  "RAM offset 0x%" HWADDR_PRIx "\n", address);
    return MEMTX_OK;
}

static MemTxResult crime_unsupported_geometry_read(void *opaque, hwaddr offset,
                                                   uint64_t *value,
                                                   unsigned size,
                                                   MemTxAttrs attrs)
{
    *value = 0;
    return crime_unsupported_geometry(opaque, offset);
}

static MemTxResult crime_unsupported_geometry_write(void *opaque,
                                                    hwaddr offset,
                                                    uint64_t value,
                                                    unsigned size,
                                                    MemTxAttrs attrs)
{
    return crime_unsupported_geometry(opaque, offset);
}

static const MemoryRegionOps crime_wrong_geometry_ops = {
    .read_with_attrs = crime_unsupported_geometry_read,
    .write_with_attrs = crime_unsupported_geometry_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8,
               .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8,
              .unaligned = true },
};

static uint64_t crime_empty_bank_read(void *opaque, hwaddr offset,
                                      unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-crime: read of an empty bank at offset "
                  "0x%" HWADDR_PRIx " returns zero\n", offset);
    return 0;
}

static void crime_empty_bank_write(void *opaque, hwaddr offset,
                                   uint64_t value, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-crime: write to an empty bank at offset "
                  "0x%" HWADDR_PRIx " dropped\n", offset);
}

/* An empty bank must complete: the PROM hangs on a bus error. */
static const MemoryRegionOps crime_empty_bank_ops = {
    .read = crime_empty_bank_read,
    .write = crime_empty_bank_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8,
               .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8,
              .unaligned = true },
};

/* Software takes one requester and one type bit: the latest miss wins. */
void sgi_crime_memory_address_error(SGICrimeState *s, hwaddr address,
                                    uint32_t status)
{
    s->memory_error_status = status;
    s->memory_error_address = address & R_CRIME_MEM_ERROR_ADDR_ADDRESS_MASK;
    crime_update_hardware(s);
}

void sgi_crime_memory_error(DeviceState *dev, hwaddr address, bool write,
                            uint8_t mace_id)
{
    sgi_crime_memory_address_error(SGI_CRIME(dev), address,
        R_CRIME_MEM_ERROR_STAT_MACE_ACCESS_MASK |
        (mace_id & R_CRIME_MEM_ERROR_STAT_MACE_ID_MASK) |
        (write ? CRIME_ERROR_WRITE : CRIME_ERROR_READ));
}

void sgi_crime_mace_dma_result(MemTxResult result, uint8_t mace_id)
{
    SGICrimeState *s = result & MEMTX_ERROR ? sgi_crime_find() : NULL;

    /* An unrecorded miss must not relabel an earlier CPU error. */
    if (s && s->miss_recorded &&
        (s->memory_error_status & CRIME_ERROR_CPU)) {
        sgi_crime_memory_error(DEVICE(s), s->memory_error_address,
                               s->memory_error_status & CRIME_ERROR_WRITE,
                               mace_id);
    }
}

bool sgi_crime_guest_access(MemTxAttrs attrs)
{
    if (attrs.debug) {
        return false;
    }
    /* With a qtest client, a QMP device stands in for the processor. */
    if (monitor_cur()) {
        return qtest_driver() &&
               object_dynamic_cast(OBJECT(monitor_cur()), TYPE_MONITOR_QMP);
    }
    /* gdb reads a stopped machine from outside any processor. */
    return current_cpu || runstate_is_running() || qtest_driver();
}

static MemTxResult crime_invalid_ram_access(SGICrimeState *s, hwaddr address,
                                            bool write, MemTxAttrs attrs)
{
    s->miss_recorded = sgi_crime_guest_access(attrs);
    if (s->miss_recorded) {
        sgi_crime_memory_address_error(s, address, CRIME_ERROR_CPU |
            (write ? CRIME_ERROR_WRITE : CRIME_ERROR_READ));
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-crime: unmatched RAM %s at offset 0x%" HWADDR_PRIx
                  "\n", write ? "write" : "read", address);
    return MEMTX_ERROR;
}

static MemTxResult crime_invalid_ram_read(void *opaque, hwaddr address,
                                          uint64_t *value, unsigned size,
                                          MemTxAttrs attrs)
{
    *value = 0;
    return crime_invalid_ram_access(opaque, address, false, attrs);
}

static MemTxResult crime_invalid_ram_write(void *opaque, hwaddr address,
                                           uint64_t value, unsigned size,
                                           MemTxAttrs attrs)
{
    return crime_invalid_ram_access(opaque, address, true, attrs);
}

static const MemoryRegionOps crime_invalid_ram_ops = {
    .read_with_attrs = crime_invalid_ram_read,
    .write_with_attrs = crime_invalid_ram_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8,
               .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8,
              .unaligned = true },
};

/*
 * An address no chip claims. Which addresses a part refuses is not
 * documented: these are the specification's reserved ranges, less the part
 * the no-ECC repeat covers.
 */
static MemTxResult crime_unclaimed_access(CrimeUnclaimed *u, hwaddr offset,
                                          MemTxAttrs attrs)
{
    SGICrimeState *s = u->crime;
    hwaddr address = u->base + offset;

    /* A CPU error: a device master has its own error path. */
    if (sgi_crime_guest_access(attrs) && (current_cpu || qtest_driver())) {
        s->cpu_error_status |= CRIME_CPU_ERROR_ADDRESS;
        s->cpu_error_address = extract64(address, 2, 32);
        crime_update_hardware(s);
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-crime: access to unclaimed address 0x%" HWADDR_PRIx
                  "\n", address);
    return MEMTX_ERROR;
}

static MemTxResult crime_unclaimed_read(void *opaque, hwaddr offset,
                                        uint64_t *value, unsigned size,
                                        MemTxAttrs attrs)
{
    *value = 0;
    return crime_unclaimed_access(opaque, offset, attrs);
}

static MemTxResult crime_unclaimed_write(void *opaque, hwaddr offset,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    return crime_unclaimed_access(opaque, offset, attrs);
}

static const MemoryRegionOps crime_unclaimed_ops = {
    .read_with_attrs = crime_unclaimed_read,
    .write_with_attrs = crime_unclaimed_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8,
               .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8,
              .unaligned = true },
};

static const struct {
    hwaddr base, size;
} crime_unclaimed_ranges[] = {
    { 0x00c0000000ULL, 0x40000000ULL },
    { 0x0300000000ULL, (1ULL << 40) - 0x0300000000ULL },
};

#define CRIME_IRIS_POLL_WAIT_NS (100 * SCALE_US)
#define CRIME_IRIS_LOOP_WAIT_NS (20 * SCALE_MS)
#define CRIME_IRIS_RETRY_NS (100 * SCALE_US)
#define CRIME_IRIS_RETRY_LIMIT_NS (10 * NANOSECONDS_PER_SECOND)

/* CRIME makes the CPU retry a read while busy; wait without the BQL. */
static bool crime_iris_read_word(SGICrimeState *s, uint32_t off, uint32_t *val)
{
    int64_t until = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) +
                    CRIME_IRIS_RETRY_LIMIT_NS;

    while (!sgi_crime_iris_read(s->iris, off, val)) {
        if (qemu_clock_get_ns(QEMU_CLOCK_REALTIME) >= until) {
            return false;
        }
        bql_unlock();
        if (sgi_crime_iris_drain(s->iris, CRIME_IRIS_RETRY_NS)) {
            g_usleep(20);
        }
        bql_lock();
    }
    return true;
}

static MemTxResult crime_iris_read(SGICrimeState *s, hwaddr offset,
                                   uint64_t *value, unsigned size)
{
    uint32_t hi, lo;

    if (s->iris_halted) {
        /* A halted engine never drains: answer from its registers, no wait. */
        sgi_crime_iris_read_halted(s->iris, offset - CRIME_RE_BASE, &hi);
        if (size == 8) {
            sgi_crime_iris_read_halted(s->iris, offset - CRIME_RE_BASE + 4,
                                       &lo);
        }
        *value = size == 4 ? hi : (uint64_t)hi << 32 | lo;
        return MEMTX_OK;
    }
    if (!sgi_crime_iris_idle(s->iris)) {
        /* A polling guest waits anyway; one that gives up early panics IRIX. */
        bql_unlock();
        sgi_crime_iris_drain(s->iris, s->iris_polled_busy ?
                             CRIME_IRIS_LOOP_WAIT_NS : CRIME_IRIS_POLL_WAIT_NS);
        bql_lock();
        s->iris_polled_busy = !sgi_crime_iris_idle(s->iris);
    }
    if (!crime_iris_read_word(s, offset - CRIME_RE_BASE, &hi) ||
        (size == 8 &&
         !crime_iris_read_word(s, offset - CRIME_RE_BASE + 4, &lo))) {
        /* A guest must not stop the machine: answer as a busy engine does. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: renderer stayed busy for a read at 0x%"
                      HWADDR_PRIx "\n", offset);
        sgi_crime_iris_read_halted(s->iris, offset - CRIME_RE_BASE, &hi);
        if (size == 8) {
            sgi_crime_iris_read_halted(s->iris, offset - CRIME_RE_BASE + 4,
                                       &lo);
        }
    }
    if (size == 4) {
        *value = hi;
        return MEMTX_OK;
    }
    *value = (uint64_t)hi << 32 | lo;
    return MEMTX_OK;
}

static MemTxResult crime_iris_write(SGICrimeState *s, hwaddr offset,
                                    uint64_t value, unsigned size)
{
    s->iris_polled_busy = false;
    if (!sgi_crime_iris_write(s->iris, offset - CRIME_RE_BASE, value,
                              size * 8)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: renderer interface buffer stayed full, "
                      "write at 0x%" HWADDR_PRIx " dropped\n", offset);
    }
    crime_deadline_arm(s);
    return MEMTX_OK;
}

static MemTxResult crime_no_renderer(SGICrimeState *s, hwaddr offset,
                                     const char *what)
{
    g_autofree char *reason = g_strdup_printf("unsupported register %s", what);

    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: unsupported %s at 0x%" HWADDR_PRIx "\n",
                  what, offset);
    return (s->functional_memory_transfer || s->legacy_software) ?
        crime_transfer_fail(offset, reason) : MEMTX_ERROR;
}

static uint64_t crime_register_value(SGICrimeState *s, hwaddr offset)
{
    if (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST) {
        unsigned bank = CRIME_BANK_INDEX(offset);

        return s->eight_128m_banks ? s->bank_control[bank] : bank;
    }
    switch (offset) {
    case A_CRIME_ID:
        return s->legacy_software ? CRIME_ID_LOW_BYTE_SHIPPED :
                                    CRIME_ID_REVISION;
    case A_CRIME_CONTROL:
        /* Bit 8 reports the CPU's byte order. */
        return (s->cpu_big_endian ? R_CRIME_CONTROL_ENDIAN_MASK : 0) |
               s->control;
    case A_CRIME_INTSTAT:
        crime_update_hardware(s);
        return s->hardware | s->software;
    case A_CRIME_INTMASK:
        return s->enable;
    case A_CRIME_SOFTINT:
        return s->software;
    case A_CRIME_HARDINT:
        crime_update_hardware(s);
        return s->hardware;
    case A_CRIME_WATCHDOG:
        crime_watchdog_sync(s);
        return s->watchdog;
    case A_CRIME_TIMER:
        return crime_timer_value(s);
    case A_CRIME_CPU_ERROR_ADDR:
        return s->cpu_error_address;
    case A_CRIME_CPU_ERROR_STAT:
        if (s->legacy_software) {
            return s->cpu_error_status;
        }
        break;
    case A_CRIME_CPU_ERROR_STAT_15:
        if (!s->legacy_software) {
            return s->cpu_error_status;
        }
        break;
    case A_CRIME_MEM_CONTROL:
        return s->engine.transfer.ecc_enable;
    case A_CRIME_MEM_REFRESH:
        return s->refresh;
    case A_CRIME_MEM_ERROR_STAT:
        return s->memory_error_status;
    case A_CRIME_MEM_ERROR_ADDR:
        return s->memory_error_address;
    case A_CRIME_MEM_ERROR_ECC_REPL:
        return s->ecc_replacement;
    case A_CRIME_VICE_ERROR_ADDR:
    case A_CRIME_MEM_ERROR_ECC_SYN:
    case A_CRIME_MEM_ERROR_ECC_CHK:
        /* No VICE error, ECC error or check-bit storage is modelled. */
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: error register 0x%" HWADDR_PRIx
                      " read as zero (approximation)\n",
                      (hwaddr)(CRIME_BLOCK_ADDR + offset));
        return 0;
    default:
        break;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: unsupported read at 0x%" HWADDR_PRIx
                  " returns zero\n", offset);
    return 0;
}

static MemTxResult crime_register_read(SGICrimeState *s, hwaddr offset,
                                       uint64_t *value, unsigned size)
{
    unsigned lane = offset & 7;
    /* The PROM loads the ID low word and each bank control as words. */
    bool known_word = size == 4 && !(offset & 3) &&
                      (offset == A_CRIME_ID + 4 ||
                       (offset >= A_CRIME_MEM_BANK_CONTROL &&
                        offset <= CRIME_BANK_LAST + 4));

    *value = 0;
    /* The specification asks for doublewords and gives no narrower answer. */
    if ((size != 8 || lane) && !s->legacy_software && !known_word) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: %u-byte read at 0x%" HWADDR_PRIx
                      " answered from its lane (approximation)\n",
                      size, offset);
    }
    if (lane + size > 8) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-crime: unaligned %u-byte read at 0x%" HWADDR_PRIx
                      " returns zero\n", size, offset);
        return MEMTX_OK;
    }
    *value = extract64(crime_register_value(s, offset - lane),
                       8 * (8 - lane - size), 8 * size);
    return MEMTX_OK;
}

static void crime_write_control(SGICrimeState *s, uint64_t value)
{
    if (value & R_CRIME_CONTROL_COLD_RESET_MASK) {
        /* Self-clearing power-on reset. */
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        return;
    }
    if (value & R_CRIME_CONTROL_SOFT_RESET_MASK) {
        /*
         * Self-clearing. The 1.5 specification does not use the bit, but
         * the PROM stores it in a loop that only a reset ends.
         */
        qemu_irq_pulse(s->cpu_soft_reset);
    }
    /* A disabled watchdog holds its count. */
    crime_watchdog_sync(s);
    if (!crime_watchdog_running(s)) {
        s->watchdog_epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
    s->control = value & CRIME_CONTROL_STORED;
    crime_watchdog_arm(s);
}

static void crime_write_bank(SGICrimeState *s, unsigned bank, uint64_t value)
{
    if (!s->eight_128m_banks) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: bank %u control write ignored by the flat "
                      "RAM profile\n", bank);
        return;
    }
    s->bank_control[bank] = value & CRIME_BANK_FIELDS;
    if (s->reset_low_ram_active) {
        s->reset_low_ram_active = false;
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: reset low-RAM approximation ended by bank "
                      "%u control write at register offset 0x%" HWADDR_PRIx
                      " value 0x%" PRIx64 "\n", bank,
                      (hwaddr)(A_CRIME_MEM_BANK_CONTROL +
                               bank * CRIME_MEM_BANK_CONTROL_STRIDE), value);
    }
    crime_update_bank_mapping(s);
}

/* The hardware accepts every write; what it does not define is dropped. */
static void crime_register_write(SGICrimeState *s, hwaddr offset,
                                 uint64_t value, unsigned size)
{
    if (size != 8 || offset & 7) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: %u-byte write at 0x%" HWADDR_PRIx
                      " value 0x%" PRIx64 " dropped\n", size, offset, value);
        return;
    }
    if (offset == A_CRIME_MEM_CONTROL ||
        (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST)) {
        crime_drain(s, CRIME_DRAIN_BANK_WRITE);
    }
    if (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST) {
        crime_write_bank(s, CRIME_BANK_INDEX(offset), value);
        return;
    }
    switch (offset) {
    case A_CRIME_CONTROL:
        crime_write_control(s, value);
        return;
    case A_CRIME_INTMASK:
        /* A kernel's sign-extended 32-bit mask is not worth a line. */
        if (value >> 32 && value != (uint64_t)(int64_t)(int32_t)value &&
            crime_log_new(&s->engine, 1ULL << 56 | value >> 32)) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-crime: ignoring interrupt-mask upper bits "
                          "0x%" PRIx32 "\n", (uint32_t)(value >> 32));
        }
        s->enable = value;
        crime_update_hardware(s);
        return;
    case A_CRIME_SOFTINT:
        s->software = value & CRIME_SOFTWARE_MASK;
        crime_update_irq(s);
        return;
    case A_CRIME_HARDINT:
        s->latched &= value;
        crime_update_hardware(s);
        return;
    case A_CRIME_WATCHDOG:
        s->watchdog = value & (R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK |
                               R_CRIME_WATCHDOG_COUNT_MASK);
        s->watchdog_epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        crime_watchdog_arm(s);
        return;
    case A_CRIME_TIMER:
        s->timer_base = value;
        s->timer_fraction = 0;
        s->timer_epoch_ns = sgi_clock_now();
        return;
    case A_CRIME_CPU_ERROR_STAT:
    case A_CRIME_CPU_ERROR_STAT_15:
        if (s->legacy_software == (offset == A_CRIME_CPU_ERROR_STAT)) {
            s->cpu_error_status = value & 7;
            crime_update_hardware(s);
            return;
        }
        break;
    case A_CRIME_MEM_CONTROL:
        s->engine.transfer.ecc_enable = value & CRIME_MEM_CONTROL_STORED;
        if (value & R_CRIME_MEM_CONTROL_ECC_ENABLE_MASK) {
            crime_healthy_memory_notice(s);
        }
        if (value & R_CRIME_MEM_CONTROL_USE_REPL_CHECK_MASK) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-crime: replacement check bits are not stored\n");
        }
        return;
    case A_CRIME_MEM_REFRESH:
        s->refresh = value & CRIME_REFRESH_MASK;
        return;
    case A_CRIME_MEM_ERROR_STAT:
        s->memory_error_status = value & CRIME_MEM_ERROR_STORED;
        crime_update_hardware(s);
        return;
    case A_CRIME_MEM_ERROR_ECC_REPL:
        s->ecc_replacement = value;
        return;
    default:
        break;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: write at 0x%" HWADDR_PRIx " value 0x%" PRIx64
                  " ignored (read-only or unimplemented)\n", offset, value);
}

/*
 * A user program reaches the renderer window: an access no engine decodes
 * is dropped there, where a refusal would stop the machine.
 */
static bool crime_renderer_lane(SGICrimeState *s, hwaddr offset,
                                unsigned size)
{
    if (offset < CRIME_RE_BASE ||
        !(s->iris || s->functional_memory_transfer || s->legacy_software) ||
        ((size == 4 || size == 8) && !(offset & (size - 1)))) {
        return false;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: %u-byte renderer access at 0x%" HWADDR_PRIx
                  " ignored\n", size, offset);
    return true;
}

static MemTxResult crime_read(void *opaque, hwaddr offset, uint64_t *value,
                              unsigned size, MemTxAttrs attrs)
{
    SGICrimeState *s = opaque;

    crime_drain(s, CRIME_DRAIN_REGISTER_READ);
    if (crime_renderer_lane(s, offset, size)) {
        *value = 0;
        return MEMTX_OK;
    }
    if (s->iris && offset >= CRIME_RE_BASE) {
        return crime_iris_read(s, offset, value, size);
    }
    if (s->functional_memory_transfer && offset >= CRIME_RE_BASE) {
        CrimeRefusal refusal;
        MemTxResult result;

        s->resolve_valid = false;
        result = crime_engine_read(&s->engine, &s->engine_host,
                                   offset, value, size, &refusal);

        return crime_engine_result(result, &refusal);
    }
    if (offset < CRIME_RE_BASE) {
        return crime_register_read(s, offset, value, size);
    }
    if (s->empty_renderer_status && offset == CRIME_RENDER_STATUS &&
        size == 4) {
        *value = CRIME_EMPTY_RENDER_STATUS;
        return MEMTX_OK;
    }
    return crime_no_renderer(s, offset, "read");
}

static MemTxResult crime_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    SGICrimeState *s = opaque;

    if (crime_renderer_lane(s, offset, size)) {
        return MEMTX_OK;
    }
    if (offset == CRIME_IB_CTL && size == 4 &&
        (s->iris || s->functional_memory_transfer)) {
        s->ib_control = value;
        s->ib_programmed = true;
        crime_update_hardware(s);
        /* A register of the buffer itself: queued, it would fill a slot. */
        if (s->iris) {
            return MEMTX_OK;
        }
    }
    if (offset == CRIME_IB_RESET && size == 4 && !value &&
        (s->iris || s->functional_memory_transfer)) {
        s->ib_control = 0;
        s->ib_programmed = false;
        crime_update_hardware(s);
        /* The legacy native engine notes the write itself. */
        if (s->iris || !s->legacy_software) {
            return MEMTX_OK;
        }
    }
    if (s->iris && offset >= CRIME_RE_BASE) {
        MemTxResult result = crime_iris_write(s, offset, value, size);

        /* A latch holds a level that only this write may see. */
        if (s->enable & (CRIME_RENDERER_LEVELS | CRIME_RENDERER_LEVELS >> 3)) {
            crime_update_hardware(s);
        }
        return result;
    }
    if (s->functional_memory_transfer && offset >= CRIME_RE_BASE) {
        CrimeRefusal refusal;
        MemTxResult result;

        if (crime_engine_tlb_access(offset, size)) {
            crime_drain(s, CRIME_DRAIN_TLB_WRITE);
        }
        s->resolve_valid = false;
        result = crime_engine_write(&s->engine, &s->engine_host,
                                    offset, value, size, &refusal);
        crime_flush_marks(s);
        if (crime_engine_pending(&s->engine)) {
            crime_deadline_arm(s);
        }

        return crime_engine_result(result, &refusal);
    }
    if (offset >= CRIME_RE_BASE) {
        return crime_no_renderer(s, offset, "write");
    }
    crime_register_write(s, offset, value, size);
    return MEMTX_OK;
}

static const MemoryRegionOps crime_ops = {
    .read_with_attrs = crime_read,
    .write_with_attrs = crime_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8,
               .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8,
              .unaligned = true },
};

static void crime_reset_enter(Object *obj, ResetType type)
{
    SGICrimeState *s = SGI_CRIME(obj);

    crime_drain(s, CRIME_DRAIN_RESET);
    crime_engine_reset(&s->engine);
    if (s->iris) {
        sgi_crime_iris_reset(s->iris);
        s->iris_halted = false;
    }
    s->latched = 0;
    s->cpu_error_status = 0;
    s->cpu_error_address = 0;
    s->enable = 0;
    s->software = 0;
    s->timer_base = 0;
    s->timer_fraction = 0;
    s->timer_epoch_ns = sgi_clock_now();
    s->memory_error_status = 0;
    s->memory_error_address = 0;
    s->control = s->legacy_software ? 0 : CRIME_CONTROL_RESET;
    s->refresh = 0;
    s->ib_control = 0;
    s->ib_programmed = false;
    s->watchdog = 0;
    timer_del(&s->watchdog_timer);
    s->engine.transfer.ecc_enable = 0;
    s->ecc_replacement = 0;
    s->reset_low_ram_active = s->reset_low_ram_approx;
    if (s->reset_low_ram_active) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: reset low-RAM approximation active for "
                      "decoder offsets [0, 0x%" HWADDR_PRIx ")\n",
                      (hwaddr)CRIME_SMALL_BANK_SIZE);
    }
    for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
        s->bank_control[bank] = bank;
    }
}

static void crime_reset_hold(Object *obj, ResetType type)
{
    SGICrimeState *s = SGI_CRIME(obj);

    crime_update_bank_mapping(s);
    crime_update_hardware(s);
}

static bool crime_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;
    int64_t now = sgi_clock_now();
    uint32_t count, fraction;

    crime_drain(s, CRIME_DRAIN_MIGRATION);
    s->incoming_watchdog = crime_watchdog_saved(s);
    s->incoming_control = s->control;
    s->incoming_refresh = s->refresh;
    s->incoming_ib_control = s->ib_control;
    s->incoming_ib_programmed = s->ib_programmed;
    memcpy(s->incoming_bank_control, s->bank_control,
           sizeof(s->bank_control));
    s->incoming_reset_low_ram_active = s->reset_low_ram_active;
    if (s->iris) {
        size_t cap = sgi_crime_iris_state_words_max();

        /* The engine is already halted at stop; its queued writes go in. */
        g_free(s->iris_state);
        s->iris_state = g_new(uint32_t, cap);
        s->iris_state_words = sgi_crime_iris_export(s->iris, s->iris_state,
                                                    cap);
        s->iris_halted = true;
        if (!s->iris_state_words) {
            g_clear_pointer(&s->iris_state, g_free);
            error_setg(errp, "sgi-crime: the iris renderer has no state");
            return false;
        }
    } else if (crime_engine_pending(&s->engine)) {
        /* The stream has no field for queued drawing, so none may remain. */
        error_setg(errp, "sgi-crime: drawing still queued after a drain");
        return false;
    }
    crime_timer_snapshot(s, now, &count, &fraction);
    s->timer_base = count;
    s->timer_fraction = fraction;
    s->timer_epoch_ns = now;
    s->incoming.hardware = s->hardware;
    s->incoming.enable = s->enable;
    s->incoming.software = s->software;
    s->incoming.timer_base = s->timer_base;
    s->incoming.timer_fraction = s->timer_fraction;
    return true;
}

/*
 * An iris engine state is a version, a register count, the registers, a count
 * of queued writes, then each write's offset, low and high word.
 */
#define CRIME_IRIS_STATE_VERSION 1
#define CRIME_IRIS_STATE_HEADER 2
#define CRIME_IRIS_WIDE (1U << 31)

static bool crime_iris_state_valid(const uint32_t *w, uint32_t n)
{
    uint32_t regs;

    if (n < CRIME_IRIS_STATE_HEADER + 1 || w[0] != CRIME_IRIS_STATE_VERSION) {
        return false;
    }
    regs = w[1];
    return regs >= CRIME_STATE_REG_WORDS &&
           regs <= n - CRIME_IRIS_STATE_HEADER - 1 &&
           n - CRIME_IRIS_STATE_HEADER - 1 - regs ==
               3ULL * w[CRIME_IRIS_STATE_HEADER + regs];
}

/* A stream from the legacy engine: its registers go into the iris engine. */
static bool crime_load_into_iris(SGICrimeState *s)
{
    size_t cap = sgi_crime_iris_state_words_max();
    g_autofree uint32_t *w = g_new(uint32_t, cap);
    size_t n;

    /* A reset engine's state supplies the layout and the other registers. */
    sgi_crime_iris_reset(s->iris);
    n = sgi_crime_iris_export(s->iris, w, cap);
    s->iris_halted = true;
    if (!crime_iris_state_valid(w, n)) {
        return false;
    }
    sgi_crime_state_to_regs(&s->incoming_render, &s->incoming_transfer,
                            w + CRIME_IRIS_STATE_HEADER);
    return sgi_crime_iris_import(s->iris, w, n);
}

/* A stream from the iris engine: its registers, then its queued writes. */
static void crime_load_from_iris(SGICrimeState *s)
{
    const uint32_t *regs = s->iris_state + CRIME_IRIS_STATE_HEADER;
    const uint32_t *queued = regs + s->iris_state[1];

    sgi_crime_state_from_regs(regs, s->legacy_software,
                              s->functional_memory_transfer,
                              &s->engine.render, &s->engine.transfer);
    for (uint32_t i = 0; i < queued[0]; i++) {
        const uint32_t *e = queued + 1 + 3 * i;
        uint32_t offset = e[0] & ~CRIME_IRIS_WIDE;
        CrimeRefusal refusal = {};
        MemTxResult result;

        s->resolve_valid = false;
        result = crime_engine_write(&s->engine, &s->engine_host,
                                    CRIME_RE_BASE + offset,
                                    (uint64_t)e[2] << 32 | e[1],
                                    e[0] & CRIME_IRIS_WIDE ? 8 : 4, &refusal);
        if (refusal.skipped) {
            /* The engine counts it as logged, so log it here. */
            crime_engine_result(result, &refusal);
        } else if (result != MEMTX_OK) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-crime: queued write at 0x%x not carried out: "
                          "%s\n", offset,
                          refusal.reason ? refusal.reason : "bus error");
        }
        crime_flush_marks(s);
    }
}

static int crime_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    CrimeMigrationState *incoming = &s->incoming;
    CrimeProfileState *profile = &s->incoming_profile;
    uint32_t hardware;

    if (!s->transfer_state_received || !s->profile_state_received ||
        !s->render_state_received || !s->ecc_state_received ||
        (s->eight_128m_banks && !s->bank_state_received) ||
        !s->system_state_received) {
        return -EINVAL;
    }
    if (incoming->software & ~CRIME_SOFTWARE_MASK) {
        return -EINVAL;
    }
    if (incoming->timer_fraction >= NANOSECONDS_PER_SECOND) {
        return -EINVAL;
    }
    profile->latched |= profile->inputs & CRIME_LATCH_MASK;
    hardware = (profile->inputs & ~(CRIME_LATCH_MASK | CRIME_SOFTWARE_ONLY)) |
               profile->latched |
               crime_error_causes(profile->memory_error_status,
                                  profile->cpu_error_status);
    /* The renderer levels are derived, not stored. */
    if (((hardware ^ incoming->hardware) & ~CRIME_RENDERER_LEVELS) ||
        profile->memory_error_status != s->incoming_memory_error_status ||
        profile->memory_error_address != s->incoming_memory_error_address) {
        return -EINVAL;
    }
    /* Last check: the engine is changed only by a stream accepted so far. */
    if (s->iris && s->iris_state_received) {
        if (!sgi_crime_iris_import(s->iris, s->iris_state,
                                   s->iris_state_words)) {
            error_report("sgi-crime: the iris renderer did not take the "
                         "x-engine=iris state");
            return -EINVAL;
        }
        s->iris_halted = true;
        g_clear_pointer(&s->iris_state, g_free);
    } else if (s->iris && !crime_load_into_iris(s)) {
        error_report("sgi-crime: the iris renderer did not take the "
                     "registers of an x-engine=legacy state");
        return -EINVAL;
    }
    s->control = s->incoming_control;
    s->refresh = s->incoming_refresh;
    s->ib_control = s->incoming_ib_control;
    s->ib_programmed = s->incoming_ib_programmed;
    if (s->bank_state_received) {
        memcpy(s->bank_control, s->incoming_bank_control,
               sizeof(s->bank_control));
        s->reset_low_ram_active = s->incoming_reset_low_ram_active;
    }
    s->inputs = profile->inputs;
    s->latched = profile->latched;
    s->cpu_error_address = profile->cpu_error_address;
    s->cpu_error_status = profile->cpu_error_status;
    s->memory_error_status = profile->memory_error_status;
    s->memory_error_address = profile->memory_error_address;
    s->hardware = incoming->hardware;
    s->enable = incoming->enable;
    s->software = incoming->software;
    s->timer_base = incoming->timer_base;
    s->timer_fraction = incoming->timer_fraction;
    s->engine.transfer = s->incoming_transfer;
    s->ecc_replacement = s->incoming_ecc_replacement;
    s->engine.render = s->incoming_render;
    s->engine.healthy_memory_reported = false;
    s->engine.clip_unmapped_reported = false;
    s->engine.skip_count = 0;
    s->engine.render_mode_reported = 0;
    s->engine.note_count = 0;
    s->timer_epoch_ns = sgi_clock_now();
    s->watchdog = s->incoming_watchdog;
    s->watchdog_epoch_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    crime_watchdog_arm(s);
    crime_update_bank_mapping(s);
    if (s->iris && !s->iris_state_received) {
        /* The iris engine holds the registers now. */
        memset(&s->engine.render, 0, sizeof(s->engine.render));
        s->engine.transfer = (CrimeTransferState) {
            .ecc_enable = s->incoming_transfer.ecc_enable,
        };
    }
    if (!s->iris && s->iris_state_received) {
        crime_load_from_iris(s);
        g_clear_pointer(&s->iris_state, g_free);
    }
    /* The levels follow this side's engine, not the one that was saved. */
    crime_update_hardware(s);
    return 0;
}

static bool crime_transfer_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;

    s->incoming_transfer = s->engine.transfer;
    s->incoming_memory_error_status = s->memory_error_status;
    s->incoming_memory_error_address = s->memory_error_address;
    return true;
}

static int crime_transfer_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    CrimeTransferState *incoming = &s->incoming_transfer;

    if (incoming->ecc_enable > CRIME_MEM_CONTROL_STORED ||
        (!s->legacy_software && incoming->parameter[2]) ||
        (s->incoming_memory_error_status & ~CRIME_MEM_ERROR_STORED) ||
        s->incoming_memory_error_address >
            R_CRIME_MEM_ERROR_ADDR_ADDRESS_MASK) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(incoming->tlb); i++) {
        if (!s->functional_memory_transfer && incoming->tlb[i]) {
            return -EINVAL;
        }
    }
    if (!s->functional_memory_transfer) {
        for (unsigned i = 0; i < ARRAY_SIZE(incoming->parameter); i++) {
            if (incoming->parameter[i]) {
                return -EINVAL;
            }
        }
    }
    if (!s->legacy_software || !s->functional_memory_transfer) {
        for (unsigned i = 0; i < ARRAY_SIZE(incoming->clip); i++) {
            if (incoming->clip[i]) {
                return -EINVAL;
            }
        }
    }
    s->transfer_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_transfer = {
    .name = TYPE_SGI_CRIME "/linear-transfer",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = crime_transfer_pre_save,
    .post_load = crime_transfer_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(transfer_policy, SGICrimeState),
        VMSTATE_UINT8_EQUAL(interface_revision, SGICrimeState),
        VMSTATE_UINT64_ARRAY(incoming_transfer.tlb, SGICrimeState, 32),
        VMSTATE_UINT32_ARRAY(incoming_transfer.parameter, SGICrimeState, 10),
        VMSTATE_UINT64(incoming_transfer.ecc_enable, SGICrimeState),
        VMSTATE_UINT32(incoming_memory_error_status, SGICrimeState),
        VMSTATE_UINT32(incoming_memory_error_address, SGICrimeState),
        VMSTATE_UINT64_ARRAY(incoming_transfer.clip, SGICrimeState, 4),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_profile_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;
    CrimeProfileState *profile = &s->incoming_profile;

    profile->inputs = s->inputs;
    profile->latched = s->latched;
    profile->cpu_error_address = s->cpu_error_address;
    profile->cpu_error_status = s->cpu_error_status;
    profile->memory_error_status = s->memory_error_status;
    profile->memory_error_address = s->memory_error_address;
    return true;
}

static int crime_profile_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    CrimeProfileState *profile = &s->incoming_profile;

    if ((profile->latched & ~CRIME_LATCH_MASK) ||
        (profile->cpu_error_status & ~7U) ||
        profile->cpu_error_address > UINT32_MAX ||
        (profile->memory_error_status & ~CRIME_MEM_ERROR_STORED) ||
        profile->memory_error_address >
            R_CRIME_MEM_ERROR_ADDR_ADDRESS_MASK) {
        return -EINVAL;
    }
    s->profile_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_profile = {
    .name = TYPE_SGI_CRIME "/profile",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = crime_profile_pre_save,
    .post_load = crime_profile_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(profile_id, SGICrimeState),
        VMSTATE_UINT8_EQUAL(transfer_policy, SGICrimeState),
        VMSTATE_UINT8_EQUAL(configuration, SGICrimeState),
        VMSTATE_UINT32(incoming_profile.inputs, SGICrimeState),
        VMSTATE_UINT32(incoming_profile.latched, SGICrimeState),
        VMSTATE_UINT64(incoming_profile.cpu_error_address, SGICrimeState),
        VMSTATE_UINT32(incoming_profile.cpu_error_status, SGICrimeState),
        VMSTATE_UINT32(incoming_profile.memory_error_status, SGICrimeState),
        VMSTATE_UINT32(incoming_profile.memory_error_address, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_render_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;

    s->incoming_render = s->engine.render;
    return true;
}

static int crime_render_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    CrimeRenderState *incoming = &s->incoming_render;
    bool active = s->legacy_software && s->functional_memory_transfer;

    for (unsigned i = 0; i < ARRAY_SIZE(incoming->tlb); i++) {
        if (!active && incoming->tlb[i]) {
            return -EINVAL;
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(incoming->texture); i++) {
        if (!active && incoming->texture[i]) {
            return -EINVAL;
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(incoming->parameter); i++) {
        unsigned reg_size = 0;
        bool reg = crime_engine_register(i * 4, &reg_size);
        uint64_t value = incoming->parameter[i];

        if ((!active && value) || (!reg && value) ||
            (reg && reg_size == 4 && value >> 32)) {
            return -EINVAL;
        }
    }
    if (incoming->ifb_head >= 64 || (!active && incoming->ifb_head)) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(incoming->ifb_data); i++) {
        if (!active && (incoming->ifb_data[i] || incoming->ifb_address[i])) {
            return -EINVAL;
        }
    }
    s->render_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_render = {
    .name = TYPE_SGI_CRIME "/renderer",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = crime_render_pre_save,
    .post_load = crime_render_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(incoming_render.tlb, SGICrimeState, 192),
        VMSTATE_UINT64_ARRAY(incoming_render.parameter, SGICrimeState, 128),
        VMSTATE_UINT64_ARRAY(incoming_render.texture, SGICrimeState, 28),
        VMSTATE_UINT64_ARRAY(incoming_render.ifb_data, SGICrimeState, 64),
        VMSTATE_UINT64_ARRAY(incoming_render.ifb_address, SGICrimeState, 64),
        VMSTATE_UINT8(incoming_render.ifb_head, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_ecc_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;

    s->incoming_ecc_replacement = s->ecc_replacement;
    return true;
}

static int crime_ecc_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    if (s->incoming_ecc_replacement > UINT8_MAX) {
        return -EINVAL;
    }
    s->ecc_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_ecc = {
    .name = TYPE_SGI_CRIME "/ecc-replacement",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = crime_ecc_pre_save,
    .post_load = crime_ecc_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(incoming_ecc_replacement, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static int crime_system_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    if ((s->incoming_control & ~CRIME_CONTROL_STORED) ||
        (s->incoming_watchdog &
         ~(R_CRIME_WATCHDOG_WARM_RESET_TIMEOUT_MASK |
                         R_CRIME_WATCHDOG_COUNT_MASK)) ||
        s->incoming_refresh > CRIME_REFRESH_MASK) {
        return -EINVAL;
    }
    s->system_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_system = {
    .name = TYPE_SGI_CRIME "/system",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = crime_system_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(incoming_control, SGICrimeState),
        VMSTATE_UINT16(incoming_refresh, SGICrimeState),
        VMSTATE_UINT32(incoming_watchdog, SGICrimeState),
        VMSTATE_UINT32(incoming_ib_control, SGICrimeState),
        VMSTATE_BOOL(incoming_ib_programmed, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_banks_needed(void *opaque)
{
    return ((SGICrimeState *)opaque)->eight_128m_banks;
}

static int crime_banks_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    for (unsigned i = 0; i < SGI_CRIME_BANK_COUNT; i++) {
        if (s->incoming_bank_control[i] & ~CRIME_BANK_FIELDS) {
            return -EINVAL;
        }
    }
    if (s->incoming_reset_low_ram_active && !s->reset_low_ram_approx) {
        return -EINVAL;
    }
    s->bank_state_received = true;
    return 0;
}

static const VMStateDescription vmstate_crime_banks = {
    .name = TYPE_SGI_CRIME "/banks",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = crime_banks_needed,
    .post_load = crime_banks_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16_ARRAY(incoming_bank_control, SGICrimeState,
                             SGI_CRIME_BANK_COUNT),
        VMSTATE_BOOL(incoming_reset_low_ram_active, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_iris_needed(void *opaque)
{
    return SGI_CRIME(opaque)->iris;
}

static int crime_iris_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    /* crime_post_load applies it once the whole stream is accepted. */
    s->iris_state_received =
        crime_iris_state_valid(s->iris_state, s->iris_state_words);
    if (!s->iris_state_received) {
        error_report("sgi-crime: the x-engine=iris state is not a version "
                     "and length this device can read");
    }
    return s->iris_state_received ? 0 : -EINVAL;
}

static bool crime_iris_state_words_ok(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    return s->iris_state_words &&
           s->iris_state_words <= sgi_crime_iris_state_words_max();
}

static const VMStateDescription vmstate_crime_iris = {
    .name = TYPE_SGI_CRIME "/iris",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = crime_iris_needed,
    .post_load = crime_iris_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(iris_state_words, SGICrimeState),
        VMSTATE_VALIDATE("iris state size", crime_iris_state_words_ok),
        VMSTATE_VARRAY_UINT32_ALLOC(iris_state, SGICrimeState,
                                    iris_state_words, 0, vmstate_info_uint32,
                                    uint32_t),
        VMSTATE_END_OF_LIST()
    },
};

static void crime_post_save(void *opaque)
{
    SGICrimeState *s = opaque;

    g_clear_pointer(&s->iris_state, g_free);
}

/* Stop halts the engine and publishes its writes; resume starts it again. */
static void crime_iris_vm_state(void *opaque, bool running, RunState state)
{
    SGICrimeState *s = opaque;

    if (running) {
        sgi_crime_iris_start(s->iris);
    } else {
        /* xp, pmemsave, gdb and dumps read RAM without reaching the device. */
        if (state != RUN_STATE_FINISH_MIGRATE &&
            !sgi_crime_iris_drain(s->iris, 10 * NANOSECONDS_PER_SECOND)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-crime: renderer still busy after 10 s at stop\n");
        }
        sgi_crime_iris_halt(s->iris);
    }
    s->iris_halted = !running;
}

static int crime_pre_load(void *opaque)
{
    SGICrimeState *s = opaque;

    /* A rejected stream leaves its words behind. */
    g_clear_pointer(&s->iris_state, g_free);
    s->iris_state_received = false;
    s->bank_state_received = false;
    s->system_state_received = false;
    s->transfer_state_received = false;
    s->profile_state_received = false;
    s->render_state_received = false;
    s->ecc_state_received = false;
    return 0;
}

static const VMStateDescription vmstate_crime = {
    .name = TYPE_SGI_CRIME,
    .version_id = 2,
    .minimum_version_id = 2,
    .pre_save_errp = crime_pre_save,
    .post_save = crime_post_save,
    .pre_load = crime_pre_load,
    .post_load = crime_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(incoming.hardware, SGICrimeState),
        VMSTATE_UINT32(incoming.enable, SGICrimeState),
        VMSTATE_UINT32(incoming.software, SGICrimeState),
        VMSTATE_UINT32(incoming.timer_base, SGICrimeState),
        VMSTATE_UINT32(incoming.timer_fraction, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_crime_transfer,
        &vmstate_crime_profile,
        &vmstate_crime_render,
        &vmstate_crime_ecc,
        &vmstate_crime_system,
        &vmstate_crime_banks,
        &vmstate_crime_iris,
        NULL
    },
};

static bool crime_iris_start(SGICrimeState *s, Error **errp)
{
    SGIRamSpan span;

    if (!s->ram_provider || !sgi_ram_span(s->ram_provider, 0, 1, &span)) {
        error_setg(errp, "sgi-crime x-engine=iris needs plain writable RAM");
        return false;
    }
    s->map_generation = 1;
    s->iris_bh = qemu_bh_new_guarded(crime_iris_edge, s,
                                     &DEVICE(s)->mem_reentrancy_guard);
    s->iris_host = (CrimeIrisHost) {
        .opaque = s,
        .ram = span.host,
        .ram_size = memory_region_size(s->ram),
        .map_generation = &s->map_generation,
        .resolve = crime_iris_resolve,
        .mark = crime_iris_mark,
        .thread_enter = crime_iris_thread_enter,
        .thread_exit = crime_iris_thread_exit,
        .busy = crime_iris_busy,
        .note = crime_iris_note,
    };
    s->iris = sgi_crime_iris_new(&s->iris_host, s->iris_threads);
    if (!s->iris) {
        error_setg(errp, "sgi-crime: the iris renderer has no RAM window");
        return false;
    }
    g_assert(sgi_crime_iris_state_words_max() ==
             SGI_CRIME_IRIS_STATE_WORDS_MAX);
    if (s->iris_transfer_lag_us) {
        sgi_crime_iris_set_transfer_lag(s->iris, s->iris_transfer_lag_us);
    }
    s->iris_vm_state = qemu_add_vm_change_state_handler(crime_iris_vm_state,
                                                        s);
    return true;
}

static void crime_realize(DeviceState *dev, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(dev);
    uint64_t ram_size;
    uint64_t big_banks, small_banks;
    const char *variable;
    uint64_t low, high;

#ifndef CONFIG_HAVE_SGI_GPU
    if (s->iris_selected) {
        error_setg(errp, "sgi-crime x-engine=iris is not in this build: it "
                   "needs the SGI GPU back end (--enable-sgi-gpu)");
        return;
    }
#endif
    if (s->iris_selected && !s->functional_memory_transfer) {
        error_setg(errp, "sgi-crime x-engine=iris needs "
                   "functional-memory-transfer=on");
        return;
    }
    if (s->iris_selected && HOST_BIG_ENDIAN) {
        /* The plain-layout kernels read guest words in host order. */
        error_setg(errp, "sgi-crime x-engine=iris needs a little-endian host");
        return;
    }

    if (!sgi_crime_wide_check(&variable, &low, &high)) {
        error_setg(errp, "sgi-crime: %s is \"%s\", not a whole number from "
                   "%" PRIu64 " to %" PRIu64, variable, getenv(variable),
                   low, high);
        return;
    }
    s->profile_id = s->legacy_software ? 1 : 0;
    s->configuration = s->empty_renderer_status | (s->prom_id_word << 1) |
                       (s->eight_128m_banks << 2) |
                       (s->reset_low_ram_approx << 3) |
                       (!s->cpu_big_endian << 4);
    s->transfer_policy = s->functional_memory_transfer ? 1 : 0;
    s->engine.legacy_software = s->legacy_software;
    s->engine.functional = s->functional_memory_transfer;
    s->engine_host = (CrimeEngineHost) {
        .opaque = s,
        .resolve = crime_host_resolve,
        .read = crime_host_read,
        .write = crime_host_write,
        .note = crime_host_note,
        .read_run = crime_host_read_run,
        .write_run = crime_host_write_run,
        .ram_base = crime_host_ram_base,
        .mark = crime_host_mark,
    };
    if (s->functional_memory_transfer && s->empty_renderer_status) {
        error_setg(errp, "sgi-crime functional-memory-transfer conflicts with "
                   "empty-renderer-status");
        return;
    }
    if (s->functional_memory_transfer && !s->ram) {
        error_setg(errp, "sgi-crime functional-memory-transfer requires RAM");
        return;
    }
    if (s->interface_revision != 1) {
        error_setg(errp, "sgi-crime supports only interface revision 1");
        return;
    }
    if (s->reset_low_ram_approx && !s->eight_128m_banks) {
        error_setg(errp, "sgi-crime reset low-RAM approximation requires "
                   "eight 128 MiB banks");
        return;
    }
    if (s->decoded_carrier && !s->eight_128m_banks) {
        error_setg(errp, "sgi-crime decoded carrier requires eight "
                   "128 MiB banks");
        return;
    }
    if (!s->decoded_carrier && s->decoded_base) {
        error_setg(errp, "sgi-crime decoded base requires a carrier");
        return;
    }
    if (!s->ram) {
        if (s->eight_128m_banks) {
            error_setg(errp, "sgi-crime eight 128 MiB banks require RAM");
        }
        return;
    }
    ram_size = memory_region_size(s->ram);
    big_banks = ram_size / CRIME_BANK_SIZE;
    small_banks = ram_size % CRIME_BANK_SIZE / CRIME_SMALL_BANK_SIZE;
    if (!memory_region_is_ram(s->ram) ||
        (s->eight_128m_banks &&
         (!ram_size || ram_size % CRIME_SMALL_BANK_SIZE ||
          big_banks + small_banks > SGI_CRIME_BANK_COUNT)) ||
        (!s->eight_128m_banks && ram_size != CRIME_FITTED_RAM &&
         ram_size != CRIME_OPTIONAL_RAM)) {
        if (s->eight_128m_banks) {
            error_setg(errp, "sgi-crime RAM must fill at most eight banks "
                       "of 128 or 32 MiB");
        } else {
            error_setg(errp, "sgi-crime requires a 64 or 128 MiB RAM region "
                       "for the synthetic fit");
        }
        return;
    }
    if (memory_region_is_rom(s->ram)) {
        error_setg(errp, "sgi-crime requires writable RAM");
        return;
    }
    if (s->decoded_carrier) {
        if (s->decoded_carrier->alias ||
            s->decoded_carrier->terminates) {
            error_setg(errp, "sgi-crime decoded carrier must be a "
                       "memory container");
            return;
        }
        if (s->decoded_base > UINT64_MAX - CRIME_CARRIER_SPAN ||
            memory_region_size(s->decoded_carrier) <
            s->decoded_base + CRIME_CARRIER_SPAN) {
            error_setg(errp, "sgi-crime decoded carrier does not cover "
                       "all RAM views");
            return;
        }
    }
    if (s->ram_aliases_initialized &&
        (s->ram != s->alias_target ||
         s->eight_128m_banks != s->alias_profile ||
         s->decoded_carrier != s->alias_carrier ||
         s->decoded_base != s->alias_base)) {
        error_setg(errp, "sgi-crime RAM backing, bank profile or decoded "
                   "carrier cannot change after realize");
        return;
    }
    if (!s->ram_aliases_initialized) {
        MemoryRegion *target = s->ram;
        uint64_t size = ram_size;

        if (s->eight_128m_banks) {
            memory_region_init(&s->decoded_ram, OBJECT(dev),
                               "sgi-crime.decoded-ram", CRIME_BANKED_RAM);
            memory_region_init_io(&s->invalid_ram, OBJECT(dev),
                                  &crime_invalid_ram_ops, s,
                                  "sgi-crime.invalid-ram", CRIME_BANKED_RAM);
            memory_region_add_subregion_overlap(&s->decoded_ram, 0,
                                                &s->invalid_ram, -1);
            memory_region_init(&s->ram_banks, OBJECT(dev),
                               "sgi-crime.ram-banks", CRIME_BANKED_RAM);
            memory_region_add_subregion(&s->decoded_ram, 0, &s->ram_banks);
            memory_region_init_alias(&s->reset_low_ram, OBJECT(dev),
                                     "sgi-crime.reset-low-ram", s->ram, 0,
                                     CRIME_SMALL_BANK_SIZE);
            memory_region_set_enabled(&s->reset_low_ram, false);
            memory_region_add_subregion_overlap(&s->ram_banks, 0,
                                                &s->reset_low_ram,
                                                SGI_CRIME_BANK_COUNT);
            s->big_banks = big_banks;
            s->banks = big_banks + small_banks;
            for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
                g_autofree char *name =
                    g_strdup_printf("sgi-crime.bank%u", bank);
                g_autofree char *guard_name =
                    g_strdup_printf("sgi-crime.bank%u-geometry", bank);
                int priority = SGI_CRIME_BANK_COUNT - bank;

                if (bank < s->banks) {
                    bool small = crime_small_bank(s, bank);
                    uint64_t bank_size = small ? CRIME_SMALL_BANK_SIZE :
                                                 CRIME_BANK_SIZE;
                    uint64_t start = small ?
                        s->big_banks * CRIME_BANK_SIZE +
                        (bank - s->big_banks) * CRIME_SMALL_BANK_SIZE :
                        bank * CRIME_BANK_SIZE;

                    memory_region_init_alias(&s->bank_ram[bank], OBJECT(dev),
                                             name, s->ram, start, bank_size);
                    memory_region_set_enabled(&s->bank_ram[bank], false);
                    memory_region_add_subregion_overlap(
                        &s->ram_banks, 0, &s->bank_ram[bank], priority);
                    for (unsigned part = 0; small && part < 3; part++) {
                        g_autofree char *wrap =
                            g_strdup_printf("%s-wrap%u", name, part);

                        memory_region_init_alias(&s->bank_wrap[bank][part],
                                                 OBJECT(dev), wrap, s->ram,
                                                 start,
                                                 CRIME_SMALL_BANK_SIZE);
                        memory_region_set_enabled(&s->bank_wrap[bank][part],
                                                  false);
                        memory_region_add_subregion_overlap(
                            &s->ram_banks, 0, &s->bank_wrap[bank][part],
                            priority);
                    }
                } else {
                    memory_region_init_io(&s->empty_bank[bank], OBJECT(dev),
                                          &crime_empty_bank_ops, s, name,
                                          CRIME_BANK_SIZE);
                    memory_region_set_enabled(&s->empty_bank[bank], false);
                    memory_region_add_subregion_overlap(
                        &s->ram_banks, 0, &s->empty_bank[bank], priority);
                }
                memory_region_init_io(&s->wrong_geometry[bank], OBJECT(dev),
                                      &crime_wrong_geometry_ops,
                                      &s->bank_control[bank], guard_name,
                                      CRIME_SMALL_BANK_SIZE);
                memory_region_set_enabled(&s->wrong_geometry[bank], false);
                memory_region_add_subregion_overlap(
                    &s->ram_banks, 0, &s->wrong_geometry[bank], priority);
                s->bank_control[bank] = bank;
            }
            target = &s->decoded_ram;
            size = CRIME_BANKED_RAM;
            memory_region_init_alias(&s->high_ram, OBJECT(dev),
                                     "sgi-crime.high-ram", target,
                                     CRIME_HIGH_RAM_SIZE,
                                     CRIME_HIGH_RAM_SIZE);
            if (s->decoded_carrier) {
                memory_region_init_alias(&s->carrier_low_ram, OBJECT(dev),
                                         "sgi-crime.carrier-low-ram",
                                         target, 0, CRIME_LOW_RAM_SIZE);
                memory_region_init_alias(&s->carrier_high_ram, OBJECT(dev),
                                         "sgi-crime.carrier-high-ram",
                                         target, CRIME_HIGH_RAM_SIZE,
                                         CRIME_HIGH_RAM_SIZE);
                memory_region_init_alias(&s->carrier_full_ram, OBJECT(dev),
                                         "sgi-crime.carrier-full-ram",
                                         target, 0, CRIME_BANKED_RAM);
                memory_region_init_alias(&s->carrier_no_ecc_ram, OBJECT(dev),
                                         "sgi-crime.carrier-no-ecc-ram",
                                         target, 0, CRIME_BANKED_RAM);
                s->carrier_aliases_initialized = true;
            }
        }
        memory_region_init_alias(&s->low_ram, OBJECT(dev),
                                 "sgi-crime.low-ram", target, 0,
                                 s->eight_128m_banks ?
                                 CRIME_LOW_RAM_SIZE : size);
        memory_region_init_alias(&s->full_ram, OBJECT(dev),
                                 "sgi-crime.full-ram", target, 0, size);
        memory_region_init_alias(&s->no_ecc_ram, OBJECT(dev),
                                 "sgi-crime.no-ecc-ram", target, 0, size);
        /* IRIX sets address bit 31 on full-window pages to skip ECC checks. */
        memory_region_init_alias(&s->no_ecc_repeat, OBJECT(dev),
                                 "sgi-crime.no-ecc-repeat", target, 0, size);
        for (unsigned i = 0; i < ARRAY_SIZE(s->unclaimed); i++) {
            s->unclaimed[i].crime = s;
            s->unclaimed[i].base = crime_unclaimed_ranges[i].base;
            memory_region_init_io(&s->unclaimed[i].mr, OBJECT(dev),
                                  &crime_unclaimed_ops, &s->unclaimed[i],
                                  "sgi-crime.unclaimed",
                                  crime_unclaimed_ranges[i].size);
        }
        s->alias_target = s->ram;
        s->alias_profile = s->eight_128m_banks;
        s->alias_carrier = s->decoded_carrier;
        s->alias_base = s->decoded_base;
        s->ram_aliases_initialized = true;
    }
    memory_region_add_subregion(get_system_memory(), 0, &s->low_ram);
    if (s->eight_128m_banks) {
        memory_region_add_subregion(get_system_memory(), CRIME_HIGH_RAM,
                                    &s->high_ram);
    }
    memory_region_add_subregion(get_system_memory(), CRIME_FULL_RAM,
                                &s->full_ram);
    memory_region_add_subregion(get_system_memory(), CRIME_NO_ECC_RAM,
                                &s->no_ecc_ram);
    memory_region_add_subregion(get_system_memory(), CRIME_NO_ECC_REPEAT,
                                &s->no_ecc_repeat);
    for (unsigned i = 0; i < ARRAY_SIZE(s->unclaimed); i++) {
        memory_region_add_subregion_overlap(get_system_memory(),
                                            s->unclaimed[i].base,
                                            &s->unclaimed[i].mr, -1);
    }
    if (s->decoded_carrier) {
        memory_region_add_subregion(s->decoded_carrier, s->decoded_base,
                                    &s->carrier_low_ram);
        memory_region_add_subregion(s->decoded_carrier,
                                    s->decoded_base + CRIME_HIGH_RAM,
                                    &s->carrier_high_ram);
        memory_region_add_subregion(s->decoded_carrier,
                                    s->decoded_base + CRIME_FULL_RAM,
                                    &s->carrier_full_ram);
        memory_region_add_subregion(s->decoded_carrier,
                                    s->decoded_base + CRIME_NO_ECC_RAM,
                                    &s->carrier_no_ecc_ram);
    }
    s->ram_aliases_mapped = true;
    /* Optional: without it the renderer keeps to single accesses. */
    s->ram_provider = sgi_ram_provider_new(s->ram);
    if (s->iris_selected && !crime_iris_start(s, errp)) {
        return;
    }
}

static void crime_unrealize(DeviceState *dev)
{
    SGICrimeState *s = SGI_CRIME(dev);

    timer_del(&s->drain_deadline);
    if (s->iris) {
        /* Ends the engine's threads: they draw through the provider. */
        qemu_del_vm_change_state_handler(s->iris_vm_state);
        s->iris_vm_state = NULL;
        g_clear_pointer(&s->iris, sgi_crime_iris_free);
        g_clear_pointer(&s->iris_state, g_free);
        qemu_bh_delete(s->iris_bh);
        s->iris_bh = NULL;
    }
    g_clear_pointer(&s->ram_provider, sgi_ram_provider_free);
    if (s->carrier_aliases_initialized) {
        if (s->carrier_no_ecc_ram.container) {
            memory_region_del_subregion(s->carrier_no_ecc_ram.container,
                                        &s->carrier_no_ecc_ram);
        }
        if (s->carrier_full_ram.container) {
            memory_region_del_subregion(s->carrier_full_ram.container,
                                        &s->carrier_full_ram);
        }
        if (s->carrier_high_ram.container) {
            memory_region_del_subregion(s->carrier_high_ram.container,
                                        &s->carrier_high_ram);
        }
        if (s->carrier_low_ram.container) {
            memory_region_del_subregion(s->carrier_low_ram.container,
                                        &s->carrier_low_ram);
        }
    }
    if (s->ram_aliases_mapped) {
        for (unsigned i = 0; i < ARRAY_SIZE(s->unclaimed); i++) {
            memory_region_del_subregion(get_system_memory(),
                                        &s->unclaimed[i].mr);
        }
        memory_region_del_subregion(get_system_memory(), &s->no_ecc_repeat);
        memory_region_del_subregion(get_system_memory(), &s->no_ecc_ram);
        memory_region_del_subregion(get_system_memory(), &s->full_ram);
        if (s->alias_profile) {
            memory_region_del_subregion(get_system_memory(), &s->high_ram);
        }
        memory_region_del_subregion(get_system_memory(), &s->low_ram);
        s->ram_aliases_mapped = false;
    }
}

static void crime_check_decoded_carrier(const Object *obj,
                                        const char *name, Object *value,
                                        Error **errp)
{
    SGICrimeState *s = SGI_CRIME((Object *)obj);

    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime %s cannot change after initial "
                   "realization", name);
    }
}

static void crime_get_decoded_base(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    uint64_t value = SGI_CRIME(obj)->decoded_base;

    visit_type_uint64(v, name, &value, errp);
}

static void crime_set_decoded_base(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);
    uint64_t value;

    if (!visit_type_uint64(v, name, &value, errp)) {
        return;
    }
    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime %s cannot change after initial "
                   "realization", name);
        return;
    }
    s->decoded_base = value;
}

static bool crime_get_reset_low_ram_approx(Object *obj, Error **errp)
{
    return SGI_CRIME(obj)->reset_low_ram_approx;
}

static void crime_set_reset_low_ram_approx(Object *obj, bool value,
                                           Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);

    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime reset-low-ram-approx cannot change "
                   "after initial realization");
        return;
    }
    s->reset_low_ram_approx = value;
}

static bool crime_get_empty_renderer_status(Object *obj, Error **errp)
{
    return SGI_CRIME(obj)->empty_renderer_status;
}

static void crime_set_empty_renderer_status(Object *obj, bool value,
                                            Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);

    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime empty-renderer-status cannot change "
                   "after initial realization");
        return;
    }
    s->empty_renderer_status = value;
}

static bool crime_get_functional_memory_transfer(Object *obj, Error **errp)
{
    return SGI_CRIME(obj)->functional_memory_transfer;
}

static void crime_set_functional_memory_transfer(Object *obj, bool value,
                                                 Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);

    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime functional-memory-transfer cannot change "
                   "after initial realization");
        return;
    }
    s->functional_memory_transfer = value;
}

static char *crime_get_profile(Object *obj, Error **errp)
{
    return g_strdup(SGI_CRIME(obj)->legacy_software ?
                    "legacy-software" : "1.5");
}

static void crime_set_profile(Object *obj, const char *value, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);

    if (qdev_is_realized(DEVICE(obj)) || s->ram_aliases_initialized) {
        error_setg(errp, "sgi-crime crime-profile cannot change after initial "
                   "realization");
        return;
    }
    if (strcmp(value, "1.5") && strcmp(value, "legacy-software")) {
        error_setg(errp, "crime-profile must be 1.5 or legacy-software");
        return;
    }
    s->legacy_software = !strcmp(value, "legacy-software");
}

static char *crime_get_engine(Object *obj, Error **errp)
{
    return g_strdup(SGI_CRIME(obj)->iris_selected ? "iris" : "legacy");
}

static void crime_set_engine(Object *obj, const char *value, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);

    if (qdev_is_realized(DEVICE(obj))) {
        error_setg(errp, "sgi-crime x-engine cannot change after realize");
        return;
    }
    if (strcmp(value, "iris") && strcmp(value, "legacy")) {
        error_setg(errp, "x-engine must be iris or legacy");
        return;
    }
    s->iris_selected = !strcmp(value, "iris");
}

/* Primitives the iris engine drew, and the share the interpreter drew. */
static void crime_get_drawn(Object *obj, Visitor *v, const char *name,
                            void *opaque, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);
    uint64_t n = s->iris ? sgi_crime_iris_drawn(s->iris) : 0;

    visit_type_uint64(v, name, &n, errp);
}

static void crime_get_interp_draws(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    SGICrimeState *s = SGI_CRIME(obj);
    uint64_t n = s->iris ? sgi_crime_iris_interp_draws(s->iris) : 0;

    visit_type_uint64(v, name, &n, errp);
}

static void crime_init(Object *obj)
{
    SGICrimeState *s = SGI_CRIME(obj);

    memory_region_init_io(&s->registers, obj, &crime_ops, s,
                          "sgi-crime.registers", CRIME_REGISTER_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->registers);
    timer_init_ns(&s->drain_deadline, QEMU_CLOCK_VIRTUAL,
                  crime_deadline_expire, s);
    timer_init_ns(&s->watchdog_timer, QEMU_CLOCK_VIRTUAL,
                  crime_watchdog_expire, s);
    qdev_init_gpio_in_named(DEVICE(obj), crime_mace_input, "mace", 16);
    qdev_init_gpio_in_named(DEVICE(obj), crime_external_input, "external", 16);
    qdev_init_gpio_in_named(DEVICE(obj), crime_vice_input, "vice", 1);
    qdev_init_gpio_out_named(DEVICE(obj), s->cpu_ip, "cpu-ip", 5);
    qdev_init_gpio_out_named(DEVICE(obj), &s->cpu_soft_reset,
                             "cpu-soft-reset", 1);
    object_property_add_link(obj, "decoded-carrier", TYPE_MEMORY_REGION,
                             (Object **)&s->decoded_carrier,
                             crime_check_decoded_carrier,
                             OBJ_PROP_LINK_STRONG);
    object_property_add(obj, "decoded-base", "uint64", NULL,
                        crime_get_decoded_base, crime_set_decoded_base,
                        NULL, NULL);
    object_property_add_bool(obj, "reset-low-ram-approx",
                             crime_get_reset_low_ram_approx,
                             crime_set_reset_low_ram_approx);
    object_property_add_str(obj, "crime-profile", crime_get_profile,
                            crime_set_profile);
    object_property_add_str(obj, "x-engine", crime_get_engine,
                            crime_set_engine);
    object_property_add(obj, "x-engine-drawn", "uint64", NULL,
                        crime_get_drawn, NULL, NULL, NULL);
    object_property_add(obj, "x-engine-interp-draws", "uint64", NULL,
                        crime_get_interp_draws, NULL, NULL, NULL);
    object_property_add_bool(obj, "functional-memory-transfer",
                             crime_get_functional_memory_transfer,
                             crime_set_functional_memory_transfer);
    object_property_add_bool(obj, "empty-renderer-status",
                             crime_get_empty_renderer_status,
                             crime_set_empty_renderer_status);
}

static const Property crime_properties[] = {
    DEFINE_PROP_UINT8("interface-revision", SGICrimeState,
                      interface_revision, 1),
    DEFINE_PROP_LINK("ram", SGICrimeState, ram, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_BOOL("eight-128m-banks", SGICrimeState, eight_128m_banks,
                     false),
    DEFINE_PROP_BOOL("prom-id-word", SGICrimeState, prom_id_word, false),
    DEFINE_PROP_BOOL("cpu-big-endian", SGICrimeState, cpu_big_endian, true),
    DEFINE_PROP_UINT32("x-engine-threads", SGICrimeState, iris_threads, 0),
    DEFINE_PROP_UINT32("x-engine-transfer-lag-us", SGICrimeState,
                       iris_transfer_lag_us, 0),
};

static void crime_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "SGI CRIME processor interface";
    dc->realize = crime_realize;
    dc->unrealize = crime_unrealize;
    dc->vmsd = &vmstate_crime;
    dc->user_creatable = true;
    device_class_set_props(dc, crime_properties);
    rc->phases.enter = crime_reset_enter;
    rc->phases.hold = crime_reset_hold;
}

static const TypeInfo crime_info = {
    .name = TYPE_SGI_CRIME,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGICrimeState),
    .instance_init = crime_init,
    .class_init = crime_class_init,
};

static void crime_register_types(void)
{
    type_register_static(&crime_info);
}

type_init(crime_register_types)
