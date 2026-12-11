/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA context swap and GL make-current qtests.
 *
 * Covers the command-page packets a context swap and a GL client's first
 * make-current send: the restore of a context that has run before and the
 * state packets that follow it, and the texture, pixel-state, viewport and
 * scissor commands of the GL client's set-up block. Each case fails on a
 * model without the behaviour for the reason its comment gives.
 *
 * The fixture is sn0-origin2000-kona-bringup-test.c's: KONA as a -device
 * at the empty slot IO4, crossbow0's widget 11, with fabric-hub-widget=9
 * so the board's writes reach node 0's memory.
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

#define REG_INT_CAUSE       KONA_REG(0x800238)
#define REG_MAILBOX         KONA_REG(0x800240)
#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)
#define REG_COMMAND_DATA    KONA_REG(0xc1000c)
#define REG_PORT_ADDR       KONA_REG(0x8003e8)
#define REG_PORT_DATA       KONA_REG(0x8003f0)
/* The slot store that opens token t: offset 0xc + 0x20 * t. */
#define REG_COMMAND_SLOT(t) KONA_REG(0xc1000c + 0x20 * (uint64_t)(t))

#define INT_CAUSE_MAILBOX   0x10
#define INT_CAUSE_VIDEO     0x8
#define INT_CAUSE_GE        0x20

#define REG_RETRACE_TAG     KONA_REG(0x800248)
#define REG_INT_DEST_UPPER  KONA_REG(0x000034)
#define REG_INT_DEST_LOWER  KONA_REG(0x00003c)
#define REG_INT_VECTORS     KONA_REG(0x00005c)

/*
 * The driver's adaptor-reset values in the traced run: the general vector 0x10
 * and the geometry-engine vector 0x11, to node 0's Hub at widget 9.
 */
#define KERNEL_INT_VECTORS    0x3e2210
#define KERNEL_INT_DEST_UPPER 0x98000
#define KERNEL_INT_DEST_LOWER 0x1800090

/*
 * Virtual time from one retrace to just past the next: the model's 60 Hz
 * field is 16.67 ms. Stepping 20 ms from a point between retraces crosses
 * exactly one when the step starts within 13.3 ms after a retrace.
 */
#define RETRACE_STEP_NS     (20 * 1000 * 1000)

#define REG_MAPRAM(i)       KONA_REG(0x100000 + 4 * (uint64_t)(i))

/*
 * Node 0 guest RAM: the reason page, two contexts' return pages and save
 * areas, and a base for more of each. RETURN_PAGE doubles as a process's
 * own return page.
 */
#define REASON_PAGE         UINT64_C(0x300000)
#define RETURN_PAGE         UINT64_C(0x320000)
#define RETURN_A            RETURN_PAGE
#define RETURN_B            UINT64_C(0x330000)
#define SAVE_A              UINT64_C(0x340000)
#define SAVE_B              UINT64_C(0x360000)
#define SAVE_BASE           UINT64_C(0x800000)
#define RETURN_BASE         UINT64_C(0x500000)

/*
 * The device address the driver gives a save area in the traced run,
 * 0x14000 (page word 0x14, offset word 0x9000), translated through map
 * RAM entry 5, which covers 0x14000-0x17fff.
 */
#define SAVE_DEVICE_PAGE    0x14
#define SAVE_DEVICE_ENTRY   5

/* The model's save-area words: its own marker, and the 0x172 token. */
#define SAVE_MARKER         0x4b4f4e41
#define SAVE_TOKEN          0x172

/* The texture table's data words after its slot word. */
#define TEX_TABLE_WORDS     33

#define MACHINE_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4," \
    "fabric-hub-widget=9"

/* The one-node machine is small enough to migrate quickly as it is. */
#define MIGRATION_ARGS MACHINE_ARGS

static QTestState *shared_qts;

static QTestState *shared_kona(void)
{
    if (!shared_qts) {
        shared_qts = qtest_init(MACHINE_ARGS);
    } else {
        qtest_system_reset(shared_qts);
    }
    return shared_qts;
}

/*
 * A fresh instance tracing every sgi_kona event and logging guest errors
 * and unimplemented accesses to its own file. The caller quits it and
 * reads the log with kona_log_read(), which also removes the file.
 */
static QTestState *kona_init_logged_args(const char *args, char **log)
{
    int fd;

    *log = g_strdup_printf("%s/sn0-kona-context-XXXXXX.log",
                           g_get_tmp_dir());
    fd = g_mkstemp(*log);
    g_assert_cmpint(fd, >=, 0);
    close(fd);

    return qtest_initf("%s -trace enable=sgi_kona_* -d guest_errors,unimp"
                       " -D %s", args, *log);
}

