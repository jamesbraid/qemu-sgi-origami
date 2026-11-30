/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * R4000SC secondary cache tags: the size probe the PROM and the IRIX kernel
 * run, plus the fill rules; limits in docs/system/mips/sgi/ip20.rst.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-migrate.h"
#include "sgi-mips-emit.h"

#define RAM_KSEG0    0x88000000u
#define RES_PHYS     0x09000000u
#define RES_KSEG1    0xa9000000u
#define DONE         0x600df00du
#define PROM_SIZE    524288
#define CODE_AT      0x400

/* Candidate sizes the probe tries: 128 KiB to 4 MiB. */
#define NCAND        6
#define CAND(i)      (0x20000u << (i))

enum {
    SLOT_DONE,
    SLOT_CAND,                        /* NCAND words */
    SLOT_ALIAS = SLOT_CAND + NCAND,   /* a stored tag read at 1 MiB above */
    SLOT_NEXT,                        /* the next line */
    SLOT_SAME,                        /* the last byte of the line */
    SLOT_INVAL,                       /* after Index Writeback Invalidate */
    SLOT_PRIMARY,                     /* after primary Index Store Tag */
    SLOT_SI,                          /* stored through SI, loaded as SD */
    SLOT_KEPT,                        /* a load that keeps its result */
    SLOT_KSEG1,                       /* an uncached load that discards */
    SLOT_FILL,                        /* the tag one filling load made */
    SLOT_REPLACE,                     /* a second load that aliases */
    SLOT_BYTE,                        /* a discarded byte load */
    SLOT_CAUSE,                       /* Cause of the last exception */
    SLOT_MISALIGNED,                  /* after a misaligned discarded load */
    SLOT_MAPPED,                      /* line 0 after a TLB-mapped load */
    SLOT_LWU,                         /* a discarded lwu, KX set */
    SLOT_LD,                          /* a discarded ld, KX set */
    NSLOTS
};

#define STORED_TAG   0xabcdf595u    /* STag, state 5, VIndex 3, ECC 0x15 */

typedef struct Code {
    uint32_t w[1024];
    unsigned int n;
} Code;

static void emit(Code *c, uint32_t word)
{
    g_assert_cmpuint(c->n, <, ARRAY_SIZE(c->w));
    c->w[c->n++] = word;
}

static void emit_li(Code *c, int rt, uint32_t value)
{
    emit(c, mips_lui(rt, value >> 16));
    if (value & 0xffff) {
        emit(c, mips_ori(rt, rt, value));
    }
}

static void emit_nops(Code *c)
{
    for (int i = 0; i < 3; i++) {
        emit(c, mips_nop());
    }
}

#define T0 8
#define T1 9
#define T2 10
#define S0 16
#define K0 26

#define ST_BEV       0x400000u
#define ST_KX        0x80u
#define EXC_ADEL     4

static void emit_store_slot(Code *c, int reg, unsigned int slot)
{
    emit(c, mips_sw(reg, S0, slot * 4));
}

/* Index Load Tag at @va, TagLo to @slot. */
static void emit_load_tag(Code *c, uint32_t va, unsigned int slot)
{
    emit_li(c, T1, va);
    emit(c, mips_cache(0x07, T1, 0));
    emit_nops(c);
    emit(c, mips_mfc0(T2, 28));
    emit_store_slot(c, T2, slot);
}

static void emit_cache(Code *c, int op, uint32_t va)
{
    emit_li(c, T1, va);
    emit(c, mips_cache(op, T1, 0));
    emit_nops(c);
}

static void emit_set_taglo(Code *c, uint32_t value)
{
    emit_li(c, T2, value);
    emit(c, mips_mtc0(T2, 28));
    emit_nops(c);
}

/* A load whose destination is $zero: lw (0x23) or lbu (0x24). */
static void emit_load_zero(Code *c, unsigned int opcode, uint32_t va)
{
    emit_li(c, T1, va);
    emit(c, mips_itype(opcode, T1, 0, 0));
}

/*
 * The program. @bank programs the Indigo memory controller's first bank
 * first, as the PROM does, so RAM answers at 0x08000000.
 */
