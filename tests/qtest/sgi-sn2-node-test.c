/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SN2 node builder: memory claims, NASID collisions and the per-node views,
 * on a fixture of three nodes with one processor on node 0 only; the ALAT
 * cases use two nodes with a processor each.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

#define NASID_SHIFT 38
#define CACHEABLE 0x3000000000ULL
#define NODE_RAM_SIZE 0x100000ULL
/* The fixture's windows onto each node's SHub registers and RAM. */
#define SHUB_WINDOW(k) ((1ULL << 50) + (uint64_t)(k) * 0x800000000ULL)
#define RAM_WINDOW(k) ((1ULL << 51) + (uint64_t)(k) * 0x1000000ULL)

#define FLASH_RESET 0xffa00000ULL
#define SHUB_ID 0x110060580ULL
#define SCRATCH2 0x1101d0100ULL
#define SLICE_PRESENT 0x120020080ULL
#define BTE0 0x1c10000ULL
#define BTE_NOTIFY 0x10
#define SCRATCH1 0x1101d0080ULL
#define PIO_WRITE_STATUS 0x120070200ULL
#define PIO_WRITE_STATUS_ALIAS 0x120070208ULL
/* Node @nasid's global register window, as node 0's view reaches it. */
#define GLOBAL_WINDOW(nasid) \
    (0x800000000ULL + ((uint64_t)(nasid) << NASID_SHIFT))

#define PATTERN_SIZE 2048
#define SRC_OFFSET 0x1000
#define DST_OFFSET 0x2000

static QTestState *start(const char *nasids)
{
    return qtest_initf("-machine x-sn2-node-test,nasids=%s", nasids);
}

/* The NASID field of a block-transfer address, offset bits clear. */
static uint64_t cacheable_nasid(unsigned nasid)
{
    return (uint64_t)nasid << NASID_SHIFT;
}

static uint64_t cacheable(unsigned nasid)
{
    return cacheable_nasid(nasid) | CACHEABLE;
}

static uint64_t shub_read(QTestState *qts, unsigned node, uint64_t reg)
{
    return qtest_readq(qts, SHUB_WINDOW(node) + reg);
}

static void put(QTestState *qts, uint64_t addr, uint8_t seed)
{
    uint8_t buf[PATTERN_SIZE];

    memset(buf, seed, sizeof(buf));
    qtest_memwrite(qts, addr, buf, sizeof(buf));
}

/* True when PATTERN_SIZE bytes at @addr all equal @seed. */
static bool holds(QTestState *qts, uint64_t addr, uint8_t seed)
{
    uint8_t buf[PATTERN_SIZE], want[PATTERN_SIZE];

    memset(want, seed, sizeof(want));
    qtest_memread(qts, addr, buf, sizeof(buf));
    return !memcmp(buf, want, sizeof(buf));
}

/* A block transfer on node @node's SHub: copy @src to @dst. */
static void bte_copy(QTestState *qts, unsigned node, uint64_t src,
                     uint64_t dst, uint64_t note)
{
    uint64_t base = SHUB_WINDOW(node) + BTE0;

    /* Length in 128-byte units, source, destination, notify, then control. */
    qtest_writeq(qts, base, PATTERN_SIZE >> 7);
    qtest_writeq(qts, base + 0x08, src);
    qtest_writeq(qts, base + 0x10, dst);
    qtest_writeq(qts, base + 0x20, note);
    qtest_writeq(qts, base + 0x18, BTE_NOTIFY);
}

static unsigned nasid_of(QTestState *qts, unsigned node)
{
    return shub_read(qts, node, SHUB_ID) >> 32 & 0x7ff;
}

/* Reset NASIDs 0, 2, 4: each claim holds its own node, none is aliased. */
static void test_claims_follow_nasids(void)
{
    QTestState *qts = start("0:2:4");

    g_assert_cmpuint(nasid_of(qts, 0), ==, 0);
    g_assert_cmpuint(nasid_of(qts, 1), ==, 2);
    g_assert_cmpuint(nasid_of(qts, 2), ==, 4);
    put(qts, cacheable(0) + 0x40, 0xa1);
    put(qts, cacheable(2) + 0x40, 0xb2);
    put(qts, cacheable(4) + 0x40, 0xc3);
    g_assert_true(holds(qts, cacheable(0) + 0x40, 0xa1));
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0xb2));
    g_assert_true(holds(qts, cacheable(4) + 0x40, 0xc3));
    for (unsigned k = 0; k < 3; k++) {
        g_assert_true(holds(qts, RAM_WINDOW(k) + 0x40, 0xa1 + 0x11 * k));
    }
    qtest_quit(qts);
}

/* Two nodes at NASID 2: both claims are off, and neither node's RAM is hit. */
static void test_shared_nasid_disables_both_claims(void)
{
    QTestState *qts = start("0:2:2");

    put(qts, cacheable(2) + 0x40, 0x5a);
    g_assert_false(holds(qts, cacheable(2) + 0x40, 0x5a));
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0));
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0));
    g_assert_true(holds(qts, RAM_WINDOW(2) + 0x40, 0));
    /* Node 0 is unique and still reached. */
    put(qts, cacheable(0) + 0x40, 0xa1);
    g_assert_true(holds(qts, RAM_WINDOW(0) + 0x40, 0xa1));
    /* A colliding node's own block transfer still reaches its own memory. */
    put(qts, RAM_WINDOW(1) + SRC_OFFSET, 0x2d);
    bte_copy(qts, 1, cacheable_nasid(2) | SRC_OFFSET,
             cacheable_nasid(2) | DST_OFFSET, cacheable_nasid(2) | 0x3000);
    g_assert_true(holds(qts, RAM_WINDOW(1) + DST_OFFSET, 0x2d));
    g_assert_true(holds(qts, RAM_WINDOW(2) + DST_OFFSET, 0));
    qtest_quit(qts);
}

