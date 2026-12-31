/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SHub 1 junk bus device mapping, on a fixture machine with a 16550.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-shub-test-util.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

#define LOCAL 0x8000000000ULL
#define GLOBAL 0x800000000ULL       /* node 0 */
#define UART 0x7fed40000ULL
#define LINE_STATUS (UART + 0x28)   /* register 5, shifted left by 3 */
#define SCRATCH (UART + 0x38)       /* register 7 */
#define IPI_INT 0x110000380ULL
#define SLICE_PRESENT 0x120020080ULL
#define EVENT 0x110010000ULL
#define LOCAL_INT_CONFIG5 0x110000980ULL
#define LOCAL_INT_ENABLE5 0x110000a00ULL
#define RTC_INT_CONFIG 0x110001480ULL
#define RTC_INT_ENABLE 0x110001500ULL
#define RTC_CTL 0x110060280ULL
#define INT_CMP 0x1101b0080ULL
#define RTC 0x1101c0000ULL
#define SCRATCH2 0x1101d0100ULL
#define SHUB_ID 0x110060580ULL
#define FW_WORD_1540 0x150031540ULL
#define CPU_HIST 0x150031500ULL
#define CRB_MSG 0x120000000ULL
#define CRB_QUIESCE 0x1000100000000ULL
#define EVENT_ALIAS 0x110010008ULL
#define II_INT0 0x110000000ULL
#define II_INT1 0x110000100ULL
#define II_INT0_CONFIG 0x110000080ULL
#define BTE0 0x1c10000ULL
#define SCRATCH1 0x1101d0080ULL
#define CHIP_WORD 0x100000000ULL
#define RTC_REG 0x1101c0000ULL
#define VEC_DATA 0x110066000ULL
#define VEC_PARMS 0x110066080ULL
#define VEC_ROUTE 0x110066100ULL
#define VEC_RDDATA 0x110074000ULL
#define VEC_STATUS 0x110074100ULL
#define VEC_START (1ULL << 62)
#define VEC_BUSY (1ULL << 63)
#define NI_LLP_STAT 0x150000000ULL
#define NI_FLOW_0 0x150001040ULL
#define NI_STRIDE 0x2000ULL
#define ROUTE_END 0xf00000000ULL
#define NO_REPLY 0xdeadbeefdeadbeefULL
/* The II link control and status word: global form, and the local window's. */
#define II_LLP_CSR_GLOBAL 0x1c00128ULL
#define II_LLP_CSR_LOCAL 0x1400128ULL
#define II_LLP_PEER_BIT (1ULL << 13)
#define NASID_SHIFT 38
#define PEER_NASID 2
#define PIO_WRITE_STATUS 0x120070200ULL
#define SLICE_REC 0x110030000ULL
#define LOCK_STATUS 0x1101d0208ULL
#define LOCK2_STATUS 0x1101d0188ULL
#define CAM_WORDS 0x120060100ULL
#define LB_HOLE 0x110050608ULL
#define LB_ERROR_SUMMARY 0x110050580ULL
#define PEER_WINDOW(nasid) (GLOBAL + ((uint64_t)(nasid) << NASID_SHIFT))
/* The PROM's scrub store: 8 zero bytes in the memory space of NASID 0x400. */
#define SCRUB_STORE 0x10033fffff600ULL
/* A PIC's interrupt packet: bit 47 plus the target's NASID in 46:36. */
#define PACKET_TO(nasid) \
    (PACKET_FACE + (1ULL << 47) + ((uint64_t)(nasid) << 36))
/* The fixture's RAM: node 0's, and a peer at NASID 2's cacheable address. */
#define CACHEABLE 0x3000000000ULL
#define PEER_RAM ((uint64_t)PEER_NASID << NASID_SHIFT | CACHEABLE)
/* The SHub's packet face, as the fixture maps it. */
#define PACKET_FACE (1ULL << 50)

static char *tmp_dir;
static char *unimp_log;
static unsigned unimp_serial;
static unsigned unimp_seen;

/* One log file per machine; assert_unmodelled() reads it. */
static const char *unimp_log_next(void)
{
    g_free(unimp_log);
    unimp_log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, unimp_serial++);
    unimp_seen = 0;
    return unimp_log;
}

static QTestState *start_with(const char *args)
{
    QTestState *qts = qtest_initf("%s -d unimp -D %s", args, unimp_log_next());

    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    return qts;
}

static QTestState *start(void)
{
    return start_with("-machine x-shub1-test");
}

static unsigned unimp_count_of(const char *needle)
{
    g_autofree char *contents = NULL;
    const char *p;
    unsigned n = 0;

    if (!g_file_get_contents(unimp_log, &contents, NULL, NULL)) {
        return 0;
    }
    for (p = contents; (p = strstr(p, needle)); p++) {
        n++;
    }
    return n;
}

/* Refusals so far: each is logged as "unsupported". */
static unsigned unimp_count(void)
{
    return unimp_count_of("unsupported");
}

/* A refused access is logged and the VM keeps running. */
static void assert_unmodelled(QTestState *qts)
{
    QDict *reply;

    for (unsigned i = 0; i < 100 && unimp_count() <= unimp_seen; i++) {
        g_usleep(100000);
    }
    g_assert_cmpuint(unimp_count(), >, unimp_seen);
    unimp_seen = unimp_count();
    reply = qtest_qmp(qts, "{'execute': 'query-status'}");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(reply, "return"), "status"),
                    ==, "running");
    qobject_unref(reply);
}

/* Both windows reach the UART: transmitter empty, scratch register kept. */
static void test_uart_in_both_windows(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readb(qts, LOCAL + LINE_STATUS), ==, 0x60);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + LINE_STATUS) & 0xff, ==, 0x60);
    qtest_writeb(qts, LOCAL + SCRATCH, 0xa5);
    g_assert_cmphex(qtest_readb(qts, GLOBAL + SCRATCH), ==, 0xa5);
    qtest_quit(qts);
}

/* An IER write that leaves THRI set while THRE is set raises it again. */
static void test_uart_ier_rearm(void)
{
    QTestState *qts = start();
    const uint64_t ier = LOCAL + UART + 0x08, iir = LOCAL + UART + 0x10;

    qtest_writeb(qts, iir, 0x01);               /* FIFOs on */
    qtest_writeb(qts, ier, 0x02);
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x02);
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x01);   /* consumed */
    qtest_writeb(qts, ier, 0x02);               /* same value, THRE still set */
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x02);
    qtest_quit(qts);
}

/*
 * The UART's interrupt line latches bit 20 of the event register and, with
 * local interrupt 5 enabled, sends its message; the alias clears the bit
 * even while the line is still high.
 */
static void test_uart_event_bit_20(void)
{
    QTestState *qts = start();
    const uint64_t ier = LOCAL + UART + 0x08, iir = LOCAL + UART + 0x10;

    qtest_writeq(qts, LOCAL + LOCAL_INT_CONFIG5, 0xe9ULL << 52);
    qtest_writeq(qts, LOCAL + LOCAL_INT_ENABLE5, 1ULL << 13);
    qtest_writeb(qts, iir, 0x01);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    qtest_writeb(qts, ier, 0x02);               /* THRE interrupt: line up */
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 1ULL << 20);
    /* Vector 0xe9 is bit 41 of the fourth IRR word. */
    for (unsigned i = 0; i < 500 && irr_of(qts, 0, 3) == 0; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(irr_of(qts, 0, 3), ==, 1ULL << 41);
    /* The acknowledge sticks although the line is still high (no re-latch). */
    qtest_writeq(qts, LOCAL + EVENT + 8, 1ULL << 20);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    qtest_quit(qts);
}

/* A write to the divisor's high byte is not an IER write. */
static void test_uart_ier_rearm_skips_the_divisor_latch(void)
{
    QTestState *qts = start();
    const uint64_t ier = LOCAL + UART + 0x08, iir = LOCAL + UART + 0x10;
    const uint64_t lcr = LOCAL + UART + 0x18;

    qtest_writeb(qts, iir, 0x01);
    qtest_writeb(qts, lcr, 0x83);               /* divisor latch open */
    qtest_writeb(qts, ier, 0x02);
    qtest_writeb(qts, ier, 0x02);
    g_assert_cmphex(qtest_readb(qts, ier), ==, 0x02);
    qtest_writeb(qts, lcr, 0x03);
    g_assert_cmphex(qtest_readb(qts, ier), ==, 0);
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x01);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    qtest_quit(qts);
}

/*
 * One message per latching: a second rising edge while bit 20 is still set
 * sends nothing, and the first edge after the alias clears it sends again.
 * The second vector shows which edge delivered.
 */
static void test_uart_one_message_per_latch(void)
{
    QTestState *qts = start();
    const uint64_t ier = LOCAL + UART + 0x08, iir = LOCAL + UART + 0x10;

    qtest_writeq(qts, LOCAL + LOCAL_INT_CONFIG5, 0xe9ULL << 52);
    qtest_writeq(qts, LOCAL + LOCAL_INT_ENABLE5, 1ULL << 13);
    qtest_writeb(qts, iir, 0x01);
    qtest_writeb(qts, ier, 0x02);
    for (unsigned i = 0; i < 500 && irr_of(qts, 0, 3) == 0; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(irr_of(qts, 0, 3), ==, 1ULL << 41);

    /* Drop the line, change the vector, raise the line with the bit set. */
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x02);
    qtest_writeq(qts, LOCAL + LOCAL_INT_CONFIG5, 0xeaULL << 52);
    qtest_writeb(qts, ier, 0x02);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 1ULL << 20);
    g_usleep(200000);
    g_assert_cmphex(irr_of(qts, 0, 3), ==, 1ULL << 41);

    /* After the alias clear the next edge sends. */
    g_assert_cmphex(qtest_readb(qts, iir) & 0x0f, ==, 0x02);
    qtest_writeq(qts, LOCAL + EVENT + 8, 1ULL << 20);
    qtest_writeb(qts, ier, 0x02);
    for (unsigned i = 0; i < 500 && !(irr_of(qts, 0, 3) & (1ULL << 42)); i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(irr_of(qts, 0, 3), ==, (1ULL << 41) | (1ULL << 42));
    qtest_quit(qts);
}

/* A comparator fires only while the counter is enabled. */
static void test_rtc_comparator_needs_enabled_counter(void)
{
    QTestState *qts = start();

    qtest_writeq(qts, LOCAL + INT_CMP, 100);
    qtest_writeq(qts, LOCAL + RTC_INT_CONFIG, 0x40ULL << 52);
    qtest_writeq(qts, LOCAL + RTC_INT_ENABLE, 1);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x41);   /* enable, 50 ns a tick */
    qtest_writeq(qts, LOCAL + RTC, 0);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 1ULL << 24);
    qtest_quit(qts);
}

/* A comparator already reached fires once: a counter write leaves it be. */
static void test_rtc_comparator_fires_once(void)
{
    QTestState *qts = start();

    qtest_writeq(qts, LOCAL + INT_CMP, 100);
    qtest_writeq(qts, LOCAL + RTC_INT_CONFIG, 0x40ULL << 52);
    qtest_writeq(qts, LOCAL + RTC_INT_ENABLE, 1);
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x41);
    qtest_writeq(qts, LOCAL + RTC, 0);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 1ULL << 24);
    qtest_writeq(qts, LOCAL + EVENT + 8, 1ULL << 24);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    /* The count is past the compare; neither write may fire it again. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x41);
    qtest_writeq(qts, LOCAL + RTC, 5000);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT), ==, 0);
    qtest_quit(qts);
}

/* Past the UART's registers, and the next junk bus slot, are refused. */
static void test_other_junk_bus_offsets_are_refused(void)
{
    static const uint64_t offsets[] = { UART + 0x40, UART + 0x10000 };

    for (unsigned i = 0; i < ARRAY_SIZE(offsets); i++) {
        QTestState *qts = start();

        qtest_readq(qts, LOCAL + offsets[i]);
        assert_unmodelled(qts);
        qtest_quit(qts);
    }
}

