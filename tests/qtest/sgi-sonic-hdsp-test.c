/*
 * Register-contract tests for the Sonic Solutions HDSP card on a Bridge test
 * head.
 *
 * The card runs the firmware the user supplies; these tests never use a
 * vendor image. The synthetic image in sgi-sonic-hdsp-image.h stands in for it,
 * and the expected values are restated from the page, section by section,
 * rather than shared with the device.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include <math.h>
#include "libqos/libqos-malloc.h"
#include "libqos/pci.h"
#include "libqos/pci-sgi-bridge.h"
#include "libqtest.h"
#include "prereq.h"
#include "hw/pci/pci_regs.h"
#include "qobject/qdict.h"
#include "qobject/qstring.h"
#include "sgi-migrate.h"
#include "sgi-sonic-hdsp-image.h"
#include "sgi-launch.h"

/*
 * SONIC_HDSP_ENGINE=jit or interp runs every card on that DSP engine; unset
 * leaves the property at its default. A card that names x-dsp-exact runs
 * on the JIT. SONIC_HDSP_EXACT=1 sets x-dsp-exact (with the JIT) on every
 * card, and SONIC_HDSP_WORKERS=n x-dsp-workers there. SONIC_HDSP_THREADS=1
 * gives every core a thread, parked, with x-dsp-sync running the cores from
 * a slice timer. tests/qtest/meson.build runs the binary in several modes.
 */
static bool live_threads;   /* the threads/live copies: real threads */
static QTestState *hdsp_initf(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static QTestState *hdsp_initf(const char *fmt, ...)
{
    const char *engine = getenv("SONIC_HDSP_ENGINE");
    g_autofree char *args = NULL;
    va_list ap;

    va_start(ap, fmt);
    args = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    if (live_threads) {
        char *both = g_strdup_printf("-global sgi-sonic-hdsp.dsp-threads=on "
                                     "%s", args);

        g_free(args);
        args = both;
    } else if (getenv("SONIC_HDSP_THREADS")) {
        char *both = g_strdup_printf("-global sgi-sonic-hdsp.dsp-threads=on "
                                     "-global sgi-sonic-hdsp.x-dsp-sync=on %s",
                                     args);

        g_free(args);
        args = both;
    }
    if (getenv("SONIC_HDSP_EXACT") && !live_threads &&
        !strstr(args, "dsp-threads") && !strstr(args, "essi1-chain")) {
        const char *workers = strstr(args, "x-dsp-exact=off") ? NULL :
                              getenv("SONIC_HDSP_WORKERS");
        char *both = g_strdup_printf("-global sgi-sonic-hdsp.x-dsp-exact=on "
                                     "%s%s%s%s", workers ?
                                     "-global sgi-sonic-hdsp.x-dsp-workers=" :
                                     "", workers ?: "", workers ? " " : "",
                                     args);

        g_free(args);
        args = both;
    }
    if (strstr(args, "x-dsp-exact")) {
        engine = "jit";             /* x-dsp-exact needs it, on and off alike */
    }
    if (engine) {
        char *both = g_strdup_printf("-global sgi-sonic-hdsp.dsp-engine=%s %s",
                                     engine, args);

        g_free(args);
        args = both;
    }
    return qtest_init(args);
}

/* ------------------------------------------------------------------ */
/* Fixture                                                             */
/* ------------------------------------------------------------------ */

#define SLOT            1
#define PIN_INTB_BRIDGE (1u << (SLOT ^ 4))
#define BRIDGE_INT_STATUS (0x40000000ull + 0x100 + 4)

typedef struct Card {
    QTestState *qts;
    QPCIBus *bus;
    QPCIDevice *fn0, *fn1;
    QPCIBar bar;
    uint64_t barsize;
    char *flash;
    bool async;         /* x-iop-sync=off: the i960 runs on host time too */
    int64_t px_step_ns; /* px_wait's clock step; 0 is 100 us */
    bool pooled;
} Card;

static QGuestAllocator alloc;

typedef struct CardPoolEntry {
    unsigned flags;
    char *pre;
    char *extra;
    bool live;
    bool jit;
    uint64_t last_used;
    QTestState *qts;
    char *flash;
} CardPoolEntry;

/* Each JIT card allocates ~1.2 GiB of core/code tables; bound them tightly. */
#define CARD_POOL_MAX     8
#define CARD_POOL_JIT_MAX 2
static CardPoolEntry card_pool[CARD_POOL_MAX];
static unsigned card_pool_len;
static uint64_t card_pool_use;

static bool engine_is_jit(void);

static bool card_uses_jit(const char *extra)
{
    if (strstr(extra, "dsp-engine=interp")) {
        return false;
    }
    return engine_is_jit() ||
           (getenv("SONIC_HDSP_EXACT") && !live_threads &&
            !strstr(extra, "dsp-threads") && !strstr(extra, "essi1-chain")) ||
           strstr(extra, "dsp-engine=jit") ||
           strstr(extra, "x-dsp-exact");
}

static bool card_can_pool(unsigned flags, const char *pre, const char *extra)
{
    if (strstr(extra, "flash-writable") || strstr(pre, "-audiodev") ||
        strstr(extra, "x-iop-sync=off")) {
        return false;
    }
    return true;
}

static void card_pool_drain_console(QTestState *qts)
{
    QDict *r = qtest_qmp(qts, "{ 'execute': 'ringbuf-read', 'arguments': "
                         "{ 'device': 'con', 'size': 4096, 'format': 'utf8' } }");
    qobject_unref(r);
}

static void card_pool_evict(unsigned idx)
{
    qtest_quit(card_pool[idx].qts);
    unlink(card_pool[idx].flash);
    g_free(card_pool[idx].flash);
    g_free(card_pool[idx].pre);
    g_free(card_pool[idx].extra);
}

static void card_pool_cleanup(void)
{
    for (unsigned i = 0; i < card_pool_len; i++) {
        card_pool_evict(i);
    }
    card_pool_len = 0;
}

static Card card_start_fresh_with(unsigned flags, const char *pre,
                                  const char *extra)
{
    Image img = { flags, SISR_BOOT_ROM };
    Card c = { 0 };

    c.flash = flash_file(&img);
    qpci_sgi_bridge_alloc_init(&alloc, 0);
    c.qts = hdsp_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                        "-chardev ringbuf,id=con,size=4096 %s"
                        "-device sgi-sonic-hdsp,id=hdsp,bus=pci,addr=%d,"
                        "flash-image=%s,iop-console=con%s",
                        pre, SLOT, c.flash, extra);
    c.bus = qpci_init_sgi_bridge(c.qts, &alloc);
    return c;
}

static Card card_start_fresh(unsigned flags, const char *extra)
{
    return card_start_fresh_with(flags, "", extra);
}

static unsigned card_pool_alloc_slot(bool jit)
{
    unsigned slot = 0;

    if (jit) {
        unsigned jit_count = 0;

        for (unsigned i = 0; i < card_pool_len; i++) {
            if (card_pool[i].jit &&
                (!jit_count++ ||
                 card_pool[i].last_used < card_pool[slot].last_used)) {
                slot = i;
            }
        }
        if (jit_count >= CARD_POOL_JIT_MAX) {
            card_pool_evict(slot);
            return slot;
        }
    }
    if (card_pool_len < CARD_POOL_MAX) {
        return card_pool_len++;
    }
    slot = 0;
    for (unsigned i = 1; i < card_pool_len; i++) {
        if (card_pool[i].last_used < card_pool[slot].last_used) {
            slot = i;
        }
    }
    card_pool_evict(slot);
    return slot;
}

/* @pre is command line words placed before the card (a box, an audiodev). */
static Card card_start_with(unsigned flags, const char *pre, const char *extra)
{
    if (card_can_pool(flags, pre, extra)) {
        for (unsigned i = 0; i < card_pool_len; i++) {
            if (card_pool[i].flags == flags &&
                card_pool[i].live == live_threads &&
                strcmp(card_pool[i].pre, pre) == 0 &&
                strcmp(card_pool[i].extra, extra) == 0) {
                Card c = { 0 };

                card_pool[i].last_used = ++card_pool_use;
                /* Align virtual clock to 100 us so reset starts on phase 0. */
                {
                    int64_t rem = qtest_clock_step(card_pool[i].qts, 1) %
                                  (100 * 1000);
                    if (rem) {
                        qtest_clock_step(card_pool[i].qts, 100 * 1000 - rem);
                    }
                }
                qtest_system_reset(card_pool[i].qts);
                card_pool_drain_console(card_pool[i].qts);
                qpci_sgi_bridge_alloc_init(&alloc, 0);
                c.qts = card_pool[i].qts;
                c.flash = card_pool[i].flash;
                c.bus = qpci_init_sgi_bridge(c.qts, &alloc);
                c.pooled = true;
                return c;
            }
        }
        bool jit = card_uses_jit(extra);
        unsigned slot = card_pool_alloc_slot(jit);
        Card c = card_start_fresh_with(flags, pre, extra);

        card_pool[slot] = (CardPoolEntry){
            .flags = flags,
            .pre = g_strdup(pre),
            .extra = g_strdup(extra),
            .live = live_threads,
            .jit = jit,
            .last_used = ++card_pool_use,
            .qts = c.qts,
            .flash = c.flash,
        };
        c.pooled = true;
        return c;
    }
    return card_start_fresh_with(flags, pre, extra);
}

static Card card_start(unsigned flags, const char *extra)
{
    return card_start_with(flags, "", extra);
}

/* Let the processor run its init, then find the functions and enable BAR0. */
static void card_boot(Card *c)
{
    for (unsigned elapsed = 0; elapsed < 5000; elapsed += 100) {
        qtest_clock_step(c->qts, 100 * 1000);
        c->fn0 = qpci_device_find(c->bus, QPCI_DEVFN(SLOT, 0));
        if (c->fn0) {
            c->fn1 = qpci_device_find(c->bus, QPCI_DEVFN(SLOT, 1));
            if (c->fn1) {
                break;
            }
            g_free(c->fn0);
            c->fn0 = NULL;
        }
    }
    g_assert_nonnull(c->fn0);
    g_assert_nonnull(c->fn1);
    c->bar = qpci_iomap(c->fn1, 0, &c->barsize);
    qpci_device_enable(c->fn1);
}

static void card_quit(Card *c)
{
    g_free(c->fn0);
    g_free(c->fn1);
    qpci_free_sgi_bridge(c->bus);
    alloc_destroy(&alloc);
    if (!c->pooled) {
        qtest_quit(c->qts);
        unlink(c->flash);
        g_free(c->flash);
    }
}

static uint32_t rd(Card *c, uint64_t off)
{
    return qpci_io_readl(c->fn1, c->bar, off);
}

static void wr(Card *c, uint64_t off, uint32_t val)
{
    qpci_io_writel(c->fn1, c->bar, off, val);
}

static uint8_t rdb(Card *c, uint64_t off)
{
    return qpci_io_readb(c->fn1, c->bar, off);
}

static void wrb(Card *c, uint64_t off, uint8_t val)
{
    qpci_io_writeb(c->fn1, c->bar, off, val);
}

/* The host's offset of a scratch word, in either translate state. */
#define SCR(s)          ((s) & 0xffffff)

/* Send a message word and wait for the image to answer it. */
static uint32_t message(Card *c, uint32_t value)
{
    wr(c, 0x10, value);
    for (unsigned elapsed = 0; elapsed < 2000; elapsed += 100) {
        qtest_clock_step(c->qts, 100 * 1000);
        if (!(rd(c, 0x24) & 1)) {
            break;
        }
    }
    return rd(c, 0x18);
}

static bool bridge_pin(Card *c)
{
    return qtest_readl(c->qts, BRIDGE_INT_STATUS) & PIN_INTB_BRIDGE;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/*
 * "PCI identity": function 0 is the bridge unit with header type 0x81, and
 * every configuration cycle to the card is retried while EBCR bit 2 is set,
 * which the boot code sets and the resident system clears; the reset state
 * of the bit is the model's strap.
 */
static void test_retry_until_cleared(void)
{
    Card c = card_start(FW_NO_RETRY_CLEAR, "");

    /* Before the image runs, and while it leaves the bit set. */
    g_assert_cmphex(c.bus->config_readl(c.bus, QPCI_DEVFN(SLOT, 0), 0), ==,
                    0xffffffff);
    g_assert_cmphex(c.bus->config_readl(c.bus, QPCI_DEVFN(SLOT, 1), 0), ==,
                    0xffffffff);
    qtest_clock_step(c.qts, 5 * 1000 * 1000);
    g_assert_cmphex(c.bus->config_readl(c.bus, QPCI_DEVFN(SLOT, 0), 0), ==,
                    0xffffffff);
    g_assert_cmphex(c.bus->config_readl(c.bus, QPCI_DEVFN(SLOT, 1), 0), ==,
                    0xffffffff);
    c.bus->config_writew(c.bus, QPCI_DEVFN(SLOT, 1), PCI_COMMAND, 6);
    {
        QDict *r = qtest_qmp(c.qts, "{ 'execute': 'qom-get', 'arguments': "
                             "{ 'path': '/machine/peripheral/hdsp', "
                             "'property': 'config-retries' } }");

        g_assert_cmpint(qdict_get_int(r, "return"), >=, 5);
        qobject_unref(r);
    }
    card_quit(&c);

    c = card_start(0, "");
    g_assert_cmphex(c.bus->config_readl(c.bus, QPCI_DEVFN(SLOT, 1), 0), ==,
                    0xffffffff);
    card_boot(&c);
    g_assert_cmphex(qpci_config_readw(c.fn0, PCI_VENDOR_ID), ==, 0x1263);
    g_assert_cmphex(qpci_config_readw(c.fn0, PCI_DEVICE_ID), ==, 0x060e);
    card_quit(&c);
}

/* "PCI identity": header type, class, identities and the interrupt pin. */
static void test_identity(void)
{
    Card c = card_start(0, "");

    card_boot(&c);

    /* Function 0: PCI-to-PCI bridge, header type 0x81 (multifunction). */
    g_assert_cmphex(qpci_config_readb(c.fn0, PCI_HEADER_TYPE), ==, 0x81);
    g_assert_cmphex(qpci_config_readw(c.fn0, PCI_CLASS_DEVICE), ==, 0x0604);
    g_assert_cmphex(qpci_config_readw(c.fn0, 0x34), ==, 0x1263);
    g_assert_cmphex(qpci_config_readw(c.fn0, 0x36), ==, 0x060e);
    /* The slot scan reads the header type again for each function. */
    g_assert_cmphex(qpci_config_readb(c.fn1, PCI_HEADER_TYPE) & 0x7f, ==, 0);

    /* Function 1: the ATU, as the boot code programmed it. */
    g_assert_cmphex(qpci_config_readw(c.fn1, PCI_VENDOR_ID), ==, 0x1263);
    g_assert_cmphex(qpci_config_readw(c.fn1, PCI_DEVICE_ID), ==, 0x05dc);
    g_assert_cmphex(qpci_config_readw(c.fn1, PCI_SUBSYSTEM_VENDOR_ID), ==,
                    0x1263);
    g_assert_cmphex(qpci_config_readw(c.fn1, PCI_SUBSYSTEM_ID), ==, 0x05dc);
    g_assert_cmphex(qpci_config_readl(c.fn1, PCI_CLASS_REVISION) >> 8, ==,
                    0x050800);
    g_assert_cmphex(qpci_config_readb(c.fn1, PCI_INTERRUPT_PIN), ==, 2);

    /*
     * The driver reads the pin as a halfword at 0x3d, so the byte after it,
     * the grant register at 0x3e, is part of the value and must read zero.
     */
    g_assert_cmphex((qpci_config_readl(c.fn1, 0x3c) >> 8) & 0xffff, ==, 0x0002);
    g_assert_cmphex(qpci_config_readb(c.fn1, 0x3e), ==, 0);

    /* BAR0: memory, 32-bit, prefetchable, 128 MiB from the limit register. */
    g_assert_cmpuint(c.barsize, ==, 128 * MiB);
    g_assert_cmphex(qpci_config_readl(c.fn1, PCI_BASE_ADDRESS_0) & 0xf, ==, 8);
    /* No other BAR. */
    for (unsigned i = 1; i < 6; i++) {
        g_assert_cmphex(qpci_config_readl(c.fn1, PCI_BASE_ADDRESS_0 + 4 * i),
                        ==, 0);
    }
    card_quit(&c);
}

/*
 * "Inbound window": the local address is the PCI offset with the limit's bits
 * cleared, ORed with the translate value. At the boot code's translate the
 * glue logic is at BAR0 + 0x6000000; at the operating system's it is at
 * BAR0 + 0x4000000 and BAR0 + 0x2000000 aliases BAR0.
 */
#define GLUE_RESET_BYTE 0xa0003

static void test_translate_rule(void)
{
    Card c = card_start(0, "");

    card_boot(&c);
    /* Boot-time view: DRAM from the bottom, glue at +0x6000000. */
    wr(&c, 0x1000, 0xcafe0001);
    wr(&c, 0x2001000, 0xcafe0002);          /* local 0xa2001000 */
    g_assert_cmphex(rd(&c, 0x1000), ==, 0xcafe0001);
    g_assert_cmphex(rd(&c, 0x2001000), ==, 0xcafe0002);
    /* Reset byte after a board reset: no DSP held in reset. */
    g_assert_cmphex(rdb(&c, 0x6000000 + GLUE_RESET_BYTE), ==, 0x00);
    /* Past the end of a 64 MiB DRAM nothing answers; reads are all ones. */
    g_assert_cmphex(rd(&c, 0x4000000), ==, 0xffffffff);
    /* The image reports its own view of the glue base. */
    g_assert_cmphex(rd(&c, SCR(S_BANK1)), ==, 0xa6000000);

    /* The image computes the OS translate from the DRAM it found: 64 MiB. */
    g_assert_cmphex(rd(&c, SCR(S_TRANSLATE)), ==, 0xa2000000);
    /*
     * MSG_FLIP moves the translate to it and writes the I2O class. The bottom
     * half of the DRAM is then out of the window: bit 25 is always ORed in.
     */
    g_assert_cmphex(message(&c, MSG_FLIP), ==, MSG_FLIP + 1);
    g_assert_cmphex(qpci_config_readl(c.fn1, PCI_CLASS_REVISION) >> 8, ==,
                    0x0e0001);
    g_assert_cmphex(rdb(&c, 0x4000000 + GLUE_RESET_BYTE), ==, 0x00);
    /* The second half of the DRAM aliases the first: bit 25 is set already. */
    wr(&c, 0x1000, 0xcafe0003);
    g_assert_cmphex(rd(&c, 0x2001000), ==, 0xcafe0003);
    g_assert_cmphex(rd(&c, 0x1000), ==, 0xcafe0003);
    card_quit(&c);
}

/* "Messaging unit": the handshake, the reply and the interrupt pin. */
static void test_message_handshake(void)
{
    Card c = card_start(0, "");

    card_boot(&c);
    g_assert_false(bridge_pin(&c));
    wr(&c, 0x34, 0xffffffff);               /* mask every source first */
    g_assert_cmphex(message(&c, 0x699), ==, 0x69a);
    g_assert_false(bridge_pin(&c));         /* masked: no interrupt */
    wr(&c, 0x34, 0);
    /* The reply is pending in OISR bit 0 and now reaches INTB. */
    g_assert_cmphex(rd(&c, 0x30) & 1, ==, 1);
    g_assert_true(bridge_pin(&c));
    wr(&c, 0x30, 1);                        /* the host clears the bit */
    g_assert_cmphex(rd(&c, 0x30) & 1, ==, 0);
    g_assert_false(bridge_pin(&c));
    /* The image consumed the inbound message and cleared its status. */
    g_assert_cmphex(rd(&c, 0x24) & 1, ==, 0);
    card_quit(&c);
}

/*
 * "Messaging unit": the queue ports. The inbound port hands out the free
 * frame the image posted and then reads all ones; a request posted through it
 * is read, answered through the outbound queue, and the outbound port returns
 * the reply and then all ones.
 */
static void test_queue_ports(void)
{
    Card c = card_start(0, "");
    uint32_t frame;

    card_boot(&c);
    wr(&c, 0x34, 0);
    frame = rd(&c, 0x40);
    g_assert_cmphex(frame, ==, FRAME);
    g_assert_cmphex(rd(&c, 0x40), ==, 0xffffffff);          /* empty */
    g_assert_cmphex(rd(&c, 0x44), ==, 0xffffffff);          /* empty */
    g_assert_false(bridge_pin(&c));
    /*
     * Rx manual 17.7.13 to 17.7.20: a read of a queue pointer register is the
     * local address (QBAR's upper bits, then the offset); a write keeps bits
     * 19:2 only.
     */
    g_assert_cmphex(rd(&c, SCR(S_IPH_READ)), ==, QBAR + 0x4000);
    g_assert_cmphex(rd(&c, SCR(S_MASK_READ)), ==, QBAR + 0xdbeec);

    /* Write the request frame through the window, then post its address. */
    wr(&c, frame - LOCAL_DRAM, 0x1234abcd);
    wr(&c, 0x40, frame);
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    g_assert_true(bridge_pin(&c));          /* outbound post queue not empty */
    g_assert_cmphex(rd(&c, 0x44), ==, 0x1234abce);
    g_assert_cmphex(rd(&c, 0x44), ==, 0xffffffff);
    g_assert_false(bridge_pin(&c));         /* empty again */
    card_quit(&c);
}

/*
 * "Glue logic" and "Board glue the boot ROM assumes": the reset byte at byte
 * position 3 of its word, seen by the host at the glue base and by the i960
 * at the bank 1 base; the UART's transmit-ready status and its transmit data
 * reaching the character device; the board-identification byte; and an
 * unclaimed local read.
 */
static void test_glue_and_uart(void)
{
    Card c = card_start(0, "");
    QDict *r;

    card_boot(&c);
    wrb(&c, 0x6000000 + GLUE_RESET_BYTE, 0x05);
    g_assert_cmphex(rdb(&c, 0x6000000 + GLUE_RESET_BYTE), ==, 0x05);
    g_assert_cmphex(message(&c, 5), ==, 6);
    g_assert_cmphex(rd(&c, SCR(S_GLUE)), ==, 0x05);     /* the i960's view */

    g_assert_cmphex(rd(&c, SCR(S_UART_STATUS)), ==, 0x0c);
    g_assert_cmphex(rd(&c, SCR(S_BOARD_ID)) >> 4, ==, 1);
    g_assert_cmphex(rd(&c, SCR(S_UNCLAIMED)), ==, 0xffffffff);
    /* Outside every bank: all ones, no fault, whatever the image reads. */
    g_assert_cmphex(rd(&c, SCR(S_FAULT_AREA)), ==, 0xffffffff);
    /* The boot-mode byte has bit 7 set. */
    g_assert_cmphex(rd(&c, SCR(S_BOOT_MODE)) & 0x80, ==, 0x80);

    r = qtest_qmp(c.qts, "{ 'execute': 'ringbuf-read', 'arguments': "
                  "{ 'device': 'con', 'size': 16, 'format': 'utf8' } }");
    g_assert_cmpstr(qdict_get_str(r, "return"), ==, "HI");
    qobject_unref(r);
    card_quit(&c);
}

/*
 * "DRAM and flash": the image sizes the DRAM by readback; with 32 MiB the
 * 64 MiB probe finds nothing and the translate follows the size. A bad
 * dram-size is refused.
 */
static void test_dram_size(void)
{
    Card c = card_start(0, ",dram-size=32M");

    card_boot(&c);
    g_assert_cmphex(rd(&c, SCR(S_PROBE32)), ==, MAGIC_32);
    g_assert_cmphex(rd(&c, SCR(S_PROBE64)), !=, MAGIC_64);
    g_assert_cmphex(rd(&c, SCR(S_PROBE64)), ==, 0xffffffff);
    g_assert_cmphex(rd(&c, SCR(S_TRANSLATE)), ==, 0xa1000000);
    /* Bank 1 sits half the DRAM and 64 MiB above its base. */
    g_assert_cmphex(rd(&c, SCR(S_BANK1)), ==, 0xa5000000);
    card_quit(&c);
}

/*
 * "DRAM and flash": the AT29C040A programming model. A sector program cycle
 * needs the flash to be writable; the bytes land after the 10 ms write cycle.
 */
static void test_flash_program(void)
{
    Card c = card_start(FW_FLASH_PROGRAM, ",flash-writable=on");

    card_boot(&c);
    qtest_clock_step(c.qts, 20 * 1000 * 1000);      /* the write cycle */
    wr(&c, WAIT_FLAG & 0xffffff, 1);                /* release the image */
    g_assert_cmphex(message(&c, 1), ==, 2);
    g_assert_cmphex(rd(&c, SCR(S_FLASH)), ==, 0x2211);
    card_quit(&c);

    c = card_start(FW_FLASH_PROGRAM, "");
    card_boot(&c);
    qtest_clock_step(c.qts, 20 * 1000 * 1000);
    wr(&c, WAIT_FLAG & 0xffffff, 1);
    g_assert_cmphex(message(&c, 1), ==, 2);
    g_assert_cmphex(rd(&c, SCR(S_FLASH)), ==, 0);       /* dropped */
    card_quit(&c);
}

/*
 * "Secondary PCI bus and the host port": the DSPs are out of reset from
 * power-up and answer a configuration cycle with the DSP56301's hardwired
 * identity; one held in reset by the glue's reset byte does not.  An IDSEL
 * line private to the chip never answers.
 */
static void test_dsp_function_reset(void)
{
    Card c = card_start(0, "");

    card_boot(&c);
    /* From power-up the DSPs are out of reset and answer the i960. */
    g_assert_cmphex(message(&c, 1), ==, 2);
    g_assert_cmphex(rd(&c, SCR(S_DSP0_ID)), ==, 0x18011057);
    g_assert_cmphex(rd(&c, SCR(S_DSP3_ID)), ==, 0x18011057);
    g_assert_cmphex(rd(&c, SCR(S_PRIVATE_ID)), ==, 0xffffffff);

    /* Held in reset, none does. */
    wrb(&c, 0x6000000 + GLUE_RESET_BYTE, 0x0f);
    g_assert_cmphex(message(&c, 2), ==, 3);
    g_assert_cmphex(rd(&c, SCR(S_DSP0_ID)), ==, 0xffffffff);
    g_assert_cmphex(rd(&c, SCR(S_DSP3_ID)), ==, 0xffffffff);

    wrb(&c, 0x6000000 + GLUE_RESET_BYTE, 0x08);     /* release DSPs 0 to 2 */
    g_assert_cmphex(message(&c, 3), ==, 4);
    g_assert_cmphex(rd(&c, SCR(S_DSP0_ID)), ==, 0x18011057);
    g_assert_cmphex(rd(&c, SCR(S_DSP0_CSID)), ==, 0);
    g_assert_cmphex(rd(&c, SCR(S_DSP3_ID)), ==, 0xffffffff);
    wrb(&c, 0x6000000 + GLUE_RESET_BYTE, 0x00);
    g_assert_cmphex(message(&c, 5), ==, 6);
    g_assert_cmphex(rd(&c, SCR(S_DSP3_ID)), ==, 0x18011057);
    g_assert_cmphex(rd(&c, SCR(S_PRIVATE_ID)), ==, 0xffffffff);
    card_quit(&c);
}

/*
 * "Firmware image": the device refuses to realize without a flash image of
 * exactly 512 KiB. Run on the Malta board, which has a PCI bus without a
 * Bridge, so this also shows the card is not tied to the Octane.
 */
static void realize_fails(const char *props, const char *want)
{
    const char *qemu = qtest_qemu_binary(NULL);
    g_autofree char *cmd = g_strdup_printf("%s -M malta -nic none -vga none "
        "-display none -S -device sgi-sonic-hdsp,bus=pci,addr=0x12%s", qemu,
        props);
    g_autofree char *err = NULL;
    g_auto(GStrv) argv = NULL;
    int status = 0;
    GError *gerr = NULL;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, &gerr));
    g_assert_true(sgi_spawn_refused(argv, G_SPAWN_STDOUT_TO_DEV_NULL, NULL,
                                    &err, &status, &gerr));
    g_assert_cmpint(status, !=, 0);
    g_assert_nonnull(strstr(err, want));
}

static void test_flash_refused(void)
{
    g_autofree char *path = NULL;
    g_autofree char *props = NULL;
    GError *err = NULL;
    int fd = g_file_open_tmp("sonic-hdsp-short-XXXXXX", &path, &err);

    g_assert_no_error(err);
    g_assert_cmpint(write(fd, "short", 5), ==, 5);
    close(fd);

    realize_fails("", "flash-image is required");
    props = g_strdup_printf(",flash-image=%s", path);
    realize_fails(props, "is 5 bytes, not 524288");
    realize_fails(",flash-image=/nonexistent/sonic.bin", "cannot read");
    unlink(path);
}

/*
 * "Hiding the DSPs from the host scan": a host type 1 scan of devices 0 to 31
 * behind function 0. The Bridge does not decode type 1 cycles, so this runs on
 * the Malta board, whose PCI host passes the bus number through to the PCI
 * core. SISR bit n hides S_AD line 16 + n, which is device n of the scan; the
 * DSPs sit on S_AD17 to S_AD20, devices 1 to 4. A DSP held in reset is not
 * found either.
 */
#define GT64120_ISD     0x14000000ull
#define GT_CFGADDR      (GT64120_ISD + 0xcf8)
#define GT_CFGDATA      (GT64120_ISD + 0xcfc)

static bool gt_data_swapped;

/* The GT-64120's configuration ports are little-endian words. */
static uint32_t malta_cfg_read(QTestState *qts, unsigned bus, unsigned dev,
                               unsigned fn, unsigned reg)
{
    uint32_t addr = 0x80000000u | bus << 16 | dev << 11 | fn << 8 | reg;
    uint32_t v;

    qtest_writel(qts, GT_CFGADDR, bswap32(addr));
    v = qtest_readl(qts, GT_CFGDATA);
    return gt_data_swapped ? bswap32(v) : v;
}

static void malta_cfg_write(QTestState *qts, unsigned bus, unsigned dev,
                            unsigned fn, unsigned reg, uint32_t val)
{
    uint32_t addr = 0x80000000u | bus << 16 | dev << 11 | fn << 8 | reg;

    qtest_writel(qts, GT_CFGADDR, bswap32(addr));
    qtest_writel(qts, GT_CFGDATA, gt_data_swapped ? bswap32(val) : val);
}

#define MALTA_SLOT      0x12

/* Which devices of the secondary bus answer, as a mask of device numbers. */
static uint32_t type1_scan(QTestState *qts)
{
    uint32_t found = 0;

    for (unsigned dev = 0; dev < 32; dev++) {
        uint32_t id = malta_cfg_read(qts, 1, dev, 0, 0);

        if ((id & 0xffff) != 0xffff) {
            found |= 1u << dev;
            g_assert_cmphex(id, ==, 0x18011057);
        }
    }
    return found;
}

static uint32_t scan_with(unsigned flags, uint16_t sisr, const char *props)
{
    Image img = { flags, sisr };
    g_autofree char *path = flash_file(&img);
    QTestState *qts = hdsp_initf("-M malta -nic none -vga none "
                                  "-device sgi-sonic-hdsp,bus=pci,addr=%x,"
                                  "flash-image=%s%s", MALTA_SLOT, path, props);
    uint32_t found;

    /* Calibrate the byte order against the board's ISA bridge (8086:7110). */
    qtest_writel(qts, GT_CFGADDR, bswap32(0x80000000u | 10 << 11));
    gt_data_swapped = qtest_readl(qts, GT_CFGDATA) != 0x71108086;
    g_assert_cmphex(malta_cfg_read(qts, 0, 10, 0, 0), ==, 0x71108086);

    /* Retry until the image has run; then the bridge unit answers. */
    g_assert_cmphex(malta_cfg_read(qts, 0, MALTA_SLOT, 0, 0), ==, 0xffffffff);
    for (unsigned elapsed = 0; elapsed < 5000; elapsed += 100) {
        qtest_clock_step(qts, 100 * 1000);
        if (malta_cfg_read(qts, 0, MALTA_SLOT, 0, 0) != 0xffffffff) {
            break;
        }
    }
    g_assert_cmphex(malta_cfg_read(qts, 0, MALTA_SLOT, 0, 0), ==, 0x060e1263);
    g_assert_cmphex(malta_cfg_read(qts, 0, MALTA_SLOT, 1, 0), ==, 0x05dc1263);
    /* Header type 0x81 at byte 2 of the dword at 0x0c. */
    g_assert_cmphex((malta_cfg_read(qts, 0, MALTA_SLOT, 0, 0x0c) >> 16) &
                    0xff, ==, 0x81);
    /* Primary 0, secondary 1, subordinate 1. */
    malta_cfg_write(qts, 0, MALTA_SLOT, 0, 0x18, 0x00010100);

    found = type1_scan(qts);
    qtest_quit(qts);
    unlink(path);
    return found;
}

static void test_type1_scan(void)
{
    /* Out of reset from power-up, the DSPs answer without a release. */
    g_assert_cmphex(scan_with(0, SISR_BOOT_ROM, ""), ==, 0x1e);
    /* The boot code's SISR leaves S_AD17 to S_AD20 reachable. */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS, SISR_BOOT_ROM, ""), ==, 0x1e);
    /* SISR with bits 1 to 4 added hides all four DSPs. */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS, SISR_BOOT_ROM | 0x1e, ""), ==,
                    0);
    /* A blank store hides nothing. */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS, 0, ""), ==, 0x1e);
    /* Bit n hides device n: bits 1 and 2 hide DSPs 0 and 1. */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS, 0x6, ""), ==, 0x18);
    /*
     * The image reads the nv word from the EEPROM and loads SISR from it, as
     * the page says the resident system does: the default word hides every
     * DSP, and a blank word (magic only) hides none.
     */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS | FW_SISR_FROM_EEPROM, 0, ""),
                    ==, 0);
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS | FW_SISR_FROM_EEPROM, 0,
                              ",nv-word=0x98760000"), ==, 0x1e);
    /* A word without the 0x9876 magic gives SISR = 0 as well. */
    g_assert_cmphex(scan_with(FW_RELEASE_DSPS | FW_SISR_FROM_EEPROM, 0,
                              ",nv-word=0x000003df"), ==, 0x1e);
}

/*
 * A DMA descriptor chain that points at itself must not hang the machine:
 * the model stops it after a bounded number of descriptors and carries on.
 */
static void test_dma_loop_bounded(void)
{
    Card c = card_start(FW_DMA_LOOP, "");

    card_boot(&c);
    g_assert_cmphex(message(&c, 1), ==, 2);
    card_quit(&c);
}

/*
 * A self-looping descriptor 16 MiB long is moved a slice at a time: starting
 * it returns promptly, and the card keeps answering messages while the
 * channel stays busy.
 */
static void test_dma_big_loop(void)
{
    Card c = card_start(FW_DMA_BIG, "");

    card_boot(&c);
    g_assert_cmphex(message(&c, MSG_DMA), ==, MSG_DMA + 1);
    qtest_clock_step(c.qts, 10 * 1000 * 1000);
    g_assert_cmphex(message(&c, 1), ==, 2);
    card_quit(&c);
}

/* "I2C": the EEPROM's first four bytes are nv-word, little-endian. */
static void test_eeprom_read(void)
{
    Card c = card_start(FW_SISR_FROM_EEPROM, ",nv-word=0x12345678");

    card_boot(&c);
    g_assert_cmphex(rd(&c, SCR(S_NVWORD)), ==, 0x12345678);
    card_quit(&c);
}

/*
 * Migration: the processor's state, the units and the DRAM travel; the
 * destination goes on answering the messaging unit from where the source was.
 */
static bool engine_is_jit(void)
{
    const char *engine = getenv("SONIC_HDSP_ENGINE");

    return engine && !strcmp(engine, "jit");
}

/* The x-dsp-exact cases pick the JIT themselves: run them where it is built. */
static bool have_jit(void)
{
#ifdef CONFIG_DSP56300_JIT
    return true;
#else
    qtest_prereq_missing("DSP_JIT", "x-dsp-exact is a JIT mode");
    return false;
#endif
}

/* The JIT keeps its registers outside vmstate, so a card on it blocks this. */
static void test_migration_blocked(const char *extra, const char *why)
{
    Card c = card_start_fresh(0, extra);
    QDict *rsp = qtest_qmp(c.qts, "{ 'execute': 'migrate', 'arguments': "
                           "{ 'uri': 'unix:/nonexistent/migrate.sock' } }");
    const char *desc;

    g_assert(qdict_haskey(rsp, "error"));
    desc = qdict_get_try_str(qdict_get_qdict(rsp, "error"), "desc");

    g_assert_nonnull(desc);
    g_assert_nonnull(strstr(desc, why));
    qobject_unref(rsp);
    card_quit(&c);
}