static QTestState *kona_init_logged(char **log)
{
    return kona_init_logged_args(MACHINE_ARGS, log);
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

/* The kernel's bracket: kick 0x30000, token, kick 0x10000, words, kick 0. */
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

/* A 0x1f2 or 0x1fd page word and tagged offset word for a physical page. */
static uint32_t physical_page_word(uint64_t addr)
{
    return 0x10000000 | (uint32_t)(addr >> 12);
}

static uint32_t tagged_offset_word(uint64_t addr)
{
    return 0x9000 | (uint32_t)(addr & 0xfff);
}

/* The X server context's 0x1f2 for a host physical return page. */
static void kona_register_return_page(QTestState *s, uint64_t page)
{
    kona_command_kicked(s, 0x1f2,
                        (uint32_t[]){ physical_page_word(page),
                                      tagged_offset_word(page), 0x4000 }, 3);
}

/* The driver's pipe-start 0x1f1 for a host physical reason page. */
static void kona_register_reason_page(QTestState *s, uint64_t page)
{
    kona_command_kicked(s, 0x1f1,
                        (uint32_t[]){ physical_page_word(page),
                                      tagged_offset_word(page), 0x4000 }, 3);
}

/*
 * What the driver's geometry-engine handler does with a reason: read word 0,
 * write it back ORed with 0xbad00000 and clear the cause bit. The board
 * posts a further reason only once word 0 has been rewritten.
 */
static void reason_acknowledge(QTestState *s)
{
    guest_fill_word(s, REASON_PAGE, guest_word(s, REASON_PAGE) | 0xbad00000);
    qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_GE);
}

/*
 * The driver's context swap's first activation of a context: 0x1fd with the
 * save area's page word, tagged offset word and 64 KiB, then 0x1f2 with the
 * return page, each in its own bracket.
 */
static void context_first(QTestState *s, uint32_t save_page,
                          uint32_t save_offset, uint64_t return_page)
{
    kona_command_kicked(s, 0x1fd,
                        (uint32_t[]){ save_page, save_offset, 0x10000 }, 3);
    kona_register_return_page(s, return_page);
}

/* The same with a physical save area. */
static void context_first_physical(QTestState *s, uint64_t save,
                                   uint64_t return_page)
{
    context_first(s, physical_page_word(save), tagged_offset_word(save),
                  return_page);
}

/*
 * The driver's context-swap deactivate of the outgoing context: 0x1fc and
 * its index, with no closing kick, as the driver sleeps there.
 */
static void context_deactivate(QTestState *s, uint32_t index)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1fc);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, index);
}

/*
 * A restore as the driver's context swap and context activation send it,
 * with a context that registered no pool: 0x1f9 with word 0 of the save
 * area at host address `save`, the save area's page word and tagged offset
 * word and the sentinel; 0x1ed 0 0x9000 0; and the last packet, whose token
 * is word 2 of the save area and whose one word is 0.
 */
static void context_restore(QTestState *s, uint64_t save, uint32_t save_page,
                            uint32_t save_offset)
{
    kona_command_kicked(s, 0x1f9,
                        (uint32_t[]){ guest_word(s, save), save_page,
                                      save_offset, 0xedededed }, 4);
    kona_command_kicked(s, 0x1ed, (uint32_t[]){ 0, 0x9000, 0 }, 3);
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, guest_word(s, save + 8));
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, 0);
    qtest_writel(s, REG_KICK, 0);
}

static void context_restore_physical(QTestState *s, uint64_t save)
{
    context_restore(s, save, physical_page_word(save),
                    tagged_offset_word(save));
}

/* The X initialise, whose echo of its three words lands on the page. */
static void x_initialise(QTestState *s, uint32_t width)
{
    kona_command(s, 0x128, (uint32_t[]){ width, 1024, 3 }, 3);
}

/*
 * Table words that would each misframe the stream if taken as fresh
 * words: the sync probe 1 9 0, a reason post 0x1f8 0x103, the context
 * deactivate 0x1fc, the X initialise 0x128, and the stale word the traced
 * run's slot 2 ended with.
 */
static void tex_table_words(uint32_t *words, uint32_t seed)
{
    static const uint32_t hostile[] = {
        1, 9, 0, 0x1f8, 0x103, 0x1fc, 1, 0x128, 0x17e, 1, 9, 0,
    };

    for (unsigned i = 0; i < TEX_TABLE_WORDS; i++) {
        words[i] = i < ARRAY_SIZE(hostile) ? hostile[i] : seed + i;
    }
    words[TEX_TABLE_WORDS - 1] = 0xf84848f8;
}

