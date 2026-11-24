/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA qtests for the graphics credits the board returns to the Hub.
 *
 * A credit is charged by a processor's uncached store into its slot's
 * graphics page, on the processor's own path through its Hub, which a
 * qtest access never takes: so every store the credits are about is made
 * by a running processor. It serves a mailbox in node 0's memory, a count
 * of stores, an address, a value and a width, and zeroes the count when
 * done. The board is KONA as a -device at the empty slot IO4, crossbow0's
 * widget 11, which the machine links to node 0's Hub; the driver's
 * node-widget map sends widget 11's credits to slot A.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-test.h"
#include "sgi-migrate.h"
#include "sn0-user-image.h"

#define KONA_WIDGET         11
#define SMALL_WINDOW_SIZE   UINT64_C(0x1000000)
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset)    (KONA_BASE + (offset))
#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_COMMAND         KONA_REG(0xc10000)
#define INT_CAUSE_MAILBOX   0x10

/* The command page through node 0's uncached I/O space, as IRIX maps it. */
#define COMMAND_IO          UINT64_C(0x920000000bc10000)
/* The 128 KiB graphics page holding it, bits 39:17 of its address. */
#define COMMAND_PAGE        UINT64_C(0x0bc00000)

#define HUB                 (SPACE_IO + 0x01800000)
#define PI_GFX_PAGE(s)      (0x300 + 0x28 * (s))
#define PI_GFX_CREDIT(s)    (0x308 + 0x28 * (s))
#define IO_GFX_INIT(n)      (0x400140 + 8 * (n))
#define PI_GFX_PAGE_ENABLE  (1ULL << 40)
/* Map entry: valid, slot, node, widget (Linux sn0/hubio.h IIO_IGFX_INIT). */
#define MAP(node, slot, widget) \
    ((1ULL << 20) | ((uint64_t)(slot) << 16) | ((uint64_t)(node) << 4) | \
     (widget))

/* The driver's total for one pipe, as it writes the counter at attach. */
#define TOTAL               101

/* The mailbox: count, address, value, and 8 for a doubleword store. */
#define MAILBOX             0x50000u
#define ENTRY               0x800

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on " \
    "-smp 1 -m 64M -cpu R10000 " \
    "-accel tcg,thread=multi -no-reboot -no-shutdown -S " \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9 "

/*
 * The Onyx2 deskside the catalogue launches: two Hubs on the one Crossbow,
 * the pipe in IO4 at widget 8, and the board's "pi" link on node 0's Hub,
 * the Hub of the first node slot.
 */
#define DESKSIDE_ARGS \
    "-M onyx2,topology=onyx2-deskside,nodes=2,population=1:1 " \
    "-smp 2 -m 128M -cpu R10000 " \
    "-accel tcg,thread=multi -no-reboot -no-shutdown -S " \
    "-device sgi-kona,id=kona0,slot=io4,product=ir2,geometry=ge14-4," \
    "rm-type=rm7,rm-count=2,texture-mb=64,display=dg5-8 "
#define DESKSIDE_WIDGET     8
#define DESKSIDE_QOM_PATH   "/machine/module0/kona0"
/* The command page through node 1's uncached I/O space, and its page. */
#define DESKSIDE_COMMAND_IO UINT64_C(0x9200000108c10000)
#define DESKSIDE_COMMAND_IO_NODE0 UINT64_C(0x9200000008c10000)
#define DESKSIDE_PAGE       UINT64_C(0x108c00000)
#define NODE1_HUB           (HUB + NODE_STRIDE)

/* A processor's own Hub's slot number register, and the slot field. */
#define LOCAL_HUB_SLOT_ID   UINT64_C(0x9200000001220048)
#define HUB_SLOT_ID         (HUB + 0x220048)
#define SLOT_ID_MASK        0x7

/* Pool and list for the display-list case, in node 0's memory. */
#define POOL_BASE           UINT64_C(0x40000)
#define LIST_CALL_POOL      0x16eu
#define DMA_POOL            0x1edu

/*
 * The store server. With 'one_node' set, a processor whose Hub reads a
 * slot number other than the one the mailbox holds parks, so that on a
 * machine of two nodes only node 0's processor serves.
 */
