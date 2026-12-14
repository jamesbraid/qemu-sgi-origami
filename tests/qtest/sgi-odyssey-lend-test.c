/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * x-gpu on the VPro: a viewer that imports GPU images is lent the engine's
 * frame, equal to the CPU path's, with no CPU scan-out (VULKAN_EXPORT).
 */
#include "qemu/osdep.h"
#include <sys/types.h>
#include "libqtest.h"
#include "prereq.h"
#include "gpu-prereq.h"
#include "qobject/qdict.h"
#define V_D3D12
#include "display-shm-viewer.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"
#include "sn0-user-image.h"

#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"
#define VPRO_SHORT 0x1b000000ULL
#define VPRO_PATH "/machine/module0/widget-11"
#define ODSY_BACKEND_SELECT 0x400000
#define ODSY_SWAP_ARM 0x10b4
#define ODSY_SWAP_ARM_BIT 0x01000000
#define ODSY_BACKEND_HDR(index, count) \
    (0x30000000u | ((uint32_t)(index) << 14) | (count))
#define ODSY_DISPMODE_RGB 0x009655a6u
#define WIDTH 1280
#define HEIGHT 1024
#define HEART_REGS 0x0ff00000ULL
#define MAILBOX 0x20004000ULL
#define UNCACHED(a) (0x9000000000000000ULL | (a))
#define GUEST_ENTRY 0x800
#define ODSY_FIFO 0x110000
#define MB_GO 0

static char *prom_path;
static QTestState *qts;

/* Whether an x-gpu VPro realizes here: it does not where no adapter opens. */
static bool gpu_available(void)
{
    return qtest_gpu_opens(NULL);
}

static bool need_gpu(void)
{
    if (!gpu_available()) {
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

static void backend_push(uint32_t word)
{
    qtest_writel(qts, VPRO_SHORT + ODSY_BACKEND_SELECT, word);
}

/* The screen as the X server programs it, with an identity colour table. */
static void display_identity(void)
{
    static const uint32_t pbj[] = {
        0x142000, 0x2000, WIDTH, HEIGHT, 0, 0, 0, 80, 0, 3,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(pbj); i++) {
        if (pbj[i]) {
            backend_push(ODSY_BACKEND_HDR(0x2800 + i, 1));
            backend_push(pbj[i]);
        }
    }
    backend_push(ODSY_BACKEND_HDR(0x2900, 1));
    backend_push(ODSY_DISPMODE_RGB);
    backend_push(ODSY_BACKEND_HDR(0x1a00, 0x600));
    for (uint32_t i = 0; i < 0x600; i++) {
        uint32_t v = i < 0x200 ? i >> 2 :
                     i < 0x400 ? ((i - 0x200) >> 1) + 0x80 :
                     (i - 0x300) + 0x100;

        backend_push(v << 20 | v << 10 | v);
    }
}

static void qom_set(const char *property, uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': %s, 'value': %u}}", VPRO_PATH, property, value);
}

static uint64_t qom_get(const char *property)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", VPRO_PATH,
                           property);
    uint64_t value;

    g_assert_true(qdict_haskey(rsp, "return"));
    value = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return value;
}

static void set_pixel(uint32_t x, uint32_t y, uint32_t colour)
{
    qom_set("x-test-pixel-x", x);
    qom_set("x-test-pixel-y", y);
    qom_set("x-test-pixel", (((colour >> 22) & 0xff) << 24) |
                            (((colour >> 12) & 0xff) << 16) |
                            (((colour >> 2) & 0xff) << 8));
}

/* The console's picture as 0x00RRGGBB, which makes the CPU scan-out. */
static uint32_t *screendump(const char *dir, uint32_t width, uint32_t height)
{
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    g_autofree char *data = NULL;
    uint32_t *px, w, h;
    unsigned maxval;
    int hdr_len = 0;
    gsize len;

    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'widget-11'}}", path);
    g_assert(g_file_get_contents(path, &data, &len, NULL));
    unlink(path);
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n%u\n%n", &w, &h, &maxval,
                           &hdr_len), >=, 3);
    g_assert_cmpuint(w, ==, width);
    g_assert_cmpuint(h, ==, height);
    px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t *p = (uint8_t *)data + hdr_len + i * 3;

        px[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
    return px;
}

