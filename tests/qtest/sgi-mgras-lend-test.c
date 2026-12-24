/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * x-gpu on the MGRAS: a viewer that imports GPU images is lent the engine's
 * frame, equal to the CPU path's, with no CPU scan-out (VULKAN_EXPORT).
 */
#include "qemu/osdep.h"
#include <math.h>
#include <sys/types.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include "qemu/bswap.h"
#include "qemu/timer.h"
#include "libqtest.h"
#include "sgi-configurations.h"
#include "prereq.h"
#include "gpu-prereq.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qjson.h"
#define V_D3D12
#include "display-shm-viewer.h"
#include "sgi-migrate.h"
#include "sgi-test.h"
#include "sn0-user-image.h"
#include "sgi-mgras-test.h"
#include "sgi-wait.h"

#define WIDTH 1280
#define HEIGHT 1024
/* The test head of display-shm's x-test is head 0. */
#define MGRAS_HEAD 1

#define MACHINE_BASE "-M origin2000 -device sgi-mgras,slot=io3"

static bool gpu_available(void)
{
    return qtest_gpu_opens(NULL);
}

static bool need_gpu(void)
{
    static int available = -1;

    /* A probe opens the adapter, seconds on a software one: probe once. */
    if (available < 0) {
        available = gpu_available();
    }
    if (!available) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
        return false;
    }
    if (qtest_adapter_is_warp()) {
        qtest_prereq_missing("ENGINE_GPU", "WARP cannot build the engines' "
                             "raster kernels");
        return false;
    }
    return true;
}

#ifndef _WIN32
/* Realize sgi-mgras with x-gpu=on under @env; its error text goes to @err. */
static bool mgras_realizes(char **env, char **err)
{
    const uint8_t erased[] = { 0xff, 0xff, 0xff, 0xff };
    g_autofree char *prom = NULL;
    g_autofree char *cmd = NULL;
    int fd = g_file_open_tmp("mgras-lend-prom-XXXXXX", &prom, NULL);
    g_auto(GStrv) argv = NULL;
    GString *text = g_string_new("");
    char buf[512];
    ssize_t n;
    GPid pid;
    int in, out, status;

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, erased, sizeof(erased)), ==, sizeof(erased));
    close(fd);
    cmd = g_strdup_printf("%s -display none -serial none -monitor stdio -S "
                          MACHINE_BASE ",x-gpu=on -bios %s",
                          qtest_qemu_binary(NULL), prom);
    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, env,
        G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL,
        &pid, &in, NULL, &out, NULL));
    if (write(in, "quit\n", 5) < 0) {
        /* already gone */
    }
    close(in);
    while ((n = read(out, buf, sizeof(buf))) > 0) {
        g_string_append_len(text, buf, n);
    }
    close(out);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_cmpint(g_unlink(prom), ==, 0);
    *err = g_string_free(text, false);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* A GPU that does not open fails realize with the open's own reason. */
static void test_gpu_failure_names_the_reason(void)
{
    g_auto(GStrv) env = g_get_environ();
    g_autofree char *err = NULL;

    env = g_environ_setenv(env, "SGI_GPU", "software", true);
    env = g_environ_setenv(env, "VK_ICD_FILENAMES", "/nonexistent.json", true);
    env = g_environ_setenv(env, "VK_DRIVER_FILES", "/nonexistent.json", true);
    /* The engine's automatic choice falls back to GL, which opens here. */
    env = g_environ_setenv(env, "WGPU_BACKEND", "vulkan", true);
    g_assert_false(mgras_realizes(env, &err));
    g_assert_nonnull(strstr(err, "sgi-mgras: the engine could not be built: "
                                 "no usable GPU"));
    g_free(err);

    /* off, in any case, is named in the error. */
    env = g_environ_setenv(env, "SGI_GPU", "OFF", true);
    g_assert_false(mgras_realizes(env, &err));
    g_assert_nonnull(strstr(err, "x-gpu: SGI_GPU=off disables the GPU back "
                                 "end"));
}
#endif

/* Set once an adapter shows it cannot export frames: later lent cases skip. */
static bool no_export;

static bool need_lent(void)
{
    if (!need_gpu()) {
        return false;
    }
    if (no_export) {
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return false;
    }
    return true;
}

/* The glyph's top-left pixel is (x, y); its pixels are colour 1 of the map. */
static void show_cursor(unsigned x, unsigned y)
{
    mgras_write_cmap_entry(qts, 0, 1, 0x0000ff00);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(7, 0x100));
    qtest_writew(qts, REG_VC3_RAM, 0x8000);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(1, 0x100));
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(2, x + 31));
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(3, y + 31));
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(0x1d, 3));
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(0x1e, 0x4));
}

/* A raster register write; the one that runs the primitive says so. */
static void raster_write(unsigned int reg, uint32_t val, bool exec)
{
    qtest_writel(qts, MGRAS_REG(0x2c000 + reg * 4 + (exec ? 0x1000 : 0)), val);
}