/*
 * The GL scissor and the textport's graphics info share 0xc. A bare 0xc
 * with four words is the scissor and queues no mailbox reply; 0xc after
 * the sync word 1 is still the graphics info, whose five-word reply ends
 * with the screen size.
 */
static void test_scissor_beside_graphics_info(void)
{
    static const uint32_t info[] = { 0, 0, 0, 1280, 1024 };
    QTestState *s = shared_kona();

    kona_command(s, 0xc, (uint32_t[]){ 1, 9, 0, 1 }, 4);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==, 0);
    kona_command(s, 1, (uint32_t[]){ 0xc, 0 }, 2);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    for (size_t i = 0; i < ARRAY_SIZE(info); i++) {
        g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX,
                        ==, INT_CAUSE_MAILBOX);
        g_assert_cmphex(kona_readl(s, REG_MAILBOX), ==, info[i]);
        qtest_writel(s, REG_MAILBOX, 0);
        qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_MAILBOX);
    }
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==, 0);
    assert_textport_in_step(s);
}

/*
 * A slot store arriving while a texture table still takes its data ends
 * the table, says how many words it lacked, and opens its own command:
 * here the X initialise, whose echo lands on the return page.
 */
static void test_tex_table_cut_by_slot_store(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_logged(&log);

    guest_fill_word(s, RETURN_PAGE, 0);
    kona_register_return_page(s, RETURN_PAGE);
    kona_command(s, 0x17e, (uint32_t[]){ 2, 0x11, 0x22, 0x33, 0x44, 0x55 },
                 6);
    qtest_writel(s, REG_COMMAND_SLOT(0x128), 1280);
    qtest_writel(s, REG_COMMAND_DATA, 1024);
    qtest_writel(s, REG_COMMAND_DATA, 3);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    g_assert_cmphex(guest_word(s, RETURN_PAGE + 8), ==, 1280);
    assert_textport_in_step(s);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "while token 0x17e still needs 28 words;"
                                   " partial command dropped"));
    g_assert_null(strstr(found, "token 0x17e argc 34 consumed"));
}

/*
 * A texture table caught mid-data by a migration finishes on the
 * destination: the words still to come, which start with the sync probe
 * 1 9 0, are consumed there, and the textport answers its own sync probe
 * after them. A destination that lost the open table would answer the
 * first probe on the mailbox.
 */
static void test_migration_mid_tex_table(void)
{
    uint32_t words[TEX_TABLE_WORDS];
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-context-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);

    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    tex_table_words(words, 0x70000000);
    words[10] = 1;
    words[11] = 9;
    words[12] = 0;
    qtest_writel(from, REG_COMMAND, 0x17e);
    qtest_writel(from, REG_COMMAND, 0);
    for (unsigned i = 0; i < 10; i++) {
        qtest_writel(from, REG_COMMAND, words[i]);
    }

    sgi_migrate_stopped(from, uri);

    for (unsigned i = 10; i < TEX_TABLE_WORDS; i++) {
        qtest_writel(to, REG_COMMAND, words[i]);
    }
    g_assert_cmphex(kona_readl(to, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==, 0);
    assert_textport_in_step(to);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * A kernel command is still the kernel's: one the forced bracket cuts
 * short is dropped and logged as before, and the kernel's next packet
 * frames whole. Here a reason-page registration, 0x1f1 and three words,
 * loses its last two.
 */
static void test_privileged_command_cut_by_force(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    QTestState *s = kona_init_logged(&log);

    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1f1);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, physical_page_word(REASON_PAGE));
    guest_fill_word(s, REASON_PAGE, 0);
    kona_register_reason_page(s, REASON_PAGE);
    context_first_physical(s, SAVE_A, RETURN_A);
    context_deactivate(s, 1);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x101);
    qtest_quit(s);

    found = kona_log_read(log);
    g_assert_cmpuint(count_occurrences(found, "forced store ends kernel"
                                              " command 0x1f1 "), ==, 1);
    g_assert_null(strstr(found, "sgi_kona_bracket_suspend "));
}

/*
 * A saved command migrates with its context: A's line-distance query 0xee
 * is cut before its one word, B's command saves it, and the machine
 * migrates. On the destination A is restored and its word arrives; the
 * query is answered on A's return page. A destination that lost the
 * saved command takes the word as nothing and never answers.
 */