static void build_program(Code *c, bool bank)
{
    /* Malta overwrites the ROM near offset 0x10, so the code starts later. */
    emit(c, mips_branch(MIPS_OPC_BEQ, 0, 0, (CODE_AT - 4) / 4));
    emit(c, mips_nop());
    /* General exception vector: record Cause, skip the instruction. */
    c->n = 0x380 / 4;
    emit(c, mips_mfc0(K0, 13));
    emit_store_slot(c, K0, SLOT_CAUSE);
    emit(c, mips_mfc0(K0, 14));
    emit(c, mips_addiu(K0, K0, 4));
    emit(c, mips_mtc0(K0, 14));
    emit_nops(c);
    emit(c, 0x42000018);                /* eret */
    c->n = CODE_AT / 4;
    if (bank) {
        emit_li(c, T0, 0xbfa00000);
        emit_li(c, T1, 0x3f200000);
        emit(c, mips_sw(T1, T0, 0xc4));
    }
    emit_li(c, S0, RES_KSEG1);

    /* The probe: every candidate size gets a discarded-result load. */
    for (int i = 0; i < NCAND; i++) {
        emit_load_zero(c, 0x23, RAM_KSEG0 + CAND(i));
    }
    emit(c, mips_mtc0(0, 28));
    emit_nops(c);
    emit(c, mips_mtc0(0, 29));
    emit_nops(c);
    emit_cache(c, 0x08, RAM_KSEG0);
    emit_cache(c, 0x09, RAM_KSEG0);
    emit_cache(c, 0x0b, RAM_KSEG0);
    for (int i = 0; i < NCAND; i++) {
        emit_load_tag(c, RAM_KSEG0 + CAND(i), SLOT_CAND + i);
    }

    /* A stored tag reads back at every address that indexes its line. */
    emit_set_taglo(c, STORED_TAG);
    emit_cache(c, 0x0b, RAM_KSEG0 + 0x100);
    emit_load_tag(c, RAM_KSEG0 + 0x100 + 0x100000, SLOT_ALIAS);
    emit_load_tag(c, RAM_KSEG0 + 0x180, SLOT_NEXT);
    emit_set_taglo(c, STORED_TAG);
    emit_load_tag(c, RAM_KSEG0 + 0x17f, SLOT_SAME);

    /* Index Writeback Invalidate drops the state and keeps the address. */
    emit_cache(c, 0x03, RAM_KSEG0 + 0x100);
    emit_load_tag(c, RAM_KSEG0 + 0x100, SLOT_INVAL);

    /* Primary Index Store Tag does not reach the secondary tags. */
    emit_set_taglo(c, 0x11111100);
    emit_cache(c, 0x08, RAM_KSEG0 + 0x100);
    emit_cache(c, 0x09, RAM_KSEG0 + 0x100);
    emit_load_tag(c, RAM_KSEG0 + 0x100, SLOT_PRIMARY);

    /* SI and SD select the same array. */
    emit_set_taglo(c, 0x22222280);
    emit_cache(c, 0x0a, RAM_KSEG0 + 0x200);
    emit_load_tag(c, RAM_KSEG0 + 0x200, SLOT_SI);

    /* Only a load that discards its result fills, and only when cached. */
    emit_set_taglo(c, 0);
    emit_cache(c, 0x0b, RAM_KSEG0 + 0x1000);
    emit_li(c, T1, RAM_KSEG0 + 0x1000);
    emit(c, mips_lw(T0, T1, 0));
    emit_load_tag(c, RAM_KSEG0 + 0x1000, SLOT_KEPT);
    emit_cache(c, 0x0b, RAM_KSEG0 + 0x2000);
    emit_load_zero(c, 0x23, 0xa8000000 + 0x2000);
    emit_load_tag(c, RAM_KSEG0 + 0x2000, SLOT_KSEG1);

    emit_cache(c, 0x0b, RAM_KSEG0 + 0x3000);
    emit_load_zero(c, 0x23, RAM_KSEG0 + 0x3004);
    emit_load_tag(c, RAM_KSEG0 + 0x3000, SLOT_FILL);

    /* A second load that indexes the same line replaces the first tag. */
    emit_load_zero(c, 0x23, RAM_KSEG0 + 0x4000);
    emit_load_zero(c, 0x23, RAM_KSEG0 + 0x4000 + 0x100000);
    emit_load_tag(c, RAM_KSEG0 + 0x4000, SLOT_REPLACE);

    emit_cache(c, 0x0b, RAM_KSEG0 + 0x5000);
    emit_load_zero(c, 0x24, RAM_KSEG0 + 0x5001);
    emit_load_tag(c, RAM_KSEG0 + 0x5000, SLOT_BYTE);

    /* Take exceptions: ERL clear so a fault returns through EPC. */
    emit_li(c, T0, ST_BEV);
    emit(c, mips_mtc0(T0, 12));
    emit_nops(c);

    /* A misaligned load faults before it can fill. */
    emit_set_taglo(c, 0);
    emit_cache(c, 0x0b, RAM_KSEG0 + 0x6000);
    emit_load_zero(c, 0x23, RAM_KSEG0 + 0x6001);
    emit_load_tag(c, RAM_KSEG0 + 0x6000, SLOT_MISALIGNED);

    /* A TLB-mapped load fills nothing; the wrong address would be line 0. */
    emit(c, mips_mtc0(0, 0));
    emit(c, mips_mtc0(0, 5));
    emit_li(c, T0, 0x400000);
    emit(c, mips_mtc0(T0, 10));
    emit_li(c, T0, 0x20005f);
    emit(c, mips_mtc0(T0, 2));
    emit_li(c, T0, 0x20009f);
    emit(c, mips_mtc0(T0, 3));
    emit_nops(c);
    emit(c, 0x42000002);                /* tlbwi */
    emit_nops(c);
    emit_load_zero(c, 0x23, 0x400000);
    emit_load_tag(c, RAM_KSEG0, SLOT_MAPPED);

    /* The 64-bit loads fill too. */
    emit_li(c, T0, ST_BEV | ST_KX);
    emit(c, mips_mtc0(T0, 12));
    emit_nops(c);
    emit_load_zero(c, 0x27, RAM_KSEG0 + 0x8008);
    emit_load_tag(c, RAM_KSEG0 + 0x8000, SLOT_LWU);
    emit_load_zero(c, 0x37, RAM_KSEG0 + 0x9008);
    emit_load_tag(c, RAM_KSEG0 + 0x9000, SLOT_LD);

    emit_li(c, T0, DONE);
    emit_store_slot(c, T0, SLOT_DONE);
    emit(c, MIPS_OPC_BEQ | 0xffff);     /* b . */
    emit(c, mips_nop());
}

