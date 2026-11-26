/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA firmware-load and post-load bring-up qtests.
 *
 * Covers the indirect port a user-space loader writes the pipe's firmware
 * through (+0x8003e8 address, +0x8003f0 data, +0x8003f8 advancing write)
 * and the load record the model traces when internal address 0x200050
 * goes from 1 to 0. Each case is a discriminating test: it fails on a
 * model without the behaviour for the reason its comment gives.
 *
 * The fixture attaches KONA the way sn0-origin2000-kona-test.c does, as a
 * -device at the empty slot IO4, crossbow0's widget 11, but with
 * fabric-hub-widget=9, so the board's own fabric writes reach node 0's Hub
 * and its memory.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_PORT_ADDR       KONA_REG(0x8003e8)
#define REG_PORT_DATA       KONA_REG(0x8003f0)
#define REG_PORT_WRITE_NEXT KONA_REG(0x8003f8)
#define REG_LOADER_3B0      KONA_REG(0x8003b0)
#define REG_LOADER_328      KONA_REG(0x800328)
#define REG_MAPRAM(i)       KONA_REG(0x100000 + 4 * (uint64_t)(i))
#define REG_ACTIVITY        KONA_REG(0x8003a8)
#define REG_INTR_ACK        KONA_REG(0x800228)
#define REG_RESET_STROBE    KONA_REG(0x800300)
#define REG_DMA_FIFO_PUSH   KONA_REG(0x80007c)
#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_RETRACE_TAG     KONA_REG(0x800248)
#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)
#define REG_COMMAND_DATA    KONA_REG(0xc1000c)
/* The slot store that opens token t: offset 0xc + 0x20 * t. */
#define REG_COMMAND_SLOT(t) KONA_REG(0xc1000c + 0x20 * (uint64_t)(t))

#define REG_INT_DEST_UPPER  KONA_REG(0x000034)
#define REG_INT_DEST_LOWER  KONA_REG(0x00003c)
#define REG_INT_VECTORS     KONA_REG(0x00005c)

#define ACTIVITY_BUS        0x4
#define INT_CAUSE_MAILBOX   0x10
#define INT_CAUSE_GE        0x20
#define INT_CAUSE_VIDEO     0x8
#define INT_CAUSE_KONASTART_DIES 0x100

/*
 * What the IRIX 6.5.30 driver's adaptor reset wrote in a captured
 * run: vectors 0xf (xg), 0x11 (geometry engine) and 0x10 (general), and
 * node 0's Hub interrupt-modify register at widget 9 as the destination.
 */
#define KERNEL_INT_VECTORS    0x3e2210
#define KERNEL_INT_DEST_UPPER 0x98000
#define KERNEL_INT_DEST_LOWER 0x1800090
#define GE_VECTOR             0x11
#define GENERAL_VECTOR        0x10
#define PI_INT_MODIFY         0x90

/* A node 0 guest RAM page for the reason page, and a second for a check. */
#define REASON_PAGE           UINT64_C(0x300000)
#define OTHER_PAGE            UINT64_C(0x310000)

/*
 * The return-data page: the configuration block starts at byte 8 and is
 * 0x778 bytes long, with the fields "The configuration request, 0x1e9"
 * names at these offsets from its start.
 */
#define RETURN_PAGE           UINT64_C(0x320000)
#define CONFIG_OFFSET         8
#define CONFIG_SIZE           0x778

/*
 * The pool descriptors in that block: seven words for each of the four
 * classes at 0x90 + 0x1c * class. The words are the model's chosen
 * answer, repeated here so a silent change fails.
 */
#define POOL_OFFSET           0x90
#define POOL_STRIDE           0x1c
#define POOL_CLASSES          4
#define POOL_WORDS            7
#define POOL_MAX_KEY          0
#define POOL_MAX_ALIGN        1
#define POOL_SHARED           3
#define POOL_GRANULE          5
#define POOL_CAPACITY         6
#define TEXTURE_BYTES         (64 * UINT64_C(1024) * 1024)

/* Largest key, largest alignment, copies, shared, copy-down, granule, size */
static const uint32_t pool_words[POOL_CLASSES][POOL_WORDS] = {
    { 0, 0x4000, 1, 0, 1, 0x400, 0x100 },
    { 0, 0x4000, 1, 1, 1, 0x400, 0x3c00 },
    { 10, 0x4000, 4, 0, 1, 0x400, 0x400 },
    { 0, 0x4000, 1, 0, 1, 0x400, 0x10000 },
};

#define ICU_CONTROL         0x200050
#define ARM_HIGH_BASE       0x4000000
#define EEPROM_CHECKED_ADDR 0x87ff1c

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4," \
    "fabric-hub-widget=9"

/* The one-node machine is small enough to migrate quickly as it is. */
#define MIGRATION_ARGS MACHINE_ARGS

static QTestState *qts;

