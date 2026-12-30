/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Altix 330 tests: the module's node, L1 and PIC with its SAS controller,
 * started with no firmware. Test bytes are never executed.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qemu/units.h"
#include "sgi-ia64-reset-walk.h"

#define FLASH_BASE 0xffa00000ULL
#define SHUB_LOCAL_MMR 0x8000000000ULL
#define SHUB_GLOBAL_MMR 0x800000000ULL
#define SHUB_SHUB_ID 0x110060580ULL
#define SHUB_SCRATCH2 0x1101d0100ULL
#define SHUB_NI_LLP_STAT(port) (0x150000000ULL + (port) * 0x2000ULL)
/* The port link configuration register. */
#define SHUB_NI_CONFIG(port) (0x150000020ULL + (port) * 0x2000ULL)
/* The SHub's link-up code in the low nibble of the LLP status. */
#define NI_LLP_LINKED 9

/* The PIC on widget 15; head h's configuration window of device d. */
#define PIC_WIDGET (SHUB_GLOBAL_MMR + (15ULL << 24))
#define PIC_HEAD(head) (PIC_WIDGET + (head) * 0x800000ULL)
#define PIC_CFG(head, device) (PIC_HEAD(head) + 0x20000 + (device) * 0x1000)

#define UART_GLOBAL 0xffed40000ULL
#define UART_LSR 0x28

/* The SAS controller is device 1 of head 0; BAR 1 is placed at PCI 0x100000. */
#define SAS_CFG PIC_CFG(0, 1)
#define SAS_BAR 0x100000
#define SAS_MMIO (PIC_WIDGET + 0x200000 + SAS_BAR)
#define PIC_STATUS (PIC_WIDGET + 0x100)
#define MPT_DOORBELL 0x00
#define MPT_INT_STATUS 0x30
#define MPT_INT_MASK 0x34
#define MPT_REQUEST_FIFO 0x40
#define MPT_REPLY_FIFO 0x44
#define MPT_STATE_MASK 0xf8000000
#define MPT_STATE_READY 0x10000000
#define MPT_STATE_OPERATIONAL 0x20000000
#define MPT_HANDSHAKE 0x42000000

static char *tmp_dir;

static QTestState *altix330_start(const char *extra)
{
    return qtest_initf("-machine altix330 %s", extra);
}

static QTestState *altix330_start_with_ram_file(const char *path,
                                                const char *share)
{
    return qtest_initf("-machine altix330,memory-backend=ram "
                       "-object memory-backend-file,id=ram,size=2G,"
                       "mem-path=%s,share=%s", path, share);
}

static void assert_running(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    QDict *status = qdict_get_qdict(reply, "return");

    g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
    qobject_unref(reply);
}

/* Under qtest, no firmware at all still builds the machine, flash erased. */
static void test_no_firmware(void)
{
    QTestState *qts = altix330_start("");
    uint8_t data[16], erased[16];

    memset(erased, 0xff, sizeof(erased));
    qtest_memread(qts, FLASH_BASE, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), erased, sizeof(erased));
    qtest_memread(qts, 0xfffffff0, data, sizeof(data));
    g_assert_cmpmem(data, sizeof(data), erased, sizeof(erased));
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    assert_running(qts);
    qtest_quit(qts);
}

/* -smp 2 gives the node its second processor. */
static void test_two_processors(void)
{
    QTestState *qts = altix330_start("-smp 2");
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");

    g_assert_cmpint(qlist_size(qdict_get_qlist(reply, "return")), ==, 2);
    qobject_unref(reply);
    qtest_quit(qts);
}

/* NASID 0, revision 3 in bits 31:28, over the chip's own identity bits. */
static void test_shub_revision(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + SHUB_SHUB_ID), ==,
                    0x34363049ULL);
    g_assert_cmphex(qtest_readq(qts, SHUB_GLOBAL_MMR + SHUB_SHUB_ID), ==,
                    0x34363049ULL);
    qtest_quit(qts);
}

static uint8_t reverse_byte(uint8_t v)
{
    v = (v >> 4) | (v << 4);
    v = ((v & 0xcc) >> 2) | ((v & 0x33) << 2);
    return ((v & 0xaa) >> 1) | ((v & 0x55) << 1);
}

static void put_escaped(uint8_t *wire, unsigned *n, uint8_t byte)
{
    if (byte == 0x7e || byte == 0x7d) {
        wire[(*n)++] = 0x7d;
        byte ^= 0x20;
    }
    wire[(*n)++] = byte;
}

/* HDLC-style frame with the L1's CRC, as the PROM sends it. */
static unsigned encode_frame(uint8_t *wire, const uint8_t *payload,
                             unsigned len)
{
    uint16_t crc = 0xffff;
    unsigned n = 0;

    wire[n++] = 0x7e;
    for (unsigned i = 0; i < len; i++) {
        crc ^= reverse_byte(payload[i]) << 8;
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        put_escaped(wire, &n, payload[i]);
    }
    put_escaped(wire, &n, reverse_byte(crc >> 8) ^ 0xff);
    put_escaped(wire, &n, reverse_byte(crc) ^ 0xff);
    wire[n++] = 0x7e;
    return n;
}

/*
 * Send request @command (no arguments) at index 5 through the node's 16550
 * and check the reply: success, two integers, @first then @second.
 */