static void assert_frame_matches_cpu(Viewer *v, const VFrame *f,
                                     const uint32_t *cpu, uint32_t width,
                                     uint32_t height, bool gpu)
{
#if !defined(_WIN32) && !defined(CONFIG_ANDROID_AHB) && !defined(CONFIG_DARWIN)
    const uint8_t *m = v_map(v, f->region, false);
    uint32_t stride = gpu ? v_region(v, f->region)->gstride :
                            v->head[f->head].stride;

    for (unsigned y = 0; y < height; y++) {
        const uint8_t *row = m + (size_t)y * stride;
        const uint32_t *cpu_row = cpu + (size_t)y * width;

        if (memcmp(row, cpu_row, (size_t)width * 4) == 0) {
            continue;
        }
        for (unsigned x = 0; x < width; x++) {
            g_assert_cmphex(ldl_le_p(row + x * 4) & 0xffffff, ==, cpu_row[x]);
        }
    }
#else
    for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < width; x++) {
            uint32_t px = gpu ? v_gpu_px(v, f, x, y) : v_px(v, f, x, y);

            g_assert_cmphex(px, ==, cpu[y * width + x]);
        }
    }
#endif
}

/*
 * A SAMPLE_NOW within a quarter refresh period of a sample shares it, and a
 * store made since is not in that sample: ask once the period is over.
 */
static bool next_frame_within(Viewer *v, VFrame *f, int ms)
{
    g_usleep(10 * 1000);
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, ms);
}

static bool next_frame(Viewer *v, VFrame *f)
{
    return next_frame_within(v, f, V_WAIT_MS);
}

static char *start_on(bool gpu)
{
    g_autofree char *dir = g_dir_make_tmp("odyssey-lend-XXXXXX", NULL);
    g_autofree char *args = NULL;
    char *sock = g_build_filename(dir, "dshm.sock", NULL);

    args = g_strdup_printf(
        "-M octane2 -m 256M -cpu %s -bios %s -display none -serial none "
        "-monitor none -global sgi-odyssey.x-gpu=%s "
        "-device display-shm,path=%s", OCTANE2_CPU, prom_path,
        gpu ? "on" : "off", sock);
    /* Set here, not in main(): gpu_available() would skip on an abort. */
    g_setenv("SGI_GPU_CLOSE_CHECK", "1", true);
    qts = qtest_init(args);
    display_identity();
    set_pixel(5, 100, 0x3ff00ff0);
    return sock;
}

static char *start(void)
{
    return start_on(true);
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

static void test_lent_frame(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    char *sock;
    uint64_t lent;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    g_assert_cmphex(v_gpu_px(v, &f, 5, 100), !=, 0);
    v_release(v, &f);

    /* Frames after that: lent from the GPU, none read to the CPU. */
    lent = qom_get("x-test-lent-frames");
    g_assert_cmpuint(lent, >=, 1);
    for (unsigned i = 0; i < 8; i++) {
        set_pixel(9 + i, 200, 0x2a55aa55 + (i << 12));
        g_assert_true(next_frame(v, &f));
        g_assert_cmphex(v_gpu_px(v, &f, 9 + i, 200), !=, 0);
        if (i < 7) {
            v_release(v, &f);
        }
    }
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >=, lent + 8);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), ==, 0);

    /* Whoever wants CPU pixels gets them, and they are the lent picture. */
    cpu = screendump(dir, WIDTH, HEIGHT);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, 1);
    assert_frame_matches_cpu(v, &f, cpu, WIDTH, HEIGHT, true);
    v_release(v, &f);
    v_close(v);
    finish(sock);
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
    g_setenv("SGI_GPU_TEST_READ_DELAY_MS", "240", true);
    sock = start();
    dir = g_path_get_dirname(sock);
    path = g_build_filename(dir, "dump.ppm", NULL);
    qtest_qmp_send(qts, "{'execute': 'screendump', 'arguments': "
                   "{'filename': %s, 'device': 'widget-11'}}", path);
    g_usleep(30 * 1000);
    t0 = g_get_monotonic_time();
    qtest_readl(qts, MAILBOX);
    g_assert_cmpint(g_get_monotonic_time() - t0, <, 80 * 1000);
    reply = qtest_qmp_receive(qts);
    g_assert_true(qdict_haskey(reply, "return"));
    qobject_unref(reply);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    unlink(path);
    g_unsetenv("SGI_GPU_TEST_READ_DELAY_MS");
    finish(sock);
}