#define FLASH 0x7ff800000ULL
#define WORD(w) ((w) * 2)           /* word address to byte offset */

static void flash_wr(QTestState *qts, uint64_t byte, uint16_t v)
{
    qtest_writew(qts, LOCAL + FLASH + byte, v);
}

static uint16_t flash_rd(QTestState *qts, uint64_t byte)
{
    return qtest_readw(qts, LOCAL + FLASH + byte);
}

static void flash_unlock(QTestState *qts)
{
    flash_wr(qts, WORD(0x555), 0xaa);
    flash_wr(qts, WORD(0x2aa), 0x55);
}

/* Erased flash reads all ones at 16 and 64 bits; the PROM log header too. */
static void test_flash_erased(void)
{
    QTestState *qts = start();

    g_assert_cmphex(flash_rd(qts, 0), ==, 0xffff);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + FLASH + 8 * i), ==,
                        UINT64_MAX);
    }
    g_assert_cmphex(qtest_readq(qts, GLOBAL + FLASH), ==, UINT64_MAX);
    qtest_quit(qts);
}

static char *flash_name(QTestState *qts, const char *shub)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': 'name'}}", shub);
    char *name = g_strdup(qdict_get_str(reply, "return"));

    qobject_unref(reply);
    return name;
}

/* Two SHubs in one process each get a PROM flash, under distinct names. */
static void test_flash_per_shub(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    g_autofree char *own = flash_name(qts, "/machine/shub/prom-flash");
    g_autofree char *peer = flash_name(qts, "/machine/peer-shub/prom-flash");

    g_assert_cmpstr(own, !=, peer);
    g_assert_cmphex(flash_rd(qts, 0), ==, 0xffff);
    qtest_quit(qts);
}

/* Autoselect and the CFI query, as the PROM's probe issues them. */
static void test_flash_probe(void)
{
    QTestState *qts = start();

    flash_wr(qts, 0, 0xf0);
    flash_unlock(qts);
    flash_wr(qts, WORD(0x555), 0x90);
    g_assert_cmphex(flash_rd(qts, WORD(0)), ==, 0x0001);
    g_assert_cmphex(flash_rd(qts, WORD(1)), ==, 0x227e);
    flash_wr(qts, 0, 0xf0);
    flash_wr(qts, WORD(0x55), 0x98);
    g_assert_cmphex(flash_rd(qts, WORD(0x10)), ==, 0x51);
    g_assert_cmphex(flash_rd(qts, WORD(0x11)), ==, 0x52);
    g_assert_cmphex(flash_rd(qts, WORD(0x12)), ==, 0x59);
    g_assert_cmphex(flash_rd(qts, WORD(0x13)), ==, 2);
    g_assert_cmphex(flash_rd(qts, WORD(0x27)), ==, 23);
    g_assert_cmphex(flash_rd(qts, WORD(0x28)), ==, 2);
    g_assert_cmphex(flash_rd(qts, WORD(0x2c)), ==, 1);
    g_assert_cmphex(flash_rd(qts, WORD(0x2d)), ==, 127);
    flash_wr(qts, 0, 0xf0);
    g_assert_cmphex(flash_rd(qts, 0), ==, 0xffff);
    qtest_quit(qts);
}

/* Program and erase through the command cycles, seen through both windows. */
static void test_flash_program_erase(void)
{
    QTestState *qts = start();
    const uint64_t sector = 16 * 0x10000;       /* the variable store */

    flash_unlock(qts);
    flash_wr(qts, WORD(0x555), 0xa0);
    flash_wr(qts, sector + 0x20, 0x1234);
    qtest_clock_step(qts, 1000000000);
    flash_wr(qts, 0, 0xf0);
    g_assert_cmphex(flash_rd(qts, sector + 0x20), ==, 0x1234);
    g_assert_cmphex(qtest_readw(qts, GLOBAL + FLASH + sector + 0x20), ==,
                    0x1234);
    flash_unlock(qts);
    flash_wr(qts, WORD(0x555), 0x80);
    flash_unlock(qts);
    flash_wr(qts, sector, 0x30);
    qtest_clock_step(qts, 4000000000ULL);
    flash_wr(qts, 0, 0xf0);
    g_assert_cmphex(flash_rd(qts, sector + 0x20), ==, 0xffff);
    qtest_quit(qts);
}

/* The flash takes 16-bit stores and 16 or 64-bit reads, nothing else. */
static void test_flash_other_widths_are_refused(void)
{
    for (unsigned i = 0; i < 3; i++) {
        QTestState *qts = start();

        switch (i) {
        case 0:
            qtest_writeq(qts, LOCAL + FLASH, 0xf0);
            break;
        case 1:
            qtest_readb(qts, LOCAL + FLASH);
            break;
        default:
            qtest_writel(qts, LOCAL + FLASH, 0xf0);
            break;
        }
        assert_unmodelled(qts);
        qtest_quit(qts);
    }
}

/* The XN compare words the PROM zeroes read 0 and keep a stored value. */
static void test_xn_zero_cells(void)
{
    static const uint64_t cells[] = {
        0x150031220ULL, 0x150031230ULL, 0x1500313c0ULL,
        0x1500313e0ULL, 0x1500315b0ULL, 0x1500315c0ULL,
        0x1500315a0ULL, 0x150031360ULL, 0x150031370ULL,
        0x150031270ULL, 0x150031110ULL, 0x150031610ULL, 0x150031580ULL,
        0x150031600ULL,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(cells); i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + cells[i]), ==, 0);
        qtest_writeq(qts, LOCAL + cells[i], 0);
        qtest_writeq(qts, LOCAL + cells[i], 0x5a + i);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + cells[i]), ==, 0x5a + i);
    }
    qtest_quit(qts);
}

/* The error and mask words the PROM writes are stored; widths are refused. */
static void test_blind_cells(void)
{
    static const uint64_t cells[] = {
        0x1000000d8ULL, 0x100033040ULL, 0x110050480ULL,
        0x150040550ULL, 0x110040300ULL, 0x100030200ULL, 0x100050270ULL,
        0x110060380ULL, 0x110060100ULL, 0x100030110ULL, 0x100050370ULL,
        0x110060780ULL,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(cells); i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + cells[i]), ==, 0);
        qtest_writeq(qts, GLOBAL + cells[i], 0x7f77777ffULL + i);
        g_assert_cmphex(qtest_readq(qts, LOCAL + cells[i]), ==,
                        0x7f77777ffULL + i);
    }
    /* The PI error masks reset with every valid bit set. */
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x120050a80ULL), ==,
                    0x7ffffffffULL);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x120050080ULL), ==,
                    0x7ffe00000ULL);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x120050500ULL), ==, 0x1fffffULL);
    qtest_writeq(qts, GLOBAL + 0x120050a80ULL, 0);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x120050a80ULL), ==, 0);
    /* The credit counts reset to 0x1f and the access words to all ones. */
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x110060000ULL), ==, UINT64_MAX);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x110060180ULL), ==, UINT64_MAX);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x110060400ULL), ==, UINT64_MAX);
    g_assert_cmphex(qtest_readq(qts, LOCAL + 0x110040100ULL), ==, 0x1f);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + 0x110040180ULL), ==, 0x1f);
    qtest_readl(qts, LOCAL + cells[0]);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/*
 * A register the model only stores starts at SGI's reset value and keeps the
 * bits it has. One whose write would start something reads, and refuses it.
 */
static void test_named_cells(void)
{
    static const struct {
        uint64_t offset, reset, keep;
    } cells[] = {
        { 0x100010070ULL, 0x8, 0x3f },              /* SH_PI_MD_RQ_CRD_CTL */
        { 0x110080000ULL, 0xb8b8, 0 },              /* a counter's control */
        { 0x110110000ULL, 0, 0xffffffff },          /* a counter */
        { 0x120030000ULL, 0x3f, 0 },                /* a credit count */
        { 0x150030040ULL, 0xc0c00000000ULL, 0x1f1f3f3f3f3fULL },
        { 0x1500303b0ULL, 0xffffff, 0x100ffffffULL },
    };
    static const uint64_t starts[] = {
        0x110060300ULL, 0x110060800ULL, 0x120010080ULL, 0x110062000ULL,
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(cells); i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + cells[i].offset), ==,
                        cells[i].reset);
        if (cells[i].keep) {
            qtest_writeq(qts, GLOBAL + cells[i].offset, UINT64_MAX);
            g_assert_cmphex(qtest_readq(qts, LOCAL + cells[i].offset), ==,
                            cells[i].keep);
        }
    }
    for (unsigned i = 0; i < ARRAY_SIZE(starts); i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + starts[i]), ==, 0);
        qtest_writeq(qts, LOCAL + starts[i], 1);
        assert_unmodelled(qts);
    }
    qtest_quit(qts);
}

/* An alias reads as its register, 8 below, and a one clears its bit. */
static void test_error_aliases(void)
{
    static const uint64_t aliases[] = {
        0x1000000c0ULL, 0x1000000d0ULL, 0x110050508ULL, 0x110050588ULL,
        0x120060608ULL, 0x120060688ULL, 0x120060788ULL, 0x150040008ULL,
        0x150040028ULL, 0x150040208ULL, 0x150040228ULL, 0x150040308ULL,
        0x150040328ULL, 0x150040408ULL, 0x150040428ULL, 0x150040508ULL,
        0x150040518ULL, 0x150040528ULL, 0x150040538ULL, 0x150040608ULL,
        0x150040618ULL, 0x150040628ULL, 0x150040638ULL,
    };
    /* The first-error words have no alias, and clear the same way. */
    static const uint64_t clears[] = { 0x120060080ULL, 0x120060480ULL };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(aliases); i++) {
        qtest_writeq(qts, LOCAL + aliases[i], UINT64_MAX);
        g_assert_cmphex(qtest_readq(qts, LOCAL + aliases[i]), ==, 0);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + aliases[i] - 8), ==, 0);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(clears); i++) {
        qtest_writeq(qts, LOCAL + clears[i], UINT64_MAX);
        g_assert_cmphex(qtest_readq(qts, LOCAL + clears[i]), ==, 0);
    }
    /* The scratch and event aliases show a value that is not zero. */
    qtest_writeq(qts, LOCAL + SCRATCH2, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2 + 8), ==, 0x1234);
    qtest_writeq(qts, LOCAL + EVENT, 1ULL << 29);
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT_ALIAS), ==,
                    qtest_readq(qts, LOCAL + EVENT));
    g_assert_cmphex(qtest_readq(qts, LOCAL + EVENT_ALIAS) >> 29 & 1, ==, 1);
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_STATUS + 8), ==,
                    qtest_readq(qts, LOCAL + VEC_STATUS));
    g_assert_cmphex(qtest_readq(qts, LOCAL + PIO_WRITE_STATUS + 8), ==,
                    qtest_readq(qts, LOCAL + PIO_WRITE_STATUS));
    /* What a store to an error register itself does is not known. */
    qtest_writeq(qts, LOCAL + 0x150040000ULL, 1);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* Pulse, arm and undefined bits read 0 after a write of all ones. */
