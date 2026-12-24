/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Dual-module Origin 200 fabric tests: reachable Hubs resolve by their
 * programmed node numbers, never board position. The two CrayLink-connected
 * Hubs use the machine-owned routed fabric without a Router; each reaches
 * itself and its peer by programmed number only. Renumber node 1 to 7 to
 * expose the old board-stride alias. Qtest uses CPU 0's view; node-7 memory,
 * Hub and Bridge answer at stride 7. Block-transfer addresses are physical,
 * including the node field.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sn0-user-image.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-wait.h"

/* Addresses only this test uses; the shared ones come from sgi-test.h. */
#define HUB_BY_NODE         (SPACE_IO + 0x01800000)

#define NI_STATUS           0x600000
#define NI_SCRATCH_0        0x600100
#define NVS_VALID           (1ULL << 63)
#define NI_VECTOR_PARMS     0x600200
#define NI_VECTOR           0x600208
#define NI_VECTOR_DATA      0x600210
#define NI_VECTOR_STATUS    0x600300
#define NI_VECTOR_READ_DATA 0x600310
#define NI_VECTOR_CLEAR     0x600380
#define NI_REGION_SIZE      (1ULL << 17)
#define NI_NODE_MASK        (0x1ffULL << 8)
#define NI_NODE(n)          ((uint64_t)(n) << 8)

#define NVS_TYPE_MASK       0x7ULL
#define PIOTYPE_READ        0
#define PIOTYPE_WRITE       1
#define NVS_ADDRESS_ERROR   4
#define NVS_TARGET_SHIFT    51
#define NVS_TARGET_MASK     0x1ffULL

#define PI_CALIAS_SIZE      0x000028
#define PI_CALIAS_SIZE_4K   1
#define NI_STATUS_LINK_UP   (1ULL << 29)
#define NI_STATUS_NEVER_OUT_OF_RESET (1ULL << 28)
#define NI_STATUS_LINK      (NI_STATUS_LINK_UP | NI_STATUS_NEVER_OUT_OF_RESET)
#define NI_STATUS_EIGHT_BIT (1ULL << 30)
#define NI_STATUS_WIDTH_LINK (NI_STATUS_EIGHT_BIT | NI_STATUS_LINK)

#define NI_PORT_RESET       0x600008
#define NI_PORT_RESET_LOCAL (1ULL << 0)
#define NI_PORT_RESET_LINK  (1ULL << 1)
#define NI_PORT_RESET_WARM  (1ULL << 7)
#define NI_PROTECTION       0x600010
#define NI_DIAG_PARMS       0x600110
#define NI_DIAG_EIGHT_BIT   (1ULL << 12)
#define NI_PORT_PARMS       0x608000
#define NI_PORT_ERROR       0x608008
#define NI_PORT_ERROR_CLEAR 0x608088
#define NI_PORT_ERROR_LINK_RESET (1ULL << 37)
#define NI_META_TABLE       0x638000
#define NI_LOCAL_TABLE      0x638100

#define BTE_BASE(e)         (0x410000 + (e) * 0x10000)
#define BTE_LENGTH(e)       (BTE_BASE(e) + 0x00)
#define BTE_SOURCE(e)       (BTE_BASE(e) + 0x08)
#define BTE_DEST(e)         (BTE_BASE(e) + 0x10)
#define BTE_CONTROL(e)      (BTE_BASE(e) + 0x18)
#define BTE_NOTIFY(e)       (BTE_BASE(e) + 0x20)
#define BTE_INTERRUPT(e)    (BTE_BASE(e) + 0x28)
#define BTE_BUSY            (1ULL << 20)
#define BTE_ERROR           (1ULL << 16)
#define BTE_LINE            128
#define BTE_CTL_NOTIFY      (1ULL << 4)
#define BTE_INT_LEVEL(l)    ((uint64_t)(l) << 16)

/* The Bridge at widget 8 of each node, its registers four bytes into a slot. */
#define BRIDGE_WIDGET       8
#define BRIDGE_BASE         (SPACE_IO + ((uint64_t)BRIDGE_WIDGET << 24))
#define BRIDGE_AT(node)     (BRIDGE_BASE + (uint64_t)(node) * NODE_STRIDE)
#define REG_DATA            4
#define REG(node, offset)   (BRIDGE_AT(node) + (offset) + REG_DATA)
#define BRIDGE_DIRECT_MAP   0x080
#define BRIDGE_INT_ENABLE   0x108
#define BRIDGE_INT_HOST(n)  (0x130 + 8 * (n))
#define BRIDGE_INT_DEST_UPPER 0x030
#define BRIDGE_INT_DEST_LOWER 0x038
/*
 * What firmware and the kernels program: the destination is the Hub's
 * interrupt-modify register in the XIO I/O view (bit 47, node register
 * window 0x01800000), and each pin's host field supplies bits 47:38,
 * the I/O-view bit (field bit 9) above the destination node.
 */
#define HUB_XIO_WIDGET      1
#define HUB_XIO_INT_MODIFY  0x01800090u
#define INT_HOST_IO_VIEW    0x200u
#define BRIDGE_DEVICE(n)    (0x200 + 8 * (n))
#define DEV_SWAP_DIRECT     (1u << 19)
#define BRIDGE_CFG0         0x020000
#define CFG0(node, device)  (BRIDGE_AT(node) + BRIDGE_CFG0 + (device) * 0x1000)
#define CARD_MMIO(slot)     (0x10000000u + (slot) * 0x1000000u)

