/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SiI680 tests: the controller the Altix 330 puts on PIC head 1, with
 * the -drive if=ide DVD-ROM as primary master, driven as the stock PROM does.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qemu/bswap.h"

#define PIC_WIDGET (0x800000000ULL + (15ULL << 24))
#define PIC_HEAD(head) (PIC_WIDGET + (head) * 0x800000ULL)
#define PIC_CFG(head, device) (PIC_HEAD(head) + 0x20000 + (device) * 0x1000)
/* Short window 0 decodes PCI I/O space from 0 once its device register is 0. */
#define PIC_SHORT_DEVICE0(head) (PIC_HEAD(head) + 0x200)
#define PIC_IO(head) (PIC_HEAD(head) + 0x200000)

#define IDE_HEAD 1
#define IDE_DEVICE 4
#define IDE_CFG PIC_CFG(IDE_HEAD, IDE_DEVICE)
#define SAS_CFG PIC_CFG(0, 1)

static const uint32_t bar_base[5] = { 0x1000, 0x1100, 0x1200, 0x1300, 0x1400 };
static const uint32_t bar_size[5] = { 8, 4, 8, 4, 16 };

/* Task file registers and status bits, as the PROM uses them. */
#define TF_DATA 0
#define TF_FEATURES 1
#define TF_LCYL 4
#define TF_HCYL 5
#define TF_DEVICE 6
#define TF_STATUS 7
#define TF_COMMAND 7
#define ST_ERR 0x01
#define ST_DRQ 0x08
#define ST_BSY 0x80
#define ST_READY 0x50
#define CMD_PACKET 0xa0

#define SECTORS 20
#define SECTOR_SIZE 2048

static char *tmp_dir;
static char *iso_path;

static QTestState *ide_start(const char *extra)
{
    return qtest_initf("-machine altix330 "
                       "-drive if=ide,id=cd0,format=raw,media=cdrom,"
                       "readonly=on,file=%s %s", iso_path, extra);
}

static uint32_t cfg_r(QTestState *qts, unsigned reg)
{
    return qtest_readl(qts, IDE_CFG + reg);
}

static void cfg_w(QTestState *qts, unsigned reg, uint32_t val)
{
    qtest_writel(qts, IDE_CFG + reg, val);
}

/* Give BARs 0 to 4 their bases and set the command register. */
static void ide_enable(QTestState *qts, uint16_t command)
{
    qtest_writeq(qts, PIC_SHORT_DEVICE0(IDE_HEAD), 0);
    for (unsigned i = 0; i < 5; i++) {
        cfg_w(qts, 0x10 + 4 * i, bar_base[i]);
    }
    cfg_w(qts, 4, command);
}

static uint64_t tf(unsigned reg)
{
    return PIC_IO(IDE_HEAD) + bar_base[0] + reg;
}

static uint8_t tf_r(QTestState *qts, unsigned reg)
{
    return qtest_readb(qts, tf(reg));
}

static void tf_w(QTestState *qts, unsigned reg, uint8_t val)
{
    qtest_writeb(qts, tf(reg), val);
}

/* The I/O address of register @reg of BAR @bar, as a task file or control. */
static uint64_t bar_reg(unsigned bar, unsigned reg)
{
    return PIC_IO(IDE_HEAD) + bar_base[bar] + reg;
}

/* Config 0xa1 and 0xb1 bit 3: the channel's interrupt line. */
static bool cfg_line(QTestState *qts, unsigned channel)
{
    return cfg_r(qts, 0xa0 + 0x10 * channel) & 0x800;
}

/* PCI status bit 3: the controller's INTA output. */
static bool pci_inta(QTestState *qts)
{
    return cfg_r(qts, 4) & 0x80000;
}

static uint8_t pic_status(QTestState *qts, unsigned head)
{
    return qtest_readq(qts, PIC_HEAD(head) + 0x100) & 0xff;
}

static void pic_clear(QTestState *qts)
{
    qtest_writeq(qts, PIC_HEAD(IDE_HEAD) + 0x110, 0xff);
}

/* TEST UNIT READY on the task file of @bar, stopped before any status read. */
static void tur(QTestState *qts, unsigned bar)
{
    qtest_writeb(qts, bar_reg(bar, TF_DEVICE), 0xa0);
    qtest_writeb(qts, bar_reg(bar, TF_COMMAND), CMD_PACKET);
    for (unsigned i = 0; i < 6; i++) {
        qtest_writew(qts, bar_reg(bar, TF_DATA), 0);
    }
}