/* TagLo a clean-exclusive fill of @va leaves: STag, state 4, VIndex. */
static uint32_t fill_tag(uint32_t va)
{
    uint32_t pa = va & 0x1fffffff;

    return ((pa >> 17) << 13) | (4 << 10) | (((va >> 12) & 7) << 7);
}

static void run(const char *machine, uint32_t *slots, bool bank)
{
    g_autofree char *dir = g_dir_make_tmp("r4000-sc-tags-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "bios.bin", NULL);
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    Code c = { };
    QTestState *qts;
    int64_t deadline;

    build_program(&c, bank);
    for (unsigned int i = 0; i < c.n; i++) {
        stl_be_p(image + 4 * i, c.w[i]);
    }
    g_assert_true(g_file_set_contents(path, (char *)image, PROM_SIZE, NULL));
    qts = qtest_initf("%s -bios %s -accel tcg", machine, path);
    deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    while (qtest_readl(qts, RES_PHYS) != DONE &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    for (int i = 0; i < NSLOTS; i++) {
        slots[i] = qtest_readl(qts, RES_PHYS + 4 * i);
    }
    qtest_quit(qts);
    unlink(path);
    rmdir(dir);
}

/* The size a probe finds: the first candidate whose tag reads zero. */
static uint32_t probed_size(const uint32_t *slots)
{
    for (int i = 0; i < NCAND; i++) {
        if (slots[SLOT_CAND + i] == 0) {
            return CAND(i);
        }
    }
    return 0;
}

static void check_secondary(const uint32_t *s)
{
    g_assert_cmphex(s[SLOT_DONE], ==, DONE);

    g_assert_cmphex(probed_size(s), ==, 0x100000);
    for (int i = 0; i < 3; i++) {
        g_assert_cmphex(s[SLOT_CAND + i], ==, fill_tag(RAM_KSEG0 + CAND(i)));
    }
    for (int i = 3; i < NCAND; i++) {
        g_assert_cmphex(s[SLOT_CAND + i], ==, 0);
    }

    g_assert_cmphex(s[SLOT_ALIAS], ==, STORED_TAG & ~0x7fu);
    g_assert_cmphex(s[SLOT_NEXT], ==, 0);
    g_assert_cmphex(s[SLOT_SAME], ==, STORED_TAG & ~0x7fu);
    g_assert_cmphex(s[SLOT_INVAL], ==, (STORED_TAG & ~0x7fu) & ~(7u << 10));
    g_assert_cmphex(s[SLOT_PRIMARY], ==, s[SLOT_INVAL]);
    g_assert_cmphex(s[SLOT_SI], ==, 0x22222280);

    g_assert_cmphex(s[SLOT_KEPT], ==, 0);
    g_assert_cmphex(s[SLOT_KSEG1], ==, 0);
    g_assert_cmphex(s[SLOT_FILL], ==, fill_tag(RAM_KSEG0 + 0x3004));
    g_assert_cmphex(s[SLOT_REPLACE], ==,
                    fill_tag(RAM_KSEG0 + 0x4000 + 0x100000));
    g_assert_cmphex(s[SLOT_BYTE], ==, fill_tag(RAM_KSEG0 + 0x5001));

    g_assert_cmphex(s[SLOT_CAUSE] >> 2 & 0x1f, ==, EXC_ADEL);
    g_assert_cmphex(s[SLOT_MISALIGNED], ==, 0);
    g_assert_cmphex(s[SLOT_MAPPED], ==, 0);
    g_assert_cmphex(s[SLOT_LWU], ==, fill_tag(RAM_KSEG0 + 0x8008));
    g_assert_cmphex(s[SLOT_LD], ==, fill_tag(RAM_KSEG0 + 0x9008));
}

static void test_r4000sc_probe(void)
{
    uint32_t slots[NSLOTS];

    run("-M malta -cpu R4000,r4000-sc=on -m 256", slots, false);
    check_secondary(slots);
}

/* The Indigo sets the property itself and runs the same guest code. */
static void test_indigo_probe(void)
{
    uint32_t slots[NSLOTS];

    run("-M indigo-r4000", slots, true);
    check_secondary(slots);
}

/*
 * Without the property CACHE does nothing, as before: the probe reads back
 * the zero it wrote at every candidate, and TagLo keeps what was written.
 */
static void test_r4000_no_secondary(void)
{
    uint32_t slots[NSLOTS];

    run("-M malta -cpu R4000 -m 256", slots, false);
    g_assert_cmphex(slots[SLOT_DONE], ==, DONE);
    for (int i = 0; i < NCAND; i++) {
        g_assert_cmphex(slots[SLOT_CAND + i], ==, 0);
    }
    g_assert_cmphex(slots[SLOT_ALIAS], ==, STORED_TAG & 0xfffffcf6u);
    g_assert_cmphex(slots[SLOT_FILL], ==, 0);
}

/* Slots of the migration program, in the result page. */
enum { M_MARK, M_GO, M_TAG, M_DONE };
#define MARKED       0x600d0001u

/* Store a tag, say so, wait for the host's go, then load the tag back. */
static void build_migration_program(Code *c)
{
    emit(c, mips_branch(MIPS_OPC_BEQ, 0, 0, (CODE_AT - 4) / 4));
    emit(c, mips_nop());
    c->n = CODE_AT / 4;
    emit_li(c, S0, RES_KSEG1);
    emit_set_taglo(c, STORED_TAG);
    emit_cache(c, 0x0b, RAM_KSEG0 + 0x100);
    emit_li(c, T0, MARKED);
    emit_store_slot(c, T0, M_MARK);
    emit(c, mips_lw(T0, S0, M_GO * 4));
    emit(c, mips_branch(MIPS_OPC_BEQ, T0, 0, -2));
    emit(c, mips_nop());
    emit_load_tag(c, RAM_KSEG0 + 0x100, M_TAG);
    emit_li(c, T0, DONE);
    emit_store_slot(c, T0, M_DONE);
    emit(c, MIPS_OPC_BEQ | 0xffff);     /* b . */
    emit(c, mips_nop());
}

static void wait_word(QTestState *qts, unsigned int slot, uint32_t value)
{
    int64_t deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;

    while (qtest_readl(qts, RES_PHYS + 4 * slot) != value &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, RES_PHYS + 4 * slot), ==, value);
}

static void migration_rig(char **dir, char **path, char **uri)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    Code c = { };

    *dir = g_dir_make_tmp("r4000-sc-migrate-XXXXXX", NULL);
    *path = g_build_filename(*dir, "bios.bin", NULL);
    *uri = g_strdup_printf("unix:%s/migrate.sock", *dir);
    build_migration_program(&c);
    for (unsigned int i = 0; i < c.n; i++) {
        stl_be_p(image + 4 * i, c.w[i]);
    }
    g_assert_true(g_file_set_contents(*path, (char *)image, PROM_SIZE, NULL));
}