static void build_store_server(SN0Image *p, bool one_node)
{
    unsigned int at, loop, store, word, next;

    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, ENTRY);
    for (unsigned int vec = SN0_VEC_TLB_REFILL; vec <= SN0_VEC_GENERAL;
         vec += 0x80) {
        p->pos = vec;
        sn0_emit_park(p);
    }
    p->pos = ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li(p, SN0_R_S0, SN0_KSEG1(MAILBOX));
    if (one_node) {
        sn0_emit_li64(p, SN0_R_T0, LOCAL_HUB_SLOT_ID);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_T0, SN0_R_T1, 0);
        sn0_emit_i(p, SN0_OPC_ANDI, SN0_R_T1, SN0_R_T1, SLOT_ID_MASK);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T2, 32);
        at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_T2);
        sn0_emit_park(p);
        sn0_patch_branch(p, at, p->pos);
    }

    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T1, 0);        /* count */
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO);
    sn0_patch_branch(p, at, loop);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T2, 8);        /* address */
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_A0, 16);       /* value */
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_A1, 24);       /* width */
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_ZERO, SN0_R_A2, 8);
    store = p->pos;
    word = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_A1, SN0_R_A2);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_T2, SN0_R_A0, 0);
    next = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO);
    sn0_patch_branch(p, word, p->pos);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_A0, 0);
    sn0_patch_branch(p, next, p->pos);
    sn0_emit_i(p, 25, SN0_R_T1, SN0_R_T1, 0xffff);           /* daddiu -1 */
    at = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_ZERO);
    sn0_patch_branch(p, at, store);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_ZERO, 0);      /* done */
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO);
    sn0_patch_branch(p, at, loop);
}

/* Source and destination load the same synthetic store-server firmware. */
static QTestState *store_server(const char *uri)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;

    build_store_server(image, false);
    path = sn0_image_write(image, "sn0-kona-pi-credit");
    qts = qtest_initf("%s-bios %s %s %s", MACHINE_ARGS, path,
                       uri ? "-incoming" : "", uri ? uri : "");
    unlink(path);
    return qts;
}

/*
 * A machine whose processor serves the mailbox, with slot A's page over
 * the command page, its counter at the driver's total and the map
 * sending widget 11's credits to slot A, as the driver's attach leaves
 * them.
 */
static QTestState *start(void)
{
    QTestState *qts = store_server(NULL);

    qtest_writeq(qts, HUB + PI_GFX_PAGE(0), PI_GFX_PAGE_ENABLE | COMMAND_PAGE);
    qtest_writeq(qts, HUB + PI_GFX_CREDIT(0), TOTAL);
    qtest_writeq(qts, HUB + IO_GFX_INIT(0), MAP(0, 0, KONA_WIDGET));
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    return qts;
}

/* The processor makes one store of 'width' bytes of 'value' at 'addr'. */
static void store(QTestState *qts, uint64_t addr, uint64_t value,
                  unsigned width)
{
    SgiWait w;

    qtest_writeq(qts, MAILBOX + 8, addr);
    qtest_writeq(qts, MAILBOX + 16, value);
    qtest_writeq(qts, MAILBOX + 24, width);
    qtest_writeq(qts, MAILBOX, 1);
    sgi_wait_start(&w, "guest store");
    while (qtest_readq(qts, MAILBOX)) {
        sgi_wait_pause(&w, 1000);
    }
}

static void store_word(QTestState *qts, uint32_t value)
{
    store(qts, COMMAND_IO, value, 4);
}

static uint64_t credit_raw(QTestState *qts)
{
    return qtest_readq(qts, HUB + PI_GFX_CREDIT(0));
}

/* The count once the worker has run the stores so far. */
static uint64_t credit(QTestState *qts)
{
    qtest_qmp_assert_success(qts,
        "{ 'execute': 'qom-set', 'arguments': { 'path': "
        "'/machine/module0/kona0', 'property': 'x-test-device-fence', "
        "'value': true } }");
    return credit_raw(qts);
}

/* A guest's own wait: the count comes back to the total with no help. */
static void test_credits_return_without_a_fence(void)
{
    QTestState *qts = start();
    int64_t end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

    store_word(qts, 1);
    store_word(qts, 9);
    store_word(qts, 0);
    while (credit_raw(qts) != TOTAL) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
    }
    qtest_quit(qts);
}

