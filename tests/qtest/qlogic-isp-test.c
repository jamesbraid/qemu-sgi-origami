/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * QTest for the QLogic ISP1020 family SCSI host adapter.
 *
 * The device is a plain PCI adapter, so the qos graph exercises its register
 * contract on whichever generic PCI machine it can reach. Nothing asserted here
 * depends on the processor at the other end of the bus: the registers are
 * little-endian on the bus whatever the target, and the model declares that
 * rather than swapping by hand.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/module.h"
#include "libqos/qgraph.h"
#include "libqos/pci.h"
#include "hw/pci/pci_regs.h"
#include "scsi/constants.h"
#include "sgi-wait.h"

/* Register offsets within the 16-bit window. */
#define ISP_REG_ID_LOW      0x00
#define ISP_REG_ID_HIGH     0x02
#define ISP_REG_BUS_CFG0    0x04
#define ISP_REG_BUS_CFG1    0x06
#define ISP_REG_BUS_CTRL    0x08
#define ISP_REG_BUS_STATUS  0x0a
#define ISP_REG_SEMAPHORE   0x0c
#define ISP_REG_HOST_CMD    0xc0

#define QLOGIC_ISP_VENDOR_ID    0x1077
#define QLOGIC_ISP_DEVICE_ID    0x1020
#define QLOGIC_ISP1080_DEVICE_ID 0x1080
#define QLOGIC_ISP_REVISION     0x05
#define ISP_BUS_CFG0_HWREV      0x0006

#define QLOGIC_ISP_REG_WINDOW_SIZE  0x100

#define ISP_BUS_CFG1_FIFO_MASK      0x0070
#define ISP_BUS_CFG1_BANK_SELECT    0x0008
#define ISP_BUS_CFG1_BURST_ENABLE   0x0004

#define ISP_REG_DMA_CMD_CFG   0x20
#define ISP_REG_DMA_CMD_CTRL  0x22
#define ISP_REG_DMA_DATA_CFG  0x40
#define ISP_REG_DMA_DATA_CTRL 0x42
#define ISP_DMA_CFG_BURST_ENABLE  0x0002

#define ISP_BUS_CTRL_SOFT_RESET     0x0001
#define ISP_BUS_CTRL_INT_ENABLE     0x0002
#define ISP_BUS_CTRL_RISC_INT_ENABLE 0x0004

#define ISP_SEMAPHORE_LOCK      0x0001
#define ISP_SEMAPHORE_STATUS    0x0002

#define ISP_REG_NVRAM        0x0e
#define ISP_NVRAM_CLOCK      0x0001
#define ISP_NVRAM_CHIP_SEL   0x0002
#define ISP_NVRAM_DATA_OUT   0x0004
#define ISP_NVRAM_DATA_IN    0x0008
#define ISP_NVRAM_CMD_READ   6

#define ISP_REG_MAILBOX_BASE    0x70
#define ISP_MAILBOX_COUNT       8
#define ISP_MAILBOX(n)          (ISP_REG_MAILBOX_BASE + (n) * 2)

/* The queue pointers are these two mailboxes under a second name. */
#define ISP_REG_REQUEST_QUEUE   (ISP_REG_MAILBOX_BASE + 0x08)
#define ISP_REG_RESPONSE_QUEUE  (ISP_REG_MAILBOX_BASE + 0x0a)

#define ISP_MAILBOX1_SIGNATURE  0x4953
#define ISP_MAILBOX2_SIGNATURE  0x5020
#define ISP_MAILBOX3_SIGNATURE  0x2020
#define ISP_MAILBOX4_SIGNATURE  0x0001

#define ISP_MBOX_CMD_NOP                 0x0000
#define ISP_MBOX_CMD_LOAD_RAM            0x0001
#define ISP_MBOX_CMD_EXEC_FIRMWARE       0x0002
#define ISP_MBOX_CMD_DUMP_RAM            0x0003
#define ISP_MBOX_CMD_WRITE_RAM_WORD      0x0004
#define ISP_MBOX_CMD_READ_RAM_WORD       0x0005
#define ISP_MBOX_CMD_VERIFY_CHECKSUM     0x0007
#define ISP_MBOX_CMD_ABOUT_FIRMWARE      0x0008
#define ISP_MBOX_CMD_GET_FIRMWARE_STATUS 0x001f

#define ISP_MBOX_CMD_SET_INITIATOR_ID      0x0030
#define ISP_MBOX_CMD_SET_SELECTION_TIMEOUT 0x0031
#define ISP_MBOX_CMD_SET_RETRY_COUNT       0x0032
#define ISP_MBOX_CMD_SET_TAG_AGE_LIMIT      0x0033
#define ISP_MBOX_CMD_SET_CLOCK_RATE         0x0034
#define ISP_MBOX_CMD_SET_ACTIVE_NEGATION    0x0035
#define ISP_MBOX_CMD_SET_ASYNC_DATA_SETUP   0x0036
#define ISP_MBOX_CMD_SET_PCI_CONTROL        0x0037
#define ISP_MBOX_CMD_SET_TARGET_PARAMETERS  0x0038
#define ISP_MBOX_CMD_SET_DEVICE_QUEUE       0x0039
#define ISP_MBOX_CMD_SET_SYSTEM_PARAMETER   0x0045
#define ISP_MBOX_CMD_SET_FIRMWARE_FEATURES  0x004a
#define ISP_MBOX_CMD_SET_DATA_OVERRUN_RECOVERY 0x005a

#define ISP_MBOX_COMPLETE       0x4000
#define ISP_MBOX_INVALID        0x4001
#define ISP_MBOX_TEST_FAILED    0x4003

#define ISP_FIRMWARE_STATUS_MAX_REQUESTS 512

#define ISP_MBOX_CMD_MAILBOX_REG_TEST 0x0006
#define ISP_MBOX_CMD_INIT_REQ_QUEUE  0x0010
#define ISP_MBOX_CMD_INIT_RSP_QUEUE  0x0011
#define ISP_MBOX_CMD_INIT_REQ_QUEUE_A64 0x0052
#define ISP_MBOX_CMD_INIT_RSP_QUEUE_A64 0x0053
#define ISP_MBOX_CMD_BUS_RESET       0x0018
#define ISP_MBOX_CMD_PARAM_ERROR     0x4006

#define ISP_QUEUE_ENTRY_SIZE     64

#define ISP_ENTRY_TYPE_REQUEST      0x01
#define ISP_ENTRY_TYPE_CONTINUATION 0x02
#define ISP_ENTRY_TYPE_STATUS       0x03
#define ISP_ENTRY_TYPE_MARKER       0x04
/*
 * Documented but unused by every driver (qla1280.h): the stand-in for an
 * entry type this model does not implement.
 */
#define ISP_ENTRY_TYPE_EXTENDED_CMD 0x05

#define ISP_CONT_OFF_SEGS 8
#define ISP_CONT_SEGS     7

#define ISP_REQ_OFF_HANDLE       4
#define ISP_REQ_OFF_DEVICE       8
#define ISP_REQ_OFF_CDBLEN       10
#define ISP_REQ_OFF_TIMEOUT      16
#define ISP_REQ_OFF_SEGCOUNT     18
#define ISP_REQ_OFF_CDB          20
#define ISP_REQ_OFF_SEGS         32
#define ISP_SEG_SIZE             8

/*
 * The 64-bit addressing pair (see qlogic-isp.rst): Linux/IP27's only request
 * format. LUN and target are two separate bytes, not one packed word; each
 * segment is 12 bytes (a 64-bit address as two 32-bit words, low half first,
 * then a 32-bit length) instead of 8; two inline segments instead of four;
 * five per continuation instead of seven.
 */
#define ISP_ENTRY_TYPE_COMMAND_A64  0x09
#define ISP_ENTRY_TYPE_CONTINUE_A64 0x0a

#define ISP_A64_REQ_OFF_LUN      8
#define ISP_A64_REQ_OFF_TARGET   9
#define ISP_A64_REQ_OFF_CDBLEN   10
#define ISP_A64_REQ_OFF_TIMEOUT  16
#define ISP_A64_REQ_OFF_SEGCOUNT 18
#define ISP_A64_REQ_OFF_CDB      20
#define ISP_A64_REQ_OFF_SEGS     40
#define ISP_A64_SEG_SIZE         12

#define ISP_A64_CONT_OFF_SEGS 4
#define ISP_A64_CONT_SEGS     5

#define ISP_STATUS_OFF_HANDLE       4
#define ISP_STATUS_OFF_SCSI_STATUS  8
#define ISP_STATUS_OFF_COMPLETION   10
#define ISP_STATUS_OFF_STATE_FLAGS  12
#define ISP_STATUS_OFF_SENSE_LEN    18
#define ISP_STATUS_OFF_RESIDUAL     20
#define ISP_STATUS_OFF_SENSE_DATA   32

#define ISP_IOCB_COMPLETE    0x0000
#define ISP_IOCB_INCOMPLETE  0x0001
#define ISP_IOCB_RESET       0x0004

#define ISP_STATE_FLAG_GOT_BUS            0x0100
#define ISP_STATE_FLAG_GOT_SENSE          0x2000
#define ISP_STATE_FLAGS_ALL_PHASES        0x7f00
/* A GOOD command runs no auto-sense, so its phase mask omits the sense phase. */
#define ISP_STATE_FLAGS_NO_SENSE \
    (ISP_STATE_FLAGS_ALL_PHASES & ~ISP_STATE_FLAG_GOT_SENSE)

#define ISP_SCSI_STATUS_SENSE_VALID 0x0200

#define ISP_BUS_STATUS_INT_REQ      0x0002
#define ISP_BUS_STATUS_RISC_INT_REQ 0x0004

#define ISP_HOST_CMD_SHIFT          12
#define ISP_HOST_CMD_RESET_RISC     0x1
#define ISP_HOST_CMD_PAUSE_RISC     0x2
#define ISP_HOST_CMD_RELEASE_RISC   0x3
#define ISP_HOST_CMD_SET_HOST_INT   0x5
#define ISP_HOST_CMD_CLEAR_HOST_INT 0x6
#define ISP_HOST_CMD_CLEAR_RISC_INT 0x7

#define ISP_RISC_FLAG_HOST_INT      0x0080
#define ISP_RISC_FLAG_RESET         0x0040
#define ISP_RISC_FLAG_PAUSED        0x0020

#define ISP_REG_SXP_RISC_BASE   0x80
#define ISP_REG_SXP_RISC_LAST   0xbe    /* Last offset before host command. */

typedef struct QQlogicIsp QQlogicIsp;

struct QQlogicIsp {
    QOSGraphObject obj;
    QPCIDevice dev;
};

static void *qlogic_isp_get_driver(void *obj, const char *interface)
{
    QQlogicIsp *isp = obj;

    if (!g_strcmp0(interface, "pci-device")) {
        return &isp->dev;
    }

    fprintf(stderr, "%s not present in qlogic-isp\n", interface);
    g_assert_not_reached();
}

static void *qlogic_isp_create(void *pci_bus, QGuestAllocator *alloc,
                               void *addr)
{
    QQlogicIsp *isp = g_new0(QQlogicIsp, 1);
    QPCIBus *bus = pci_bus;

    qpci_device_init(&isp->dev, bus, addr);
    isp->obj.get_driver = qlogic_isp_get_driver;

    return &isp->obj;
}

/*
 * The revision byte is functional: OpenBSD derives the adapter's 60 MHz
 * clock from it.
 */
static void test_identity(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;

    g_assert_cmphex(qpci_config_readw(dev, PCI_VENDOR_ID), ==,
                    QLOGIC_ISP_VENDOR_ID);
    g_assert_cmphex(qpci_config_readw(dev, PCI_DEVICE_ID), ==,
                    QLOGIC_ISP_DEVICE_ID);
    g_assert_cmphex(qpci_config_readb(dev, PCI_REVISION_ID), ==,
                    QLOGIC_ISP_REVISION);
    /* Class 0x01 mass storage, subclass 0x00 SCSI. */
    g_assert_cmphex(qpci_config_readw(dev, PCI_CLASS_DEVICE), ==, 0x0100);
    /* The adapter presents one interrupt line, on INTA. */
    g_assert_cmphex(qpci_config_readb(dev, PCI_INTERRUPT_PIN), ==, 0x01);
}