/* Colour index 0x11 over x0..x1 and y0..y1, y counted up from the bottom. */
static void draw_block(uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    raster_write(0x16d, 0x240, false);
    raster_write(0x161, 0x0c006300, false);
    raster_write(0x110, 0, false);
    raster_write(0x05b, 0x332211, false);
    raster_write(0x046, x0 << 16 | y0, false);
    raster_write(0x047, x1 << 16 | y1, false);
    raster_write(0x045, 0x18, true);
}

/* Colour index 0x11 shows as c (0x00RRGGBB). */
static void colour_of_draw(uint32_t c)
{
    mgras_write_cmap_entry(qts, 29, 0x11, c << 8);
}

/* A screendump file as 0x00RRGGBB, then gone. */
static uint32_t *read_ppm(const char *path)
{
    g_autofree char *data = NULL;
    uint32_t *px, w, h;
    unsigned maxval;
    int hdr_len = 0;
    gsize len;

    g_assert(g_file_get_contents(path, &data, &len, NULL));
    unlink(path);
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n%u\n%n", &w, &h, &maxval,
                           &hdr_len), >=, 3);
    g_assert_cmpuint(w, ==, WIDTH);
    g_assert_cmpuint(h, ==, HEIGHT);
    px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t *p = (uint8_t *)data + hdr_len + i * 3;

        px[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
    return px;
}

/* The console's picture as 0x00RRGGBB, which makes the CPU scan-out. */
static uint32_t *screendump(const char *dir)
{
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);

    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'io3'}}", path);
    return read_ppm(path);
}

static bool next_frame_within(Viewer *v, VFrame *f, int ms)
{
    v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, ms);
}

static bool next_frame(Viewer *v, VFrame *f)
{
    return next_frame_within(v, f, V_WAIT_MS);
}

/*
 * Frames until pixel (x, y) is rgb: the engine's worker draws behind the
 * store, so the marks that make a sample come later than the store.
 */
static bool frame_with_pixel(Viewer *v, VFrame *f, bool lent, unsigned x,
                             unsigned y, uint32_t rgb)
{
    for (unsigned i = 0; i < 100; i++) {
        v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
        /*
         * The frame comes when the read back ends, and lavapipe compiles
         * a shader on first use for as long as the host is busy: wait for
         * the frame, not for a time, and let only a frame spend a try.
         * A draw the sample missed waits for a retrace: step the clock.
         */
        while (!v_frame(v, f, 100)) {
            qtest_clock_step(qts, 20 * 1000 * 1000);
        }
        if ((lent ? v_gpu_px(v, f, x, y) : v_px(v, f, x, y)) == rgb) {
            return true;
        }
        v_release(v, f);
        g_usleep(10000);
    }
    return false;
}

/* A sample waits for a retrace, which only a clock step brings. */
static bool frame_on_retraces(Viewer *v, VFrame *f)
{
    for (unsigned i = 0; i < 50; i++) {
        qtest_clock_step(qts, 20 * 1000 * 1000);
        if (v_frame(v, f, 20)) {
            return true;
        }
    }
    return false;
}

static char *shared_sock;
static char *shared_props;
static int shared_read_delay = -1;

static void shared_finish(void)
{
    if (!qts) {
        return;
    }
    qtest_quit(qts);
    qts = NULL;
    shared_read_delay = -1;
    g_clear_pointer(&shared_props, g_free);
    if (shared_sock) {
        g_autofree char *dir = g_path_get_dirname(shared_sock);

        g_unlink(shared_sock);
        g_assert_cmpint(g_rmdir(dir), ==, 0);
        g_clear_pointer(&shared_sock, g_free);
    }
}

/* extra goes on the device's property list: ",x-test-option-window=on". */
static char *start_on(bool gpu, const char *extra)
{
    g_autofree char *dir = g_dir_make_tmp("mgras-lend-XXXXXX", NULL);
    g_autofree char *args = NULL;
    char *sock = g_build_filename(dir, "dshm.sock", NULL);

    shared_finish();
    args = g_strdup_printf(MACHINE_BASE ",x-gpu=%s%s "
                           "-device display-shm,path=%s,x-test=on",
                           gpu ? "on" : "off", extra, sock);
    /* Set here, not in main(): gpu_available() would skip on an abort. */
    g_setenv("SGI_GPU_CLOSE_CHECK", "1", true);
    qts = qtest_init(args);
    mgras_enter_context(qts);
    mgras_scanout_show(qts, 0x44556600);
    colour_of_draw(0xff0000);
    return sock;
}

static void finish(char *sock)
{
    g_autofree char *dir = g_path_get_dirname(sock);

    qtest_quit(qts);
    qts = NULL;
    g_unlink(sock);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_free(sock);
}