static const uint64_t window_offset[8] = {
    0x200000, 0x400000, 0x600000, 0x700000,
    0x800000, 0x900000, 0xa00000, 0xb00000,
};
#define WINDOW(node, slot)  (BRIDGE_AT(node) + window_offset[slot])

/*
 * The bus-mastering test card's registers
 * (tests/qtest/fixtures/sgi-bridge-dma-test.c).
 */
#define DMA_REG_ADDRESS     0x00
#define DMA_REG_LENGTH      0x04
#define DMA_REG_SEED        0x08
#define DMA_REG_GO          0x0c
#define DMA_REG_INTERRUPT   0x10
#define DMA_REG_ADDRESS_HI  0x18

/* Node 1's processor slice A: processors 0-1 are node 0's. */
#define NODE1_CPU           2

/* A number that is no board position on a two-node machine. */
#define FAR_NUMBER          7

#define MEM_PROBE           0x00800000ULL
#define MEM_PLANT_NODE0     0x1111222233334444ULL
#define MEM_PLANT_NODE1     0x5555666677778888ULL

#define MACHINE_DUAL \
    "-M origin200,nodes=2 -m 128M " \
    "-smp 4"

/*
 * A read through one processor's own view. The qtest protocol dispatches
 * through the first CPU, so it cannot see another processor's view; the
 * monitor's examine command, given the processor in the same request, can.
 * A failed completion surfaces as "Cannot access memory", the point of
 * several assertions here.
 */
static bool cpu_view_readq(QTestState *qts, unsigned int cpu, uint64_t phys,
                           uint64_t *value)
{
    g_autofree char *command = g_strdup_printf("xp/1gx 0x%" PRIx64, phys);
    g_autoptr(QDict) response = NULL;
    const char *dumped;
    const char *hex;

    response = qtest_qmp(qts,
                         "{ 'execute': 'human-monitor-command',"
                         "  'arguments': { 'command-line': %s,"
                         "                 'cpu-index': %u } }",
                         command, cpu);
    g_assert(qdict_haskey(response, "return"));
    dumped = qdict_get_str(response, "return");
    if (strstr(dumped, "Cannot access memory")) {
        return false;
    }
    hex = strchr(dumped, ':');
    g_assert_nonnull(hex);
    g_assert_cmpint(sscanf(hex + 1, " 0x%" SCNx64, value), ==, 1);
    return true;
}

static uint64_t cpu_view_word64(QTestState *qts, unsigned int cpu,
                                uint64_t phys)
{
    uint64_t value = 0;

    g_assert_true(cpu_view_readq(qts, cpu, phys, &value));
    return value;
}

/*
 * Program a Hub's node number through its local window at the number it
 * holds now, the way its own processor would, and read it back at the
 * number it holds afterwards.
 */
static void renumber(QTestState *qts, unsigned int from, unsigned int to)
{
    qtest_writeq(qts, (uint64_t)from * NODE_STRIDE + HUB_LOCAL + NI_STATUS,
                 NI_REGION_SIZE | NI_NODE(to));
    g_assert_cmphex(qtest_readq(qts, (uint64_t)to * NODE_STRIDE +
                                HUB_LOCAL + NI_STATUS) & NI_NODE_MASK,
                    ==, NI_NODE(to));
}

/* Mark one named network cable up or down through the monitor. */
static void cable_set_down(QTestState *qts, const char *name, bool down)
{
    g_autofree char *path = g_strdup_printf("/machine/%s", name);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'qom-set',"
        "  'arguments': { 'path': %s,"
        "                 'property': 'down', 'value': %i } }",
        path, down);
    g_assert(qdict_haskey(response, "return"));
}

static uint64_t vector_operation_on_route(QTestState *qts, uint64_t hub,
                                          uint64_t route, uint64_t address,
                                          uint64_t type)
{
    qtest_writeq(qts, hub + NI_VECTOR, route);
    qtest_writeq(qts, hub + NI_VECTOR_PARMS, address | type);
    return qtest_readq(qts, hub + NI_VECTOR_STATUS);
}

static uint64_t vector_operation(QTestState *qts, uint64_t hub,
                                 uint64_t address, uint64_t type)
{
    return vector_operation_on_route(qts, hub, 0, address, type);
}

static void memset_line(QTestState *qts, uint64_t where, uint8_t fill)
{
    qtest_memset(qts, where, fill, BTE_LINE);
}

static void assert_line(QTestState *qts, uint64_t where, uint8_t fill)
{
    uint8_t got[BTE_LINE];
    unsigned int i;

    qtest_bufread(qts, where, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, fill);
    }
}

/*
 * The dual's map is own number plus the peer's programmed number, wherever
 * those numbers are. A peer renumbered off its board position is reachable
 * at its new number and at nothing else; today's board-keyed aliases leave
 * it unreachable, which is the second declared Origin 200 change.
 */
