/* SPDX-License-Identifier: BSD-3-Clause */
/* The Indigo's WD33C93 and the HPC1's SCSI channel on a stand-in PROM. */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-hpc1-regs.h"
#include "sgi-migrate.h"

#define HPC1        UINT64_C(0x1fb80000)
#define MC_MEMCFG0  UINT64_C(0x1fa000c4)
#define RAM_BASE    UINT64_C(0x08000000)
#define PROM_SIZE   524288
#define PORT_ADDR   (HPC1 + 0x122)
#define PORT_DATA   (HPC1 + 0x126)
#define INT2_STATUS (HPC1 + 0x1c3)
#define SCSI_BIT    0x04
#define DISK_ID     1
#define CD_ID       4
#define DISK_BYTES  (1024 * 1024)
#define DESCRIPTORS (RAM_BASE + 0x1000)
#define BUFFER      (RAM_BASE + 0x10000)

enum {
    R_OWN_ID = 0, R_CONTROL, R_TIMEOUT, R_CDB, R_LUN = 0x0f, R_PHASE = 0x10,
    R_SYNC, R_COUNT, R_DEST = 0x15, R_SOURCE, R_STATUS, R_COMMAND, R_DATA,
    R_QUEUE_TAG,
};
#define AUX_INT 0x80
#define AUX_LCI 0x40
#define AUX_BSY 0x20
#define AUX_DBR 0x01

static char *tmpdir;
static char *disk_path;
static char *cd_path;
static char *log_path;

static char *write_spin_prom(void)
{
    static const uint32_t spin[] = { 0x1000ffff, 0x00000000 };
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = g_build_filename(tmpdir, "spin.bin", NULL);

    stl_be_p(image, spin[0]);
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    return path;
}

static QTestState *start(const char *extra)
{
    g_autofree char *prom = write_spin_prom();
    QTestState *qts = qtest_initf(
        "-M indigo -bios %s -S -d guest_errors -D %s "
        "-drive if=none,id=d0,file=%s,format=raw "
        "-device scsi-hd,bus=scsi.0,scsi-id=%d,drive=d0 "
        "-drive if=none,id=c0,file=%s,format=raw,readonly=on "
        "-device scsi-cd,bus=scsi.0,scsi-id=%d,drive=c0,"
        "logical_block_size=512,physical_block_size=512 %s",
        prom, log_path, disk_path, DISK_ID, cd_path, CD_ID, extra);

    /* One 128 MiB bank at RAM_BASE, as the PROM programs it. */
    qtest_writel(qts, MC_MEMCFG0, 0x3f200000);
    return qts;
}

static void setreg(QTestState *q, int reg, int val)
{
    qtest_writeb(q, PORT_ADDR, reg);
    qtest_writeb(q, PORT_DATA, val);
}

static uint8_t getreg(QTestState *q, int reg)
{
    qtest_writeb(q, PORT_ADDR, reg);
    return qtest_readb(q, PORT_DATA);
}

static uint8_t aux(QTestState *q)
{
    return qtest_readb(q, PORT_ADDR);
}

static bool scsi_line(QTestState *q)
{
    return qtest_readb(q, INT2_STATUS) & SCSI_BIT;
}