/* Node 0 collides with node 1: its own transfer still lands, others' do not. */
static void test_node_zero_collision(void)
{
    QTestState *qts = start("0:0:2");

    put(qts, cacheable(0) + SRC_OFFSET, 0x3c);
    bte_copy(qts, 0, SRC_OFFSET, DST_OFFSET, 0x3000);
    g_assert_true(holds(qts, RAM_WINDOW(0) + DST_OFFSET, 0x3c));
    g_assert_true(holds(qts, RAM_WINDOW(1) + DST_OFFSET, 0));

    /* Node 2 copies within itself, then names NASID 0, whose claims are off. */
    put(qts, RAM_WINDOW(2) + SRC_OFFSET, 0x77);
    bte_copy(qts, 2, cacheable_nasid(2) | SRC_OFFSET,
             cacheable_nasid(2) | (DST_OFFSET + 0x10000),
             cacheable_nasid(2) | 0x3000);
    g_assert_true(holds(qts, RAM_WINDOW(2) + DST_OFFSET + 0x10000, 0x77));
    bte_copy(qts, 2, cacheable_nasid(2) | SRC_OFFSET, DST_OFFSET,
             cacheable_nasid(2) | 0x3000);
    g_assert_true(holds(qts, RAM_WINDOW(0) + DST_OFFSET, 0x3c));
    g_assert_true(holds(qts, RAM_WINDOW(1) + DST_OFFSET, 0));
    qtest_quit(qts);
}

/* A block transfer to another node's NASID lands in that node's claim. */
static void test_block_transfer_reaches_a_claim(void)
{
    QTestState *qts = start("0:2:4");

    put(qts, cacheable(0) + SRC_OFFSET, 0x6d);
    bte_copy(qts, 0, SRC_OFFSET, cacheable_nasid(4) | DST_OFFSET, 0x3000);
    g_assert_true(holds(qts, RAM_WINDOW(2) + DST_OFFSET, 0x6d));
    g_assert_true(holds(qts, cacheable(4) + DST_OFFSET, 0x6d));
    g_assert_true(holds(qts, RAM_WINDOW(1) + DST_OFFSET, 0));
    qtest_quit(qts);
}

/* A NASID write or a reset re-places the claims; nothing is stale. */
static void test_nasid_write_and_reset_replace_claims(void)
{
    QTestState *qts = start("0:2:4");
    uint64_t id = shub_read(qts, 2, SHUB_ID);

    put(qts, RAM_WINDOW(2) + 0x40, 0xc3);
    g_assert_true(holds(qts, cacheable(4) + 0x40, 0xc3));

    /* Node 2 takes NASID 2 beside node 1: both claims go. */
    qtest_writeq(qts, SHUB_WINDOW(2) + SHUB_ID, (id & ~(0x7ffULL << 32)) |
                 2ULL << 32);
    g_assert_cmpuint(nasid_of(qts, 2), ==, 2);
    g_assert_false(holds(qts, cacheable(2) + 0x40, 0xc3));
    g_assert_true(holds(qts, cacheable(4) + 0x40, 0));

    /* NASID 6 is free: the claim comes back there, and only there. */
    qtest_writeq(qts, SHUB_WINDOW(2) + SHUB_ID, (id & ~(0x7ffULL << 32)) |
                 6ULL << 32);
    g_assert_true(holds(qts, cacheable(6) + 0x40, 0xc3));
    g_assert_true(holds(qts, cacheable(4) + 0x40, 0));

    qtest_system_reset(qts);
    g_assert_cmpuint(nasid_of(qts, 2), ==, 4);
    put(qts, RAM_WINDOW(2) + 0x40, 0xc3);
    g_assert_true(holds(qts, cacheable(4) + 0x40, 0xc3));
    g_assert_true(holds(qts, cacheable(6) + 0x40, 0));
    qtest_quit(qts);
}

/*
 * A reset zeroes every node's memory to its last byte, as the PROM's memory
 * init zero-fills DRAM. The fixture gives each node a plain RAM region, not
 * the alias into machine RAM that real machines use.
 */
static void test_reset_clears_memory(void)
{
    QTestState *qts = start("0:2:4");

    for (unsigned k = 0; k < 3; k++) {
        put(qts, RAM_WINDOW(k) + 0x40, 0xa1 + k);
        put(qts, RAM_WINDOW(k) + NODE_RAM_SIZE - PATTERN_SIZE, 0xc3 + k);
    }
    qtest_system_reset(qts);
    for (unsigned k = 0; k < 3; k++) {
        g_assert_true(holds(qts, RAM_WINDOW(k) + 0x40, 0));
        g_assert_true(holds(qts, RAM_WINDOW(k) + NODE_RAM_SIZE - PATTERN_SIZE,
                            0));
    }
    qtest_quit(qts);
}

/* Node 0's own memory follows its NASID in node 0's view. */
static void test_own_memory_follows_the_nasid(void)
{
    QTestState *qts = start("0:2:4");
    uint64_t id = shub_read(qts, 0, SHUB_ID);

    put(qts, RAM_WINDOW(0) + 0x40, 0xa1);
    qtest_writeq(qts, SHUB_WINDOW(0) + SHUB_ID, (id & ~(0x7ffULL << 32)) |
                 6ULL << 32);
    g_assert_true(holds(qts, cacheable(6) + 0x40, 0xa1));
    g_assert_true(holds(qts, cacheable(0) + 0x40, 0));
    /* The fixed forms still name this node's RAM. */
    g_assert_true(holds(qts, 0x40, 0xa1));
    g_assert_true(holds(qts, 0x10000000000ULL | 0x40, 0xa1));
    qtest_quit(qts);
}

/* A node without memory has no claim but still counts in the collision rule. */
static void test_memoryless_node_counts_in_collisions(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,nasids=0:2:2,"
                                 "rams=1:0:1");
    uint64_t id = shub_read(qts, 1, SHUB_ID);

    put(qts, RAM_WINDOW(2) + 0x40, 0xc3);
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0));
    /* Node 1 moves to a free NASID: node 2's claim comes back. */
    qtest_writeq(qts, SHUB_WINDOW(1) + SHUB_ID, (id & ~(0x7ffULL << 32)) |
                 6ULL << 32);
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0xc3));
    g_assert_true(holds(qts, cacheable(6) + 0x40, 0));
    qtest_quit(qts);
}

/* The flash is read-only at the reset window; no node memory sits there. */
static void test_flash_reset_window(void)
{
    QTestState *qts = start("0:2:4");

    g_assert_cmphex(qtest_readq(qts, FLASH_RESET), ==, UINT64_MAX);
    qtest_writeq(qts, FLASH_RESET, 0x1234);
    g_assert_cmphex(qtest_readq(qts, FLASH_RESET), ==, UINT64_MAX);
    qtest_quit(qts);
}