static void kona_reset(void)
{
    qtest_system_reset(qts);
}

static void port_select(QTestState *s, uint32_t addr)
{
    qtest_writel(s, REG_PORT_ADDR, addr);
}

static void port_load(QTestState *s, uint32_t addr, const uint32_t *words,
                      unsigned count)
{
    port_select(s, addr);
    for (unsigned i = 0; i < count; i++) {
        qtest_writel(s, REG_PORT_WRITE_NEXT, words[i]);
    }
}

static void port_poke(QTestState *s, uint32_t addr, uint32_t value)
{
    port_select(s, addr);
    qtest_writel(s, REG_PORT_DATA, value);
}

static uint32_t port_peek(QTestState *s, uint32_t addr)
{
    port_select(s, addr);
    return kona_readl(s, REG_PORT_DATA);
}

/*
 * A fresh instance tracing the events matching `events` and logging the
 * -d categories in `debug` to its own file. The caller quits it and reads
 * the log with kona_log_read(), which also removes the file.
 */
static QTestState *kona_init_logged(const char *base_args, const char *events,
                                    const char *debug, char **log)
{
    int fd;

    *log = g_strdup_printf("%s/sn0-kona-bringup-XXXXXX.log", g_get_tmp_dir());
    fd = g_mkstemp(*log);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    return qtest_initf("%s -trace enable=%s -d %s -D %s", base_args, events,
                       debug, *log);
}

static char *kona_log_read(const char *log)
{
    char *found = NULL;

    g_assert_true(g_file_get_contents(log, &found, NULL, NULL));
    g_assert_cmpint(g_unlink(log), ==, 0);
    return found;
}

static unsigned count_occurrences(const char *haystack, const char *needle)
{
    unsigned n = 0;

    for (const char *p = strstr(haystack, needle); p;
         p = strstr(p + 1, needle)) {
        n++;
    }
    return n;
}

/* One command on the +0xc10000 port, with no kicks and no sync word. */
static void kona_command(QTestState *s, uint32_t token, const uint32_t *args,
                         unsigned argc)
{
    qtest_writel(s, REG_COMMAND, token);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
}

/* The driver's pipe-start framing: kick 0x30000, token, 0x10000. */
static void kona_command_kicked(QTestState *s, uint32_t token,
                                const uint32_t *args, unsigned argc)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, token);
    qtest_writel(s, REG_KICK, 0x10000);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(s, REG_COMMAND, args[i]);
    }
    qtest_writel(s, REG_KICK, 0);
}

/*
 * The PROM's sync probe, 1 9 0: its mailbox reply shows the textport's
 * own framing is still in step after whatever came before it.
 */
static void assert_textport_in_step(QTestState *s)
{
    qtest_writel(s, REG_COMMAND, 1);
    qtest_writel(s, REG_COMMAND, 9);
    qtest_writel(s, REG_COMMAND, 0);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    g_assert_cmphex(kona_readl(s, REG_MAILBOX), ==, 0x1234abcd);
    qtest_writel(s, REG_MAILBOX, 0);
    qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_MAILBOX);
}

static uint64_t hub_read(QTestState *s, uint64_t offset)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(s, 0, HUB_LOCAL + offset, bytes,
                                    sizeof(bytes)));
    return ldq_be_p(bytes);
}

static void hub_write(QTestState *s, uint64_t offset, uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(s, 0, HUB_LOCAL + offset, bytes,
                                     sizeof(bytes)));
}

static bool hub_pending(QTestState *s, unsigned int vector)
{
    return hub_read(s, PI_INT_PEND0) & (UINT64_C(1) << vector);
}

/* Program the interrupt registers as the driver's adaptor reset does. */
static void kona_program_interrupts(QTestState *s)
{
    qtest_writel(s, REG_INT_DEST_UPPER, KERNEL_INT_DEST_UPPER);
    qtest_writel(s, REG_INT_DEST_LOWER, KERNEL_INT_DEST_LOWER);
    qtest_writel(s, REG_INT_VECTORS, KERNEL_INT_VECTORS);
    hub_write(s, PI_INT_MODIFY, GE_VECTOR);
    hub_write(s, PI_INT_MODIFY, GENERAL_VECTOR);
}

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

static void guest_fill_word(QTestState *s, uint64_t addr, uint32_t value)
{
    uint8_t bytes[4];

    kona_fence(s);
    stl_be_p(bytes, value);
    qtest_memwrite(s, addr, bytes, sizeof(bytes));
}

/* The driver's pipe-start 0x1f1 for a host physical page. */
static void kona_register_page(QTestState *s, uint64_t page)
{
    kona_command_kicked(s, 0x1f1,
                        (uint32_t[]){ 0x10000000 | (uint32_t)(page >> 12),
                                      0x9000 | (uint32_t)(page & 0xfff),
                                      0x4000 }, 3);
}

