/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * x-gpu=gpu on the Visual Workstation: a viewer that imports GPU images is
 * lent Arsenic's plane composed by the engine on the GPU, equal word for
 * word to the CPU's scan-out of the same registers and memory.
 */
#include "qemu/osdep.h"
#include <sys/types.h>
#include <sys/wait.h>
#include "libqtest.h"
#include "prereq.h"
#include "qobject/qdict.h"
#include "display-shm-viewer.h"
#include "sgi-migrate.h"
#include "hw/core/registerfields.h"
#include "hw/i386/sgi/sgi-arsenic-regs.h"

#define BASE 0xd0000000ULL
#define ENGINE_PATH "/machine/engine"
#define FB 0x2000000ULL
#define W 640
#define H 480

static QTestState *qts;

static void wr(uint32_t off, uint32_t val)
{
    qtest_writel(qts, BASE + off, val);
}

/* The registers of a linear plane of w by h at FB, as the drivers write them. */
static void plane(unsigned bits_log2, unsigned type, unsigned w, unsigned h)
{
    unsigned bytes = w << bits_log2;

    for (unsigned i = 0; i < 256; i++) {
        wr(A_ARS_GMAP + ARS_GMAP_STRIDE * i, i * 0x01010100);
    }
    for (unsigned i = 0; i < ARS_MODE_REGS_COUNT; i++) {
        wr(A_ARS_MODE_REGS + ARS_MODE_REGS_STRIDE * i, 3 | type << 2);
    }
    wr(A_ARS_FRM_SIZE_TILE, (bits_log2 << 13) | ((bytes / 512) << 5) |
                            ((bytes % 512) / 32));
    wr(A_ARS_FRM_SIZE_PIXEL, h << 16);
    wr(A_ARS_VT_XYMAX, (800 << 12) | 1312);
    wr(A_ARS_VT_HPIXEN, (1300 << 12) | ((1300 + w - 2) % 1312));
    wr(A_ARS_VT_VPIXEN, (30 << 12) | (30 + h));
    wr(A_ARS_FRM_CONTROL, FB | 3);
}

static void fill(unsigned bytes_a_line, unsigned h, uint32_t seed)
{
    g_autofree uint8_t *mem = g_malloc(bytes_a_line * h);
    uint32_t x = seed;

    for (size_t i = 0; i < (size_t)bytes_a_line * h; i++) {
        x = x * 1664525 + 1013904223;
        mem[i] = x >> 24;
    }
    qtest_memwrite(qts, FB, mem, bytes_a_line * h);
}

/* A cursor with the glyph and colours the seed picks, over the plane. */
static void cursor(uint32_t seed)
{
    uint32_t x = seed;

    for (unsigned i = 0; i < 3; i++) {
        x = x * 1664525 + 1013904223;
        wr(A_ARS_CRS_CMAP + ARS_CRS_CMAP_STRIDE * i, x & 0xffffff00);
    }
    for (unsigned i = 0; i < 64; i++) {
        x = x * 1664525 + 1013904223;
        wr(A_ARS_CRS_GLYPH + 4 * i, x);
    }
    x = x * 1664525 + 1013904223;
    wr(A_ARS_CRS_POS, ((x >> 16) % H) << 16 | (x & 0xffff) % W);
    wr(A_ARS_CRS_CTL, 1);
}

/* The console's picture as 0x00RRGGBB, as a screendump has it. */
static uint32_t *screendump(const char *dir, unsigned w, unsigned h)
{
    g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);
    g_autofree char *data = NULL;
    unsigned pw, ph, maxval;
    int hdr_len = 0;
    uint32_t *px;
    gsize len;

    qtest_qmp_assert_success(qts, "{'execute': 'screendump', 'arguments': "
                             "{'filename': %s}}", path);
    g_assert(g_file_get_contents(path, &data, &len, NULL));
    unlink(path);
    g_assert_cmpint(sscanf(data, "P6\n%u %u\n%u\n%n", &pw, &ph, &maxval,
                           &hdr_len), >=, 3);
    g_assert_cmpuint(pw, ==, w);
    g_assert_cmpuint(ph, ==, h);
    px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t *p = (uint8_t *)data + hdr_len + i * 3;

        px[i] = p[0] << 16 | p[1] << 8 | p[2];
    }
    return px;
}

