/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Register contract of the Visual Workstation's video in and out, analog
 * video jack and IEEE 1394 blocks, on both products.
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define VIDEO(n) (0xf8000000ULL + (n) * 0x1000000ULL)
#define PAIR(n) (0xff001340ULL + (n) * 8)
#define UST_LOW 0xff001200ULL
#define MS 1000000LL
#define JACK 0xff005000ULL
#define J_CMD (JACK + 0x10)
#define J_DATA (JACK + 0x18)
#define DECODER 0x48
#define ENCODER 0x88
#define EXPANDER 0x40
#define LINK 0xfe000000ULL
#define L_PHY (LINK + 0x18)
#define PHY_RD_REQ (1u << 15)
#define PHY_WR_REQ (1u << 14)
#define PHY_RD_DONE (1u << 31)

static QTestState *start(const void *machine)
{
    return qtest_initf("-machine %s -nic none", (const char *)machine);
}

static void video_registers(const void *machine)
{
    QTestState *qts = start(machine);

    for (unsigned n = 0; n < 4; n++) {
        /* The driver's load-time values, next descriptor and offsets. */
        qtest_writel(qts, VIDEO(n) + 0x40, 0xb408a);
        qtest_writel(qts, VIDEO(n) + 0x18, 0x1000 | 6 | n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x40), ==, 0xb408a);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n) + 0x18), ==, 0x1006 | n);
        g_assert_cmphex(qtest_readl(qts, VIDEO(n)), ==, 0);
    }
    /* The global sync word is in the first window; the driver stores it. */
    qtest_writel(qts, VIDEO(0) + 0x88, 0xe79);
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x88), ==, 0xe79);
    /* Nothing sets a status bit, so a read is always zero. */
    qtest_writel(qts, VIDEO(2) + 0x08, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, VIDEO(2) + 0x08), ==, 0);
    /* Past register 0x11 nothing is decoded. */
    g_assert_cmphex(qtest_readl(qts, VIDEO(0) + 0x90), ==, 0xffffffff);
    qtest_quit(qts);
}

static void video_byte_lanes(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(1) + 0x20, 0x11223344);
    qtest_writeb(qts, VIDEO(1) + 0x21, 0xaa);
    g_assert_cmphex(qtest_readl(qts, VIDEO(1) + 0x20), ==, 0x1122aa44);
    g_assert_cmphex(qtest_readw(qts, VIDEO(1) + 0x22), ==, 0x1122);
    qtest_quit(qts);
}

static void video_pairs(const void *machine)
{
    QTestState *qts = start(machine);
    uint32_t t0, t1;

    for (unsigned n = 0; n < 4; n++) {
        qtest_writel(qts, PAIR(n), 0x100 + n);
        qtest_writel(qts, PAIR(n) + 4, 0x200 + n);
    }
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmphex(qtest_readl(qts, PAIR(n)), ==, 0x100 + n);
        g_assert_cmphex(qtest_readl(qts, PAIR(n) + 4), ==, 0x200 + n);
    }
    /* The pairs sit in the audio page: its system counter still runs. */
    t0 = qtest_readl(qts, UST_LOW);
    qtest_clock_step(qts, 5 * MS);
    t1 = qtest_readl(qts, UST_LOW);
    g_assert_cmpuint(t1 - t0, >=, 5000);
    qtest_quit(qts);
}

static void video_reset(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, VIDEO(3) + 0x18, 0x1234);
    qtest_writel(qts, PAIR(3), 0x55);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, VIDEO(3) + 0x18), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PAIR(3)), ==, 0);
    qtest_quit(qts);
}

/* The driver's byte write: start, address, register, continue, value. */
static void jack_write_reg(QTestState *qts, uint32_t chip, uint32_t reg,
                           uint32_t val)
{
    qtest_writel(qts, J_CMD, 4);
    qtest_writel(qts, J_DATA, chip);
    qtest_writel(qts, J_DATA, reg);
    qtest_writel(qts, J_CMD, 1);
    qtest_writel(qts, J_DATA, val);
    qtest_writel(qts, J_CMD, 0);
}

/* Its byte read: a register number, then a repeated start to receive. */
static uint32_t jack_read_reg(QTestState *qts, uint32_t chip, uint32_t reg)
{
    uint32_t val;

    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, chip);
    qtest_writel(qts, J_CMD, 1);
    qtest_writel(qts, J_DATA, reg);
    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, chip | 1);
    qtest_writel(qts, J_CMD, 3);
    val = qtest_readl(qts, J_DATA);
    qtest_writel(qts, J_CMD, 0);
    return val;
}

static void jack_status_idle(const void *machine)
{
    QTestState *qts = start(machine);

    /* Idle, not busy, acknowledged, no error: after every command. */
    for (unsigned cmd = 0; cmd < 8; cmd++) {
        qtest_writel(qts, J_CMD, cmd);
        g_assert_cmphex(qtest_readl(qts, J_CMD), ==, 0);
    }
    qtest_quit(qts);
}