/*
 * The ISP1040 takes a Latency Timer write. The reference Octane2's two
 * parts read 0x00004040 at configuration 0x0c after its PROM wrote 0x40 to
 * the timer. That shows only that 0x40 latches; which other bits do is
 * unknown.
 */
static void test_latency_timer(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;

    g_assert_cmphex(qpci_config_readb(dev, PCI_LATENCY_TIMER), ==, 0);
    qpci_config_writeb(dev, PCI_LATENCY_TIMER, 0x40);
    g_assert_cmphex(qpci_config_readb(dev, PCI_LATENCY_TIMER), ==, 0x40);
}

/*
 * Both BARs reach the same window of 16-bit registers. The two identity
 * words prove the stride: adjacent offsets, different values, so a coarser
 * decode returns the same value from both.
 */
static void test_window(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io, mmio;
    uint64_t io_size = 0, mmio_size = 0;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, &io_size);
    mmio = qpci_iomap(dev, 1, &mmio_size);

    g_assert_cmpuint(io_size, ==, QLOGIC_ISP_REG_WINDOW_SIZE);
    g_assert_cmpuint(mmio_size, ==, QLOGIC_ISP_REG_WINDOW_SIZE);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_ID_LOW), ==,
                    QLOGIC_ISP_VENDOR_ID);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_ID_HIGH), ==,
                    QLOGIC_ISP_DEVICE_ID);

    /* The memory window reaches the same registers as the I/O window. */
    g_assert_cmphex(qpci_io_readw(dev, mmio, ISP_REG_ID_LOW), ==,
                    QLOGIC_ISP_VENDOR_ID);
    g_assert_cmphex(qpci_io_readw(dev, mmio, ISP_REG_ID_HIGH), ==,
                    QLOGIC_ISP_DEVICE_ID);

    qpci_iounmap(dev, io);
    qpci_iounmap(dev, mmio);
}

/*
 * Bus configuration 0's revision field runs one ahead of the PCI byte, so
 * the same part reports 5 there and 6 here; Linux reads this one. The
 * whole register is asserted -- the nibble alone passes with stray bits.
 */
static void test_bus_cfg0_revision(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG0), ==,
                    ISP_BUS_CFG0_HWREV);
    /*
     * The value Linux tests for is the ISP1040A's broken-FIFO workaround, and
     * this part must not select it.
     */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG0) & 0x000f, !=,
                    0x0004);

    qpci_iounmap(dev, io);
}

/*
 * The signature is the observable that proves reset ran: every other
 * register resets to zero, which an uninitialised structure also holds.
 * It also pins the device to a parent that resets it.
 */
static void test_reset_signature(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==,
                    ISP_MAILBOX1_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==,
                    ISP_MAILBOX2_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(3)), ==,
                    ISP_MAILBOX3_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(4)), ==,
                    ISP_MAILBOX4_SIGNATURE);

    /* The mailboxes the signature does not occupy reset to zero. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==, 0);
    for (i = 5; i < ISP_MAILBOX_COUNT; i++) {
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(i)), ==, 0);
    }

    /* So do the bus interface registers. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);

    qpci_iounmap(dev, io);
}

/*
 * Linux's qla1280_chip_diag() aborts the attach on any mismatch here,
 * before issuing a single mailbox command; the exact PROD_ID comparison
 * from qla1280.h.
 */
static void test_linux_product_id_check(void *obj, void *data,
                                        QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    uint16_t mbox1, mbox2, mbox3, mbox4;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    mbox1 = qpci_io_readw(dev, io, ISP_MAILBOX(1));
    mbox2 = qpci_io_readw(dev, io, ISP_MAILBOX(2));
    mbox3 = qpci_io_readw(dev, io, ISP_MAILBOX(3));
    mbox4 = qpci_io_readw(dev, io, ISP_MAILBOX(4));

    g_assert_cmphex(mbox1, ==, 0x4953);
    g_assert_true(mbox2 == 0x0000 || mbox2 == 0x5020);
    g_assert_cmphex(mbox3, ==, 0x2020);
    g_assert_cmphex(mbox4, ==, 0x0001);

    qpci_iounmap(dev, io);
}

/*
 * The guest polls this bit to zero and fails the attach otherwise. State
 * is dirtied first, so a reset that clears its own bit and nothing else
 * fails here.
 */
static void test_soft_reset(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    /* Dirty everything the reset is supposed to put back. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, ISP_BUS_CFG1_BURST_ENABLE);
    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, ISP_SEMAPHORE_LOCK);
    qpci_io_writew(dev, io, ISP_MAILBOX(1), 0xdead);
    qpci_io_writew(dev, io, ISP_MAILBOX(7), 0xbeef);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_PAUSE_RISC << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==, 0xdead);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);

    /* The bit is clear on the first read, and took the rest with it. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==,
                    ISP_MAILBOX1_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(7)), ==, 0);

    qpci_iounmap(dev, io);
}

/*
 * Round-trips owned fields, drops the rest. All four FIFO encodings run,
 * or a model storing only some bits passes a single-value check.
 */
static void test_bus_cfg1(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    const uint16_t fifo[] = { 0x0010, 0x0020, 0x0030, 0x0040 };
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    for (i = 0; i < (int)ARRAY_SIZE(fifo); i++) {
        qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, fifo[i]);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==, fifo[i]);
    }

    /* The combination OpenBSD actually programs: 64 bytes, bursts enabled. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1,
                   0x0030 | ISP_BUS_CFG1_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==,
                    0x0030 | ISP_BUS_CFG1_BURST_ENABLE);

    /* The bank select is a bit this register owns, so it survives a write. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, ISP_BUS_CFG1_BANK_SELECT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==,
                    ISP_BUS_CFG1_BANK_SELECT);

    /* Bits it does not own read back zero rather than whatever was written. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==,
                    ISP_BUS_CFG1_FIFO_MASK | ISP_BUS_CFG1_BANK_SELECT |
                    ISP_BUS_CFG1_BURST_ENABLE);

    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0);
    qpci_iounmap(dev, io);
}

/*
 * The two DMA blocks' config registers are independent storage; OpenBSD's
 * attach read-modify-writes each and must see back what it wrote.
 */
static void test_dma_block_cfg(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    /* Resets to zero. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG), ==, 0);

    /* The exact read-modify-write OpenBSD performs on each block. */
    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CFG,
                   qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG) |
                   ISP_DMA_CFG_BURST_ENABLE);
    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CFG,
                   qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG) |
                   ISP_DMA_CFG_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);

    /* The two blocks are independent: clearing one leaves the other set. */
    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CFG, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);

    /* Reserved bits read back zero rather than whatever was written. */
    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CFG, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);

    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CFG, 0);
    qpci_iounmap(dev, io);
}

/*
 * The control register keeps nothing; what this guards is the neighbour.
 * A decode that swallows the low address bit lands this write on the
 * config register, invisibly -- so the assertion is that the config value
 * survives the control write beside it.
 */
static void test_dma_block_ctrl_is_inert(void *obj, void *data,
                                         QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    /* Clear-channel and reset-interrupt together, as the firmware writes it. */
    const uint16_t clear_channel = 0x000a;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CFG, ISP_DMA_CFG_BURST_ENABLE);
    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CFG, ISP_DMA_CFG_BURST_ENABLE);

    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CTRL, clear_channel);
    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CTRL, clear_channel);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_DATA_CFG), ==,
                    ISP_DMA_CFG_BURST_ENABLE);

    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CFG, 0);
    qpci_io_writew(dev, io, ISP_REG_DMA_DATA_CFG, 0);
    qpci_iounmap(dev, io);
}

/*
 * The two interrupt enables are stored and the status register beside them is
 * read-only. The guest sets both enables in one write, which is the case
 * asserted first.
 */
static void test_bus_ctrl_and_status(void *obj, void *data,
                                     QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL,
                   ISP_BUS_CTRL_INT_ENABLE | ISP_BUS_CTRL_RISC_INT_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==,
                    ISP_BUS_CTRL_INT_ENABLE | ISP_BUS_CTRL_RISC_INT_ENABLE);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==, 0);

    /*
     * Writing every bit sets the two enables and no others. The soft reset bit
     * is in that write and clears itself, so it does not appear either.
     */
    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==, 0);

    /* The status register ignores writes: no source has posted anything. */
    qpci_io_writew(dev, io, ISP_REG_BUS_STATUS, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);

    qpci_iounmap(dev, io);
}

/*
 * The semaphore holds its two bits and the guest releases it by writing the
 * register back to zero, which is the operation its interrupt acknowledgement
 * depends on.
 */
static void test_semaphore(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, ISP_SEMAPHORE_LOCK);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==,
                    ISP_SEMAPHORE_LOCK);

    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==,
                    ISP_SEMAPHORE_LOCK | ISP_SEMAPHORE_STATUS);

    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0);
    qpci_iounmap(dev, io);
}

/*
 * Distinct values in all eight, read back after all writes, so a shared
 * register or dropped address bits fail rather than pass eight separate
 * round-trips. Mailboxes 4 and 5 are ordinary storage with no queue
 * initialised, which the firmware's register test depends on.
 */
static void test_mailboxes(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    for (i = 0; i < ISP_MAILBOX_COUNT; i++) {
        qpci_io_writew(dev, io, ISP_MAILBOX(i), 0x1000 + i);
    }
    for (i = 0; i < ISP_MAILBOX_COUNT; i++) {
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(i)), ==,
                        0x1000 + i);
    }

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    qpci_iounmap(dev, io);
}

/*
 * Mailboxes 4 and 5 under their queue-pointer names. With no queue
 * configured both are plain storage; request-in resets to 0x0001, the
 * value Linux's product-ID check requires. Once queues exist, a read of
 * either answers the adapter's own count, never an echo of the guest's
 * write -- and a synchronously draining ring makes the two coincide,
 * which is why only the unconfigured state can show the sourcing. The
 * write half of response-in's contract is
 * test_ack_does_not_erase_a_later_completion's job.
 */
static void test_queue_pointers(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==,
                    ISP_MAILBOX4_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 0x0021);
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, 0x0043);

    /*
     * No queue yet, so both echo: the firmware's register test writes a
     * pattern across these two before initialising anything.
     */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 0x0021);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0x0043);

    /* The mailbox name is the same address, so it reads the same answer. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(4)), ==, 0x0021);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(5)), ==, 0x0043);

    /* Reset restores the identity value the product-ID check reads. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(4)), ==,
                    ISP_MAILBOX4_SIGNATURE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(5)), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    qpci_iounmap(dev, io);
}

/*
 * The top four bits of a write are the command; a read reports the RISC
 * state. Pause, reset, release run consecutively in a real attach.
 */
static void test_host_command(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_PAUSE_RISC << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==,
                    ISP_RISC_FLAG_PAUSED);

    /* Reset replaces every flag; the paused flag must not survive it. */
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_RESET_RISC << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==,
                    ISP_RISC_FLAG_RESET);

    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_RELEASE_RISC << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==,
                    ISP_RISC_FLAG_HOST_INT);

    /* A no-op on real hardware: the flag it suggests clearing survives. */
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_HOST_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==,
                    ISP_RISC_FLAG_HOST_INT);

    /* Clearing the RISC interrupt is what actually clears it. */
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);

    /* The same command number in the low bits must do nothing. */
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD, ISP_HOST_CMD_PAUSE_RISC);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);

    qpci_iounmap(dev, io);
}

/*
 * Bank select is bit 3; the observable of it working is the same offset
 * holding two values. Bit 0 is the wrong constant a driver header offers,
 * so it is set too and must switch nothing.
 */
