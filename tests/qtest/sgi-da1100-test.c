/*
 * The DA1100 digital audio card (the PCI Digital Audio Board) on a Visual
 * Workstation 320 and 540.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * Values are restated from da1100.rst, not shared with the device. These
 * cases cover what a Lithium host changes; sgi-rad1-pci-test.c covers the card.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "hw/core/registerfields.h"
#include "hw/pci/pci_regs.h"
#include "../../hw/i386/sgi/lithium.h"
#include "sgi-migrate.h"

#define WIN_A ((uint64_t)LITHIUM_PCI_A_PHYS)
#define WIN_B ((uint64_t)LITHIUM_PCI_B_PHYS)
#define MEM_A ((uint64_t)LITHIUM_BRIDGE_A_PCI_MEM_PHYS)
#define MEM_B ((uint64_t)LITHIUM_BRIDGE_B_PCI_MEM_PHYS)
#define PCI_MEM_BASE LITHIUM_PCI_MEM_BUS_BASE
#define NO_NIC "-nic none "

/* Device 1 of bridge A, which is bus 1. */
#define BUS 1
#define DEV 1
#define ARGS NO_NIC "-global sgi-rad1-pci.output-lead-ns=0 " \
    "-device sgi-rad1-pci,bus=pci.1,addr=1"

#define RAD_VENDOR 0x10a9
#define RAD_DEVICE 0x0005
#define REVISION 0xd0
#define BAR0_SIZE 0x2000

#define REG_UST 0x30
#define REG_UST_CONTROL 0x40
#define REG_AES_OUT_EN 0x54
#define REG_STATUS_CTRL 0x5c
#define REG_80 0x80
#define REG_STATUS_LO 0x500
#define REG_STATUS_LIMIT 0x504
#define REG_STATUS_HI 0x528

/* AES3 output, channel type 3: descriptor set A and position A. */
#define AES_OUT_LO 0x4f0
#define AES_OUT_HI 0x520
#define AES_OUT_CTRL 0x4f4
#define AES_OUT_POS_A 0x24
#define AES_OUT_TAG 3

#define SLOT_BYTES 0x80
#define SLOT_MIRROR 0x40
#define SLOT_DONE 0x7c
#define DONE_BIT 0x80000000u
#define STATUS_ONESHOT 0x40001u
#define MS(n) ((int64_t)(n) * 1000000)

typedef struct {
    const char *name;
    unsigned board_type;
} Product;

static const Product products[] = {
    { "visws320", 0 },
    { "visws540", 1 },
};

static char *tmp_dir;

static QTestState *start(const Product *p, const char *args)
{
    return qtest_initf("-machine %s %s", p->name, args);
}

static uint32_t cfg(unsigned reg)
{
    return 0x80000000 | BUS << 16 | DEV << 11 | (reg & ~3u);
}

static uint32_t cfg_read(QTestState *qts, unsigned reg)
{
    qtest_outl(qts, 0xcf8, cfg(reg));
    return qtest_inl(qts, 0xcfc);
}

static void cfg_write(QTestState *qts, unsigned reg, uint32_t val)
{
    qtest_outl(qts, 0xcf8, cfg(reg));
    qtest_outl(qts, 0xcfc, val);
}

static uint8_t cfg_readb(QTestState *qts, unsigned reg)
{
    return cfg_read(qts, reg) >> 8 * (reg & 3);
}