static void test_dual_map_is_own_plus_peer(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    uint64_t value;
    sn0_program_nasid(qts, 1);

    qtest_writeq(qts, MEM_PROBE, MEM_PLANT_NODE0);
    qtest_writeq(qts, NODE_STRIDE + MEM_PROBE, MEM_PLANT_NODE1);

    renumber(qts, 1, FAR_NUMBER);

    /* Node 0's processor reaches node 1 by the new number ... */
    g_assert_cmphex(cpu_view_word64(qts, 0, FAR_NUMBER * NODE_STRIDE +
                                    MEM_PROBE), ==, MEM_PLANT_NODE1);
    /* ... and at neither its old number nor a number nobody holds. */
    g_assert_false(cpu_view_readq(qts, 0, 1 * NODE_STRIDE + MEM_PROBE,
                                  &value));
    g_assert_false(cpu_view_readq(qts, 0, 2 * NODE_STRIDE + MEM_PROBE,
                                  &value));
    /* Node 1's own processor reaches its own memory by its own number. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, FAR_NUMBER * NODE_STRIDE +
                                    MEM_PROBE), ==, MEM_PLANT_NODE1);
    /*
     * Node 0 is still node 0 from both sides. A node-field-zero read from
     * node 1's processor stays local inside the reset-size cached-alias
     * window by contract, so shrink that window to 4 KiB first; beyond it
     * the read falls to the claim layer, which routes number zero.
     */
    g_assert_cmphex(cpu_view_word64(qts, 0, MEM_PROBE), ==, MEM_PLANT_NODE0);
    qtest_writeq(qts, FAR_NUMBER * NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_4K);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, MEM_PROBE), ==,
                    MEM_PLANT_NODE0);

    /* Back to the board number, the old stride answers again. */
    renumber(qts, FAR_NUMBER, 1);
    g_assert_cmphex(cpu_view_word64(qts, 0, 1 * NODE_STRIDE + MEM_PROBE), ==,
                    MEM_PLANT_NODE1);
    g_assert_false(cpu_view_readq(qts, 0, FAR_NUMBER * NODE_STRIDE + MEM_PROBE,
                                  &value));

    qtest_quit(qts);
}

/*
 * The BTE's source, destination, and notification addresses are physical
 * addresses whose node field names a programmed number, exactly as a
 * processor's do; nothing about an engine's address resolves by the board it
 * sits on. This test replaces the withdrawn assertion that a node-field-zero
 * engine address stayed on the engine's own node.
 */
static void test_bte_resolves_by_programmed_number(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t node1 = NODE_STRIDE;
    const uint64_t far = FAR_NUMBER * NODE_STRIDE;
    const uint64_t hub1 = HUB_BY_NODE + node1;
    const uint64_t hub_far = HUB_BY_NODE + far;
    sn0_program_nasid(qts, 1);

    memset_line(qts, 0x01500000, 0xaa);
    memset_line(qts, node1 + 0x01500000, 0xbb);
    memset_line(qts, 0x01600000, 0xcc);
    memset_line(qts, node1 + 0x01600000, 0xcc);

    /*
     * A node-field-zero source from node 1's engine names NASID 0, which
     * is node 0's memory, and a NASID-1 destination is node 1's own; the
     * completion interrupt aimed at number 1 lands on node 1.
     */
    qtest_writeq(qts, hub1 + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, hub1 + BTE_SOURCE(0), 0x01500000);
    qtest_writeq(qts, hub1 + BTE_DEST(0), node1 + 0x01600000);
    qtest_writeq(qts, hub1 + BTE_INTERRUPT(0), BTE_INT_LEVEL(20) | 1);
    qtest_writeq(qts, hub1 + BTE_CONTROL(0), 0);
    g_assert_cmphex(qtest_readq(qts, hub1 + BTE_LENGTH(0)), ==, 0);
    assert_line(qts, node1 + 0x01600000, 0xaa);
    assert_line(qts, 0x01600000, 0xcc);
    g_assert_cmphex(qtest_readq(qts, hub1 + PI_INT_PEND0), ==, 1ULL << 20);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + PI_INT_PEND0), ==, 0);

    /*
     * Node 1 renumbered off its board position: its engine, its memory,
     * and its notification word all follow the new number, and a source
     * carrying the number it no longer holds names nothing and fails.
     */
    renumber(qts, 1, FAR_NUMBER);
    memset_line(qts, far + 0x01600000, 0xcc);
    qtest_writeq(qts, hub_far + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, hub_far + BTE_SOURCE(0), node1 + 0x01500000);
    qtest_writeq(qts, hub_far + BTE_DEST(0), far + 0x01600000);
    qtest_writeq(qts, hub_far + BTE_CONTROL(0), 0);
    g_assert_cmphex(qtest_readq(qts, hub_far + BTE_LENGTH(0)) & BTE_ERROR,
                    ==, BTE_ERROR);
    assert_line(qts, far + 0x01600000, 0xcc);

    qtest_memset(qts, 0x01700000, 0xff, 8);
    qtest_memset(qts, far + 0x01700000, 0xff, 8);
    qtest_writeq(qts, hub_far + BTE_LENGTH(1), BTE_BUSY | 1);
    qtest_writeq(qts, hub_far + BTE_SOURCE(1), 0x01500000);
    qtest_writeq(qts, hub_far + BTE_DEST(1), far + 0x01680000);
    qtest_writeq(qts, hub_far + BTE_NOTIFY(1), far + 0x01700000);
    qtest_writeq(qts, hub_far + BTE_CONTROL(1), BTE_CTL_NOTIFY);
    g_assert_cmphex(qtest_readq(qts, hub_far + BTE_LENGTH(1)), ==, 0);
    assert_line(qts, far + 0x01680000, 0xaa);
    g_assert_cmphex(qtest_readq(qts, far + 0x01700000), ==, 0);
    g_assert_cmphex(qtest_readq(qts, 0x01700000), ==, ~0ULL);

    qtest_quit(qts);
}

/*
 * The completion interrupt goes to the Hub programmed with the destination
 * number, which on the dual is the peer: a compatibility pin, since the
 * self-or-peer special case and the map agree here.
 */