/* Poll the status of task file BAR @bar until @mask equals @want. */
static uint8_t wait_status_on(QTestState *qts, unsigned bar, uint8_t mask,
                              uint8_t want)
{
    for (unsigned i = 0; i < 2000; i++) {
        uint8_t st = qtest_readb(qts, bar_reg(bar, TF_STATUS));

        if ((st & mask) == want) {
            return st;
        }
        qtest_clock_step(qts, 1000000);
    }
    g_assert_not_reached();
}

/* The same on the primary task file, as the PROM polls. */
static uint8_t wait_status(QTestState *qts, uint8_t mask, uint8_t want)
{
    return wait_status_on(qts, 0, mask, want);
}

/*
 * One ATAPI command in the PROM's order: device/head, features, byte count
 * limit, a stray device/head write, PACKET, the CDB as six words, then the
 * data in blocks sized by cylinder low and high. Returns the final status.
 */
static uint8_t atapi_limit(QTestState *qts, const uint8_t cdb[12],
                           uint8_t *buf, unsigned buflen, unsigned limit,
                           unsigned *got, unsigned *blocks)
{
    unsigned n = 0, nblocks = 0;

    wait_status(qts, ST_BSY | ST_DRQ, 0);
    tf_w(qts, TF_DEVICE, 0xa0);
    tf_w(qts, TF_FEATURES, 0);
    tf_w(qts, TF_LCYL, limit & 0xff);
    tf_w(qts, TF_HCYL, limit >> 8);
    tf_w(qts, TF_DEVICE, 0x0a);
    tf_w(qts, TF_COMMAND, CMD_PACKET);
    wait_status(qts, ST_BSY | ST_DRQ, ST_DRQ);
    for (unsigned i = 0; i < 12; i += 2) {
        qtest_writew(qts, tf(TF_DATA), lduw_le_p(cdb + i));
    }
    for (;;) {
        uint8_t st = wait_status(qts, ST_BSY, 0);
        unsigned count, off;

        if (!(st & ST_DRQ)) {
            break;
        }
        count = tf_r(qts, TF_LCYL) | tf_r(qts, TF_HCYL) << 8;
        g_assert_cmpuint(n + count, <=, buflen);
        nblocks++;
        for (off = 0; off < count; off += 2) {
            stw_le_p(buf + n + off, qtest_readw(qts, tf(TF_DATA)));
        }
        n += count;
    }
    if (got) {
        *got = n;
    }
    if (blocks) {
        *blocks = nblocks;
    }
    return tf_r(qts, TF_STATUS);
}

static uint8_t atapi(QTestState *qts, const uint8_t cdb[12], uint8_t *buf,
                     unsigned buflen, unsigned *got)
{
    return atapi_limit(qts, cdb, buf, buflen, 0xfffe, got, NULL);
}

static void test_identity(void)
{
    QTestState *qts = ide_start("");

    g_assert_cmphex(cfg_r(qts, 0), ==, 0x06801095);
    /* Revision 2, interface 0x85, class IDE. */
    g_assert_cmphex(cfg_r(qts, 8), ==, 0x01018502);
    /* One function, and INTA. */
    g_assert_cmphex((cfg_r(qts, 0xc) >> 16) & 0xff, ==, 0);
    g_assert_cmphex((cfg_r(qts, 0x3c) >> 8) & 0xff, ==, 1);
    g_assert_cmphex(cfg_r(qts, 0x2c), ==, 0x06801095);
    qtest_quit(qts);
}

static void test_bars(void)
{
    QTestState *qts = ide_start("");

    for (unsigned i = 0; i < 5; i++) {
        uint32_t mask;

        cfg_w(qts, 0x10 + 4 * i, 0xffffffff);
        mask = cfg_r(qts, 0x10 + 4 * i);
        cfg_w(qts, 0x10 + 4 * i, 0);
        g_assert_cmphex(mask & 3, ==, 1);
        g_assert_cmpuint(~(mask & ~3u) + 1, ==, bar_size[i]);
    }
    cfg_w(qts, 0x24, 0xffffffff);
    g_assert_cmphex(cfg_r(qts, 0x24), ==, 0);
    qtest_quit(qts);
}

/* The I/O BAR answers only once the command register enables I/O. */
static void test_bar0_gated_by_command(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 0);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, 0);
    cfg_w(qts, 4, 1);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, ST_READY);
    qtest_quit(qts);
}