/* Wait for the interrupt (a disk read finishes in the main loop). */
static uint8_t wait_int(QTestState *q)
{
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    while (!(aux(q) & AUX_INT) && g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(aux(q) & AUX_INT, ==, AUX_INT);
    g_assert_true(scsi_line(q));
    return getreg(q, R_STATUS);
}

static void command(QTestState *q, int cmd)
{
    setreg(q, R_COMMAND, cmd);
}

/* The sequence the PROM and the IRIX driver run, with advanced features. */
static void reset_chip(QTestState *q, uint8_t own_id)
{
    setreg(q, R_OWN_ID, own_id);
    command(q, 0);
    wait_int(q);
}

static void init_chip(QTestState *q)
{
    reset_chip(q, 0xa8);
    setreg(q, R_SOURCE, 0x80);
    setreg(q, R_CONTROL, 0x2d);
    setreg(q, R_TIMEOUT, 0x40);
}

static void set_count(QTestState *q, uint32_t n)
{
    qtest_writeb(q, PORT_ADDR, R_COUNT);
    qtest_writeb(q, PORT_DATA, n >> 16);
    qtest_writeb(q, PORT_DATA, n >> 8);
    qtest_writeb(q, PORT_DATA, n);
}

static void load_cdb(QTestState *q, const uint8_t *cdb, int len)
{
    qtest_writeb(q, PORT_ADDR, R_CDB);
    for (int i = 0; i < len; i++) {
        qtest_writeb(q, PORT_DATA, cdb[i]);
    }
}

static void desc(QTestState *q, uint64_t at, uint32_t count, uint32_t buf,
                 bool last, uint32_t next)
{
    qtest_writel(q, at, count);
    qtest_writel(q, at + 4, buf | (last ? 0x80000000u : 0));
    qtest_writel(q, at + 8, next);
}

/* Chain @len bytes at @buf in @piece pieces, @stride apart; start the DMA. */
static void arm(QTestState *q, uint32_t buf, uint32_t len, uint32_t piece,
                uint32_t stride, bool to_memory)
{
    uint32_t first = DESCRIPTORS;
    uint32_t n = (len + piece - 1) / piece;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = first + i * stride;
        uint32_t cnt = MIN(piece, len - i * piece);

        desc(q, at, cnt, buf + i * piece, i == n - 1, at + stride);
    }
    qtest_writel(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, first);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET,
                 to_memory ? 0x90 : 0x80);
}

/* Select-and-Transfer a CDB, the data going the way @in says. */
static void sat(QTestState *q, int target, const uint8_t *cdb, int cdblen,
                uint32_t count, bool in)
{
    setreg(q, R_LUN, 0);
    set_count(q, count);
    setreg(q, R_DEST, target | (in ? 0x40 : 0));
    load_cdb(q, cdb, cdblen);
    setreg(q, R_PHASE, 0);
    command(q, 0x08);
}

/* A whole command with its data in memory at BUFFER; returns the status. */
static uint8_t run(QTestState *q, int target, const uint8_t *cdb, int cdblen,
                   uint32_t count, bool in, uint32_t piece, uint32_t stride)
{
    if (count) {
        arm(q, BUFFER, count, piece, stride, in);
    }
    sat(q, target, cdb, cdblen, count, in);
    return wait_int(q);
}

/* Take the unit attentions a reset leaves on the disk and the CD-ROM. */
static void settle(QTestState *q)
{
    const uint8_t sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    const uint8_t tur[6] = { 0 };

    for (int id = DISK_ID; id <= CD_ID; id += CD_ID - DISK_ID) {
        int tries = 0;

        while (run(q, id, tur, 6, 0, false, 0, 0) == 0x16 &&
               getreg(q, R_LUN) && tries++ < 4) {
            run(q, id, sense, 6, 18, true, 18, 16);
        }
        g_assert_cmpint(tries, <, 4);
    }
}

static void expect_good(QTestState *q, uint8_t status)
{
    g_assert_cmphex(status, ==, 0x16);
    g_assert_cmphex(getreg(q, R_LUN), ==, 0);
    g_assert_cmphex(getreg(q, R_PHASE), ==, 0x60);
    g_assert_cmphex(aux(q) & AUX_INT, ==, 0);
}