/* A tap's update beside a viewer's read in flight shows the finished frame. */
static void test_tap_during_read(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    uint64_t hash = 0xcbf29ce484222325ull, tap;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    g_setenv("SGI_GPU_TEST_READ_DELAY_MS", "200", true);
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 1 });
    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-tap', 'value': true}}", VPRO_PATH);
    qtest_clock_step(qts, 40000000);
    qtest_clock_step(qts, 40000000);
    set_pixel(9, 200, 0x2a55aa55);
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    g_usleep(30 * 1000);
    /* The retrace's update waits for the read, then takes its frame. */
    qtest_clock_step(qts, 40000000);
    qtest_clock_step(qts, 40000000);
    tap = qom_get("x-test-tap-hash");
    g_assert_true(v_frame(v, &f, 6000));
    v_release(v, &f);
    cpu = screendump(dir, WIDTH, HEIGHT);
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) {
        hash = (hash ^ cpu[i]) * 0x100000001b3ull;
    }
    g_assert_cmphex(tap, ==, hash);
    v_close(v);
    g_unsetenv("SGI_GPU_TEST_READ_DELAY_MS");
    finish(sock);
}

/* A guest loop of command words: one zero word, then a pause, forever. */
static void build_store_loop(SN0Image *p)
{
    unsigned int at, wait, loop, pause;

    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, GUEST_ENTRY);
    p->pos = GUEST_ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li64(p, SN0_R_K0, UNCACHED(MAILBOX));
    sn0_emit_li64(p, SN0_R_S1, UNCACHED(VPRO_SHORT + ODSY_FIFO));
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_T0, MB_GO);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_patch_branch(p, at, wait);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_S1, SN0_R_ZERO, 0);
    sn0_emit_li(p, 11, 300);
    pause = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, 11, 11, 0xffff);
    at = sn0_emit_branch(p, SN0_OPC_BNE, 11, SN0_R_ZERO);
    sn0_patch_branch(p, at, pause);
    at = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, at, loop);
}

/*
 * The processor stores command words without the big lock while the main
 * thread lends frames to the viewer: the two must never meet in the engine.
 */
static void test_stores_beside_lent_frames(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    char *sock;
    unsigned lent_frames = 0;
    SgiWait w;
    Viewer *v;
    VFrame f;

    if (!qtest_has_accel("tcg") || !need_gpu()) {
        return;
    }
    dir = g_dir_make_tmp("odyssey-lend-XXXXXX", NULL);
    sock = g_build_filename(dir, "dshm.sock", NULL);
    build_store_loop(image);
    path = sn0_image_write(image, "odyssey-lend-stores");
    qts = qtest_initf("-M octane2 -m 256M -cpu %s -bios %s "
                      "-accel tcg,thread=multi -S -display none "
                      "-global sgi-odyssey.x-gpu=on "
                      "-device display-shm,path=%s", OCTANE2_CPU, path, sock);
    unlink(path);
    /* Memory bank 0 present, as the HEART CPU test configures it. */
    qtest_writel(qts, HEART_REGS + 0x20, 0x80070000);
    display_identity();
    qtest_writel(qts, MAILBOX + MB_GO, 1);
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);
    sgi_wait_start(&w, "concurrent fast stores and lent frames");
    while (lent_frames < 40 || qom_get("x-test-fast-stores") < 2000) {
        if (next_frame_within(v, &f, 2000)) {
            lent_frames++;
            v_release(v, &f);
        }
        g_assert_true(sgi_wait_continue(&w, 0));
    }
    /* A refusal is the engine meeting a lend call: a frame lost. */
    g_assert_cmpuint(qom_get("x-test-fast-stores"), >, 0);
    g_assert_cmpuint(qom_get("x-test-refused"), ==, 0);
    v_close(v);
    finish(sock);
}