static void test_register_masks(void)
{
    static const struct {
        uint64_t offset;
        uint64_t keep;
    } regs[] = {
        { 0x110040000ULL, 0x30f1f },
        { 0x100033000ULL, 0x3fffffffffULL },
        { 0x100053820ULL, 0x3fffffffffULL },
        { 0x100033040ULL, 0x3fffffffffffffffULL },
        { 0x100053840ULL, 0x3fffffffffffffffULL },
        { 0x10004a000ULL, 0x3ff03ff },
        { 0x120050500ULL, 0x1fffff },
        { 0x150000008ULL, 0 },
        { 0x150002008ULL, 0 },
        { 0x150020000ULL, 0x800000000000003fULL },
        { 0x150020478ULL, 0x800000000000003fULL },
        { 0x1c00160ULL, 0x1f1f },
        { 0x1c001a0ULL, 0xffff07ffffffffffULL },
    };
    QTestState *qts = start();

    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        qtest_writeq(qts, GLOBAL + regs[i].offset, UINT64_MAX);
        g_assert_cmphex(qtest_readq(qts, GLOBAL + regs[i].offset), ==,
                        regs[i].keep);
    }
    qtest_quit(qts);
}

/* The identities an Altix 350's SHub reads, which a write leaves alone. */
static void test_identity(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readq(qts, LOCAL + SHUB_ID), ==, 0x34363049);
    qtest_writeq(qts, LOCAL + SHUB_ID, 0x30000000ULL | 2ULL << 32);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SHUB_ID), ==,
                    0x34363049ULL | 2ULL << 32);
    qtest_writeq(qts, LOCAL + SHUB_ID, 0x34363049);
    /* The I/O interface's widget identity. */
    g_assert_cmphex(qtest_readq(qts, GLOBAL + 0x1c00000ULL), ==, 0x3c120049);
    qtest_quit(qts);
}

/* An interrupt message's pid picks the processor; slice presence has both. */
static void test_two_processors(void)
{
    QTestState *qts = start_with("-machine x-shub1-test -smp 2");
    const uint64_t send = (1ULL << 63) | (0x31ULL << 52);

    /* Slices 0 and 2: bits 0 and 1, one per front-side bus, and ready. */
    g_assert_cmphex(qtest_readq(qts, GLOBAL + SLICE_PRESENT), ==, 7);
    qtest_writeq(qts, LOCAL + IPI_INT, send | (0x0100ULL << 4));
    for (unsigned i = 0; i < 500 && irr_of(qts, 1, 0) == 0; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    /* An id no processor has is refused. */
    qtest_writeq(qts, LOCAL + IPI_INT, send | (0x0200ULL << 4));
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* The identity word a board gives the SHub is its reset value. */
static void test_scratch2_reset(void)
{
    QTestState *qts = start_with("-machine x-shub1-test "
                                 "-global sgi-shub.scratch2-reset=0x410006c");

    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2), ==, 0x410006c);
    qtest_writeq(qts, LOCAL + SCRATCH2, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2), ==, 0x1234);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH2), ==, 0x410006c);
    qtest_quit(qts);
}

static uint64_t event_of(QTestState *qts)
{
    return qtest_readq(qts, LOCAL + EVENT);
}

/* With slice links, only the SHub's own processors are presence and targets. */
static void test_slice_links_own_processors_only(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,slice-cpus=0 -smp 2");
    const uint64_t send = (1ULL << 63) | (0x31ULL << 52);

    /* The second processor exists in the machine but not on this SHub. */
    g_assert_cmphex(qtest_readq(qts, GLOBAL + SLICE_PRESENT), ==, 5);
    qtest_writeq(qts, LOCAL + IPI_INT, send | (0x0100ULL << 4));
    assert_unmodelled(qts);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 0);
    qtest_writeq(qts, LOCAL + IPI_INT, send);
    wait_irr(qts, 0);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 0);
    /* A PIC interrupt aimed by ii_int_config at it is refused, no event. */
    qtest_writeq(qts, LOCAL + II_INT0_CONFIG, 0x0100ULL << 4);
    qtest_writeq(qts, LOCAL + II_INT0, 0x100 | 0x51);
    assert_unmodelled(qts);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 0);
    qtest_quit(qts);
}

/* The links, not the processors' ids, say who is on which slice. */
static void test_slice_links_pick_by_slice(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,slice-cpus=1-0 -smp 2");
    const uint64_t send = (1ULL << 63) | (0x31ULL << 52);

    g_assert_cmphex(qtest_readq(qts, GLOBAL + SLICE_PRESENT), ==, 7);
    /* Slice 0 is processor 1 (id 0x0100), slice 2 is processor 0. */
    qtest_writeq(qts, LOCAL + IPI_INT, send);
    wait_irr(qts, 1);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    /* Slice 2's pid, and with a NASID in its low bits: the NASID is ignored. */
    qtest_writeq(qts, LOCAL + IPI_INT, send | (0x0102ULL << 4));
    wait_irr(qts, 0);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 1ULL << 0x31);
    qtest_quit(qts);
}

/* A node with no processor has none to target, whatever else is around. */
static void test_no_cpus_has_no_targets(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,no-cpus=on -smp 2");
    const uint64_t send = (1ULL << 63) | (0x31ULL << 52);

    g_assert_cmphex(qtest_readq(qts, GLOBAL + SLICE_PRESENT), ==, 0);
    qtest_writeq(qts, LOCAL + IPI_INT, send);
    assert_unmodelled(qts);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 0);
    qtest_quit(qts);
}

/* The PROM's CAM scan: lookups of 0x20..0x3f, three words read back as 0. */
static void test_pi_cam_lookup_reads_empty(void)
{
    QTestState *qts = start_with("-machine x-shub1-test");
    const uint64_t cam = 0x120050300ULL, words = 0x120060100ULL;

    for (unsigned i = 0x20; i < 0x40; i++) {
        qtest_writeq(qts, LOCAL + cam, (1ULL << 63) | i);
    }
    for (unsigned w = 0; w < 3; w++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + words + w * 0x80), ==, 0);
    }
    /* A refused access would have logged: reads and lookups were accepted. */
    g_assert_cmpuint(unimp_count(), ==, 0);
    qtest_writeq(qts, LOCAL + cam, 0x20);               /* no bit 63 */
    assert_unmodelled(qts);
    qtest_writeq(qts, LOCAL + words + 0x100, 1);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* No error is pending: the summary reads 0 in every window. */
static void test_lb_error_summary_reads_zero(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    g_assert_cmphex(qtest_readq(qts, LOCAL + LB_ERROR_SUMMARY), ==, 0);
    g_assert_cmpuint(unimp_count(), ==, 0);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + LB_ERROR_SUMMARY), ==, 0);
    g_assert_cmpuint(unimp_count(), ==, 0);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(PEER_NASID) +
                                LB_ERROR_SUMMARY), ==, 0);
    g_assert_cmpuint(unimp_count(), ==, 0);
    qtest_writeq(qts, LOCAL + LB_ERROR_SUMMARY, 1);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* The link reads up only with an XIO peer linked, in both window forms. */
static void test_llp_status_follows_the_xio_peer(void)
{
    static const struct {
        const char *machine;
        bool peer;
    } cases[] = {
        { "-machine x-shub1-test", false },
        { "-machine x-shub1-test,xio-peer=on", true },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        QTestState *qts = start_with(cases[i].machine);
        const uint64_t peer_bit = II_LLP_PEER_BIT * cases[i].peer;
        const uint64_t regs[] = { LOCAL + II_LLP_CSR_LOCAL,
                                  GLOBAL + II_LLP_CSR_GLOBAL };

        for (unsigned r = 0; r < ARRAY_SIZE(regs); r++) {
            g_assert_cmphex(qtest_readq(qts, regs[r]), ==, peer_bit);
            /* The other bits are the stored cell, bit 13 aside. */
            qtest_writeq(qts, regs[r], 0x5aa5);
            g_assert_cmphex(qtest_readq(qts, regs[r]), ==, 0x5aa5 | peer_bit);
            qtest_writeq(qts, regs[r], ~0ULL);
            g_assert_cmphex(qtest_readq(qts, regs[r]), ==,
                            ~II_LLP_PEER_BIT | peer_bit);
            qtest_writeq(qts, regs[r], 0);
        }
        /* The register is stored: no read was refused. */
        g_assert_cmpuint(unimp_count(), ==, 0);
        qtest_quit(qts);
    }
}

/* The board walk's check: a slave counts, an own-clock node needs enable. */
static void test_rtc_slave_counts(void)
{
    QTestState *qts = start_with("-machine x-shub1-test");
    const uint64_t t0 = 1000;

    /* Own clock, enable clear: frozen, as the header's reset word. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x100000040ULL);
    qtest_writeq(qts, LOCAL + RTC, t0);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, t0);
    /* Slave of source 2, enable clear: counts at 50 ns a tick. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x200000040ULL);
    qtest_writeq(qts, LOCAL + RTC, t0);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, t0 + 200);
    /* Source 0 is a slave too; back to its own clock it freezes again. */
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x40);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, t0 + 400);
    qtest_writeq(qts, LOCAL + RTC_CTL, 0x100000040ULL);
    qtest_clock_step(qts, 10000);
    g_assert_cmphex(qtest_readq(qts, LOCAL + RTC), ==, t0 + 400);
    qtest_quit(qts);
}

static uint64_t rtc_of(QTestState *qts, unsigned nasid)
{
    return qtest_readq(qts, PEER_WINDOW(nasid) + RTC);
}

/*
 * The PROM's logged RTC writes: one count to node 0 and a NASID 2 slave, then
 * the master starts 293 us on. The order of the two stores is unlogged.
 */
static void rtc_prom_writes(QTestState *qts, bool master_first, uint64_t v)
{
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000041ULL);
    qtest_clock_step(qts, 10000000);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC_CTL, 0x100000040ULL);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC_CTL, 0x200000040ULL);
    qtest_clock_step(qts, 330000);
    g_assert_cmphex(rtc_of(qts, 2), ==, rtc_of(qts, 0));
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000040ULL);
    if (master_first) {
        qtest_writeq(qts, PEER_WINDOW(0) + RTC, v);
    }
    qtest_writeq(qts, PEER_WINDOW(2) + RTC, v);
    if (!master_first) {
        qtest_writeq(qts, PEER_WINDOW(0) + RTC, v);
    }
    qtest_clock_step(qts, 293309);
}

/* A slave holds with its master, then counts the master's ticks exactly. */
static void test_rtc_slave_follows_master(void)
{
    const uint64_t v = 0xbaf2125;

    for (unsigned order = 0; order < 2; order++) {
        QTestState *qts = start_with("-machine x-shub1-test,peer=on");
        uint64_t before;

        rtc_prom_writes(qts, order, v);
        g_assert_cmphex(rtc_of(qts, 0), ==, v);
        g_assert_cmphex(rtc_of(qts, 2), ==, v);

        qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000041ULL);
        for (uint64_t ns = 1000; ns <= 1000000000ULL; ns *= 1000) {
            qtest_clock_step(qts, ns);
            g_assert_cmphex(rtc_of(qts, 2), ==, rtc_of(qts, 0));
        }
        g_assert_cmpuint(rtc_of(qts, 0), >, v + 20000000);

        /* The master's period, 90 ns, is the slave's: its own says 50. */
        qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000081ULL);
        before = rtc_of(qts, 2);
        qtest_clock_step(qts, 9000);
        g_assert_cmphex(rtc_of(qts, 2), ==, before + 100);
        g_assert_cmphex(rtc_of(qts, 2), ==, rtc_of(qts, 0));

        /* A write to the slave is not kept, nor does it reach the master. */
        qtest_writeq(qts, PEER_WINDOW(2) + RTC, 0x77);
        g_assert_cmphex(rtc_of(qts, 2), ==, rtc_of(qts, 0));
        g_assert_cmpuint(rtc_of(qts, 0), >, v);
        qtest_quit(qts);
    }
}

