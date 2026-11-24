/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Altix 330 tests: the module's node, L1 and empty PIC, started with no
 * firmware. Test bytes are never executed.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qemu/units.h"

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

static char *tmp_dir;

static QTestState *altix330_start(const char *extra)
{
    return qtest_initf("-machine altix330 %s", extra);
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

/* NASID 0, revision 3 in bits 31:28, like every SHub 1 node. */
static void test_shub_revision(void)
{
    QTestState *qts = altix330_start("");

    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + SHUB_SHUB_ID), ==,
                    0x30000000ULL);
    g_assert_cmphex(qtest_readq(qts, SHUB_GLOBAL_MMR + SHUB_SHUB_ID), ==,
                    0x30000000ULL);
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

/* Both PCI buses of the PIC are empty: every configuration read is all ones. */
static void test_pic_buses_are_empty(void)
{
    QTestState *qts = altix330_start("");

    /* B0 is head 0 (133 MHz PCI-X) and B1 head 1 (66 MHz PCI). */
    for (unsigned head = 0; head < 2; head++) {
        for (unsigned device = 1; device < 8; device++) {
            for (unsigned function = 0; function < 8; function++) {
                uint64_t cfg = PIC_CFG(head, device) + function * 0x100;

                g_assert_cmphex(qtest_readw(qts, cfg), ==, 0xffff);
                g_assert_cmphex(qtest_readl(qts, cfg), ==, 0xffffffff);
            }
        }
    }
    assert_running(qts);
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
    /* This runs outside qtest, where a bare machine is refused. */
    expect_startup_error("", "no boot PROM: pass -bios");
    g_unlink(flash);
    g_unlink(bios);
    g_unlink(short_bios);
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
    qtest_add_func("/sgi-altix330/numalink/ports-are-unplugged",
                   test_numalink_ports_are_unplugged);
    qtest_add_func("/sgi-altix330/numalink/port-configuration",
                   test_numalink_port_configuration);
    qtest_add_func("/sgi-altix330/shub/xio-link-up", test_xio_link_up);
    qtest_add_func("/sgi-altix330/identity-inputs", test_identity_inputs);
    qtest_add_func("/sgi-altix330/refusals", test_refusals);
    ret = g_test_run();
    rmdir(directory);
    return ret;
}