/* The bus-master bytes with no model read 0 and keep nothing; it logs them. */
static void test_unmodelled_bars(void)
{
    static const unsigned stubs[] = { 1, 3, 9, 11 };
    g_autofree char *log = g_build_filename(tmp_dir, "unmodelled.log", NULL);
    g_autofree char *args = g_strdup_printf(
        "-d unimp -D %s -drive if=none,id=cd1,format=raw,media=cdrom,"
        "readonly=on,file=%s -device ide-cd,bus=ide.1,unit=0,drive=cd1",
        log, iso_path);
    g_autofree char *text = NULL;
    QTestState *qts = ide_start(args);

    ide_enable(qts, 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(stubs); i++) {
        qtest_writeb(qts, bar_reg(4, stubs[i]), 0xa5);
        g_assert_cmphex(qtest_readb(qts, bar_reg(4, stubs[i])), ==, 0);
    }
    /* BAR 1 reads the drive's status, BAR 2 keeps a written register. */
    g_assert_cmphex(qtest_readb(qts, bar_reg(1, 2)), ==, ST_READY);
    qtest_writeb(qts, bar_reg(2, TF_DEVICE), 0xa0);
    g_assert_cmphex(qtest_readb(qts, bar_reg(2, TF_DEVICE)), ==, 0xa0);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    for (unsigned i = 0; i < G_N_ELEMENTS(stubs); i++) {
        for (unsigned w = 0; w < 2; w++) {
            g_autofree char *want = g_strdup_printf(
                "sii680: %s of unmodelled BAR 4 offset 0x%x\n",
                w ? "write" : "read", stubs[i]);

            g_assert_nonnull(strstr(text, want));
        }
    }
    unlink(log);
}

/* Only 8-bit task file and 16-bit data accesses exist: others read ones. */
static void test_unsupported_widths(void)
{
    g_autofree char *log = g_build_filename(tmp_dir, "widths.log", NULL);
    g_autofree char *args = g_strdup_printf("-d unimp -D %s", log);
    g_autofree char *text = NULL;
    QTestState *qts = ide_start(args);

    ide_enable(qts, 1);
    g_assert_cmphex(qtest_readl(qts, tf(0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readw(qts, tf(2)), ==, 0xffff);
    g_assert_cmphex(qtest_readb(qts, tf(TF_DATA)), ==, 0xff);
    qtest_writel(qts, tf(0), 0x12345678);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, ST_READY);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "sii680: unsupported 4-byte read"));
    g_assert_nonnull(strstr(text, "sii680: unsupported 4-byte write"));
    unlink(log);
}

/* The PROM's device control writes land on device/head: unit 0 stays. */
static void test_stray_device_head_writes(void)
{
    static const uint8_t strays[] = { 0x0a, 0x06, 0x02 };
    QTestState *qts = ide_start("");

    ide_enable(qts, 1);
    for (unsigned i = 0; i < sizeof(strays); i++) {
        tf_w(qts, TF_DEVICE, strays[i]);
        /* Unit 1 has no drive: its status would read 0. */
        g_assert_cmphex(tf_r(qts, TF_STATUS), ==, ST_READY);
    }
    tf_w(qts, TF_DEVICE, 0xb0);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, 0);
    qtest_quit(qts);
}

static void test_inquiry(void)
{
    static const uint8_t cdb[12] = { 0x12, 0, 0, 0, 96, 0 };
    uint8_t buf[96];
    unsigned got;
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    g_assert_cmphex(atapi(qts, cdb, buf, sizeof(buf), &got) & ST_ERR, ==, 0);
    g_assert_cmpuint(got, >=, 36);
    /* Peripheral type 5, CD-ROM, qualifier 0. */
    g_assert_cmphex(buf[0], ==, 0x05);
    qtest_quit(qts);
}

static void test_unit_ready_and_sense(void)
{
    static const uint8_t tur[12] = { 0x00 };
    static const uint8_t sense_cdb[12] = { 0x03, 0, 0, 0, 18, 0 };
    uint8_t buf[18];
    unsigned got;
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    g_assert_cmphex(atapi(qts, tur, NULL, 0, &got) & ST_ERR, ==, 0);
    g_assert_cmpuint(got, ==, 0);
    g_assert_cmphex(atapi(qts, sense_cdb, buf, sizeof(buf), &got) & ST_ERR,
                    ==, 0);
    g_assert_cmpuint(got, >=, 8);
    /* Fixed format, current, and no sense key after a good command. */
    g_assert_cmphex(buf[0] & 0x7f, ==, 0x70);
    g_assert_cmphex(buf[2] & 0xf, ==, 0);
    qtest_quit(qts);
}

