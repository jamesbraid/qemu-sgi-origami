/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The QEMU side of the shared board engine's host interface. See
 * hw/display/sgi/engine-host.h.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/int128.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/rcu.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "exec/target_page.h"
#include "qemu/bitmap.h"
#include "qemu/lockable.h"
#include "qemu/thread.h"
#include "system/memory.h"
#include "system/memory_cached.h"
#include "system/ram_addr.h"
#include "hw/display/sgi/engine-host.h"

/* Swap the bytes within each 16, 32 or 64 bits: swap is 1, 2 or 3. */
static void engine_swap(uint8_t *buf, size_t len, uint32_t swap)
{
    size_t width = (size_t)2 << (swap - 1);

    for (size_t i = 0; i + width <= len; i += width) {
        for (size_t a = i, b = i + width - 1; a < b; a++, b--) {
            uint8_t t = buf[a];

            buf[a] = buf[b];
            buf[b] = t;
        }
    }
}

/*
 * Copy from guest RAM. Called from the engine's threads, so it takes no lock
 * but RCU, and an address that is not RAM is an error: an address_space_read
 * that reached MMIO would wait for the big lock, which the thread waiting
 * for the engine holds.
 */
static int engine_ram_read(SGIEngineHostCtx *c, uint64_t addr, uint8_t *buf,
                           size_t len)
{
    RCU_READ_LOCK_GUARD();

    while (len) {
        hwaddr xlat, l = len;
        MemoryRegion *mr = address_space_translate(c->as, addr, &xlat, &l,
                                                   false,
                                                   MEMTXATTRS_UNSPECIFIED);

        if (!memory_region_is_ram(mr)) {
            return 1;
        }
        memcpy(buf, (uint8_t *)memory_region_get_ram_ptr(mr) + xlat, l);
        addr += l;
        buf += l;
        len -= l;
    }
    return 0;
}

/*
 * A 2 or 4 byte store at its own alignment is one scalar, which a guest
 * polls: it lands whole, in one section, at an aligned host address.
 */
static bool engine_scalar(uint64_t addr, size_t len)
{
    return (len == 2 || len == 4) && !(addr & (len - 1));
}

/*
 * Map the writable RAM at addr, up to len bytes, in cache. How many bytes
 * are in the first section, or 0 for read-only, MMIO or unmapped space. A
 * cache runs on through backing that is contiguous in the target, so the
 * length is cut at the section's end, where permissions can change.
 */
static int64_t engine_piece(MemoryRegionCache *cache, AddressSpace *as,
                            uint64_t addr, size_t len)
{
    int64_t l = address_space_cache_init(cache, as, addr, len, true);
    Int128 at;
    Int128 room;

    /* The cache does not follow an IOMMU: resolve to the final space. */
    if (!cache->ptr && memory_region_get_iommu(cache->mrs.mr)) {
        IOMMUTLBEntry tlb = address_space_get_iotlb_entry(
            as, addr, true, MEMTXATTRS_UNSPECIFIED);
        hwaddr in = addr & tlb.addr_mask;

        address_space_cache_destroy(cache);
        if (!tlb.target_as) {
            return 0;
        }
        l = address_space_cache_init(cache, tlb.target_as,
                                     tlb.translated_addr | in,
                                     MIN(len, tlb.addr_mask + 1 - in), true);
    }
    at = int128_sub(int128_make64(cache->xlat),
                    int128_make64(cache->mrs.offset_within_region));
    room = int128_sub(cache->mrs.size, at);
    if (l <= 0 || !cache->ptr || cache->mrs.readonly ||
        int128_lt(at, int128_zero()) || int128_le(room, int128_zero())) {
        return 0;
    }
    return int128_lt(room, int128_make64(l)) ? int128_get64(room) : l;
}

/* Whether a store of len bytes at addr would reach only writable RAM. */
static bool engine_ram_writable(AddressSpace *as, uint64_t addr, size_t len)
{
    size_t whole = len;

    while (len) {
        MemoryRegionCache cache = { 0 };
        int64_t l = engine_piece(&cache, as, addr, len);
        bool ok = l && (!engine_scalar(addr, whole) ||
                        (l == whole &&
                         !((uintptr_t)cache.ptr & (whole - 1))));

        address_space_cache_destroy(&cache);
        if (!ok) {
            return false;
        }
        addr += l;
        len -= l;
    }
    return true;
}

/*
 * Copy to guest RAM. The store changes nothing if any part of it would not
 * reach writable RAM, which a read-only alias is not even though typed
 * stores through it would land. The release fence orders everything the
 * engine stored before it ahead of these bytes: a payload before the
 * completion word the guest polls.
 */
