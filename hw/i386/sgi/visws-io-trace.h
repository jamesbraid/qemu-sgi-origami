/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Access log of the Visual Workstation: port I/O, device memory, interrupt
 * lines and local APIC traffic, one text line each. Format and limits are in
 * docs/system/i386/sgi/io-trace.rst.
 */
#ifndef HW_I386_SGI_VISWS_IO_TRACE_H
#define HW_I386_SGI_VISWS_IO_TRACE_H

#include "hw/core/irq.h"
#include "system/memory.h"

typedef struct VisWSIOTrace VisWSIOTrace;

typedef enum {
    VISWS_TAP_MEM,
    VISWS_TAP_PORT,
    VISWS_TAP_APIC,
} VisWSTapKind;

/* Open the log file; NULL when @path is NULL, which leaves everything as is. */
VisWSIOTrace *visws_io_trace_open(const char *path, const char *machine,
                                  Error **errp);

/*
 * Map @target at @base in @space. With a log, the CPU sees a forwarder that
 * records each access and passes it on unchanged; without one this is a plain
 * mapping.
 */
void visws_io_trace_map(VisWSIOTrace *t, MemoryRegion *space,
                        VisWSTapKind kind, hwaddr base, MemoryRegion *target,
                        const char *name, int priority);

/* @target, or with a log a line that records each change and forwards it. */
qemu_irq visws_io_trace_irq(VisWSIOTrace *t, qemu_irq target,
                            const char *group, unsigned line);

/* An access that reached no device. */
void visws_io_trace_unclaimed(VisWSIOTrace *t, hwaddr addr, unsigned size,
                              uint64_t value, bool is_write);

#endif
