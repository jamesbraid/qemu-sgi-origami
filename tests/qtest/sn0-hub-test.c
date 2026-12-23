/*
 * SGI SN0 Hub register tests. Qtest cannot observe a bus error, so tests
 * plant a distinct value and check that an inaccessible window cannot
 * return it.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "sn0-user-image.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-wait.h"
#include "sgi-launch.h"

/* The half of the crossbar's widget 1 window addressed by node. */
#define HUB_BY_NODE     (SPACE_IO + 0x01800000)

/* The boot flash's ready signal, at both positions it appears at. */
#define MD_SLOT_ID_USTAT            0x220048
#define MD_SLOT_FLASH_READY_LOW     (1ULL << 0)
#define MD_SLOT_XJMP_ID             (1ULL << 2)
#define MD_SLOT_FLASH_READY_HIGH    (1ULL << 4)
#define MD_SLOT_MASTER_MODULE       (1ULL << 7)
#define MD_SLOT_ID_MASK             0x7

#define PI_REGION_PRESENT   0x000018
#define PI_PROCESSOR_NUMBER 0x000020
#define PI_CALIAS_SIZE      0x000028
#define PI_CALIAS_SIZE_RESET 15

/* Size codes from the public table: zero disables, one is 4 KiB, doubling. */
#define PI_CALIAS_SIZE_4K   1
#define PI_CALIAS_SIZE_16M  13
#define PI_CALIAS_SIZE_32M  14
#define PI_CPU_PRESENT_A    0x000040
#define PI_CPU_PRESENT_B    0x000048
#define PI_CPU_ENABLE_A     0x000050
#define PI_CPU_ENABLE_B     0x000058

/* Error spool addresses, bits 31:3; firmware's reset marker lives in B's. */
#define PI_ERR_SPOOL_A       0x000418
#define PI_ERR_SPOOL_B       0x000420
#define PI_ERR_SPOOL_MASK    0xfffffff8ULL
#define PI_ERR_PENDING       0x000400
#define PI_ERR_MASK_A        0x000408
#define PI_ERR_MASK_B        0x000410
#define PI_ERR_SPOOL_SIZE    0x000428
#define PI_ERR_STATUS0_A     0x000430
#define PI_ERR_STATUS0_CLR_A 0x000438
#define PI_ERR_STATUS1_A     0x000440
#define PI_ERR_STATUS1_CLR_A 0x000448
#define PI_ERR_STATUS0_B     0x000450
#define PI_ERR_STATUS0_CLR_B 0x000458
#define PI_ERR_STATUS1_B     0x000460
#define PI_ERR_STATUS1_CLR_B 0x000468
#define PI_ERR_MASK          0x01ffffffULL
#define PI_ERR_SPOOL_SIZE_MASK 0xfULL
#define PI_TIMEDOUT_BUF_A    0x000480
#define PI_TIMEDOUT_BUF_B    0x000488
#define PI_RT_COUNT         0x030100
#define PI_RT_COMPARE_A     0x000108
#define PI_RT_PENDING_A     0x000120
#define PI_RT_ENABLE_A      0x000140
#define PI_RT_COMPARE_B     0x000110
#define PI_RT_PENDING_B     0x000128
#define PI_RT_ENABLE_B      0x000148
#define PI_PROF_COMPARE     0x000118
#define PI_PROF_PENDING_A   0x000130
#define PI_PROF_PENDING_B   0x000138
#define PI_PROF_ENABLE_A    0x000150
#define PI_PROF_ENABLE_B    0x000158
#define PI_RT_LOCAL_CTRL       0x000160
#define PI_RT_LOCAL_CTRL_MASK  0x100ffULL
#define PI_RT_LOCAL_CTRL_RESET 0x10000ULL

/* Graphics flow control, per processor slot. */
#define PI_GFX_PAGE_A        0x000300
#define PI_GFX_CREDIT_A      0x000308
#define PI_GFX_BIAS_A        0x000310
#define PI_GFX_INT_COUNT_A   0x000318
#define PI_GFX_INT_COMPARE_A 0x000320
#define PI_GFX_PAGE_B        0x000328
#define PI_GFX_CREDIT_B      0x000330
#define PI_GFX_BIAS_B        0x000338
#define PI_GFX_INT_COUNT_B   0x000340
#define PI_GFX_INT_COMPARE_B 0x000348
#define PI_GFX_CREDIT_MASK      0xfffULL        /* 12 bits */
#define PI_GFX_BIAS_MASK        0xfffULL        /* 12 bits */
#define PI_GFX_INT_COUNT_MASK   0x3ffffffULL    /* 26 bits */
#define PI_GFX_INT_COMPARE_MASK 0x3ffffffULL    /* 26 bits */
/* The attach sequence's own page-enable bit (public SN0 hubpi.h). */
#define PI_GFX_PAGE_ENABLE   (1ULL << 40)
/* What the page register keeps: the enable and bits 39:17 (SN1 hubpi.h). */
#define PI_GFX_PAGE_MASK     0x1fffffe0000ULL

/*
 * The Hub's outgoing lines: one named GPIO list per kind, each indexed by
 * processor slice. qtest intercepts one list per session, so a test that
 * watches two kinds of line runs one session per kind.
 */
#define HUB_IRQ_BANK0_LINES "bank0"
#define HUB_IRQ_BANK1_LINES "bank1"
#define HUB_IRQ_RT_LINES    "rt"
#define HUB_IRQ_PROF_LINES  "prof"
#define HUB_IRQ_SLICE_A     0
#define HUB_IRQ_SLICE_B     1

/* A millisecond of the counter, which is the unit these tests arm. */
#define PI_RT_MS            (PI_RT_HZ / 1000)
#define PI_INT_MODIFY       0x000090
#define PI_INT_PEND1        0x0000a0
#define PI_INT_MASK0_A      0x0000a8
#define PI_INT_MASK1_A      0x0000b0
#define PI_INT_MASK0_B      0x0000b8
#define PI_INT_MASK1_B      0x0000c0
#define IO_WIDGET_ID        0x400000
#define IO_WIDGET_STATUS    0x400008
#define IO_WIDGET_CONTROL   0x400020
#define IO_XTALK_TIMEOUT    0x4003b8
#define IO_XTALK_PRESCALE   0x4003c0
#define IO_SCRATCH_0        0x400150
#define IO_SCRATCH_1        0x400158
#define IO_SCRATCH_MASK     0x0000000f00f11fffULL
#define IO_ICRB_C_BASE      0x4004f0  /* slot 7's C register */
#define IO_ICRB_C_STRIDE    0x20
#define IO_ICRB_C_LAST_OFF  (IO_ICRB_C_BASE + 7 * IO_ICRB_C_STRIDE) /* slot 14 */
#define IO_LINK_STATUS      0x400128
#define IO_LLP_LOG          0x400130
/* Graphics node/widget routing, two entries; plain storage. */
#define IO_GFX_INIT_0        0x400140
#define IO_GFX_INIT_1        0x400148
#define IO_GFX_INIT_MASK     0x1fffffULL    /* bits 20:0 */
#define IO_ERROR_CLEAR      0x4001f8
#define IO_PIO_DEALLOC      0x400388
#define IO_CRB_DEALLOC      0x400390
#define IO_IOQ_FIFO_DEPTH   0x400398
#define IO_CRB_MGMT         0x4003a8
#define IO_CRB_CONTROL      0x4003b0

/* The engines' six registers, at the base of each 64 KB block. */
#define BTE_BASE(e)         (0x410000 + (e) * 0x10000)
#define BTE_LENGTH(e)       (BTE_BASE(e) + 0x00)
#define BTE_SOURCE(e)       (BTE_BASE(e) + 0x08)
#define BTE_DEST(e)         (BTE_BASE(e) + 0x10)
#define BTE_CONTROL(e)      (BTE_BASE(e) + 0x18)
#define BTE_NOTIFY(e)       (BTE_BASE(e) + 0x20)
#define BTE_INTERRUPT(e)    (BTE_BASE(e) + 0x28)

#define BTE_BUSY            (1ULL << 20)
#define BTE_ERROR           (1ULL << 16)
#define BTE_ADDR_MASK       0x000000ffffffff80ULL  /* bits 39:7 */
#define BTE_LINE            128
#define BTE_CTL_POISON      (1ULL << 8)
#define BTE_CTL_NOTIFY      (1ULL << 4)
#define BTE_CTL_ZFILL       (1ULL << 0)
#define BTE_INT_LEVEL(l)    ((uint64_t)(l) << 16)

/* The cached-window upper bits firmware's own stores carry. */
#define BTE_CACHED_UPPER    0xa800000000000000ULL

/* Scratch RAM for the transfer tests, and one address beyond every bank. */
#define BTE_TEST_SRC        0x00700000ULL
#define BTE_TEST_DST        0x00740000ULL
#define BTE_TEST_NOTIFY     0x00780000ULL
#define BTE_TEST_HOLE       0x10000000ULL
#define MD_INDICATOR_0      0x220050
#define MD_INDICATOR_1      0x220058
#define MD_SN00_INDICATOR_0 0x220080
#define MD_SN00_INDICATOR_1 0x2200a0
#define MD_PERF_CNT0        0x210010
#define MD_PERF_CNT_MASK    0x00000000000fffffULL
#define MD_CONFIG           0x200018
#define MD_CONFIG_MASK      0x003fffffffffffffULL
#define MD_CONFIG_RESET     0x001e7fbc3fffffffULL
#define MD_ERROR_BASE       0x200050
#define MD_ERROR_STRIDE     8
#define MD_ERROR_LAST_OFF   (MD_ERROR_BASE + 7 * MD_ERROR_STRIDE) /* MD_MISC_ERROR_CLR */
#define MD_MEM_DIMM_INIT    0x200090
#define MD_DIR_DIMM_INIT    0x200098
#define NI_STATUS           0x600000
#define NI_PROTECTION       0x600010
#define NI_SCRATCH_0        0x600100
#define NI_SCRATCH_1        0x600108
#define NI_DIAG_PARMS       0x600110
#define NI_DIAG_PARMS_MASK  0x7ffffULL
#define NI_VECTOR_PARMS     0x600200
#define NI_VECTOR           0x600208
#define NI_VECTOR_DATA      0x600210
#define NI_VECTOR_STATUS    0x600300
#define NI_VECTOR_READ_DATA 0x600310
#define NI_IO_PROTECT       0x600400
#define NI_IO_PROT_OVRRD    0x600408
#define NI_PROT_PASSWORD    0x53474972756c6573ULL   /* "SGIrules" */
#define NI_PORT_PARMS       0x608000
#define NI_PORT_ERROR       0x608008
#define NI_PORT_ERROR_CLEAR 0x608088
#define NI_PORT_ERROR_LINK_RESET (1ULL << 37)
#define NI_DIAG_EIGHT_BIT   (1ULL << 12)
#define NI_PORT_PARMS_RESET ((6ULL << 10) | 0x3f0)
#define NI_PORT_CHECK_ERROR_SHIFT 8
#define NI_PORT_CHECK_ERROR_MASK  (0xffULL << NI_PORT_CHECK_ERROR_SHIFT)
#define NI_AGEING_BASE      0x600500
#define NI_AGEING_STRIDE    8
#define NI_AGEING_COUNT     8
#define NI_AGEING_MASK      0xfffULL
#define NI_VECTOR_CLEAR     0x600380
#define NI_META_TABLE       0x638000
#define NI_META_TABLE_LAST  (NI_META_TABLE + 31 * 8)
#define NI_LOCAL_TABLE      0x638100

#define NVP_PIOID_SHIFT     40
#define NVP_WRITEID_SHIFT   32
#define NVS_VALID           (1ULL << 63)
#define NVS_TARGET_SHIFT    51
#define NVS_TARGET_MASK     (0x3ffULL << NVS_TARGET_SHIFT)
#define NVS_TYPE_MASK       0x7ULL
#define NVS_ADDRESS_ERROR   4
#define PIOTYPE_READ        0
#define PIOTYPE_WRITE       1
#define PIOTYPE_EXCHANGE    3

#define RR_SCRATCH_REG1     0x00028
#define RR_DIAG_PARMS       0x00030
#define RR_SEND_ERROR(port) (UINT64_C(1) << ((port) - 1))

/* The junk-bus UART: 16550 order at an eight-byte stride. */
#define MD_JUNKUART_BASE     0x2200c0
#define MD_JUNKUART_IER      (MD_JUNKUART_BASE + 0x08)  /* index 1 */
#define MD_JUNKUART_SCRATCH  (MD_JUNKUART_BASE + 0x38)  /* index 7 */
#define MD_JUNKUART_BELOW    (MD_JUNKUART_BASE - 0x08)  /* one stride short */
#define MD_JUNKUART_ABOVE    (MD_JUNKUART_BASE + 0x40)  /* one stride past index 7 */

#define NI_EIGHT_BIT    (1ULL << 30)
#define NI_LINK_UP      (1ULL << 29)
#define NI_NEVER_OUT_OF_RESET (1ULL << 28)  /* down reason, link-up clear */
#define NI_MORE_NODES   (1ULL << 18)
#define NI_REGION_SIZE  (1ULL << 17)
#define NI_NODE_MASK    (0x1ffULL << 8)
#define NI_IDENTITY     0xffULL          /* revision and chip identity */

/* Port reset; only the local bit is this machine's own reset. */
#define NI_PORT_RESET        0x600008
#define NI_PORT_RESET_LOCAL  (1ULL << 0)
#define NI_PORT_RESET_LINK   (1ULL << 1)
#define NI_PORT_RESET_WARM   (1ULL << 7)

/* The counter's rate and width; a nanosecond divides by the rate exactly. */
#define PI_RT_HZ            1250000ULL
#define PI_RT_NS_PER_SEC    1000000000LL
#define PI_RT_NS_PER_TICK   (PI_RT_NS_PER_SEC / PI_RT_HZ)
#define PI_RT_MASK          ((((uint64_t)1) << 52) - 1)

/* Interrupt modify: the set bit, and the bank split at number 64. */
#define INT_MODIFY_SET      0x100
#define INT_BANK_BITS       64

/* The big-window translation table, entry n at 8n from its base. */
#define IO_BWIN_TABLE   0x400160
#define IO_BWIN_STRIDE  8
#define IO_BWIN_ENTRIES 7
#define IO_BWIN_ENTRY(n) (IO_BWIN_TABLE + (n) * IO_BWIN_STRIDE)
#define IO_BWIN_WIDGET(w) ((uint64_t)(w) << 8)
#define IO_BWIN_SLICE(x)  ((uint64_t)(x))
/* The space select; the two spaces must not both answer. */
#define IO_BWIN_OTHER_SPACE  (1ULL << 12)

/* The widget number SGI's firmware names to turn a window off. */
#define IO_BWIN_INVALID_WIDGET 3

/* The crossbar at widget 0: its read-only identification register. */
#define WIDGET_ID_LOW           4
#define BWIN_REACHING_NOTHING   0

/* The big windows, and the IOC3's serial scratch register as a target. */
#define BIG_WINDOW_BASE 0x20000000
#define BIG_WINDOW_SIZE 0x20000000ULL
#define BIG_WINDOW(n)   (SPACE_IO + BIG_WINDOW_BASE + (n) * BIG_WINDOW_SIZE)

#define SMALL_WINDOW(w) (SPACE_IO + (uint64_t)(w) * 0x1000000)
#define CONSOLE_WIDGET  8
#define IOC3_SCRATCH    (0x600000 + 0x020178 + 7)

/* The IOC3 is PCI behind the Bridge: give it a BAR and aim the window at
 * it. */
#define BRIDGE_BASE      SMALL_WINDOW(CONSOLE_WIDGET)
#define BRIDGE_REG_DATA  4        /* registers sit at a slot's upper half */
#define BRIDGE_CFG0_BASE 0x020000
#define BRIDGE_CFG0_DEVICE_STRIDE 0x1000
#define BRIDGE_CFG0(device) (BRIDGE_BASE + BRIDGE_CFG0_BASE + \
                             (device) * BRIDGE_CFG0_DEVICE_STRIDE)
#define BRIDGE_DEVICE(n) (BRIDGE_BASE + 0x200 + 8 * (n) + BRIDGE_REG_DATA)

#define PCI_IOC3_DEVICE     2      /* IP29 slot, restated for the test */
#define IOC3_PCI_MMIO       0x10000000u

static void pi_cpu_writeq(QTestState *qts, unsigned int cpu,
                          uint64_t reg, uint64_t value);
static uint64_t pi_cpu_readq(QTestState *qts, unsigned int cpu, uint64_t reg);

/*
 * One plain origin200 serves every case that wants nothing special of the
 * command line. Booting a machine per case cost more than a second each
 * and was most of this file's running time.
 */
static QTestState *qts;
static QTestState *dual_qts;

/*
 * Open such a case. The Hub's reset restores what these cases read, and
 * reading the cached-alias size register's reset value here is what
 * proves it, so a case cannot silently inherit the previous case's
 * writes.
 */
static void hub_reset(void)
{
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CALIAS_SIZE), ==,
                    PI_CALIAS_SIZE_RESET);
}

/* The two-node machine, Hubs seeded with their real numbers. */
static QTestState *qtest_init_dual_node(void)
{
    return qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");
}

static QTestState *hub_dual_reset(void)
{
    if (!dual_qts) {
        dual_qts = qtest_init_dual_node();
    } else {
        qtest_system_reset(dual_qts);
    }
    g_assert_cmphex(qtest_readq(dual_qts, HUB_LOCAL + PI_CALIAS_SIZE), ==,
                    PI_CALIAS_SIZE_RESET);
    return dual_qts;
}

static void sn0_hub_attach_ioc3(QTestState *qts)
{
    qtest_writel(qts, BRIDGE_CFG0(PCI_IOC3_DEVICE) + PCI_BAR0, IOC3_PCI_MMIO);
    qtest_writel(qts, BRIDGE_CFG0(PCI_IOC3_DEVICE) + PCI_COMMAND,
                PCI_COMMAND_MEMORY);
    qtest_writel(qts, BRIDGE_DEVICE(PCI_IOC3_DEVICE),
                DEV_MEMORY_SPACE | (IOC3_PCI_MMIO >> 20));
}

/* Both ready bits: firmware polls either; a one-sided test would hang it. */
static void test_the_flash_ready_signal_reads_ready_at_both_bits(
    const void *data)
{
    uint64_t slot;

    hub_reset();
    slot = qtest_readq(qts, HUB_LOCAL + MD_SLOT_ID_USTAT);

    g_assert_cmphex(slot & MD_SLOT_FLASH_READY_LOW, ==,
                    MD_SLOT_FLASH_READY_LOW);
    g_assert_cmphex(slot & MD_SLOT_FLASH_READY_HIGH, ==,
                    MD_SLOT_FLASH_READY_HIGH);
}

static void assert_dual_node_master_slave_sense(QTestState *qts)
{
    uint64_t node0 = qtest_readq(qts, HUB_BY_NODE + MD_SLOT_ID_USTAT);
    uint64_t node1 = qtest_readq(qts, HUB_BY_NODE + NODE_STRIDE +
                                      MD_SLOT_ID_USTAT);
    uint64_t ready = MD_SLOT_FLASH_READY_LOW | MD_SLOT_FLASH_READY_HIGH;

    g_assert_cmphex(node0 & ready, ==, ready);
    g_assert_cmphex(node1 & ready, ==, ready);
    g_assert_cmphex(node0 & MD_SLOT_XJMP_ID, ==, MD_SLOT_XJMP_ID);
    g_assert_cmphex(node1 & MD_SLOT_XJMP_ID, ==, MD_SLOT_XJMP_ID);
    g_assert_cmphex(node0 & MD_SLOT_MASTER_MODULE, ==,
                    MD_SLOT_MASTER_MODULE);
    g_assert_cmphex(node1 & MD_SLOT_MASTER_MODULE, ==, 0);
}

/* Physical straps on both nodes, node 0 master; reset must not change
 * them. */
static void test_dual_node_master_slave_sense(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");

    sn0_program_nasid(qts, 1);
    assert_dual_node_master_slave_sense(qts);
    qtest_system_reset(qts);
    /* Reset returns both Hubs to zero; renumber to reach node 1 again. */
    sn0_program_nasid(qts, 1);
    assert_dual_node_master_slave_sense(qts);

    qtest_quit(qts);
}

#define ORIGIN2000_NODE_COUNT 4
#define ORIGIN2000_CPUS_PER_NODE 2
#define ORIGIN2000_CPU_COUNT  8
#define ORIGIN2000_MACHINE \
    "-M origin2000 -smp 8 " \
    "-m 256M -accel tcg,thread=multi"

/* Each processor publishes its live Hub-local slice into node-local RAM. */
static void build_origin2000_identity_image(SN0Image *p)
{
    const unsigned int entry = 0x800;
    unsigned int branch;

    branch = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, branch, entry);
    for (unsigned int vector = SN0_VEC_TLB_REFILL;
         vector <= SN0_VEC_GENERAL; vector += 0x80) {
        p->pos = vector;
        sn0_emit_park(p);
    }

    p->pos = entry;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_cpu_number(p, SN0_R_T0);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(SN0_USER_MAILBOX));
    sn0_emit_sll(p, SN0_R_T1, SN0_R_T0, 2);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_ZERO, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T2, 8);
    sn0_emit_park(p);
}

static void assert_origin2000_identities(QTestState *qts)
{
    static const uint8_t expected_slot[ORIGIN2000_NODE_COUNT] = {
        7, 6, 5, 4,
    };

    for (unsigned int cpu = 0; cpu < ORIGIN2000_CPU_COUNT; cpu++) {
        unsigned int node = cpu / ORIGIN2000_CPUS_PER_NODE;
        unsigned int slice = cpu % ORIGIN2000_CPUS_PER_NODE;
        uint8_t bytes[4];
        uint64_t slot;
        uint32_t processor;

        g_assert_cmpuint(sn0_wait_word(qts, cpu,
                                      SN0_USER_MAILBOX + 8 + slice * 4), ==, 1);
        g_assert_true(qtest_memread_cpu(qts, cpu,
                                       SN0_USER_MAILBOX + slice * 4,
                                       bytes, sizeof(bytes)));
        processor = ldl_be_p(bytes);
        g_assert_cmpuint(processor, ==, slice);

        slot = pi_cpu_readq(qts, cpu, MD_SLOT_ID_USTAT) & MD_SLOT_ID_MASK;
        g_assert_cmphex(slot, ==, expected_slot[node]);
        g_assert_cmpuint(2 * (7 - slot) + processor, ==, cpu);
    }
}

static void test_origin2000_slot_and_processor_identity(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;
    uint8_t clear[16] = { 0 };

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_origin2000_identity_image(image);
    path = sn0_image_write(image, "sn0-origin2000-hub-identity");
    qts = qtest_initf(ORIGIN2000_MACHINE " -bios %s", path);
    unlink(path);

    assert_origin2000_identities(qts);
    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        pi_cpu_writeq(qts, node * ORIGIN2000_CPUS_PER_NODE,
                      MD_SLOT_ID_USTAT, ~0ULL);
    }
    assert_origin2000_identities(qts);

    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        g_assert_true(qtest_memwrite_cpu(qts,
                                        node * ORIGIN2000_CPUS_PER_NODE,
                                        SN0_USER_MAILBOX, clear,
                                        sizeof(clear)));
    }
    qtest_system_reset(qts);
    assert_origin2000_identities(qts);

    qtest_quit(qts);
}

/*
 * The router-less module's lone node board sits in node slot 1, so its
 * reversed-sense slot field reads 7, as node one's does in the four-node
 * module. The stock PROM derives the node's slot name and its Hub's
 * Crossbow port from this field: a node that fell back to the Origin 200
 * layout read 5, the PROM took it for slot 3, aimed the BaseIO Bridge's
 * DMA and the Crossbow's interrupts at the empty port slot 3's Hub would
 * occupy, and every BaseIO DMA self-test timed out.
 */
static void test_origin2000_one_node_reads_node_slot_one(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M");

    g_assert_cmphex(pi_cpu_readq(qts, 0, MD_SLOT_ID_USTAT) & MD_SLOT_ID_MASK,
                    ==, 7);
    g_assert_cmphex(pi_cpu_readq(qts, 1, MD_SLOT_ID_USTAT) & MD_SLOT_ID_MASK,
                    ==, 7);

    qtest_quit(qts);
}

/*
 * The Onyx2 deskside's 4P1G5 midplane drives 3 for node slot 1 and 2 for
 * node slot 2, which the stock PROM and IRIX decode as the deskside's own
 * n1 and n2 and which selects that chassis's Crossbow table. The Onyx2
 * rack's compute module is the eight-processor module and drives 7 to 4.
 * the node-slot values used by this QEMU model.
 */
static void test_onyx2_deskside_reads_its_own_slot_bits(const void *data)
{
    QTestState *qts = qtest_init(
        "-M onyx2,topology=onyx2-deskside -smp 4 -m 128M");
    static const uint8_t expected[] = { 3, 3, 2, 2 };

    for (unsigned int cpu = 0; cpu < G_N_ELEMENTS(expected); cpu++) {
        g_assert_cmphex(pi_cpu_readq(qts, cpu, MD_SLOT_ID_USTAT) &
                        MD_SLOT_ID_MASK, ==, expected[cpu]);
    }
    qtest_quit(qts);
}

/*
 * The two-node Origin 2000 deskside is the eight-processor module with node
 * boards in node slots 1 and 2, so its Hubs read the module's own 7 and 6,
 * not the Onyx2 deskside's 3 and 2. Its Null Router joins the two Hubs
 * directly: each network interface reads its link up, as the Origin 200's
 * two-module cable does, with no Router between them.
 */
static void test_origin2000_two_node_deskside(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000,topology=origin2000-deskside,nodes=2 -smp 4 -m 128M");
    static const uint8_t expected[] = { 7, 7, 6, 6 };
    unsigned int node;

    for (unsigned int cpu = 0; cpu < G_N_ELEMENTS(expected); cpu++) {
        g_assert_cmphex(pi_cpu_readq(qts, cpu, MD_SLOT_ID_USTAT) &
                        MD_SLOT_ID_MASK, ==, expected[cpu]);
    }
    sn0_program_nasid(qts, 1);
    for (node = 0; node < 2; node++) {
        uint64_t hub = NODE_STRIDE * node + HUB_LOCAL;

        g_assert_cmphex(qtest_readq(qts, hub + NI_STATUS) & NI_LINK_UP,
                        ==, NI_LINK_UP);
    }
    qtest_quit(qts);
}

static void test_onyx2_rack_reads_the_module_slot_bits(const void *data)
{
    QTestState *qts = qtest_init("-M onyx2");
    static const uint8_t expected[] = { 7, 7, 6, 6, 5, 5, 4, 4 };

    for (unsigned int cpu = 0; cpu < G_N_ELEMENTS(expected); cpu++) {
        g_assert_cmphex(pi_cpu_readq(qts, cpu, MD_SLOT_ID_USTAT) &
                        MD_SLOT_ID_MASK, ==, expected[cpu]);
    }
    qtest_quit(qts);
}

/* Exact ticks over a known clock step test the rate, not just movement. */
static void test_the_real_time_counter_runs_at_its_rate(const void *data)
{
    hub_reset();

    /* Zeroed as a guest does at boot, putting count and clock on one
     * origin. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==, 0);

    qtest_clock_step(qts, PI_RT_NS_PER_SEC);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==, PI_RT_HZ);
}

/*
 * One second from zero is the same tick count under any arithmetic that gets
 * the rate right. Counting from far out is not. A write puts the counter's
 * origin that many ticks in the past without any virtual time passing, so
 * these cases reach elapsed times that cross 2^32 nanoseconds, cross 2^32
 * ticks, and run out to the 52-bit wrap. This is the range where a conversion
 * that is only approximately right drifts by a tick, while the clock itself
 * moves a second at most. Stepping the clock that far instead would make the
 * machine's timers fire for every interval in between and never return.
 *
 * Each expected value comes from the 800 ns the counter's period is, not from
 * the model, and every start is a value the register itself must read back,
 * so a conversion wrong in either direction fails here.
 */
static void test_the_real_time_counter_converts_long_elapsed_times(
    const void *data)
{
    static const uint64_t starts[] = {
        0,
        1,
        4294967295ULL,          /* the last tick below 2^32 */
        4294967296ULL,          /* 2^32 ticks, 3.4e12 ns back */
        1250000000000ULL,       /* a million seconds of counting */
        60000000000000ULL,      /* 4.8e16 ns back */
        60050000000000ULL,      /* just past 4.8e16 ns back */
        PI_RT_MASK / 2,
        PI_RT_MASK - 2,         /* 3.6e18 ns back, and about to wrap */
    };
    static const uint64_t steps_ns[] = { 799, 800, 1000000, 999999999 };

    hub_reset();

    for (unsigned int n = 0; n < ARRAY_SIZE(starts); n++) {
        for (unsigned int m = 0; m < ARRAY_SIZE(steps_ns); m++) {
            uint64_t expected = (starts[n] + steps_ns[m] / PI_RT_NS_PER_TICK) &
                                PI_RT_MASK;

            qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, starts[n]);
            g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==,
                             starts[n]);
            qtest_clock_step(qts, steps_ns[m]);
            g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==,
                             expected);
        }
    }
}

/*
 * Every node's counter, not just the one the single-node machine has. A
 * machine that connected the clock to the first Hub alone would pass the
 * Origin 200 check above and still leave three nodes on the device's own
 * fallback rate. Both machines model a 90 MHz Hub, so this covers the nodes
 * rather than a second Hub frequency.
 */
static void test_every_node_counter_runs_at_its_rate(const void *data)
{
    QTestState *qts = qtest_init("-M origin2000");

    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        unsigned int cpu = node * ORIGIN2000_CPUS_PER_NODE;

        pi_cpu_writeq(qts, cpu, PI_RT_COUNT, 0);
        g_assert_cmpuint(pi_cpu_readq(qts, cpu, PI_RT_COUNT), ==, 0);
    }

    qtest_clock_step(qts, PI_RT_NS_PER_SEC);

    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        unsigned int cpu = node * ORIGIN2000_CPUS_PER_NODE;

        g_assert_cmpuint(pi_cpu_readq(qts, cpu, PI_RT_COUNT), ==, PI_RT_HZ);
    }

    qtest_quit(qts);
}

/*
 * Linux's guard: a behind write is answered by a rewrite further out a few
 * instructions later, once set_next_event reads the counter back and sees
 * -ETIME. The rewrite must re-aim the deadline the behind write left
 * parked at the wrap.
 */
static void test_a_guarded_rewrite_rearms_the_deadline(const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 1);
    /* The guard's retry, a millisecond out from the counter. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 2 * PI_RT_MS);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);

    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);
}

/*
 * Linux advertises the whole 52-bit space as its maximum tick interval,
 * which only works if a deadline behind by one (ahead by the space) arms
 * for the revolution instead of matching at once.
 */
static void test_a_maximum_interval_arm_waits(const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A,
                 (count + PI_RT_MASK) & PI_RT_MASK);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);

    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * A parked comparator holds a deadline at the wrap, not no deadline: a
 * counter close to the top reaches zero shortly, and the match fires
 * there. This is what separates the modular arm from a deleted timer.
 */
static void test_the_wrap_reaches_a_zeroed_comparator(const void *data)
{
    hub_reset();

    /* A millisecond short of the counter's wrap to zero. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_MASK + 1 - PI_RT_MS);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 0);

    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);
}

/* Moving the counter past a reset-zero comparator pends nothing. */
static void test_moving_the_counter_past_a_comparator_pends_nothing(
    const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    /* Comparators still at their reset value; step the origin past them. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);

    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * IRIX quiesces a processor's tick by writing zero to its comparator with
 * the counter high and no guard after: silence until the wrap is the
 * contract. A model that matches a behind comparator at once turns that
 * write into a permanent interrupt storm.
 */
static void test_a_zeroed_comparator_stays_silent(const void *data)
{
    hub_reset();

    /* A second up the counter, as any running guest is. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==, PI_RT_HZ);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 0);

    /* A few milliseconds is a few hundred of the measured storm's periods. */
    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * The tick a guest actually programs: a deadline ahead fires at its match,
 * once, and the write-zero acknowledgement clears it for good.
 */
static void test_an_ahead_deadline_fires_once_and_the_ack_clears(
    const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A,
                 (count + PI_RT_MS) & PI_RT_MASK);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);

    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);

    /* Once: nothing pends again after the acknowledgement. */
    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * Equal is not behind: IRIX re-reads the counter after arming and handles
 * only a deadline strictly behind it, so a comparator written while the
 * counter holds its value must match rather than wait for the wrap.
 */
static void test_a_comparator_written_equal_matches_at_once(const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, count);
    qtest_clock_step(qts, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);

    /* Once: acknowledged, it stays quiet. */
    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * Zero is not the special case, behind is the general one: a comparator a
 * little behind the counter waits for the counter to come around to it,
 * and does not match on being merely past.
 */
static void test_a_behind_comparator_does_not_match(const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A,
                 (count - PI_RT_MS) & PI_RT_MASK);

    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
}

/*
 * Writable, and still running afterwards: asserting the write alone passes a
 * frozen counter, the failure a guest cannot see.
 */
static void test_the_real_time_counter_is_writable_and_keeps_running(
    const void *data)
{
    const uint64_t start = 1000;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, start);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==, start);

    /* A millisecond is 1250 ticks at 1.25 MHz, exactly. */
    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==,
                     start + PI_RT_HZ / 1000);
}

/* Fifty-two bits wide: the top twelve of a written value do not come back. */
static void test_the_real_time_counter_is_fifty_two_bits(const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT), ==, PI_RT_MASK);
}

/*
 * Arm, pend, line up, acknowledge, line down. A line that latched high
 * instead of following the pending bit storms the guest on return.
 */