static void test_reset(void)
{
    QTestState *q = start("");

    /* Machine reset leaves the interrupt up with status zero. */
    g_assert_cmphex(aux(q), ==, AUX_INT);
    getreg(q, R_STATUS);
    g_assert_cmphex(aux(q), ==, 0);
    setreg(q, R_OWN_ID, 0xa8);
    setreg(q, R_CONTROL, 0x2d);
    setreg(q, R_TIMEOUT, 0x40);
    command(q, 0);
    /* The interrupt is up at once, and the first status read is 0x01. */
    g_assert_cmphex(aux(q), ==, AUX_INT);
    g_assert_true(scsi_line(q));
    g_assert_cmphex(getreg(q, R_STATUS), ==, 0x01);
    g_assert_cmphex(aux(q), ==, 0);
    g_assert_false(scsi_line(q));
    /* The own ID register is kept; the ones from control up are cleared. */
    g_assert_cmphex(getreg(q, R_OWN_ID), ==, 0xa8);
    g_assert_cmphex(getreg(q, R_CONTROL), ==, 0);
    g_assert_cmphex(getreg(q, R_TIMEOUT), ==, 0);
    /* With own ID bit 5 set the Reset leaves the A part's revision, 9. */
    g_assert_cmphex(getreg(q, R_CDB), ==, 9);
    /* Without the advanced features bit the status is zero. */
    reset_chip(q, 0x80);
    g_assert_cmphex(getreg(q, R_STATUS), ==, 0x00);
    g_assert_cmphex(getreg(q, R_CDB), ==, 0);
    qtest_quit(q);
}

static void test_registers(void)
{
    QTestState *q = start("");
    uint8_t bytes[3] = { 0x11, 0x22, 0x33 };

    init_chip(q);
    getreg(q, R_STATUS);
    /* The presence test: write 0 to 7 into own ID and read each back. */
    for (int n = 0; n < 8; n++) {
        setreg(q, R_OWN_ID, n);
        g_assert_cmphex(getreg(q, R_OWN_ID), ==, n);
    }
    /* The index moves on after each access. */
    qtest_writeb(q, PORT_ADDR, R_CDB);
    for (int i = 0; i < 3; i++) {
        qtest_writeb(q, PORT_DATA, bytes[i]);
    }
    qtest_writeb(q, PORT_ADDR, R_CDB);
    for (int i = 0; i < 3; i++) {
        g_assert_cmphex(qtest_readb(q, PORT_DATA), ==, bytes[i]);
    }
    /* A register that does not exist on an A part reads all ones. */
    g_assert_cmphex(getreg(q, R_QUEUE_TAG), ==, 0xff);
    setreg(q, R_QUEUE_TAG, 0x55);
    g_assert_cmphex(getreg(q, R_QUEUE_TAG), ==, 0xff);
    g_assert_cmphex(getreg(q, 0x1d), ==, 0xff);
    qtest_quit(q);
}

static void test_last_command_ignored(void)
{
    QTestState *q = start("");

    init_chip(q);
    command(q, 0);
    g_assert_cmphex(aux(q), ==, AUX_INT);
    /* A command with the interrupt up is ignored and says so. */
    command(q, 0x04);
    g_assert_cmphex(aux(q), ==, AUX_INT | AUX_LCI);
    g_assert_cmphex(getreg(q, R_STATUS), ==, 0x01);
    setreg(q, R_TIMEOUT, 0x40);
    command(q, 0x06);
    g_assert_cmphex(aux(q) & AUX_LCI, ==, 0);
    g_assert_cmphex(wait_int(q), ==, 0x42);
    qtest_quit(q);
}

static void test_inquiry_and_data(void)
{
    QTestState *q = start("");
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    const uint8_t tur[6] = { 0 };
    const uint8_t capacity[10] = { 0x25 };
    uint8_t buf[36];
    uint8_t cap[8];

    init_chip(q);
    /* A reset leaves a unit attention: CHECK CONDITION until it is read. */
    g_assert_cmphex(run(q, DISK_ID, tur, 6, 0, false, 0, 0), ==, 0x16);
    g_assert_cmphex(getreg(q, R_LUN), ==, 2);
    settle(q);
    expect_good(q, run(q, DISK_ID, tur, 6, 0, false, 0, 0));
    /* The channel finishes by itself when its chain ends. */
    qtest_memset(q, BUFFER, 0xee, 36);
    expect_good(q, run(q, DISK_ID, inquiry, 6, 36, true, 36, 16));
    g_assert_cmphex(getreg(q, R_COUNT + 2), ==, 0);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CTRL_OFFSET) & 0x80, ==, 0);
    qtest_memread(q, BUFFER, buf, sizeof(buf));
    g_assert_cmphex(buf[0], ==, 0);
    g_assert_cmpint(memcmp(buf + 8, "QEMU", 4), ==, 0);
    /* The CD-ROM is type 5. */
    expect_good(q, run(q, CD_ID, inquiry, 6, 36, true, 36, 16));
    qtest_memread(q, BUFFER, buf, sizeof(buf));
    g_assert_cmphex(buf[0], ==, 5);
    /* READ CAPACITY: the last block and the 512-byte length. */
    expect_good(q, run(q, DISK_ID, capacity, 10, 8, true, 8, 12));
    qtest_memread(q, BUFFER, cap, sizeof(cap));
    g_assert_cmphex(ldl_be_p(cap), ==, DISK_BYTES / 512 - 1);
    g_assert_cmphex(ldl_be_p(cap + 4), ==, 512);
    qtest_quit(q);
}