/* A slave's comparator waits for the master to run, then fires on its count. */
static void test_rtc_slave_comparator_follows_master(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    rtc_prom_writes(qts, true, 5000);
    qtest_writeq(qts, PEER_WINDOW(2) + INT_CMP, 6000);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC_INT_CONFIG, 0x40ULL << 52);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC_INT_ENABLE, 1);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + EVENT), ==, 0);

    /* 1000 counts at 50 ns: due at 50000 ns, by the master's phase. */
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000041ULL);
    qtest_clock_step(qts, 49999);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + EVENT), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + EVENT), ==, 1ULL << 24);
    qtest_quit(qts);
}

static uint32_t fixture_count(QTestState *qts, const char *name)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine', 'property': %s}}", name);
    uint32_t value = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return value;
}

/* The notifier runs after a NASID write and after a reset. */
static void test_nasid_notifier(void)
{
    QTestState *qts = start();
    uint32_t base = fixture_count(qts, "nasid-notified");

    g_assert_cmpuint(base, >, 0);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 0);
    qtest_writeq(qts, LOCAL + SHUB_ID,
                 qtest_readq(qts, LOCAL + SHUB_ID) | (2ULL << 32));
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), ==, base + 1);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 2);
    qtest_system_reset(qts);
    g_assert_cmpuint(fixture_count(qts, "nasid-notified"), >, base + 1);
    g_assert_cmpuint(fixture_count(qts, "nasid-seen"), ==, 0);
    qtest_quit(qts);
}

static void bte_copy(QTestState *qts, uint64_t src, uint64_t dst, uint64_t note)
{
    qtest_writeq(qts, LOCAL + BTE0, 2);
    qtest_writeq(qts, LOCAL + BTE0 + 0x08, src);
    qtest_writeq(qts, LOCAL + BTE0 + 0x10, dst);
    qtest_writeq(qts, LOCAL + BTE0 + 0x20, note);
    qtest_writeq(qts, LOCAL + BTE0 + 0x18, 0x10);
}

/* A block transfer follows the NASID in its addresses, into a peer's memory. */
static void test_bte_reaches_another_nodes_memory(void)
{
    QTestState *qts = start();
    uint8_t pattern[256], got[256], zero[256] = { 0 };

    memset(pattern, 0x5a, sizeof(pattern));
    qtest_memwrite(qts, CACHEABLE + 0x1000, pattern, sizeof(pattern));
    bte_copy(qts, 0x1000, (uint64_t)PEER_NASID << NASID_SHIFT | 0x2000, 0x3000);
    qtest_memread(qts, PEER_RAM + 0x2000, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), pattern, sizeof(pattern));
    qtest_memread(qts, CACHEABLE + 0x2000, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), zero, sizeof(zero));
    /* And back from the peer. */
    memset(pattern, 0xa7, sizeof(pattern));
    qtest_memwrite(qts, PEER_RAM + 0x4000, pattern, sizeof(pattern));
    bte_copy(qts, (uint64_t)PEER_NASID << NASID_SHIFT | 0x4000, 0x5000, 0x3000);
    qtest_memread(qts, CACHEABLE + 0x5000, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), pattern, sizeof(pattern));
    qtest_quit(qts);
}

/* A bus master's request lands in the node its address names. */
static void test_inbound_dma_names_its_node(void)
{
    QTestState *qts = start();

    qtest_writeb(qts, PACKET_FACE + ((uint64_t)PEER_NASID << 36 | 0x40), 0xc3);
    g_assert_cmphex(qtest_readb(qts, PEER_RAM + 0x40), ==, 0xc3);
    g_assert_cmphex(qtest_readb(qts, CACHEABLE + 0x40), ==, 0);
    qtest_writeb(qts, PACKET_FACE + 0x80, 0x3c);
    g_assert_cmphex(qtest_readb(qts, CACHEABLE + 0x80), ==, 0x3c);
    g_assert_cmphex(qtest_readb(qts, PEER_RAM + 0x80), ==, 0);
    g_assert_cmphex(qtest_readb(qts, PACKET_FACE +
                                ((uint64_t)PEER_NASID << 36 | 0x40)), ==, 0xc3);
    qtest_quit(qts);
}

/* A PIC interrupt write latches event bit 29 (INT0) or 30 (INT1). */
static void test_ii_int_latches_event_bits(void)
{
    QTestState *qts = start();

    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 0);
    qtest_writeq(qts, LOCAL + II_INT0, 0x100 | 0x51);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 1);
    qtest_writeq(qts, LOCAL + II_INT1, 0x100 | 0x52);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 3);
    qtest_writeq(qts, LOCAL + EVENT_ALIAS, 1ULL << 29);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 2);
    /* A refused packet latches nothing. */
    qtest_writeq(qts, LOCAL + II_INT0, 0x51);
    assert_unmodelled(qts);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 2);
    qtest_quit(qts);
}

/* The firmware's lock word is plain storage: reads agree, a store sticks. */
static void test_lock_word_is_plain_storage(void)
{
    QTestState *qts = start();

    g_assert_cmphex(qtest_readq(qts, LOCAL + FW_WORD_1540), ==, 0);
    g_assert_cmphex(qtest_readq(qts, LOCAL + FW_WORD_1540), ==, 0);
    qtest_writeq(qts, GLOBAL + FW_WORD_1540, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + FW_WORD_1540), ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, GLOBAL + FW_WORD_1540), ==, 0x1234);
    qtest_quit(qts);
}

/* The quiesce store logs the die routine's history words, in both windows. */
static void test_quiesce_store_logs_the_die_history(void)
{
    QTestState *qts = start();

    for (unsigned i = 0; i < 4; i++) {
        qtest_writeq(qts, LOCAL + CPU_HIST + i * 16, 0xd1e0 + i);
    }

    /* The global window only logs: nothing is refused, the VM runs on. */
    qtest_writeq(qts, GLOBAL + CRB_MSG, CRB_QUIESCE);
    for (unsigned i = 0; i < 4; i++) {
        g_autofree char *line = g_strdup_printf(
            "quiesce store: history[%u]=0x%016x", i, 0xd1e0 + i);

        g_assert_cmpuint(unimp_count_of(line), ==, 1);
    }
    g_assert_cmpuint(unimp_count(), ==, 0);

    /* The local window is the fatal exit: it logs them again, and refuses. */
    qtest_writeq(qts, LOCAL + CRB_MSG, CRB_QUIESCE);
    assert_unmodelled(qts);
    for (unsigned i = 0; i < 4; i++) {
        g_autofree char *line = g_strdup_printf(
            "quiesce store: history[%u]=0x%016x", i, 0xd1e0 + i);

        g_assert_cmpuint(unimp_count_of(line), ==, 2);
    }
    qtest_quit(qts);
}

/* The clock-read line is a debug log: only -d unimp writes it. */
static void test_rtc_line_needs_the_unimp_log(void)
{
    g_autofree char *quiet = g_strdup_printf("%s/quiet.log", tmp_dir);
    g_autofree char *contents = NULL;
    QTestState *qts = start();

    for (unsigned i = 0; i < 4096; i++) {
        qtest_readq(qts, LOCAL + RTC);
    }
    g_assert_cmpuint(unimp_count_of("SH_RTC read 4096"), ==, 1);
    qtest_quit(qts);

    qts = qtest_initf("-machine x-shub1-test -D %s", quiet);
    for (unsigned i = 0; i < 4096; i++) {
        qtest_readq(qts, LOCAL + RTC);
    }
    qtest_quit(qts);
    if (g_file_get_contents(quiet, &contents, NULL, NULL)) {
        g_assert_null(strstr(contents, "SH_RTC read"));
    }
}

/* Registers a guest polls in a loop log their approximation once per SHub. */
static void test_hot_register_lines_log_once(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    for (unsigned i = 0; i < 100; i++) {
        g_assert_cmphex(qtest_readq(qts, LOCAL + PIO_WRITE_STATUS) & 7, ==, 0);
        qtest_readq(qts, LOCAL + SLICE_REC);
        qtest_readq(qts, LOCAL + LOCK_STATUS);
        qtest_readq(qts, LOCAL + LOCK2_STATUS);
    }
    g_assert_cmpuint(unimp_count_of("PIO write status is always idle"), ==, 1);
    g_assert_cmpuint(unimp_count_of("the slice record is an approximation"),
                     ==, 1);
    g_assert_cmpuint(unimp_count_of("a lock read takes the lock"), ==, 1);

    /* The other SHub has its own flags. */
    for (unsigned i = 0; i < 100; i++) {
        qtest_readq(qts, PEER_WINDOW(PEER_NASID) + PIO_WRITE_STATUS);
    }
    g_assert_cmpuint(unimp_count_of("PIO write status is always idle"), ==, 2);

    /* A reset clears the flags, so each line is logged once more. */
    qtest_system_reset(qts);
    qtest_readq(qts, LOCAL + PIO_WRITE_STATUS);
    qtest_readq(qts, LOCAL + SLICE_REC);
    qtest_readq(qts, LOCAL + LOCK_STATUS);
    g_assert_cmpuint(unimp_count_of("PIO write status is always idle"), ==, 3);
    g_assert_cmpuint(unimp_count_of("the slice record is an approximation"),
                     ==, 2);
    g_assert_cmpuint(unimp_count_of("a lock read takes the lock"), ==, 2);
    qtest_quit(qts);
}

/* Send a vector request out of NI port @port; true when a reply came. */
static bool vec_request(QTestState *qts, unsigned port, uint64_t route,
                        uint64_t addr, bool write, uint64_t data,
                        uint64_t *value)
{
    /* Bit 63 is read-only busy: writing it must not stick. */
    uint64_t parms = VEC_BUSY | VEC_START | 0x1c8ULL << 35 | addr | port << 1 |
                     write;

    qtest_writeq(qts, LOCAL + VEC_STATUS, 0);
    qtest_writeq(qts, LOCAL + VEC_RDDATA, NO_REPLY);
    qtest_writeq(qts, LOCAL + VEC_DATA, data);
    qtest_writeq(qts, LOCAL + VEC_ROUTE, route);
    qtest_writeq(qts, LOCAL + VEC_PARMS, parms);
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_PARMS) & VEC_BUSY, ==, 0);
    if (!(qtest_readq(qts, LOCAL + VEC_STATUS) >> 63)) {
        return false;
    }
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_STATUS), ==,
                    1ULL << 63 | 0x1c8ULL << 35 | addr | write);
    *value = qtest_readq(qts, LOCAL + VEC_RDDATA);
    return true;
}

static unsigned ni_linked(QTestState *qts, unsigned port)
{
    return qtest_readq(qts, LOCAL + NI_LLP_STAT + port * NI_STRIDE) & 0xf;
}