static void test_migration_of_saved_command(void)
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-context-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    guest_fill_word(from, REASON_PAGE, 0);
    guest_fill_word(from, RETURN_A, 0);
    kona_register_reason_page(from, REASON_PAGE);
    context_first_physical(from, SAVE_A, RETURN_A);
    qtest_writel(from, REG_KICK, 0);
    qtest_writel(from, REG_COMMAND, 0xee);
    context_deactivate(from, 1);
    context_first_physical(from, SAVE_B, RETURN_B);
    qtest_writel(from, REG_KICK, 0);
    kona_command(from, 0x177, (uint32_t[]){ 0x77000000 }, 1);
    context_deactivate(from, 2);

    sgi_migrate_stopped(from, uri);

    context_restore_physical(to, SAVE_A);
    g_assert_cmphex(guest_word(to, RETURN_A), ==, 0);
    qtest_writel(to, REG_COMMAND, 0);
    g_assert_cmphex(guest_word(to, RETURN_A), !=, 0);
    assert_textport_in_step(to);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * An EEPROM write (0x1ec 1 0 offset 2 and two words) context A leaves one
 * word short when the kernel switches it out stays A's. Context B's own
 * EEPROM check frames and answers on B's page meanwhile. The saved
 * operation crosses migration, and A's last word on the destination
 * finishes it: status 1 on A's page and both words in the flash, which
 * the indirect port reads at internal 0x800000 plus the flash offset.
 */