static void test_sxp_risc_bank_select(void *obj, void *data,
                                      QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    /* Reset leaves bit 3 clear, so the RISC bank answers first. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1) &
                    ISP_BUS_CFG1_BANK_SELECT, ==, 0);

    qpci_io_writew(dev, io, ISP_REG_SXP_RISC_BASE, 0x1234);
    qpci_io_writew(dev, io, ISP_REG_SXP_RISC_LAST, 0x5566);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x1234);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_LAST), ==, 0x5566);

    /* Selecting the SXP bank hides that value behind the bank's own zero. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, ISP_BUS_CFG1_BANK_SELECT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_LAST), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_SXP_RISC_BASE, 0x7890);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x7890);

    /* Clearing the select uncovers the RISC bank's value again, unharmed. */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x1234);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_LAST), ==, 0x5566);

    /*
     * Bit 0 is not stored by bus configuration 1 at all, so setting it
     * alongside the RISC selection changes neither the readable register nor
     * which bank answers at 0x80.
     */
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0x0001);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x1234);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    qpci_iounmap(dev, io);
}

/*
 * A no-op proves the mailbox engine runs, not just its registers: the
 * semaphore lock and status bits only go non-zero as side effects of
 * processing, distinguishing an engine from storage.
 */
static void test_mailbox_nop(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_MAILBOX(0), ISP_MBOX_CMD_NOP);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==,
                    ISP_SEMAPHORE_LOCK);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);

    /*
     * Two-step acknowledgement: clear the RISC interrupt, then release the
     * semaphore in a separate write.
     */
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_HOST_CMD), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==,
                    ISP_SEMAPHORE_LOCK);

    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==, 0);

    qpci_iounmap(dev, io);
}

/*
 * An unimplemented command still completes, as invalid: the protocol has
 * no way to leave a command pending.
 */
static void test_mailbox_invalid_command(void *obj, void *data,
                                         QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_MAILBOX(0), 0x00ff);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_INVALID);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==,
                    ISP_SEMAPHORE_LOCK);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);

    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0);
    qpci_iounmap(dev, io);
}

/* Loads mailboxes 0 through 3 and triggers processing; caller reads back. */
static void qlogic_isp_mbox_call4(QPCIDevice *dev, QPCIBar io, uint16_t mb0,
                                  uint16_t mb1, uint16_t mb2, uint16_t mb3)
{
    qpci_io_writew(dev, io, ISP_MAILBOX(0), mb0);
    qpci_io_writew(dev, io, ISP_MAILBOX(1), mb1);
    qpci_io_writew(dev, io, ISP_MAILBOX(2), mb2);
    qpci_io_writew(dev, io, ISP_MAILBOX(3), mb3);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);
}

static void qlogic_isp_ack(QPCIDevice *dev, QPCIBar io)
{
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    qpci_io_writew(dev, io, ISP_REG_SEMAPHORE, 0);
}

/*
 * Download, verify, execute, and confirm the engine still answers; the
 * image is never run. Its checksum is genuinely zero by construction, so
 * the verify is not the model agreeing with itself.
 */
static void test_firmware_download(void *obj, void *data,
                                   QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    const uint16_t base = 0x1000;
    const uint16_t image[] = { 0x0000, 0x0000, 0xfffc, 0x0004 };
    size_t i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    for (i = 0; i < ARRAY_SIZE(image); i++) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_WRITE_RAM_WORD,
                              base + i, image[i], 0);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                        ISP_MBOX_COMPLETE);
        qlogic_isp_ack(dev, io);
    }

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_VERIFY_CHECKSUM, base, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==, 0);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_EXEC_FIRMWARE, base, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* The mailbox engine answers a plain command the same as before. */
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_NOP, 0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * A non-zero sum answers failure with the sum in mailbox 1; without this
 * half, a model that never runs the checksum passes the zero-sum test.
 */
static void test_verify_checksum_failure(void *obj, void *data,
                                         QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    const uint16_t base = 0x2000;
    const uint16_t image[] = { 0x0001, 0x0002, 0x0003, 0x0004 };
    size_t i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    for (i = 0; i < ARRAY_SIZE(image); i++) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_WRITE_RAM_WORD,
                              base + i, image[i], 0);
        qlogic_isp_ack(dev, io);
    }

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_VERIFY_CHECKSUM, base, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_TEST_FAILED);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==, 0x000a);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/* Initializes a block transfer's address mailboxes and word count. */
static void qlogic_isp_ram_block_call(QPCIDevice *dev, QPCIBar io,
                                      uint16_t cmd, uint16_t base,
                                      uint64_t host, uint16_t count)
{
    qpci_io_writew(dev, io, ISP_MAILBOX(4), count);
    qpci_io_writew(dev, io, ISP_MAILBOX(6), (host >> 48) & 0xffff);
    qpci_io_writew(dev, io, ISP_MAILBOX(7), (host >> 32) & 0xffff);
    qlogic_isp_mbox_call4(dev, io, cmd, base,
                          (host >> 16) & 0xffff, host & 0xffff);
}

/*
 * Round trip through the adapter's memory. The answer mailbox is poisoned
 * before each read, the reads run in reverse order of the writes, and the
 * highest offset is included as the off-by-one boundary.
 */
static void test_read_ram_word_round_trip(void *obj, void *data,
                                          QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    const uint16_t offsets[] = { 0x0000, 0x1234, 0xffff };
    const uint16_t values[] = { 0xa5a5, 0x0001, 0xdead };
    size_t i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    for (i = 0; i < ARRAY_SIZE(offsets); i++) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_WRITE_RAM_WORD,
                              offsets[i], values[i], 0);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                        ISP_MBOX_COMPLETE);
        qlogic_isp_ack(dev, io);
    }

    for (i = ARRAY_SIZE(offsets); i-- > 0; ) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_READ_RAM_WORD,
                              offsets[i], 0x5a5a, 0xc3c3);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                        ISP_MBOX_COMPLETE);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==, values[i]);
        /*
         * Mailbox 3 is an output of this command and reads zero. It is loaded
         * non-zero above, so this fails against a model that answers only
         * mailbox 2 and leaves the previous command's value in 3.
         */
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(3)), ==, 0);
        qlogic_isp_ack(dev, io);
    }

    qpci_iounmap(dev, io);
}

/*
 * Load and dump round trip, cross-checked against the single-word path.
 * The destination is pre-filled so a dump that never ran is visible, and
 * the 16-bit offset wrap is driven: a load at the highest offset puts its
 * second word at zero.
 */
static void test_ram_block_dma_round_trip(void *obj, void *data,
                                          QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t src, dst;
    const uint16_t base = 0x2000;
    const uint16_t count = 8;
    uint8_t pattern[16], filler[16], got[16];
    size_t i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    src = guest_alloc(alloc, sizeof(pattern));
    dst = guest_alloc(alloc, sizeof(got));

    for (i = 0; i < sizeof(pattern); i++) {
        pattern[i] = 0x10 + i;
        filler[i] = 0xbb;
    }
    qtest_memwrite(qts, src, pattern, sizeof(pattern));
    qtest_memwrite(qts, dst, filler, sizeof(filler));

    /* Plain RAM commands must ignore high words left by earlier commands. */
    qpci_io_writew(dev, io, ISP_MAILBOX(6), 0x6666);
    qpci_io_writew(dev, io, ISP_MAILBOX(7), 0x7777);
    qpci_io_writew(dev, io, ISP_MAILBOX(4), count);
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_LOAD_RAM, base,
                          src >> 16, src & 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(6)), ==, 0x6666);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(7)), ==, 0x7777);
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_DUMP_RAM, base,
                          dst >> 16, dst & 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(6)), ==, 0x6666);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(7)), ==, 0x7777);
    qtest_memread(qts, dst, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), pattern, sizeof(pattern));

    /*
     * The block path and the single-word path address the same storage. The
     * first pattern word sits little-endian in guest memory, which is the
     * order the byte-order check pins on its own.
     */
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_READ_RAM_WORD, base,
                          0x5a5a, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==,
                    pattern[0] | (pattern[1] << 8));
    qlogic_isp_ack(dev, io);

    qlogic_isp_ram_block_call(dev, io, ISP_MBOX_CMD_LOAD_RAM, 0xffff, src, 2);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_READ_RAM_WORD, 0x0000,
                          0x5a5a, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==,
                    pattern[2] | (pattern[3] << 8));
    qlogic_isp_ack(dev, io);

    guest_free(alloc, src);
    guest_free(alloc, dst);
    qpci_iounmap(dev, io);
}

/*
 * The block path's byte order, read as raw bytes: a round trip cancels
 * either order. Both directions run -- a model could differ per direction
 * -- and the expected bytes are explicit, not derived from the host.
 */
static void test_ram_dma_byte_order(void *obj, void *data,
                                    QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t buf;
    const uint16_t base = 0x3000;
    uint8_t raw[2];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    buf = guest_alloc(alloc, sizeof(raw));

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_WRITE_RAM_WORD, base,
                          0x1234, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_ram_block_call(dev, io, ISP_MBOX_CMD_DUMP_RAM, base, buf, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qtest_memread(qts, buf, raw, sizeof(raw));
    g_assert_cmphex(raw[0], ==, 0x34);
    g_assert_cmphex(raw[1], ==, 0x12);

    raw[0] = 0x78;
    raw[1] = 0x56;
    qtest_memwrite(qts, buf, raw, sizeof(raw));

    qlogic_isp_ram_block_call(dev, io, ISP_MBOX_CMD_LOAD_RAM, base, buf, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_READ_RAM_WORD, base,
                          0x5a5a, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==, 0x5678);
    qlogic_isp_ack(dev, io);

    guest_free(alloc, buf);
    qpci_iounmap(dev, io);
}

/*
 * Completion is the only hard requirement; the version triple is this
 * model's own declaration, which no guest inspects.
 */
static void test_about_firmware(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_ABOUT_FIRMWARE, 0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(6)), ==, 0);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * 512 sizes every queue the guest allocates; asserted explicitly because
 * it is a recorded decision, not a driver-confirmed value.
 */
static void test_get_firmware_status(void *obj, void *data,
                                     QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_GET_FIRMWARE_STATUS, 0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(2)), ==,
                    ISP_FIRMWARE_STATUS_MAX_REQUESTS);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * The config setters in bring-up order. OpenBSD's qlw_attach() aborts the
 * attach the instant any one answers invalid, before creating the SCSI
 * bus; completion is the entire contract.
 */
static void test_config_setters(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_FIRMWARE_FEATURES, 1, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_CLOCK_RATE, 60, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_RETRY_COUNT, 2, 1, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_ASYNC_DATA_SETUP, 6, 6, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_ACTIVE_NEGATION, 0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_TAG_AGE_LIMIT, 8, 8, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_SELECTION_TIMEOUT,
                          250, 250, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_INITIATOR_ID, 7, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_TARGET_PARAMETERS,
                          0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_DEVICE_QUEUE, 0, 32, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /*
     * Three more only Linux issues, whose status its caller discards --
     * answered anyway so documented commands are not unmodelled noise.
     */
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_PCI_CONTROL, 2, 2, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_SYSTEM_PARAMETER, 0, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_DATA_OVERRUN_RECOVERY,
                          2, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/* Writes a 32-bit little-endian value into a request/status entry buffer. */
static void isp_put32(uint8_t *entry, int off, uint32_t val)
{
    uint32_t le = cpu_to_le32(val);

    memcpy(entry + off, &le, 4);
}

static void isp_put16(uint8_t *entry, int off, uint16_t val)
{
    uint16_t le = cpu_to_le16(val);

    memcpy(entry + off, &le, 2);
}

static uint32_t isp_get32(const uint8_t *entry, int off)
{
    uint32_t le;

    memcpy(&le, entry + off, 4);
    return le32_to_cpu(le);
}

static uint16_t isp_get16(const uint8_t *entry, int off)
{
    uint16_t le;

    memcpy(&le, entry + off, 2);
    return le16_to_cpu(le);
}

/*
 * Plain queue commands load only the 32-bit address in mailboxes 2 and 3.
 * A64 commands also load the high address in mailboxes 6 and 7.
 */
static uint16_t isp_init_queue(QPCIDevice *dev, QPCIBar io, uint16_t cmd,
                               uint16_t count, uint64_t addr)
{
    qpci_io_writew(dev, io, ISP_MAILBOX(1), count);
    qpci_io_writew(dev, io, ISP_MAILBOX(2), (addr >> 16) & 0xffff);
    qpci_io_writew(dev, io, ISP_MAILBOX(3), addr & 0xffff);
    if (cmd == ISP_MBOX_CMD_INIT_REQ_QUEUE_A64 ||
        cmd == ISP_MBOX_CMD_INIT_RSP_QUEUE_A64) {
        qpci_io_writew(dev, io, ISP_MAILBOX(6), (addr >> 48) & 0xffff);
        qpci_io_writew(dev, io, ISP_MAILBOX(7), (addr >> 32) & 0xffff);
    }
    qpci_io_writew(dev, io, ISP_MAILBOX(0), cmd);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);

    return qpci_io_readw(dev, io, ISP_MAILBOX(0));
}