/* A load above 4 GiB in compatibility space reads zero and is logged. */
static void test_compat_hole_reads_zero(void)
{
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("sgi-sn2-node-XXXXXX", &log, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine x-sn2-node-test -d unimp -D %s", log);
    g_assert_cmphex(qtest_readq(qts, 1ULL << 32), ==, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, NULL));
    g_assert_nonnull(strstr(contents, "compatibility-space hole"));
    unlink(log);
}

/* Every node's SH_SCRATCH2 ends in 0x6c; its slab field differs per node. */
static void test_identity_word_differs_by_slab(void)
{
    QTestState *qts = start("0:2:4");

    for (unsigned k = 0; k < 3; k++) {
        uint64_t word = shub_read(qts, k, SCRATCH2);

        g_assert_cmphex(word & 0xff, ==, 0x6c);
        g_assert_cmphex(word >> 16 & 7, ==, k);
        g_assert_cmphex(word & ~(7ULL << 16), ==, 0x410006c);
    }
    qtest_system_reset(qts);
    g_assert_cmphex(shub_read(qts, 1, SCRATCH2), ==, 0x411006c);
    qtest_quit(qts);
}

/* A node with processors lists them by slice; a headless node has none. */
static void test_headless_nodes_have_no_slices(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,cpus=2:1:0 "
                                 "-smp 3");

    g_assert_cmphex(shub_read(qts, 0, SLICE_PRESENT), ==, 7);
    g_assert_cmphex(shub_read(qts, 1, SLICE_PRESENT), ==, 5);
    g_assert_cmphex(shub_read(qts, 2, SLICE_PRESENT), ==, 0);
    qtest_quit(qts);
}

#define UART 0x7fed40000ULL
#define UART_RBR (UART + 0x00)
#define UART_FCR (UART + 0x10)
#define UART_LSR (UART + 0x28)

/* An L1 request 0x000e (slab) at index 5, framed as the PROM sends it. */
static const uint8_t slab_request[] = {
    0x7e, 0x05, 0x0f, 0xff, 0xf0, 0x06, 0x00, 0x0e, 0x00, 0xe0, 0xbe, 0x7e,
};
/* Its answers: the slab, as the link's own number. */
static const uint8_t slab_reply[2][15] = {
    { 0x7e, 0x25, 0, 0, 0, 0, 0x01, 0, 0, 0, 0, 0x00, 0xb1, 0xe2, 0x7e },
    { 0x7e, 0x25, 0, 0, 0, 0, 0x01, 0, 0, 0, 0, 0x01, 0x38, 0xf3, 0x7e },
};

/* The node's L1 link answers the slab its SH_SCRATCH2 carries. */
static void test_l1_link_matches_the_slab(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,nasids=0:2,"
                                 "with-l1=on");

    for (unsigned k = 0; k < 2; k++) {
        uint64_t window = SHUB_WINDOW(k);
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
        uint8_t reply[sizeof(slab_reply[0])];

        qtest_writeb(qts, window + UART_FCR, 0x01);
        for (unsigned i = 0; i < sizeof(slab_request); i++) {
            qtest_writeb(qts, window + UART_RBR, slab_request[i]);
        }
        for (unsigned i = 0; i < sizeof(reply); i++) {
            while (!(qtest_readb(qts, window + UART_LSR) & 1)) {
                g_assert_cmpint(g_get_monotonic_time(), <, deadline);
                g_usleep(1000);
            }
            reply[i] = qtest_readb(qts, window + UART_RBR);
        }
        g_assert_cmpmem(reply, sizeof(reply), slab_reply[k],
                        sizeof(slab_reply[k]));
        g_assert_cmphex(shub_read(qts, k, SCRATCH2) >> 16 & 7, ==, k);
    }
    qtest_quit(qts);
}

static QTestState *start_cabled(const char *nasids, const char *cables)
{
    return qtest_initf("-machine x-sn2-node-test,nasids=%s,cables=%s", nasids,
                       cables);
}

static void set_cable(QTestState *qts, unsigned cable, bool down)
{
    g_autofree char *path = g_strdup_printf("/machine/cable%u", cable);

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'down', 'value': %i}}", path, down);
}

/* The error bits of node 0's PIO write status; a refused store sets them. */
static uint64_t pio_error(QTestState *qts)
{
    return shub_read(qts, 0, PIO_WRITE_STATUS) & 7;
}

static void clear_pio_error(QTestState *qts)
{
    qtest_writeq(qts, SHUB_WINDOW(0) + PIO_WRITE_STATUS_ALIAS, 7);
    g_assert_cmphex(pio_error(qts), ==, 0);
}

/* Node 0's view reaches a cabled node's registers, and only while cabled. */
static void test_remote_registers_need_the_cable(void)
{
    QTestState *qts = start_cabled("0:2:4", "0-1");

    qtest_writeq(qts, GLOBAL_WINDOW(2) + SCRATCH1, 0x1234);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_WINDOW(2) + SCRATCH1), ==, 0x1234);
    g_assert_cmphex(shub_read(qts, 1, SCRATCH1), ==, 0x1234);
    g_assert_cmphex(shub_read(qts, 0, SCRATCH1), ==, 0);
    g_assert_cmphex(pio_error(qts), ==, 0);

    /* Node 2 holds NASID 4 but no cable reaches it. */
    qtest_writeq(qts, GLOBAL_WINDOW(4) + SCRATCH1, 0x77);
    g_assert_cmphex(pio_error(qts), !=, 0);
    g_assert_cmphex(shub_read(qts, 2, SCRATCH1), ==, 0);
    clear_pio_error(qts);

    set_cable(qts, 0, true);
    qtest_writeq(qts, GLOBAL_WINDOW(2) + SCRATCH1, 0x5678);
    g_assert_cmphex(pio_error(qts), !=, 0);
    g_assert_cmphex(shub_read(qts, 1, SCRATCH1), ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_WINDOW(2) + SCRATCH1), ==, 0);
    set_cable(qts, 0, false);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_WINDOW(2) + SCRATCH1), ==, 0x1234);
    qtest_quit(qts);
}

