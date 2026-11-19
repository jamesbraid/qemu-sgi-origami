/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * x-gpu on the VPro: a viewer that imports GPU images is lent the engine's
 * frame, equal to the CPU path's, with no CPU scan-out (VULKAN_EXPORT).
 */
#include "qemu/osdep.h"
#include <sys/types.h>
#include <sys/wait.h>
#include "libqtest.h"
#include "prereq.h"
#include "qobject/qdict.h"
#include "display-shm-viewer.h"
#include "sgi-migrate.h"

#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"
#define VPRO_SHORT 0x1b000000ULL
#define VPRO_PATH "/machine/module0/widget-11"
#define ODSY_BACKEND_SELECT 0x400000
#define ODSY_BACKEND_HDR(index, count) \
    (0x30000000u | ((uint32_t)(index) << 14) | (count))
#define ODSY_DISPMODE_RGB 0x009655a6u
#define WIDTH 1280
#define HEIGHT 1024

static char *prom_path;
static QTestState *qts;

/* Whether an x-gpu VPro realizes here: it does not where no adapter opens. */
static bool gpu_available(void)
{
    g_autofree char *cmd = g_strdup_printf(
        "%s -display none -serial none -monitor stdio -M octane2 "
        "-m 256M -cpu %s -bios %s -S -global sgi-odyssey.x-gpu=on",
        qtest_qemu_binary(NULL), OCTANE2_CPU, prom_path);
    g_auto(GStrv) argv = NULL;
    GPid pid;
    int in, status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL,
        G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL |
        G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, &in, NULL, NULL, NULL));
    /* A machine that realized answers quit; one that did not has exited. */
    if (write(in, "quit\n", 5) < 0) {
        /* already gone */
    }
    close(in);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool need_gpu(void)
{
    if (!gpu_available()) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu");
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
static uint32_t *screendump(const char *dir)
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
    g_assert_cmpuint(w, ==, WIDTH);
    g_assert_cmpuint(h, ==, HEIGHT);
    px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t *p = (uint8_t *)data + hdr_len + i * 3;

        px[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
    return px;
}

static bool next_frame(Viewer *v, VFrame *f)
{
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, V_WAIT_MS);
}

static char *start(void)
{
    g_autofree char *dir = g_dir_make_tmp("odyssey-lend-XXXXXX", NULL);
    g_autofree char *args = NULL;
    char *sock = g_build_filename(dir, "dshm.sock", NULL);

    args = g_strdup_printf(
        "-M octane2 -m 256M -cpu %s -bios %s -display none -serial none "
        "-monitor none -global sgi-odyssey.x-gpu=on "
        "-device display-shm,path=%s", OCTANE2_CPU, prom_path, sock);
    qts = qtest_init(args);
    display_identity();
    set_pixel(5, 100, 0x3ff00ff0);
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
    cpu = screendump(dir);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, 1);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            g_assert_cmphex(v_gpu_px(v, &f, x, y), ==, cpu[y * WIDTH + x]);
        }
    }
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
    cpu = screendump(dir);
    g_assert_cmpuint(qom_get("x-test-lent-frames"), ==, 0);
    g_assert_cmpuint(qom_get("x-test-cpu-frames"), >=, 1);
    for (unsigned y = 0; y < HEIGHT; y++) {
        for (unsigned x = 0; x < WIDTH; x++) {
            g_assert_cmphex(v_px(v, &f, x, y), ==, cpu[y * WIDTH + x]);
        }
    }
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
    g_autofree char *dir = g_strdup_printf("/proc/%d/task", pid);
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
    qtest_add_func("sgi-odyssey-lend/shared-memory-viewer",
                   test_shared_memory_viewer);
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