/* Link status reads 9 on the cabled port only, with its credit words. */
static void test_ni_link_status(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    g_assert_cmphex(ni_linked(qts, 0), ==, 9);
    g_assert_cmphex(ni_linked(qts, 1), ==, 3);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_FLOW_0 + 3 * 16), ==,
                    0x18171800);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_FLOW_0 + NI_STRIDE), ==,
                    0x1800);
    /* The channel mode and test control do not follow the link. */
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_LLP_STAT + 0x28), ==,
                    0xa000000a5fffffULL);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_LLP_STAT + NI_STRIDE + 0x28),
                    ==, 0xa000000a5fffffULL);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_LLP_STAT + 0x18), ==, 5);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_LLP_STAT + NI_STRIDE + 0x18),
                    ==, 5);
    qtest_quit(qts);

    qts = start();
    g_assert_cmphex(ni_linked(qts, 0), ==, 3);
    g_assert_cmphex(ni_linked(qts, 1), ==, 3);
    g_assert_cmphex(qtest_readq(qts, LOCAL + NI_FLOW_0), ==, 0x1800);
    qtest_quit(qts);
}

/* The peer answers its chip word, with the port the request arrived on. */
static void test_vector_reads_peer_chip_word(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer-port=1");
    uint64_t word;

    g_assert_true(vec_request(qts, 0, ROUTE_END, CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 28 & 0xf, ==, 3);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, PEER_NASID);
    g_assert_cmphex(word >> 56, ==, 1);
    qtest_quit(qts);
}

/* A second nibble leaves the peer by NI1 and the issuer answers itself. */
static void test_vector_loops_back(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer-port=1");
    uint64_t word;

    g_assert_true(vec_request(qts, 0, 2, CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 12 & 0xffff, ==, 0x4363);
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 0);
    g_assert_cmphex(word >> 56, ==, 0);
    /* A 0xf nibble ends the route as a 0 does. */
    g_assert_true(vec_request(qts, 0, 0xf2, CHIP_WORD, false, 0, &word));
    g_assert_cmphex(word >> 32 & 0x7ff, ==, 0);
    /* Nibble 1 would leave the peer by its unwired NI0: nothing answers. */
    g_assert_false(vec_request(qts, 0, 1, CHIP_WORD, false, 0, &word));
    qtest_quit(qts);
}

/* A write lands in the peer's word, not the issuer's; unlisted ones refuse. */
static void test_vector_writes_peer_scratch(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    uint64_t value;

    g_assert_true(vec_request(qts, 0, ROUTE_END, SCRATCH1, true, 0x1234,
                              &value));
    g_assert_true(vec_request(qts, 0, ROUTE_END, SCRATCH1, false, 0, &value));
    g_assert_cmphex(value, ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH1), ==, 0);
    g_assert_false(vec_request(qts, 0, ROUTE_END, RTC_REG, false, 0, &value));
    qtest_quit(qts);
}

/* The tree barrier's slots are the peer's plain storage; other XN words not. */
static void test_vector_writes_peer_tree_barrier_words(void)
{
    static const uint64_t words[] = { 0x1500313f0ULL, 0x1500313d0ULL,
                                      0x150031570ULL };
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    uint64_t value;

    for (unsigned i = 0; i < ARRAY_SIZE(words); i++) {
        g_assert_true(vec_request(qts, 0, ROUTE_END, words[i], true, 1,
                                  &value));
        g_assert_true(vec_request(qts, 0, ROUTE_END, words[i], false, 0,
                                  &value));
        g_assert_cmphex(value, ==, 1);
        g_assert_cmphex(qtest_readq(qts, LOCAL + words[i]), ==, 0);
    }
    /* 0x1_5003_1600 is a stored XN word, so only the whitelist refuses it. */
    g_assert_cmpuint(unimp_count_of("got no reply"), ==, 0);
    g_assert_false(vec_request(qts, 0, ROUTE_END, 0x150031600ULL, true, 1,
                               &value));
    for (unsigned i = 0;
         i < 100 && !unimp_count_of("31600 got no reply"); i++) {
        g_usleep(100000);
    }
    g_assert_cmpuint(unimp_count_of("31600 got no reply"), ==, 1);
    qtest_quit(qts);
}

/* A cable that is down answers nothing and the engine goes idle. */
static void test_vector_cable_down(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    uint64_t word;

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable', 'property': 'down', 'value': true}}");
    g_assert_false(vec_request(qts, 0, ROUTE_END, CHIP_WORD, false, 0, &word));
    g_assert_cmphex(qtest_readq(qts, LOCAL + VEC_RDDATA), ==, NO_REPLY);
    g_assert_cmphex(ni_linked(qts, 0), !=, 9);
    qtest_quit(qts);
}

/* Node 0 has processor 0 on slice 0, the peer processor 1. */
#define PEER_CPU_MACHINE \
    "-machine x-shub1-test,peer=on,peer-cpu=on,slice-cpus=0 -smp 2"

/* Give the peer a NASID the way the PROM does: a vector write of its ID. */
static void peer_set_nasid(QTestState *qts, unsigned port, unsigned nasid)
{
    uint64_t value;

    g_assert_true(vec_request(qts, port, ROUTE_END, SHUB_ID, true,
                              0x30000000ULL | (uint64_t)nasid << 32, &value));
}

/* A remote access reaches the SHub holding the NASID, and follows a change. */
static void test_remote_window_follows_nasid(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer-nasid=0");

    /* Until the peer is numbered nothing holds NASID 2. */
    qtest_writeq(qts, PEER_WINDOW(2) + SCRATCH1, 0x1234);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0);
    assert_unmodelled(qts);

    peer_set_nasid(qts, 0, 2);
    qtest_writeq(qts, PEER_WINDOW(2) + SCRATCH1, 0x1234);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, LOCAL + SCRATCH1), ==, 0);
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);

    /* A new NASID moves the answer: the old address is refused. */
    peer_set_nasid(qts, 0, 4);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(4) + SCRATCH1), ==, 0x1234);
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_quit(qts);
}

/* Two reachable nodes with one NASID: refused, never a guess. */
static void test_remote_window_refuses_a_shared_nasid(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer2=on");

    qtest_writeq(qts, PEER_WINDOW(2) + SCRATCH1, 0x1234);
    g_assert_cmpuint(unimp_count_of("several reachable"), ==, 1);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0);
    g_assert_cmpuint(unimp_count_of("several reachable"), ==, 2);
    assert_unmodelled(qts);

    /* Numbering the second one apart makes each answer for itself. */
    peer_set_nasid(qts, 1, 4);
    qtest_writeq(qts, PEER_WINDOW(2) + SCRATCH1, 0x22);
    qtest_writeq(qts, PEER_WINDOW(4) + SCRATCH1, 0x44);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0x22);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(4) + SCRATCH1), ==, 0x44);
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_quit(qts);
}

/* Two own-clock peers: the slave follows the one of lower NASID. */
static void test_rtc_slave_follows_lowest_master(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer2=on");

    peer_set_nasid(qts, 1, 4);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC, 1000);
    qtest_writeq(qts, PEER_WINDOW(2) + RTC_CTL, 0x100000041ULL);
    qtest_writeq(qts, PEER_WINDOW(4) + RTC, 9000000);
    qtest_writeq(qts, PEER_WINDOW(4) + RTC_CTL, 0x100000041ULL);
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x200000040ULL);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(rtc_of(qts, 0), ==, rtc_of(qts, 2));
    g_assert_cmphex(rtc_of(qts, 0), !=, rtc_of(qts, 4));
    g_assert_cmpuint(rtc_of(qts, 0), <, 9000000);
    qtest_quit(qts);
}

/* A slave whose master turns slave resumes from its own last write. */
static void test_rtc_slave_resumes_without_master(void)
{
    const uint64_t v = 0xbaf2125;
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    int64_t t_w, now;

    rtc_prom_writes(qts, true, v);
    t_w = qtest_clock_step(qts, 1) - 1 - 293309;
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x100000041ULL);
    qtest_clock_step(qts, 1000000);
    qtest_writeq(qts, PEER_WINDOW(0) + RTC_CTL, 0x200000041ULL);
    now = qtest_clock_step(qts, 1);
    g_assert_cmphex(rtc_of(qts, 2), ==, v + (now - t_w) / 50);
    qtest_quit(qts);
}

/* A cable that is down fails the remote access, and up again restores it. */
static void test_remote_window_needs_the_cable(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    qtest_writeq(qts, PEER_WINDOW(2) + SCRATCH1, 0x1234);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0x1234);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable', 'property': 'down', 'value': true}}");
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0);
    assert_unmodelled(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable', 'property': 'down', 'value': false}}");
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + SCRATCH1), ==, 0x1234);
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_quit(qts);
}

static uint64_t pio_status(QTestState *qts, uint64_t window)
{
    return qtest_readq(qts, window + PIO_WRITE_STATUS);
}

/* The PROM's scrub stores to a NASID nobody has: kept out, loads refused. */
static void test_remote_memory_store_is_dropped(void)
{
    QTestState *qts = start();

    for (unsigned i = 0; i < 20; i++) {
        qtest_writeq(qts, SCRUB_STORE + 8 * i, 0);
    }
    g_assert_cmpuint(unimp_count(), ==, 0);
    g_assert_cmpuint(unimp_count_of("dropped"), ==, 20);
    /* Accepted, not refused: no write error at the issuer. */
    g_assert_cmphex(pio_status(qts, LOCAL) & 7, ==, 0);
    qtest_readq(qts, SCRUB_STORE);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* GET and AMO space of a node that exists are refused: nothing reaches it. */
static void test_remote_get_and_amo_are_refused(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");
    const uint64_t node = (uint64_t)PEER_NASID << NASID_SHIFT;

    qtest_writeq(qts, PEER_WINDOW(PEER_NASID) + SCRATCH1, 0x1234);
    g_assert_cmpuint(unimp_count(), ==, 0);
    /* The offset names a live register: a stray decode would clear it. */
    qtest_writeq(qts, node | 1ULL << 36 | SCRATCH1, 0);
    assert_unmodelled(qts);
    qtest_writeq(qts, node | 2ULL << 36 | SCRATCH1, 0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(PEER_NASID) + SCRATCH1), ==,
                    0x1234);
    qtest_quit(qts);
}

/* A remote store the target refuses is a write error at the issuer. */
static void test_remote_store_failure_latches_at_issuer(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on");

    g_assert_cmphex(pio_status(qts, LOCAL) & 7, ==, 0);
    qtest_writeq(qts, PEER_WINDOW(2) + CAM_WORDS, 1);
    assert_unmodelled(qts);
    g_assert_cmphex(pio_status(qts, LOCAL) & 7, ==, 4);
    g_assert_cmphex(pio_status(qts, PEER_WINDOW(2)) & 7, ==, 0);
    qtest_quit(qts);

    /* A store the target accepts as an error is the issuer's as well. */
    qts = start_with("-machine x-shub1-test,peer=on");
    qtest_writeq(qts, PEER_WINDOW(2) + LB_HOLE, 1);
    g_assert_cmpuint(unimp_count(), ==, 0);
    g_assert_cmphex(pio_status(qts, LOCAL) & 7, ==, 4);
    g_assert_cmphex(pio_status(qts, PEER_WINDOW(2)) & 7, ==, 0);
    qtest_quit(qts);
}

