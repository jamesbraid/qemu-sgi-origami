/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Cobalt rendering engine, the Visual Workstation's 2D and 3D engine. */
#ifndef HW_I386_SGI_SGI_COBALT_ENGINE_H
#define HW_I386_SGI_SGI_COBALT_ENGINE_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_COBALT_ENGINE "sgi-cobalt-engine"
OBJECT_DECLARE_SIMPLE_TYPE(SGICobaltEngineState, SGI_COBALT_ENGINE)

/* Sysbus MMIO regions and where the machine maps them. */
#define SGI_COBALT_ENGINE_MMIO_REGS 0
#define SGI_COBALT_ENGINE_REGS_BASE 0xc8000000
/*
 * The CPU's linear view of the front buffer. Where the machine decodes it is
 * not known, so the visws machine leaves it unmapped.
 */
#define SGI_COBALT_ENGINE_MMIO_CPU_WINDOW 1

/* The sysbus interrupt is the engine interrupt, Cobalt entry 25. */
#define SGI_COBALT_ENGINE_LINE 25

/* The Rust engine in rust/hw/i386/sgi, and the machine's side of it. */
typedef struct SGICobaltEngineMemory {
    void *opaque;
    bool (*read)(void *opaque, uint64_t addr, uint8_t *buf, size_t len);
    bool (*write)(void *opaque, uint64_t addr, const uint8_t *buf, size_t len);
    /* kind 0 is unimplemented behaviour, 1 a guest error */
    void (*log)(void *opaque, int kind, const char *msg);
    /* one line of the trace, or NULL when none is wanted */
    void (*trace)(void *opaque, const char *line);
} SGICobaltEngineMemory;

#define SGI_COBALT_ENGINE_STATE_WORDS 5303

void *sgi_cobalt_engine_new(void);
void sgi_cobalt_engine_free(void *e);
void sgi_cobalt_engine_reset(void *e);
uint32_t sgi_cobalt_engine_read(const void *e, uint64_t offset);
void sgi_cobalt_engine_write(void *e, const SGICobaltEngineMemory *mem,
                             uint64_t offset, uint32_t value);
bool sgi_cobalt_engine_irq(const void *e);
bool sgi_cobalt_engine_cpu_window(const void *e,
                                  const SGICobaltEngineMemory *mem,
                                  uint64_t offset, uint8_t *buf, size_t len,
                                  bool write);
size_t sgi_cobalt_engine_state_words(void);
void sgi_cobalt_engine_export(void *e, uint32_t *out);
void sgi_cobalt_engine_import(void *e, const uint32_t *words);

#endif