static void l1_expect_pair(QTestState *qts, uint16_t command, uint32_t first,
                           uint32_t second)
{
    uint8_t request[] = { 5, 0x0f, 0xff, 0xf0, 0x06, command >> 8, command, 0 };
    uint8_t reply[16] = { 0x25, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t wire[64], expect[64];
    unsigned n, expect_len;

    stl_be_p(reply + 7, first);
    stl_be_p(reply + 12, second);
    n = encode_frame(wire, request, sizeof(request));
    for (unsigned i = 0; i < n; i++) {
        qtest_writeb(qts, UART_GLOBAL, wire[i]);
    }
    expect_len = encode_frame(expect, reply, sizeof(reply));
    for (unsigned i = 0; i < expect_len; i++) {
        g_assert_cmphex(qtest_readb(qts, UART_GLOBAL + UART_LSR) & 1, ==, 1);
        g_assert_cmphex(qtest_readb(qts, UART_GLOBAL), ==, expect[i]);
    }
    g_assert_cmphex(qtest_readb(qts, UART_GLOBAL + UART_LSR) & 1, ==, 0);
}

/* The 330's brick-type letter is M, where the 350's default is O. */
static void test_l1_identity(void)
{
    QTestState *qts = altix330_start("");

    /* Rack 1, bay 1 and the brick type; then slot 0 and the brick type. */
    l1_expect_pair(qts, 0x0003, (1 << 6) | 1, 'M');
    l1_expect_pair(qts, 0x0013, 0, 'M');
    qtest_quit(qts);
}

/* The Ethernet pair is device 1 of head 1: function f at +0x100 * f. */
#define NIC_CFG(fn) (PIC_CFG(1, 1) + (fn) * 0x100)
#define NIC_NIC "-nic user,model=bcm570x "

static void nic_ind_write(QTestState *qts, unsigned fn, uint32_t reg,
                          uint32_t val)
{
    qtest_writel(qts, NIC_CFG(fn) + 0x78, reg);
    qtest_writel(qts, NIC_CFG(fn) + 0x80, val);
}

static uint32_t nic_sram_read(QTestState *qts, unsigned fn, uint32_t off)
{
    qtest_writel(qts, NIC_CFG(fn) + 0x7c, off);
    return qtest_readl(qts, NIC_CFG(fn) + 0x84);
}

/* Absent without a -nic; with one, two BCM5704 functions on INTA and INTB. */
static void test_nic_placement_and_pins(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(qtest_readl(qts, NIC_CFG(0)), ==, 0xffffffff);
    qtest_quit(qts);

    qts = altix330_start(NIC_NIC);
    for (unsigned fn = 0; fn < 2; fn++) {
        g_assert_cmphex(qtest_readl(qts, NIC_CFG(fn)), ==, 0x164814e4);
        g_assert_cmphex(qtest_readb(qts, NIC_CFG(fn) + 0x3d), ==, 1 + fn);
        /* Conventional PCI: the bus-mode bit stays set. */
        g_assert_cmphex(qtest_readl(qts, NIC_CFG(fn) + 0x70) & 4, ==, 4);
    }
    g_assert_cmphex(qtest_readl(qts, NIC_CFG(2)), ==, 0xffffffff);
    qtest_quit(qts);
}

/* INTA reaches PIC input 0 and INTB input 4 of head 1. */
static void test_nic_interrupt_inputs(void)
{
    QTestState *qts = altix330_start(NIC_NIC);
    uint64_t status = PIC_HEAD(1) + 0x100;

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    g_assert_cmphex(qtest_readq(qts, status) & 0xff, ==, 0);
    for (unsigned fn = 0; fn < 2; fn++) {
        /* Unmask mailbox 0, then Set Interrupt. */
        nic_ind_write(qts, fn, 0x0204, 0);
        nic_ind_write(qts, fn, 0x6808, 4);
        g_assert_cmphex(qtest_readq(qts, status) & 0xff, ==, fn ? 0x10 : 1);
        nic_ind_write(qts, fn, 0x0204, 1);
        qtest_writeq(qts, PIC_HEAD(1) + 0x110, 0xff);
        g_assert_cmphex(qtest_readq(qts, status) & 0xff, ==, 0);
    }
    qtest_quit(qts);
}

/* mac= is port 0's address and port 1's is the next. */
static void test_nic_station_addresses(void)
{
    QTestState *qts = qtest_init("-machine altix330,mac=08:00:69:e1:02:a0 "
                                 NIC_NIC);

    g_assert_cmphex(nic_sram_read(qts, 0, 0x0c14), ==, 0x484b0800);
    g_assert_cmphex(nic_sram_read(qts, 0, 0x0c18), ==, 0x69e102a0);
    g_assert_cmphex(nic_sram_read(qts, 1, 0x0c18), ==, 0x69e102a1);
    qtest_quit(qts);
}

/* Only the SAS controller and the SiI680 are fitted: the rest read ones. */
static void test_pic_buses_are_empty(void)
{
    QTestState *qts = altix330_start("");

    /* B0 is head 0 (133 MHz PCI-X) and B1 head 1 (66 MHz PCI). */
    for (unsigned head = 0; head < 2; head++) {
        for (unsigned device = 1; device < 8; device++) {
            for (unsigned function = 0; function < 8; function++) {
                uint64_t cfg = PIC_CFG(head, device) + function * 0x100;

                if (function == 0 && ((head == 0 && device == 1) ||
                                      (head == 1 && device == 4))) {
                    continue;
                }
                g_assert_cmphex(qtest_readw(qts, cfg), ==, 0xffff);
                g_assert_cmphex(qtest_readl(qts, cfg), ==, 0xffffffff);
            }
        }
    }
    assert_running(qts);
    qtest_quit(qts);
}

static uint32_t sas_rd(QTestState *qts, unsigned reg)
{
    return qtest_readl(qts, SAS_MMIO + reg);
}

static void sas_wr(QTestState *qts, unsigned reg, uint32_t value)
{
    qtest_writel(qts, SAS_MMIO + reg, value);
}

static void sas_enable(QTestState *qts, bool bus_master)
{
    qtest_writel(qts, SAS_CFG + 0x14, SAS_BAR);
    qtest_writel(qts, SAS_CFG + 4, bus_master ? 6 : 2);
}

/*
 * Send @n request words over the doorbell and read the reply's halfwords into
 * @reply; return how many. The reply's third byte is its length in dwords.
 */
static unsigned sas_handshake(QTestState *qts, const uint32_t *words,
                              unsigned n, uint16_t *reply)
{
    unsigned size = 2;

    sas_wr(qts, MPT_INT_STATUS, 0);
    sas_wr(qts, MPT_DOORBELL, MPT_HANDSHAKE | (n << 16));
    g_assert_cmphex(sas_rd(qts, MPT_INT_STATUS) & 1, ==, 1);
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL) & 0x08000000, ==, 0x08000000);
    sas_wr(qts, MPT_INT_STATUS, 0);
    for (unsigned i = 0; i < n; i++) {
        sas_wr(qts, MPT_DOORBELL, words[i]);
    }
    for (unsigned i = 0; i < size; i++) {
        reply[i] = sas_rd(qts, MPT_DOORBELL) & 0xffff;
        if (i == 1) {
            size = (reply[1] & 0xff) * 2;
        }
        sas_wr(qts, MPT_INT_STATUS, 0);
    }
    /* The IOC closes the handshake with one more event. */
    g_assert_cmphex(sas_rd(qts, MPT_INT_STATUS) & 1, ==, 1);
    sas_wr(qts, MPT_INT_STATUS, 0);
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL) & 0x08000000, ==, 0);
    return size;
}

static uint32_t reply32(const uint16_t *reply, unsigned byte)
{
    return reply[byte / 2] | (uint32_t)reply[byte / 2 + 1] << 16;
}

/* Reply halfword n is byte 2n of the reply struct in hw/scsi/mpi.h. */
static void sas_facts(QTestState *qts, uint16_t *reply)
{
    const uint32_t request[3] = { 0x03000000, 0, 0x1234 };

    g_assert_cmpuint(sas_handshake(qts, request, 3, reply), ==, 40);
    g_assert_cmphex(reply[1] >> 8, ==, 3);
    g_assert_cmphex(reply32(reply, 8), ==, 0x1234);
    g_assert_cmphex(reply[7], ==, 0);
}

static void sas_port_facts(QTestState *qts, unsigned port, uint16_t *reply)
{
    const uint32_t request[3] = { 0x05000000, port << 16, 0x4321 };

    g_assert_cmpuint(sas_handshake(qts, request, 3, reply), ==, 20);
    g_assert_cmphex(reply32(reply, 8), ==, 0x4321);
}