/*
 * A lent compose waits for none of the board's queue: a changed picture reaches
 * the viewer while a slice is held, and the board going idle brings one more.
 */
static void test_lent_frame_beside_a_held_slice(void)
{
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);
    qom_set("x-test-hold-slice-ms", 4000);
    /* A command word opens the held slice. */
    qtest_writel(qts, VPRO_SHORT + ODSY_FIFO, 0);
    for (unsigned i = 0; i < 3; i++) {
        set_pixel(9 + i, 200, 0x2a55aa55 + (i << 12));
        g_assert_true(next_frame_within(v, &f, 1000));
        v_release(v, &f);
    }
    /* The board goes idle: settle the released slice before sampling. */
    qom_set("x-test-hold-slice-ms", 0);
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-device-fence', 'value': true}}", VPRO_PATH);
    g_assert_true(next_frame_within(v, &f, 3000));
    v_release(v, &f);
    v_close(v);
    finish(sock);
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

/*
 * A plain request waits for a change, as a viewer that follows the guest does:
 * each pixel stored while the board is busy must bring a frame by itself.
 */
static void test_cpu_frames_beside_a_held_slice(void)
{
    static const uint32_t colour[] = { 0x3ff00000, 0x000ffc00, 0x000003ff };
    static const uint32_t shown[] = { 0xff0000, 0x00ff00, 0x0000ff };
    char *sock = start_on(false);
    Viewer *v = v_open(sock, (VOpts) { .credit = 1 });
    VFrame f;

    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    qom_set("x-test-hold-slice-ms", 4000);
    qtest_writel(qts, VPRO_SHORT + ODSY_FIFO, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(colour); i++) {
        uint64_t seen = f.serial;

        set_pixel(9 + i, 200, colour[i]);
        v_request(v, 0, DSHM_REQ_FRAME, seen, 0, 0);
        g_assert_true(frame_on_retraces(v, &f));
        g_assert_cmpuint(f.serial, >, seen);
        g_assert_cmphex(v_px(v, &f, 9 + i, 200), ==, shown[i]);
        v_release(v, &f);
    }
    qom_set("x-test-hold-slice-ms", 0);
    v_close(v);
    finish(sock);
}

/* QEMU exits through the GPU release; a viewer's frame outlives it. */
static void test_quit_releases_gpu(void)
{
    char *sock;
    uint32_t px;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    px = v_gpu_px(v, &f, 5, 100);
    g_assert_cmphex(px, !=, 0);
    qtest_qmp_assert_success(qts, "{'execute': 'quit'}");
    /* Dies on signal 6 if the release did not run or the GPU stayed in use. */
    qtest_wait_qemu(qts);
    g_assert_cmphex(v_gpu_px(v, &f, 5, 100), ==, px);
    v_close(v);
    finish(sock);
}