/*
 * Every case that intercepts interrupt lines keeps a machine of its own.
 * QEMU installs an intercept for one named GPIO group per process: the
 * second irq_intercept_out on the same device answers OK and installs
 * nothing (system/qtest.c, the irq_intercept_dev check). This file wants
 * three groups: the counter lines and both pending banks. A a
 * shared machine would hand whichever group ran first to every later
 * case and quietly record no transitions at all.
 */
static void test_the_comparator_raises_and_releases_the_line(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_RT_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_ENABLE_A, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, PI_RT_MS);

    /* A millisecond short of the deadline, nothing has happened. */
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_A, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);
}

/* The second processor's comparator drives its own slice's line. */
static void test_the_second_processors_comparator_raises_its_own_line(
    const void *data)
{
    /* Two processors, so slice B is populated and its comparator arms. */
    QTestState *qts = qtest_init("-M origin200 -smp 2");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_RT_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_ENABLE_B, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_B, PI_RT_MS);

    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_B), ==, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_B), ==, 1);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    /* The first processor's line must not follow the second's. */
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_writeq(qts, HUB_LOCAL + PI_RT_PENDING_B, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_quit(qts);
}

/*
 * One profiling comparator for the node: its match pends both processors,
 * once, and each acknowledges its own bit. IRIX's fast clock arms it a
 * millisecond ahead and re-arms it from the interrupt.
 */
static void test_the_profiling_comparator_pends_both_processors(
    const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE,
                 (count + PI_RT_MS) & PI_RT_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_PROF_COMPARE), ==,
                    (count + PI_RT_MS) & PI_RT_MASK);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 0);

    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 1);

    /* Each processor acknowledges its own bit. */
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_PENDING_A, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_PENDING_B, 0);

    /* Once: nothing pends again until the comparator is written. */
    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 0);

    /* The re-arm the fast clock makes from its handler fires again. */
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE,
                 (count + PI_RT_MS) & PI_RT_MASK);
    qtest_clock_step(qts, 2 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 1);
}

/*
 * IRIX's fast clock re-arms one interval past the counter only when the
 * comparator is strictly behind, so an equal write must match.
 */
static void test_a_profiling_comparator_written_equal_matches(
    const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE, count);
    qtest_clock_step(qts, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 1);
}

/* Reset clears the profiling comparator and drops a standing match. */
static void test_reset_clears_the_profiling_comparator(const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_A, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_B, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE, count);
    qtest_clock_step(qts, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 1);

    /* Armed again a millisecond out, so a surviving timer would show. */
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE,
                 (count + PI_RT_MS) & PI_RT_MASK);
    hub_reset();

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_PROF_COMPARE), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_ENABLE_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_ENABLE_B), ==, 0);
    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
}

/* Behind the counter, the profiling comparator waits for the wrap too. */
static void test_a_behind_profiling_comparator_does_not_match(
    const void *data)
{
    uint64_t count;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, PI_RT_HZ);
    count = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);

    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE,
                 (count - PI_RT_MS) & PI_RT_MASK);
    qtest_clock_step(qts, 4 * (PI_RT_NS_PER_SEC / 1000));
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 0);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 0);
}

/*
 * Each enable gates its own processor's profiling line: both bits pend,
 * only the enabled processor's line rises, and its acknowledgement drops
 * it. A machine of its own, for the reason above.
 */
static void test_the_profiling_enable_gates_each_line(const void *data)
{
    QTestState *qts = qtest_init("-M origin200 -smp 2");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_PROF_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_A, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_ENABLE_A), ==, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE, PI_RT_MS);

    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_A), ==, 1);
    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_PROF_PENDING_B), ==, 1);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_writeq(qts, HUB_LOCAL + PI_PROF_PENDING_A, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    /* Enabling the second afterwards raises its line on the standing bit. */
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_B, 1);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_quit(qts);
}

/*
 * Enable gates the line, not the match: enabling afterwards raises the line
 * with nothing written to pending, so the outputs are recomputed.
 */
static void test_the_comparator_pends_with_its_interrupt_off(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_RT_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, PI_RT_MS);
    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);

    g_assert_cmpuint(qtest_readq(qts, HUB_LOCAL + PI_RT_PENDING_A), ==, 1);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_writeq(qts, HUB_LOCAL + PI_RT_ENABLE_A, 1);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);
}

static void test_addressing_mode(const void *data)
{
    uint64_t status;

    hub_reset();

    status = qtest_readq(qts, HUB_LOCAL + NI_STATUS);

    /* Zero in the more-nodes bit is M mode. */
    g_assert_cmphex(status & NI_MORE_NODES, ==, 0);

    /* Node zero; Linux takes its node number from here. */
    g_assert_cmphex(status & NI_NODE_MASK, ==, 0);

    /* One region per node, which is what the field resets to. */
    g_assert_cmphex(status & NI_REGION_SIZE, ==, NI_REGION_SIZE);
}

static void test_network_link_presence(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");
    unsigned int node;

    sn0_program_nasid(qts, 1);
    for (node = 0; node < 2; node++) {
        uint64_t hub = NODE_STRIDE * node + HUB_LOCAL;

        g_assert_cmphex(qtest_readq(qts, hub + NI_STATUS) & NI_LINK_UP,
                        ==, NI_LINK_UP);
    }

    qtest_system_reset(qts);
    sn0_program_nasid(qts, 1);
    for (node = 0; node < 2; node++) {
        uint64_t hub = NODE_STRIDE * node + HUB_LOCAL;

        g_assert_cmphex(qtest_readq(qts, hub + NI_STATUS) &
                        (NI_LINK_UP | NI_NEVER_OUT_OF_RESET),
                        ==, NI_LINK_UP);
    }
    qtest_quit(qts);
}

static void test_a_node_with_no_link_reads_down(const void *data)
{
    /*
     * A single-node machine's Hub is an endpoint on a fabric with no link,
     * so its status register reads link-down, at boot and across a reset.
     * Live link state is the fabric's; there is no property to force it.
     *
     * With no peer the link never comes out of reset, so the down-reason
     * bit reads one. Zero would say the link came up and then failed,
     * which IRIX's bus-error handler takes as a fatal CrayLink loss while
     * the firmware leaves NI protection permitting reset.
     */
    const char *machine = data;
    QTestState *qts = qtest_init(machine);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_STATUS) &
                    (NI_LINK_UP | NI_NEVER_OUT_OF_RESET),
                    ==, NI_NEVER_OUT_OF_RESET);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_STATUS) &
                    (NI_LINK_UP | NI_NEVER_OUT_OF_RESET),
                    ==, NI_NEVER_OUT_OF_RESET);

    /* Read-only: a guest write cannot claim the link failed. */
    qtest_writeq(qts, HUB_LOCAL + NI_STATUS, NI_REGION_SIZE);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_STATUS) &
                    NI_NEVER_OUT_OF_RESET, ==, NI_NEVER_OUT_OF_RESET);

    qtest_quit(qts);
}

static void test_processor_number(const void *data)
{
    hub_reset();

    /* The first processor; everything per-processor is selected from this. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_PROCESSOR_NUMBER), ==, 0);

    /* Firmware writes here as a debug convention; the answer must not
     * move. */
    qtest_writeq(qts, HUB_LOCAL + PI_PROCESSOR_NUMBER, 0x1111111111111111ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_PROCESSOR_NUMBER), ==, 0);
}

/* The one-wire master's own register; the part on its bus is tested below. */
#define MD_ONEWIRE          0x2000a8
#define MD_ONEWIRE_RXDATA   (1ULL << 0)
#define MD_ONEWIRE_DONE     (1ULL << 1)
#define MD_ONEWIRE_PHASE_LO (0x7fULL << 20)
#define MD_ONEWIRE_PHASE_HI (0x7fULL << 27)

/* Both phases at 0x31, the memory/directory unit's documented value. */
#define MD_ONEWIRE_RESET    ((0x31ULL << 20) | (0x31ULL << 27))

/* A slot armed before reset must not complete after it. */
static void test_a_reset_cancels_a_running_slot(const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + MD_ONEWIRE, MD_ONEWIRE_RESET);
    qtest_system_reset(qts);

    /* Step past the slot deadline; nothing may report done. */
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE), ==,
                    MD_ONEWIRE_RESET);
}

static void test_the_one_wire_master_resets_to_its_timing(const void *data)
{
    hub_reset();

    /* The whole word, not merely non-zero, and not merely the phase
     * fields. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE), ==,
                    MD_ONEWIRE_RESET);
}

/*
 * The upper phase reaches bit 33: a model keeping this register in a 32-bit
 * word passes every other assertion here while reading 44 back as 12.
 */
static void test_the_one_wire_master_keeps_its_wide_field(const void *data)
{
    uint64_t wide = (44ULL << 27) | (0x2cULL << 20) | (0x321ULL << 10) |
                    (0x04ULL << 2);

    hub_reset();

    /* 44 sets bit 32; truncated to a word it reads back as 12. */
    g_assert_cmphex(wide & (1ULL << 32), ==, 1ULL << 32);
    qtest_writeq(qts, HUB_LOCAL + MD_ONEWIRE, wide);

    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE) &
                      MD_ONEWIRE_PHASE_HI) >> 27, ==, 44);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE) &
                    MD_ONEWIRE_PHASE_LO, ==, 0x2cULL << 20);
}

/*
 * Starting a slot must not report it finished: instant completion passes any
 * eventually-complete check and hands firmware a fabricated identity part.
 */
static void test_starting_a_slot_does_not_report_it_finished(const void *data)
{
    uint64_t after;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + MD_ONEWIRE,
                 MD_ONEWIRE_RESET | (0x321ULL << 10));

    after = qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE);
    g_assert_cmphex(after & MD_ONEWIRE_DONE, ==, 0);
    g_assert_cmphex(after & MD_ONEWIRE_RXDATA, ==, 0);

    /* Still clear: the virtual clock does not advance on its own in a
     * qtest. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE) &
                    MD_ONEWIRE_DONE, ==, 0);
}

/* How long this model makes a slot last. A modelling choice, not a measured
 * hardware pulse width: no source in this tree gives one in register units.
 */
#define MD_ONEWIRE_SLOT_NS 1000

/*
 * A slot finishes on the clock and not before it. Pins the boundary rather
 * than "completes eventually", because the two ways of getting this wrong
 * both pass an eventually-complete check: reporting completion inside the
 * write, and reporting it from a host timer callback that arrives whenever
 * the big lock next frees up.
 */
static void test_a_slot_finishes_on_the_clock(const void *data)
{
    uint64_t after;

    hub_reset();

    /* A read slot on the empty local bus: the wire floats, so it samples
     * one. */
    qtest_writeq(qts, HUB_LOCAL + MD_ONEWIRE,
                 MD_ONEWIRE_RESET | (8ULL << 10) | (0x04ULL << 2));

    qtest_clock_step(qts, MD_ONEWIRE_SLOT_NS - 1);
    after = qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE);
    g_assert_cmphex(after & MD_ONEWIRE_DONE, ==, 0);
    g_assert_cmphex(after & MD_ONEWIRE_RXDATA, ==, 0);

    qtest_clock_step(qts, 1);
    after = qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE);
    g_assert_cmphex(after & MD_ONEWIRE_DONE, ==, MD_ONEWIRE_DONE);
    g_assert_cmphex(after & MD_ONEWIRE_RXDATA, ==, MD_ONEWIRE_RXDATA);

    /* The timing fields the write programmed are untouched by completion. */
    g_assert_cmphex(after & (MD_ONEWIRE_PHASE_LO | MD_ONEWIRE_PHASE_HI), ==,
                    MD_ONEWIRE_RESET);
}

/*
 * The bus carries the PIMM manufacturing-record part: a DS2505-compatible
 * responder whose ROM identity the headless bring-up reads as the remote
 * NIC. The pulse thresholds and the synthetic serial mirror the model's
 * choices;
 * the serial expression is the machine's per-node wiring.
 */
#define ONEWIRE_PULSE_RESET   0x321  /* long low: a bus reset */
#define ONEWIRE_PULSE_SHORT   8      /* a read slot, or writing a one */
#define ONEWIRE_PULSE_ZERO    60     /* writing a zero */
#define ONEWIRE_CMD_SEARCH    0xf0
#define ONEWIRE_FAMILY_DS2505 0x0b
#define ONEWIRE_FAMILY_DS2502 0x09
#define HUB_ONEWIRE_SERIAL(nasid) (0x51454d554e00ULL + (nasid))

/* The Dallas CRC-8 over the low bytes, as the public DS2505 sheet has it. */
static uint8_t onewire_crc8(uint64_t data, unsigned int bytes)
{
    uint8_t crc = 0;
    unsigned int i, bit;

    for (i = 0; i < bytes; i++) {
        crc ^= data & 0xff;
        data >>= 8;
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
        }
    }
    return crc;
}

static uint8_t onewire_crc8_bytes(const uint8_t *data, unsigned int bytes)
{
    uint8_t crc = 0;

    for (unsigned int i = 0; i < bytes; i++) {
        crc ^= data[i];
        for (unsigned int bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
        }
    }
    return crc;
}

static uint64_t onewire_expected_identity(uint64_t serial)
{
    uint64_t identity = ONEWIRE_FAMILY_DS2505 | (serial << 8);

    return identity | ((uint64_t)onewire_crc8(identity, 7) << 56);
}

static void onewire_write_byte(QTestState *qts, uint64_t hub, uint8_t byte);

/* One bit slot: program the timing, run the slot, return the sampled bit. */
static uint64_t onewire_slot(QTestState *qts, uint64_t hub,
                             unsigned int pulse)
{
    uint64_t after;

    qtest_writeq(qts, hub + MD_ONEWIRE,
                 MD_ONEWIRE_RESET | ((uint64_t)pulse << 10) |
                 (0x04ULL << 2));
    qtest_clock_step(qts, 2000);

    after = qtest_readq(qts, hub + MD_ONEWIRE);
    g_assert_cmphex(after & MD_ONEWIRE_DONE, ==, MD_ONEWIRE_DONE);
    return after & MD_ONEWIRE_RXDATA;
}

static void onewire_write_bit(QTestState *qts, uint64_t hub, unsigned int bit)
{
    onewire_slot(qts, hub, bit ? ONEWIRE_PULSE_SHORT : ONEWIRE_PULSE_ZERO);
}

/*
 * The family's search algorithm, as the firmware runs it: each round reads
 * a ROM bit, reads its complement, then writes the chosen direction back.
 */
static uint64_t onewire_search_identity(QTestState *qts, uint64_t hub)
{
    uint64_t identity = 0;
    unsigned int i;

    /* A reset slot: the part pulls the line down, the presence pulse. */
    g_assert_cmphex(onewire_slot(qts, hub, ONEWIRE_PULSE_RESET), ==, 0);

    for (i = 0; i < 8; i++) {
        onewire_write_bit(qts, hub, (ONEWIRE_CMD_SEARCH >> i) & 1);
    }

    for (i = 0; i < 64; i++) {
        uint64_t bit = onewire_slot(qts, hub, ONEWIRE_PULSE_SHORT);
        uint64_t complement = onewire_slot(qts, hub, ONEWIRE_PULSE_SHORT);

        /* One part: the complement is always the bit's inverse. */
        g_assert_cmphex(complement, ==, bit ^ 1);
        onewire_write_bit(qts, hub, bit);
        identity |= bit << i;
    }
    return identity;
}

static bool onewire_cpu_slot(QTestState *qts, unsigned int cpu,
                             unsigned int pulse)
{
    uint64_t after;

    pi_cpu_writeq(qts, cpu, MD_ONEWIRE,
                  MD_ONEWIRE_RESET | ((uint64_t)pulse << 10) |
                  (0x04ULL << 2));
    qtest_clock_step(qts, (pulse + 4) * 1000);
    after = pi_cpu_readq(qts, cpu, MD_ONEWIRE);
    g_assert_cmphex(after & MD_ONEWIRE_DONE, ==, MD_ONEWIRE_DONE);
    return after & MD_ONEWIRE_RXDATA;
}

static void onewire_cpu_write_byte(QTestState *qts, unsigned int cpu,
                                   uint8_t byte)
{
    for (unsigned int i = 0; i < 8; i++) {
        onewire_cpu_slot(qts, cpu, ((byte >> i) & 1) ?
                         ONEWIRE_PULSE_SHORT : ONEWIRE_PULSE_ZERO);
    }
}

static uint8_t onewire_cpu_read_byte(QTestState *qts, unsigned int cpu)
{
    uint8_t byte = 0;

    for (unsigned int i = 0; i < 8; i++) {
        byte |= onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_SHORT) << i;
    }
    return byte;
}

static void onewire_cpu_search_for_identity(QTestState *qts,
                                            unsigned int cpu,
                                            uint64_t identity)
{
    g_assert_false(onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_RESET));
    onewire_cpu_write_byte(qts, cpu, ONEWIRE_CMD_SEARCH);
    for (unsigned int i = 0; i < 64; i++) {
        bool bit = onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_SHORT);
        bool complement = onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_SHORT);
        bool direction = (identity >> i) & 1;

        g_assert_false(bit && complement);
        if (bit != complement) {
            g_assert_cmpint(bit, ==, direction);
        }
        onewire_cpu_slot(qts, cpu, direction ? ONEWIRE_PULSE_SHORT :
                                             ONEWIRE_PULSE_ZERO);
    }
}

/*
 * A bus reset answers with a presence pulse; a bit slot outside any
 * transaction is not driven and samples one. The pre-responder model
 * sampled one on every slot, reset included, and that absence is what
 * the firmware reported as an unreadable remote NIC.
 */
static void test_a_bus_reset_reports_presence(const void *data)
{
    hub_reset();

    g_assert_cmphex(onewire_slot(qts, HUB_LOCAL, ONEWIRE_PULSE_RESET),
                    ==, 0);
    g_assert_cmphex(onewire_slot(qts, HUB_LOCAL, ONEWIRE_PULSE_SHORT),
                    ==, MD_ONEWIRE_RXDATA);

    /* The programmed timing is untouched by running the slots. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_ONEWIRE) &
                    MD_ONEWIRE_PHASE_HI, ==, 0x31ULL << 27);
}

/* The search yields the synthetic identity, family and check byte valid. */
static void test_the_search_reads_a_valid_identity(const void *data)
{
    uint64_t identity;

    hub_reset();

    identity = onewire_search_identity(qts, HUB_LOCAL);

    g_assert_cmphex(identity & 0xff, ==, ONEWIRE_FAMILY_DS2505);
    g_assert_cmphex(identity >> 56, ==, onewire_crc8(identity, 7));
    g_assert_cmphex(identity, ==,
                    onewire_expected_identity(HUB_ONEWIRE_SERIAL(0)));
}

/* Per-unit identity: each node's part carries its own serial. */
static void test_each_hub_carries_its_own_identity(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");
    uint64_t node0, node1;

    sn0_program_nasid(qts, 1);
    node0 = onewire_search_identity(qts, HUB_BY_NODE);
    node1 = onewire_search_identity(qts, HUB_BY_NODE + NODE_STRIDE);

    g_assert_cmphex(node0, ==,
                    onewire_expected_identity(HUB_ONEWIRE_SERIAL(0)));
    g_assert_cmphex(node1, ==,
                    onewire_expected_identity(HUB_ONEWIRE_SERIAL(1)));
    g_assert_cmphex(node0, !=, node1);

    qtest_quit(qts);
}

/*
 * The memory-function reads, per the public DS2505 datasheet: an
 * unprogrammed part serves 0xff everywhere. A redirection byte of
 * 0xff means "no redirection, data valid" by the part's own spec,
 * behind correct CRC16 framing. The firmware's headless bring-up
 * failed here next: "invalid crc16 reading redirection map page 0",
 * because the selected part went silent and the frame read all-ones.
 */
#define ONEWIRE_CMD_SKIP        0xcc
#define ONEWIRE_CMD_READ_MEM    0xf0
#define ONEWIRE_CMD_READ_STATUS 0xaa
#define ONEWIRE_CMD_READ_EXT    0xa5

/* The Dallas CRC16; the part transmits its complement, low byte first. */
static uint16_t onewire_crc16(uint16_t crc, const uint8_t *data,
                              unsigned int len)
{
    unsigned int i, bit;

    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xa001 : crc >> 1;
        }
    }
    return crc;
}

static void onewire_write_byte(QTestState *qts, uint64_t hub, uint8_t byte)
{
    unsigned int i;

    for (i = 0; i < 8; i++) {
        onewire_write_bit(qts, hub, (byte >> i) & 1);
    }
}

static uint8_t onewire_read_byte(QTestState *qts, uint64_t hub)
{
    uint8_t byte = 0;
    unsigned int i;

    for (i = 0; i < 8; i++) {
        byte |= onewire_slot(qts, hub, ONEWIRE_PULSE_SHORT) << i;
    }
    return byte;
}

/* Reset, presence, and a skip: the single part is selected. */
static void onewire_select(QTestState *qts, uint64_t hub)
{
    g_assert_cmphex(onewire_slot(qts, hub, ONEWIRE_PULSE_RESET), ==, 0);
    onewire_write_byte(qts, hub, ONEWIRE_CMD_SKIP);
}

/* The received CRC16 pair must complement the locally computed one. */
static void onewire_assert_crc16(QTestState *qts, uint64_t hub, uint16_t crc)
{
    uint16_t sent = onewire_read_byte(qts, hub);

    sent |= (uint16_t)onewire_read_byte(qts, hub) << 8;
    g_assert_cmphex(sent, ==, (uint16_t)~crc);
}

/*
 * The redirection map, as the firmware reads it: a status read at
 * 0x100, an 8-byte page of 0xff, then the CRC16 of command, address
 * and data. The next page follows with a CRC16 of its data alone.
 */
static void test_a_status_read_frames_the_redirection_map(const void *data)
{
    uint8_t request[3] = { ONEWIRE_CMD_READ_STATUS, 0x00, 0x01 };
    uint8_t page[8];
    uint16_t crc;
    unsigned int i;

    hub_reset();

    onewire_select(qts, HUB_LOCAL);
    onewire_write_byte(qts, HUB_LOCAL, request[0]);
    onewire_write_byte(qts, HUB_LOCAL, request[1]);
    onewire_write_byte(qts, HUB_LOCAL, request[2]);

    for (i = 0; i < 8; i++) {
        page[i] = onewire_read_byte(qts, HUB_LOCAL);
        g_assert_cmphex(page[i], ==, 0xff);
    }
    crc = onewire_crc16(0, request, sizeof(request));
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(crc, page, sizeof(page)));

    /* The following page frames its own bytes only. */
    for (i = 0; i < 8; i++) {
        page[i] = onewire_read_byte(qts, HUB_LOCAL);
        g_assert_cmphex(page[i], ==, 0xff);
    }
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(0, page, sizeof(page)));
}

/*
 * Status memory is addressed at the data field's width, not at the top of
 * the regions the part implements. The redirection bytes end at 0x13f;
 * 0x140 through 0x7ff is unimplemented status space, and the part answers
 * it the same way it answers implemented space it has never programmed:
 * 0xff bytes in 8-byte pages, each closed by a real CRC16.
 *
 * Pinned because it is the one answer this bus's move onto the shared
 * DS2505 model changes, and nothing else here would notice: the other
 * status read sits at 0x100, inside the implemented region, so a responder
 * that fell silent past 0x13f (as this model once did)
 * passes every other test in this file. It fails here on the check pair,
 * whose two bytes are not 0xff, rather than on the data.
 */
static void test_a_status_read_past_the_redirection_bytes(const void *data)
{
    uint8_t request[3] = { ONEWIRE_CMD_READ_STATUS, 0x40, 0x01 };
    uint8_t page[8];
    uint16_t crc;
    unsigned int i;

    hub_reset();

    onewire_select(qts, HUB_LOCAL);
    onewire_write_byte(qts, HUB_LOCAL, request[0]);
    onewire_write_byte(qts, HUB_LOCAL, request[1]);
    onewire_write_byte(qts, HUB_LOCAL, request[2]);

    for (i = 0; i < 8; i++) {
        page[i] = onewire_read_byte(qts, HUB_LOCAL);
        g_assert_cmphex(page[i], ==, 0xff);
    }
    crc = onewire_crc16(0, request, sizeof(request));
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(crc, page, sizeof(page)));
}

/*
 * An extended read of page 2, past the PIMM record and never programmed:
 * the redirection byte (0xff, no redirection), its request-covering
 * CRC16, the 32-byte page of 0xff, and the page's own CRC16.
 */
static void test_an_extended_read_serves_a_blank_page(const void *data)
{
    uint8_t request[4] = { ONEWIRE_CMD_READ_EXT, 0x40, 0x00, 0 };
    uint8_t page[32];
    unsigned int i;

    hub_reset();

    onewire_select(qts, HUB_LOCAL);
    onewire_write_byte(qts, HUB_LOCAL, request[0]);
    onewire_write_byte(qts, HUB_LOCAL, request[1]);
    onewire_write_byte(qts, HUB_LOCAL, request[2]);

    request[3] = onewire_read_byte(qts, HUB_LOCAL);
    g_assert_cmphex(request[3], ==, 0xff);
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(0, request, sizeof(request)));

    for (i = 0; i < 32; i++) {
        page[i] = onewire_read_byte(qts, HUB_LOCAL);
        g_assert_cmphex(page[i], ==, 0xff);
    }
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(0, page, sizeof(page)));
}

/*
 * A plain memory read streams to the end of the data field, then
 * sixteen further slots carry the CRC16 of command, address and every
 * data byte served. Started on the last eight bytes to keep the slot
 * count small.
 */
static void test_a_memory_read_ends_with_its_crc(const void *data)
{
    uint8_t request[3] = { ONEWIRE_CMD_READ_MEM, 0xf8, 0x07 };
    uint8_t tail[8];
    uint16_t crc;
    unsigned int i;

    hub_reset();

    onewire_select(qts, HUB_LOCAL);
    onewire_write_byte(qts, HUB_LOCAL, request[0]);
    onewire_write_byte(qts, HUB_LOCAL, request[1]);
    onewire_write_byte(qts, HUB_LOCAL, request[2]);

    for (i = 0; i < 8; i++) {
        tail[i] = onewire_read_byte(qts, HUB_LOCAL);
        g_assert_cmphex(tail[i], ==, 0xff);
    }
    crc = onewire_crc16(0, request, sizeof(request));
    onewire_assert_crc16(qts, HUB_LOCAL,
                         onewire_crc16(crc, tail, sizeof(tail)));

    /* Past the CRC the part has left the bus and the line reads one. */
    g_assert_cmphex(onewire_read_byte(qts, HUB_LOCAL), ==, 0xff);
}

/*
 * The board record a node's Hub part holds, built here from the record
 * layout rather than by the model's own routine: format byte 0x01,
 * the barcode, the part split around page 0's check value, the revision,
 * group, capability and variety left 0xff as every real record has them,
 * the name, and each page's complemented CRC16.
 */
static void node_board_record(uint8_t record[64], const char *barcode,
                              const char *part, const char *revision,
                              const char *name)
{
    memset(record, ' ', 64);
    record[0] = 0x01;
    memcpy(&record[1], barcode, strlen(barcode));
    memcpy(&record[21], part, 9);
    memcpy(&record[35], part + 9, 3);
    memcpy(&record[38], revision, strlen(revision));
    memset(&record[42], 0xff, 6);
    memcpy(&record[48], name, strlen(name));
    for (unsigned int page = 0; page < 2; page++) {
        uint16_t crc = ~onewire_crc16(0, &record[page * 32], 30);

        record[page * 32 + 30] = crc;
        record[page * 32 + 31] = crc >> 8;
    }
}

static void assert_pimm_record(QTestState *qts, uint64_t hub,
                               const uint8_t expected[64])
{
    uint8_t actual[64];

    onewire_select(qts, hub);
    onewire_write_byte(qts, hub, ONEWIRE_CMD_READ_MEM);
    onewire_write_byte(qts, hub, 0);
    onewire_write_byte(qts, hub, 0);
    for (unsigned int i = 0; i < sizeof(actual); i++) {
        actual[i] = onewire_read_byte(qts, hub);
    }
    g_assert_cmpmem(actual, sizeof(actual), expected, 64);
    g_assert_cmphex(onewire_crc16(0, actual, 32), ==, 0xb001);
    g_assert_cmphex(onewire_crc16(0, &actual[32], 32), ==, 0xb001);
}

/*
 * An Origin 200's Hub part holds the fitted PIMM's record, so IRIX has
 * page data to print. A one-processor module and a two-processor module
 * are different parts.
 */
static void test_origin200_hub_holds_the_pimm_record(const void *data)
{
    uint8_t expected[64];
    QTestState *smp2;

    node_board_record(expected, "EMUU00", "013-1895-001", "C",
                      "PIMM_1XT5_1MB");
    hub_reset();
    assert_pimm_record(qts, HUB_LOCAL, expected);

    node_board_record(expected, "EMUU00", "013-1896-001", "D",
                      "PIMM_2XT5_1MB");
    smp2 = qtest_init("-M origin200 -smp 2");
    assert_pimm_record(smp2, HUB_LOCAL, expected);
    qtest_quit(smp2);
}

/* Each module of a dual-module Origin 200 carries its own PIMM's record. */
static void test_dual_origin200_pimm_records_are_per_node(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M -smp 4");
    uint8_t expected[64];

    sn0_program_nasid(qts, 1);
    node_board_record(expected, "EMUU00", "013-1896-001", "D",
                      "PIMM_2XT5_1MB");
    assert_pimm_record(qts, HUB_BY_NODE, expected);
    node_board_record(expected, "EMUU01", "013-1896-001", "D",
                      "PIMM_2XT5_1MB");
    assert_pimm_record(qts, HUB_BY_NODE + NODE_STRIDE, expected);

    qtest_quit(qts);
}

static void test_reset_values(const void *data)
{
    hub_reset();

    /* An unprogrammed Hub claims every memory region exists. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_REGION_PRESENT), ==,
                    ~0ULL);

    /* The cached alias resets to its largest size code. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CALIAS_SIZE), ==, 15);

    /* Nothing is pending before anything is wired up. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==, 0);
}

static void test_network_ageing_controls(const void *data)
{
    unsigned int i;

    hub_reset();

    for (i = 0; i < NI_AGEING_COUNT; i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_AGEING_BASE +
                                    i * NI_AGEING_STRIDE), ==, 0);
    }

    qtest_writeq(qts, HUB_LOCAL + NI_AGEING_BASE, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_AGEING_BASE), ==,
                    NI_AGEING_MASK);
    for (i = 1; i < NI_AGEING_COUNT; i++) {
        qtest_writeq(qts, HUB_LOCAL + NI_AGEING_BASE +
                     i * NI_AGEING_STRIDE, i);
    }
    for (i = 1; i < NI_AGEING_COUNT; i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_AGEING_BASE +
                                    i * NI_AGEING_STRIDE), ==, i);
    }

    qtest_system_reset(qts);
    for (i = 0; i < NI_AGEING_COUNT; i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_AGEING_BASE +
                                    i * NI_AGEING_STRIDE), ==, 0);
    }
}

/*
 * Graphics flow control: ten processor-interface registers and the two
 * node-widget map words. A register write stores the masked value and a
 * read returns it; only a processor's store into an enabled page, or a
 * head's return, moves a credit counter.
 */
static void test_graphics_flow_control_registers_round_trip(const void *data)
{
    hub_reset();

    /* The page register keeps its enable and bits 39:17, nothing else. */
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_A, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_A), ==,
                    0x0123456789abcdefULL & PI_GFX_PAGE_MASK);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_B, 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_B), ==,
                    0xfedcba9876543210ULL & PI_GFX_PAGE_MASK);

    /* Credit and bias, twelve bits each, A and B independent. */
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_A, 0x065);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_B, 0x0ab);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_A, 0x044);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_B, 0x0cd);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A), ==, 0x065);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_B), ==, 0x0ab);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_A), ==, 0x044);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_B), ==, 0x0cd);

    /* Interrupt counter and compare, twenty-six bits each. */
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A, 0x1234567);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_B, 0x2345678);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A, 0x3456789);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_B, 0x0abcdef);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A), ==,
                    0x1234567 & PI_GFX_INT_COUNT_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_B), ==,
                    0x2345678 & PI_GFX_INT_COUNT_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A), ==,
                    0x3456789 & PI_GFX_INT_COMPARE_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_B), ==,
                    0x0abcdef & PI_GFX_INT_COMPARE_MASK);

    /* The two II node/widget routing words, independent of each other. */
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_0, 0x123456);
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_1, 0x1fffff);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_0), ==,
                    0x123456 & IO_GFX_INIT_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_1), ==,
                    0x1fffff & IO_GFX_INIT_MASK);

    /* All twelve reset to zero. */
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_B), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_B), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_B), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_B), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A), ==,
                    0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_B), ==,
                    0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_1), ==, 0);
}

/* A value wider than a register's own field reads back masked to it. */
static void test_graphics_flow_control_registers_mask_wide_writes(
    const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A), ==,
                    PI_GFX_CREDIT_MASK);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_A), ==,
                    PI_GFX_BIAS_MASK);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A), ==,
                    PI_GFX_INT_COUNT_MASK);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A), ==,
                    PI_GFX_INT_COMPARE_MASK);
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_0, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_0), ==,
                    IO_GFX_INIT_MASK);

    /* The page register keeps its enable and its page address, 40:17. */
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_A), ==,
                    PI_GFX_PAGE_MASK);
}

/*
 * Seed bias at zero, write the credit value, program the page and II
 * routing word, then raise bias to the value the MGRAS kernel driver's
 * resume routine compares against. Other writes leave the counter
 * unchanged, so the driver's "credit >= bias" check succeeds without the
 * model inventing a value.
 */