/*
 * A zero address or entry count is rejected: the model must not silently
 * accept a queue it was not given.
 */
static void test_init_queue_rejects_zero(void *obj, void *data,
                                         QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   0, 0x1000), ==,
                    ISP_MBOX_CMD_PARAM_ERROR);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, 0), ==,
                    ISP_MBOX_CMD_PARAM_ERROR);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * The firmware's walking-pattern register test runs before any queue is
 * initialised, so mailboxes 4 and 5 must echo then; with queues live, both
 * answer the adapter's own counts, and echo is deliberately not asserted
 * -- asserting it would re-encode the completion-erasure bug.
 */
static void test_mailbox_register_test(void *obj, void *data,
                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    uint64_t rqst_addr, resp_addr;
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    /* No queue initialised: every mailbox echoes, and the command completes. */
    for (i = 1; i < ISP_MAILBOX_COUNT; i++) {
        qpci_io_writew(dev, io, ISP_MAILBOX(i), 0x1111 * i);
    }
    qpci_io_writew(dev, io, ISP_MAILBOX(0), ISP_MBOX_CMD_MAILBOX_REG_TEST);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    for (i = 1; i < ISP_MAILBOX_COUNT; i++) {
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(i)), ==,
                        0x1111 * i);
    }
    qlogic_isp_ack(dev, io);

    /* With queues live, both addresses answer the adapter's own counts. */
    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Nothing has been produced or consumed yet, so both read zero. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0);

    /*
     * An acknowledgement write to the response pointer is recorded as the
     * guest's consumer position and must leave the adapter's published
     * producer count alone -- which is what a read of that address answers.
     */
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, 3);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0);

    guest_free(alloc, rqst_addr);
    guest_free(alloc, resp_addr);
    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    qpci_iounmap(dev, io);
}

/*
 * The steady-state ring contract: a published command entry produces a
 * status entry with the same handle, the response pointer advanced, and an
 * interrupt with the semaphore clear -- an I/O completion is not a mailbox
 * result. Test-unit-ready moves no data, keeping this to the ring protocol.
 */
static void test_command_round_trip(void *obj, void *data,
                                    QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    const uint32_t handle = 0x1234abcd;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    qpci_io_writew(dev, io, ISP_MAILBOX(6), 0xa55a);
    qpci_io_writew(dev, io, ISP_MAILBOX(7), 0x5aa5);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    qpci_io_writew(dev, io, ISP_MAILBOX(6), 0x1234);
    qpci_io_writew(dev, io, ISP_MAILBOX(7), 0x5678);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;    /* entry_count: no continuations needed. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, handle);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);    /* bus 0, target 0, lun 0. */
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    /* Test unit ready: an all-zero six-byte CDB. */

    /*
     * The first command answers the power-on unit attention (generic SCSI
     * behaviour; virtio-scsi's suite relies on the same). Asserting the
     * specific condition plus a clean second command distinguishes a
     * relaying model from one inventing a fixed answer.
     */
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SEMAPHORE), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, handle);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(status[ISP_STATUS_OFF_SENSE_DATA + 2] & 0x0f, ==,
                    UNIT_ATTENTION);

    qlogic_isp_ack(dev, io);

    /*
     * Second command: the unit attention is clear, so this one is clean.
     * This device consumed the first entry, so it expects the second at the
     * next ring slot, not the one it already read.
     */
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, handle);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * A status entry zeroes its whole slot before writing. Proven by putting
 * real sense data in a slot first, then wrapping a clean completion onto
 * it: sense_len zero and zero sense bytes afterwards distinguishes
 * "zeroed" from "never written", which a fresh slot cannot.
 */
static void test_status_entry_clears_stale_bytes(void *obj, void *data,
                                                  QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    /* Command 1, into slot 0: the automatic power-on unit attention. */
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAGS_ALL_PHASES);
    g_assert_cmpint(isp_get16(status, ISP_STATUS_OFF_SENSE_LEN), >, 0);
    g_assert_cmphex(status[ISP_STATUS_OFF_SENSE_DATA + 2] & 0x0f, ==,
                    UNIT_ATTENTION);

    qlogic_isp_ack(dev, io);
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE,
                   qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE));

    /* Command 2, into slot 1: clean, no sense. Slot 0 is untouched so far. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);

    qlogic_isp_ack(dev, io);
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE,
                   qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE));

    /*
     * Command 3 wraps the two-entry ring back onto slot 0 -- the slot
     * command 1's unit attention sense data occupied. Clean again, so if
     * anything from command 1 survives here it is stale, not this
     * command's own answer.
     */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x3);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 3);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x3);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAGS_NO_SENSE);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SENSE_LEN), ==, 0);
    for (i = 0; i < 32; i++) {
        g_assert_cmphex(status[ISP_STATUS_OFF_SENSE_DATA + i], ==, 0);
    }

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * State flags name the SCSI phases a command traversed. Auto-sense runs only
 * after a CHECK CONDITION, so a GOOD command must not raise the sense phase.
 * Posting it on every completion made IRIX read a clean CD-ROM MODE SELECT as
 * an unexpected sense phase and reissue it without bound, wedging the boot.
 */
static void test_state_flags_track_sense_phase(void *obj, void *data,
                                               QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    /*
     * Command 1: TEST UNIT READY on a freshly attached device answers the
     * power-on unit attention -- a CHECK CONDITION whose auto-sense the
     * adapter reports, so the sense phase belongs in the mask here.
     */
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmpint(isp_get16(status, ISP_STATUS_OFF_SENSE_LEN), >, 0);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS) &
                    ISP_STATE_FLAG_GOT_SENSE, ==, ISP_STATE_FLAG_GOT_SENSE);

    qlogic_isp_ack(dev, io);
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE,
                   qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE));

    /*
     * Command 2: the unit attention is cleared, so TEST UNIT READY now
     * returns GOOD with no sense. The sense phase must be absent, and the
     * whole mask equals the no-sense set.
     */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                  sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SENSE_LEN), ==, 0);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS) &
                    ISP_STATE_FLAG_GOT_SENSE, ==, 0);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAGS_NO_SENSE);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * The selection timeout cases pin the model's choices for the
 * set-selection-timeout command (0x0031): the millisecond unit is inferred,
 * the chip's power-on default (250 here) unknown and the effect of a retry
 * count on the wait unknown.
 */
#define ISP_ABSENT_HANDLE   0x9
#define ISP_NO_RESET        0xffff
#define ISP_MS_NS           (1000 * 1000)

/*
 * Queues up, an optional selection timeout programmed (0xffff leaves the
 * adapter's default), an optional bus reset carrying a delay of hold_s
 * seconds (ISP_NO_RESET for none), and one command sent to a target nothing
 * is attached at. Returns the response ring's address, which reads as zero
 * until the completion is written.
 */
static uint64_t isp_send_to_absent_target(QPCIDevice *dev, QPCIBar io,
                                          QGuestAllocator *alloc,
                                          uint16_t timeout_ms,
                                          uint16_t hold_s)
{
    QTestState *qts = dev->bus->qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t blank[ISP_QUEUE_ENTRY_SIZE] = { 0 };

    /*
     * Two entries, not one: a one-entry ring wraps producer 1 back onto
     * consumer 0 and can never say "one entry arrived".
     */
    rqst_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    qtest_memwrite(qts, resp_addr, blank, sizeof(blank));

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    if (timeout_ms != 0xffff) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_SET_SELECTION_TIMEOUT,
                              timeout_ms, 0, 0);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                        ISP_MBOX_COMPLETE);
        qlogic_isp_ack(dev, io);
    }

    if (hold_s != ISP_NO_RESET) {
        qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_BUS_RESET, hold_s, 0, 0);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                        ISP_MBOX_COMPLETE);
        qlogic_isp_ack(dev, io);
    }

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, ISP_ABSENT_HANDLE);
    /* Target 5, lun 0: nothing this qos-graph node attaches there. */
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 5 << 8);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    return resp_addr;
}

static bool isp_completion_posted(QTestState *qts, uint64_t resp_addr)
{
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qtest_memread(qts, resp_addr, status, sizeof(status));
    return isp_get32(status, ISP_STATUS_OFF_HANDLE) == ISP_ABSENT_HANDLE;
}

/*
 * Linux walks state_flags on an incomplete completion to pick which
 * failure to report; a missing device must say bus reached, nothing past
 * it. A selection of an absent target ends when the guest's selection timeout
 * runs out, not when the entry is read. With no timeout programmed the
 * adapter waits its default of 250 ms of virtual time.
 */
static void test_no_device_incomplete_state_flags(void *obj, void *data,
                                                   QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 0xffff,
                                          ISP_NO_RESET);

    qtest_clock_step(qts, 250 * ISP_MS_NS - 1);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 1);
    g_assert_true(isp_completion_posted(qts, resp_addr));

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_INCOMPLETE);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAG_GOT_BUS);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/* The value the guest programs sets the delay, shorter or longer. */
static void test_selection_timeout_sets_the_delay(void *obj, void *data,
                                                  QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    /* Shorter than the default: done long before 250 ms. */
    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40,
                                          ISP_NO_RESET);
    qtest_clock_step(qts, 40 * ISP_MS_NS - 1);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 1);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

static void test_selection_timeout_longer_than_default(void *obj, void *data,
                                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    /* Past the default, so a fixed 250 ms would already have answered. */
    resp_addr = isp_send_to_absent_target(dev, io, alloc, 600,
                                          ISP_NO_RESET);
    qtest_clock_step(qts, 250 * ISP_MS_NS);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 350 * ISP_MS_NS - 1);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 1);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/* A soft reset cancels the wait: nothing is posted afterwards. */
static void test_soft_reset_cancels_selection_wait(void *obj, void *data,
                                                   QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40,
                                          ISP_NO_RESET);
    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);

    /*
     * The reset zeroed the rings, which alone would swallow a late
     * completion; building the response ring again at the same address
     * leaves only a surviving timer able to write into it.
     */
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    qtest_clock_step(qts, 1000 * ISP_MS_NS);
    g_assert_false(isp_completion_posted(qts, resp_addr));

    qpci_iounmap(dev, io);
}

/*
 * A bus reset destroys the commands outstanding on the bus, and the drivers
 * (qla1280 CS_RESET, isp RQCS_RESET_OCCURRED, qlw STATUS_RESET) all handle a
 * reset completion for them; that much is established. That the firmware
 * sends one for a selection still waiting for an absent target is inferred
 * (set-selection-timeout command 0x0031), and the model
 * does so: it ends with the reset completion at once, not with the
 * selection timeout later, and the command completes only once.
 */
static void test_bus_reset_retires_selection_wait(void *obj, void *data,
                                                  QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 600,
                                          ISP_NO_RESET);
    qtest_clock_step(qts, 100 * ISP_MS_NS);
    g_assert_false(isp_completion_posted(qts, resp_addr));

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_BUS_RESET, 1, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    g_assert_true(isp_completion_posted(qts, resp_addr));
    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_RESET);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);

    /* The selection timeout runs out later and posts nothing more. */
    qtest_clock_step(qts, 1000 * ISP_MS_NS);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);

    qpci_iounmap(dev, io);
}

/*
 * The driver builds the request ring again while a selection waits. Model
 * choice; nothing says what the chip does to a selection in progress. Here the
 * wait is not tied to a ring entry, so it still posts its completion, once,
 * when the timeout runs out.
 */