static void test_read_capacity(void)
{
    static const uint8_t cdb[12] = { 0x25 };
    uint8_t buf[8];
    unsigned got;
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    g_assert_cmphex(atapi(qts, cdb, buf, sizeof(buf), &got) & ST_ERR, ==, 0);
    g_assert_cmpuint(got, ==, 8);
    g_assert_cmpuint(ldl_be_p(buf), ==, SECTORS - 1);
    g_assert_cmpuint(ldl_be_p(buf + 4), ==, SECTOR_SIZE);
    qtest_quit(qts);
}

/* READ(10) of the volume descriptor sector, a block counted in 2048s. */
static void test_read10(void)
{
    uint8_t cdb[12] = { 0x28 };
    uint8_t buf[SECTOR_SIZE];
    unsigned got;
    QTestState *qts = ide_start("");

    stl_be_p(cdb + 2, 16);
    stw_be_p(cdb + 7, 1);
    ide_enable(qts, 7);
    g_assert_cmphex(atapi(qts, cdb, buf, sizeof(buf), &got) & ST_ERR, ==, 0);
    g_assert_cmpuint(got, ==, SECTOR_SIZE);
    g_assert_cmpmem(buf + 1, 5, "CD001", 5);

    stl_be_p(cdb + 2, 3);
    g_assert_cmphex(atapi(qts, cdb, buf, sizeof(buf), &got) & ST_ERR, ==, 0);
    g_assert_cmpuint(got, ==, SECTOR_SIZE);
    g_assert_cmphex(buf[0], ==, 3);
    g_assert_cmphex(buf[SECTOR_SIZE - 1], ==, 3);
    qtest_quit(qts);
}

/* The byte count of each block comes from cylinder low and high. */
static void test_byte_count_blocks(void)
{
    uint8_t cdb[12] = { 0x28 };
    uint8_t buf[SECTOR_SIZE];
    unsigned got, blocks;
    QTestState *qts = ide_start("");

    stl_be_p(cdb + 2, 5);
    stw_be_p(cdb + 7, 1);
    ide_enable(qts, 7);
    /* A 512-byte limit splits the 2048-byte sector into four blocks. */
    atapi_limit(qts, cdb, buf, sizeof(buf), 512, &got, &blocks);
    g_assert_cmpuint(got, ==, SECTOR_SIZE);
    g_assert_cmpuint(blocks, ==, 4);
    g_assert_cmphex(buf[0], ==, 5);
    g_assert_cmphex(buf[SECTOR_SIZE - 1], ==, 5);
    qtest_quit(qts);
}

/* A system reset clears the BARs and returns the drive to its signature. */
static void test_reset(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 1);
    tf_w(qts, TF_LCYL, 0x55);
    g_assert_cmphex(tf_r(qts, TF_LCYL), ==, 0x55);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(cfg_r(qts, 0x10), ==, 1);
    g_assert_cmphex(cfg_r(qts, 4) & 0xffff, ==, 0);
    ide_enable(qts, 1);
    /* The ATAPI signature is 0x14 and 0xeb. */
    g_assert_cmphex(tf_r(qts, TF_LCYL), ==, 0x14);
    g_assert_cmphex(tf_r(qts, TF_HCYL), ==, 0xeb);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, ST_READY);
    qtest_quit(qts);
}

/* Device 4 of head 1 answers; every other function is empty. */
static void test_placement(void)
{
    QTestState *qts = ide_start("");

    for (unsigned head = 0; head < 2; head++) {
        for (unsigned device = 1; device < 8; device++) {
            for (unsigned function = 0; function < 8; function++) {
                uint64_t cfg = PIC_CFG(head, device) + function * 0x100;
                uint32_t want = 0xffffffff;

                if (head == 0 && device == 1 && function == 0) {
                    want = 0x00501000;
                } else if (head == IDE_HEAD && device == IDE_DEVICE &&
                           function == 0) {
                    want = 0x06801095;
                }
                g_assert_cmphex(qtest_readl(qts, cfg), ==, want);
            }
        }
    }
    g_assert_cmphex(qtest_readl(qts, SAS_CFG), ==, 0x00501000);
    qtest_quit(qts);
}

/* With no -drive if=ide the controller exists and has no medium. */
static void test_no_drive_no_medium(void)
{
    QTestState *qts = qtest_init("-machine altix330");
    g_autofree char *tree = qtest_hmp(qts, "info qtree");

    g_assert_cmphex(cfg_r(qts, 0), ==, 0x06801095);
    g_assert_nonnull(strstr(tree, "dev: sii680"));
    g_assert_null(strstr(tree, "dev: ide-"));
    ide_enable(qts, 1);
    g_assert_cmphex(tf_r(qts, TF_STATUS), ==, 0);
    qtest_quit(qts);
}

