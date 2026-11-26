/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Access log of the Visual Workstation: a forwarder in front of each region
 * logs an access and repeats it on the region behind. Format and limits are
 * in docs/system/i386/sgi/io-trace.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "system/ioport.h"
#include "system/runstate.h"
#include "system/system.h"
#include "cpu.h"
#include "visws-io-trace.h"

#define MAX_TSC_CPUS 64
#define TSC_INTERVAL_NS 1000000

struct VisWSIOTrace {
    FILE *file;
    QemuMutex lock;
    Notifier exit;
    int64_t tsc_due[MAX_TSC_CPUS];
};

typedef struct {
    VisWSIOTrace *trace;
    VisWSTapKind kind;
    hwaddr base;
    char *name;
    MemoryRegion mr;
    MemoryRegion gap;
    AddressSpace as;
} Tap;

typedef struct {
    VisWSIOTrace *trace;
    qemu_irq target;
    const char *group;
    int level;
} LineTap;

static void emit(VisWSIOTrace *t, const char *kind, uint64_t addr,
                 unsigned size, uint64_t value, const char *extra)
{
    CPUState *cs = current_cpu;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int cpu = cs ? cs->cpu_index : -1;
    char line[256];
    int len = snprintf(line, sizeof(line),
                       "%" PRId64 " %d %s 0x%" PRIx64 " %u 0x%" PRIx64
                       " %s\n", now, cpu, kind, addr, size, value, extra);

    qemu_mutex_lock(&t->lock);
    if (cpu >= 0 && cpu < MAX_TSC_CPUS && now >= t->tsc_due[cpu]) {
        t->tsc_due[cpu] = now + TSC_INTERVAL_NS;
        fprintf(t->file, "%" PRId64 " %d TSC 0x0 8 0x%" PRIx64 "\n", now,
                cpu, cpu_get_tsc(&X86_CPU(cs)->env));
    }
    fwrite(line, 1, MIN(len, sizeof(line) - 1), t->file);
    qemu_mutex_unlock(&t->lock);
}

static void emit_access(Tap *tap, hwaddr addr, unsigned size, uint64_t value,
                        bool is_write, MemTxAttrs attrs, MemTxResult res)
{
    char extra[160];
    const char *kind;
    hwaddr at = tap->base + addr;

    if (tap->kind == VISWS_TAP_APIC && is_write && attrs.unspecified &&
        size == 4) {
        /* A device's message, as the Cobalt interrupt controller sends. */
        snprintf(extra, sizeof(extra), "dest=0x%x vec=0x%x mode=%u",
                 (unsigned)extract64(at, 12, 8),
                 (unsigned)extract64(value, 0, 8),
                 (unsigned)extract64(value, 8, 3));
        emit(tap->trace, "DLV", at, size, value, extra);
        return;
    }
    if (tap->kind == VISWS_TAP_PORT) {
        kind = is_write ? "IOW" : "IOR";
    } else {
        kind = is_write ? "MW" : "MR";
    }
    if (res == MEMTX_OK) {
        emit(tap->trace, kind, at, size, value, tap->name);
    } else {
        snprintf(extra, sizeof(extra), "%s err=%u", tap->name, res);
        emit(tap->trace, kind, at, size, value, extra);
    }
}

static MemTxResult tap_read(void *opaque, hwaddr addr, uint64_t *data,
                            unsigned size, MemTxAttrs attrs)
{
    Tap *tap = opaque;
    uint8_t buf[8] = { 0 };
    MemTxResult res = address_space_read(&tap->as, addr, attrs, buf, size);

    *data = ldn_le_p(buf, size);
    emit_access(tap, addr, size, *data, false, attrs, res);
    return res;
}

static MemTxResult tap_write(void *opaque, hwaddr addr, uint64_t data,
                             unsigned size, MemTxAttrs attrs)
{
    Tap *tap = opaque;
    uint8_t buf[8];

    stn_le_p(buf, size, data);
    emit_access(tap, addr, size, data, true, attrs, MEMTX_OK);
    return address_space_write(&tap->as, addr, attrs, buf, size);
}