static void test_graphics_flow_control_replays_the_attach_sequence(
    const void *data)
{
    uint64_t page = 0x0000000012340000ULL;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_A, 0x65);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_A, page | PI_GFX_PAGE_ENABLE);
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_0, 0x100001);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_A, 0x44);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A), ==, 0x65);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_A), ==, 0x44);
    g_assert_true(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A) >=
                 qtest_readq(qts, HUB_LOCAL + PI_GFX_BIAS_A));
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_A), ==,
                    page | PI_GFX_PAGE_ENABLE);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_GFX_INIT_0), ==, 0x100001);
}

/*
 * The new block shares its address range with nothing else this device
 * answers; writing every one of the twelve registers must not disturb an
 * unrelated PI register that already has its own qtest coverage, and vice
 * versa.
 */
static void test_graphics_flow_control_does_not_disturb_rt_compare(
    const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 0x123456789abcdULL);

    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_PAGE_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_CREDIT_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_BIAS_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COUNT_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_GFX_INT_COMPARE_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_0, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + IO_GFX_INIT_1, ~0ULL);

    /* Untouched by any of the twelve graphics writes. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_COMPARE_A), ==,
                    0x123456789abcdULL);

    /* And the other direction: the RT compare write left the block alone. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_PAGE_A), ==,
                    PI_GFX_PAGE_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_GFX_CREDIT_A), ==,
                    PI_GFX_CREDIT_MASK);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, 0);
}

static void test_writes_the_guest_makes(const void *data)
{
    const uint64_t masks[] = {
        PI_INT_MASK0_A, PI_INT_MASK1_A, PI_INT_MASK0_B, PI_INT_MASK1_B,
    };
    unsigned i;

    hub_reset();

    /* The masks store what is written; the IRIX table's read-only is
     * wrong. */
    for (i = 0; i < ARRAY_SIZE(masks); i++) {
        qtest_writeq(qts, HUB_LOCAL + masks[i], 0);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + masks[i]), ==, 0);

        qtest_writeq(qts, HUB_LOCAL + masks[i], 0x0123456789abcdefULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + masks[i]), ==,
                        0x0123456789abcdefULL);
    }

    /* A guest writes all ones here, and zero to the alias size. */
    qtest_writeq(qts, HUB_LOCAL + PI_REGION_PRESENT, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_REGION_PRESENT), ==,
                    ~0ULL);

    qtest_writeq(qts, HUB_LOCAL + PI_CALIAS_SIZE, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CALIAS_SIZE), ==, 0);
}

static void test_the_error_spool_registers_hold_a_masked_value(
    const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    /* Zeroed at construction; the machine's own reset does not touch them. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_B), ==, 0);

    /* Bits 31:3 only. */
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_SPOOL_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_A), ==,
                    PI_ERR_SPOOL_MASK);

    /* A realistic marker, already aligned, round-trips exactly. */
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_SPOOL_B, 0xdeadbee0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_B), ==,
                    0xdeadbee0ULL);

    qtest_quit(qts);
}

static void test_pi_error_register_shell(const void *data)
{
    static const uint64_t status[] = {
        PI_ERR_STATUS0_A, PI_ERR_STATUS0_CLR_A,
        PI_ERR_STATUS1_A, PI_ERR_STATUS1_CLR_A,
        PI_ERR_STATUS0_B, PI_ERR_STATUS0_CLR_B,
        PI_ERR_STATUS1_B, PI_ERR_STATUS1_CLR_B,
    };
    unsigned int i;

    hub_reset();

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_PENDING), ==, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_PENDING, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_PENDING), ==, 0);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_B), ==, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_MASK_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_MASK_B, 0x0123456ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_A), ==,
                    PI_ERR_MASK);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_B), ==,
                    0x0123456ULL);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_SIZE), ==, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_SPOOL_SIZE, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_SIZE), ==,
                    PI_ERR_SPOOL_SIZE_MASK);

    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_MASK_B), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_SIZE), ==, 0);

    for (i = 0; i < ARRAY_SIZE(status); i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + status[i]), ==, 0);
    }
}

/* Nothing times out here: both read zero and a write has nothing to clear. */
static void test_pi_timedout_buffers(const void *data)
{
    static const uint64_t regs[] = {
        PI_TIMEDOUT_BUF_A, PI_TIMEDOUT_BUF_B,
    };
    size_t i;

    hub_reset();

    for (i = 0; i < ARRAY_SIZE(regs); i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + regs[i]), ==, 0);
        qtest_writeq(qts, HUB_LOCAL + regs[i], ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + regs[i]), ==, 0);
    }
}

/* Nothing in flight: all zero; the deallocation polls need the bit clear. */
static void test_io_queue_registers(const void *data)
{
    static const uint64_t regs[] = {
        IO_PIO_DEALLOC, IO_CRB_DEALLOC, IO_IOQ_FIFO_DEPTH,
        IO_CRB_MGMT, IO_CRB_CONTROL,
    };
    size_t i;

    hub_reset();

    for (i = 0; i < ARRAY_SIZE(regs); i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + regs[i]), ==, 0);
        qtest_writeq(qts, HUB_LOCAL + regs[i], ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + regs[i]), ==, 0);
    }
}

static void build_cpu_enable_heartbeat_image(SN0Image *p)
{
    const unsigned int entry = 0x800;
    unsigned int branch;
    unsigned int loop;

    branch = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, branch, entry);
    for (unsigned int vector = SN0_VEC_TLB_REFILL;
         vector <= SN0_VEC_GENERAL; vector += 0x80) {
        p->pos = vector;
        sn0_emit_park(p);
    }

    p->pos = entry;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_cpu_number(p, SN0_R_S1);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(SN0_USER_MAILBOX));
    sn0_emit_sll(p, SN0_R_T0, SN0_R_S1, 3);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_T0);

    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T0, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T0, 0);
    branch = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
}

static uint64_t cpu_heartbeat(QTestState *qts, unsigned int cpu)
{
    return qtest_readq(qts, SN0_USER_MAILBOX + 8 * cpu);
}

static uint64_t wait_for_cpu_heartbeat(QTestState *qts, unsigned int cpu,
                                       uint64_t previous)
{
    uint64_t heartbeat;
    SgiWait w;

    sgi_wait_start(&w, "CPU %u heartbeat", cpu);
    do {
        heartbeat = cpu_heartbeat(qts, cpu);
        if (heartbeat != previous) {
            return heartbeat;
        }
    } while (sgi_wait_continue(&w, 1000));

    return heartbeat;
}

static void fence_cpu(QTestState *qts, unsigned int cpu)
{
    qtest_qmp_assert_success(qts,
        "{ 'execute': 'x-query-mips-tlb', 'arguments': "
        "{ 'cpu-index': %u } }", cpu);
}

static void assert_cpu_stopped_while_peer_advances(QTestState *qts,
                                                   unsigned int stopped_cpu,
                                                   unsigned int running_cpu)
{
    uint64_t stopped;
    uint64_t running = cpu_heartbeat(qts, running_cpu);

    fence_cpu(qts, stopped_cpu);
    stopped = cpu_heartbeat(qts, stopped_cpu);
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, running_cpu, running), !=,
                    running);
    g_assert_cmphex(cpu_heartbeat(qts, stopped_cpu), ==, stopped);
}

/*
 * The heartbeat of the one processor on 'node' (one per node, so its
 * index is the node's), read through that
 * processor's own view: before firmware numbers the nodes, each Hub
 * answers to node number zero itself, so the word is in its own node.
 */
static uint64_t node_heartbeat(QTestState *qts, unsigned int node)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, node, SN0_USER_MAILBOX, bytes,
                                    sizeof(bytes)));
    return ldq_be_p(bytes);
}

static uint64_t wait_for_node_heartbeat(QTestState *qts, unsigned int node,
                                        uint64_t previous)
{
    uint64_t heartbeat;
    SgiWait w;

    sgi_wait_start(&w, "node %u heartbeat", node);
    do {
        heartbeat = node_heartbeat(qts, node);
        if (heartbeat != previous) {
            return heartbeat;
        }
    } while (sgi_wait_continue(&w, 1000));

    return heartbeat;
}

/*
 * A Hub with one processor has no processor B, and its processor B enable
 * reaches no processor: with one processor on each of two nodes, node 0's
 * PROM disabling its absent B must leave node 1's processor running. The
 * Hub once took its slice B for the vCPU after its own, which on this
 * population is node 1's processor A, and halted it, so the stock PROM's
 * discovery waited out every round for a peer that never answered.
 */
static void test_an_absent_processor_enable_reaches_no_processor(
    const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;
    uint64_t running;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_cpu_enable_heartbeat_image(image);
    path = sn0_image_write(image, "sn0-hub-absent-slice");
    qts = qtest_initf(
        "-M origin2000,topology=origin2000-deskside,nodes=2,population=1:1 "
        "-smp 2 -m 128M -bios %s -accel tcg,thread=multi -S -no-shutdown",
        path);
    unlink(path);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_node_heartbeat(qts, 0, 0), !=, 0);
    g_assert_cmphex(wait_for_node_heartbeat(qts, 1, 0), !=, 0);

    qtest_writeq(qts, HUB_BY_NODE + PI_CPU_ENABLE_B, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + PI_CPU_ENABLE_B), ==, 0);
    fence_cpu(qts, 1);
    running = node_heartbeat(qts, 1);
    g_assert_cmphex(wait_for_node_heartbeat(qts, 1, running), !=, running);
    running = node_heartbeat(qts, 0);
    g_assert_cmphex(wait_for_node_heartbeat(qts, 0, running), !=, running);
    qtest_quit(qts);
}

static void test_cpu_enable_registers_control_matching_processors(
    const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;
    uint64_t stopped;
    uint64_t running;
    uint64_t reset_heartbeat[2];

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_cpu_enable_heartbeat_image(image);
    path = sn0_image_write(image, "sn0-hub-cpu-enable");
    qts = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown", path);
    unlink(path);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_A), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 1);

    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_A), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 1);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 0, 0), !=, 0);
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 1, 0), !=, 0);

    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 0);
    running = wait_for_cpu_heartbeat(qts, 1, cpu_heartbeat(qts, 1));
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 1, running), !=, running);
    assert_cpu_stopped_while_peer_advances(qts, 0, 1);
    stopped = cpu_heartbeat(qts, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 1);

    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_B, 0);
    running = wait_for_cpu_heartbeat(qts, 0, stopped);
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 0, running), !=, running);
    assert_cpu_stopped_while_peer_advances(qts, 1, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_A), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + IO_SCRATCH_0, ~0ULL);
    reset_heartbeat[0] = cpu_heartbeat(qts, 0);
    reset_heartbeat[1] = cpu_heartbeat(qts, 1);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_A), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_0), ==, 0);
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 0, reset_heartbeat[0]), !=,
                    reset_heartbeat[0]);
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 1, reset_heartbeat[1]), !=,
                    reset_heartbeat[1]);

    qtest_quit(qts);
}

/*
 * loadvm resets the machine before it loads the saved state, and that reset
 * halts and then releases every processor. If either step is still queued
 * when loading finishes, it runs afterwards and overwrites the halted state
 * the snapshot restored, so a processor the guest had disabled starts
 * running again with its cpu-enable register still reading 0.
 */
static void test_loadvm_keeps_a_disabled_processor_halted(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    g_autofree gchar *dir = NULL;
    g_autofree gchar *qcow2 = NULL;
    GError *err = NULL;
    QTestState *qts;
    uint64_t stopped;
    uint64_t start;
    uint64_t now;
    SgiWait w;
    char *ret;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    if (!have_qemu_img()) {
        g_test_skip("QTEST_QEMU_IMG not set; cannot create snapshot storage");
        return;
    }

    dir = g_dir_make_tmp("sn0-hub-loadvm-XXXXXX", &err);
    g_assert_no_error(err);
    qcow2 = g_strdup_printf("%s/state.qcow2", dir);
    g_assert(mkimg(qcow2, "qcow2", 128));

    build_cpu_enable_heartbeat_image(image);
    path = sn0_image_write(image, "sn0-hub-loadvm");
    qts = qtest_initf(
        "-M origin200 -smp 2 -bios %s -accel tcg,thread=multi -S "
        "-no-shutdown -drive file=%s,format=qcow2,if=none", path, qcow2);
    unlink(path);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_cpu_heartbeat(qts, 1, 0), !=, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_B, 0);
    assert_cpu_stopped_while_peer_advances(qts, 1, 0);

    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    ret = qtest_hmp(qts, "savevm disabled");
    g_assert_cmpstr(ret, ==, "");
    g_free(ret);
    ret = qtest_hmp(qts, "loadvm disabled");
    g_assert_cmpstr(ret, ==, "");
    g_free(ret);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CPU_ENABLE_B), ==, 0);
    stopped = cpu_heartbeat(qts, 1);
    start = cpu_heartbeat(qts, 0);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");

    /*
     * Give a released processor ample time to show itself: the running one
     * has to complete a million loop passes, however long the host takes.
     */
    sgi_wait_start(&w, "CPU 0 to complete a million passes");
    while ((now = cpu_heartbeat(qts, 0)) - start < 1000000) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmphex(now, !=, start);
    g_assert_cmphex(cpu_heartbeat(qts, 1), ==, stopped);

    qtest_quit(qts);
    unlink(qcow2);
    rmdir(dir);
}

/* The Hub register window as the processors reach it, uncached. */
#define SN0_HUB_LOCAL_BASE      0x9200000001000000ULL
#define RENDEZVOUS_VALUE        0x24
#define RENDEZVOUS_SEEN         1
#define RENDEZVOUS_MISSED       2

/*
 * The first processor signals completion with an I/O scratch bit, then
 * raises interrupt 113 through interrupt modify, in PROM order.
 */
#define RENDEZVOUS_ALIVE        0x800000
#define RENDEZVOUS_ALIVE_IRQ    113
#define SN0_HUB_IO_BASE         (SN0_HUB_LOCAL_BASE + 0x400000)

/* Publish the alive bit and raise interrupt 113; S0 addresses the I/O
 * block. */
static void emit_first_processor_alive(SN0Image *p)
{
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_ALIVE);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T2, IO_SCRATCH_0 & 0xffff);
    sn0_emit_li(p, SN0_R_T2, INT_MODIFY_SET | RENDEZVOUS_ALIVE_IRQ);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T2, PI_INT_MODIFY);
}

/*
 * Both processors run the comparator rendezvous the stock PROM uses, with
 * the counter interrupts off: each posts the same value to its own
 * comparator and reads the other's. Slice A posts first and reaches its
 * poll late, after a delay loop of a few million instructions; slice B
 * waits for A's post, posts its own, reads the match and withdraws at once.
 * A, once it sees B's post, gives its alive signal before withdrawing.
 * Each processor then records in its mailbox word whether it saw the other.
 * B's read of the match ends its translation block with the branch that
 * follows, as the PROM's does, so the withdrawal is always a later block.
 */
static void build_comparator_rendezvous_image(SN0Image *p)
{
    const unsigned int entry = 0x800;
    unsigned int branch;
    unsigned int to_b;
    unsigned int loop;
    unsigned int seen;

    branch = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, branch, entry);
    for (unsigned int vector = SN0_VEC_TLB_REFILL;
         vector <= SN0_VEC_GENERAL; vector += 0x80) {
        p->pos = vector;
        sn0_emit_park(p);
    }

    p->pos = entry;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_cpu_number(p, SN0_R_S1);
    sn0_emit_li64(p, SN0_R_K0, SN0_HUB_LOCAL_BASE);
    sn0_emit_li64(p, SN0_R_S0, SN0_HUB_IO_BASE);
    sn0_emit_li(p, SN0_R_K1, SN0_KSEG1(SN0_USER_MAILBOX));
    sn0_emit_li(p, SN0_R_T1, RENDEZVOUS_VALUE);
    to_b = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);

    /* Slice A: post, delay, then poll B's comparator a bounded time. */
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    sn0_emit_li(p, SN0_R_T0, 0x00400000);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 0xffff);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T0, 100000);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    seen = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 0xffff);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_MISSED);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    sn0_emit_park(p);
    sn0_patch_branch(p, seen, p->pos);
    emit_first_processor_alive(p);
    /*
     * Withdraw before announcing, the order slice B below already uses.
     * The test reads this comparator as soon as the mailbox says the
     * rendezvous happened, so announcing first leaves a window of one
     * store in which a busy host lets that read land on the value this
     * processor has not withdrawn yet.
     */
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_ZERO, PI_RT_COMPARE_A);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_SEEN);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    sn0_emit_park(p);
    sn0_emit_nop(p);

    /* Slice B: wait for A's post, post the match, read it and withdraw. */
    sn0_patch_branch(p, to_b, p->pos);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    seen = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_T1);
    sn0_emit_park(p);
    sn0_patch_branch(p, seen, p->pos);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_ZERO, PI_RT_COMPARE_B);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_SEEN);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 8);
    sn0_emit_park(p);
}

static uint64_t wait_for_rendezvous_result(QTestState *qts, unsigned int cpu)
{
    uint64_t result;
    SgiWait w;

    sgi_wait_start(&w, "CPU %u rendezvous result", cpu);
    do {
        result = cpu_heartbeat(qts, cpu);
        if (result) {
            break;
        }
    } while (sgi_wait_continue(&w, 1000));

    return result;
}

/*
 * A processor that reads its own posted value in the other comparator is
 * held until the other processor has read its post back, so a partner
 * whose host thread arrives late at its poll still sees the match. Under
 * multi-threaded TCG the hold is the whole difference: without it slice B
 * withdraws while A is still delaying, and A's bounded poll misses.
 */
static void test_a_matched_comparator_post_waits_for_its_partner(
    const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_comparator_rendezvous_image(image);
    path = sn0_image_write(image, "sn0-hub-rt-rendezvous");
    qts = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown", path);
    unlink(path);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 1), ==, RENDEZVOUS_SEEN);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, RENDEZVOUS_SEEN);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_COMPARE_A), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_COMPARE_B), ==, 0);

    qtest_quit(qts);
}

static void test_md_indicator_registers(const void *data)
{
    /*
     * Meaningless values on purpose: a real code in the suite log would
     * corrupt every search for that code.
     */
    QTestState *qts = qtest_init("-M origin200,debug-leds=off");

    /* Write-only: the write is accepted and nothing is stored. */
    qtest_writeq(qts, HUB_LOCAL + MD_INDICATOR_0, 0xff);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_INDICATOR_0), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + MD_INDICATOR_1, 0xfe);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_INDICATOR_1), ==, 0);

    qtest_quit(qts);
}

/* The decoded line arrives with no -d or -trace; -D cannot arm the event. */
static void test_md_indicator_shown_by_default(const void *data)
{
    g_autofree char *log = g_strdup_printf("%s/sn0-led-XXXXXX.log", g_get_tmp_dir());
    g_autofree char *found = NULL;
    g_autoptr(GError) err = NULL;
    QTestState *qts;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    qts = qtest_initf("-M origin2000 -D %s", log);
    qtest_writeq(qts, HUB_LOCAL + MD_INDICATOR_0, 0x01);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &found, NULL, &err));
    g_assert_no_error(err);

    /* The decoded text, not merely the code. */
    g_assert_nonnull(strstr(found, "sgi_hub_led CPU 0: 0x01 "
                                   "(progress: initializing the CPU)"));

    g_assert_cmpint(g_unlink(log), ==, 0);
}

static void test_sn00_indicator_shown(const void *data)
{
    g_autofree char *log = g_strdup_printf("%s/sn0-sn00-led-XXXXXX.log",
                                           g_get_tmp_dir());
    g_autofree char *found = NULL;
    g_autoptr(GError) err = NULL;
    QTestState *qts;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    qts = qtest_initf("-M origin200,debug-leds=on -D %s", log);
    qtest_writeq(qts, HUB_LOCAL + MD_SN00_INDICATOR_0, 0x01);
    qtest_writeq(qts, HUB_LOCAL + MD_SN00_INDICATOR_1, 0x02);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_SN00_INDICATOR_0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_SN00_INDICATOR_1), ==, 0);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &found, NULL, &err));
    g_assert_no_error(err);
    g_assert_nonnull(strstr(found, "sgi_hub_led CPU 0: 0x01 "
                                   "(progress: initializing the CPU)"));
    g_assert_nonnull(strstr(found,
                            "sgi_hub_led CPU 1: 0x02 "
                            "(progress: testing the floating-point unit)"));

    g_assert_cmpint(g_unlink(log), ==, 0);
}

/* ... and stays silent when told to be, as an Origin 200 is by default. */
static void test_md_indicator_suppressed(const void *data)
{
    g_autofree char *log = g_strdup_printf("%s/sn0-led-off-XXXXXX.log", g_get_tmp_dir());
    g_autofree char *found = NULL;
    QTestState *qts;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    qts = qtest_initf("-M %s -D %s", (const char *)data, log);
    qtest_writeq(qts, HUB_LOCAL + MD_INDICATOR_0, 0x01);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_null(strstr(found, "sgi_hub_led"));

    g_assert_cmpint(g_unlink(log), ==, 0);
}

static char *trace_file_create(void)
{
    char *path = NULL;
    int fd = g_file_open_tmp("sn0-hub-trace-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    return path;
}

/* The run's records, one per element; the file is removed. */
static char **trace_file_take(const char *path)
{
    g_autofree char *text = NULL;

    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    g_assert_cmpint(g_unlink(path), ==, 0);
    return g_strsplit(text, "\n", -1);
}

/* How many of @event's records contain @fields. */
static unsigned int trace_count(char **records, const char *event,
                                const char *fields)
{
    size_t len = strlen(event);
    unsigned int count = 0;

    for (; *records; records++) {
        if (!strncmp(*records, event, len) && (*records)[len] == ' ' &&
            strstr(*records, fields)) {
            count++;
        }
    }
    return count;
}

/* The index of @event's first record from @from containing @fields, or -1. */
static int trace_find(char **records, int from, const char *event,
                      const char *fields)
{
    size_t len = strlen(event);
    int i;

    for (i = 0; records[i]; i++) {
        if (i >= from && !strncmp(records[i], event, len) &&
            records[i][len] == ' ' && strstr(records[i], fields)) {
            return i;
        }
    }
    return -1;
}

/*
 * The common start of the handshake images below: kernel mode, the
 * processor's slice in S1, the Hub's local block in K0 and its I/O block
 * in S0, the mailbox in K1 and the rendezvous value in T1. Slice A's code
 * follows; the branch returned sends slice B to code the caller patches in.
 *
 * Mailbox words, by offset: 0 slice A's result, 8 slice B's result, 16 a
 * marker, 24 slice B's done flag, 32 a go word the test writes, 40 a
 * generation, 48 and 56 counts kept across a reset.
 *
 * In these images, running from the boot ROM, a hold starts before the
 * held processor's next instruction (measured, not assumed), so nothing
 * a processor writes after the access that holds it can tell the other
 * processor to go on. The tests sequence the two slices from outside
 * instead: they wait until the access is due, allow a few hundred
 * milliseconds (far longer than one instruction) and then write the go
 * word.
 */
static unsigned int emit_handshake_start(SN0Image *p)
{
    const unsigned int entry = 0x800;
    unsigned int branch;

    branch = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, branch, entry);
    for (unsigned int vector = SN0_VEC_TLB_REFILL;
         vector <= SN0_VEC_GENERAL; vector += 0x80) {
        p->pos = vector;
        sn0_emit_park(p);
    }

    p->pos = entry;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_cpu_number(p, SN0_R_S1);
    sn0_emit_li64(p, SN0_R_K0, SN0_HUB_LOCAL_BASE);
    sn0_emit_li64(p, SN0_R_S0, SN0_HUB_IO_BASE);
    sn0_emit_li(p, SN0_R_K1, SN0_KSEG1(SN0_USER_MAILBOX));
    sn0_emit_li(p, SN0_R_T1, RENDEZVOUS_VALUE);
    return sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_S1, SN0_R_ZERO);
}

/* End the translation block after an access the model may hold at. */
static void emit_block_end(SN0Image *p)
{
    unsigned int branch = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_ZERO,
                                          SN0_R_ZERO);

    sn0_patch_branch(p, branch, p->pos);
}

/* Park with a nop in the delay slot, not the first word of what follows. */
static void emit_handshake_park(SN0Image *p)
{
    sn0_emit_park(p);
    sn0_emit_nop(p);
}

/*
 * Slice B's side: wait for A's post, post and read A's comparator back
 * for the match. In a later block, read the I/O scratch register and record
 * the value in word 8 and 1 in word 24.
 */
static void emit_second_processor_match(SN0Image *p)
{
    unsigned int loop = p->pos;
    unsigned int branch;

    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    emit_block_end(p);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T2, IO_SCRATCH_0 & 0xffff);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 8);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 24);
}

/* Wait until the go word is non-zero; clobbers T2. */
static void emit_wait_for_go(SN0Image *p)
{
    unsigned int loop = p->pos;
    unsigned int branch;

    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_T2, 32);
    branch = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
}

/*
 * Poll a register from outside until it holds a value; 30 s at most. The
 * wait is on the wall clock because what it waits for is the guest's own
 * processors executing, which no amount of stepping the virtual clock
 * makes happen any sooner.
 */
static void wait_for_register(QTestState *qts, uint64_t addr, uint64_t value)
{
    uint64_t seen;
    SgiWait w;

    sgi_wait_start(&w, "0x%" PRIx64 " to hold 0x%" PRIx64, addr, value);
    while ((seen = qtest_readq(qts, addr)) != value) {
        if (!sgi_wait_continue(&w, 1000)) {
            g_test_message("0x%" PRIx64 " held 0x%" PRIx64, addr, seen);
            g_assert_not_reached();
        }
    }
}

static unsigned int trace_file_count(const char *path, const char *event,
                                     const char *fields)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) records = NULL;

    if (!g_file_get_contents(path, &text, NULL, NULL)) {
        return 0;
    }
    records = g_strsplit(text, "\n", -1);
    return trace_count(records, event, fields);
}

static void wait_for_trace(const char *path, const char *event,
                           const char *fields, unsigned int target)
{
    SgiWait w;

    sgi_wait_start(&w, "trace %s %s (%u)", event, fields, target);
    while (trace_file_count(path, event, fields) < target) {
        g_assert_true(sgi_wait_continue(&w, 1000));
    }
}

static QTestState *handshake_start(const SN0Image *image, const char *stem,
                                   const char *thread, const char *trace)
{
    g_autofree char *image_path = sn0_image_write(image, stem);
    QTestState *qts = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=%s -S -no-shutdown "
        "-trace enable=sgi_hub_rt_hold*,file=%s", image_path, thread, trace);

    unlink(image_path);
    return qts;
}

static uint64_t trace_hold_id(char **records, int hold)
{
    uint64_t id = 0;

    g_assert_cmpint(hold, >=, 0);
    g_assert_nonnull(strstr(records[hold], " id "));
    g_assert_cmpint(sscanf(strstr(records[hold], " id "), " id %" SCNu64,
                           &id), ==, 1);
    return id;
}

/*
 * Slice B posts and parks. Slice A waits for that post, posts the same
 * value and reads B's comparator back. It gets a match, then records what it
 * read once its block has ended. Nothing in this image answers a hold.
 */
static void build_first_match_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop = p->pos;
    unsigned int branch;

    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    emit_block_end(p);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    emit_handshake_park(p);
}

/*
 * Slice A posts and polls B's comparator a bounded number of times. Slice B
 * stays off the Hub until the test writes the go word, then posts.
 */
static void build_quiet_partner_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop;
    unsigned int branch;
    unsigned int seen;

    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    sn0_emit_li(p, SN0_R_T0, 100000);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    seen = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 0xffff);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_MISSED);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);
    sn0_patch_branch(p, seen, p->pos);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_SEEN);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    emit_wait_for_go(p);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    emit_handshake_park(p);
}

/*
 * A partner that makes no Hub access is a partner whose host thread is not
 * running, however long that lasts, so the poller stays held until it posts.
 */
static void test_a_hold_outlasts_a_partner_off_the_hub(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_quiet_partner_image(image);
    qts = handshake_start(image, "sn0-hub-rt-quiet-partner", "multi", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    /* Wait until the hold enters and crosses a recheck tick without timing out. */
    wait_for_trace(path, "sgi_hub_rt_hold_wake", " then waiting", 1);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, RENDEZVOUS_SEEN);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 0 post hold: "), ==, 1);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_end",
                                 " timed out "), ==, 0);
}

/*
 * The first processor to find the match is the one that publishes what its
 * partner waits for, so its match read parks nobody.
 */
static void test_first_processor_match_read_is_not_parked(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_first_match_image(image);
    qts = handshake_start(image, "sn0-hub-rt-first-match", "multi", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, RENDEZVOUS_VALUE);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold", "cpu "), ==, 0);
}

/*
 * Slice B posts first. Slice A waits for that post, posts, reads B's
 * comparator back, gives its alive signal, marks word 16 and takes its post
 * back before B reads that post. That write is what the model holds, so A
 * sets word 0 only once the hold is over. With partner_reads, B waits for
 * the go word, then polls A's comparator and records in word 8 whether it
 * found the post; without, B never reads it.
 */
static void build_withdraw_image(SN0Image *p, bool partner_reads)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop = p->pos;
    unsigned int branch;
    unsigned int seen;

    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    emit_first_processor_alive(p);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T1, 16);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_ZERO, PI_RT_COMPARE_A);
    emit_block_end(p);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    if (!partner_reads) {
        emit_handshake_park(p);
        return;
    }
    emit_wait_for_go(p);
    sn0_emit_li(p, SN0_R_T0, 100000);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    seen = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 0xffff);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_MISSED);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 8);
    emit_handshake_park(p);
    sn0_patch_branch(p, seen, p->pos);
    sn0_emit_li(p, SN0_R_T2, RENDEZVOUS_SEEN);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 8);
    emit_handshake_park(p);
}

/*
 * Slice A takes its post back before slice B has read it, and that write is
 * what parks A. B's late poll therefore still finds the post, B's read of it
 * is what lets A go. The partner's own access, not a timer, makes the
 * withdrawal lands on that read.
 */
static void test_withdrawing_an_unread_post_waits_for_the_partner(
    const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_autofree char *release = NULL;
    g_auto(GStrv) records = NULL;
    QTestState *qts;
    uint64_t id;
    int hold;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_withdraw_image(image, true);
    qts = handshake_start(image, "sn0-hub-rt-withdraw-hold", "multi", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 2), ==, RENDEZVOUS_VALUE);
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 0 withdraw hold: ", 1);
    /* A has issued its withdrawal and is parked on it. */
    g_assert_cmphex(cpu_heartbeat(qts, 0), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 1), ==, RENDEZVOUS_SEEN);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_COMPARE_A), ==, 0);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 0 withdraw hold: posted 0x24 value 0x0 "
                                 "partner_cpu 1 realtime_ns "), ==, 1);
    hold = trace_find(records, 0, "sgi_hub_rt_hold", "cpu 0 withdraw hold: ");
    id = trace_hold_id(records, hold);
    release = g_strdup_printf("cpu 1 held_cpu 0 kind withdraw id %" PRIu64
                              " realtime_ns ", id);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release", release),
                     ==, 1);
    g_assert_cmpint(trace_find(records, hold, "sgi_hub_rt_hold_end",
                               "cpu 0 hold answered after "), >, hold);
    /* A gave its alive signal first, so B's match read held nobody. */
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold", "alive hold"),
                     ==, 0);
}

/*
 * Slice A posts, then gives its alive signal only once the go word is
 * written, and sets word 0. Slice B runs its side of the handshake as soon
 * as A's post appears.
 */
static void build_alive_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);

    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    emit_wait_for_go(p);
    emit_first_processor_alive(p);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    emit_second_processor_match(p);
    emit_handshake_park(p);
}

/*
 * The second processor that finds the match waits for the first
 * processor's alive signal before running on, so the scratch register it
 * reads next already carries the bit, whatever kept the first processor
 * late. The first processor's raise of interrupt 113 is what lets it go.
 */
static void test_second_processor_match_waits_for_alive(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_autofree char *release = NULL;
    g_auto(GStrv) records = NULL;
    QTestState *qts;
    uint64_t id;
    int hold;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = handshake_start(image, "sn0-hub-rt-alive-hold", "multi", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    wait_for_register(qts, HUB_LOCAL + PI_RT_COMPARE_B, RENDEZVOUS_VALUE);
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", 1);
    /* B has had its match for all that time and has not run on. */
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 1 alive hold: posted 0x24 value 0x24 "
                                 "partner_cpu 0 realtime_ns "), ==, 1);
    hold = trace_find(records, 0, "sgi_hub_rt_hold", "cpu 1 alive hold: ");
    id = trace_hold_id(records, hold);
    release = g_strdup_printf("cpu 0 held_cpu 1 kind alive id %" PRIu64
                              " realtime_ns ", id);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release", release),
                     ==, 1);
    g_assert_cmpint(trace_find(records, hold, "sgi_hub_rt_hold_end",
                               "cpu 1 hold answered after "), >, hold);
}

/*
 * A memory map change anywhere in the machine queues work on every
 * processor, and the stock PROM makes dozens while a node's processors
 * meet. The held processor runs that work before its next instruction, so
 * the hold steps aside for it and resumes behind it: the second processor
 * still waits for the alive signal, and its scratch read still carries the
 * bit. A big window aimed while it is held is such a change.
 */