/* Write a pattern with one chain and read it back with another. */
static void check_roundtrip(uint32_t stride, uint32_t piece)
{
    QTestState *q = start("");
    const uint8_t write10[10] = { 0x2a, 0, 0, 0, 0, 8, 0, 0, 4, 0 };
    const uint8_t read10[10] = { 0x28, 0, 0, 0, 0, 8, 0, 0, 4, 0 };
    const uint8_t read6[6] = { 0x08, 0, 0, 8, 4, 0 };
    g_autofree uint8_t *pattern = g_malloc(2048);
    g_autofree uint8_t *back = g_malloc(2048);
    g_autofree char *file = NULL;
    gsize len;

    for (int i = 0; i < 2048; i++) {
        pattern[i] = i * 7 + stride;
    }
    init_chip(q);
    settle(q);
    qtest_memwrite(q, BUFFER, pattern, 2048);
    expect_good(q, run(q, DISK_ID, write10, 10, 2048, false, piece, stride));
    g_assert_true(g_file_get_contents(disk_path, &file, &len, NULL));
    g_assert_cmpint(memcmp(file + 8 * 512, pattern, 2048), ==, 0);
    qtest_memset(q, BUFFER, 0, 2048);
    expect_good(q, run(q, DISK_ID, read10, 10, 2048, true, 1000, stride));
    qtest_memread(q, BUFFER, back, 2048);
    g_assert_cmpint(memcmp(back, pattern, 2048), ==, 0);
    qtest_memset(q, BUFFER, 0, 2048);
    expect_good(q, run(q, DISK_ID, read6, 6, 2048, true, 512, stride));
    qtest_memread(q, BUFFER, back, 2048);
    g_assert_cmpint(memcmp(back, pattern, 2048), ==, 0);
    /* The channel stopped at the end of the last chain. */
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CTRL_OFFSET) & 0x80, ==, 0);
    qtest_quit(q);
}

static void test_dma_strides(void)
{
    check_roundtrip(12, 700);
    check_roundtrip(16, 512);
}

static void test_short_transfer(void)
{
    QTestState *q = start("");
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    uint8_t status;

    init_chip(q);
    settle(q);
    /* Asking for more than the target has ends at the status phase. */
    arm(q, BUFFER, 255, 255, 16, true);
    sat(q, DISK_ID, inquiry, 6, 255, true);
    status = wait_int(q);
    g_assert_cmphex(status, ==, 0x4b);
    g_assert_cmphex(getreg(q, R_COUNT + 2), ==, 255 - 36);
    g_assert_cmphex(getreg(q, R_PHASE), ==, 0x36);
    /* The driver resumes after the data phase. */
    setreg(q, R_PHASE, 0x46);
    command(q, 0x08);
    expect_good(q, wait_int(q));
    qtest_quit(q);
}