static void test_migration_jit_blocked(void)
{
    test_migration_blocked("", "dsp-engine=jit does not support migration");
}

static void test_migration_threads_blocked(void)
{
    test_migration_blocked(",dsp-threads=on",
                           "dsp-threads does not support migration");
}

/*
 * The default card (dsp-threads=auto) runs threads outside qtest, so it
 * cannot migrate or snapshot: both refuse with the blocker, and the card
 * goes on answering.
 */
static void test_threads_snapshot_blocked(void)
{
    Card c = card_start(0, ",dsp-engine=interp,dsp-threads=on");
    QDict *rsp;
    g_autofree char *out = NULL;

    card_boot(&c);
    rsp = qtest_qmp(c.qts, "{ 'execute': 'migrate', 'arguments': "
                    "{ 'uri': 'unix:/nonexistent/migrate.sock' } }");
    g_assert_nonnull(strstr(qdict_get_try_str(qdict_get_qdict(rsp, "error"),
                                              "desc"),
                            "dsp-threads does not support migration"));
    qobject_unref(rsp);
    out = qtest_hmp(c.qts, "savevm hdsp");
    g_assert_nonnull(strstr(out, "dsp-threads does not support migration"));
    g_assert_cmphex(message(&c, 0x40), ==, 0x41);
    card_quit(&c);
}

static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-hdsp-migrate-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Card from = card_start_fresh(0, ""), to = { 0 };

    card_boot(&from);
    wr(&from, 0x1000, 0x5ca1ab1e);
    g_assert_cmphex(message(&from, 0x40), ==, 0x41);
    wrb(&from, 0x6000000 + GLUE_RESET_BYTE, 0x03);

    to.flash = g_strdup(from.flash);
    to.qts = hdsp_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-hdsp,id=hdsp,bus=pci,addr=%d,"
                         "flash-image=%s -incoming %s", SLOT, from.flash, uri);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.fn0 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    to.fn1 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 1));
    g_assert_nonnull(to.fn1);
    to.bar = from.bar;                  /* the config space says where */

    g_assert_cmphex(qpci_config_readw(to.fn1, PCI_DEVICE_ID), ==, 0x05dc);
    g_assert_cmphex(qpci_config_readb(to.fn0, PCI_HEADER_TYPE), ==, 0x81);
    g_assert_cmphex(rd(&to, 0x1000), ==, 0x5ca1ab1e);
    g_assert_cmphex(rd(&to, 0x18), ==, 0x41);
    g_assert_cmphex(rdb(&to, 0x6000000 + GLUE_RESET_BYTE), ==, 0x03);
    /* The processor goes on running: it answers a message after the move. */
    g_assert_cmphex(message(&to, 0x50), ==, 0x51);

    g_free(from.fn0);
    g_free(from.fn1);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.fn0);
    g_free(to.fn1);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    unlink(from.flash);
    g_free(from.flash);
    g_free(to.flash);
    g_rmdir(dir);
}

/*
 * A write into DRAM after the RAM has been sent, while the migration waits
 * before the switchover, must reach the destination: the model's direct DRAM
 * stores have to mark their pages dirty.
 */
static void test_migration_dirty_dram(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-hdsp-dirty-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Card from = card_start_fresh(0, ""), to = { 0 };

    card_boot(&from);
    to.flash = g_strdup(from.flash);
    to.qts = hdsp_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-hdsp,id=hdsp,bus=pci,addr=%d,"
                         "flash-image=%s -incoming %s", SLOT, from.flash, uri);
    qtest_qmp_assert_success(from.qts, "{ 'execute': "
        "'migrate-set-capabilities', 'arguments': { 'capabilities': [ "
        "{ 'capability': 'pause-before-switchover', 'state': true } ] } }");
    qtest_qmp_assert_success(to.qts, "{ 'execute': "
        "'migrate-set-capabilities', 'arguments': { 'capabilities': [ "
        "{ 'capability': 'pause-before-switchover', 'state': true } ] } }");
    qtest_qmp_assert_success(from.qts,
        "{ 'execute': 'migrate', 'arguments': { 'uri': %s } }", uri);
    sgi_wait_migration(from.qts, "pre-switchover");
    /* The RAM went over in the first pass; this store must be re-sent. */
    wr(&from, 0x1000, 0xfeedbeef);
    qtest_qmp_assert_success(from.qts,
        "{ 'execute': 'migrate-continue', 'arguments': "
        "{ 'state': 'pre-switchover' } }");
    sgi_wait_migration(from.qts, "completed");
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    to.fn0 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    to.fn1 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 1));
    g_assert_nonnull(to.fn1);
    to.bar = from.bar;
    g_assert_cmphex(rd(&to, 0x1000), ==, 0xfeedbeef);

    g_free(from.fn0);
    g_free(from.fn1);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.fn0);
    g_free(to.fn1);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    unlink(from.flash);
    g_free(from.flash);
    g_free(to.flash);
    g_rmdir(dir);
}

/* ------------------------------------------------------------------ */
/* The DSPs                                                            */
/* ------------------------------------------------------------------ */

/*
 * The host reaches a DSP through the image's proxy: a list of local bus
 * accesses the i960 runs. A DSP's BAR0 is at 0x10000 * (n + 1) on the
 * secondary bus, which the outbound window shows at 0x88000000 plus that
 * base; the host-port registers are at +0x10 (HCTR), +0x14 (HSTR), +0x18
 * (HCVR) and +0x1c (the data port), as the page lists them.
 */
#define SEC_WINDOW      0x88000000u
#define DSP_BASE(n)     (0x10000u * ((n) + 1))
#define HP_HCTR         0x10
#define HP_HSTR         0x14
#define HP_HCVR         0x18
#define HP_DATA         0x1c
#define HSTR_TRDY       (1u << 0)
#define HSTR_HTRQ       (1u << 1)
#define HSTR_HRRQ       (1u << 2)

#define PX_GO_OFF       (PROXY_GO & 0xffffff)
#define PX_LIST_OFF     (PROXY_LIST & 0xffffff)

typedef struct Proxy {
    uint32_t op[PROXY_MAX], addr[PROXY_MAX], val[PROXY_MAX];
    unsigned n;
} Proxy;

static unsigned px_add(Proxy *p, uint32_t op, uint32_t addr, uint32_t val)
{
    g_assert_cmpuint(p->n, <, PROXY_MAX - 1);
    p->op[p->n] = op;
    p->addr[p->n] = addr;
    p->val[p->n] = val;
    return p->n++;
}

static void px_write(Proxy *p, uint32_t addr, uint32_t val)
{
    px_add(p, PX_WRITE, addr, val);
}

static unsigned px_read(Proxy *p, uint32_t addr)
{
    return px_add(p, PX_READ, addr, 0);
}

/* Secondary configuration cycle: IDSEL for DSP n, the register, the data. */
static void px_cfg_write(Proxy *p, unsigned n, uint32_t reg, uint32_t val)
{
    px_write(p, 0x12a8, (1u << (17 + n)) | reg);
    px_write(p, 0x12b0, val);
}

static void px_hp_write(Proxy *p, unsigned n, uint32_t off, uint32_t val)
{
    px_write(p, SEC_WINDOW + DSP_BASE(n) + off, val);
}

static unsigned px_hp_read(Proxy *p, unsigned n, uint32_t off)
{
    return px_read(p, SEC_WINDOW + DSP_BASE(n) + off);
}

/* A data word sent with the module's two-read HTRQ wait. */
static unsigned px_hp_xmit(Proxy *p, unsigned n, uint32_t val)
{
    return px_add(p, PX_XMIT, SEC_WINDOW + DSP_BASE(n) + HP_HSTR, val);
}

static void px_load(Card *c, Proxy *p)
{
    for (unsigned i = 0; i < p->n; i++) {
        wr(c, PX_LIST_OFF + 12 * i, p->op[i]);
        wr(c, PX_LIST_OFF + 12 * i + 4, p->addr[i]);
        wr(c, PX_LIST_OFF + 12 * i + 8, p->val[i]);
    }
    wr(c, PX_LIST_OFF + 12 * p->n, PX_END);
}

/* Wait for the i960 to finish a started list and fetch the loaded values. */
static void px_wait(Card *c, Proxy *p)
{
    int64_t step = c->px_step_ns ? c->px_step_ns : 100 * 1000;

    for (unsigned i = 0; i < (c->async ? 20000 : 20 * 1000 * 1000 / step) &&
         rd(c, PX_GO_OFF); i++) {
        qtest_clock_step(c->qts, step);
        if (c->async) {
            g_usleep(100);
        }
    }
    g_assert_cmpuint(rd(c, PX_GO_OFF), ==, 0);
    for (unsigned i = 0; i < p->n; i++) {
        if (p->op[i] == PX_READ || p->op[i] == PX_READ_B ||
            p->op[i] == PX_READ_S || p->op[i] == PX_XMIT) {
            p->val[i] = rd(c, PX_LIST_OFF + 12 * i + 8);
        }
    }
    p->n = 0;
}

/* Run the list on the i960 and fetch the loaded values. */
static void px_run(Card *c, Proxy *p)
{
    px_load(c, p);
    wr(c, PX_GO_OFF, 1);
    px_wait(c, p);
}

static uint32_t hp_read(Card *c, unsigned n, uint32_t off)
{
    Proxy *p = g_new0(Proxy, 1);
    unsigned i = px_hp_read(p, n, off);
    uint32_t v;

    px_run(c, p);
    v = p->val[i];
    g_free(p);
    return v;
}

static void hp_write(Card *c, unsigned n, uint32_t off, uint32_t val)
{
    Proxy *p = g_new0(Proxy, 1);

    px_hp_write(p, n, off, val);
    px_run(c, p);
    g_free(p);
}

/*
 * A DSP the way the module brings it up: out of reset (the glue byte), then
 * configuration: base address and the command register that enables it.
 */
static void dsp_release(Card *c, unsigned n)
{
    Proxy *p = g_new0(Proxy, 1);
    uint8_t reset = rdb(c, 0x6000000 + GLUE_RESET_BYTE);

    wrb(c, 0x6000000 + GLUE_RESET_BYTE, reset & ~(1u << n));
    px_cfg_write(p, n, 0x10, DSP_BASE(n));
    px_cfg_write(p, n, 0x04, 0xf8000006);
    px_run(c, p);
    g_free(p);
}

/*
 * A byte or halfword to the secondary config data port runs a cycle of that
 * width (272736-002 p. 16-70); an empty IDSEL answers all ones.
 */
static void test_sec_config_subword(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    unsigned vid, did, cls3, cls, none_s, none_b, cmd[4];

    card_boot(&c);
    dsp_release(&c, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    px_write(p, 0x12a8, 1u << 17);
    vid = px_add(p, PX_READ_S, 0x12b0, 0);
    did = px_add(p, PX_READ_S, 0x12b2, 0);
    px_write(p, 0x12a8, (1u << 17) | 0x8);
    cls3 = px_add(p, PX_READ_B, 0x12b3, 0);
    cls = px_read(p, 0x12b0);
    px_write(p, 0x12a8, 1u << 12);              /* private lines: no device */
    none_s = px_add(p, PX_READ_S, 0x12b2, 0);
    none_b = px_add(p, PX_READ_B, 0x12b1, 0);
    px_run(&c, p);
    g_assert_cmphex(p->val[vid], ==, 0x1057);
    g_assert_cmphex(p->val[did], ==, 0x1801);
    g_assert_cmphex(p->val[cls3], ==, p->val[cls] >> 24);
    g_assert_cmphex(p->val[none_s], ==, 0xffff);
    g_assert_cmphex(p->val[none_b], ==, 0xff);

    /* Command register: a byte write leaves the other bytes alone. */
    px_write(p, 0x12a8, (1u << 17) | 0x4);
    px_write(p, 0x12b0, 0x0006);
    px_add(p, PX_WRITE_B, 0x12b0, 0x02);
    cmd[0] = px_read(p, 0x12b0);
    px_add(p, PX_WRITE_B, 0x12b1, 0x00);
    cmd[1] = px_read(p, 0x12b0);
    px_add(p, PX_WRITE_S, 0x12b0, 0x0004);
    cmd[2] = px_read(p, 0x12b0);
    px_write(p, 0x12b0, 0x0006);
    px_add(p, PX_WRITE_B, 0x12b1, 0x01);        /* bit 8, not bits 7:0 */
    cmd[3] = px_read(p, 0x12b0);
    px_run(&c, p);
    g_assert_cmphex(p->val[cmd[0]] & 0xff, ==, 0x02);
    g_assert_cmphex(p->val[cmd[1]] & 0xff, ==, 0x02);
    g_assert_cmphex(p->val[cmd[2]] & 0xffff, ==, 0x0004);
    g_assert_cmphex(p->val[cmd[3]] & 0xff, ==, 0x06);
    g_free(p);
    card_quit(&c);
}

/* Host bootstrap: format word, count, start address, then the program. */
static void dsp_boot(Card *c, unsigned n, uint32_t start,
                     const uint32_t *prog, unsigned len)
{
    Proxy *p = g_new0(Proxy, 1);

    px_hp_write(p, n, HP_HCTR, 0x900);
    px_hp_write(p, n, HP_DATA, len);
    px_hp_write(p, n, HP_DATA, start);
    for (unsigned i = 0; i < len; i++) {
        px_hp_write(p, n, HP_DATA, prog[i]);
    }
    px_run(c, p);
    g_free(p);
}

/*
 * Data words a DSP wrote, in order, up to @max, stopping when the receive
 * request clears.
 */
static unsigned dsp_words(Card *c, unsigned n, uint32_t *out, unsigned max)
{
    Proxy *p = g_new0(Proxy, 1);
    unsigned st, got = 0;

    st = px_hp_read(p, n, HP_HSTR);
    px_run(c, p);
    /*
     * Read data only after status shows a word: a core's thread can fill the
     * FIFO between a status read and a queued data read, dropping that word.
     */
    while (got < max && (p->val[st] & HSTR_HRRQ)) {
        unsigned dat;

        g_free(p);
        p = g_new0(Proxy, 1);
        dat = px_hp_read(p, n, HP_DATA);
        st = px_hp_read(p, n, HP_HSTR);
        px_run(c, p);
        out[got++] = p->val[dat];
    }
    g_free(p);
    return got;
}

/* Step virtual time in @step_ns increments until @want words arrive. */
static unsigned dsp_wait_words(Card *c, unsigned n, uint32_t *out,
                               unsigned want, int64_t step_ns, int64_t max_ns)
{
    unsigned got = 0;

    for (int64_t elapsed = 0; elapsed < max_ns && got < want;
         elapsed += step_ns) {
        qtest_clock_step(c->qts, step_ns);
        got += dsp_words(c, n, out + got, want - got);
    }
    return got;
}

/*
 * DSP56300 instruction words, written from the instruction formats in the
 * family manual: MOVEP between a register and X:pp, MOVEP of a long
 * immediate to X:pp or X:qq, JCLR on X:pp, and the fixed words.
 */
#define PP(a)           ((a) - 0xffffc0u)
#define QQ(a)           ((a) - 0xffff80u)
#define MOVEP_RD(d, a)  (0x084000u | ((d) << 8) | PP(a))
#define MOVEP_WR(d, a)  (0x08c000u | ((d) << 8) | PP(a))
#define MOVEP_IPP(a)    (0x08f480u | PP(a))
#define MOVEP_IQQ(a)    (0x07f400u | QQ(a))
#define JCLR_PP(b, a)   (0x0a8080u | (PP(a) << 8) | (b))
#define JCLR_QQ(b, a)   (0x018080u | (QQ(a) << 8) | (b))
#define JSET_QQ(b, a)   (0x0180a0u | (QQ(a) << 8) | (b))
#define JMP(a)          (0x0c0000u | (a))
#define JSR(a)          (0x0d0000u | (a))
#define DSP_WAIT        0x000086u
#define DSP_RTI         0x000004u
#define DSP_RTS         0x00000cu
#define JSR_LONG        0x0bf080u       /* jsr to the next word */
#define ANDI_MR(m)      (0x0000b8u | ((m) << 8))
#define REG_A1          0x0c
#define REG_B0          0x09
/* MOVEP X:qq,D and D,X:qq: the six-bit qq splits around bit 5. */
#define QQ_BITS(a)      (((((a) - 0xffff80u) & 0x20) << 1) | \
                         (((a) - 0xffff80u) & 0x1f))
#define MOVEQQ_RD(d, a) (0x044080u | ((d) << 8) | QQ_BITS(a))

#define X_DCTR          0xffffc5u
#define X_DSR           0xffffc9u
#define X_DRXR          0xffffcbu
#define X_DTXS          0xffffcdu
#define X_IPRP          0xfffffeu
#define X_CRA0          0xffffb5u
#define X_CRB0          0xffffb6u
#define X_TX00          0xffffbcu
#define X_RX0           0xffffb8u
#define X_CRA1          0xffffa5u
#define X_CRB1          0xffffa6u
#define X_TX10          0xffffacu
#define X_RX1           0xffffa8u
#define X_TSMA0         0xffffb4u
#define X_RSMA0         0xffffb2u
#define X_SSISR0        0xffffb7u
#define X_SSISR1        0xffffa7u
#define X_TSR1          0xffffa9u
#define X_TCSR0         0xffff8fu
#define X_TCSR1         0xffff8bu
#define X_PDRC          0xffffbdu
#define X_PRRC          0xffffbeu
#define X_PCRC          0xffffbfu
#define X_IPRC          0xffffffu
#define X_DSTR          0xfffff4u
#define X_DOR0          0xfffff3u
#define X_TLR0          0xffff8eu
#define X_TCPR0         0xffff8du
#define X_DSR_CH(ch)    (0xffffefu - 4 * (ch))
#define X_DDR_CH(ch)    (0xffffeeu - 4 * (ch))
#define X_DCO_CH(ch)    (0xffffedu - 4 * (ch))
#define X_DCR_CH(ch)    (0xffffecu - 4 * (ch))

/* DCR: enabled, word transfers (DTM 1), the request source, the modes. */
#define DCR(drs, dam, dds, dss) \
    (0x800000u | (1u << 19) | ((drs) << 11) | ((dam) << 4) | ((dds) << 2) | \
     (dss))
#define DRS_ESSI0_RX    0x0a
#define DRS_ESSI0_TX    0x0b
#define DRS_ESSI1_RX    0x0c
#define DRS_ESSI1_TX    0x0d
#define DRS_TIMER0      0x10
#define DAM_NONE_NONE   0x24            /* both ends fixed */
#define DAM_NONE_INC    0x25            /* destination fixed, source steps */
#define DAM_INC_NONE    0x2c            /* source fixed, destination steps */
#define SP_X            0
#define SP_P            2

/* Two words that set a peripheral register to an immediate, appended. */
#define PUT_PP(prog, i, a, v) \
    do { (prog)[(i)++] = MOVEP_IPP(a); (prog)[(i)++] = (v); } while (0)
#define PUT_QQ(prog, i, a, v) \
    do { (prog)[(i)++] = MOVEP_IQQ(a); (prog)[(i)++] = (v); } while (0)

#define DATA_AT         0x120

/*
 * "Secondary PCI bus and the host port", bootstrap: a program the host
 * downloads runs, and answers through the host port: it announces itself,
 * then echoes every word the host sends.
 */
static void test_dsp_runs_program(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[8];
    const uint32_t prog[] = {
        /* 0x100 */ MOVEP_IPP(X_DTXS), 0xc0ffee,
        /* 0x102 */ JCLR_PP(2, X_DSR), 0x102,
        /* 0x104 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ JMP(0x102),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xc0ffee);

    hp_write(&c, 0, HP_DATA, 0x123456);
    hp_write(&c, 0, HP_DATA, 0xabcdef);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_assert_cmphex(out[0], ==, 0x123456);
    g_assert_cmphex(out[1], ==, 0xabcdef);
    /* The transmit side is empty again: TRDY and HTRQ set, HRRQ clear. */
    g_assert_cmphex(hp_read(&c, 0, HP_HSTR), ==, HSTR_TRDY | HSTR_HTRQ);
    card_quit(&c);
}

/*
 * The bootstrap stops early when the host sets HF0 with the FIFO empty, and
 * the program starts at the address it was given, not at a block's end.
 */
static void test_dsp_boot_hf0(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4];
    Proxy *p = g_new0(Proxy, 1);
    const uint32_t word[] = { MOVEP_IPP(X_DTXS), 0x5a5a5a, DSP_WAIT };

    card_boot(&c);
    dsp_release(&c, 1);
    /* Announce 4 words, send 3, and the DSP is still loading. */
    px_hp_write(p, 1, HP_HCTR, 0x900);
    px_hp_write(p, 1, HP_DATA, 4);
    px_hp_write(p, 1, HP_DATA, 0x200);
    for (unsigned i = 0; i < ARRAY_SIZE(word); i++) {
        px_hp_write(p, 1, HP_DATA, word[i]);
    }
    px_run(&c, p);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 2), ==, 0);
    /* HF0 (HCTR bit 3) ends the load; the program at 0x200 runs. */
    hp_write(&c, 1, HP_HCTR, 0x900 | (1u << 3));
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 2), ==, 1);
    g_assert_cmphex(out[0], ==, 0x5a5a5a);
    g_free(p);
    card_quit(&c);
}

/*
 * A start-up program for the host command tests: entry at 0x40 sets IPRP to
 * @iprp (1 enables the host command interrupt at level 0) and DCTR[HCIE],
 * lowers the mask when @unmask, and waits at 0xf8. The vectors for HV 0x7a
 * (0xf4) and 0x7e (0xfc) call handlers that announce a word and return.
 */
static unsigned host_command_program(uint32_t *prog, bool unmask,
                                     uint32_t iprp)
{
    unsigned i = 0;

    memset(prog, 0, 0xcc * sizeof(*prog));
    prog[i++] = MOVEP_IPP(X_IPRP);
    prog[i++] = iprp;
    prog[i++] = MOVEP_IPP(X_DCTR);
    prog[i++] = 0x100001;
    if (unmask) {
        prog[i++] = ANDI_MR(0xfc);
    }
    prog[i++] = JMP(0xf8);
    g_assert_cmpuint(i, <, 0xf4 - 0x40);
    prog[0xf4 - 0x40] = JSR(0x100);
    prog[0xf8 - 0x40] = DSP_WAIT;
    prog[0xf9 - 0x40] = JMP(0xf8);
    prog[0xfc - 0x40] = JSR(0x108);
    prog[0x100 - 0x40] = MOVEP_IPP(X_DTXS);
    prog[0x101 - 0x40] = 0x00beef;
    prog[0x102 - 0x40] = DSP_RTI;
    prog[0x108 - 0x40] = MOVEP_IPP(X_DTXS);
    prog[0x109 - 0x40] = 0x00dead;
    prog[0x10a - 0x40] = DSP_RTI;
    return 0x10b - 0x40;
}

/*
 * HCVR: a host command takes the vector in HV (twice its value) once the
 * core's mask and the enables allow it, and the interrupt logic clears HC.
 */
static void test_dsp_host_command(const void *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0xcc], out[4];
    unsigned len = host_command_program(prog, true, 1);

    card_boot(&c);
    dsp_release(&c, 3);
    dsp_boot(&c, 3, 0x40, prog, len);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 0);

    hp_write(&c, 3, HP_HCVR, 0xf5);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xbeef);
    g_assert_cmphex(hp_read(&c, 3, HP_HCVR) & 1, ==, 0);

    /* HNMI with HC and the vector at 0xfc, as the module's clear does. */
    hp_write(&c, 3, HP_HCVR, 0x80fd);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xdead);
    g_assert_cmphex(hp_read(&c, 3, HP_HCVR) & 1, ==, 0);
    card_quit(&c);
}

/*
 * A masked core does not take a maskable host command, and HC stays set for
 * the host to see; a non-maskable one is taken regardless.
 */
static void test_dsp_host_command_masked(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0xcc], out[4];
    unsigned len = host_command_program(prog, false, 1);

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0x40, prog, len);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 2, HP_HCVR, 0xf5);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 0);
    g_assert_cmphex(hp_read(&c, 2, HP_HCVR) & 1, ==, 1);

    hp_write(&c, 2, HP_HCVR, 0x80fd);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xdead);
    card_quit(&c);
}

/*
 * A level request follows its input both ways: each host word raises the
 * receive-data interrupt and the handler's read drops it, so every word
 * is taken exactly once, with none repeated after the FIFO empties.
 */
static void test_dsp_level_edges(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x50], out[4];
    unsigned i = 0;

    memset(prog, 0, sizeof(prog));
    prog[i++] = MOVEP_IPP(X_IPRP);
    prog[i++] = 1;
    prog[i++] = MOVEP_IPP(X_DCTR);
    prog[i++] = 0x100004;                       /* HM = PCI, SRIE */
    prog[i++] = ANDI_MR(0xfc);
    prog[i++] = JMP(0x78);
    prog[0x6a - 0x40] = JSR(0x80);
    prog[0x78 - 0x40] = DSP_WAIT;
    prog[0x79 - 0x40] = JMP(0x78);
    prog[0x80 - 0x40] = MOVEP_RD(REG_A1, X_DRXR);
    prog[0x81 - 0x40] = MOVEP_WR(REG_A1, X_DTXS);
    prog[0x82 - 0x40] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x40, prog, 0x83 - 0x40);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 0);
    for (unsigned n = 0; n < 12; n++) {
        hp_write(&c, 0, HP_DATA, 0x1000 + n);
        qtest_clock_step(c.qts, 500 * 1000);
        g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
        g_assert_cmphex(out[0], ==, 0x1000 + n);
    }
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 0);
    card_quit(&c);
}

/*
 * A request the core has had pending but masked through many dispatches is
 * taken at the same instruction after the mask drops: the timer 0 compare
 * at level 0 sets during a DO loop under the reset mask, and the handler
 * sends how many INC A ran after the ANDI that unmasked it.
 */
static void test_dsp_unmask_latency(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x90] = { 0 }, out[4];
    unsigned i = 0x40 - 0x20;

    prog[0] = JMP(0x40);
    prog[0x24 - 0x20] = JSR(0x80);
    PUT_PP(prog, i, X_IPRP, 0x100);             /* timers at level 0 */
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 10);
    PUT_QQ(prog, i, X_TCSR0, 0x5);              /* TE, TCIE */
    prog[i++] = 0x200013;                       /* clr a */
    prog[i] = 0x06d087;                         /* do #2000,L */
    prog[i + 1] = 0x20 + i + 3;
    i += 2;
    prog[i++] = 0x000000;                       /* nop */
    prog[i++] = 0x000000;                       /* L: nop */
    prog[i++] = ANDI_MR(0xfc);
    for (unsigned n = 0; n < 16; n++) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    prog[i] = JMP(0x20 + i);
    i++;
    g_assert_cmpuint(i, <=, 0x80 - 0x20);
    i = 0x80 - 0x20;
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x20, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    g_test_message("INC A after the unmask: %u", out[0]);
    g_assert_cmpuint(out[0], ==, 0);
    card_quit(&c);
}

/*
 * HI32 flags: the host flags HF2 to HF0 the host sets in HCTR read in the
 * DSP's status register with HACT, and the flags and interrupt bit the DSP
 * sets in DCTR read in the host's HSTR.
 */
static void test_dsp_hi32_flags(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[2];
    const uint32_t prog[] = {
        /* 0x100 */ MOVEP_IPP(X_DCTR), 0x100078,   /* HM = PCI, HINT, HF5-3 */
        /* 0x102 */ JCLR_PP(2, X_DSR), 0x102,
        /* 0x104 */ MOVEP_RD(REG_A1, X_DSR),
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ DSP_WAIT,
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmphex(hp_read(&c, 0, HP_HSTR), ==,
                    HSTR_TRDY | HSTR_HTRQ | 0x78);
    hp_write(&c, 0, HP_HCTR, 0x900 | 0x28);         /* HF2 and HF0 */
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 2), ==, 1);
    /* HACT, HF2 and HF0, SRRQ (the word is still queued) and STRQ. */
    g_assert_cmphex(out[0], ==, 0x800000 | 0x28 | 0x4 | 0x2);
    card_quit(&c);
}

/*
 * ESSI between cores: with x-essi1-chain set, DSP 0's ESSI1 transmitter feeds
 * DSP 1's receiver. DMA channel 0 on each end moves program-memory words
 * out of one and into the host port of the other (24-bit words, one frame
 * sync per word), so four words cross the link in order.
 */
static void test_dsp_essi_link(void)
{
    Card c = card_start(FW_PROXY, ",x-essi1-chain=on");
    uint32_t tx[0x24] = { 0 }, rx[8 + DATA_AT - 0x100] = { 0 }, out[8];
    unsigned i;

    i = 0;
    PUT_QQ(tx, i, X_CRA1, 0x180000);
    PUT_PP(tx, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(tx, i, X_DDR_CH(0), X_TX10);
    PUT_PP(tx, i, X_DCO_CH(0), 3);
    PUT_PP(tx, i, X_DCR_CH(0), DCR(DRS_ESSI1_TX, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(tx, i, X_CRB1, 0x010000);             /* TE0 */
    tx[i++] = DSP_WAIT;
    tx[DATA_AT - 0x100 + 0] = 0x111111;
    tx[DATA_AT - 0x100 + 1] = 0x222222;
    tx[DATA_AT - 0x100 + 2] = 0x333333;
    tx[DATA_AT - 0x100 + 3] = 0x444444;
    i = 0;
    PUT_QQ(rx, i, X_CRA1, 0x180000);
    PUT_PP(rx, i, X_DSR_CH(0), X_RX1);
    PUT_PP(rx, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(rx, i, X_DCO_CH(0), 3);
    PUT_PP(rx, i, X_DCR_CH(0), DCR(DRS_ESSI1_RX, DAM_NONE_NONE, SP_X, SP_X));
    PUT_QQ(rx, i, X_CRB1, 0x020000);             /* RE */
    rx[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, rx, 8 + DATA_AT - 0x100);
    dsp_boot(&c, 0, 0x100, tx, DATA_AT - 0x100 + 4);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 8), ==, 4);
    g_assert_cmphex(out[0], ==, 0x111111);
    g_assert_cmphex(out[1], ==, 0x222222);
    g_assert_cmphex(out[2], ==, 0x333333);
    g_assert_cmphex(out[3], ==, 0x444444);
    card_quit(&c);
}

/*
 * Without the chain nothing is linked to DSP 1's receiver, whose clock is
 * external: no word arrives.
 */
static void test_dsp_essi_unlinked(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t rx[0x20] = { 0 }, out[4];
    unsigned i = 0;

    PUT_QQ(rx, i, X_CRA1, 0x180000);
    PUT_PP(rx, i, X_DSR_CH(0), X_RX1);
    PUT_PP(rx, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(rx, i, X_DCO_CH(0), 0);
    PUT_PP(rx, i, X_DCR_CH(0), DCR(DRS_ESSI1_RX, DAM_NONE_NONE, SP_X, SP_X));
    PUT_QQ(rx, i, X_CRB1, 0x020000);
    rx[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, rx, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 0);
    card_quit(&c);
}

/*
 * A first board's ESSI1 (CRB 0x031100) has no peer: after one word nothing
 * shifts, so TDE does not return and RDF never sets.
 */
static void test_dsp_essi1_idle_unlinked(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x30] = { 0 }, out[4];
    unsigned i = 0, at;

    PUT_QQ(prog, i, X_CRA1, 0x180000);
    PUT_QQ(prog, i, X_CRB1, 0x031100);
    PUT_QQ(prog, i, X_TX10, 0x123456);
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);                  /* the host's go */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEQQ_RD(REG_A1, X_SSISR1);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0] & 0xc0, ==, 0);          /* no TDE, no RDF */
    card_quit(&c);
}

/*
 * A rising edge of DSP 0's TIO1 wakes DSP 3 through IRQC; nothing wakes it
 * before.
 */
static void test_dsp_tio1_irqc(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t d3[0x20] = { 0 }, d0[0x10] = { 0 }, out[4];
    unsigned i = 0, j = 0;

    PUT_PP(d3, i, X_IPRC, 0x17f);
    d3[i++] = ANDI_MR(0xfc);
    d3[i++] = DSP_WAIT;
    PUT_PP(d3, i, X_DTXS, 0xc0ffee);
    d3[i++] = DSP_WAIT;
    PUT_QQ(d0, j, X_TCSR1, 0x000800);               /* output, data low */
    PUT_QQ(d0, j, X_TCSR1, 0x002800);               /* data high */
    d0[j++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 3);
    dsp_boot(&c, 3, 0x100, d3, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 0);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, d0, j);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xc0ffee);
    card_quit(&c);
}

/*
 * A timer compare interrupt the core has taken clears the compare flag by the
 * next stretch of core time, not only at the next compare.
 */
static void test_dsp_timer_irq_taken(void)
{
    Card c;
    uint32_t prog[0x30] = { 0 }, out[4];
    unsigned i = 0;

    c = card_start(FW_PROXY, "");
    PUT_PP(prog, i, X_IPRP, 0x100);                 /* timers at IPL 0 */
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 0xffff);               /* one compare, ~1.6 ms */
    PUT_QQ(prog, i, X_TCSR0, 0x205);                /* TE, TCIE, TRM */
    prog[i++] = ANDI_MR(0xfc);
    prog[i++] = DSP_WAIT;                           /* woken by the compare */
    for (unsigned k = 0; k < 8; k++) {
        prog[i++] = 0x06b8ab;                       /* REP #3000, NOP: frames */
        prog[i++] = 0;                              /* pass in the 24000 */
    }
    prog[i++] = MOVEQQ_RD(REG_A1, X_TCSR0);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 4 * 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0] & (1u << 21), ==, 0);    /* TCF cleared */
    card_quit(&c);
}

/*
 * x-dsp-exact: a core sees a shared word at the writer's time, not at the
 * end of a stretch. The cores are booted a few microseconds apart, so a
 * starter core sets a "go" word after they are all waiting for it and each
 * then starts its own timer 0. Core A waits for its count to reach 1024 and
 * sets a flag, core B polls the flag and reads its count when it sees it.
 * Exact ordering puts that count within a few polls of 1024; stretch by
 * stretch it is hundreds off.
 */
#define X_TCR0          0xffff8cu
#define SHARED_GO       0xfff000u
#define SHARED_FLAG     0xfff010u

static unsigned exact_prologue(uint32_t *p, unsigned i)
{
    PUT_QQ(p, i, X_TLR0, 0);
    PUT_QQ(p, i, X_TCPR0, 0xffffff);
    PUT_QQ(p, i, X_TCSR0, 0x1);                     /* TE: counts clk / 2 */
    return i;
}

/* jclr #bit,x:TCR0,self */
static unsigned exact_wait_count(uint32_t *p, unsigned i, unsigned bit)
{
    p[i] = JCLR_QQ(bit, X_TCR0);
    p[i + 1] = 0x100 + i;
    return i + 2;
}

/* Poll shared word @addr until bit 0 is set. */
static unsigned exact_wait_word(uint32_t *p, unsigned i, uint32_t addr)
{
    p[i] = 0x5cf000;                                /* L: move y:addr,a1 */
    p[i + 1] = addr;
    p[i + 2] = 0x0acc00;                            /* jclr #0,a1,L */
    p[i + 3] = 0x100 + i;
    return i + 4;
}

/* jclr #0,y:pp,self: spin while bit 0 of Y:$ffffc0..$ffffff is clear */
static unsigned exact_wait_pp(uint32_t *p, unsigned i, uint32_t addr)
{
    p[i] = 0x0a80c0u | (PP(addr) << 8);
    p[i + 1] = 0x100 + i;
    return i + 2;
}

static unsigned exact_set_word(uint32_t *p, unsigned i, uint32_t addr,
                               uint32_t val)
{
    p[i] = 0x54f400;                                /* move #val,a1 */
    p[i + 1] = val;
    p[i + 2] = 0x5c7000;                            /* move a1,y:addr */
    p[i + 3] = addr;
    return i + 4;
}

/* After the program's words: count the timer to 2^bit, then set "go". */
static unsigned exact_starter(uint32_t *p)
{
    unsigned i = exact_prologue(p, 0);

    i = exact_wait_count(p, i, 12);
    i = exact_set_word(p, i, SHARED_GO, 1);
    p[i++] = DSP_WAIT;
    return i;
}

static uint64_t hdsp_u64(Card *c, const char *prop);
static uint64_t exact_parks;                        /* the last run's */