static void test_migration_of_saved_flash_op(void)
{
    g_autofree char *tmpfs = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-context-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    guest_fill_word(from, REASON_PAGE, 0);
    guest_fill_word(from, RETURN_A, 0);
    guest_fill_word(from, RETURN_B, 0);
    kona_register_reason_page(from, REASON_PAGE);
    context_first_physical(from, SAVE_A, RETURN_A);
    qtest_writel(from, REG_KICK, 0);
    kona_command(from, 0x1ec,
                 (uint32_t[]){ 1, 0, 0x200, 2, 0x5a5a1111 }, 5);
    context_deactivate(from, 1);
    context_first_physical(from, SAVE_B, RETURN_B);
    qtest_writel(from, REG_KICK, 0);
    kona_command(from, 0x1ec, (uint32_t[]){ 4, 0 }, 2);
    g_assert_cmphex(guest_word(from, RETURN_B), ==, 1);
    g_assert_cmphex(guest_word(from, RETURN_B + 8), ==, 1);
    g_assert_cmphex(guest_word(from, RETURN_A), ==, 0);
    context_deactivate(from, 2);

    sgi_migrate_stopped(from, uri);

    context_restore_physical(to, SAVE_A);
    g_assert_cmphex(guest_word(to, RETURN_A), ==, 0);
    qtest_writel(to, REG_COMMAND, 0x5a5a2222);
    g_assert_cmphex(guest_word(to, RETURN_A), ==, 1);
    g_assert_cmphex(guest_word(to, RETURN_A + 4), ==, 1);
    g_assert_cmphex(guest_word(to, RETURN_A + 8), ==, 1);
    qtest_writel(to, REG_PORT_ADDR, 0x800200);
    g_assert_cmphex(kona_readl(to, REG_PORT_DATA), ==, 0x5a5a1111);
    qtest_writel(to, REG_PORT_ADDR, 0x800204);
    g_assert_cmphex(kona_readl(to, REG_PORT_DATA), ==, 0x5a5a2222);
    assert_textport_in_step(to);

    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/*
 * A restore naming a save area no 0x1fd set up, here after a reset
 * forgot context A, leaves the pipe with no return page: the X initialise
 * echo lands nowhere, neither on A's old page nor on the page a process's
 * own 0x1f2 registered before, and both are logged. A restore carrying a
 * word 0 the model did not leave is logged as well.
 */
static void test_restore_unknown_context(void)
{
    g_autofree char *log = NULL;
    g_autofree char *found = NULL;
    g_autofree char *unknown = NULL;
    QTestState *s = kona_init_logged(&log);

    context_first_physical(s, SAVE_A, RETURN_A);
    qtest_system_reset(s);
    guest_fill_word(s, RETURN_A, 0);
    guest_fill_word(s, RETURN_B, 0);
    kona_register_return_page(s, RETURN_B);
    kona_command_kicked(s, 0x1f9,
                        (uint32_t[]){ 0x31302e39, physical_page_word(SAVE_A),
                                      tagged_offset_word(SAVE_A),
                                      0xedededed }, 4);
    x_initialise(s, 1280);
    g_assert_cmphex(guest_word(s, RETURN_A), ==, 0);
    g_assert_cmphex(guest_word(s, RETURN_B), ==, 0);
    assert_textport_in_step(s);
    qtest_quit(s);

    found = kona_log_read(log);
    unknown = g_strdup_printf("context restore names save area 0x%" PRIx64
                              ", which no 0x1fd set up; no return page",
                              (uint64_t)physical_page_word(SAVE_A) << 12);
    g_assert_nonnull(strstr(found, unknown));
    g_assert_nonnull(strstr(found, "context restore carries save-area word"
                                   " 0x31302e39, not the 0x4b4f4e41 the"
                                   " model leaves"));
    g_assert_nonnull(strstr(found, "token 0x128 with no return page"
                                   " registered"));
}

static void test_migration_pending_page(void)
{
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-context-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    QTestState *from = qtest_init(MIGRATION_ARGS);
    QTestState *to = qtest_initf(MIGRATION_ARGS " -incoming %s", uri);

    kona_command_kicked(from, 0x1fd,
        (uint32_t[]){ physical_page_word(SAVE_A), 0x9000, 0x10000 }, 3);
    sgi_migrate_stopped(from, uri);
    kona_command(to, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    g_assert_cmphex(guest_word(to, RETURN_A), ==, 0);
    kona_register_return_page(to, RETURN_A);
    kona_command(to, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    g_assert_cmphex(guest_word(to, RETURN_A), ==, 1);
    g_assert_cmphex(guest_word(to, RETURN_A + 8), ==, 0);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

static void test_context_reinitialization(void)
{
    QTestState *s = shared_kona();

    guest_fill_word(s, RETURN_B, 0);
    context_first_physical(s, SAVE_A, RETURN_A);
    kona_command(s, 0xe3, (uint32_t[]){ 3, 5, 7, 11 }, 4);
    kona_command(s, 0xc9, (uint32_t[]){ 0x800 }, 1);
    guest_fill_word(s, RETURN_A, 0);
    kona_command_kicked(s, 0x1fd,
        (uint32_t[]){ physical_page_word(SAVE_A), 0x9000, 0x10000 }, 3);
    kona_command(s, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    g_assert_cmphex(guest_word(s, RETURN_A), ==, 0);
    g_assert_cmphex(guest_word(s, RETURN_B), ==, 0);
    kona_register_return_page(s, RETURN_B);
    kona_command(s, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    g_assert_cmphex(guest_word(s, RETURN_B), ==, 1);
    for (unsigned i = 0; i < 4; i++) {
        g_assert_cmphex(guest_word(s, RETURN_B + 8 + 4 * i), ==, 0);
    }
    kona_command(s, 0x4c, (uint32_t[]){ 0xbb0 }, 1);
    g_assert_cmphex(guest_word(s, RETURN_B + 8), ==, 0);
    kona_command(s, 0xe3, (uint32_t[]){ 101, 103, 107, 109 }, 4);
    context_deactivate(s, 1);
    context_restore_physical(s, SAVE_A);
    kona_command(s, 0x4c, (uint32_t[]){ 0xba2 }, 1);
    g_assert_cmphex(guest_word(s, RETURN_B + 8), ==, 101);
    g_assert_cmphex(guest_word(s, RETURN_B + 12), ==, 103);
    g_assert_cmphex(guest_word(s, RETURN_A), ==, 0);
}

/*
 * The saved-input subsection's first entry and its transient entry, as
 * vmstate_sgi_kona_saved_one lays an entry out: valid; the textport and
 * GL framers (framing, selector, expected and held counts, 32 words);
 * the sync, video, colour map, gamma, cursor and texture-table fields;
 * the list invocation's token, need, have and 16 words; the stipple
 * store; the kernel framer's user command; the textport bitmap's state,
 * six header words, five counts and payload, none while no bitmap is open.
 */
#define SAVED_ENTRY_BYTES   1812
#define SAVED_GL_PORT       142
#define SAVED_CALLS_TOKEN   1531
#define SAVED_KERNEL_PORT   1623
#define SAVED_BITMAP        1764
#define SAVED_TRANSIENT     64

/*
 * With two contexts, the swap sequence from the traced run: A's first
 * activation and page, deactivate, B's, deactivate, A restored by 0x1f9
 * alone. The GL client's 0xee then lands its 32 words and word 0 on A's
 * page, and B's page is untouched.
 */
static void test_line_distance_on_current_context(void)
{
    uint8_t words[0x80];
    QTestState *s = shared_kona();

    for (unsigned i = 0; i < 0x100; i += 4) {
        guest_fill_word(s, RETURN_A + i, 0x5a5a5a5a);
        guest_fill_word(s, RETURN_B + i, 0x5a5a5a5a);
    }
    guest_fill_word(s, RETURN_A, 0);
    guest_fill_word(s, RETURN_B, 0);
    kona_register_reason_page(s, REASON_PAGE);
    context_first_physical(s, SAVE_A, RETURN_A);
    context_deactivate(s, 1);
    context_first_physical(s, SAVE_B, RETURN_B);
    context_deactivate(s, 2);
    context_restore_physical(s, SAVE_A);
    kona_command(s, 0xee, (uint32_t[]){ 0 }, 1);

    g_assert_cmphex(guest_word(s, RETURN_A), !=, 0);
    kona_memread(s, RETURN_A + 8, words, sizeof(words));
    g_assert_cmphex(ldl_be_p(words + 4), ==, 8192);
    g_assert_cmphex(ldl_be_p(words + 8), ==, 0);
    g_assert_cmphex(guest_word(s, RETURN_B), ==, 0);
    g_assert_cmphex(guest_word(s, RETURN_B + 8), ==, 0x5a5a5a5a);
}

/*
 * The kernel's pipe-memory swaps. A swap-out, 0x1e3, names a texture
 * region (class 3, offset, size in granules, granule bytes, copies) and a
 * host buffer by device address, and waits for reason 0x102 on the reason
 * page; a swap-in, 0x1e2, reads the buffer back by DMA or carries it
 * inline after 0xffffffff, and completes with mailbox 0x102; a suspend,
 * 0x1df 0x104, is answered on the reason page with 0x104 and a count.
 */
#define SWAP_BUFFER         UINT64_C(0x600000)
#define SWAP_DEVICE_ENTRY   8
#define SWAP_DEVICE         ((uint64_t)SWAP_DEVICE_ENTRY * 0x4000)
#define SWAP_GRANULES       2
#define SWAP_BYTES          (SWAP_GRANULES * 0x400)

static void swap_setup(QTestState *s)
{
    for (unsigned i = 0; i < SWAP_BYTES / 4 + 4; i++) {
        guest_fill_word(s, SWAP_BUFFER + 4 * i, 0xa5a5a5a5);
    }
    guest_fill_word(s, REASON_PAGE, 0);
    kona_register_reason_page(s, REASON_PAGE);
    qtest_writel(s, REG_MAPRAM(SWAP_DEVICE_ENTRY),
                 0x20000000 | (uint32_t)(SWAP_BUFFER >> 12));
}

static void swap_out(QTestState *s, uint32_t offset)
{
    kona_command_kicked(s, 0x1e3,
                        (uint32_t[]){ 3, offset, SWAP_GRANULES, 0x400, 1,
                                      SWAP_DEVICE >> 12, 0x9000, 0x102 }, 8);
}

static void test_swap_out_completes(void)
{
    QTestState *s = shared_kona();

    swap_setup(s);
    swap_out(s, 0x740);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x102);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_GE, ==,
                    INT_CAUSE_GE);
    /* The whole region's bytes are written; the buffer past it is not. */
    for (unsigned i = 0; i < SWAP_BYTES / 4; i++) {
        g_assert_cmphex(guest_word(s, SWAP_BUFFER + 4 * i), ==, 0);
    }
    g_assert_cmphex(guest_word(s, SWAP_BUFFER + SWAP_BYTES), ==, 0xa5a5a5a5);
    assert_textport_in_step(s);
}

/* Without a mapped buffer the swap-out writes nothing and posts nothing. */
static void test_swap_out_unmapped_refused(void)
{
    g_autofree char *log = NULL, *found = NULL;
    QTestState *s = kona_init_logged(&log);

    swap_setup(s);
    qtest_writel(s, REG_MAPRAM(SWAP_DEVICE_ENTRY), 0);
    swap_out(s, 0);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0);
    g_assert_cmphex(guest_word(s, SWAP_BUFFER), ==, 0xa5a5a5a5);
    assert_textport_in_step(s);
    qtest_quit(s);
    found = kona_log_read(log);
    g_assert_nonnull(strstr(found, "swap-out of class 3"));
}

/*
 * Each swap-out is completed by its own 0x102, and one reason must not
 * overwrite another the driver has not read: a second swap-out and a
 * mop-up reason wait until the driver has rewritten word 0.
 */
static void test_reasons_wait_their_turn(void)
{
    QTestState *s = shared_kona();

    swap_setup(s);
    swap_out(s, 0);
    swap_out(s, 2);
    kona_command_kicked(s, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x102);
    reason_acknowledge(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x102);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_GE, ==,
                    INT_CAUSE_GE);
    reason_acknowledge(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x103);
    reason_acknowledge(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0xbad00103);
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_GE, ==, 0);
}

static void swap_in_header(QTestState *s)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1e2);
    qtest_writel(s, REG_KICK, 0x10000);
    for (unsigned i = 0; i < 6; i++) {
        static const uint32_t words[6] = {
            3, 0x740, SWAP_GRANULES, 0x400, 1, SWAP_DEVICE >> 12,
        };

        qtest_writel(s, REG_COMMAND, words[i]);
    }
}

