/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * SGI CRIME processor interfaces and MACE interrupts.
 * The default 1.5 interface has an explicit legacy software alternative.
 * An opt-in standalone profile decodes eight logical 128 MiB RAM banks.
 * An opt-in synchronous linear transfer approximation uses healthy RAM.
 * The legacy profile includes synchronous 2D and bounded GL color/SZ commands.
 * Physical ECC, watchdog and VICE are not modeled.
 * Unsupported register operations fail visibly.
 */
#include "qemu/osdep.h"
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
#include "system/address-spaces.h"
#include "system/runstate.h"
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
#define CRIME_ERROR_READ R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_READ_MASK
#define CRIME_ERROR_WRITE R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_WRITE_MASK
#define CRIME_ERROR_RMW R_CRIME_MEM_ERROR_STAT_INVALID_ADDR_RMW_MASK
#define CRIME_FULL_RAM CRIME_PHYS_FULL_MEM_BASE
#define CRIME_NO_ECC_RAM CRIME_PHYS_NOECC_MEM_BASE
#define CRIME_CARRIER_SPAN (CRIME_NO_ECC_RAM + CRIME_BANKED_RAM)
#define CRIME_MACE_MASK R_CRIME_INTBIT_MACE_MASK
#define CRIME_SOFTWARE_MASK \
    (R_CRIME_INTBIT_SOFT0_MASK | R_CRIME_INTBIT_SOFT1_MASK)
#define CRIME_LEGACY_SOFTWARE_MASK \
    (CRIME_SOFTWARE_MASK | R_CRIME_INTBIT_SYSCORERR_MASK)
#define CRIME_LATCHED_INPUTS \
    (R_CRIME_INTBIT_RE_IDLE_EDGE_MASK | R_CRIME_INTBIT_RE_FULL_EDGE_MASK | \
     R_CRIME_INTBIT_RE_EMPTY_EDGE_MASK | R_CRIME_INTBIT_GBE0_MASK | \
     R_CRIME_INTBIT_GBE1_MASK | R_CRIME_INTBIT_GBE2_MASK | \
     R_CRIME_INTBIT_GBE3_MASK)
#define CRIME_LATCH_MASK (CRIME_LATCHED_INPUTS | R_CRIME_INTBIT_SYSCORERR_MASK)
#define CRIME_LEGACY_LATCH_MASK \
    (CRIME_LATCHED_INPUTS | R_CRIME_INTBIT_VICE_MASK)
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
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-crime: rejected access at 0x%" HWADDR_PRIx ": %s\n",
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

/* The renderer went idle: its interface buffer is empty too. */
static void crime_iris_edge(void *opaque)
{
    SGICrimeState *s = opaque;
    uint32_t edges = R_CRIME_INTBIT_RE_IDLE_EDGE_MASK |
                     R_CRIME_INTBIT_RE_EMPTY_EDGE_MASK;

    if (!qatomic_xchg(&s->iris_active, false)) {
        return;
    }
    if (!sgi_crime_iris_idle(s->iris)) {
        /* It went busy again: the next idle schedules this again. */
        qatomic_set(&s->iris_active, true);
        return;
    }
    sgi_crime_iris_publish(s->iris);
    if (s->iris_irq) {
        s->inputs |= edges;
        crime_update_hardware(s);
        s->inputs &= ~edges;
    }
}

static void crime_healthy_memory_notice(SGICrimeState *s)
{
    if (!s->engine.healthy_memory_reported) {
        crime_host_note(s, CRIME_NOTE_HEALTHY_MEMORY, 0, 0, 0);
        s->engine.healthy_memory_reported = true;
    }
}