/* Wide, unaligned and odd-sized accesses reach the hidden region as made. */
static const MemoryRegionOps tap_ops = {
    .read_with_attrs = tap_read,
    .write_with_attrs = tap_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* Where nothing is mapped memory reads as ones, as on the unlogged machine. */
static uint64_t gap_read(void *opaque, hwaddr addr, unsigned size)
{
    Tap *tap = opaque;

    qemu_log_mask(LOG_UNIMP, "visws: read of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, tap->base + addr);
    return MAKE_64BIT_MASK(0, size * 8);
}

static void gap_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    Tap *tap = opaque;

    qemu_log_mask(LOG_UNIMP, "visws: write of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, tap->base + addr);
}

static const MemoryRegionOps gap_ops = {
    .read = gap_read,
    .write = gap_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

void visws_io_trace_map(VisWSIOTrace *t, MemoryRegion *space,
                        VisWSTapKind kind, hwaddr base, MemoryRegion *target,
                        const char *name, int priority)
{
    Tap *tap;
    uint64_t size = memory_region_size(target);

    if (!t) {
        memory_region_add_subregion_overlap(space, base, target, priority);
        return;
    }
    tap = g_new0(Tap, 1);
    tap->trace = t;
    tap->kind = kind;
    tap->base = base;
    tap->name = g_strdup(name);
    if (kind == VISWS_TAP_PORT) {
        memory_region_init_io(&tap->gap, NULL, &unassigned_io_ops, NULL, name,
                              size);
    } else {
        memory_region_init_io(&tap->gap, NULL, &gap_ops, tap, name, size);
    }
    memory_region_add_subregion(&tap->gap, 0, target);
    address_space_init(&tap->as, &tap->gap, name);
    memory_region_init_io(&tap->mr, NULL, &tap_ops, tap, name, size);
    memory_region_add_subregion_overlap(space, base, &tap->mr, priority);
    qemu_mutex_lock(&t->lock);
    fprintf(t->file, "# tap %s 0x%" HWADDR_PRIx " 0x%" PRIx64 " %s\n",
            kind == VISWS_TAP_PORT ? "port" : "mem", base, size, name);
    qemu_mutex_unlock(&t->lock);
}

static void line_set(void *opaque, int n, int level)
{
    LineTap *lt = opaque;

    /* Devices re-state a quiet line on every update: log changes only. */
    if (!!level != lt->level) {
        lt->level = !!level;
        emit(lt->trace, level ? "IRQ+" : "IRQ-", n, 0, level, lt->group);
    }
    qemu_set_irq(lt->target, level);
}

qemu_irq visws_io_trace_irq(VisWSIOTrace *t, qemu_irq target,
                            const char *group, unsigned line)
{
    LineTap *lt;

    if (!t) {
        return target;
    }
    lt = g_new0(LineTap, 1);
    lt->trace = t;
    lt->target = target;
    lt->group = group;
    lt->level = -1;
    return qemu_allocate_irq(line_set, lt, line);
}

void visws_io_trace_unclaimed(VisWSIOTrace *t, hwaddr addr, unsigned size,
                              uint64_t value, bool is_write)
{
    if (t) {
        emit(t, is_write ? "MW" : "MR", addr, size, value, "unclaimed");
    }
}

static void trace_flush(VisWSIOTrace *t)
{
    qemu_mutex_lock(&t->lock);
    fflush(t->file);
    qemu_mutex_unlock(&t->lock);
}

static void trace_exit(Notifier *n, void *data)
{
    trace_flush(container_of(n, VisWSIOTrace, exit));
}

static void trace_run_state(void *opaque, bool running, RunState state)
{
    if (!running) {
        trace_flush(opaque);
    }
}

VisWSIOTrace *visws_io_trace_open(const char *path, const char *machine,
                                  Error **errp)
{
    VisWSIOTrace *t;
    FILE *file;

    if (!path) {
        return NULL;
    }
    file = fopen(path, "w");
    if (!file) {
        error_setg_errno(errp, errno, "io-trace: cannot open '%s'", path);
        return NULL;
    }
    setvbuf(file, NULL, _IOFBF, 1 << 20);
    t = g_new0(VisWSIOTrace, 1);
    t->file = file;
    qemu_mutex_init(&t->lock);
    fprintf(file, "# visws-io-trace 1 machine=%s\n", machine);
    fprintf(file, "# fields: virtual-ns cpu kind addr size value [extra]\n");
    t->exit.notify = trace_exit;
    qemu_add_exit_notifier(&t->exit);
    qemu_add_vm_change_state_handler(trace_run_state, t);
    return t;
}