static void test_alive_hold_outlasts_a_memory_map_change(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_autofree char *release = NULL;
    g_autofree char *yield = NULL;
    g_auto(GStrv) records = NULL;
    QTestState *qts;
    uint64_t id;
    int hold;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = handshake_start(image, "sn0-hub-rt-alive-hold-map-change", "multi",
                          path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    wait_for_register(qts, HUB_LOCAL + PI_RT_COMPARE_B, RENDEZVOUS_VALUE);
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", 1);
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(1),
                 IO_BWIN_WIDGET(9) | IO_BWIN_SLICE(1));
    wait_for_trace(path, "sgi_hub_rt_hold_yield", "cpu 1 id ", 1);
    /* B has run the work the change queued on it and has not run on. */
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);
    qtest_quit(qts);

    records = trace_file_take(path);
    hold = trace_find(records, 0, "sgi_hub_rt_hold", "cpu 1 alive hold: ");
    id = trace_hold_id(records, hold);
    yield = g_strdup_printf("cpu 1 id %" PRIu64
                            " yields to queued work after ", id);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_yield", yield),
                     >=, 1);
    release = g_strdup_printf("cpu 0 held_cpu 1 kind alive id %" PRIu64
                              " realtime_ns ", id);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release", release),
                     ==, 1);
    g_assert_cmpint(trace_find(records, hold, "sgi_hub_rt_hold_end",
                               "cpu 1 hold answered after "), >, hold);
}

/* Slice A only parks; the test posts its value and disables it. */
static void build_lone_second_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);

    emit_handshake_park(p);
    sn0_patch_branch(p, to_b, p->pos);
    emit_second_processor_match(p);
    emit_handshake_park(p);
}

/*
 * With the first processor disabled nothing could ever give the alive
 * signal, so the second processor's match read holds it not even until the
 * deadline: it runs straight on and finds no bit.
 */
static void test_second_processor_not_held_without_a_first(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_lone_second_image(image);
    qts = handshake_start(image, "sn0-hub-rt-lone-second", "multi", path);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_RT_COMPARE_A, RENDEZVOUS_VALUE);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1), ==, 0);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold", "cpu "), ==, 0);
}

#define SN0_HUB_NI_BASE         (SN0_HUB_LOCAL_BASE + 0x600000)

/*
 * The alive-image handshake twice, with a firmware-style local reset in
 * between. Word 40 counts generations, and it and both counts survive the
 * reset: B adds one to word 56 each time it records, and one to word 48
 * when the scratch register it read carried the alive bit. A gives its
 * signal when the go word reaches the generation's number, requests the
 * reset only once B has recorded, and sets word 0 at the end of the second
 * pass.
 */
static void build_alive_reset_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop;
    unsigned int branch;
    unsigned int second;

    sn0_emit_li64(p, SN0_R_S2, SN0_HUB_NI_BASE);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_A0, 40);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_A0, SN0_R_A1, 1);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_A2, 32);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_A2, SN0_R_A1);
    sn0_patch_branch(p, branch, loop);
    emit_first_processor_alive(p);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_A2, 56);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_A2, SN0_R_A1);
    sn0_patch_branch(p, branch, loop);
    second = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_A0, SN0_R_ZERO);
    sn0_emit_li(p, SN0_R_A3, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_A3, 40);
    sn0_emit_li(p, SN0_R_A3, NI_PORT_RESET_WARM | NI_PORT_RESET_LOCAL);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S2, SN0_R_A3, NI_PORT_RESET & 0xffff);
    emit_handshake_park(p);
    sn0_patch_branch(p, second, p->pos);
    sn0_emit_li(p, SN0_R_A3, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_A3, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_A);
    emit_block_end(p);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T2, IO_SCRATCH_0 & 0xffff);
    sn0_emit_srl(p, SN0_R_A0, SN0_R_T2, 23);
    sn0_emit_i(p, SN0_OPC_ANDI, SN0_R_A0, SN0_R_A0, 1);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_A1, 48);
    sn0_emit_addu(p, SN0_R_A1, SN0_R_A1, SN0_R_A0);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_A1, 48);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_A2, 56);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_A2, SN0_R_A2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_A2, 56);
    emit_handshake_park(p);
}

/* One generation: B has its match and is parked, then A may go. */
static void alive_reset_generation(QTestState *qts, const char *path,
                                   uint64_t generation)
{
    wait_for_register(qts, HUB_LOCAL + PI_RT_COMPARE_B, RENDEZVOUS_VALUE);
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", generation);
    g_assert_cmphex(qtest_readq(qts, SN0_USER_MAILBOX + 56), ==,
                    generation - 1);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, generation);
}

/*
 * "Before the first processor's first alive signal" is counted from reset,
 * and the firmware resets the node several times in a boot: after the
 * guest's own local reset, the second processor waits again.
 */
static void test_alive_wait_returns_after_firmware_reset(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_reset_image(image);
    qts = handshake_start(image, "sn0-hub-rt-alive-reset", "multi", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    alive_reset_generation(qts, path, 1);
    alive_reset_generation(qts, path, 2);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(qtest_readq(qts, SN0_USER_MAILBOX + 56), ==, 2);
    g_assert_cmphex(qtest_readq(qts, SN0_USER_MAILBOX + 48), ==, 2);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 1 alive hold: "), ==, 2);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu 0 held_cpu 1 kind alive "), ==, 2);
}

/*
 * Slice A gives its alive signal and parks. Slice B waits for word 32, then
 * runs its side of the handshake.
 */
static void build_alive_go_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);

    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    emit_first_processor_alive(p);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    emit_wait_for_go(p);
    emit_second_processor_match(p);
    emit_handshake_park(p);
}

/*
 * The first processor gave its alive signal on the source. Whether it has
 * cannot be read back from the registers because firmware clears the bit
 * again later, so the state crosses: on the destination the second
 * processor's match read does not wait for a signal that has already been
 * given.
 */
static void test_alive_signal_survives_migration(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *image_path = NULL;
    g_autofree char *path = trace_file_create();
    g_autofree char *tmpdir = NULL;
    g_autofree char *uri = NULL;
    g_auto(GStrv) records = NULL;
    QTestState *from, *to;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_go_image(image);
    image_path = sn0_image_write(image, "sn0-hub-rt-alive-migrate");
    tmpdir = g_dir_make_tmp("sn0-hub-migrate-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpdir);

    from = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown", image_path);
    to = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown -incoming %s "
        "-trace enable=sgi_hub_rt_hold*,file=%s", image_path, uri, path);
    unlink(image_path);

    qtest_qmp_assert_success(from, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(from, 0), ==, 1);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");

    qtest_qmp_assert_success(to, "{'execute':'cont'}");
    qtest_writeq(to, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(to, 3), ==, 1);
    g_assert_cmphex(cpu_heartbeat(to, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpdir);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold", "cpu "), ==, 0);
}

/*
 * Round-robin execution runs one processor at a time and keeps its own
 * slice handoff, so an unread withdrawal, which holds under multi-threaded
 * execution, parks nobody there.
 */
static void test_round_robin_holds_nobody(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_withdraw_image(image, false);
    qts = handshake_start(image, "sn0-hub-rt-round-robin", "single", path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold", "cpu "), ==, 0);
}

/* Round-robin gives A no turn of its own, so B ran past its match early. */
static void test_round_robin_match_waits_for_alive(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = handshake_start(image, "sn0-hub-rt-round-robin-alive", "single",
                          path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    wait_for_register(qts, HUB_LOCAL + PI_RT_COMPARE_B, RENDEZVOUS_VALUE);
    g_usleep(300 * 1000);
    /* B has had its match for all that time and has not run on. */
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 1 alive hold: "), ==, 1);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu 0 held_cpu 1 kind alive "), ==, 1);
}

/*
 * Slice A posts, then reads B's comparator until the go word is written,
 * then gives its alive signal. Slice B runs its side as soon as A posts.
 */
static void build_busy_first_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop;
    unsigned int branch;

    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K1, SN0_R_T2, 32);
    branch = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    emit_first_processor_alive(p);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    emit_second_processor_match(p);
    emit_handshake_park(p);
}

/*
 * Slice A posts, waits for B's post, makes 1000 more Hub reads and sets word
 * 16, then gives its alive signal once the go word is written.
 */
static void build_few_accesses_image(SN0Image *p)
{
    unsigned int to_b = emit_handshake_start(p);
    unsigned int loop;
    unsigned int branch;

    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_A);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_T1);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T0, 1000);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, SN0_R_K0, SN0_R_T2, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T0, SN0_R_T0, 0xffff);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 16);
    emit_wait_for_go(p);
    emit_first_processor_alive(p);
    sn0_emit_li(p, SN0_R_T2, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K1, SN0_R_T2, 0);
    emit_handshake_park(p);

    sn0_patch_branch(p, to_b, p->pos);
    emit_second_processor_match(p);
    emit_handshake_park(p);
}

/* Run a round-robin machine until B is halted at its match. */
static QTestState *round_robin_park(const SN0Image *image, const char *stem,
                                    const char *path)
{
    QTestState *qts = handshake_start(image, stem, "single", path);

    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", 1);
    g_usleep(300 * 1000);
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    return qts;
}

/* B runs on, without the alive bit, once A has spent the poll budget. */
static void test_round_robin_halt_ends_on_the_poll_budget(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_busy_first_image(image);
    qts = handshake_start(image, "sn0-hub-rt-round-robin-budget", "single",
                          path);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==, 0);
    g_assert_cmphex(cpu_heartbeat(qts, 0), ==, 0);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 1 alive hold: "), ==, 1);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu 0 held_cpu 1 kind alive "), ==, 1);
}

/* Hub accesses short of the poll budget leave B halted until the signal. */
static void test_round_robin_halt_outlasts_a_few_accesses(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_few_accesses_image(image);
    qts = round_robin_park(image, "sn0-hub-rt-round-robin-few", path);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 2), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu 0 held_cpu 1 kind alive "), ==, 1);
}

/* Disabling A, which could then never signal, lets B run on. */
static void test_round_robin_halt_ends_when_the_first_stops(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;
    gint64 start;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = round_robin_park(image, "sn0-hub-rt-round-robin-disable", path);
    start = g_get_monotonic_time();
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 0);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    /* Well inside the time cap, which would also release it. */
    g_assert_cmpint(g_get_monotonic_time() - start, <,
                    30 * G_TIME_SPAN_SECOND);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==, 0);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu -1 held_cpu 1 kind alive "), ==, 1);
}

/* A first processor that never touches the Hub lets B go at the time cap. */
static void test_round_robin_halt_ends_at_the_time_cap(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;
    gint64 start;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = round_robin_park(image, "sn0-hub-rt-round-robin-cap", path);
    start = g_get_monotonic_time();
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmpint(g_get_monotonic_time() - start, >=,
                    50 * G_TIME_SPAN_SECOND);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==, 0);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu -1 held_cpu 1 kind alive "), ==, 1);
}

/* A reset while B is halted restarts both, and B waits for the signal again. */
static void test_round_robin_halt_cleared_by_reset(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = trace_file_create();
    g_auto(GStrv) records = NULL;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    qts = round_robin_park(image, "sn0-hub-rt-round-robin-reset", path);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", 2);
    g_usleep(300 * 1000);
    g_assert_cmphex(cpu_heartbeat(qts, 3), ==, 0);
    qtest_writeq(qts, SN0_USER_MAILBOX + 32, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 3), ==, 1);
    g_assert_cmphex(wait_for_rendezvous_result(qts, 0), ==, 1);
    g_assert_cmphex(cpu_heartbeat(qts, 1) & RENDEZVOUS_ALIVE, ==,
                    RENDEZVOUS_ALIVE);
    qtest_quit(qts);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_release",
                                 "cpu 0 held_cpu 1 kind alive "), ==, 1);
}

/* The halt is host scheduling and does not cross: B runs on the destination. */
static void test_round_robin_halt_does_not_migrate(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *image_path = NULL;
    g_autofree char *path = trace_file_create();
    g_autofree char *tmpdir = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_alive_image(image);
    image_path = sn0_image_write(image, "sn0-hub-rt-round-robin-migrate");
    tmpdir = g_dir_make_tmp("sn0-hub-migrate-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpdir);

    from = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=single -S -no-shutdown "
        "-trace enable=sgi_hub_rt_hold*,file=%s", image_path, path);
    to = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=single -S -no-shutdown -incoming %s",
        image_path, uri);
    unlink(image_path);

    qtest_qmp_assert_success(from, "{'execute':'cont'}");
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 1 alive hold: ", 1);
    g_usleep(300 * 1000);
    g_assert_cmphex(cpu_heartbeat(from, 3), ==, 0);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");

    qtest_qmp_assert_success(to, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(to, 3), ==, 1);
    g_assert_cmphex(cpu_heartbeat(to, 1) & RENDEZVOUS_ALIVE, ==, 0);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpdir);
}

/*
 * Slice A takes back a post slice B never reads, so A's withdrawal stays
 * withheld while B makes no Hub access. The hold is host scheduling and
 * does not migrate, but the withdrawal is a write the guest has made: a
 * migration inside that window must arrive with it landed. The source's
 * trace shows the hold did not simply run out first.
 */
static void test_a_withheld_withdrawal_migrates_landed(const void *data)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *image_path = NULL;
    g_autofree char *path = trace_file_create();
    g_autofree char *tmpdir = NULL;
    g_autofree char *uri = NULL;
    g_auto(GStrv) records = NULL;
    QTestState *from, *to;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    build_withdraw_image(image, false);
    image_path = sn0_image_write(image, "sn0-hub-rt-withdraw-migrate");
    tmpdir = g_dir_make_tmp("sn0-hub-migrate-XXXXXX", NULL);
    g_assert_nonnull(tmpdir);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpdir);

    from = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown "
        "-trace enable=sgi_hub_rt_hold*,file=%s", image_path, path);
    to = qtest_initf(
        "-M origin200 -smp 2 -bios %s "
        "-accel tcg,thread=multi -S -no-shutdown -incoming %s",
        image_path, uri);
    unlink(image_path);

    qtest_qmp_assert_success(from, "{'execute':'cont'}");
    g_assert_cmphex(wait_for_rendezvous_result(from, 2), ==,
                    RENDEZVOUS_VALUE);
    wait_for_trace(path, "sgi_hub_rt_hold", "cpu 0 withdraw hold: ", 1);
    g_assert_cmphex(cpu_heartbeat(from, 0), ==, 0);

    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    qtest_qmp_assert_success(from,
        "{'execute':'migrate', 'arguments':{'uri':%s}}", uri);
    sgi_wait_migration(from, "completed");
    sgi_wait_migration(to, "completed");

    g_assert_cmphex(qtest_readq(to, HUB_LOCAL + PI_RT_COMPARE_A), ==, 0);
    g_assert_cmphex(qtest_readq(to, HUB_LOCAL + PI_RT_COMPARE_B), ==,
                    RENDEZVOUS_VALUE);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpdir);

    records = trace_file_take(path);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold",
                                 "cpu 0 withdraw hold: "), ==, 1);
    g_assert_cmpuint(trace_count(records, "sgi_hub_rt_hold_wake",
                                 " then timed out"), ==, 0);
}

/*
 * Firmware's presence probe at its own 64-bit width: the read-back separates
 * an undeclared implementation width (called twice) from a correct one.
 */
static void junkuart_presence_probe(QTestState *qts, uint8_t *readback)
{
    qtest_writeq(qts, HUB_LOCAL + MD_JUNKUART_SCRATCH, 0x55);
    qtest_writeq(qts, HUB_LOCAL + MD_JUNKUART_IER, 0x00);
    qtest_memread(qts, HUB_LOCAL + MD_JUNKUART_SCRATCH, readback, 8);
}

/*
 * No part by default, or the probe would hide the real console candidates.
 * Raw bytes, paired with the fitted case: a byte-swapped model answers all
 * zeroes on a fitted port too.
 */
static void test_junk_uart_absent_by_default(const void *data)
{
    uint8_t readback[8];
    static const uint8_t absent[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

    hub_reset();

    junkuart_presence_probe(qts, readback);
    g_assert_cmpmem(readback, sizeof(readback), absent, sizeof(absent));
}

/*
 * The byte lands in the last of the eight raw bytes on this big-endian
 * target; a little-endian region would answer all zeroes.
 */
static void test_junk_uart_fitted_answers_present(const void *data)
{
    QTestState *qts = qtest_init("-M origin200,junk-uart=on");
    uint8_t readback[8];
    static const uint8_t present[8] = { 0, 0, 0, 0, 0, 0, 0, 0x55 };

    junkuart_presence_probe(qts, readback);
    g_assert_cmpmem(readback, sizeof(readback), present, sizeof(present));

    qtest_quit(qts);
}

/*
 * The fitted port is the Hub's own QOM child, not an unattached device.
 * The child is "uart", beside the "junk-uart" bool that fits it.
 */
static void test_junk_uart_is_a_child_of_the_hub(const void *data)
{
    QTestState *qts = qtest_init("-M origin200,junk-uart=on");
    QDict *response = qtest_qmp(qts, "{ 'execute': 'qom-list',"
                                     " 'arguments': { 'path': %s } }",
                                     "/machine/node0/hub");
    QList *children;
    const QListEntry *entry;
    bool found = false;

    g_assert_true(qdict_haskey(response, "return"));
    children = qdict_get_qlist(response, "return");
    for (entry = qlist_first(children); entry; entry = qlist_next(entry)) {
        QDict *child = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(child, "name"), "uart")) {
            g_assert_cmpstr(qdict_get_try_str(child, "type"), ==,
                            "child<serial-mm>");
            found = true;
        }
    }
    g_assert_true(found);

    qobject_unref(response);
    qtest_quit(qts);
}

static unsigned int qom_child_count(QTestState *qts, const char *path,
                                    const char *name, const char *type)
{
    QDict *response = qtest_qmp(qts, "{ 'execute': 'qom-list',"
                                     " 'arguments': { 'path': %s } }",
                                     path);
    QList *children;
    const QListEntry *entry;
    unsigned int count = 0;

    g_assert_true(qdict_haskey(response, "return"));
    children = qdict_get_qlist(response, "return");
    for (entry = qlist_first(children); entry; entry = qlist_next(entry)) {
        QDict *child = qobject_to(QDict, qlist_entry_obj(entry));
        const char *child_type = qdict_get_try_str(child, "type");

        if ((!name || g_str_equal(qdict_get_str(child, "name"), name)) &&
            (!type || (child_type && g_str_equal(child_type, type)))) {
            count++;
        }
    }

    qobject_unref(response);
    return count;
}

static bool hub_has_child(QTestState *qts, const char *name)
{
    return qom_child_count(qts, "/machine/node0/hub", name, NULL) == 1;
}

/*
 * The embedded ELSC's configuration NVRAM: one store of eight 256-byte
 * blocks, its first at I2C address 0x50.
 */
static void assert_hub_nvram_store(QTestState *qts)
{
    QDict *type = qtest_qmp(qts, "{ 'execute': 'qom-get',"
                                 " 'arguments': { 'path': %s,"
                                 " 'property': 'type' } }",
                                 "/machine/node0/hub/nvram");
    QDict *address = qtest_qmp(qts, "{ 'execute': 'qom-get',"
                                    " 'arguments': { 'path': %s,"
                                    " 'property': 'address' } }",
                                    "/machine/node0/hub/nvram");

    g_assert_true(hub_has_child(qts, "nvram"));
    g_assert_cmpstr(qdict_get_str(type, "return"), ==, "sgi-elsc-nvram");
    g_assert_cmpuint(qdict_get_int(address, "return"), ==, 0x50);
    qobject_unref(type);
    qobject_unref(address);
}

static void test_the_default_population_remains_fitted(const void *data)
{
    hub_reset();

    g_assert_true(hub_has_child(qts, "i2c"));
    g_assert_true(hub_has_child(qts, "elsc"));
    g_assert_true(hub_has_child(qts, "onewire-part"));
    assert_hub_nvram_store(qts);
}

static void test_model_population_overrides_class_globals(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200 "
        "-global sgi-hub.population=0 "
        "-global sgi-hub.i2c-nvram-pages=0 "
        "-global sgi-hub.onewire-kind=0");

    g_assert_true(hub_has_child(qts, "i2c"));
    g_assert_true(hub_has_child(qts, "elsc"));
    g_assert_true(hub_has_child(qts, "onewire-part"));
    assert_hub_nvram_store(qts);

    qtest_quit(qts);
}

/* Every ROM on a node's Hub bus, by the standard search, lowest first. */
static unsigned int onewire_cpu_search_all(QTestState *qts, unsigned int cpu,
                                           uint64_t *roms, unsigned int max)
{
    uint64_t rom = 0;
    int last_conflict = -1;
    unsigned int found = 0;

    do {
        int conflict = -1;

        g_assert_false(onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_RESET));
        onewire_cpu_write_byte(qts, cpu, ONEWIRE_CMD_SEARCH);
        for (int i = 0; i < 64; i++) {
            bool bit = onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_SHORT);
            bool complement = onewire_cpu_slot(qts, cpu, ONEWIRE_PULSE_SHORT);
            bool direction;

            g_assert_false(bit && complement);
            if (bit != complement) {
                direction = bit;
            } else {
                direction = i < last_conflict ? (rom >> i) & 1 :
                                                i == last_conflict;
                if (!direction) {
                    conflict = i;
                }
            }
            rom = (rom & ~(1ULL << i)) | ((uint64_t)direction << i);
            onewire_cpu_slot(qts, cpu, direction ? ONEWIRE_PULSE_SHORT :
                                                 ONEWIRE_PULSE_ZERO);
        }
        g_assert_cmpuint(found, <, max);
        roms[found++] = rom;
        last_conflict = conflict;
    } while (last_conflict >= 0);
    return found;
}

/*
 * An Origin 2000 module's MODULEID and 8P12_MPLN parts are wired to the n1
 * node's Hub alone, as real inventories list them only under slot n1: the
 * n1 bus answers with the IP27 node part and both module parts, every other
 * node's bus with its own node part only. The MODULEID pages carry the
 * module serial, which follows the machine's serial (here none, so
 * KEMU100000); the midplane record is module 1's, byte for byte as the
 * module one-wire records contract gives it.
 */
static void test_origin2000_module_parts_on_n1_only(const void *data)
{
    static const uint8_t expected_pages[2][32] = {
        /* "KEMU100000": module 0 of a machine with no serial configured. */
        { 0x01, 0x4b, 0x45, 0x4d, 0x55, 0x31, 0x30, 0x30,
          0x30, 0x30, 0x30, 0xff, 0xff, 0xff, 0xff, 0xff,
          0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
          0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x2a, 0x5a },
        { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
          0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
          0x4d, 0x4f, 0x44, 0x55, 0x4c, 0x45, 0x49, 0x44,
          0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x4b, 0x59 },
    };
    static const uint8_t mpln[64] = {
        0x01, 0x45, 0x4d, 0x55, 0x4c, 0x30, 0x30, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x30, 0x33, 0x30,
        0x2d, 0x30, 0x37, 0x36, 0x32, 0x2d, 0xd8, 0x16,
        0x20, 0x20, 0x20, 0x30, 0x30, 0x36, 0x48, 0x20,
        0x20, 0x20, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x38, 0x50, 0x31, 0x32, 0x5f, 0x4d, 0x50, 0x4c,
        0x4e, 0x20, 0x20, 0x20, 0x20, 0x20, 0x78, 0x3e,
    };
    uint64_t module_rom = ONEWIRE_FAMILY_DS2502 | (0x51454d555900ULL << 8);
    const uint64_t midplane_rom = onewire_expected_identity(0x51454d554c00ULL);
    QTestState *qts = qtest_init("-M origin2000");
    uint64_t roms[4];
    uint8_t midplane[64];

    module_rom |= (uint64_t)onewire_crc8(module_rom, 7) << 56;
    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        unsigned int cpu = node * ORIGIN2000_CPUS_PER_NODE;
        uint64_t node_rom = onewire_expected_identity(
            0x51454d554e00ULL + node);
        unsigned int count = onewire_cpu_search_all(qts, cpu, roms,
                                                    G_N_ELEMENTS(roms));
        bool seen[3] = { false };

        g_assert_cmpuint(count, ==, node == 0 ? 3 : 1);
        for (unsigned int i = 0; i < count; i++) {
            if (roms[i] == node_rom) {
                seen[0] = true;
            } else if (roms[i] == module_rom) {
                seen[1] = true;
            } else if (roms[i] == midplane_rom) {
                seen[2] = true;
            } else {
                g_error("node %u bus answers unexpected ROM 0x%016" PRIx64,
                        node, roms[i]);
            }
        }
        g_assert_true(seen[0]);
        g_assert_cmpint(seen[1], ==, node == 0);
        g_assert_cmpint(seen[2], ==, node == 0);
    }

    for (unsigned int page_index = 0; page_index < 2; page_index++) {
        uint8_t request[3] = { 0xc3, page_index * 32, 0 };
        uint8_t actual[32];

        onewire_cpu_search_for_identity(qts, 0, module_rom);
        for (unsigned int i = 0; i < sizeof(request); i++) {
            onewire_cpu_write_byte(qts, 0, request[i]);
        }
        g_assert_cmphex(onewire_cpu_read_byte(qts, 0), ==,
                        onewire_crc8(request[0] |
                                    ((uint64_t)request[1] << 8), 3));
        for (unsigned int i = 0; i < sizeof(actual); i++) {
            actual[i] = onewire_cpu_read_byte(qts, 0);
        }
        g_assert_cmpmem(actual, sizeof(actual), expected_pages[page_index],
                        sizeof(expected_pages[page_index]));
        g_assert_cmphex(onewire_crc16(0, actual, sizeof(actual)), ==,
                        0xb001);
        g_assert_cmphex(onewire_cpu_read_byte(qts, 0), ==,
                        onewire_crc8_bytes(actual, sizeof(actual)));
    }

    onewire_cpu_search_for_identity(qts, 0, midplane_rom);
    onewire_cpu_write_byte(qts, 0, ONEWIRE_CMD_READ_MEM);
    onewire_cpu_write_byte(qts, 0, 0);
    onewire_cpu_write_byte(qts, 0, 0);
    for (unsigned int i = 0; i < sizeof(midplane); i++) {
        midplane[i] = onewire_cpu_read_byte(qts, 0);
    }
    g_assert_cmpmem(midplane, sizeof(midplane), mpln, sizeof(mpln));

    /* Reset drops a partial match while leaving the immutable image
     * intact. */
    {
        uint8_t request[3] = { 0xc3, 0, 0 };

        g_assert_false(onewire_cpu_slot(qts, 0, ONEWIRE_PULSE_RESET));
        onewire_cpu_write_byte(qts, 0, 0x55);
        onewire_cpu_write_byte(qts, 0, module_rom);
        onewire_cpu_write_byte(qts, 0, module_rom >> 8);
        qtest_system_reset(qts);

        onewire_cpu_search_for_identity(qts, 0, module_rom);
        for (unsigned int i = 0; i < sizeof(request); i++) {
            onewire_cpu_write_byte(qts, 0, request[i]);
        }
        g_assert_cmphex(onewire_cpu_read_byte(qts, 0), ==,
                        onewire_crc8(request[0], sizeof(request)));
        for (unsigned int i = 0; i < sizeof(expected_pages[0]); i++) {
            g_assert_cmphex(onewire_cpu_read_byte(qts, 0), ==,
                            expected_pages[0][i]);
        }
    }

    /*
     * Each Origin 2000 node's family-0x0b part holds its IP27 node board's
     * record, with group, capability and variety 0xff as real records
     * carry them, not the zeroes the earlier placeholder stored.
     */
    for (unsigned int node = 0; node < ORIGIN2000_NODE_COUNT; node++) {
        unsigned int cpu = node * ORIGIN2000_CPUS_PER_NODE;
        uint64_t node_rom = onewire_expected_identity(
            0x51454d554e00ULL + node);
        g_autofree char *barcode = g_strdup_printf("EMUN%02u", node);
        uint8_t expected[64];
        uint8_t record[64];

        node_board_record(expected, barcode, "030-0733-003", "G", "IP27");
        onewire_cpu_search_for_identity(qts, cpu, node_rom);
        onewire_cpu_write_byte(qts, cpu, ONEWIRE_CMD_READ_MEM);
        onewire_cpu_write_byte(qts, cpu, 0);
        onewire_cpu_write_byte(qts, cpu, 0);
        for (unsigned int i = 0; i < sizeof(record); i++) {
            record[i] = onewire_cpu_read_byte(qts, cpu);
        }
        g_assert_cmpmem(record, sizeof(record), expected, sizeof(expected));
        g_assert_cmphex(onewire_crc16(0, record, 32), ==, 0xb001);
        g_assert_cmphex(onewire_crc16(0, &record[32], 32), ==, 0xb001);
    }

    qtest_quit(qts);
}

/*
 * The MODULEID part's first page holds the module serial the kernel reads as
 * its system id. With emu-id=N it is "KEMU", the kind, the four-digit emu-id
 * and the module number, 0 for the module the host id comes from; with
 * serial=TEXT it is TEXT, which must start with K and is padded on the left
 * with K to ten characters; with hostid=ID it is "KK" and the
 * eight-character spelling of ID. The machine's hostid is the fold IRIX makes
 * of the serial: emu-id 42 is KEMU100420 and d5100420. IRIX prints one id per
 * module and the machine's hostids lists them; the catalogue has no Origin
 * 2000 or Onyx2 of two modules, so the list here is one id, and the module
 * digit's range and the id-plus-module spelling are the unit test's. mac=
 * sets only the port's address and leaves the id alone.
 */
static void module_id_serial(QTestState *qts, char text[11])
{
    uint64_t module_rom = ONEWIRE_FAMILY_DS2502 | (0x51454d555900ULL << 8);
    uint8_t request[3] = { 0xc3, 0, 0 };
    uint8_t page[32];

    module_rom |= (uint64_t)onewire_crc8(module_rom, 7) << 56;
    onewire_cpu_search_for_identity(qts, 0, module_rom);
    for (unsigned int i = 0; i < sizeof(request); i++) {
        onewire_cpu_write_byte(qts, 0, request[i]);
    }
    onewire_cpu_read_byte(qts, 0);
    for (unsigned int i = 0; i < sizeof(page); i++) {
        page[i] = onewire_cpu_read_byte(qts, 0);
    }
    g_assert_cmphex(page[0], ==, 0x01);
    memcpy(text, page + 1, 10);
    text[10] = 0;
}

static char *machine_qom_str(QTestState *qts, const char *property)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':%s}}", property);

    g_assert_true(qdict_haskey(response, "return"));
    return g_strdup(qdict_get_str(response, "return"));
}

static void test_origin2000_serial_hostid(const void *data)
{
    const char *machine = data;
    static const struct {
        const char *options;
        const char *text;
        const char *id;
    } cases[] = {
        { "", "KEMU100000", "d5100000" },
        { ",emu-id=42", "KEMU100420", "d5100420" },
        { ",emu-id=4095", "KEMU140950", "d5140950" },
        { ",serial=K0017299", "KKK0017299", "b0017299" },
        { ",serial=K210088799", "K210088799", "10088799" },
        { ",serial=KEMU100887", "KEMU100887", "d5100887" },
        { ",emu-id=42,serial=K0017299", "KKK0017299", "b0017299" },
        { ",hostid=d2100887", "KKM2100887", "d2100887" },
        { ",hostid=d21a0f87", "KKM21J0O87", "d21a0f87" },
        { ",hostid=ffffffff", "KKOOOOOOOO", "ffffffff" },
        { ",hostid=00000001", "KKP0000001", "00000001" },
        { ",serial=K0017299,hostid=b0017299", "KKK0017299", "b0017299" },
        { ",emu-id=42,mac=02:a1:b2:c3:d4:e5", "KEMU100420", "d5100420" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *args = g_strdup_printf("-M %s%s", machine,
                                                cases[i].options);
        g_autofree char *hostid = NULL, *hostids = NULL;
        char text[11];
        QTestState *qts = qtest_init(args);

        g_test_message("%s", args);
        module_id_serial(qts, text);
        g_assert_cmpstr(text, ==, cases[i].text);
        hostid = machine_qom_str(qts, "hostid");
        hostids = machine_qom_str(qts, "hostids");
        g_assert_cmpstr(hostid, ==, cases[i].id);
        g_assert_cmpstr(hostids, ==, cases[i].id);
        qtest_quit(qts);
    }
}

static void test_origin2000_identity_refusals(const void *data)
{
    const char *machine = data;
    static const struct {
        const char *options;
        const char *message;
    } refused[] = {
        { "emu-id=4096", "emu-id must be 0 to 4095, not 4096" },
        { "serial=M2100887",
          "serial 'M2100887' must start with K on this machine: the guest "
          "ignores a module serial that does not" },
        { "serial=K0017299,hostid=b0017298",
          "serial K0017299 folds to b0017299 but hostid=b0017298; this "
          "machine's host id comes from its serial text, so they must name "
          "the same id" },
        { "hostid=e102a0", "hostid must be 8 hex digits, not 'e102a0'" },
        { "serial=M21008870000", "serial 'M21008870000' must be 1 to 10 "
          "printable characters, none of ':' or ';'" },
        { "serial=AB:CD", "serial 'AB:CD' must be 1 to 10 printable "
          "characters, none of ':' or ';'" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(refused); i++) {
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", NULL, "-display", "none", "-S",
            "-qmp", "stdio", NULL,
        };
        g_autofree char *spec = g_strdup_printf("%s,%s", machine,
                                                refused[i].options);

        g_autofree char *err = NULL;
        int status;

        args[2] = spec;
        g_assert_true(sgi_spawn_refused((char **)args,
                                        G_SPAWN_STDOUT_TO_DEV_NULL, NULL, &err,
                                        &status, NULL));
        g_assert_false(g_spawn_check_exit_status(status, NULL));
        g_assert_nonnull(strstr(err, refused[i].message));
    }
}

/*
 * The Onyx2 deskside's two-slot midplane record is not known, so its
 * module carries the MODULEID part alone: n1 finds its node part and the
 * MODULEID part and no midplane part, and n2 its own node part only.
 */
static void test_onyx2_deskside_n1_has_no_midplane(const void *data)
{
    uint64_t module_rom = ONEWIRE_FAMILY_DS2502 | (0x51454d555900ULL << 8);
    QTestState *qts = qtest_init(
        "-M onyx2,topology=onyx2-deskside -smp 4 -m 128M -display none");
    uint64_t roms[4];

    module_rom |= (uint64_t)onewire_crc8(module_rom, 7) << 56;
    g_assert_cmpuint(onewire_cpu_search_all(qts, 0, roms, 4), ==, 2);
    g_assert_true(roms[0] == module_rom || roms[1] == module_rom);
    g_assert_true(roms[0] == onewire_expected_identity(0x51454d554e00ULL) ||
                  roms[1] == onewire_expected_identity(0x51454d554e00ULL));
    g_assert_cmpuint(onewire_cpu_search_all(qts, 2, roms, 4), ==, 1);
    g_assert_cmphex(roms[0], ==,
                    onewire_expected_identity(0x51454d554e01ULL));
    qtest_quit(qts);
}

/* One stride either side of the block belongs to the unimplemented
 * default. */
static void test_junk_uart_range_is_exact(const void *data)
{
    QTestState *qts = qtest_init("-M origin200,junk-uart=on");

    qtest_writeq(qts, HUB_LOCAL + MD_JUNKUART_BELOW, 0x55);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_JUNKUART_BELOW), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + MD_JUNKUART_ABOVE, 0x55);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_JUNKUART_ABOVE), ==, 0);

    qtest_quit(qts);
}