/* Log an engine refusal and stop the VM, as a failed access always has. */
static MemTxResult crime_engine_result(MemTxResult result,
                                       const CrimeRefusal *refusal)
{
    const uint64_t *p = refusal->params;
    char detail[256];
    char snapshot[4096];
    size_t used;

    if (result == MEMTX_OK || !refusal->reason) {
        return result;
    }
    if (!refusal->dump) {
        return crime_transfer_fail(refusal->offset, refusal->reason);
    }
    g_snprintf(detail, sizeof(detail),
               "%s (renderer offset 0x%03x size %u value 0x%" PRIx64
               " draw 0x%08x primitive 0x%08x clip 0x%08x)",
               refusal->reason, (unsigned)(refusal->offset - 0x1002800),
               refusal->size, refusal->value,
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_DRAWMODE)],
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_PRIMITIVE)],
               (uint32_t)p[CRIME_RE_PARAM(CRIME_RE_CLIPMODE)]);
    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-crime: rejected access at 0x%" HWADDR_PRIx ": %s\n",
                  (hwaddr)(CRIME_BLOCK_ADDR + refusal->offset), detail);

    /* Failed STARTs discard prospective state and write-only parameters. */
    used = g_snprintf(snapshot, sizeof(snapshot),
                      "sgi-crime: prospective renderer parameters "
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
    qemu_log_mask(LOG_GUEST_ERROR, "%s", snapshot);
    vm_stop(RUN_STATE_INTERNAL_ERROR);
    return MEMTX_ERROR;
}

bool sgi_crime_line_coverage(SGICrimeState *s, int x, int y, uint64_t *bits)
{
    return crime_engine_line_coverage(&s->engine, x, y, bits);
}

static uint32_t crime_software_mask(const SGICrimeState *s)
{
    return s->legacy_software ? CRIME_LEGACY_SOFTWARE_MASK :
                                CRIME_SOFTWARE_MASK;
}