/* The -drive if=ide medium is the ide-cd on the primary master. */
static void test_drive_is_primary_master(void)
{
    QTestState *qts = ide_start("");
    g_autofree char *tree = qtest_hmp(qts, "info qtree");
    const char *ctl = strstr(tree, "dev: sii680");
    const char *cd = strstr(tree, "dev: ide-cd");

    g_assert_nonnull(ctl);
    g_assert_nonnull(cd);
    g_assert_true(cd == g_strrstr(tree, "dev: ide-cd"));
    g_assert_nonnull(strstr(cd, "unit = 0"));
    g_assert_nonnull(strstr(ctl, "bus: ide.0"));
    qtest_quit(qts);
}

/* Completion raises INTA to PIC input 3 of head 1; a status read drops it. */
static void test_intx_completion_and_status_read(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    /* The pending bytes are read-only to the guest. */
    cfg_w(qts, 0xa0, 0xffffffff);
    cfg_w(qts, 0xb0, 0xffffffff);
    g_assert_false(cfg_line(qts, 0));
    g_assert_false(cfg_line(qts, 1));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0);

    tur(qts, 0);
    g_assert_true(cfg_line(qts, 0));
    g_assert_false(cfg_line(qts, 1));
    g_assert_true(pci_inta(qts));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0x08);
    tf_r(qts, TF_STATUS);
    g_assert_false(cfg_line(qts, 0));
    g_assert_false(pci_inta(qts));
    /* The PIC latches: a clear write re-latches if the line is still high. */
    pic_clear(qts);
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0);
    qtest_quit(qts);
}

/* Reset restores the data sheet's values, which a guest's writes replace. */
static void test_config_reset_values(void)
{
    static const struct { unsigned reg; uint32_t val; } resets[] = {
        { 0x80, 0x22 }, { 0x84, 0x22 }, { 0x88, 0 },
        { 0xa0, 0x65150000 }, { 0xb0, 0x65150000 },
        { 0xa4, 0x62dd62dd }, { 0xb4, 0x62dd62dd },
        { 0xa8, 0x43924392 }, { 0xb8, 0x43924392 },
        { 0xac, 0x40094009 }, { 0xbc, 0x40094009 },
    };
    QTestState *qts = ide_start("");

    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < ARRAY_SIZE(resets); i++) {
            g_assert_cmphex(cfg_r(qts, resets[i].reg), ==, resets[i].val);
            cfg_w(qts, resets[i].reg, 0x12345678);
        }
        qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    }
    qtest_quit(qts);
}

/* The driver's 0x72 reads back 0x62; bit 3 is the line, not a stored bit. */
static void test_irq_byte_stores_enables(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    for (unsigned channel = 0; channel < 2; channel++) {
        unsigned reg = 0xa1 + 0x10 * channel;

        qtest_writeb(qts, IDE_CFG + reg, 0x72);
        g_assert_cmphex(qtest_readb(qts, IDE_CFG + reg), ==, 0x62);
    }
    tur(qts, 0);
    g_assert_cmphex(qtest_readb(qts, IDE_CFG + 0xa1), ==, 0x6a);
    qtest_writeb(qts, IDE_CFG + 0xa1, 0);
    g_assert_cmphex(qtest_readb(qts, IDE_CFG + 0xa1), ==, 0x08);
    qtest_quit(qts);
}

/* Device control nIEN holds the line down, as the driver sets it. */
static void test_intx_nien(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    qtest_writeb(qts, bar_reg(1, 2), 0x0a);
    tur(qts, 0);
    g_assert_false(cfg_line(qts, 0));
    g_assert_false(pci_inta(qts));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0);
    qtest_writeb(qts, bar_reg(1, 2), 0x08);
    tur(qts, 0);
    g_assert_true(cfg_line(qts, 0));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0x08);
    qtest_quit(qts);
}