/*
 * Every chardev claim is distinct. Only a machine given four backends can
 * show a collision; QEMU refuses at realize and qtest_init never returns.
 */
static void test_every_chardev_claim_is_distinct(const void *data)
{
    QTestState *qts = qtest_init("-M origin200,junk-uart=on "
                                 "-serial null -serial null "
                                 "-serial null -serial null");
    uint8_t readback[8];
    static const uint8_t present[8] = { 0, 0, 0, 0, 0, 0, 0, 0x55 };

    junkuart_presence_probe(qts, readback);
    g_assert_cmpmem(readback, sizeof(readback), present, sizeof(present));

    qtest_quit(qts);
}

static void test_status_field_access(const void *data)
{
    uint64_t status;

    hub_reset();

    /* Firmware assigns node numbers through this register. */
    qtest_writeq(qts, HUB_LOCAL + NI_STATUS, NI_NODE_MASK);
    status = qtest_readq(qts, HUB_LOCAL + NI_STATUS);
    g_assert_cmphex(status & NI_NODE_MASK, ==, NI_NODE_MASK);

    /* The machine's configured revision is fixed and is not writable. */
    g_assert_cmphex(status & NI_IDENTITY, ==, 3 << 4);
}

/*
 * Offset 0 is bits 63:32. A model handing a 32-bit read the low half at
 * offset 0 passes every 64-bit test here.
 */
static void test_a_32_bit_access_selects_the_big_endian_half(const void *data)
{
    uint64_t status;

    hub_reset();

    status = qtest_readq(qts, HUB_LOCAL + NI_STATUS);

    /* The reset value is all in the low word, so the halves cannot swap. */
    g_assert_cmphex(status, !=, 0);
    g_assert_cmphex(qtest_readl(qts, HUB_LOCAL + NI_STATUS), ==,
                    status >> 32);
    g_assert_cmphex(qtest_readl(qts, HUB_LOCAL + NI_STATUS + 4), ==,
                    (uint32_t)status);

    /* A register with reset bits in both halves separates them sharply. */
    g_assert_cmphex(qtest_readl(qts, HUB_LOCAL + MD_CONFIG), ==,
                    MD_CONFIG_RESET >> 32);
    g_assert_cmphex(qtest_readl(qts, HUB_LOCAL + MD_CONFIG + 4), ==,
                    (uint32_t)MD_CONFIG_RESET);

    /* A 32-bit write replaces its own half and leaves the other alone. */
    qtest_writeq(qts, HUB_LOCAL + NI_SCRATCH_0, 0x1111222233334444ULL);
    qtest_writel(qts, HUB_LOCAL + NI_SCRATCH_0, 0xaaaabbbb);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_0), ==,
                    0xaaaabbbb33334444ULL);
    qtest_writel(qts, HUB_LOCAL + NI_SCRATCH_0 + 4, 0xccccdddd);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_0), ==,
                    0xaaaabbbbccccddddULL);

    /* A half write still passes through the field mask (bits 31:3). */
    qtest_writel(qts, HUB_LOCAL + PI_ERR_SPOOL_A + 4, 0xdeadbeef);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_A), ==,
                    0xdeadbee8);
    qtest_writel(qts, HUB_LOCAL + PI_ERR_SPOOL_A, 0xffffffff);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_A), ==,
                    0xdeadbee8);
}


/*
 * The local bit restarts the machine with either companion, 0x81 or 0x03.
 * The cached-alias size is the reset sentinel; the error-spool must survive.
 * It is the SGI machine's module start, reported as a machine reset.
 */
static void test_a_local_port_reset_restarts_the_machine(const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + PI_CALIAS_SIZE, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_SPOOL_B, 0xdeadbee0ULL);

    qtest_writeq(qts, HUB_LOCAL + NI_PORT_RESET,
                NI_PORT_RESET_WARM | NI_PORT_RESET_LOCAL);
    wait_for_register(qts, HUB_LOCAL + PI_CALIAS_SIZE, PI_CALIAS_SIZE_RESET);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_B), ==,
                    0xdeadbee0ULL);

    /* OpenBSD's companion bit, on the same machine. */
    qtest_writeq(qts, HUB_LOCAL + PI_CALIAS_SIZE, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_ERR_SPOOL_B, 0x600df00ULL);

    qtest_writeq(qts, HUB_LOCAL + NI_PORT_RESET,
                NI_PORT_RESET_LINK | NI_PORT_RESET_LOCAL);
    wait_for_register(qts, HUB_LOCAL + PI_CALIAS_SIZE, PI_CALIAS_SIZE_RESET);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_ERR_SPOOL_B), ==,
                    0x600df00ULL);
}

/*
 * A Hub with no cabled peer has nothing to complete a link reset with: the
 * link stays down and never out of reset, with no width, and the reset
 * latches the link-reset bit once, which one clearing read clears. Neither
 * that nor a lone warm-reset bit nor a zero write resets the machine.
 */
static void test_peerless_link_reset(const void *data)
{
    const uint64_t width_link = NI_EIGHT_BIT | NI_LINK_UP |
                                NI_NEVER_OUT_OF_RESET;

    hub_reset();
    qtest_writeq(qts, HUB_LOCAL + PI_CALIAS_SIZE, 0);
    qtest_writeq(qts, HUB_LOCAL + NI_DIAG_PARMS, NI_DIAG_EIGHT_BIT);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_STATUS) & width_link, ==,
                    NI_NEVER_OUT_OF_RESET);

    qtest_writeq(qts, HUB_LOCAL + NI_PORT_RESET, NI_PORT_RESET_LINK);
    qtest_qmp_assert_success(qts, "{ 'execute': 'query-status' }");
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CALIAS_SIZE), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_RESET), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_STATUS) & width_link, ==,
                    NI_NEVER_OUT_OF_RESET);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_DIAG_PARMS), ==,
                    NI_DIAG_EIGHT_BIT);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR_CLEAR), ==,
                    NI_PORT_ERROR_LINK_RESET);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR_CLEAR), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + NI_PORT_RESET, NI_PORT_RESET_WARM);
    qtest_writeq(qts, HUB_LOCAL + NI_PORT_RESET, 0);
    qtest_qmp_assert_success(qts, "{ 'execute': 'query-status' }");
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_CALIAS_SIZE), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR), ==, 0);
}

static void test_both_windows(const void *data)
{
    hub_reset();

    /* One device through both halves: a write via one is read via the
     * other. */
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + NI_STATUS), ==,
                    qtest_readq(qts, HUB_LOCAL + NI_STATUS));
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + PI_PROCESSOR_NUMBER), ==,
                    0);

    qtest_writeq(qts, HUB_BY_NODE + PI_INT_MASK0_A, 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_MASK0_A), ==,
                    0xfedcba9876543210ULL);
}

static void test_translation_entries_decode(const void *data)
{
    unsigned n;

    hub_reset();

    /* Distinct values in all seven separate seven registers from one
     * alias. */
    for (n = 0; n < IO_BWIN_ENTRIES; n++) {
        qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(n),
                     IO_BWIN_WIDGET(8 + n) |
                     IO_BWIN_SLICE(n));
    }
    for (n = 0; n < IO_BWIN_ENTRIES; n++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_BWIN_ENTRY(n)), ==,
                        IO_BWIN_WIDGET(8 + n) |
                        IO_BWIN_SLICE(n));
    }

    /* No eighth: the manual numbers them one through seven. */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(IO_BWIN_ENTRIES), ~0ULL);
    g_assert_cmphex(qtest_readq(qts,
                                HUB_LOCAL + IO_BWIN_ENTRY(IO_BWIN_ENTRIES)),
                    ==, 0);
}

static void test_translation_entry_width(const void *data)
{
    hub_reset();

    /* Thirteen bits; there is no valid bit above them to invent. */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(0), ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_BWIN_ENTRY(0)), ==, 0x1fff);
}

static void test_big_window_follows_its_entry(const void *data)
{
    hub_reset();

    sn0_hub_attach_ioc3(qts);

    /* Write through the small window, read through the big one: one
     * device. */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(0),
                 IO_BWIN_WIDGET(CONSOLE_WIDGET) |
                 IO_BWIN_SLICE(0));

    qtest_writeb(qts, SMALL_WINDOW(CONSOLE_WIDGET) + IOC3_SCRATCH, 0x5a);
    g_assert_cmphex(qtest_readb(qts, BIG_WINDOW(0) + IOC3_SCRATCH), ==, 0x5a);

    /* And the other way, so neither is the direction that happens to work. */
    qtest_writeb(qts, BIG_WINDOW(0) + IOC3_SCRATCH, 0xa5);
    g_assert_cmphex(qtest_readb(qts, SMALL_WINDOW(CONSOLE_WIDGET) +
                                IOC3_SCRATCH), ==, 0xa5);
}

static void test_big_window_follows_the_slice_too(const void *data)
{
    hub_reset();

    sn0_hub_attach_ioc3(qts);

    /*
     * The slice bits are the half a model can drop unnoticed: aim one slice
     * up, where nothing is, and require no answer.
     */
    qtest_writeb(qts, SMALL_WINDOW(CONSOLE_WIDGET) + IOC3_SCRATCH, 0x3c);

    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(1),
                 IO_BWIN_WIDGET(CONSOLE_WIDGET) |
                 IO_BWIN_SLICE(1));
    g_assert_cmphex(qtest_readb(qts, BIG_WINDOW(1) + IOC3_SCRATCH), !=, 0x3c);

    /* Move it back to the first slice and the same address reaches the
     * chip. */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(1),
                 IO_BWIN_WIDGET(CONSOLE_WIDGET) |
                 IO_BWIN_SLICE(0));
    g_assert_cmphex(qtest_readb(qts, BIG_WINDOW(1) + IOC3_SCRATCH), ==, 0x3c);
}

/*
 * Widget 0, OpenBSD's only route to the crossbar. Its register is read-only,
 * so: aimed at 0 answers as the reset-aimed window, and neither as nothing.
 */
static void test_a_big_window_may_name_widget_zero(const void *data)
{
    uint32_t named, by_reset;

    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(0),
                 IO_BWIN_WIDGET(0) | IO_BWIN_SLICE(0));

    named = qtest_readl(qts, BIG_WINDOW(0) + WIDGET_ID_LOW);
    by_reset = qtest_readl(qts, BIG_WINDOW(IO_BWIN_ENTRIES - 1) + WIDGET_ID_LOW);

    g_assert_cmphex(named, ==, by_reset);
    g_assert_cmphex(named, !=, BWIN_REACHING_NOTHING);
}

static void test_big_window_naming_an_absent_widget(const void *data)
{
    hub_reset();

    sn0_hub_attach_ioc3(qts);

    /*
     * Disabled by naming widget three, written directly: the guest disable
     * helper's arguments are crossed in most releases. The last read shows
     * the model still answering after reaching nothing.
     */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(2),
                 IO_BWIN_WIDGET(IO_BWIN_INVALID_WIDGET));
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_BWIN_ENTRY(2)), ==,
                    IO_BWIN_WIDGET(IO_BWIN_INVALID_WIDGET));

    qtest_readb(qts, BIG_WINDOW(2));

    /* The other way to reach nothing: the right widget, unmodelled space. */
    qtest_writeb(qts, SMALL_WINDOW(CONSOLE_WIDGET) + IOC3_SCRATCH, 0x77);
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(3),
                 IO_BWIN_WIDGET(CONSOLE_WIDGET) | IO_BWIN_OTHER_SPACE);
    g_assert_cmphex(qtest_readb(qts, BIG_WINDOW(3) + IOC3_SCRATCH), !=, 0x77);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_PROCESSOR_NUMBER), ==, 0);
}

/*
 * An eight-byte access to an empty window must not be chunked into two
 * four-byte ones; the -d unimp log line names the access size.
 */
static void test_big_window_empty_access_is_not_chunked(const void *data)
{
    g_autofree char *log = g_strdup_printf("%s/sn0-hub-bwin-empty-XXXXXX.log",
                                           g_get_tmp_dir());
    g_autofree char *found = NULL;
    QTestState *qts;
    int fd = g_mkstemp(log);

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    qts = qtest_initf("-M origin200 -d unimp -D %s", log);

    /* The unmodelled space; the installed bridge leaves no absent widget. */
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY(5),
                 IO_BWIN_WIDGET(CONSOLE_WIDGET) | IO_BWIN_OTHER_SPACE);
    qtest_readq(qts, BIG_WINDOW(5));
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_nonnull(strstr(found, "read of 8 bytes"));
    g_assert_null(strstr(found, "read of 4 bytes"));

    g_assert_cmpint(g_unlink(log), ==, 0);
}

static void test_interrupt_modify_sets_and_clears(const void *data)
{
    hub_reset();

    /* The only way a bit gets set or cleared; nothing reads it back. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 12);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 1ULL << 12);

    /* And nothing else: not a neighbouring bit, and not the other bank. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 12);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
}

static void test_interrupt_number_selects_the_bank(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    /* Number 70 is bit 6 of the second bank, not of the first. */
    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK1_LINES);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK1_A, ~0ULL);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 70);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==,
                    1ULL << (70 - INT_BANK_BITS));
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);

    /* The second bank's line rises. */
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);

    /*
     * And not the first's: the same stimulus with the first bank's mask
     * wide open must leave that bank's line down.
     */
    qts = qtest_init("-M origin200");
    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK0_LINES);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK1_A, ~0ULL);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 70);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);
}

static void test_a_masked_pending_bit_raises_nothing(const void *data)
{
    QTestState *qts = qtest_init("-M origin200");

    /*
     * Masked pending is invisible; unmasking must raise the line with nothing
     * written to pending, which separates recomputing from raise-on-set.
     */
    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK0_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 12);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 1ULL << 12);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, 1ULL << 12);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 1ULL << 12);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    /* Clearing the last visible bit drops the line: level-triggered. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 12);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);
}

static void test_pending_banks_are_masked_per_processor(const void *data)
{
    QTestState *qts = qtest_init("-M origin200 -smp 2");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK0_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_B, 1ULL << 12);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 12);

    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 12);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    /* The PROM's order for B: pend while masked, then unmask. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_B, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 12);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_B, 1ULL << 12);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_quit(qts);

    /*
     * B's other bank must not follow bank 0's pending bit, even with its
     * mask wide open.
     */
    qts = qtest_init("-M origin200 -smp 2");
    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK1_LINES);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK1_B, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 12);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    qtest_quit(qts);
}

/*
 * Bank 0 numbers 7 and 8 carry a 2-processor IRIX guest's cross-processor
 * calls, one per slice: each rides its slice's mask, and sets and clears
 * are idempotent.
 */
static void test_cross_processor_interrupts_follow_each_slice(const void *data)
{
    const uint64_t call_a = 1ULL << 7, call_b = 1ULL << 8;
    QTestState *qts = qtest_init("-M origin200 -smp 2");

    qtest_irq_intercept_out_named(qts, "/machine/node0/hub",
                                  HUB_IRQ_BANK0_LINES);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, call_a);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_B, call_b);

    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 7);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 8);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));

    /* A second set merges: one clear drops it, and the other stays up. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, INT_MODIFY_SET | 7);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==,
                    call_a | call_b);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 7);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_B));
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 7);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, call_b);

    /* Remasking re-evaluates both lines with no new set. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, call_a | call_b);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_B, 0);
    g_assert_true(qtest_get_irq(qts, HUB_IRQ_SLICE_A));
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_B));
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 8);
    g_assert_false(qtest_get_irq(qts, HUB_IRQ_SLICE_A));

    qtest_quit(qts);
}

static void test_the_pending_banks_reject_writes(const void *data)
{
    hub_reset();

    /* Read-only; a writable model passes any modify-register-only guest. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_PEND0, ~0ULL);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_PEND1, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==, 0);
}

static void pi_cpu_writeq(QTestState *qts, unsigned int cpu,
                          uint64_t reg, uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, cpu, HUB_LOCAL + reg,
                                    bytes, sizeof(bytes)));
}

static uint64_t pi_cpu_readq(QTestState *qts, unsigned int cpu, uint64_t reg)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, cpu, HUB_LOCAL + reg,
                                   bytes, sizeof(bytes)));
    return ldq_be_p(bytes);
}

static void pi_assert_cpu_causes(QTestState *qts, unsigned int node,
                                 uint32_t cause_a, uint32_t cause_b)
{
    for (unsigned int cpu = 0; cpu < 4; cpu++) {
        g_autoptr(QDict) response = qtest_qmp(qts,
            "{'execute': 'human-monitor-command', 'arguments': {"
            "'command-line': 'info registers', 'cpu-index': %u}}", cpu);
        const char *field;
        uint32_t cause;
        uint32_t expected = cpu / 2 == node ?
                            (cpu % 2 ? cause_b : cause_a) : 0;

        g_assert_true(qdict_haskey(response, "return"));
        field = strstr(qdict_get_str(response, "return"), "Cause");
        g_assert_nonnull(field);
        g_assert_cmpint(sscanf(field, "Cause %" SCNx32, &cause), ==, 1);
        g_test_message("CPU %u: Cause 0x%08x, expected PI bits 0x%03x",
                       cpu, cause, expected);
        g_assert_cmphex(cause & 0xc00, ==, expected);
    }
}

/*
 * Linux db2ddb87143519e20a95aa36c60b36107b736a58:
 * arch/mips/include/asm/sn/intr.h maps PEND0/PEND1 to CPU levels 2/3
 * and completes a clear with an uncached PEND0 read. ip27-irq.c programs
 * each slice's masks; ip27-reset.c requests NI_PORT_RESET = 0x81.
 * Keep the CPU wires intact: output interception would replace them.
 */
static void test_pi_pending_reaches_cpu_cause(const void *data)
{
    static const struct {
        uint64_t pending;
        uint64_t mask_a;
        uint64_t mask_b;
        unsigned int level;
        uint32_t cause;
    } banks[] = {
        { PI_INT_PEND0, PI_INT_MASK0_A, PI_INT_MASK0_B, 12, 0x400 },
        { PI_INT_PEND1, PI_INT_MASK1_A, PI_INT_MASK1_B, 70, 0x800 },
    };
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");

    for (unsigned int phase = 0; phase < 2; phase++) {
        if (phase) {
            qtest_writeq(qts, HUB_LOCAL + NI_SCRATCH_0, 0x1234);
            pi_cpu_writeq(qts, 0, NI_PORT_RESET, 0x81);
            wait_for_register(qts, HUB_LOCAL + NI_SCRATCH_0, 0);
        }
        /* Initialize both phases explicitly, without assuming reset
         * values. */
        for (unsigned int node = 0; node < 2; node++) {
            for (unsigned int bank = 0; bank < ARRAY_SIZE(banks); bank++) {
                unsigned int cpu = node * 2;

                pi_cpu_writeq(qts, cpu, banks[bank].mask_a, 0);
                pi_cpu_writeq(qts, cpu, banks[bank].mask_b, 0);
                pi_cpu_writeq(qts, cpu, PI_INT_MODIFY, banks[bank].level);
                pi_cpu_readq(qts, cpu, PI_INT_PEND0);
            }
        }
        pi_assert_cpu_causes(qts, 0, 0, 0);

        for (unsigned int node = 0; node < 2; node++) {
            for (unsigned int bank = 0; bank < ARRAY_SIZE(banks); bank++) {
                unsigned int cpu = node * 2;
                unsigned int level = banks[bank].level;
                uint64_t bit = 1ULL << (level % 64);
                uint64_t mask_a = banks[bank].mask_a;
                uint64_t mask_b = banks[bank].mask_b;
                uint32_t cause = banks[bank].cause;

                g_test_message("phase %u node %u bank %u", phase, node, bank);

                /* Masks programmed before the pending bit. */
                pi_cpu_writeq(qts, cpu, mask_a, bit);
                pi_cpu_writeq(qts, cpu, mask_b, bit);
                pi_cpu_writeq(qts, cpu, PI_INT_MODIFY, 0x100 | level);
                g_assert_cmphex(pi_cpu_readq(qts, cpu, banks[bank].pending) &
                                bit, ==, bit);
                pi_assert_cpu_causes(qts, node, cause, cause);
                pi_cpu_writeq(qts, cpu, PI_INT_MODIFY, level);
                pi_cpu_readq(qts, cpu, PI_INT_PEND0);
                g_assert_cmphex(pi_cpu_readq(qts, cpu, banks[bank].pending) &
                                bit, ==, 0);
                pi_assert_cpu_causes(qts, node, 0, 0);

                /* A pending bit remains stored while each slice masks it. */
                pi_cpu_writeq(qts, cpu, mask_a, 0);
                pi_cpu_writeq(qts, cpu, mask_b, 0);
                pi_cpu_writeq(qts, cpu, PI_INT_MODIFY, 0x100 | level);
                pi_assert_cpu_causes(qts, node, 0, 0);
                pi_cpu_writeq(qts, cpu, mask_a, bit);
                pi_assert_cpu_causes(qts, node, cause, 0);
                pi_cpu_writeq(qts, cpu, mask_b, bit);
                pi_assert_cpu_causes(qts, node, cause, cause);
                pi_cpu_writeq(qts, cpu, mask_a, 0);
                pi_assert_cpu_causes(qts, node, 0, cause);
                pi_cpu_writeq(qts, cpu, mask_b, 0);
                pi_assert_cpu_causes(qts, node, 0, 0);
                g_assert_cmphex(pi_cpu_readq(qts, cpu, banks[bank].pending) &
                                bit, ==, bit);
                pi_cpu_writeq(qts, cpu, mask_a, bit);
                pi_assert_cpu_causes(qts, node, cause, 0);

                /* Complete the clear before observing CPU deassertion. */
                pi_cpu_writeq(qts, cpu, PI_INT_MODIFY, level);
                pi_cpu_readq(qts, cpu, PI_INT_PEND0);
                g_assert_cmphex(pi_cpu_readq(qts, cpu, banks[bank].pending) &
                                bit, ==, 0);
                pi_assert_cpu_causes(qts, node, 0, 0);
                pi_cpu_writeq(qts, cpu, mask_b, bit);
                pi_assert_cpu_causes(qts, node, 0, 0);
                pi_cpu_writeq(qts, cpu, mask_a, 0);
                pi_cpu_writeq(qts, cpu, mask_b, 0);
            }
        }
    }
    qtest_quit(qts);
}

static uint32_t cpu_cause(QTestState *qts, unsigned int cpu)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute': 'human-monitor-command', 'arguments': {"
        "'command-line': 'info registers', 'cpu-index': %u}}", cpu);
    const char *field;
    uint32_t cause;

    g_assert_true(qdict_haskey(response, "return"));
    field = strstr(qdict_get_str(response, "return"), "Cause");
    g_assert_nonnull(field);
    g_assert_cmpint(sscanf(field, "Cause %" SCNx32, &cause), ==, 1);
    return cause;
}

/*
 * The profiling comparator reaches each processor as hardware interrupt 3,
 * Cause IP5 (bit 13), the level IRIX's fast clock handler runs at. Only
 * the enabled processor's Cause changes, and acknowledging drops it.
 * The CPU wires stay intact: output interception would replace them.
 */
static void test_the_profiling_comparator_raises_cause_ip5(const void *data)
{
    const uint32_t ip_mask = 0x3f00;
    const uint32_t ip5 = 0x2000;
    QTestState *qts = qtest_init("-M origin200 -smp 2");

    qtest_writeq(qts, HUB_LOCAL + PI_RT_COUNT, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_A, 1);
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_COMPARE, PI_RT_MS);
    g_assert_cmphex(cpu_cause(qts, 0) & ip_mask, ==, 0);
    g_assert_cmphex(cpu_cause(qts, 1) & ip_mask, ==, 0);

    qtest_clock_step(qts, PI_RT_NS_PER_SEC / 1000);
    g_assert_cmphex(cpu_cause(qts, 0) & ip_mask, ==, ip5);
    g_assert_cmphex(cpu_cause(qts, 1) & ip_mask, ==, 0);

    qtest_writeq(qts, HUB_LOCAL + PI_PROF_PENDING_A, 0);
    g_assert_cmphex(cpu_cause(qts, 0) & ip_mask, ==, 0);

    /* The second processor's bit stood pending; enabling it raises IP5. */
    qtest_writeq(qts, HUB_LOCAL + PI_PROF_ENABLE_B, 1);
    g_assert_cmphex(cpu_cause(qts, 1) & ip_mask, ==, ip5);
    g_assert_cmphex(cpu_cause(qts, 0) & ip_mask, ==, 0);

    qtest_quit(qts);
}

static void test_the_xio_link_reports_up(const void *data)
{
    uint64_t link;
    unsigned int state;

    hub_reset();

    link = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    state = (link >> 12) & 3;

    /* Linux drops its probe on a clear high bit; two or three both mean
     * up. */
    g_assert_cmpuint(state, >=, 2);
    g_assert_cmphex(link & (1ULL << 13), ==, 1ULL << 13);

    /* No guest we boot reads this; only this assertion watches it. */
    g_assert_cmphex(link & 0x3fc00000000ULL, ==, 0x3fc00000000ULL);
    g_assert_cmphex(link & 0x3ff0000ULL, ==, 0x3ff0000ULL);
    g_assert_cmphex(link & 0x3fULL, ==, 0xa);
}

static void test_a_guest_cannot_write_the_link_state(const void *data)
{
    hub_reset();

    /* A guest must not be able to tell this machine its link is down. */
    qtest_writeq(qts, HUB_LOCAL + IO_LINK_STATUS, 0);
    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS) >> 12) & 3,
                     >=, 2);

    /* What a guest may change, it changes. */
    qtest_writeq(qts, HUB_LOCAL + IO_LINK_STATUS, 0x15);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS) & 0x3f, ==,
                    0x15);
}

static void test_the_link_log_serves_a_clean_link(const void *data)
{
    hub_reset();

    /* Both LLP error counts zero: the emulated link commits no errors. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_LLP_LOG), ==, 0);

    /*
     * The counts feed the 6.5.30 kernel's error-rate evaluation, so a
     * nonzero write must not seed errors the link never committed.
     */
    qtest_writeq(qts, HUB_LOCAL + IO_LLP_LOG, 0xffff0000ffffULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_LLP_LOG), ==, 0);

    /* The consumer's read-then-write-zero interval close stays clean. */
    qtest_writeq(qts, HUB_LOCAL + IO_LLP_LOG, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_LLP_LOG), ==, 0);
}

static void test_a_guest_can_write_the_link_enabled_bit(const void *data)
{
    uint64_t link;

    hub_reset();

    /* Unset at reset; firmware sets it itself in hubii_llp_enable(). */
    link = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    g_assert_cmphex(link & (1ULL << 10), ==, 0);

    /* Writable on its own. */
    qtest_writeq(qts, HUB_LOCAL + IO_LINK_STATUS, 1ULL << 10);
    link = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    g_assert_cmphex(link & (1ULL << 10), ==, 1ULL << 10);

    /* And nothing else moves: enabled, but never claiming the link came
     * up. */
    qtest_writeq(qts, HUB_LOCAL + IO_LINK_STATUS,
                (1ULL << 10) | (1ULL << 11) | (3ULL << 12));
    link = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    g_assert_cmphex(link & (1ULL << 10), ==, 1ULL << 10);
    g_assert_cmphex(link & (1ULL << 11), ==, 0);
    g_assert_cmpuint((link >> 12) & 3, >=, 2);
}

/* The crossbar's per-link reset, arriving on the XIO link. */
static void hub_link_reset(QTestState *qts)
{
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 1);
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 0);
}

/*
 * The contract puts the link-layer transmit buffer and protocol state into
 * reset and restarts width negotiation. This model holds none of the three,
 * so the link register comes through the pulse untouched: its programmed
 * fields are configuration rather than buffer or protocol state, and the
 * one field that would show renegotiation has no established value to show.
 */
static void test_an_inbound_link_reset_leaves_the_link_alone(const void *data)
{
    uint64_t before;
    uint64_t after;

    hub_reset();

    /*
     * Every writable field away from its reset, all before any is read.
     * The warm-reset bit, 8, is a one-shot that reads zero.
     */
    qtest_writeq(qts, HUB_LOCAL + IO_LINK_STATUS, (1ULL << 10) | 0x15);
    before = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    g_assert_cmphex(before & 0x3fc00000000ULL, ==, 0);
    g_assert_cmphex(before & 0x3ff0000ULL, ==, 0);
    g_assert_cmphex(before & (1ULL << 10), ==, 1ULL << 10);
    g_assert_cmphex(before & (1ULL << 8), ==, 0);
    g_assert_cmphex(before & 0x3fULL, ==, 0x15);

    /* Nothing moves while the line is up. */
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS), ==, before);
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 0);

    /* Nor after it drops. The whole word, so an unnamed field counts too. */
    after = qtest_readq(qts, HUB_LOCAL + IO_LINK_STATUS);
    g_assert_cmphex(after, ==, before);

    /*
     * Named again on this side of the pulse, because the equality above
     * would hold just as well if both reads were wrong the same way. The
     * enable bit is the one that matters most: a Hub reporting its
     * XIO link down is the quietest way to lose a machine, and
     * nothing establishes that a link reset unsets it.
     */
    g_assert_cmphex(after & (1ULL << 10), ==, 1ULL << 10);
    g_assert_cmphex(after & 0x3fc00000000ULL, ==, 0);
    g_assert_cmphex(after & 0x3ff0000ULL, ==, 0);
    g_assert_cmphex(after & 0x3fULL, ==, 0x15);
    g_assert_cmpuint((after >> 12) & 3, >=, 2);
}

/*
 * The rest of the device, register by register. Nothing establishes that an
 * incoming link reset clears any wider part of the I/O interface, the
 * network interface's link is a different link entirely, and the processor
 * interface and memory directory are further away still. A table's
 * job is to catch the handler that reaches them anyway, so it covers all
 * four blocks rather than the one the mistake seems likeliest in.
 *
 * Rows carrying a write are put somewhere other than their power-up value,
 * which the test reads first and enforces, so a handler that resets a row
 * fails as loudly as one that scribbles it. Rows without a write are
 * read-only or computed, where only a scribble can show.
 *
 * Two kinds of register are deliberately absent, because a before-and-after
 * comparison cannot use either: ones that run on their own, which is the
 * real-time counter, and ones that act on being read, which are the
 * vector-status and port-error clearing aliases and the junk-bus UART. A
 * register whose write starts something is carried unwritten instead of
 * dropped, so that its power-up value still stands against a clear.
 */