static void test_request_queue_init_keeps_selection_wait(void *obj, void *data,
                                                         QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr, new_rqst;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40,
                                          ISP_NO_RESET);
    qtest_clock_step(qts, 10 * ISP_MS_NS);

    new_rqst = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, new_rqst), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_false(isp_completion_posted(qts, resp_addr));

    qtest_clock_step(qts, 30 * ISP_MS_NS);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_INCOMPLETE);
    qtest_clock_step(qts, 1000 * ISP_MS_NS);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);

    qpci_iounmap(dev, io);
}

/*
 * The ISP1040's one bus holds off after a bus reset the same way: an absent
 * target's command waits out the hold and then its selection timeout
 * (bus-reset command 0x0018: both are model
 * choices on inferred ground). The ring-slot withholding is the 12160 test's
 * to pin; here the single-channel part must hold, release, and take a delay
 * of zero as no hold.
 */
static void test_bus_reset_hold_then_selection_timeout(void *obj, void *data,
                                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40, 1);
    qtest_clock_step(qts, 40 * ISP_MS_NS);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 1000 * ISP_MS_NS - 1);
    g_assert_false(isp_completion_posted(qts, resp_addr));
    qtest_clock_step(qts, 1);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

static void test_bus_reset_delay_zero_holds_nothing(void *obj, void *data,
                                                    QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40, 0);
    qtest_clock_step(qts, 40 * ISP_MS_NS);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * An unrecognized entry type answers INCOMPLETE for the handle the guest
 * is waiting on, at the offset every handle-carrying type shares, rather
 * than being consumed silently -- the failure that hung a real boot.
 */
static void test_unrecognized_entry_type_incomplete(void *obj, void *data,
                                                     QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    /* Two entries: a one-entry ring can never publish anything. */
    rqst_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_EXTENDED_CMD;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x64);

    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x64);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_INCOMPLETE);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==, 0);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * The cursor advances by an entry's own entry_count, so a continuation
 * never reaches the default case alone. A regression to plain +1 would
 * read the continuation's offset 4 -- a DMA address, not a handle -- and
 * fail some unrelated in-flight command. "Exactly one completion" is
 * asserted both by the producer count and by poisoning the second
 * response slot, since the count alone stops working when the ring size
 * changes.
 */
static void test_unrecognized_entry_type_consumes_continuation(void *obj,
                                                                void *data,
                                                                QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t cont[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t poison[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    /*
     * Three request entries so producer=2 stays distinct from consumer=0;
     * the two-slot response ring's second slot is the poisoned witness.
     */
    rqst_addr = guest_alloc(alloc, 3 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   3, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Poison the second response slot so an unwanted write to it is visible. */
    memset(poison, 0xaa, sizeof(poison));
    qtest_memwrite(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, poison,
                   sizeof(poison));

    /* Slot 0: the command, entry_count 2 -- this entry plus one continuation. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_EXTENDED_CMD;
    entry[1] = 2;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x64);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));

    /*
     * Slot 1: the continuation. A DMA buffer address at offset 4, far from
     * the command's real handle (0x64), so a wrong-handle regression fails
     * loudly rather than passing by coincidence.
     */
    memset(cont, 0, sizeof(cont));
    cont[0] = ISP_ENTRY_TYPE_CONTINUE_A64;
    cont[1] = 1;
    isp_put32(cont, ISP_A64_CONT_OFF_SEGS, 0xdeadbeef);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, cont, sizeof(cont));

    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    /* Exactly one completion: the continuation must not dispatch on its own. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x64);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_INCOMPLETE);

    /* The direct property: the second slot was never touched. */
    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmpint(memcmp(status, poison, sizeof(poison)), ==, 0);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * The walk must terminate for every producer and entry_count pair: an
 * exact-equality exit with a stride sharing a factor with the ring length
 * steps over the producer forever -- an infinite loop under the BQL from
 * one guest store. The walk is bounded by the published-entry count.
 */
static void test_ring_walk_bounded_by_producer(void *obj, void *data,
                                               QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Markers claiming two slots each, in every slot of a four-slot ring. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_MARKER;
    entry[1] = 2;
    for (i = 0; i < 4; i++) {
        qtest_memwrite(qts, rqst_addr + i * ISP_QUEUE_ENTRY_SIZE, entry,
                       sizeof(entry));
    }

    /* One published entry: the cursor must stop exactly here. */
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    /* The walk consumed what was published and a marker posts nothing. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0);

    /* The ring is still live: a real command from the next slot completes. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x51);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 2);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x51);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * Writes a test-unit-ready request entry at the given request ring slot,
 * publishes it, asserts a status entry for the same handle landed in the
 * given response slot, acknowledges the interrupt, and hands back the
 * SCSI status word. The full status entry is left in the caller's buffer
 * for any further field it wants to read.
 */
static uint16_t isp_test_unit_ready(QPCIDevice *dev, QPCIBar io,
                                    QTestState *qts, uint64_t rqst_addr,
                                    uint64_t resp_addr, int slot,
                                    int resp_slot, uint16_t prod,
                                    uint32_t handle, uint8_t *status)
{
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, handle);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);    /* bus 0, target 0, lun 0. */
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr + slot * ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, prod);

    qtest_memread(qts, resp_addr + resp_slot * ISP_QUEUE_ENTRY_SIZE, status,
                  ISP_QUEUE_ENTRY_SIZE);
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, handle);
    qlogic_isp_ack(dev, io);

    return isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS);
}

/*
 * A soft reset must reach the SCSI bus behind the chip. The observable is
 * the disk's re-armed unit attention: consumed before the reset, it must
 * answer check condition again after -- a reset that never touched the
 * bus leaves the disk answering good. Everything here completes inside
 * its doorbell, so what is pinned is reach, not in-flight cancellation.
 */
static void test_soft_reset_resets_scsi_bus(void *obj, void *data,
                                            QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Consume the power-on unit attention, then see a clean command. */
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        0, 0, 1, 0x11, status), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        1, 1, 2, 0x12, status), ==, GOOD);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CTRL), ==, 0);

    /* The chip is back at power-on state: re-initialise the queues. */
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* The reset reached the disk: its unit attention is armed again. */
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        0, 0, 1, 0x13, status), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(status[ISP_STATUS_OFF_SENSE_DATA + 2] & 0x0f, ==,
                    UNIT_ATTENTION);

    qpci_iounmap(dev, io);
}

/*
 * The bus-reset mailbox command is a SCSI bus reset, not a chip reset:
 * the rings survive it, but the devices on the bus must see it -- the
 * same unit-attention observable the soft-reset test pins, reached
 * through the command a driver actually issues to reset the bus.
 */
static void test_bus_reset_mailbox_resets_scsi_bus(void *obj, void *data,
                                                   QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Consume the power-on unit attention, then see a clean command. */
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        0, 0, 1, 0x21, status), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        1, 1, 2, 0x22, status), ==, GOOD);

    /* Reset the SCSI bus by mailbox command; mailbox 1 is the delay. */
    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_BUS_RESET, 1, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /*
     * The bus starts no SCSI activity for the delay the reset carried
     * (bus-reset command 0x0018).
     */
    qtest_clock_step(qts, 1000 * ISP_MS_NS);

    /* The rings survived, and the disk saw the reset. */
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        2, 2, 3, 0x23, status), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);
    g_assert_cmphex(status[ISP_STATUS_OFF_SENSE_DATA + 2] & 0x0f, ==,
                    UNIT_ATTENTION);

    qpci_iounmap(dev, io);
}

/*
 * A held command with a continuation entry reads its five segments from its
 * own slots when it starts, after the ring walk has gone two entries past
 * it. The INQUIRY is the data-transfer test's, held behind a one-second
 * reset delay.
 */
static void test_bus_reset_hold_reads_held_segments(void *obj, void *data,
                                                    QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr, piece[5];
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE], cont[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t inquiry[36];
    const uint8_t piece_len[5] = { 8, 8, 8, 8, 4 };
    size_t i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    for (i = 0; i < 5; i++) {
        piece[i] = guest_alloc(alloc, 64);
        qtest_memset(qts, piece[i], 0xff, 64);
    }
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Slot 0 answers the power-on unit attention, as the tests above do. */
    g_assert_cmphex(isp_test_unit_ready(dev, io, qts, rqst_addr, resp_addr,
                                        0, 0, 1, 0x1, status), ==,
                    CHECK_CONDITION | ISP_SCSI_STATUS_SENSE_VALID);

    qlogic_isp_mbox_call4(dev, io, ISP_MBOX_CMD_BUS_RESET, 1, 0, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==,
                    ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 2;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 5);
    entry[ISP_REQ_OFF_CDB + 0] = INQUIRY;
    entry[ISP_REQ_OFF_CDB + 4] = sizeof(inquiry);
    for (i = 0; i < 4; i++) {
        isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE,
                  (uint32_t)piece[i]);
        isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE + 4,
                  piece_len[i]);
    }
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    memset(cont, 0, sizeof(cont));
    cont[0] = ISP_ENTRY_TYPE_CONTINUATION;
    cont[1] = 1;
    isp_put32(cont, ISP_CONT_OFF_SEGS, (uint32_t)piece[4]);
    isp_put32(cont, ISP_CONT_OFF_SEGS + 4, piece_len[4]);
    qtest_memwrite(qts, rqst_addr + 2 * ISP_QUEUE_ENTRY_SIZE, cont,
                   sizeof(cont));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 3);

    /* Held: nothing answered, nothing written, request-out at its slot. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qtest_memread(qts, piece[0], inquiry, 1);
    g_assert_cmphex(inquiry[0], ==, 0xff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 1);

    qtest_clock_step(qts, 1000 * ISP_MS_NS);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);
    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                  sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x2);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    for (i = 0; i < 5; i++) {
        qtest_memread(qts, piece[i], inquiry + (i < 4 ? i * 8 : 32),
                      piece_len[i]);
    }
    g_assert_cmpint(memcmp(&inquiry[8], "QEMU    ", 8), ==, 0);
    g_assert_cmpint(memcmp(&inquiry[16], "QEMU HARDDISK   ", 16), ==, 0);
    /* The fifth piece is the one in the continuation entry. */
    g_assert_cmphex(inquiry[32], !=, 0xff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_REQUEST_QUEUE), ==, 3);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * The device word carries a bus bit and this part drives one bus: a
 * bus-1 request must answer incomplete with no phase reached, not
 * execute on bus 0 against a device the guest never named.
 */
static void test_second_bus_request_rejected(void *obj, void *data,
                                             QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 2 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   2, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   2, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Bus 1, target 0, lun 0: the address behind the bus bit is populated. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x31);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 1 << 15);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x31);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_INCOMPLETE);
    /* No phase reached: the second bus does not exist to be reached. */
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_STATE_FLAGS), ==, 0);

    qlogic_isp_ack(dev, io);
    qpci_iounmap(dev, io);
}

/*
 * An inquiry with a real data segment, read back out of guest memory: the
 * data phase no test-unit-ready round trip touches, and the first command
 * a real driver's target probe issues.
 */
static void test_inquiry_data_transfer(void *obj, void *data,
                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr, data_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t inquiry[36];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    data_addr = guest_alloc(alloc, sizeof(inquiry));

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* First command absorbs the power-on unit attention, same as above. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qlogic_isp_ack(dev, io);

    /* Second command: a real inquiry with a data-in segment. */
    memset(inquiry, 0xff, sizeof(inquiry));
    qtest_memwrite(qts, data_addr, inquiry, sizeof(inquiry));

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 1);
    entry[ISP_REQ_OFF_CDB + 0] = INQUIRY;
    entry[ISP_REQ_OFF_CDB + 4] = sizeof(inquiry);    /* allocation length */
    isp_put32(entry, ISP_REQ_OFF_SEGS + 0, (uint32_t)data_addr);
    isp_put32(entry, ISP_REQ_OFF_SEGS + 4, sizeof(inquiry));

    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x2);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    qlogic_isp_ack(dev, io);

    /*
     * The buffer started all-0xff; only a real DMA can have put the
     * device-type byte and the vendor strings here.
     */
    qtest_memread(qts, data_addr, inquiry, sizeof(inquiry));
    g_assert_cmphex(inquiry[0], ==, 0x00);
    g_assert_cmpint(memcmp(&inquiry[8], "QEMU    ", 8), ==, 0);
    g_assert_cmpint(memcmp(&inquiry[16], "QEMU HARDDISK   ", 16), ==, 0);

    qpci_iounmap(dev, io);
}