/*
 * Let widget 15 write node memory: entries 1 to 3 of head 0's table map PCI
 * 0x40001000, 0x40002000 and 0x40003000 to node memory 0x300000, 0x301000
 * and 0x302000.
 */
static void sas_map_node_memory(QTestState *qts)
{
    qtest_writeq(qts, SHUB_LOCAL_MMR + 0x1c00118ULL, 0xff01);
    qtest_writeq(qts, PIC_WIDGET + 0x20, 15);
    qtest_writeq(qts, PIC_WIDGET + 0x10000 + 8, 0x300000 | 1);
    qtest_writeq(qts, PIC_WIDGET + 0x10000 + 16, 0x301000 | 1);
    qtest_writeq(qts, PIC_WIDGET + 0x10000 + 24, 0x302000 | 1);
}

/* Read a configuration page over the doorbell into node memory 0x300000. */
static void sas_config_read(QTestState *qts, uint8_t type, uint8_t number,
                            uint8_t ext_type, uint32_t address,
                            uint8_t *page, unsigned len)
{
    const uint32_t request[10] = {
        0x04000001, ext_type << 16, 0x55, 0, 0, type << 24 | number << 16,
        address, 0xd1000000 | len, 0x40001000, 0
    };
    uint16_t reply[256];

    sas_handshake(qts, request, 10, reply);
    g_assert_cmphex(reply[7], ==, 0);
    qtest_memread(qts, 0x300000, page, len);
}

/* The Linux driver reads 1000:0050 and one function of the SCSI class. */
static void test_sas_pci_config(void)
{
    QTestState *qts = altix330_start("");
    uint32_t reg;

    g_assert_cmphex(qtest_readl(qts, SAS_CFG), ==, 0x00501000);
    reg = qtest_readl(qts, SAS_CFG + 8);
    g_assert_cmphex(reg >> 8, ==, 0x010000);
    /* The revision and the subsystem id are the model's choices, pinned. */
    g_assert_cmphex(reg & 0xff, ==, 0x04);
    g_assert_cmphex(qtest_readl(qts, SAS_CFG + 0x2c), ==, 0xffff1000);
    /* INTA, and not a multifunction header. */
    g_assert_cmphex((qtest_readl(qts, SAS_CFG + 0x3c) >> 8) & 0xff, ==, 1);
    g_assert_cmphex((qtest_readl(qts, SAS_CFG + 0xc) >> 16) & 0x80, ==, 0);
    g_assert_cmphex(qtest_readl(qts, SAS_CFG + 0x100), ==, 0xffffffff);
    assert_running(qts);
    qtest_quit(qts);
}

static uint32_t sas_bar_size(QTestState *qts, unsigned reg, uint32_t is_io)
{
    uint32_t mask;

    qtest_writel(qts, SAS_CFG + reg, 0xffffffff);
    mask = qtest_readl(qts, SAS_CFG + reg);
    qtest_writel(qts, SAS_CFG + reg, 0);
    g_assert_cmphex(mask & 1, ==, is_io);
    return ~(mask & ~0xfu) + 1;
}

/*
 * BAR 1 holds the registers, up to RequestHiPriFifo at 0x48. The sizes are
 * the model's choices, pinned.
 */
static void test_sas_memory_bar(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(sas_bar_size(qts, 0x10, 1), ==, 0x100);
    g_assert_cmphex(sas_bar_size(qts, 0x14, 0), ==, 0x4000);
    g_assert_cmphex(sas_bar_size(qts, 0x18, 0), ==, 0x10000);
    sas_enable(qts, false);
    sas_wr(qts, 0x48, 0);
    g_assert_cmphex(sas_rd(qts, 0x48), ==, 0);
    assert_running(qts);
    qtest_quit(qts);
}

/* MakeIocReady continues at once from READY with the doorbell idle. */
static void test_sas_ready_at_power_up(void)
{
    QTestState *qts = altix330_start("");

    sas_enable(qts, false);
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL) & MPT_STATE_MASK, ==,
                    MPT_STATE_READY);
    g_assert_cmphex(sas_rd(qts, MPT_INT_STATUS), ==, 0);
    /* Nothing is queued: the reply FIFO reads all ones. */
    g_assert_cmphex(sas_rd(qts, MPT_REPLY_FIFO), ==, 0xffffffff);
    qtest_quit(qts);
}

/* What the driver checks in IOCFacts before it will use the part. */
static void test_sas_ioc_facts(void)
{
    QTestState *qts = altix330_start("");
    uint16_t reply[256];

    sas_enable(qts, false);
    sas_facts(qts, reply);
    g_assert_cmpuint(reply[1] & 0xff, >, 6);
    g_assert_cmpuint(reply[11] & 0xff, !=, 0);
    g_assert_cmphex((reply[11] >> 8) & 1, ==, 0);
    g_assert_cmpuint(reply[13], !=, 0);
    g_assert_cmpuint(reply[18], !=, 0);
    g_assert_cmpuint(reply[15] & 0x0f00, <=, 0x0300);
    /* The model never decodes RequestHiPriFifo, so it must not claim it. */
    g_assert_cmphex(reply32(reply, 0x34) & 1, ==, 0);
    qtest_quit(qts);
}

/* Every port the part reports answers, as an initiator with a SCSI id. */
static void test_sas_port_facts(void)
{
    QTestState *qts = altix330_start("");
    uint16_t reply[256], facts[256];

    sas_enable(qts, false);
    sas_facts(qts, facts);
    for (unsigned port = 0; port < (facts[19] & 0xff); port++) {
        sas_port_facts(qts, port, reply);
        g_assert_cmphex(reply[10] >> 8, ==, 0x30);
        g_assert_cmpuint(reply[12], !=, 0);
        g_assert_cmphex(reply[13] & 0x0e, ==, 0x08);
    }
    qtest_quit(qts);
}

/*
 * The model's values where the 330 differs or none is known. A change here is
 * the departures moving; the page lists each.
 */
static void test_sas_model_departures(void)
{
    QTestState *qts = altix330_start("");
    uint16_t reply[256], facts[256];

    sas_enable(qts, false);
    sas_facts(qts, facts);
    g_assert_cmpuint(facts[19] & 0xff, ==, 8);
    g_assert_cmphex(facts[15], ==, 0x2102);
    g_assert_cmphex(reply32(facts, 0x38), ==, 0x01329200);
    g_assert_cmpuint(facts[18], ==, 128);
    g_assert_cmphex(facts[0], ==, 0x0105);
    g_assert_cmphex(facts[10] & 0xff, ==, 0x22);
    g_assert_cmpuint(facts[11] & 0xff, ==, 13);
    g_assert_cmpuint(facts[12], ==, 128);
    g_assert_cmpuint(facts[13], ==, 128);
    sas_port_facts(qts, 0, reply);
    g_assert_cmpuint(reply[11], ==, 8);
    g_assert_cmpuint(reply[12], ==, 8);
    /* Port 8 is past the eight ports and answers with no port type. */
    sas_port_facts(qts, 8, reply);
    g_assert_cmphex(reply[10] >> 8, ==, 0);
    g_assert_cmphex(reply[13], ==, 0);
    qtest_quit(qts);
}