/* Alternate status is the status byte with no side effect. */
static void test_control_alternate_status(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    tur(qts, 0);
    g_assert_cmphex(qtest_readb(qts, bar_reg(1, 2)), ==, ST_READY);
    g_assert_true(cfg_line(qts, 0));
    /* Other widths and offsets read ones. */
    g_assert_cmphex(qtest_readw(qts, bar_reg(1, 2)), ==, 0xffff);
    g_assert_cmphex(qtest_readl(qts, bar_reg(1, 0)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readb(qts, bar_reg(1, 0)), ==, 0xff);
    g_assert_true(cfg_line(qts, 0));
    tf_r(qts, TF_STATUS);
    g_assert_false(cfg_line(qts, 0));
    qtest_quit(qts);
}

/* A drive on channel 1 raises its own byte and the same PIC input. */
static void test_intx_channel1(void)
{
    g_autofree char *args = g_strdup_printf(
        "-drive if=none,id=cd1,format=raw,media=cdrom,readonly=on,file=%s "
        "-device ide-cd,bus=ide.1,unit=0,drive=cd1", iso_path);
    QTestState *qts = ide_start(args);

    ide_enable(qts, 7);
    tur(qts, 2);
    g_assert_false(cfg_line(qts, 0));
    g_assert_true(cfg_line(qts, 1));
    g_assert_true(pci_inta(qts));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0x08);
    qtest_readb(qts, bar_reg(2, TF_STATUS));
    g_assert_false(cfg_line(qts, 1));
    g_assert_false(pci_inta(qts));
    /* nIEN in the second control block holds only channel 1 down. */
    qtest_writeb(qts, bar_reg(3, 2), 0x0a);
    tur(qts, 2);
    g_assert_false(cfg_line(qts, 1));
    tur(qts, 0);
    g_assert_true(cfg_line(qts, 0));
    qtest_quit(qts);
}

/* Head 1 has the PROM's INTx wiring: device 4's INTA reaches only input 3. */
static void test_head1_intx_wiring(void)
{
    QTestState *qts = ide_start("");
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                             "{'path': '/machine'}}");
    QList *props = qdict_get_qlist(reply, "return");
    QListEntry *e;
    unsigned gates = 0;

    g_assert_nonnull(props);
    QLIST_FOREACH_ENTRY(props, e) {
        const char *name = qdict_get_str(qobject_to(QDict, e->value), "name");

        gates += !!strstr(name, "intx-or");
    }
    /* Eight inputs on each head. */
    g_assert_cmpuint(gates, ==, 16);
    qobject_unref(reply);
    ide_enable(qts, 7);
    tur(qts, 0);
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0x08);
    g_assert_cmphex(pic_status(qts, 0), ==, 0);
    qtest_quit(qts);
}

/* A reset drops the line and the mirror, and nIEN returns to enabled. */
static void test_intx_reset(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    tur(qts, 0);
    g_assert_true(cfg_line(qts, 0));
    qtest_writeb(qts, bar_reg(1, 2), 0x0a);
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_false(cfg_line(qts, 0));
    g_assert_false(pci_inta(qts));
    pic_clear(qts);
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0);
    ide_enable(qts, 7);
    tur(qts, 0);
    g_assert_true(cfg_line(qts, 0));
    g_assert_cmphex(pic_status(qts, IDE_HEAD), ==, 0x08);
    qtest_quit(qts);
}

/* BAR 4: command at 0, status at 2, PRD table at 4, channel 1 at +8. */
static uint8_t bm_r(QTestState *qts, unsigned off)
{
    return qtest_readb(qts, bar_reg(4, off));
}

static void bm_w(QTestState *qts, unsigned off, uint8_t val)
{
    qtest_writeb(qts, bar_reg(4, off), val);
}

/* Each channel's registers keep their defined bits and reset to 0. */
static void test_bmdma_registers(void)
{
    QTestState *qts = ide_start("");

    ide_enable(qts, 7);
    for (unsigned ch = 0; ch < 2; ch++) {
        unsigned base = 8 * ch;

        g_assert_cmphex(qtest_readl(qts, bar_reg(4, base)), ==, 0);
        bm_w(qts, base, 0xfe);
        g_assert_cmphex(bm_r(qts, base), ==, 0x08);
        bm_w(qts, base + 2, 0xff);
        g_assert_cmphex(bm_r(qts, base + 2), ==, 0x60);
        /* A 32-bit read is command, software byte, status, a zero byte. */
        g_assert_cmphex(qtest_readl(qts, bar_reg(4, base)), ==, 0x00600008);
        qtest_writel(qts, bar_reg(4, base + 4), 0x40001003);
        g_assert_cmphex(qtest_readl(qts, bar_reg(4, base + 4)), ==, 0x40001000);
    }
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    ide_enable(qts, 7);
    for (unsigned off = 0; off < 16; off += 4) {
        g_assert_cmphex(qtest_readl(qts, bar_reg(4, off)), ==, 0);
    }
    qtest_quit(qts);
}

/* With no DMA running, status bit 2 is a channel's interrupt line. */
static void test_bmdma_pio_status_follows_line(void)
{
    g_autofree char *args = g_strdup_printf(
        "-drive if=none,id=cd1,format=raw,media=cdrom,readonly=on,file=%s "
        "-device ide-cd,bus=ide.1,unit=0,drive=cd1", iso_path);
    QTestState *qts = ide_start(args);

    ide_enable(qts, 7);
    tur(qts, 0);
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 4);
    g_assert_cmphex(bm_r(qts, 0xa) & 4, ==, 0);
    tf_r(qts, TF_STATUS);
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 0);
    tur(qts, 2);
    g_assert_cmphex(bm_r(qts, 0xa) & 4, ==, 4);
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 0);
    qtest_quit(qts);
}