static char *engine_str(const char *property)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': %s}}", ENGINE_PATH,
                           property);
    char *s;

    g_assert_true(qdict_haskey(rsp, "return"));
    s = g_strdup(qdict_get_str(rsp, "return"));
    qobject_unref(rsp);
    return s;
}

static uint64_t composed(void)
{
    g_autofree char *stats = engine_str("x-gpu-stats");
    const char *at = strstr(stats, "composed=");

    g_assert_nonnull(at);
    return g_ascii_strtoull(at + 9, NULL, 10);
}

static bool next_frame(Viewer *v, VFrame *f)
{
    v_request(v, 0, DSHM_REQ_FRAME, 0, 0, DSHM_REQ_SAMPLE_NOW);
    return v_frame(v, f, V_WAIT_MS);
}

static bool machine_realizes(void)
{
    g_autofree char *cmd = g_strdup_printf(
        "%s -display none -serial none -monitor stdio -machine visws320 "
        "-nic none -S -global sgi-cobalt-engine.x-gpu=gpu",
        qtest_qemu_binary(NULL));
    g_auto(GStrv) argv = NULL;
    GPid pid;
    int in, status;

    g_assert_true(g_shell_parse_argv(cmd, NULL, &argv, NULL));
    g_assert_true(g_spawn_async_with_pipes(NULL, argv, NULL,
        G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL |
        G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, &in, NULL, NULL, NULL));
    if (write(in, "quit\n", 5) < 0) {
        /* already gone */
    }
    close(in);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* One plane through the GPU and the CPU, then the guest changes a pixel. */
static void lend(unsigned bits_log2, unsigned type)
{
    g_autofree char *dir = g_dir_make_tmp("visws-lend-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "dshm.sock", NULL);
    g_autofree uint32_t *cpu = NULL;
    unsigned bytes = W << bits_log2;
    uint64_t before;
    Viewer *v;
    VFrame f;

    qts = qtest_initf("-machine visws320 -nic none -display none "
                      "-global sgi-cobalt-engine.x-gpu=gpu "
                      "-device display-shm,path=%s", sock);
    plane(bits_log2, type, W, H);
    fill(bytes, H, 7 + type);
    v = v_open(sock, (VOpts) { .credit = 2, .dmabuf = true,
                               .storage1 = V_GPU_CLASS });
    g_assert_true(next_frame(v, &f));
    if (v_region(v, f.region)->storage != V_GPU_CLASS) {
        v_close(v);
        qtest_quit(qts);
        qts = NULL;
        g_unlink(sock);
        g_rmdir(dir);
        qtest_prereq_missing("VULKAN_EXPORT", "the adapter cannot export "
                             "frames");
        return;
    }
    g_assert_cmpuint(composed(), >=, 1);
    cpu = screendump(dir, W, H);
    for (unsigned y = 0; y < H; y++) {
        for (unsigned x = 0; x < W; x++) {
            g_assert_cmphex(v_gpu_px(v, &f, x, y), ==, cpu[y * W + x]);
        }
    }
    v_release(v, &f);

    /* A store by the guest reaches the next frame through the CPU-store log. */
    before = composed();
    fill(bytes, H, 99 + type);
    g_assert_true(next_frame(v, &f));
    g_free(cpu);
    cpu = screendump(dir, W, H);
    g_assert_cmpuint(composed(), >, before);
    for (unsigned y = 0; y < H; y++) {
        for (unsigned x = 0; x < W; x++) {
            g_assert_cmphex(v_gpu_px(v, &f, x, y), ==, cpu[y * W + x]);
        }
    }
    v_release(v, &f);
    v_close(v);
    qtest_quit(qts);
    qts = NULL;
    g_unlink(sock);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * The engine's compose of the plane, into a frame that is not lent (so on any
 * adapter), against the CPU's frame of the same registers and memory.
 */
static void test_compose_check(void)
{
    static const struct { unsigned bits_log2, type; } formats[] = {
        { 0, 0 }, { 1, 6 }, { 1, 4 }, { 2, 5 },
    };

    if (!machine_realizes()) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
        return;
    }
    qts = qtest_init("-machine visws320 -nic none -display none "
                     "-global sgi-cobalt-engine.x-gpu=gpu");
    g_assert_cmpstr(engine_str("x-gpu-display-check"), ==, "none");
    for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
        g_autofree char *want = g_strdup_printf("%ux%u differ=0", W, H);
        g_autofree char *got = NULL;
        uint64_t before;

        plane(formats[i].bits_log2, formats[i].type, W, H);
        fill(W << formats[i].bits_log2, H, 3 + i);
        got = engine_str("x-gpu-display-check");
        g_assert_cmpstr(got, ==, want);
        /* A store by the guest is in the next frame. */
        before = composed();
        fill(W << formats[i].bits_log2, H, 77 + i);
        g_free(got);
        got = engine_str("x-gpu-display-check");
        g_assert_cmpstr(got, ==, want);
        g_assert_cmpuint(composed(), >, before);
    }
    /* A plane with no DMA enable is not composed. */
    wr(A_ARS_FRM_CONTROL, 0);
    g_assert_cmpstr(engine_str("x-gpu-display-check"), ==, "none");
    qtest_quit(qts);
    qts = NULL;
}

