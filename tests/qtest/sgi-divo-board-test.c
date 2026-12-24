/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * QTest for the DIVO XIO board: its two LINC functions on the device each
 * part number fixes, the part and revision on the Bridge's ID PROM record, a
 * migration, and the refusal of a product that is not modelled. The LINC's
 * own register contract is in sgi-divo-test.c. See
 * docs/system/mips/sgi/hardware/divo.rst.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-test.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

static QTestState *board_start(const char *args)
{
    return qtest_initf("-M onyx2 -display none -device sgi-divo,id=divo,"
                       "slot=io2%s", args);
}

static uint32_t qom_u32(QTestState *qts, const char *path, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': {"
                           " 'path': %s, 'property': %s } }", path, prop);
    uint32_t val;

    g_assert(qdict_haskey(rsp, "return"));
    val = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return val;
}

static char *qom_str(QTestState *qts, const char *path, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': {"
                           " 'path': %s, 'property': %s } }", path, prop);
    char *val;

    g_assert(qdict_haskey(rsp, "return"));
    val = g_strdup(qdict_get_str(rsp, "return"));
    qobject_unref(rsp);
    return val;
}

/* The default board is 030-1305-001 with its second LINC on device 2. */
static void test_default(void)
{
    QTestState *qts = board_start("");
    g_autofree char *part = qom_str(qts, "/machine/module0/divo/bridge",
                                    "board-part");
    g_autofree char *revision = qom_str(qts, "/machine/module0/divo/bridge",
                                        "board-revision");
    g_autofree char *product = qom_str(qts, "/machine/module0/divo",
                                       "product");

    g_assert_cmpstr(part, ==, "030-1305-001");
    g_assert_cmpstr(revision, ==, "E");
    g_assert_cmpstr(product, ==, "divo");
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc0", "addr"), ==,
                     0);
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc1", "addr"), ==,
                     2 << 3);
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc0", "pipe"), ==,
                     0);
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc1", "pipe"), ==,
                     1);
    qtest_quit(qts);
}

/* A pipe number other than 0 or 1 is refused when the function is realized. */
static void test_pipe_range(void)
{
    const char *const args[] = {
        qtest_qemu_binary(NULL), "-M", "onyx2", "-display", "none",
        "-accel", "qtest", "-qmp", "stdio",
        "-device", "sgi-divo,slot=io2,id=divo",
        "-device", "sgi-divo-linc,bus=divo.0,addr=1,pipe=2", NULL,
    };

    assert_launch_rejected(args, "pipe must be 0 or 1");
}

/* The 030-1046-002 board has its second LINC in slot 1. */
static void test_1046(void)
{
    QTestState *qts = board_start(",product=divo-1046");
    g_autofree char *part = qom_str(qts, "/machine/module0/divo/bridge",
                                    "board-part");

    g_assert_cmpstr(part, ==, "030-1046-002");
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc0", "addr"), ==,
                     0);
    g_assert_cmpuint(qom_u32(qts, "/machine/module0/divo/linc1", "addr"), ==,
                     1 << 3);
    qtest_quit(qts);
}

/*
 * A sink on each output reaches the LINC of that pipe; the one on pipe 0
 * is logged as unreachable.
 */
static void test_out_sinks(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-board-XXXXXX", NULL);
    g_autofree char *out0 = g_build_filename(dir, "out0.y4m", NULL);
    g_autofree char *out1 = g_build_filename(dir, "out1.y4m", NULL);
    g_autofree char *log = g_build_filename(dir, "divo.log", NULL);
    g_autofree char *text = NULL;
    const char *msg = "pipe 0 captures, so its out-sink never receives";
    QTestState *qts = qtest_initf(
        "-M onyx2 -display none -d unimp -D %s "
        "-device sgi-video-file-sink,id=rec0,path=%s "
        "-device sgi-video-file-sink,id=rec1,path=%s "
        "-device sgi-divo,id=divo,slot=io2,out-sink=rec0,out-sink1=rec1",
        log, out0, out1);
    g_autofree char *sink0 = qom_str(qts, "/machine/module0/divo/linc0",
                                     "out-sink");
    g_autofree char *sink1 = qom_str(qts, "/machine/module0/divo/linc1",
                                     "out-sink");

    g_assert_cmpstr(sink0, ==, "/machine/peripheral/rec0");
    g_assert_cmpstr(sink1, ==, "/machine/peripheral/rec1");
    qtest_quit(qts);
    /* Pipe 0 captures, so a sink on it is logged once, and pipe 1's is not. */
    g_assert(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, msg));
    g_assert_null(strstr(strstr(text, msg) + 1, msg));
    g_remove(log);
    g_remove(out0);
    g_remove(out1);
    g_rmdir(dir);
}