#define PRD_PCI 0x40001000
#define BUF_PCI 0x40002000
#define PRD_NODE 0x300000
#define BUF_NODE 0x301000

/* READ(10) of one sector by DMA on channel @ch, through a one-entry PRD. */
static void dma_read_sector(QTestState *qts, unsigned ch, unsigned lba)
{
    uint8_t cdb[12] = { 0x28 };
    uint32_t prd[2] = { cpu_to_le32(BUF_PCI),
                        cpu_to_le32(0x80000000 | SECTOR_SIZE) };
    unsigned bar = 2 * ch, bm = 8 * ch;
    int64_t deadline;

    stl_be_p(cdb + 2, lba);
    stw_be_p(cdb + 7, 1);
    ide_enable(qts, 7);
    /* Head 1's table entries 1 and 2 map the PRD table and the buffer. */
    qtest_writeq(qts, 0x8000000000ULL + 0x1c00118ULL, 0xff01);
    qtest_writeq(qts, PIC_HEAD(IDE_HEAD) + 0x20, 15);
    qtest_writeq(qts, PIC_HEAD(IDE_HEAD) + 0x10000 + 8, PRD_NODE | 1);
    qtest_writeq(qts, PIC_HEAD(IDE_HEAD) + 0x10000 + 16, BUF_NODE | 1);
    qtest_memwrite(qts, PRD_NODE, prd, sizeof(prd));
    qtest_memset(qts, BUF_NODE, 0xee, SECTOR_SIZE);
    qtest_writel(qts, bar_reg(4, bm + 4), PRD_PCI);
    bm_w(qts, bm, 0x08);
    wait_status_on(qts, bar, ST_BSY | ST_DRQ, 0);
    qtest_writeb(qts, bar_reg(bar, TF_FEATURES), 1);
    qtest_writeb(qts, bar_reg(bar, TF_COMMAND), CMD_PACKET);
    wait_status_on(qts, bar, ST_BSY | ST_DRQ, ST_DRQ);
    for (unsigned i = 0; i < 12; i += 2) {
        qtest_writew(qts, bar_reg(bar, TF_DATA), lduw_le_p(cdb + i));
    }
    bm_w(qts, bm, 0x09);
    /* Stepping virtual time does not complete the host's asynchronous read. */
    deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    while ((bm_r(qts, bm + 2) & 7) == 1 && g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(bm_r(qts, bm + 2) & 7, ==, 4);
}

/* The sector lands where the PRD says; status shows done, no error. */
static void check_dma_read(unsigned ch)
{
    /* Delay the second channel's read on the host, not the guest clock. */
    g_autofree char *args = g_strdup_printf(
        "-blockdev file,node-name=src,filename=%s,read-only=on "
        "-blockdev blkdebug,node-name=cd1,image=src,read-only=on,"
        "inject-error.0.event=none,inject-error.0.iotype=read,"
        "inject-error.0.errno=0,inject-error.0.delay-ns=1000000000 "
        "-device ide-cd,bus=ide.1,unit=0,drive=cd1", iso_path);
    uint8_t buf[SECTOR_SIZE];
    QTestState *qts = ide_start(ch ? args : "");

    dma_read_sector(qts, ch, 7 + ch);
    g_assert_cmphex(bm_r(qts, 8 * (1 - ch) + 2) & 7, ==, 0);
    qtest_memread(qts, BUF_NODE, buf, sizeof(buf));
    g_assert_cmphex(buf[0], ==, 7 + ch);
    g_assert_cmphex(buf[SECTOR_SIZE - 1], ==, 7 + ch);
    qtest_quit(qts);
}

static void test_bmdma_dma_read(void)
{
    check_dma_read(0);
}

static void test_bmdma_dma_read_channel1(void)
{
    check_dma_read(1);
}

/* During DMA the bit outlasts the line, until software writes 1 to it. */
static void test_bmdma_dma_status_sticky(void)
{
    QTestState *qts = ide_start("");

    dma_read_sector(qts, 0, 7);
    /* The chip would Target-Abort this read while command bit 0 is set. */
    tf_r(qts, TF_STATUS);
    g_assert_false(cfg_line(qts, 0));
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 4);
    bm_w(qts, 2, 0x04);
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 0);
    qtest_quit(qts);
}