/* The remote region stays mapped when the far node's NASID moves. */
static void test_remote_registers_follow_a_nasid_move(void)
{
    QTestState *qts = start_cabled("0:2", "0-1");
    uint64_t id = shub_read(qts, 1, SHUB_ID);

    qtest_writeq(qts, GLOBAL_WINDOW(2) + SCRATCH1, 0x1234);
    qtest_writeq(qts, SHUB_WINDOW(1) + SHUB_ID, (id & ~(0x7ffULL << 32)) |
                 6ULL << 32);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_WINDOW(6) + SCRATCH1), ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, GLOBAL_WINDOW(2) + SCRATCH1), ==, 0);
    qtest_quit(qts);
}

/* A claim goes when every cable of its node is down, and returns with one. */
static void test_claim_follows_the_cable(void)
{
    QTestState *qts = start_cabled("0:2:4", "0-1");

    put(qts, cacheable(2) + 0x40, 0x5a);
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));

    set_cable(qts, 0, true);
    put(qts, cacheable(2) + 0x1000, 0x6b);
    /* The store is dropped, not refused. */
    g_assert_cmphex(pio_error(qts), ==, 0);
    g_assert_false(holds(qts, cacheable(2) + 0x40, 0x5a));
    g_assert_false(holds(qts, cacheable(2) + 0x1000, 0x6b));
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x1000, 0));
    /* Own memory is an overlay, and a node with no cable has no cut. */
    put(qts, cacheable(0) + 0x40, 0xa1);
    g_assert_true(holds(qts, RAM_WINDOW(0) + 0x40, 0xa1));
    put(qts, cacheable(4) + 0x40, 0xc3);
    g_assert_true(holds(qts, RAM_WINDOW(2) + 0x40, 0xc3));

    set_cable(qts, 0, false);
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0x5a));
    put(qts, cacheable(2) + 0x1000, 0x6b);
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x1000, 0x6b));
    qtest_quit(qts);
}

/* A node on two cables stays claimed until both are down. */
static void test_claim_needs_every_cable_down(void)
{
    QTestState *qts = start_cabled("0:2:4", "0-1:1-2");

    put(qts, cacheable(2) + 0x40, 0x5a);
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));
    set_cable(qts, 0, true);
    /* Node 0's only cable is down; node 1 still has the one to node 2. */
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0x5a));
    set_cable(qts, 1, true);
    g_assert_false(holds(qts, cacheable(2) + 0x40, 0x5a));
    g_assert_false(holds(qts, cacheable(4) + 0x40, 0x5a));
    set_cable(qts, 0, false);
    g_assert_true(holds(qts, cacheable(2) + 0x40, 0x5a));
    g_assert_false(holds(qts, cacheable(4) + 0x40, 0x5a));
    qtest_quit(qts);
}

/* Cables do not lift a NASID collision: neither claim, no register path. */
static void test_collision_holds_with_cables(void)
{
    QTestState *qts = start_cabled("0:2:2", "0-1:1-2");

    put(qts, cacheable(2) + 0x40, 0x5a);
    g_assert_false(holds(qts, cacheable(2) + 0x40, 0x5a));
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0));
    g_assert_true(holds(qts, RAM_WINDOW(2) + 0x40, 0));
    qtest_writeq(qts, GLOBAL_WINDOW(2) + SCRATCH1, 0x1234);
    g_assert_cmphex(pio_error(qts), !=, 0);
    g_assert_cmphex(shub_read(qts, 1, SCRATCH1), ==, 0);
    g_assert_cmphex(shub_read(qts, 2, SCRATCH1), ==, 0);
    qtest_quit(qts);
}

/* Encodings from ia64-cpu-test: A4 adds, M4 st8, B1 br.cond. */
#define NOP (UINT64_C(1) << 27)

static void bundle(QTestState *s, uint64_t addr, unsigned template,
                   uint64_t a, uint64_t b, uint64_t c)
{
    uint8_t bytes[16];

    stq_le_p(bytes, template | (a << 5) | (b << 46));
    stq_le_p(bytes + 8, (b >> 18) | (c << 23));
    qtest_memwrite(s, addr, bytes, sizeof(bytes));
}

static uint64_t adds(unsigned dest, int imm, unsigned source)
{
    unsigned v = (unsigned)imm & 0x3fff;

    return (UINT64_C(8) << 37) | (UINT64_C(2) << 34) |
           ((uint64_t)(v >> 13) << 36) |
           ((uint64_t)((v >> 7) & 0x3f) << 27) |
           ((uint64_t)source << 20) | ((uint64_t)(v & 0x7f) << 13) |
           (dest << 6);
}

/* M1 loads: x6 3 is ld8, 0x0b ld8.a, 0x27 ld8.c.nc. */
static uint64_t ld8_x(unsigned x6, unsigned dest, unsigned base)
{
    return (UINT64_C(4) << 37) | ((uint64_t)x6 << 30) |
           ((uint64_t)base << 20) | (dest << 6);
}

static uint64_t st8(unsigned base, unsigned source)
{
    return (UINT64_C(4) << 37) | (UINT64_C(0x33) << 30) |
           ((uint64_t)base << 20) | (source << 13);
}

static uint64_t branch(int displacement)
{
    unsigned field = (displacement / 16) & 0x1fffff;

    return (UINT64_C(4) << 37) | ((uint64_t)(field >> 20) << 36) |
           ((uint64_t)(field & 0xfffff) << 13);
}

/*
 * The processor fetches from and stores to RAM at address 0, which only its
 * node's view holds: the shared space has no memory there.
 */
static void test_processor_runs_from_its_nodes_view(void)
{
    QTestState *s = qtest_init("-machine x-sn2-node-test -accel tcg -S "
                               "-device loader,addr=0x2000,cpu-num=0");
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    uint64_t marker;

    bundle(s, 0x2000, 1, adds(10, 0x1000, 0), adds(13, 0x42, 0), NOP);
    bundle(s, 0x2010, 8, st8(10, 13), NOP, NOP);
    bundle(s, 0x2020, 0x11, NOP, NOP, branch(0));
    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    do {
        marker = qtest_readq(s, 0x1000);
    } while (marker != 0x42 && g_get_monotonic_time() < deadline);
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(marker, ==, 0x42);
    g_assert_cmphex(qtest_readq(s, RAM_WINDOW(0) + 0x1000), ==, 0x42);
    qtest_quit(s);
}