static void test_bte_completion_interrupt_goes_by_number(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hub0 = HUB_BY_NODE;
    const uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;
    sn0_program_nasid(qts, 1);

    memset_line(qts, 0x01500000, 0xaa);
    qtest_writeq(qts, hub0 + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, hub0 + BTE_SOURCE(0), 0x01500000);
    qtest_writeq(qts, hub0 + BTE_DEST(0), 0x01600000);
    qtest_writeq(qts, hub0 + BTE_INTERRUPT(0), BTE_INT_LEVEL(40) | 1);
    qtest_writeq(qts, hub0 + BTE_CONTROL(0), 0);
    g_assert_cmphex(qtest_readq(qts, hub0 + BTE_LENGTH(0)), ==, 0);
    g_assert_cmphex(qtest_readq(qts, hub1 + PI_INT_PEND0), ==, 1ULL << 40);
    g_assert_cmphex(qtest_readq(qts, hub0 + PI_INT_PEND0), ==, 0);

    /* The peer renumbered: only its new number names it. */
    renumber(qts, 1, FAR_NUMBER);
    qtest_writeq(qts, hub0 + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, hub0 + BTE_INTERRUPT(0), BTE_INT_LEVEL(41) | FAR_NUMBER);
    qtest_writeq(qts, hub0 + BTE_CONTROL(0), 0);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + FAR_NUMBER * NODE_STRIDE +
                                PI_INT_PEND0), ==,
                    (1ULL << 40) | (1ULL << 41));

    qtest_quit(qts);
}

/* Put the test card in slot 3 of a node's Bridge and give it its registers. */
static void bridge_card_in_slot(QTestState *qts, unsigned int node,
                                unsigned int slot, uint32_t swap_bits)
{
    qtest_writel(qts, CFG0(node, slot) + PCI_BAR0, CARD_MMIO(slot));
    qtest_writel(qts, CFG0(node, slot) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, REG(node, BRIDGE_DEVICE(slot)),
                 DEV_MEMORY_SPACE | (CARD_MMIO(slot) >> 20) | swap_bits);
}

/*
 * A Bridge interrupt packet is a write to the destination Hub's
 * interrupt-modify register through the Bridge's fabric view: node 1's
 * Bridge aimed at number 0 pends on node 0, and aimed at node 1's own new
 * number pends on node 1.
 */
static void test_bridge_interrupt_reaches_the_peer_hub(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL
                                 " -device sgi-bridge-dma-test,addr=3,bus=pci.1");
    const uint64_t hub0 = HUB_BY_NODE;
    const uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;
    sn0_program_nasid(qts, 1);

    bridge_card_in_slot(qts, 1, 3, 0);
    qtest_writel(qts, REG(1, BRIDGE_INT_DEST_UPPER), HUB_XIO_WIDGET << 16);
    qtest_writel(qts, REG(1, BRIDGE_INT_DEST_LOWER), HUB_XIO_INT_MODIFY);
    qtest_writel(qts, REG(1, BRIDGE_INT_HOST(3)),
                 ((INT_HOST_IO_VIEW | 0u) << 8) | 42);
    qtest_writel(qts, REG(1, BRIDGE_INT_ENABLE), 1u << 3);

    qtest_writel(qts, WINDOW(1, 3) + DMA_REG_INTERRUPT, 1);
    g_assert_cmphex(qtest_readq(qts, hub0 + PI_INT_PEND0) & (1ULL << 42), ==,
                    1ULL << 42);
    g_assert_cmphex(qtest_readq(qts, hub1 + PI_INT_PEND0) & (1ULL << 42), ==,
                    0);
    qtest_writel(qts, WINDOW(1, 3) + DMA_REG_INTERRUPT, 0);

    renumber(qts, 1, FAR_NUMBER);
    qtest_writel(qts, REG(FAR_NUMBER, BRIDGE_INT_HOST(3)),
                 ((INT_HOST_IO_VIEW | FAR_NUMBER) << 8) | 43);
    qtest_writel(qts, WINDOW(FAR_NUMBER, 3) + DMA_REG_INTERRUPT, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + FAR_NUMBER * NODE_STRIDE +
                                PI_INT_PEND0) & (1ULL << 43), ==,
                    1ULL << 43);
    g_assert_cmphex(qtest_readq(qts, hub0 + PI_INT_PEND0) & (1ULL << 43), ==,
                    0);

    qtest_quit(qts);
}

/*
 * A Bridge DMA whose 64-bit address carries a node number lands on the Hub
 * programmed with that number: node 1's Bridge writing NASID 0 fills node
 * 0's RAM, and writing node 1's own new number fills node 1's.
 */