static uint32_t exact_flag_run(const char *extra, unsigned wr, unsigned rd)
{
    Card c = card_start(FW_PROXY, extra);
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    uint32_t a[0x20] = { 0 }, b[0x20] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    i = exact_wait_word(a, i, SHARED_GO);
    i = exact_prologue(a, i);
    i = exact_wait_count(a, i, 10);
    i = exact_set_word(a, i, SHARED_FLAG, 1);
    a[i++] = DSP_WAIT;
    j = exact_wait_word(b, j, SHARED_GO);
    j = exact_prologue(b, j);
    j = exact_wait_word(b, j, SHARED_FLAG);
    b[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, wr, 0x100, a, i);
    dsp_boot(&c, rd, 0x100, b, j);
    dsp_boot(&c, 3, 0x100, st, k);
    g_assert_cmpuint(dsp_wait_words(&c, rd, out, 1, 50 * 1000, 400 * 1000),
                     ==, 1);
    exact_parks = hdsp_u64(&c, "x-dsp-parks") - parks0;
    card_quit(&c);
    return out[0];
}

static void test_exact_flag_time(void)
{
    uint32_t first, second, swapped, loose;

    if (!have_jit()) {
        return;
    }
    first = exact_flag_run(",x-dsp-exact=on", 0, 1);
    g_test_message("core 1 saw the flag at count %u", first);
    g_assert_cmpuint(exact_parks, >, 0);            /* the pollers parked */
    g_assert_cmpuint(first, >=, 1024 - 8);
    g_assert_cmpuint(first, <=, 1024 + 40);
    second = exact_flag_run(",x-dsp-exact=on", 0, 1);
    g_assert_cmpuint(second, ==, first);            /* and every time */
    /* The reader runs before the writer in a stretch: only ordering helps. */
    swapped = exact_flag_run(",x-dsp-exact=on", 1, 0);
    g_test_message("reader first: count %u", swapped);
    g_assert_cmpuint(swapped, >=, 1024 - 8);
    g_assert_cmpuint(swapped, <=, 1024 + 40);
    loose = exact_flag_run(",x-dsp-exact=off", 1, 0);
    g_test_message("without x-dsp-exact, reader first: count %u", loose);
    g_assert_true(loose < 1024 - 8 || loose > 1024 + 40);
}

/*
 * The edge of DSP 0's TIO1 reaches DSP 3's IRQC at DSP 0's time: DSP 3
 * reads its own count when it wakes.
 */
static uint32_t exact_irqc_time_run(const char *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t d0[0x30] = { 0 }, d3[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k;

    k = exact_starter(st);
    i = exact_wait_word(d0, i, SHARED_GO);
    i = exact_prologue(d0, i);
    i = exact_wait_count(d0, i, 10);
    PUT_QQ(d0, i, X_TCSR1, 0x000800);
    PUT_QQ(d0, i, X_TCSR1, 0x002800);
    d0[i++] = DSP_WAIT;
    PUT_PP(d3, j, X_IPRC, 0x17f);
    d3[j++] = ANDI_MR(0xfc);
    j = exact_wait_word(d3, j, SHARED_GO);
    j = exact_prologue(d3, j);
    d3[j++] = DSP_WAIT;
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 3, 0x100, d3, j);
    dsp_boot(&c, 2, 0x100, st, k);
    g_assert_cmpuint(dsp_wait_words(&c, 3, out, 1, 50 * 1000, 400 * 1000),
                     ==, 1);
    card_quit(&c);
    return out[0];
}

static void test_exact_irqc_time(void)
{
    uint32_t woke;

    if (!have_jit()) {
        return;
    }
    woke = exact_irqc_time_run(",x-dsp-exact=on");
    g_test_message("DSP 3 woke at count %u", woke);
    g_assert_cmpuint(woke, >=, 1024 - 8);
    g_assert_cmpuint(woke, <=, 1024 + 60);
}

/* Likewise when DSP 0 raises the edge after DSP 1's write unparks it. */
static void test_exact_irqc_woken(void)
{
    Card c;
    uint32_t d0[0x30] = { 0 }, d1[0x30] = { 0 }, d3[0x30] = { 0 };
    uint32_t st[0x20] = { 0 }, out[4], woke;
    unsigned i = 0, j = 0, l = 0, k;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    k = exact_starter(st);
    i = exact_wait_word(d0, i, SHARED_GO);
    i = exact_prologue(d0, i);
    i = exact_wait_word(d0, i, SHARED_FLAG);
    d0[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d0[i++] = MOVEP_WR(REG_A1, X_DTXS);
    PUT_QQ(d0, i, X_TCSR1, 0x000800);
    PUT_QQ(d0, i, X_TCSR1, 0x002800);
    d0[i++] = DSP_WAIT;
    l = exact_wait_word(d1, l, SHARED_GO);
    l = exact_prologue(d1, l);
    l = exact_wait_count(d1, l, 10);
    l = exact_set_word(d1, l, SHARED_FLAG, 1);
    d1[l++] = DSP_WAIT;
    PUT_PP(d3, j, X_IPRC, 0x17f);
    d3[j++] = ANDI_MR(0xfc);
    j = exact_wait_word(d3, j, SHARED_GO);
    j = exact_prologue(d3, j);
    d3[j++] = DSP_WAIT;
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 1, 0x100, d1, l);
    dsp_boot(&c, 3, 0x100, d3, j);
    dsp_boot(&c, 2, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 1);
    woke = out[0];
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_test_message("DSP 0 acted at count %u, DSP 3 woke at %u (parks %" PRIu64
                   ")", out[0], woke, hdsp_u64(&c, "x-dsp-parks") - parks0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-parks") - parks0, >, 0);
    g_assert_cmpuint(woke, >=, out[0]);
    g_assert_cmpuint(woke, <=, out[0] + 10);
    card_quit(&c);
}

/*
 * When DSP 3's own write wakes a parked DSP 0, DSP 3 runs on to the end of
 * its stretch before the edge DSP 0 then raises on TIO1 reaches DSP 3's IRQC
 * (an approximation). DSP 3 reads its timer, sets the word DSP 0 polls and
 * spins busily with IRQC enabled (a loop that changes nothing would park, and
 * a parked core is woken on time); DSP 0 wakes, reads its timer and raises
 * the edge; DSP 3's handler reads its timer. @delay cycles of nops before
 * the write move it across the 100 us slice, which is 4000 counts at 80 MHz.
 * Returns how many counts after DSP 0 acted DSP 3's handler ran.
 */
static int exact_dsp3_wake_run(unsigned delay)
{
    Card c;
    uint32_t d0[0x30] = { 0 }, d3[0x100] = { 0 }, st[0x20] = { 0 };
    uint32_t o0[4], o3[4];
    unsigned i = 0, j = 0, k;

    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    k = exact_starter(st);
    i = exact_wait_word(d0, i, SHARED_GO);
    i = exact_prologue(d0, i);
    i = exact_wait_word(d0, i, SHARED_FLAG);
    d0[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d0[i++] = MOVEP_WR(REG_A1, X_DTXS);
    PUT_QQ(d0, i, X_TCSR1, 0x000800);
    PUT_QQ(d0, i, X_TCSR1, 0x002800);
    d0[i++] = DSP_WAIT;
    /* The IRQC vector (P:$14) calls the handler at $1c0. */
    d3[j++] = 0x54f400;                             /* move #jsr,a1 */
    d3[j++] = 0x0bf080;
    d3[j++] = 0x07708c;                             /* movem a1,p:$14 */
    d3[j++] = 0x14;
    d3[j++] = 0x54f400;
    d3[j++] = 0x1c0;
    d3[j++] = 0x07708c;                             /* movem a1,p:$15 */
    d3[j++] = 0x15;
    PUT_PP(d3, j, X_IPRC, 0x17f);
    d3[j++] = ANDI_MR(0xfc);
    j = exact_wait_word(d3, j, SHARED_GO);
    j = exact_prologue(d3, j);
    j = exact_wait_count(d3, j, 10);
    while (delay) {
        unsigned n = MIN(delay, 4095);

        d3[j++] = 0x0600a0 | ((n & 0xff) << 8) | (n >> 8);      /* rep #n */
        d3[j++] = 0;                                            /* nop */
        delay -= n;
    }
    j = exact_set_word(d3, j, SHARED_FLAG, 1);
    d3[j++] = 0x000008;                             /* inc a */
    d3[j] = JMP(0x100 + j - 1);                     /* busy spin: not parked */
    j++;
    g_assert_cmpuint(j, <, 0xc0);
    j = 0xc0;
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);            /* the handler, at $1c0 */
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j++] = 0x000004;                             /* rti */

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 3, 0x100, d3, j);
    dsp_boot(&c, 2, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, o0, 4), ==, 1);
    g_assert_cmpuint(dsp_words(&c, 3, o3, 4), >=, 1);
    card_quit(&c);
    return (int)o3[0] - (int)o0[0];
}

static void test_exact_dsp3_wake(void)
{
    int late, worst = 0;

    if (!have_jit()) {
        return;
    }
    for (unsigned step = 0; step < 12; step++) {
        late = exact_dsp3_wake_run(step * 1365);
        g_test_message("write after %u cycles: DSP 3's handler ran %d counts "
                       "after DSP 0 acted", step * 1365, late);
        worst = MAX(worst, late);
    }
    g_test_message("worst lateness %d counts", worst);
    g_assert_cmpint(worst, <=, 833 + 80);          /* one frame period */
}

/*
 * Two cores write one word; the later in core time wins, whatever the core
 * numbers. Core 0 writes at count 2^10, core 1 at 2^9, a reader looks at
 * 2^11: it must see core 0's. Stretch by stretch core 1 runs last and wins.
 * (An exact tie at one clock cannot be arranged from guest code: the cores
 * see the start word a few clocks apart, so the tie rule has no test.)
 */
static uint32_t exact_order_run(const char *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t w[2][0x30] = { { 0 } }, r[0x30] = { 0 }, st[0x20] = { 0 };
    uint32_t out[4];
    unsigned n[2] = { 0 }, k = exact_starter(st), m = 0;
    static const uint32_t val[2] = { 0x111111, 0x222222 };
    static const unsigned bit[2] = { 10, 9 };

    for (unsigned d = 0; d < 2; d++) {
        n[d] = exact_wait_word(w[d], n[d], SHARED_GO);
        n[d] = exact_prologue(w[d], n[d]);
        n[d] = exact_wait_count(w[d], n[d], bit[d]);
        n[d] = exact_set_word(w[d], n[d], 0xfff020, val[d]);
        w[d][n[d]++] = DSP_WAIT;
    }
    m = exact_wait_word(r, m, SHARED_GO);
    m = exact_prologue(r, m);
    m = exact_wait_count(r, m, 11);
    r[m++] = 0x5cf000;                              /* move y:$fff020,a1 */
    r[m++] = 0xfff020;
    r[m++] = MOVEP_WR(REG_A1, X_DTXS);
    r[m++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned d = 0; d < 4; d++) {
        dsp_release(&c, d);
    }
    dsp_boot(&c, 0, 0x100, w[0], n[0]);
    dsp_boot(&c, 1, 0x100, w[1], n[1]);
    dsp_boot(&c, 2, 0x100, r, m);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 600 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
    card_quit(&c);
    return out[0];
}

static void test_exact_write_order(void)
{
    if (!have_jit()) {
        return;
    }
    g_assert_cmphex(exact_order_run(",x-dsp-exact=on"), ==, 0x111111);
    g_test_message("without: %x", exact_order_run(",x-dsp-exact=off"));
}

/*
 * Host words arrive at their own times: the core reads its timer for each,
 * and the counts differ by the time between the host's writes, 20 us plus
 * one 1 us step of px_wait (840 counts at the 80 MHz default). An i960 that
 * ran up to a slice (100 us) ahead of the clock saw a request up to that
 * late: 4803 counts. Without x-dsp-exact the same holds.
 */
static uint32_t exact_host_gap(const char *extra, uint32_t *second)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0x30] = { 0 }, out[4];
    unsigned i = exact_prologue(prog, 0), n;

    for (unsigned k = 0; k < 2; k++) {
        prog[i] = JCLR_PP(2, X_DSR);                /* a host word is in */
        prog[i + 1] = 0x100 + i;
        i += 2;
        prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
        prog[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
        prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    }
    prog[i++] = DSP_WAIT;
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 100 * 1000);
    c.px_step_ns = 1000;
    hp_write(&c, 0, HP_DATA, 1);
    qtest_clock_step(c.qts, 20 * 1000);
    hp_write(&c, 0, HP_DATA, 2);
    qtest_clock_step(c.qts, 20 * 1000);
    n = dsp_words(&c, 0, out, 4);
    g_assert_cmpuint(n, ==, 2);
    card_quit(&c);
    *second = out[1];
    return out[0];
}

static void test_exact_host_event(void)
{
    uint32_t a, b, gap;

    if (!have_jit()) {
        return;
    }
    a = exact_host_gap(",x-dsp-exact=on", &b);
    gap = b - a;
    g_test_message("host words at %u and %u, gap %u", a, b, gap);
    g_assert_cmpuint(gap, >=, 800);
    g_assert_cmpuint(gap, <=, 800 + 300);
    a = exact_host_gap(",x-dsp-exact=off", &b);
    g_test_message("without: gap %u", b - a);
    g_assert_cmpuint(b - a, >=, 800);
    g_assert_cmpuint(b - a, <=, 800 + 300);
}

/*
 * A core parked in a poll still gets its timer events: timer 0's compare
 * serves a DMA channel every 20 us and the four words arrive in order while
 * the core spins on a shared flag nobody sets.
 */
static void test_exact_parked_timer_dma(void)
{
    Card c;
    uint32_t prog[0x30] = { 0 }, out[8];
    unsigned i = 0;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 999);
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 3);
    PUT_PP(prog, i, X_DCR_CH(0), DCR(DRS_TIMER0, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    i = exact_wait_word(prog, i, SHARED_FLAG);
    prog[DATA_AT - 0x100 + 0] = 0xa1a1a1;
    prog[DATA_AT - 0x100 + 1] = 0xb2b2b2;
    prog[DATA_AT - 0x100 + 2] = 0xc3c3c3;
    prog[DATA_AT - 0x100 + 3] = 0xd4d4d4;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 4);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 4);
    g_assert_cmphex(out[0], ==, 0xa1a1a1);
    g_assert_cmphex(out[3], ==, 0xd4d4d4);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-parks") - parks0, >, 0);
    card_quit(&c);
}

/*
 * DSP 1 starts timer 0 at level 0 under the reset mask, runs @nops nops,
 * drops the mask and runs 16 INC A into a jump to itself; the compare's
 * handler sends A0, how many INCs ran first.
 */
static uint32_t exact_timer_start_run(const char *extra, unsigned nops)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0x62] = { 0 }, out[4];
    unsigned i = 0x40 - 0x20;

    prog[0] = JMP(0x40);
    prog[0x24 - 0x20] = JSR(0x80);
    PUT_PP(prog, i, X_IPRP, 0x100);
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 10);
    PUT_QQ(prog, i, X_TCSR0, 0x5);              /* TE, TCIE */
    prog[i++] = 0x200013;                       /* clr a */
    for (unsigned n = 0; n < nops; n++) {
        prog[i++] = 0x000000;
    }
    prog[i++] = ANDI_MR(0xfc);
    for (unsigned n = 0; n < 16; n++) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    prog[i] = JMP(0x20 + i);
    i++;
    g_assert_cmpuint(i, <=, 0x80 - 0x20);
    i = 0x80 - 0x20;
    prog[i++] = MOVEP_WR(0x08, X_DTXS);         /* A0 */
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x20, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    card_quit(&c);
    return out[0];
}

/*
 * A timer a core starts inside a stretch raises its compare at its own
 * clock (22 clocks after TE), not where the stretch ends. With 20
 * nops it falls under the mask, and a parked core takes it as a running one.
 */
static void test_exact_timer_start(void)
{
    uint32_t a5, a6, parked, every;

    if (!have_jit()) {
        return;
    }
    a5 = exact_timer_start_run(",x-dsp-exact=on", 5);
    a6 = exact_timer_start_run(",x-dsp-exact=on", 6);
    g_test_message("INC A before the handler: %u after 5 nops, %u after 6",
                   a5, a6);
    g_assert_cmpuint(a5, ==, 13);
    g_assert_cmpuint(a6, ==, 12);
    parked = exact_timer_start_run(",x-dsp-exact=on", 20);
    every = exact_timer_start_run(",x-dsp-exact=on,x-dsp-idle-skip=off", 20);
    g_assert_cmpuint(parked, ==, every);
}

/*
 * DSP 1, unmasked, starts timer 0 with TCPR0 @tcpr, runs @nops nops and four
 * INC A into a jump to itself; the compare's handler sends A0.
 */
static unsigned exact_idle_raise_run(const char *extra, unsigned tcpr,
                                     unsigned nops, uint32_t *a0)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0x60] = { 0 };
    unsigned i = 0x40 - 0x20, got;

    prog[0] = JMP(0x40);
    prog[0x24 - 0x20] = JSR(0x60);
    PUT_PP(prog, i, X_IPRP, 0x100);
    prog[i++] = ANDI_MR(0xfc);
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, tcpr);
    PUT_QQ(prog, i, X_TCSR0, 0x5);              /* TE, TCIE */
    prog[i++] = 0x200013;                       /* clr a */
    for (unsigned n = 0; n < nops; n++) {
        prog[i++] = 0x000000;
    }
    for (unsigned n = 0; n < 4; n++) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    prog[i] = JMP(0x20 + i);
    i++;
    g_assert_cmpuint(i, <=, 0x60 - 0x20);
    i = 0x60 - 0x20;
    prog[i++] = MOVEP_WR(0x08, X_DTXS);         /* A0 */
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x20, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    got = dsp_words(&c, 1, a0, 1);
    card_quit(&c);
    return got;
}

/*
 * A compare due where the core's loop is found idle is raised by the refill
 * that ends the run: the core takes it rather than park with it pending.
 */
static void test_exact_idle_raise(void)
{
    static const unsigned cases[][2] = { { 10, 1 }, { 11, 3 } };

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
        uint32_t parked = 0, every = 0;

        g_assert_cmpuint(exact_idle_raise_run(",x-dsp-exact=on", cases[k][0],
                                              cases[k][1], &parked), ==, 1);
        g_assert_cmpuint(exact_idle_raise_run(",x-dsp-exact=on,"
                                              "x-dsp-idle-skip=off",
                                              cases[k][0], cases[k][1],
                                              &every), ==, 1);
        g_assert_cmpuint(parked, ==, every);
    }
}

/*
 * DSP 1, unmasked, points DMA channel 0 (DIE, timer 0 request) at timer 0
 * with TCPR0 @tcpr, the channel set up after TCSR0 or, @dcr_first, before
 * it, then runs 40 INC A; the channel's done handler sends A0.
 */
static uint32_t exact_dcr_timer_run(const char *extra, unsigned tcpr,
                                    bool dcr_first)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0xa0] = { 0 }, out[4];
    unsigned i = 0x40 - 0x10;

    prog[0] = JMP(0x40);
    prog[0x18 - 0x10] = JSR(0xa0);              /* DMA channel 0 done */
    PUT_PP(prog, i, X_IPRP, 0x100);
    PUT_PP(prog, i, X_IPRC, 1 << 12);           /* DMA 0 at level 0 */
    prog[i++] = ANDI_MR(0xfc);
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, tcpr);
    if (!dcr_first) {
        PUT_QQ(prog, i, X_TCSR0, 0x1);          /* TE, no interrupt */
    }
    PUT_PP(prog, i, X_DSR_CH(0), 0x100);
    PUT_PP(prog, i, X_DDR_CH(0), 0x200);
    PUT_PP(prog, i, X_DCO_CH(0), 0);
    PUT_PP(prog, i, X_DCR_CH(0), DCR(DRS_TIMER0, DAM_NONE_NONE, SP_X, SP_P) |
                                 (1u << 22));   /* DIE */
    if (dcr_first) {
        PUT_QQ(prog, i, X_TCSR0, 0x1);
    }
    prog[i++] = 0x200013;                       /* clr a */
    for (unsigned n = 0; n < 40; n++) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    prog[i] = JMP(0x10 + i);
    i++;
    g_assert_cmpuint(i, <=, 0xa0 - 0x10);
    i = 0xa0 - 0x10;
    prog[i++] = MOVEP_WR(0x08, X_DTXS);         /* A0 */
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x10, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    card_quit(&c);
    return out[0];
}

/*
 * A DMA channel a core points at a running timer inside a stretch is served
 * at the compare, 2 INCs per TCPR count, as when it was set up first; the
 * timer started before the MOVEPs compares sooner.
 */
static void test_exact_dcr_timer(void)
{
    uint32_t after[2], first[2];

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < 2; k++) {
        after[k] = exact_dcr_timer_run(",x-dsp-exact=on", 10 + k, false);
        first[k] = exact_dcr_timer_run(",x-dsp-exact=on", 10 + k, true);
    }
    g_test_message("INC A before DMA done: %u %u, channel first %u %u",
                   after[0], after[1], first[0], first[1]);
    g_assert_cmpuint(after[1], ==, after[0] + 2);
    g_assert_cmpuint(first[1], ==, first[0] + 2);
    g_assert_cmpuint(after[0], <, first[0]);
}

/*
 * DSP 1, unmasked, starts ESSI0 in network mode on its own clock with TIE
 * and one word written, runs @nops nops and 40 INC A; the first transmit
 * interrupt's handler stops the port and sends A0.
 */
static uint32_t exact_essi_start_run(const char *extra, unsigned nops)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0xd0] = { 0 }, out[4];
    unsigned i = 0x40 - 0x10;

    prog[0] = JMP(0x40);
    prog[0x36 - 0x10] = JSR(0xc8);              /* ESSI0 transmit */
    PUT_PP(prog, i, X_IPRP, 1 << 2);            /* ESSI0 at level 0 */
    prog[i++] = ANDI_MR(0xfc);
    PUT_QQ(prog, i, X_CRA0, 0x001800);          /* PM 0, two slots */
    PUT_QQ(prog, i, X_CRB0, 0x012020);          /* MOD, TE0, SCKD */
    PUT_QQ(prog, i, X_TX00, 0x5a5a5a);
    PUT_QQ(prog, i, X_CRB0, 0x052020);          /* and TIE */
    prog[i++] = 0x200013;                       /* clr a */
    for (unsigned n = 0; n < nops; n++) {
        prog[i++] = 0x000000;
    }
    for (unsigned n = 0; n < 40; n++) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    prog[i] = JMP(0x10 + i);
    i++;
    g_assert_cmpuint(i, <=, 0xc8 - 0x10);
    i = 0xc8 - 0x10;
    PUT_QQ(prog, i, X_CRB0, 0);                 /* port off */
    prog[i++] = MOVEP_WR(0x08, X_DTXS);         /* A0 */
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x10, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    card_quit(&c);
    return out[0];
}

/*
 * A port a core starts inside a stretch has its first slot one slot after
 * the write, not after the stretch: one nop more is one INC fewer.
 */
static void test_exact_essi_start(void)
{
    uint32_t a[3];

    if (!have_jit()) {
        return;
    }
    for (unsigned n = 0; n < 3; n++) {
        a[n] = exact_essi_start_run(",x-dsp-exact=on", n);
    }
    g_test_message("INC A before the slot: %u %u %u", a[0], a[1], a[2]);
    g_assert_cmpuint(a[0], <, 40);
    g_assert_cmpuint(a[1] + 1, ==, a[0]);
    g_assert_cmpuint(a[2] + 2, ==, a[0]);
    g_assert_cmpuint(exact_essi_start_run(",x-dsp-exact=on,"
                                          "x-dsp-idle-skip=off", 0), ==, a[0]);
}

/*
 * A poller parks on the words it reads and is woken by a change of one of
 * them and by nothing else. A peer writes six other words and the polled
 * word with the value it already has, again and again, and then sets the
 * polled word. The poller sees it, and only the changes of a watched word
 * woke a parked core: the start word and the polled word, a handful. A write
 * that woke every parked core, or woke on an equal value, counts more.
 */
static void test_exact_watch_set(void)
{
    Card c;
    uint32_t pl[0x40] = { 0 }, wr[0x100] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);
    uint64_t wakes;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t wakes0 = hdsp_u64(&c, "x-dsp-word-wakes");
    i = exact_wait_word(pl, i, SHARED_GO);
    i = exact_wait_pp(pl, i, 0xffffe0);
    pl[i++] = MOVEP_IPP(X_DTXS);                    /* tell the host */
    pl[i++] = 0xd0d0d0;
    pl[i++] = DSP_WAIT;
    j = exact_wait_word(wr, j, SHARED_GO);
    for (unsigned n = 0; n < 6; n++) {
        wr[j++] = 0x06b8ab;                         /* rep #3000: the poller */
        wr[j++] = 0;                                /* parked at each burst */
        for (unsigned m = 0; m < 6; m++) {
            j = exact_set_word(wr, j, 0xfff040 + m, 5);
        }
        j = exact_set_word(wr, j, 0xffffe0, 0);     /* the value it has */
    }
    j = exact_set_word(wr, j, 0xffffe0, 1);
    wr[j++] = DSP_WAIT;
    g_assert_cmpuint(j, <, 0x100);

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, pl, i);
    dsp_boot(&c, 1, 0x100, wr, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 2000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    wakes = hdsp_u64(&c, "x-dsp-word-wakes") - wakes0;
    g_test_message("wakes by a changed word %" PRIu64, wakes);
    g_assert_cmpuint(wakes, >, 0);
    g_assert_cmpuint(wakes, <=, 4);
    card_quit(&c);
}

/*
 * A loop that reads two words parks on both, though a peer's sync cuts its
 * passes into several runs: the poller reads W1 and W2 each pass and leaves
 * when W1 is set, while a peer keeps syncing with writes to other words.
 */
static void test_exact_two_word_poll(void)
{
    Card c;
    uint32_t pl[0x40] = { 0 }, wr[0x100] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st), l;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    i = exact_wait_word(pl, i, SHARED_GO);
    l = i;
    pl[i++] = 0x5cf000;                             /* L: move y:W1,a1 */
    pl[i++] = 0xfff060;
    pl[i++] = 0x5df000;                             /* move y:W2,b1 */
    pl[i++] = 0xfff061;
    pl[i] = 0x0acc20;                               /* jset #0,a1,done */
    pl[i + 1] = 0x100 + i + 3;
    pl[i + 2] = 0x0c0000 | (0x100 + l);             /* jmp L */
    i += 3;
    pl[i++] = MOVEP_IPP(X_DTXS);
    pl[i++] = 0xd0d0d0;
    pl[i++] = DSP_WAIT;
    j = exact_wait_word(wr, j, SHARED_GO);
    for (unsigned n = 0; n < 6; n++) {
        wr[j++] = 0x06b8ab;
        wr[j++] = 0;
        for (unsigned m = 0; m < 6; m++) {
            j = exact_set_word(wr, j, 0xfff040 + m, 5);
        }
    }
    j = exact_set_word(wr, j, 0xfff060, 1);
    wr[j++] = DSP_WAIT;
    g_assert_cmpuint(j, <, 0x100);

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, pl, i);
    dsp_boot(&c, 1, 0x100, wr, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 2000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    card_quit(&c);
}

/*
 * A poll preceded in the same run by a timer pin write and an 18-word copy
 * still parks, and watches only its own word: the timer read and the copied
 * words came before the loop began.
 */
static void test_exact_park_after_setup(void)
{
    Card c;
    uint32_t pl[0x80] = { 0 }, wr[0x40] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = 0;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    uint64_t tref0 = hdsp_u64(&c, "x-dsp-park-timer-refused");
    uint64_t pall0 = hdsp_u64(&c, "x-dsp-parks-all");
    uint64_t ww0 = hdsp_u64(&c, "x-dsp-word-wakes");
    for (unsigned n = 0; n < 4; n++) {              /* the others get going */
        st[k++] = 0x06b8ab;                         /* (no timer poll: its */
        st[k++] = 0;                                /* refusals would count) */
    }
    k = exact_set_word(st, k, SHARED_GO, 1);
    st[k++] = DSP_WAIT;
    i = exact_wait_word(pl, i, SHARED_GO);
    pl[i++] = 0x010b2d;                             /* bset #13,x:<<$ffff8b */
    for (unsigned n = 0; n < 18; n++) {
        pl[i++] = 0x5cf000;                         /* move y:$fff100+n,a1 */
        pl[i++] = 0xfff100 + n;
    }
    i = exact_wait_pp(pl, i, 0xffffe0);             /* the poll */
    pl[i++] = MOVEP_IPP(X_DTXS);
    pl[i++] = 0xd0d0d0;
    pl[i++] = DSP_WAIT;
    g_assert_cmpuint(i, <, 0x80);
    j = exact_wait_word(wr, j, SHARED_GO);
    wr[j++] = 0x06b8ab;                             /* rep #3000: it parks */
    wr[j++] = 0;
    j = exact_set_word(wr, j, 0xffffe0, 1);
    wr[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, pl, i);
    dsp_boot(&c, 1, 0x100, wr, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 1500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    g_test_message("parks %" PRIu64 " refused by a timer read %" PRIu64
                   " on any word %" PRIu64,
                   hdsp_u64(&c, "x-dsp-parks") - parks0,
                   hdsp_u64(&c, "x-dsp-park-timer-refused") - tref0,
                   hdsp_u64(&c, "x-dsp-parks-all") - pall0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-park-timer-refused") - tref0, ==, 0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-parks-all") - pall0, ==, 0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-word-wakes") - ww0, <=, 3);
    card_quit(&c);
}

/*
 * The edge from DSP 0's TIO1 reaches a parked DSP 3 at DSP 0's time, not at
 * the end of the scheduler's slice: DSP 3 spins on a word nobody sets with
 * IRQC enabled, and its handler reads its own timer.
 */
static void test_exact_irqc_parked(void)
{
    Card c;
    uint32_t d0[0x30] = { 0 }, d3[0x100] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    k = exact_starter(st);
    i = exact_wait_word(d0, i, SHARED_GO);
    i = exact_prologue(d0, i);
    i = exact_wait_count(d0, i, 10);
    PUT_QQ(d0, i, X_TCSR1, 0x000800);
    PUT_QQ(d0, i, X_TCSR1, 0x002800);
    d0[i++] = DSP_WAIT;
    /* The IRQC vector (P:$14) calls the handler at $1c0. */
    d3[j++] = 0x54f400;                             /* move #jsr,a1 */
    d3[j++] = 0x0bf080;
    d3[j++] = 0x07708c;                             /* movem a1,p:$14 */
    d3[j++] = 0x14;
    d3[j++] = 0x54f400;
    d3[j++] = 0x1c0;
    d3[j++] = 0x07708c;                             /* movem a1,p:$15 */
    d3[j++] = 0x15;
    PUT_PP(d3, j, X_IPRC, 0x17f);
    d3[j++] = ANDI_MR(0xfc);
    j = exact_wait_word(d3, j, SHARED_GO);
    j = exact_prologue(d3, j);
    j = exact_wait_pp(d3, j, 0xffffe0);             /* parks here */
    d3[j++] = DSP_WAIT;
    g_assert_cmpuint(j, <, 0xc0);
    j = 0xc0;
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);            /* the handler, at $1c0 */
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j++] = 0x000004;                             /* rti */

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 3, 0x100, d3, j);
    dsp_boot(&c, 2, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), >=, 1);
    g_test_message("a parked DSP 3 took the edge at count %u", out[0]);
    g_assert_cmpuint(out[0], >=, 1024 - 8);
    g_assert_cmpuint(out[0], <=, 1024 + 80);
    card_quit(&c);
}

/*
 * Card time is never skipped. With a 20 us step against 100 us slices the
 * card cannot keep up with virtual time: what it does not run becomes lag,
 * and the DSPs' clock still equals card time, which is virtual time less the
 * lag. Dropping the excess instead would leave the DSPs behind with no lag.
 */
static void card_lag_run(const char *extra, uint64_t *lag, double *dsp_ms)
{
    Card c = card_start(FW_PROXY, extra);
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    uint64_t l0, k0, k1;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, busy, ARRAY_SIZE(busy));
    qtest_clock_step(c.qts, 100 * 1000);
    l0 = hdsp_u64(&c, "x-card-lag-ns");
    k0 = hdsp_u64(&c, "x-dsp-exact-clk");
    qtest_clock_step(c.qts, 5 * 1000 * 1000);
    *lag = hdsp_u64(&c, "x-card-lag-ns") - l0;
    k1 = hdsp_u64(&c, "x-dsp-exact-clk");
    *dsp_ms = (k1 - k0) / 80000.0;                  /* 80 MHz */
    card_quit(&c);
}

static void test_card_lag(void)
{
    uint64_t lag;
    double dsp_ms;

    if (!have_jit()) {
        return;
    }
    card_lag_run(",x-dsp-exact=on", &lag, &dsp_ms);
    g_test_message("default step: lag %" PRIu64 " ns, DSPs ran %.3f ms",
                   lag, dsp_ms);
    g_assert_cmpuint(lag, ==, 0);
    g_assert_cmpfloat(fabs(dsp_ms - 5.0), <, 0.2);
    card_lag_run(",x-dsp-exact=on,x-card-max-step-ns=20000", &lag, &dsp_ms);
    g_test_message("20 us step: lag %" PRIu64 " ns, DSPs ran %.3f ms",
                   lag, dsp_ms);
    g_assert_cmpuint(lag, >, 2500 * 1000);
    g_assert_cmpfloat(fabs(dsp_ms + lag / 1e6 - 5.0), <, 0.2);
}

/*
 * A core woken by a write made while a peer waits at a later access is not
 * left behind that access. DSP 0 parks polling W1 and then reads W2; DSP 3
 * sets W1 at count 1024 and DSP 2 sets W2 about 64 counts later. DSP 2 runs
 * first, so its wait for DSP 3 is where DSP 0 wakes: DSP 0 must still read
 * W2 before DSP 2's write, for several gaps between the two writes.
 */