typedef struct IspWriteTest {
    char *path;
    bool a64;
} IspWriteTest;

static void isp_write_test_destroy(void *opaque)
{
    IspWriteTest *test = opaque;

    unlink(test->path);
    g_free(test->path);
    g_free(test);
}

static void *isp_write_test_setup(GString *cmd_line, void *arg)
{
    IspWriteTest *test = g_new0(IspWriteTest, 1);
    int fd = g_file_open_tmp("qtest-isp-write.XXXXXX", &test->path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 1024 * 1024), ==, 0);
    close(fd);
    test->a64 = GPOINTER_TO_INT(arg);
    g_string_append_printf(cmd_line,
                           " -drive id=write0,if=none,file=%s,format=raw"
                           " -device scsi-hd,bus=scsi0.0,scsi-id=1,drive=write0",
                           test->path);
    g_test_queue_destroy(isp_write_test_destroy, test);
    return test;
}

/* Read the backend directly so a symmetric DMA error cannot hide lost pages. */
static void test_write_four_pages(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    IspWriteTest *test = data;
    QPCIDevice *dev = &isp->dev;
    QTestState *qts = dev->bus->qts;
    QPCIBar io;
    uint64_t rqst_addr, resp_addr, piece[4];
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE] = { 0 };
    uint8_t cont[ISP_QUEUE_ENTRY_SIZE] = { 0 };
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t expected[4 * 4096], seen[sizeof(expected)];
    const uint32_t handle = 0x16384004;
    int fd;
    unsigned int i, j;
    SgiWait w;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    for (i = 0; i < G_N_ELEMENTS(piece); i++) {
        piece[i] = guest_alloc(alloc, 8192);
        for (j = 0; j < 4096; j++) {
            expected[i * 4096 + j] = 1 + i * 53 + j * 7 + (j >> 8);
        }
        qtest_memwrite(qts, piece[i], expected + i * 4096, 4096);
    }
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Consume the new disk's power-on unit attention before WRITE(10). */
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 1 << 8);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = test->a64 ? ISP_ENTRY_TYPE_COMMAND_A64 : ISP_ENTRY_TYPE_REQUEST;
    entry[1] = test->a64 ? 2 : 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, handle);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 1 << 8);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 10);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, G_N_ELEMENTS(piece));
    entry[ISP_REQ_OFF_CDB] = WRITE_10;
    /* FUA makes completion include the backend flush. */
    entry[ISP_REQ_OFF_CDB + 1] = 8;
    entry[ISP_REQ_OFF_CDB + 5] = 8; /* LBA 8, away from the image boundary. */
    entry[ISP_REQ_OFF_CDB + 8] = sizeof(expected) / 512;
    cont[0] = ISP_ENTRY_TYPE_CONTINUE_A64;
    cont[1] = 1;
    for (i = 0; i < G_N_ELEMENTS(piece); i++) {
        if (test->a64) {
            uint8_t *dst = i < 2 ? entry : cont;
            unsigned int off = i < 2 ? ISP_A64_REQ_OFF_SEGS :
                                       ISP_A64_CONT_OFF_SEGS;

            off += (i % 2) * ISP_A64_SEG_SIZE;
            isp_put32(dst, off, piece[i]);
            isp_put32(dst, off + 4, piece[i] >> 32);
            isp_put32(dst, off + 8, 4096);
        } else {
            isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE, piece[i]);
            isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE + 4, 4096);
        }
    }
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry, sizeof(entry));
    if (test->a64) {
        qtest_memwrite(qts, rqst_addr + 2 * ISP_QUEUE_ENTRY_SIZE,
                       cont, sizeof(cont));
    }
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, test->a64 ? 3 : 2);
    sgi_wait_start(&w, "response queue index");
    while (qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE) != 2) {
        sgi_wait_pause(&w, 1000);
    }
    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                  sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, handle);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_RESIDUAL), ==, 0);
    qlogic_isp_ack(dev, io);

    fd = open(test->path, O_RDONLY);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pread(fd, seen, sizeof(seen), 8 * 512), ==, sizeof(seen));
    close(fd);
    for (i = 0; i < G_N_ELEMENTS(piece); i++) {
        g_test_message("checking backend page %u", i);
        g_assert_cmpmem(seen + i * 4096, 4096, expected + i * 4096, 4096);
        guest_free(alloc, piece[i]);
    }
    guest_free(alloc, rqst_addr);
    guest_free(alloc, resp_addr);
    qpci_iounmap(dev, io);
}

/*
 * Five segments for a 36-byte inquiry: four exactly filling the inline
 * area, one in a continuation, so the boundary itself is exercised. The
 * destinations are deliberately not contiguous -- adjacency is the wrong
 * reason for a scatter-gather model to work.
 */
static void test_continuation_entry_segments(void *obj, void *data,
                                             QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint64_t piece[5];
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t cont[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t inquiry[36];
    size_t i;
    const uint8_t piece_len[5] = { 8, 8, 8, 8, 4 };

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    for (i = 0; i < 5; i++) {
        piece[i] = guest_alloc(alloc, 64);   /* deliberately not adjacent */
    }

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Slot 0: absorb the power-on unit attention, same as every test above. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qlogic_isp_ack(dev, io);

    /*
     * Poison every destination first, or a segment the model never writes
     * matches the zeroed guest_alloc default.
     */
    for (i = 0; i < 5; i++) {
        uint8_t poison[64];
        memset(poison, 0xff, sizeof(poison));
        qtest_memwrite(qts, piece[i], poison, sizeof(poison));
    }

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 2;    /* this entry plus one continuation. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 5);
    entry[ISP_REQ_OFF_CDB + 0] = INQUIRY;
    entry[ISP_REQ_OFF_CDB + 4] = sizeof(inquiry);
    for (i = 0; i < 4; i++) {
        isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE,
                  (uint32_t)piece[i]);
        isp_put32(entry, ISP_REQ_OFF_SEGS + i * ISP_SEG_SIZE + 4,
                  piece_len[i]);
    }
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));

    memset(cont, 0, sizeof(cont));
    cont[0] = ISP_ENTRY_TYPE_CONTINUATION;
    cont[1] = 1;
    isp_put32(cont, ISP_CONT_OFF_SEGS, (uint32_t)piece[4]);
    isp_put32(cont, ISP_CONT_OFF_SEGS + 4, piece_len[4]);
    qtest_memwrite(qts, rqst_addr + 2 * ISP_QUEUE_ENTRY_SIZE, cont,
                   sizeof(cont));

    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 3);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x2);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Reassemble the five DMA'd pieces and check them like one buffer. */
    for (i = 0; i < 5; i++) {
        qtest_memread(qts, piece[i], inquiry + (i < 4 ? i * 8 : 32),
                     piece_len[i]);
    }
    g_assert_cmphex(inquiry[0], ==, 0x00);
    g_assert_cmpint(memcmp(&inquiry[8], "QEMU    ", 8), ==, 0);
    g_assert_cmpint(memcmp(&inquiry[16], "QEMU HARDDISK   ", 16), ==, 0);

    /*
     * A follow-up command only answers cleanly if the cursor advanced by
     * the previous command's entry_count, past its continuation.
     */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x3);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr + 3 * ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 4);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 3);

    qtest_memread(qts, resp_addr + 2 * ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x3);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * The A64 counterpart of the inquiry test: Linux never falls back to the
 * type-0 format on a 64-bit kernel, so every command a real boot issues
 * is this format -- one inline 12-byte segment, low address half first.
 */
static void test_a64_inquiry_data_transfer(void *obj, void *data,
                                           QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr, data_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t inquiry[36];

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    data_addr = guest_alloc(alloc, sizeof(inquiry));

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE_A64,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE_A64,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* First command absorbs the power-on unit attention, same as above. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_COMMAND_A64;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qlogic_isp_ack(dev, io);

    /* Second command: a real inquiry with a 64-bit-addressed data-in segment. */
    memset(inquiry, 0xff, sizeof(inquiry));
    qtest_memwrite(qts, data_addr, inquiry, sizeof(inquiry));

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_COMMAND_A64;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 1);
    entry[ISP_REQ_OFF_CDB + 0] = INQUIRY;
    entry[ISP_REQ_OFF_CDB + 4] = sizeof(inquiry);    /* allocation length */
    isp_put32(entry, ISP_A64_REQ_OFF_SEGS + 0, (uint32_t)data_addr);
    isp_put32(entry, ISP_A64_REQ_OFF_SEGS + 4, (uint32_t)(data_addr >> 32));
    isp_put32(entry, ISP_A64_REQ_OFF_SEGS + 8, sizeof(inquiry));

    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x2);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    qlogic_isp_ack(dev, io);

    qtest_memread(qts, data_addr, inquiry, sizeof(inquiry));
    g_assert_cmphex(inquiry[0], ==, 0x00);
    g_assert_cmpint(memcmp(&inquiry[8], "QEMU    ", 8), ==, 0);
    g_assert_cmpint(memcmp(&inquiry[16], "QEMU HARDDISK   ", 16), ==, 0);

    qpci_iounmap(dev, io);
}

static void test_a64_high_queues(void *obj, void *data,
                                 QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QTestState *qts = dev->bus->qts;
    QPCIBar io;
    uint64_t rqst_addr, resp_addr;
    uint64_t bridge_device = 0x40000000ULL + 4 + 0x200 + 8 * 4;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE] = { 0 };
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    if (!g_str_equal(qtest_get_arch(), "mips64")) {
        g_test_skip("high queue memory belongs to the SGI Bridge test head");
        return;
    }

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE) + (1ULL << 32);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE) + (1ULL << 32);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/transfer-ram", 0,
                          0x102000000ULL);
    /* Direct DMA must preserve the byte order of the queue entries. */
    qtest_writel(qts, bridge_device,
                 qtest_readl(qts, bridge_device) | (1u << 19));

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE_A64,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE_A64,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x12345678);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qtest_memread(qts, resp_addr, status, sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x12345678);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    qpci_iounmap(dev, io);
}

/*
 * The A64 continuation boundary, which sits at two inline segments rather
 * than four; otherwise the same shape and the same non-adjacent
 * destinations as the type-0 version.
 */
static void test_a64_continuation_entry_segments(void *obj, void *data,
                                                  QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint64_t piece[3];
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t cont[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t inquiry[36];
    size_t i;
    const uint8_t piece_len[3] = { 16, 16, 4 };

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);
    for (i = 0; i < 3; i++) {
        piece[i] = guest_alloc(alloc, 64);   /* deliberately not adjacent */
    }

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE_A64,
                                   4, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE_A64,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Slot 0: absorb the power-on unit attention, same as every test above. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_COMMAND_A64;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 1);
    qlogic_isp_ack(dev, io);

    /* Poison the destinations, as in the type-0 version. */
    for (i = 0; i < 3; i++) {
        uint8_t poison[64];
        memset(poison, 0xff, sizeof(poison));
        qtest_memwrite(qts, piece[i], poison, sizeof(poison));
    }

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_COMMAND_A64;
    entry[1] = 2;    /* this entry plus one continuation. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 3);
    entry[ISP_REQ_OFF_CDB + 0] = INQUIRY;
    entry[ISP_REQ_OFF_CDB + 4] = sizeof(inquiry);
    for (i = 0; i < 2; i++) {
        int off = ISP_A64_REQ_OFF_SEGS + i * ISP_A64_SEG_SIZE;

        isp_put32(entry, off + 0, (uint32_t)piece[i]);
        isp_put32(entry, off + 4, (uint32_t)(piece[i] >> 32));
        isp_put32(entry, off + 8, piece_len[i]);
    }
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));

    memset(cont, 0, sizeof(cont));
    cont[0] = ISP_ENTRY_TYPE_CONTINUE_A64;
    cont[1] = 1;
    isp_put32(cont, ISP_A64_CONT_OFF_SEGS + 0, (uint32_t)piece[2]);
    isp_put32(cont, ISP_A64_CONT_OFF_SEGS + 4, (uint32_t)(piece[2] >> 32));
    isp_put32(cont, ISP_A64_CONT_OFF_SEGS + 8, piece_len[2]);
    qtest_memwrite(qts, rqst_addr + 2 * ISP_QUEUE_ENTRY_SIZE, cont,
                   sizeof(cont));

    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 3);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);

    qtest_memread(qts, resp_addr + ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x2);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    qlogic_isp_ack(dev, io);

    /* Reassemble the three DMA'd pieces and check them like one buffer. */
    for (i = 0; i < 3; i++) {
        qtest_memread(qts, piece[i], inquiry + (i < 2 ? i * 16 : 32),
                     piece_len[i]);
    }
    g_assert_cmphex(inquiry[0], ==, 0x00);
    g_assert_cmpint(memcmp(&inquiry[8], "QEMU    ", 8), ==, 0);
    g_assert_cmpint(memcmp(&inquiry[16], "QEMU HARDDISK   ", 16), ==, 0);

    /* The cursor advanced by entry_count, as the type-0 version proves. */
    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_COMMAND_A64;
    entry[1] = 1;
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x3);
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);
    qtest_memwrite(qts, rqst_addr + 3 * ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 4);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 3);

    qtest_memread(qts, resp_addr + 2 * ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x3);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_SCSI_STATUS), ==, GOOD);
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