static void test_absent_and_abort(void)
{
    QTestState *q = start("");
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };

    init_chip(q);
    sat(q, 3, inquiry, 6, 0, false);
    g_assert_cmphex(wait_int(q), ==, 0x42);
    g_assert_cmphex(getreg(q, R_PHASE), ==, 0);
    /* With no timeout nothing happens until the driver gives up. */
    setreg(q, R_TIMEOUT, 0);
    sat(q, 3, inquiry, 6, 0, false);
    g_assert_cmphex(aux(q), ==, AUX_BSY);
    command(q, 0x01);
    g_assert_cmphex(wait_int(q), ==, 0x22);
    /* A transfer stalled for want of DMA ends in an abort. */
    arm(q, BUFFER, 36, 36, 16, true);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0x02);
    sat(q, DISK_ID, inquiry, 6, 36, true);
    g_assert_cmphex(aux(q) & AUX_INT, ==, 0);
    command(q, 0x01);
    g_assert_cmphex(wait_int(q), ==, 0x29);
    command(q, 0x04);
    /* The channel armed again runs a fresh command. */
    expect_good(q, run(q, DISK_ID, inquiry, 6, 36, true, 36, 16));
    qtest_quit(q);
}

static void test_stalled_then_started(void)
{
    QTestState *q = start("");
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };

    init_chip(q);
    settle(q);
    /* The chip arrives first; starting the channel releases the data. */
    sat(q, DISK_ID, inquiry, 6, 36, true);
    g_assert_cmphex(aux(q) & AUX_INT, ==, 0);
    arm(q, BUFFER, 36, 36, 16, true);
    expect_good(q, wait_int(q));
    g_assert_cmphex(qtest_readb(q, BUFFER + 8), ==, 'Q');
    qtest_quit(q);
}

/* A descriptor that points at itself, empty, must not hang the main loop. */
static void test_self_chain(void)
{
    QTestState *q = start("");
    g_autofree char *log = NULL;
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };

    init_chip(q);
    settle(q);
    desc(q, DESCRIPTORS, 0, BUFFER, false, DESCRIPTORS);
    qtest_writel(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, DESCRIPTORS);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0x90);
    alarm(30);
    sat(q, DISK_ID, inquiry, 6, 36, true);
    alarm(0);
    /* The channel stopped and was logged; the chip waits for it. */
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CTRL_OFFSET) & 0x80, ==, 0);
    g_assert_cmphex(aux(q) & AUX_INT, ==, 0);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "SCSI DMA: descriptor chain with no data"));
    /* A good chain started afterwards finishes the command. */
    arm(q, BUFFER, 36, 36, 16, true);
    expect_good(q, wait_int(q));
    g_assert_cmphex(qtest_readb(q, BUFFER + 8), ==, 'Q');
    qtest_quit(q);
}

static void test_programmed_transfer(void)
{
    QTestState *q = start("");
    const uint8_t tur[6] = { 0 };

    init_chip(q);
    settle(q);
    setreg(q, R_DEST, DISK_ID);
    setreg(q, R_LUN, 0);
    command(q, 0x06);
    /* Selected, then the target asks for a message out once it is read. */
    g_assert_cmphex(wait_int(q), ==, 0x11);
    g_assert_cmphex(wait_int(q), ==, 0x8e);
    /* The Identify message through the data register. */
    set_count(q, 1);
    command(q, 0x20);
    g_assert_cmphex(aux(q) & (AUX_BSY | AUX_DBR), ==, AUX_BSY | AUX_DBR);
    qtest_writeb(q, PORT_ADDR, R_DATA);
    qtest_writeb(q, PORT_DATA, 0xc0);
    g_assert_cmphex(wait_int(q), ==, 0x1a);
    /* The CDB, then the status phase. */
    set_count(q, 6);
    command(q, 0x20);
    qtest_writeb(q, PORT_ADDR, R_DATA);
    for (int i = 0; i < 6; i++) {
        g_assert_cmphex(aux(q) & AUX_DBR, ==, AUX_DBR);
        qtest_writeb(q, PORT_DATA, tur[i]);
    }
    g_assert_cmphex(wait_int(q), ==, 0x1b);
    set_count(q, 1);
    command(q, 0x20);
    qtest_writeb(q, PORT_ADDR, R_DATA);
    g_assert_cmphex(qtest_readb(q, PORT_DATA), ==, 0);
    g_assert_cmphex(wait_int(q), ==, 0x1f);
    /* The message in pauses with ACK asserted until it is negated. */
    command(q, 0xa0);
    qtest_writeb(q, PORT_ADDR, R_DATA);
    g_assert_cmphex(qtest_readb(q, PORT_DATA), ==, 0);
    g_assert_cmphex(wait_int(q), ==, 0x20);
    command(q, 0x03);
    g_assert_cmphex(wait_int(q), ==, 0x85);
    qtest_quit(q);
}