/* Place BAR0 where the PROM would and turn on memory space and mastering. */
static void card_enable(QTestState *qts)
{
    cfg_write(qts, PCI_BASE_ADDRESS_0, PCI_MEM_BASE);
    cfg_write(qts, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
}

static uint32_t word(const uint8_t *slot, unsigned off)
{
    return ldl_le_p(slot + off);
}

static uint32_t rd(QTestState *qts, unsigned off)
{
    return qtest_readl(qts, MEM_A + off);
}

static void wr(QTestState *qts, unsigned off, uint32_t val)
{
    qtest_writel(qts, MEM_A + off, val);
}

/* The driver's control word: the tag, then the negated length in units. */
static void chan_start(QTestState *qts, uint64_t ring, unsigned bytes)
{
    uint32_t ctrl = (AES_OUT_TAG << 3) + ((0u - bytes / 128) << 7);

    wr(qts, AES_OUT_LO, (uint32_t)ring);
    wr(qts, AES_OUT_HI, ring >> 32);
    wr(qts, AES_OUT_CTRL, ctrl);
    wr(qts, REG_AES_OUT_EN, rd(qts, REG_AES_OUT_EN) | 1);
}

static void config_identity(const void *data)
{
    QTestState *qts = start(data, ARGS);

    g_assert_cmphex(cfg_read(qts, PCI_VENDOR_ID), ==,
                    RAD_DEVICE << 16 | RAD_VENDOR);
    /* Class code 0 and revision 0xd0 are the model's choices. */
    g_assert_cmphex(cfg_read(qts, PCI_REVISION_ID), ==, REVISION);
    g_assert_cmphex(cfg_read(qts, PCI_SUBSYSTEM_VENDOR_ID), ==, 0);
    g_assert_cmphex(cfg_readb(qts, PCI_INTERRUPT_PIN), ==, 0);
    g_assert_cmphex(cfg_read(qts, PCI_CAPABILITY_LIST) & 0xff, ==, 0);

    /* IRIX writes command 0x0006 and configuration 0x0c all ones. */
    cfg_write(qts, PCI_COMMAND, 0x0006);
    g_assert_cmphex(cfg_read(qts, PCI_COMMAND) & 0xffff, ==, 0x0006);
    /* The PCI core keeps the cache line byte and not the latency timer. */
    cfg_write(qts, PCI_CACHE_LINE_SIZE, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_CACHE_LINE_SIZE), ==, 0x000000ff);
    qtest_quit(qts);
}

static void bar0_size(const void *data)
{
    QTestState *qts = start(data, ARGS);

    /* One 32-bit non-prefetchable memory BAR of 0x2000 bytes. */
    cfg_write(qts, PCI_BASE_ADDRESS_0, 0xffffffff);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0), ==, ~(BAR0_SIZE - 1u));
    for (unsigned i = 1; i < 6; i++) {
        cfg_write(qts, PCI_BASE_ADDRESS_0 + 4 * i, 0xffffffff);
        g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0 + 4 * i), ==, 0);
    }
    cfg_write(qts, PCI_ROM_ADDRESS, 0xfffff800);
    g_assert_cmphex(cfg_read(qts, PCI_ROM_ADDRESS), ==, 0);

    card_enable(qts);
    /* The last word of the window is outside the register file. */
    wr(qts, 0x1ff8, 0x1234);
    g_assert_cmphex(rd(qts, 0x1ff8), ==, 0);
    wr(qts, REG_80, 0x13579bdf);
    g_assert_cmphex(rd(qts, REG_80), ==, 0x13579bdf);
    qtest_quit(qts);
}

/* The UST counter runs every 800 ns from reset (the model's choice). */
static void ust_runs(const void *data)
{
    QTestState *qts = start(data, ARGS);
    uint32_t first, second;

    card_enable(qts);
    qtest_clock_step(qts, 1000);
    first = rd(qts, REG_UST);
    qtest_clock_step(qts, 80000);
    second = rd(qts, REG_UST);
    g_assert_cmpuint(second - first, ==, 100);
    qtest_quit(qts);
}

/* IRIX's five writes to 0x80 (storage only), then a reset restarts the UST. */
static void reset_sequence(const void *data)
{
    static const uint32_t seq[] = {
        0xffffffff, 0xffe3cffe, 0xffe3c0fe, 0xffe24070, 0xffe20000
    };
    QTestState *qts = start(data, ARGS);

    card_enable(qts);
    for (unsigned i = 0; i < ARRAY_SIZE(seq); i++) {
        wr(qts, REG_80, seq[i]);
        qtest_clock_step(qts, MS(1));
        g_assert_cmphex(rd(qts, REG_80), ==, seq[i]);
    }
    wr(qts, REG_UST_CONTROL, 6);
    wr(qts, REG_UST_CONTROL, 2);
    g_assert_cmphex(rd(qts, REG_UST_CONTROL), ==, 2);
    g_assert_cmpuint(rd(qts, REG_UST), >, 1000);

    qtest_system_reset(qts);
    g_assert_cmphex(cfg_read(qts, PCI_BASE_ADDRESS_0), ==, 0);
    card_enable(qts);
    g_assert_cmpuint(rd(qts, REG_UST), ==, 0);
    g_assert_cmphex(rd(qts, REG_80), ==, 0);
    g_assert_cmphex(rd(qts, REG_UST_CONTROL), ==, 0);
    g_assert_cmphex(cfg_read(qts, PCI_VENDOR_ID), ==,
                    RAD_DEVICE << 16 | RAD_VENDOR);
    qtest_quit(qts);
}