/* The X server context's 0x1f2 for a host physical return page. */
static void kona_register_return_page(QTestState *s, uint64_t page)
{
    kona_command_kicked(s, 0x1f2,
                        (uint32_t[]){ 0x10000000 | (uint32_t)(page >> 12),
                                      0x9000 | (uint32_t)(page & 0xfff),
                                      0x4000 }, 3);
}

static void guest_fill(QTestState *s, uint64_t addr, uint8_t byte, size_t len)
{
    g_autofree uint8_t *bytes = g_malloc(len);

    kona_fence(s);
    memset(bytes, byte, len);
    qtest_memwrite(s, addr, bytes, len);
}

/*
 * Port stride: three advancing writes from 0x4000000, then a select of
 * 0x4000004, read the second word. Discriminates an advancing port from a
 * fixed one and a word stride from a byte stride.
 */
static void test_port_stride(void)
{
    static const uint32_t words[] = { 0x11111111, 0x22222222, 0x33333333 };

    kona_reset();
    port_load(qts, ARM_HIGH_BASE, words, ARRAY_SIZE(words));
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE + 4), ==, 0x22222222);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE), ==, 0x11111111);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE + 8), ==, 0x33333333);
    /* The advancing writes moved the address register itself. */
    port_load(qts, ARM_HIGH_BASE + 0x100, words, 2);
    g_assert_cmphex(kona_readl(qts, REG_PORT_ADDR), ==,
                    ARM_HIGH_BASE + 0x108);
}

/*
 * Two reads of +0x8003f0 without a new select return the same word. This
 * checks the model's chosen behaviour, not a hardware fact: whether the
 * data port advances is unknown.
 */
static void test_port_read_does_not_advance(void)
{
    static const uint32_t words[] = { 0xa0a0a0a0, 0xb0b0b0b0 };

    kona_reset();
    port_load(qts, ARM_HIGH_BASE, words, ARRAY_SIZE(words));
    port_select(qts, ARM_HIGH_BASE);
    g_assert_cmphex(kona_readl(qts, REG_PORT_DATA), ==, 0xa0a0a0a0);
    g_assert_cmphex(kona_readl(qts, REG_PORT_DATA), ==, 0xa0a0a0a0);
    g_assert_cmphex(kona_readl(qts, REG_PORT_ADDR), ==, ARM_HIGH_BASE);

    /* A write through the data port does not advance either. */
    qtest_writel(qts, REG_PORT_DATA, 0xc0c0c0c0);
    g_assert_cmphex(kona_readl(qts, REG_PORT_ADDR), ==, ARM_HIGH_BASE);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE), ==, 0xc0c0c0c0);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE + 4), ==, 0xb0b0b0b0);
}

/*
 * The established EEPROM word keeps answering through the same port once
 * the loader's ranges are backed, and a load does not disturb it. A guard
 * rather than a discriminating case: the model before this change also
 * answered it.
 */
static void test_eeprom_word_still_answers(void)
{
    static const uint32_t words[] = { 1, 2, 3, 4 };

    kona_reset();
    g_assert_cmphex(port_peek(qts, EEPROM_CHECKED_ADDR), ==, 2);
    port_load(qts, 0, words, 3);
    port_load(qts, EEPROM_CHECKED_ADDR - 4, words, ARRAY_SIZE(words));
    g_assert_cmphex(port_peek(qts, EEPROM_CHECKED_ADDR), ==, 2);
    g_assert_cmphex(port_peek(qts, EEPROM_CHECKED_ADDR - 4), ==, 0);
    g_assert_cmphex(port_peek(qts, EEPROM_CHECKED_ADDR + 4), ==, 0);
}

/*
 * Reads outside the backed ranges return zero, and a word written just
 * past either range is dropped rather than aliased into it.
 */
static void test_port_unbacked_addresses_read_zero(void)
{
    static const uint32_t word = 0x5a5a5a5a;

    kona_reset();
    port_load(qts, 0x2c, &word, 1);
    port_load(qts, 0x414e630, &word, 1);
    port_load(qts, ARM_HIGH_BASE - 4, &word, 1);
    g_assert_cmphex(port_peek(qts, 0x2c), ==, 0);
    g_assert_cmphex(port_peek(qts, 0x414e630), ==, 0);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE - 4), ==, 0);
    g_assert_cmphex(port_peek(qts, 0), ==, 0);

    port_load(qts, 0x28, &word, 1);
    port_load(qts, 0x414e62c, &word, 1);
    g_assert_cmphex(port_peek(qts, 0x28), ==, word);
    g_assert_cmphex(port_peek(qts, 0x414e62c), ==, word);
}