static void test_bridge_dma_reaches_the_peer_node(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL
                                 " -device sgi-bridge-dma-test,addr=6,bus=pci.1");
    /* Widget 0xa in the top nibble, then the 40-bit system address. */
    const uint64_t pci_node0 = 0xa000000000bc4000ULL;
    const uint64_t pci_far = 0xa000000000bc4000ULL |
                             ((uint64_t)FAR_NUMBER << 32);
    const uint64_t sys = 0x00bc4000ULL;
    uint8_t seen[16];
    unsigned int i;
    sn0_program_nasid(qts, 1);

    bridge_card_in_slot(qts, 1, 6, DEV_SWAP_DIRECT);
    qtest_writel(qts, REG(1, BRIDGE_DIRECT_MAP), 0);
    qtest_memset(qts, sys, 0, sizeof(seen));
    qtest_memset(qts, NODE_STRIDE + sys, 0, sizeof(seen));

    qtest_writel(qts, WINDOW(1, 6) + DMA_REG_ADDRESS, (uint32_t)pci_node0);
    qtest_writel(qts, WINDOW(1, 6) + DMA_REG_ADDRESS_HI, pci_node0 >> 32);
    qtest_writel(qts, WINDOW(1, 6) + DMA_REG_LENGTH, sizeof(seen));
    qtest_writel(qts, WINDOW(1, 6) + DMA_REG_SEED, 0x51);
    qtest_writel(qts, WINDOW(1, 6) + DMA_REG_GO, 1);

    qtest_memread(qts, sys, seen, sizeof(seen));
    for (i = 0; i < sizeof(seen); i++) {
        g_assert_cmpuint(seen[i], ==, (uint8_t)(0x51 + i));
    }
    qtest_memread(qts, NODE_STRIDE + sys, seen, sizeof(seen));
    for (i = 0; i < sizeof(seen); i++) {
        g_assert_cmpuint(seen[i], ==, 0);
    }

    renumber(qts, 1, FAR_NUMBER);
    qtest_writel(qts, WINDOW(FAR_NUMBER, 6) + DMA_REG_ADDRESS,
                 (uint32_t)pci_far);
    qtest_writel(qts, WINDOW(FAR_NUMBER, 6) + DMA_REG_ADDRESS_HI,
                 pci_far >> 32);
    qtest_writel(qts, WINDOW(FAR_NUMBER, 6) + DMA_REG_SEED, 0x71);
    qtest_writel(qts, WINDOW(FAR_NUMBER, 6) + DMA_REG_GO, 1);
    qtest_memread(qts, FAR_NUMBER * NODE_STRIDE + sys, seen, sizeof(seen));
    for (i = 0; i < sizeof(seen); i++) {
        g_assert_cmpuint(seen[i], ==, (uint8_t)(0x71 + i));
    }

    qtest_quit(qts);
}

/*
 * Reachability is derived, not carried: a renumbered peer, a latched vector
 * reply, and a remote read all come back the same after a migration.
 */
static void test_dual_migration(const void *data)
{
    g_autofree char *tmpdir = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;
    const uint64_t hub0 = HUB_BY_NODE;
    uint64_t status;

    tmpdir = g_dir_make_tmp("sn0-fabric-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpdir);

    from = qtest_init(MACHINE_DUAL " -S");
    sn0_program_nasid(from, 1);
    qtest_writeq(from, NODE_STRIDE + MEM_PROBE, MEM_PLANT_NODE1);
    qtest_writeq(from, NODE_STRIDE + HUB_LOCAL + NI_SCRATCH_0,
                 0x0123456789abcdefULL);
    renumber(from, 1, FAR_NUMBER);
    status = vector_operation(from, hub0, NI_SCRATCH_0, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);

    dest_args = g_strdup_printf(MACHINE_DUAL " -incoming %s", uri);
    to = qtest_init(dest_args);
    sgi_migrate_stopped(from, uri);

    g_assert_cmphex(qtest_readq(to, hub0 + NI_VECTOR_STATUS) &
                    (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(to, hub0 + NI_VECTOR_READ_DATA), ==,
                    0x0123456789abcdefULL);
    g_assert_cmphex(cpu_view_word64(to, 0, FAR_NUMBER * NODE_STRIDE +
                                    MEM_PROBE), ==, MEM_PLANT_NODE1);

    qtest_quit(to);
    qtest_quit(from);
}

/*
 * The status register's link-up bit is the fabric's to set. On the dual it
 * reads set; marking the one link down clears it on both Hubs and a bringup
 * back sets it again, and a system reset leaves it following the fabric.
 */
static void test_link_status_follows_the_fabric(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;

    sn0_program_nasid(qts, 1);
    /* That numbering is itself a vector op; clear its latched completion. */
    qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);

    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + NI_STATUS) &
                    NI_STATUS_LINK_UP, ==, NI_STATUS_LINK_UP);
    g_assert_cmphex(qtest_readq(qts, hub1 + NI_STATUS) & NI_STATUS_LINK_UP,
                    ==, NI_STATUS_LINK_UP);

    /* A link that came up and then went down failed: reason bit zero. */
    cable_set_down(qts, "node0-0-node1-0-cable", true);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + NI_STATUS) &
                    NI_STATUS_LINK, ==, 0);
    g_assert_cmphex(qtest_readq(qts, hub1 + NI_STATUS) & NI_STATUS_LINK,
                    ==, 0);
    /* With the link down a vector to the peer latches no success. */
    g_assert_cmphex(vector_operation(qts, HUB_BY_NODE, NI_SCRATCH_0,
                                     PIOTYPE_READ) & NVS_VALID, ==, 0);

    /* Reset with the cable still down: the link never comes out of it. */
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + NI_STATUS) &
                    NI_STATUS_LINK, ==, NI_STATUS_NEVER_OUT_OF_RESET);

    cable_set_down(qts, "node0-0-node1-0-cable", false);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + NI_STATUS) &
                    NI_STATUS_LINK, ==, NI_STATUS_LINK_UP);

    qtest_quit(qts);
}

/*
 * The dual has no Router: route 0x0 names the peer directly, and any
 * other route would need a Router this link does not have. The peer is
 * on the wire and answers, so it refuses with its address-error
 * response instead of leaving the poll to time out, and the write the
 * refused route carried never reaches the peer's register.
 */