/* SHub 2 nodes. Offsets are local-window offsets, as the fixture maps them. */
#define SHUB2_NODE_WORD 0x10060f00ULL
#define SHUB2_SLICE_PRESENT 0x20020010ULL
#define SHUB2_ADDRESS_MODE_WORD 0x20110000ULL
#define SHUB2_LOCAL 0x200000000ULL
#define SHUB2_GLOBAL 0x300000000ULL
#define RESET_WINDOW2 0xff400000ULL
#define RESET_WINDOW2_SIZE 0xc00000ULL
/* Word at offset o of the fixture's SHub 2 image. */
#define IMAGE_WORD(o) (0x5348423200000000ULL | (o))

/* Address mode V: NASID shift 40 - V, cacheable space at 3 << (38 - V). */
static uint64_t cacheable2(unsigned v, unsigned nasid)
{
    return (uint64_t)nasid << (40 - v) | 3ULL << (38 - v);
}

static QTestState *start2(unsigned v, const char *extra)
{
    return qtest_initf("-machine x-sn2-node-test,shub-type=sgi-shub2,"
                       "address-mode=%u%s%s", v, extra[0] ? "," : "", extra);
}

static void set_nasid2(QTestState *qts, unsigned node, unsigned nasid)
{
    qtest_writeq(qts, SHUB_WINDOW(node) + SHUB2_NODE_WORD,
                 (uint64_t)nasid << 32);
    g_assert_cmphex(qtest_readq(qts, SHUB_WINDOW(node) + SHUB2_NODE_WORD) >>
                    32, ==, nasid);
}

/* Two SHub 2 nodes on a cable: the claims follow the cable, as on SHub 1. */
static void test_shub2_nodes_on_a_cable(void)
{
    QTestState *qts = start2(0, "cables=0-1");

    set_nasid2(qts, 1, 2);
    set_nasid2(qts, 2, 4);
    put(qts, cacheable2(0, 2) + 0x40, 0x5a);
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));

    set_cable(qts, 0, true);
    put(qts, cacheable2(0, 2) + 0x1000, 0x6b);
    g_assert_false(holds(qts, cacheable2(0, 2) + 0x40, 0x5a));
    g_assert_true(holds(qts, RAM_WINDOW(1) + 0x1000, 0));
    /* Node 2 has no cable, so it is a lone node and stays claimed. */
    put(qts, cacheable2(0, 4) + 0x40, 0xc3);
    g_assert_true(holds(qts, RAM_WINDOW(2) + 0x40, 0xc3));

    set_cable(qts, 0, false);
    g_assert_true(holds(qts, cacheable2(0, 2) + 0x40, 0x5a));
    qtest_quit(qts);
}

/* Each address mode puts a claim, and a node's own memory, at its shift. */
static void test_shub2_claims_follow_the_address_mode(void)
{
    static const unsigned modes[] = { 0, 2, 4 };

    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        unsigned v = modes[i];
        QTestState *qts = start2(v, "");

        /* The node's windows reach a SHub that reads back its V. */
        g_assert_cmphex(qtest_readq(qts, SHUB2_LOCAL + SHUB2_ADDRESS_MODE_WORD),
                        ==, v);
        g_assert_cmphex(qtest_readq(qts, SHUB2_GLOBAL +
                                    SHUB2_ADDRESS_MODE_WORD), ==, v);
        set_nasid2(qts, 1, 2);
        put(qts, cacheable2(v, 2) + 0x40, 0x5a);
        g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));
        /* No other mode's address reaches it. */
        for (unsigned j = 0; j < ARRAY_SIZE(modes); j++) {
            if (modes[j] != v) {
                put(qts, cacheable2(modes[j], 2) + 0x4000, 0x77);
                g_assert_true(holds(qts, RAM_WINDOW(1) + 0x4000, 0));
            }
        }
        /* Node 0's own memory follows its NASID at the same shift. */
        put(qts, RAM_WINDOW(0) + 0x40, 0xa1);
        set_nasid2(qts, 0, 6);
        g_assert_cmphex(qtest_readq(qts, SHUB2_GLOBAL | 6ULL << (40 - v) |
                                    SHUB2_ADDRESS_MODE_WORD), ==, v);
        g_assert_true(holds(qts, cacheable2(v, 6) + 0x40, 0xa1));
        g_assert_true(holds(qts, cacheable2(v, 0) + 0x40, 0));
        qtest_quit(qts);
    }
}

/* The PROM zeroes node RAM through address space 2: a plain RAM alias. */
static void test_shub2_amo_alias_of_node_ram(void)
{
    static const unsigned modes[] = { 0, 2 };

    for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
        unsigned v = modes[i];
        uint64_t as2 = 2ULL << (38 - v), as1 = 1ULL << (38 - v);
        QTestState *qts = start2(v, "");

        qtest_writeq(qts, as2 + 0x80, 0x1122334455667788ULL);
        g_assert_cmphex(qtest_readq(qts, cacheable2(v, 0) + 0x80), ==,
                        0x1122334455667788ULL);
        g_assert_cmphex(qtest_readq(qts, as2 + 0x80), ==,
                        0x1122334455667788ULL);
        qtest_writeq(qts, as1 + 0x100, 0x99);
        g_assert_cmphex(qtest_readq(qts, RAM_WINDOW(0) + 0x100), ==, 0);
        /* The alias follows the NASID: the old address reaches no RAM. */
        set_nasid2(qts, 0, 6);
        qtest_writeq(qts, as2 + 0x180, 0x55);
        g_assert_cmphex(qtest_readq(qts, RAM_WINDOW(0) + 0x180), ==, 0);
        qtest_writeq(qts, (6ULL << (40 - v)) + as2 + 0x180, 0x66);
        g_assert_cmphex(qtest_readq(qts, RAM_WINDOW(0) + 0x180), ==, 0x66);
        qtest_quit(qts);
    }
}

/* A SHub 1 node has no address space 2 alias (shift 36 there). */
static void test_shub1_has_no_amo_alias(void)
{
    QTestState *qts = start("0:2:4");

    qtest_writeq(qts, (2ULL << 36) + 0x80, 0x77);
    g_assert_cmphex(qtest_readq(qts, RAM_WINDOW(0) + 0x80), ==, 0);
    qtest_quit(qts);
}