/* A source on the board reaches the LINC of pipe 0, the one that captures. */
static void test_in_source(void)
{
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-board-XXXXXX", NULL);
    g_autofree char *in = g_build_filename(dir, "in.y4m", NULL);
    static const char y4m[] = "YUV4MPEG2 W2 H2 F30000:1001 Ip C422\n"
                              "FRAME\n" "\x10\x10\x10\x10" "\x80\x80"
                              "\x80\x80";
    QTestState *qts;
    g_autofree char *src0 = NULL;
    QDict *rsp;

    g_assert_true(g_file_set_contents(in, y4m, sizeof(y4m) - 1, NULL));
    qts = qtest_initf("-M onyx2 -display none "
                      "-device sgi-video-file-source,id=in,path=%s "
                      "-device sgi-divo,id=divo,slot=io2,in-source=in", in);
    src0 = qom_str(qts, "/machine/module0/divo/linc0", "in-source");
    g_assert_cmpstr(src0, ==, "/machine/peripheral/in");
    rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': {"
                    " 'path': '/machine/module0/divo/linc1',"
                    " 'property': 'in-source' } }");
    g_assert(qdict_haskey(rsp, "error") ||
             !strcmp(qdict_get_str(rsp, "return"), ""));
    qobject_unref(rsp);
    qtest_quit(qts);
    g_remove(in);
    g_rmdir(dir);
}

/*
 * A board migrates to an identical one: both LINCs' state, with the packet
 * queue and the ring-full flag, loads from the stream. The queue is empty
 * here; the held-packet cases are in sgi-divo-test.c, which runs one machine.
 */
static void test_migrate(void)
{
    const char *args = "-M onyx2 -display none -device sgi-divo,id=divo,"
                       "slot=io2";
    g_autofree char *dir = g_dir_make_tmp("sgi-divo-board-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", sock);
    g_autofree char *dest = g_strdup_printf("%s -incoming defer", args);
    QTestState *from = qtest_init(args);
    QTestState *to = qtest_init(dest);
    g_autofree char *part = NULL;

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    part = qom_str(to, "/machine/module0/divo/bridge", "board-part");
    g_assert_cmpstr(part, ==, "030-1305-001");
    g_assert_cmpuint(qom_u32(to, "/machine/module0/divo/linc1", "addr"), ==,
                     2 << 3);
    qtest_quit(from);
    qtest_quit(to);
    g_remove(sock);
    g_rmdir(dir);
}

/* The DIVO-DVC board is not modelled, and an unknown product is refused. */
static void test_unknown_product(void)
{
    const char *const args[] = {
        qtest_qemu_binary(NULL), "-M", "onyx2", "-display", "none",
        "-accel", "qtest", "-qmp", "stdio",
        "-device", "sgi-divo,slot=io2,product=divo-dvc", NULL,
    };

    assert_launch_rejected(args, "unknown DIVO board product");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sgi-divo-board/default", test_default);
    qtest_add_func("sgi-divo-board/1046", test_1046);
    qtest_add_func("sgi-divo-board/pipe-range", test_pipe_range);
    qtest_add_func("sgi-divo-board/out-sinks", test_out_sinks);
    qtest_add_func("sgi-divo-board/in-source", test_in_source);
    qtest_add_func("sgi-divo-board/migrate", test_migrate);
    qtest_add_func("sgi-divo-board/unknown-product", test_unknown_product);
    return g_test_run();
}
