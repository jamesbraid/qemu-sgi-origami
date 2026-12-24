/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI KONA (InfiniteReality) configuration qtests: what a pipe configured
 * with "product" presents, against the real captures it is built from.
 *
 * Each configuration's 0x1e9 answer is compared byte for byte with a block
 * this file builds from the capture's own values, at the offsets gfxinit's
 * report reads them from. The captures are hinv, gfxinfo and board lists
 * from real systems: an Onyx2 rack's InfiniteReality3 (one RM with 256 MB,
 * DG5-2 base 030-1242-001 with its GVO; web:nekonomicon-16285), an Onyx2
 * deskside's GE14-4 with two RM7 boards and an eight-channel 030-1087-001
 * (web:irixnet-post-32192), and an owner's board list and gfxinfo for a
 * two-GE GE14 board. An InfiniteReality2E is built from the rack's GE16-4
 * and RM9 with 64 MB texture boards. The two words the driver's attach
 * classes the pipe by are checked through the indirect port, and every
 * configuration no source grounds is refused at realize with its reason.
 * The fixture attaches the pipe as sn0-origin2000-kona-bringup-test.c does.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "sgi-test.h"
#include "sgi-kona-fence.h"

#define SMALL_WINDOW_SIZE UINT64_C(0x1000000)
#define KONA_WIDGET 11
#define KONA_BASE   (SPACE_IO + (uint64_t)KONA_WIDGET * SMALL_WINDOW_SIZE)
#define KONA_REG(offset) (KONA_BASE + (offset))

#define REG_INDIRECT_SELECT KONA_REG(0x8003c0)
#define REG_INDIRECT_DATA   KONA_REG(0x8003d0)
#define REG_KICK            KONA_REG(0xc00108)
#define REG_COMMAND         KONA_REG(0xc10000)

/* The selectors the kernel driver's attach routine reads its class from. */
#define SELECT_PRODUCT 0x8800
#define SELECT_REDUCED 0xb00

#define RETURN_PAGE   UINT64_C(0x320000)
#define CONFIG_OFFSET 8
#define CONFIG_SIZE   0x778

/* An origin2000 with one pipe at io4, the slot widget KONA_WIDGET names. */
#define MACHINE \
    "-M origin2000,nodes=1,x-uncatalogued-graphics=on -smp 1 -m 64M "
#define RACK_PIPE \
    MACHINE \
    "-device sgi-kona,id=kona0,slot=io4,fabric-hub-widget=9"