/* Clearing command bit 0 returns status bit 2 to the interrupt line. */
static void test_bmdma_stop_returns_to_line(void)
{
    QTestState *qts = ide_start("");

    dma_read_sector(qts, 0, 7);
    bm_w(qts, 0, 0x08);
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 4);
    tf_r(qts, TF_STATUS);
    g_assert_false(cfg_line(qts, 0));
    g_assert_cmphex(bm_r(qts, 2) & 4, ==, 0);
    qtest_quit(qts);
}

static void make_iso(void)
{
    g_autofree uint8_t *data = g_malloc0(SECTORS * SECTOR_SIZE);
    FILE *f;

    for (unsigned s = 0; s < SECTORS; s++) {
        memset(data + s * SECTOR_SIZE, s, SECTOR_SIZE);
    }
    data[16 * SECTOR_SIZE] = 1;
    memcpy(data + 16 * SECTOR_SIZE + 1, "CD001", 5);
    iso_path = g_build_filename(tmp_dir, "medium.iso", NULL);
    f = fopen(iso_path, "wb");
    g_assert_nonnull(f);
    g_assert_cmpuint(fwrite(data, SECTOR_SIZE, SECTORS, f), ==, SECTORS);
    fclose(f);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-altix330-sii680-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    make_iso();

    qtest_add_func("/sgi-altix330-sii680/identity", test_identity);
    qtest_add_func("/sgi-altix330-sii680/bars", test_bars);
    qtest_add_func("/sgi-altix330-sii680/bar0-gated",
                   test_bar0_gated_by_command);
    qtest_add_func("/sgi-altix330-sii680/unmodelled-bars",
                   test_unmodelled_bars);
    qtest_add_func("/sgi-altix330-sii680/unsupported-widths",
                   test_unsupported_widths);
    qtest_add_func("/sgi-altix330-sii680/stray-device-head",
                   test_stray_device_head_writes);
    qtest_add_func("/sgi-altix330-sii680/atapi/inquiry", test_inquiry);
    qtest_add_func("/sgi-altix330-sii680/atapi/unit-ready-and-sense",
                   test_unit_ready_and_sense);
    qtest_add_func("/sgi-altix330-sii680/atapi/read-capacity",
                   test_read_capacity);
    qtest_add_func("/sgi-altix330-sii680/atapi/read10", test_read10);
    qtest_add_func("/sgi-altix330-sii680/atapi/byte-count-blocks",
                   test_byte_count_blocks);
    qtest_add_func("/sgi-altix330-sii680/reset", test_reset);
    qtest_add_func("/sgi-altix330-sii680/placement", test_placement);
    qtest_add_func("/sgi-altix330-sii680/no-drive-no-medium",
                   test_no_drive_no_medium);
    qtest_add_func("/sgi-altix330-sii680/drive-is-primary-master",
                   test_drive_is_primary_master);
    qtest_add_func("/sgi-altix330-sii680/intx/completion-and-status-read",
                   test_intx_completion_and_status_read);
    qtest_add_func("/sgi-altix330-sii680/config/irq-byte-stores-enables",
                   test_irq_byte_stores_enables);
    qtest_add_func("/sgi-altix330-sii680/config/reset-values",
                   test_config_reset_values);
    qtest_add_func("/sgi-altix330-sii680/intx/nien", test_intx_nien);
    qtest_add_func("/sgi-altix330-sii680/control/alternate-status",
                   test_control_alternate_status);
    qtest_add_func("/sgi-altix330-sii680/intx/channel-1", test_intx_channel1);
    qtest_add_func("/sgi-altix330-sii680/intx/head-wiring",
                   test_head1_intx_wiring);
    qtest_add_func("/sgi-altix330-sii680/intx/reset", test_intx_reset);
    qtest_add_func("/sgi-altix330-sii680/bmdma/registers",
                   test_bmdma_registers);
    qtest_add_func("/sgi-altix330-sii680/bmdma/pio-status-follows-line",
                   test_bmdma_pio_status_follows_line);
    qtest_add_func("/sgi-altix330-sii680/bmdma/dma-read", test_bmdma_dma_read);
    qtest_add_func("/sgi-altix330-sii680/bmdma/dma-read-channel1",
                   test_bmdma_dma_read_channel1);
    qtest_add_func("/sgi-altix330-sii680/bmdma/dma-status-sticky",
                   test_bmdma_dma_status_sticky);
    qtest_add_func("/sgi-altix330-sii680/bmdma/stop-returns-to-line",
                   test_bmdma_stop_returns_to_line);
    ret = g_test_run();
    unlink(iso_path);
    rmdir(tmp_dir);
    return ret;
}