static void exact_wake_behind_run(unsigned rep)
{
    Card c;
    uint32_t c0[0x20] = { 0 }, a2[0x20] = { 0 }, b3[0x20] = { 0 };
    uint32_t st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, l = 0, k;

    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    k = exact_starter(st);
    i = exact_wait_word(c0, i, SHARED_GO);
    i = exact_prologue(c0, i);
    i = exact_wait_word(c0, i, 0xfff030);
    c0[i++] = 0x5cf000;                             /* move y:W2,a1 */
    c0[i++] = 0xfff031;
    c0[i++] = MOVEP_WR(REG_A1, X_DTXS);
    c0[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
    c0[i++] = MOVEP_WR(REG_A1, X_DTXS);
    c0[i++] = DSP_WAIT;
    j = exact_wait_word(a2, j, SHARED_GO);
    j = exact_prologue(a2, j);
    j = exact_wait_count(a2, j, 10);
    a2[j++] = 0x0600a0 | ((rep & 0xff) << 8) | (rep >> 8);   /* rep #rep */
    a2[j++] = 0;
    j = exact_set_word(a2, j, 0xfff031, 0x222222);
    a2[j++] = DSP_WAIT;
    l = exact_wait_word(b3, l, SHARED_GO);
    l = exact_prologue(b3, l);
    l = exact_wait_count(b3, l, 10);
    l = exact_set_word(b3, l, 0xfff030, 1);
    b3[l++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, c0, i);
    dsp_boot(&c, 2, 0x100, a2, j);
    dsp_boot(&c, 3, 0x100, b3, l);
    dsp_boot(&c, 1, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_test_message("W2 written %u clocks later: DSP 0 read 0x%06x at count "
                   "%u, parks %" PRIu64 ", word wakes %" PRIu64, rep,
                   out[0], out[1],
                   hdsp_u64(&c, "x-dsp-parks"),
                   hdsp_u64(&c, "x-dsp-word-wakes"));
    g_assert_cmpuint(out[1], <, 1024 + 60);
    g_assert_cmphex(out[0], ==, 0);
    card_quit(&c);
}

static void test_exact_wake_behind_waiter(void)
{
    if (!have_jit()) {
        return;
    }
    for (unsigned rep = 128; rep < 1700; rep += 300) {
        exact_wake_behind_run(rep);
    }
}

/*
 * A woken poller resumes in the first pass whose read follows the write.
 * Core 1 reads the flag at the start of a pass about 400 clocks long; core 0
 * sets it at count 1024. Resuming in the pass that began before the write
 * reads the flag up to a pass early, as low as count 824.
 */
static uint32_t exact_wake_pass_run(unsigned rep)
{
    Card c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    uint32_t a[0x20] = { 0 }, b[0x20] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st), l;

    i = exact_wait_word(a, i, SHARED_GO);
    i = exact_prologue(a, i);
    i = exact_wait_count(a, i, 10);
    i = exact_set_word(a, i, SHARED_FLAG, 1);
    a[i++] = DSP_WAIT;
    j = exact_wait_word(b, j, SHARED_GO);
    j = exact_prologue(b, j);
    l = j;
    b[j++] = 0x5cf000;                              /* L: move y:flag,a1 */
    b[j++] = SHARED_FLAG;
    b[j] = 0x0acc20;                                /* jset #0,a1,done */
    b[j + 1] = 0x100 + j + 5;
    j += 2;
    b[j++] = 0x0600a0 | ((rep & 0xff) << 8) | (rep >> 8);   /* rep #rep */
    b[j++] = 0;                                     /* nop */
    b[j++] = 0x0c0000 | (0x100 + l);                /* jmp L */
    b[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, a, i);
    dsp_boot(&c, 1, 0x100, b, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    exact_parks = hdsp_u64(&c, "x-dsp-parks") - parks0;
    card_quit(&c);
    return out[0];
}

static void test_exact_wake_pass(void)
{
    if (!have_jit()) {
        return;
    }
    /* Pass lengths that put the write at different points in a pass. */
    for (unsigned rep = 397; rep <= 405; rep += 4) {
        uint32_t seen = exact_wake_pass_run(rep);

        g_test_message("pass of %u: flag seen at count %u, %" PRIu64
                       " parks", rep, seen, exact_parks);
        g_assert_cmpuint(exact_parks, >, 0);
        g_assert_cmpuint(seen, >=, 1024 - 8);
        g_assert_cmpuint(seen, <=, 1024 + rep / 2 + 40);
    }
}

/*
 * A parked poller's own slots fire without waking it: DSP 2 runs ESSI0 in
 * network mode, ten slots a frame and no interrupts, while it polls a word
 * DSP 0 sets after about 0.8 ms. It still sees the write, and the wakes stay
 * a handful rather than one a slot (about 400 in that time).
 */
static void test_exact_slots_while_parked(void)
{
    Card c;
    uint32_t pl[0x30] = { 0 }, wr[0x30] = { 0 }, out[4];
    unsigned i = 0, j = 0;
    uint64_t wakes;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t wakes0 = hdsp_u64(&c, "x-dsp-wakes");
    uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
    PUT_QQ(pl, i, X_CRA0, 0x180000 | (9 << 12));    /* ten slots a frame */
    PUT_QQ(pl, i, X_TSMA0, 0xffff);
    PUT_QQ(pl, i, X_CRB0, 0x012000);                /* TE0, network */
    i = exact_wait_word(pl, i, SHARED_FLAG);
    pl[i++] = MOVEP_IPP(X_DTXS);
    pl[i++] = 0xd0d0d0;
    pl[i++] = DSP_WAIT;
    j = exact_prologue(wr, j);
    j = exact_wait_count(wr, j, 15);
    j = exact_set_word(wr, j, SHARED_FLAG, 1);
    wr[j++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0x100, pl, i);
    dsp_boot(&c, 0, 0x100, wr, j);
    qtest_clock_step(c.qts, 1500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    wakes = hdsp_u64(&c, "x-dsp-wakes") - wakes0;
    g_test_message("wakes %" PRIu64 ", parks %" PRIu64, wakes,
                   hdsp_u64(&c, "x-dsp-parks") - parks0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-parks") - parks0, >, 0);
    g_assert_cmpuint(wakes, <, 10);
    card_quit(&c);
}

/*
 * A register-addressed read at the end of a long block is ordered at its own
 * clock, not the block's start: core 1 reads the flag through R0 after a
 * REP of 2400 clocks, past core 0's write at count 1024.
 */
static void test_exact_access_clock(void)
{
    Card c;
    uint32_t a[0x20] = { 0 }, b[0x20] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    k = exact_starter(st);
    i = exact_wait_word(a, i, SHARED_GO);
    i = exact_prologue(a, i);
    i = exact_wait_count(a, i, 10);
    i = exact_set_word(a, i, SHARED_FLAG, 1);
    a[i++] = DSP_WAIT;
    j = exact_wait_word(b, j, SHARED_GO);
    b[j++] = 0x60f400;                              /* move #flag,r0 */
    b[j++] = SHARED_FLAG;
    j = exact_prologue(b, j);
    b[j++] = 0x0660a9;                              /* rep #2400 */
    b[j++] = 0;                                     /* nop */
    b[j++] = 0x5ce000;                              /* move y:(r0),a1 */
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, a, i);
    dsp_boot(&c, 1, 0x100, b, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 2);
    g_test_message("core 1 read 0x%06x, then count %u", out[0], out[1]);
    g_assert_cmpuint(out[1], >, 1024 + 100);
    g_assert_cmphex(out[0], ==, 1);
    card_quit(&c);
}

/*
 * A stretch that ends at a frame sync steps only the instructions of the
 * one block that does not fit before it: a loop of eleven-clock blocks
 * steps under eleven instructions a frame, 96 frames in 2 ms.
 */
static void test_exact_fit_steps(void)
{
    Card c;
    uint32_t prog[16];
    unsigned i = 0;
    uint64_t steps;

    if (!have_jit()) {
        return;
    }
    while (i < 8) {
        prog[i++] = 0x000008;                       /* inc a */
    }
    prog[i++] = JMP(0x100);
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    steps = hdsp_u64(&c, "x-dsp-steps");
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    steps = hdsp_u64(&c, "x-dsp-steps") - steps;
    g_test_message("steps in 2 ms: %" PRIu64, steps);
    g_assert_cmpuint(steps, <=, 96 * 11);
    card_quit(&c);
}

static uint64_t dsp_u64(Card *c, unsigned n, const char *prop)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/hdsp/dsp[%u]",
                                            n);
    QDict *r = qtest_qmp(c->qts, "{ 'execute': 'qom-get', 'arguments': "
                         "{ 'path': %s, 'property': %s } }", path, prop);
    uint64_t v;

    g_assert_true(qdict_haskey(r, "return"));
    v = qdict_get_int(r, "return");
    qobject_unref(r);
    return v;
}

/*
 * A run that ends at its goal, not at an event, also ends at the first
 * instruction boundary at or past it: a loop of 48-clock blocks never
 * passes the card's clock by a block.
 */
static void test_exact_goal_fit(void)
{
    Card c;
    uint32_t prog[64];
    unsigned i = 0;
    uint64_t most = 0;

    if (!have_jit()) {
        return;
    }
    while (i < 48) {
        prog[i++] = 0x000008;                       /* inc a */
    }
    prog[i++] = JMP(0x100);
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    for (unsigned n = 0; n < 40; n++) {
        qtest_clock_step(c.qts, 37 * 1000);
        most = MAX(most, dsp_u64(&c, 0, "x-exact-clk") -
                         hdsp_u64(&c, "x-dsp-exact-clk"));
    }
    g_test_message("most a run passed its goal: %" PRIu64 " clocks", most);
    g_assert_cmpuint(most, <, 4);
    card_quit(&c);
}

/*
 * Runs cut at 40 different points of a loop of two blocks compile those two
 * blocks: the instructions after a cut are stepped to the end of the block
 * the cut fell in. Each cut point used to compile a block of its own.
 */
static void test_exact_cut_compiles(void)
{
    Card c;
    uint32_t prog[64];
    unsigned i = 0;
    uint64_t compiles;

    if (!have_jit()) {
        return;
    }
    while (i < 48) {
        prog[i++] = 0x000008;                       /* inc a */
    }
    prog[i++] = JMP(0x100);
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    compiles = dsp_u64(&c, 0, "x-compiles");
    for (unsigned n = 0; n < 40; n++) {
        qtest_clock_step(c.qts, 37 * 1000);
    }
    compiles = dsp_u64(&c, 0, "x-compiles") - compiles;
    g_test_message("blocks compiled: %" PRIu64, compiles);
    g_assert_cmpuint(compiles, <=, 2);
    card_quit(&c);
}

/*
 * A poll loop that falls out of a block a timer event cut is a loop again
 * once it branches back: its passes run compiled, not stepped.
 */
static void test_exact_cut_loop(void)
{
    Card c;
    uint32_t prog[64];
    unsigned i = 0, loop;
    uint64_t steps;

    if (!have_jit()) {
        return;
    }
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 4);
    PUT_QQ(prog, i, X_TCSR0, 0x5);              /* TE, TCIE: an event */
    while (i < 26) {
        prog[i++] = 0x000008;                   /* inc a */
    }
    loop = i;
    prog[i++] = 0x5cf000;                       /* L: move y:$10,a1 */
    prog[i++] = 0x10;
    prog[i++] = 0x0acc00;                       /* jclr #0,a1,L */
    prog[i++] = 0x100 + loop;
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 100 * 1000);
    steps = hdsp_u64(&c, "x-dsp-steps");
    qtest_clock_step(c.qts, 1000 * 1000);
    steps = hdsp_u64(&c, "x-dsp-steps") - steps;
    g_test_message("steps in 1 ms of polling: %" PRIu64, steps);
    g_assert_cmpuint(steps, <, 100);
    card_quit(&c);
}

/*
 * Four cores trade timer counts through the shared RAM at different paces,
 * DSP 0 drives IRQC edges into DSP 3's loop, then three park until DSP 0 is
 * done: what each saw, and each core's clock mid-run, are the same on one,
 * two and four worker threads.
 */
#define SHARED_GO2      0xfff011u

#define WORKER_SAMPLES  8

static uint64_t exact_workers_opt(unsigned workers, const char *opt,
                                  uint32_t out[4][4],
                                  uint64_t clk[WORKER_SAMPLES][4])
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,"
                                             "x-dsp-workers=%u%s", workers,
                                             opt);
    uint64_t slices, slices0, clk0[4];
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[4][0x40] = { { 0 } };
    unsigned len[4];

    slices0 = hdsp_u64(&c, "x-dsp-card-slices");
    for (unsigned n = 0; n < 4; n++) {
        clk0[n] = dsp_u64(&c, n, "x-exact-clk");
    }

    for (unsigned n = 0; n < 4; n++) {
        uint32_t *p = prog[n], loop, pace = 17 + 13 * n;
        unsigned i = 0;

        if (n == 3) {
            PUT_PP(p, i, X_IPRC, 0x17f);            /* IRQC, edge */
            p[i++] = ANDI_MR(0xfc);
            i = exact_prologue(p, i);
            i = exact_wait_count(p, i, 12);
            i = exact_set_word(p, i, SHARED_GO, 1);
        } else {
            i = exact_wait_word(p, i, SHARED_GO);
            i = exact_prologue(p, i);
        }
        loop = 0x100 + i;
        p[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
        p[i++] = 0x5c7000;                          /* move a1,y:own */
        p[i++] = 0xfff040 + n;
        p[i++] = 0x5cf000;                          /* move y:next,a1 */
        p[i++] = 0xfff040 + (n + 1) % 4;
        p[i++] = 0x5c7000;                          /* move a1,y:seen */
        p[i++] = 0xfff048 + n;
        p[i++] = 0x0600a0 | (pace << 8);            /* rep #pace */
        p[i++] = 0;                                 /* nop */
        if (n == 0) {
            PUT_QQ(p, i, X_TCSR1, 0x000800);        /* TIO1 low, then high: */
            PUT_QQ(p, i, X_TCSR1, 0x002800);        /* an edge into IRQC */
        }
        p[i++] = JCLR_QQ(13, X_TCR0);
        p[i++] = loop;
        if (n == 0) {
            i = exact_set_word(p, i, SHARED_GO2, 1);
        } else {
            i = exact_wait_word(p, i, SHARED_GO2);
        }
        p[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = 0x5cf000;
        p[i++] = 0xfff048 + (n + 2) % 4;
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = 0x5cf000;
        p[i++] = 0xfff040 + (n + 3) % 4;
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = DSP_WAIT;
        g_assert_cmpuint(i, <=, 0x40);
        len[n] = i;
    }
    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    for (unsigned n = 0; n < 4; n++) {
        dsp_boot(&c, n, 0x100, prog[n], len[n]);
    }
    for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
        qtest_clock_step(c.qts, 30 * 1000);
        for (unsigned n = 0; n < 4; n++) {
            clk[k][n] = dsp_u64(&c, n, "x-exact-clk") - clk0[n];
        }
    }
    /* Keep total step a multiple of 100 us so pooled reps keep clock phase. */
    qtest_clock_step(c.qts, 360 * 1000);
    for (unsigned n = 0; n < 4; n++) {
        g_assert_cmpuint(dsp_words(&c, n, out[n], 4), ==, 3);
    }
    g_test_message("%u workers: parks %" PRIu64 ", wakes %" PRIu64, workers,
                   hdsp_u64(&c, "x-dsp-parks"), hdsp_u64(&c, "x-dsp-wakes"));
    slices = hdsp_u64(&c, "x-dsp-card-slices") - slices0;
    card_quit(&c);
    return slices;
}

static void exact_workers_run(unsigned workers, uint32_t out[4][4],
                              uint64_t clk[WORKER_SAMPLES][4])
{
    exact_workers_opt(workers, "", out, clk);
}

static void test_exact_workers(void)
{
    uint32_t one[4][4] = { { 0 } }, more[4][4] = { { 0 } };
    uint64_t clk1[WORKER_SAMPLES][4], clk[WORKER_SAMPLES][4];

    if (!have_jit()) {
        return;
    }
    exact_workers_run(1, one, clk1);
    for (unsigned n = 0; n < 4; n++) {
        g_test_message("DSP %u: clocks %" PRIu64 " .. %" PRIu64 ", saw %06x "
                       "%06x %06x", n, clk1[0][n], clk1[WORKER_SAMPLES - 1][n],
                       one[n][0], one[n][1], one[n][2]);
    }
    for (unsigned w = 2; w <= 4; w += 2) {
        for (unsigned rep = 0; rep < 3; rep++) {
            exact_workers_run(w, more, clk);
            for (unsigned n = 0; n < 4; n++) {
                for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
                    g_assert_cmpuint(clk[k][n], ==, clk1[k][n]);
                }
                for (unsigned k = 0; k < 3; k++) {
                    g_assert_cmphex(more[n][k], ==, one[n][k]);
                }
            }
        }
    }
}

/*
 * The same exchange with the cores mapped to threads other ways: DSP 3 apart
 * from its IRQC's driver, and three threads.
 */
static void test_exact_worker_map(void)
{
    static const char *const map[] = {
        ",x-dsp-workers=2,x-dsp-worker-map=0011",
        ",x-dsp-workers=2,x-dsp-worker-map=0101",
        ",x-dsp-workers=3,x-dsp-worker-map=0120",
    };
    uint32_t ref[4][4] = { { 0 } }, out[4][4] = { { 0 } };
    uint64_t clk0[WORKER_SAMPLES][4], clk[WORKER_SAMPLES][4];

    if (!have_jit()) {
        return;
    }
    exact_workers_opt(1, "", ref, clk0);
    for (unsigned m = 0; m < ARRAY_SIZE(map); m++) {
        /* The option string sets the count: give it after the default 1. */
        exact_workers_opt(1, map[m], out, clk);
        for (unsigned n = 0; n < 4; n++) {
            for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
                g_assert_cmpuint(clk[k][n], ==, clk0[k][n]);
            }
            for (unsigned k = 0; k < 3; k++) {
                g_assert_cmphex(out[n][k], ==, ref[n][k]);
            }
        }
    }
}

/* Worker counts and maps that place no core, or not every one, are refused. */
static void test_exact_workers_refused(void)
{
    static const char *const bad[] = {
        "x-dsp-workers=0", "x-dsp-workers=2,x-dsp-worker-map=0130",
        "x-dsp-workers=2,x-dsp-worker-map=01xx",
        "x-dsp-workers=2,x-dsp-worker-map=011",
        "x-dsp-workers=2,x-dsp-worker-map=01100",
    };
    Image img = { FW_PROXY, SISR_BOOT_ROM };
    g_autofree char *flash = NULL;

    if (!have_jit()) {
        return;
    }
    flash = flash_file(&img);
    for (unsigned k = 0; k < ARRAY_SIZE(bad); k++) {
        g_autofree char *props = g_strdup_printf(",flash-image=%s,"
                                                 "dsp-engine=jit,"
                                                 "x-dsp-exact=on,%s",
                                                 flash, bad[k]);

        realize_fails(props, "x-dsp-worker");
    }
    unlink(flash);
}

/*
 * The same exchange with its slices on the card's thread, against the main
 * loop: what the cores saw and their clocks are equal.
 */
static void test_exact_card_thread(void)
{
    uint32_t ref[4][4] = { { 0 } }, out[4][4] = { { 0 } };
    uint64_t clk0[WORKER_SAMPLES][4], clk[WORKER_SAMPLES][4];

    if (!have_jit()) {
        return;
    }
    g_assert_cmpuint(exact_workers_opt(1, ",x-dsp-card-thread=off", ref, clk0),
                     ==, 0);
    for (unsigned w = 1; w <= 4; w *= 4) {
        g_assert_cmpuint(exact_workers_opt(w, ",x-dsp-card-thread=on", out,
                                           clk), >, 0);
        for (unsigned n = 0; n < 4; n++) {
            for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
                g_assert_cmpuint(clk[k][n], ==, clk0[k][n]);
            }
            for (unsigned k = 0; k < 3; k++) {
                g_assert_cmphex(out[n][k], ==, ref[n][k]);
            }
        }
    }
}

/*
 * x-dsp-order-window: four cores pass timer counts round a ring, each word
 * handed over by a REQ/ACK pair of flags, as the final monitors' frame
 * exchange does. The data words are checked, the flags strict, and no
 * access slips: what each core saw and its clock at eight points are those
 * of strict order.
 */
#define ORDER_DATA      0xfff100u
#define ORDER_REQ       0xfff110u
#define ORDER_ACK       0xfff120u
#define ORDER_SEEN      0xfff130u
#define ORDER_W         0xfff150u
#define REP_NOP(p, i, n) \
    do { (p)[(i)++] = 0x0600a0 | (((n) & 0xff) << 8) | ((n) >> 8); \
         (p)[(i)++] = 0; } while (0)

/* Poll shared word @addr until bit 0 is @set. */
static unsigned order_wait(uint32_t *p, unsigned i, uint32_t addr, bool set)
{
    p[i] = 0x5cf000;                                /* L: move y:addr,a1 */
    p[i + 1] = addr;
    p[i + 2] = set ? 0x0acc00 : 0x0acc20;           /* jclr/jset #0,a1,L */
    p[i + 3] = 0x100 + i;
    return i + 4;
}

/*
 * DSP 3 takes IRQC through a long vector, so its handler runs masked and may
 * pass DSP 0's bound. DSP 0 raises an edge, then a second @delay clocks
 * later, near the RTI that ends the handler it started. DSP 3 adds TCR0 at
 * each handler entry to B and reports the sum and the last entry.
 */
static void exact_irqc_gate_run(unsigned delay, uint32_t *sum, uint32_t *last)
{
    Card c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint32_t d0[0x40] = { 0 }, d3[0x100] = { 0 }, out[4] = { 0 };
    unsigned i = 0, j = 0, h, loop;

    i = exact_wait_word(d0, i, SHARED_GO);
    i = exact_prologue(d0, i);
    for (unsigned k = 0; k < 2; k++) {
        PUT_QQ(d0, i, X_TCSR1, 0x000800);
        PUT_QQ(d0, i, X_TCSR1, 0x002800);           /* TIO1 rises */
        REP_NOP(d0, i, k ? 400 : delay);
    }
    i = exact_set_word(d0, i, SHARED_FLAG, 1);
    d0[i++] = 0x000008;                             /* inc a */
    d0[i] = JMP(0x100 + i - 1);                     /* busy: not parked */
    i++;

    d3[j++] = 0x54f400;                             /* move #jsr,a1 */
    d3[j++] = JSR_LONG;
    d3[j++] = 0x07708c;                             /* movem a1,p:$14 */
    d3[j++] = 0x14;
    d3[j++] = 0x54f400;                             /* move #handler,a1 */
    h = j++;
    d3[j++] = 0x07708c;                             /* movem a1,p:$15 */
    d3[j++] = 0x15;
    d3[j++] = 0x20001b;                             /* clr b */
    PUT_PP(d3, j, X_IPRC, 0x17f);                   /* IRQC, edge, level 0 */
    d3[j++] = ANDI_MR(0xfc);
    j = exact_prologue(d3, j);
    j = exact_wait_count(d3, j, 10);
    j = exact_set_word(d3, j, SHARED_GO, 1);
    loop = 0x100 + j;
    d3[j++] = 0x4cf000;                             /* move y:flag,x0 */
    d3[j++] = SHARED_FLAG;
    d3[j++] = 0x0ac400;                             /* jclr #0,x0,loop */
    d3[j++] = loop;
    d3[j++] = MOVEP_WR(0x0d, X_DTXS);               /* b1, then a1 */
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j] = JMP(0x100 + j);
    j++;
    d3[h] = 0x100 + j;                              /* the handler, at I=1 */
    d3[j++] = 0x200013;                             /* clr a */
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d3[j++] = 0x200018;                             /* add a,b */
    for (unsigned k = 0; k < 40; k++) {
        d3[j++] = 0;                                /* nop */
    }
    REP_NOP(d3, j, 30);
    for (unsigned k = 0; k < 40; k++) {
        d3[j++] = 0;
    }
    d3[j++] = DSP_RTI;
    g_assert_cmpuint(j, <=, ARRAY_SIZE(d3));

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 3, 0x100, d3, j);
    qtest_clock_step(c.qts, 200 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 2);
    *sum = out[0];
    *last = out[1];
    card_quit(&c);
}

/*
 * The entry times are the strict engine's, from before DSP 3 could pass
 * DSP 0's bound: up to 122 the second edge waits for the RTI, from 123 the
 * handler starts after it.
 */
static void test_exact_irqc_gate(void)
{
    static const uint32_t ref[] = {
        1112, 1112, 1112, 1112, 1112, 1112, 1112, 1114, 1114, 1114, 1115, 1115,
    };

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < ARRAY_SIZE(ref); k++) {
        uint32_t sum, last;

        exact_irqc_gate_run(116 + k, &sum, &last);
        g_test_message("delay %u: entries at %u and %u", 116 + k, sum - last,
                       last);
        g_assert_cmpuint(sum - last, ==, 1046);
        g_assert_cmpuint(last, ==, ref[k]);
    }
}

/*
 * DSP 3 changes IPRC while past DSP 0's bound: it enables IRQC after an
 * edge (dropped while disabled), disables it while masked after an edge
 * (latched before), or raises IRQC's level in its masked handler before a
 * second edge. DSP 3 reports TCR0 at handler entry as in irqc-gate.
 */
#define IPRC_OFF        0x03fu          /* IRQC disabled */
#define IPRC_L0         0x17fu          /* IRQC edge, level 0 */
#define IPRC_L1         0x1bfu          /* IRQC edge, level 1 */
#define SHARED_READY    0xfff011u

enum { IPRC_ON, IPRC_DROP, IPRC_LEVEL };

static void exact_irqc_iprc_run(unsigned mode, unsigned delay, uint32_t *sum,
                                uint32_t *last)
{
    Card c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint32_t d0[0x40] = { 0 }, d3[0x100] = { 0 }, out[4] = { 0 };
    unsigned i = 0, j = 0, h, loop;
    bool two = mode == IPRC_LEVEL;

    /* DSP 0 starts DSP 3 once ready: a loop reading a timer never parks. */
    i = exact_prologue(d0, i);
    loop = 0x100 + i;
    d0[i++] = MOVEQQ_RD(REG_B0, X_TCR0);
    d0[i++] = 0x5cf000;                             /* move y:ready,a1 */
    d0[i++] = SHARED_READY;
    d0[i++] = 0x0acc00;                             /* jclr #0,a1,loop */
    d0[i++] = loop;
    i = exact_set_word(d0, i, SHARED_GO, 1);
    REP_NOP(d0, i, two ? 100 : delay);
    for (unsigned k = 0; k < (two ? 2 : 1); k++) {
        PUT_QQ(d0, i, X_TCSR1, 0x000800);
        PUT_QQ(d0, i, X_TCSR1, 0x002800);           /* TIO1 rises */
        REP_NOP(d0, i, two && !k ? delay : 400);
    }
    i = exact_set_word(d0, i, SHARED_FLAG, 1);
    d0[i++] = 0x000008;                             /* inc a */
    d0[i] = JMP(0x100 + i - 1);
    i++;

    d3[j++] = 0x54f400;                             /* move #jsr,a1 */
    d3[j++] = JSR_LONG;
    d3[j++] = 0x07708c;                             /* movem a1,p:$14 */
    d3[j++] = 0x14;
    d3[j++] = 0x54f400;                             /* move #handler,a1 */
    h = j++;
    d3[j++] = 0x07708c;                             /* movem a1,p:$15 */
    d3[j++] = 0x15;
    d3[j++] = 0x20001b;                             /* clr b */
    d3[j++] = 0x200013;                             /* clr a */
    PUT_PP(d3, j, X_IPRC, mode == IPRC_ON ? IPRC_OFF : IPRC_L0);
    d3[j++] = mode == IPRC_DROP ? 0x0001f8 : ANDI_MR(0xfc); /* ori #1,mr */
    j = exact_set_word(d3, j, SHARED_READY, 1);
    j = exact_wait_word(d3, j, SHARED_GO);
    j = exact_prologue(d3, j);
    if (mode == IPRC_ON) {
        REP_NOP(d3, j, 200);
        PUT_PP(d3, j, X_IPRC, IPRC_L0);
    } else if (mode == IPRC_DROP) {
        REP_NOP(d3, j, 150);
        PUT_PP(d3, j, X_IPRC, IPRC_OFF);
        REP_NOP(d3, j, 150);
        d3[j++] = ANDI_MR(0xfc);
    }
    loop = 0x100 + j;
    d3[j++] = 0x4cf000;                             /* move y:flag,x0 */
    d3[j++] = SHARED_FLAG;
    d3[j++] = 0x0ac400;                             /* jclr #0,x0,loop */
    d3[j++] = loop;
    d3[j++] = MOVEP_WR(0x0d, X_DTXS);               /* b1, then a1 */
    d3[j++] = MOVEP_WR(REG_A1, X_DTXS);
    d3[j] = JMP(0x100 + j);
    j++;
    d3[h] = 0x100 + j;                              /* the handler, at I=1 */
    d3[j++] = 0x200013;                             /* clr a */
    d3[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    d3[j++] = 0x200018;                             /* add a,b */
    if (two) {
        for (unsigned k = 0; k < 40; k++) {
            d3[j++] = 0;                            /* nop */
        }
        REP_NOP(d3, j, 30);
        for (unsigned k = 0; k < 40; k++) {
            d3[j++] = 0;
        }
        PUT_PP(d3, j, X_IPRC, IPRC_L1);             /* above the mask */
        for (unsigned k = 0; k < 6; k++) {
            d3[j++] = 0;
        }
    }
    d3[j++] = DSP_RTI;
    g_assert_cmpuint(j, <=, ARRAY_SIZE(d3));

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 0, 0x100, d0, i);
    dsp_boot(&c, 3, 0x100, d3, j);
    qtest_clock_step(c.qts, 200 * 1000);
    g_assert_cmpuint(dsp_words(&c, 3, out, 4), ==, 2);
    *sum = out[0];
    *last = out[1];
    card_quit(&c);
}

/* The strict engine's values, before DSP 3 could pass DSP 0's bound. */
static void test_exact_irqc_iprc(void)
{
    static const struct {
        unsigned mode, delay;
        uint32_t sum, last;
    } ref[] = {
        { IPRC_ON, 150, 0, 1 }, { IPRC_ON, 206, 0, 1 },     /* not taken */
        { IPRC_ON, 214, 112, 112 }, { IPRC_ON, 270, 139, 139 },
        { IPRC_DROP, 100, 165, 165 }, { IPRC_DROP, 160, 165, 165 },
        { IPRC_DROP, 170, 0, 1 }, { IPRC_DROP, 260, 0, 1 },
        { IPRC_LEVEL, 40, 176, 123 }, { IPRC_LEVEL, 118, 176, 123 },
        { IPRC_LEVEL, 121, 170, 117 }, { IPRC_LEVEL, 130, 178, 125 },
    };

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < ARRAY_SIZE(ref); k++) {
        uint32_t sum, last;

        exact_irqc_iprc_run(ref[k].mode, ref[k].delay, &sum, &last);
        g_test_message("mode %u delay %u: sum %u, last %u", ref[k].mode,
                       ref[k].delay, sum, last);
        g_assert_cmpuint(sum, ==, ref[k].sum);
        g_assert_cmpuint(last, ==, ref[k].last);
    }
}

/*
 * x-dsp-order-slack: the writer reads another shared word, which lets the
 * reader read the flag ahead of the writer's write and park; the write,
 * at an earlier clock but later on the host, must still wake it.
 */
static uint32_t order_slack_run(const char *extra, unsigned wr, unsigned rd)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t a[0x30] = { 0 }, b[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    i = exact_wait_word(a, i, SHARED_GO);
    i = exact_prologue(a, i);
    i = exact_wait_count(a, i, 10);
    REP_NOP(a, i, 30);
    a[i++] = 0x5cf000;                              /* move y:data,a1 */
    a[i++] = ORDER_DATA;
    REP_NOP(a, i, 30);
    i = exact_set_word(a, i, SHARED_FLAG, 1);
    a[i++] = DSP_WAIT;
    j = exact_wait_word(b, j, SHARED_GO);
    j = exact_prologue(b, j);
    j = exact_wait_count(b, j, 10);
    REP_NOP(b, j, 120);
    j = exact_wait_word(b, j, SHARED_FLAG);
    b[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, wr, 0x100, a, i);
    dsp_boot(&c, rd, 0x100, b, j);
    dsp_boot(&c, 3, 0x100, st, k);
    out[0] = 0;
    dsp_wait_words(&c, rd, out, 1, 50 * 1000, 400 * 1000);
    card_quit(&c);
    return out[0];
}

/*
 * The reader reads the flag about 50 clocks before the writer sets it, in
 * core time. Strict order returns the old word; on one thread slack lets
 * the writer, which a shared read had stopped, set it first.
 */
static uint32_t order_slack_peek(const char *extra, unsigned wr, unsigned rd)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t a[0x30] = { 0 }, b[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    i = exact_wait_word(a, i, SHARED_GO);
    i = exact_prologue(a, i);
    i = exact_wait_count(a, i, 10);
    REP_NOP(a, i, 30);
    a[i++] = 0x5cf000;                              /* move y:data,a1 */
    a[i++] = ORDER_DATA;
    REP_NOP(a, i, 100);
    i = exact_set_word(a, i, SHARED_FLAG, 1);
    a[i++] = DSP_WAIT;
    j = exact_wait_word(b, j, SHARED_GO);
    j = exact_prologue(b, j);
    j = exact_wait_count(b, j, 10);
    REP_NOP(b, j, 80);
    b[j++] = 0x5cf000;                              /* move y:flag,a1 */
    b[j++] = SHARED_FLAG;
    b[j++] = MOVEP_WR(REG_A1, X_DTXS);
    b[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, wr, 0x100, a, i);
    dsp_boot(&c, rd, 0x100, b, j);
    dsp_boot(&c, 3, 0x100, st, k);
    out[0] = 0xffffff;
    dsp_wait_words(&c, rd, out, 1, 50 * 1000, 400 * 1000);
    card_quit(&c);
    return out[0];
}

static void test_order_slack(void)
{
    static const char *const opt[] = {
        "", ",x-dsp-workers=2", ",x-dsp-workers=4",
    };
    uint32_t ref[2];

    if (!have_jit()) {
        return;
    }
    /* Pair wr=0 and wr=1 per configuration so the small JIT pool hits. */
    for (unsigned wr = 0; wr < 2; wr++) {
        ref[wr] = order_slack_run(",x-dsp-exact=on", wr, !wr);
        g_test_message("strict, writer DSP %u: flag seen at count %u", wr,
                       ref[wr]);
        g_assert_cmpuint(ref[wr], >, 1024);
    }
    for (unsigned k = 0; k < ARRAY_SIZE(opt); k++) {
        g_autofree char *x = g_strdup_printf(",x-dsp-exact=on,"
                                             "x-dsp-order-slack=200%s",
                                             opt[k]);
        for (unsigned wr = 0; wr < 2; wr++) {
            uint32_t seen = order_slack_run(x, wr, !wr);

            g_test_message("%s, writer DSP %u: count %u", x, wr, seen);
            g_assert_cmpuint(seen, >=, ref[wr] - 8);
            g_assert_cmpuint(seen, <=, ref[wr] + 200 / 2 + 8);
        }
    }
    for (unsigned wr = 0; wr < 2; wr++) {
        /* One worker is deterministic: only slack lets the write in early. */
        g_assert_cmpuint(order_slack_peek(",x-dsp-exact=on,x-dsp-workers=1",
                                          wr, !wr), ==, 0);
    }
    for (unsigned wr = 0; wr < 2; wr++) {
        g_assert_cmpuint(order_slack_peek(",x-dsp-exact=on,x-dsp-workers=1,"
                                          "x-dsp-order-slack=200", wr, !wr),
                         ==, 1);
    }
    /* Slack never delays DSP 0's edge into DSP 3's IRQC. */
    for (unsigned k = 0; k < ARRAY_SIZE(opt); k++) {
        g_autofree char *x = g_strdup_printf(",x-dsp-exact=on,"
                                             "x-dsp-order-slack=1000%s",
                                             opt[k]);
        uint32_t woke = exact_irqc_time_run(x);

        g_test_message("%s: DSP 3 woke at count %u", x, woke);
        g_assert_cmpuint(woke, >=, 1024 - 8);
        g_assert_cmpuint(woke, <=, 1024 + 60);
    }
}

/* A frame at 48 kHz is 1,667 clocks with about 1,000 spare: no more slack. */
static void test_order_slack_refused(void)
{
    Image img = { FW_PROXY, SISR_BOOT_ROM };
    g_autofree char *flash = NULL;
    g_autofree char *props = NULL;

    if (!have_jit()) {
        return;
    }
    flash = flash_file(&img);
    props = g_strdup_printf(",flash-image=%s,dsp-engine=jit,x-dsp-exact=on,"
                            "x-dsp-order-slack=1001", flash);
    realize_fails(props, "x-dsp-order-slack is at most 1000 clocks");
    unlink(flash);
}

static void order_ring_opt(unsigned window, const char *opt,
                           uint32_t out[4][2], unsigned got[4],
                           uint64_t clk[WORKER_SAMPLES][4], uint64_t *checked)
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,x-dsp-workers=1,"
                                             "x-dsp-order-window=%u%s", window,
                                             opt);
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[4][0x60] = { { 0 } };
    unsigned len[4];

    for (unsigned n = 0; n < 4; n++) {
        uint32_t *p = prog[n], loop;
        unsigned i = 0, prev = (n + 3) % 4, next = (n + 1) % 4;

        if (n == 3) {
            i = exact_prologue(p, i);
            i = exact_wait_count(p, i, 12);
            i = exact_set_word(p, i, SHARED_GO, 1);
        } else {
            i = exact_wait_word(p, i, SHARED_GO);
            i = exact_prologue(p, i);
        }
        loop = 0x100 + i;
        for (unsigned h = 0; h < 2; h++) {
            bool set = !h;

            p[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
            p[i++] = 0x5c7000;                      /* move a1,y:data */
            p[i++] = ORDER_DATA + n;
            REP_NOP(p, i, 40 + 7 * n);
            i = exact_set_word(p, i, ORDER_REQ + n, set);
            i = order_wait(p, i, ORDER_REQ + prev, set);
            REP_NOP(p, i, 24);
            p[i++] = 0x5cf000;                      /* move y:prev's,a1 */
            p[i++] = ORDER_DATA + prev;
            p[i++] = 0x5c7000;                      /* move a1,y:seen */
            p[i++] = ORDER_SEEN + n;
            i = exact_set_word(p, i, ORDER_ACK + n, set);
            i = order_wait(p, i, ORDER_ACK + next, set);
        }
        p[i++] = JCLR_QQ(14, X_TCR0);
        p[i++] = loop;
        p[i++] = 0x5cf000;
        p[i++] = ORDER_SEEN + n;
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = DSP_WAIT;
        g_assert_cmpuint(i, <=, 0x60);
        len[n] = i;
    }
    uint64_t checked0 = hdsp_u64(&c, "x-dsp-order-checked");
    uint64_t slips0 = hdsp_u64(&c, "x-dsp-order-slips");
    uint64_t clk0[4];

    for (unsigned n = 0; n < 4; n++) {
        clk0[n] = dsp_u64(&c, n, "x-exact-clk");
    }
    card_boot(&c);
    for (unsigned n = 0; n < 4; n++) {
        dsp_release(&c, n);
    }
    for (unsigned n = 0; n < 4; n++) {
        dsp_boot(&c, n, 0x100, prog[n], len[n]);
    }
    for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
        qtest_clock_step(c.qts, 60 * 1000);
        for (unsigned n = 0; n < 4; n++) {
            clk[k][n] = dsp_u64(&c, n, "x-exact-clk") - clk0[n];
        }
    }
    qtest_clock_step(c.qts, 400 * 1000);
    for (unsigned n = 0; n < 4; n++) {
        got[n] = dsp_words(&c, n, out[n], 2);
    }
    *checked = hdsp_u64(&c, "x-dsp-order-checked") - checked0;
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-order-slips") - slips0, ==, 0);
    card_quit(&c);
}