/* Reset clears the loaded words, the reset hold and the loader registers. */
static void test_reset_clears_load_state(void)
{
    static const uint32_t words[] = { 0x12345678, 0x9abcdef0 };

    kona_reset();
    port_poke(qts, ICU_CONTROL, 1);
    port_load(qts, 0, words, ARRAY_SIZE(words));
    port_load(qts, ARM_HIGH_BASE, words, ARRAY_SIZE(words));
    qtest_writel(qts, REG_LOADER_3B0, 5);
    qtest_writel(qts, REG_LOADER_328, 1);

    kona_reset();
    g_assert_cmphex(kona_readl(qts, REG_PORT_ADDR), ==, 0);
    g_assert_cmphex(port_peek(qts, 0), ==, 0);
    g_assert_cmphex(port_peek(qts, ARM_HIGH_BASE + 4), ==, 0);
    g_assert_cmphex(port_peek(qts, ICU_CONTROL), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_LOADER_3B0), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_LOADER_328), ==, 0);
}

/*
 * The X server process's 0x1f2 0 0x9000 0x4000 and 0x1e9 0 between the
 * driver's pipe start and the teardown leave the stream in step: 0x1e9
 * answers on 0x1f2's page and 0x1f8 0x103 still posts to the page 0x1f1
 * registered.
 */
static void test_process_commands_then_post(void)
{
    kona_reset();
    kona_program_interrupts(qts);
    qtest_writel(qts, REG_MAPRAM(0), 0x20000000 | ((OTHER_PAGE >> 14) << 2));
    guest_fill_word(qts, REASON_PAGE, 0);
    guest_fill_word(qts, OTHER_PAGE, 0);
    kona_register_page(qts, REASON_PAGE);
    kona_command(qts, 0x1f2, (uint32_t[]){ 0, 0x9000, 0x4000 }, 3);
    kona_command(qts, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(guest_word(qts, OTHER_PAGE), ==, 1);
    g_assert_cmphex(guest_word(qts, REASON_PAGE), ==, 0);
    kona_command_kicked(qts, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(qts, REASON_PAGE), ==, 0x103);
    g_assert_cmphex(guest_word(qts, OTHER_PAGE), ==, 1);
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE) & INT_CAUSE_GE, ==,
                    INT_CAUSE_GE);
    g_assert_true(hub_pending(qts, GE_VECTOR));
}

/*
 * The driver's context-swap deactivate, as a run traced it: kick 0x30000,
 * 0x1fc, kick 0x10000, the outgoing context's index, and no closing kick
 * before the driver sleeps.
 */
static void kona_context_deactivate(QTestState *s, uint32_t index)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1fc);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, index);
}

/*
 * The word after 0x1fc is its argument: an index of 1 must not open a
 * textport packet, so a 0x1f8 0x103 sent next still posts 0x103 and the
 * textport's own sync probe still answers afterwards.
 */
static void test_context_deactivate_argument_framed(void)
{
    kona_reset();
    kona_program_interrupts(qts);
    guest_fill_word(qts, REASON_PAGE, 0);
    kona_register_page(qts, REASON_PAGE);

    kona_context_deactivate(qts, 1);
    /* As the driver's handler does: rewrite word 0, clear the cause. */
    guest_fill_word(qts, REASON_PAGE, 0xbad00101);
    qtest_writel(qts, REG_INT_CAUSE, INT_CAUSE_GE);
    kona_command_kicked(qts, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(qts, REASON_PAGE), ==, 0x103);
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE) & INT_CAUSE_GE, ==,
                    INT_CAUSE_GE);
    assert_textport_in_step(qts);
}

/*
 * The driver's pipe start kills the pipe if +0x800238 shows bit 0x100, so
 * the cause must come out of reset without it; and reset forgets the reason
 * page and the interrupt registers, so a post afterwards writes nothing. A
 * guard: the model before this change also read zero here.
 */
static void test_reset_clears_cause_and_reason_page(void)
{
    kona_reset();
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE) &
                    INT_CAUSE_KONASTART_DIES, ==, 0);

    kona_program_interrupts(qts);
    kona_register_page(qts, REASON_PAGE);
    kona_command_kicked(qts, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE), ==, INT_CAUSE_GE);

    kona_reset();
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_INT_VECTORS), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_INT_DEST_UPPER), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_INT_DEST_LOWER), ==, 0);
    guest_fill_word(qts, REASON_PAGE, 0);
    kona_command_kicked(qts, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(qts, REASON_PAGE), ==, 0);
    g_assert_cmphex(kona_readl(qts, REG_INT_CAUSE), ==, 0);
}

/*
 * The interrupt handler's acknowledge write is accepted with no side
 * effect and no log line; a read of it still logs.
 */