/* A NASID beyond the mode's bits is not claimed or aliased for the CPUs. */
static void test_shub2_nasid_range(void)
{
    static const struct { unsigned v, in, out; } cases[] = {
        { 0, 0x3fe, 0x400 }, { 2, 0xffe, 0x1000 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        unsigned v = cases[i].v;
        QTestState *qts = start2(v, "");

        set_nasid2(qts, 1, cases[i].in);
        put(qts, cacheable2(v, cases[i].in) + 0x40, 0x5a);
        g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));
        set_nasid2(qts, 1, cases[i].out);
        put(qts, cacheable2(v, cases[i].out) + 0x40, 0x6b);
        g_assert_true(holds(qts, RAM_WINDOW(1) + 0x40, 0x5a));
        g_assert_false(holds(qts, cacheable2(v, cases[i].out) + 0x40, 0x6b));
        /* Node 0's own memory is not placed there either. */
        put(qts, RAM_WINDOW(0) + 0x40, 0xa1);
        set_nasid2(qts, 0, cases[i].in);
        g_assert_true(holds(qts, cacheable2(v, cases[i].in) + 0x40, 0xa1));
        set_nasid2(qts, 0, cases[i].out);
        g_assert_false(holds(qts, cacheable2(v, cases[i].out) + 0x40, 0xa1));
        qtest_quit(qts);
    }
}

/* A machine the node refuses exits with its message; one that starts dies. */
static void check_start_fails(const char *args, const char *message)
{
    g_autofree char *machine = g_strdup_printf("x-sn2-node-test,%s", args);
    const char *argv[] = {
        qtest_qemu_binary(NULL), "-M", machine, "-display", "none", "-S",
        "-accel", "qtest", "-qtest", "null",
        "-run-with", "exit-with-parent=on", NULL
    };
    g_autofree char *error_output = NULL;
    GPid pid;
    int err_fd, status = 0;
    bool exited = false;
    GIOChannel *err;

    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD, NULL,
                                           NULL, &pid, NULL, NULL, &err_fd,
                                           NULL));
    for (unsigned i = 0; i < 200 && !exited; i++) {
        exited = waitpid(pid, &status, WNOHANG) == pid;
        if (!exited) {
            g_usleep(100000);
        }
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    err = g_io_channel_unix_new(err_fd);
    g_io_channel_set_close_on_unref(err, true);
    g_io_channel_read_to_end(err, &error_output, NULL, NULL);
    g_io_channel_unref(err);
    g_assert_true(exited);
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(error_output, message));
    g_spawn_close_pid(pid);
}

static void test_shub2_realize_refusals(void)
{
    check_start_fails("shub-type=sgi-shub2,address-mode=5",
                      "sgi-sn2-node: address-mode 5 is above 4");
    check_start_fails("address-mode=2",
                      "address-mode is for sgi-shub2");
    check_start_fails("shub-type=sgi-shub3", "shub-type sgi-shub3 is not "
                      "supported");
    check_start_fails("shub-type=sgi-shub2,image-size=13631488",
                      "does not fit the 12 MiB reset window");
}

/* The test L1 has two links; the third node's slab has none. */
static void test_shub2_l1_without_a_link_is_refused(void)
{
    check_start_fails("shub-type=sgi-shub2,with-l1=on",
                      "the L1 has no link for slab 2");
}

#define SHUB2_L1_TX 0x10038000ULL
#define SHUB2_L1_RX 0x10038100ULL
#define SHUB2_L1_RX_STATUS 0x10038180ULL

/* A SHub 2 node's word link reaches the L1 link of its slab. */
static void test_shub2_l1_word_link(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,nasids=0:2,"
                                 "shub-type=sgi-shub2,with-l1=on");
    uint64_t base = SHUB_WINDOW(1);
    uint8_t request[16], reply[16];
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    /* The slab request, padded with the frame flag to two words. */
    memset(request, 0x7e, sizeof(request));
    memcpy(request, slab_request, sizeof(slab_request));
    for (unsigned i = 0; i < sizeof(request); i += 8) {
        qtest_writeq(qts, base + SHUB2_L1_TX, ldq_le_p(request + i));
    }
    for (unsigned i = 0; i < sizeof(reply); i += 8) {
        while (!qtest_readq(qts, base + SHUB2_L1_RX_STATUS)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        stq_le_p(reply + i, qtest_readq(qts, base + SHUB2_L1_RX));
        qtest_writeq(qts, base + SHUB2_L1_RX_STATUS, 0);
    }
    /* Node 1's word link is link 1: its reply names slab 1. */
    g_assert_cmpmem(reply, sizeof(slab_reply[1]), slab_reply[1],
                    sizeof(slab_reply[1]));
    qtest_quit(qts);
}

/* The 12 MiB image answers at 0xff400000, read-only; below it nothing. */
static void test_shub2_reset_window(void)
{
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("sgi-sn2-node-XXXXXX", &log, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    qts = qtest_initf("-machine x-sn2-node-test,shub-type=sgi-shub2 -d unimp "
                      "-D %s", log);
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2), ==, IMAGE_WORD(0));
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + 0x600000), ==,
                    IMAGE_WORD(0x600000));
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + RESET_WINDOW2_SIZE - 8),
                    ==, IMAGE_WORD(RESET_WINDOW2_SIZE - 8));
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 - 8), ==, 0);
    qtest_writeq(qts, RESET_WINDOW2 + 0x1000, 0x1234);
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + 0x1000), ==,
                    IMAGE_WORD(0x1000));
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, NULL));
    g_assert_nonnull(strstr(contents, "the flash is not write-enabled"));
    unlink(log);
}

/* A 4 KiB image sits at the window's start; the rest reads erased. */
static void test_shub2_short_image_is_erased_past_its_end(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,"
                                 "shub-type=sgi-shub2,image-size=4096");

    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2), ==, IMAGE_WORD(0));
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + 0xff8), ==,
                    IMAGE_WORD(0xff8));
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + 0x1000), ==, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + 0x600000), ==, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, RESET_WINDOW2 + RESET_WINDOW2_SIZE - 8),
                    ==, ~0ULL);
    qtest_quit(qts);
}

static uint64_t sapic_id(QTestState *qts, const char *cpu)
{
    g_autofree char *path = g_strdup_printf("/machine/node0/%s", cpu);
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': 'sapic-id'}}", path);
    uint64_t id = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return id;
}

