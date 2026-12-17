/* SPDX-License-Identifier: BSD-3-Clause */
/* x-gpu on KONA: a GPU viewer is lent the engine's frame, no CPU scan-out. */
#include "qemu/osdep.h"
#include <sys/types.h>
#include "libqtest.h"
#include "prereq.h"
#include "gpu-prereq.h"
#include "qobject/qdict.h"
#define V_D3D12
#include "display-shm-viewer.h"
#include "sgi-migrate.h"
#include "sgi-test.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_BASE (SPACE_IO + (uint64_t)11 * SMALL_WINDOW_SIZE)
#define REG_TEXTPORT (KONA_BASE + 0xc10000)
#define KONA_PATH "/machine/module0/kona0"
#define WIDTH 1280
#define HEIGHT 1024

#define MACHINE_CPU_ARGS \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M " \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9"
#define MACHINE_ARGS MACHINE_CPU_ARGS ",x-gpu=on"

/* Start the machine on the default CPU store, without a GPU. */
static bool cpu_store;

static QTestState *qts;
static QTestState *shared_gpu_qts;
static char *shared_gpu_sock;
static bool shared_overlay_on;
static bool no_export;

/* Whether an x-gpu KONA realizes here: it does not where no adapter opens. */
static bool gpu_available(void)
{
    return qtest_gpu_opens(NULL);
}

static bool need_gpu(void)
{
    static int available = -1;

    /* Probe once per process rather than reopening the adapter per test. */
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

static uint64_t qom_get(const char *property)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", KONA_PATH,
                           property);
    uint64_t value;

    g_assert_true(qdict_haskey(rsp, "return"));
    value = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return value;
}

static void textport(uint32_t selector, const uint32_t *args, unsigned argc)
{
    qtest_writel(qts, REG_TEXTPORT, 1);
    qtest_writel(qts, REG_TEXTPORT, selector);
    for (unsigned i = 0; i < argc; i++) {
        qtest_writel(qts, REG_TEXTPORT, args[i]);
    }
}

/* Colour map entry 1 is c (0x00RRGGBB) and a point of it at wire (x, y). */
static void point(uint32_t x, uint32_t y, uint32_t c)
{
    textport(0x3, (uint32_t[]){ 1, (c >> 16 & 0xff) << 2,
                                (c >> 8 & 0xff) << 2, (c & 0xff) << 2 }, 4);
    textport(0x2, (uint32_t[]){ 1 }, 1);
    textport(0x6, (uint32_t[]){ x, y }, 2);
    /* The worker runs the stores behind the call: wait for the point. */
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': 'x-test-device-fence', 'value': true}}", KONA_PATH);
}

/* The display line of a wire y, which counts upward. */
static unsigned line_of(unsigned y)
{
    return HEIGHT - 1 - y;
}

/* The console's PPM dump, which makes the CPU scan-out. */
static char *screendump_ppm(const char *dir, int *hdr_len)
{
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    char *data = NULL;
    uint32_t w, h;
    unsigned maxval;
    gsize len;

    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'kona0'}}", path);
    g_assert(g_file_get_contents(path, &data, &len, NULL));
    unlink(path);
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n%u\n%n", &w, &h, &maxval,
                           hdr_len), >=, 3);
    g_assert_cmpuint(w, ==, WIDTH);
    g_assert_cmpuint(h, ==, HEIGHT);
    g_assert_cmpuint(len, ==, (gsize)*hdr_len + (size_t)WIDTH * HEIGHT * 3);
    return data;
}

