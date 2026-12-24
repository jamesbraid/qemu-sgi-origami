/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI KONA qtests for the DG5-2's TVO option board; see vbob-hd-options.rst. */

#include "sn0-origin2000-kona-video.h"
#include "qemu/bswap.h"
#include "sgi-migrate.h"

#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)
#define RETURN_PAGE         UINT64_C(0x320000)

#define REQ_WRITE_BUS_WORD  0x01
#define REQ_READ_BUS_WORD   0x02
#define REQ_BOARD_CONFIG    0x12
#define REQ_DATA_FORMAT     0x58

#define OPTION_MASK_TVO     0x40
#define TVO_QOM_PATH        KONA_QOM_PATH "/tvo"
#define VBOB_QOM_PATH       TVO_QOM_PATH "/vbob"

#define SERIAL_DATA         0xa000
#define SERIAL_CONTROL      0xa001
#define OPTION_MODE         0x8400
#define PIXEL_MUX           0x6300

/* An Onyx 350's pipe is an InfiniteReality4, which an Onyx2 does not have. */
#define TVO_ARGS(product, extra) \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[],\"product\":\"" product "\"," \
    "\"display\":\"dg5-2-tvo\"" extra "}'"
#define PIPE_TVO TVO_ARGS("ir3", "")

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

/* The X server context's 0x1f2 for a host physical return page. */
static void register_return_page(QTestState *s, uint64_t page)
{
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1f2);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND, 0x10000000 | (uint32_t)(page >> 12));
    qtest_writel(s, REG_COMMAND, 0x9000 | (uint32_t)(page & 0xfff));
    qtest_writel(s, REG_COMMAND, 0x4000);
    qtest_writel(s, REG_KICK, 0);
}

static void reply_prepare(QTestState *s)
{
    static const uint8_t zero[4];
    g_autofree uint8_t *fill = g_malloc(0x80);

    kona_fence(s);
    memset(fill, 0x5a, 0x80);
    qtest_memwrite(s, RETURN_PAGE, fill, 0x80);
    qtest_memwrite(s, RETURN_PAGE, zero, sizeof(zero));
}

static uint32_t reply_word(QTestState *s, unsigned i)
{
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    return guest_word(s, RETURN_PAGE + 12 + 4 * i);
}

/* Display-bus word addr, as the diagnostic's read request answers it. */
static uint32_t bus_read(QTestState *s, uint32_t addr)
{
    reply_prepare(s);
    video_send(s, REQ_READ_BUS_WORD, &addr, 1);
    g_assert_cmpuint(guest_word(s, RETURN_PAGE + 8), ==, 1);
    return reply_word(s, 0);
}

static void bus_write(QTestState *s, uint32_t addr, uint32_t value)
{
    video_send(s, REQ_WRITE_BUS_WORD, (uint32_t[]){ addr, value }, 2);
}

static uint64_t qom_uint(QTestState *s, const char *path, const char *prop)
{
    QDict *r;
    uint64_t v;

    /* The worker runs the stores after they return; wait for it. */
    kona_fence(s);
    r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                  "{'path': %s, 'property': %s}}", path, prop);
    v = qdict_get_int(r, "return");

    qobject_unref(r);
    return v;
}

static char *qom_str(QTestState *s, const char *path, const char *prop)
{
    QDict *r;
    char *v;

    kona_fence(s);
    r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                  "{'path': %s, 'property': %s}}", path, prop);
    v = g_strdup(qdict_get_str(r, "return"));

    qobject_unref(r);
    return v;
}

/*
 * The firmware's controller reset: a control value picks the register the data
 * word reaches, and the own address must read back 0x50 after the clock store.
 */
static void serial_reset(QTestState *s)
{
    bus_write(s, SERIAL_CONTROL, 0x80);
    bus_write(s, SERIAL_DATA, 0x50);
    bus_write(s, SERIAL_CONTROL, 0xa0);
    bus_write(s, SERIAL_DATA, 0x1c);
    bus_write(s, SERIAL_CONTROL, 0x80);
    g_assert_cmphex(bus_read(s, SERIAL_DATA) & 0xff, ==, 0x50);
    bus_write(s, SERIAL_CONTROL, 0xa0);
    g_assert_cmphex(bus_read(s, SERIAL_DATA) & 0xff, ==, 0x1c);
    bus_write(s, SERIAL_CONTROL, 0x80);
    bus_write(s, SERIAL_DATA, 0x50);
    bus_write(s, SERIAL_CONTROL, 0xc0);
}