/* A VM that never started releases from the shutdown notifier. */
static void test_quit_while_stopped(void)
{
    g_autofree char *dir = g_dir_make_tmp("odyssey-lend-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "dshm.sock", NULL);
    g_autofree char *args = NULL;

    if (!need_gpu()) {
        return;
    }
    args = g_strdup_printf(
        "-M octane2 -m 256M -cpu %s -bios %s -display none -serial none "
        "-monitor none -global sgi-odyssey.x-gpu=on -S "
        "-device display-shm,path=%s", OCTANE2_CPU, prom_path, sock);
    g_setenv("SGI_GPU_CLOSE_CHECK", "1", true);
    qts = qtest_init(args);
    qtest_qmp_assert_success(qts, "{'execute': 'quit'}");
    qtest_wait_qemu(qts);
    qtest_quit(qts);
    qts = NULL;
    g_unlink(sock);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * With x-gpu on, a tap beside a shared-memory viewer takes each retrace's
 * picture, which is the one the viewer and the console show.
 */
static void test_tap_beside_viewer(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    uint64_t hash = 0xcbf29ce484222325ull;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 1 });
    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    g_assert_cmpuint(qom_get("x-test-tap-frames"), ==, 0);

    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-tap', 'value': true}}", VPRO_PATH);
    set_pixel(9, 200, 0x2a55aa55);
    qtest_clock_step(qts, 40000000);
    g_assert_cmpuint(qom_get("x-test-tap-frames"), >=, 2);
    g_assert_true(next_frame(v, &f));
    cpu = screendump(dir, WIDTH, HEIGHT);
    for (size_t i = 0; i < (size_t)WIDTH * HEIGHT; i++) {
        hash = (hash ^ cpu[i]) * 0x100000001b3ull;
    }
    g_assert_cmphex(qom_get("x-test-tap-hash"), ==, hash);
    g_assert_cmphex(v_px(v, &f, 9, 200), ==, cpu[200 * WIDTH + 9]);
    v_release(v, &f);
    v_close(v);
    finish(sock);
}

/* Make the screen w by h, as the X server does on a video mode change. */
static void set_size(uint32_t w, uint32_t h)
{
    backend_push(ODSY_BACKEND_HDR(0x2802, 5));
    backend_push(w);
    backend_push(h);
    for (int i = 0; i < 3; i++) {
        backend_push(0);
    }
    /* The frame's width in 16-pixel tiles. */
    backend_push(ODSY_BACKEND_HDR(0x2807, 1));
    backend_push((w + 15) / 16);
}

/* Frames until the viewer's head is w by h and a frame comes at that size. */
static void wait_for_size(Viewer *v, uint32_t w, uint32_t h)
{
    VFrame f;

    for (unsigned i = 0; i < 40; i++) {
        if (next_frame_within(v, &f, 300)) {
            v_release(v, &f);
            if (v->head[0].width == w && v->head[0].height == h) {
                return;
            }
        }
    }
    g_assert_not_reached();
}

/* The video mode changes under a lent viewer: new images, no stop. */
static void test_mode_change(void)
{
    g_autofree char *dir = NULL;
    char *sock;
    Viewer *v;
    VFrame f;
    QDict *rsp;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);
    set_size(1024, 768);
    wait_for_size(v, 1024, 768);
    set_size(1600, 1200);
    wait_for_size(v, 1600, 1200);
    set_size(1280, 1024);
    wait_for_size(v, 1280, 1024);
    rsp = qtest_qmp(qts, "{'execute': 'query-status'}");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(rsp, "return"), "status"),
                    !=, "internal-error");
    qobject_unref(rsp);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), ==, 0);
    v_close(v);
    finish(sock);
}

/* 800 pixels sit in 832-word rows: several rows show a wrong stride. */
static void test_stride_at_width_800(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    unsigned rows = 0, last_row = ~0u;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);
    set_size(800, 600);
    wait_for_size(v, 800, 600);
    for (unsigned k = 0; k < 8; k++) {
        set_pixel(16 * k + 3, 16 * k + 5, 0x3ff00ff0 - k * 0x1111);
    }
    g_assert_true(next_frame(v, &f));
    g_assert_cmpuint(v->head[0].width, ==, 800);
    cpu = screendump(dir, 800, 600);
    assert_frame_matches_cpu(v, &f, cpu, 800, 600, true);
    for (unsigned y = 0; y < 600; y++) {
        bool seen = false;

        for (unsigned x = 0; x < 800; x++) {
            seen |= cpu[y * 800 + x] != 0;
        }
        if (seen && y / 16 != last_row) {
            rows++;
            last_row = y / 16;
        }
    }
    g_assert_cmpuint(rows, >=, 4);
    v_release(v, &f);
    v_close(v);
    finish(sock);
}