#define MPT_INFO_END_DEVICE_SSP 0x401   /* end device, SSP target */

/*
 * Configuration pages as the model serves them: eight phys, an SSP disk
 * where the 330's is SATA, the parent's strings and a QEMU-OUI SAS address.
 */
static void test_sas_config_pages(void)
{
    QTestState *qts = altix330_start(
        "-drive if=scsi,index=0,driver=null-co,size=1048576");
    static const struct {
        unsigned offset, width;
        const char *text;
    } strings[] = {
        { 4, 16, "QEMU MPT Fusion" }, { 20, 8, "2.5" },
        { 28, 16, "QEMU MPT Fusion" }, { 44, 16, "QEMU" },
        { 60, 16, "0000111122223333" },
    };
    uint8_t page[256];

    sas_enable(qts, true);
    sas_map_node_memory(qts);
    /* SAS IO Unit page 0: NumPhys at byte 12, then 16-byte phy entries. */
    sas_config_read(qts, 0x0f, 0, 0x10, 0, page, 144);
    g_assert_cmpuint(page[12], ==, 8);
    g_assert_cmphex(ldl_le_p(page + 16 + 4), ==, MPT_INFO_END_DEVICE_SSP);
    g_assert_cmpuint(page[16 + 7 * 16], ==, 7);
    /* SAS Device page 0 of target 0: DeviceInfo at byte 28. */
    sas_config_read(qts, 0x0f, 0, 0x12, 1 << 28, page, 36);
    g_assert_cmphex(ldl_le_p(page + 28), ==, MPT_INFO_END_DEVICE_SSP);
    sas_config_read(qts, 0x09, 0, 0, 0, page, 76);
    for (unsigned i = 0; i < ARRAY_SIZE(strings); i++) {
        /* The terminator too, unless the string fills its field. */
        size_t n = MIN(strlen(strings[i].text) + 1, strings[i].width);

        g_assert_cmpmem(page + strings[i].offset, n, strings[i].text, n);
    }
    /* Manufacturing page 5: QEMU's OUI with bus, slot and function. */
    sas_config_read(qts, 0x09, 5, 0, 0, page, 24);
    g_assert_cmphex(ldq_le_p(page + 4) >> 36, ==, 0x3525400);
    g_assert_cmphex(ldq_le_p(page + 4) & 0xffff, ==, 0x0100);
    qtest_quit(qts);
}

/* A request frame in node memory is answered in the frame the driver gave. */
static void test_sas_reply_frame_written_back(void)
{
    QTestState *qts = altix330_start("");
    const uint32_t init[11] = { 0x02000004, (8 << 8) | (1 << 16), 0x77, 0x50 };
    uint16_t reply[256];
    uint8_t frame[0x50] = { 0 };

    sas_enable(qts, true);
    sas_map_node_memory(qts);
    sas_handshake(qts, init, 11, reply);
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL) & MPT_STATE_MASK, ==,
                    MPT_STATE_OPERATIONAL);

    sas_wr(qts, MPT_REPLY_FIFO, 0x40001000);
    frame[3] = 3;
    stl_le_p(frame + 8, 0x5678);
    qtest_memwrite(qts, 0x301000, frame, 12);
    memset(frame, 0, sizeof(frame));
    sas_wr(qts, MPT_REQUEST_FIFO, 0x40002000);
    /* An address reply: bit 31 and the frame's address shifted right by one. */
    g_assert_cmphex(sas_rd(qts, MPT_REPLY_FIFO), ==, 0xa0000800);
    qtest_memread(qts, 0x300000, frame, sizeof(frame));
    g_assert_cmpuint(frame[3], ==, 3);
    g_assert_cmphex(ldl_le_p(frame + 8), ==, 0x5678);
    g_assert_cmphex(sas_rd(qts, MPT_REPLY_FIFO), ==, 0xffffffff);
    qtest_quit(qts);
}

/* The reply frame, a request frame and a page buffer, in node memory. */
#define SAS_REPLY_PCI 0x40001000
#define SAS_FRAME_PCI 0x40002000
#define SAS_PAGE_PCI 0x40003000
#define SAS_FRAME_NODE 0x301000
#define SAS_REPLY_NODE 0x300000
#define SAS_PAGE_NODE 0x302000
/* A second buffer, reached through a 64-bit address: widget 1's node memory. */
#define SAS_PAGE64_NODE 0x303000
#define SAS_PAGE64_HI 0x10000000
#define MPT_ADDRESS_REPLY 0xa0000800
#define MPT_STATUS_CANT_COMMIT 0x25
#define MPT_STATUS_INVALID_TYPE 0x21
#define MPT_FILL 0xa5

typedef struct ConfigReq {
    uint8_t action, type, number, ext_type;
    uint32_t address, len, buffer, buffer_hi;
} ConfigReq;

/* Fields of a configuration reply, as the driver reads them back. */
typedef struct ConfigReply {
    uint16_t ext_length, status;
    uint8_t version, length, number, type;
} ConfigReply;

/* IOC operational, with the one reply frame the driver keeps queued. */
static void sas_queue_ready(QTestState *qts)
{
    const uint32_t init[11] = { 0x02000004, (8 << 8) | (1 << 16), 0x77, 0x50 };
    uint16_t reply[256];

    sas_enable(qts, true);
    sas_map_node_memory(qts);
    sas_handshake(qts, init, 11, reply);
    sas_wr(qts, MPT_REPLY_FIFO, SAS_REPLY_PCI);
}

static void config_frame(uint8_t *frame, const ConfigReq *rq)
{
    memset(frame, 0, 0x28);
    frame[0] = rq->action;
    frame[3] = 4;
    frame[6] = rq->ext_type;
    stl_le_p(frame + 8, 0x55);
    frame[0x16] = rq->number;
    frame[0x17] = rq->type;
    stl_le_p(frame + 0x18, rq->address);
    /* A non-zero high word makes the page buffer a 64-bit SGE (flag 0x02). */
    stl_le_p(frame + 0x1c, 0xd1000000 | (rq->buffer_hi ? 0x02000000 : 0) |
             rq->len);
    stl_le_p(frame + 0x20, rq->buffer ? rq->buffer : SAS_PAGE_PCI);
    stl_le_p(frame + 0x24, rq->buffer_hi);
}

/*
 * Send one configuration request, over the request queue or the doorbell, and
 * decode the reply. The page buffer is filled first so a short write shows.
 */
