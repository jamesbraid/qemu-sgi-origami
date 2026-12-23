/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The display-shm device as QEMU wires it to the display producer crate:
 * its properties and counters, a viewer's first frame from a 2D device's
 * head, and a viewer's input reaching the guest. The protocol's rules are
 * the application's display-conformance suite, run against a device started
 * with x-test; the SGI heads are display-shm-machine-test.c.
 */
#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "display-shm-viewer.h"

static char *sock_dir;
static char *sock_path;

static QTestState *start_malta(const char *extra)
{
    return qtest_initf("-M malta -vga none -device VGA,romfile= -display none "
                       "-S -nodefaults "
                       "-device display-shm,id=dshm,path=%s,x-test=on%s",
                       sock_path, extra);
}

/* A property as QMP reads it. */
static uint64_t qom_u64(QTestState *qts, const char *name)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': '/machine/peripheral/dshm', "
                           "'property': %s}}", name);
    uint64_t value;

    g_assert_true(qdict_haskey(rsp, "return"));
    value = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return value;
}

/*
 * The status QEMU exits with when it refuses these display-shm properties.
 * An argument vector, not a command line: the shell parser eats the
 * backslashes in Windows paths.
 */
static int start_status(const char *props, char **err)
{
    g_autofree char *device = g_strdup_printf("display-shm,path=%s%s",
                                              sock_path, props);
    char *argv[] = {
        getenv("QTEST_QEMU_BINARY"), (char *)"-accel", (char *)"qtest",
        (char *)"-qtest", (char *)"stdio", (char *)"-machine",
        (char *)"none", (char *)"-nodefaults", (char *)"-display",
        (char *)"none", (char *)"-S", (char *)"-device", device, NULL
    };
    int status;

    g_assert_true(g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                               NULL, err, &status, NULL));
    return status;
}

static void test_properties(void)
{
    static const struct {
        const char *props;
        const char *message;
    } refused[] = {
        { ",x-gpu-buffers-fault=sideways", "x-gpu-buffers-fault is" },
        { ",steering=sometimes", "steering is off, on or auto" },
        { ",vulkan=on", "vulkan and udmabuf are not implemented" },
        { ",udmabuf=auto", "vulkan and udmabuf are not implemented" },
        { ",retire-on-disconnect=all", "retire-on-disconnect=all is not impl" },
        { ",max-viewers=9", "max-viewers is 1 to 8" },
    };
    g_autofree char *err = NULL;

    for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
        g_free(err);
        g_assert_cmpint(start_status(refused[i].props, &err), !=, 0);
        g_assert_nonnull(strstr(err, refused[i].message));
    }
}

/* The test head is head 0; the VGA is a surface head after it. */
#define VGA_HEAD 1