/*
 * Bit-bangs an EEPROM read the way OpenBSD does and checks every data-in
 * bit comes back clear. What is pinned is the register's contract -- three
 * bits round-trip, the fourth never reads set -- not the guest's
 * validation arithmetic, which that contract guarantees will fail.
 */
static void test_nvram_read_fails(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    int bit;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    /* The three bits this register owns round-trip. */
    qpci_io_writew(dev, io, ISP_REG_NVRAM,
                   ISP_NVRAM_CLOCK | ISP_NVRAM_CHIP_SEL | ISP_NVRAM_DATA_OUT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_NVRAM), ==,
                    ISP_NVRAM_CLOCK | ISP_NVRAM_CHIP_SEL | ISP_NVRAM_DATA_OUT);

    /* Nothing ever asserts data-in, regardless of what else is written. */
    qpci_io_writew(dev, io, ISP_REG_NVRAM, 0xffff);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_NVRAM) & ISP_NVRAM_DATA_IN,
                    ==, 0);

    /* Assert chip select, then shift out the read command and an address. */
    qpci_io_writew(dev, io, ISP_REG_NVRAM, ISP_NVRAM_CHIP_SEL);
    for (bit = 8; bit >= 0; bit--) {
        uint16_t out = ISP_NVRAM_CHIP_SEL;

        if ((ISP_NVRAM_CMD_READ >> bit) & 1) {
            out |= ISP_NVRAM_DATA_OUT;
        }
        qpci_io_writew(dev, io, ISP_REG_NVRAM, out);
        qpci_io_writew(dev, io, ISP_REG_NVRAM, out | ISP_NVRAM_CLOCK);
        qpci_io_writew(dev, io, ISP_REG_NVRAM, out);
    }

    /* Sixteen more clocks, reading data-in each time: it never sets. */
    for (bit = 0; bit < 16; bit++) {
        qpci_io_writew(dev, io, ISP_REG_NVRAM,
                       ISP_NVRAM_CHIP_SEL | ISP_NVRAM_CLOCK);
        g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_NVRAM) &
                        ISP_NVRAM_DATA_IN, ==, 0);
        qpci_io_writew(dev, io, ISP_REG_NVRAM, ISP_NVRAM_CHIP_SEL);
    }

    qpci_io_writew(dev, io, ISP_REG_NVRAM, 0);
    qpci_iounmap(dev, io);
}

/*
 * Four unacknowledged completions on a four-entry ring: without a
 * reserved slot the producer wraps onto the consumer, which every driver
 * spells "empty", and the guest sleeps on four posted completions. The
 * request ring is oversized so only the response side is under test.
 */
static void test_four_completions_do_not_read_as_empty(void *obj, void *data,
                                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   8, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    for (i = 0; i < 4; i++) {
        isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x1000 + i);
        qtest_memwrite(qts, rqst_addr + i * ISP_QUEUE_ENTRY_SIZE,
                       entry, sizeof(entry));
    }

    /* One doorbell per command, which is how the driver issues them. */
    for (i = 0; i < 4; i++) {
        qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, i + 1);
    }

    /*
     * Nothing has been acknowledged, so four entries are outstanding and the
     * producer must not have come to rest on the consumer.
     */
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), !=, 0);
}

/*
 * An acknowledgement must not erase a completion posted behind it: the
 * driver reads the producer once and writes that value back at the end of
 * its handler, so anything landing in between would be overwritten by an
 * older number if the shared address were plain storage. The ring is
 * oversized so a wrap cannot be the cause.
 */
static void test_ack_does_not_erase_a_later_completion(void *obj, void *data,
                                                       QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint16_t first_read;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   8, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   8, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2001);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);

    /* The driver reads the producer once, at the top of its handler. */
    first_read = qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE);
    g_assert_cmpuint(first_read, ==, 1);

    /* A second completion lands while the handler is still running. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x2002);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);

    /* The driver finishes and acknowledges what it read: one entry. */
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, first_read);

    /*
     * The adapter has two completions posted. The next read of the producer
     * must be the adapter's own count, not the number the driver just wrote.
     */
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 2);
}

/*
 * A held completion must re-signal when it finally posts. The interrupt
 * is cleared before the fill checks so they cannot pass on bits an
 * earlier completion set; the held completion stays silent until an
 * acknowledgement frees a slot, then posts and raises the interrupt --
 * without which the driver has no reason to go looking.
 */
static void test_held_completion_resignals_on_drain(void *obj, void *data,
                                                     QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 4 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   8, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   4, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    /* Three real completions fill the ring to its reserve-one-slot limit;
     * nothing acknowledged, so resp_cons is still 0. */
    for (i = 0; i < 3; i++) {
        isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x3000 + i);
        qtest_memwrite(qts, rqst_addr + i * ISP_QUEUE_ENTRY_SIZE,
                       entry, sizeof(entry));
        qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, i + 1);
    }
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 3);

    /* Clear the interrupt without acknowledging any ring position, the way
     * a driver's handler clears RISC_INT_REQ before it is done reading. */
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);

    /* A fourth command has nowhere to post: (resp_prod + 1) % resp_len
     * would land exactly on the still-untouched resp_cons. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x3003);
    qtest_memwrite(qts, rqst_addr + 3 * ISP_QUEUE_ENTRY_SIZE,
                   entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 4);

    /* Held, not lost and not yet announced: the producer has not moved and
     * the interrupt this device raises on every real post has not fired. */
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 3);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);

    /* The guest acknowledges one entry -- the only event that can free
     * room for the held completion to drain. */
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, 1);

    /* The decisive check: the drained completion re-signals the guest. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 0);

    /* And its data actually landed, rather than the interrupt alone. */
    qtest_memread(qts, resp_addr + 3 * ISP_QUEUE_ENTRY_SIZE, status,
                 sizeof(status));
    g_assert_cmphex(status[0], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(isp_get32(status, ISP_STATUS_OFF_HANDLE), ==, 0x3003);
    g_assert_cmphex(isp_get16(status, ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
}

/*
 * A completion that lands after the handler read the producer must still
 * interrupt once the handler clears. IRIX and Linux both read the producer,
 * work through the ring, acknowledge and clear RISC_INT_REQ; IRIX then reads
 * bus status again to see whether anything arrived meanwhile. When the clear
 * wiped the second completion's request, the entry sat in the ring with no
 * interrupt until IRIX's command timeout reset the chip.
 */
static void test_clear_keeps_a_completion_the_handler_missed(
    void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t rqst_addr, resp_addr;
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint16_t seen;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    rqst_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);
    resp_addr = guest_alloc(alloc, 8 * ISP_QUEUE_ENTRY_SIZE);

    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_REQ_QUEUE,
                                   8, rqst_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);
    g_assert_cmphex(isp_init_queue(dev, io, ISP_MBOX_CMD_INIT_RSP_QUEUE,
                                   8, resp_addr), ==, ISP_MBOX_COMPLETE);
    qlogic_isp_ack(dev, io);

    memset(entry, 0, sizeof(entry));
    entry[0] = ISP_ENTRY_TYPE_REQUEST;
    entry[1] = 1;
    isp_put16(entry, ISP_REQ_OFF_DEVICE, 0);
    isp_put16(entry, ISP_REQ_OFF_CDBLEN, 6);
    isp_put16(entry, ISP_REQ_OFF_SEGCOUNT, 0);

    /* A handler with nothing landing behind it clears the request. */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x4001);
    qtest_memwrite(qts, rqst_addr, entry, sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 1);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);
    seen = qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE);
    g_assert_cmpuint(seen, ==, 1);
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, seen);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);

    /* The next handler reads the producer... */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x4002);
    qtest_memwrite(qts, rqst_addr + ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 2);
    seen = qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE);
    g_assert_cmpuint(seen, ==, 2);

    /* ...a second target finishes before it clears... */
    isp_put32(entry, ISP_REQ_OFF_HANDLE, 0x4003);
    qtest_memwrite(qts, rqst_addr + 2 * ISP_QUEUE_ENTRY_SIZE, entry,
                   sizeof(entry));
    qpci_io_writew(dev, io, ISP_REG_REQUEST_QUEUE, 3);

    /* ...and it acknowledges what it read and clears, as IRIX does. */
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, seen);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);

    /* The entry it never saw keeps the interrupt asserted. */
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==,
                    ISP_BUS_STATUS_INT_REQ | ISP_BUS_STATUS_RISC_INT_REQ);
    g_assert_cmpuint(qpci_io_readw(dev, io, ISP_REG_RESPONSE_QUEUE), ==, 3);

    /* Once it has read that producer, a clear clears. */
    qpci_io_writew(dev, io, ISP_REG_RESPONSE_QUEUE, 3);
    qpci_io_writew(dev, io, ISP_REG_HOST_CMD,
                   ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_STATUS), ==, 0);
}

/* The Visual Workstation's PROM reads these: part, class, pin, no ROM. */
static void test_identity_1080(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;

    g_assert_cmphex(qpci_config_readw(dev, PCI_VENDOR_ID), ==,
                    QLOGIC_ISP_VENDOR_ID);
    g_assert_cmphex(qpci_config_readw(dev, PCI_DEVICE_ID), ==,
                    QLOGIC_ISP1080_DEVICE_ID);
    g_assert_cmphex(qpci_config_readw(dev, PCI_CLASS_DEVICE), ==, 0x0100);
    g_assert_cmphex(qpci_config_readb(dev, PCI_INTERRUPT_PIN), ==, 0x01);

    /* A ROM would make the PROM run its legacy BIOS task. */
    qpci_config_writel(dev, PCI_ROM_ADDRESS, 0xfffffffe);
    g_assert_cmphex(qpci_config_readl(dev, PCI_ROM_ADDRESS), ==, 0);
}

/*
 * The PROM's probe over port I/O: soft reset, then the three host commands
 * 0x1000, 0x3000 and 0x9000, then mailbox 0 reads zero and mailboxes 1 to 4
 * read "ISP  " and 1.
 */
static void test_prom_probe_1080(void *obj, void *data, QGuestAllocator *alloc)
{
    static const uint16_t cmds[] = { 0x1000, 0x3000, 0x9000 };
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    int i;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    for (i = 0; i < ARRAY_SIZE(cmds); i++) {
        qpci_io_writew(dev, io, ISP_REG_HOST_CMD, cmds[i]);
    }
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(0)), ==, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(1)), ==, 0x4953);
    g_assert_true(qpci_io_readw(dev, io, ISP_MAILBOX(2)) == 0x5020 ||
                  qpci_io_readw(dev, io, ISP_MAILBOX(2)) == 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(3)), ==, 0x2020);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_MAILBOX(4)), ==, 1);

    qpci_iounmap(dev, io);
}

