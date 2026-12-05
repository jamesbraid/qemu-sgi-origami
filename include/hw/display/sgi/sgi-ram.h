/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Direct host access to board RAM by RAM identity: an offset into the RAM
 * region, equal across bank aliases. Translate first, write through the span,
 * mark once.
 */
#ifndef HW_DISPLAY_SGI_SGI_RAM_H
#define HW_DISPLAY_SGI_SGI_RAM_H

#include "system/memory.h"

typedef struct SGIRamProvider SGIRamProvider;

typedef struct SGIRamSpan {
    uint8_t *host;      /* the first byte of the run */
    hwaddr len;         /* usable bytes: all that were asked for */
    ram_addr_t ram;     /* its RAM identity */
} SGIRamSpan;

/* At realize, from plain writable RAM, else NULL. Holds a reference. */
SGIRamProvider *sgi_ram_provider_new(MemoryRegion *ram);
void sgi_ram_provider_free(SGIRamProvider *p);

/* False if the run is empty or past the end; the caller keeps its own path. */
bool sgi_ram_span(SGIRamProvider *p, ram_addr_t ram, hwaddr len,
                  SGIRamSpan *out);

/*
 * After writing a run through a span. Ends in invalidate_and_set_dirty, as
 * address_space_write does. Callers off the big lock must be RCU-registered
 * (rcu_register_thread): code invalidation needs it, and is unverified there.
 */
void sgi_ram_mark_written(SGIRamProvider *p, ram_addr_t ram, hwaddr len);

#endif
