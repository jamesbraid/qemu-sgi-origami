/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Direct host access to a board's guest RAM. See the header.
 */
#include "qemu/osdep.h"
#include "qemu/rcu.h"
#include "system/memory_cached.h"
#include "hw/display/sgi/sgi-ram.h"

struct SGIRamProvider {
    MemoryRegion *ram;
    /* Rooted at the RAM, so an address here is a RAM identity. */
    AddressSpace as;
    /* The whole region: its pointer is the base, and invalidating it marks. */
    MemoryRegionCache cache;
    hwaddr size;
    struct rcu_head rcu;
};

SGIRamProvider *sgi_ram_provider_new(MemoryRegion *ram)
{
    SGIRamProvider *p;
    int64_t got;

    if (!ram || !memory_region_is_ram(ram) || memory_region_is_rom(ram)) {
        return NULL;
    }
    p = g_new0(SGIRamProvider, 1);
    p->ram = ram;
    p->size = memory_region_size(ram);
    object_ref(OBJECT(ram));
    address_space_init(&p->as, ram, "sgi-ram");
    RCU_READ_LOCK_GUARD();
    got = address_space_cache_init(&p->cache, &p->as, ram->addr, p->size,
                                   true);
    if (got != p->size || !p->cache.ptr) {
        sgi_ram_provider_free(p);
        return NULL;
    }
    return p;
}

static void provider_reclaim(struct rcu_head *rcu)
{
    g_free(container_of(rcu, SGIRamProvider, rcu));
}

void sgi_ram_provider_free(SGIRamProvider *p)
{
    if (!p) {
        return;
    }
    if (p->cache.mrs.mr) {
        address_space_cache_destroy(&p->cache);
    }
    address_space_destroy(&p->as);
    object_unref(OBJECT(p->ram));
    /* The address space's own teardown is deferred, and uses p->as. */
    call_rcu1(&p->rcu, provider_reclaim);
}

bool sgi_ram_span(SGIRamProvider *p, ram_addr_t ram, hwaddr len,
                  SGIRamSpan *out)
{
    if (!len || ram >= p->size || len > p->size - ram) {
        return false;
    }
    out->host = (uint8_t *)p->cache.ptr + ram;
    out->len = len;
    out->ram = ram;
    return true;
}

void sgi_ram_mark_written(SGIRamProvider *p, ram_addr_t ram, hwaddr len)
{
    g_assert(ram <= p->size && len <= p->size - ram);
    if (len) {
        address_space_cache_invalidate(&p->cache, ram, len);
    }
}