static void test_channel_registers(void)
{
    QTestState *q = start("");
    const uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    g_autofree char *log = NULL;

    init_chip(q);
    qtest_writel(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, 0x08001230);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET), ==,
                    0x08001230);
    qtest_writel(q, HPC1 + HPC1_SCSI_CBP_OFFSET, 0xf8001234);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CBP_OFFSET), ==,
                    0x08001234);
    /* A chain loads its first descriptor and shows it being moved. */
    desc(q, DESCRIPTORS, 40, BUFFER, true, 0);
    qtest_writel(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, DESCRIPTORS);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0x90);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CTRL_OFFSET), ==, 0x90);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_BC_OFFSET), ==, 40);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CBP_OFFSET), ==, BUFFER);
    /* A read-modify-write that adds flush stops it and does not stick. */
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0x92);
    g_assert_cmphex(qtest_readl(q, HPC1 + HPC1_SCSI_CTRL_OFFSET), ==, 0x10);
    /* A transfer in the other direction is refused and logged. */
    qtest_writel(q, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, DESCRIPTORS);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0x80);
    sat(q, DISK_ID, inquiry, 6, 36, true);
    g_assert_cmphex(aux(q) & AUX_INT, ==, 0);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "SCSI DMA: the chip's direction"));
    command(q, 0x01);
    wait_int(q);
    /* A pulse of the reset bit resets the chip: own ID gone, interrupt up. */
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 1);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0);
    g_assert_cmphex(aux(q), ==, AUX_INT);
    g_assert_cmphex(getreg(q, R_OWN_ID), ==, 0);
    qtest_quit(q);
}

/* The A part's master reset clears only own ID (application note E062-B). */
static void test_master_reset_keeps_registers(void)
{
    QTestState *q = start("");

    init_chip(q);
    setreg(q, R_SOURCE, 0xe5);
    getreg(q, R_STATUS);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 1);
    qtest_writel(q, HPC1 + HPC1_SCSI_CTRL_OFFSET, 0);
    g_assert_cmphex(aux(q), ==, AUX_INT);
    g_assert_cmphex(getreg(q, R_OWN_ID), ==, 0);
    g_assert_cmphex(getreg(q, R_CONTROL), ==, 0x2d);
    g_assert_cmphex(getreg(q, R_TIMEOUT), ==, 0x40);
    /* ER, ES and DSP clear; the low nibble stays. */
    g_assert_cmphex(getreg(q, R_SOURCE), ==, 0x05);
    qtest_quit(q);
}

static unsigned count_in(const char *text, const char *needle)
{
    unsigned n = 0;

    for (const char *at = strstr(text, needle); at;
         at = strstr(at + 1, needle)) {
        n++;
    }
    return n;
}

/* Commands and registers the model drops are logged once each. */
static void test_unmodelled_logged_once(void)
{
    g_autofree char *path = g_build_filename(tmpdir, "unimp.log", NULL);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp -D %s",
                                             path);
    g_autofree char *log = NULL;
    QTestState *q = start(extra);

    init_chip(q);
    getreg(q, R_STATUS);
    for (int i = 0; i < 2; i++) {
        command(q, 0x05);
        g_assert_cmphex(wait_int(q), ==, 0x40);
        command(q, 0x02);
        getreg(q, 0x1b);
        setreg(q, 0x1c, 0);
    }
    qtest_quit(q);
    g_assert_true(g_file_get_contents(path, &log, NULL, NULL));
    g_assert_cmpuint(count_in(log, "command 0x05 is not modelled"), ==, 1);
    g_assert_cmpuint(count_in(log, "command 0x02 is not modelled"), ==, 1);
    g_assert_cmpuint(count_in(log, "register 0x1b is not modelled"), ==, 1);
    g_assert_cmpuint(count_in(log, "register 0x1c is not modelled"), ==, 1);
}