/*
 * The 1080 family banks its window with bits 9:8 (NetBSD's accessors) and
 * has no flat DMA blocks, so bus configuration 1 bit 3 is not stored while
 * the FIFO threshold and burst bits are.
 */
static void test_banks_1080(void *obj, void *data, QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);

    qpci_io_writew(dev, io, ISP_REG_SXP_RISC_BASE, 0x1234);
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0x0300);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==, 0x0300);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0);
    qpci_io_writew(dev, io, ISP_REG_SXP_RISC_BASE, 0x7890);
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x1234);
    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, 0x0300);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_SXP_RISC_BASE), ==, 0x7890);

    qpci_io_writew(dev, io, ISP_REG_BUS_CFG1, ISP_BUS_CFG1_BANK_SELECT |
                   ISP_BUS_CFG1_FIFO_MASK | ISP_BUS_CFG1_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_BUS_CFG1), ==,
                    ISP_BUS_CFG1_FIFO_MASK | ISP_BUS_CFG1_BURST_ENABLE);
    qpci_io_writew(dev, io, ISP_REG_DMA_CMD_CFG, ISP_DMA_CFG_BURST_ENABLE);
    g_assert_cmphex(qpci_io_readw(dev, io, ISP_REG_DMA_CMD_CFG), ==, 0);

    qpci_io_writew(dev, io, ISP_REG_BUS_CTRL, ISP_BUS_CTRL_SOFT_RESET);
    qpci_iounmap(dev, io);
}

/* A reset delay of 5 s does not hold the 1080's bus: the PROM would give up. */
static void test_bus_reset_delay_holds_nothing_1080(void *obj, void *data,
                                                    QGuestAllocator *alloc)
{
    QQlogicIsp *isp = obj;
    QPCIDevice *dev = &isp->dev;
    QPCIBar io;
    QTestState *qts;
    uint64_t resp_addr;

    qpci_device_enable(dev);
    io = qpci_iomap(dev, 0, NULL);
    qts = dev->bus->qts;

    resp_addr = isp_send_to_absent_target(dev, io, alloc, 40, 5);
    qtest_clock_step(qts, 40 * ISP_MS_NS);
    g_assert_true(isp_completion_posted(qts, resp_addr));
    qlogic_isp_ack(dev, io);

    qpci_iounmap(dev, io);
}

static void qlogic_isp_register_nodes(void)
{
    QOSGraphEdgeOptions opts = {
        .extra_device_opts = "addr=04.0,id=scsi0",
        .before_cmd_line = "-drive id=drv0,if=none,file=null-co://,"
                           "file.read-zeroes=on,format=raw",
        .after_cmd_line = "-device scsi-hd,bus=scsi0.0,drive=drv0",
    };

    QOSGraphTestOptions write_opts = { .before = isp_write_test_setup };
    QOSGraphTestOptions write_a64_opts = {
        .before = isp_write_test_setup,
        .arg = GINT_TO_POINTER(1),
    };

    add_qpci_address(&opts, &(QPCIAddress) { .devfn = QPCI_DEVFN(4, 0) });

    qos_node_create_driver("qlogic-isp1040", qlogic_isp_create);
    qos_node_consumes("qlogic-isp1040", "pci-bus", &opts);
    qos_node_consumes("qlogic-isp1040", "sgi-pci-bus", &opts);
    qos_node_produces("qlogic-isp1040", "pci-device");

    qos_node_create_driver("qlogic-isp1080", qlogic_isp_create);
    qos_node_consumes("qlogic-isp1080", "pci-bus", &opts);
    qos_node_consumes("qlogic-isp1080", "sgi-pci-bus", &opts);
    qos_node_produces("qlogic-isp1080", "pci-device");

    qos_add_test("identity", "qlogic-isp1080", test_identity_1080, NULL);
    qos_add_test("prom-probe", "qlogic-isp1080", test_prom_probe_1080, NULL);
    qos_add_test("banks", "qlogic-isp1080", test_banks_1080, NULL);
    qos_add_test("bus-reset-delay-holds-nothing", "qlogic-isp1080",
                 test_bus_reset_delay_holds_nothing_1080, NULL);
    qos_add_test("reset-signature", "qlogic-isp1080",
                 test_reset_signature, NULL);
    qos_add_test("soft-reset", "qlogic-isp1080", test_soft_reset, NULL);
    qos_add_test("mailbox-nop", "qlogic-isp1080", test_mailbox_nop, NULL);
    qos_add_test("firmware-download", "qlogic-isp1080",
                 test_firmware_download, NULL);
    qos_add_test("inquiry-data-transfer", "qlogic-isp1080",
                 test_inquiry_data_transfer, NULL);
    qos_add_test("write-four-pages", "qlogic-isp1080",
                 test_write_four_pages, &write_opts);

    qos_add_test("identity", "qlogic-isp1040", test_identity, NULL);
    qos_add_test("latency-timer", "qlogic-isp1040", test_latency_timer,
                 NULL);
    qos_add_test("window", "qlogic-isp1040", test_window, NULL);
    qos_add_test("bus-cfg0-revision", "qlogic-isp1040",
                 test_bus_cfg0_revision, NULL);
    qos_add_test("reset-signature", "qlogic-isp1040",
                 test_reset_signature, NULL);
    qos_add_test("linux-product-id-check", "qlogic-isp1040",
                 test_linux_product_id_check, NULL);
    qos_add_test("soft-reset", "qlogic-isp1040", test_soft_reset, NULL);
    qos_add_test("selection-timeout-sets-the-delay", "qlogic-isp1040",
                 test_selection_timeout_sets_the_delay, NULL);
    qos_add_test("selection-timeout-longer-than-default", "qlogic-isp1040",
                 test_selection_timeout_longer_than_default, NULL);
    qos_add_test("soft-reset-cancels-selection-wait", "qlogic-isp1040",
                 test_soft_reset_cancels_selection_wait, NULL);
    qos_add_test("bus-reset-retires-selection-wait", "qlogic-isp1040",
                 test_bus_reset_retires_selection_wait, NULL);
    qos_add_test("request-queue-init-keeps-selection-wait", "qlogic-isp1040",
                 test_request_queue_init_keeps_selection_wait, NULL);
    qos_add_test("bus-reset-hold-then-selection-timeout", "qlogic-isp1040",
                 test_bus_reset_hold_then_selection_timeout, NULL);
    qos_add_test("bus-reset-delay-zero-holds-nothing", "qlogic-isp1040",
                 test_bus_reset_delay_zero_holds_nothing, NULL);
    qos_add_test("bus-reset-hold-reads-held-segments", "qlogic-isp1040",
                 test_bus_reset_hold_reads_held_segments, NULL);
    qos_add_test("bus-cfg1", "qlogic-isp1040", test_bus_cfg1, NULL);
    qos_add_test("dma-block-cfg", "qlogic-isp1040", test_dma_block_cfg, NULL);
    qos_add_test("dma-block-ctrl-is-inert", "qlogic-isp1040",
                 test_dma_block_ctrl_is_inert, NULL);
    qos_add_test("bus-ctrl-and-status", "qlogic-isp1040",
                 test_bus_ctrl_and_status, NULL);
    qos_add_test("semaphore", "qlogic-isp1040", test_semaphore, NULL);
    qos_add_test("mailboxes", "qlogic-isp1040", test_mailboxes, NULL);
    qos_add_test("queue-pointers", "qlogic-isp1040",
                 test_queue_pointers, NULL);
    qos_add_test("host-command", "qlogic-isp1040", test_host_command, NULL);
    qos_add_test("sxp-risc-bank-select", "qlogic-isp1040",
                 test_sxp_risc_bank_select, NULL);
    qos_add_test("mailbox-nop", "qlogic-isp1040", test_mailbox_nop, NULL);
    qos_add_test("mailbox-invalid-command", "qlogic-isp1040",
                 test_mailbox_invalid_command, NULL);
    qos_add_test("firmware-download", "qlogic-isp1040",
                 test_firmware_download, NULL);
    qos_add_test("verify-checksum-failure", "qlogic-isp1040",
                 test_verify_checksum_failure, NULL);
    qos_add_test("read-ram-word-round-trip", "qlogic-isp1040",
                 test_read_ram_word_round_trip, NULL);
    qos_add_test("ram-block-dma-round-trip", "qlogic-isp1040",
                 test_ram_block_dma_round_trip, NULL);
    qos_add_test("ram-dma-byte-order", "qlogic-isp1040",
                 test_ram_dma_byte_order, NULL);
    qos_add_test("about-firmware", "qlogic-isp1040",
                 test_about_firmware, NULL);
    qos_add_test("get-firmware-status", "qlogic-isp1040",
                 test_get_firmware_status, NULL);
    qos_add_test("config-setters", "qlogic-isp1040",
                 test_config_setters, NULL);
    qos_add_test("init-queue-rejects-zero", "qlogic-isp1040",
                 test_init_queue_rejects_zero, NULL);
    qos_add_test("mailbox-register-test", "qlogic-isp1040",
                 test_mailbox_register_test, NULL);
    qos_add_test("command-round-trip", "qlogic-isp1040",
                 test_command_round_trip, NULL);
    qos_add_test("status-entry-clears-stale-bytes", "qlogic-isp1040",
                 test_status_entry_clears_stale_bytes, NULL);
    qos_add_test("state-flags-track-sense-phase", "qlogic-isp1040",
                 test_state_flags_track_sense_phase, NULL);
    qos_add_test("no-device-incomplete-state-flags", "qlogic-isp1040",
                 test_no_device_incomplete_state_flags, NULL);
    qos_add_test("unrecognized-entry-type-incomplete", "qlogic-isp1040",
                 test_unrecognized_entry_type_incomplete, NULL);
    qos_add_test("unrecognized-entry-type-consumes-continuation",
                 "qlogic-isp1040",
                 test_unrecognized_entry_type_consumes_continuation, NULL);
    qos_add_test("ring-walk-bounded-by-producer", "qlogic-isp1040",
                 test_ring_walk_bounded_by_producer, NULL);
    qos_add_test("soft-reset-resets-scsi-bus", "qlogic-isp1040",
                 test_soft_reset_resets_scsi_bus, NULL);
    qos_add_test("bus-reset-mailbox-resets-scsi-bus", "qlogic-isp1040",
                 test_bus_reset_mailbox_resets_scsi_bus, NULL);
    qos_add_test("second-bus-request-rejected", "qlogic-isp1040",
                 test_second_bus_request_rejected, NULL);
    qos_add_test("inquiry-data-transfer", "qlogic-isp1040",
                 test_inquiry_data_transfer, NULL);
    qos_add_test("write-four-pages", "qlogic-isp1040",
                 test_write_four_pages, &write_opts);
    qos_add_test("a64-write-four-pages", "qlogic-isp1040",
                 test_write_four_pages, &write_a64_opts);
    qos_add_test("continuation-entry-segments", "qlogic-isp1040",
                 test_continuation_entry_segments, NULL);
    qos_add_test("a64-inquiry-data-transfer", "qlogic-isp1040",
                 test_a64_inquiry_data_transfer, NULL);
    qos_add_test("a64-high-queues", "qlogic-isp1040",
                 test_a64_high_queues, NULL);
    qos_add_test("a64-continuation-entry-segments", "qlogic-isp1040",
                 test_a64_continuation_entry_segments, NULL);
    qos_add_test("nvram-read-fails", "qlogic-isp1040",
                 test_nvram_read_fails, NULL);
    qos_add_test("four-completions-not-empty", "qlogic-isp1040",
                 test_four_completions_do_not_read_as_empty, NULL);
    qos_add_test("ack-does-not-erase-completion", "qlogic-isp1040",
                 test_ack_does_not_erase_a_later_completion, NULL);
    qos_add_test("held-completion-resignals-on-drain", "qlogic-isp1040",
                 test_held_completion_resignals_on_drain, NULL);
    qos_add_test("clear-keeps-a-completion-the-handler-missed",
                 "qlogic-isp1040",
                 test_clear_keeps_a_completion_the_handler_missed, NULL);
}

libqos_init(qlogic_isp_register_nodes);