/*
 * Share one running Origin 2000 + x-gpu instance per SGI_GPU_TEST_READ_DELAY_MS
 * setting (read once via OnceLock in the GPU backend) and device property
 * list, resetting device state between cases so shader compilation and Vulkan
 * initialization run once.
 */
static char *shared_start_with(int read_delay_ms, const char *props)
{
    if (qts && shared_read_delay == read_delay_ms &&
        !g_strcmp0(shared_props, props)) {
        qtest_system_reset(qts);
        qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
        mgras_enter_context(qts);
        mgras_scanout_show(qts, 0x44556600);
        colour_of_draw(0xff0000);
        return shared_sock;
    }
    shared_finish();
    if (read_delay_ms > 0) {
        g_autofree char *delay = g_strdup_printf("%d", read_delay_ms);

        g_setenv("SGI_GPU_TEST_READ_DELAY_MS", delay, true);
    } else {
        g_unsetenv("SGI_GPU_TEST_READ_DELAY_MS");
    }
    shared_sock = start_on(true, props);
    g_unsetenv("SGI_GPU_TEST_READ_DELAY_MS");
    shared_read_delay = read_delay_ms;
    shared_props = g_strdup(props);
    return shared_sock;
}

static char *shared_start(int read_delay_ms)
{
    return shared_start_with(read_delay_ms, "");
}

static Viewer *open_lent(char *sock, VFrame *f)
{
    Viewer *v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                                       .storage1 = V_GPU_CLASS });

    g_assert_true(next_frame(v, f));
    if (v_region(v, f->region)->storage != V_GPU_CLASS) {
        v_close(v);
        no_export = true;
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return NULL;
    }
    return v;
}

/* The row a draw at wire y lands in. */
static unsigned row_of(unsigned y)
{
    return HEIGHT - 1 - y;
}

static void test_lent_frame(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    char *sock;
    uint64_t cpu0, lent, lent0;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    cpu0 = mgras_qom_get_uint(qts, "x-test-cpu-frames");
    lent0 = mgras_qom_get_uint(qts, "x-test-lent-frames");
    dir = g_path_get_dirname(sock);
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    g_assert_cmphex(v_gpu_px(v, &f, 5, 100), ==, 0x445566);
    v_release(v, &f);

    /* Frames after that: lent from the GPU, none read to the CPU. */
    lent = mgras_qom_get_uint(qts, "x-test-lent-frames");
    g_assert_cmpuint(lent - lent0, >=, 1);
    for (unsigned i = 0; i < 4; i++) {
        mgras_write_cmap_entry(qts, 29, 0, (0x102030u + i * 0x010101) << 8);
        g_assert_true(frame_with_pixel(v, &f, true, 5, 100,
                                       0x102030u + i * 0x010101));
        v_release(v, &f);
    }
    /* A draw reaches the lent frame through the engine's own marks. */
    draw_block(10, 13, 10, 13);
    g_assert_true(frame_with_pixel(v, &f, true, 10, row_of(10), 0xff0000));
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-lent-frames"), >=,
                     lent + 5);
    v_release(v, &f);

    /* The engine draws the glyph into the lent frame, and moves it there. */
    show_cursor(100, 200);
    g_assert_true(frame_with_pixel(v, &f, true, 100, 200, 0x0000ff));
    v_release(v, &f);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(3, 300 + 31));
    g_assert_true(frame_with_pixel(v, &f, true, 100, 300, 0x0000ff));
    g_assert_cmphex(v_gpu_px(v, &f, 100, 200), ==, 0x102030u + 3 * 0x010101);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), ==, cpu0);

    /* Whoever wants CPU pixels gets them, and they are the lent picture. */
    cpu = screendump(dir);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), >=,
                     cpu0 + 1);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            g_assert_cmphex(v_gpu_px(v, &f, x, y), ==, cpu[y * WIDTH + x]);
        }
    }
    v_release(v, &f);
    v_close(v);
}

#define REG_OPTION_BLOCK_A MGRAS_REG(0x072808)
#define REG_OPTION_BLOCK_B MGRAS_REG(0x073808)
#define OVERLAY_VARIANTS 6
#define OVERLAY_ROWS 100

/* Whether the first OVERLAY_ROWS rows of the lent frame are the CPU's. */
static bool lent_rows_equal(Viewer *v, VFrame *f, const uint32_t *cpu)
{
    if (v_region(v, f->region)->storage != V_GPU_CLASS) {
        return false;
    }
    for (unsigned y = 0; y < OVERLAY_ROWS; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            if (v_gpu_px(v, f, x, y) != cpu[y * WIDTH + x]) {
                return false;
            }
        }
    }
    return true;
}

/*
 * Each of the board's test overlay variants (A on, B the variant) is drawn
 * into the lent frame, and the head keeps lending: the frame is the CPU's.
 */