static int engine_ram_write(SGIEngineHostCtx *c, uint64_t addr,
                            const uint8_t *buf, size_t len)
{
    size_t whole = len;

    RCU_READ_LOCK_GUARD();

    if (!engine_ram_writable(c->as, addr, len)) {
        return 1;
    }
    smp_mb_release();
    while (len) {
        MemoryRegionCache cache = { 0 };
        int64_t l = engine_piece(&cache, c->as, addr, len);

        if (!l) {
            /* The memory map changed since the check. */
            address_space_cache_destroy(&cache);
            return 1;
        }
        if (engine_scalar(addr, whole) && l == whole) {
            if (whole == 2) {
                qatomic_set((uint16_t *)cache.ptr, lduw_he_p(buf));
            } else {
                qatomic_set((uint32_t *)cache.ptr, ldl_he_p(buf));
            }
        } else {
            memcpy(cache.ptr, buf, l);
        }
        address_space_cache_invalidate(&cache, 0, l);
        address_space_cache_destroy(&cache);
        addr += l;
        buf += l;
        len -= l;
    }
    return 0;
}

/*
 * Lend the writable RAM at addr to the engine, up to *len bytes, until it is
 * unmapped. The borrow holds the memory region and the flat view, so it
 * stays valid whatever the guest does to the memory map, and the engine's
 * stores through it are plain host stores. NULL for anything but RAM.
 */
uint8_t *sgi_engine_host_ram_map(void *user, uint64_t addr, size_t *len,
                                 void **token)
{
    SGIEngineHostCtx *c = user;
    MemoryRegionCache *cache = g_new0(MemoryRegionCache, 1);
    int64_t l;

    RCU_READ_LOCK_GUARD();
    l = engine_piece(cache, c->as, addr, *len);
    if (!l) {
        address_space_cache_destroy(cache);
        g_free(cache);
        return NULL;
    }
    *len = l;
    *token = cache;
    return cache->ptr;
}

void sgi_engine_host_ram_dirty(void *user, void *token, size_t off, size_t len)
{
    address_space_cache_invalidate(token, off, len);
}

void sgi_engine_host_ram_unmap(void *user, void *token)
{
    address_space_cache_destroy(token);
    g_free(token);
}

void sgi_engine_host_thread_enter(void *user)
{
    rcu_register_thread();
}

void sgi_engine_host_thread_leave(void *user)
{
    rcu_unregister_thread();
}

struct SGIEngineCpuLog {
    MemoryRegion *mr;
    hwaddr size;
    size_t page;
    /* Pages written since a report took them, a bit a page of the region. */
    unsigned long *pending;
    QemuMutex lock;
};

/* The dirty log is read in whole bitmap words, 64 pages, which it clears. */
#define CPU_LOG_WORD_PAGES 64

SGIEngineCpuLog *sgi_engine_cpu_log_new(AddressSpace *as, Error **errp)
{
    SGIEngineCpuLog *l;
    MemoryRegion *mr;
    hwaddr xlat, len = 1;
    size_t page = qemu_target_page_size();

    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(as, 0, &xlat, &len, false,
                                 MEMTXATTRS_UNSPECIFIED);
    if (!memory_region_is_ram(mr) || xlat ||
        memory_region_size(mr) % (CPU_LOG_WORD_PAGES * page)) {
        error_setg(errp, "the CPU store log needs RAM from address 0, a "
                   "multiple of %zu KiB long", CPU_LOG_WORD_PAGES * page / 1024);
        return NULL;
    }
    l = g_new0(SGIEngineCpuLog, 1);
    l->mr = mr;
    l->size = memory_region_size(mr);
    l->page = page;
    l->pending = bitmap_new(l->size / page);
    bitmap_fill(l->pending, l->size / page);
    qemu_mutex_init(&l->lock);
    memory_region_ref(mr);
    memory_region_set_log(mr, true, DIRTY_MEMORY_VGA);
    return l;
}

void sgi_engine_cpu_log_free(SGIEngineCpuLog *l)
{
    if (!l) {
        return;
    }
    memory_region_set_log(l->mr, false, DIRTY_MEMORY_VGA);
    memory_region_unref(l->mr);
    qemu_mutex_destroy(&l->lock);
    g_free(l->pending);
    g_free(l);
}

void sgi_engine_cpu_log_reset(SGIEngineCpuLog *l)
{
    QEMU_LOCK_GUARD(&l->lock);
    bitmap_fill(l->pending, l->size / l->page);
}