static void order_ring_run(unsigned window, uint32_t out[4][2], unsigned got[4],
                           uint64_t clk[WORKER_SAMPLES][4], uint64_t *checked)
{
    order_ring_opt(window, "", out, got, clk, checked);
}

static void test_order_ring(void)
{
    uint32_t ref[4][2] = { { 0 } }, out[4][2] = { { 0 } };
    uint64_t clk0[WORKER_SAMPLES][4], clk[WORKER_SAMPLES][4], checked;
    unsigned got0[4], got[4];

    if (!have_jit()) {
        return;
    }
    order_ring_run(0, ref, got0, clk0, &checked);
    g_assert_cmpuint(checked, ==, 0);
    order_ring_run(1024, out, got, clk, &checked);
    g_test_message("checked accesses %" PRIu64, checked);
    g_assert_cmpuint(checked, >, 1000);
    for (unsigned n = 0; n < 4; n++) {
        g_test_message("DSP %u: clocks %" PRIu64 " .. %" PRIu64 ", %u words "
                       "%06x %06x", n, clk0[0][n], clk0[WORKER_SAMPLES - 1][n],
                       got0[n], ref[n][0], ref[n][1]);
        g_assert_cmpuint(got[n], ==, got0[n]);
        for (unsigned k = 0; k < got0[n]; k++) {
            g_assert_cmphex(out[n][k], ==, ref[n][k]);
        }
        for (unsigned k = 0; k < WORKER_SAMPLES; k++) {
            g_assert_cmpuint(clk[k][n], ==, clk0[k][n]);
        }
    }
}

/*
 * The ring with each core on a thread of its own, and with two threads:
 * checked words, no slip, and the words and clocks of strict order on one.
 */
static const char *const order_workers_opt[] = {
    ",x-dsp-workers=2", ",x-dsp-workers=4",
    ",x-dsp-workers=2,x-dsp-worker-map=0011",
};

static void test_order_workers(void)
{
    uint32_t ref[4][2] = { { 0 } }, out[4][2] = { { 0 } };
    uint64_t clk0[WORKER_SAMPLES][4], clk[WORKER_SAMPLES][4], checked;
    unsigned got0[4], got[4];

    if (!have_jit()) {
        return;
    }
    order_ring_run(0, ref, got0, clk0, &checked);
    for (unsigned k = 0; k < ARRAY_SIZE(order_workers_opt); k++) {
        order_ring_opt(1024, order_workers_opt[k], out, got, clk, &checked);
        g_test_message("%s: checked accesses %" PRIu64, order_workers_opt[k],
                       checked);
        g_assert_cmpuint(checked, >, 1000);
        for (unsigned n = 0; n < 4; n++) {
            g_assert_cmpuint(got[n], ==, got0[n]);
            for (unsigned i = 0; i < got0[n]; i++) {
                g_assert_cmphex(out[n][i], ==, ref[n][i]);
            }
            for (unsigned i = 0; i < WORKER_SAMPLES; i++) {
                g_assert_cmpuint(clk[i][n], ==, clk0[i][n]);
            }
        }
    }
}

/*
 * A racing pair across threads: DSP 1 writes a checked word at count 1024
 * and DSP 2, on another thread, reads it some 40 clocks later in core time;
 * neither waits for the other. x-dsp-order-hold-ns holds each checked
 * access between its look at the word's stamps and its update, so the two
 * overlap in host time. Whichever goes first, the result is strict order's
 * (new value, no slip) or a counted slip that kept the old one; a check the
 * other thread can split gives the old value with no slip.
 */
static uint32_t order_cross_run(const char *opt, uint64_t *slips,
                                uint32_t *after)
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,"
                                             "x-dsp-order-hold-ns=5000000%s",
                                             opt);
    Card c = card_start(FW_PROXY, extra);
    uint64_t slips0 = hdsp_u64(&c, "x-dsp-order-slips");
    uint32_t w[0x30] = { 0 }, r[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    w[i++] = 0x60f400;                              /* move #word,r0 */
    w[i++] = ORDER_W;
    w[i++] = 0x54f400;                              /* move #$2222,a1 */
    w[i++] = 0x002222;
    w[i++] = 0x0650a0;                              /* rep #80 */
    w[i++] = 0x5c6000;                              /* move a1,y:(r0) */
    i = exact_wait_word(w, i, SHARED_GO);
    i = exact_prologue(w, i);
    i = exact_wait_count(w, i, 10);
    i = exact_set_word(w, i, ORDER_W, 0x111111);
    w[i++] = DSP_WAIT;
    j = exact_wait_word(r, j, SHARED_GO);
    r[j++] = 0x60f400;                              /* move #word,r0 */
    r[j++] = ORDER_W;
    j = exact_prologue(r, j);
    j = exact_wait_count(r, j, 10);
    REP_NOP(r, j, 24);
    r[j++] = 0x5ce000;                              /* move y:(r0),a1 */
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    j = exact_wait_count(r, j, 11);
    r[j++] = 0x5ce000;
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    r[j++] = DSP_WAIT;

    card_boot(&c);
    for (unsigned n = 1; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 1, 0x100, w, i);
    dsp_boot(&c, 2, 0x100, r, j);
    dsp_boot(&c, 3, 0x100, st, k);
    g_assert_cmpuint(dsp_wait_words(&c, 2, out, 2, 50 * 1000, 600 * 1000),
                     ==, 2);
    *slips = hdsp_u64(&c, "x-dsp-order-slips") - slips0;
    *after = out[1];
    card_quit(&c);
    return out[0];
}

static void test_order_cross(void)
{
    uint64_t slips;
    uint32_t val, after;
    static const char *const opt[] = {
        ",x-dsp-workers=4,x-dsp-order-window=1024",
        ",x-dsp-workers=2,x-dsp-worker-map=0101,x-dsp-order-window=1024",
    };

    if (!have_jit()) {
        return;
    }
    val = order_cross_run(",x-dsp-workers=1", &slips, &after);
    g_assert_cmphex(val, ==, 0x111111);
    g_assert_cmpuint(slips, ==, 0);
    for (unsigned rep = 0; rep < 4; rep++) {
        val = order_cross_run(opt[rep & 1], &slips, &after);
        g_test_message("%s: read %06x, then %06x; slips %" PRIu64,
                       opt[rep & 1], val, after, slips);
        g_assert_cmphex(after, ==, 0x111111);
        if (val == 0x111111) {
            g_assert_cmpuint(slips, ==, 0);
        } else {
            g_assert_cmphex(val, ==, 0x002222);
            g_assert_cmpuint(slips, ==, 1);
        }
    }
}

/* Card time once the card thread has no slice running or posted. */
static int64_t card_settled(Card *c, int64_t vclock, uint64_t *clk)
{
    for (unsigned i = 0; i < 60000 && !hdsp_u64(c, "x-card-idle"); i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(hdsp_u64(c, "x-card-idle"), ==, 1);
    *clk = hdsp_u64(c, "x-dsp-exact-clk");
    return vclock - (int64_t)hdsp_u64(c, "x-card-lag-ns");
}

/*
 * A park that wakes at once, seen from another thread. DSP 2 writes checked
 * word A just ahead of DSP 1 in core time; DSP 1, slowed by
 * x-dsp-order-hold-ns, finds its poll of A idle, parks, finds the write and
 * wakes, then sets word B, which DSP 2 polls. Both parks fall in a slice's
 * last frame. A bound published as the park's end before that wake let
 * DSP 2 read B past DSP 1's write and park for good (or, reading first,
 * end its thread's slice and leave DSP 1's mail to it untaken). A wake that
 * lost its later pass re-parked every few clocks.
 */
#define PARK_A          0xfff160u
#define PARK_B          0xfff161u

static void test_exact_park_wake(void)
{
    static const char *const opt[] = {
        ",x-dsp-workers=2,x-dsp-worker-map=0101",
        ",x-dsp-workers=4",
    };

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < ARRAY_SIZE(opt); k++) {
        g_autofree char *extra = g_strdup_printf(
            ",x-dsp-exact=on,x-dsp-order-window=1024,"
            "x-dsp-order-hold-ns=5000000%s", opt[k]);
        Card c = card_start(FW_PROXY, extra);
        uint64_t parks0 = hdsp_u64(&c, "x-dsp-parks");
        uint64_t ww0 = hdsp_u64(&c, "x-dsp-word-wakes");
        uint32_t p[0x30] = { 0 }, q[0x30] = { 0 }, out[4];
        unsigned i = 0, j = 0;
        uint64_t clk;

        i = exact_wait_word(p, i, SHARED_GO);
        REP_NOP(p, i, 2950);                        /* to 200 before A */
        REP_NOP(p, i, 2950);
        i = exact_wait_word(p, i, PARK_A);
        i = exact_set_word(p, i, PARK_B, 1);
        p[i++] = MOVEP_WR(REG_A1, X_DTXS);
        p[i++] = DSP_WAIT;
        q[j++] = 0x60f400;                          /* move #A,r0 */
        q[j++] = PARK_A;
        q[j++] = 0x54f400;                          /* move #$2222,a1 */
        q[j++] = 0x002222;
        q[j++] = 0x0650a0;                          /* rep #80: checked */
        q[j++] = 0x5c6000;                          /* move a1,y:(r0) */
        j = exact_set_word(q, j, SHARED_GO, 1);
        REP_NOP(q, j, 3050);                        /* parks in a slice's */
        REP_NOP(q, j, 3050);                        /* last frame */
        j = exact_set_word(q, j, PARK_A, 1);
        j = exact_wait_word(q, j, PARK_B);
        q[j++] = MOVEP_WR(REG_A1, X_DTXS);
        q[j++] = DSP_WAIT;

        card_boot(&c);
        dsp_release(&c, 1);
        dsp_release(&c, 2);
        dsp_boot(&c, 1, 0x100, p, i);
        dsp_boot(&c, 2, 0x100, q, j);
        qtest_clock_step(c.qts, 2 * 1000 * 1000);
        card_settled(&c, 0, &clk);
        g_test_message("%s: clock %" PRIu64 ", word wakes %" PRIu64
                       ", parks %" PRIu64, opt[k], clk,
                       hdsp_u64(&c, "x-dsp-word-wakes") - ww0,
                       hdsp_u64(&c, "x-dsp-parks") - parks0);
        g_assert_cmpuint(clk, >=, 2 * 80 * 1000 - 8000);
        g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
        g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
        /* The wake keeps its later pass: no re-park every few clocks. */
        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-parks") - parks0, <=, 3);
        card_quit(&c);
    }
}

/*
 * Step 100 us, wait for the cores to start, then step @ns. The slice counts
 * itself before it reads card time; a step on the count alone can beat it.
 */
static int64_t card_two_steps(Card *c, int64_t ns)
{
    uint64_t k = hdsp_u64(c, "x-dsp-exact-clk");

    qtest_clock_step(c->qts, 100 * 1000);
    for (unsigned i = 0; i < 20000 && hdsp_u64(c, "x-dsp-exact-clk") == k;
         i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(hdsp_u64(c, "x-dsp-exact-clk"), !=, k);
    return qtest_clock_step(c->qts, ns);
}

/* Within 50 us: when the card thread reads the clock can shift a slice. */
static void card_near(int64_t ns, int64_t us)
{
    g_assert_cmpint(ns, >=, (us - 50) * 1000);
    g_assert_cmpint(ns, <=, (us + 50) * 1000);
}

static void card_next_slice(Card *c, uint64_t s)
{
    for (unsigned i = 0; i < 20000 && hdsp_u64(c, "x-dsp-card-slices") < s;
         i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(hdsp_u64(c, "x-dsp-card-slices"), >=, s);
}

/* DSP 0's checked writes, each held 1 ms, keep a slice running in host time. */
static Card card_slow_start(const char *extra)
{
    g_autofree char *opt = g_strdup_printf(
        ",x-dsp-exact=on,x-iop-sync=off,x-dsp-order-window=1024,"
        "x-dsp-order-hold-ns=1000000%s", extra);
    uint32_t prog[0x20];
    unsigned i = 0;
    Card c;

    i = exact_set_word(prog, i, ORDER_W, 1);
    REP_NOP(prog, i, 100);
    i = exact_set_word(prog, i, ORDER_W, 2);
    REP_NOP(prog, i, 100);
    prog[i++] = JMP(0x100);
    c = card_start(FW_PROXY, opt);
    c.async = true;
    for (unsigned n = 0; n < 20000 && !c.fn0; n++) {
        qtest_clock_step(c.qts, 100 * 1000);
        g_usleep(100);
        c.fn0 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 0));
    }
    g_assert_nonnull(c.fn0);
    c.fn1 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 1));
    c.bar = qpci_iomap(c.fn1, 0, &c.barsize);
    qpci_device_enable(c.fn1);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    return c;
}

/* A host access waits for at most one 200 us piece of card time. */
static void test_card_wait_piece(void)
{
    uint64_t k0, k1, s;
    int64_t c0, c1, v;
    Card c;

    if (!have_jit()) {
        return;
    }
    c = card_slow_start("");
    v = qtest_clock_step(c.qts, 1);

    /* A lagging slice: the access ends it after one piece. */
    c0 = card_settled(&c, v, &k0);
    s = hdsp_u64(&c, "x-dsp-card-slices");
    v = card_two_steps(&c, 10 * 1000 * 1000);
    card_next_slice(&c, s + 2);
    rd(&c, 0x18);
    c1 = card_settled(&c, v, &k1);
    g_test_message("lagging: card +%" PRId64 " ns, cores +%" PRIu64
                   " clocks", c1 - c0, k1 - k0);
    card_near(c1 - c0, 300);
    card_near((k1 - k0) * 25 / 2, 300);

    /* An access behind the 100 us slice: its catch-up runs one piece. */
    c0 = c1;
    k0 = k1;
    v = card_two_steps(&c, 10 * 1000 * 1000);
    rd(&c, 0x18);
    c1 = card_settled(&c, v, &k1);
    g_test_message("access: card +%" PRId64 " ns, cores +%" PRIu64
                   " clocks", c1 - c0, k1 - k0);
    card_near(c1 - c0, 300);
    card_near((k1 - k0) * 25 / 2, 300);

    /* Keeping up: the slice ends at its first piece, and no lag is added. */
    c0 = c1;
    k0 = k1;
    s = hdsp_u64(&c, "x-dsp-card-slices");
    v = card_two_steps(&c, 1000 * 1000);
    card_next_slice(&c, s + 2);
    rd(&c, 0x18);
    c1 = card_settled(&c, v, &k1);
    g_test_message("keeping up: card +%" PRId64 " ns, cores +%" PRIu64
                   " clocks", c1 - c0, k1 - k0);
    card_near(c1 - c0, 1100);
    card_near((k1 - k0) * 25 / 2, 300);
    v = qtest_clock_step(c.qts, 100 * 1000);
    c1 = card_settled(&c, v, &k1);
    card_near(c1 - c0, 1200);
    card_near((k1 - k0) * 25 / 2, 1200);
    card_quit(&c);
}

/*
 * Each host poll of a card that stays behind ends its slice at the piece, so
 * card time advances one piece, not a step; three cores run flat out beside.
 */
static void test_card_wait_piece_poll(void)
{
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    Card c;
    uint64_t k0, k1, s;
    int64_t c0, c1, v;

    if (!have_jit()) {
        return;
    }
    c = card_slow_start(",x-dsp-workers=4");
    for (unsigned d = 1; d < 4; d++) {
        dsp_release(&c, d);
        dsp_boot(&c, d, 0x100, busy, ARRAY_SIZE(busy));
    }
    v = qtest_clock_step(c.qts, 1);
    c1 = card_settled(&c, v, &k1);
    for (unsigned n = 0; n < 4; n++) {
        c0 = c1;
        k0 = k1;
        s = hdsp_u64(&c, "x-dsp-card-slices");
        v = card_two_steps(&c, 10 * 1000 * 1000);
        card_next_slice(&c, s + 2);
        rd(&c, 0x18);
        c1 = card_settled(&c, v, &k1);
        g_test_message("poll %u: card +%" PRId64 " ns, cores +%" PRIu64
                       " clocks", n, c1 - c0, k1 - k0);
        card_near(c1 - c0, 300);
        card_near((k1 - k0) * 25 / 2, 300);
    }
    card_quit(&c);
}

/* Perf only (-m perf): host-clocked, so slices per second depend on load. */
static void test_card_wait_piece_poll_speed(void)
{
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    Card c;
    int64_t t0, last, now;
    uint64_t k0, k1, s0, s1;
    double per;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on,x-iop-sync=off,"
                   "x-dsp-workers=4");
    c.async = true;
    for (unsigned n = 0; n < 20000 && !c.fn0; n++) {
        qtest_clock_step(c.qts, 100 * 1000);
        g_usleep(100);
        c.fn0 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 0));
    }
    g_assert_nonnull(c.fn0);
    c.fn1 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 1));
    c.bar = qpci_iomap(c.fn1, 0, &c.barsize);
    qpci_device_enable(c.fn1);
    for (unsigned d = 0; d < 4; d++) {
        dsp_release(&c, d);
        dsp_boot(&c, d, 0x100, busy, ARRAY_SIZE(busy));
    }
    k0 = hdsp_u64(&c, "x-dsp-exact-clk");
    s0 = hdsp_u64(&c, "x-dsp-card-slices");
    t0 = last = g_get_monotonic_time();
    do {
        now = g_get_monotonic_time();
        qtest_clock_step(c.qts, MAX(now - last, 1) * 1000);
        last = now;
        rd(&c, 0x18);
    } while (now - t0 < 1000 * 1000);
    k1 = hdsp_u64(&c, "x-dsp-exact-clk");
    s1 = hdsp_u64(&c, "x-dsp-card-slices");
    per = (k1 - k0) / 80.0 / MAX(s1 - s0, 1);
    g_test_message("%" PRIu64 " slices, cores %.0f us per slice",
                   s1 - s0, per);
    g_assert_cmpuint(s1 - s0, >, 100);
    g_assert_cmpfloat(per, <, 400);
    card_quit(&c);
}

/*
 * The clock moves 1 ms while a lagging slice runs, then a host access ends
 * it. Without x-card-defer-access the access runs that 1 ms itself; with it
 * the access runs none and the 1 ms becomes lag.
 */
static void test_card_defer_access(void)
{
    if (!have_jit()) {
        return;
    }
    for (unsigned defer = 0; defer < 2; defer++) {
        Card c = card_slow_start(defer ? ",x-card-defer-access=on" : "");
        uint64_t k0, k1, s;
        int64_t c0, c1, v;

        v = qtest_clock_step(c.qts, 1);
        c0 = card_settled(&c, v, &k0);
        s = hdsp_u64(&c, "x-dsp-card-slices");
        card_two_steps(&c, 10 * 1000 * 1000);
        card_next_slice(&c, s + 2);
        v = qtest_clock_step(c.qts, 1000 * 1000);
        rd(&c, 0x18);
        c1 = card_settled(&c, v, &k1);
        g_test_message("defer %u: card +%" PRId64 " ns, cores +%" PRIu64
                       " clocks", defer, c1 - c0, k1 - k0);
        card_near(c1 - c0, defer ? 300 : 1300);
        card_near((k1 - k0) * 25 / 2, defer ? 300 : 1300);
        card_quit(&c);
    }
}

/*
 * A data race on a checked word: DSP 1 writes it at count 1024, DSP 2 reads
 * it at 1152. Each first makes a strict read (counts 768 and 512), so DSP 1
 * waits there while DSP 2 runs on, within the window, to its read. Strict
 * order gives the new value; checked order counts one slip, the read keeps
 * the old value, and the word is strict from then on, so the 200 reads
 * after it are not checked ones.
 */
static uint32_t order_race_run(unsigned window, uint64_t *slips,
                               uint64_t *checked, uint32_t *after)
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,x-dsp-workers=1,"
                                             "x-dsp-order-window=%u", window);
    Card c = card_start(FW_PROXY, extra);
    uint32_t w[0x30] = { 0 }, r[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    w[i++] = 0x60f400;                              /* move #word,r0 */
    w[i++] = ORDER_W;
    w[i++] = 0x54f400;                              /* move #$2222,a1 */
    w[i++] = 0x002222;
    w[i++] = 0x0650a0;                              /* rep #80 */
    w[i++] = 0x5c6000;                              /* move a1,y:(r0) */
    i = exact_wait_word(w, i, SHARED_GO);
    i = exact_prologue(w, i);
    i = exact_wait_count(w, i, 9);
    i = exact_wait_count(w, i, 8);
    i = exact_wait_word(w, i, SHARED_GO);
    i = exact_wait_count(w, i, 10);
    i = exact_set_word(w, i, ORDER_W, 0x111111);
    w[i++] = DSP_WAIT;
    j = exact_wait_word(r, j, SHARED_GO);
    r[j++] = 0x60f400;                              /* move #word,r0 */
    r[j++] = ORDER_W;
    j = exact_prologue(r, j);
    j = exact_wait_count(r, j, 9);
    j = exact_wait_word(r, j, SHARED_GO);
    j = exact_wait_count(r, j, 10);
    j = exact_wait_count(r, j, 7);
    r[j++] = 0x5ce000;                              /* move y:(r0),a1 */
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    j = exact_wait_count(r, j, 11);
    r[j++] = 0x06c8a0;                              /* rep #200 */
    r[j++] = 0x5ce000;                              /* move y:(r0),a1 */
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    r[j++] = DSP_WAIT;

    uint64_t slips0 = hdsp_u64(&c, "x-dsp-order-slips");
    uint64_t checked0 = hdsp_u64(&c, "x-dsp-order-checked");

    card_boot(&c);
    for (unsigned n = 1; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 1, 0x100, w, i);
    dsp_boot(&c, 2, 0x100, r, j);
    dsp_boot(&c, 3, 0x100, st, k);
    g_assert_cmpuint(dsp_wait_words(&c, 2, out, 2, 50 * 1000, 600 * 1000),
                     ==, 2);
    *slips = hdsp_u64(&c, "x-dsp-order-slips") - slips0;
    *checked = hdsp_u64(&c, "x-dsp-order-checked") - checked0;
    *after = out[1];
    card_quit(&c);
    return out[0];
}

static void test_order_slip(void)
{
    uint64_t slips, checked;
    uint32_t val, after;

    if (!have_jit()) {
        return;
    }
    val = order_race_run(0, &slips, &checked, &after);
    g_assert_cmphex(val, ==, 0x111111);
    g_assert_cmpuint(slips, ==, 0);
    val = order_race_run(1024, &slips, &checked, &after);
    g_test_message("window 1024: read %06x, then %06x; slips %" PRIu64
                   ", checked %" PRIu64, val, after, slips, checked);
    g_assert_cmphex(val, ==, 0x002222);
    g_assert_cmphex(after, ==, 0x111111);
    g_assert_cmpuint(slips, ==, 1);
    g_assert_cmpuint(checked, <, 100);
}

/*
 * A writer ahead of its reader: DSP 1 writes a checked word at count 256,
 * DSP 2 reads it at 192 after a strict read at 128. Whichever runs first,
 * DSP 1's write is stored before DSP 2's read, which must still get the
 * value before it, as in strict order.
 */
static uint32_t order_ahead_run(unsigned window)
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,x-dsp-workers=1,"
                                             "x-dsp-order-window=%u", window);
    Card c = card_start(FW_PROXY, extra);
    uint32_t w[0x30] = { 0 }, r[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    w[i++] = 0x60f400;                              /* move #word,r0 */
    w[i++] = ORDER_W;
    w[i++] = 0x54f400;                              /* move #$2222,a1 */
    w[i++] = 0x002222;
    w[i++] = 0x0650a0;                              /* rep #80 */
    w[i++] = 0x5c6000;                              /* move a1,y:(r0) */
    i = exact_wait_word(w, i, SHARED_GO);
    i = exact_prologue(w, i);
    i = exact_wait_count(w, i, 8);
    i = exact_set_word(w, i, ORDER_W, 0x111111);
    w[i++] = DSP_WAIT;
    j = exact_wait_word(r, j, SHARED_GO);
    j = exact_prologue(r, j);
    j = exact_wait_count(r, j, 7);
    j = exact_wait_word(r, j, SHARED_GO);
    j = exact_wait_count(r, j, 6);
    r[j++] = 0x5cf000;                              /* move y:word,a1 */
    r[j++] = ORDER_W;
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    r[j++] = DSP_WAIT;

    uint64_t slips0 = hdsp_u64(&c, "x-dsp-order-slips");
    uint64_t checked0 = hdsp_u64(&c, "x-dsp-order-checked");

    card_boot(&c);
    for (unsigned n = 1; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 1, 0x100, w, i);
    dsp_boot(&c, 2, 0x100, r, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-order-slips") - slips0, ==, 0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-order-checked") - checked0, >=,
                     window ? 1 : 0);
    card_quit(&c);
    return out[0];
}

static void test_order_ahead(void)
{
    if (!have_jit()) {
        return;
    }
    g_assert_cmphex(order_ahead_run(0), ==, 0x002222);
    g_assert_cmphex(order_ahead_run(1024), ==, 0x002222);
}

/*
 * A word a peer polls stays strict however often it is written: from count
 * 256 DSP 1 writes it 100 times, then sets bit 0 at count 1024, while DSP 2
 * polls it, parked by then or, with x-dsp-idle-skip=off, running every
 * pass. Nothing is checked, and DSP 2 leaves its loop at the count it does
 * in strict order.
 */
static uint32_t order_poll_run(unsigned window, const char *skip,
                               uint64_t *checked)
{
    g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,x-dsp-workers=1,"
                                             "x-dsp-order-window=%u%s",
                                             window, skip);
    Card c = card_start(FW_PROXY, extra);
    uint32_t w[0x30] = { 0 }, r[0x30] = { 0 }, st[0x20] = { 0 }, out[4];
    unsigned i = 0, j = 0, k = exact_starter(st);

    i = exact_wait_word(w, i, SHARED_GO);
    w[i++] = 0x60f400;                              /* move #word,r0 */
    w[i++] = ORDER_W;
    w[i++] = 0x54f400;                              /* move #0,a1 */
    w[i++] = 0;
    i = exact_prologue(w, i);
    i = exact_wait_count(w, i, 8);
    w[i++] = 0x0664a0;                              /* rep #100 */
    w[i++] = 0x5c6000;                              /* move a1,y:(r0) */
    i = exact_wait_count(w, i, 10);
    i = exact_set_word(w, i, ORDER_W, 1);
    w[i++] = DSP_WAIT;
    j = exact_wait_word(r, j, SHARED_GO);
    j = exact_prologue(r, j);
    j = order_wait(r, j, ORDER_W, true);
    r[j++] = MOVEQQ_RD(REG_A1, X_TCR0);
    r[j++] = MOVEP_WR(REG_A1, X_DTXS);
    r[j++] = DSP_WAIT;

    uint64_t checked0 = hdsp_u64(&c, "x-dsp-order-checked");
    uint64_t slips0 = hdsp_u64(&c, "x-dsp-order-slips");

    card_boot(&c);
    for (unsigned n = 1; n < 4; n++) {
        dsp_release(&c, n);
    }
    dsp_boot(&c, 1, 0x100, w, i);
    dsp_boot(&c, 2, 0x100, r, j);
    dsp_boot(&c, 3, 0x100, st, k);
    qtest_clock_step(c.qts, 400 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 1);
    *checked = hdsp_u64(&c, "x-dsp-order-checked") - checked0;
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-order-slips") - slips0, ==, 0);
    card_quit(&c);
    return out[0];
}

static void test_order_poll(void)
{
    static const char *const skip[] = { "", ",x-dsp-idle-skip=off" };
    uint64_t checked;

    if (!have_jit()) {
        return;
    }
    for (unsigned s = 0; s < 2; s++) {
        uint32_t ref = order_poll_run(0, skip[s], &checked);
        uint32_t got = order_poll_run(1024, skip[s], &checked);

        g_test_message("%s: left at count %u, checked %" PRIu64,
                       s ? "every pass" : "parked", got, checked);
        g_assert_cmpuint(got, ==, ref);
        g_assert_cmpuint(checked, ==, 0);
    }
}

/*
 * A core polling DSR with a host command pending under its mask, as the
 * Smoke splash leaves DSPs 1 and 3, parks and wakes in the pass whose read
 * follows the host's HF0: its timer count when it leaves the loop is the
 * one it reads when the JIT runs every pass, for host writes at six phases
 * of the pass. 14 NOPs ahead of the read put it late in the pass, so a wake
 * at the pass's start would be a pass late at most of them. With no DMA
 * channel enabled only the host's writes change DSR: frame syncs do not wake.
 */
static void exact_poll_run(const char *extra, int64_t delay_ns,
                           uint32_t *count, uint64_t *blocks, uint64_t *wakes)
{
    Card c = card_start(FW_PROXY, extra);
    uint64_t blocks0 = dsp_u64(&c, 1, "x-blocks");
    uint64_t wakes0 = hdsp_u64(&c, "x-dsp-wakes");
    uint32_t prog[0xa0] = { 0 }, out[4];
    unsigned i = 0x10, loop;

    prog[0] = JMP(0x100);
    prog[0xf4 - 0xf0] = JSR(0x180);             /* HV 0x7a */
    i = exact_prologue(prog, i);
    PUT_PP(prog, i, X_IPRP, 1);
    PUT_PP(prog, i, X_DCTR, 0x100001);          /* HCIE */
    loop = i;
    i += 14;                                    /* nop */
    prog[i++] = JCLR_PP(3, X_DSR);              /* HF0 */
    prog[i++] = 0xf0 + loop;
    prog[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = ANDI_MR(0xfc);
    prog[i] = DSP_WAIT;
    prog[i + 1] = JMP(0xf0 + i);
    g_assert_cmpuint(i + 2, <=, 0x90);
    i = 0x90;
    PUT_PP(prog, i, X_DTXS, 0xbeef);
    prog[i++] = DSP_RTI;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0xf0, prog, i);
    qtest_clock_step(c.qts, 300 * 1000);
    hp_write(&c, 1, HP_HCVR, 0xf5);
    qtest_clock_step(c.qts, delay_ns);
    hp_write(&c, 1, HP_HCTR, 0x900 | 0x08);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 2);
    g_assert_cmphex(out[1], ==, 0xbeef);
    *count = out[0];
    *blocks = dsp_u64(&c, 1, "x-blocks") - blocks0;
    *wakes = hdsp_u64(&c, "x-dsp-wakes") - wakes0;
    card_quit(&c);
}

static void test_exact_poll_skip(void)
{
    uint32_t count[2];
    uint64_t blocks[2], wakes[2];

    if (!have_jit()) {
        return;
    }
    for (unsigned k = 0; k < 6; k++) {
        int64_t delay = 300 * 1000 + 37 * k;

        exact_poll_run(",x-dsp-exact=on", delay, &count[0], &blocks[0],
                       &wakes[0]);
        exact_poll_run(",x-dsp-exact=on,x-dsp-idle-skip=off", delay,
                       &count[1], &blocks[1], &wakes[1]);
        g_test_message("timer count %u, %" PRIu64 " blocks, %" PRIu64
                       " wakes; every pass: %u, %" PRIu64, count[0], blocks[0],
                       wakes[0], count[1], blocks[1]);
        g_assert_cmpuint(count[0], ==, count[1]);
        g_assert_cmpuint(blocks[0] * 10, <, blocks[1]);
        g_assert_cmpuint(wakes[0], <, 10);      /* frame syncs: about 30 */
    }
}

/*
 * Host reads of HCTR, HSTR and HCVR change nothing the core sees: a core
 * polling DSR stays parked through 600 of them, as the i960 polls DSP 3
 * after the Smoke splash, and leaves the loop with the timer count of the
 * reference that runs every pass. Each read used to wake it.
 */
static void exact_host_read_run(const char *extra, uint32_t *count,
                                uint64_t *wakes)
{
    Card c = card_start(FW_PROXY, extra);
    uint64_t wakes0 = hdsp_u64(&c, "x-dsp-wakes");
    Proxy *px = g_new0(Proxy, 1);
    uint32_t prog[0x40] = { 0 }, out[4];
    unsigned i = exact_prologue(prog, 0);

    prog[i] = JCLR_PP(3, X_DSR);                /* HF0 */
    prog[i + 1] = 0x100 + i;
    i += 2;
    prog[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, prog, i);
    qtest_clock_step(c.qts, 300 * 1000);
    for (unsigned n = 0; n < 600; n++) {
        px_hp_read(px, 1, HP_HCTR + 4 * (n % 3));
    }
    px_hp_write(px, 1, HP_HCTR, 0x900 | 0x08);
    px_run(&c, px);
    qtest_clock_step(c.qts, 100 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    *count = out[0];
    *wakes = hdsp_u64(&c, "x-dsp-wakes") - wakes0;
    g_free(px);
    card_quit(&c);
}

static void test_exact_host_read(void)
{
    uint32_t count[2];
    uint64_t wakes[2];

    if (!have_jit()) {
        return;
    }
    exact_host_read_run(",x-dsp-exact=on", &count[0], &wakes[0]);
    exact_host_read_run(",x-dsp-exact=on,x-dsp-idle-skip=off", &count[1],
                        &wakes[1]);
    g_test_message("timer count %u, %" PRIu64 " wakes; every pass: %u",
                   count[0], wakes[0], count[1]);
    g_assert_cmpuint(count[0], ==, count[1]);
    g_assert_cmpuint(wakes[0], <, 10);
}

/*
 * The module streams an image a word at a time, giving up when two HSTR
 * reads in a row show HTRQ clear (-537). A loader core takes each word
 * within a few clocks, so no word is refused. Host writes to DRAM, as
 * Smoke's are, start i960 slices at one instant @delay_ns into the stream,
 * after a slice has already run the i960 and the core 100 us past it.
 */
#define XMIT_WORDS      700

static void xmit_stream_run(const char *extra, int64_t delay_ns)
{
    Card c = card_start(FW_PROXY, extra);
    Proxy *px = g_new0(Proxy, 1);
    uint32_t prog[] = {
        0x200013,                               /* clr a */
        0x20001b,                               /* clr b */
        JCLR_PP(2, X_DSR), 0x102,               /* SRRQ */
        MOVEP_RD(REG_A1, X_DRXR),
        0x000009,                               /* inc b: counts in b0 */
        0x200003,                               /* tst a */
        0x0e2102,                               /* jne $102 */
        MOVEP_WR(REG_B0, X_DTXS),
        DSP_WAIT,
    };
    uint32_t out[4];
    int refused = -1;
    unsigned k;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, prog, ARRAY_SIZE(prog));
    for (k = 0; k <= XMIT_WORDS; k++) {
        px_hp_xmit(px, 1, k < XMIT_WORDS ? k + 1 : 0);
    }
    px_load(&c, px);
    wr(&c, PX_GO_OFF, 1);
    if (delay_ns) {
        qtest_clock_step(c.qts, delay_ns);
    }
    for (k = 0; k < 40; k++) {
        wr(&c, 0x1000, k);                      /* each starts a slice */
    }
    px_wait(&c, px);
    for (k = 0; k <= XMIT_WORDS; k++) {
        if (px->val[k] == PX_REFUSED) {
            refused = k;
            break;
        }
    }
    qtest_clock_step(c.qts, 100 * 1000);
    g_test_message("options '%s', delay %" PRId64 " ns: refused word %d",
                   extra, delay_ns, refused);
    g_assert_cmpint(refused, ==, -1);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    g_assert_cmpuint(out[0], ==, XMIT_WORDS + 1);
    g_free(px);
    card_quit(&c);
}