static void test_overlay_composed_into_lent_frame(void)
{
    g_autofree char *dir = NULL;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start_with(0, ",x-test-option-window=on");
    dir = g_path_get_dirname(sock);
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    v_release(v, &f);
    qtest_writeb(qts, REG_OPTION_BLOCK_A, 1);
    for (unsigned variant = 1; variant <= OVERLAY_VARIANTS; variant++) {
        g_autofree uint32_t *cpu = NULL;
        bool same = false, shows = false;

        qtest_writeb(qts, REG_OPTION_BLOCK_B, variant);
        cpu = screendump(dir);
        for (unsigned y = 0; y < OVERLAY_ROWS; y++) {
            for (unsigned x = 0; x < WIDTH; x++) {
                shows |= cpu[y * WIDTH + x] != 0x445566;
            }
        }
        g_assert_true(shows);
        for (unsigned i = 0; i < 100 && !same; i++) {
            if (next_frame_within(v, &f, 100)) {
                same = lent_rows_equal(v, &f, cpu);
                if (!same) {
                    v_release(v, &f);
                }
            }
            g_usleep(10000);
            qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
        }
        g_assert_true(same);
        for (unsigned y = OVERLAY_ROWS; y < HEIGHT; y++) {
            for (unsigned x = 0; x < WIDTH; x++) {
                g_assert_cmphex(v_gpu_px(v, &f, x, y), ==, cpu[y * WIDTH + x]);
            }
        }
        v_release(v, &f);
    }
    v_close(v);
}

/* The described gpu-property for sgi-mgras; fails if it names none. */
static const char *mgras_gpu_property(void)
{
    static char *name;
    QTestState *local = NULL;
    QTestState *s;
    g_autoptr(QList) configurations = NULL;
    const QListEntry *t, *s_entry, *f;

    if (name) {
        return name;
    }
    s = qts ? qts : (local = qtest_init("-M none"));
    configurations = sgi_query_configurations(s);
    QLIST_FOREACH_ENTRY(configurations, t) {
        QDict *graphics = qdict_get_qdict(qdict_get_qdict(
            qobject_to(QDict, qlist_entry_obj(t)), "configuration"),
            "graphics");

        if (!graphics) {
            continue;
        }
        QLIST_FOREACH_ENTRY(qdict_get_qlist(graphics, "slots"), s_entry) {
            QDict *slot = qobject_to(QDict, qlist_entry_obj(s_entry));

            QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "families"), f) {
                QDict *family = qobject_to(QDict, qlist_entry_obj(f));

                if (!g_str_equal(qdict_get_str(family, "device"),
                                 "sgi-mgras")) {
                    continue;
                }
                g_assert_true(qdict_haskey(family, "gpu-property"));
                if (!name) {
                    name = g_strdup(qdict_get_str(family, "gpu-property"));
                }
                g_assert_cmpstr(qdict_get_str(family, "gpu-property"), ==,
                                name);
            }
        }
    }
    g_assert_nonnull(name);
    if (local) {
        qtest_quit(local);
    }
    return name;
}

/* The gpu-property the description names for sgi-mgras realizes on an SI. */
static void test_global_gpu_realizes_on_si(void)
{
    const char *property;
    g_autofree char *args = NULL;
    QTestState *s;
    g_autoptr(QDict) gpu = NULL;
    g_autoptr(QDict) product = NULL;

    if (!need_gpu()) {
        return;
    }
    property = mgras_gpu_property();
    args = g_strdup_printf("-M origin2000 -device sgi-mgras,slot=io3,"
                           "product=si -global sgi-mgras.%s=on -S", property);
    s = qtest_init(args);
    gpu = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                    "{'path': %s, 'property': %s}}", MGRAS_QOM_PATH,
                    property);
    g_assert_true(qdict_get_bool(gpu, "return"));
    product = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                        "{'path': %s, 'property': 'product'}}",
                        MGRAS_QOM_PATH);
    g_assert_cmpstr(qdict_get_str(product, "return"), ==, "si");
    qtest_quit(s);
}

/* A viewer on shared memory under x-gpu is given the read-back frame. */
static void test_shared_memory_viewer(void)
{
    char *sock;
    uint64_t cpu0, lent0;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = shared_start(0);
    cpu0 = mgras_qom_get_uint(qts, "x-test-cpu-frames");
    lent0 = mgras_qom_get_uint(qts, "x-test-lent-frames");
    v = v_open(sock, (VOpts) { .credit = 2 });
    g_assert_true(next_frame(v, &f));
    g_assert_cmphex(v_px(v, &f, 5, 100), ==, 0x445566);
    v_release(v, &f);
    draw_block(10, 13, 10, 13);
    g_assert_true(frame_with_pixel(v, &f, false, 10, row_of(10), 0xff0000));
    g_assert_cmphex(v_px(v, &f, 10, 500), ==, 0x445566);
    v_release(v, &f);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), >=,
                     cpu0 + 2);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-lent-frames"), ==, lent0);
    v_close(v);
}