static void test_intr_ack_accepted(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_logged(MACHINE_ARGS, "sgi_kona_kernel_command",
                                     "unimp,guest_errors", &log);

    kona_command(s, 0x1e9, (uint32_t[]){ 0 }, 1);
    qtest_writel(s, REG_INTR_ACK, 0xbadc0ffe);
    qtest_writel(s, REG_INTR_ACK, 0);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    kona_command(s, 0x1e9, (uint32_t[]){ 0 }, 1);
    /* Only the write is accepted; a read stays observable. */
    kona_readl(s, REG_INTR_ACK);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "unimplemented read of offset 0x800228"));
    g_assert_null(strstr(found, "unimplemented write of offset 0x800228"));
}

/*
 * The pool descriptors in the 0x1e9 answer, against the limits the
 * kernel's allocator puts on them ("Memory-pool descriptors in the
 * configuration block"): each granule is non-zero and divides 0x400, the
 * library's own display-list block size; each largest
 * alignment is a multiple of the granule and at most 255 granules, since
 * the kernel keeps the quotient in a byte; class 2, which the library's
 * first make-current allocates with key 9, takes that key and is not
 * shared; class 1, the display lists, is shared; and class 3's granule
 * times capacity is the 64 MiB of texture memory the library reads back.
 * A block with zero descriptors fails the first check: the kernel divides
 * by that granule on the class's first allocation.
 */
static void test_config_pool_descriptors(void)
{
    kona_reset();
    guest_fill(qts, RETURN_PAGE, 0x5a, 0x1000);
    guest_fill_word(qts, RETURN_PAGE, 0);
    kona_register_return_page(qts, RETURN_PAGE);
    kona_command(qts, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE), ==, 1);

    for (unsigned c = 0; c < POOL_CLASSES; c++) {
        uint64_t base = RETURN_PAGE + CONFIG_OFFSET + POOL_OFFSET +
                        POOL_STRIDE * c;
        uint32_t word[POOL_WORDS];

        for (unsigned w = 0; w < POOL_WORDS; w++) {
            word[w] = guest_word(qts, base + 4 * w);
        }
        g_assert_cmphex(word[POOL_GRANULE], !=, 0);
        g_assert_cmphex(0x400 % word[POOL_GRANULE], ==, 0);
        g_assert_cmphex(word[POOL_MAX_ALIGN] % word[POOL_GRANULE], ==, 0);
        g_assert_cmpuint(word[POOL_MAX_ALIGN] / word[POOL_GRANULE], <=, 255);
        for (unsigned w = 0; w < POOL_WORDS; w++) {
            g_assert_cmphex(word[w], ==, pool_words[c][w]);
        }
        if (c == 1) {
            g_assert_cmphex(word[POOL_SHARED], ==, 1);
        }
        if (c == 2) {
            g_assert_cmphex(word[POOL_SHARED], ==, 0);
            g_assert_cmpuint(word[POOL_MAX_KEY], >=, 9);
        }
        if (c == 3) {
            g_assert_cmpuint((uint64_t)word[POOL_GRANULE] *
                             word[POOL_CAPACITY], ==, TEXTURE_BYTES);
        }
    }
}

/*
 * No return page, no answer: 0x1e9 before any 0x1f2 writes no guest
 * memory, raises nothing and says so; so does 0x1f2 naming an unmapped
 * device page, which registers nothing.
 */
static void test_no_return_page_no_post(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_logged(MACHINE_ARGS, "sgi_kona_host_write",
                                     "guest_errors", &log);

    guest_fill_word(s, 0, 0xeeeeeeee);
    guest_fill_word(s, 8, 0xeeeeeeee);
    kona_command(s, 0x1e9, (uint32_t[]){ 0 }, 1);
    kona_command(s, 0x1f2, (uint32_t[]){ 0, 0x9000, 0x4000 }, 3);
    kona_command(s, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(guest_word(s, 0), ==, 0xeeeeeeee);
    g_assert_cmphex(guest_word(s, 8), ==, 0xeeeeeeee);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    assert_textport_in_step(s);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_cmpuint(count_occurrences(found, "token 0x1e9 with no return "
                                       "page registered"), ==, 2);
    g_assert_nonnull(strstr(found, "return page at device address 0x0 is not "
                                   "mapped"));
    g_assert_null(strstr(found, "sgi_kona_host_write "));
}

/* Reset forgets the return page: a later 0x1e9 writes nothing. */
static void test_reset_clears_return_page(void)
{
    kona_reset();
    guest_fill_word(qts, RETURN_PAGE, 0);
    kona_register_return_page(qts, RETURN_PAGE);
    kona_command(qts, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE), ==, 1);
    kona_reset();
    guest_fill_word(qts, RETURN_PAGE, 0);
    guest_fill_word(qts, RETURN_PAGE + CONFIG_OFFSET + 0x14, 0x77777777);
    kona_command(qts, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE), ==, 0);
    g_assert_cmphex(guest_word(qts, RETURN_PAGE + CONFIG_OFFSET + 0x14), ==,
                    0x77777777);
}