static ConfigReply sas_config(QTestState *qts, bool queue, const ConfigReq *rq)
{
    uint8_t frame[0x28], raw[24];
    ConfigReply r;

    config_frame(frame, rq);
    qtest_memset(qts, SAS_PAGE_NODE, MPT_FILL, 0x100);
    qtest_memset(qts, SAS_PAGE64_NODE, MPT_FILL, 0x100);
    if (queue) {
        qtest_memwrite(qts, SAS_FRAME_NODE, frame, sizeof(frame));
        sas_wr(qts, MPT_REQUEST_FIFO, SAS_FRAME_PCI);
        g_assert_cmphex(sas_rd(qts, MPT_REPLY_FIFO), ==, MPT_ADDRESS_REPLY);
        qtest_memread(qts, SAS_REPLY_NODE, raw, sizeof(raw));
        sas_wr(qts, MPT_REPLY_FIFO, SAS_REPLY_PCI);
    } else {
        uint32_t words[10];
        uint16_t reply[256];

        for (unsigned i = 0; i < 10; i++) {
            words[i] = ldl_le_p(frame + 4 * i);
        }
        g_assert_cmpuint(sas_handshake(qts, words, 10, reply), ==, 12);
        for (unsigned i = 0; i < 12; i++) {
            stw_le_p(raw + 2 * i, reply[i]);
        }
    }
    r.ext_length = lduw_le_p(raw + 4);
    r.status = lduw_le_p(raw + 0xe);
    r.version = raw[0x14];
    r.length = raw[0x15];
    r.number = raw[0x16];
    r.type = raw[0x17];
    return r;
}

static void sas_page_read(QTestState *qts, bool queue, const ConfigReq *rq,
                          uint8_t *page)
{
    g_assert_cmphex(sas_config(qts, queue, rq).status, ==, 0);
    qtest_memread(qts, SAS_PAGE_NODE, page, rq->len + 4);
}

/* IOC Page 0 as the model serves it: the parent's page but for +4. */
static const uint8_t ioc0_page[0x1c] = {
    0x01, 0x07, 0x00, 0x01, 0x00, 0x10, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x50, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x10, 0xff, 0xff,
};

/* BIOS Page 1: Linux's PageVersion, then the model's values. */
static const uint8_t bios1_page[0x20] = {
    0x03, 0x08, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00,
    0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0f, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x0a, 0x00, 0x0a, 0x00, 0x0a, 0x00, 0x0a, 0x00,
};

/*
 * IOC 0 and BIOS 1 read as the model builds them over both transports; other
 * BIOS pages stay the parent's invalid type.
 */
static void test_sas_nv_pages(void)
{
    QTestState *qts = altix330_start("");
    uint8_t page[0x40];

    sas_queue_ready(qts);
    for (unsigned queue = 0; queue < 2; queue++) {
        ConfigReq ioc0 = { 1, 1, 0, 0, 0, 0x1c };
        ConfigReq bios1 = { 1, 2, 1, 0, 0, 0x20 };
        ConfigReply r;

        sas_page_read(qts, queue, &ioc0, page);
        g_assert_cmpmem(page, 0x1c, ioc0_page, sizeof(ioc0_page));
        g_assert_cmphex(page[0x1c], ==, MPT_FILL);
        sas_page_read(qts, queue, &bios1, page);
        g_assert_cmpmem(page, 0x20, bios1_page, sizeof(bios1_page));
        g_assert_cmphex(page[0x20], ==, MPT_FILL);

        /* Header and default actions return the header and write no page. */
        for (unsigned action = 0; action < 4; action += 3) {
            ioc0.action = bios1.action = action;
            r = sas_config(qts, queue, &ioc0);
            g_assert_cmphex(r.status, ==, 0);
            g_assert_cmpuint(r.length, ==, 7);
            g_assert_cmpuint(r.type, ==, 1);
            qtest_memread(qts, SAS_PAGE_NODE, page, 8);
            g_assert_cmphex(page[0], ==, MPT_FILL);
            r = sas_config(qts, queue, &bios1);
            g_assert_cmphex(r.status, ==, 0);
            g_assert_cmpuint(r.length, ==, 8);
            g_assert_cmpuint(r.number, ==, 1);
            g_assert_cmpuint(r.type, ==, 2);
            qtest_memread(qts, SAS_PAGE_NODE, page, 8);
            g_assert_cmphex(page[0], ==, MPT_FILL);
        }

        /* BIOS pages 0 and 2 are not served. */
        for (unsigned n = 0; n < 3; n += 2) {
            ConfigReq other = { 1, 2, n, 0, 0, 0x20 };

            g_assert_cmphex(sas_config(qts, queue, &other).status, ==,
                            MPT_STATUS_INVALID_TYPE);
        }
    }
    qtest_quit(qts);
}

/*
 * A 64-bit page buffer lands in widget 1's memory. Bit 55 of the address
 * must stay clear: the PIC's SHub byte order is inferred (sgi-pic.c).
 */
static void test_sas_sge64(void)
{
    QTestState *qts = altix330_start("");
    uint8_t page[0x40];

    sas_queue_ready(qts);
    for (unsigned queue = 0; queue < 2; queue++) {
        ConfigReq ioc0 = { 1, 1, 0, 0, 0, 0x1c, SAS_PAGE64_NODE,
                           SAS_PAGE64_HI };
        ConfigReq bios1 = { 1, 2, 1, 0, 0, 0x20, SAS_PAGE64_NODE,
                            SAS_PAGE64_HI };

        g_assert_cmphex(sas_config(qts, queue, &ioc0).status, ==, 0);
        qtest_memread(qts, SAS_PAGE64_NODE, page, 0x1d);
        g_assert_cmpmem(page, 0x1c, ioc0_page, sizeof(ioc0_page));
        g_assert_cmphex(page[0x1c], ==, MPT_FILL);
        g_assert_cmphex(sas_config(qts, queue, &bios1).status, ==, 0);
        qtest_memread(qts, SAS_PAGE64_NODE, page, 0x21);
        g_assert_cmpmem(page, 0x20, bios1_page, sizeof(bios1_page));
        g_assert_cmphex(page[0x20], ==, MPT_FILL);
        qtest_memread(qts, SAS_PAGE_NODE, page, 4);
        g_assert_cmphex(page[0], ==, MPT_FILL);
    }
    qtest_quit(qts);
}

/*
 * BAR 0 is the same registers in I/O space: BIOS 1 posted and answered there.
 * PIC short window 1 is pointed at PCI I/O space, BAR 0 placed at 0x1000.
 */
static void test_sas_io_bar(void)
{
    const uint64_t io = PIC_WIDGET + 0x400000 + 0x1000;
    ConfigReq bios1 = { 1, 2, 1, 0, 0, 0x20 };
    QTestState *qts = altix330_start("");
    uint8_t frame[0x28], page[0x21], raw[24];

    sas_queue_ready(qts);
    qtest_writel(qts, PIC_WIDGET + 0x208, 0x18000000);
    qtest_writel(qts, SAS_CFG + 0x10, 0x1000);
    qtest_writel(qts, SAS_CFG + 4, 7);
    g_assert_cmphex(qtest_readl(qts, io + MPT_DOORBELL) & MPT_STATE_MASK, ==,
                    MPT_STATE_OPERATIONAL);

    config_frame(frame, &bios1);
    qtest_memset(qts, SAS_PAGE_NODE, MPT_FILL, 0x100);
    qtest_memwrite(qts, SAS_FRAME_NODE, frame, sizeof(frame));
    qtest_writel(qts, io + MPT_REQUEST_FIFO, SAS_FRAME_PCI);
    g_assert_cmphex(qtest_readl(qts, io + MPT_REPLY_FIFO), ==,
                    MPT_ADDRESS_REPLY);
    qtest_memread(qts, SAS_REPLY_NODE, raw, sizeof(raw));
    g_assert_cmphex(lduw_le_p(raw + 0xe), ==, 0);
    qtest_memread(qts, SAS_PAGE_NODE, page, sizeof(page));
    g_assert_cmpmem(page, 0x20, bios1_page, sizeof(bios1_page));
    qtest_quit(qts);
}