static void test_direct_link_refuses_nonzero_route(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t peer_scratch = NODE_STRIDE + HUB_LOCAL + NI_SCRATCH_0;
    const uint64_t planted = 0x1122334455667788ULL;
    uint64_t status;

    sn0_program_nasid(qts, 1);
    qtest_writeq(qts, peer_scratch, planted);

    qtest_writeq(qts, HUB_BY_NODE + NI_VECTOR_DATA, 0xdeadbeefULL);
    status = vector_operation_on_route(qts, HUB_BY_NODE, 0x1, NI_SCRATCH_0,
                                       PIOTYPE_WRITE);
    g_assert_cmphex(status & NVS_VALID, ==, NVS_VALID);
    g_assert_cmphex(status & NVS_TYPE_MASK, ==, NVS_ADDRESS_ERROR);
    g_assert_cmphex((status >> NVS_TARGET_SHIFT) & NVS_TARGET_MASK, ==, 1);
    g_assert_cmphex(qtest_readq(qts, peer_scratch), ==, planted);

    qtest_quit(qts);
}

/*
 * Link reset on the dual: both Hubs latch the port error's link-reset bit,
 * a plain read leaves it and one clearing read clears it, each Hub
 * separately. The port reset register reads zero and the machine is not
 * reset. The link stays up and every programmed register keeps its value.
 */
static void test_link_reset_latches_both_ends(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hubs[2] = { HUB_BY_NODE, HUB_BY_NODE + NODE_STRIDE };
    const uint64_t programmed[] = {
        NI_STATUS, NI_PROTECTION, NI_DIAG_PARMS, NI_PORT_PARMS,
        NI_META_TABLE + 8, NI_LOCAL_TABLE + 16, NI_VECTOR, NI_VECTOR_DATA,
        NI_SCRATCH_0,
    };
    uint64_t saved[2][G_N_ELEMENTS(programmed)];
    unsigned int i, n;

    sn0_program_nasid(qts, 1);
    qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);
    for (n = 0; n < 2; n++) {
        qtest_writeq(qts, hubs[n] + NI_STATUS,
                     NI_REGION_SIZE | NI_NODE(n));
        qtest_writeq(qts, hubs[n] + NI_PROTECTION, 0);
        qtest_writeq(qts, hubs[n] + NI_DIAG_PARMS, 0x40 << n);
        qtest_writeq(qts, hubs[n] + NI_PORT_PARMS, 0x1230 + n);
        qtest_writeq(qts, hubs[n] + NI_META_TABLE + 8, 0x21 + n);
        qtest_writeq(qts, hubs[n] + NI_LOCAL_TABLE + 16, 0x31 + n);
        qtest_writeq(qts, hubs[n] + NI_VECTOR, 0x456 + n);
        qtest_writeq(qts, hubs[n] + NI_VECTOR_DATA, 0xfeed0 + n);
        qtest_writeq(qts, hubs[n] + NI_SCRATCH_0, 0xabc0 + n);
        for (i = 0; i < G_N_ELEMENTS(programmed); i++) {
            saved[n][i] = qtest_readq(qts, hubs[n] + programmed[i]);
        }
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_PORT_ERROR), ==, 0);
    }

    qtest_writeq(qts, hubs[0] + NI_PORT_RESET, NI_PORT_RESET_LINK);
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_RESET), ==, 0);
    /* A machine reset would have landed by the end of a monitor round trip. */
    qtest_qmp_assert_success(qts, "{ 'execute': 'query-status' }");

    for (n = 0; n < 2; n++) {
        for (i = 0; i < G_N_ELEMENTS(programmed); i++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + programmed[i]), ==,
                            saved[n][i]);
        }
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) & NI_STATUS_LINK,
                        ==, NI_STATUS_LINK_UP);
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_PORT_ERROR), ==,
                        NI_PORT_ERROR_LINK_RESET);
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_PORT_ERROR), ==,
                        NI_PORT_ERROR_LINK_RESET);
    }

    /* One clearing read on node 0 leaves node 1 latched. */
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_ERROR_CLEAR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_ERROR), ==, 0);
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_ERROR_CLEAR), ==, 0);
    g_assert_cmphex(qtest_readq(qts, hubs[1] + NI_PORT_ERROR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    g_assert_cmphex(qtest_readq(qts, hubs[1] + NI_PORT_ERROR_CLEAR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    g_assert_cmphex(qtest_readq(qts, hubs[1] + NI_PORT_ERROR_CLEAR), ==, 0);

    /* Neither a zero write nor a lone link reset is a machine reset. */
    qtest_writeq(qts, hubs[1] + NI_PORT_RESET, 0);
    qtest_qmp_assert_success(qts, "{ 'execute': 'query-status' }");
    for (n = 0; n < 2; n++) {
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_PORT_ERROR), ==, 0);
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_SCRATCH_0), ==,
                        0xabc0 + n);
    }
    qtest_quit(qts);
}

/*
 * Forced eight-bit mode is an input to the next link reset. Setting the bit
 * on one Hub changes neither Hub's width; the next link reset brings both
 * ends up eight bits wide, whichever end writes it, and clearing the bit and
 * resetting again brings them back to sixteen.
 */