/* A SHub 2 node's slices are 0 and 1; the second is sapic id 0x0080. */
static void test_shub2_second_processor(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,"
                                 "shub-type=sgi-shub2,cpus=2:1:0 -smp 3");

    g_assert_cmphex(sapic_id(qts, "cpu0"), ==, 0);
    g_assert_cmphex(sapic_id(qts, "cpu1"), ==, 0x0080);
    g_assert_cmphex(qtest_readq(qts, SHUB_WINDOW(0) + SHUB2_SLICE_PRESENT), ==,
                    7);
    g_assert_cmphex(qtest_readq(qts, SHUB_WINDOW(1) + SHUB2_SLICE_PRESENT), ==,
                    5);
    g_assert_cmphex(qtest_readq(qts, SHUB_WINDOW(2) + SHUB2_SLICE_PRESENT), ==,
                    0);
    qtest_quit(qts);
}

/* A SHub 1 node's second processor is slice 2, sapic id 0x0100. */
static void test_shub1_second_processor(void)
{
    QTestState *qts = qtest_init("-machine x-sn2-node-test,cpus=2:0:0 -smp 2");

    g_assert_cmphex(sapic_id(qts, "cpu1"), ==, 0x0100);
    qtest_quit(qts);
}

static uint64_t from_cr(unsigned dest, unsigned cr)
{
    return (UINT64_C(1) << 37) | (UINT64_C(0x24) << 27) |
           ((uint64_t)cr << 20) | (dest << 6);
}

static uint64_t to_cr(unsigned cr, unsigned source)
{
    return (UINT64_C(1) << 37) | (UINT64_C(0x2c) << 27) |
           ((uint64_t)cr << 20) | (source << 13);
}

static uint64_t add(unsigned dest, unsigned a, unsigned b)
{
    return (UINT64_C(8) << 37) | ((uint64_t)b << 20) | (a << 13) |
           (dest << 6);
}

static void step(QTestState *s, uint64_t *at, uint64_t insn)
{
    bundle(s, *at, 1, insn, NOP, NOP);
    *at += 16;
}

/* The node id change's cr.lid bits 31:16 for @slice and @nasid. */
static uint64_t node_id_lid(unsigned slice, unsigned nasid)
{
    return (uint64_t)((slice << 7) | ((nasid >> 1) & 0x7f) |
                      (((nasid >> 8) & 0x3f) << 10)) << 16;
}

/* The program's code for cr.lid = @value << 16, read back into @dest. */
static void lid_round_trip(QTestState *s, uint64_t *at, unsigned dest,
                           unsigned value)
{
    step(s, at, adds(9, value, 0));
    for (unsigned i = 0; i < 16; i++) {
        step(s, at, add(9, 9, 9));
    }
    step(s, at, to_cr(64, 9));
    step(s, at, from_cr(dest, 64));
}