static uint32_t crime_latch_mask(const SGICrimeState *s)
{
    return s->legacy_software ? CRIME_LEGACY_LATCH_MASK : CRIME_LATCH_MASK;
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

static void crime_update_hardware(SGICrimeState *s)
{
    uint32_t latch_mask = crime_latch_mask(s);

    s->latched |= s->inputs & latch_mask;
    s->hardware = (s->inputs & ~crime_software_mask(s) & ~latch_mask) |
                  s->latched;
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

    crime_timer_snapshot(s, sgi_clock_get_ns(s->timer_clock),
                         &count, &fraction);
    return count;
}

static void crime_update_bank_mapping(SGICrimeState *s)
{
    bool small = s->bank_size == CRIME_SMALL_BANK_SIZE;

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
        for (unsigned part = 0; small && part < 3; part++) {
            memory_region_set_enabled(&s->bank_wrap[bank][part], false);
        }
    }
    memory_region_set_enabled(&s->reset_low_ram, false);
    for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
        uint16_t control = s->bank_control[bank];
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
        for (unsigned part = 0; bank < s->banks && big && small &&
             part < 3; part++) {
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

static MemTxResult crime_unsupported_geometry(void *opaque, hwaddr offset)
{
    const uint16_t *control = opaque;
    hwaddr address = (*control & CRIME_BANK_BASE) * CRIME_SMALL_BANK_SIZE +
                      offset;

    qemu_log_mask(LOG_GUEST_ERROR,
                  "sgi-crime: unsupported 16 Mbit bank geometry at "
                  "RAM offset 0x%" HWADDR_PRIx "\n", address);
    return MEMTX_ERROR;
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

static MemTxResult crime_invalid_ram_access(SGICrimeState *s, hwaddr address,
                                             bool write)
{
    s->memory_error_status |= write ? CRIME_ERROR_WRITE : CRIME_ERROR_READ;
    s->memory_error_address = address & R_CRIME_MEM_ERROR_ADDR_ADDRESS_MASK;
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
    return crime_invalid_ram_access(opaque, address, false);
}

static MemTxResult crime_invalid_ram_write(void *opaque, hwaddr address,
                                           uint64_t value, unsigned size,
                                           MemTxAttrs attrs)
{
    return crime_invalid_ram_access(opaque, address, true);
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

    if ((size != 4 && size != 8) || (offset & (size - 1))) {
        return crime_transfer_fail(offset, "unsupported renderer read width");
    }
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
        return crime_transfer_fail(offset, "renderer stayed busy for a read");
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
    if ((size != 4 && size != 8) || (offset & (size - 1))) {
        return crime_transfer_fail(offset, "unsupported renderer write width");
    }
    s->iris_polled_busy = false;
    if (!sgi_crime_iris_write(s->iris, offset - CRIME_RE_BASE, value,
                              size * 8)) {
        return crime_transfer_fail(offset,
                                   "renderer interface buffer stayed full");
    }
    crime_deadline_arm(s);
    return MEMTX_OK;
}

static MemTxResult crime_read(void *opaque, hwaddr offset, uint64_t *value,
                              unsigned size, MemTxAttrs attrs)
{
    SGICrimeState *s = opaque;

    crime_drain(s, CRIME_DRAIN_REGISTER_READ);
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
    if (s->legacy_software && offset == 0x003c && size == 4) {
        *value = crime_timer_value(s);
        return MEMTX_OK;
    }
    if (s->empty_renderer_status && offset == CRIME_RENDER_STATUS &&
        size == 4) {
        *value = CRIME_EMPTY_RENDER_STATUS;
        return MEMTX_OK;
    }
    if (s->prom_id_word && offset == 0x0004 && size == 4) {
        *value = s->legacy_software ? CRIME_ID_LOW_BYTE_SHIPPED :
                                       CRIME_ID_REVISION;
        return MEMTX_OK;
    }
    /* Legacy compatibility reads extend the documented doubleword interface. */
    if (s->legacy_software && size == 4 && !(offset & 3) &&
        offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST + 4) {
        unsigned bank = CRIME_BANK_INDEX(offset);
        uint64_t control = s->eight_128m_banks ? s->bank_control[bank] : bank;

        *value = offset & 4 ? (uint32_t)control : control >> 32;
        return MEMTX_OK;
    }
    if (size != 8 || offset & 7) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-crime: invalid %u-byte read at 0x%" HWADDR_PRIx
                      "\n", size, offset);
        return (s->functional_memory_transfer || s->legacy_software) ?
            crime_transfer_fail(offset, "invalid register width or alignment") :
            MEMTX_ERROR;
    }
    if (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST) {
        unsigned bank = CRIME_BANK_INDEX(offset);

        *value = s->eight_128m_banks ? s->bank_control[bank] : bank;
        return MEMTX_OK;
    }
    switch (offset) {
    case A_CRIME_ID:
        *value = s->legacy_software ? CRIME_ID_LOW_BYTE_SHIPPED :
                                       CRIME_ID_REVISION;
        break;
    case A_CRIME_CONTROL:
        /* Bit 8 reports the CPU's byte order; bits 13:12 are legacy only. */
        *value = (s->cpu_big_endian ? R_CRIME_CONTROL_ENDIAN_MASK : 0) |
                 (s->legacy_software ?
                  (uint32_t)s->control_check << 12 :
                  (uint32_t)CRIME_CONTROL_RESET);
        break;
    case A_CRIME_INTSTAT:
        *value = s->hardware | s->software;
        break;
    case A_CRIME_INTMASK:
        *value = s->enable;
        break;
    case A_CRIME_SOFTINT:
        *value = s->software;
        break;
    case A_CRIME_HARDINT:
        *value = s->hardware;
        break;
    case A_CRIME_WATCHDOG: /* Watchdog remains disabled. */
        *value = 0;
        break;
    case A_CRIME_CPU_ERROR_ADDR:
        *value = s->legacy_software ? s->cpu_error_address : 0;
        break;
    case A_CRIME_CPU_ERROR_STAT:
        if (!s->legacy_software) {
            goto unsupported;
        }
        *value = s->cpu_error_status;
        break;
    case A_CRIME_CPU_ERROR_STAT_15:
        if (s->legacy_software) {
            goto unsupported;
        }
        *value = 0;
        break;
    case A_CRIME_TIMER:
        *value = crime_timer_value(s);
        break;
    case A_CRIME_MEM_CONTROL:
        *value = s->functional_memory_transfer ?
                 s->engine.transfer.ecc_enable : 0;
        break;
    case A_CRIME_MEM_ERROR_ECC_REPL:
        *value = s->ecc_replacement;
        break;
    case A_CRIME_VICE_ERROR_ADDR:
    case A_CRIME_MEM_ERROR_ECC_CHK:
        if (!s->legacy_software) {
            goto unsupported;
        }
        /* fall through */
    case A_CRIME_MEM_ERROR_ECC_SYN:
        if (s->legacy_software) {
            /*
             * Approximation: no VICE error source, syndrome or check-bit
             * storage is modeled, and zero is not what hardware claims.
             */
            qemu_log_mask(LOG_UNIMP,
                          "sgi-crime: error register 0x%" HWADDR_PRIx
                          " read as zero (approximation)\n",
                          (hwaddr)(CRIME_BLOCK_ADDR + offset));
            *value = 0;
            break;
        }
        if (s->functional_memory_transfer) {
            *value = 0;
            break;
        }
        goto unsupported;
    case A_CRIME_MEM_ERROR_STAT:
        if (s->eight_128m_banks || s->functional_memory_transfer ||
            s->legacy_software) {
            *value = s->memory_error_status;
            break;
        }
        goto unsupported;
    case A_CRIME_MEM_ERROR_ADDR:
        if (s->eight_128m_banks || s->functional_memory_transfer ||
            s->legacy_software) {
            *value = s->memory_error_address;
            break;
        }
        goto unsupported;
    default:
    unsupported:
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: unsupported read at 0x%" HWADDR_PRIx
                      "\n", offset);
        return (s->functional_memory_transfer || s->legacy_software) ?
            crime_transfer_fail(offset, "unsupported register read") :
            MEMTX_ERROR;
    }
    return MEMTX_OK;
}