/* A swap latching with the engine idle must still reach the viewer. */
static void test_swap_on_idle_engine(void)
{
    char *sock;
    uint64_t lent;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        finish(sock);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);
    /* The round trip lets a sample start before the store. */
    lent = qom_get("x-test-lent-frames");
    qtest_writel(qts, VPRO_SHORT + ODSY_SWAP_ARM, ODSY_SWAP_ARM_BIT);
    g_assert_true(next_frame(v, &f));
    v_release(v, &f);
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >, lent);
    lent = qom_get("x-test-lent-frames");
    qtest_clock_step(qts, 100 * 1000 * 1000);
    g_assert_true(next_frame(v, &f));
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >, lent);
    v_release(v, &f);
    v_close(v);
    finish(sock);
}

/* A viewer on shared memory is not lent anything: it gets the CPU frame. */
static void test_shared_memory_viewer(void)
{
    g_autofree char *dir = NULL;
    g_autofree uint32_t *cpu = NULL;
    char *sock;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    dir = g_path_get_dirname(sock);
    v = v_open(sock, (VOpts) { .credit = 1 });
    g_assert_true(next_frame(v, &f));
    cpu = screendump(dir, WIDTH, HEIGHT);
    g_assert_cmpuint(qom_get("x-test-lent-frames"), ==, 0);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, 1);
    assert_frame_matches_cpu(v, &f, cpu, WIDTH, HEIGHT, false);
    v_release(v, &f);
    v_close(v);
    finish(sock);
}

/*
 * SGI_ODYSSEY_LEND_CHECKPOINT=FILE: a replay's saved state, the lent frame
 * against the screendump.
 */
static void test_checkpoint_frame(void)
{
    const char *file = g_getenv("SGI_ODYSSEY_LEND_CHECKPOINT");
    g_autofree char *dir = g_dir_make_tmp("odyssey-lend-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "dshm.sock", NULL);
    g_autofree char *prom = NULL, *uri = NULL;
    g_autofree char *args = NULL;
    g_autofree uint8_t *image = g_malloc0(879312);
    g_autofree char *ppm = NULL;
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    g_autofree char *want = NULL, *got = NULL;
    g_autoptr(GString) lent = g_string_new(NULL);
    gsize len;
    Viewer *v;
    VFrame f;
    int fd;

    if (!need_gpu()) {
        return;
    }
    fd = g_file_open_tmp("sgi-odyssey-lend-prom-XXXXXX", &prom, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, 879312), ==, 879312);
    close(fd);
    args = g_strdup_printf(
        "-M octane2 -cpu R12000 -smp 1 -m 256M -S -serial null "
        "-device sgi-odyssey,slot=widget-11,product=v12 -bios %s "
        "-global sgi-odyssey.x-gpu=on -device display-shm,path=%s "
        "-incoming defer", prom, sock);
    qts = qtest_init(args);
    uri = g_strdup_printf("file:%s", file);
    qtest_qmp_assert_success(qts, "{'execute': 'migrate-incoming', "
                             "'arguments': {'uri': %s}}", uri);
    sgi_wait_migration(qts, "completed");
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    g_assert_cmpuint(v_region(v, f.region)->storage, ==, V_GPU_CLASS);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), ==, 0);
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >=, 1);
    /* The lent frame as a PPM, byte for byte what a screendump writes. */
    g_string_append_printf(lent, "P6\n%u %u\n255\n", WIDTH, HEIGHT);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint32_t px = v_gpu_px(v, &f, x, y);

            g_string_append_c(lent, px >> 16);
            g_string_append_c(lent, px >> 8);
            g_string_append_c(lent, px);
        }
    }
    got = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)lent->str,
                                      lent->len);
    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'widget-11'}}", path);
    g_assert(g_file_get_contents(path, &ppm, &len, NULL));
    want = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)ppm, len);
    printf("sgi-odyssey-lend-checkpoint: screendump sha256 %s lent sha256 %s\n",
           want, got);
    g_assert_cmpstr(got, ==, want);
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
    qts = NULL;
    unlink(path);
    unlink(prom);
    g_unlink(sock);
    g_rmdir(dir);
}