/*
 * A plain request waits for a change, as a viewer that follows the guest
 * does: each draw must bring a frame by itself, lent or read back.
 */
static void follow_draws(bool lent)
{
    char *sock;
    uint64_t cpu0;
    Viewer *v;
    VFrame f;

    sock = shared_start(0);
    cpu0 = mgras_qom_get_uint(qts, "x-test-cpu-frames");
    if (lent) {
        v = open_lent(sock, &f);
        if (!v) {
            return;
        }
    } else {
        v = v_open(sock, (VOpts) { .credit = 1 });
        g_assert_true(next_frame(v, &f));
    }
    v_release(v, &f);
    for (unsigned i = 0; i < 3; i++) {
        uint64_t seen = f.serial;

        draw_block(20 + i * 10, 23 + i * 10, 10, 13);
        /* The draw runs on the engine's worker: frames until it shows. */
        for (unsigned tries = 0; tries < 20; tries++) {
            v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, seen, 0, 0);
            g_assert_true(frame_on_retraces(v, &f));
            seen = f.serial;
            if ((lent ? v_gpu_px(v, &f, 20 + i * 10, row_of(10)) :
                        v_px(v, &f, 20 + i * 10, row_of(10))) == 0xff0000) {
                break;
            }
            v_release(v, &f);
        }
        g_assert_cmphex(lent ? v_gpu_px(v, &f, 20 + i * 10, row_of(10)) :
                               v_px(v, &f, 20 + i * 10, row_of(10)), ==,
                        0xff0000);
        v_release(v, &f);
    }
    if (lent) {
        g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), ==,
                         cpu0);
    }
    v_close(v);
}

static void test_lent_frames_follow_draws(void)
{
    if (need_lent()) {
        follow_draws(true);
    }
}

static void test_cpu_frames_follow_draws(void)
{
    if (need_gpu()) {
        follow_draws(false);
    }
}

/* A draw made while the machine is stopped reaches a lent viewer after cont. */
static void test_lent_frame_after_resume(void)
{
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    v_release(v, &f);
    qtest_qmp_assert_success(qts, "{'execute': 'stop'}");
    draw_block(30, 33, 10, 13);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    for (unsigned i = 0; i < 100; i++) {
        v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, f.serial, 0, 0);
        g_assert_true(frame_on_retraces(v, &f));
        if (v_gpu_px(v, &f, 30, row_of(10)) == 0xff0000) {
            break;
        }
        v_release(v, &f);
    }
    g_assert_cmphex(v_gpu_px(v, &f, 30, row_of(10)), ==, 0xff0000);
    v_release(v, &f);
    v_close(v);
}

/* 480 lines of window-ID table: 640x480. */
static void mode_640x480(void)
{
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(7, 0x1000));
    for (int i = 0; i < 480; i++) {
        qtest_writew(qts, REG_VC3_RAM, 0);
    }
    qtest_writew(qts, REG_VC3_RAM, 0xffff);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(4, 0x1000));
}

/* A new video mode is a new size of lent image, with the machine running. */
static void test_mode_change(void)
{
    char *sock;
    uint64_t cpu0;
    bool got = false;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    cpu0 = mgras_qom_get_uint(qts, "x-test-cpu-frames");
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    v_release(v, &f);
    mode_640x480();
    /* The first frame of the new mode is kept: nothing redraws after it. */
    for (unsigned i = 0; i < 100 && !got; i++) {
        if (next_frame_within(v, &f, 100)) {
            got = v->head[MGRAS_HEAD].width == 640;
            if (!got) {
                v_release(v, &f);
            }
        }
        g_usleep(10000);
    }
    g_assert_true(got);
    g_assert_cmpuint(v->head[MGRAS_HEAD].height, ==, 480);
    g_assert_cmphex(v_gpu_px(v, &f, 5, 100), ==, 0x445566);
    v_release(v, &f);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), ==, cpu0);
    v_close(v);
}