/* A start to the address byte; the status says whether it was taken. */
static void serial_start(QTestState *s, uint8_t address)
{
    bus_write(s, SERIAL_CONTROL, 0xc1);
    bus_write(s, SERIAL_DATA, address);
    bus_write(s, SERIAL_CONTROL, 0xc5);
}

/* A byte: store it, then the status must be not busy; returns not-ack. */
static bool serial_send(QTestState *s, uint8_t byte)
{
    uint32_t status;

    bus_write(s, SERIAL_DATA, byte);
    status = bus_read(s, SERIAL_CONTROL);
    g_assert_cmphex(status & 0x80, ==, 0);
    return status & 0x08;
}

static void serial_stop(QTestState *s)
{
    bus_write(s, SERIAL_CONTROL, 0xc3);
}

static void send_message(QTestState *s, const uint8_t *bytes, unsigned n)
{
    serial_start(s, 0xee);
    for (unsigned i = 0; i < n; i++) {
        g_assert_false(serial_send(s, bytes[i]));
    }
    serial_stop(s);
}

/* The TVO reports option mask 0x40 and adds no head: it has no channel. */
static void test_identity(void)
{
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    reply_prepare(s);
    video_send(s, REQ_BOARD_CONFIG, (uint32_t[]){ 0 }, 1);
    g_assert_cmpuint(guest_word(s, RETURN_PAGE + 8), ==, 6);
    g_assert_cmphex(reply_word(s, 3), ==, OPTION_MASK_TVO);
    qtest_quit(s);
}

/* The words the model keeps, and their reset. */
static void test_registers(void)
{
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    bus_write(s, PIXEL_MUX, 0x2c);
    bus_write(s, OPTION_MODE, 0x800);
    g_assert_cmphex(bus_read(s, PIXEL_MUX), ==, 0x2c);
    g_assert_cmphex(bus_read(s, OPTION_MODE), ==, 0x800);

    qtest_system_reset(s);
    register_return_page(s, RETURN_PAGE);
    g_assert_cmphex(bus_read(s, PIXEL_MUX), ==, 0);
    g_assert_cmphex(bus_read(s, OPTION_MODE), ==, 0);
    qtest_quit(s);
}

/*
 * The firmware's reset and one message, byte for byte as the page lays them
 * out: the box keeps the command, the flag and the payload.
 */
static void test_serial_message(void)
{
    static const uint8_t packet[] = { 0x04, 0x01, 0xa4, 0x01, 0x07 };
    static const uint8_t probe[] = { 0x02, 0x00, 0x40 };
    g_autofree char *last = NULL;
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    serial_reset(s);
    send_message(s, packet, sizeof(packet));
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 1);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "malformed"), ==, 0);
    last = qom_str(s, VBOB_QOM_PATH, "last-message");
    g_assert_cmpstr(last, ==, "a4 01 01 07");
    /* A length byte of 2 is a message with no payload, such as the probe. */
    send_message(s, probe, sizeof(probe));
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 2);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "malformed"), ==, 0);
    g_free(last);
    last = qom_str(s, VBOB_QOM_PATH, "last-message");
    g_assert_cmpstr(last, ==, "40 00");
    qtest_quit(s);
}

/* An address nothing answers is not acknowledged; the box sees nothing. */
static void test_unanswered_address(void)
{
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    serial_start(s, 0xa0);
    g_assert_cmphex(bus_read(s, SERIAL_CONTROL) & 0x08, ==, 0x08);
    serial_stop(s);
    serial_start(s, 0xee);
    g_assert_cmphex(bus_read(s, SERIAL_CONTROL) & 0x08, ==, 0);
    serial_stop(s);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 0);
    qtest_quit(s);
}

/*
 * A message cut short is dropped and counted. One with a byte after its end
 * is delivered at its length byte and counted too.
 */
static void test_malformed_message(void)
{
    static const uint8_t cut[] = { 0x09, 0x01, 0xa4, 0x01, 0x07 };
    static const uint8_t trailing[] = { 0x03, 0x01, 0x99, 0x07, 0x55 };
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    send_message(s, cut, sizeof(cut));
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 0);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "malformed"), ==, 1);
    send_message(s, trailing, sizeof(trailing));
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 1);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "malformed"), ==, 2);
    qtest_quit(s);
}

/*
 * A reply read from 0xef: the first read is the controller's dummy, then the
 * length byte, which the model answers 0 (no reply) and counts.
 */