/* A VGA is a surface head: its first frame is whole, and the counters move. */
static void test_first_frame(void)
{
    QTestState *qts = start_malta(",x-gpu-buffers-fault=fill,"
                                  "x-gpu-buffers-fault-after=3");
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    VFrame f;

    g_assert_true(v->head[VGA_HEAD].present);
    g_assert_cmpuint(v->head[VGA_HEAD].flags & DSHM_HEAD_UNSUPPORTED, ==, 0);
    g_assert_cmpuint(qom_u64(qts, "frames-sent"), ==, 0);
    v_request(v, VGA_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmpuint(f.damage_kind, ==, DSHM_DAMAGE_WHOLE);
    g_assert_cmpuint(v->head[VGA_HEAD].width, >, 0);
    g_assert_cmpuint(qom_u64(qts, "frames-sent"), >=, 1);
    g_assert_cmpuint(qom_u64(qts, "gpu-buffer-failures"), ==, 0);
    g_assert_cmpuint(qom_u64(qts, "path-fallbacks"), ==, 0);
    v_release(v, &f);
    /* The producer reads the release from the feedback at the next request. */
    v_request(v, VGA_HEAD, DSHM_REQ_FRAME, f.serial, 0, DSHM_REQ_SAMPLE_NOW);
    v_stats(v);
    g_assert_cmpuint(qom_u64(qts, "frames-acked"), ==, 1);
    g_assert_cmpuint(qom_u64(qts, "frames-replaced"), ==, 0);
    v_close(v);
    qtest_quit(qts);
}

/* The G364's registers are little-endian on both Magnums. */
static void g364_write(QTestState *qts, unsigned int reg, uint32_t value)
{
    qtest_writel(qts, 0x60080000 + reg,
                 qtest_big_endian(qts) ? bswap32(value) : value);
}

/* The Magnum's G364 is a surface head too: a viewer gets the pixel drawn. */
static void test_g364_frame(void)
{
    QTestState *qts = qtest_initf("-M magnum -display none -S "
                                  "-device display-shm,path=%s,x-test=on",
                                  sock_path);
    Viewer *v;
    VFrame f;

    /* 640 by 480 of eight bits, with colour 1 at (5, 2). */
    g364_write(qts, 0x118, 640 / 4);
    g364_write(qts, 0x150, 480 * 2);
    g364_write(qts, 0x300, 0x00b00000);
    g364_write(qts, 0x808, 0x123456);
    qtest_writeb(qts, 0x40000000 + 2 * 640 + 5, 1);

    v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    g_assert_true(v->head[1].present);
    g_assert_cmpuint(v->head[1].flags & DSHM_HEAD_UNSUPPORTED, ==, 0);
    v_request(v, 1, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_cmphex(v_px(v, &f, 5, 2) & 0xffffff, ==, 0x123456);
    g_assert_cmphex(v_px(v, &f, 6, 2) & 0xffffff, ==, 0);
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
}

/* More heads than the table has room for are not published; the rest are. */
static void test_head_capacity(void)
{
    QTestState *qts = start_malta(",heads=1");
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    VFrame f;

    g_assert_true(v->head[0].present);
    g_assert_false(v->head[VGA_HEAD].present);
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
}

/* The viewer after max-viewers is told so, and the others carry on. */
static void test_max_viewers(void)
{
    QTestState *qts = start_malta(",max-viewers=2");
    Viewer *a = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    Viewer *b = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    Viewer *c = v_open(sock_path, (VOpts) { .refused = true });
    VMsg m = { };
    VFrame f;

    g_assert_true(v_take(c, DSHM_MSG_ERROR, &m, V_WAIT_MS));
    g_assert_cmpuint(le32(m.d + 8), ==, DSHM_ERR_LIMIT);
    v_msg_free(&m);
    v_request(a, VGA_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(a, &f, V_WAIT_MS));
    v_release(a, &f);
    v_close(c);
    v_close(b);
    v_close(a);
    qtest_quit(qts);
}

/* The echo leaves before the main loop injects the key, so wait for it. */
static void wait_input_seq(QTestState *qts, uint64_t seq)
{
    for (int i = 0; i < 200 && qom_u64(qts, "input-seq") < seq; i++) {
        g_usleep(10000);
    }
    g_assert_cmpuint(qom_u64(qts, "input-seq"), ==, seq);
}

/* A viewer's key reaches the guest's input layer, and is counted there. */
static void test_input(void)
{
    QTestState *qts = start_malta("");
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true,
                                            .features = DSHM_FEAT_INPUT });
    VMsg m = { };
    VEcho e = { };

    g_assert_true(v_take(v, DSHM_MSG_INPUT_STATE, &m, V_WAIT_MS));
    g_assert_cmpuint(le32(m.d + 8) & 1, ==, 1);
    v_msg_free(&m);
    g_assert_cmpuint(qom_u64(qts, "input-seq"), ==, 0);
    v_key(v, VGA_HEAD, 30, 1);
    v_sync(v, false, 0);
    g_assert_true(v_echo(v, &e, V_WAIT_MS));
    g_assert_cmpuint(e.kind, ==, 1);
    g_assert_cmpuint(e.code, ==, 30);
    wait_input_seq(qts, 1);
    v_close(v);
    qtest_quit(qts);
}

/* A head with no console still delivers a viewer's key to the guest. */
static void test_input_reaches_a_consoleless_head(void)
{
    g_autofree char *log = g_build_filename(sock_dir, "trace", NULL);
    g_autofree char *text = NULL;
    QTestState *qts = qtest_initf(
        "-M malta -vga none -device VGA,romfile= -display none -S -nodefaults "
        "-trace enable=ps2_put_keycode -D %s "
        "-device display-shm,id=dshm,path=%s,x-test=on,heads=1",
        log, sock_path);
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true,
                                            .features = DSHM_FEAT_INPUT });
    VMsg m = { };
    VEcho e = { };

    g_assert_true(v_take(v, DSHM_MSG_INPUT_STATE, &m, V_WAIT_MS));
    v_msg_free(&m);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    v_key(v, 0, 30, 1);
    v_sync(v, false, 0);
    g_assert_true(v_echo(v, &e, V_WAIT_MS));
    wait_input_seq(qts, 1);
    qtest_quit(qts);
    v_close(v);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_nonnull(strstr(text, "ps2_put_keycode"));
    g_remove(log);
}

/* The index of the mouse query-mice lists as absolute or not. */
static int mouse_index(QTestState *qts, bool absolute)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'query-mice'}");
    QList *mice = qdict_get_qlist(rsp, "return");
    int index = -1;

    g_assert_nonnull(mice);
    for (const QListEntry *e = qlist_first(mice); e; e = qlist_next(e)) {
        QDict *m = qobject_to(QDict, qlist_entry_obj(e));

        if (qdict_get_bool(m, "absolute") == absolute) {
            index = qdict_get_int(m, "index");
        }
    }
    qobject_unref(rsp);
    g_assert_cmpint(index, >=, 0);
    return index;
}