static void assert_frame_matches_ppm(Viewer *v, const VFrame *f, bool gpu,
                                     const uint8_t *ppm_rgb)
{
#if !defined(_WIN32) && !defined(CONFIG_ANDROID_AHB) && !defined(CONFIG_DARWIN)
    const uint8_t *m = v_map(v, f->region, false);
    uint32_t stride = gpu ? v_region(v, f->region)->gstride :
                            v->head[f->head].stride;

    for (unsigned y = 0; y < HEIGHT; y++) {
        const uint8_t *row = m + (size_t)y * stride;
        const uint8_t *rgb = ppm_rgb + (size_t)y * WIDTH * 3;

        for (unsigned x = 0; x < WIDTH; x++) {
            if (row[x * 4 + 2] != rgb[x * 3] ||
                row[x * 4 + 1] != rgb[x * 3 + 1] ||
                row[x * 4] != rgb[x * 3 + 2]) {
                g_assert_cmphex(row[x * 4 + 2] << 16 | row[x * 4 + 1] << 8 |
                                row[x * 4], ==,
                                rgb[x * 3] << 16 | rgb[x * 3 + 1] << 8 |
                                rgb[x * 3 + 2]);
            }
        }
    }
#else
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            const uint8_t *rgb = ppm_rgb + ((size_t)y * WIDTH + x) * 3;
            uint32_t px = gpu ? v_gpu_px(v, f, x, y) : v_px(v, f, x, y);

            g_assert_cmphex(px, ==,
                            rgb[0] << 16 | rgb[1] << 8 | rgb[2]);
        }
    }
#endif
}

/* The next frame, as a running machine's viewer gets it, at a retrace. */
static uint64_t seen;

static bool next_frame(Viewer *v, VFrame *f)
{
    v_request(v, 0, DSHM_REQ_FRAME, seen, 0, seen ? 0 : DSHM_REQ_SAMPLE_NOW);
    for (unsigned i = 0; i < 5000; i++) {
        qtest_clock_step(qts, 20 * 1000 * 1000);
        if (v_frame(v, f, 1)) {
            seen = f->serial;
            return true;
        }
    }
    return false;
}

static char *start(void)
{
    g_autofree char *dir = g_dir_make_tmp("kona-lend-XXXXXX", NULL);
    g_autofree char *args = NULL;
    char *sock = g_build_filename(dir, "dshm.sock", NULL);

    args = g_strdup_printf("%s -device display-shm,path=%s",
                           cpu_store ? MACHINE_CPU_ARGS : MACHINE_ARGS, sock);
    /* Set here, not in main(): gpu_available() would skip on an abort. */
    g_setenv("SGI_GPU_CLOSE_CHECK", "1", true);
    qts = qtest_init(args);
    seen = 0;
    point(100, 50, 0xff0000);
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

static void overlay_set(const char *property, uint32_t value);

static char *start_shared_gpu(void)
{
    if (!shared_gpu_qts) {
        shared_gpu_sock = start();
        shared_gpu_qts = qts;
    } else {
        qts = shared_gpu_qts;
        qtest_system_reset(qts);
        if (shared_overlay_on) {
            overlay_set("x-test-overlay-enable", 0);
        }
        seen = 0;
        point(100, 50, 0xff0000);
    }
    return shared_gpu_sock;
}

/*
 * On the CPU store a viewer that waits to be told of changes keeps getting
 * frames. The retrace used to set the head stale without marking the
 * scan-out, and a store marks only a head that is not stale, so after the
 * first frame nothing woke display-shm again.
 */
static void test_cpu_viewer_keeps_getting_frames(void)
{
    char *sock;
    Viewer *v;
    VFrame f;

    cpu_store = true;
    sock = start();
    v = v_open(sock, (VOpts) { .credit = 2 });
    for (unsigned i = 0; i < 6; i++) {
        point(100 + i, 50, 0x40a0e0 + i);
        g_assert_true(next_frame(v, &f));
        v_release(v, &f);
    }
    v_close(v);
    finish(sock);
    cpu_store = false;
}

static void test_lent_frame(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *ppm = NULL;
    char *sock;
    uint64_t lent, cpu0;
    int hdr_len = 0;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = start_shared_gpu();
    dir = g_path_get_dirname(sock);
    cpu0 = qom_get("x-test-cpu-frames");
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        no_export = true;
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    g_assert_cmphex(v_gpu_px(v, &f, 100, line_of(50)), ==, 0xff0000);
    v_release(v, &f);

    /* Frames after that: lent from the GPU, none read to the CPU. */
    lent = qom_get("x-test-lent-frames");
    g_assert_cmpuint(lent, >=, 1);
    for (unsigned i = 0; i < 8; i++) {
        point(200 + i, 300, 0x40a0e0 + i);
        g_assert_true(next_frame(v, &f));
        if (i < 7) {
            v_release(v, &f);
        }
    }
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >=, lent + 4);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), ==, cpu0);

    /* The engine draws behind its stores; wait for the last point, then diff. */
    for (unsigned tries = 0;
         v_gpu_px(v, &f, 207, line_of(300)) != 0x40a0e0 + 7; tries++) {
        g_assert_cmpuint(tries, <, 100);
        v_release(v, &f);
        g_assert_true(next_frame(v, &f));
    }
    ppm = screendump_ppm(dir, &hdr_len);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, cpu0 + 1);
    assert_frame_matches_ppm(v, &f, true, (const uint8_t *)ppm + hdr_len);
    v_release(v, &f);
    v_close(v);
}