/* The status slot lands in RAM through Lithium's DMA window. */
static void status_dma(const void *data)
{
    const uint64_t slot_at = 0x200000;
    QTestState *qts = start(data, ARGS);
    uint8_t slot[SLOT_BYTES];
    uint32_t ust;

    card_enable(qts);
    qtest_memset(qts, slot_at, 0xa5, SLOT_BYTES);
    qtest_clock_step(qts, MS(1));
    wr(qts, REG_STATUS_LIMIT, 0xfffffffc);
    wr(qts, REG_STATUS_LO, slot_at);
    wr(qts, REG_STATUS_HI, 0);
    wr(qts, REG_STATUS_CTRL, STATUS_ONESHOT);
    qtest_memread(qts, slot_at, slot, sizeof(slot));
    /* Complete, with no AES3 input and no ADAT: the unconnected default. */
    g_assert_cmphex(word(slot, SLOT_DONE), ==, DONE_BIT | 0x00080000);
    ust = word(slot, SLOT_MIRROR + REG_UST);
    g_assert_cmpuint(ust, ==, rd(qts, REG_UST));
    g_assert_cmpuint(ust, >=, 1000000 / 800);
    /* A pointer word of a channel that never ran is left alone. */
    g_assert_cmphex(word(slot, 0x30), ==, 0xa5a5a5a5);

    /* High word 1 puts the slot beyond the window; slot_at stays untouched. */
    qtest_memset(qts, slot_at, 0xa5, SLOT_BYTES);
    wr(qts, REG_STATUS_HI, 1);
    wr(qts, REG_STATUS_CTRL, STATUS_ONESHOT);
    qtest_memread(qts, slot_at, slot, sizeof(slot));
    g_assert_cmphex(word(slot, SLOT_DONE), ==, 0xa5a5a5a5);
    qtest_quit(qts);
}

/*
 * A square wave in a ring reaches the host. The AES3 output plays at 44.1 kHz
 * (the model's choice), so sixteen frames a half cycle is 1378 Hz; each ring
 * word holds 0x4000 or -0x4000 in bits 23:8.
 */
static void audio_out_wav(const void *data)
{
    g_autofree char *wav_path = g_strdup_printf("%s/out.wav", tmp_dir);
    g_autofree char *args = g_strdup_printf(
        ARGS ",aes-audiodev=a -audiodev wav,id=a,path=%s,out.frequency=44100,"
        "out.channels=2,out.format=s16", wav_path);
    const uint64_t ring = 0x210000;
    QTestState *qts = start(data, args);
    g_autofree char *wav = NULL;
    gsize length;
    unsigned frames, crossings = 0;
    int16_t peak = 0;
    double seconds, pitch;

    card_enable(qts);
    for (unsigned i = 0; i < 512; i++) {
        uint32_t level = (i / 16) % 2 ? 0x4000 : 0xc000;

        qtest_writel(qts, ring + i * 8, level << 8);
        qtest_writel(qts, ring + i * 8 + 4, level << 8);
    }
    chan_start(qts, ring, 4096);
    qtest_clock_step(qts, MS(500));
    g_assert_cmpuint((rd(qts, AES_OUT_POS_A) >> 18) & 0x3fff, >, 0);
    wr(qts, REG_AES_OUT_EN, 0);
    qtest_clock_step(qts, MS(100));
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(wav_path, &wav, &length, NULL));
    g_assert_cmpuint(length, >, 44);
    g_assert_cmpuint(ldl_le_p(wav + 24), ==, 44100);
    frames = (length - 44) / 4;
    for (unsigned i = 0; i < frames; i++) {
        int16_t left = (int16_t)lduw_le_p(wav + 44 + i * 4);

        peak = MAX(peak, left);
        if (i) {
            int16_t before = (int16_t)lduw_le_p(wav + 44 + (i - 1) * 4);

            crossings += (left < 0) != (before < 0);
        }
    }
    seconds = frames / 44100.0;
    pitch = crossings / 2.0 / seconds;
    g_test_message("%.3f s, %.1f Hz, peak %d", seconds, pitch, peak);
    g_assert_cmpfloat(seconds, >, 0.4);
    g_assert_cmpint(peak, ==, 0x4000);
    g_assert_cmpfloat(pitch, >, 1378 * 0.97);
    g_assert_cmpfloat(pitch, <, 1378 * 1.03);
    g_assert_cmpint(g_unlink(wav_path), ==, 0);
}