/*
 * Stores the model cannot place are logged and dropped without
 * disturbing later framing: a slot naming a token with no word count, a
 * store elsewhere in a slot or in the first slot, and a slot store while
 * a command is still open, whose partial command is dropped rather than
 * completed by the next words.
 */
static void test_slot_stores_logged(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_logged(MACHINE_ARGS, "sgi_kona_kernel_command",
                                     "guest_errors,unimp", &log);

    guest_fill(s, RETURN_PAGE, 0x5a, 0x20);
    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
    qtest_writel(s, REG_COMMAND_SLOT(0x100), 0x11111111);
    qtest_writel(s, KONA_REG(0xc12500), 0x22222222);
    qtest_writel(s, KONA_REG(0xc12510), 0x33333333);
    qtest_writel(s, KONA_REG(0xc10004), 0x44444444);
    assert_textport_in_step(s);

    /* 0x128 left one word short, then the flush's slot store. */
    qtest_writel(s, REG_COMMAND_SLOT(0x128), 640);
    qtest_writel(s, REG_COMMAND_DATA, 480);
    qtest_writel(s, REG_COMMAND_SLOT(0x1ff), 0xdeadbeef);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 0);
    qtest_writel(s, REG_COMMAND_SLOT(0x128), 1280);
    qtest_writel(s, REG_COMMAND_DATA, 1024);
    qtest_writel(s, REG_COMMAND_DATA, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 1280);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12), ==, 1024);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 16), ==, 1);
    assert_textport_in_step(s);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "unknown token 0x100 stored at command "
                                   "page offset 0x200c; value 0x11111111 "
                                   "dropped"));
    g_assert_nonnull(strstr(found, "unexpected store of 0x22222222 at "
                                   "command page offset 0x2500; dropped"));
    g_assert_nonnull(strstr(found, "unexpected store of 0x33333333 at "
                                   "command page offset 0x2510; dropped"));
    g_assert_nonnull(strstr(found, "unexpected store of 0x44444444 at "
                                   "command page offset 0x4; dropped"));
    g_assert_nonnull(strstr(found, "token 0x1ff stored at command page "
                                   "offset 0x3fec while token 0x128 still "
                                   "needs 1 words; partial command "
                                   "dropped"));
    g_assert_null(strstr(found, "args 0x280"));
    g_assert_null(strstr(found, "unimplemented write"));
}

/*
 * A command opened by a slot store and still collecting at the migration
 * point completes on the destination.
 */
static void test_migration_mid_slot_command(void)
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-slot-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);

    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    kona_register_return_page(from, RETURN_PAGE);
    guest_fill_word(from, RETURN_PAGE, 0);
    qtest_writel(from, REG_COMMAND_SLOT(0x128), 1280);
    qtest_writel(from, REG_COMMAND_DATA, 1024);

    sgi_migrate_stopped(from, uri);

    qtest_writel(to, REG_COMMAND_DATA, 2);
    g_assert_cmphex(guest_word(to, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(to, RETURN_PAGE + 8), ==, 1280);
    g_assert_cmphex(guest_word(to, RETURN_PAGE + 12), ==, 1024);
    g_assert_cmphex(guest_word(to, RETURN_PAGE + 16), ==, 2);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * The reset pulse at +0x800300 resets the registers the kernel rewrites and
 * keeps the map RAM, which its credit recovery expects, and the rest.
 */
static void test_reset_pulse(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    qtest_writel(s, KONA_REG(0x800220), 0x8000);
    qtest_writel(s, KONA_REG(0x800210), 0x700);
    qtest_writel(s, KONA_REG(0x7c), 0x23);
    qtest_writel(s, REG_MAPRAM(0), 0x20003e80);
    qtest_writel(s, REG_MAPRAM(5), 0x20001234);
    qtest_writel(s, REG_INT_VECTORS, 0x3e2210);
    qtest_writel(s, REG_INT_DEST_LOWER, 0x1800090);
    qtest_writel(s, REG_LOADER_328, 1);
    qtest_writel(s, KONA_REG(0x800308), 1);

    qtest_writel(s, REG_RESET_STROBE, 1);
    g_assert_cmphex(kona_readl(s, REG_RESET_STROBE), ==, 1);
    qtest_writel(s, REG_RESET_STROBE, 0);
    g_assert_cmphex(kona_readl(s, REG_RESET_STROBE), ==, 0);

    g_assert_cmphex(kona_readl(s, KONA_REG(0x800220)), ==, 0);
    g_assert_cmphex(kona_readl(s, KONA_REG(0x800210)), ==, 0);
    g_assert_cmphex(kona_readl(s, KONA_REG(0x7c)), ==, 0);
    /*
     * The map RAM survives: the driver's credit recovery pulses the strobe
     * without running the map RAM initialisation again (kona RE
     * devices/xg/README.md), so the manual page's "clears" is only inferred.
     */
    g_assert_cmphex(kona_readl(s, REG_MAPRAM(0)), ==, 0x20003e80);
    g_assert_cmphex(kona_readl(s, REG_MAPRAM(5)), ==, 0x20001234);
    g_assert_cmphex(kona_readl(s, REG_INT_VECTORS), ==, 0x3e2210);
    g_assert_cmphex(kona_readl(s, REG_INT_DEST_LOWER), ==, 0x1800090);
    g_assert_cmphex(kona_readl(s, REG_LOADER_328), ==, 1);
    g_assert_cmphex(kona_readl(s, KONA_REG(0x800308)), ==, 1);

    /* A write without bit 0 resets nothing. */
    qtest_writel(s, KONA_REG(0x800220), 0x8000);
    qtest_writel(s, REG_RESET_STROBE, 2);
    g_assert_cmphex(kona_readl(s, KONA_REG(0x800220)), ==, 0x8000);
    qtest_quit(s);
}

/* A reason goes to the registered page and is sent once, on the GE vector. */
static void test_reason_posting(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    kona_program_interrupts(s);
    guest_fill_word(s, REASON_PAGE, 0xffffffff);
    guest_fill_word(s, REASON_PAGE + 4, 0x5a5a5a5a);
    kona_register_page(s, REASON_PAGE);
    g_assert_false(hub_pending(s, GE_VECTOR));

    kona_command_kicked(s, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x00000103);
    g_assert_cmphex(guest_word(s, REASON_PAGE + 4), ==, 0x5a5a5a5a);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, INT_CAUSE_GE);
    g_assert_true(hub_pending(s, GE_VECTOR));
    g_assert_false(hub_pending(s, GENERAL_VECTOR));

    /* The handler rewrites word 0 with 0xbad00000 and clears the cause. */
    guest_fill_word(s, REASON_PAGE, 0xbad00103);
    qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_GE);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    g_assert_true(hub_pending(s, GE_VECTOR));

    hub_write(s, PI_INT_MODIFY, GE_VECTOR);
    qtest_writel(s, REG_KICK, 0x10000);
    kona_command(s, 0x1dd, (uint32_t[]){ 0x105 }, 1);
    qtest_writel(s, REG_KICK, 0);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x00000105);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, INT_CAUSE_GE);
    g_assert_true(hub_pending(s, GE_VECTOR));
    qtest_quit(s);
}