static void test_link_reset_negotiates_width(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hubs[2] = { HUB_BY_NODE, HUB_BY_NODE + NODE_STRIDE };
    unsigned int resetter, n;

    sn0_program_nasid(qts, 1);
    qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);

    for (resetter = 0; resetter < 2; resetter++) {
        qtest_writeq(qts, hubs[0] + NI_DIAG_PARMS, NI_DIAG_EIGHT_BIT);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==, NI_STATUS_LINK_UP);
        }
        qtest_writeq(qts, hubs[resetter] + NI_PORT_RESET, NI_PORT_RESET_LINK);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==,
                            NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
        }

        qtest_writeq(qts, hubs[0] + NI_DIAG_PARMS, 0);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==,
                            NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
        }
        qtest_writeq(qts, hubs[resetter] + NI_PORT_RESET, NI_PORT_RESET_LINK);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==, NI_STATUS_LINK_UP);
            qtest_readq(qts, hubs[n] + NI_PORT_ERROR_CLEAR);
        }
    }

    /*
     * The peer's force bit, written and read back by vector the way the
     * kernel decides the current mode, survives the link reset it governs.
     */
    qtest_writeq(qts, hubs[0] + NI_VECTOR_DATA, NI_DIAG_EIGHT_BIT);
    g_assert_cmphex(vector_operation(qts, hubs[0], NI_DIAG_PARMS,
                                     PIOTYPE_WRITE) &
                    (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    qtest_readq(qts, hubs[0] + NI_VECTOR_CLEAR);
    qtest_writeq(qts, hubs[0] + NI_PORT_RESET, NI_PORT_RESET_LINK);
    g_assert_cmphex(vector_operation(qts, hubs[0], NI_DIAG_PARMS,
                                     PIOTYPE_READ) &
                    (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_VECTOR_READ_DATA), ==,
                    NI_DIAG_EIGHT_BIT);
    for (n = 0; n < 2; n++) {
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                        NI_STATUS_WIDTH_LINK, ==,
                        NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
    }
    qtest_quit(qts);
}

/*
 * A system reset clears both force bits, and the link that comes out of it
 * runs sixteen bits wide at both ends, whichever Hub had forced it. The
 * width is settled once every Hub has left its reset enter phase, not from
 * a force bit a peer still held when this Hub's own enter phase ran.
 */
static void test_reset_exit_renegotiates_width(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hubs[2] = { HUB_BY_NODE, HUB_BY_NODE + NODE_STRIDE };
    unsigned int forcing, n;

    for (forcing = 0; forcing < 2; forcing++) {
        sn0_program_nasid(qts, 1);
        qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);
        qtest_writeq(qts, hubs[forcing] + NI_DIAG_PARMS, NI_DIAG_EIGHT_BIT);
        qtest_writeq(qts, hubs[0] + NI_PORT_RESET, NI_PORT_RESET_LINK);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==,
                            NI_STATUS_LINK_UP | NI_STATUS_EIGHT_BIT);
        }

        qtest_system_reset(qts);
        sn0_program_nasid(qts, 1);
        qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);
        for (n = 0; n < 2; n++) {
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_DIAG_PARMS), ==, 0);
            g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_STATUS) &
                            NI_STATUS_WIDTH_LINK, ==, NI_STATUS_LINK_UP);
        }
        qtest_system_reset(qts);
    }
    qtest_quit(qts);
}

/*
 * The two software sequences. The kernel's power-off sets both force bits,
 * resets the link from one Hub, then has every processor read its own
 * Hub's clearing alias until the link-reset bit reads clear, with no bound:
 * each Hub must read it set at most once and clear within two reads, and
 * with both ends latching each reads it set exactly once. The
 * firmware resets the link, does one clearing read, reads the peer's status
 * by vector 32 times, then expects a plain read of the port error to be zero.
 */
static void test_link_reset_software_sequences(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hubs[2] = { HUB_BY_NODE, HUB_BY_NODE + NODE_STRIDE };
    unsigned int n, i, set;

    sn0_program_nasid(qts, 1);
    qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);

    qtest_writeq(qts, hubs[0] + NI_VECTOR_DATA, NI_DIAG_EIGHT_BIT);
    vector_operation(qts, hubs[0], NI_DIAG_PARMS, PIOTYPE_WRITE);
    qtest_readq(qts, hubs[0] + NI_VECTOR_CLEAR);
    qtest_writeq(qts, hubs[0] + NI_DIAG_PARMS, NI_DIAG_EIGHT_BIT);
    qtest_writeq(qts, hubs[0] + NI_PORT_RESET, NI_PORT_RESET_LINK);
    for (n = 0; n < 2; n++) {
        set = 0;
        for (i = 0; i < 2; i++) {
            if (qtest_readq(qts, hubs[n] + NI_PORT_ERROR_CLEAR) &
                NI_PORT_ERROR_LINK_RESET) {
                set++;
            }
        }
        /* The poll ends; this model latched both ends, so it saw it once. */
        g_assert_cmpuint(set, ==, 1);
        g_assert_cmphex(qtest_readq(qts, hubs[n] + NI_PORT_ERROR_CLEAR) &
                        NI_PORT_ERROR_LINK_RESET, ==, 0);
    }

    qtest_writeq(qts, hubs[0] + NI_DIAG_PARMS, 0);
    qtest_writeq(qts, hubs[0] + NI_PORT_RESET, NI_PORT_RESET_LINK);
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_ERROR_CLEAR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    for (i = 0; i < 32; i++) {
        g_assert_cmphex(vector_operation(qts, hubs[0], NI_STATUS,
                                         PIOTYPE_READ) &
                        (NVS_VALID | NVS_TYPE_MASK), ==,
                        NVS_VALID | PIOTYPE_READ);
        qtest_readq(qts, hubs[0] + NI_VECTOR_CLEAR);
    }
    g_assert_cmphex(qtest_readq(qts, hubs[0] + NI_PORT_ERROR), ==, 0);
    qtest_quit(qts);
}