static void migration_rig_cleanup(char *dir, char *path, char *uri)
{
    g_autofree char *socket = g_build_filename(dir, "migrate.sock", NULL);

    unlink(socket);
    unlink(path);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_free(dir);
    g_free(path);
    g_free(uri);
}

/* The tags migrate: the destination reads back the tag the source stored. */
static void test_migration(void)
{
    char *dir, *path, *uri;
    const char *machine = "-M malta -cpu R4000,r4000-sc=on -m 256 -accel tcg";
    QTestState *from, *to;

    migration_rig(&dir, &path, &uri);
    from = qtest_initf("%s -bios %s", machine, path);
    to = qtest_initf("%s -bios %s -S -incoming %s", machine, path, uri);
    wait_word(from, M_MARK, MARKED);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_writel(to, RES_PHYS + 4 * M_GO, 1);
    qtest_qmp_assert_success(to, "{ 'execute': 'cont' }");
    wait_word(to, M_DONE, DONE);
    g_assert_cmphex(qtest_readl(to, RES_PHYS + 4 * M_TAG), ==,
                    STORED_TAG & ~0x7fu);
    qtest_quit(from);
    qtest_quit(to);
    migration_rig_cleanup(dir, path, uri);
}

/* A destination without r4000-sc refuses the stream instead of crashing. */
static void test_migration_refused(void)
{
    char *dir, *path, *uri;
    QTestState *from, *to;
    int64_t deadline;

    migration_rig(&dir, &path, &uri);
    from = qtest_initf("-M malta -cpu R4000,r4000-sc=on -m 256 -accel tcg "
                       "-bios %s", path);
    to = qtest_initf("-M malta -cpu R4000 -m 256 -accel tcg -bios %s "
                     "-incoming defer", path);
    wait_word(from, M_MARK, MARKED);
    qtest_qmp_assert_success(to, "{ 'execute': 'migrate-incoming', "
        "'arguments': { 'uri': %s, 'exit-on-error': false } }", uri);
    qtest_qmp_assert_success(from, "{ 'execute': 'migrate', "
        "'arguments': { 'uri': %s } }", uri);
    deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
    for (;;) {
        g_autoptr(QDict) info =
            qtest_qmp_assert_success_ref(to, "{ 'execute': 'query-migrate' }");

        if (g_str_equal(qdict_get_str(info, "status"), "failed")) {
            break;
        }
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        g_usleep(1000);
    }
    qtest_quit(from);
    qtest_quit(to);
    migration_rig_cleanup(dir, path, uri);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/r4000-sc-tags/probe", test_r4000sc_probe);
    qtest_add_func("/r4000-sc-tags/indigo-probe", test_indigo_probe);
    qtest_add_func("/r4000-sc-tags/no-secondary", test_r4000_no_secondary);
    qtest_add_func("/r4000-sc-tags/migration", test_migration);
    qtest_add_func("/r4000-sc-tags/migration-refused", test_migration_refused);
    return g_test_run();
}