/* The parent still answers every other page: header bytes of three of them. */
static void test_sas_other_pages_forwarded(void)
{
    static const struct {
        uint8_t type, number, header[4];
    } pages[] = {
        { 0, 0, { 0x00, 0x03, 0x00, 0x00 } },   /* IO Unit 0 */
        { 1, 1, { 0x03, 0x04, 0x01, 0x01 } },   /* IOC 1 */
        { 9, 10, { 0x00, 0x02, 0x0a, 0x09 } },  /* Manufacturing 10 */
    };
    QTestState *qts = altix330_start("");
    uint8_t page[0x40];

    sas_queue_ready(qts);
    for (unsigned queue = 0; queue < 2; queue++) {
        for (unsigned i = 0; i < ARRAY_SIZE(pages); i++) {
            ConfigReq rq = { 1, pages[i].type, pages[i].number, 0, 0,
                             pages[i].header[1] * 4 };

            sas_page_read(qts, queue, &rq, page);
            g_assert_cmpmem(page, 4, pages[i].header, 4);
        }
    }
    qtest_quit(qts);
}

/*
 * The five pages the PROM driver reads in one batch, at the lengths it asks
 * for: any one that fails makes it throw the whole batch away.
 */
static void test_sas_driver_batch(void)
{
    static const struct {
        uint8_t action, type, number, ext;
        unsigned len;
    } batch[] = {
        { 6, 0, 1, 0, 8 },          /* IO Unit 1 */
        { 6, 0, 2, 0, 0x20 },       /* IO Unit 2 */
        { 1, 1, 0, 0, 0x1c },       /* IOC 0 */
        { 1, 2, 1, 0, 0x20 },       /* BIOS 1 */
        { 1, 0x0f, 2, 0x10, 0x14 }, /* SAS IO Unit 2 */
    };
    QTestState *qts = altix330_start("");
    uint8_t page[0x40];

    sas_queue_ready(qts);
    for (unsigned queue = 0; queue < 2; queue++) {
        for (unsigned i = 0; i < ARRAY_SIZE(batch); i++) {
            ConfigReq rq = { 0, batch[i].type, batch[i].number, batch[i].ext,
                             0, 0 };
            ConfigReply r = sas_config(qts, queue, &rq);
            unsigned words = batch[i].ext ? r.ext_length : r.length;

            g_assert_cmphex(r.status, ==, 0);
            g_assert_cmpuint(words * 4, ==, batch[i].len);
            rq.action = batch[i].action;
            rq.len = batch[i].len;
            sas_page_read(qts, queue, &rq, page);
            g_assert_cmpuint(page[2], ==, batch[i].number);
            g_assert_cmphex(page[batch[i].len], ==, MPT_FILL);
        }
    }
    qtest_quit(qts);
}

/*
 * The driver's store is a write of IO Unit Page 2, which stays the parent's
 * "cannot commit"; the IOC does not fault.
 */
static void test_sas_page_writes_not_taken_over(void)
{
    QTestState *qts = altix330_start("");

    sas_queue_ready(qts);
    for (unsigned queue = 0; queue < 2; queue++) {
        ConfigReq unit2 = { 4, 0, 2, 0, 0, 0x20 };
        ConfigReq ioc0 = { 2, 1, 0, 0, 0, 0x1c };

        g_assert_cmphex(sas_config(qts, queue, &unit2).status, ==,
                        MPT_STATUS_CANT_COMMIT);
        unit2.action = 2;
        g_assert_cmphex(sas_config(qts, queue, &unit2).status, ==,
                        MPT_STATUS_CANT_COMMIT);
        g_assert_cmphex(sas_config(qts, queue, &ioc0).status, ==,
                        MPT_STATUS_CANT_COMMIT);
    }
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL) & MPT_STATE_MASK, ==,
                    MPT_STATE_OPERATIONAL);
    qtest_quit(qts);
}

/* Before IOCInit a posted frame is the parent's: it faults, none served. */
static void test_sas_post_before_init(void)
{
    QTestState *qts = altix330_start("");
    ConfigReq bios1 = { 1, 2, 1, 0, 0, 0x20 };
    uint8_t frame[0x28];

    sas_enable(qts, true);
    sas_map_node_memory(qts);
    config_frame(frame, &bios1);
    qtest_memwrite(qts, SAS_FRAME_NODE, frame, sizeof(frame));
    sas_wr(qts, MPT_REQUEST_FIFO, SAS_FRAME_PCI);
    g_assert_cmphex(sas_rd(qts, MPT_REPLY_FIFO), ==, 0xffffffff);
    /* IOC fault state, fault code INVALID_STATE. */
    g_assert_cmphex(sas_rd(qts, MPT_DOORBELL), ==, 0x40000008);
    qtest_quit(qts);
}

/* INTA of device 1 reaches PIC input 0, as the PROM's rule has it. */
static void test_sas_interrupt_reaches_pic(void)
{
    QTestState *qts = altix330_start("");

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    sas_enable(qts, false);
    g_assert_cmphex(qtest_readq(qts, PIC_STATUS) & 0xff, ==, 0);
    /* Unmask the doorbell interrupt, then start a handshake to raise it. */
    sas_wr(qts, MPT_INT_MASK, 0);
    sas_wr(qts, MPT_DOORBELL, MPT_HANDSHAKE | (3 << 16));
    g_assert_cmphex(qtest_readq(qts, PIC_STATUS) & 0xff, ==, 1);
    sas_wr(qts, MPT_INT_STATUS, 0);
    g_assert_cmphex(qtest_readq(qts, PIC_STATUS) & 0xff, ==, 0);
    assert_running(qts);
    qtest_quit(qts);
}

static void test_sas_interrupt_masked(void)
{
    QTestState *qts = altix330_start("");

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    sas_enable(qts, false);
    g_assert_cmphex(sas_rd(qts, MPT_INT_MASK), ==, 9);
    sas_wr(qts, MPT_DOORBELL, MPT_HANDSHAKE | (3 << 16));
    g_assert_cmphex(sas_rd(qts, MPT_INT_STATUS) & 1, ==, 1);
    g_assert_cmphex(qtest_readq(qts, PIC_STATUS) & 0xff, ==, 0);
    sas_wr(qts, MPT_INT_MASK, 0);
    g_assert_cmphex(qtest_readq(qts, PIC_STATUS) & 0xff, ==, 1);
    qtest_quit(qts);
}