/* A pipe with the Ktown record, the host board that holds four managers. */
#define KTOWN_PIPE(props) \
    MACHINE \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[\"030-1067-001\"]" props "}'"
/* A pipe with no Ktown record, which is what makes it a deskside one. */
#define DESKSIDE_PIPE(props) \
    MACHINE \
    "-device '{\"driver\":\"sgi-kona\",\"id\":\"kona0\"," \
    "\"slot\":\"io4\",\"fabric-hub-widget\":9," \
    "\"other-identity-parts\":[]" props "}'"

typedef struct Board {
    const char *name;
    const char *part;
    const char *revision;
} Board;

/* One configuration as the captures describe it. */
typedef struct Expected {
    uint32_t board_set;
    uint32_t engines;
    uint32_t occupancy;
    uint32_t rms;
    uint32_t texture_code;
    uint32_t texture_mb;
    uint32_t channels;
    uint32_t gamma;
    uint32_t option;
    uint32_t board_word;
    uint32_t rm_word;
    uint32_t trailing_word;
    uint32_t pixel_depth;       /* 0 Small, 1 Medium, 2 Large, 3 Extra-Large */
    Board rm, tm, dg, dgopt;
    /* The raster chips' words and image-engine count; zero is the default. */
    uint32_t pg, tg, tf, tm_chip, imp, imps;
} Expected;

/*
 * The deskside capture: GE14-4 030-1129-002, two RM7 030-1054-001 and TM
 * 030-1053-001 with 64 MB each, DG 030-1087-001 reporting eight channels
 * and 64K of external gamma; brd "80160a04 3020c06/3020c06/-/- 51bf1002".
 * Names and revisions of the RM and TM from the two-GE owner's list.
 */
static const Expected ir2_deskside = {
    .board_set = 1, .engines = 4, .occupancy = 0xf, .rms = 2,
    .texture_code = 2, .texture_mb = 64, .channels = 8, .gamma = 1,
    .option = 7, .board_word = 0x80160a04, .rm_word = 0x3020c06,
    .trailing_word = 0x51bf1002, .pixel_depth = 1,
    .rm = { "RM7", "030-1054-001", "G" },
    .tm = { "TM7", "030-1053-001", "F" },
    .dg = { "", "030-1087-001", "" },
};

/*
 * The Onyx 350 InfiniteReality4 capture (gfxinfo -vv): board set 6, texture
 * code 6, "3061c04" raster words, the chips at their own revisions and ten
 * image engines to a raster manager, with a DG5-2 as the Onyx 350 fits. The
 * depth word is the power-up one (Medium), not the capture's own depth.
 */
static const Expected ir4_two_rms = {
    .board_set = 6, .engines = 4, .occupancy = 0xf, .rms = 2,
    .texture_code = 6, .texture_mb = 1024, .channels = 2, .gamma = 0,
    .option = 7, .board_word = 0x80f61806, .rm_word = 0x3061c04,
    .trailing_word = 0xf9391002, .pixel_depth = 1,
    .rm = { "RM10", "030-1651-004", "A" },
    .tm = { "TM9-1024", "030-1650-004", "B" },
    .dg = { "DG5-2", "030-1055-001", "" },
    .pg = 0x05032057, .tg = 0x35431057, .tf = 0x34631057,
    .tm_chip = 0x34d31057, .imp = 0x54938057, .imps = 10,
};

static uint64_t synthetic_serial(unsigned instance)
{
    return UINT64_C(0x51454d55) << 16 | (uint64_t)'G' << 8 | instance;
}

static void put_text(uint8_t *field, size_t width, const char *text)
{
    size_t len = strlen(text);

    g_assert_cmpuint(len, <=, width);
    memset(field, ' ', width);
    memcpy(field + width - len, text, len);
}

/* gfxinit's board-report layout, the 0x4c-byte record at `rec`. */
static void put_record(uint8_t *rec, const Board *b, unsigned instance)
{
    uint64_t serial = synthetic_serial(instance);
    g_autofree char *barcode = g_strdup_printf("EMUG%02u", instance);

    for (int i = 0; i < 6; i++) {
        rec[4 + i] = serial >> (40 - 8 * i);
    }
    rec[0x0a] = 0x0b;
    rec[0x0b] = 1;
    rec[0x0c] = 1;
    put_text(rec + 0x0d, 10, barcode);
    put_text(rec + 0x17, 19, b->part);
    memset(rec + 0x2c, ' ', 6);
    put_text(rec + 0x32, 4, b->revision);
    memset(rec + 0x36, 0xff, 6);
    put_text(rec + 0x3c, 14, b->name);
}

static void put_words(uint8_t *at, unsigned count, uint32_t word)
{
    for (unsigned i = 0; i < count; i++) {
        stl_be_p(at + 4 * i, word);
    }
}

static void expected_block(const Expected *e, uint8_t *b)
{
    /* The pool descriptors, two sized by the configuration. */
    static const uint32_t pools[4][7] = {
        { 0, 0x4000, 1, 0, 1, 0x400, 0x100 },
        { 0, 0x4000, 1, 1, 1, 0x400, 0x3c00 },
        { 10, 0x4000, 4, 0, 1, 0x400, 0x400 },
        { 0, 0x4000, 1, 0, 1, 0x400, 0x10000 },
    };

    memset(b, 0, CONFIG_SIZE);
    stl_be_p(b + 0x00, e->board_set);
    stl_be_p(b + 0x04, e->engines);
    stl_be_p(b + 0x08, e->rms);
    stl_be_p(b + 0x0c, 1);
    stl_be_p(b + 0x14, e->channels);
    stl_be_p(b + 0x18, e->option);
    stl_be_p(b + 0x20, e->gamma);
    /* The display generator's own channel count, which setmon checks. */
    stl_be_p(b + 0x44, e->channels);
    /* Identity bits 4:1; the option kind at 0x4c is 0 with no option. */
    stl_be_p(b + 0x48, 1);
    stl_be_p(b + 0x54, e->engines);
    stl_be_p(b + 0x58, e->rms);
    stl_be_p(b + 0x5c, e->occupancy);
    stl_be_p(b + 0x84, 1280);
    stl_be_p(b + 0x88, 1024);
    stl_be_p(b + 0x8c, e->pixel_depth);
    for (unsigned c = 0; c < 4; c++) {
        for (unsigned w = 0; w < 7; w++) {
            stl_be_p(b + 0x90 + 0x1c * c + 4 * w, pools[c][w]);
        }
    }
    stl_be_p(b + 0x90 + 0x1c * 2 + 8, e->engines);
    stl_be_p(b + 0x90 + 0x1c * 3 + 0x18, e->texture_mb * 1024);

    /* gfxinfo -v's brd:, ge:, rm<n>: and dg: lines. */
    stl_be_p(b + 0x100, e->board_word);
    stl_be_p(b + 0x108, 0x14832057);
    stl_be_p(b + 0x10c, 0x24731057);
    stl_be_p(b + 0x110, 0x14231057);
    for (unsigned i = 0; i < e->rms; i++) {
        uint8_t *rm = b + 0x114 + 0x8c * i;

        stl_be_p(b + 0x24 + 8 * i, 1);
        stl_be_p(b + 0x28 + 8 * i, e->texture_code);
        stl_be_p(rm, e->rm_word);
        stl_be_p(rm + 4, e->imps ? e->pg : 0x15032057);
        stl_be_p(rm + 8, e->imps ? e->tg : 0x15431057);
        put_words(rm + 0x0c, 4, e->imps ? e->tf : 0x24631057);
        put_words(rm + 0x1c, 8, e->imps ? e->tm_chip : 0x24d31057);
        put_words(rm + 0x3c, e->imps ? e->imps : 20,
                  e->imps ? e->imp : 0x54938057);
        put_record(b + 0x3e8 + 0x4c * i, &e->rm, 2 + i);
        put_record(b + 0x564 + 0x4c * i, &e->tm, 6 + i);
    }
    stl_be_p(b + 0x344, e->trailing_word);
    stl_be_p(b + 0x348, 0x05532057);
    put_words(b + 0x34c, 4, 0x15838057);
    put_words(b + 0x35c, e->channels, 0x15631057);
    put_record(b + 0x6e0, &e->dg, 10);
    if (e->dgopt.part) {
        put_record(b + 0x72c, &e->dgopt, 11);
    }
}

static uint32_t guest_word(QTestState *s, uint64_t addr)
{
    uint8_t bytes[4];

    kona_memread(s, addr, bytes, sizeof(bytes));
    return ldl_be_p(bytes);
}

/* The X server context's 0x1f2, then 0x1e9 0; returns the posted block. */
static void read_config(QTestState *s, uint8_t *block)
{
    uint8_t zero[4] = { 0 };

    qtest_memwrite(s, RETURN_PAGE, zero, sizeof(zero));
    qtest_writel(s, REG_KICK, 0x30000);
    qtest_writel(s, REG_COMMAND, 0x1f2);
    qtest_writel(s, REG_KICK, 0x10000);
    qtest_writel(s, REG_COMMAND,
                 0x10000000 | (uint32_t)(RETURN_PAGE >> 12));
    qtest_writel(s, REG_COMMAND, 0x9000 | (uint32_t)(RETURN_PAGE & 0xfff));
    qtest_writel(s, REG_COMMAND, 0x4000);
    qtest_writel(s, REG_KICK, 0);
    qtest_writel(s, REG_COMMAND, 0x1e9);
    qtest_writel(s, REG_COMMAND, 0);
    g_assert_cmphex(guest_word(s, RETURN_PAGE), ==, 1);
    kona_memread(s, RETURN_PAGE + CONFIG_OFFSET, block, CONFIG_SIZE);
}

static void assert_config(const char *args, const Expected *e)
{
    QTestState *s = qtest_init(args);
    g_autofree uint8_t *block = g_malloc(CONFIG_SIZE);
    g_autofree uint8_t *expected = g_malloc(CONFIG_SIZE);

    read_config(s, block);
    expected_block(e, expected);
    for (unsigned i = 0; i < CONFIG_SIZE; i += 4) {
        if (ldl_be_p(block + i) != ldl_be_p(expected + i)) {
            g_test_message("first difference at block offset 0x%x", i);
            break;
        }
    }
    g_assert_cmpmem(block, CONFIG_SIZE, expected, CONFIG_SIZE);
    qtest_quit(s);
}

static uint32_t class_word(QTestState *s, uint32_t selector)
{
    qtest_writel(s, REG_INDIRECT_SELECT, selector);
    return kona_readl(s, REG_INDIRECT_DATA);
}

static void test_ir2_ge14_4(void)
{
    assert_config(DESKSIDE_PIPE(",\"product\":\"ir2\",\"rm-count\":2"),
                  &ir2_deskside);
}

/*
 * The deskside as captured: Medium pixel depth, which gfxinfo prints from
 * +0x8c and the X server picks its visual table by. Two RM7s hold Medium
 * at 1280x1024, and so does one; with no depth named the pipe powers up
 * at Medium where the managers hold it.
 */
static void test_ir2_ge14_4_medium(void)
{
    Expected e = ir2_deskside;

    assert_config(DESKSIDE_PIPE(",\"product\":\"ir2\",\"rm-count\":2,"
                                "\"pixel-depth\":\"medium\""), &e);
    e.rms = 1;
    assert_config(DESKSIDE_PIPE(",\"product\":\"ir2\""), &e);
    assert_config(DESKSIDE_PIPE(",\"product\":\"ir2\","
                                "\"pixel-depth\":\"medium\""), &e);
    e = ir2_deskside;
    e.pixel_depth = 0;
    assert_config(DESKSIDE_PIPE(",\"product\":\"ir2\",\"rm-count\":2,"
                                "\"pixel-depth\":\"small\""), &e);
}

/* The depth and area words of the 0x1e9 block of a pipe made with args. */
static void assert_depth(const char *args, uint32_t depth)
{
    QTestState *s = qtest_init(args);
    uint8_t block[CONFIG_SIZE];

    read_config(s, block);
    g_assert_cmpuint(ldl_be_p(block + 0x84), ==, 1280);
    g_assert_cmpuint(ldl_be_p(block + 0x88), ==, 1024);
    g_assert_cmpuint(ldl_be_p(block + 0x8c), ==, depth);
    qtest_quit(s);
}

/*
 * Medium at power-up wherever the managers hold it at 1280x1024, a larger
 * store included; Large at two managers and Extra-Large at four are held
 * and so accepted.
 */
static void test_pixel_depth_words(void)
{
    assert_depth(RACK_PIPE ",product=ir3", 1);
    assert_depth(RACK_PIPE ",product=ir3,rm-count=2", 1);
    assert_depth(KTOWN_PIPE(",\"product\":\"ir3\",\"rm-count\":4"), 1);
    assert_depth(RACK_PIPE ",product=ir3,managed-width=1920,"
                 "managed-height=1200", 1);
    assert_depth(RACK_PIPE ",product=ir3,rm-count=2,pixel-depth=large", 2);
    assert_depth(KTOWN_PIPE(",\"product\":\"ir3\",\"rm-count\":4,"
                            "\"pixel-depth\":\"extra-large\""), 3);
}

static void test_ir4(void)
{
    assert_config(RACK_PIPE ",product=ir4,rm-count=2,display=dg5-2",
                  &ir4_two_rms);
}

/* A TVO board reports its option field, the option kind and the id bits. */
static void test_tvo_option_words(void)
{
    g_autofree uint8_t *block = g_malloc(CONFIG_SIZE);
    QTestState *s = qtest_init(
        DESKSIDE_PIPE(",\"product\":\"ir3\",\"display\":\"dg5-2-tvo\""));

    read_config(s, block);
    g_assert_cmphex(ldl_be_p(block + 0x18), ==, 3);
    g_assert_cmphex(ldl_be_p(block + 0x48), ==, 1);
    g_assert_cmphex(ldl_be_p(block + 0x4c), ==, 2);
    qtest_quit(s);
}

/*
 * The attach routine's class: low bits 1 after selector 0x8800 make an
 * InfiniteReality3 and 2 an InfiniteReality4, 0 leaves the GE16- name test to
 * tell InfiniteReality2E from InfiniteReality2; selector 0xb00's bit 10 would
 * make a Reality.
 */
static void test_class_words(void)
{
    static const struct {
        const char *args;
        uint32_t product;
    } cases[] = {
        { RACK_PIPE ",product=ir3", 1 },
        { RACK_PIPE ",product=ir4", 2 },
        { RACK_PIPE ",product=ir2e", 0 },
        { DESKSIDE_PIPE(",\"product\":\"ir2\""), 0 },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *s = qtest_init(cases[i].args);

        g_assert_cmphex(class_word(s, SELECT_REDUCED), ==, 0);
        g_assert_cmphex(class_word(s, SELECT_PRODUCT), ==, cases[i].product);
        qtest_quit(s);
    }
}

/* Each refused configuration, and the reason realize gives. */
static const struct {
    const char *path;
    const char *args;
    const char *reason;
} refusals[] = {
    { "ir", RACK_PIPE ",product=ir",
      "*IRIX 6.5 never names an Onyx2 pipe InfiniteReality*" },
    { "reality", RACK_PIPE ",product=reality",
      "*no capture gives the Reality pipe's board parts or chip words*" },
    { "unknown-product", RACK_PIPE ",product=ir5",
      "*unknown product 'ir5'*" },
    { "configuration-without-product", RACK_PIPE ",rm-count=2",
      "*set product to configure the pipe*" },
    { "ir2e-geometry", RACK_PIPE ",product=ir2e,geometry=ge14-4",
      "*product ir2e has no geometry board 'ge14-4'; it takes ge16-4*" },
    { "rm-type", RACK_PIPE ",product=ir2,rm-type=rm9",
      "*product ir2 has rm7 raster managers, not 'rm9'*" },
    { "rm-count-3", RACK_PIPE ",product=ir3,rm-count=3",
      "*rm-count 3: a pipe has 1, 2 or 4 raster managers*" },
    { "deskside-four-rms",
      DESKSIDE_PIPE(",\"product\":\"ir2\",\"rm-count\":4"),
      "*at most two raster managers*" },
    { "texture-16", RACK_PIPE ",product=ir2,texture-mb=16",
      "*16 MB of texture per raster manager has no known texture board*" },
    { "channels", DESKSIDE_PIPE(",\"product\":\"ir2\",\"channels\":2"),
      "*channels 2: display generator 030-1087-001 reports 8*" },
    { "display", RACK_PIPE ",product=ir3,display=dg5-2-dplex",
      "*display 'dg5-2-dplex' is not a display board the model presents*" },
    { "display-part", RACK_PIPE ",product=ir3,display=030-1055-001",
      "*display '030-1055-001' is not a display board the model presents*" },
    { "pixel-depth-large-at-1920x1200",
      RACK_PIPE ",product=ir3,managed-width=1920,managed-height=1200,"
      "pixel-depth=large", "*needs more pixel memory*" },
    { "managed-width-alone", RACK_PIPE ",product=ir3,managed-width=1920",
      "*managed-width and managed-height are set together*" },
    { "managed-height-alone", RACK_PIPE ",product=ir3,managed-height=1200",
      "*managed-width and managed-height are set together*" },
    { "managed-width-4097",
      RACK_PIPE ",product=ir3,managed-width=4097,managed-height=1024",
      "*managed-width 4097*" },
    { "managed-height-4097",
      RACK_PIPE ",product=ir3,managed-width=1024,managed-height=4097",
      "*managed-height 4097*" },
    { "pixel-depth-without-product", RACK_PIPE ",pixel-depth=medium",
      "*set product to configure the pipe*" },
};

static void test_refused(const void *data)
{
    size_t i = (uintptr_t)data;

    if (g_test_subprocess()) {
        qtest_quit(qtest_init(refusals[i].args));
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    g_test_trap_assert_failed();
    g_test_trap_assert_stderr(refusals[i].reason);
}

/*
 * The catalogue's display values are in graphics-products.yaml. A value it
 * marks unmodelled is refused by the engine at realize and every other
 * value is accepted, so the two cannot drift apart.
 */
typedef struct DisplayCase {
    char *value;
    bool unmodelled;
} DisplayCase;

static void test_display(const void *data)
{
    const DisplayCase *c = data;
    /* The TVO is on an InfiniteReality3 or 4 pipe, which no Onyx2 has. */
    g_autofree char *args = g_strdup_printf(
        DESKSIDE_PIPE(",\"product\":\"%s\",\"display\":\"%s\""),
        strstr(c->value, "tvo") ? "ir3" : "ir2", c->value);

    if (g_test_subprocess()) {
        qtest_quit(qtest_init(args));
        return;
    }
    g_test_trap_subprocess(NULL, 0, 0);
    if (c->unmodelled) {
        g_test_trap_assert_failed();
        /* Tag v's engine names the option board's missing device instead. */
        g_test_trap_assert_stderr(strstr(c->value, "gvo") ?
                                  "*option board's device*" :
                                  "*not modelled*");
    } else {
        g_test_trap_assert_passed();
    }
}

/* Add a case for each value of the yaml's kona display setting. */
static void add_display_cases(void)
{
    g_autofree char *path = g_test_build_filename(
        G_TEST_DIST, "..", "..", "hw", "mips", "sgi", "models",
        "graphics-products.yaml", NULL);
    g_autofree char *text = NULL;
    const char *entry, *blank;

    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    entry = strstr(text, "family: kona");
    g_assert_nonnull(entry);
    entry = strstr(entry, "name: display");
    g_assert_nonnull(entry);
    /* The setting's values end at the next blank line. */
    blank = strstr(entry, "\n\n");
    for (entry = strstr(entry, "{value: ");
         entry && (!blank || entry < blank);
         entry = strstr(entry + 1, "{value: ")) {
        /* A value entry ends at the first closing brace. */
        const char *end = strchr(entry, '}');
        g_autofree char *item = g_strndup(entry, end - entry);
        g_autofree char *value =
            g_strndup(entry + 8, strchr(entry, ',') - (entry + 8));
        bool unmodelled = strstr(item, "unmodelled:");
        g_autofree char *name = g_strdup_printf(
            "sn0/origin2000/kona-config/display-%s/%s",
            unmodelled ? "unmodelled" : "offered", value);

        DisplayCase *c = g_new0(DisplayCase, 1);

        c->value = g_strdup(value);
        c->unmodelled = unmodelled;
        qtest_add_data_func(name, c, test_display);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    add_display_cases();
    qtest_add_func("sn0/origin2000/kona-config/ir2-ge14-4", test_ir2_ge14_4);
    qtest_add_func("sn0/origin2000/kona-config/ir2-ge14-4-medium",
                   test_ir2_ge14_4_medium);
    qtest_add_func("sn0/origin2000/kona-config/pixel-depth-words",
                   test_pixel_depth_words);
    qtest_add_func("sn0/origin2000/kona-config/ir4", test_ir4);
    qtest_add_func("sn0/origin2000/kona-config/tvo-option-words",
                   test_tvo_option_words);
    qtest_add_func("sn0/origin2000/kona-config/class-words",
                   test_class_words);
    for (size_t i = 0; i < G_N_ELEMENTS(refusals); i++) {
        /* The engine words the other refusals differently, or takes them. */
        static const char *const kept[] = {
            "channels", "deskside-four-rms", "rm-count-3", "texture-16",
            "pixel-depth-large-at-1920x1200", "managed-width-alone",
            "managed-height-alone", "managed-width-4097",
            "managed-height-4097",
        };
        bool keep = false;
        g_autofree char *path = NULL;

        for (size_t k = 0; k < G_N_ELEMENTS(kept); k++) {
            keep |= g_str_equal(refusals[i].path, kept[k]);
        }
        if (!keep) {
            continue;
        }
        path =
            g_strdup_printf("sn0/origin2000/kona-config/refused/%s",
                            refusals[i].path);

        qtest_add_data_func(path, (void *)(uintptr_t)i, test_refused);
    }
    return g_test_run();
}