static void assert_swap_in_completed(QTestState *s)
{
    g_assert_cmphex(kona_readl(s, REG_INT_CAUSE) & INT_CAUSE_MAILBOX, ==,
                    INT_CAUSE_MAILBOX);
    g_assert_cmphex(kona_readl(s, REG_MAILBOX), ==, 0x102);
    qtest_writel(s, REG_INT_CAUSE, INT_CAUSE_MAILBOX);
}

/* The DMA form: the tagged offset, then 0x102. */
static void test_swap_in_dma(void)
{
    QTestState *s = shared_kona();

    swap_setup(s);
    swap_in_header(s);
    qtest_writel(s, REG_COMMAND, 0x9000);
    qtest_writel(s, REG_COMMAND, 0x102);
    qtest_writel(s, REG_KICK, 0);
    assert_swap_in_completed(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0);
    assert_textport_in_step(s);
}

/*
 * The inline form: its data words are the buffer's, whatever they hold;
 * tokens among them open nothing.
 */
static void test_swap_in_inline(void)
{
    QTestState *s = shared_kona();

    swap_setup(s);
    swap_in_header(s);
    qtest_writel(s, REG_COMMAND, 0xffffffff);
    for (unsigned i = 0; i < SWAP_BYTES / 4; i++) {
        qtest_writel(s, REG_COMMAND, i & 1 ? 0x103 : 0x1f8);
    }
    qtest_writel(s, REG_COMMAND, 0x102);
    qtest_writel(s, REG_KICK, 0);
    assert_swap_in_completed(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0);
    assert_textport_in_step(s);
}

