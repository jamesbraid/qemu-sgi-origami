/*
 * Register-contract facts about the per-CPU cache-as-RAM private window
 * (hw/mips/sgi/sn-promdata.c), parameterised over both Scalable Node
 * generations: sgi-sn0-node (Origin 200/2000) and sgi-sn1-node (Origin 300).
 *
 * Covers placement, priority and memory-space wiring for the flash-execution
 * filter every generation installs, and for the copy_local routing overlay
 * at each generation's PROM RAM-copy address and its state from reset.
 *
 * Only the late-handoff case runs guest code, a small image under TCG, and
 * so arms the private phase. The others check that copy_local exists, sits
 * at the right address and priority, and survives a migration; that is
 * exactly what commit d8d18c7aa0 silently dropped for Origin 200 while
 * moving the filter into this shared file, so test_copy_local_window's
 * Origin 200 case is also the regression test for that finding: it fails
 * outright (the region is simply absent from the tree) against a build that
 * carries the drop, and passes once sn_promdata_init() installs copy_local
 * again.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-migrate.h"
#include "sn0-user-image.h"

/* This file's own copies, the way every sn0-*-test.c stands alone. */
#define PROMDATA_PADDR          UINT64_C(0x00100000)
#define PROMDATA_SIZE           UINT64_C(0x00008000)

/* hw/mips/sgi/sn0.c's own constant and origin200's flash_reset.size. */
#define PROM_COPY_PADDR         UINT64_C(0x01a00000)
#define SN0_FLASH_RESET_SIZE    UINT64_C(0x00100000)
#define SN1_PROM_COPY_SIZE      UINT64_C(0x00200000)

/* hw/mips/sn1-origin300-model.c's generated prom_size. */
#define SN1_PROM_SIZE           UINT64_C(0x1686a8)

typedef struct PromdataWindowCase {
    const char *label;
    const char *machine_args;
    bool needs_bios;
    const char *filter_region;
    const char *copy_region;
    uint64_t copy_size;
    bool copy_on_from_reset;
} PromdataWindowCase;

static const PromdataWindowCase promdata_window_cases[] = {
    {
        .label = "origin200",
        .machine_args = "-M origin200 -smp 2",
        .needs_bios = false,
        .filter_region = "sn0.node0.cpu0.promdata-filter",
        .copy_region = "sn0.node0.cpu0.prom-copy-local",
        .copy_size = SN0_FLASH_RESET_SIZE,
    },
    {
        .label = "origin300",
        .machine_args = "-M origin300 -cpu R14000 -smp 2",
        .needs_bios = true,
        .filter_region = "sn1.node0.cpu0.promdata-filter",
        .copy_region = "sn1.node0.cpu0.prom-copy-local",
        .copy_size = SN1_PROM_COPY_SIZE,
        .copy_on_from_reset = true,
    },
};