static MemTxResult crime_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size, MemTxAttrs attrs)
{
    SGICrimeState *s = opaque;

    if (s->iris && offset >= CRIME_RE_BASE) {
        return crime_iris_write(s, offset, value, size);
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
    if (size != 8 || offset & 7) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-crime: invalid %u-byte write at 0x%" HWADDR_PRIx
                      "\n", size, offset);
        return (s->functional_memory_transfer || s->legacy_software) ?
            crime_transfer_fail(offset, "invalid register width or alignment") :
            MEMTX_ERROR;
    }
    if (offset == A_CRIME_MEM_CONTROL ||
        (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST)) {
        crime_drain(s, CRIME_DRAIN_BANK_WRITE);
    }
    if (offset == A_CRIME_CONTROL &&
        value == R_CRIME_CONTROL_COLD_RESET_MASK) {
        /* Cold reset, self-clearing; only the lone bit is modelled. */
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        return MEMTX_OK;
    }
    if (offset == A_CRIME_MEM_CONTROL &&
        (value & R_CRIME_MEM_CONTROL_USE_REPL_CHECK_MASK)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-crime: unsupported ECC replacement request "
                      "at 0x14000200 value 0x%" PRIx64 "\n", value);
        return (s->functional_memory_transfer || s->legacy_software) ?
            crime_transfer_fail(offset, "unsupported ECC replacement") :
            MEMTX_ERROR;
    }
    if (offset >= A_CRIME_MEM_BANK_CONTROL && offset <= CRIME_BANK_LAST &&
        s->eight_128m_banks) {
        unsigned bank = CRIME_BANK_INDEX(offset);

        if (!(value & ~(uint64_t)CRIME_BANK_FIELDS)) {
            s->bank_control[bank] = value;
            if (s->reset_low_ram_active) {
                s->reset_low_ram_active = false;
                qemu_log_mask(LOG_UNIMP,
                              "sgi-crime: reset low-RAM approximation ended "
                              "by bank %u control write at register offset "
                              "0x%" HWADDR_PRIx
                              " value 0x%" PRIx64 "\n",
                              bank, offset, value);
            }
            crime_update_bank_mapping(s);
            return MEMTX_OK;
        }
    }
    if (s->legacy_software) {
        switch (offset) {
        case A_CRIME_CONTROL:
            /* Bit 8 is read-only; bits 13:12 are both clear or both set. */
            if (!(value & ~(uint64_t)R_CRIME_CONTROL_ENDIAN_MASK) ||
                (value & ~(uint64_t)R_CRIME_CONTROL_ENDIAN_MASK) ==
                (R_CRIME_CONTROL_SYSADC_GEN_ENABLE_MASK |
                 R_CRIME_CONTROL_SYSADC_CHECK_ENABLE_MASK)) {
                s->control_check = (value >> 12) & 3;
                return MEMTX_OK;
            }
            break;
        case A_CRIME_INTSTAT:
        case A_CRIME_WATCHDOG:
            if (!value) {
                return MEMTX_OK;
            }
            break;
        case A_CRIME_MEM_ERROR_STAT:
            if (!value) {
                /* The error address latch is kept. */
                s->memory_error_status = 0;
                return MEMTX_OK;
            }
            break;
        case A_CRIME_MEM_CONTROL:
            if (!s->functional_memory_transfer && !value) {
                return MEMTX_OK;
            }
            break;
        case A_CRIME_CPU_ERROR_STAT:
            if (!value) {
                s->cpu_error_status = 0;
                return MEMTX_OK;
            }
            break;
        case A_CRIME_CPU_ERROR_ENA:
            if (!value) {
                /* Public evidence leaves the legacy enable bits unknown. */
                qemu_log_mask(LOG_UNIMP,
                              "sgi-crime: legacy CPU error enable "
                              "%u-byte zero write at 0x14000050 "
                              "accepted as a no-op approximation\n", size);
                return MEMTX_OK;
            }
            break;
        default:
            break;
        }
    }
    if (s->functional_memory_transfer) {
        switch (offset) {
        case A_CRIME_MEM_CONTROL:
            if (value <= 1) {
                s->engine.transfer.ecc_enable = value;
                if (value) {
                    crime_healthy_memory_notice(s);
                }
                return MEMTX_OK;
            }
            break;
        case A_CRIME_MEM_ERROR_STAT:
            if (!value) {
                return MEMTX_OK;
            }
            break;
        default:
            break;
        }
    }
    switch (offset) {
    case A_CRIME_MEM_ERROR_ECC_REPL:
        if (value <= UINT8_MAX) {
            s->ecc_replacement = value;
            return MEMTX_OK;
        }
        break;
    case A_CRIME_INTMASK:
        if (s->legacy_software && (value >> 32)) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-crime: ignoring legacy interrupt-mask upper "
                          "bits 0x%" PRIx32 "\n", (uint32_t)(value >> 32));
            value = (uint32_t)value;
        }
        if (!(value >> 32)) {
            s->enable = value;
            crime_update_irq(s);
            return MEMTX_OK;
        }
        break;
    case A_CRIME_SOFTINT:
        if (!(value & ~(uint64_t)crime_software_mask(s))) {
            s->software = value;
            crime_update_irq(s);
            return MEMTX_OK;
        }
        break;
    case A_CRIME_HARDINT:
        if (!(value >> 32)) {
            s->latched &= value;
            crime_update_hardware(s);
            return MEMTX_OK;
        }
        break;
    case A_CRIME_TIMER:
        if (s->legacy_software || !(value >> 32)) {
            s->timer_base = value;
            s->timer_fraction = 0;
            s->timer_epoch_ns = sgi_clock_get_ns(s->timer_clock);
            return MEMTX_OK;
        }
        break;
    default:
        break;
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-crime: unsupported write at 0x%" HWADDR_PRIx
                  " value 0x%" PRIx64 "\n", offset, value);
    return (s->functional_memory_transfer || s->legacy_software) ?
        crime_transfer_fail(offset, "unsupported register write") : MEMTX_ERROR;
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
    s->timer_epoch_ns = sgi_clock_get_ns(s->timer_clock);
    s->memory_error_status = 0;
    s->memory_error_address = 0;
    s->control_check = 0;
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
    int64_t now = sgi_clock_get_ns(s->timer_clock);
    uint32_t count, fraction;

    crime_drain(s, CRIME_DRAIN_MIGRATION);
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

