/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SN2 node builder: memory claims, NASID collisions and the per-node views,
 * on a fixture of three nodes with one processor on node 0 only.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"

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

    g_assert_cmphex(shub_read(qts, 0, SLICE_PRESENT), ==, 3);
    g_assert_cmphex(shub_read(qts, 1, SLICE_PRESENT), ==, 1);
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
    QTestState *qts = qtest_init("-machine x-sn2-node-test,with-l1=on");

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

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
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
    return g_test_run();
}