/* The PROM's sync probe 1 9 0 was answered on the mailbox. */
static void assert_probe_answered(QTestState *qts)
{
    g_assert_cmphex(qtest_readl(qts, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    g_assert_cmphex(qtest_readl(qts, REG_MAILBOX), ==, 0x1234abcd);
}

/*
 * Each store on the command page costs a credit and earns it back: the
 * sync word at once, since no packet holds it, and the probe's 9 with its
 * 0, the packet's last word. Midway the counter is one short, the 9 the
 * framer still holds. A board that returned nothing leaves the counter
 * three below the total the driver waits for.
 */
static void test_command_page_stores_return_credits(void)
{
    QTestState *qts = start();

    store_word(qts, 1);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    store_word(qts, 9);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    store_word(qts, 0);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    assert_probe_answered(qts);
    qtest_quit(qts);
}

/*
 * A doubleword store carries two words and costs one credit, so it
 * earns one: 1 and 9 in one store, then 0, bring the counter back to
 * the total and no further.
 */
static void test_doubleword_store_returns_one_credit(void)
{
    QTestState *qts = start();

    store(qts, COMMAND_IO, (UINT64_C(1) << 32) | 9, 8);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    store_word(qts, 0);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    assert_probe_answered(qts);
    qtest_quit(qts);
}

/*
 * A display list's words come from memory, not from stores, and earn
 * nothing: the three stores of a call on a 12-word list, which ends in
 * the sync probe, bring the counter back to the total, not 12 above it.
 * The pool and the list are set up by qtest accesses, which no processor
 * charges.
 */
static void test_list_words_return_no_credit(void)
{
    static const uint32_t list[] = {
        1, 0x3, 5, 0x11 << 2, 0x22 << 2, 0x33 << 2,
        1, 0x2, 5,
        1, 9, 0,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(list); i++) {
        uint8_t bytes[4];

        stl_be_p(bytes, list[i]);
        qtest_memwrite(qts, POOL_BASE + 4 * i, bytes, sizeof(bytes));
    }
    /* The kernel maps the pool's page before registering it. */
    qtest_writel(qts, KONA_REG(0x100000 + 4 * (POOL_BASE >> 14)),
                 0x20000000 | (uint32_t)(POOL_BASE >> 12));
    qtest_writel(qts, REG_COMMAND, DMA_POOL);
    qtest_writel(qts, REG_COMMAND, (uint32_t)(POOL_BASE >> 12));
    qtest_writel(qts, REG_COMMAND, 0x9000 | (uint32_t)(POOL_BASE & 0xfff));
    qtest_writel(qts, REG_COMMAND, 0x4000);
    g_assert_cmpuint(credit(qts), ==, TOTAL);

    store_word(qts, LIST_CALL_POOL);
    store_word(qts, 0);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 2);
    store_word(qts, ARRAY_SIZE(list));
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    assert_probe_answered(qts);
    qtest_quit(qts);
}

/* Buffer configuration keeps its counted stores until the tenth argument. */
static void test_gl_buffer_holds_credits(void)
{
    static const uint32_t config[] = { 0, 12, 0, 1, 0, 0, 24, 0, 0, 0 };
    QTestState *qts = start();

    qtest_writel(qts, REG_COMMAND, 0x1fd);
    qtest_writel(qts, REG_COMMAND, 0x10000340);
    qtest_writel(qts, REG_COMMAND, 0x9000);
    qtest_writel(qts, REG_COMMAND, 0x10000);
    store_word(qts, 1);
    for (unsigned i = 0; i < ARRAY_SIZE(config); i++) {
        store_word(qts, config[i]);
        g_assert_cmpuint(credit(qts), ==,
                         i + 1 == ARRAY_SIZE(config) ? TOTAL : TOTAL - i - 1);
    }
    qtest_quit(qts);
}

/*
 * A GL client's doubleword stores rarely end on a packet boundary: ivview
 * stored a vertex's last float and the next command's selector together,
 * so a packet was open after every store. A store's credit comes back
 * once all its words are taken, so here, with a three-float colour 0x63
 * opened by one word and then two doubleword stores per colour, at most
 * the two stores of the open packet stay charged: the counter swings
 * between two and one below the total. A board that returned credits
 * only when no packet was open after a store returned none in this
 * stream, and the counter ran down past zero long before 150 colours.
 */
static void test_straddling_stores_return_credits(void)
{
    const uint64_t one = 0x3f800000;
    QTestState *qts = start();

    qtest_writel(qts, REG_COMMAND, 0x1fd);
    qtest_writel(qts, REG_COMMAND, 0x10000340);
    qtest_writel(qts, REG_COMMAND, 0x9000);
    qtest_writel(qts, REG_COMMAND, 0x10000);
    store_word(qts, 0x63);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    for (unsigned i = 0; i < 150; i++) {
        store(qts, COMMAND_IO, (one << 32) | one, 8);
        g_assert_cmpuint(credit(qts), ==, TOTAL - 2);
        store(qts, COMMAND_IO, (one << 32) | 0x63, 8);
        g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    }
    store(qts, COMMAND_IO, (one << 32) | one, 8);
    store_word(qts, one);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    qtest_quit(qts);
}

/* The DMA push page costs the same credits as the command page. */
static void test_dma_push_holds_credits(void)
{
    static const uint32_t packet[] = { 0x1eb, 0x40, 0x9000, 4, 4, 0, 0 };
    QTestState *qts = start();

    qtest_writeq(qts, HUB + PI_GFX_PAGE(0),
                  PI_GFX_PAGE_ENABLE | UINT64_C(0x0b800000));
    for (unsigned i = 0; i < ARRAY_SIZE(packet); i++) {
        store(qts, UINT64_C(0x920000000b80007c), packet[i], 4);
        g_assert_cmpuint(credit(qts), ==,
                         i + 1 == ARRAY_SIZE(packet) ? TOTAL : TOTAL - i - 1);
    }
    qtest_quit(qts);
}

/* Finishing a migrated packet returns the credits charged on its source. */
static void test_owed_credits_migrate(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *uri = NULL;
    GError *err = NULL;
    QTestState *from = start(), *to;

    dir = g_dir_make_tmp("sn0-kona-credit-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    to = store_server(uri);
    store_word(from, 1);
    store_word(from, 9);
    g_assert_cmpuint(credit(from), ==, TOTAL - 1);
    qtest_qmp_assert_success(from, "{ 'execute': 'stop' }");
    qtest_qmp_eventwait(from, "STOP");
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmpuint(credit(to), ==, TOTAL - 1);
    sgi_migrate_resume(to);
    store_word(to, 0);
    g_assert_cmpuint(credit(to), ==, TOTAL);
    assert_probe_answered(to);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

/*
 * Detach zeroes the map entry before it saves the counter: the held credit
 * is settled at the zero, and the board's later return is dropped.
 */
static void test_detach_settles_held_credits(void)
{
    QTestState *qts = start();

    store_word(qts, 1);
    store_word(qts, 9);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    qtest_writeq(qts, HUB + IO_GFX_INIT(0), 0);
    g_assert_cmpuint(credit_raw(qts), ==, TOTAL);
    qtest_writeq(qts, HUB + PI_GFX_PAGE(0), 0);
    store_word(qts, 0);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    assert_probe_answered(qts);

    qtest_writeq(qts, HUB + PI_GFX_CREDIT(0), TOTAL);
    qtest_writeq(qts, HUB + PI_GFX_PAGE(0), PI_GFX_PAGE_ENABLE | COMMAND_PAGE);
    qtest_writeq(qts, HUB + IO_GFX_INIT(0), MAP(0, 0, KONA_WIDGET));
    store_word(qts, 1);
    store_word(qts, 9);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    store_word(qts, 0);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    qtest_quit(qts);
}

#define XBOW_LINK_RESET_KONA \
    (SPACE_IO + 0x130 + (KONA_WIDGET - 8) * 0x40 + 4)

/*
 * A board reset drops the credits the engine held, so the Hub must forget
 * owing them: a later map rewrite must not return them (over-return kills
 * the pipe). The Hub is not reset, so only the shell can cancel.
 */
static void test_board_reset_cancels_owed_credits(void)
{
    uint8_t zero[4] = { 0 };
    QTestState *qts = start();

    store_word(qts, 1);
    store_word(qts, 9);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    g_assert_true(qtest_memwrite_cpu(qts, 0, XBOW_LINK_RESET_KONA, zero,
                                     sizeof(zero)));
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    qtest_writeq(qts, HUB + IO_GFX_INIT(0), 0);
    g_assert_cmpuint(credit_raw(qts), ==, TOTAL - 1);
    qtest_quit(qts);
}

/*
 * A pipe returns its graphics credits to the Hub whose I/O interface sent
 * it the stores they were charged for, and that Hub's node-widget map
 * routes them on. IRIX on the two-node Onyx2 deskside made node 1 the
 * pipe's master: it mapped the pipe through node 1's window and programmed
 * node 1's map to send widget 8's credits to the attaching processor, node
 * 0's slot A, and left node 0's map empty. Node 0's processor stores
 * through node 1's window and is charged on node 0. A board that sent its
 * credits to the Hub of its "pi" link, node 0, found no map entry there and
 * dropped them; the counter ran below zero and the driver killed the pipe
 * (death reason 25).
 */
static void test_credits_return_through_the_storing_hub(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;

    build_store_server(image, true);
    path = sn0_image_write(image, "sn0-kona-pi-credit-deskside");
    qts = qtest_initf("%s-bios %s", DESKSIDE_ARGS, path);
    unlink(path);

    sn0_program_nasid(qts, 1);
    qtest_writeq(qts, MAILBOX + 32,
                 qtest_readq(qts, HUB_SLOT_ID) & SLOT_ID_MASK);
    qtest_writeq(qts, HUB + PI_GFX_PAGE(0),
                 PI_GFX_PAGE_ENABLE | DESKSIDE_PAGE);
    qtest_writeq(qts, HUB + PI_GFX_CREDIT(0), TOTAL);
    qtest_writeq(qts, NODE1_HUB + IO_GFX_INIT(0),
                 MAP(0, 0, DESKSIDE_WIDGET));
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    store(qts, DESKSIDE_COMMAND_IO, 1, 4);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    store(qts, DESKSIDE_COMMAND_IO, 9, 4);
    g_assert_cmpuint(credit(qts), ==, TOTAL - 1);
    store(qts, DESKSIDE_COMMAND_IO, 0, 4);
    g_assert_cmpuint(credit(qts), ==, TOTAL);
    qtest_quit(qts);
}

/*
 * Credits go back to the Hub whose store earned them, held ones included,
 * and the engine names the Hub by a number the shell saves with it. On
 * the deskside of test_credits_return_through_the_storing_hub(), node 1's
 * map routes the pipe's credits and node 0's is empty. A charged store
 * through node 1's window leaves its credit held in an open packet; a
 * migration, then the packet's last word through node 0's window, which
 * is uncharged. The held credit must still return through node 1, so
 * the destination names node 1's Hub first and the counter comes back to
 * the total.
 */
static QTestState *deskside(const char *uri)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;

    build_store_server(image, true);
    path = sn0_image_write(image, "sn0-kona-pi-credit-deskside");
    qts = qtest_initf("%s-bios %s %s %s", DESKSIDE_ARGS, path,
                      uri ? "-incoming" : "", uri ? uri : "");
    unlink(path);
    return qts;
}

static char *kona_sources(QTestState *qts)
{
    QDict *r = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                         "{ 'path': %s, 'property': 'x-test-sources' } }",
                         DESKSIDE_QOM_PATH);
    char *sources = g_strdup(qdict_get_str(r, "return"));

    qobject_unref(r);
    return sources;
}

static void test_hub_sources_migrate(void)
{
    g_autofree char *dir = NULL, *uri = NULL, *before = NULL, *after = NULL;
    g_autofree char *names = NULL;
    GError *err = NULL;
    QTestState *from = deskside(NULL), *to;

    dir = g_dir_make_tmp("sn0-kona-sources-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    to = deskside(uri);
    sn0_program_nasid(from, 1);
    qtest_writeq(from, MAILBOX + 32,
                 qtest_readq(from, HUB_SLOT_ID) & SLOT_ID_MASK);
    qtest_writeq(from, HUB + PI_GFX_PAGE(0),
                 PI_GFX_PAGE_ENABLE | DESKSIDE_PAGE);
    qtest_writeq(from, HUB + PI_GFX_CREDIT(0), TOTAL);
    qtest_writeq(from, NODE1_HUB + IO_GFX_INIT(0),
                 MAP(0, 0, DESKSIDE_WIDGET));
    qtest_qmp_assert_success(from, "{ 'execute': 'cont' }");

    store(from, DESKSIDE_COMMAND_IO, 1, 4);
    store(from, DESKSIDE_COMMAND_IO, 9, 4);
    g_assert_cmpuint(credit(from), ==, TOTAL - 1);
    before = kona_sources(from);
    qtest_qmp_assert_success(from, "{ 'execute': 'stop' }");
    qtest_qmp_eventwait(from, "STOP");
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    after = kona_sources(to);
    g_assert_cmpstr(after, ==, before);
    g_assert_cmpuint(credit(to), ==, TOTAL - 1);
    sgi_migrate_resume(to);
    store(to, DESKSIDE_COMMAND_IO_NODE0, 0, 4);
    g_assert_cmpuint(credit(to), ==, TOTAL);
    names = kona_sources(to);
    g_assert_true(g_str_has_suffix(names, "/node0/hub"));
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

/*
 * Credits a framer still held when a display list began go back once the
 * list has run on the board's thread, where no store is arriving: to the
 * Hub of the last store, as they would have with that store. On the
 * deskside of test_credits_return_through_the_storing_hub(), node 0's map
 * is empty, so a board that sent them to its "pi" link, node 0's Hub,
 * dropped them and the counter stayed one short.
 *
 * The list runs two words a slice (x-test-slice-words), so the store that
 * invokes it returns with the list's first packet open in a framer: that
 * store's credit is held. The list ends in the sync probe, which brings
 * the framers back to idle.
 */
#define DESKSIDE_KONA_IO(offset)  (UINT64_C(0x9200000108000000) + (offset))

/*
 * A store that waits behind display-list work keeps its credit until the
 * work takes it, as the board frees a FIFO slot only then: the driver's
 * credits bound the backlog. Meanwhile the credit register reads as a full
 * FIFO without waiting for the work, so the driver's flow-control handler
 * puts the storing thread to sleep rather than spinning; and once the work
 * is done, the low-watermark cause the handler enabled is raised, which
 * wakes the thread. The list loads one colour-map entry 600 times, one
 * word a slice, then answers the sync probe.
 */
#define LONG_LIST_LOADS 600
#define REG_DESKSIDE(o) (SPACE_IO + NODE_STRIDE + \
                         (uint64_t)DESKSIDE_WIDGET * SMALL_WINDOW_SIZE + (o))

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    /* Every case runs a processor. */
    if (!qtest_has_accel("tcg")) {
        return g_test_run();
    }
    qtest_add_func("sn0/origin2000/kona-pi-credit/return-without-a-fence",
                   test_credits_return_without_a_fence);
    qtest_add_func("sn0/origin2000/kona-pi-credit/command-page-stores",
                   test_command_page_stores_return_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/doubleword-store",
                   test_doubleword_store_returns_one_credit);
    qtest_add_func("sn0/origin2000/kona-pi-credit/list-words",
                   test_list_words_return_no_credit);
    qtest_add_func("sn0/origin2000/kona-pi-credit/gl-buffer-holds",
                   test_gl_buffer_holds_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/dma-push-holds",
                   test_dma_push_holds_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/straddling-stores",
                   test_straddling_stores_return_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/owed-credits-migrate",
                   test_owed_credits_migrate);
    qtest_add_func("sn0/origin2000/kona-pi-credit/detach-settles-held",
                   test_detach_settles_held_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/reset-cancels-owed",
                   test_board_reset_cancels_owed_credits);
    qtest_add_func("sn0/origin2000/kona-pi-credit/storing-hub",
                   test_credits_return_through_the_storing_hub);
    qtest_add_func("sn0/origin2000/kona-pi-credit/hub-sources-migrate",
                   test_hub_sources_migrate);
    return g_test_run();
}