static void test_reply_read(void)
{
    QTestState *s = qtest_init(PIPE_TVO);

    register_return_page(s, RETURN_PAGE);
    serial_start(s, 0xef);
    g_assert_cmphex(bus_read(s, SERIAL_CONTROL) & 0x08, ==, 0);
    (void)bus_read(s, SERIAL_DATA);              /* the dummy read */
    bus_write(s, SERIAL_CONTROL, 0x40);          /* the last byte: no ack */
    g_assert_cmphex(bus_read(s, SERIAL_DATA) & 0xff, ==, 0);
    serial_stop(s);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "reply-reads"), ==, 1);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 0);
    qtest_quit(s);
}

/*
 * The engine's data format for a TVO chip id: the option mode word with bits
 * 12:11 set to 1, then the packet 03 01 99 and the byte for the code.
 */
static void test_data_format(void)
{
    QTestState *s = qtest_init(PIPE_TVO);
    g_autofree char *last = NULL;

    register_return_page(s, RETURN_PAGE);
    video_send(s, REQ_DATA_FORMAT, (uint32_t[]){ 0x5e, 3, 0 }, 3);
    g_assert_cmphex(bus_read(s, OPTION_MODE), ==, 0x800);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 1);
    last = qom_str(s, VBOB_QOM_PATH, "last-message");
    g_assert_cmpstr(last, ==, "99 01 07");
    video_send(s, REQ_DATA_FORMAT, (uint32_t[]){ 0x60, 9, 0 }, 3);
    g_free(last);
    last = qom_str(s, VBOB_QOM_PATH, "last-message");
    g_assert_cmpstr(last, ==, "99 01 06");
    /* A code outside 3 to 9 sends the packet without its byte: cut short. */
    video_send(s, REQ_DATA_FORMAT, (uint32_t[]){ 0x5f, 2, 0 }, 3);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "messages"), ==, 2);
    g_assert_cmpuint(qom_uint(s, VBOB_QOM_PATH, "malformed"), ==, 1);
    qtest_quit(s);
}

/* An Onyx2 pipe is not one the page places a TVO on. */
static void test_needs_ir3_or_ir4(void)
{
    if (g_test_subprocess()) {
        qtest_quit(qtest_init(TVO_ARGS("ir2", "")));
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr("*ir3 or ir4*");
}

/* The box's counts and the board's words travel with the machine. */
static void test_migration(void)
{
    static const uint8_t packet[] = { 0x03, 0x01, 0x99, 0x07 };
    g_autofree char *dir = g_dir_make_tmp("sn0-kona-tvo-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    g_autofree char *dest_args = g_strdup_printf("%s -incoming %s", PIPE_TVO,
                                                 uri);
    g_autofree char *last = NULL;
    QTestState *from = qtest_init(PIPE_TVO);
    QTestState *to;

    register_return_page(from, RETURN_PAGE);
    bus_write(from, PIXEL_MUX, 0x1f);
    send_message(from, packet, sizeof(packet));

    to = qtest_init(dest_args);
    sgi_migrate_stopped(from, uri);
    register_return_page(to, RETURN_PAGE);
    g_assert_cmphex(bus_read(to, PIXEL_MUX), ==, 0x1f);
    g_assert_cmpuint(qom_uint(to, VBOB_QOM_PATH, "messages"), ==, 1);
    last = qom_str(to, VBOB_QOM_PATH, "last-message");
    g_assert_cmpstr(last, ==, "99 01 07");
    qtest_quit(to);
    qtest_quit(from);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn0/origin2000/kona-tvo/identity", test_identity);
    qtest_add_func("sn0/origin2000/kona-tvo/registers", test_registers);
    qtest_add_func("sn0/origin2000/kona-tvo/serial-message",
                   test_serial_message);
    qtest_add_func("sn0/origin2000/kona-tvo/unanswered-address",
                   test_unanswered_address);
    qtest_add_func("sn0/origin2000/kona-tvo/malformed-message",
                   test_malformed_message);
    qtest_add_func("sn0/origin2000/kona-tvo/reply-read", test_reply_read);
    qtest_add_func("sn0/origin2000/kona-tvo/data-format", test_data_format);
    qtest_add_func("sn0/origin2000/kona-tvo/needs-ir3-or-ir4",
                   test_needs_ir3_or_ir4);
    qtest_add_func("sn0/origin2000/kona-tvo/migration", test_migration);
    return g_test_run();
}