/* The node id change's cr.lid write must read back, or the firmware stops. */
static void test_shub2_cr_lid_round_trips(void)
{
    QTestState *s = qtest_init("-machine x-sn2-node-test,shub-type=sgi-shub2 "
                               "-accel tcg -S "
                               "-device loader,addr=0x2000,cpu-num=0");
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    uint64_t at = 0x2000;

    step(s, &at, adds(14, 0x1000, 0));
    step(s, &at, from_cr(10, 64));              /* cr.lid at reset */
    lid_round_trip(s, &at, 11, node_id_lid(0, 0x2f4) >> 16);
    lid_round_trip(s, &at, 12, node_id_lid(1, 0x2f4) >> 16);
    bundle(s, at, 1, st8(14, 10), adds(15, 8, 14), NOP);
    bundle(s, at + 16, 1, st8(15, 11), adds(15, 16, 14), NOP);
    bundle(s, at + 32, 1, st8(15, 12), adds(15, 24, 14), adds(16, 0x42, 0));
    bundle(s, at + 48, 1, st8(15, 16), NOP, NOP);
    bundle(s, at + 64, 0x11, NOP, NOP, branch(0));
    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    while (qtest_readq(s, 0x1018) != 0x42 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(qtest_readq(s, 0x1018), ==, 0x42);
    g_assert_cmphex(qtest_readq(s, 0x1000), ==, 0);
    g_assert_cmphex(qtest_readq(s, 0x1008), ==, node_id_lid(0, 0x2f4));
    g_assert_cmphex(qtest_readq(s, 0x1010), ==, node_id_lid(1, 0x2f4));
    qtest_quit(s);
}

/*
 * Node 0 holds an entry for 0x1000, node 1 stores to [0x1800]; ld8.c.nc then
 * gives 0x11 (kept), or 0x77 or 0x88 (reloaded: the host changed the dword).
 */
static uint64_t alat_remote_store(const char *nasids, uint64_t store_address)
{
    QTestState *s = qtest_initf("-machine x-sn2-node-test,nasids=%s,"
                                "cpus=1:1 -smp 2 -accel tcg,thread=multi -S "
                                "-device loader,addr=0x2000,cpu-num=0 "
                                "-device loader,addr=0x4000,cpu-num=1",
                                nasids);
    int64_t deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    uint64_t at = 0x2000;
    uint64_t result;

    qtest_writeq(s, RAM_WINDOW(0) + 0x1000, 0x11);
    qtest_writeq(s, RAM_WINDOW(1) + 0x1800, store_address);
    /* Node 0: ld8.a r11 = [0x1000], mark 0x1100, park at 0x2050. */
    step(s, &at, adds(14, 0x1000, 0));
    step(s, &at, ld8_x(0x0b, 11, 14));
    step(s, &at, adds(15, 0x1100, 0));
    step(s, &at, adds(17, 1, 0));
    step(s, &at, st8(15, 17));
    bundle(s, 0x2050, 0x11, NOP, NOP, branch(0));
    /* Reload, report r11 at 0x1010 and mark 0x1018. */
    at = 0x2100;
    step(s, &at, ld8_x(0x27, 11, 14));
    step(s, &at, adds(15, 0x1010, 0));
    step(s, &at, st8(15, 11));
    step(s, &at, adds(15, 0x1018, 0));
    step(s, &at, adds(17, 0x42, 0));
    step(s, &at, st8(15, 17));
    bundle(s, at, 0x11, NOP, NOP, branch(0));
    /* Node 1, reached at RAM_WINDOW(1): park, then store 0x88, mark 0x1308. */
    bundle(s, RAM_WINDOW(1) + 0x4000, 0x11, NOP, NOP, branch(0));
    at = RAM_WINDOW(1) + 0x4100;
    step(s, &at, adds(5, 0x1800, 0));
    step(s, &at, ld8_x(3, 14, 5));
    step(s, &at, adds(16, 0x88, 0));
    step(s, &at, st8(14, 16));
    step(s, &at, adds(15, 0x1308, 0));
    step(s, &at, adds(17, 1, 0));
    step(s, &at, st8(15, 17));
    bundle(s, at, 0x11, NOP, NOP, branch(0));

    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    while (qtest_readq(s, RAM_WINDOW(0) + 0x1100) != 1 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(qtest_readq(s, RAM_WINDOW(0) + 0x1100), ==, 1);
    qtest_writeq(s, RAM_WINDOW(0) + 0x1000, 0x77);
    bundle(s, RAM_WINDOW(1) + 0x4000, 0x11, NOP, NOP, branch(0x100));
    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    while (qtest_readq(s, RAM_WINDOW(1) + 0x1308) != 1 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(qtest_readq(s, RAM_WINDOW(1) + 0x1308), ==, 1);
    bundle(s, 0x2050, 0x11, NOP, NOP, branch(0x2100 - 0x2050));
    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    while (qtest_readq(s, RAM_WINDOW(0) + 0x1018) != 0x42 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(qtest_readq(s, RAM_WINDOW(0) + 0x1018), ==, 0x42);
    result = qtest_readq(s, RAM_WINDOW(0) + 0x1010);
    qtest_quit(s);
    return result;
}

/* A store to the other node's own RAM at the same view address misses us. */
static void test_alat_ignores_a_store_to_other_ram_at_the_same_address(void)
{
    g_assert_cmphex(alat_remote_store("0:0", 0x1000), ==, 0x11);
}

/* Node 1 stores to node 0's RAM through the shared space: the entry goes. */
static void test_alat_loses_an_entry_to_a_store_through_another_view(void)
{
    g_assert_cmphex(alat_remote_store("0:2", cacheable(0) + 0x1000), ==, 0x88);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/sgi-sn2-node/reset-clears-memory",
                   test_reset_clears_memory);
    qtest_add_func("/sgi-sn2-node/claims/follow-nasids",
                   test_claims_follow_nasids);
    qtest_add_func("/sgi-sn2-node/claims/shared-nasid-disables-both",
                   test_shared_nasid_disables_both_claims);
    qtest_add_func("/sgi-sn2-node/claims/node-zero-collision",
                   test_node_zero_collision);
    qtest_add_func("/sgi-sn2-node/claims/block-transfer-reaches-a-claim",
                   test_block_transfer_reaches_a_claim);
    qtest_add_func("/sgi-sn2-node/claims/nasid-write-and-reset",
                   test_nasid_write_and_reset_replace_claims);
    qtest_add_func("/sgi-sn2-node/claims/memoryless-node-counts",
                   test_memoryless_node_counts_in_collisions);
    qtest_add_func("/sgi-sn2-node/views/flash-reset-window",
                   test_flash_reset_window);
    qtest_add_func("/sgi-sn2-node/views/compat-hole-reads-zero",
                   test_compat_hole_reads_zero);
    qtest_add_func("/sgi-sn2-node/views/own-memory-follows-the-nasid",
                   test_own_memory_follows_the_nasid);
    qtest_add_func("/sgi-sn2-node/identity/differs-by-slab",
                   test_identity_word_differs_by_slab);
    qtest_add_func("/sgi-sn2-node/identity/l1-link-matches-the-slab",
                   test_l1_link_matches_the_slab);
    qtest_add_func("/sgi-sn2-node/headless/no-slices",
                   test_headless_nodes_have_no_slices);
    qtest_add_func("/sgi-sn2-node/views/processor-runs-from-its-view",
                   test_processor_runs_from_its_nodes_view);
    qtest_add_func("/sgi-sn2-node/alat/other-ram-at-the-same-address",
                   test_alat_ignores_a_store_to_other_ram_at_the_same_address);
    qtest_add_func("/sgi-sn2-node/alat/same-ram-through-another-view",
                   test_alat_loses_an_entry_to_a_store_through_another_view);
    qtest_add_func("/sgi-sn2-node/cables/remote-registers",
                   test_remote_registers_need_the_cable);
    qtest_add_func("/sgi-sn2-node/cables/remote-follows-a-nasid-move",
                   test_remote_registers_follow_a_nasid_move);
    qtest_add_func("/sgi-sn2-node/cables/claim-follows-the-cable",
                   test_claim_follows_the_cable);
    qtest_add_func("/sgi-sn2-node/cables/claim-needs-every-cable-down",
                   test_claim_needs_every_cable_down);
    qtest_add_func("/sgi-sn2-node/cables/collision-holds",
                   test_collision_holds_with_cables);
    qtest_add_func("/sgi-sn2-node/shub2/nodes-on-a-cable",
                   test_shub2_nodes_on_a_cable);
    qtest_add_func("/sgi-sn2-node/shub2/claims-follow-the-address-mode",
                   test_shub2_claims_follow_the_address_mode);
    qtest_add_func("/sgi-sn2-node/shub2/amo-alias",
                   test_shub2_amo_alias_of_node_ram);
    qtest_add_func("/sgi-sn2-node/shub1/no-amo-alias",
                   test_shub1_has_no_amo_alias);
    qtest_add_func("/sgi-sn2-node/shub2/nasid-range", test_shub2_nasid_range);
    qtest_add_func("/sgi-sn2-node/shub2/realize-refusals",
                   test_shub2_realize_refusals);
    qtest_add_func("/sgi-sn2-node/shub2/l1-without-a-link",
                   test_shub2_l1_without_a_link_is_refused);
    qtest_add_func("/sgi-sn2-node/shub2/l1-word-link",
                   test_shub2_l1_word_link);
    qtest_add_func("/sgi-sn2-node/shub2/reset-window", test_shub2_reset_window);
    qtest_add_func("/sgi-sn2-node/shub2/short-image",
                   test_shub2_short_image_is_erased_past_its_end);
    qtest_add_func("/sgi-sn2-node/shub2/second-processor",
                   test_shub2_second_processor);
    qtest_add_func("/sgi-sn2-node/shub1/second-processor",
                   test_shub1_second_processor);
    qtest_add_func("/sgi-sn2-node/shub2/cr-lid-round-trips",
                   test_shub2_cr_lid_round_trips);
    return g_test_run();
}