/* The legacy -drive if=scsi lands on the controller's bus. */
static void test_sas_scsi_drive(void)
{
    QTestState *qts = altix330_start(
        "-drive if=scsi,index=0,driver=null-co,size=1048576");
    g_autofree char *tree = qtest_hmp(qts, "info qtree");
    g_auto(GStrv) lines = g_strsplit(tree, "\n", -1);
    int sas = -1, bus = -1;
    bool found = false;

    /* The qtree nests by indentation: the disk must sit under the SAS bus. */
    for (unsigned i = 0; lines[i]; i++) {
        int indent = strspn(lines[i], " ");
        const char *text = g_strchomp(lines[i]) + indent;

        sas = indent <= sas ? -1 : sas;
        bus = indent <= bus ? -1 : bus;
        if (g_str_has_prefix(text, "dev: mptsas1064,")) {
            sas = indent;
        } else if (sas >= 0 && indent == sas + 2 &&
                   !strcmp(text, "bus: scsi.0")) {
            bus = indent;
        } else if (bus >= 0 && indent == bus + 2 &&
                   g_str_has_prefix(text, "dev: scsi-hd,")) {
            found = true;
        }
    }
    g_assert_true(found);
    qtest_quit(qts);
}

/*
 * The one NUMAlink connector is on NI1, and nothing is plugged into either
 * port of a lone module, so neither reports a link.
 */
static void test_numalink_ports_are_unplugged(void)
{
    QTestState *qts = altix330_start("");

    for (unsigned port = 0; port < 2; port++) {
        g_assert_cmpuint(qtest_readq(qts, SHUB_LOCAL_MMR +
                                     SHUB_NI_LLP_STAT(port)) & 0xf, !=,
                         NI_LLP_LINKED);
    }
    qtest_quit(qts);
}

/* The module's PIC is on the SHub's XIO link: bit 13 of the II link status. */
static void test_xio_link_up(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + 0x1400128ULL) &
                    (1ULL << 13), ==, 1ULL << 13);
    qtest_quit(qts);
}

/* Each port's configuration register reads its reset value. */
static void test_numalink_port_configuration(void)
{
    QTestState *qts = altix330_start("");

    for (unsigned port = 0; port < 2; port++) {
        g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR +
                                    SHUB_NI_CONFIG(port)), ==, 0x7fc6ffd00ULL);
    }
    qtest_quit(qts);
}

/* The L1 puts rack 1, bay 1, slab 0, partition 0 in SH_SCRATCH2. */
static void test_scratch2_identity(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + SHUB_SCRATCH2) &
                    0xff, ==, 0x6c);
    qtest_quit(qts);
}

/* Expect a startup failure with this stderr text; a start gets "quit". */
static void expect_startup_error(const char *args, const char *text)
{
    g_autofree char *cmd = g_strdup_printf("%s -machine altix330 -display none "
                                           "-S -monitor stdio %s",
                                           getenv("QTEST_QEMU_BINARY"), args);
    static const char quit[] = "quit\n";
    g_auto(GStrv) argv = NULL;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL;
    g_autoptr(GString) err = g_string_new(NULL);
    char buf[512];
    GPid pid;
    int in_fd, err_fd, status;
    ssize_t n;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL, flags, NULL, NULL,
                                           &pid, &in_fd, NULL, &err_fd, NULL));
    /* A refused start exits first, so a short write is no failure. */
    signal(SIGPIPE, SIG_IGN);
    n = qemu_write_full(in_fd, quit, strlen(quit));
    g_assert_cmpint(n, <=, strlen(quit));
    close(in_fd);
    while ((n = read(err_fd, buf, sizeof(buf))) > 0) {
        g_string_append_len(err, buf, n);
    }
    close(err_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(strstr(err->str, text));
}

/* The launcher gives every launch emu-id= and --mac as mac=. */
static void test_identity_inputs(void)
{
    QTestState *qts = qtest_init("-machine altix330,emu-id=42,"
                                 "mac=08:00:69:e1:02:a0");
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': 'emu-id'}}");

    g_assert_cmpint(qdict_get_int(reply, "return"), ==, 42);
    qobject_unref(reply);
    reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                      "{'path': '/machine', 'property': 'mac'}}");
    g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "08:00:69:e1:02:a0");
    qobject_unref(reply);
    assert_running(qts);
    qtest_quit(qts);
}

static void test_refusals(void)
{
    g_autofree char *flash = g_build_filename(tmp_dir, "flash.raw", NULL);
    g_autofree char *bios = g_build_filename(tmp_dir, "bios.bin", NULL);
    g_autofree char *short_bios = g_build_filename(tmp_dir, "short.bin", NULL);
    g_autofree char *args = NULL;
    g_autofree char *bound = NULL;
    g_autofree uint8_t *data = g_malloc0(8 * MiB);

    memset(data, 0xff, 8 * MiB);
    g_assert_true(g_file_set_contents(flash, (char *)data, 8 * MiB, NULL));
    g_assert_true(g_file_set_contents(bios, (char *)data, 6 * MiB, NULL));
    g_assert_true(g_file_set_contents(short_bios, "short", 5, NULL));
    bound = g_strdup_printf("-machine altix330,node0-flash=node0-flash "
                            "-blockdev driver=raw,node-name=node0-flash,"
                            "file.driver=file,file.filename=%s", flash);

    expect_startup_error("-smp 3", "Invalid SMP CPUs 3");
    expect_startup_error("-machine altix330,emu-id=4096",
                         "emu-id must be 0 to 4095");
    expect_startup_error("-machine altix330,mac=01:00:5e:00:00:01",
                         "mac must be a nonzero unicast address");
    expect_startup_error("-machine altix330,serial=X", "serial");
    expect_startup_error("-numa node,nodeid=0",
                         "NUMA is not supported by this machine-type");
    expect_startup_error("-m 4G", "altix330: the machine requires exactly "
                         "2 GiB RAM");
    args = g_strdup_printf("-bios %s", short_bios);
    expect_startup_error(args, "-bios requires a 6 MiB SHub 1 PROM image");
    g_free(args);
    args = g_strdup_printf("%s -bios %s", bound, bios);
    expect_startup_error(args, "-bios has no unbound boot flash to fill");
    g_free(args);
    args = g_strdup_printf("%s -drive if=pflash,format=raw,file=%s", bound,
                           flash);
    expect_startup_error(args, "node0-flash and -drive if=pflash both back "
                         "the flash");
    g_free(args);
    /* Stage 1 models one ATAPI CD on the primary master. */
    args = g_strdup_printf("-bios %s -drive if=ide,format=raw,file=%s", bios,
                           bios);
    expect_startup_error(args, "machine type does not support "
                         "if=ide,bus=0,unit=0");
    g_free(args);
    args = g_strdup_printf("-bios %s -drive if=ide,index=1,media=cdrom,"
                           "format=raw,file=%s", bios, bios);
    expect_startup_error(args, "machine type does not support "
                         "if=ide,bus=0,unit=1");
    g_free(args);
    args = g_strdup_printf("-bios %s -machine altix330,mac=08:00:69:e1:02:a0 "
                           "-nic user,model=bcm570x,mac=52:54:00:12:34:56",
                           bios);
    expect_startup_error(args, "-nic mac= conflicts");
    /* This runs outside qtest, where a bare machine is refused. */
    expect_startup_error("", "no boot PROM: pass -bios");
    g_unlink(flash);
    g_unlink(bios);
    g_unlink(short_bios);
}

