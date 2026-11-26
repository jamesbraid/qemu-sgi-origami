/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Completion publication to guest RAM: one aligned big-endian scalar written
 * with release ordering. The Odyssey's query results and the sgi-vice test
 * fixture's word tests use it.
 */
#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include "qemu/log.h"
#include "qemu/int128.h"
#include "qemu/bswap.h"
#include "qemu/rcu.h"
#include "system/memory.h"
#include "system/memory_cached.h"
#include "hw/display/sgi/pixel-dma.h"
#include "hw/misc/sgi-odyssey.h"

/*
 * A query's completion words must not report failure after changing guest
 * memory. Admit only a whole aligned scalar inside one direct writable RAM
 * section, then store it with release ordering so the payload stores before
 * it are visible first. Slow mappings, read-only sections and a cache that
 * extends into a neighbouring section all fail before the store.
 */
static int odyssey_publish_word(const SGIDMABus *bus, uint64_t addr,
                                uint32_t value, unsigned size)
{
    MemoryRegionCache cache = { 0 };
    hwaddr bus_addr = addr;
    int status = SGI_FAIL_BUS;

    if ((addr & (size - 1)) || addr > UINT64_MAX - size) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: invalid publication "
                      "address 0x%" PRIx64 "\n", addr);
        return SGI_FAIL_BOUNDS;
    }
    if (bus->ops && bus->ops->dma_address &&
        !bus->ops->dma_address(bus->opaque, addr, &bus_addr)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: publication address "
                      "0x%" PRIx64 " cannot be composed\n", addr);
        return SGI_FAIL_BUS;
    }
    if ((bus_addr & (size - 1)) || bus_addr > UINT64_MAX - size) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: invalid bus address "
                      "0x%" HWADDR_PRIx "\n", bus_addr);
        return SGI_FAIL_BOUNDS;
    }

    WITH_RCU_READ_LOCK_GUARD() {
        /* The cache does not follow an IOMMU, so resolve to the final space. */
        IOMMUTLBEntry tlb = address_space_get_iotlb_entry(
            bus->as, bus_addr, true, MEMTXATTRS_UNSPECIFIED);
        int64_t len = tlb.target_as ?
            address_space_cache_init(&cache, tlb.target_as,
                                     tlb.translated_addr |
                                     (bus_addr & tlb.addr_mask),
                                     size, true) : 0;
        Int128 offset = int128_sub(
            int128_make64(cache.xlat),
            int128_make64(cache.mrs.offset_within_region));
        Int128 end = int128_add(offset, int128_make64(size));

        /* A slow cache can report the full length without a direct pointer. */
        if (len == size && cache.ptr && !cache.mrs.readonly &&
            !((uintptr_t)cache.ptr & (size - 1)) &&
            int128_ge(offset, int128_zero()) &&
            int128_le(end, cache.mrs.size)) {
            if (size == 2) {
                qatomic_store_release((uint16_t *)cache.ptr,
                                      cpu_to_be16(value));
            } else {
                qatomic_store_release((uint32_t *)cache.ptr,
                                      cpu_to_be32(value));
            }
            address_space_cache_invalidate(&cache, 0, size);
            status = 0;
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-odyssey: publication at "
                          "0x%" HWADDR_PRIx " is not aligned writable RAM\n",
                          bus_addr);
        }
        address_space_cache_destroy(&cache);
    }
    return status;
}

int sgi_odyssey_publish_be16(const SGIDMABus *bus, uint64_t addr,
                             uint16_t value)
{
    return odyssey_publish_word(bus, addr, value, sizeof(value));
}

int sgi_odyssey_publish_be32(const SGIDMABus *bus, uint64_t addr,
                             uint32_t value)
{
    return odyssey_publish_word(bus, addr, value, sizeof(value));
}