/* A shared-memory viewer is lent nothing; a lent one joining later is. */
static void test_shared_memory_viewer(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *ppm = NULL;
    char *sock;
    uint64_t lent0, cpu0;
    int hdr_len = 0;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    sock = start_shared_gpu();
    dir = g_path_get_dirname(sock);
    lent0 = qom_get("x-test-lent-frames");
    cpu0 = qom_get("x-test-cpu-frames");
    v = v_open(sock, (VOpts) { .credit = 1 });
    g_assert_true(next_frame(v, &f));
    ppm = screendump_ppm(dir, &hdr_len);
    g_assert_cmpuint(qom_get("x-test-lent-frames"), ==, lent0);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, cpu0 + 1);
    assert_frame_matches_ppm(v, &f, false, (const uint8_t *)ppm + hdr_len);
    v_release(v, &f);
    v_close(v);

    /* A lent viewer that joins later gets the picture with no new store. */
    seen = 0;
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage == V_GPU_CLASS) {
        g_assert_cmphex(v_gpu_px(v, &f, 100, line_of(50)), ==, 0xff0000);
        g_assert_cmpuint(qom_get("x-test-lent-frames"), >=, lent0 + 1);
    }
    v_release(v, &f);
    v_close(v);
}

static void overlay_set(const char *property, uint32_t value)
{
    qtest_qmp_assert_success(qts,
        "{'execute': 'qom-set', 'arguments': {'path': %s, "
        "'property': %s, 'value': %u}}", KONA_PATH, property, value);
}

/* Frames until one is in GPU or shared-memory storage and satisfies ok. */
static bool frame_until(Viewer *v, VFrame *f, bool gpu,
                        bool (*ok)(Viewer *, const VFrame *, bool))
{
    for (unsigned i = 0; i < 100; i++) {
        if (!next_frame(v, f)) {
            return false;
        }
        if ((v_region(v, f->region)->storage == V_GPU_CLASS) == gpu &&
            ok(v, f, gpu)) {
            return true;
        }
        v_release(v, f);
    }
    return false;
}

static uint32_t px(Viewer *v, const VFrame *f, bool gpu, unsigned x, unsigned y)
{
    return gpu ? v_gpu_px(v, f, x, y) : v_px(v, f, x, y);
}

/* The window's pixel (frame x 1, y 1, red 0x7f) and the point drawn after. */
static bool shows_window(Viewer *v, const VFrame *f, bool gpu)
{
    return px(v, f, gpu, 101, 21) == 0x7f0101 &&
           px(v, f, gpu, 300, line_of(400)) == 0x40a0e0;
}

static bool shows_second_point(Viewer *v, const VFrame *f, bool gpu)
{
    return shows_window(v, f, gpu) &&
           px(v, f, gpu, 301, line_of(400)) == 0x40a0e0;
}