static void wait_pointer_mode(Viewer *v, uint32_t mode)
{
    gint64 end = g_get_monotonic_time() + V_WAIT_MS * 1000;

    while (v->head[VGA_HEAD].pointer_mode != mode &&
           g_get_monotonic_time() < end) {
        v_pump(v, 100);
    }
    g_assert_cmpuint(v->head[VGA_HEAD].pointer_mode, ==, mode);
}

/* A tablet becoming the guest's pointer after the head is published reaches a viewer. */
static void test_pointer_mode_follows_the_guest(void)
{
    QTestState *qts = qtest_initf(
        "-M malta -vga none -device VGA,romfile= -display none -S -nodefaults "
        "-device pci-ohci,id=usb "
        "-device display-shm,id=dshm,path=%s,x-test=on", sock_path);
    Viewer *v = v_open(sock_path, (VOpts) { .credit = 1, .test = true });
    int rel = mouse_index(qts, false);

    g_assert_cmpuint(v->head[VGA_HEAD].pointer_mode, ==, DSHM_POINTER_RELATIVE);
    qtest_qmp_assert_success(qts, "{'execute': 'device_add', 'arguments': "
                             "{'driver': 'usb-tablet', 'bus': 'usb.0', "
                             "'id': 'tab'}}");
    qtest_hmp(qts, "mouse_set %d", mouse_index(qts, true));
    wait_pointer_mode(v, DSHM_POINTER_ABSOLUTE);
    qtest_hmp(qts, "mouse_set %d", rel);
    wait_pointer_mode(v, DSHM_POINTER_RELATIVE);
    v_close(v);
    qtest_quit(qts);
}

#if defined(V_GPU) && !defined(CONFIG_ANDROID_AHB)
static void qom_set_u32(QTestState *qts, const char *name, uint32_t value)
{
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine/peripheral/dshm', "
                             "'property': %s, 'value': %u}}", name, value);
}

static Viewer *open_gpu_viewer(void)
{
    return v_open(sock_path, (VOpts) { .credit = 1, .test = true,
                                       .dmabuf = true,
                                       .storage1 = V_GPU_CLASS });
}

/*
 * A board with no picture for the image now (a mode change) is no error: the
 * viewer stays, and the next sample composes.
 */
static void test_compose_refused_is_no_error(void)
{
    QTestState *qts = start_malta("");
    Viewer *v;
    VFrame f;

    qom_set_u32(qts, "x-test-compose", 1);
    v = open_gpu_viewer();
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));
    g_assert_cmpuint(qom_u64(qts, "gpu-buffer-failures"), ==, 0);
    g_assert_cmpuint(qom_u64(qts, "path-fallbacks"), ==, 0);
    qom_set_u32(qts, "x-test-compose", 0);
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_true(v_frame(v, &f, V_WAIT_MS));
    g_assert_false(v->closed);
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
}

/* A board whose compose fails is an error the producer counts and reports. */
static void test_compose_failure_is_reported(void)
{
    QTestState *qts = start_malta("");
    Viewer *v;
    VFrame f;

    qom_set_u32(qts, "x-test-compose", 2);
    v = open_gpu_viewer();
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_assert_false(v_frame(v, &f, V_QUIET_MS));
    g_assert_cmpuint(qom_u64(qts, "gpu-buffer-failures"), >=, 1);
    v_close(v);
    qtest_quit(qts);
}
#endif

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    sock_dir = g_dir_make_tmp("display-shm-XXXXXX", NULL);
    g_assert(sock_dir);
    sock_path = g_build_filename(sock_dir, "d.sock", NULL);

    qtest_add_func("display-shm/properties", test_properties);
    qtest_add_func("display-shm/first-frame", test_first_frame);
    if (qtest_has_machine("magnum")) {
        qtest_add_func("display-shm/g364-frame", test_g364_frame);
    }
    qtest_add_func("display-shm/input", test_input);
    qtest_add_func("display-shm/input-reaches-a-consoleless-head",
                   test_input_reaches_a_consoleless_head);
    qtest_add_func("display-shm/pointer-mode-follows-the-guest",
                   test_pointer_mode_follows_the_guest);
    qtest_add_func("display-shm/head-capacity", test_head_capacity);
    qtest_add_func("display-shm/max-viewers", test_max_viewers);
#if defined(V_GPU) && !defined(CONFIG_ANDROID_AHB)
    qtest_add_func("display-shm/compose-refused-is-no-error",
                   test_compose_refused_is_no_error);
    qtest_add_func("display-shm/compose-failure-is-reported",
                   test_compose_failure_is_reported);
#endif
    ret = g_test_run();

    g_rmdir(sock_dir);
    return ret;
}