/* Move QEMU's bits into pending, which clears them there. Big lock held. */
void sgi_engine_cpu_log_collect(SGIEngineCpuLog *l)
{
    g_autofree DirtyBitmapSnapshot *snap =
        memory_region_snapshot_and_clear_dirty(l->mr, 0, l->size,
                                               DIRTY_MEMORY_VGA);
    hwaddr word = CPU_LOG_WORD_PAGES * l->page;

    QEMU_LOCK_GUARD(&l->lock);
    for (hwaddr a = 0; a < l->size; a += word) {
        if (!memory_region_snapshot_get_dirty(l->mr, snap, a, word)) {
            continue;
        }
        for (hwaddr p = a; p < a + word; p += l->page) {
            if (memory_region_snapshot_get_dirty(l->mr, snap, p, l->page)) {
                set_bit(p / l->page, l->pending);
            }
        }
    }
}

size_t sgi_engine_cpu_log_take(SGIEngineCpuLog *l, IrisEngineRun *out,
                               size_t cap)
{
    unsigned long pages = l->size / l->page, at, end;
    size_t n = 0;

    QEMU_LOCK_GUARD(&l->lock);
    for (at = find_first_bit(l->pending, pages); at < pages && n < cap;
         at = find_next_bit(l->pending, pages, end)) {
        end = find_next_zero_bit(l->pending, pages, at);
        out[n++] = (IrisEngineRun) {
            .offset = (uint64_t)at * l->page,
            .len = (uint64_t)(end - at) * l->page,
        };
        bitmap_clear(l->pending, at, end - at);
    }
    return n;
}

size_t sgi_engine_host_cpu_wrote(void *user, IrisEngineRun *out, size_t cap)
{
    SGIEngineHostCtx *c = user;

    return c->cpu_log ? sgi_engine_cpu_log_take(c->cpu_log, out, cap) : 0;
}

void sgi_engine_host_cpu_sync(void *user)
{
    SGIEngineHostCtx *c = user;

    if (c->cpu_log) {
        sgi_engine_cpu_log_collect(c->cpu_log);
    }
}

static int host_ram_read(void *user, uint64_t addr, uint8_t *buf, size_t len,
                         uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    int r = engine_ram_read(c, addr, buf, len);

    if (!r && swap) {
        engine_swap(buf, len, swap);
    }
    if (!r && c->dma_read) {
        c->dma_read(c->opaque, addr, buf, len);
    }
    return r;
}

static int host_ram_write(void *user, uint64_t addr, const uint8_t *buf,
                          size_t len, uint32_t swap)
{
    g_autofree uint8_t *tmp = g_memdup2(buf, len);

    if (swap) {
        engine_swap(tmp, len, swap);
    }
    return engine_ram_write(user, addr, tmp, len);
}

static int host_bus_read(void *user, uint64_t addr, uint8_t *buf, size_t len,
                         uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    int r = c->bus_read(c->opaque, addr, buf, len);

    if (!r && swap) {
        engine_swap(buf, len, swap);
    }
    return r;
}

static int host_bus_write(void *user, uint64_t addr, const uint8_t *buf,
                          size_t len, uint32_t swap)
{
    SGIEngineHostCtx *c = user;
    g_autofree uint8_t *tmp = g_memdup2(buf, len);

    if (swap) {
        engine_swap(tmp, len, swap);
    }
    return c->bus_write(c->opaque, addr, tmp, len);
}

static void host_notify(void *user)
{
    SGIEngineHostCtx *c = user;

    c->notify(c->opaque);
}

void sgi_engine_host_init(IrisEngineHost *host, SGIEngineHostCtx *ctx)
{
    *host = (IrisEngineHost) {
        .abi_version = IRIS_ENGINE_ABI_VERSION,
        .struct_size = sizeof(*host),
        .user = ctx,
        .ram_read = host_ram_read,
        .ram_write = host_ram_write,
        .bus_read = ctx->bus_read ? host_bus_read : NULL,
        .bus_write = ctx->bus_write ? host_bus_write : NULL,
        .notify = host_notify,
    };
}

static void engine_log(void *user, int level, const char *text)
{
    if (level == 1) {
        error_report("sgi-engine: %s", text);
    } else if (level == 2) {
        warn_report("sgi-engine: %s", text);
    } else {
        /* What the board does not support: lines carry their own prefix. */
        qemu_log_mask(LOG_GUEST_ERROR | LOG_UNIMP, "%s\n", text);
    }
}

void sgi_engine_log_init(void)
{
    static bool done;

    if (!done) {
        /* Debug lines cost a format each, so only when asked for. */
        iris_engine_log_set(engine_log, NULL,
                            qemu_loglevel_mask(LOG_GUEST_ERROR | LOG_UNIMP) ?
                            4 : 2);
        done = true;
    }
}