static char *write_minimal_prom(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(SN1_PROM_SIZE);
    char *path = NULL;
    int fd;

    fd = g_file_open_tmp("sn-promdata-window-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, SN1_PROM_SIZE), ==,
                    (ssize_t)SN1_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static QTestState *start_case(const PromdataWindowCase *c,
                              const char *prom_path)
{
    if (c->needs_bios) {
        g_autofree char *quoted = g_shell_quote(prom_path);

        return qtest_initf("%s -bios %s", c->machine_args, quoted);
    }
    return qtest_init(c->machine_args);
}

/* Every generation installs the flash-execution filter the same way. */
static void test_filter_window(const void *data)
{
    const PromdataWindowCase *c = data;
    g_autofree char *prom_path = write_minimal_prom();
    QTestState *qts = start_case(c, prom_path);
    g_autofree char *mtree = qtest_hmp(qts, "info mtree -f");
    g_autofree char *mapping = g_strdup_printf(
        "%016" PRIx64 "-%016" PRIx64 " (prio 2, i/o): %s",
        PROMDATA_PADDR, PROMDATA_PADDR + PROMDATA_SIZE - 1,
        c->filter_region);

    g_assert_nonnull(strstr(mtree, mapping));

    qtest_quit(qts);
    unlink(prom_path);
}

/*
 * Origin 200's copy_local is off until a CPU latches; Origin 300's is on from
 * reset. "-D" marks a disabled region instead of hiding it.
 */
static void assert_copy_local(const PromdataWindowCase *c, const char *mtree)
{
    g_autofree char *mapping = g_strdup_printf(
        "%016" PRIx64 "-%016" PRIx64
        " (prio 2, container): alias %s @system "
        "%016" PRIx64 "-%016" PRIx64,
        PROM_COPY_PADDR, PROM_COPY_PADDR + c->copy_size - 1,
        c->copy_region, PROM_COPY_PADDR,
        PROM_COPY_PADDR + c->copy_size - 1);
    const char *found = strstr(mtree, mapping);

    g_assert_nonnull(found);
    g_assert_cmpint(g_str_has_prefix(found + strlen(mapping), " [disabled]"),
                    ==, !c->copy_on_from_reset);
}

static void test_copy_local_window(const void *data)
{
    const PromdataWindowCase *c = data;
    g_autofree char *prom_path = write_minimal_prom();
    QTestState *qts = start_case(c, prom_path);
    g_autofree char *mtree = qtest_hmp(qts, "info mtree -D");

    assert_copy_local(c, mtree);

    qtest_quit(qts);
    unlink(prom_path);
}

/*
 * The array-level VMStateDescription wrapper each node type keeps
 * (vmstate_sn0_promdata / vmstate_sn1_node_promdata) calls
 * sn_promdata_apply_load() in its own post_load, which is what re-derives
 * copy_local's enabled state after a migration (the "migration handling
 * 19898fab4f had" the shared helper must keep). Confirm the region
 * (present, in its reset state, same address and priority) survives the trip
 * rather than being dropped or left mis-wired.
 */
static void test_copy_local_window_survives_migration(const void *data)
{
    const PromdataWindowCase *c = data;
    g_autofree char *prom_path = write_minimal_prom();
    g_autofree gchar *tmpfs = NULL;
    g_autofree gchar *uri = NULL;
    g_autofree gchar *dest_args = NULL;
    GError *err = NULL;
    QTestState *from, *to;
    g_autofree char *mtree = NULL;

    tmpfs = g_dir_make_tmp("sn-promdata-window-migration-XXXXXX", &err);
    g_assert_no_error(err);
    uri = g_strdup_printf("unix:%s/migrate.sock", tmpfs);

    from = start_case(c, prom_path);

    if (c->needs_bios) {
        g_autofree char *quoted = g_shell_quote(prom_path);

        dest_args = g_strdup_printf("%s -bios %s -incoming %s",
                                    c->machine_args, quoted, uri);
    } else {
        dest_args = g_strdup_printf("%s -incoming %s", c->machine_args, uri);
    }
    to = qtest_init(dest_args);

    sgi_migrate_stopped(from, uri);

    mtree = qtest_hmp(to, "info mtree -D");
    assert_copy_local(c, mtree);

    qtest_quit(to);
    qtest_quit(from);
    unlink(prom_path);
}

#define R_SP                    29
#define WINDOW_CACHED           UINT32_C(0x80100000)
#define WINDOW_WORD             0x40
#define COMMON_WORD             UINT32_C(0xc0330011)
#define STACK_WORD(cpu)         (UINT32_C(0x57ac0000) + (cpu))
/* Three instructions of 1.024 us each: at least 77 s, past the 60 s limit. */
#define EXPIRY_LOOPS            25000000
/* 0.3 s, many poll periods. */
#define HANDOFF_LOOPS           100000
#define RESULT(cpu)             (SN0_USER_MAILBOX + 16 * (cpu))

static void emit_delay(SN0Image *p, uint32_t loops)
{
    unsigned int loop, branch;

    sn0_emit_li(p, SN0_R_T1, loops);
    loop = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T1, SN0_R_T1, -1);
    branch = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_ZERO);
    sn0_patch_branch(p, branch, loop);
}

/*
 * Both processors enter the private phase. Processor 0 hands off at once,
 * processor 1 after the poll's limit. Returns the offset of the part that
 * runs from RAM.
 */