static bool shows_graphics(Viewer *v, const VFrame *f, bool gpu)
{
    return px(v, f, gpu, 101, 21) == 0 &&
           px(v, f, gpu, 300, line_of(400)) == 0x40a0e0;
}

/* A window turned on is composed into the lent frames, which keep coming. */
static void test_overlay_window(void)
{
    char *sock;
    uint64_t lent;
    Viewer *v;
    VFrame f;

    if (!need_lent()) {
        return;
    }
    sock = start_shared_gpu();
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        no_export = true;
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    v_release(v, &f);

    /* Window A over (100, 20): drawn into the lent frame. */
    if (!shared_overlay_on) {
        qtest_qmp_assert_success(qts,
            "{'execute': 'qom-set', 'arguments': {'path': %s, "
            "'property': 'x-test-overlay', 'value': true}}", KONA_PATH);
        shared_overlay_on = true;
    }
    lent = qom_get("x-test-lent-frames");
    overlay_set("x-test-overlay-colour", 0x7f);
    overlay_set("x-test-overlay-left", 100);
    overlay_set("x-test-overlay-right", 116);
    overlay_set("x-test-overlay-top", 20);
    overlay_set("x-test-overlay-bottom", 28);
    overlay_set("x-test-overlay-enable", 1);
    point(300, 400, 0x40a0e0);
    g_assert_true(frame_until(v, &f, true, shows_window));
    g_assert_cmpuint(qom_get("x-test-lent-frames"), >, lent);
    v_release(v, &f);

    /* Frames keep updating while it is on. */
    point(301, 400, 0x40a0e0);
    g_assert_true(frame_until(v, &f, true, shows_second_point));
    v_release(v, &f);

    /* Off: the graphics under the window are back. */
    overlay_set("x-test-overlay-enable", 0);
    g_assert_true(frame_until(v, &f, true, shows_graphics));
    v_release(v, &f);
    v_close(v);
}

/* SGI_KONA_LEND_CHECKPOINT=FILE: a replay's state, lent frame vs screendump. */
static void test_checkpoint_frame(void)
{
    const char *file = g_getenv("SGI_KONA_LEND_CHECKPOINT");
    g_autofree char *dir = g_dir_make_tmp("kona-lend-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "dshm.sock", NULL);
    g_autofree char *uri = NULL, *args = NULL, *ppm = NULL;
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    g_autofree char *want = NULL, *got = NULL;
    g_autoptr(GString) lent = g_string_new(NULL);
    gsize len;
    Viewer *v;
    VFrame f;

    if (!need_gpu()) {
        return;
    }
    args = g_strdup_printf(
        "-M origin2000,x-uncatalogued-graphics=on -smp 8 -m 2G "
        "-device sgi-kona,id=kona0,slot=io4,x-gpu=on "
        "-device display-shm,path=%s -incoming defer", sock);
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
#if !defined(_WIN32) && !defined(CONFIG_ANDROID_AHB) && !defined(CONFIG_DARWIN)
    {
        const uint8_t *m = v_map(v, f.region, false);
        uint32_t stride = v_region(v, f.region)->gstride;
        size_t hdr = lent->len;

        g_string_set_size(lent, hdr + (size_t)WIDTH * HEIGHT * 3);
        for (unsigned y = 0; y < HEIGHT; y++) {
            const uint8_t *row = m + (size_t)y * stride;
            uint8_t *dst = (uint8_t *)lent->str + hdr + (size_t)y * WIDTH * 3;

            for (unsigned x = 0; x < WIDTH; x++) {
                dst[x * 3] = row[x * 4 + 2];
                dst[x * 3 + 1] = row[x * 4 + 1];
                dst[x * 3 + 2] = row[x * 4];
            }
        }
    }
#else
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            uint32_t px = v_gpu_px(v, &f, x, y);

            g_string_append_c(lent, px >> 16);
            g_string_append_c(lent, px >> 8);
            g_string_append_c(lent, px);
        }
    }