/* One wait on the engine lasts this long before the loop looks again. */
#define ENGINE_SLICE_NS (10 * SCALE_MS)

static bool engine_wait_slice(IrisEngine *e, int64_t budget_ns)
{
    IrisEngineIdle idle;
    uint64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    iris_engine_wait_idle(e, now, MIN(budget_ns, ENGINE_SLICE_NS), &idle);
    switch (idle.state) {
    case IRIS_ENGINE_IDLE:
        return true;
    case IRIS_ENGINE_STALLED_FRAME:
        iris_engine_frame(e, now);
        break;
    case IRIS_ENGINE_STALLED_TIME: {
        IrisEnginePump pump;

        iris_engine_advance(e, idle.stall_time, &pump);
        break;
    }
    default:
        break;
    }
    return false;
}

bool sgi_engine_wait_idle(IrisEngine *e, int64_t budget_ns)
{
    int64_t end = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + budget_ns;
    int64_t left = budget_ns;

    while (!engine_wait_slice(e, left)) {
        if (iris_engine_fault(e)) {
            return false;
        }
        left = end - qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
        if (left <= 0) {
            return false;
        }
    }
    return true;
}

bool sgi_engine_quiesce(IrisEngine *e, int64_t budget_ns, Error **errp)
{
    int64_t end = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) + budget_ns;
    int r;

    for (;;) {
        r = iris_engine_quiesce(e, ENGINE_SLICE_NS);
        if (r == IRIS_ENGINE_OK) {
            return true;
        }
        if (r != IRIS_ENGINE_MIDWAY) {
            break;
        }
        engine_wait_slice(e, 0);
        if (qemu_clock_get_ns(QEMU_CLOCK_REALTIME) >= end) {
            break;
        }
    }
    error_setg(errp, "%s", iris_engine_last_error(e) ?:
               iris_engine_fault(e) ?: "the engine did not quiesce");
    return false;
}

void sgi_engine_sync_dirty(IrisEngine *e, MemoryRegion *mr,
                           IrisEngineRun *runs, size_t cap)
{
    size_t n = iris_engine_drain_dirty(e, runs, cap);

    for (size_t i = 0; i < n; i++) {
        memory_region_set_dirty(mr, runs[i].offset, runs[i].len);
    }
}

/* A chunk in the blob: name[32], index and length (little endian), bytes. */
#define BLOB_HEAD (32 + 8 + 8)

static int blob_put(void *user, const char *name, uint64_t index,
                    const uint8_t *bytes, size_t len)
{
    GByteArray *out = user;
    uint8_t head[BLOB_HEAD] = {};

    pstrcpy((char *)head, 32, name);
    stq_le_p(head + 32, index);
    stq_le_p(head + 40, len);
    g_byte_array_append(out, head, sizeof(head));
    g_byte_array_append(out, bytes, len);
    return 0;
}

bool sgi_engine_save(IrisEngine *e, GByteArray *out, Error **errp)
{
    if (iris_engine_save(e, blob_put, out) != IRIS_ENGINE_OK) {
        error_setg(errp, "%s", iris_engine_last_error(e) ?:
                   "the engine could not save its state");
        return false;
    }
    return true;
}

typedef struct BlobSource {
    const uint8_t *data;
    size_t len;
    bool bad;
} BlobSource;

static int blob_next(void *user, IrisEngineChunk *chunk)
{
    BlobSource *s = user;
    uint64_t n;

    if (!s->len) {
        return 0;
    }
    if (s->len < BLOB_HEAD) {
        s->bad = true;
        return -1;
    }
    n = ldq_le_p(s->data + 40);
    if (n > s->len - BLOB_HEAD) {
        s->bad = true;
        return -1;
    }
    memset(chunk->name, 0, sizeof(chunk->name));
    memcpy(chunk->name, s->data, 31);
    chunk->index = ldq_le_p(s->data + 32);
    chunk->bytes = s->data + BLOB_HEAD;
    chunk->len = n;
    s->data += BLOB_HEAD + n;
    s->len -= BLOB_HEAD + n;
    return 1;
}

bool sgi_engine_load(IrisEngine *e, const uint8_t *data, size_t len,
                     Error **errp)
{
    BlobSource src = { .data = data, .len = len };
    int r = iris_engine_load(e, blob_next, &src);

    if (r == IRIS_ENGINE_OK) {
        return true;
    }
    error_setg(errp, "%s", src.bad ? "the engine's saved state is cut short" :
               iris_engine_last_error(e) ?: "the engine refused its state");
    return false;
}