/* A machine reset enters the L1 first and holds the processor once. */
static void test_reset_order(void)
{
    ResetWalk w;

    reset_walk_run("-machine altix330", &w);
    g_assert_cmpuint(reset_walk_count(w.enter, "sgi-l1-sn2"), ==, 1);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-l1-sn2", 0), ==, 0);
    g_assert_cmpuint(reset_walk_at(w.enter, "sgi-shub", 0), >, 0);
    g_assert_cmpuint(reset_walk_count(w.enter, "*-ia64-cpu"), ==, 1);
    g_assert_cmpuint(w.cpu_holds, ==, 1);
    g_assert_cmpuint(w.cpu_held, ==, 1);
    g_assert_cmpuint(w.cpu_resets, ==, 1);
    g_ptr_array_free(w.enter, TRUE);
}

/*
 * File-backed RAM is zeroed by memset, not discarded: a discard punches a hole
 * in the file, private or shared, and power-on leaves the file as it is.
 */
static void reset_clears_file_backed_memory(const char *share)
{
    g_autofree char *path = g_build_filename(tmp_dir, "ram.raw", NULL);
    /* A marker in the file near the start and in its last byte. */
    const uint64_t at[] = { 0x300000, 2 * GiB - 1 };
    uint8_t mark = 0xee, on_disk;
    QTestState *qts;
    int fd = open(path, O_CREAT | O_RDWR, 0600);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 2 * GiB), ==, 0);
    for (int i = 0; i < 2; i++) {
        g_assert_cmpint(pwrite(fd, &mark, 1, at[i]), ==, 1);
    }

    qts = altix330_start_with_ram_file(path, share);
    for (int i = 0; i < 2; i++) {
        g_assert_cmphex(qtest_readb(qts, at[i]), ==, mark);
    }
    qtest_writeb(qts, 0x300040, 0xa1);
    qtest_system_reset(qts);
    for (int i = 0; i < 2; i++) {
        g_assert_cmphex(qtest_readb(qts, at[i]), ==, 0);
    }
    g_assert_cmphex(qtest_readb(qts, 0x300040), ==, 0);
    qtest_quit(qts);

    /* Only a shared mapping reaches the file. */
    for (int i = 0; i < 2; i++) {
        g_assert_cmpint(pread(fd, &on_disk, 1, at[i]), ==, 1);
        g_assert_cmphex(on_disk, ==, !strcmp(share, "on") ? 0 : mark);
    }
    close(fd);
    unlink(path);
}

static void test_reset_clears_private_file_memory(void)
{
    reset_clears_file_backed_memory("off");
}

static void test_reset_clears_shared_file_memory(void)
{
    reset_clears_file_backed_memory("on");
}

int main(int argc, char **argv)
{
    g_autofree char *directory = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-altix330-test-XXXXXX", NULL);
    g_assert_nonnull(directory);
    tmp_dir = directory;

    qtest_add_func("/sgi-altix330/no-firmware", test_no_firmware);
    qtest_add_func("/sgi-altix330/two-processors", test_two_processors);
    qtest_add_func("/sgi-altix330/shub/revision", test_shub_revision);
    qtest_add_func("/sgi-altix330/shub/scratch2-identity",
                   test_scratch2_identity);
    qtest_add_func("/sgi-altix330/l1/identity", test_l1_identity);
    qtest_add_func("/sgi-altix330/pic/buses-are-empty",
                   test_pic_buses_are_empty);
    qtest_add_func("/sgi-altix330/nic/placement-and-pins",
                   test_nic_placement_and_pins);
    qtest_add_func("/sgi-altix330/nic/interrupt-inputs",
                   test_nic_interrupt_inputs);
    qtest_add_func("/sgi-altix330/nic/station-addresses",
                   test_nic_station_addresses);
    qtest_add_func("/sgi-altix330/sas/pci-config", test_sas_pci_config);
    qtest_add_func("/sgi-altix330/sas/memory-bar", test_sas_memory_bar);
    qtest_add_func("/sgi-altix330/sas/ready-at-power-up",
                   test_sas_ready_at_power_up);
    qtest_add_func("/sgi-altix330/sas/ioc-facts", test_sas_ioc_facts);
    qtest_add_func("/sgi-altix330/sas/port-facts", test_sas_port_facts);
    qtest_add_func("/sgi-altix330/sas/model-departures",
                   test_sas_model_departures);
    qtest_add_func("/sgi-altix330/sas/reply-frame-written-back",
                   test_sas_reply_frame_written_back);
    qtest_add_func("/sgi-altix330/sas/interrupt-reaches-pic",
                   test_sas_interrupt_reaches_pic);
    qtest_add_func("/sgi-altix330/sas/config-pages", test_sas_config_pages);
    qtest_add_func("/sgi-altix330/sas/interrupt-masked",
                   test_sas_interrupt_masked);
    qtest_add_func("/sgi-altix330/sas/nv-pages", test_sas_nv_pages);
    qtest_add_func("/sgi-altix330/sas/sge64", test_sas_sge64);
    qtest_add_func("/sgi-altix330/sas/io-bar", test_sas_io_bar);
    qtest_add_func("/sgi-altix330/sas/other-pages-forwarded",
                   test_sas_other_pages_forwarded);
    qtest_add_func("/sgi-altix330/sas/driver-batch", test_sas_driver_batch);
    qtest_add_func("/sgi-altix330/sas/page-writes-not-taken-over",
                   test_sas_page_writes_not_taken_over);
    qtest_add_func("/sgi-altix330/sas/post-before-init",
                   test_sas_post_before_init);
    qtest_add_func("/sgi-altix330/sas/scsi-drive", test_sas_scsi_drive);
    qtest_add_func("/sgi-altix330/numalink/ports-are-unplugged",
                   test_numalink_ports_are_unplugged);
    qtest_add_func("/sgi-altix330/numalink/port-configuration",
                   test_numalink_port_configuration);
    qtest_add_func("/sgi-altix330/shub/xio-link-up", test_xio_link_up);
    qtest_add_func("/sgi-altix330/identity-inputs", test_identity_inputs);
    qtest_add_func("/sgi-altix330/refusals", test_refusals);
    qtest_add_func("/sgi-altix330/reset-order", test_reset_order);
    qtest_add_func("/sgi-altix330/reset-clears-private-file-memory",
                   test_reset_clears_private_file_memory);
    qtest_add_func("/sgi-altix330/reset-clears-shared-file-memory",
                   test_reset_clears_shared_file_memory);
    ret = g_test_run();
    rmdir(directory);
    return ret;
}