static void jack_chips(const void *machine)
{
    QTestState *qts = start(machine);

    jack_write_reg(qts, DECODER, 0x0a, 0x80);
    jack_write_reg(qts, ENCODER, 0x63, 0x1f);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x0a), ==, 0x80);
    g_assert_cmphex(jack_read_reg(qts, ENCODER, 0x63), ==, 0x1f);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x1f), ==, 0);
    /* The expander has no register number: address, then receive. */
    qtest_writel(qts, J_CMD, 5);
    qtest_writel(qts, J_DATA, EXPANDER | 1);
    qtest_writel(qts, J_CMD, 3);
    g_assert_cmphex(qtest_readl(qts, J_DATA), ==, 0);
    qtest_quit(qts);
}

static void jack_words_and_reset(const void *machine)
{
    QTestState *qts = start(machine);

    qtest_writel(qts, JACK, 0x80);
    qtest_writel(qts, JACK + 0x1c, 0xdeadbeef);
    g_assert_cmphex(qtest_readl(qts, JACK), ==, 0x80);
    g_assert_cmphex(qtest_readl(qts, JACK + 0x1c), ==, 0xdeadbeef);
    jack_write_reg(qts, DECODER, 0x03, 0x23);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, JACK), ==, 0);
    g_assert_cmphex(jack_read_reg(qts, DECODER, 0x03), ==, 0);
    /* Past the window nothing is decoded. */
    g_assert_cmphex(qtest_readl(qts, JACK + 0x20), ==, 0xffffffff);
    qtest_quit(qts);
}

static void link_window(const void *machine)
{
    QTestState *qts = start(machine);

    /* The PROM's read of the top nibble: all zero until written. */
    g_assert_cmphex(qtest_readl(qts, LINK), ==, 0);
    /* The driver's start-up writes, to link control, mask and contexts. */
    qtest_writel(qts, LINK + 0x10, 0x80000000);
    qtest_writel(qts, LINK + 0x128, 0x7f0f6003);
    qtest_writel(qts, LINK + 0x200, 0xb);
    qtest_writel(qts, LINK + 0xffc, 0x55aa);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x10), ==, 0x80000000);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x128), ==, 0x7f0f6003);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x200), ==, 0xb);
    g_assert_cmphex(qtest_readl(qts, LINK + 0xffc), ==, 0x55aa);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x1000), ==, 0xffffffff);
    qtest_quit(qts);
}

static uint32_t phy_read(QTestState *qts, uint32_t reg)
{
    uint32_t v;

    qtest_writel(qts, L_PHY, PHY_RD_REQ | reg << 8);
    v = qtest_readl(qts, L_PHY);
    g_assert_cmphex(v & PHY_RD_DONE, ==, PHY_RD_DONE);
    g_assert_cmphex(v & (PHY_RD_REQ | PHY_WR_REQ), ==, 0);
    return v >> 16 & 0xff;
}

static void link_phy_control(const void *machine)
{
    QTestState *qts = start(machine);

    /* A write request reads back idle, so the driver's poll ends. */
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 1 << 8 | 0x3f);
    g_assert_cmphex(qtest_readl(qts, L_PHY) &
                    (PHY_RD_REQ | PHY_WR_REQ | PHY_RD_DONE), ==, 0);
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 5 << 8 | 0xa5);
    g_assert_cmphex(phy_read(qts, 1), ==, 0x3f);
    g_assert_cmphex(phy_read(qts, 5), ==, 0xa5);
    g_assert_cmphex(phy_read(qts, 2), ==, 0);
    qtest_quit(qts);
}

static void link_irq_and_reset(const void *machine)
{
    QTestState *qts = start(machine);

    /* Cobalt entry 20 stays low even with the driver's mask written. */
    qtest_irq_intercept_in(qts, "/machine/cobalt");
    qtest_writel(qts, LINK + 0x128, 0x7f0f6003);
    qtest_writel(qts, LINK + 0x100, 0xffffffff);
    g_assert_false(qtest_get_irq(qts, 20));
    qtest_writel(qts, L_PHY, PHY_WR_REQ | 3 << 8 | 9);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, LINK + 0x128), ==, 0);
    g_assert_cmphex(phy_read(qts, 3), ==, 0);
    qtest_quit(qts);
}

static void add(const char *name, void (*fn)(const void *))
{
    static const char *const machines[] = { "visws320", "visws540" };

    for (unsigned i = 0; i < G_N_ELEMENTS(machines); i++) {
        g_autofree char *path = g_strdup_printf("/sgi-visws-io/%s/%s",
                                                machines[i], name);

        qtest_add_data_func(path, machines[i], fn);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add("video-registers", video_registers);
    add("video-byte-lanes", video_byte_lanes);
    add("video-pairs", video_pairs);
    add("video-reset", video_reset);
    add("jack-status-idle", jack_status_idle);
    add("jack-chips", jack_chips);
    add("jack-words-and-reset", jack_words_and_reset);
    add("link-window", link_window);
    add("link-phy-control", link_phy_control);
    add("link-irq-and-reset", link_irq_and_reset);
    return g_test_run();
}