/* A PIC's interrupt for the peer's NASID reaches the peer's processor. */
static void test_remote_pic_interrupt(void)
{
    QTestState *qts = start_with(PEER_CPU_MACHINE);

    /* The packet is big-endian; CPU 1 is the peer's, CPU 0 is node 0's. */
    qtest_writeq(qts, PACKET_TO(PEER_NASID) + II_INT0,
                 GUINT64_SWAP_LE_BE(0x100 | 0x31));
    wait_irr(qts, 1);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + EVENT) >> 29 & 3, ==, 1);
    g_assert_cmphex(event_of(qts) >> 29 & 3, ==, 0);
    qtest_writeq(qts, PACKET_TO(PEER_NASID) + II_INT1,
                 GUINT64_SWAP_LE_BE(0x100 | 0x32));
    for (unsigned i = 0; i < 500 && irr_of(qts, 1, 0) != 3ULL << 0x31; i++) {
        g_usleep(10000);
    }
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 3ULL << 0x31);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(2) + EVENT) >> 29 & 3, ==, 3);
    g_assert_cmpuint(unimp_count(), ==, 0);
    /* No node has NASID 4: the packet goes nowhere. */
    qtest_writeq(qts, PACKET_TO(4) + II_INT0,
                 GUINT64_SWAP_LE_BE(0x100 | 0x33));
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* An IPI to the peer is a store to its window and rings its processor. */
static void test_remote_ipi(void)
{
    QTestState *qts = start_with(PEER_CPU_MACHINE);
    const uint64_t send = (1ULL << 63) | (0x31ULL << 52);

    qtest_writeq(qts, PEER_WINDOW(2) + IPI_INT, send);
    wait_irr(qts, 1);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    g_assert_cmpuint(unimp_count(), ==, 0);
    qtest_quit(qts);
}

/* SH1_PTC_0 and SH1_PTC_1: a pair of stores purges one page. */
#define PTC_0 0x1101a0000ULL
#define PTC_1 0x1101a0080ULL
#define PTC_A 1ULL
#define PTC_START (1ULL << 63)
#define PIO_IDLE 0x3f00000000000000ULL
/* The page the probe maps: va 0x30000 in region id 1, to RAM at 0x4000. */
#define PROBE_VA 0x30000ULL

/* Linux's two words: type A, log2 size, region id, start; address, start. */
#define PTC0(ps, rid, alat) \
    (PTC_START | (uint64_t)(rid) << 8 | (uint64_t)(ps) << 2 | (alat))
#define PTC1(va) (PTC_START | (va))

typedef struct PurgeSeen {
    uint64_t mapped;    /* 0x42: the probe's second store reached the page */
    uint64_t missed;    /* 1: that store took a data TLB miss */
    uint64_t alat_lost; /* 0x42: chk.a found its ALAT entry gone */
    uint64_t status;    /* the issuer's PIO write status afterwards */
    unsigned refused;   /* accesses the SHubs refused */
} PurgeSeen;

/* Instruction encodings as in ia64-cpu-test.c (SDM vol. 3: A4, M1, M4, M42). */
#define NOP (UINT64_C(1) << 27)
#define SRLZ_D (UINT64_C(0x30) << 27)
#define SRLZ_I (UINT64_C(0x31) << 27)
#define RFI (UINT64_C(0x08) << 27)

static void bundle(QTestState *s, uint64_t addr, unsigned template,
                   uint64_t a, uint64_t b, uint64_t c)
{
    uint8_t bytes[16];

    stq_le_p(bytes, template | (a << 5) | (b << 46));
    stq_le_p(bytes + 8, (b >> 18) | (c << 23));
    qtest_memwrite(s, addr, bytes, sizeof(bytes));
}

static uint64_t adds(unsigned dest, int imm, unsigned source)
{
    unsigned v = (unsigned)imm & 0x3fff;

    return (UINT64_C(8) << 37) | (UINT64_C(2) << 34) |
           ((uint64_t)(v >> 13) << 36) | ((uint64_t)((v >> 7) & 0x3f) << 27) |
           ((uint64_t)source << 20) | ((uint64_t)(v & 0x7f) << 13) |
           (dest << 6);
}

/* M1 loads: x6 3 is ld8, 0x0b ld8.a. */
static uint64_t ld8_x(unsigned x6, unsigned dest, unsigned base)
{
    return (UINT64_C(4) << 37) | ((uint64_t)x6 << 30) |
           ((uint64_t)base << 20) | (dest << 6);
}

static uint64_t st8(unsigned base, unsigned source)
{
    return (UINT64_C(4) << 37) | (UINT64_C(0x33) << 30) |
           ((uint64_t)base << 20) | (source << 13);
}

static uint64_t to_cr(unsigned cr, unsigned source)
{
    return (UINT64_C(1) << 37) | (UINT64_C(0x2c) << 27) |
           ((uint64_t)cr << 20) | (source << 13);
}

/* M42 mov rr[r3] = r2 (x6 0), itr.i (0x0f), itr.d (0x0e); M41 itc.d (0x2e). */
static uint64_t m42(unsigned x6, unsigned r3, unsigned r2)
{
    return (UINT64_C(1) << 37) | ((uint64_t)x6 << 27) | ((uint64_t)r3 << 20) |
           ((uint64_t)r2 << 13);
}

static uint64_t chk_a_nc(unsigned r1)
{
    return (UINT64_C(4) << 33) | (UINT64_C(4) << 13) | ((uint64_t)r1 << 6);
}

static uint64_t branch(int displacement)
{
    unsigned field = (displacement / 16) & 0x1fffff;

    return (UINT64_C(4) << 37) | ((uint64_t)(field >> 20) << 36) |
           ((uint64_t)(field & 0xfffff) << 13);
}

static void step(QTestState *s, uint64_t *at, uint64_t insn)
{
    bundle(s, *at, 1, insn, NOP, NOP);
    *at += 16;
}

/* Load a 64-bit constant through a table slot and r5. */
static void load_const(QTestState *s, uint64_t *at, unsigned reg,
                       uint64_t slot, uint64_t value)
{
    qtest_writeq(s, slot, value);
    step(s, at, adds(5, slot, 0));
    step(s, at, ld8_x(3, reg, 5));
}