static void test_dsp_xmit_stream(void)
{
    for (unsigned k = 0; k < 3; k++) {
        xmit_stream_run("", k * 70 * 1000);
#ifdef CONFIG_DSP56300_JIT
        xmit_stream_run(",x-dsp-exact=on", k * 70 * 1000);
#endif
    }
}

/*
 * A timer the model does not count raises no event: Smoke leaves DSP 2's
 * timer 0 enabled in a reserved mode on the prescaler clock. A core polling
 * DSR with it so parks until the host's HF0; a deadline taken from such a
 * timer woke it every 70 clocks.
 */
static void test_exact_uncounted_timer(void)
{
    Card c;
    uint32_t prog[0x40] = { 0 }, out[4];
    unsigned i = 0;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    uint64_t wakes0 = hdsp_u64(&c, "x-dsp-wakes");
    uint64_t refills0 = hdsp_u64(&c, "x-dsp-refills");
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 35);
    PUT_QQ(prog, i, X_TCSR0, 0xcfff8f);         /* TE, mode 8, PCE */
    prog[i] = JCLR_PP(3, X_DSR);                /* HF0 */
    prog[i + 1] = 0x100 + i;
    i += 2;
    PUT_PP(prog, i, X_DTXS, 0xbeef);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 1, HP_HCTR, 0x900 | 0x08);
    qtest_clock_step(c.qts, 100 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xbeef);
    g_test_message("wakes %" PRIu64 ", refills %" PRIu64,
                   hdsp_u64(&c, "x-dsp-wakes") - wakes0,
                   hdsp_u64(&c, "x-dsp-refills") - refills0);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-wakes") - wakes0, <, 10);
    card_quit(&c);
}

/*
 * Network slots keep the sample clock exactly: DSP 2 receives two blocks of
 * 14400 slots at three slots a frame (0.1 s each at 48 kHz) and reads its
 * timer after each; the second took 8000000 clocks, 4000000 counts.
 */
static void test_exact_slot_clock(void)
{
    Card c;
    uint32_t prog[0x40] = { 0 }, out[4];
    unsigned i = 0;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    i = exact_prologue(prog, i);
    PUT_QQ(prog, i, X_CRA0, 0x180000 | (2 << 12));
    PUT_QQ(prog, i, X_RSMA0, 0xffff);
    for (unsigned n = 0; n < 2; n++) {
        PUT_PP(prog, i, X_DSR_CH(1), X_RX0);
        PUT_PP(prog, i, X_DDR_CH(1), 0x400);
        PUT_PP(prog, i, X_DCO_CH(1), 14400 - 1);
        PUT_PP(prog, i, X_DCR_CH(1),
               DCR(DRS_ESSI0_RX, DAM_NONE_NONE, SP_X, SP_X));
        if (!n) {
            PUT_QQ(prog, i, X_CRB0, 0x022000);      /* RE, network */
        }
        prog[i] = JCLR_PP(1, X_DSTR);
        prog[i + 1] = 0x100 + i;
        i += 2;
        prog[i++] = MOVEQQ_RD(REG_A1, X_TCR0);
        prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    }
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0x100, prog, i);
    qtest_clock_step(c.qts, 300 * 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 2, out, 4), ==, 2);
    g_test_message("block ends at counts %u and %u: %d from 4000000",
                   out[0], out[1], (int)(out[1] - out[0] - 4000000));
    g_assert_cmpint(abs((int)(out[1] - out[0] - 4000000)), <=, 4);
    card_quit(&c);
}

/*
 * Timer-driven DMA lands inside a REP at its own times: core 0's REP of
 * 3000 reads X:$21 every pass, and timer 0's compares about 1000 and 2000
 * clocks in copy X:$30, then X:$31, there; the last pass reads the second.
 */
static void test_exact_rep_event(void)
{
    Card c;
    uint32_t prog[0x30] = { 0 }, out[4];
    unsigned i = 0;
    uint64_t steps;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    prog[i++] = 0x54f400;                           /* move #$111111,a1 */
    prog[i++] = 0x111111;
    prog[i++] = 0x543000;                           /* move a1,x:$30 */
    prog[i++] = 0x54f400;                           /* move #$222222,a1 */
    prog[i++] = 0x222222;
    prog[i++] = 0x543100;                           /* move a1,x:$31 */
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 499);
    PUT_PP(prog, i, X_DSR_CH(0), 0x30);
    PUT_PP(prog, i, X_DDR_CH(0), 0x21);
    PUT_PP(prog, i, X_DCO_CH(0), 1);
    PUT_PP(prog, i, X_DCR_CH(0), DCR(DRS_TIMER0, DAM_NONE_INC, SP_X, SP_X));
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    prog[i++] = 0x06b8ab;                           /* rep #3000 */
    prog[i++] = 0x54a100;                           /* move x:$21,a1 */
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    steps = hdsp_u64(&c, "x-dsp-steps");
    qtest_clock_step(c.qts, 400 * 1000);
    steps = hdsp_u64(&c, "x-dsp-steps") - steps;
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_test_message("read 0x%06x, %" PRIu64 " steps", out[0], steps);
    g_assert_cmphex(out[0], ==, 0x222222);
    g_assert_cmpuint(steps, <, 100);                /* resumed compiled */
    card_quit(&c);
}

/*
 * A core whose REP block (3000 clocks) runs past a frame sync is not owed
 * that overrun twice: each stretch makes progress, so 2 ms take about one
 * refill per frame sync and slice (96 + 20), not hundreds that run nothing.
 */
static void test_exact_overrun_once(void)
{
    Card c;
    uint32_t prog[] = { 0x06b8ab, 0x000008, JMP(0x100) }; /* REP #3000, INC A */
    uint64_t refills;

    if (!have_jit()) {
        return;
    }
    c = card_start(FW_PROXY, ",x-dsp-exact=on");
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    refills = hdsp_u64(&c, "x-dsp-refills");
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    refills = hdsp_u64(&c, "x-dsp-refills") - refills;
    g_test_message("refills in 2 ms: %" PRIu64, refills);
    g_assert_cmpuint(refills, <=, 2 * (96 + 20));
    card_quit(&c);
}

/*
 * A reset meets a run suspended mid-access. DSP 0's timer drives DMA into
 * shared RAM, and a DMA write the refill hook fires past the slice's target
 * waits for DSP 1, polling below it, so slices end with DSP 0 suspended
 * inside a block. The reset must end that run before it frees the JIT's
 * code (the crate aborts otherwise); DSP 0 then runs a new program.
 */
static void test_exact_reset_waiting(void)
{
    const uint32_t prog[] = { MOVEP_IPP(X_DTXS), 0xc0ffee, JMP(0x102) };

    if (!have_jit()) {
        return;
    }
    for (unsigned rep = 0; rep < 6; rep++) {
        Card c = card_start(FW_PROXY, ",x-dsp-exact=on,x-dsp-idle-skip=off");
        uint32_t a[0x30] = { 0 }, poll[0x10] = { 0 }, out[4];
        unsigned i = 0, j = exact_wait_word(poll, 0, SHARED_FLAG);

        PUT_QQ(a, i, X_TLR0, 0);
        PUT_QQ(a, i, X_TCPR0, 5);
        PUT_PP(a, i, X_DSR_CH(0), DATA_AT);
        PUT_PP(a, i, X_DDR_CH(0), 0xfff020);
        PUT_PP(a, i, X_DCO_CH(0), 0xffff);
        PUT_PP(a, i, X_DCR_CH(0), DCR(DRS_TIMER0, DAM_NONE_NONE, SP_X, SP_X));
        PUT_QQ(a, i, X_TCSR0, 0x201);                   /* TE, TRM */
        a[i] = JMP(0x100 + i);
        i++;
        a[DATA_AT - 0x100] = 0x123456;
        card_boot(&c);
        dsp_release(&c, 0);
        dsp_release(&c, 1);
        dsp_boot(&c, 1, 0x100, poll, j);
        dsp_boot(&c, 0, 0x100, a, DATA_AT - 0x100 + 1);
        qtest_clock_step(c.qts, 2 * 1000 * 1000 + rep * 100 * 1000);
        wrb(&c, 0x6000000 + GLUE_RESET_BYTE,
            rdb(&c, 0x6000000 + GLUE_RESET_BYTE) | 1);
        qtest_clock_step(c.qts, 50 * 1000);
        dsp_release(&c, 0);
        dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
        qtest_clock_step(c.qts, 1000 * 1000);
        g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
        g_assert_cmphex(out[0], ==, 0xc0ffee);
        card_quit(&c);
    }
}

/*
 * ESSI0's port C pin PC1 as a GPIO input reads high (the monitor's frame
 * loop waits for it); made an output it reads what was written.
 */
static void test_dsp_essi0_pc1(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x20] = { 0 }, out[4];
    unsigned i = 0;

    PUT_QQ(prog, i, X_PCRC, 0);
    PUT_QQ(prog, i, X_PRRC, 0);
    prog[i++] = MOVEQQ_RD(REG_A1, X_PDRC);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    PUT_QQ(prog, i, X_PRRC, 2);
    PUT_QQ(prog, i, X_PDRC, 0);
    prog[i++] = MOVEQQ_RD(REG_A1, X_PDRC);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_assert_cmphex(out[0], ==, 0x02);
    g_assert_cmphex(out[1], ==, 0x00);
    card_quit(&c);
}

/*
 * ESSI0 as the monitor sets it (network on-demand, synchronous): a frame needs
 * a transmit write and a six-word DTM 1 block receives exactly six.
 */
#define OD_TX_AT    0x180
#define OD_RX_AT    0x1a0

static void test_dsp_essi0_on_demand(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[OD_RX_AT - 0x100 + 8] = { 0 }, out[8];
    unsigned i = 0, at;
    const uint32_t tx_dcr = DCR(DRS_ESSI0_TX, DAM_NONE_INC, SP_X, SP_P);

    PUT_QQ(prog, i, X_CRA0, 0x180000);
    PUT_QQ(prog, i, X_PCRC, 0x3c);
    PUT_PP(prog, i, X_DSR_CH(0), OD_TX_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_TX00);
    PUT_PP(prog, i, X_DCO_CH(0), 5);                /* six words */
    PUT_PP(prog, i, X_DCR_CH(0), tx_dcr);           /* the first words go */
    PUT_PP(prog, i, X_DSR_CH(1), X_RX0);
    PUT_PP(prog, i, X_DDR_CH(1), OD_RX_AT);
    PUT_PP(prog, i, X_DCO_CH(1), 99);
    PUT_PP(prog, i, X_DCR_CH(1), DCR(DRS_ESSI0_RX, DAM_INC_NONE, SP_P, SP_X) |
           (4u << 19));                             /* DTM 5: DE stays */
    PUT_QQ(prog, i, X_CRB0, 0x033110);
    at = i;
    prog[i++] = JCLR_PP(0, X_DSTR);                 /* wait for channel 0 */
    prog[i++] = 0x100 + at;
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);                  /* the host's go */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEP_RD(REG_A1, X_DDR_CH(1));
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = MOVEP_RD(REG_A1, X_DCR_CH(0));
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);                  /* and again */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEP_RD(REG_A1, X_DDR_CH(1));      /* still six words on */
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    PUT_PP(prog, i, X_DSR_CH(0), OD_TX_AT);
    PUT_PP(prog, i, X_DCO_CH(0), 5);                /* restart: reload, DE */
    PUT_PP(prog, i, X_DCR_CH(0), tx_dcr);
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEP_RD(REG_A1, X_DDR_CH(1));
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;
    g_assert_cmpuint(i, <, OD_TX_AT - 0x100);
    for (unsigned k = 0; k < 6; k++) {
        prog[OD_TX_AT - 0x100 + k] = 0x500000 + k;
    }

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, OD_RX_AT - 0x100);
    qtest_clock_step(c.qts, 40 * 1000);   /* six words take 12 us */
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 40 * 1000);   /* six words take 12 us */
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 2);
    g_assert_cmphex(out[0], ==, OD_RX_AT + 6);      /* six words received */
    g_assert_cmphex(out[1] & 0x800000, ==, 0);      /* DE cleared at the end */
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 40 * 1000);   /* six words take 12 us */
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 1);
    g_assert_cmphex(out[0], ==, OD_RX_AT + 6);      /* and no more by itself */
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 40 * 1000);   /* six words take 12 us */
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 1);
    g_assert_cmphex(out[0], ==, OD_RX_AT + 12);     /* the restart: six more */
    card_quit(&c);
}

/*
 * DMA from a timer: timer 0 counts the core clock divided by two, compares
 * every 1000 counts (20 us at the default clock) and each compare triggers a
 * DMA word to the host port, so the words arrive one per period, in order.
 */
static void test_dsp_timer_dma(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x24] = { 0 }, out[8];
    unsigned i = 0;

    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 999);
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 3);
    PUT_PP(prog, i, X_DCR_CH(0),
            DCR(DRS_TIMER0, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(prog, i, X_TCSR0, 0x201);             /* TE, TRM */
    prog[i++] = DSP_WAIT;
    prog[DATA_AT - 0x100 + 0] = 0xa1a1a1;
    prog[DATA_AT - 0x100 + 1] = 0xb2b2b2;
    prog[DATA_AT - 0x100 + 2] = 0xc3c3c3;
    prog[DATA_AT - 0x100 + 3] = 0xd4d4d4;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 4);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 4);
    g_assert_cmphex(out[0], ==, 0xa1a1a1);
    g_assert_cmphex(out[1], ==, 0xb2b2b2);
    g_assert_cmphex(out[2], ==, 0xc3c3c3);
    g_assert_cmphex(out[3], ==, 0xd4d4d4);
    card_quit(&c);
}

/* The glue's request byte reaches @want: at once, or soon with threads. */
static void glue_request_wait(Card *c, uint8_t want)
{
    for (unsigned i = 0; i < 1000; i++) {
        if (rdb(c, 0x6000000 + 0x28003) == want) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_cmphex(rdb(c, 0x6000000 + 0x28003), ==, want);
}

/*
 * A DSP's request reads back in the glue's request byte but never raises the
 * card's PCI pin, even with both enables set; clearing it drops the byte.
 */
#define GLUE_ENABLE0_BYTE   (0x6000000 + 0x48003)
#define GLUE_ENABLE1_BYTE   (0x6000000 + 0x50003)

static void test_glue_request_leaves_pin(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x20] = { 0 };
    unsigned i = 0;

    PUT_QQ(prog, i, X_TCSR0, 0x002800);             /* DIR and DO: request */
    prog[i++] = JCLR_PP(2, X_DSR);
    prog[i++] = 0x102;
    PUT_QQ(prog, i, X_TCSR0, 0x000800);             /* DO cleared */
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0x100, prog, i);
    qtest_clock_step(c.qts, 500 * 1000);
    glue_request_wait(&c, 0x04);
    wrb(&c, GLUE_ENABLE0_BYTE, 1);
    wrb(&c, GLUE_ENABLE1_BYTE, 1);
    g_assert_cmphex(rdb(&c, GLUE_ENABLE0_BYTE), ==, 1);
    g_assert_false(bridge_pin(&c));                 /* polled, not a level */
    hp_write(&c, 2, HP_DATA, 1);                    /* the DSP clears bit 13 */
    qtest_clock_step(c.qts, 500 * 1000);
    glue_request_wait(&c, 0);
    card_quit(&c);
}

/*
 * The interrupt-out line: timer 0 in GPIO mode with DIR set drives its pin
 * from the data output bit (TCSR bit 13), which sets DSP n's bit in the
 * glue's interrupt-request byte; clearing the bit, or resetting the DSP,
 * clears it again.
 */
static void test_dsp_interrupt_out(const void *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t prog[0x20] = { 0 };
    uint32_t pin_on[] = { MOVEP_IQQ(X_TCSR0), 0x002800, DSP_WAIT };
    unsigned i = 0;

    PUT_QQ(prog, i, X_TCSR0, 0x002800);             /* DIR and DO */
    prog[i++] = JCLR_PP(2, X_DSR);
    prog[i++] = 0x102;
    PUT_QQ(prog, i, X_TCSR0, 0x000800);             /* DIR only */
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_release(&c, 1);
    g_assert_cmphex(rdb(&c, 0x6000000 + 0x28003), ==, 0);
    dsp_boot(&c, 2, 0x100, prog, i);
    dsp_boot(&c, 1, 0x100, pin_on, ARRAY_SIZE(pin_on));
    qtest_clock_step(c.qts, 500 * 1000);
    glue_request_wait(&c, 0x06);
    hp_write(&c, 2, HP_DATA, 1);                    /* DSP 2 drops its pin */
    qtest_clock_step(c.qts, 500 * 1000);
    glue_request_wait(&c, 0x02);
    /* Holding DSP 1 in reset drops its pin too. */
    wrb(&c, 0x6000000 + GLUE_RESET_BYTE, 0x02);
    g_assert_cmphex(rdb(&c, 0x6000000 + 0x28003), ==, 0x00);
    card_quit(&c);
}

/* The box device, and what DSP 2 gets back from a command word. */
#define BOX_CMD(addr, cmd) (((addr) << 11) | ((cmd) << 8))

/*
 * DSP 2 sends a 16-bit command word on ESSI0 the way the page describes
 * (control A 0x100000, control B 0x032130) and a DMA channel moves what the
 * receiver gets into the host port. Returns the number of words back.
 */
static unsigned box_exchange(Card *c, uint32_t cmd, uint32_t *reply)
{
    uint32_t prog[0x20] = { 0 };
    unsigned i = 0;

    PUT_QQ(prog, i, X_CRA0, 0x100000);
    PUT_QQ(prog, i, X_CRB0, 0x032130);
    PUT_PP(prog, i, X_DSR_CH(1), X_RX0);
    PUT_PP(prog, i, X_DDR_CH(1), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(1), 0);
    PUT_PP(prog, i, X_DCR_CH(1),
            DCR(DRS_ESSI0_RX, DAM_NONE_NONE, SP_X, SP_X));
    PUT_QQ(prog, i, X_TX00, cmd << 8);
    prog[i++] = DSP_WAIT;

    card_boot(c);
    dsp_release(c, 2);
    dsp_boot(c, 2, 0x100, prog, i);
    return dsp_wait_words(c, 2, reply, 1, 100 * 1000, 1000 * 1000);
}

/*
 * "What the virtual box answers": command 1 at the box's address returns
 * 288, command 2 returns x-cmd2-reply, command 7 returns zero; another
 * address gets no reply, and without a box nothing answers at all. The
 * values are the model's own choices (the page rates them approximations),
 * so these checks pin the model's behaviour, not hardware.
 */
static void test_box_commands(void)
{
    static const struct {
        const char *name;
        uint32_t cmd;
        const char *extra;
        unsigned count;
        uint32_t reply;
    } cases[] = {
        { "id", BOX_CMD(1, 1), "", 1, 288u << 8 },
        { "version", BOX_CMD(1, 2), "", 1, 0x0100u << 8 },
        { "board", BOX_CMD(1, 7), "", 1, 0 },
        { "other-address", BOX_CMD(2, 1), "", 0, 0 },
        { "address-prop", BOX_CMD(5, 1), "address=5,", 1, 288u << 8 },
        { "reply-prop", BOX_CMD(1, 2), "x-cmd2-reply=0x2a5,", 1, 0x2a5u << 8 },
    };

    for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
        g_autofree char *pre = g_strdup_printf(
            "-device sonic-ada8824,id=box,%saudio-channels=2 ",
            cases[k].extra);
        Card c = card_start_with(FW_PROXY, pre, ",box=box");
        uint32_t reply[4] = { 0 };

        g_test_message("box case %s", cases[k].name);
        g_assert_cmpuint(box_exchange(&c, cases[k].cmd, reply), ==,
                         cases[k].count);
        if (cases[k].count) {
            g_assert_cmphex(reply[0], ==, cases[k].reply);
        }
        card_quit(&c);
    }
}

static void test_box_absent(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t reply[4];

    g_assert_cmpuint(box_exchange(&c, BOX_CMD(1, 1), reply), ==, 0);
    card_quit(&c);
}

static uint64_t box_prop(Card *c, const char *name)
{
    QDict *r = qtest_qmp(c->qts, "{ 'execute': 'qom-get', 'arguments': "
                         "{ 'path': '/machine/peripheral/box', "
                         "'property': %s } }", name);
    uint64_t v;

    g_assert_true(qdict_haskey(r, "return"));
    v = qdict_get_int(r, "return");
    qobject_unref(r);
    return v;
}

/*
 * An asynchronous on-demand port (CRB 0x032130) sends a word only when one
 * was written: one command word, one command at the box (UM 7.4.1).
 */
static void test_box_command_once(void)
{
    Card c = card_start_with(FW_PROXY,
                             "-device sonic-ada8824,id=box,audio-channels=2 ",
                             ",box=box");
    uint64_t before = box_prop(&c, "commands");
    uint32_t reply[4] = { 0 };

    g_assert_cmpuint(box_exchange(&c, BOX_CMD(1, 1), reply), ==, 1);
    g_assert_cmphex(reply[0], ==, 288u << 8);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(box_prop(&c, "commands") - before, ==, 1);
    card_quit(&c);
}

/*
 * "Audio output": the 24-bit words DSP 2's ESSI0 transmits (DMA channel 0 from
 * program memory, two time slots a frame) reach the audiodev as 24 significant
 * bits of 32-bit samples, one channel per word in transmit order. A wav
 * backend is the capture.
 */
static void test_audio_samples(const void *extra)
{
    static const uint32_t words[] = {
        0x7fffff, 0x800000, 0x000001, 0xffffff, 0x123456, 0x654321,
    };
    g_autofree char *dir = g_dir_make_tmp("sonic-hdsp-audio-XXXXXX", NULL);
    g_autofree char *wav = g_strdup_printf("%s/out.wav", dir);
    g_autofree char *pre = g_strdup_printf(
        "-audiodev wav,id=snd0,path=%s,out.frequency=48000,out.channels=2,"
        "out.format=s16 -device sonic-ada8824,id=box,audiodev=snd0 ", wav);
    g_autofree char *dev = g_strdup_printf(",box=box%s", (const char *)extra);
    Card c = card_start_with(FW_PROXY, pre, dev);
    uint32_t prog[0x30] = { 0 };
    g_autofree char *data = NULL;
    gsize len;
    unsigned i = 0;

    PUT_QQ(prog, i, X_CRA0, 0x181000);           /* 24 bit, two slots */
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_TX00);
    PUT_PP(prog, i, X_DCO_CH(0), ARRAY_SIZE(words) - 1);
    PUT_PP(prog, i, X_DCR_CH(0),
            DCR(DRS_ESSI0_TX, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(prog, i, X_CRB0, 0x012000);           /* TE0, network */
    prog[i++] = DSP_WAIT;
    memcpy(&prog[DATA_AT - 0x100], words, sizeof(words));

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0x100, prog, DATA_AT - 0x100 + ARRAY_SIZE(words));
    qtest_clock_step(c.qts, 20 * 1000 * 1000);
    for (unsigned k = 0; k < 1000 && box_prop(&c, "frames-out") < 3; k++) {
        g_usleep(1000);         /* DSP 2's thread may still be catching up */
    }
    qtest_clock_step(c.qts, 20 * 1000 * 1000);     /* the backend's turn */
    g_test_message("frames-out %" PRIu64, box_prop(&c, "frames-out"));
    g_assert_cmpuint(box_prop(&c, "frames-out"), >=, 3);
    g_assert_cmpuint(box_prop(&c, "frames-dropped"), ==, 0);
    card_quit(&c);

    /*
     * A wav file holds 16 bits at most, so the mixer narrows the card's
     * 32-bit samples: each word's top 16 bits are what lands in the file, as
     * little-endian s16 frames of two channels after the 44-byte header.
     */
    g_assert_true(g_file_get_contents(wav, &data, &len, NULL));
    g_assert_cmpuint(len, >=, 44 + 4 * 3);
    for (unsigned k = 0; k < ARRAY_SIZE(words); k++) {
        int16_t got = lduw_le_p(data + 44 + 2 * k);

        g_assert_cmphex((uint16_t)got, ==, words[k] >> 8);
    }
    unlink(wav);
    g_rmdir(dir);
}

/* A migration of a card with a running DSP: the program goes on after it. */
static void test_migration_dsp(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-hdsp-dspmig-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Card from = card_start_fresh(FW_PROXY, ""), to = { 0 };
    uint32_t out[8];
    /*
     * State that must cross: a word in the shared I/O RAM and a DMA
     * channel's registers and the offset.
     */
    const uint32_t prog[] = {
        /* 0x100 */ MOVEP_IPP(X_DTXS), 0xc0ffee,
        /* 0x102 */ 0x54f400, 0x5a5a5a,
        /* 0x104 */ 0x5c7000, 0xfff7f0,             /* move a1,y:$fff7f0 */
        /* 0x106 */ MOVEP_IPP(X_DOR0), 2,
        /* 0x108 */ MOVEP_IPP(X_DSR_CH(2)), 0x123456,
        /* 0x10a */ MOVEP_IPP(X_DCO_CH(2)), 0x001001,
        /* 0x10c */ JCLR_PP(2, X_DSR), 0x10c,
        /* 0x10e */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x10f */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x110 */ 0x5cf000, 0xfff7f0,             /* move y:$fff7f0,a1 */
        /* 0x112 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x113 */ MOVEP_RD(REG_A1, X_DSR_CH(2)),
        /* 0x114 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x115 */ MOVEP_RD(REG_A1, X_DCO_CH(2)),
        /* 0x116 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x117 */ MOVEP_RD(REG_A1, X_DOR0),
        /* 0x118 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x119 */ JMP(0x10c),
    };

    card_boot(&from);
    dsp_release(&from, 0);
    dsp_boot(&from, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(from.qts, 1000 * 1000);

    to.flash = g_strdup(from.flash);
    to.qts = hdsp_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-hdsp,id=hdsp,bus=pci,addr=%d,"
                         "flash-image=%s -incoming %s", SLOT, from.flash, uri);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.fn0 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    to.fn1 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 1));
    g_assert_nonnull(to.fn1);
    to.bar = from.bar;

    /* The announcement waits in the host port; the program still echoes. */
    g_assert_cmpuint(dsp_words(&to, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xc0ffee);
    hp_write(&to, 0, HP_DATA, 0x424242);
    qtest_clock_step(to.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&to, 0, out, 8), ==, 5);
    g_assert_cmphex(out[0], ==, 0x424242);
    g_assert_cmphex(out[1], ==, 0x5a5a5a);      /* the shared I/O RAM */
    g_assert_cmphex(out[2], ==, 0x123456);      /* a DMA channel's DSR */
    g_assert_cmphex(out[3], ==, 0x001001);      /* its counter */
    g_assert_cmphex(out[4], ==, 2);             /* and the offset register */

    g_free(from.fn0);
    g_free(from.fn1);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.fn0);
    g_free(to.fn1);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    unlink(from.flash);
    g_free(from.flash);
    g_free(to.flash);
    g_rmdir(dir);
}

/* Host words held back by a full DSP FIFO cross a migration, in order. */
static void test_migration_dsp_hold(void)
{
    g_autofree char *dir = g_dir_make_tmp("sonic-hdsp-holdmig-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    Card from = card_start_fresh(FW_PROXY, ""), to = { 0 };
    uint32_t prog[0x20] = { 0 }, out[16];
    unsigned i = 0, got = 0, at;

    for (unsigned k = 0; k < 8; k++) {
        prog[i++] = 0x06ffaf;                       /* rep #4095 */
        prog[i++] = 0x000000;
    }
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);                  /* a word from the host */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    at = i;
    prog[i++] = JCLR_PP(1, X_DSR);                  /* room to send */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = JMP(0x100 + at - 3);

    card_boot(&from);
    dsp_release(&from, 0);
    dsp_boot(&from, 0, 0x100, prog, i);
    for (unsigned k = 0; k < 9; k++) {              /* six fit, three held */
        hp_write(&from, 0, HP_DATA, 0x700001 + k);
    }

    to.flash = g_strdup(from.flash);
    to.qts = qtest_initf("-M none " QPCI_SGI_BRIDGE_HEAD
                         "-device sgi-sonic-hdsp,id=hdsp,bus=pci,addr=%d,"
                         "flash-image=%s -incoming %s", SLOT, from.flash, uri);
    qtest_qmp_assert_success(from.qts, "{ 'execute': 'stop' }");
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    to.bus = qpci_init_sgi_bridge(to.qts, &alloc);
    sgi_migrate_resume(to.qts);
    to.fn0 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 0));
    to.fn1 = qpci_device_find(to.bus, QPCI_DEVFN(SLOT, 1));
    g_assert_nonnull(to.fn1);
    to.bar = from.bar;

    for (unsigned k = 0; k < 40 && got < 9; k++) {
        qtest_clock_step(to.qts, 200 * 1000);
        got += dsp_words(&to, 0, out + got, 9 - got);
    }
    g_assert_cmpuint(got, ==, 9);
    for (unsigned k = 0; k < 9; k++) {
        g_assert_cmphex(out[k], ==, 0x700001 + k);
    }

    g_free(from.fn0);
    g_free(from.fn1);
    qpci_free_sgi_bridge(from.bus);
    qtest_quit(from.qts);
    g_free(to.fn0);
    g_free(to.fn1);
    qpci_free_sgi_bridge(to.bus);
    qtest_quit(to.qts);
    alloc_destroy(&alloc);
    unlink(from.flash);
    g_free(from.flash);
    g_free(to.flash);
    g_rmdir(dir);
}

/*
 * Slot structure: network mode gives DC + 1 slots a frame, the transmit
 * and receive slot masks pick the active ones, the card's sample-rate sets
 * the frame rate and audio-channels the words in an audio frame. DSP 2
 * transmits zeros out of program memory and receives silence from the box
 * through DMA; the box counts the frames it assembles and the DSP reports
 * how far its receive DMA has advanced. Both are compared with the
 * frame syncs that passed between two reports.
 */
/*
 * A core advanced by threads or x-dsp-sync runs its frame syncs inside the
 * JIT's run(): the card counts the times the JIT asked for more. The
 * interpreter has no such call.
 */
static void test_dsp_refills(const void *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint64_t before = hdsp_u64(&c, "x-dsp-refills");
    uint32_t prog[4] = { JMP(0x100) };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, 1);
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    if (engine_is_jit()) {
        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-refills") - before, >, 20);
    } else {
        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-refills") - before, ==, 0);
    }
    card_quit(&c);
}

static void test_slot_counts(void)
{
    static const struct {
        const char *name;
        unsigned dc, rate, channels;
        uint32_t tsma, rsma;
        unsigned tx_slots, rx_slots;        /* active per frame sync */
    } cases[] = {
        { "two-slots", 1, 48000, 2, 0xffff, 0xffff, 2, 2 },
        { "tx-mask", 3, 48000, 2, 0x5, 0xffff, 2, 4 },
        { "rx-mask", 3, 48000, 2, 0xf, 0x2, 4, 1 },
        { "rate", 1, 96000, 2, 0xffff, 0xffff, 2, 2 },
        { "channels", 3, 48000, 4, 0xffff, 0xffff, 4, 4 },
        /*
         * Ten slots a frame: the box takes the first two words; only its
         * frames are checked.
         */
        { "ten-slots", 9, 48000, 2, 0xffff, 0xffff, 10, 0 },
    };

    for (unsigned k = 0; k < ARRAY_SIZE(cases); k++) {
        g_autofree char *pre = g_strdup_printf(
            "-device sonic-ada8824,id=box,audio-channels=%u ",
            cases[k].channels);
        g_autofree char *extra = g_strdup_printf(",box=box,sample-rate=%u",
                                                 cases[k].rate);
        Card c = card_start_with(FW_PROXY, pre, extra);
        uint32_t prog[0x40] = { 0 }, out[2];
        unsigned i = 0;
        uint64_t f1, f2;
        int64_t t1, t2;
        double ticks, exp_frames, exp_rx;
        uint32_t d1, d2;
        uint64_t fb1, lu1;

        g_test_message("slot case %s", cases[k].name);
        PUT_QQ(prog, i, X_CRA0, 0x180000 | (cases[k].dc << 12));
        PUT_QQ(prog, i, X_TSMA0, cases[k].tsma);
        PUT_QQ(prog, i, X_RSMA0, cases[k].rsma);
        PUT_PP(prog, i, X_DSR_CH(0), 0x300);
        PUT_PP(prog, i, X_DDR_CH(0), X_TX00);
        PUT_PP(prog, i, X_DCO_CH(0), 0x4ff);
        PUT_PP(prog, i, X_DCR_CH(0),
               DCR(DRS_ESSI0_TX, DAM_NONE_INC, SP_X, SP_P));
        PUT_PP(prog, i, X_DSR_CH(1), X_RX0);
        PUT_PP(prog, i, X_DDR_CH(1), 0x800);
        PUT_PP(prog, i, X_DCO_CH(1), 0x7ff);
        PUT_PP(prog, i, X_DCR_CH(1),
               DCR(DRS_ESSI0_RX, 0x2c, SP_P, SP_X));
        PUT_QQ(prog, i, X_CRB0, 0x032000);          /* TE0, RE, network */
        /* Report the receive DMA's destination address for each host word. */
        prog[i++] = JCLR_PP(2, X_DSR);
        prog[i] = 0x100 + i - 1;
        i++;
        prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
        prog[i++] = MOVEP_RD(REG_A1, X_DDR_CH(1));
        prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
        prog[i] = JMP(0x100 + i - 5);
        i++;

        card_boot(&c);
        dsp_release(&c, 2);
        dsp_boot(&c, 2, 0x100, prog, i);
        qtest_clock_step(c.qts, 200 * 1000);
        hp_write(&c, 2, HP_DATA, 0);
        g_assert_cmpuint(dsp_wait_words(&c, 2, out, 1, 50 * 1000, 300 * 1000),
                         ==, 1);
        d1 = out[0];
        fb1 = hdsp_u64(&c, "x-dsp-bound-fallbacks");
        lu1 = hdsp_u64(&c, "x-dsp-level-updates");
        f1 = box_prop(&c, "frames-out");
        t1 = qtest_clock_step(c.qts, 1);
        qtest_clock_step(c.qts, 2 * 1000 * 1000);
        hp_write(&c, 2, HP_DATA, 0);
        g_assert_cmpuint(dsp_wait_words(&c, 2, out, 1, 50 * 1000, 300 * 1000),
                         ==, 1);
        d2 = out[0];
        f2 = box_prop(&c, "frames-out");
        t2 = qtest_clock_step(c.qts, 1);

        ticks = (double)(t2 - t1) * cases[k].rate / 1e9;
        exp_frames = ticks * MIN(cases[k].tx_slots, cases[k].channels) /
                     cases[k].channels;
        exp_rx = ticks * cases[k].rx_slots;
        g_test_message("ticks %.0f frames %" PRIu64 " (want %.0f) rx %u "
                       "(want %.0f)", ticks, f2 - f1, exp_frames, d2 - d1,
                       exp_rx);
        g_assert_cmpfloat(fabs((double)(f2 - f1) - exp_frames), <=,
                          0.15 * exp_frames + 3);
        if (cases[k].rx_slots) {
            g_assert_cmpfloat(fabs((double)(d2 - d1) - exp_rx), <=,
                              0.15 * exp_rx + 3);
        }
        /* A slice that gave up on the core moves the i960 ahead of it. */
        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-bound-fallbacks"), ==, fb1);
        /* Flags the DMA toggles every slot, with no interrupt enabled. */
        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-level-updates") - lu1, <, 64);
        card_quit(&c);
    }
}

/*
 * Network mode on the DSP's own bit clock: TDE empties once a slot (3.84 us),
 * so sixteen write-when-empty cycles take about 61 us.
 */
static void test_dsp_essi0_internal_clock_tde(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x80] = { 0 }, out[4];
    unsigned i = 0;

    PUT_QQ(prog, i, X_CRA0, 0x189000);
    PUT_QQ(prog, i, X_TSMA0, 0xffff);
    PUT_QQ(prog, i, X_CRB0, 0x032130);
    for (unsigned k = 0; k < 16; k++) {
        prog[i++] = JCLR_QQ(6, X_SSISR0);           /* wait for TDE */
        prog[i] = 0x100 + i - 1;
        i++;
        PUT_QQ(prog, i, X_TX00, 0x100 + k);
    }
    PUT_PP(prog, i, X_DTXS, 0xd0d0d0);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 30 * 1000);
    if (!live_threads) {    /* a threaded core may be past 61 us by then */
        g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 0);
    }
    qtest_clock_step(c.qts, 200 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    card_quit(&c);
}