static const struct {
    const char *name;
    uint64_t offset;
    bool writable;
    uint64_t write;
} hub_block[] = {
    { "widget identification", IO_WIDGET_ID },
    { "widget status", IO_WIDGET_STATUS },
    { "widget control", IO_WIDGET_CONTROL, true, 5 },
    { "link log", IO_LLP_LOG },
    { "scratch 0", IO_SCRATCH_0, true, 0x0000000500f01abcULL },
    { "scratch 1", IO_SCRATCH_1, true, 0x0000000200f01111ULL },
    { "big window 0", IO_BWIN_ENTRY(0), true,
      IO_BWIN_WIDGET(8) | IO_BWIN_SLICE(1) },
    { "big window 1", IO_BWIN_ENTRY(1), true,
      IO_BWIN_WIDGET(9) | IO_BWIN_SLICE(2) },
    { "big window 2", IO_BWIN_ENTRY(2), true,
      IO_BWIN_WIDGET(10) | IO_BWIN_SLICE(3) },
    { "big window 3", IO_BWIN_ENTRY(3), true,
      IO_BWIN_WIDGET(11) | IO_BWIN_SLICE(4) },
    { "big window 4", IO_BWIN_ENTRY(4), true,
      IO_BWIN_WIDGET(12) | IO_BWIN_SLICE(5) },
    { "big window 5", IO_BWIN_ENTRY(5), true,
      IO_BWIN_WIDGET(13) | IO_BWIN_SLICE(6) },
    { "big window 6", IO_BWIN_ENTRY(6), true,
      IO_BWIN_WIDGET(14) | IO_BWIN_SLICE(7) },
    { "crosstalk timeout", IO_XTALK_TIMEOUT, true, 0x5a },
    { "crosstalk prescale", IO_XTALK_PRESCALE, true, 0x123456 },
    { "PIO deallocation", IO_PIO_DEALLOC },
    { "request buffer deallocation", IO_CRB_DEALLOC },
    { "I/O queue depth", IO_IOQ_FIFO_DEPTH },
    { "request buffer management", IO_CRB_MGMT },
    { "request buffer control", IO_CRB_CONTROL },
    { "request buffer C", IO_ICRB_C_BASE },
    /*
     * The lengths carry lines but not the busy bit, so the control stores
     * below launch nothing: a launch runs only from a busy length.
     */
    { "engine 0 length", BTE_LENGTH(0), true, 0x40 },
    { "engine 0 source", BTE_SOURCE(0), true, 0x12345680ULL },
    { "engine 0 destination", BTE_DEST(0), true, 0x23456700ULL },
    { "engine 0 control", BTE_CONTROL(0), true, BTE_CTL_ZFILL },
    { "engine 0 notification", BTE_NOTIFY(0), true, 0x34567800ULL },
    { "engine 0 interrupt", BTE_INTERRUPT(0), true, BTE_INT_LEVEL(0x2a) | 1 },
    { "engine 1 length", BTE_LENGTH(1), true, 0x50 },
    { "engine 1 source", BTE_SOURCE(1), true, 0x45678080ULL },
    { "engine 1 destination", BTE_DEST(1), true, 0x56789000ULL },
    { "engine 1 control", BTE_CONTROL(1), true, BTE_CTL_NOTIFY },
    { "engine 1 notification", BTE_NOTIFY(1), true, 0x67890080ULL },
    { "engine 1 interrupt", BTE_INTERRUPT(1), true, BTE_INT_LEVEL(0x3b) | 2 },
    /* Not written: the node field here moves the machine's own number. */
    { "network status", NI_STATUS },
    /*
     * One bit wide and resetting set, so zero is the only value that is
     * not its power-up value. It is the one row that cannot catch a
     * handler which zeroes it; every other write below is non-zero, so
     * the commonest shape of the mistake (a blanket clear) shows.
     */
    { "network protection", NI_PROTECTION, true, 0 },
    { "network scratch 0", NI_SCRATCH_0, true, 0xfeedfacecafebeefULL },
    { "network scratch 1", NI_SCRATCH_1, true, 0x0123456789abcdefULL },
    { "network diagnostic parameters", NI_DIAG_PARMS, true,
      NI_DIAG_PARMS_MASK },
    { "network port parameters", NI_PORT_PARMS, true, 0x2a5a },
    { "network port error", NI_PORT_ERROR },
    { "network I/O protection", NI_IO_PROTECT, true, 0xffffffffULL },
    /* Writing the parameters launches an operation; reading it does not. */
    { "network vector parameters", NI_VECTOR_PARMS },
    { "network vector", NI_VECTOR, true, 0x1234567890abcdefULL },
    { "network vector data", NI_VECTOR_DATA, true, 0x0fedcba987654321ULL },
    /* Only a vector operation sets this; a nonzero write is discarded. */
    { "network vector status", NI_VECTOR_STATUS },
    { "network vector read data", NI_VECTOR_READ_DATA, true,
      0x5555aaaa5555aaaaULL },
    { "region present", PI_REGION_PRESENT, true, 0x5a5a5a5a5a5a5a5aULL },
    { "processor number", PI_PROCESSOR_NUMBER },
    { "cached-alias size", PI_CALIAS_SIZE, true, PI_CALIAS_SIZE_4K },
    { "error mask A", PI_ERR_MASK_A, true, PI_ERR_MASK },
    { "error spool A", PI_ERR_SPOOL_A, true, 0x12345678 & PI_ERR_SPOOL_MASK },
    { "error spool size", PI_ERR_SPOOL_SIZE, true, PI_ERR_SPOOL_SIZE_MASK },
    { "real-time local control", PI_RT_LOCAL_CTRL, true,
      PI_RT_LOCAL_CTRL_MASK },
    { "slot identity", MD_SLOT_ID_USTAT },
    { "directory configuration", MD_CONFIG, true, 0x0012345678abcdefULL },
    { "directory performance counter", MD_PERF_CNT0, true, 0xabcde },
    /*
     * Unwritten rather than absent: every write here arms a slot timer, so
     * a written row would be a runs-on-its-own row in disguise. Its
     * power-up value is not zero, so the row still fails a handler that
     * clears it, as this is the shape this block would be cleared in.
     */
    { "one-wire master", MD_ONEWIRE },
};

/* Both routing tables whole: a sampled entry is one a scribble hides in. */
#define NI_META_ROUTES  32
#define NI_LOCAL_ROUTES 16
#define NI_ROUTES       (NI_META_ROUTES + NI_LOCAL_ROUTES)

static uint64_t route_offset(unsigned int i)
{
    return i < NI_META_ROUTES ? NI_META_TABLE + i * 8
                              : NI_LOCAL_TABLE + (i - NI_META_ROUTES) * 8;
}

/* Four bits per entry, so never zero: zero is the power-up value. */
static uint64_t route_value(unsigned int i)
{
    return 1 + (i % 15);
}

static void test_an_inbound_link_reset_leaves_the_block_alone(const void *data)
{
    uint64_t power_up[ARRAY_SIZE(hub_block)];
    uint64_t before[ARRAY_SIZE(hub_block)];
    uint64_t route_before[NI_ROUTES];
    uint64_t route_power_up[NI_ROUTES];
    unsigned int i;

    hub_reset();

    /* What every row powers up as, before anything has written one. */
    for (i = 0; i < ARRAY_SIZE(hub_block); i++) {
        power_up[i] = qtest_readq(qts, HUB_LOCAL + hub_block[i].offset);
    }
    for (i = 0; i < NI_ROUTES; i++) {
        route_power_up[i] = qtest_readq(qts, HUB_LOCAL + route_offset(i));
    }

    for (i = 0; i < ARRAY_SIZE(hub_block); i++) {
        if (hub_block[i].writable) {
            qtest_writeq(qts, HUB_LOCAL + hub_block[i].offset,
                         hub_block[i].write);
        }
    }
    for (i = 0; i < NI_ROUTES; i++) {
        qtest_writeq(qts, HUB_LOCAL + route_offset(i), route_value(i));
    }

    for (i = 0; i < ARRAY_SIZE(hub_block); i++) {
        before[i] = qtest_readq(qts, HUB_LOCAL + hub_block[i].offset);
        if (!hub_block[i].writable) {
            continue;
        }
        /* The write took ... */
        if (before[i] != hub_block[i].write) {
            g_error("%s did not take its write: 0x%" PRIx64 " reads 0x%"
                    PRIx64, hub_block[i].name, hub_block[i].write, before[i]);
        }
        /* ... and left the row somewhere a reset would move it away from. */
        if (before[i] == power_up[i]) {
            g_error("%s is written to its own power-up value 0x%" PRIx64
                    ", so a handler resetting it would pass",
                    hub_block[i].name, power_up[i]);
        }
    }
    for (i = 0; i < NI_ROUTES; i++) {
        route_before[i] = qtest_readq(qts, HUB_LOCAL + route_offset(i));
        g_assert_cmphex(route_before[i], ==, route_value(i));
        /* The same guard the named rows get, rather than an argument. */
        if (route_before[i] == route_power_up[i]) {
            g_error("route %u is written to its own power-up value 0x%"
                    PRIx64 ", so a handler resetting it would pass",
                    i, route_power_up[i]);
        }
    }

    hub_link_reset(qts);

    for (i = 0; i < ARRAY_SIZE(hub_block); i++) {
        uint64_t after = qtest_readq(qts, HUB_LOCAL + hub_block[i].offset);

        /* Named, because "a register moved" does not say which one. */
        if (after != before[i]) {
            g_error("%s moved across the link reset: 0x%" PRIx64
                    " became 0x%" PRIx64,
                    hub_block[i].name, before[i], after);
        }
    }
    for (i = 0; i < NI_ROUTES; i++) {
        uint64_t after = qtest_readq(qts, HUB_LOCAL + route_offset(i));

        if (after != route_before[i]) {
            g_error("%s route %u moved across the link reset: 0x%" PRIx64
                    " became 0x%" PRIx64,
                    i < NI_META_ROUTES ? "meta" : "local",
                    i < NI_META_ROUTES ? i : i - NI_META_ROUTES,
                    route_before[i], after);
        }
    }
}

/*
 * The pulse arrives and says what it cannot model. The line is worth more
 * than the silence would be: the contract establishes an effect on state
 * this model does not represent, and a reader of the log has to be able to
 * tell that from a line that never reached anything.
 */
static void test_an_inbound_link_reset_says_what_it_cannot_model(const void *d)
{
    g_autofree char *quiet = g_strdup_printf("%s/sn0-link-reset-down-XXXXXX",
                                             g_get_tmp_dir());
    g_autofree char *loud = g_strdup_printf("%s/sn0-link-reset-up-XXXXXX",
                                            g_get_tmp_dir());
    g_autofree char *said = NULL;
    g_autofree char *silent = NULL;
    QTestState *qts;
    int fd;

    fd = g_mkstemp(quiet);
    g_assert_cmpint(fd, >=, 0);
    close(fd);
    fd = g_mkstemp(loud);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    /* The line is the rising edge's; a falling edge alone says nothing. */
    qts = qtest_initf("-M origin200 -d unimp -D %s", quiet);
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(quiet, &silent, NULL, NULL));
    g_assert_null(strstr(silent, "inbound link reset"));

    qts = qtest_initf("-M origin200 -d unimp -D %s", loud);
    qtest_set_irq_in(qts, "/machine/node0/hub", "link-reset", 0, 1);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(loud, &said, NULL, NULL));
    g_assert_nonnull(strstr(said, "sgi-hub: inbound link reset; nothing "
                                  "this model holds changes"));

    g_assert_cmpint(g_unlink(quiet), ==, 0);
    g_assert_cmpint(g_unlink(loud), ==, 0);
}

static void test_the_hub_identifies_itself_on_the_crossbar(const void *data)
{
    uint64_t id;
    QTestState *custom;

    hub_reset();
    id = qtest_readq(qts, HUB_LOCAL + IO_WIDGET_ID);

    /* Present and identifiable to anything walking the crossbar. */
    g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc101);
    g_assert_cmpuint((id >> 28) & 0xf, !=, 0);

    /* The low bit is the XIO contract's, inherited deliberately. */
    g_assert_cmphex(id & 1, ==, 1);

    /* The two sources disagree, so what is asserted is the machine's
     * choice. */
    custom = qtest_init("-M origin200 -global sgi-hub.manufacturer=0x24");
    id = qtest_readq(custom, HUB_LOCAL + IO_WIDGET_ID);
    g_assert_cmphex((id >> 1) & 0x7ff, ==, 0x24);
    g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc101);

    qtest_quit(custom);
}

static void test_model_revisions_survive_reset(const void *data)
{
    /* Graphics-capable module: the master node's Hub is code 5, Hub 2.3. */
    QTestState *qts = qtest_init("-M origin2000");

    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + NI_STATUS) >> 4) & 0xf,
                     ==, 5);
    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + IO_WIDGET_ID) >> 28) & 0xf,
                     ==, 1);
    qtest_system_reset(qts);
    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + NI_STATUS) >> 4) & 0xf,
                     ==, 5);
    g_assert_cmpuint((qtest_readq(qts, HUB_LOCAL + IO_WIDGET_ID) >> 28) & 0xf,
                     ==, 1);
    qtest_quit(qts);
}

static void test_the_widget_control_reset_values(const void *data)
{
    uint64_t control;

    hub_reset();

    control = qtest_readq(qts, HUB_LOCAL + IO_WIDGET_CONTROL);

    /* Widget 1, the address map's counterpart; no guest reads it. */
    g_assert_cmphex(control & 0xf, ==, 1);

    /* And the crossbar credit, the other reset value that is not zero. */
    g_assert_cmphex((control >> 13) & 7, ==, 2);

    /* Nothing to report; bit 4 is undefined in SGI's table. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_WIDGET_STATUS), ==, 0);

    /* Firmware clears this at power-on; all ones so a refusal is measured. */
    qtest_writeq(qts, HUB_LOCAL + IO_WIDGET_STATUS, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_WIDGET_STATUS), ==, 0);
}

static void test_the_crosstalk_timeouts(const void *data)
{
    hub_reset();

    /* Linux's first two writes must be accepted at reset, with no unlock. */
    qtest_writeq(qts, HUB_LOCAL + IO_XTALK_PRESCALE, 0x800);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_XTALK_PRESCALE), ==, 0x800);

    qtest_writeq(qts, HUB_LOCAL + IO_XTALK_TIMEOUT, 0xff);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_XTALK_TIMEOUT), ==, 0xff);
}

/*
 * The I/O interface's access protection, widget access, device error mask,
 * interrupt destination and error-shutdown enables: stored at their reset
 * values and widths, and put back by a reset. Nothing enforces them, so the
 * checks are storage only.
 */
#define IO_LOCAL_ACCESS     0x400100
#define IO_ACCESS_OVERRIDE  0x400108
#define IO_OUTBOUND_ACCESS  0x400110
#define IO_INBOUND_ACCESS   0x400118
#define IO_DEVICE_ERR_MASK  0x400120
#define IO_INT_DEST         0x400138
#define IO_MISC_ENABLE      0x4001e8

static void test_io_access_registers(const void *data)
{
    static const struct {
        uint64_t offset;
        uint64_t reset;
        uint64_t kept;
    } regs[] = {
        { IO_LOCAL_ACCESS, ~0ULL, ~0ULL },
        { IO_OUTBOUND_ACCESS, 0, 0xff01 },
        { IO_INBOUND_ACCESS, 0, 0xff01 },
        { IO_DEVICE_ERR_MASK, ~0ULL, ~0ULL },
        { IO_INT_DEST, 0, 0x1101ff7f },
        /* A write-only action and three shutdown flags never set. */
        { IO_MISC_ENABLE, 0, 0 },
    };
    unsigned int i;

    hub_reset();
    for (i = 0; i < ARRAY_SIZE(regs); i++) {
        uint64_t at = HUB_LOCAL + regs[i].offset;

        g_assert_cmphex(qtest_readq(qts, at), ==, regs[i].reset);
        /* Reserved bits drop, the rest store. */
        qtest_writeq(qts, at, 0x5555555555555555ULL);
        g_assert_cmphex(qtest_readq(qts, at), ==,
                        0x5555555555555555ULL & regs[i].kept);
        qtest_writeq(qts, at, ~0ULL);
        g_assert_cmphex(qtest_readq(qts, at), ==, regs[i].kept);
    }

    /* The override takes the password and keeps nothing. */
    qtest_writeq(qts, HUB_LOCAL + IO_ACCESS_OVERRIDE, 0x53474972756c6573ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_ACCESS_OVERRIDE), ==, 0);

    hub_reset();
    for (i = 0; i < ARRAY_SIZE(regs); i++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + regs[i].offset), ==,
                        regs[i].reset);
    }
}

static void test_io_scratch_registers(const void *data)
{
    hub_reset();

    /* Masked storage; both public sources agree on the mask. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_1), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + IO_SCRATCH_0, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_0), ==,
                    IO_SCRATCH_MASK);

    qtest_writeq(qts, HUB_LOCAL + IO_SCRATCH_1, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_1), ==,
                    IO_SCRATCH_MASK);

    /* The two are independent storage, not aliases of one register. */
    qtest_writeq(qts, HUB_LOCAL + IO_SCRATCH_0, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + IO_SCRATCH_1), ==,
                    IO_SCRATCH_MASK);
}

static void test_network_scratch_registers(const void *data)
{
    hub_reset();

    /* Identity and discovery state; an unimplemented zero looks headless. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_1), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + NI_SCRATCH_0, 0x0123456789abcdefULL);
    qtest_writeq(qts, HUB_LOCAL + NI_SCRATCH_1, 0xfedcba9876543210ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_0), ==,
                    0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_SCRATCH_1), ==,
                    0xfedcba9876543210ULL);
}

static uint64_t vector_operation(QTestState *qts, uint64_t hub,
                                 uint64_t address, uint64_t type)
{
    uint64_t parms = (123ULL << NVP_PIOID_SHIFT) |
                     (45ULL << NVP_WRITEID_SHIFT) | address | type;

    qtest_writeq(qts, hub + NI_VECTOR, 0);
    qtest_writeq(qts, hub + NI_VECTOR_PARMS, parms);
    return qtest_readq(qts, hub + NI_VECTOR_STATUS);
}

static void inject_port_errors(QTestState *qts, uint64_t errors)
{
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{"
        "'path':'/machine/peripheral/hub-errors',"
        "'property':'port-errors','value':%llu}}",
        (unsigned long long)errors);
}

static void test_vector_pio_reaches_the_direct_peer(const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t status;

    /*
     * The vector operation under test never needs node 1 numbered. It
     * addresses the peer by route, not by node. Only this test's own
     * planting and checking through the node-qualified stride does.
     */
    sn0_program_nasid(qts, 1);

    qtest_writeq(qts, node1 + NI_SCRATCH_0, 0x0123456789abcdefULL);
    status = vector_operation(qts, node0, NI_SCRATCH_0, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==,
                    0x0123456789abcdefULL);

    qtest_readq(qts, node0 + NI_VECTOR_CLEAR);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_STATUS) & NVS_VALID,
                    ==, 0);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0xfedcba9876543210ULL);
    status = vector_operation(qts, node0, NI_SCRATCH_1, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_SCRATCH_1), ==,
                    0xfedcba9876543210ULL);

    qtest_writeq(qts, node1 + NI_SCRATCH_1, 0);
    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x1122334455667788ULL);
    status = vector_operation(qts, node0, NI_SCRATCH_1, PIOTYPE_EXCHANGE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_EXCHANGE);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 0);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_SCRATCH_1), ==,
                    0x1122334455667788ULL);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x8877665544332211ULL);
    vector_operation(qts, node0, NI_SCRATCH_1, PIOTYPE_EXCHANGE);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==,
                    0x1122334455667788ULL);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_SCRATCH_1), ==,
                    0x1122334455667788ULL);

    g_assert_cmphex(qtest_readq(qts, node1 + NI_LOCAL_TABLE), ==, 0);
    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x1b);
    status = vector_operation(qts, node0, NI_LOCAL_TABLE, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_LOCAL_TABLE), ==, 0xb);

    status = vector_operation(qts, node0, NI_LOCAL_TABLE, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 0xb);

    g_assert_cmphex(qtest_readq(qts, node1 + NI_META_TABLE_LAST), ==, 0);
    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x16);
    status = vector_operation(qts, node0, NI_META_TABLE_LAST, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_META_TABLE_LAST), ==, 6);
}

/*
 * No peer: nothing latches and the poll times out. This is a model choice for
 * an unobserved case, not verified silicon behavior.
 */
static void test_vector_launch_with_no_fabric_stays_silent(const void *data)
{
    uint64_t status;

    hub_reset();

    status = vector_operation(qts, HUB_LOCAL, NI_SCRATCH_0, PIOTYPE_READ);
    g_assert_cmphex(status & NVS_VALID, ==, 0);

    /* Nothing latched at all, not merely a status with valid clear. */
    qtest_writeq(qts, HUB_LOCAL + NI_VECTOR_DATA, 0x0123456789abcdefULL);
    status = vector_operation(qts, HUB_LOCAL, NI_SCRATCH_1, PIOTYPE_WRITE);
    g_assert_cmphex(status, ==, 0);
}

/*
 * The LLP port registers, through plain PIO. The parameters register is
 * sixteen-bit storage whose reset value carries the null-packet timeout
 * in bits 15:10 and the maximum burst in bits 9:0; the error register
 * and its clearing alias read zero as this machine's stated modeling
 * choice: the hardware leaves the register undefined at reset and no
 * fabric exists here to latch an error. Reading the clearing alias
 * neither faults nor changes anything.
 */
static void test_llp_port_registers(const void *data)
{
    uint64_t parms;

    hub_reset();

    parms = qtest_readq(qts, HUB_LOCAL + NI_PORT_PARMS);

    g_assert_cmphex(parms, ==, NI_PORT_PARMS_RESET);
    g_assert_cmphex((parms >> 10) & 0x3f, ==, 6);
    g_assert_cmphex(parms & 0x3ff, ==, 0x3f0);

    /* Sixteen-bit storage: the write keeps its low word and no more. */
    qtest_writeq(qts, HUB_LOCAL + NI_PORT_PARMS, 0xabcd5a5aULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_PARMS), ==,
                    0x5a5a);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR_CLEAR),
                    ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PORT_ERROR), ==, 0);
}

static void test_llp_port_error_clear_contract(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4 "
        "-device sgi-hub-test,id=hub-errors,hub=/machine/node1/hub");
    const uint64_t node0 = HUB_BY_NODE;
    const uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t errors = (UINT64_C(1) << 37) | (UINT64_C(1) << 34) |
                      UINT64_C(0x12345678);
    uint64_t status;

    sn0_program_nasid(qts, 1);
    inject_port_errors(qts, errors);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PORT_ERROR), ==, errors);

    /* A half-width W1C write must not clear the untouched half. */
    qtest_writel(qts, node1 + NI_PORT_ERROR, 1U << 5);
    errors &= ~(UINT64_C(1) << 37);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PORT_ERROR), ==, errors);
    qtest_writel(qts, node1 + NI_PORT_ERROR + 4, 0x12340000);
    errors &= ~UINT64_C(0x12340000);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PORT_ERROR), ==, errors);

    status = vector_operation(qts, node0, NI_PORT_ERROR_CLEAR,
                              PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==,
                    errors);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PORT_ERROR), ==, 0);

    qtest_quit(qts);
}

static void test_routed_reply_error_count_saturates(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -smp 8 -m 256M "
        "-device sgi-hub-test,id=hub-errors,hub=/machine/node0/hub");
    const uint64_t node0 = HUB_BY_NODE;
    uint64_t status;

    inject_port_errors(qts, UINT64_C(0xfe) << NI_PORT_CHECK_ERROR_SHIFT);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, RR_SEND_ERROR(5));
    status = vector_operation(qts, node0, RR_DIAG_PARMS, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);

    status = vector_operation(qts, node0, RR_SCRATCH_REG1, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_PORT_ERROR) &
                    NI_PORT_CHECK_ERROR_MASK, ==,
                    UINT64_C(0xff) << NI_PORT_CHECK_ERROR_SHIFT);

    status = vector_operation(qts, node0, RR_SCRATCH_REG1, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_PORT_ERROR) &
                    NI_PORT_CHECK_ERROR_MASK, ==,
                    UINT64_C(0xff) << NI_PORT_CHECK_ERROR_SHIFT);

    qtest_quit(qts);
}

/*
 * The same three registers through the remote vector decode. The stock
 * PROM's link diagnostic vector-reads the peer hub's port error
 * register; a decoder that rejects it answers with the address-error
 * completion, which the diagnostic counts as a link error on every
 * two-chassis boot. Success completions with the right data are the
 * pin.
 */
static void test_llp_port_registers_answer_the_vector_decode(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t status;

    status = vector_operation(qts, node0, NI_PORT_ERROR, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 0);

    status = vector_operation(qts, node0, NI_PORT_ERROR_CLEAR,
                              PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 0);

    status = vector_operation(qts, node0, NI_PORT_PARMS, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==,
                    NI_PORT_PARMS_RESET);
}

/*
 * A vector write lands only on a row that can store. The port error register
 * takes the write and stores nothing. The register is writable, and no
 * fabric here ever latches a count for the write to clear. Its
 * clearing alias, which no source documents as writable, rejects the write
 * the way an undecoded register does. Before the decode checked what a row
 * can store, both writes fell through the raw store to state offset zero and
 * corrupted the target hub's object header behind a success completion.
 */
static void test_vector_writes_land_only_on_rows_that_store(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t status;

    sn0_program_nasid(qts, 1);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, ~0ULL);
    status = vector_operation(qts, node0, NI_PORT_ERROR, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PORT_ERROR), ==, 0);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, ~0ULL);
    status = vector_operation(qts, node0, NI_PORT_ERROR_CLEAR,
                              PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | NVS_ADDRESS_ERROR);
}

/*
 * The PIO-protection register, through plain PIO: full-width storage the
 * model never consults, resetting all ones (one permissive bit per region).
 * The override register beside it is write-only, and its only documented
 * semantic is the password unlock, a no-op on a model that never enforces the
 * protection: the write is accepted and stores nothing.
 */
static void test_io_protect_registers(const void *data)
{
    hub_reset();

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_IO_PROTECT), ==,
                    ~0ULL);

    qtest_writeq(qts, HUB_LOCAL + NI_IO_PROTECT, 0x0123456789abcdefULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_IO_PROTECT), ==,
                    0x0123456789abcdefULL);

    /* The unlock is accepted and stores nothing beside it. */
    qtest_writeq(qts, HUB_LOCAL + NI_IO_PROT_OVRRD, NI_PROT_PASSWORD);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_IO_PROTECT), ==,
                    0x0123456789abcdefULL);
}

/*
 * The same two registers through the remote vector decode. The stock
 * PROM's link diagnostic's FIRST vector operation is a write of the
 * peer's PIO-protection register, granting itself cross-link PIO
 * access; with the register undecoded on the vector path the
 * completion carries the address-error response the diagnostic counts
 * as a phantom link error. The override's vector read stays rejected:
 * the register is write-only, so the read keeps the undecoded
 * register's answer.
 */
static void test_io_protect_registers_answer_the_vector_decode(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t status;

    sn0_program_nasid(qts, 1);

    status = vector_operation(qts, node0, NI_IO_PROTECT, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==,
                    ~0ULL);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0xfedcba9876543210ULL);
    status = vector_operation(qts, node0, NI_IO_PROTECT, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_IO_PROTECT), ==,
                    0xfedcba9876543210ULL);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, NI_PROT_PASSWORD);
    status = vector_operation(qts, node0, NI_IO_PROT_OVRRD,
                              PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);

    /* A non-password write's effect is unstated; it still completes. */
    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x1234);
    status = vector_operation(qts, node0, NI_IO_PROT_OVRRD,
                              PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);

    status = vector_operation(qts, node0, NI_IO_PROT_OVRRD,
                              PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | NVS_ADDRESS_ERROR);
}

/*
 * The protection-configuration register: one bit that permits reset,
 * resetting permissive. Storage the model never consults. The
 * port-reset path must not require it armed, because Linux never arms
 * it. OpenBSD arms it before rebooting, so it must store and
 * read back.
 */
static void test_protection_config_register(const void *data)
{
    hub_reset();

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PROTECTION), ==, 1);

    qtest_writeq(qts, HUB_LOCAL + NI_PROTECTION, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PROTECTION), ==, 0);

    /* One-bit storage. */
    qtest_writeq(qts, HUB_LOCAL + NI_PROTECTION, 0xffULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_PROTECTION), ==, 1);
}

/*
 * The diagnostic-parameters register: nineteen bits of link fault injection
 * and tuning this machine stores and never acts on. No reset value is
 * specified for the port-timeout bit and no nonzero reset is specified for
 * the rest, so reading zero at reset is the model's stated choice, the
 * port-error precedent.
 */
static void test_diag_parms_register(const void *data)
{
    hub_reset();

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_DIAG_PARMS), ==, 0);

    /* Nineteen-bit storage. */
    qtest_writeq(qts, HUB_LOCAL + NI_DIAG_PARMS, 0xfffa5a5aULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_DIAG_PARMS), ==,
                    0xfffa5a5aULL & NI_DIAG_PARMS_MASK);
}

/*
 * Both registers through the remote vector decode. IRIX 6.5.30's
 * fail-soft burst vector-reads the diagnostic parameters twice and
 * vector-writes them once at every boot; on a two-chassis machine
 * those launches reach the real peer, and an address-error completion
 * there is a phantom failure in the OS rather than the PROM's
 * diagnostic.
 */
static void test_ni_config_registers_answer_the_vector_decode(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t status;

    sn0_program_nasid(qts, 1);

    status = vector_operation(qts, node0, NI_PROTECTION, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 1);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0);
    status = vector_operation(qts, node0, NI_PROTECTION, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_PROTECTION), ==, 0);

    status = vector_operation(qts, node0, NI_DIAG_PARMS, PIOTYPE_READ);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_READ);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_READ_DATA), ==, 0);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, 0x1041);
    status = vector_operation(qts, node0, NI_DIAG_PARMS, PIOTYPE_WRITE);
    g_assert_cmphex(status & (NVS_VALID | NVS_TYPE_MASK), ==,
                    NVS_VALID | PIOTYPE_WRITE);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_DIAG_PARMS), ==, 0x1041);
}

/*
 * A half read of a read-to-clear register is unobserved on hardware; the
 * conservative choice pinned here is that only a full-width read clears.
 */
static void test_a_32_bit_vector_clear_read_leaves_the_status(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t status;

    status = vector_operation(qts, node0, NI_SCRATCH_0, PIOTYPE_READ);
    g_assert_cmphex(status & NVS_VALID, ==, NVS_VALID);

    /* Each half read returns its half and clears nothing. */
    g_assert_cmphex(qtest_readl(qts, node0 + NI_VECTOR_CLEAR), ==,
                    status >> 32);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_STATUS), ==, status);
    g_assert_cmphex(qtest_readl(qts, node0 + NI_VECTOR_CLEAR + 4), ==,
                    (uint32_t)status);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_STATUS), ==, status);

    /* The full-width read is the clear. */
    qtest_readq(qts, node0 + NI_VECTOR_CLEAR);
    g_assert_cmphex(qtest_readq(qts, node0 + NI_VECTOR_STATUS) & NVS_VALID,
                    ==, 0);
}

/* Route tables must clear on a later reset, not only at power-on. */
static void test_network_routes_reset_to_zero(const void *data)
{
    hub_reset();

    qtest_writeq(qts, HUB_LOCAL + NI_LOCAL_TABLE, 0x1b);
    qtest_writeq(qts, HUB_LOCAL + NI_META_TABLE_LAST, 0x16);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_LOCAL_TABLE), ==, 0xb);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_META_TABLE_LAST), ==, 6);

    qtest_system_reset(qts);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_LOCAL_TABLE), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + NI_META_TABLE_LAST), ==, 0);
}

static void test_stock_prom_hubs_start_unnumbered(const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node0 = HUB_BY_NODE;
    uint64_t node1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t peer_status;
    uint64_t status;

    g_assert_cmphex(qtest_readq(qts, node0 + NI_STATUS) & NI_NODE_MASK,
                    ==, 0);

    /*
     * The peer's own field: while it is unnumbered no qualified address
     * reaches it, so the instrument is a vector read over the link.
     */
    status = vector_operation(qts, node0, NI_STATUS, PIOTYPE_READ);
    g_assert_cmphex(status & NVS_TARGET_MASK, ==, 0);
    peer_status = qtest_readq(qts, node0 + NI_VECTOR_READ_DATA);
    g_assert_cmphex(peer_status & NI_NODE_MASK, ==, 0);

    qtest_writeq(qts, node0 + NI_VECTOR_DATA, peer_status | (1ULL << 8));
    status = vector_operation(qts, node0, NI_STATUS, PIOTYPE_WRITE);
    g_assert_cmphex(status & NVS_TARGET_MASK, ==,
                    1ULL << NVS_TARGET_SHIFT);
    g_assert_cmphex(qtest_readq(qts, node1 + NI_STATUS) & NI_NODE_MASK,
                    ==, 1ULL << 8);

    status = vector_operation(qts, node0, NI_STATUS, PIOTYPE_READ);
    g_assert_cmphex(status & NVS_TARGET_MASK, ==, 1ULL << NVS_TARGET_SHIFT);
}

/*
 * The claim decode: a Hub answers the node-qualified stride whose number
 * equals its programmed node number, not its board position. These tests
 * read through a processor's own address space because the claim overlays are
 * per-view, so the always-correct global space cannot substitute for it.
 * The processor must be named in the same request: each
 * human-monitor-command gets its own monitor, so an "xp" after a separate
 * "cpu" command reads processor zero forever. Unlike the qtest protocol,
 * this path also surfaces a failed completion, as "Cannot access memory".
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
    if (!qdict_haskey(response, "return")) {
        g_autoptr(GString) text = qobject_to_json(QOBJECT(response));

        g_error("%s failed: %s", command, text->str);
    }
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

/* Node 1's processor slice A: processors 0-1 are node 0's. */
#define NODE1_CPU 2

/* Distinguishable plants for the link-diagnostics store, 19 bits wide. */
#define DIAG_PLANT_NODE0 0x10001ULL
#define DIAG_PLANT_NODE1 0x20002ULL

/* Clear of the firmware structures, the promdata window and the PROM copy. */
#define MEM_PROBE        0x00800000ULL
#define MEM_PLANT_NODE0  0x1111222233334444ULL
#define MEM_PLANT_NODE1  0x5555666677778888ULL

/*
 * A node-qualified Hub register access resolves by the programmed node
 * number. Reprogramming node 1's Hub to zero (the value every Hub resets
 * to under a stock PROM) must make a node-zero-qualified access from
 * node 1's processor land on node 1's own Hub, exactly as each node's
 * pre-assignment self-addressed init requires; restoring the real number
 * must send the same access back to the peer.
 */
static void test_qualified_window_follows_the_programmed_number(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t hub0 = HUB_BY_NODE;
    uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;

    /* No PROM ran; numbered at the real numbers the way it would have. */
    sn0_program_nasid(qts, 1);

    /* Distinguishable state in each Hub, planted by board position. */
    qtest_writeq(qts, HUB_LOCAL + NI_DIAG_PARMS, DIAG_PLANT_NODE0);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_DIAG_PARMS,
                 DIAG_PLANT_NODE1);

    /* Seeded at the real numbers, the claim is the static placement. */
    g_assert_cmphex(cpu_view_word64(qts, 0, hub0 + NI_DIAG_PARMS), ==,
                    DIAG_PLANT_NODE0);
    g_assert_cmphex(cpu_view_word64(qts, 0, hub1 + NI_DIAG_PARMS), ==,
                    DIAG_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub0 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE0);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub1 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE1);

    /* Node 1's Hub renumbered to zero: the stock PROM's reset state. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, 0);

    /* Node 1's processor now reaches its own Hub through node zero. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub0 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE1);
    /* And its own Hub's status shows the renumbering took. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub0 + NI_STATUS) &
                    NI_NODE_MASK, ==, 0);
    /* Node 0's Hub still claims zero for its own processors. */
    g_assert_cmphex(cpu_view_word64(qts, 0, hub0 + NI_DIAG_PARMS), ==,
                    DIAG_PLANT_NODE0);

    /* The real number restored: the same address reaches the peer again. */
    sn0_program_nasid(qts, 1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub0 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE0);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub1 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE1);
}