/* Run until the guest stores 0x42 at marker, then stop the machine. */
static void run_to_marker(QTestState *s, uint64_t marker)
{
    int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

    qtest_qmp_assert_success(s, "{ 'execute': 'cont' }");
    while (qtest_readq(s, marker) != 0x42 &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(s, "{ 'execute': 'stop' }");
    g_assert_cmphex(qtest_readq(s, marker), ==, 0x42);
}

/*
 * CPU @cpu maps PROBE_VA and loads an ALAT entry, the purge is stored, then
 * marks 0x1000 (re-walked), 0x4000 (store reached it), 0x1018 (chk.a missed).
 */
static void purge_probe(const char *machine, unsigned cpu, uint64_t window,
                        uint64_t ptc0, uint64_t ptc1, bool cable_down,
                        PurgeSeen *seen)
{
    g_autofree char *idle = strstr(machine, "-smp 2") ?
        g_strdup_printf("-device loader,addr=0x500,cpu-num=%u", !cpu) :
        g_strdup("");
    QTestState *s = qtest_initf("%s -accel tcg -S -d unimp -D %s "
                                "-device loader,addr=0x2000,cpu-num=%u %s",
                                machine, unimp_log_next(), cpu, idle);
    uint64_t at = 0x2000;

    /* The other processor, if any, spins in place. */
    bundle(s, 0x500, 0x11, NOP, NOP, branch(0));

    /* Region 0: id 1, 4 KiB pages; an identity 64 KiB translation for code. */
    load_const(s, &at, 9, 0x1800, (1 << 8) | (12 << 2));
    step(s, &at, m42(0, 0, 9));
    step(s, &at, SRLZ_D);
    load_const(s, &at, 10, 0x1808, 16 << 2);
    step(s, &at, to_cr(21, 10));                /* cr.itir */
    step(s, &at, to_cr(20, 0));                 /* cr.ifa = 0 */
    step(s, &at, SRLZ_D);
    load_const(s, &at, 11, 0x1810, (3 << 9) | 0x61);
    step(s, &at, m42(0x0f, 0, 11));             /* itr.i[0] */
    step(s, &at, SRLZ_I);
    step(s, &at, m42(0x0e, 0, 11));             /* itr.d[0] */
    step(s, &at, SRLZ_D);
    load_const(s, &at, 14, 0x1830, 0x8000);
    step(s, &at, to_cr(2, 14));                 /* cr.iva */
    /* The probe page: itc.d of PROBE_VA to 0x4000, 4 KiB. */
    load_const(s, &at, 12, 0x1850, PROBE_VA);
    step(s, &at, to_cr(20, 12));
    step(s, &at, adds(10, 12 << 2, 0));
    step(s, &at, to_cr(21, 10));
    step(s, &at, SRLZ_D);
    load_const(s, &at, 11, 0x1858, 0x4000 | (2 << 9) | 0x61);
    bundle(s, at, 0x0a, m42(0x2e, 0, 11), NOP, NOP);    /* itc.d */
    at += 16;
    step(s, &at, SRLZ_D);
    /* rfi into virtual mode at 0x3000: ic, dt, rt, it and bn. */
    load_const(s, &at, 15, 0x1838, (1ULL << 13) | (1ULL << 17) |
               (1ULL << 27) | (1ULL << 36) | (1ULL << 44));
    step(s, &at, to_cr(16, 15));
    load_const(s, &at, 16, 0x1840, 0x3000);
    step(s, &at, to_cr(19, 16));
    step(s, &at, SRLZ_I);
    bundle(s, at, 0x11, NOP, NOP, RFI);
    qtest_writeq(s, 0x1848, PROBE_VA);
    bundle(s, 0x3000, 1, adds(5, 0x1848, 0), adds(6, 0x1100, 0),
           adds(15, 0x1018, 0));
    bundle(s, 0x3010, 1, ld8_x(3, 10, 5), adds(13, 0x42, 0),
           adds(14, 0x1010, 0));
    bundle(s, 0x3020, 1, st8(10, 13), NOP, NOP);        /* through the page */
    bundle(s, 0x3030, 1, ld8_x(0x0b, 11, 6), NOP, NOP); /* ld8.a r11 = [r6] */
    bundle(s, 0x3040, 1, st8(14, 13), NOP, NOP);        /* ready: 0x1010 */
    bundle(s, 0x3050, 0x11, NOP, NOP, branch(0));
    /* Entered after the purge: check the ALAT, then store through the page. */
    bundle(s, 0x3100, 1, chk_a_nc(11), NOP, NOP);       /* miss: 0x3140 */
    bundle(s, 0x3110, 1, st8(10, 13), adds(14, 0x1008, 0), NOP);
    bundle(s, 0x3120, 1, st8(14, 13), NOP, NOP);        /* done: 0x1008 */
    bundle(s, 0x3130, 0x11, NOP, NOP, branch(0));
    bundle(s, 0x3140, 1, st8(15, 13), NOP, NOP);
    bundle(s, 0x3150, 0x11, NOP, NOP, branch(0x3110 - 0x3150));
    /* The alternate data TLB miss (iva + 0x1000) records 1 and finishes. */
    bundle(s, 0x9000, 1, adds(14, 0x1000, 0), adds(16, 1, 0),
           adds(17, 0x42, 0));
    bundle(s, 0x9010, 1, st8(14, 16), adds(15, 8, 14), NOP);
    bundle(s, 0x9020, 1, st8(15, 17), NOP, NOP);
    bundle(s, 0x9030, 0x11, NOP, NOP, branch(0));
    run_to_marker(s, 0x1010);
    g_assert_cmphex(qtest_readq(s, 0x4000), ==, 0x42);
    qtest_writeq(s, 0x4000, 0);

    if (cable_down) {
        qtest_qmp_assert_success(s, "{'execute': 'qom-set', 'arguments': "
            "{'path': '/machine/cable', 'property': 'down', 'value': true}}");
    }
    qtest_writeq(s, window + PTC_0, ptc0);
    qtest_writeq(s, window + PTC_1, ptc1);
    seen->status = pio_status(s, LOCAL);
    bundle(s, 0x3050, 0x11, NOP, NOP, branch(0x3100 - 0x3050));
    run_to_marker(s, 0x1008);
    seen->mapped = qtest_readq(s, 0x4000);
    seen->missed = qtest_readq(s, 0x1000);
    seen->alat_lost = qtest_readq(s, 0x1018);
    seen->refused = unimp_count();
    qtest_quit(s);
}

/* Node 0 has processor 0 on slice 0, the peer processor 1, as above. */
static void peer_purge(uint64_t ptc0, uint64_t ptc1, PurgeSeen *seen)
{
    purge_probe(PEER_CPU_MACHINE, 1, PEER_WINDOW(PEER_NASID), ptc0, ptc1,
                false, seen);
}

/* A purge store from node 0 drops the translation a peer processor holds. */
static void test_purge_store_drops_the_peers_translation(void)
{
    PurgeSeen seen;

    peer_purge(PTC0(12, 1, 0), PTC1(PROBE_VA), &seen);
    g_assert_cmphex(seen.mapped, ==, 0);
    g_assert_cmphex(seen.missed, ==, 1);
    g_assert_cmphex(seen.alat_lost, ==, 0);
    g_assert_cmpuint(seen.refused, ==, 0);
    /* Bits 7:2 are the log2 size: 128 KiB at 0x20000 covers the page. */
    peer_purge(PTC0(17, 1, 0), PTC1(0x20000), &seen);
    g_assert_cmphex(seen.mapped, ==, 0);
    g_assert_cmphex(seen.missed, ==, 1);
    g_assert_cmpuint(seen.refused, ==, 0);
}

/* The page, the region id and the target node all have to match. */
static void test_purge_store_keeps_other_translations(void)
{
    PurgeSeen seen;

    peer_purge(PTC0(12, 1, 0), PTC1(PROBE_VA + 0x1000), &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmphex(seen.missed, ==, 0);
    peer_purge(PTC0(12, 2, 0), PTC1(PROBE_VA), &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmphex(seen.missed, ==, 0);
    /* Node 0's own purge reaches node 0's processor, not the peer's. */
    purge_probe(PEER_CPU_MACHINE, 1, PEER_WINDOW(0), PTC0(12, 1, 0),
                PTC1(PROBE_VA), false, &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmphex(seen.missed, ==, 0);
    g_assert_cmpuint(seen.refused, ==, 0);
}

/* Bit 0 of the first word is the ALAT form: it empties the ALAT too. */
static void test_purge_store_alat_bit(void)
{
    PurgeSeen seen;

    peer_purge(PTC0(12, 1, PTC_A), PTC1(PROBE_VA + 0x1000), &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmphex(seen.alat_lost, ==, 0x42);
    g_assert_cmpuint(seen.refused, ==, 0);
}

/* A store to the node's own global or local window purges its processor. */
static void test_purge_store_in_the_own_window(void)
{
    PurgeSeen seen;

    purge_probe("-machine x-shub1-test,slice-cpus=0", 0, GLOBAL,
                PTC0(12, 1, 0), PTC1(PROBE_VA), false, &seen);
    g_assert_cmphex(seen.mapped, ==, 0);
    g_assert_cmphex(seen.missed, ==, 1);
    purge_probe("-machine x-shub1-test,slice-cpus=0", 0, LOCAL,
                PTC0(12, 1, 0), PTC1(PROBE_VA), false, &seen);
    g_assert_cmphex(seen.mapped, ==, 0);
    g_assert_cmphex(seen.missed, ==, 1);
    /* No processor linked to the node: nothing to purge, and it says so. */
    purge_probe("-machine x-shub1-test", 0, GLOBAL, PTC0(12, 1, 0),
                PTC1(PROBE_VA), false, &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmpuint(unimp_count_of("no processor"), ==, 1);
}

/* The issuer's write status reads idle, with DEADLOCK clear, after a pair. */
static void test_purge_store_completes_at_once(void)
{
    PurgeSeen seen;

    peer_purge(PTC0(12, 1, 0), PTC1(PROBE_VA), &seen);
    g_assert_cmphex(seen.status, ==, PIO_IDLE);
    g_assert_cmpuint(seen.refused, ==, 0);
}

/* A purge store the cable cannot carry is the issuer's write error. */
static void test_purge_store_over_a_down_cable_is_refused(void)
{
    PurgeSeen seen;

    purge_probe(PEER_CPU_MACHINE, 1, PEER_WINDOW(PEER_NASID), PTC0(12, 1, 0),
                PTC1(PROBE_VA), true, &seen);
    g_assert_cmphex(seen.mapped, ==, 0x42);
    g_assert_cmphex(seen.status & 7, ==, 5);
    g_assert_cmpuint(seen.refused, ==, 2);
}

/* PTC_1 without a PTC_0 before it has no parameters: refused. */
static void test_purge_second_word_alone_is_refused(void)
{
    QTestState *qts = start_with(PEER_CPU_MACHINE);

    qtest_writeq(qts, PEER_WINDOW(PEER_NASID) + PTC_1, PTC1(PROBE_VA));
    assert_unmodelled(qts);
    g_assert_cmphex(pio_status(qts, LOCAL) & 7, ==, 4);
    /* A pair then completes, and consumes its first word. */
    qtest_writeq(qts, PEER_WINDOW(PEER_NASID) + PTC_0, PTC0(12, 1, 0));
    qtest_writeq(qts, PEER_WINDOW(PEER_NASID) + PTC_1, PTC1(PROBE_VA));
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_writeq(qts, PEER_WINDOW(PEER_NASID) + PTC_1, PTC1(PROBE_VA));
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* A target at an odd NASID sits on node 0's NI1; it records what reaches it. */
#define TARGET_MACHINE "-machine x-shub1-test,nasid-target=on"
#define TARGET_NASID 3
#define TARGET_PATTERN 0x7a7a000000000000ULL
#define GLOBAL_BIT (1ULL << 35)
/* A widget-space address: bit 35 clear, corelet n's window at n << 28. */
#define WIDGET_SPACE(nasid, corelet) \
    (((uint64_t)(nasid) << NASID_SHIFT) | ((uint64_t)(corelet) << 28))

static uint64_t target_prop(QTestState *qts, const char *name)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine/target', 'property': %s}}",
                             name);
    uint64_t value = qdict_get_int(reply, "return");

    qobject_unref(reply);
    return value;
}

static void target_set(QTestState *qts, const char *name, uint64_t value)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/target', 'property': %s, 'value': %" PRIu64 "}}",
        name, value);
}

/* A global-window access leaves with bit 35 set, node 0 as its issuer. */
static void test_target_global_window(void)
{
    QTestState *qts = start_with(TARGET_MACHINE);
    const uint64_t offset = GLOBAL_BIT + CHIP_WORD;

    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(TARGET_NASID) + CHIP_WORD), ==,
                    TARGET_PATTERN ^ offset);
    g_assert_cmpuint(target_prop(qts, "accesses"), ==, 1);
    g_assert_cmphex(target_prop(qts, "last-offset"), ==, offset);
    g_assert_cmpuint(target_prop(qts, "last-write"), ==, 0);
    g_assert_cmpuint(target_prop(qts, "last-size"), ==, 8);
    g_assert_cmpuint(target_prop(qts, "last-from-nasid"), ==, 0);
    qtest_writeq(qts, PEER_WINDOW(TARGET_NASID) + SCRATCH1, 0x1234);
    g_assert_cmphex(target_prop(qts, "last-value"), ==, 0x1234);
    g_assert_cmphex(target_prop(qts, "last-offset"), ==, GLOBAL_BIT + SCRATCH1);
    g_assert_cmpuint(target_prop(qts, "last-write"), ==, 1);
    g_assert_cmpuint(unimp_count(), ==, 0);
    qtest_quit(qts);
}

/* The corelet windows are widget space: bit 35 clear reaches the target. */
static void test_target_widget_space(void)
{
    QTestState *qts = start_with(TARGET_MACHINE);

    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(TARGET_NASID, 2) + 0x18), ==,
                    TARGET_PATTERN ^ ((2ULL << 28) + 0x18));
    g_assert_cmphex(target_prop(qts, "last-offset"), ==, (2ULL << 28) + 0x18);
    g_assert_cmpuint(target_prop(qts, "last-write"), ==, 0);
    qtest_writeq(qts, WIDGET_SPACE(TARGET_NASID, 1) + 0x58, 0xf00d);
    g_assert_cmphex(target_prop(qts, "last-offset"), ==, (1ULL << 28) + 0x58);
    g_assert_cmphex(target_prop(qts, "last-value"), ==, 0xf00d);
    g_assert_cmpuint(target_prop(qts, "accesses"), ==, 2);
    g_assert_cmpuint(unimp_count(), ==, 0);
    qtest_quit(qts);
}

/* An even NASID is a SHub and an odd one is not; each refuses the other. */
static void test_target_kind_follows_the_nasid_parity(void)
{
    QTestState *qts = start_with("-machine x-shub1-test,peer=on,peer-nasid=6");

    /* A SHub at an even NASID: the global window answers, widget space not. */
    qtest_writeq(qts, PEER_WINDOW(6) + SCRATCH1, 0x66);
    g_assert_cmpuint(unimp_count(), ==, 0);
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(6, 0) + SCRATCH1), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(6) + SCRATCH1), ==, 0x66);
    qtest_quit(qts);

    /* A target at an even NASID is not reached by either form. */
    qts = start_with("-machine x-shub1-test,nasid-target=on,target-nasid=4");
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(4) + CHIP_WORD), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(4, 2) + 0x18), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmpuint(target_prop(qts, "accesses"), ==, 0);
    qtest_quit(qts);

    /* A SHub at an odd NASID is not reached either. */
    qts = start_with("-machine x-shub1-test,peer=on,peer-nasid=5");
    qtest_writeq(qts, PEER_WINDOW(5) + SCRATCH1, 0x55);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(5, 0) + SCRATCH1), ==, 0);
    assert_unmodelled(qts);
    qtest_quit(qts);
}

/* A cable that is down refuses both forms; up again restores them. */
static void test_target_needs_the_cable(void)
{
    QTestState *qts = start_with(TARGET_MACHINE);

    /* Reached once, so the NASID map is built before the cable goes down. */
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(TARGET_NASID) + CHIP_WORD), ==,
                    TARGET_PATTERN ^ (GLOBAL_BIT + CHIP_WORD));
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable1', 'property': 'down', 'value': true}}");
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(TARGET_NASID) + CHIP_WORD), ==,
                    0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(TARGET_NASID, 2)), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmpuint(target_prop(qts, "accesses"), ==, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable1', 'property': 'down', 'value': false}}");
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(TARGET_NASID) + CHIP_WORD), ==,
                    TARGET_PATTERN ^ (GLOBAL_BIT + CHIP_WORD));
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(TARGET_NASID, 2)), ==,
                    TARGET_PATTERN ^ (2ULL << 28));
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_quit(qts);
}