static int crime_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    CrimeMigrationState *incoming = &s->incoming;
    CrimeProfileState *profile = &s->incoming_profile;
    uint32_t latch_mask = crime_latch_mask(s);
    uint32_t software_mask = crime_software_mask(s);
    uint32_t hardware;

    if (!s->transfer_state_received || !s->profile_state_received ||
        !s->render_state_received || !s->ecc_state_received ||
        (s->eight_128m_banks && !s->bank_state_received) ||
        (s->iris && !s->iris_state_received)) {
        return -EINVAL;
    }
    if ((incoming->hardware & software_mask) ||
        (incoming->software & ~software_mask)) {
        return -EINVAL;
    }
    if (incoming->timer_fraction >= NANOSECONDS_PER_SECOND) {
        return -EINVAL;
    }
    profile->latched |= profile->inputs & latch_mask;
    hardware = (profile->inputs & ~software_mask & ~latch_mask) |
               profile->latched;
    if (hardware != incoming->hardware ||
        profile->memory_error_status != s->incoming_memory_error_status ||
        profile->memory_error_address != s->incoming_memory_error_address) {
        return -EINVAL;
    }
    s->inputs = profile->inputs;
    s->latched = profile->latched;
    s->cpu_error_address = profile->cpu_error_address;
    s->cpu_error_status = profile->cpu_error_status;
    s->memory_error_status = profile->memory_error_status;
    s->memory_error_address = profile->memory_error_address;
    s->hardware = hardware;
    s->enable = incoming->enable;
    s->software = incoming->software;
    s->timer_base = incoming->timer_base;
    s->timer_fraction = incoming->timer_fraction;
    s->engine.transfer = s->incoming_transfer;
    s->ecc_replacement = s->incoming_ecc_replacement;
    s->control_check = s->incoming_control_check;
    s->engine.render = s->incoming_render;
    s->engine.healthy_memory_reported = false;
    s->engine.render_mode_reported = 0;
    s->timer_epoch_ns = sgi_clock_get_ns(s->timer_clock);
    crime_update_bank_mapping(s);
    crime_update_irq(s);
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

    if (incoming->ecc_enable > 1 ||
        (!s->legacy_software && incoming->parameter[2]) ||
        (!s->functional_memory_transfer && incoming->ecc_enable) ||
        (s->incoming_memory_error_status &
         ~(CRIME_ERROR_READ | CRIME_ERROR_WRITE | CRIME_ERROR_RMW)) ||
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

    if ((profile->latched & ~crime_latch_mask(s)) ||
        (profile->cpu_error_status & ~7U) ||
        (profile->memory_error_status &
         ~(CRIME_ERROR_READ | CRIME_ERROR_WRITE | CRIME_ERROR_RMW)) ||
        profile->memory_error_address >
            R_CRIME_MEM_ERROR_ADDR_ADDRESS_MASK ||
        (!s->legacy_software &&
         (profile->cpu_error_status || profile->cpu_error_address))) {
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

static bool crime_control_needed(void *opaque)
{
    SGICrimeState *s = opaque;

    return s->control_check;
}

static bool crime_control_pre_save(void *opaque, Error **errp)
{
    SGICrimeState *s = opaque;

    s->incoming_control_check = s->control_check;
    return true;
}

static int crime_control_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;

    if (!s->legacy_software || s->incoming_control_check != 3) {
        return -EINVAL;
    }
    return 0;
}

/* Sent only when set, so streams from before it existed still load. */
static const VMStateDescription vmstate_crime_control = {
    .name = TYPE_SGI_CRIME "/control-check",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = crime_control_needed,
    .pre_save_errp = crime_control_pre_save,
    .post_load = crime_control_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(incoming_control_check, SGICrimeState),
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
        if (s->bank_control[i] & ~CRIME_BANK_FIELDS) {
            return -EINVAL;
        }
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
        VMSTATE_UINT16_ARRAY(bank_control, SGICrimeState,
                             SGI_CRIME_BANK_COUNT),
        VMSTATE_BOOL(reset_low_ram_active, SGICrimeState),
        VMSTATE_END_OF_LIST()
    },
};