/* Device 1 of bridge B: its own configuration window and DMA space. */
static void bridge_b(const void *data)
{
    const uint64_t slot_at = 0x200000;
    QTestState *qts = start(data, NO_NIC "-device sgi-rad1-pci,bus=pci.0,"
                                         "addr=1");
    const uint32_t id = 0x80000000 | DEV << 11;

    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, id);
    g_assert_cmphex(qtest_readl(qts, WIN_B + A_LITHIUM_CFG_DATA), ==,
                    RAD_DEVICE << 16 | RAD_VENDOR);
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, id | PCI_BASE_ADDRESS_0);
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_DATA, PCI_MEM_BASE);
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_ADDR, id | PCI_COMMAND);
    qtest_writel(qts, WIN_B + A_LITHIUM_CFG_DATA,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);

    qtest_memset(qts, slot_at, 0xa5, SLOT_BYTES);
    qtest_clock_step(qts, MS(1));
    qtest_writel(qts, MEM_B + REG_STATUS_LIMIT, 0xfffffffc);
    qtest_writel(qts, MEM_B + REG_STATUS_LO, slot_at);
    qtest_writel(qts, MEM_B + REG_STATUS_HI, 0);
    qtest_writel(qts, MEM_B + REG_STATUS_CTRL, STATUS_ONESHOT);
    g_assert_cmphex(qtest_readl(qts, slot_at + SLOT_DONE), ==,
                    DONE_BIT | 0x00080000);
    qtest_quit(qts);
}

/* A running channel and the stored words travel. */
static void migration(const void *data)
{
    g_autofree char *dir = g_dir_make_tmp("da1100-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    QTestState *from = start(data, ARGS), *to;
    const Product *p = data;
    uint32_t pos;

    card_enable(from);
    wr(from, REG_80, 0xffe20000);
    wr(from, REG_UST_CONTROL, 6);
    chan_start(from, 0x210000, 4096);
    qtest_clock_step(from, MS(10));
    pos = (rd(from, AES_OUT_POS_A) >> 18) & 0x3fff;
    g_assert_cmpuint(pos, ==, 441);

    to = qtest_initf("-machine %s " ARGS " -incoming %s", p->name, uri);
    qtest_qmp_assert_success(from, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    sgi_migrate_resume(to);

    g_assert_cmphex(rd(to, REG_80), ==, 0xffe20000);
    g_assert_cmphex(rd(to, REG_UST_CONTROL), ==, 6);
    g_assert_cmphex(cfg_read(to, PCI_REVISION_ID), ==, REVISION);
    g_assert_cmpuint((rd(to, AES_OUT_POS_A) >> 18) & 0x3fff, ==, pos);
    /* The destination's clock restarts, so it counts after the 10 ms. */
    qtest_clock_step(to, MS(20));
    g_assert_cmpuint((rd(to, AES_OUT_POS_A) >> 18) & 0x3fff, ==, 882);
    qtest_quit(from);
    qtest_quit(to);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(const void *);
    } cases[] = {
        { "config-identity", config_identity }, { "bar0-size", bar0_size },
        { "ust-runs", ust_runs }, { "reset-sequence", reset_sequence },
        { "status-dma", status_dma }, { "audio-out-wav", audio_out_wav },
        { "bridge-b", bridge_b }, { "migration", migration },
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-da1100-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    for (unsigned i = 0; i < ARRAY_SIZE(products); i++) {
        for (unsigned t = 0; t < ARRAY_SIZE(cases); t++) {
            g_autofree char *path = g_strdup_printf("/sgi-da1100/%s/%s",
                products[i].name, cases[t].name);

            qtest_add_data_func(path, &products[i], cases[t].fn);
        }
    }
    ret = g_test_run();
    rmdir(tmp_dir);
    return ret;
}