/*
 * SGI_ODYSSEY_LEND_ATTACH=SOCKET: lent frames from a run's -device
 * display-shm; SGI_ODYSSEY_LEND_PPM saves the last.
 */
static void test_attach(void)
{
    const char *sock = g_getenv("SGI_ODYSSEY_LEND_ATTACH");
    const char *secs = g_getenv("SGI_ODYSSEY_LEND_SECONDS");
    const char *out = g_getenv("SGI_ODYSSEY_LEND_PPM");
    int64_t end;
    unsigned frames = 0, lent = 0, w, h;
    uint64_t seen = 0;
    g_autoptr(GString) ppm = g_string_new(NULL);
    Viewer *v;
    VFrame f = { };
    bool gpu = false;

    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    end = g_get_monotonic_time() + (secs ? atoi(secs) : 10) * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < end) {
        VFrame next;

        v_request(v, 0, DSHM_REQ_FRAME, seen, 0, 0);
        if (!v_frame(v, &next, 1000)) {
            continue;
        }
        if (frames) {
            v_release(v, &f);
        }
        f = next;
        seen = f.serial;
        gpu = v_region(v, f.region)->storage == V_GPU_CLASS;
        lent += gpu;
        frames++;
    }
    g_assert_cmpuint(frames, >, 0);
    w = v->head[0].width;
    h = v->head[0].height;
    printf("sgi-odyssey-lend-attach: %u frames in %s s, %u of them lent, "
           "last %ux%u %s\n", frames, secs ? secs : "10", lent, w, h,
           gpu ? "lent" : "shared memory");
    if (out) {
        g_string_append_printf(ppm, "P6\n%u %u\n255\n", w, h);
        for (unsigned y = 0; y < h; y++) {
            for (unsigned x = 0; x < w; x++) {
                uint32_t px = gpu ? v_gpu_px(v, &f, x, y) : v_px(v, &f, x, y);

                g_string_append_c(ppm, px >> 16);
                g_string_append_c(ppm, px >> 8);
                g_string_append_c(ppm, px);
            }
        }
        g_assert_true(g_file_set_contents(out, ppm->str, ppm->len, NULL));
    }
    v_release(v, &f);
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

/* SGI_ODYSSEY_LEND_BENCH=gpu|shm: frame time and QEMU CPU, lent or copied. */
static void test_bench(void)
{
    const char *mode = g_getenv("SGI_ODYSSEY_LEND_BENCH");
    const char *out = g_getenv("SGI_ODYSSEY_LEND_BENCH_OUT");
    const char *count = g_getenv("SGI_ODYSSEY_LEND_BENCH_FRAMES");
    unsigned frames = count ? atoi(count) : 500, got = 0;
    double sum = 0;
    bool gpu = mode && !strcmp(mode, "gpu");
    g_autofree double *lat = g_new(double, frames);
    char *sock;
    uint64_t cpu0, cpu1;
    int64_t t0, t1;
    Viewer *v;
    VFrame f;
    FILE *fp;

    if (!need_gpu()) {
        return;
    }
    sock = start();
    v = v_open(sock, gpu ? (VOpts) { .credit = 2, .dmabuf = true,
                                     .storage1 = V_GPU_CLASS } :
                           (VOpts) { .credit = 2 });
    g_assert_true(next_frame(v, &f));
    g_assert_cmpuint(v_region(v, f.region)->storage == V_GPU_CLASS, ==, gpu);
    v_release(v, &f);
    cpu0 = process_cpu_ns(qtest_pid(qts));
    t0 = g_get_monotonic_time();
    for (unsigned i = 0; i < frames; i++) {
        unsigned x = i % WIDTH, y = 200 + i % 500;
        int64_t asked;

        set_pixel(x, y, 0x2a55aa55 + i * 0x1111);
        asked = g_get_monotonic_time();
        g_assert_true(next_frame(v, &f));
        lat[got] = g_get_monotonic_time() - asked;
        sum += lat[got++];
        /* Each frame's pixel is new, so a stale frame shows black there. */
        g_assert_cmphex(gpu ? v_gpu_px(v, &f, x, y) : v_px(v, &f, x, y), !=,
                        0);
        v_release(v, &f);
    }
    t1 = g_get_monotonic_time();
    cpu1 = process_cpu_ns(qtest_pid(qts));
    qsort(lat, got, sizeof(double), cmp_double);
    fp = out ? fopen(out, "w") : stdout;
    g_assert_nonnull(fp);
    fprintf(fp, "sgi-odyssey-lend-bench: mode=%s frames=%u wall_s=%.3f "
            "qemu_cpu_s=%.3f qemu_cpu_per_frame_us=%.1f lat_p50_us=%.0f "
            "lat_mean_us=%.0f lent=%" PRIu64 " cpu_frames=%" PRIu64 "\n",
            mode, got, (t1 - t0) / 1e6, (cpu1 - cpu0) / 1e9,
            (cpu1 - cpu0) / 1e3 / got, lat[got / 2],
            sum / got, qom_get("x-test-lent-frames"),
            qom_get("x-test-cpu-frames"));
    if (out) {
        fclose(fp);
    }
    v_close(v);
    finish(sock);
}