/*
 * Bits 7 and 0 together reset both nodes of the pair from either node: the
 * other node's programmed state returns to its reset value.
 */
static void test_warm_reset_resets_the_pair(const void *data)
{
    QTestState *qts = qtest_init(MACHINE_DUAL);
    const uint64_t hubs[2] = { HUB_BY_NODE, HUB_BY_NODE + NODE_STRIDE };
    unsigned int writer;
    SgiWait w;

    for (writer = 0; writer < 2; writer++) {
        sn0_program_nasid(qts, 1);
        qtest_readq(qts, HUB_BY_NODE + NI_VECTOR_CLEAR);
        qtest_writeq(qts, hubs[0] + NI_SCRATCH_0, 0x5150);
        qtest_writeq(qts, hubs[1] + NI_SCRATCH_0, 0x5151);
        qtest_writeq(qts, hubs[writer] + NI_PORT_RESET,
                     NI_PORT_RESET_WARM | NI_PORT_RESET_LOCAL);
        sgi_wait_start(&w, "the pair's reset");
        while (qtest_readq(qts, hubs[0] + NI_SCRATCH_0) != 0) {
            sgi_wait_pause(&w, 1000);
        }
    }
    qtest_quit(qts);
}

/* Write node @node's scratch register along @route and find it there. */
static void assert_route(QTestState *qts, uint64_t route, unsigned int node)
{
    uint64_t planted = 0x5a5a000000000000ULL | route << 8 | node;

    qtest_writeq(qts, HUB_BY_NODE + NI_VECTOR_DATA, planted);
    g_assert_cmphex(vector_operation_on_route(qts, HUB_BY_NODE, route,
                                              NI_SCRATCH_0, PIOTYPE_WRITE) &
                    (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(cpu_view_word64(qts, 2 * node, HUB_LOCAL + NI_SCRATCH_0),
                    ==, planted);
}

/*
 * SGI's cabling of eight Origin 2000 modules (108-0174-001, figure 6-35):
 * from any module router port 1 leads to the other one of the rack, port 3
 * to the neighbouring rack and port 2 to the rack pair. Every route takes its
 * first exit from its low digit.
 */
static void test_rack_routes(const void *data)
{
    static const uint8_t exits[] = { 1, 3, 2 }, slots[] = { 5, 4 };
    QTestState *qts = qtest_init("-M origin2000-rack -smp 64 -m 2G");

    for (unsigned int node = 1; node < 32; node++) {
        uint64_t route = 0;
        unsigned int digit = 0;

        for (unsigned int bit = 0; bit < 3; bit++) {
            if (node / 4 & (1 << bit)) {
                route |= (uint64_t)exits[bit] << 4 * digit++;
            }
        }
        if (node & 2) {
            route |= 6ULL << 4 * digit++;
        }
        route |= (uint64_t)slots[node & 1] << 4 * digit;
        assert_route(qts, route, node);
    }
    qtest_quit(qts);
}

/* Three modules: port 2 of the second leads to the third's other router. */
static void test_rack_crossed_link(const void *data)
{
    QTestState *qts = qtest_init("-M origin2000-rack -smp 24 -m 768M");

    assert_route(qts, 0x521, 10);
    assert_route(qts, 0x53, 8);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("/sn0/fabric/dual-map-is-own-plus-peer",
                        NULL, test_dual_map_is_own_plus_peer);
    qtest_add_data_func("/sn0/fabric/link-status-follows-the-fabric",
                        NULL, test_link_status_follows_the_fabric);
    qtest_add_data_func("/sn0/fabric/direct-link-refuses-nonzero-route",
                        NULL, test_direct_link_refuses_nonzero_route);
    qtest_add_data_func("/sn0/fabric/bte-resolves-by-programmed-number",
                        NULL, test_bte_resolves_by_programmed_number);
    qtest_add_data_func("/sn0/fabric/bte-completion-interrupt-goes-by-number",
                        NULL, test_bte_completion_interrupt_goes_by_number);
    qtest_add_data_func("/sn0/fabric/bridge-interrupt-reaches-the-peer-hub",
                        NULL, test_bridge_interrupt_reaches_the_peer_hub);
    qtest_add_data_func("/sn0/fabric/bridge-dma-reaches-the-peer-node",
                        NULL, test_bridge_dma_reaches_the_peer_node);
    qtest_add_data_func("/sn0/fabric/dual-migration",
                        NULL, test_dual_migration);
    qtest_add_data_func("/sn0/fabric/link-reset-latches-both-ends",
                        NULL, test_link_reset_latches_both_ends);
    qtest_add_data_func("/sn0/fabric/link-reset-negotiates-width",
                        NULL, test_link_reset_negotiates_width);
    qtest_add_data_func("/sn0/fabric/reset-exit-renegotiates-width",
                        NULL, test_reset_exit_renegotiates_width);
    qtest_add_data_func("/sn0/fabric/link-reset-software-sequences",
                        NULL, test_link_reset_software_sequences);
    qtest_add_data_func("/sn0/fabric/warm-reset-resets-the-pair",
                        NULL, test_warm_reset_resets_the_pair);
    qtest_add_data_func("/sn0/fabric/rack-routes", NULL, test_rack_routes);
    qtest_add_data_func("/sn0/fabric/rack-crossed-link",
                        NULL, test_rack_crossed_link);

    return g_test_run();
}