/* x-gpu=gpu's screendump and shm viewer equal x-gpu=off's; no CPU compose. */
static void test_readback(void)
{
    static const struct { unsigned bits_log2, type; } formats[] = {
        { 0, 0 }, { 1, 6 }, { 1, 4 }, { 2, 5 },
    };
    g_autofree char *dir = g_dir_make_tmp("visws-lend-XXXXXX", NULL);
    g_autofree char *sock = g_build_filename(dir, "dshm.sock", NULL);
    QTestState *gpu, *cpu;
    Viewer *v;
    VFrame f;

    if (!machine_realizes()) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
        return;
    }
    gpu = qtest_initf("-machine visws320 -nic none -display none "
                      "-global sgi-cobalt-engine.x-gpu=gpu "
                      "-device display-shm,path=%s", sock);
    cpu = qtest_init("-machine visws320 -nic none -display none");
    v = v_open(sock, (VOpts) { .credit = 2 });
    for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
        for (unsigned seed = 0; seed < 3; seed++) {
            unsigned bytes = W << formats[i].bits_log2;
            g_autofree uint32_t *want = NULL, *got = NULL;

            for (QTestState *m = cpu; m; m = m == cpu ? gpu : NULL) {
                qts = m;
                plane(formats[i].bits_log2, formats[i].type, W, H);
                fill(bytes, H, 100 * i + seed);
                if (seed) {
                    cursor(seed * 77 + i);
                }
            }
            qts = cpu;
            want = screendump(dir, W, H);
            qts = gpu;
            got = screendump(dir, W, H);
            g_assert_cmpint(memcmp(got, want, (size_t)W * H * 4), ==, 0);
            g_assert_true(next_frame(v, &f));
            for (unsigned y = 0; y < H; y++) {
                for (unsigned x = 0; x < W; x++) {
                    g_assert_cmphex(v_px(v, &f, x, y), ==, want[y * W + x]);
                }
            }
            v_release(v, &f);
        }
    }
    g_assert_cmpuint(composed(), >=, 1);
    g_assert_nonnull(strstr(engine_str("x-gpu-stats"), "cpu-scanout-reads=0"));
    v_close(v);
    qts = NULL;
    qtest_quit(gpu);
    qtest_quit(cpu);
    g_unlink(sock);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/*
 * A machine migrated with its frame composed on the GPU: the destination's
 * pool is empty, and the first frame there is the guest's memory as loaded.
 */
static void test_migration(void)
{
    g_autofree char *dir = g_dir_make_tmp("visws-lend-XXXXXX", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s/migrate", dir);
    g_autofree char *want = g_strdup_printf("%ux%u differ=0", W, H);
    g_autofree char *got = NULL;
    QTestState *from, *to;

    if (!machine_realizes()) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
        return;
    }
    from = qtest_init("-machine visws320 -nic none -display none "
                      "-global sgi-cobalt-engine.x-gpu=gpu");
    to = qtest_init("-machine visws320 -nic none -display none "
                    "-global sgi-cobalt-engine.x-gpu=gpu -incoming defer");
    qts = from;
    plane(2, 5, W, H);
    fill(W * 4, H, 11);
    got = engine_str("x-gpu-display-check");
    g_assert_cmpstr(got, ==, want);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_migrate_resume(to);
    qts = to;
    g_free(got);
    got = engine_str("x-gpu-display-check");
    g_assert_cmpstr(got, ==, want);
    /* And the machine goes on: the guest stores, the frame follows. */
    fill(W * 4, H, 12);
    g_free(got);
    got = engine_str("x-gpu-display-check");
    g_assert_cmpstr(got, ==, want);
    /* A reset leaves no plane, and the pool stale. */
    qtest_qmp_assert_success(to, "{'execute': 'system_reset'}");
    g_assert_cmpstr(engine_str("x-gpu-display-check"), ==, "none");
    qts = NULL;
    qtest_quit(from);
    qtest_quit(to);
    unlink(uri + 5);
    g_rmdir(dir);
}