/* A new NASID on the target moves the answer, as a SHub's does. */
static void test_target_follows_its_nasid(void)
{
    QTestState *qts = start_with(TARGET_MACHINE);

    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(3) + CHIP_WORD), !=, 0);
    target_set(qts, "nasid", 5);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(3) + CHIP_WORD), ==, 0);
    assert_unmodelled(qts);
    g_assert_cmphex(qtest_readq(qts, PEER_WINDOW(5) + CHIP_WORD), ==,
                    TARGET_PATTERN ^ (GLOBAL_BIT + CHIP_WORD));
    g_assert_cmphex(qtest_readq(qts, WIDGET_SPACE(5, 1)), ==,
                    TARGET_PATTERN ^ (1ULL << 28));
    g_assert_cmpuint(unimp_count(), ==, unimp_seen);
    qtest_quit(qts);
}

/* A delivered vector reaches the processor its pid names, and no other. */
static void test_target_delivers_to_the_pid_named_processor(void)
{
    QTestState *qts = start_with(TARGET_MACHINE ",slice-cpus=01 -smp 2");

    /* Slice 1's pid, then slice 0's. */
    target_set(qts, "deliver", 0x80 << 8 | 0x31);
    g_assert_cmpuint(target_prop(qts, "delivery-ok"), ==, 1);
    wait_irr(qts, 1);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 0);
    target_set(qts, "deliver", 0x0 << 8 | 0x32);
    wait_irr(qts, 0);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 1ULL << 0x32);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    g_assert_cmpuint(unimp_count(), ==, 0);

    /* No processor on slice 3, and vector 5 is reserved: refused, logged. */
    target_set(qts, "deliver", 0x180 << 8 | 0x33);
    g_assert_cmpuint(target_prop(qts, "delivery-ok"), ==, 0);
    target_set(qts, "deliver", 0x80 << 8 | 5);
    g_assert_cmpuint(target_prop(qts, "delivery-ok"), ==, 0);
    g_assert_cmpuint(unimp_count_of("not delivered"), ==, 2);
    g_assert_cmphex(irr_of(qts, 0, 0), ==, 1ULL << 0x32);
    g_assert_cmphex(irr_of(qts, 1, 0), ==, 1ULL << 0x31);
    qtest_quit(qts);
}

static bool cpu1_parked(QTestState *qts)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers -a");
    return g_pattern_match_simple("*HALTED: 0  PARKED: 0*"
                                  "HALTED: 1  PARKED: 1*", regs);
}

static void test_ipi_init_parks(void)
{
    QTestState *qts = qtest_initf("-machine x-shub1-test -smp 2 -accel tcg -S "
                                  "-action panic=none -d unimp -D %s "
                                  "-device loader,addr=0x500,cpu-num=0 "
                                  "-device loader,addr=0x500,cpu-num=1",
                                  unimp_log_next());
    const uint64_t send = (1ULL << 63) | 0x1000;    /* pid 0x100: slice 2 */
    const uint64_t refused[] = { send | 2, send | 4, (send + 0x1000) | 5 };
    bundle(qts, 0x500, 0x11, NOP, NOP, branch(0));
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
        qtest_writeq(qts, LOCAL + IPI_INT, refused[i]);
        assert_unmodelled(qts);
    }
    qtest_writeq(qts, LOCAL + IPI_INT, send | 5);
    for (unsigned i = 0; i < 500 && !cpu1_parked(qts); i++) {
        g_usleep(10000);
    }
    g_assert_true(cpu1_parked(qts));
    g_assert_null(qtest_qmp_event_ref(qts, "GUEST_PANICKED"));
    g_assert_null(qtest_qmp_event_ref(qts, "SHUTDOWN"));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("sgi-shub-test-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    qtest_add_func("/sgi-shub/junk-bus/uart", test_uart_in_both_windows);
    qtest_add_func("/sgi-shub/ii/llp-status-follows-the-xio-peer",
                   test_llp_status_follows_the_xio_peer);
    qtest_add_func("/sgi-shub/two-processors", test_two_processors);
    qtest_add_func("/sgi-shub/ipi-init-parks", test_ipi_init_parks);
    qtest_add_func("/sgi-shub/uart/ier-rearm", test_uart_ier_rearm);
    qtest_add_func("/sgi-shub/uart/event-bit-20", test_uart_event_bit_20);
    qtest_add_func("/sgi-shub/uart/ier-rearm-skips-the-divisor-latch",
                   test_uart_ier_rearm_skips_the_divisor_latch);
    qtest_add_func("/sgi-shub/rtc/comparator-fires-once",
                   test_rtc_comparator_fires_once);
    qtest_add_func("/sgi-shub/uart/one-message-per-latch",
                   test_uart_one_message_per_latch);
    qtest_add_func("/sgi-shub/rtc/comparator-needs-enabled-counter",
                   test_rtc_comparator_needs_enabled_counter);
    qtest_add_func("/sgi-shub/junk-bus/other-offsets-are-refused",
                   test_other_junk_bus_offsets_are_refused);
    qtest_add_func("/sgi-shub/prom-flash/erased", test_flash_erased);
    qtest_add_func("/sgi-shub/prom-flash/per-shub", test_flash_per_shub);
    qtest_add_func("/sgi-shub/prom-flash/probe", test_flash_probe);
    qtest_add_func("/sgi-shub/prom-flash/program-erase",
                   test_flash_program_erase);
    qtest_add_func("/sgi-shub/prom-flash/other-widths-are-refused",
                   test_flash_other_widths_are_refused);
    qtest_add_func("/sgi-shub/scratch2-reset", test_scratch2_reset);
    qtest_add_func("/sgi-shub/xn-zero-cells", test_xn_zero_cells);
    qtest_add_func("/sgi-shub/blind-cells", test_blind_cells);
    qtest_add_func("/sgi-shub/named-cells", test_named_cells);
    qtest_add_func("/sgi-shub/error-aliases", test_error_aliases);
    qtest_add_func("/sgi-shub/register-masks", test_register_masks);
    qtest_add_func("/sgi-shub/identity", test_identity);
    qtest_add_func("/sgi-shub/slice-links/own-processors-only",
                   test_slice_links_own_processors_only);
    qtest_add_func("/sgi-shub/slice-links/no-cpus-has-no-targets",
                   test_no_cpus_has_no_targets);
    qtest_add_func("/sgi-shub/lb-error-summary/reads-zero",
                   test_lb_error_summary_reads_zero);
    qtest_add_func("/sgi-shub/rtc/slave-counts", test_rtc_slave_counts);
    qtest_add_func("/sgi-shub/rtc/slave-follows-master",
                   test_rtc_slave_follows_master);
    qtest_add_func("/sgi-shub/rtc/slave-comparator-follows-master",
                   test_rtc_slave_comparator_follows_master);
    qtest_add_func("/sgi-shub/rtc/slave-follows-lowest-master",
                   test_rtc_slave_follows_lowest_master);
    qtest_add_func("/sgi-shub/rtc/slave-resumes-without-master",
                   test_rtc_slave_resumes_without_master);
    qtest_add_func("/sgi-shub/pi-cam/lookup-reads-empty",
                   test_pi_cam_lookup_reads_empty);
    qtest_add_func("/sgi-shub/slice-links/pick-by-slice",
                   test_slice_links_pick_by_slice);
    qtest_add_func("/sgi-shub/nasid-notifier", test_nasid_notifier);
    qtest_add_func("/sgi-shub/crb/quiesce-logs-the-die-history",
                   test_quiesce_store_logs_the_die_history);
    qtest_add_func("/sgi-shub/dma/bte-reaches-another-nodes-memory",
                   test_bte_reaches_another_nodes_memory);
    qtest_add_func("/sgi-shub/dma/inbound-names-its-node",
                   test_inbound_dma_names_its_node);
    qtest_add_func("/sgi-shub/ii-int-latches-event-bits",
                   test_ii_int_latches_event_bits);
    qtest_add_func("/sgi-shub/lock-word-plain-storage",
                   test_lock_word_is_plain_storage);
    qtest_add_func("/sgi-shub/hot-register-lines-log-once",
                   test_hot_register_lines_log_once);
    qtest_add_func("/sgi-shub/rtc-line-needs-unimp",
                   test_rtc_line_needs_the_unimp_log);
    qtest_add_func("/sgi-shub/network/link-status", test_ni_link_status);
    qtest_add_func("/sgi-shub/network/peer-chip-word",
                   test_vector_reads_peer_chip_word);
    qtest_add_func("/sgi-shub/network/loop-back", test_vector_loops_back);
    qtest_add_func("/sgi-shub/network/peer-scratch",
                   test_vector_writes_peer_scratch);
    qtest_add_func("/sgi-shub/network/peer-tree-barrier",
                   test_vector_writes_peer_tree_barrier_words);
    qtest_add_func("/sgi-shub/network/cable-down", test_vector_cable_down);
    qtest_add_func("/sgi-shub/remote/window-follows-nasid",
                   test_remote_window_follows_nasid);
    qtest_add_func("/sgi-shub/remote/shared-nasid-refused",
                   test_remote_window_refuses_a_shared_nasid);
    qtest_add_func("/sgi-shub/remote/needs-the-cable",
                   test_remote_window_needs_the_cable);
    qtest_add_func("/sgi-shub/remote/memory-store-dropped",
                   test_remote_memory_store_is_dropped);
    qtest_add_func("/sgi-shub/remote/get-and-amo-refused",
                   test_remote_get_and_amo_are_refused);
    qtest_add_func("/sgi-shub/remote/failure-latches-at-issuer",
                   test_remote_store_failure_latches_at_issuer);
    qtest_add_func("/sgi-shub/remote/pic-interrupt",
                   test_remote_pic_interrupt);
    qtest_add_func("/sgi-shub/remote/ipi", test_remote_ipi);
    qtest_add_func("/sgi-shub/purge/drops-the-peers-translation",
                   test_purge_store_drops_the_peers_translation);
    qtest_add_func("/sgi-shub/purge/keeps-other-translations",
                   test_purge_store_keeps_other_translations);
    qtest_add_func("/sgi-shub/purge/alat-bit", test_purge_store_alat_bit);
    qtest_add_func("/sgi-shub/purge/own-window",
                   test_purge_store_in_the_own_window);
    qtest_add_func("/sgi-shub/purge/completes-at-once",
                   test_purge_store_completes_at_once);
    qtest_add_func("/sgi-shub/purge/down-cable-is-refused",
                   test_purge_store_over_a_down_cable_is_refused);
    qtest_add_func("/sgi-shub/purge/second-word-alone-is-refused",
                   test_purge_second_word_alone_is_refused);
    qtest_add_func("/sgi-shub/target/global-window", test_target_global_window);
    qtest_add_func("/sgi-shub/target/widget-space", test_target_widget_space);
    qtest_add_func("/sgi-shub/target/kind-follows-nasid-parity",
                   test_target_kind_follows_the_nasid_parity);
    qtest_add_func("/sgi-shub/target/needs-the-cable",
                   test_target_needs_the_cable);
    qtest_add_func("/sgi-shub/target/follows-its-nasid",
                   test_target_follows_its_nasid);
    qtest_add_func("/sgi-shub/target/delivers-to-the-named-processor",
                   test_target_delivers_to_the_pid_named_processor);
    ret = g_test_run();
    for (unsigned i = 0; i < unimp_serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/unimp-%u.log", tmp_dir, i);

        unlink(log);
    }
    rmdir(tmp_dir);
    return ret;
}