/*
 * TFS is set in slot 0 only: successive sets are a frame (ten slots) apart.
 */
static void test_dsp_essi0_tfs_slot0(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x40] = { 0 }, out[4];
    unsigned i = 0, at;

    PUT_QQ(prog, i, X_CRA0, 0x189000);
    PUT_QQ(prog, i, X_TSMA0, 0xffff);
    PUT_QQ(prog, i, X_CRB0, 0x032130);
    for (unsigned k = 0; k < 2; k++) {
        at = i;
        prog[i++] = JCLR_QQ(2, X_SSISR0);           /* wait for TFS */
        prog[i++] = 0x100 + at;
        at = i;
        prog[i++] = JSET_QQ(2, X_SSISR0);           /* and for it to go */
        prog[i++] = 0x100 + at;
    }
    at = i;
    prog[i++] = JCLR_QQ(2, X_SSISR0);
    prog[i++] = 0x100 + at;
    PUT_PP(prog, i, X_DTXS, 0xd0d0d0);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 300 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    card_quit(&c);
}

/*
 * Counter mode A: the reload does not rewind the address (FM Table 10-2), so a
 * DTM 4 channel's second block reads S + 2 and S + 3.
 */
static void test_dsp_dma_counter_mode_a(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x40] = { 0 }, out[8];
    unsigned i = 0;

    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 24999);            /* a compare every 500 us */
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 1);            /* two words a block */
    PUT_PP(prog, i, X_DCR_CH(0), 0x800000 | (4 << 19) |
           (DRS_TIMER0 << 11) | (DAM_NONE_INC << 4) | 2);
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    prog[i++] = DSP_WAIT;
    for (unsigned k = 0; k < 6; k++) {
        prog[DATA_AT - 0x100 + k] = 0xb00000 + k;
    }

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 6);
    qtest_clock_step(c.qts, 1200 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), >=, 4);
    g_assert_cmphex(out[0], ==, 0xb00000);
    g_assert_cmphex(out[1], ==, 0xb00001);
    g_assert_cmphex(out[2], ==, 0xb00002);
    g_assert_cmphex(out[3], ==, 0xb00003);
    card_quit(&c);
}

/*
 * Counter mode B (FM Table 10-3): DCOH 1, DCOL 1, offset 2 read S, S + 1,
 * S + 3, S + 4 and leave the source at S + 6, not 4097 transfers.
 */
static void test_dsp_dma_counter_mode_b(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x40] = { 0 }, out[8];
    unsigned i = 0, at;

    PUT_PP(prog, i, X_DOR0, 2);
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 0x001001);
    /* DTM 3 (started by DE), source 2D with DOR0, destination held */
    PUT_PP(prog, i, X_DCR_CH(0), 0x800000 | (3 << 19) | (0x20 << 4) | 2);
    at = i;
    prog[i++] = JCLR_PP(0, X_DSTR);
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DSR_CH(0));
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;
    for (unsigned k = 0; k < 6; k++) {
        prog[DATA_AT - 0x100 + k] = 0xa00000 + k;
    }

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 6);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 5);
    g_assert_cmphex(out[0], ==, 0xa00000);
    g_assert_cmphex(out[1], ==, 0xa00001);
    g_assert_cmphex(out[2], ==, 0xa00003);
    g_assert_cmphex(out[3], ==, 0xa00004);
    g_assert_cmphex(out[4], ==, DATA_AT + 6);
    card_quit(&c);
}

/*
 * DTM 5 with DIE interrupts at the counter reload, which the manual says is
 * unusable; the monitors rely on it (inferred).
 */
static void test_dsp_dma_mode101_interrupt(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x40] = { 0 }, out[4];
    unsigned i = 0;

    PUT_PP(prog, i, X_IPRC, 0x001000);              /* channel 0, level 0 */
    prog[i++] = ANDI_MR(0xfc);
    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 999);
    PUT_PP(prog, i, X_DOR0, 2);
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), 0x180);
    PUT_PP(prog, i, X_DCO_CH(0), 0x001000);         /* DCOH 1, DCOL 0 */
    PUT_PP(prog, i, X_DCR_CH(0), 0xc00000 | (5 << 19) |
           (DRS_TIMER0 << 11) | (0x20 << 4) | 2);
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    prog[i++] = DSP_WAIT;
    PUT_PP(prog, i, X_DTXS, 0xd0d0d0);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xd0d0d0);
    card_quit(&c);
}

/*
 * The DSPs' HINTA outputs (DCTR bit 6) are ORed into XINT4 (inferred):
 * IPND bit 4 follows the last DSP to clear it.
 */
#define MMR_IPND    0xff008500u

/* IPND's XINT4 bit reaches @want: at once, or soon with core threads. */
static void xint4_wait(Card *c, uint32_t want)
{
    uint32_t v = ~want;

    for (unsigned k = 0; k < 1000 && v != want; k++) {
        Proxy *p = g_new0(Proxy, 1);
        unsigned r = px_read(p, MMR_IPND);

        px_run(c, p);
        v = p->val[r] & 0x10;
        g_free(p);
        if (v != want) {
            g_usleep(1000);
        }
    }
    g_assert_cmphex(v, ==, want);
}

static void test_dsp_hinta_to_xint4(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x20] = { 0 };
    unsigned i = 0, at;
    const uint32_t hm_pci = 0x100000;

    PUT_PP(prog, i, X_DCTR, hm_pci | 0x40);         /* HINT: assert HINTA */
    at = i;
    prog[i++] = JCLR_PP(2, X_DSR);                  /* the host's go */
    prog[i++] = 0x100 + at;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    PUT_PP(prog, i, X_DCTR, hm_pci);                /* clear it */
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 1);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 500 * 1000);
    xint4_wait(&c, 0x10);                           /* DSP 0 alone */

    dsp_boot(&c, 1, 0x100, prog, i);                /* and DSP 1 as well */
    qtest_clock_step(c.qts, 500 * 1000);
    hp_write(&c, 0, HP_DATA, 0);                    /* DSP 0 clears its bit */
    qtest_clock_step(c.qts, 500 * 1000);
    xint4_wait(&c, 0x10);                           /* DSP 1 still has it */

    hp_write(&c, 1, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    xint4_wait(&c, 0);                              /* all clear */
    card_quit(&c);
}

/*
 * Timer 1 (0xff000310): a stopped TRR write and an enable at count zero load
 * the count, so 0xffffffff at bus clock over 8 does not terminate.
 */
/*
 * The i960 sees its timer count inside a slice, where qtest's clock stands
 * still: a busy-wait on it ends.
 */
static void test_timer_counts_in_slice(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    unsigned first, last;

    card_boot(&c);
    px_write(p, 0xff000310, 0x7fffffff);    /* stopped: TRR loads TCR */
    px_write(p, 0xff000318, 0x02);          /* enable, bus clock */
    first = px_read(p, 0xff000314);
    for (unsigned i = 0; i < 40; i++) {
        px_read(p, 0xff000310);
    }
    last = px_read(p, 0xff000314);
    px_run(&c, p);
    g_assert_cmphex(p->val[last], <, p->val[first]);
    g_free(p);
    card_quit(&c);
}

static void test_timer1_terminal_count(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    unsigned ipnd, tcr;

    card_boot(&c);
    px_write(p, 0xff000310, 0xffffffff);
    px_write(p, 0xff000318, 0x32);          /* enable, bus clock over 8 */
    px_run(&c, p);
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    ipnd = px_read(p, MMR_IPND);
    tcr = px_read(p, 0xff000314);
    px_run(&c, p);
    g_assert_cmphex(p->val[ipnd] & (1u << 13), ==, 0);
    g_assert_cmphex(p->val[tcr], >, 0xfff00000);    /* counting down */

    px_write(p, 0xff000310, 0x40000000);    /* running: TRR leaves TCR */
    tcr = px_read(p, 0xff000314);
    px_run(&c, p);
    g_assert_cmphex(p->val[tcr], >, 0xff000000);
    px_write(p, 0xff000318, 0);             /* stop it */
    px_write(p, 0xff000310, 0x7fffffff);    /* stopped: TRR loads TCR */
    tcr = px_read(p, 0xff000314);
    px_run(&c, p);
    g_assert_cmphex(p->val[tcr], ==, 0x7fffffff);
    px_write(p, 0xff000314, 0);             /* only the enable can load */
    px_write(p, 0xff000318, 0x32);
    px_run(&c, p);
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    ipnd = px_read(p, MMR_IPND);
    tcr = px_read(p, 0xff000314);
    px_run(&c, p);
    g_assert_cmphex(p->val[ipnd] & (1u << 13), ==, 0);
    g_assert_cmphex(p->val[tcr], >, 0x7ff00000);
    px_write(p, 0xff000318, 0);
    px_write(p, 0xff000310, 20);
    px_write(p, 0xff000318, 0x02);          /* enable, bus clock */
    px_run(&c, p);
    qtest_clock_step(c.qts, 2 * 1000 * 1000);
    ipnd = px_read(p, MMR_IPND);
    px_run(&c, p);
    g_assert_cmphex(p->val[ipnd] & (1u << 13), ==, 1u << 13);
    g_free(p);
    card_quit(&c);
}

/*
 * DMA channel 2 to DSP 0's data window against a slow DSP: every word
 * arrives in order, the channel ends EOC, idle, and raises XINT6.
 */
#define DMA2        0x1480u
#define DMA2_BUF     0xa0010000u
#define DMA2_DESC    0xa0011000u

static void dma2_to_dsp(unsigned n)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    uint32_t *out = g_new0(uint32_t, n);
    unsigned got = 0, csr, ipnd, half = n / 2;
    const uint32_t prog[] = {
        /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,           /* wait for a word */
        /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x103 */ JCLR_PP(1, X_DSR), 0x103,           /* room to send */
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ 0x06ffaf,                           /* rep #4095 */
        /* 0x107 */ 0x000000,                           /* nop */
        /* 0x108 */ JMP(0x100),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    for (unsigned i = 0; i < n; i++) {
        px_write(p, DMA2_BUF + 4 * i, 0x300001 + i);
    }
    /* Two descriptors: next, PCI lo, hi, local, count, DCR */
    for (unsigned k = 0; k < 2; k++) {
        uint32_t d = DMA2_DESC + 0x20 * k;

        px_write(p, d, k ? 0 : DMA2_DESC + 0x20);
        px_write(p, d + 4, DSP_BASE(0) + HP_DATA);
        px_write(p, d + 8, 0);
        px_write(p, d + 12, DMA2_BUF + 4 * half * k);
        px_write(p, d + 16, 4 * half);
        px_write(p, d + 20, 0x17);          /* memory write, interrupt */
    }
    px_write(p, DMA2, 1);                   /* enable */
    px_write(p, DMA2 + 0x10, DMA2_DESC);     /* the chain starts */
    px_run(&c, p);
    for (unsigned i = 0; i < 2000 && got < n; i++) {
        Proxy *q = g_new0(Proxy, 1);
        unsigned st[6], dat[6];

        qtest_clock_step(c.qts, 100 * 1000);
        for (unsigned k = 0; k < 6; k++) {
            st[k] = px_hp_read(q, 0, HP_HSTR);
            dat[k] = px_hp_read(q, 0, HP_DATA);
        }
        px_run(&c, q);
        for (unsigned k = 0; k < 6 && got < n; k++) {
            if ((q->val[st[k]] & HSTR_HRRQ) || q->val[dat[k]]) {
                out[got++] = q->val[dat[k]];
            }
        }
        g_free(q);
    }
    g_assert_cmpuint(got, ==, n);
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(out[i], ==, 0x300001 + i);
    }
    csr = px_read(p, DMA2 + 4);
    ipnd = px_read(p, MMR_IPND);
    px_run(&c, p);
    g_assert_cmphex(p->val[csr] & 0x700, ==, 0x300);    /* EOT, EOC, idle */
    g_assert_cmphex(p->val[ipnd] & 0x40, ==, 0x40);     /* XINT6 */
    g_free(out);
    g_free(p);
    card_quit(&c);
}

static void test_dma2_chain_to_dsp(void)
{
    dma2_to_dsp(20);
}

/* More words than the host-write hold queue takes: the channel must wait. */
static void test_dma2_chain_to_dsp_long(void)
{
    dma2_to_dsp(300);
}

/*
 * A word the i960 sends after the time a running channel 2 chain needs comes
 * after the chain's words: the channel runs beside the core.
 */
static void test_dma2_ahead_of_core_write(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    uint32_t out[64];
    unsigned got = 0, n;
    const uint32_t prog[] = {
        /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,           /* wait for a word */
        /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x103 */ JCLR_PP(1, X_DSR), 0x103,           /* room to send */
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ 0x06ffa1,                           /* rep #511 */
        /* 0x107 */ 0x000000,                           /* nop */
        /* 0x108 */ JMP(0x100),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    for (unsigned i = 0; i < 24; i++) {
        px_write(p, DMA2_BUF + 4 * i, 0x300001 + i);
    }
    px_write(p, DMA2_DESC, 0);
    px_write(p, DMA2_DESC + 4, DSP_BASE(0) + HP_DATA);
    px_write(p, DMA2_DESC + 8, 0);
    px_write(p, DMA2_DESC + 12, DMA2_BUF);
    px_write(p, DMA2_DESC + 16, 4 * 24);
    px_write(p, DMA2_DESC + 20, 0x17);
    px_write(p, DMA2, 1);
    px_write(p, DMA2 + 0x10, DMA2_DESC);
    /* Keep the core busy, reading the echoes, for longer than the chain. */
    for (unsigned i = 0; i < 200; i++) {
        px_hp_read(p, 0, HP_DATA);
    }
    px_hp_write(p, 0, HP_DATA, 0xaaaaaa);
    n = p->n;
    px_run(&c, p);
    for (unsigned i = 0; i < n; i++) {
        if (p->op[i] == PX_READ && p->addr[i] == SEC_WINDOW + DSP_BASE(0) +
            HP_DATA && p->val[i]) {
            out[got++] = p->val[i];
        }
    }
    g_free(p);
    for (unsigned i = 0; i < 400 && (got < 25 || out[got - 1] != 0xaaaaaa);
         i++) {
        Proxy *q = g_new0(Proxy, 1);
        unsigned dat;

        qtest_clock_step(c.qts, 100 * 1000);
        dat = px_hp_read(q, 0, HP_DATA);
        px_run(&c, q);
        if (q->val[dat]) {
            out[got++] = q->val[dat];
        }
        g_free(q);
    }
    g_assert_cmpuint(got, ==, 25);
    for (unsigned i = 0; i < 24; i++) {
        g_assert_cmphex(out[i], ==, 0x300001 + i);
    }
    g_assert_cmphex(out[24], ==, 0xaaaaaa);
    card_quit(&c);
}

/* From the DSP: the channel waits for each word the DSP has to give. */
static void test_dma2_from_dsp(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    unsigned csr, w[8];
    uint32_t code[0x40] = { 0 };
    unsigned i = 0, at;

    for (unsigned k = 0; k < 8; k++) {
        at = i;
        code[i++] = JCLR_PP(1, X_DSR);                  /* room to send */
        code[i++] = 0x100 + at;
        PUT_PP(code, i, X_DTXS, 0x600001 + k);
        code[i++] = 0x06ffaf;                           /* rep #4095 */
        code[i++] = 0x000000;
    }
    code[i++] = DSP_WAIT;
    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, code, i);
    qtest_clock_step(c.qts, 500 * 1000);
    px_write(p, DMA2_DESC, 0);
    px_write(p, DMA2_DESC + 4, DSP_BASE(0) + HP_DATA);
    px_write(p, DMA2_DESC + 8, 0);
    px_write(p, DMA2_DESC + 12, DMA2_BUF);
    px_write(p, DMA2_DESC + 16, 32);
    px_write(p, DMA2_DESC + 20, 0x6);                   /* memory read */
    px_write(p, DMA2, 1);
    px_write(p, DMA2 + 0x10, DMA2_DESC);
    px_run(&c, p);
    qtest_clock_step(c.qts, 5 * 1000 * 1000);
    for (unsigned k = 0; k < 8; k++) {
        w[k] = px_read(p, DMA2_BUF + 4 * k);
    }
    csr = px_read(p, DMA2 + 4);
    px_run(&c, p);
    for (unsigned k = 0; k < 8; k++) {
        g_assert_cmphex(p->val[w[k]], ==, 0x600001 + k);
    }
    g_assert_cmphex(p->val[csr] & 0x700, ==, 0x100);    /* EOC, idle */
    g_free(p);
    card_quit(&c);
}

/*
 * SSISR: an enabled transmitter with nothing written sets TUE and TDE; a
 * write to the data register, or to TSR, after reading SSISR clears TUE.
 */
static void ssisr_tue(bool use_tsr)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x20] = { 0 }, out[4];
    unsigned i = 0;

    PUT_QQ(prog, i, X_CRA1, 0x180000);
    PUT_QQ(prog, i, X_CRB1, 0x010030);              /* TE0, own clock */
    prog[i++] = JCLR_PP(2, X_DSR);
    prog[i++] = 0x104;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEQQ_RD(REG_A1, X_SSISR1);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    if (use_tsr) {
        PUT_QQ(prog, i, X_TSR1, 0);
    } else {
        PUT_QQ(prog, i, X_TX10, 0x123456);
    }
    prog[i++] = MOVEQQ_RD(REG_A1, X_SSISR1);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_assert_cmphex(out[0] & 0xf0, ==, 0x50);       /* TDE and TUE */
    g_assert_cmphex(out[1] & 0xf0, ==, 0x00);
    card_quit(&c);
}

static void test_ssisr_tue(void)
{
    ssisr_tue(false);
}

static void test_ssisr_tue_tsr(void)
{
    ssisr_tue(true);
}

/*
 * SSISR: a receiver whose word is not read before the next arrives sets
 * ROE with RDF; reading SSISR then the data register clears both.
 */
static void test_ssisr_roe(void)
{
    Card c = card_start(FW_PROXY, ",x-essi1-chain=on");
    uint32_t tx[0x30] = { 0 }, rx[0x30] = { 0 }, out[4];
    unsigned i = 0, j = 0;

    PUT_QQ(tx, i, X_CRA1, 0x180000);
    PUT_PP(tx, i, X_DSR_CH(0), 0x120);
    PUT_PP(tx, i, X_DDR_CH(0), X_TX10);
    PUT_PP(tx, i, X_DCO_CH(0), 0);
    PUT_PP(tx, i, X_DCR_CH(0),
           DCR(DRS_ESSI1_TX, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(tx, i, X_CRB1, 0x010000);
    tx[i++] = DSP_WAIT;

    PUT_QQ(rx, j, X_CRA1, 0x180000);
    PUT_QQ(rx, j, X_CRB1, 0x020000);                /* RE, no DMA */
    rx[j++] = JCLR_PP(2, X_DSR);
    rx[j++] = 0x104;
    rx[j++] = MOVEP_RD(REG_A1, X_DRXR);
    rx[j++] = MOVEQQ_RD(REG_A1, X_SSISR1);
    rx[j++] = MOVEP_WR(REG_A1, X_DTXS);
    rx[j++] = MOVEQQ_RD(REG_A1, X_RX1);
    rx[j++] = MOVEQQ_RD(REG_A1, X_SSISR1);
    rx[j++] = MOVEP_WR(REG_A1, X_DTXS);
    rx[j++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x100, rx, j);
    dsp_boot(&c, 0, 0x100, tx, 0x24);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 1, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 2);
    g_assert_cmphex(out[0] & 0xf0, ==, 0xa0);       /* RDF and ROE */
    g_assert_cmphex(out[1] & 0xb0, ==, 0x00);
    card_quit(&c);
}

/*
 * Timer: TOF sets on overflow alongside TCF at the compare, and each is
 * cleared by writing one to it; the compare flag as a DMA request clears
 * when served, so words arrive one compare apart.
 */
static void test_timer_overflow(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x20] = { 0 }, out[4];
    unsigned i = 0;

    PUT_QQ(prog, i, X_TLR0, 0xfffff0);
    PUT_QQ(prog, i, X_TCPR0, 0xffffff);
    PUT_QQ(prog, i, X_TCSR0, 0x000001);
    prog[i++] = JCLR_PP(2, X_DSR);
    prog[i++] = 0x106;
    prog[i++] = MOVEP_RD(REG_A1, X_DRXR);
    prog[i++] = MOVEQQ_RD(REG_A1, X_TCSR0);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    PUT_QQ(prog, i, X_TCSR0, 0x100001);             /* clear TOF only */
    prog[i++] = MOVEQQ_RD(REG_A1, X_TCSR0);
    prog[i++] = MOVEP_WR(REG_A1, X_DTXS);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 0, HP_DATA, 0);
    qtest_clock_step(c.qts, 500 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_assert_cmphex(out[0], ==, 0x300001);
    g_assert_cmphex(out[1], ==, 0x200001);
    card_quit(&c);
}

static void test_timer_dma_period(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x30] = { 0 }, out[8];
    unsigned i = 0;

    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 49999);                /* 1 ms at 100 MHz */
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 3);
    PUT_PP(prog, i, X_DCR_CH(0),
           DCR(DRS_TIMER0, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    prog[i++] = DSP_WAIT;
    prog[DATA_AT - 0x100 + 0] = 1;
    prog[DATA_AT - 0x100 + 1] = 2;
    prog[DATA_AT - 0x100 + 2] = 3;
    prog[DATA_AT - 0x100 + 3] = 4;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 4);
    qtest_clock_step(c.qts, 1600 * 1000);
    /* A compare a millisecond: not all four are out after 1.6 ms. */
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), <, 4);
    qtest_clock_step(c.qts, 6 * 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), >=, 1);
    card_quit(&c);
}

/*
 * The default core clock is 80 MHz: the host library converts the monitors'
 * timer-windowed sample count to a rate with that clock.
 */
static void test_dsp_default_clock(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0x30] = { 0 }, out[8];
    unsigned i = 0;

    PUT_QQ(prog, i, X_TLR0, 0);
    PUT_QQ(prog, i, X_TCPR0, 399999);               /* 10 ms at 80 MHz */
    PUT_PP(prog, i, X_DSR_CH(0), DATA_AT);
    PUT_PP(prog, i, X_DDR_CH(0), X_DTXS);
    PUT_PP(prog, i, X_DCO_CH(0), 5);
    PUT_PP(prog, i, X_DCR_CH(0),
           DCR(DRS_TIMER0, DAM_NONE_INC, SP_X, SP_P));
    PUT_QQ(prog, i, X_TCSR0, 0x201);
    prog[i++] = DSP_WAIT;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, DATA_AT - 0x100 + 6);
    qtest_clock_step(c.qts, 35 * 1000 * 1000);
    /* Compares at 10, 20 and 30 ms; 100 MHz would give a fourth at 32 ms. */
    g_assert_cmpuint(dsp_words(&c, 0, out, 8), ==, 3);
    card_quit(&c);
}

/* IPRP's host port field of zero disables the host command interrupt. */
static void test_dsp_host_command_priority_off(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t prog[0xcc], out[4];
    unsigned len = host_command_program(prog, true, 0);

    card_boot(&c);
    dsp_release(&c, 1);
    dsp_boot(&c, 1, 0x40, prog, len);
    qtest_clock_step(c.qts, 1000 * 1000);
    hp_write(&c, 1, HP_HCVR, 0xf5);
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 0);
    g_assert_cmphex(hp_read(&c, 1, HP_HCVR) & 1, ==, 1);
    card_quit(&c);
}

/*
 * A count of zero starts the program at the address without loading: the
 * next word the host writes is for the program, so it stays queued.
 */
static void test_dsp_boot_zero_count(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);

    card_boot(&c);
    dsp_release(&c, 0);
    px_hp_write(p, 0, HP_HCTR, 0x900);
    px_hp_write(p, 0, HP_DATA, 0);
    px_hp_write(p, 0, HP_DATA, 0x100);
    px_run(&c, p);
    hp_write(&c, 0, HP_DATA, 0x123456);
    g_assert_cmphex(hp_read(&c, 0, HP_HSTR) & HSTR_TRDY, ==, 0);
    g_free(p);
    card_quit(&c);
}

/*
 * A system reset puts every DSP back to its power-up state, whatever it was
 * running (out of reset, waiting for a bootstrap), and the card comes back:
 * the DSP can be configured and loaded again.
 */
static void test_system_reset_dsp(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4];
    const uint32_t prog[] = {
        /* 0x100 */ MOVEP_IPP(X_DTXS), 0xc0ffee,
        /* 0x102 */ JCLR_PP(2, X_DSR), 0x102,
        /* 0x104 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ JMP(0x102),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);

    qtest_system_reset(c.qts);
    g_free(c.fn0);
    g_free(c.fn1);
    card_boot(&c);
    g_assert_cmphex(rdb(&c, 0x6000000 + GLUE_RESET_BYTE), ==, 0x00);
    g_assert_cmphex(message(&c, 1), ==, 2);
    g_assert_cmphex(rd(&c, SCR(S_DSP0_ID)), ==, 0x18011057);
    dsp_release(&c, 0);
    qtest_clock_step(c.qts, 1000 * 1000);
    /* The old program is gone. */
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0xc0ffee);
    card_quit(&c);
}

/*
 * The 4K words from 0xfff000 are one RAM in X and Y shared by the four DSPs
 * (the card's 4-port memory diagnostic); 0xffff80 up are peripherals.
 */
static void test_dsp_io_ram(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[6];
    const uint32_t writer[] = {
        /* 0x100 */ 0x54f400, 0x123456,         /* move #$123456,a1 */
        /* 0x102 */ 0x547000, 0xfff7ff,         /* move a1,x:$fff7ff */
        /* 0x104 */ 0x54f400, 0x246810,
        /* 0x106 */ 0x5c7000, 0xfffffb,         /* move a1,y:$fffffb */
        /* 0x108 */ 0x54f400, 0x778899,
        /* 0x10a */ 0x07708c, 0xfff7fe,         /* movem a1,p:$fff7fe */
        /* 0x10c */ DSP_WAIT,
    };
    const uint32_t reader[] = {
        /* 0x100 */ 0x5cf000, 0xfff7ff,         /* move y:$fff7ff,a1 */
        /* 0x102 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x103 */ 0x5cf000, 0xfffffb,         /* move y:$fffffb,a1 */
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ 0x54f000, 0xfff7ff,         /* move x:$fff7ff,a1 */
        /* 0x108 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x109 */ 0x07f08c, 0xfff7ff,         /* movem p:$fff7ff,a1 */
        /* 0x10b */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x10c */ 0x5cf000, 0xfff7fe,         /* move y:$fff7fe,a1 */
        /* 0x10e */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x10f */ DSP_WAIT,
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 1);
    dsp_boot(&c, 0, 0x100, writer, ARRAY_SIZE(writer));
    qtest_clock_step(c.qts, 1000 * 1000);
    dsp_boot(&c, 1, 0x100, reader, ARRAY_SIZE(reader));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 6), ==, 5);
    g_assert_cmphex(out[0], ==, 0x123456);      /* Y after X */
    g_assert_cmphex(out[1], ==, 0x246810);
    g_assert_cmphex(out[2], ==, 0x123456);      /* X after X */
    g_assert_cmphex(out[3], ==, 0x123456);      /* P after X */
    g_assert_cmphex(out[4], ==, 0x778899);      /* Y after P */
    card_quit(&c);
}

/*
 * The shared RAM decodes 11 address bits, so 0xfffff0 and 0xfff7f0 are the
 * same word, whichever space and whichever DSP reaches it.
 */
static void test_dsp_io_ram_alias(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4];
    const uint32_t writer[] = {
        /* 0x100 */ 0x54f400, 0x123456,
        /* 0x102 */ 0x5c7000, 0xffff90,         /* move a1,y:$ffff90 */
        /* 0x104 */ 0x54f400, 0x654321,
        /* 0x106 */ 0x5c7000, 0xfff2a0,         /* move a1,y:$fff2a0 */
        /* 0x108 */ DSP_WAIT,
    };
    const uint32_t reader[] = {
        /* 0x100 */ 0x5cf000, 0xfff790,         /* move y:$fff790,a1 */
        /* 0x102 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x103 */ 0x5cf000, 0xfffaa0,         /* move y:$fffaa0,a1 */
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ DSP_WAIT,
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_release(&c, 1);
    dsp_boot(&c, 0, 0x100, writer, ARRAY_SIZE(writer));
    qtest_clock_step(c.qts, 1000 * 1000);
    dsp_boot(&c, 1, 0x100, reader, ARRAY_SIZE(reader));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 1, out, 4), ==, 2);
    g_assert_cmphex(out[0], ==, 0x123456);      /* high write, low read */
    g_assert_cmphex(out[1], ==, 0x654321);      /* low write, high read */
    card_quit(&c);
}

/*
 * The external SRAM at 0x400000 is one memory in X and Y; past 256K words
 * nothing is backed.
 */
static void test_dsp_ext_sram_xy(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4];
    const uint32_t prog[] = {
        /* 0x100 */ 0x54f400, 0x00abcd,
        /* 0x102 */ 0x547000, 0x420003,         /* move a1,x:$420003 */
        /* 0x104 */ 0x54f400, 0x00dcba,
        /* 0x106 */ 0x547000, 0x440000,         /* past the SRAM */
        /* 0x108 */ 0x54f400, 0,
        /* 0x10a */ 0x5cf000, 0x420003,         /* move y:$420003,a1 */
        /* 0x10c */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x10d */ 0x5cf000, 0x440000,
        /* 0x10f */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x110 */ DSP_WAIT,
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 2);
    g_assert_cmphex(out[0], ==, 0xabcd);
    g_assert_cmphex(out[1], ==, 0);
    card_quit(&c);
}

/*
 * X, Y and P are one external array (the boot code sets the same attribute
 * pin for all three spaces): code the DSP writes through Y runs from P.
 */
static void test_dsp_ext_p_shares_xy(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4];
    const uint32_t prog[] = {
        /* 0x100 */ 0x54f400, MOVEP_IPP(X_DTXS),    /* move #op,a1 */
        /* 0x102 */ 0x5c7000, 0x400100,             /* move a1,y:$400100 */
        /* 0x104 */ 0x54f400, 0x5a5a5a,
        /* 0x106 */ 0x5c7000, 0x400101,
        /* 0x108 */ 0x54f400, DSP_WAIT,
        /* 0x10a */ 0x5c7000, 0x400102,
        /* 0x10c */ 0x0af080, 0x400100,             /* jmp $400100 */
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 1000 * 1000);
    g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
    g_assert_cmphex(out[0], ==, 0x5a5a5a);
    card_quit(&c);
}

/*
 * A write to a full six-word host FIFO waits (UM p. 6-57): nothing is lost,
 * and HTRQ stays low until the DSP has taken the held words.
 */
static void test_dsp_host_fifo_holds(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    uint32_t out[32];
    unsigned got = 0, hs;
    const uint32_t prog[] = {
        /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,           /* wait for a word */
        /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x103 */ JCLR_PP(1, X_DSR), 0x103,           /* room to send */
        /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
        /* 0x106 */ 0x06ffaf,                           /* rep #4095 */
        /* 0x107 */ 0x000000,                           /* nop */
        /* 0x108 */ JMP(0x100),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    for (unsigned i = 0; i < 20; i++) {
        px_hp_write(p, 0, HP_DATA, 0x100001 + i);
    }
    hs = px_hp_read(p, 0, HP_HSTR);
    px_run(&c, p);
    /* Twenty words against a six-word FIFO and a slow DSP: HTRQ is low. */
    g_assert_cmphex(p->val[hs] & HSTR_HTRQ, ==, 0);
    g_free(p);
    for (unsigned i = 0; i < 400 && got < 20; i++) {
        qtest_clock_step(c.qts, 100 * 1000);
        /*
         * Status then data, six times; take any nonzero word, as one may arrive
         * between the reads.
         */
        Proxy *q = g_new0(Proxy, 1);
        unsigned st[6], dat[6];

        for (unsigned k = 0; k < 6; k++) {
            st[k] = px_hp_read(q, 0, HP_HSTR);
            dat[k] = px_hp_read(q, 0, HP_DATA);
        }
        px_run(&c, q);
        for (unsigned k = 0; k < 6 && got < 20; k++) {
            if ((q->val[st[k]] & HSTR_HRRQ) || q->val[dat[k]]) {
                out[got++] = q->val[dat[k]];
            }
        }
        g_free(q);
    }
    g_assert_cmpuint(got, ==, 20);
    for (unsigned i = 0; i < 20; i++) {
        g_assert_cmphex(out[i], ==, 0x100001 + i);
    }
    /* Drained: the host can write again. */
    g_assert_cmphex(hp_read(&c, 0, HP_HSTR) & HSTR_HTRQ, ==, HSTR_HTRQ);
    card_quit(&c);
}

/*
 * A polling host must see the DSP run for the time the host spent, not
 * only when its slice timer fires.
 */
static void test_dsp_host_poll_sees_drain(void)
{
    Card c = card_start(FW_PROXY, "");
    Proxy *p = g_new0(Proxy, 1);
    unsigned hs;
    const uint32_t prog[] = {
        /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,
        /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x103 */ JMP(0x100),
    };

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    for (unsigned i = 0; i < 6; i++) {
        px_hp_write(p, 0, HP_DATA, 0x100001 + i);
    }
    px_hp_read(p, 0, HP_HSTR);
    px_hp_read(p, 0, HP_HSTR);
    hs = px_hp_read(p, 0, HP_HSTR);
    px_run(&c, p);
    g_assert_cmphex(p->val[hs] & HSTR_HTRQ, ==, HSTR_HTRQ);
    g_free(p);
    card_quit(&c);
}

/* ------------------------------------------------------------------ */
/* One host thread per core                                           */
/* ------------------------------------------------------------------ */

#define NUM_DSP         4
#define THREADS         ",dsp-threads=on"

/* Echo every host word back, waiting for room in the transmit FIFO. */
static const uint32_t echo_prog[] = {
    /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,
    /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
    /* 0x103 */ JCLR_PP(1, X_DSR), 0x103,
    /* 0x105 */ MOVEP_WR(REG_A1, X_DTXS),
    /* 0x106 */ JMP(0x100),
};

/*
 * Words sent while cores run on threads come back complete and in order,
 * including bursts past the FIFO's depth.
 */
static void threads_echo(unsigned ncores, unsigned rounds, bool stop_cont)
{
    Card c = card_start(FW_PROXY, THREADS);
    uint32_t next_tx[NUM_DSP] = { 0 };
    uint32_t next_rx[NUM_DSP] = { 0 };

    card_boot(&c);
    for (unsigned n = 0; n < ncores; n++) {
        dsp_release(&c, n);
        dsp_boot(&c, n, 0x100, echo_prog, ARRAY_SIZE(echo_prog));
    }
    for (unsigned r = 0; r < rounds; r++) {
        unsigned burst = 1 + r % 12;
        Proxy *p = g_new0(Proxy, 1);

        for (unsigned n = 0; n < ncores; n++) {
            for (unsigned i = 0; i < burst; i++) {
                px_hp_write(p, n, HP_DATA, (n << 20) | next_tx[n]++);
            }
        }
        px_run(&c, p);
        g_free(p);
        if (stop_cont && r % 8 == 7) {
            qtest_qmp_assert_success(c.qts, "{ 'execute': 'stop' }");
            qtest_qmp_assert_success(c.qts, "{ 'execute': 'cont' }");
        }
        qtest_clock_step(c.qts, 200 * 1000);
        for (unsigned n = 0; n < ncores; n++) {
            while (next_rx[n] < next_tx[n]) {
                uint32_t out[32];
                unsigned got = dsp_words(&c, n, out, 16);

                g_assert_cmpuint(got, >, 0);
                for (unsigned i = 0; i < got; i++) {
                    g_assert_cmphex(out[i], ==, (n << 20) | next_rx[n]++);
                }
            }
        }
    }
    card_quit(&c);
}

static uint64_t hdsp_u64(Card *c, const char *prop)
{
    QDict *r = qtest_qmp(c->qts, "{ 'execute': 'qom-get', 'arguments': "
                         "{ 'path': '/machine/peripheral/hdsp', "
                         "'property': %s } }", prop);
    uint64_t v;

    g_assert_true(qdict_haskey(r, "return"));
    v = qdict_get_int(r, "return");
    qobject_unref(r);
    return v;
}

static uint64_t hdsp_inline_cycles(Card *c)
{
    return hdsp_u64(c, "x-dsp-inline-cycles");
}

/*
 * Bursts of i960 polls of a busy core: its own thread catches it up, and the
 * main loop runs next to none of its cycles (91k before, of about 300k).
 */
static void test_threads_no_main_loop_catch_up(void)
{
    Card c = card_start(FW_PROXY, THREADS ",x-dsp-sync=off");
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    uint64_t before = hdsp_inline_cycles(&c);

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, busy, ARRAY_SIZE(busy));
    for (unsigned i = 0; i < 20; i++) {
        Proxy *p = g_new0(Proxy, 1);

        for (unsigned k = 0; k < 60; k++) {
            px_hp_read(p, 0, HP_HSTR);              /* a burst of polls */
        }
        px_run(&c, p);
        g_free(p);
    }
    g_assert_cmpuint(hdsp_inline_cycles(&c) - before, <, 50000);
    card_quit(&c);
}