/*
 * A stride claimed by neither Hub fails rather than reaching either.
 * Discovery counts on a probe of an absent node not completing. The
 * failure is not sticky.
 */
static void test_unclaimed_node_number_fails(const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;
    uint64_t value;

    /* No PROM ran; number it first so the plant below can land at all. */
    sn0_program_nasid(qts, 1);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_DIAG_PARMS,
                 DIAG_PLANT_NODE1);

    /* Both Hubs at zero: node-one-qualified addresses name no Hub. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, 0);
    g_assert_false(cpu_view_readq(qts, NODE1_CPU, hub1 + NI_DIAG_PARMS,
                                  &value));
    g_assert_false(cpu_view_readq(qts, 0, hub1 + NI_DIAG_PARMS, &value));

    /* Not sticky: reclaimed over the link, the address answers again. */
    sn0_program_nasid(qts, 1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, hub1 + NI_DIAG_PARMS),
                    ==, DIAG_PLANT_NODE1);
}

/*
 * The memory windows follow the same claim: a node-qualified memory read
 * never returns the other node's word, in any programmed-number state.
 * The complement of the address-map suite's two-node agreement case.
 * Node-field-zero reads from node 1's own processor stay inside the
 * reset-size cached-alias window, which names the reader's node in
 * every programmed-number state.
 */
static void test_qualified_memory_follows_the_programmed_number(
    const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t value;

    /* No PROM ran; number it first so the plant below can land at all. */
    sn0_program_nasid(qts, 1);

    /* A distinct word in each node's memory, planted by board position. */
    qtest_writeq(qts, MEM_PROBE, MEM_PLANT_NODE0);
    qtest_writeq(qts, NODE_STRIDE + MEM_PROBE, MEM_PLANT_NODE1);

    /* Seeded at the real numbers, every view agrees with the placement. */
    g_assert_cmphex(cpu_view_word64(qts, 0, MEM_PROBE), ==,
                    MEM_PLANT_NODE0);
    g_assert_cmphex(cpu_view_word64(qts, 0, NODE_STRIDE + MEM_PROBE), ==,
                    MEM_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, NODE_STRIDE + MEM_PROBE),
                    ==, MEM_PLANT_NODE1);

    /*
     * Node 1's Hub at zero: its early init addresses its own memory as
     * node zero, and node one's stride names no Hub at all.
     */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, 0);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, MEM_PROBE), ==,
                    MEM_PLANT_NODE1);
    g_assert_false(cpu_view_readq(qts, NODE1_CPU, NODE_STRIDE + MEM_PROBE,
                                  &value));
    g_assert_false(cpu_view_readq(qts, 0, NODE_STRIDE + MEM_PROBE, &value));

    /* The real number restored: the qualified stride reaches node 1. */
    sn0_program_nasid(qts, 1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, NODE_STRIDE + MEM_PROBE),
                    ==, MEM_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, 0, NODE_STRIDE + MEM_PROBE), ==,
                    MEM_PLANT_NODE1);
}

/*
 * The offset node 1's firmware walks the master's configuration table at,
 * in its node-field-zero form: below the reset-size window, above every
 * smaller one. The low probe sits under even the smallest window.
 */
#define CALIAS_PROBE            0x01b00000ULL
#define CALIAS_LOW_PROBE        0x00000ff8ULL
#define CALIAS_PLANT_NODE0      0xaaaa0000000c0de0ULL
#define CALIAS_PLANT_NODE1      0xbbbb1111111c0de1ULL
#define CALIAS_LOW_PLANT_NODE0  0xcccc2222222c0de2ULL
#define CALIAS_LOW_PLANT_NODE1  0xdddd3333333c0de3ULL

/* Both nodes' words at both probes; the plants ride the claimed strides. */
static void calias_plant_both_nodes(QTestState *qts)
{
    sn0_program_nasid(qts, 1);
    qtest_writeq(qts, CALIAS_PROBE, CALIAS_PLANT_NODE0);
    qtest_writeq(qts, NODE_STRIDE + CALIAS_PROBE, CALIAS_PLANT_NODE1);
    qtest_writeq(qts, CALIAS_LOW_PROBE, CALIAS_LOW_PLANT_NODE0);
    qtest_writeq(qts, NODE_STRIDE + CALIAS_LOW_PROBE,
                 CALIAS_LOW_PLANT_NODE1);
}

/*
 * The cached-alias size bounds the nameless local memory window: within
 * it a node-field-zero access names the reader's own node, beyond it the
 * access belongs to whichever Hub claims node number zero. An unbounded
 * window is the measured two-node defect: node 1's firmware, walking the
 * master's configuration table through the zero-field form, read its own
 * table instead and copied its own sentinel over the master's record.
 */
static void test_the_calias_bounds_the_nameless_memory_window(
    const void *data)
{
    QTestState *qts = hub_dual_reset();

    calias_plant_both_nodes(qts);

    /* At the reset size the probe is inside the window: the reader's own. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);

    /* Shrunk to 4 KiB, the same access reaches the claimant of zero. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_4K);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE0);

    /* One register serves both of the node's processor views. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU + 1, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE0);

    /* Inside the shrunken window the access never leaves the node. */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_LOW_PROBE), ==,
                    CALIAS_LOW_PLANT_NODE1);

    /* Node 1's register does not move node 0's window. */
    g_assert_cmphex(cpu_view_word64(qts, 0, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE0);

    /*
     * The destination side of the observed copy (the node-one-qualified
     * form) still names node 1: the bound must not overshoot into the
     * claimed strides.
     */
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    NODE_STRIDE + CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
}

/* The boundary follows the size code, and reset restores the full window. */
static void test_the_calias_window_tracks_the_register(const void *data)
{
    QTestState *qts = hub_dual_reset();

    calias_plant_both_nodes(qts);

    /* At 32 MiB the probe is inside; one step down puts it outside. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_32M);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_16M);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE0);

    /* Disabled, even the lowest addresses belong to the claimant of zero. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE, 0);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_LOW_PROBE), ==,
                    CALIAS_LOW_PLANT_NODE0);

    /* A machine reset returns the register, and the window, to largest. */
    qtest_system_reset(qts);
    calias_plant_both_nodes(qts);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
}

/*
 * Before the numbers are programmed both Hubs claim zero and every node's
 * node-field-zero access stays on its own Hub. Thus a bounded, or even
 * disabled, window still leaves the memory-test era decoding locally.
 * Retiring the wide windows without this fall-through is what broke the
 * two-node firmware boot in the first attempt on this defect.
 */
static void test_calias_overflow_stays_local_before_numbering(
    const void *data)
{
    QTestState *qts = hub_dual_reset();

    /* Plant while node 1 is still addressable by its real number. */
    calias_plant_both_nodes(qts);

    /* Shrink node 1's window first, then return its Hub to zero. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_4K);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, 0);

    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, 0, CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE0);
}

/*
 * The Hub-special space is the UALIAS: uncached references to the
 * memory of the reader's node, position-independent by definition.
 * This follows Linux asm/sn/addrs.h's alias table verbatim. The cached-alias
 * size register never moves it. The firmware renumbers a Hub while
 * running its stack through this window precisely because it stays
 * reader-local through the flip. The mirrored bottom of local memory
 * makes the routing visible by value; the per-slice 128 KiB at the
 * very bottom stays unique to each processor.
 */
static void test_the_hub_special_window_stays_reader_local(const void *data)
{
    QTestState *qts = hub_dual_reset();
    uint64_t node1_status;

    calias_plant_both_nodes(qts);

    /* Shrunk, and even disabled, the register moves nothing here. */
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE,
                 PI_CALIAS_SIZE_4K);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    SPACE_HUB + CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + PI_CALIAS_SIZE, 0);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    SPACE_HUB + CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    SPACE_HUB + CALIAS_LOW_PROBE), ==,
                    CALIAS_LOW_PLANT_NODE1);

    /*
     * The firmware's renumbering sequence issues trial stores of the
     * unchanged node id before the real one; re-aiming to the same
     * values must disturb nothing.
     */
    node1_status = qtest_readq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, node1_status);
    qtest_writeq(qts, NODE_STRIDE + HUB_LOCAL + NI_STATUS, node1_status);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    SPACE_HUB + CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
    g_assert_cmphex(cpu_view_word64(qts, NODE1_CPU,
                                    NODE_STRIDE + CALIAS_PROBE), ==,
                    CALIAS_PLANT_NODE1);
}

static void test_md_perf_cnt0(const void *data)
{
    hub_reset();

    /* Storage that never counts; a self-test's reset-and-check is honest. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_PERF_CNT0), ==, 0);

    qtest_writeq(qts, HUB_LOCAL + MD_PERF_CNT0, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_PERF_CNT0), ==,
                    MD_PERF_CNT_MASK);
}

/*
 * Counters 1 to 5 hold a write each, apart from one another: the stock PROM
 * passes slice A's boot status to slice B through 2 to 5, twenty bits apiece.
 */
static void test_md_perf_counters_hold_their_writes(const void *data)
{
    hub_reset();

    for (unsigned int n = 1; n < 6; n++) {
        qtest_writeq(qts, HUB_LOCAL + MD_PERF_CNT0 + 8 * n,
                     0xfff00000ULL | (0x11111 * n));
    }
    for (unsigned int n = 1; n < 6; n++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_PERF_CNT0 + 8 * n),
                        ==, 0x11111 * n);
    }
    hub_reset();
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_PERF_CNT0 + 8 * 5), ==, 0);
}

static void test_md_config(const void *data)
{
    hub_reset();

    /* The non-zero reset value is the fact; firmware also round-trips it. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_CONFIG), ==,
                    MD_CONFIG_RESET);

    qtest_writeq(qts, HUB_LOCAL + MD_CONFIG, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_CONFIG), ==,
                    MD_CONFIG_MASK);

    qtest_writeq(qts, HUB_LOCAL + MD_CONFIG, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + MD_CONFIG), ==, 0);
}

static void test_md_error_cluster(const void *data)
{
    uint64_t addr;

    hub_reset();

    /* All eight read zero, as firmware's memory test needs; writes
     * refused. */
    for (addr = MD_ERROR_BASE; addr <= MD_ERROR_LAST_OFF;
         addr += MD_ERROR_STRIDE) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + addr), ==, 0);
        qtest_writeq(qts, HUB_LOCAL + addr, ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + addr), ==, 0);
    }
}

static void test_md_dimm_init(const void *data)
{
    hub_reset();

    /* Write-only: nothing to read back, so only acceptance is asserted. */
    qtest_writeq(qts, HUB_LOCAL + MD_MEM_DIMM_INIT, 0xf00000029ULL);
    qtest_writeq(qts, HUB_LOCAL + MD_DIR_DIMM_INIT, 0xf00000029ULL);
}

static void test_pi_rt_local_ctrl(const void *data)
{
    hub_reset();

    /* Bit 16 resets set; the network-clock bits stay outside the mask. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_LOCAL_CTRL), ==,
                    PI_RT_LOCAL_CTRL_RESET);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_LOCAL_CTRL, 0x10047ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_LOCAL_CTRL), ==,
                    0x10047ULL);

    qtest_writeq(qts, HUB_LOCAL + PI_RT_LOCAL_CTRL, ~0ULL);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_RT_LOCAL_CTRL), ==,
                    PI_RT_LOCAL_CTRL_MASK);
}

static void test_io_icrb_c_family(const void *data)
{
    uint64_t addr;

    hub_reset();

    /*
     * Slots 7-14's C register reads zero and refuses writes; all ones, since
     * zero into a zero register passes whether or not refused.
     */
    for (addr = IO_ICRB_C_BASE; addr <= IO_ICRB_C_LAST_OFF;
         addr += IO_ICRB_C_STRIDE) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + addr), ==, 0);
        qtest_writeq(qts, HUB_LOCAL + addr, ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + addr), ==, 0);
    }
}

static void test_bte_registers_reset_to_zero(const void *data)
{
    unsigned int e;
    uint64_t reg;

    hub_reset();

    /* Zero at reset, and back to zero after a reset from a programmed
     * state. */
    for (e = 0; e < 2; e++) {
        for (reg = BTE_LENGTH(e); reg <= BTE_INTERRUPT(e); reg += 8) {
            g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + reg), ==, 0);
        }
    }

    for (e = 0; e < 2; e++) {
        /* Control first while busy is clear, so nothing launches. */
        qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(e),
                     BTE_CTL_POISON | BTE_CTL_NOTIFY | BTE_CTL_ZFILL);
        qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(e), BTE_BUSY | 0x123);
        qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(e), BTE_TEST_SRC);
        qtest_writeq(qts, HUB_LOCAL + BTE_DEST(e), BTE_TEST_DST);
        qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(e), BTE_TEST_NOTIFY);
        qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(e),
                     BTE_INT_LEVEL(9) | 0);
    }

    qtest_system_reset(qts);

    for (e = 0; e < 2; e++) {
        for (reg = BTE_LENGTH(e); reg <= BTE_INTERRUPT(e); reg += 8) {
            g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + reg), ==, 0);
        }
    }
}

static void test_bte_length_status_field_access(const void *data)
{
    unsigned int e;

    hub_reset();

    /*
     * Masked storage, not writable-everything. The error bit is left out:
     * whether a store can set it is open.
     */
    for (e = 0; e < 2; e++) {
        qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(e), ~0ULL & ~BTE_ERROR);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(e)), ==,
                        BTE_BUSY | 0xffff);

        qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(e), 0);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(e)), ==, 0);
    }
}

static void test_bte_address_truncation(const void *data)
{
    static const uint64_t regs[] = { 0x08, 0x10, 0x20 }; /* src, dst, notify */
    unsigned int e, i;

    hub_reset();

    /* Bits 39:7 survive; the PROM stores cached-window addresses. */
    for (e = 0; e < 2; e++) {
        for (i = 0; i < G_N_ELEMENTS(regs); i++) {
            uint64_t reg = BTE_BASE(e) + regs[i];

            qtest_writeq(qts, HUB_LOCAL + reg,
                         BTE_CACHED_UPPER | 0x01500000ULL | 0x7f);
            g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + reg), ==,
                            0x01500000ULL);

            qtest_writeq(qts, HUB_LOCAL + reg, ~0ULL);
            g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + reg), ==,
                            BTE_ADDR_MASK);
        }
    }
}

static void test_bte_interrupt_address_fields(const void *data)
{
    unsigned int e;

    hub_reset();

    /* Level at bits 22:16 and node at 8:0 hold; reserved bits read zero. */
    for (e = 0; e < 2; e++) {
        qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(e), ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_INTERRUPT(e)), ==,
                        BTE_INT_LEVEL(0x7f) | 0x1ff);

        /* The diagnostic's own value for this engine round-trips whole. */
        qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(e),
                     BTE_INT_LEVEL(63 - e));
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_INTERRUPT(e)), ==,
                        BTE_INT_LEVEL(63 - e));
    }
}

static void test_bte_control_mode_bits(const void *data)
{
    unsigned int e;

    hub_reset();

    /* Mode bits hold, reserved bits read zero, and a load returns the
     * bits. */
    for (e = 0; e < 2; e++) {
        qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(e), ~0ULL);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_CONTROL(e)), ==,
                        BTE_CTL_POISON | BTE_CTL_NOTIFY | BTE_CTL_ZFILL);

        qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(e), 0);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_CONTROL(e)), ==, 0);
    }
}

static void test_bte_interrupt_mode_copy(const void *data)
{
    enum { LINES = 3, SIZE = LINES * BTE_LINE };
    uint8_t expect[SIZE], got[SIZE], notify[8];
    unsigned int i;

    hub_reset();

    for (i = 0; i < SIZE; i++) {
        expect[i] = 0xc3 ^ i;
    }
    qtest_bufwrite(qts, BTE_TEST_SRC, expect, SIZE);
    qtest_memset(qts, BTE_TEST_DST, 0x11, SIZE);
    qtest_memset(qts, BTE_TEST_NOTIFY, 0xff, sizeof(notify));

    /* An arbitrary level: 63 and 62 are the diagnostic's choice. */
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0),
                 BTE_CACHED_UPPER | BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0),
                 BTE_CACHED_UPPER | BTE_TEST_DST);
    qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(0), BTE_TEST_NOTIFY);
    qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(0), BTE_INT_LEVEL(20));
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), 0);

    /* Busy cleared and the count drained by the time the guest can look. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);

    qtest_bufread(qts, BTE_TEST_DST, got, SIZE);
    g_assert_cmpmem(got, SIZE, expect, SIZE);

    /* The programmed pending bit, and the notification path silent. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==,
                    1ULL << 20);
    qtest_bufread(qts, BTE_TEST_NOTIFY, notify, sizeof(notify));
    for (i = 0; i < sizeof(notify); i++) {
        g_assert_cmphex(notify[i], ==, 0xff);
    }

    /* The interrupt-modify register clears it, as any device interrupt. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 20);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);

    /* Level 70 lands in the second bank. */
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(0), BTE_INT_LEVEL(70));
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==,
                    1ULL << 6);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
}

static void test_bte_both_engines_the_diagnostic_shape(const void *data)
{
    enum { SIZE = 0x80000 };  /* 4,096 cache lines, 512 KB */
    static const uint64_t src[2] = { 0x01500000, 0x01580000 };
    static const uint64_t dst[2] = { 0x01600000, 0x01680000 };
    static const uint8_t fill[2] = { 0x5a, 0xa5 };
    g_autofree uint8_t *got = g_malloc(SIZE);
    g_autofree uint8_t *expect = g_malloc(SIZE);
    uint64_t pend;
    unsigned int e;

    hub_reset();

    /* The diagnostic's sequence: it tests both pending bits together,
     * once. */
    for (e = 0; e < 2; e++) {
        qtest_memset(qts, src[e], fill[e], SIZE);
        qtest_memset(qts, dst[e], 0xcc, SIZE);
    }
    for (e = 0; e < 2; e++) {
        qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(e), 0x101000);
        qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(e),
                     BTE_CACHED_UPPER | src[e]);
        qtest_writeq(qts, HUB_LOCAL + BTE_DEST(e),
                     BTE_CACHED_UPPER | dst[e]);
        qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(e),
                     e == 0 ? 0x3f0000 : 0x3e0000);
    }
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), 0);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(1), 0);

    /* Both bits pending together, in one read, and nothing else. */
    pend = qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0);
    g_assert_cmphex(pend, ==, (1ULL << 63) | (1ULL << 62));

    for (e = 0; e < 2; e++) {
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(e)), ==, 0);
        memset(expect, fill[e], SIZE);
        qtest_bufread(qts, dst[e], got, SIZE);
        g_assert_cmpmem(got, SIZE, expect, SIZE);
    }

    /* And the diagnostic's own clear path: the interrupt-modify stores. */
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 63);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, 62);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
}

static void test_bte_notify_mode_copy(const void *data)
{
    enum { LINES = 2, SIZE = LINES * BTE_LINE };
    uint8_t expect[SIZE], got[SIZE], line[16];
    unsigned int i;

    hub_reset();

    for (i = 0; i < SIZE; i++) {
        expect[i] = 0x35 + i;
    }
    qtest_bufwrite(qts, BTE_TEST_SRC, expect, SIZE);
    qtest_memset(qts, BTE_TEST_DST, 0x22, SIZE);

    /* The kernel's protocol: exactly eight bytes land on the notify line. */
    qtest_memset(qts, BTE_TEST_NOTIFY, 0xff, sizeof(line));

    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), BTE_TEST_DST);
    qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(0), BTE_TEST_NOTIFY);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), BTE_CTL_NOTIFY);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);

    qtest_bufread(qts, BTE_TEST_NOTIFY, line, sizeof(line));
    for (i = 0; i < 8; i++) {
        g_assert_cmphex(line[i], ==, 0);
    }
    for (i = 8; i < sizeof(line); i++) {
        g_assert_cmphex(line[i], ==, 0xff);
    }

    /* Exactly one completion signal, chosen by the notify bit. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND1), ==, 0);

    qtest_bufread(qts, BTE_TEST_DST, got, SIZE);
    g_assert_cmpmem(got, SIZE, expect, SIZE);
}

static void test_bte_zero_fill(const void *data)
{
    enum { LINES = 2, SIZE = LINES * BTE_LINE };
    uint8_t got[SIZE], zeros[SIZE];

    hub_reset();

    /*
     * The source is zeroed first so the test holds whether or not zero-fill
     * reads it, which is open.
     */
    qtest_memset(qts, BTE_TEST_SRC, 0x00, SIZE);
    qtest_memset(qts, BTE_TEST_DST, 0x77, SIZE);
    qtest_memset(qts, BTE_TEST_NOTIFY, 0xff, 8);

    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), BTE_TEST_DST);
    qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(0), BTE_TEST_NOTIFY);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0),
                 BTE_CTL_NOTIFY | BTE_CTL_ZFILL);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);
    g_assert_cmphex(qtest_readq(qts, BTE_TEST_NOTIFY), ==, 0);

    memset(zeros, 0, SIZE);
    qtest_bufread(qts, BTE_TEST_DST, got, SIZE);
    g_assert_cmpmem(got, SIZE, zeros, SIZE);
}

static void test_bte_error_latches_and_no_store_clears_it(const void *data)
{
    enum { LINES = 4 };
    uint8_t notify[8];
    uint64_t status;
    unsigned int i;

    hub_reset();

    qtest_memset(qts, BTE_TEST_SRC, 0x44, LINES * BTE_LINE);
    qtest_memset(qts, BTE_TEST_NOTIFY, 0xff, sizeof(notify));

    /* Beyond every bank: error latches beside busy; no completion signals. */
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), BTE_TEST_HOLE);
    qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(0), BTE_TEST_NOTIFY);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), BTE_CTL_NOTIFY);

    status = qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0));
    g_assert_cmphex(status, ==, BTE_BUSY | BTE_ERROR | LINES);

    qtest_bufread(qts, BTE_TEST_NOTIFY, notify, sizeof(notify));
    for (i = 0; i < sizeof(notify); i++) {
        g_assert_cmphex(notify[i], ==, 0xff);
    }

    /* A zero store clears busy and length but never a set error bit. */
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), 0);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==,
                    BTE_ERROR);

    /* A later good transfer reports the stale error; byte order shows
     * here. */
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | LINES);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), BTE_TEST_DST);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), BTE_CTL_NOTIFY);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==,
                    BTE_ERROR);
    g_assert_cmphex(qtest_readq(qts, BTE_TEST_NOTIFY), ==, BTE_ERROR);

    /* Only the engine's own error-clear bit absolves it. */
    qtest_writeq(qts, HUB_LOCAL + IO_ERROR_CLEAR, 1ULL << 18);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==,
                    BTE_ERROR);
    qtest_writeq(qts, HUB_LOCAL + IO_ERROR_CLEAR, 1ULL << 17);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);
}

/*
 * The engines carry 40-bit addresses (bits 39:7) and this window sits in
 * the I/O space above them, so an engine aimed at the Hub's own registers
 * lands in node memory at the truncated address instead. The window is
 * lockless, so the memory core no longer guards it against a transfer that
 * re-enters it; this pins that no engine transfer or notification can.
 */
static void test_bte_cannot_reach_the_register_window(const void *data)
{
    const uint64_t window = HUB_LOCAL + BTE_BASE(1);
    const uint64_t landing = window & BTE_ADDR_MASK;
    uint8_t expect[BTE_LINE], got[BTE_LINE];
    unsigned int i;

    hub_reset();

    for (i = 0; i < BTE_LINE; i++) {
        expect[i] = 0x5a ^ i;
    }
    qtest_bufwrite(qts, BTE_TEST_SRC, expect, BTE_LINE);
    qtest_memset(qts, landing, 0xcc, BTE_LINE);
    qtest_memset(qts, landing + BTE_LINE, 0xff, 8);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(1), BTE_TEST_SRC);

    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), window);
    qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(0), window + BTE_LINE);
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), BTE_CTL_NOTIFY);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);
    qtest_bufread(qts, landing, got, BTE_LINE);
    g_assert_cmpmem(got, BTE_LINE, expect, BTE_LINE);
    g_assert_cmphex(qtest_readq(qts, landing + BTE_LINE), ==, 0);

    /* The second engine's registers, where the window address points. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_SOURCE(1)), ==,
                    BTE_TEST_SRC);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(1)), ==, 0);
}

static void test_bte_physical_node_ownership(const void *data)
{
    QTestState *qts = hub_dual_reset();
    const uint64_t node1 = NODE_STRIDE;
    const uint64_t hub1 = HUB_BY_NODE + NODE_STRIDE;
    uint8_t got[BTE_LINE];
    unsigned int i;

    sn0_program_nasid(qts, 1);

    /* Zero-field addresses name node zero after NASID assignment. */
    qtest_memset(qts, 0x01500000, 0xaa, BTE_LINE);
    qtest_memset(qts, node1 + 0x01500000, 0xbb, BTE_LINE);
    qtest_memset(qts, 0x01600000, 0xcc, BTE_LINE);
    qtest_memset(qts, node1 + 0x01600000, 0xcc, BTE_LINE);

    qtest_writeq(qts, hub1 + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, hub1 + BTE_SOURCE(0), BTE_CACHED_UPPER | 0x01500000);
    qtest_writeq(qts, hub1 + BTE_DEST(0), BTE_CACHED_UPPER | 0x01600000);
    qtest_writeq(qts, hub1 + BTE_INTERRUPT(0), BTE_INT_LEVEL(20) | 1);
    qtest_writeq(qts, hub1 + BTE_CONTROL(0), 0);

    g_assert_cmphex(qtest_readq(qts, hub1 + BTE_LENGTH(0)), ==, 0);
    qtest_bufread(qts, 0x01600000, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0xaa);
    }
    qtest_bufread(qts, node1 + 0x01600000, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0xcc);
    }

    /* An interrupt aimed at the engine's programmed number stays home. */
    g_assert_cmphex(qtest_readq(qts, hub1 + PI_INT_PEND0), ==, 1ULL << 20);
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + PI_INT_PEND0), ==, 0);

    /* The notification address follows the same rule. */
    qtest_memset(qts, 0x01700000, 0xff, 8);
    qtest_memset(qts, node1 + 0x01700000, 0xff, 8);
    qtest_writeq(qts, hub1 + BTE_LENGTH(1), BTE_BUSY | 1);
    qtest_writeq(qts, hub1 + BTE_SOURCE(1), 0x01500000);
    qtest_writeq(qts, hub1 + BTE_DEST(1), 0x01680000);
    qtest_writeq(qts, hub1 + BTE_NOTIFY(1), 0x01700000);
    qtest_writeq(qts, hub1 + BTE_CONTROL(1), BTE_CTL_NOTIFY);
    g_assert_cmphex(qtest_readq(qts, 0x01700000), ==, 0);
    g_assert_cmphex(qtest_readq(qts, node1 + 0x01700000), ==, ~0ULL);

    /* And the mirror: node 0's engines leave node 1's memory alone. */
    qtest_memset(qts, node1 + 0x01600000, 0xcc, BTE_LINE);
    qtest_writeq(qts, HUB_BY_NODE + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, HUB_BY_NODE + BTE_SOURCE(0), 0x01500000);
    qtest_writeq(qts, HUB_BY_NODE + BTE_DEST(0), 0x01600000);
    qtest_writeq(qts, HUB_BY_NODE + BTE_INTERRUPT(0), BTE_INT_LEVEL(21));
    qtest_writeq(qts, HUB_BY_NODE + BTE_CONTROL(0), 0);
    qtest_bufread(qts, 0x01600000, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0xaa);
    }
    qtest_bufread(qts, node1 + 0x01600000, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0xcc);
    }
    g_assert_cmphex(qtest_readq(qts, HUB_BY_NODE + PI_INT_PEND0), ==,
                    1ULL << 21);

    /* An explicit node number still reaches the other node. */
    qtest_memset(qts, 0x01600000, 0xcc, BTE_LINE);
    qtest_writeq(qts, HUB_BY_NODE + BTE_LENGTH(0), BTE_BUSY | 1);
    qtest_writeq(qts, HUB_BY_NODE + BTE_SOURCE(0), node1 + 0x01500000);
    qtest_writeq(qts, HUB_BY_NODE + BTE_DEST(0), 0x01600000);
    qtest_writeq(qts, HUB_BY_NODE + BTE_CONTROL(0), 0);
    qtest_bufread(qts, 0x01600000, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0xbb);
    }
}

static void test_bte_reset_retires_peer_claim(const void *data)
{
    QTestState *qts = hub_dual_reset();
    unsigned int engine;

    sn0_program_nasid(qts, 1);
    qtest_memset(qts, NODE_STRIDE + 0x00800000, 0xaa, BTE_LINE);
    qtest_system_reset(qts);
    /* No NASID write after reset may be needed to retire the peer's claim. */
    for (engine = 0; engine < 2; engine++) {
        qtest_memset(qts, 0x00900000, 0xcc, BTE_LINE);
        qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(engine),
                     NODE_STRIDE + 0x00800000);
        qtest_writeq(qts, HUB_LOCAL + BTE_DEST(engine), 0x00900000);
        qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(engine), BTE_BUSY | 1);
        qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(engine), 0);
        g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(engine)),
                        ==, BTE_BUSY | BTE_ERROR | 1);
        g_assert_cmphex(qtest_readq(qts, 0x00900000),
                        ==, 0xccccccccccccccccULL);
    }
}

/* Each address role varies independently across the two physical nodes. */
static void test_bte_addresses_ignore_calias(const void *data)
{
    QTestState *qts = hub_dual_reset();
    const uint64_t hub = HUB_BY_NODE + NODE_STRIDE;
    const uint64_t offsets[] = { 0x00800000, 0x01800000 };
    const unsigned int calias[] = { 0, PI_CALIAS_SIZE_16M };
    unsigned int c, o, engine, nodes, i;

    sn0_program_nasid(qts, 1);
    for (c = 0; c < ARRAY_SIZE(calias); c++) {
        qtest_writeq(qts, hub + PI_CALIAS_SIZE, calias[c]);
        for (o = 0; o < ARRAY_SIZE(offsets); o++) {
            uint64_t src = offsets[o];
            uint64_t dst = src + 0x10000;
            uint64_t notify = src + 0x20000;

            for (engine = 0; engine < 2; engine++) {
                for (nodes = 0; nodes < 8; nodes++) {
                    unsigned int source_node = nodes & 1;
                    unsigned int dest_node = (nodes >> 1) & 1;
                    unsigned int notify_node = (nodes >> 2) & 1;
                    uint8_t got[BTE_LINE];

                    qtest_memset(qts, src, 0xaa, BTE_LINE);
                    qtest_memset(qts, NODE_STRIDE + src, 0xbb, BTE_LINE);
                    qtest_memset(qts, dst, 0xcc, BTE_LINE);
                    qtest_memset(qts, NODE_STRIDE + dst, 0xcc, BTE_LINE);
                    qtest_memset(qts, notify, 0xff, 8);
                    qtest_memset(qts, NODE_STRIDE + notify, 0xff, 8);
                    qtest_writeq(qts, hub + BTE_SOURCE(engine),
                                 src + source_node * NODE_STRIDE);
                    qtest_writeq(qts, hub + BTE_DEST(engine),
                                 dst + dest_node * NODE_STRIDE);
                    qtest_writeq(qts, hub + BTE_NOTIFY(engine),
                                 notify + notify_node * NODE_STRIDE);
                    qtest_writeq(qts, hub + BTE_LENGTH(engine), BTE_BUSY | 1);
                    qtest_writeq(qts, hub + BTE_CONTROL(engine),
                                 BTE_CTL_NOTIFY);
                    g_assert_cmphex(qtest_readq(qts, hub + BTE_LENGTH(engine)),
                                    ==, 0);
                    qtest_bufread(qts, dst + dest_node * NODE_STRIDE,
                                  got, sizeof(got));
                    for (i = 0; i < sizeof(got); i++) {
                        g_assert_cmphex(got[i], ==, source_node ? 0xbb : 0xaa);
                    }
                    qtest_bufread(qts, dst + (1 - dest_node) * NODE_STRIDE,
                                  got, sizeof(got));
                    for (i = 0; i < sizeof(got); i++) {
                        g_assert_cmphex(got[i], ==, 0xcc);
                    }
                    g_assert_cmphex(qtest_readq(qts,
                                    notify + notify_node * NODE_STRIDE), ==, 0);
                    g_assert_cmphex(qtest_readq(qts,
                                    notify + (1 - notify_node) * NODE_STRIDE),
                                    ==, ~0ULL);
                }
            }
        }
    }
}

/* The loader writes through a named CPU's address space during reset. */
static void bte_reset_write(GString *args, unsigned int cpu,
                            uint64_t addr, uint64_t value)
{
    g_string_append_printf(args,
        " -device loader,cpu-num=%u,addr=0x%" PRIx64
        ",data=0x%" PRIx64 ",data-len=8,data-be=on", cpu, addr, value);
}