/* With no page registered, a reason writes no memory and raises nothing. */
static void test_no_reason_page_no_post(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    kona_program_interrupts(s);
    guest_fill_word(s, REASON_PAGE, 0xffffffff);
    guest_fill_word(s, 0, 0xeeeeeeee);
    kona_command_kicked(s, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0xffffffff);
    g_assert_cmphex(guest_word(s, 0), ==, 0xeeeeeeee);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    g_assert_false(hub_pending(s, GE_VECTOR));
    qtest_quit(s);
}

/* The activity bit is set by a word, sticky across reads, cleared by bit 2. */
static void test_activity_latch(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, 0);
    kona_command(s, 0x1e9, (uint32_t[]){ 0 }, 1);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    qtest_writel(s, REG_ACTIVITY, ACTIVITY_BUS);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, 0);
    qtest_writel(s, REG_ACTIVITY, ACTIVITY_BUS);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, 0);

    port_load(s, ARM_HIGH_BASE, (uint32_t[]){ 1 }, 1);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    qtest_writel(s, REG_ACTIVITY, 8);
    qtest_writel(s, REG_ACTIVITY, 1);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    qtest_writel(s, REG_ACTIVITY, ACTIVITY_BUS);

    port_peek(s, ARM_HIGH_BASE);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, 0);
    qtest_writel(s, REG_DMA_FIFO_PUSH, 0x1eb);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);

    qtest_system_reset(s);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, 0);
    qtest_quit(s);
}

/* The X initialise echoes W H D to the return page, once one is registered. */
static void test_x_initialise_echo(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    guest_fill(s, RETURN_PAGE, 0x5a, 0x40);
    kona_command(s, 0x128, (uint32_t[]){ 1280, 1024, 3 }, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 0x5a5a5a5a);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 0x5a5a5a5a);

    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
    kona_command(s, 0x128, (uint32_t[]){ 1280, 1024, 3 }, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 4), ==, 0x5a5a5a5a);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 1280);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12), ==, 1024);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 16), ==, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 20), ==, 0x5a5a5a5a);
    assert_textport_in_step(s);
    qtest_quit(s);
}

/* W at +0xc1250c, then H and D at +0xc1000c, frame as 0x128. */
static void test_address_decode(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    guest_fill(s, RETURN_PAGE, 0x5a, 0x20);
    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
    qtest_writel(s, KONA_REG(0xc1250c), 1280);
    qtest_writel(s, REG_COMMAND_DATA, 1024);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 0);
    qtest_writel(s, REG_COMMAND_DATA, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 1280);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 12), ==, 1024);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 16), ==, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 20), ==, 0x5a5a5a5a);
    qtest_writel(s, KONA_REG(0xc13fec), 0xdeadbeef);
    g_assert_cmphex(kona_readl(s, REG_ACTIVITY), ==, ACTIVITY_BUS);
    assert_textport_in_step(s);
    qtest_quit(s);
}