/* A reset takes the picture back to the stock size, before any sample. */
static void test_reset_restores_the_mode(void)
{
    char *sock = start_on(false, "");
    Viewer *v = v_open(sock, (VOpts) { .credit = 2 });
    VFrame f;

    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    mode_640x480();
    for (unsigned i = 0; i < 100 && v->head[MGRAS_HEAD].width != 640; i++) {
        if (next_frame_within(v, &f, 100)) {
            v_release(v, &f);
        }
        g_usleep(10000);
    }
    g_assert_cmpuint(v->head[MGRAS_HEAD].width, ==, 640);
    v_close(v);
    qtest_system_reset(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    v = v_open(sock, (VOpts) { .credit = 2 });
    g_assert_cmpuint(v->head[MGRAS_HEAD].width, ==, WIDTH);
    g_assert_cmpuint(v->head[MGRAS_HEAD].height, ==, HEIGHT);
    v_close(v);
    finish(sock);
}

/*
 * A reset while a compose may be out answers every compose it accepted: a
 * lost done would leave the head waiting on it and no frame would follow.
 */
static void test_reset_with_compose_out(void)
{
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    v_release(v, &f);
    for (unsigned i = 0; i < 10; i++) {
        draw_block(10, 13, 10, 13);
        v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
        qtest_system_reset(qts);
        qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
        mgras_enter_context(qts);
        mgras_scanout_show(qts, 0x44556600);
        colour_of_draw(0xff0000);
        if (v_frame(v, &f, 200)) {
            v_release(v, &f);
        }
    }
    draw_block(30, 33, 10, 13);
    g_assert_true(frame_with_pixel(v, &f, true, 30, row_of(10), 0xff0000));
    v_release(v, &f);
    v_close(v);
}

/* The machine quits with a lent viewer attached: the GPU closes clean. */
static void test_quit_releases_gpu(void)
{
    char *sock;
    uint32_t px;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    v = open_lent(sock, &f);
    if (!v) {
        return;
    }
    px = v_gpu_px(v, &f, 5, 100);
    g_assert_cmphex(px, ==, 0x445566);
    qtest_qmp_assert_success(qts, "{'execute': 'quit'}");
    /* Dies on signal 6 if the release did not run or the GPU stayed in use. */
    qtest_wait_qemu(qts);
    g_assert_cmphex(v_gpu_px(v, &f, 5, 100), ==, px);
    v_close(v);
    shared_finish();
}

/* A lent viewer and a shared-memory one at once each see a draw. */
static void test_lent_and_shared_memory_viewers(void)
{
    Viewer *lent, *shm;
    char *sock;
    uint64_t cpu0;
    VFrame fl, fs;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    cpu0 = mgras_qom_get_uint(qts, "x-test-cpu-frames");
    lent = open_lent(sock, &fl);
    if (!lent) {
        return;
    }
    v_release(lent, &fl);
    shm = v_open(sock, (VOpts) { .credit = 2 });
    g_assert_true(next_frame(shm, &fs));
    v_release(shm, &fs);
    draw_block(10, 13, 10, 13);
    g_assert_true(frame_with_pixel(shm, &fs, false, 10, row_of(10), 0xff0000));
    g_assert_true(frame_with_pixel(lent, &fl, true, 10, row_of(10), 0xff0000));
    v_release(shm, &fs);
    v_release(lent, &fl);
    g_assert_cmpuint(mgras_qom_get_uint(qts, "x-test-cpu-frames"), >=,
                     cpu0 + 1);
    v_close(shm);
    v_close(lent);
}

/* A sample that makes a CPU frame and a lent image publishes once. */
static void test_lent_and_shared_memory_publish_once(void)
{
    Viewer *lent, *shm;
    VStats before, after;
    char *sock;
    VFrame fl, fs;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(0);
    lent = open_lent(sock, &fl);
    if (!lent) {
        return;
    }
    v_release(lent, &fl);
    shm = v_open(sock, (VOpts) { .credit = 2, .test = true });
    g_assert_true(next_frame(shm, &fs));
    v_release(shm, &fs);
    g_usleep(500 * 1000);
    before = v_stats(shm);
    mgras_write_cmap_entry(qts, 29, 0, 0x102030 << 8);
    g_assert_true(frame_with_pixel(shm, &fs, false, 5, 100, 0x102030));
    g_assert_true(frame_with_pixel(lent, &fl, true, 5, 100, 0x102030));
    v_release(shm, &fs);
    v_release(lent, &fl);
    g_usleep(500 * 1000);
    after = v_stats(shm);
    g_assert_cmpuint(after.publishes - before.publishes, ==, 1);
    v_close(shm);
    v_close(lent);
}

/* A read back the GPU is slow to finish leaves the main loop answering. */
static void test_readback_leaves_the_main_loop_free(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    QDict *reply;
    char *sock;
    int64_t t0;

    if (!need_gpu()) {
        return;
    }
    sock = shared_start(1500);
    dir = g_path_get_dirname(sock);
    path = g_build_filename(dir, "dump.ppm", NULL);
    /* Every row is dirty: the screendump reads the whole frame back. */
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'io3'}}", path);
    g_usleep(300 * 1000);
    t0 = g_get_monotonic_time();
    qtest_readl(qts, REG_HQ_STATUS);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 1000 * 1000);
    reply = qtest_qmp_receive(qts);
    g_assert_true(qdict_haskey(reply, "return"));
    qobject_unref(reply);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    unlink(path);
}