static void test_refused_accesses(void)
{
    QTestState *q = start("");
    g_autofree char *log = NULL;

    /* Only bytes at the two ports; the other lanes read zero and are logged. */
    qtest_writeb(q, HPC1 + 0x120, 0x55);
    g_assert_cmphex(qtest_readb(q, HPC1 + 0x123), ==, 0);
    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "wd33c93: write to unmodelled byte lane"));
    g_assert_nonnull(strstr(log, "wd33c93: read of unmodelled byte lane"));
    qtest_quit(q);
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "scsi.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = start("");
    QTestState *to = start("-incoming defer");

    init_chip(from);
    command(from, 0);
    setreg(from, R_CDB, 0xa5);
    qtest_writel(from, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET, 0x08004000);
    qtest_qmp_assert_success(to,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_qmp_assert_success(to, "{'execute': 'cont'}");

    /* The pending interrupt, the registers and the channel came across. */
    g_assert_true(scsi_line(to));
    g_assert_cmphex(getreg(to, R_STATUS), ==, 0x01);
    g_assert_cmphex(getreg(to, R_CDB), ==, 0xa5);
    g_assert_cmphex(getreg(to, R_OWN_ID), ==, 0xa8);
    g_assert_cmphex(qtest_readl(to, HPC1 + HPC1_SCSI_NEXT_DESC_OFFSET), ==,
                    0x08004000);
    qtest_quit(to);
    qtest_quit(from);
    unlink(socket);
}

static void make_image(char **path, const char *name, const char *mark)
{
    g_autofree uint8_t *bytes = g_malloc0(DISK_BYTES);

    *path = g_build_filename(tmpdir, name, NULL);
    memcpy(bytes, mark, strlen(mark));
    g_assert_true(g_file_set_contents(*path, (char *)bytes, DISK_BYTES,
                                      NULL));
}

int main(int argc, char **argv)
{
    static const char *scratch[] = { "spin.bin", "disk.img", "cd.img",
                                     "scsi.sock", "log", "unimp.log" };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-wd33c93-XXXXXX", NULL);
    make_image(&disk_path, "disk.img", "DISK");
    make_image(&cd_path, "cd.img", "CDROM");
    log_path = g_build_filename(tmpdir, "log", NULL);
    qtest_add_func("/sgi-wd33c93/reset", test_reset);
    qtest_add_func("/sgi-wd33c93/registers", test_registers);
    qtest_add_func("/sgi-wd33c93/last-command-ignored",
                   test_last_command_ignored);
    qtest_add_func("/sgi-wd33c93/inquiry-and-data", test_inquiry_and_data);
    qtest_add_func("/sgi-wd33c93/dma-strides", test_dma_strides);
    qtest_add_func("/sgi-wd33c93/short-transfer", test_short_transfer);
    qtest_add_func("/sgi-wd33c93/absent-and-abort", test_absent_and_abort);
    qtest_add_func("/sgi-wd33c93/stalled-then-started",
                   test_stalled_then_started);
    qtest_add_func("/sgi-wd33c93/self-chain", test_self_chain);
    qtest_add_func("/sgi-wd33c93/programmed-transfer",
                   test_programmed_transfer);
    qtest_add_func("/sgi-wd33c93/channel-registers", test_channel_registers);
    qtest_add_func("/sgi-wd33c93/master-reset-keeps-registers",
                   test_master_reset_keeps_registers);
    qtest_add_func("/sgi-wd33c93/unmodelled-logged-once",
                   test_unmodelled_logged_once);
    qtest_add_func("/sgi-wd33c93/refused-accesses", test_refused_accesses);
    qtest_add_func("/sgi-wd33c93/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