/* A suspend is answered with 0x104 and a count of 0 words. */
static void test_suspend_replies(void)
{
    QTestState *s = shared_kona();

    swap_setup(s);
    guest_fill_word(s, REASON_PAGE + 4, 0xa5a5a5a5);
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1df);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, 0x104);
    qtest_writel(s, REG_COMMAND, 0x1e3);
    qtest_writel(s, REG_KICK, 0x10000);
    for (unsigned i = 0; i < 8; i++) {
        static const uint32_t words[8] = {
            3, 0, SWAP_GRANULES, 0x400, 1, SWAP_DEVICE >> 12, 0x9000, 0x102,
        };

        qtest_writel(s, REG_COMMAND, words[i]);
    }
    qtest_writel(s, REG_KICK, 0);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x104);
    g_assert_cmphex(guest_word(s, REASON_PAGE + 4), ==, 0);
    reason_acknowledge(s);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x102);
}

/* A swap-in part-way through its inline words, and a waiting reason. */
static void test_swap_migration(void)
{
    g_autofree char *tmpfs = NULL, *uri = NULL, *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-swap-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);

    swap_setup(from);
    swap_out(from, 0);
    kona_command_kicked(from, 0x1f8, (uint32_t[]){ 0x103 }, 1);
    swap_in_header(from);
    qtest_writel(from, REG_COMMAND, 0xffffffff);
    for (unsigned i = 0; i < SWAP_BYTES / 8; i++) {
        qtest_writel(from, REG_COMMAND, 0x1f8);
    }
    sgi_migrate_stopped(from, uri);
    for (unsigned i = SWAP_BYTES / 8; i < SWAP_BYTES / 4; i++) {
        qtest_writel(to, REG_COMMAND, 0x1f8);
    }
    qtest_writel(to, REG_COMMAND, 0x102);
    qtest_writel(to, REG_KICK, 0);
    assert_swap_in_completed(to);
    g_assert_cmphex(guest_word(to, REASON_PAGE), ==, 0x102);
    reason_acknowledge(to);
    g_assert_cmphex(guest_word(to, REASON_PAGE), ==, 0x103);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/* A buffer swap latched with nothing queued is saved with the engine. */
static void test_swap_latched_migration(void)
{
    g_autofree char *tmpfs = NULL, *uri = NULL, *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;

    tmpfs = g_dir_make_tmp("sn0-kona-swap-latched-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);
    from = qtest_init(MIGRATION_ARGS);
    dest_args = g_strdup_printf(MIGRATION_ARGS " -incoming %s", uri);
    to = qtest_init(dest_args);
    qtest_writel(from, REG_COMMAND_SLOT(0x1e6), 0x3c0001);
    qtest_writel(from, REG_COMMAND, 13);
    qtest_writel(from, REG_COMMAND, 1);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(tmpfs);
}

/* A deactivate writes words 0 and 2 of the save area, then posts 0x101. */
static void test_deactivate_writes_save_area(void)
{
    QTestState *s = shared_kona();

    for (unsigned i = 0; i < 4; i++) {
        guest_fill_word(s, SAVE_A + 4 * i, 0xa5a5a5a5);
    }
    guest_fill_word(s, REASON_PAGE, 0);
    kona_register_reason_page(s, REASON_PAGE);
    context_first_physical(s, SAVE_A, RETURN_A);
    g_assert_cmphex(guest_word(s, SAVE_A), ==, 0xa5a5a5a5);
    context_deactivate(s, 1);
    g_assert_cmphex(guest_word(s, SAVE_A), !=, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_A + 4), ==, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_A + 8), !=, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_A + 12), ==, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x101);
}