/* A mode change during a console read frees no frame the read writes. */
static void mode_during_readback(unsigned lines, unsigned width)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    QDict *reply;
    char *sock;
    Viewer *lent, *shm;
    VFrame fl, fs;

    if (!need_lent()) {
        return;
    }
    sock = shared_start(1500);
    dir = g_path_get_dirname(sock);
    path = g_build_filename(dir, "dump.ppm", NULL);
    lent = open_lent(sock, &fl);
    if (!lent) {
        return;
    }
    v_release(lent, &fl);
    shm = v_open(sock, (VOpts) { .credit = 2 });
    g_assert_true(next_frame(shm, &fs));
    v_release(shm, &fs);
    draw_block(50, 53, 50, 53);
    g_usleep(200 * 1000);
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'io3'}}", path);
    g_usleep(300 * 1000);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(7, 0x1000));
    for (unsigned i = 0; i < lines; i++) {
        qtest_writew(qts, REG_VC3_RAM, 0);
    }
    qtest_writew(qts, REG_VC3_RAM, 0xffff);
    qtest_writel(qts, REG_VC3_INDEXDATA, VC3_INDEXDATA(4, 0x1000));
    g_usleep(300 * 1000);
    v_request(lent, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    v_request(shm, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    reply = qtest_qmp_receive(qts);
    g_assert_true(qdict_haskey(reply, "return"));
    qobject_unref(reply);
    unlink(path);
    for (unsigned i = 0;
         i < 100 && lent->head[MGRAS_HEAD].width != width; i++) {
        if (next_frame_within(lent, &fl, 100)) {
            v_release(lent, &fl);
        }
        g_usleep(10000);
    }
    g_assert_cmpuint(lent->head[MGRAS_HEAD].width, ==, width);
    g_assert_cmpuint(lent->head[MGRAS_HEAD].height, ==, lines);
    qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
    v_close(lent);
    v_close(shm);
}

static void test_mode_grows_during_readback(void)
{
    mode_during_readback(1200, 1600);
}

static void test_mode_shrinks_during_readback(void)
{
    mode_during_readback(480, 640);
}

/* A screendump asked for during a viewer's read shows what was drawn since. */
static void test_screendump_during_viewer_read(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree uint32_t *px = NULL;
    QDict *reply;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = shared_start(1500);
    dir = g_path_get_dirname(sock);
    path = g_build_filename(dir, "dump.ppm", NULL);
    v = v_open(sock, (VOpts) { .credit = 2 });
    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    draw_block(50, 53, 50, 53);
    g_usleep(200 * 1000);
    v_request(v, MGRAS_HEAD, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(300 * 1000);
    draw_block(10, 13, 10, 13);
    /* The draws are on the worker: the dump takes what it has drawn. */
    mgras_fence(qts);
    g_usleep(300 * 1000);
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'io3'}}", path);
    reply = qtest_qmp_receive(qts);
    g_assert_true(qdict_haskey(reply, "return"));
    qobject_unref(reply);
    px = read_ppm(path);
    g_assert_cmphex(px[row_of(10) * WIDTH + 10], ==, 0xff0000);
    g_assert_cmphex(px[row_of(50) * WIDTH + 50], ==, 0xff0000);
    v_close(v);
}

/* On-CPU nanoseconds of every thread of QEMU process pid. */
static uint64_t process_cpu_ns(pid_t pid)
{
    g_autofree char *dir = g_strdup_printf("/proc/%d/task", (int)pid);
    GDir *tasks = g_dir_open(dir, 0, NULL);
    const char *tid;
    uint64_t total = 0;

    while (tasks && (tid = g_dir_read_name(tasks))) {
        g_autofree char *file = g_strdup_printf("%s/%s/schedstat", dir, tid);
        g_autofree char *text = NULL;

        if (g_file_get_contents(file, &text, NULL, NULL)) {
            total += g_ascii_strtoull(text, NULL, 10);
        }
    }
    if (tasks) {
        g_dir_close(tasks);
    }
    return total;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return x < y ? -1 : x > y;
}

/*
 * SGI_MGRAS_LEND_BENCH=gpu|shm|cpu: frame time and QEMU CPU of a lent frame,
 * a read-back one (x-gpu) and a CPU-composed one (no x-gpu).
 */