static unsigned int build_late_handoff_image(SN0Image *p)
{
    unsigned int branch, ram;

    branch = sn0_emit_branch(p, SN0_OPC_BEQ, 0, 0);
    sn0_patch_branch(p, branch, 0x800);
    for (unsigned int vector = SN0_VEC_TLB_REFILL; vector <= SN0_VEC_GENERAL;
         vector += 0x80) {
        p->pos = vector;
        sn0_emit_park(p);
    }

    p->pos = 0x800;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL | 0x20000000); /* CU1 */
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_cpu_number(p, SN0_R_S1);
    sn0_emit_li(p, R_SP, WINDOW_CACHED);
    sn0_emit_li(p, SN0_R_T0, 2);
    sn0_emit(p, 0x44a80000); /* dmtc1 t0, $f0: the phase bit */
    sn0_emit_li(p, SN0_R_T2, STACK_WORD(0));
    sn0_emit_addu(p, SN0_R_T2, SN0_R_T2, SN0_R_S1);
    sn0_emit_i(p, SN0_OPC_SW, R_SP, SN0_R_T2, WINDOW_WORD);
    branch = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_S1, SN0_R_ZERO);
    emit_delay(p, EXPIRY_LOOPS);
    sn0_patch_branch(p, branch, p->pos);
    sn0_emit_i(p, SN0_OPC_LW, R_SP, SN0_R_S2, WINDOW_WORD);
    sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(SN0_USER_CODE));
    sn0_emit(p, 0x01000008); /* jr t0 */
    sn0_emit_nop(p);

    ram = p->pos;
    sn0_emit_li(p, R_SP, 0x80300000);
    sn0_emit(p, 0x44a00000); /* dmtc1 zero, $f0 */
    emit_delay(p, HANDOFF_LOOPS);
    sn0_emit_li(p, SN0_R_T0, WINDOW_CACHED);
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_T0, SN0_R_T2, WINDOW_WORD);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(RESULT(0)));
    sn0_emit_sll(p, SN0_R_S1, SN0_R_S1, 4);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_S1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_S2, 0);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T2, 4);
    sn0_emit_li(p, SN0_R_T0, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_T0, 8);
    sn0_emit_park(p);
    return ram;
}

/*
 * A processor handing off after the poll's limit sees common memory too, and
 * keeps its early stack until then.
 */
static void test_late_handoff_reaches_common_memory(void)
{
    g_autofree SN0Image *image = g_new0(SN0Image, 1);
    g_autofree char *path = NULL;
    g_autofree char *mtree = NULL;
    unsigned int ram;
    QTestState *qts;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    ram = build_late_handoff_image(image);
    path = sn0_image_write(image, "sn-promdata-late-handoff");
    qts = qtest_initf("-M origin200 -smp 2 -bios %s -accel tcg,thread=single "
                      "-icount shift=10,sleep=off -S", path);
    unlink(path);
    qtest_memwrite(qts, SN0_USER_CODE, image->bytes + ram, image->pos - ram);
    qtest_memset(qts, RESULT(0), 0, 32);
    qtest_writel(qts, PROMDATA_PADDR + WINDOW_WORD, COMMON_WORD);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");

    for (unsigned int cpu = 0; cpu < 2; cpu++) {
        g_assert_cmpuint(sn0_wait_word(qts, cpu, RESULT(cpu) + 8), ==, 1);
        g_assert_cmphex(qtest_readl(qts, RESULT(cpu)), ==, STACK_WORD(cpu));
        g_assert_cmphex(qtest_readl(qts, RESULT(cpu) + 4), ==, COMMON_WORD);
    }
    /* Neither a private block nor a filter is left in any view. */
    mtree = qtest_hmp(qts, "info mtree -f");
    g_assert_null(strstr(mtree, ".promdata"));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    unsigned int i;

    g_test_init(&argc, &argv, NULL);

    for (i = 0; i < G_N_ELEMENTS(promdata_window_cases); i++) {
        const PromdataWindowCase *c = &promdata_window_cases[i];
        g_autofree char *filter_name = g_strdup_printf(
            "sn-promdata-window/%s/filter-window", c->label);
        g_autofree char *copy_name = g_strdup_printf(
            "sn-promdata-window/%s/copy-local-window", c->label);
        g_autofree char *copy_migration_name = g_strdup_printf(
            "sn-promdata-window/%s/copy-local-window-survives-migration",
            c->label);

        qtest_add_data_func(filter_name, c, test_filter_window);
        qtest_add_data_func(copy_name, c, test_copy_local_window);
        qtest_add_data_func(copy_migration_name, c,
                            test_copy_local_window_survives_migration);
    }

    qtest_add_func("sn-promdata-window/origin200/late-handoff",
                   test_late_handoff_reaches_common_memory);

    return g_test_run();
}