/* The video cause rises at every retrace, with or without a request. */
static void test_video_cause_every_frame(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    for (unsigned i = 0; i < 2; i++) {
        qtest_clock_step(s, 100000000);
        g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, INT_CAUSE_VIDEO);
        qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_VIDEO);
        g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);
    }
    qtest_quit(s);
}

/*
 * A privileged 0x1e7 sets the retrace tag to its payload when the pipe
 * performs it, as given, with no cause; a retrace leaves it; a reset clears it.
 */
static void test_retrace_tag_set_by_token(void)
{
    QTestState *s = qtest_init(MACHINE_ARGS);

    g_assert_cmphex(kona_readl(s, REG_RETRACE_TAG), ==, 0);
    kona_command_kicked(s, 0x1e7, (uint32_t[]){ 0x1234 }, 1);
    g_assert_cmphex(kona_readl(s, REG_RETRACE_TAG), ==, 0x1234);
    kona_command_kicked(s, 0x1e7, (uint32_t[]){ 0x10 }, 1);
    g_assert_cmphex(kona_readl(s, REG_RETRACE_TAG), ==, 0x10);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, 0);

    qtest_clock_step(s, 100000000);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE), ==, INT_CAUSE_VIDEO);
    g_assert_cmphex(kona_readl(s, REG_RETRACE_TAG), ==, 0x10);

    qtest_system_reset(s);
    g_assert_cmphex(kona_readl(s, REG_RETRACE_TAG), ==, 0);
    qtest_quit(s);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qts = qtest_init(MACHINE_ARGS);

    qtest_add_func("sn0/origin2000/kona-bringup/reset-pulse", test_reset_pulse);
    qtest_add_func("sn0/origin2000/kona-bringup/port-stride",
                   test_port_stride);
    qtest_add_func("sn0/origin2000/kona-bringup/port-read-does-not-advance",
                   test_port_read_does_not_advance);
    qtest_add_func("sn0/origin2000/kona-bringup/eeprom-word-still-answers",
                   test_eeprom_word_still_answers);
    qtest_add_func("sn0/origin2000/kona-bringup/"
                   "port-unbacked-addresses-read-zero",
                   test_port_unbacked_addresses_read_zero);
    qtest_add_func("sn0/origin2000/kona-bringup/reset-clears-load-state",
                   test_reset_clears_load_state);
    qtest_add_func("sn0/origin2000/kona-bringup/process-commands-then-post",
                   test_process_commands_then_post);
    qtest_add_func("sn0/origin2000/kona-bringup/"
                   "context-deactivate-argument-framed",
                   test_context_deactivate_argument_framed);
    qtest_add_func("sn0/origin2000/kona-bringup/"
                   "reset-clears-cause-and-reason-page",
                   test_reset_clears_cause_and_reason_page);
    qtest_add_func("sn0/origin2000/kona-bringup/intr-ack",
                   test_intr_ack_accepted);
    qtest_add_func("sn0/origin2000/kona-bringup/config-pool-descriptors",
                   test_config_pool_descriptors);
    qtest_add_func("sn0/origin2000/kona-bringup/no-return-page-no-post",
                   test_no_return_page_no_post);
    qtest_add_func("sn0/origin2000/kona-bringup/reset-clears-return-page",
                   test_reset_clears_return_page);
    qtest_add_func("sn0/origin2000/kona-bringup/slot-stores-logged",
                   test_slot_stores_logged);
    qtest_add_func("sn0/origin2000/kona-bringup/migration-mid-slot-command",
                   test_migration_mid_slot_command);

    qtest_add_func("sn0/origin2000/kona-bringup/reason-posting",
                   test_reason_posting);
    qtest_add_func("sn0/origin2000/kona-bringup/no-reason-page-no-post",
                   test_no_reason_page_no_post);
    qtest_add_func("sn0/origin2000/kona-bringup/activity-latch",
                   test_activity_latch);
    qtest_add_func("sn0/origin2000/kona-bringup/x-initialise-echo",
                   test_x_initialise_echo);
    qtest_add_func("sn0/origin2000/kona-bringup/address-decode",
                   test_address_decode);
    qtest_add_func("sn0/origin2000/kona-bringup/video-cause-every-frame",
                   test_video_cause_every_frame);
    qtest_add_func("sn0/origin2000/kona-bringup/retrace-tag-set-by-token",
                   test_retrace_tag_set_by_token);

    ret = g_test_run();
    qtest_quit(qts);
    return ret;
}