/*
 * An interpreter core left 50 ms behind (it runs slower than the clock):
 * one access runs at most the 2 ms catch-up of it on the main loop.
 */
static void test_threads_late_core_bounded(void)
{
    Card c = card_start(FW_PROXY, THREADS ",x-dsp-sync=off,dsp-engine=interp");
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    uint64_t before;
    int64_t t0;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, busy, ARRAY_SIZE(busy));
    qtest_clock_step(c.qts, 50 * 1000 * 1000);
    before = hdsp_inline_cycles(&c);
    t0 = g_get_monotonic_time();
    hp_read(&c, 0, HP_HSTR);
    g_test_message("access %" PRId64 " us, inline %" PRIu64 " cycles",
                   g_get_monotonic_time() - t0,
                   hdsp_inline_cycles(&c) - before);
    g_assert_cmpuint(hdsp_inline_cycles(&c) - before, <=, 250 * 1000);
    card_quit(&c);
}

/*
 * DMA channel 2 stalled on a full FIFO leaves cores that lag their threads (a
 * 1 GHz clock) alone: the main loop ran 27M of their cycles on its retries.
 */
static void test_threads_dma2_stall(void)
{
    Card c = card_start(FW_PROXY, THREADS ",x-dsp-sync=off,dsp-engine=interp"
                        ",dsp-clock=1000000000");
    const uint32_t busy[] = { 0x000008, JMP(0x100) };       /* inc a; jmp */
    uint64_t before = hdsp_inline_cycles(&c);
    Proxy *p = g_new0(Proxy, 1);

    card_boot(&c);
    for (unsigned n = 0; n < 2; n++) {
        dsp_release(&c, n);
        dsp_boot(&c, n, 0x100, busy, ARRAY_SIZE(busy));
    }
    px_write(p, DMA2_DESC, 0);              /* to DSP 0, which never reads */
    px_write(p, DMA2_DESC + 4, DSP_BASE(0) + HP_DATA);
    px_write(p, DMA2_DESC + 8, 0);
    px_write(p, DMA2_DESC + 12, DMA2_BUF);
    px_write(p, DMA2_DESC + 16, 4 * 64);
    px_write(p, DMA2_DESC + 20, 0x7);
    px_write(p, DMA2, 1);
    px_write(p, DMA2 + 0x10, DMA2_DESC);
    px_run(&c, p);
    qtest_clock_step(c.qts, 20 * 1000 * 1000);
    g_assert_cmpuint(hdsp_inline_cycles(&c) - before, <, 50000);
    g_free(p);
    card_quit(&c);
}

/*
 * DMA channel 2 into a threaded core that reads every word keeps its pace once
 * the main loop stops running the core: 66 words in 1 ms, 36 without a wait.
 */
static void test_threads_dma2_rate(void)
{
    Card c = card_start(FW_PROXY, THREADS ",x-dsp-sync=off");
    const uint32_t prog[] = {
        /* 0x100 */ JCLR_PP(2, X_DSR), 0x100,           /* wait for a word */
        /* 0x102 */ MOVEP_RD(REG_A1, X_DRXR),
        /* 0x103 */ JMP(0x100),
    };
    Proxy *p = g_new0(Proxy, 1);
    unsigned ladr;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 500 * 1000);
    px_write(p, DMA2_DESC, 0);
    px_write(p, DMA2_DESC + 4, DSP_BASE(0) + HP_DATA);
    px_write(p, DMA2_DESC + 8, 0);
    px_write(p, DMA2_DESC + 12, DMA2_BUF);
    px_write(p, DMA2_DESC + 16, 4 * 1000);
    px_write(p, DMA2_DESC + 20, 0x7);
    px_write(p, DMA2, 1);
    px_write(p, DMA2 + 0x10, DMA2_DESC);
    px_run(&c, p);
    g_free(p);
    qtest_clock_step(c.qts, 1000 * 1000);
    p = g_new0(Proxy, 1);
    ladr = px_read(p, DMA2 + 0x1c);         /* the channel's local address */
    px_run(&c, p);
    g_assert_cmpuint((p->val[ladr] - DMA2_BUF) / 4, >=, 50);
    g_free(p);
    card_quit(&c);
}

static void test_threads_fifo_order(void)
{
    threads_echo(1, 40, false);
}

/* All four cores at once, with the VM stopped and resumed between bursts. */
static void test_threads_stress(void)
{
    threads_echo(NUM_DSP, 120, true);
}

/*
 * The i960 on its own thread while the main loop hammers the card: window
 * writes to DRAM read back, messages are echoed, and every core's words
 * come back in order, with no deadlock between the card lock and the BQL.
 */
static Card iop_async_run(const char *extra)
{
    Card c = card_start(FW_PROXY, extra);
    uint32_t next_tx[NUM_DSP] = { 0 }, next_rx[NUM_DSP] = { 0 };

    c.async = true;
    for (unsigned i = 0; i < 20000 && !c.fn0; i++) {
        qtest_clock_step(c.qts, 100 * 1000);
        g_usleep(100);
        c.fn0 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 0));
    }
    g_assert_nonnull(c.fn0);
    c.fn1 = qpci_device_find(c.bus, QPCI_DEVFN(SLOT, 1));
    c.bar = qpci_iomap(c.fn1, 0, &c.barsize);
    qpci_device_enable(c.fn1);
    for (unsigned n = 0; n < NUM_DSP; n++) {
        dsp_release(&c, n);
        dsp_boot(&c, n, 0x100, echo_prog, ARRAY_SIZE(echo_prog));
    }
    for (unsigned r = 0; r < 40; r++) {
        Proxy *p = g_new0(Proxy, 1);
        uint32_t msg = 0x100 + r;
        unsigned k;

        for (unsigned n = 0; n < NUM_DSP; n++) {
            for (unsigned i = 0; i < 1 + r % 6; i++) {
                px_hp_write(p, n, HP_DATA, (n << 20) | next_tx[n]++);
            }
        }
        wr(&c, 0x10, msg);
        for (unsigned i = 0; i < 64; i++) {
            wr(&c, 0x200000 + 4 * i, (r << 16) | i);
        }
        px_run(&c, p);
        g_free(p);
        for (k = 0; k < 20000 && rd(&c, 0x18) != msg + 1; k++) {
            g_assert_cmphex(rd(&c, 0x200000 + 4 * (k % 64)), ==,
                            (r << 16) | (k % 64));
            qtest_clock_step(c.qts, 100 * 1000);
            g_usleep(100);
        }
        g_assert_cmphex(rd(&c, 0x18), ==, msg + 1);
        for (unsigned n = 0; n < NUM_DSP; n++) {
            for (k = 0; k < 3000 && next_rx[n] < next_tx[n]; k++) {
                uint32_t out[16];
                unsigned got = dsp_words(&c, n, out, 16);

                for (unsigned i = 0; i < got; i++) {
                    g_assert_cmphex(out[i], ==, (n << 20) | next_rx[n]++);
                }
            }
            g_assert_cmpuint(next_rx[n], ==, next_tx[n]);
        }
    }
    g_test_message("card lock waits that let the BQL go: %" PRIu64,
                   hdsp_u64(&c, "x-card-bql-drops"));
    return c;
}

static void test_threads_iop_async(void)
{
    Card c = iop_async_run(THREADS ",x-dsp-sync=off,x-iop-sync=off");

    card_quit(&c);
}

/*
 * The same with x-dsp-exact's slices on the card thread and no x-iop-sync:
 * host accesses meet slices in progress, and must wait for them.
 */
static void test_exact_card_async(void)
{
    if (!have_jit()) {
        return;
    }
    for (unsigned w = 1; w <= 4; w *= 2) {
        g_autofree char *extra = g_strdup_printf(",x-dsp-exact=on,"
                                                 "x-iop-sync=off,"
                                                 "x-dsp-workers=%u", w);
        Card c = iop_async_run(extra);

        g_assert_cmpuint(hdsp_u64(&c, "x-dsp-card-slices"), >, 0);
        card_quit(&c);
    }
}

/*
 * Words loaded into a booting core never wait for its thread: it has no work
 * until the load ends, so an access does not wake it (each one waited before).
 */
static void test_threads_load_no_wait(void)
{
    Card c = card_start(FW_PROXY, THREADS ",x-dsp-sync=off");
    Proxy *p = g_new0(Proxy, 1);
    uint64_t before;

    card_boot(&c);
    dsp_release(&c, 0);
    px_hp_write(p, 0, HP_HCTR, 0x900);
    px_hp_write(p, 0, HP_DATA, 400);
    px_hp_write(p, 0, HP_DATA, 0x100);
    px_run(&c, p);
    g_free(p);
    g_usleep(20 * 1000);                    /* the thread parks */
    before = hdsp_u64(&c, "x-dsp-access-waits");
    p = g_new0(Proxy, 1);
    for (unsigned i = 0; i < 200; i++) {
        px_hp_write(p, 0, HP_DATA, 0);      /* nop */
    }
    px_run(&c, p);
    g_free(p);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-access-waits") - before, ==, 0);
    card_quit(&c);
}

/*
 * An i960 poll loop against a running core sees its echoed words in order,
 * and the i960 gets at most dsp-skew-ns (20 us) past the slowest core.
 */
static void test_threads_iop_bounded(void)
{
    Card c = card_start_fresh(FW_PROXY, THREADS ",x-dsp-sync=off");
    uint32_t sent = 1, next = 1;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, echo_prog, ARRAY_SIZE(echo_prog));
    for (unsigned round = 0; round < 20; round++) {
        Proxy *p = g_new0(Proxy, 1);
        unsigned st[100], dat[100];

        for (unsigned k = 0; k < 8; k++) {
            px_hp_write(p, 0, HP_DATA, sent++);
        }
        for (unsigned k = 0; k < 100; k++) {
            st[k] = px_hp_read(p, 0, HP_HSTR);
            dat[k] = px_hp_read(p, 0, HP_DATA);
        }
        px_run(&c, p);
        for (unsigned k = 0; k < 100; k++) {
            if (p->val[dat[k]]) {
                g_assert_cmphex(p->val[dat[k]], ==, next++);
            } else {
                g_assert_false(p->val[st[k]] & HSTR_HRRQ);
            }
        }
        g_free(p);
    }
    g_assert_cmpuint(next, >, 100);
    g_assert_cmpuint(hdsp_u64(&c, "x-dsp-bound-fallbacks"), ==, 0);
    g_assert_cmpuint(hdsp_u64(&c, "x-iop-max-lead-ns"), <=, 20 * 1000 + 1000);
    card_quit(&c);
}

/*
 * DMA rewrites code in external RAM through X, which shares the array with
 * P: the core runs the new words, not what it ran there before.
 */
static void test_dsp_ext_code_rewritten(void)
{
    Card c = card_start(FW_PROXY, "");
    uint32_t out[4], prog[48];
    unsigned i = 0, wait;

    for (unsigned pass = 0; pass < 2; pass++) {
        PUT_PP(prog, i, X_DSR_CH(0), X_DRXR);
        PUT_PP(prog, i, X_DDR_CH(0), 0x400100);
        PUT_PP(prog, i, X_DCO_CH(0), 2);
        PUT_PP(prog, i, X_DCR_CH(0), DCR(0x1c, DAM_INC_NONE, SP_X, SP_X));
        wait = 0x100 + i;
        prog[i++] = JCLR_PP(3, X_DSR);          /* HF0: the words are in */
        prog[i++] = wait;
        prog[i++] = JSR_LONG;
        prog[i++] = 0x400100;
        wait = 0x100 + i;
        prog[i++] = JCLR_PP(3, X_DSR) | 0x20;   /* until HF0 clears */
        prog[i++] = wait;
    }
    prog[i] = JMP(0x100 + i);
    i++;

    card_boot(&c);
    dsp_release(&c, 0);
    dsp_boot(&c, 0, 0x100, prog, i);
    for (unsigned pass = 0; pass < 2; pass++) {
        uint32_t word = pass ? 0xbbbbbb : 0xaaaaaa;

        qtest_clock_step(c.qts, 500 * 1000);
        hp_write(&c, 0, HP_DATA, MOVEP_IPP(X_DTXS));
        hp_write(&c, 0, HP_DATA, word);
        hp_write(&c, 0, HP_DATA, DSP_RTS);
        hp_write(&c, 0, HP_HCTR, 0x908);
        qtest_clock_step(c.qts, 500 * 1000);
        g_assert_cmpuint(dsp_words(&c, 0, out, 4), ==, 1);
        g_assert_cmphex(out[0], ==, word);
        hp_write(&c, 0, HP_HCTR, 0x900);
    }
    card_quit(&c);
}


/*
 * DSP 2 counts ESSI0 receive frames in an interrupt while its main loop stays
 * busy; host command 0xf5 returns the count, read with i960 timer 1.
 */
#define CLICK_FRAMES    16

static unsigned click_program(uint32_t *prog)
{
    unsigned i = 0;

    memset(prog, 0, 0x10b * sizeof(*prog));
    PUT_PP(prog, i, X_IPRP, 1 | (1 << 2));      /* host and ESSI0, level 0 */
    PUT_PP(prog, i, X_DCTR, 0x100001);          /* HCIE */
    PUT_QQ(prog, i, X_CRA0, 0x180000);          /* 24 bit, one slot */
    PUT_QQ(prog, i, X_CRB0, 0x0a0000);          /* RE, RIE, normal mode */
    prog[i++] = ANDI_MR(0xfc);
    prog[i++] = 0x000009;                       /* inc b: always busy */
    prog[i] = JMP(i - 1);
    i++;
    g_assert_cmpuint(i, <=, 0x30);
    prog[0x30] = JSR(0x108);                    /* ESSI0 receive data */
    prog[0xf4] = JSR(0x100);                    /* host command 0xf5 */
    prog[0x100] = MOVEP_WR(0x08, X_DTXS);       /* A0 */
    prog[0x101] = DSP_RTI;
    prog[0x108] = MOVEQQ_RD(0x04, X_RX0);       /* to X0, clearing RDF */
    prog[0x109] = 0x000008;                     /* inc a: A0 counts */
    prog[0x10a] = DSP_RTI;
    return 0x10b;
}

/* One click read: frames counted, and timer 1's count just after. */
static void click_read(Card *c, uint64_t *frames, uint32_t *tcr)
{
    Proxy *p = g_new0(Proxy, 1);
    unsigned st[6], dat[6], t;

    px_hp_write(p, 2, HP_HCVR, 0xf5);
    for (unsigned k = 0; k < ARRAY_SIZE(st); k++) {
        st[k] = px_hp_read(p, 2, HP_HSTR);
        dat[k] = px_hp_read(p, 2, HP_DATA);
    }
    t = px_read(p, 0xff000314);
    px_run(c, p);
    *tcr = p->val[t];
    *frames = UINT64_MAX;
    for (unsigned k = 0; k < ARRAY_SIZE(st); k++) {
        if (p->val[st[k]] & HSTR_HRRQ) {
            *frames = p->val[dat[k]];
            break;
        }
    }
    g_assert_cmpuint(*frames, !=, UINT64_MAX);
    g_free(p);
}

/*
 * Clicks between reads @step_ns apart against fs over the i960's time, within
 * two clicks; a lost frame grows past that. @settle waits for a late core.
 */
static void click_steps(Card *c, unsigned steps, int64_t step_ns,
                        unsigned settle)
{
    uint64_t f0, f1, first;
    uint32_t t0, t1, start;

    click_read(c, &f0, &t0);
    first = f0;
    start = t0;
    for (unsigned k = 0; k < steps; k++) {
        double want;
        int64_t got;

        qtest_clock_step(c->qts, step_ns);
        if (settle) {
            int64_t deadline = g_get_monotonic_time() +
                               (int64_t)settle * (step_ns / 1000);

            /* The first read finds the core late; poll until it catches up. */
            click_read(c, &f1, &t1);
            for (;;) {
                want = (double)(t0 - t1) / 66e6 * 48000 / CLICK_FRAMES;
                got = (int64_t)(f1 / CLICK_FRAMES) -
                      (int64_t)(f0 / CLICK_FRAMES);
                if (fabs(got - want) < 3 ||
                    g_get_monotonic_time() >= deadline) {
                    break;
                }
                g_usleep(1000);
                click_read(c, &f1, &t1);
            }
        } else {
            click_read(c, &f1, &t1);
            want = (double)(t0 - t1) / 66e6 * 48000 / CLICK_FRAMES;
            got = (int64_t)(f1 / CLICK_FRAMES) - (int64_t)(f0 / CLICK_FRAMES);
        }
        if (fabs(got - want) > 2) {
            g_test_message("step %u: %" PRId64 " clicks, want %.2f", k, got,
                           want);
        }
        g_assert_cmpfloat(fabs(got - want), <, 3);
        f0 = f1;
        t0 = t1;
    }
    g_assert_cmpfloat(fabs((double)(f1 / CLICK_FRAMES) -
                           (double)(first / CLICK_FRAMES) -
                           (double)(start - t1) / 66e6 * 48000 / CLICK_FRAMES),
                      <, 3);
}

static void test_click_rate(const void *extra)
{
    Card c = card_start(FW_PROXY, extra);
    unsigned settle = strstr(extra, "dsp-clock") ||
                      strstr(extra, "x-dsp-sync=off") ? 20 : 0;
    uint32_t prog[0x10b];
    unsigned len = click_program(prog);
    Proxy *p = g_new0(Proxy, 1);

    card_boot(&c);
    px_write(p, 0xff000310, 0x7fffffff);        /* stopped: TRR loads TCR */
    px_write(p, 0xff000318, 0x02);              /* enable, bus clock */
    px_run(&c, p);
    g_free(p);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0, prog, len);
    qtest_clock_step(c.qts, 200 * 1000);
    click_steps(&c, 20, 10 * 1000 * 1000, settle);
    click_steps(&c, 1, 200 * 1000 * 1000, settle);
    card_quit(&c);
}

/*
 * HINTA once every 1024 frames, and the i960 clearing it with host command
 * 0xfc as the module does: XINT4 is served fs / 1024 times a second, as the
 * clear reaches the i960 before it looks again.
 */
static void test_hinta_rate(const void *extra)
{
    Card c = card_start(FW_PROXY | FW_XINT4_CLEAR, extra);
    uint32_t prog[0xfe] = { 0 };
    unsigned i = 0, loop;
    uint32_t n0, n1;

    PUT_PP(prog, i, X_DCTR, 0x100000);
    PUT_QQ(prog, i, X_CRA0, 0x180000);          /* 24 bit, one slot */
    PUT_QQ(prog, i, X_CRB0, 0x020000);          /* RE, normal mode */
    loop = i;
    prog[i++] = 0x060084;                       /* do #1024 */
    prog[i++] = loop + 4;
    prog[i++] = JCLR_QQ(7, X_SSISR0);           /* RDF: a frame came in */
    prog[i] = i - 1;
    i++;
    prog[i++] = MOVEQQ_RD(0x04, X_RX0);         /* to X0, clearing RDF */
    PUT_PP(prog, i, X_DCTR, 0x100040);          /* HINT */
    prog[i] = JMP(loop);
    i++;
    prog[0xfc] = MOVEP_IPP(X_DCTR);             /* fast: clear HINT */
    prog[0xfd] = 0x100000;

    card_boot(&c);
    dsp_release(&c, 2);
    dsp_boot(&c, 2, 0, prog, ARRAY_SIZE(prog));
    qtest_clock_step(c.qts, 25 * 1000 * 1000);
    n0 = rd(&c, SCR(S_XINT4));
    for (unsigned k = 0; k < 50; k++) {
        qtest_clock_step(c.qts, 10 * 1000 * 1000);
    }
    n1 = rd(&c, SCR(S_XINT4));
    g_test_message("%u XINT4 clears in 0.5 s, want %.1f", n1 - n0,
                   24000.0 / 1024);
    g_assert_cmpfloat(fabs((n1 - n0) - 24000.0 / 1024), <=, 24000.0 / 10240);
    card_quit(&c);
}

/* Register a DSP subtest, and a copy that runs with live core threads. */
typedef void (*TestFn)(void);

static void run_live(const void *fn)
{
    live_threads = true;
    (*(const TestFn *)fn)();
    live_threads = false;
}

static void add_dsp(const char *name, TestFn fn)
{
    g_autofree char *path = g_strdup_printf("/sgi-sonic-hdsp/%s", name);

    qtest_add_func(path, fn);
    /* hdsp_initf ignores SONIC_HDSP_EXACT under live_threads. */
    if (!getenv("SONIC_HDSP_EXACT")) {
        TestFn *copy = g_new(TestFn, 1);
        g_autofree char *live = g_strdup_printf("/sgi-sonic-hdsp/threads/live/%s",
                                                name);

        *copy = fn;
        qtest_add_data_func_full(live, copy, run_live, g_free);
    }
}

int main(int argc, char **argv)
{
    bool exact_env, workers_env, threads_env, is_default, is_jit_only;

    g_test_init(&argc, &argv, NULL);
    exact_env = getenv("SONIC_HDSP_EXACT") != NULL;
    workers_env = exact_env && getenv("SONIC_HDSP_WORKERS") != NULL;
    threads_env = getenv("SONIC_HDSP_THREADS") != NULL;
    is_default = !engine_is_jit() && !exact_env && !threads_env;
    is_jit_only = engine_is_jit() && !exact_env && !threads_env;

    /* PCI, i960, flash and DMA-only cases do not depend on the DSP backend. */
    if (is_default) {
        qtest_add_func("/sgi-sonic-hdsp/retry-until-cleared",
                       test_retry_until_cleared);
        qtest_add_func("/sgi-sonic-hdsp/identity", test_identity);
        qtest_add_func("/sgi-sonic-hdsp/translate-rule", test_translate_rule);
        qtest_add_func("/sgi-sonic-hdsp/message-handshake",
                       test_message_handshake);
        qtest_add_func("/sgi-sonic-hdsp/queue-ports", test_queue_ports);
        qtest_add_func("/sgi-sonic-hdsp/glue-and-uart", test_glue_and_uart);
        qtest_add_func("/sgi-sonic-hdsp/dram-size", test_dram_size);
        qtest_add_func("/sgi-sonic-hdsp/flash-program", test_flash_program);
        qtest_add_func("/sgi-sonic-hdsp/dsp-function-reset",
                       test_dsp_function_reset);
        qtest_add_func("/sgi-sonic-hdsp/flash-refused", test_flash_refused);
        qtest_add_func("/sgi-sonic-hdsp/type1-scan", test_type1_scan);
        qtest_add_func("/sgi-sonic-hdsp/eeprom-read", test_eeprom_read);
        qtest_add_func("/sgi-sonic-hdsp/dma-loop-bounded",
                       test_dma_loop_bounded);
        qtest_add_func("/sgi-sonic-hdsp/dma-big-loop", test_dma_big_loop);
        qtest_add_func("/sgi-sonic-hdsp/threads/migration-blocked",
                       test_migration_threads_blocked);
        qtest_add_func("/sgi-sonic-hdsp/threads/snapshot-blocked",
                       test_threads_snapshot_blocked);
        qtest_add_func("/sgi-sonic-hdsp/migration", test_migration);
        qtest_add_func("/sgi-sonic-hdsp/migration-dirty-dram",
                       test_migration_dirty_dram);
        qtest_add_func("/sgi-sonic-hdsp/migration-dsp", test_migration_dsp);
        qtest_add_func("/sgi-sonic-hdsp/migration-dsp-hold",
                       test_migration_dsp_hold);
    }
    if (is_jit_only) {
        qtest_add_func("/sgi-sonic-hdsp/migration-jit-blocked",
                       test_migration_jit_blocked);
    }
    add_dsp("dsp/runs-program", test_dsp_runs_program);
    add_dsp("dsp/boot-hf0", test_dsp_boot_hf0);
    qtest_add_data_func("/sgi-sonic-hdsp/dsp/host-command", "",
                        test_dsp_host_command);
    add_dsp("dsp/host-command-masked", test_dsp_host_command_masked);
    add_dsp("dsp/hi32-flags", test_dsp_hi32_flags);
    add_dsp("dsp/level-edges", test_dsp_level_edges);
    add_dsp("dsp/unmask-latency", test_dsp_unmask_latency);
    /* A core up to the skew ahead can overrun the one-word ESSI1 chain. */
    if (!exact_env) {
        qtest_add_func("/sgi-sonic-hdsp/dsp/essi-link", test_dsp_essi_link);
    }
    add_dsp("dsp/essi1-idle-unlinked", test_dsp_essi1_idle_unlinked);
    add_dsp("dsp/essi-unlinked", test_dsp_essi_unlinked);
    add_dsp("dsp/timer-dma", test_dsp_timer_dma);
    qtest_add_data_func("/sgi-sonic-hdsp/dsp/interrupt-out", "",
                        test_dsp_interrupt_out);
    /* hdsp_initf ignores SONIC_HDSP_EXACT on dsp-threads=on cards. */
    if (!exact_env) {
        qtest_add_func("/sgi-sonic-hdsp/threads/fifo-order",
                       test_threads_fifo_order);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/host-command", THREADS,
                            test_dsp_host_command);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/interrupt-out", THREADS,
                            test_dsp_interrupt_out);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/audio-samples", THREADS,
                            test_audio_samples);
        qtest_add_func("/sgi-sonic-hdsp/threads/stress", test_threads_stress);
        qtest_add_func("/sgi-sonic-hdsp/threads/iop-async",
                       test_threads_iop_async);
        qtest_add_func("/sgi-sonic-hdsp/threads/load-no-wait",
                       test_threads_load_no_wait);
        qtest_add_func("/sgi-sonic-hdsp/threads/iop-bounded",
                       test_threads_iop_bounded);
        qtest_add_func("/sgi-sonic-hdsp/threads/no-main-loop-catch-up",
                       test_threads_no_main_loop_catch_up);
        qtest_add_func("/sgi-sonic-hdsp/threads/dma2-rate",
                       test_threads_dma2_rate);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/hinta-rate",
                            THREADS ",x-dsp-sync=off", test_hinta_rate);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/click-rate",
                            THREADS ",x-dsp-sync=off",
                            test_click_rate);
        qtest_add_data_func("/sgi-sonic-hdsp/threads/click-rate-late-core",
                            THREADS ",x-dsp-sync=off,dsp-clock=1000000000",
                            test_click_rate);
    }
    if (is_default) {
        qtest_add_func("/sgi-sonic-hdsp/threads/late-core-bounded",
                       test_threads_late_core_bounded);
        qtest_add_func("/sgi-sonic-hdsp/threads/dma2-stall",
                       test_threads_dma2_stall);
    }
    qtest_add_data_func("/sgi-sonic-hdsp/click-rate", "", test_click_rate);
    qtest_add_data_func("/sgi-sonic-hdsp/hinta-rate", "", test_hinta_rate);
    add_dsp("box/commands", test_box_commands);
    add_dsp("box/absent", test_box_absent);
    add_dsp("box/command-once", test_box_command_once);
    qtest_add_data_func("/sgi-sonic-hdsp/box/audio-samples", "",
                        test_audio_samples);
    add_dsp("dsp/slot-counts", test_slot_counts);
    add_dsp("dsp/essi0-internal-clock-tde", test_dsp_essi0_internal_clock_tde);
    add_dsp("dsp/dma-counter-mode-a", test_dsp_dma_counter_mode_a);
    add_dsp("dsp/dma-counter-mode-b", test_dsp_dma_counter_mode_b);
    add_dsp("dsp/dma-mode101-interrupt", test_dsp_dma_mode101_interrupt);
    add_dsp("dsp/glue-request-leaves-pin", test_glue_request_leaves_pin);
    add_dsp("dsp/hinta-to-xint4", test_dsp_hinta_to_xint4);
    if (is_default) {
        qtest_add_func("/sgi-sonic-hdsp/timer-counts-in-slice",
                       test_timer_counts_in_slice);
        qtest_add_func("/sgi-sonic-hdsp/timer1-terminal-count",
                       test_timer1_terminal_count);
    }
    qtest_add_func("/sgi-sonic-hdsp/dma2-chain-to-dsp",
                   test_dma2_chain_to_dsp);
    qtest_add_func("/sgi-sonic-hdsp/dma2-chain-to-dsp-long",
                   test_dma2_chain_to_dsp_long);
    qtest_add_func("/sgi-sonic-hdsp/dma2-from-dsp", test_dma2_from_dsp);
    add_dsp("dsp/essi0-tfs-slot0", test_dsp_essi0_tfs_slot0);
    add_dsp("dsp/ssisr-tue", test_ssisr_tue);
    add_dsp("dsp/ssisr-tue-tsr", test_ssisr_tue_tsr);
    qtest_add_func("/sgi-sonic-hdsp/dsp/ssisr-roe", test_ssisr_roe);
    add_dsp("dsp/timer-overflow", test_timer_overflow);
    add_dsp("dsp/timer-dma-period", test_timer_dma_period);
    qtest_add_func("/sgi-sonic-hdsp/dsp/default-clock", test_dsp_default_clock);
    qtest_add_func("/sgi-sonic-hdsp/dsp/xmit-stream", test_dsp_xmit_stream);
    add_dsp("dsp/host-command-priority-off",
            test_dsp_host_command_priority_off);
    add_dsp("dsp/boot-zero-count", test_dsp_boot_zero_count);
    add_dsp("dsp/io-ram", test_dsp_io_ram);
    add_dsp("dsp/io-ram-alias", test_dsp_io_ram_alias);
    add_dsp("dsp/ext-sram-xy", test_dsp_ext_sram_xy);
    add_dsp("dsp/tio1-irqc", test_dsp_tio1_irqc);
    add_dsp("dsp/timer-irq-taken", test_dsp_timer_irq_taken);
    /*
     * Exact cases force dsp-engine=jit and x-dsp-exact=on themselves, so they
     * only vary under SONIC_HDSP_WORKERS (unless they pin x-dsp-workers).
     */
    if (is_default || workers_env) {
        qtest_add_func("/sgi-sonic-hdsp/exact/flag-time", test_exact_flag_time);
        qtest_add_func("/sgi-sonic-hdsp/exact/irqc-time", test_exact_irqc_time);
        qtest_add_func("/sgi-sonic-hdsp/exact/irqc-woken",
                       test_exact_irqc_woken);
        qtest_add_func("/sgi-sonic-hdsp/exact/dsp3-wake", test_exact_dsp3_wake);
        qtest_add_func("/sgi-sonic-hdsp/exact/irqc-gate", test_exact_irqc_gate);
        qtest_add_func("/sgi-sonic-hdsp/exact/irqc-iprc", test_exact_irqc_iprc);
        qtest_add_func("/sgi-sonic-hdsp/exact/write-order",
                       test_exact_write_order);
        qtest_add_func("/sgi-sonic-hdsp/exact/host-event",
                       test_exact_host_event);
        qtest_add_func("/sgi-sonic-hdsp/exact/watch-set", test_exact_watch_set);
        qtest_add_func("/sgi-sonic-hdsp/exact/irqc-parked",
                       test_exact_irqc_parked);
        qtest_add_func("/sgi-sonic-hdsp/exact/park-after-setup",
                       test_exact_park_after_setup);
        qtest_add_func("/sgi-sonic-hdsp/exact/two-word-poll",
                       test_exact_two_word_poll);
        qtest_add_func("/sgi-sonic-hdsp/exact/parked-timer-dma",
                       test_exact_parked_timer_dma);
        qtest_add_func("/sgi-sonic-hdsp/exact/timer-start",
                       test_exact_timer_start);
        qtest_add_func("/sgi-sonic-hdsp/exact/idle-raise",
                       test_exact_idle_raise);
        qtest_add_func("/sgi-sonic-hdsp/exact/dcr-timer", test_exact_dcr_timer);
        qtest_add_func("/sgi-sonic-hdsp/exact/essi-start",
                       test_exact_essi_start);
        qtest_add_func("/sgi-sonic-hdsp/exact/slots-while-parked",
                       test_exact_slots_while_parked);
        qtest_add_func("/sgi-sonic-hdsp/exact/wake-pass", test_exact_wake_pass);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-lag", test_card_lag);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-wait-piece",
                       test_card_wait_piece);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-wait-piece-poll",
                       test_card_wait_piece_poll);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-defer-access",
                       test_card_defer_access);
        qtest_add_func("/sgi-sonic-hdsp/exact/overrun-once",
                       test_exact_overrun_once);
        qtest_add_func("/sgi-sonic-hdsp/exact/wake-behind-waiter",
                       test_exact_wake_behind_waiter);
        qtest_add_func("/sgi-sonic-hdsp/exact/access-clock",
                       test_exact_access_clock);
        qtest_add_func("/sgi-sonic-hdsp/exact/fit-steps", test_exact_fit_steps);
        qtest_add_func("/sgi-sonic-hdsp/exact/rep-event", test_exact_rep_event);
        qtest_add_func("/sgi-sonic-hdsp/exact/goal-fit", test_exact_goal_fit);
        qtest_add_func("/sgi-sonic-hdsp/exact/cut-compiles",
                       test_exact_cut_compiles);
        qtest_add_func("/sgi-sonic-hdsp/exact/cut-loop", test_exact_cut_loop);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-ring", test_order_ring);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-slack", test_order_slack);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-cross", test_order_cross);
        qtest_add_func("/sgi-sonic-hdsp/exact/slot-clock",
                       test_exact_slot_clock);
        qtest_add_func("/sgi-sonic-hdsp/exact/poll-skip", test_exact_poll_skip);
        qtest_add_func("/sgi-sonic-hdsp/exact/uncounted-timer",
                       test_exact_uncounted_timer);
        qtest_add_func("/sgi-sonic-hdsp/exact/host-read", test_exact_host_read);
        qtest_add_func("/sgi-sonic-hdsp/exact/reset-waiting",
                       test_exact_reset_waiting);
    }
    if (is_default) {
        qtest_add_func("/sgi-sonic-hdsp/exact/workers", test_exact_workers);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-thread",
                       test_exact_card_thread);
        qtest_add_func("/sgi-sonic-hdsp/exact/card-async",
                       test_exact_card_async);
        qtest_add_func("/sgi-sonic-hdsp/exact/worker-map",
                       test_exact_worker_map);
        qtest_add_func("/sgi-sonic-hdsp/exact/workers-refused",
                       test_exact_workers_refused);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-slack-refused",
                       test_order_slack_refused);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-slip", test_order_slip);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-ahead", test_order_ahead);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-poll", test_order_poll);
        qtest_add_func("/sgi-sonic-hdsp/exact/order-workers",
                       test_order_workers);
        qtest_add_func("/sgi-sonic-hdsp/exact/park-wake", test_exact_park_wake);
    }
    if (g_test_perf()) {
        qtest_add_func("/sgi-sonic-hdsp/exact/card-wait-piece-poll-speed",
                       test_card_wait_piece_poll_speed);
    }
    if (!exact_env) {
        qtest_add_data_func("/sgi-sonic-hdsp/threads/refills",
                            THREADS ",x-dsp-sync=on", test_dsp_refills);
    }
    add_dsp("dsp/essi0-pc1", test_dsp_essi0_pc1);
    add_dsp("dsp/essi0-on-demand", test_dsp_essi0_on_demand);
    add_dsp("dsp/ext-code-rewritten", test_dsp_ext_code_rewritten);
    add_dsp("dsp/ext-p-shares-xy", test_dsp_ext_p_shares_xy);
    qtest_add_func("/sgi-sonic-hdsp/dma2-ahead-of-core-write",
                   test_dma2_ahead_of_core_write);
    add_dsp("dsp/host-fifo-holds", test_dsp_host_fifo_holds);
    add_dsp("dsp/host-poll-sees-drain", test_dsp_host_poll_sees_drain);
    if (is_default) {
        qtest_add_func("/sgi-sonic-hdsp/sec-config-subword",
                       test_sec_config_subword);
    }
    qtest_add_func("/sgi-sonic-hdsp/system-reset-dsp", test_system_reset_dsp);

    int ret = g_test_run();
    card_pool_cleanup();
    return ret;
}