static void test_bte_routing_follows_nasid(const void *data)
{
    g_autoptr(GString) args = g_string_new(
        "-M origin200,topology=origin200-dual -m 128M "
        "-smp 4");
    const uint64_t src = 0x00800000;
    const uint64_t dst = 0x00900000;
    const uint64_t notify = 0x00a00000;
    QTestState *qts;
    unsigned int node, engine, round;

    for (node = 0; node < 2; node++) {
        unsigned int cpu = node * 2;

        /* Loader callbacks precede reset exit: make the reset claim
         * usable. */
        bte_reset_write(args, cpu, HUB_LOCAL + NI_STATUS, NI_REGION_SIZE);
        bte_reset_write(args, cpu, src,
                        node ? 0xbbbbbbbbbbbbbbbbULL : 0xaaaaaaaaaaaaaaaaULL);
        for (engine = 0; engine < 2; engine++) {
            bte_reset_write(args, cpu, dst + engine * BTE_LINE, ~0ULL);
            bte_reset_write(args, cpu, notify + engine * BTE_LINE, ~0ULL);
            bte_reset_write(args, cpu, HUB_LOCAL + BTE_SOURCE(engine), src);
            bte_reset_write(args, cpu, HUB_LOCAL + BTE_DEST(engine),
                            dst + engine * BTE_LINE);
            bte_reset_write(args, cpu, HUB_LOCAL + BTE_NOTIFY(engine),
                            notify + engine * BTE_LINE);
            bte_reset_write(args, cpu, HUB_LOCAL + BTE_LENGTH(engine),
                            BTE_BUSY | 1);
            bte_reset_write(args, cpu, HUB_LOCAL + BTE_CONTROL(engine),
                            BTE_CTL_NOTIFY);
        }
    }
    qts = qtest_init(args->str);
    for (round = 0; round < 2; round++) {
        /* Both Hubs claim zero at reset. Each engine must copy its own
         * RAM. */
        for (node = 0; node < 2; node++) {
            for (engine = 0; engine < 2; engine++) {
                g_assert_cmphex(cpu_view_word64(qts, node * 2,
                                dst + engine * BTE_LINE), ==,
                                node ? 0xbbbbbbbbbbbbbbbbULL :
                                       0xaaaaaaaaaaaaaaaaULL);
                g_assert_cmphex(cpu_view_word64(qts, node * 2,
                                notify + engine * BTE_LINE), ==, 0);
            }
        }
        sn0_program_nasid(qts, 1);
        qtest_memset(qts, dst, 0xcc, 2 * BTE_LINE);
        qtest_memset(qts, notify, 0xff, 2 * BTE_LINE);
        for (engine = 0; engine < 2; engine++) {
            uint64_t hub = HUB_BY_NODE + NODE_STRIDE;

            qtest_writeq(qts, hub + BTE_LENGTH(engine), BTE_BUSY | 1);
            qtest_writeq(qts, hub + BTE_CONTROL(engine), BTE_CTL_NOTIFY);
            g_assert_cmphex(qtest_readq(qts, dst + engine * BTE_LINE),
                            ==, 0xaaaaaaaaaaaaaaaaULL);
            g_assert_cmphex(qtest_readq(qts, notify + engine * BTE_LINE),
                            ==, 0);
            g_assert_cmphex(qtest_readq(qts,
                            NODE_STRIDE + dst + engine * BTE_LINE),
                            ==, 0xbbbbbbbbbbbbbbbbULL);
        }
        qtest_system_reset(qts);
    }
    sn0_program_nasid(qts, 1);
    qtest_memset(qts, dst, 0xcc, 2 * BTE_LINE);
    qtest_memset(qts, notify, 0xff, 2 * BTE_LINE);
    qtest_memset(qts, NODE_STRIDE + dst, 0xcc, 2 * BTE_LINE);
    qtest_memset(qts, NODE_STRIDE + notify, 0xff, 2 * BTE_LINE);
    /* Swap the programmed numbers: physical node zero now owns NASID one. */
    qtest_writeq(qts, HUB_LOCAL + NI_STATUS, NI_REGION_SIZE | (1ULL << 8));
    qtest_writeq(qts, HUB_LOCAL + NI_VECTOR_DATA, NI_REGION_SIZE);
    vector_operation(qts, HUB_LOCAL, NI_STATUS, PIOTYPE_WRITE);
    for (engine = 0; engine < 2; engine++) {
        qtest_writeq(qts, HUB_BY_NODE + BTE_SOURCE(engine), NODE_STRIDE + src);
        qtest_writeq(qts, HUB_BY_NODE + BTE_DEST(engine),
                     NODE_STRIDE + dst + engine * BTE_LINE);
        qtest_writeq(qts, HUB_BY_NODE + BTE_NOTIFY(engine),
                     NODE_STRIDE + notify + engine * BTE_LINE);
        qtest_writeq(qts, HUB_BY_NODE + BTE_LENGTH(engine), BTE_BUSY | 1);
        qtest_writeq(qts, HUB_BY_NODE + BTE_CONTROL(engine), BTE_CTL_NOTIFY);
    }
    qtest_writeq(qts, HUB_LOCAL + NI_STATUS, NI_REGION_SIZE);
    sn0_program_nasid(qts, 1);
    for (engine = 0; engine < 2; engine++) {
        g_assert_cmphex(qtest_readq(qts, dst + engine * BTE_LINE),
                        ==, 0xaaaaaaaaaaaaaaaaULL);
        g_assert_cmphex(qtest_readq(qts, notify + engine * BTE_LINE), ==, 0);
        g_assert_cmphex(qtest_readq(qts,
                        NODE_STRIDE + dst + engine * BTE_LINE),
                        ==, 0xccccccccccccccccULL);
        g_assert_cmphex(qtest_readq(qts,
                        NODE_STRIDE + notify + engine * BTE_LINE), ==, ~0ULL);
    }
    qtest_quit(qts);
}

static void test_bte_unclaimed_addresses_fail(const void *data)
{
    QTestState *qts = hub_dual_reset();
    const uint64_t src = 0x00800000;
    const uint64_t dst = 0x00900000;
    const uint64_t notify = 0x00a00000;
    unsigned int engine, role, node;

    sn0_program_nasid(qts, 1);
    for (engine = 0; engine < 2; engine++) {
        for (role = 0; role < 3; role++) {
            for (node = 0; node < 2; node++) {
                qtest_memset(qts, node * NODE_STRIDE + src, 0xaa, BTE_LINE);
                qtest_memset(qts, node * NODE_STRIDE + dst, 0xcc, BTE_LINE);
                qtest_memset(qts, node * NODE_STRIDE + notify, 0xff, BTE_LINE);
            }
            /* Both Hubs now claim one. Zero must not reach either RAM. */
            qtest_writeq(qts, HUB_LOCAL + NI_STATUS,
                         NI_REGION_SIZE | (1ULL << 8));
            qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(engine),
                         src + (role == 0 ? 0 : NODE_STRIDE));
            qtest_writeq(qts, HUB_LOCAL + BTE_DEST(engine),
                         dst + (role == 1 ? 0 : NODE_STRIDE));
            qtest_writeq(qts, HUB_LOCAL + BTE_NOTIFY(engine),
                         notify + (role == 2 ? 0 : NODE_STRIDE));
            qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(engine), BTE_BUSY | 1);
            qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(engine), BTE_CTL_NOTIFY);
            qtest_writeq(qts, HUB_LOCAL + NI_STATUS, NI_REGION_SIZE);
            g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(engine)),
                            ==, role == 2 ? 0 : BTE_BUSY | BTE_ERROR | 1);
            for (node = 0; node < 2; node++) {
                g_assert_cmphex(qtest_readq(qts, node * NODE_STRIDE + notify),
                                ==, ~0ULL);
                g_assert_cmphex(qtest_readq(qts, node * NODE_STRIDE + dst), ==,
                                role == 2 && node == 0 ?
                                0xaaaaaaaaaaaaaaaaULL : 0xccccccccccccccccULL);
            }
            qtest_writeq(qts, HUB_LOCAL + IO_ERROR_CLEAR,
                         1ULL << (17 + engine));
        }
    }
}

static void test_bte_zero_length_and_misalignment(const void *data)
{
    uint8_t got[BTE_LINE];
    unsigned int i;

    hub_reset();

    /* Misaligned programming must not crash; bits 39:7 survive. */
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC | 0x44);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_SOURCE(0)), ==,
                    BTE_TEST_SRC);

    /* An armed zero-length launch moves nothing and never wedges: a
     * choice. */
    qtest_memset(qts, BTE_TEST_SRC, 0x99, BTE_LINE);
    qtest_memset(qts, BTE_TEST_DST, 0x66, BTE_LINE);
    qtest_writeq(qts, HUB_LOCAL + BTE_LENGTH(0), BTE_BUSY);
    qtest_writeq(qts, HUB_LOCAL + BTE_SOURCE(0), BTE_TEST_SRC);
    qtest_writeq(qts, HUB_LOCAL + BTE_DEST(0), BTE_TEST_DST);
    qtest_writeq(qts, HUB_LOCAL + BTE_INTERRUPT(0), BTE_INT_LEVEL(5));
    qtest_writeq(qts, HUB_LOCAL + BTE_CONTROL(0), 0);

    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + BTE_LENGTH(0)), ==, 0);
    qtest_bufread(qts, BTE_TEST_DST, got, sizeof(got));
    for (i = 0; i < sizeof(got); i++) {
        g_assert_cmphex(got[i], ==, 0x66);
    }
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);

    qts = qtest_init("-M origin200");

    qtest_add_data_func("sn0/hub/addressing-mode", NULL, test_addressing_mode);
    qtest_add_data_func("sn0/hub/network-link-presence", NULL,
                        test_network_link_presence);
    qtest_add_data_func("sn0/hub/a-node-with-no-link-reads-down",
                        "-M origin200",
                        test_a_node_with_no_link_reads_down);
    qtest_add_data_func("sn0/hub/a-one-node-origin2000-link-reads-down",
                        "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2",
                        test_a_node_with_no_link_reads_down);
    qtest_add_data_func("sn0/hub/processor-number", NULL,
                        test_processor_number);
    qtest_add_data_func("sn0/hub/reset-values", NULL, test_reset_values);
    qtest_add_data_func("sn0/hub/guest-writes", NULL,
                        test_writes_the_guest_makes);
    qtest_add_data_func("sn0/hub/error-spool-masked-value", NULL,
                        test_the_error_spool_registers_hold_a_masked_value);
    qtest_add_data_func("sn0/hub/cpu-enable-controls-matching-processors",
                        NULL,
                        test_cpu_enable_registers_control_matching_processors);
    qtest_add_data_func("sn0/hub/absent-processor-enable-reaches-none",
                        NULL,
                        test_an_absent_processor_enable_reaches_no_processor);
    qtest_add_data_func("sn0/hub/loadvm-keeps-a-disabled-processor-halted",
                        NULL, test_loadvm_keeps_a_disabled_processor_halted);
    qtest_add_data_func("sn0/hub/matched-comparator-post-waits-for-partner",
                        NULL,
                        test_a_matched_comparator_post_waits_for_its_partner);
    qtest_add_data_func("sn0/hub/hold-outlasts-a-partner-off-the-hub", NULL,
                        test_a_hold_outlasts_a_partner_off_the_hub);
    qtest_add_data_func("sn0/hub/md-indicator-registers", NULL,
                        test_md_indicator_registers);
    qtest_add_data_func("sn0/hub/md-indicator-shown-by-default", NULL,
                        test_md_indicator_shown_by_default);
    qtest_add_data_func("sn0/hub/sn00-indicator-shown", NULL,
                        test_sn00_indicator_shown);
    qtest_add_data_func("sn0/hub/md-indicator-suppressed",
                        "origin2000,debug-leds=off",
                        test_md_indicator_suppressed);
    qtest_add_data_func("sn0/hub/md-indicator-off-on-origin200", "origin200",
                        test_md_indicator_suppressed);
    qtest_add_data_func("sn0/hub/first-processor-match-read-is-not-parked",
                        NULL, test_first_processor_match_read_is_not_parked);
    qtest_add_data_func("sn0/hub/withdrawing-an-unread-post-waits", NULL,
                        test_withdrawing_an_unread_post_waits_for_the_partner);
    qtest_add_data_func("sn0/hub/second-processor-match-waits-for-alive", NULL,
                        test_second_processor_match_waits_for_alive);
    qtest_add_data_func("sn0/hub/alive-hold-outlasts-a-memory-map-change",
                        NULL, test_alive_hold_outlasts_a_memory_map_change);
    qtest_add_data_func("sn0/hub/second-processor-not-held-without-a-first",
                        NULL, test_second_processor_not_held_without_a_first);
    qtest_add_data_func("sn0/hub/alive-wait-returns-after-firmware-reset",
                        NULL, test_alive_wait_returns_after_firmware_reset);
    qtest_add_data_func("sn0/hub/alive-signal-survives-migration", NULL,
                        test_alive_signal_survives_migration);
    qtest_add_data_func("sn0/hub/round-robin-holds-nobody", NULL,
                        test_round_robin_holds_nobody);
    qtest_add_data_func("sn0/hub/round-robin-match-waits-for-alive", NULL,
                        test_round_robin_match_waits_for_alive);
    qtest_add_data_func("sn0/hub/round-robin-halt-ends-on-the-poll-budget",
                        NULL, test_round_robin_halt_ends_on_the_poll_budget);
    qtest_add_data_func("sn0/hub/round-robin-halt-outlasts-a-few-accesses",
                        NULL, test_round_robin_halt_outlasts_a_few_accesses);
    qtest_add_data_func("sn0/hub/round-robin-halt-ends-when-the-first-stops",
                        NULL, test_round_robin_halt_ends_when_the_first_stops);
    if (g_test_slow()) {
        qtest_add_data_func("sn0/hub/round-robin-halt-ends-at-the-time-cap",
                            NULL, test_round_robin_halt_ends_at_the_time_cap);
    }
    qtest_add_data_func("sn0/hub/round-robin-halt-cleared-by-reset", NULL,
                        test_round_robin_halt_cleared_by_reset);
    qtest_add_data_func("sn0/hub/round-robin-halt-does-not-migrate", NULL,
                        test_round_robin_halt_does_not_migrate);
    qtest_add_data_func("sn0/hub/withheld-withdrawal-migrates-landed", NULL,
                        test_a_withheld_withdrawal_migrates_landed);
    qtest_add_data_func("sn0/hub/junk-uart-absent-by-default", NULL,
                        test_junk_uart_absent_by_default);
    qtest_add_data_func("sn0/hub/junk-uart-fitted-answers-present", NULL,
                        test_junk_uart_fitted_answers_present);
    qtest_add_data_func("sn0/hub/junk-uart-range-is-exact", NULL,
                        test_junk_uart_range_is_exact);
    qtest_add_data_func("sn0/hub/junk-uart-is-a-child-of-the-hub", NULL,
                        test_junk_uart_is_a_child_of_the_hub);
    qtest_add_data_func("sn0/hub/population-default-remains-fitted", NULL,
                        test_the_default_population_remains_fitted);
    qtest_add_data_func("sn0/hub/model-population-overrides-class-globals",
                        NULL,
                        test_model_population_overrides_class_globals);
    qtest_add_data_func("sn0/hub/chardev-claims-are-distinct", NULL,
                        test_every_chardev_claim_is_distinct);
    qtest_add_data_func("sn0/hub/status-field-access", NULL,
                        test_status_field_access);
    qtest_add_data_func("sn0/hub/32-bit-access-selects-the-big-endian-half",
                        NULL,
                        test_a_32_bit_access_selects_the_big_endian_half);
    qtest_add_data_func("sn0/hub/32-bit-vector-clear-read-leaves-the-status",
                        NULL,
                        test_a_32_bit_vector_clear_read_leaves_the_status);
    qtest_add_data_func("sn0/hub/local-port-reset-resets-the-node", NULL,
                        test_a_local_port_reset_restarts_the_machine);
    qtest_add_data_func("sn0/hub/peerless-link-reset", NULL,
                        test_peerless_link_reset);
    qtest_add_data_func("sn0/hub/both-windows", NULL, test_both_windows);
    qtest_add_data_func("sn0/hub/translation-entries-decode", NULL,
                        test_translation_entries_decode);
    qtest_add_data_func("sn0/hub/translation-entry-width", NULL,
                        test_translation_entry_width);
    qtest_add_data_func("sn0/hub/big-window-follows-its-entry", NULL,
                        test_big_window_follows_its_entry);
    qtest_add_data_func("sn0/hub/big-window-follows-the-slice", NULL,
                        test_big_window_follows_the_slice_too);
    qtest_add_data_func("sn0/hub/big-window-may-name-widget-zero", NULL,
                        test_a_big_window_may_name_widget_zero);
    qtest_add_data_func("sn0/hub/big-window-absent-widget", NULL,
                        test_big_window_naming_an_absent_widget);
    qtest_add_data_func("sn0/hub/big-window-empty-access-not-chunked", NULL,
                        test_big_window_empty_access_is_not_chunked);
    qtest_add_data_func("sn0/hub/identifies-itself", NULL,
                        test_the_hub_identifies_itself_on_the_crossbar);
    qtest_add_data_func("sn0/hub/model-revisions-survive-reset", NULL,
                        test_model_revisions_survive_reset);
    qtest_add_data_func("sn0/hub/widget-control-reset", NULL,
                        test_the_widget_control_reset_values);
    qtest_add_data_func("sn0/hub/flash-ready-at-both-bits", NULL,
                        test_the_flash_ready_signal_reads_ready_at_both_bits);
    qtest_add_data_func("sn0/hub/dual-node-master-slave-sense", NULL,
                        test_dual_node_master_slave_sense);
    qtest_add_data_func("sn0/hub/origin2000-slot-and-processor-identity", NULL,
                        test_origin2000_slot_and_processor_identity);
    qtest_add_data_func("sn0/hub/origin2000-deskside-reads-node-slot-one",
                        NULL, test_origin2000_one_node_reads_node_slot_one);
    qtest_add_data_func("sn0/hub/origin2000-two-node-deskside", NULL,
                        test_origin2000_two_node_deskside);
    qtest_add_data_func("sn0/hub/onyx2-deskside-reads-its-own-slot-bits",
                        NULL, test_onyx2_deskside_reads_its_own_slot_bits);
    qtest_add_data_func("sn0/hub/onyx2-rack-reads-the-module-slot-bits",
                        NULL, test_onyx2_rack_reads_the_module_slot_bits);
    qtest_add_data_func("sn0/hub/io-access-registers", NULL,
                        test_io_access_registers);
    qtest_add_data_func("sn0/hub/crosstalk-timeouts", NULL,
                        test_the_crosstalk_timeouts);
    qtest_add_data_func("sn0/hub/io-scratch-registers", NULL,
                        test_io_scratch_registers);
    qtest_add_data_func("sn0/hub/network-scratch-registers", NULL,
                        test_network_scratch_registers);
    qtest_add_data_func("sn0/hub/vector-pio-direct-peer", NULL,
                        test_vector_pio_reaches_the_direct_peer);
    qtest_add_data_func("sn0/hub/vector-launch-no-fabric-stays-silent", NULL,
                        test_vector_launch_with_no_fabric_stays_silent);
    qtest_add_data_func("sn0/hub/llp-port-registers", NULL,
                        test_llp_port_registers);
    qtest_add_data_func("sn0/hub/llp-port-error-clear-contract", NULL,
                        test_llp_port_error_clear_contract);
    qtest_add_data_func("sn0/hub/routed-reply-error-count-saturates", NULL,
                        test_routed_reply_error_count_saturates);
    qtest_add_data_func("sn0/hub/llp-port-registers-answer-vector-decode",
                        NULL,
                        test_llp_port_registers_answer_the_vector_decode);
    qtest_add_data_func("sn0/hub/vector-writes-land-only-on-rows-that-store",
                        NULL,
                        test_vector_writes_land_only_on_rows_that_store);
    qtest_add_data_func("sn0/hub/io-protect-registers", NULL,
                        test_io_protect_registers);
    qtest_add_data_func("sn0/hub/io-protect-registers-answer-vector-decode",
                        NULL,
                        test_io_protect_registers_answer_the_vector_decode);
    qtest_add_data_func("sn0/hub/ni-protection-config", NULL,
                        test_protection_config_register);
    qtest_add_data_func("sn0/hub/ni-diag-parms", NULL,
                        test_diag_parms_register);
    qtest_add_data_func("sn0/hub/ni-config-registers-answer-vector-decode",
                        NULL,
                        test_ni_config_registers_answer_the_vector_decode);
    qtest_add_data_func("sn0/hub/network-routes-reset-to-zero", NULL,
                        test_network_routes_reset_to_zero);
    qtest_add_data_func("sn0/hub/stock-prom-hubs-start-unnumbered", NULL,
                        test_stock_prom_hubs_start_unnumbered);
    qtest_add_data_func(
        "sn0/hub/qualified-window-follows-the-programmed-number", NULL,
        test_qualified_window_follows_the_programmed_number);
    qtest_add_data_func("sn0/hub/unclaimed-node-number-fails", NULL,
                        test_unclaimed_node_number_fails);
    qtest_add_data_func(
        "sn0/hub/qualified-memory-follows-the-programmed-number", NULL,
        test_qualified_memory_follows_the_programmed_number);
    qtest_add_data_func(
        "sn0/hub/calias-bounds-the-nameless-memory-window", NULL,
        test_the_calias_bounds_the_nameless_memory_window);
    qtest_add_data_func("sn0/hub/calias-window-tracks-the-register", NULL,
                        test_the_calias_window_tracks_the_register);
    qtest_add_data_func(
        "sn0/hub/calias-overflow-stays-local-before-numbering", NULL,
        test_calias_overflow_stays_local_before_numbering);
    qtest_add_data_func(
        "sn0/hub/hub-special-window-stays-reader-local", NULL,
        test_the_hub_special_window_stays_reader_local);
    qtest_add_data_func("sn0/hub/md-perf-cnt0", NULL, test_md_perf_cnt0);
    qtest_add_data_func("sn0/hub/md-perf-counters-hold-their-writes", NULL,
                        test_md_perf_counters_hold_their_writes);
    qtest_add_data_func("sn0/hub/md-config", NULL, test_md_config);
    qtest_add_data_func("sn0/hub/md-error-cluster", NULL, test_md_error_cluster);
    qtest_add_data_func("sn0/hub/md-dimm-init", NULL, test_md_dimm_init);
    qtest_add_data_func("sn0/hub/pi-rt-local-ctrl", NULL, test_pi_rt_local_ctrl);
    qtest_add_data_func("sn0/hub/pi-error-register-shell", NULL,
                        test_pi_error_register_shell);
    qtest_add_data_func("sn0/hub/pi-timedout-buffers", NULL,
                        test_pi_timedout_buffers);
    qtest_add_data_func("sn0/hub/io-queue-registers", NULL,
                        test_io_queue_registers);
    qtest_add_data_func("sn0/hub/io-icrb-c-family", NULL,
                        test_io_icrb_c_family);
    qtest_add_data_func("sn0/hub/xio-link-reports-up", NULL,
                        test_the_xio_link_reports_up);
    qtest_add_data_func("sn0/hub/link-state-is-not-writable", NULL,
                        test_a_guest_cannot_write_the_link_state);
    qtest_add_data_func("sn0/hub/link-log-serves-a-clean-link", NULL,
                        test_the_link_log_serves_a_clean_link);
    qtest_add_data_func("sn0/hub/link-enabled-bit-is-writable", NULL,
                        test_a_guest_can_write_the_link_enabled_bit);
    qtest_add_data_func("sn0/hub/inbound-link-reset-leaves-the-link-alone",
                        NULL, test_an_inbound_link_reset_leaves_the_link_alone);
    qtest_add_data_func("sn0/hub/inbound-link-reset-leaves-the-block-alone",
                        NULL,
                        test_an_inbound_link_reset_leaves_the_block_alone);
    qtest_add_data_func("sn0/hub/inbound-link-reset-says-what-it-cannot-model",
                        NULL,
                        test_an_inbound_link_reset_says_what_it_cannot_model);
    qtest_add_data_func("sn0/hub/rt-counter-rate", NULL,
                        test_the_real_time_counter_runs_at_its_rate);
    qtest_add_data_func("sn0/hub/rt-counter-long-elapsed-times", NULL,
                        test_the_real_time_counter_converts_long_elapsed_times);
    qtest_add_data_func("sn0/hub/rt-counter-rate-every-node", NULL,
                        test_every_node_counter_runs_at_its_rate);
    qtest_add_data_func("sn0/hub/rt-counter-writable", NULL,
                        test_the_real_time_counter_is_writable_and_keeps_running);
    qtest_add_data_func("sn0/hub/rt-counter-width", NULL,
                        test_the_real_time_counter_is_fifty_two_bits);
    qtest_add_data_func("sn0/hub/rt-guarded-rewrite-rearms", NULL,
                        test_a_guarded_rewrite_rearms_the_deadline);
    qtest_add_data_func("sn0/hub/rt-maximum-interval-arm-waits", NULL,
                        test_a_maximum_interval_arm_waits);
    qtest_add_data_func("sn0/hub/rt-wrap-reaches-zeroed-comparator", NULL,
                        test_the_wrap_reaches_a_zeroed_comparator);
    qtest_add_data_func("sn0/hub/rt-zeroed-comparator-stays-silent", NULL,
                        test_a_zeroed_comparator_stays_silent);
    qtest_add_data_func("sn0/hub/rt-ahead-deadline-fires-once", NULL,
                        test_an_ahead_deadline_fires_once_and_the_ack_clears);
    qtest_add_data_func("sn0/hub/rt-behind-comparator-does-not-match", NULL,
                        test_a_behind_comparator_does_not_match);
    qtest_add_data_func("sn0/hub/rt-equal-comparator-matches", NULL,
                        test_a_comparator_written_equal_matches_at_once);
    qtest_add_data_func("sn0/hub/counter-move-pends-nothing", NULL,
                        test_moving_the_counter_past_a_comparator_pends_nothing);
    qtest_add_data_func("sn0/hub/rt-comparator-raises-line", NULL,
                        test_the_comparator_raises_and_releases_the_line);
    qtest_add_data_func("sn0/hub/rt-second-processor-line", NULL,
                        test_the_second_processors_comparator_raises_its_own_line);
    qtest_add_data_func("sn0/hub/rt-comparator-pends-when-off", NULL,
                        test_the_comparator_pends_with_its_interrupt_off);
    qtest_add_data_func("sn0/hub/prof-comparator-pends-both", NULL,
                        test_the_profiling_comparator_pends_both_processors);
    qtest_add_data_func("sn0/hub/prof-behind-comparator-does-not-match", NULL,
                        test_a_behind_profiling_comparator_does_not_match);
    qtest_add_data_func("sn0/hub/prof-equal-comparator-matches", NULL,
                        test_a_profiling_comparator_written_equal_matches);
    qtest_add_data_func("sn0/hub/prof-reset-clears", NULL,
                        test_reset_clears_the_profiling_comparator);
    qtest_add_data_func("sn0/hub/prof-enable-gates-each-line", NULL,
                        test_the_profiling_enable_gates_each_line);
    qtest_add_data_func("sn0/hub/interrupt-modify", NULL,
                        test_interrupt_modify_sets_and_clears);
    qtest_add_data_func("sn0/hub/interrupt-number-selects-bank", NULL,
                        test_interrupt_number_selects_the_bank);
    qtest_add_data_func("sn0/hub/masked-pending-raises-nothing", NULL,
                        test_a_masked_pending_bit_raises_nothing);
    qtest_add_data_func("sn0/hub/pending-banks-masked-per-processor", NULL,
                        test_pending_banks_are_masked_per_processor);
    qtest_add_data_func("sn0/hub/cross-processor-interrupts", NULL,
                        test_cross_processor_interrupts_follow_each_slice);
    qtest_add_data_func("sn0/hub/pi-pending-reaches-cpu-cause", NULL,
                        test_pi_pending_reaches_cpu_cause);
    qtest_add_data_func("sn0/hub/profiling-comparator-raises-cause-ip5", NULL,
                        test_the_profiling_comparator_raises_cause_ip5);
    qtest_add_data_func("sn0/hub/one-wire-reset-cancels-a-slot", NULL,
                        test_a_reset_cancels_a_running_slot);
    qtest_add_data_func("sn0/hub/one-wire-resets-to-its-timing", NULL,
                        test_the_one_wire_master_resets_to_its_timing);
    qtest_add_data_func("sn0/hub/one-wire-keeps-its-wide-field", NULL,
                        test_the_one_wire_master_keeps_its_wide_field);
    qtest_add_data_func("sn0/hub/one-wire-start-is-not-finish", NULL,
                        test_starting_a_slot_does_not_report_it_finished);
    qtest_add_data_func("sn0/hub/one-wire-finishes-on-the-clock", NULL,
                        test_a_slot_finishes_on_the_clock);
    qtest_add_data_func("sn0/hub/one-wire-reset-reports-presence", NULL,
                        test_a_bus_reset_reports_presence);
    qtest_add_data_func("sn0/hub/one-wire-search-reads-identity", NULL,
                        test_the_search_reads_a_valid_identity);
    qtest_add_data_func("sn0/hub/one-wire-identity-is-per-unit", NULL,
                        test_each_hub_carries_its_own_identity);
    qtest_add_data_func("sn0/hub/one-wire-status-frames-redirection-map",
                        NULL, test_a_status_read_frames_the_redirection_map);
    qtest_add_data_func("sn0/hub/one-wire-status-past-redirection-bytes",
                        NULL, test_a_status_read_past_the_redirection_bytes);
    qtest_add_data_func("sn0/hub/one-wire-extended-read-serves-blank-page",
                        NULL, test_an_extended_read_serves_a_blank_page);
    qtest_add_data_func("sn0/hub/one-wire-memory-read-ends-with-crc",
                        NULL, test_a_memory_read_ends_with_its_crc);
    qtest_add_data_func("sn0/hub/origin200-pimm-record", NULL,
                        test_origin200_hub_holds_the_pimm_record);
    qtest_add_data_func("sn0/hub/origin200-dual-pimm-records", NULL,
                        test_dual_origin200_pimm_records_are_per_node);
    qtest_add_data_func("sn0/hub/origin2000-module-parts-on-n1-only",
                        NULL, test_origin2000_module_parts_on_n1_only);
    qtest_add_data_func("sn0/hub/origin2000-serial-hostid", "origin2000",
                        test_origin2000_serial_hostid);
    qtest_add_data_func("sn0/hub/onyx2-serial-hostid", "onyx2",
                        test_origin2000_serial_hostid);
    qtest_add_data_func("sn0/hub/origin2000-identity-refusals", "origin2000",
                        test_origin2000_identity_refusals);
    qtest_add_data_func("sn0/hub/onyx2-identity-refusals", "onyx2",
                        test_origin2000_identity_refusals);
    qtest_add_data_func("sn0/hub/onyx2-deskside-n1-has-no-midplane",
                        NULL, test_onyx2_deskside_n1_has_no_midplane);
    qtest_add_data_func("sn0/hub/pending-banks-reject-writes", NULL,
                        test_the_pending_banks_reject_writes);
    qtest_add_data_func("sn0/hub/bte-registers-reset-to-zero", NULL,
                        test_bte_registers_reset_to_zero);
    qtest_add_data_func("sn0/hub/bte-length-status-field-access", NULL,
                        test_bte_length_status_field_access);
    qtest_add_data_func("sn0/hub/bte-address-truncation", NULL,
                        test_bte_address_truncation);
    qtest_add_data_func("sn0/hub/bte-interrupt-address-fields", NULL,
                        test_bte_interrupt_address_fields);
    qtest_add_data_func("sn0/hub/bte-control-mode-bits", NULL,
                        test_bte_control_mode_bits);
    qtest_add_data_func("sn0/hub/bte-interrupt-mode-copy", NULL,
                        test_bte_interrupt_mode_copy);
    qtest_add_data_func("sn0/hub/bte-diagnostic-shape", NULL,
                        test_bte_both_engines_the_diagnostic_shape);
    qtest_add_data_func("sn0/hub/bte-notify-mode-copy", NULL,
                        test_bte_notify_mode_copy);
    qtest_add_data_func("sn0/hub/bte-zero-fill", NULL, test_bte_zero_fill);
    qtest_add_data_func("sn0/hub/bte-error-not-cleared-by-store", NULL,
                        test_bte_error_latches_and_no_store_clears_it);
    qtest_add_data_func("sn0/hub/bte-cannot-reach-the-register-window", NULL,
                        test_bte_cannot_reach_the_register_window);
    qtest_add_data_func("sn0/hub/bte-physical-node-ownership", NULL,
                        test_bte_physical_node_ownership);
    qtest_add_data_func("sn0/hub/bte-addresses-ignore-calias", NULL,
                        test_bte_addresses_ignore_calias);
    qtest_add_data_func("sn0/hub/bte-reset-retires-peer-claim", NULL,
                        test_bte_reset_retires_peer_claim);
    qtest_add_data_func("sn0/hub/bte-routing-follows-nasid", NULL,
                        test_bte_routing_follows_nasid);
    qtest_add_data_func("sn0/hub/bte-unclaimed-addresses-fail", NULL,
                        test_bte_unclaimed_addresses_fail);
    qtest_add_data_func("sn0/hub/bte-zero-length-and-misalignment", NULL,
                        test_bte_zero_length_and_misalignment);
    qtest_add_data_func("sn0/hub/network-ageing-controls", NULL,
                        test_network_ageing_controls);
    qtest_add_data_func("sn0/hub/graphics-flow-control-round-trip", NULL,
                        test_graphics_flow_control_registers_round_trip);
    qtest_add_data_func("sn0/hub/graphics-flow-control-masks-wide-writes",
                        NULL,
                        test_graphics_flow_control_registers_mask_wide_writes);
    qtest_add_data_func("sn0/hub/graphics-flow-control-attach-sequence",
                        NULL,
                        test_graphics_flow_control_replays_the_attach_sequence);
    qtest_add_data_func("sn0/hub/graphics-flow-control-leaves-rt-compare-alone",
                        NULL,
                        test_graphics_flow_control_does_not_disturb_rt_compare);

    ret = g_test_run();
    if (dual_qts) {
        qtest_quit(dual_qts);
    }
    qtest_quit(qts);

    return ret;
}