static void test_bench(void)
{
    const char *mode = g_getenv("SGI_MGRAS_LEND_BENCH");
    const char *out = g_getenv("SGI_MGRAS_LEND_BENCH_OUT");
    const char *count = g_getenv("SGI_MGRAS_LEND_BENCH_FRAMES");
    unsigned frames = count ? atoi(count) : 500, got = 0;
    bool lent = !strcmp(mode, "gpu");
    g_autofree double *lat = g_new(double, frames);
    double sum = 0;
    uint64_t cpu0, cpu1;
    int64_t t0, t1;
    char *sock;
    Viewer *v;
    VFrame f;
    FILE *fp;

    if (strcmp(mode, "cpu") && !need_gpu()) {
        return;
    }
    sock = start_on(strcmp(mode, "cpu"), "");
    v = v_open(sock, lent ? (VOpts) { .credit = 2, .dmabuf = true,
                                      .storage1 = V_GPU_CLASS } :
                            (VOpts) { .credit = 2 });
    g_assert_true(next_frame(v, &f));
    g_assert_cmpuint(v_region(v, f.region)->storage == V_GPU_CLASS, ==, lent);
    v_release(v, &f);
    cpu0 = process_cpu_ns(qtest_pid(qts));
    t0 = g_get_monotonic_time();
    for (unsigned i = 0; i < frames; i++) {
        uint32_t rgb = 0x102030 + i * 0x010203 % 0xe0e0e0;
        int64_t asked;

        mgras_write_cmap_entry(qts, 29, 0, rgb << 8);
        /* A status read pumps the engine: the colour map's damage is marked. */
        qtest_readl(qts, REG_HQ_STATUS);
        asked = g_get_monotonic_time();
        while (true) {
            g_assert_true(next_frame(v, &f));
            if ((lent ? v_gpu_px(v, &f, 5, 100) : v_px(v, &f, 5, 100)) ==
                rgb) {
                break;
            }
            v_release(v, &f);
        }
        lat[got] = g_get_monotonic_time() - asked;
        sum += lat[got++];
        v_release(v, &f);
    }
    t1 = g_get_monotonic_time();
    cpu1 = process_cpu_ns(qtest_pid(qts));
    qsort(lat, got, sizeof(double), cmp_double);
    fp = out ? fopen(out, "w") : stdout;
    g_assert_nonnull(fp);
    fprintf(fp, "sgi-mgras-lend-bench: mode=%s frames=%u wall_s=%.3f "
            "qemu_cpu_s=%.3f qemu_cpu_per_frame_us=%.1f lat_p50_us=%.0f "
            "lat_mean_us=%.0f lent=%" PRIu64 " cpu_frames=%" PRIu64 "\n",
            mode, got, (t1 - t0) / 1e6, (cpu1 - cpu0) / 1e9,
            (cpu1 - cpu0) / 1e3 / got, lat[got / 2], sum / got,
            mgras_qom_get_uint(qts, "x-test-lent-frames"),
            mgras_qom_get_uint(qts, "x-test-cpu-frames"));
    if (out) {
        fclose(fp);
    }
    v_close(v);
    finish(sock);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    qtest_gpu_software_default();
#ifndef _WIN32
    qtest_add_func("sgi-mgras-lend/gpu-failure-names-the-reason",
                   test_gpu_failure_names_the_reason);
#endif
    qtest_add_func("sgi-mgras-lend/lent-frame", test_lent_frame);
    qtest_add_func("sgi-mgras-lend/shared-memory-viewer",
                   test_shared_memory_viewer);
    qtest_add_func("sgi-mgras-lend/lent-frames-follow-draws",
                   test_lent_frames_follow_draws);
    qtest_add_func("sgi-mgras-lend/cpu-frames-follow-draws",
                   test_cpu_frames_follow_draws);
    qtest_add_func("sgi-mgras-lend/lent-frame-after-resume",
                   test_lent_frame_after_resume);
    qtest_add_func("sgi-mgras-lend/mode-change", test_mode_change);
    qtest_add_func("sgi-mgras-lend/reset-restores-the-mode",
                   test_reset_restores_the_mode);
    qtest_add_func("sgi-mgras-lend/lent-and-shared-memory-viewers",
                   test_lent_and_shared_memory_viewers);
    qtest_add_func("sgi-mgras-lend/lent-and-shared-memory-publish-once",
                   test_lent_and_shared_memory_publish_once);
    qtest_add_func("sgi-mgras-lend/overlay-composed",
                   test_overlay_composed_into_lent_frame);
    qtest_add_func("sgi-mgras-lend/global-gpu-realizes-on-si",
                   test_global_gpu_realizes_on_si);
    qtest_add_func("sgi-mgras-lend/reset-with-compose-out",
                   test_reset_with_compose_out);
    qtest_add_func("sgi-mgras-lend/quit-releases-gpu", test_quit_releases_gpu);
    qtest_add_func("sgi-mgras-lend/mode-grows-during-readback",
                   test_mode_grows_during_readback);
    qtest_add_func("sgi-mgras-lend/mode-shrinks-during-readback",
                   test_mode_shrinks_during_readback);
    qtest_add_func("sgi-mgras-lend/screendump-during-viewer-read",
                   test_screendump_during_viewer_read);
    qtest_add_func("sgi-mgras-lend/readback-leaves-main-loop-free",
                   test_readback_leaves_the_main_loop_free);
    if (g_getenv("SGI_MGRAS_LEND_BENCH")) {
        qtest_add_func("sgi-mgras-lend/bench", test_bench);
    }
    ret = g_test_run();
    shared_finish();
    return ret;
}