static void wait_status(const char *want)
{
    for (unsigned tries = 0; tries < 200; tries++) {
        QDict *resp = qtest_qmp(qts, "{'execute': 'query-status'}");
        bool done = !strcmp(qdict_get_str(qdict_get_qdict(resp, "return"),
                                          "status"), want);

        qobject_unref(resp);
        if (done) {
            return;
        }
        qtest_clock_step(qts, 1000000);
        g_usleep(10000);
    }
    g_assert_not_reached();
}

/* A failed compose stops the machine, by the lend's check or a screendump. */
static void compose_fault(bool by_screendump)
{
    g_autofree char *dir = g_dir_make_tmp("visws-lend-XXXXXX", NULL);
    g_autofree char *errs = g_build_filename(dir, "stderr", NULL);
    g_autofree char *log = NULL;
    g_autofree char *want = g_strdup_printf("%ux%u differ=0", W, H);

    qts = qtest_initf("-machine visws320 -nic none -display none "
                      "-global sgi-cobalt-engine.x-gpu=gpu 2>%s", errs);
    plane(2, 5, W, H);
    fill(W * 4, H, 21);
    g_assert_cmpstr(engine_str("x-gpu-display-check"), ==, want);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': %s, 'property': 'x-test-gpu-fault', 'value': 1}}",
        ENGINE_PATH);
    if (by_screendump) {
        g_autofree char *path = g_build_filename(dir, "dump.ppm", NULL);

        qobject_unref(qtest_qmp(qts, "{'execute': 'screendump', 'arguments': "
                                "{'filename': %s}}", path));
        unlink(path);
    } else {
        g_assert_cmpstr(engine_str("x-gpu-display-check"), ==, "none");
    }
    wait_status("internal-error");
    if (by_screendump) {
        /* Later updates do not say it again. */
        for (unsigned i = 0; i < 3; i++) {
            g_autofree char *path = g_build_filename(dir, "later.ppm", NULL);

            qobject_unref(qtest_qmp(qts, "{'execute': 'screendump', "
                                    "'arguments': {'filename': %s}}", path));
            unlink(path);
        }
    }
    qtest_quit(qts);
    qts = NULL;
    g_assert_true(g_file_get_contents(errs, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "stopping the machine"));
    g_assert_nonnull(strstr(log, "scan-out compose"));
    if (by_screendump) {
        const char *at = strstr(log, "did not compose the plane");

        g_assert_nonnull(at);
        g_assert_null(strstr(at + 1, "did not compose the plane"));
    }
    g_unlink(errs);
    g_rmdir(dir);
}

static void test_compose_fault(void)
{
    if (!machine_realizes()) {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
        return;
    }
    compose_fault(false);
    compose_fault(true);
}

static void test_lend_8(void)
{
    if (machine_realizes()) {
        lend(0, 0);
    } else {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
    }
}

static void test_lend_32(void)
{
    if (machine_realizes()) {
        lend(2, 5);
    } else {
        qtest_prereq_missing("GPU", "no adapter opens for x-gpu=gpu");
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_setenv("SGI_GPU", g_getenv("SGI_GPU") ? g_getenv("SGI_GPU") : "software",
             true);
    qtest_add_func("/sgi-visws-lend/compose-check", test_compose_check);
    qtest_add_func("/sgi-visws-lend/migration", test_migration);
    qtest_add_func("/sgi-visws-lend/compose-fault", test_compose_fault);
    qtest_add_func("/sgi-visws-lend/readback", test_readback);
    qtest_add_func("/sgi-visws-lend/8-bit", test_lend_8);
    qtest_add_func("/sgi-visws-lend/32-bit", test_lend_32);
    return g_test_run();
}