/* The same through the map RAM; with no context it posts and writes nothing. */
static void test_deactivate_writes_mapped_save_area(void)
{
    QTestState *s = shared_kona();

    for (unsigned i = 0; i < 8; i++) {
        guest_fill_word(s, SAVE_B + 4 * i, 0xa5a5a5a5);
    }
    guest_fill_word(s, REASON_PAGE, 0);
    kona_register_reason_page(s, REASON_PAGE);
    qtest_writel(s, REG_MAPRAM(SAVE_DEVICE_ENTRY),
                 0x20000000 | (uint32_t)(SAVE_B >> 12));
    context_first(s, SAVE_DEVICE_PAGE, 0x9010, RETURN_A);
    context_deactivate(s, 2);
    g_assert_cmphex(guest_word(s, SAVE_B), ==, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_B + 0x10), !=, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_B + 0x14), ==, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, SAVE_B + 0x18), !=, 0xa5a5a5a5);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x101);

    guest_fill_word(s, SAVE_B + 0x10, 0);
    guest_fill_word(s, REASON_PAGE, 0);
    context_deactivate(s, 2);
    g_assert_cmphex(guest_word(s, SAVE_B + 0x10), ==, 0);
    g_assert_cmphex(guest_word(s, REASON_PAGE), ==, 0x101);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sn0/origin2000/kona-context/"
                   "scissor-beside-graphics-info",
                   test_scissor_beside_graphics_info);
    qtest_add_func("sn0/origin2000/kona-context/tex-table-cut-by-slot-store",
                   test_tex_table_cut_by_slot_store);
    qtest_add_func("sn0/origin2000/kona-context/migration-mid-tex-table",
                   test_migration_mid_tex_table);
    qtest_add_func("sn0/origin2000/kona-context/restore-unknown-context",
                   test_restore_unknown_context);
    qtest_add_func("sn0/origin2000/kona-context/migration-pending-page",
                   test_migration_pending_page);
    qtest_add_func("sn0/origin2000/kona-context/context-reinitialization",
                   test_context_reinitialization);
    qtest_add_func("sn0/origin2000/kona-context/"
                   "line-distance-on-current-context",
                   test_line_distance_on_current_context);

    qtest_add_func("sn0/origin2000/kona-context/migration-of-saved-command",
                   test_migration_of_saved_command);
    qtest_add_func("sn0/origin2000/kona-context/migration-of-saved-flash-op",
                   test_migration_of_saved_flash_op);
    qtest_add_func("sn0/origin2000/kona-context/"
                   "privileged-command-cut-by-force",
                   test_privileged_command_cut_by_force);
    qtest_add_func("sn0/origin2000/kona-context/swap/out-completes",
                   test_swap_out_completes);
    qtest_add_func("sn0/origin2000/kona-context/swap/out-unmapped-refused",
                   test_swap_out_unmapped_refused);
    qtest_add_func("sn0/origin2000/kona-context/swap/reasons-wait-their-turn",
                   test_reasons_wait_their_turn);
    qtest_add_func("sn0/origin2000/kona-context/swap/in-dma",
                   test_swap_in_dma);
    qtest_add_func("sn0/origin2000/kona-context/swap/in-inline",
                   test_swap_in_inline);
    qtest_add_func("sn0/origin2000/kona-context/swap/suspend-replies",
                   test_suspend_replies);
    qtest_add_func("sn0/origin2000/kona-context/swap/migration",
                   test_swap_migration);
    qtest_add_func("sn0/origin2000/kona-context/deactivate-writes-save-area",
                   test_deactivate_writes_save_area);
    qtest_add_func("sn0/origin2000/kona-context/"
                   "deactivate-writes-mapped-save-area",
                   test_deactivate_writes_mapped_save_area);
    qtest_add_func("sn0/origin2000/kona-context/swap/latched-migration",
                   test_swap_latched_migration);
    int ret = g_test_run();
    if (shared_qts) {
        qtest_quit(shared_qts);
    }
    return ret;
}