int main(int argc, char **argv)
{
    const uint8_t erased[] = { 0xff, 0xff, 0xff, 0xff };
    int fd, ret;

    g_test_init(&argc, &argv, NULL);
    fd = g_file_open_tmp("sgi-odyssey-lend-prom-XXXXXX", &prom_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, erased, sizeof(erased)), ==, sizeof(erased));
    close(fd);
    qtest_add_func("sgi-odyssey-lend/lent-frame", test_lent_frame);
    qtest_add_func("sgi-odyssey-lend/quit-releases-gpu",
                   test_quit_releases_gpu);
    qtest_add_func("sgi-odyssey-lend/quit-while-stopped",
                   test_quit_while_stopped);
    qtest_add_func("sgi-odyssey-lend/tap-beside-viewer",
                   test_tap_beside_viewer);
    qtest_add_func("sgi-odyssey-lend/shared-memory-viewer",
                   test_shared_memory_viewer);
    qtest_add_func("sgi-odyssey-lend/mode-change", test_mode_change);
    qtest_add_func("sgi-odyssey-lend/tap-during-read", test_tap_during_read);
    qtest_add_func("sgi-odyssey-lend/readback-leaves-main-loop-free",
                   test_readback_leaves_the_main_loop_free);
    qtest_add_func("sgi-odyssey-lend/stride-at-width-800",
                   test_stride_at_width_800);
    qtest_add_func("sgi-odyssey-lend/swap-on-idle-engine",
                   test_swap_on_idle_engine);
    qtest_add_func("sgi-odyssey-lend/stores-beside-lent-frames",
                   test_stores_beside_lent_frames);
    qtest_add_func("sgi-odyssey-lend/lent-frame-beside-a-held-slice",
                   test_lent_frame_beside_a_held_slice);
    qtest_add_func("sgi-odyssey-lend/cpu-frames-beside-a-held-slice",
                   test_cpu_frames_beside_a_held_slice);
    if (g_getenv("SGI_ODYSSEY_LEND_BENCH")) {
        qtest_add_func("sgi-odyssey-lend/bench", test_bench);
    }
    if (g_getenv("SGI_ODYSSEY_LEND_ATTACH")) {
        qtest_add_func("sgi-odyssey-lend/attach", test_attach);
    }
    if (g_getenv("SGI_ODYSSEY_LEND_CHECKPOINT")) {
        qtest_add_func("sgi-odyssey-lend/checkpoint-frame",
                       test_checkpoint_frame);
    }
    ret = g_test_run();
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
    return ret;
}