#endif
    got = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)lent->str,
                                      lent->len);
    qtest_qmp_assert_success(qts,
        "{'execute': 'screendump', 'arguments': {'filename': %s, "
        "'device': 'kona0'}}", path);
    g_assert(g_file_get_contents(path, &ppm, &len, NULL));
    want = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)ppm, len);
    printf("sgi-kona-lend-checkpoint: screendump sha256 %s lent sha256 %s\n",
           want, got);
    g_assert_cmpstr(got, ==, want);
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
    qts = NULL;
    unlink(path);
    g_unlink(sock);
    g_rmdir(dir);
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
 * SGI_KONA_LEND_BENCH=gpu|shm|cpu: frame time and QEMU CPU, lent or copied;
 * shm is the GPU store with a CPU viewer, cpu the CPU store with one.
 */
static void test_bench(void)
{
    const char *mode = g_getenv("SGI_KONA_LEND_BENCH");
    const char *out = g_getenv("SGI_KONA_LEND_BENCH_OUT");
    const char *count = g_getenv("SGI_KONA_LEND_BENCH_FRAMES");
    unsigned frames = count ? atoi(count) : 500, got = 0, stale = 0;
    double sum = 0;
    bool gpu = mode && !strcmp(mode, "gpu");
    g_autofree double *lat = g_new(double, frames);
    char *sock;
    uint64_t cpu0, cpu1;
    int64_t t0, t1;
    Viewer *v;
    VFrame f;
    FILE *fp;

    cpu_store = !strcmp(mode, "cpu");
    if (!cpu_store && !need_gpu()) {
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

        point(x, y, 0x2a55aa + i * 0x111);
        asked = g_get_monotonic_time();
        g_assert_true(next_frame(v, &f));
        lat[got] = g_get_monotonic_time() - asked;
        sum += lat[got++];
        /* The engine draws the point behind the store: a frame may lag it. */
        if ((gpu ? v_gpu_px(v, &f, x, line_of(y)) :
             v_px(v, &f, x, line_of(y))) == 0) {
            stale++;
        }
        v_release(v, &f);
    }
    t1 = g_get_monotonic_time();
    cpu1 = process_cpu_ns(qtest_pid(qts));
    qsort(lat, got, sizeof(double), cmp_double);
    fp = out ? fopen(out, "w") : stdout;
    g_assert_nonnull(fp);
    fprintf(fp, "sgi-kona-lend-bench: mode=%s frames=%u wall_s=%.3f "
            "qemu_cpu_s=%.3f qemu_cpu_per_frame_us=%.1f lat_p50_us=%.0f "
            "lat_mean_us=%.0f lent=%" PRIu64 " cpu_frames=%" PRIu64
            " stale=%u\n",
            mode, got, (t1 - t0) / 1e6, (cpu1 - cpu0) / 1e9,
            (cpu1 - cpu0) / 1e3 / got, lat[got / 2],
            sum / got, qom_get("x-test-lent-frames"),
            qom_get("x-test-cpu-frames"), stale);
    if (out) {
        fclose(fp);
    }
    v_close(v);
    finish(sock);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_gpu_software_default();
    qtest_add_func("sgi-kona-lend/cpu-viewer-keeps-getting-frames",
                   test_cpu_viewer_keeps_getting_frames);
    qtest_add_func("sgi-kona-lend/lent-frame", test_lent_frame);
    qtest_add_func("sgi-kona-lend/shared-memory-viewer",
                   test_shared_memory_viewer);
    qtest_add_func("sgi-kona-lend/overlay-window", test_overlay_window);
    if (g_getenv("SGI_KONA_LEND_BENCH")) {
        qtest_add_func("sgi-kona-lend/bench", test_bench);
    }
    if (g_getenv("SGI_KONA_LEND_CHECKPOINT")) {
        qtest_add_func("sgi-kona-lend/checkpoint-frame", test_checkpoint_frame);
    }
    int ret = g_test_run();

    if (shared_gpu_qts) {
        qts = shared_gpu_qts;
        finish(shared_gpu_sock);
    }
    return ret;
}