static bool crime_iris_needed(void *opaque)
{
    return SGI_CRIME(opaque)->iris;
}

/* Imports into the halted engine; the resume handler starts it. */
static int crime_iris_post_load(void *opaque, int version_id)
{
    SGICrimeState *s = opaque;
    bool ok = s->iris &&
              sgi_crime_iris_import(s->iris, s->iris_state,
                                    s->iris_state_words);

    s->iris_halted = true;
    g_clear_pointer(&s->iris_state, g_free);
    s->iris_state_received = ok;
    return ok ? 0 : -EINVAL;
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
        sgi_crime_iris_halt(s->iris);
    }
    s->iris_halted = !running;
}

static int crime_pre_load(void *opaque)
{
    SGICrimeState *s = opaque;

    s->iris_state_received = false;
    s->bank_state_received = false;
    s->incoming_control_check = 0;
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
        &vmstate_crime_control,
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
    const char *variable;
    uint64_t low, high;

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
    if (!sgi_clock_parse(s->timer_clock_name, &s->timer_clock, errp)) {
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
    if (!memory_region_is_ram(s->ram) ||
        (s->eight_128m_banks &&
         (ram_size > CRIME_BANKED_RAM ||
          ram_size % (ram_size < CRIME_BANK_SIZE ? CRIME_SMALL_BANK_SIZE :
                                                   CRIME_BANK_SIZE))) ||
        (!s->eight_128m_banks && ram_size != CRIME_FITTED_RAM &&
         ram_size != CRIME_OPTIONAL_RAM)) {
        if (s->eight_128m_banks) {
            error_setg(errp, "sgi-crime RAM for 128 MiB banks must be 32, "
                       "64 or 96 MiB, or a multiple of 128 MiB up to 1 GiB");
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
            memory_region_init_alias(&s->reset_low_ram, OBJECT(dev),
                                     "sgi-crime.reset-low-ram", s->ram, 0,
                                     CRIME_SMALL_BANK_SIZE);
            memory_region_set_enabled(&s->reset_low_ram, false);
            memory_region_add_subregion_overlap(&s->decoded_ram, 0,
                                                &s->reset_low_ram,
                                                SGI_CRIME_BANK_COUNT);
            s->bank_size = ram_size < CRIME_BANK_SIZE ? CRIME_SMALL_BANK_SIZE :
                                                        CRIME_BANK_SIZE;
            s->banks = ram_size / s->bank_size;
            for (unsigned bank = 0; bank < SGI_CRIME_BANK_COUNT; bank++) {
                g_autofree char *name =
                    g_strdup_printf("sgi-crime.bank%u", bank);
                g_autofree char *guard_name =
                    g_strdup_printf("sgi-crime.bank%u-geometry", bank);
                int priority = SGI_CRIME_BANK_COUNT - bank;

                if (bank < s->banks) {
                    memory_region_init_alias(&s->bank_ram[bank], OBJECT(dev),
                                             name, s->ram,
                                             bank * s->bank_size,
                                             s->bank_size);
                    memory_region_set_enabled(&s->bank_ram[bank], false);
                    memory_region_add_subregion_overlap(
                        &s->decoded_ram, 0, &s->bank_ram[bank], priority);
                    for (unsigned part = 0; part < 3 &&
                         s->bank_size == CRIME_SMALL_BANK_SIZE; part++) {
                        g_autofree char *wrap =
                            g_strdup_printf("%s-wrap%u", name, part);

                        memory_region_init_alias(&s->bank_wrap[bank][part],
                                                 OBJECT(dev), wrap, s->ram,
                                                 bank * s->bank_size,
                                                 CRIME_SMALL_BANK_SIZE);
                        memory_region_set_enabled(&s->bank_wrap[bank][part],
                                                  false);
                        memory_region_add_subregion_overlap(
                            &s->decoded_ram, 0, &s->bank_wrap[bank][part],
                            priority);
                    }
                } else {
                    memory_region_init_io(&s->empty_bank[bank], OBJECT(dev),
                                          &crime_empty_bank_ops, s, name,
                                          CRIME_BANK_SIZE);
                    memory_region_set_enabled(&s->empty_bank[bank], false);
                    memory_region_add_subregion_overlap(
                        &s->decoded_ram, 0, &s->empty_bank[bank], priority);
                }
                memory_region_init_io(&s->wrong_geometry[bank], OBJECT(dev),
                                      &crime_wrong_geometry_ops,
                                      &s->bank_control[bank], guard_name,
                                      CRIME_SMALL_BANK_SIZE);
                memory_region_set_enabled(&s->wrong_geometry[bank], false);
                memory_region_add_subregion_overlap(
                    &s->decoded_ram, 0, &s->wrong_geometry[bank], priority);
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
    qdev_init_gpio_in_named(DEVICE(obj), crime_mace_input, "mace", 16);
    qdev_init_gpio_in_named(DEVICE(obj), crime_external_input, "external", 16);
    qdev_init_gpio_out_named(DEVICE(obj), s->cpu_ip, "cpu-ip", 5);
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
    DEFINE_PROP_STRING("x-timer-clock", SGICrimeState, timer_clock_name),
    DEFINE_PROP_UINT32("x-engine-threads", SGICrimeState, iris_threads, 0),
    DEFINE_PROP_BOOL("x-engine-irq", SGICrimeState, iris_irq, true),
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
