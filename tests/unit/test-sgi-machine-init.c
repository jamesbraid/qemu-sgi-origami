/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Run qemu-sgi-machine-init as a launcher does and check what it accepts,
 * what it refuses and what it leaves behind. All images are synthetic.
 */
#include "qemu/osdep.h"
#ifndef _WIN32
#include <sys/resource.h>
#endif
#include "qemu/bswap.h"
#include "hw/rtc/m48t35-ip27.h"

typedef struct ToolRun {
    int status;
    char *out;
    char *err;
} ToolRun;

static const char *tool;
static char *scratch;
/* Runs pass --skip-fsync: fsync took 10-22 s a run on a busy CI disk. */
static bool sync_runs;

static void tool_run_clear(ToolRun *run)
{
    g_free(run->out);
    g_free(run->err);
}

/* Run the tool with @args, after running @setup in the child if given. */
static ToolRun run_toolv(GSpawnChildSetupFunc setup, const char *const *args)
{
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    g_autoptr(GError) error = NULL;
    ToolRun run = { 0 };

    g_ptr_array_add(argv, (gpointer)tool);
    if (!sync_runs) {
        g_ptr_array_add(argv, (gpointer)"--skip-fsync");
    }
    for (; *args; args++) {
        g_ptr_array_add(argv, (gpointer)*args);
    }
    g_ptr_array_add(argv, NULL);

    g_assert_true(g_spawn_sync(NULL, (char **)argv->pdata, NULL,
                               G_SPAWN_DEFAULT, setup, NULL, &run.out,
                               &run.err, &run.status, &error));
    g_assert_no_error(error);
    return run;
}

/* Run the tool with the NULL-terminated arguments after argv[0]. */
static ToolRun run_tool(const char *first, ...)
{
    g_autoptr(GPtrArray) args = g_ptr_array_new();
    const char *arg;
    va_list ap;

    va_start(ap, first);
    for (arg = first; arg; arg = va_arg(ap, const char *)) {
        g_ptr_array_add(args, (gpointer)arg);
    }
    va_end(ap);
    g_ptr_array_add(args, NULL);
    return run_toolv(NULL, (const char *const *)args->pdata);
}

static bool run_succeeded(const ToolRun *run)
{
    return g_spawn_check_exit_status(run->status, NULL);
}

/* The tool failed, said @message and printed nothing on stdout. */
static void assert_refused(const ToolRun *run, const char *message)
{
    if (!strstr(run->err, message)) {
        g_printerr("expected '%s' in:\n%s", message, run->err);
    }
    g_assert_false(run_succeeded(run));
    g_assert_nonnull(strstr(run->err, message));
    g_assert_cmpstr(run->out, ==, "");
}

static char *scratch_path(const char *name)
{
    return g_build_filename(scratch, name, NULL);
}

static void test_help(void)
{
    ToolRun run = run_tool("--help", NULL);

    g_assert_true(run_succeeded(&run));
    g_assert_nonnull(strstr(run.out, "--machine OPTIONS"));
    g_assert_nonnull(strstr(run.out, "--skip-fsync"));
    tool_run_clear(&run);
}

/* Every listed selection appears once, and nothing else is printed. */
static void test_machine_help(void)
{
    static const char *const listed[] = {
        "origin200,topology=origin200,nodes=1",
        "origin200,topology=origin200-gigachannel,nodes=1",
        "origin2000,topology=origin2000-deskside,nodes=2",
        "origin300,topology=origin300,nodes=1",
        "fuel,topology=fuel,nodes=1",
        "octane,topology=octane,nodes=1",
        "altix350",
    };
    ToolRun run = run_tool("--machine", "help", NULL);
    g_auto(GStrv) lines = NULL;
    size_t i;

    g_assert_true(run_succeeded(&run));
    g_assert_cmpstr(run.err, ==, "");
    lines = g_strsplit(run.out, "\n", -1);
    for (i = 0; i < ARRAY_SIZE(listed); i++) {
        g_autofree char *prefix = g_strdup_printf("%s ", listed[i]);
        unsigned int count = 0;
        char **line;

        for (line = lines; *line; line++) {
            count += g_str_has_prefix(*line, prefix);
        }
        g_assert_cmpuint(count, ==, 1);
    }
    tool_run_clear(&run);
}

static void test_usage_errors(void)
{
    g_autofree char *dir = scratch_path("usage");
    ToolRun run;

    run = run_tool(dir, NULL);
    assert_refused(&run, "--machine is required");
    tool_run_clear(&run);

    run = run_tool("--machine", "help", dir, NULL);
    assert_refused(&run, "--machine help takes no other arguments");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--boot-prom", "prom", NULL);
    assert_refused(&run, "no directory named");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--boot-prom", "prom", dir, "extra", NULL);
    assert_refused(&run, "unexpected argument 'extra'");
    tool_run_clear(&run);

    run = run_tool("--frobnicate", NULL);
    assert_refused(&run, "--help");
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

static void test_unknown_machine(void)
{
    g_autofree char *dir = scratch_path("unknown");
    ToolRun run;

    run = run_tool("--machine", "vax", "--boot-prom", "prom", dir, NULL);
    assert_refused(&run, "unknown machine 'vax'");
    tool_run_clear(&run);

    /* A selection the machine resolves, but not in the catalogue's words. */
    run = run_tool("--machine", "origin200", "--boot-prom", "prom", dir,
                   NULL);
    assert_refused(&run, "'origin200' is not a listed machine");
    g_assert_nonnull(strstr(run.err,
                            "It selects 'origin200,topology=origin200,"
                            "nodes=1'"));
    tool_run_clear(&run);

    run = run_tool("--machine",
                   "origin200,topology=origin200,nodes=1,memory=64",
                   "--boot-prom", "prom", dir, NULL);
    assert_refused(&run, "machine option 'memory' is not part of a "
                   "catalogue selection");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=3",
                   "--boot-prom", "prom", dir, NULL);
    assert_refused(&run, "topology 'origin200' fits 1 node board, not 3");
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

static void test_inputs_checked(void)
{
    g_autofree char *dir = scratch_path("inputs");
    ToolRun run;

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1", dir,
                   NULL);
    assert_refused(&run, "origin200,topology=origin200,nodes=1 requires "
                   "--boot-prom");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin2000,topology=origin2000-deskside,"
                   "nodes=2", "--boot-prom", "prom", dir, NULL);
    assert_refused(&run, "requires --io-prom");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--boot-prom", "prom", "--io-prom", "io", dir, NULL);
    assert_refused(&run, "origin200,topology=origin200,nodes=1 takes no "
                   "--io-prom");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--boot-prom", "prom", "--prom-variable", "NoACPIIO=1",
                   dir, NULL);
    assert_refused(&run, "origin200,topology=origin200,nodes=1 takes no "
                   "--prom-variable");
    tool_run_clear(&run);

    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--prom-variable", "NoACPIIO", dir, NULL);
    assert_refused(&run, "--prom-variable takes NAME=VALUE");
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

/* Synthetic images: a recognisable pattern, nothing from a real PROM. */
#define PAYLOAD_SIZE 0x40
#define IO_PROM_SIZE 0x3000
#define IP27_CONFIG 0x60
#define IP35_LABEL (8 * 1024 * 1024 + 0x1e0000 + 0x10)
/* The first environment record, after the label. */
#define IP35_RECORDS (8 * 1024 * 1024 + 0x1e0100)
/* The exact payload every Bedrock topology's -bios must be. */
#define IP35_PROM_SIZE 1476264
/* The O2's flash array, which its PROM image fills exactly. */
#define O2_PROM_SIZE (512 * 1024)
/* The Altix 350's firmware, and its flash: the firmware and 2 MiB below it. */
#define ALTIX_PROM_SIZE (6 * 1024 * 1024)
#define ALTIX_FLASH_SIZE (8 * 1024 * 1024)
#define ALTIX_FIRMWARE_OFFSET 0x200000

typedef struct StoreSize {
    const char *name;
    size_t size;
} StoreSize;

static char *boot_prom;
static char *ip35_prom;
static char *o2_prom;
static char *altix_prom;
static char *io_prom;

static char *make_image(const char *name, size_t size, uint8_t seed)
{
    g_autofree uint8_t *bytes = g_malloc(size);
    char *path = scratch_path(name);
    size_t i;

    for (i = 0; i < size; i++) {
        bytes[i] = seed + i * 7;
    }
    g_assert_true(g_file_set_contents(path, (char *)bytes, size, NULL));
    return path;
}

static uint8_t *read_store(const char *dir, const char *name, gsize *size)
{
    g_autofree char *path = g_strdup_printf("%s/%s.raw", dir, name);
    char *bytes;

    g_assert_true(g_file_get_contents(path, &bytes, size, NULL));
    return (uint8_t *)bytes;
}

/* The first @len bytes of a store: its configuration lives there. */
static void read_store_head(const char *dir, const char *name, uint8_t *buf,
                            size_t len)
{
    g_autofree char *path = g_strdup_printf("%s/%s.raw", dir, name);
    FILE *f = fopen(path, "rb");

    g_assert_nonnull(f);
    g_assert_cmpuint(fread(buf, 1, len, f), ==, len);
    fclose(f);
}

static void remove_tree(const char *dir)
{
    g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
    const char *name;

    g_assert_nonnull(d);
    while ((name = g_dir_read_name(d))) {
        g_autofree char *path = g_build_filename(dir, name, NULL);

        g_assert_cmpint(g_unlink(path), ==, 0);
    }
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* How many entries @dir holds. */
static unsigned int count_entries(const char *dir)
{
    g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
    unsigned int count = 0;

    g_assert_nonnull(d);
    while (g_dir_read_name(d)) {
        count++;
    }
    return count;
}

/*
 * Create @machine's state in a fresh directory and check that it holds
 * exactly @stores, each its catalogue size. Returns the directory.
 */
static char *create_and_check(const char *stem, const char *machine,
                              bool with_io_prom, const StoreSize *stores,
                              size_t count)
{
    char *dir = scratch_path(stem);
    bool ip35 = g_str_has_prefix(machine, "origin300,") ||
                g_str_has_prefix(machine, "origin3000,") ||
                g_str_has_prefix(machine, "origin350,") ||
                g_str_has_prefix(machine, "onyx350,") ||
                g_str_has_prefix(machine, "onyx4,") ||
                g_str_has_prefix(machine, "tezro,") ||
                g_str_has_prefix(machine, "fuel,");
    bool o2 = g_str_has_prefix(machine, "o2");
    bool altix = g_str_equal(machine, "altix350");
    const char *args[] = {
        "--machine", machine, "--boot-prom",
        ip35 ? ip35_prom : o2 ? o2_prom : altix ? altix_prom : boot_prom,
        dir, NULL, NULL, NULL,
    };
    ToolRun run;
    size_t i;

    if (with_io_prom) {
        args[4] = "--io-prom";
        args[5] = io_prom;
        args[6] = dir;
    }
    run = run_toolv(NULL, args);
    if (!run_succeeded(&run)) {
        g_printerr("%s", run.err);
    }
    g_assert_true(run_succeeded(&run));
    g_assert_cmpstr(run.out, ==, "");
    g_assert_cmpstr(run.err, ==, "");
    tool_run_clear(&run);

    g_assert_cmpuint(count_entries(dir), ==, count);
    for (i = 0; i < count; i++) {
        g_autofree char *path = g_strdup_printf("%s/%s.raw", dir,
                                                stores[i].name);
        GStatBuf st;

        g_assert_cmpint(g_lstat(path, &st), ==, 0);
        g_assert_true(S_ISREG(st.st_mode));
        g_assert_cmpuint(st.st_size, ==, stores[i].size);
    }
    return dir;
}

static void assert_all(const uint8_t *bytes, size_t from, size_t to,
                       uint8_t value)
{
    size_t i;

    for (i = from; i < to; i++) {
        if (bytes[i] != value) {
            g_printerr("byte 0x%zx is 0x%02x, not 0x%02x\n", i, bytes[i],
                       value);
        }
        g_assert_cmphex(bytes[i], ==, value);
    }
}

static void assert_zero_store(const char *dir, const char *name)
{
    gsize size;
    g_autofree uint8_t *bytes = read_store(dir, name, &size);

    assert_all(bytes, 0, size, 0);
}

/*
 * @name holds the fresh IP27 Timekeeper image for the day the tool ran,
 * which lies between @before and the time of this check.
 */
static void assert_fresh_nvram(const char *dir, const char *name,
                               time_t before)
{
    time_t after = time(NULL);
    gsize size;
    g_autofree uint8_t *bytes = read_store(dir, name, &size);
    g_autofree uint8_t *first = g_malloc(M48T35_SIZE);
    g_autofree uint8_t *last = g_malloc(M48T35_SIZE);
    struct tm tm;

    g_assert_cmpuint(size, ==, M48T35_SIZE);
    m48t35_ip27_fresh_image(first, gmtime_r(&before, &tm));
    m48t35_ip27_fresh_image(last, gmtime_r(&after, &tm));
    g_assert_true(!memcmp(bytes, first, size) || !memcmp(bytes, last, size));
}

static void assert_starts_with_payload(const uint8_t *bytes, uint8_t seed)
{
    size_t i;

    for (i = 0; i < PAYLOAD_SIZE; i++) {
        g_assert_cmphex(bytes[i], ==, (uint8_t)(seed + i * 7));
    }
}

/*
 * @name holds a module controller's configuration NVRAM as the controller
 * leaves it after its first power-up: zeroes but for the marker, the
 * password "none", @config and @module.
 */
static void assert_module_nvram(const char *dir, const char *name,
                                uint8_t config, uint8_t module, uint8_t clock)
{
    gsize size;
    g_autofree uint8_t *bytes = read_store(dir, name, &size);

    g_assert_cmpuint(size, ==, 2048);
    assert_all(bytes, 0, 0x700, 0);
    g_assert_cmphex(bytes[0x700], ==, 0x37);
    g_assert_cmpmem(&bytes[0x701], 4, "none", 4);
    assert_all(bytes, 0x705, 0x707, 0);
    g_assert_cmphex(bytes[0x707], ==, config);
    g_assert_cmphex(bytes[0x708], ==, module);
    assert_all(bytes, 0x709, 0x70b, 0);
    g_assert_cmphex(bytes[0x70b], ==, clock);
    assert_all(bytes, 0x70c, size, 0);
}

static void test_origin200(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 }, { "module0-nvram", 2048 },
    };
    time_t before = time(NULL);
    g_autofree char *dir = NULL;
    gsize size;
    g_autofree uint8_t *flash = NULL;

    /* The one run that keeps the tool's default of flushing. */
    sync_runs = true;
    dir = create_and_check("o200", "origin200,topology=origin200,nodes=1",
                           false, stores, ARRAY_SIZE(stores));
    sync_runs = false;
    flash = read_store(dir, "node0-flash", &size);

    /*
     * A payload too short to reach the configuration block leaves the
     * template's block, carrying Origin 200's own values.
     */
    assert_starts_with_payload(flash, 0x27);
    g_assert_cmphex(ldq_be_p(flash + IP27_CONFIG + 0x08), ==,
                    0x69703237636f6e66ULL);
    g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x2c), ==, 15);
    g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x30), ==, 1);
    g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x3c), ==, 4);
    assert_fresh_nvram(dir, "nvram0", before);
    assert_zero_store(dir, "nvram0-clock");
    /* The Origin 200 build: automatic power-up, no module number. */
    assert_module_nvram(dir, "module0-nvram", 0x02, 0, 0x78);
    remove_tree(dir);
}

/*
 * A processor= offering's flash carries that module's mode word and clock,
 * here the R12000's: 4 MiB, cache clock divided by 1.5, system clock by 3,
 * tap 9, at 270 MHz. A name the topology does not offer is refused.
 */
static void test_origin200_processor(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 }, { "module0-nvram", 2048 },
    };
    g_autofree char *dir = create_and_check(
        "o200-r12k",
        "origin200,topology=origin200,nodes=1,processor=r12000-270mhz-4mb",
        false, stores, ARRAY_SIZE(stores));
    g_autofree char *refused = scratch_path("o200-refused");
    gsize size;
    g_autofree uint8_t *flash = read_store(dir, "node0-flash", &size);
    ToolRun run;

    g_assert_cmphex(ldl_be_p(flash + IP27_CONFIG + 0x04), ==, 0x1213ab85);
    g_assert_cmpuint(ldq_be_p(flash + IP27_CONFIG + 0x10), ==, 270000000);
    g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x30), ==, 1);

    run = run_tool("--machine",
                   "origin200,topology=origin200,nodes=1,"
                   "processor=r12000-300mhz-8mb",
                   "--boot-prom", "prom", refused, NULL);
    assert_refused(&run, "topology 'origin200' offers no processor "
                   "'r12000-300mhz-8mb'");
    tool_run_clear(&run);
    g_assert_false(g_file_test(refused, G_FILE_TEST_EXISTS));
    remove_tree(dir);
}

static void test_origin2000(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "node1-flash", 1048576 },
        { "io0-flash", 1048576 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 }, { "module0-nvram", 2048 },
    };
    time_t before = time(NULL);
    g_autofree char *dir = create_and_check(
        "o2k", "origin2000,topology=origin2000-deskside,nodes=2", true,
        stores, ARRAY_SIZE(stores));
    gsize size, size1;
    g_autofree uint8_t *node0 = read_store(dir, "node0-flash", &size);
    g_autofree uint8_t *node1 = read_store(dir, "node1-flash", &size1);
    g_autofree uint8_t *io = read_store(dir, "io0-flash", &size);
    size_t i;

    /* Every node gets the same PROM. */
    g_assert_cmpmem(node0, size, node1, size1);
    /* Origin 2000's catalogue values are the stock image's own. */
    g_assert_cmphex(ldq_be_p(node0 + IP27_CONFIG + 0x08), ==,
                    0x69703237636f6e66ULL);
    g_assert_cmpuint(ldl_be_p(node0 + IP27_CONFIG + 0x2c), ==, 8);
    g_assert_cmpuint(ldl_be_p(node0 + IP27_CONFIG + 0x30), ==, 0);
    g_assert_cmpuint(ldl_be_p(node0 + IP27_CONFIG + 0x3c), ==, 1);
    /* The I/O PROM is kept as supplied, erased after it. */
    for (i = 0; i < IO_PROM_SIZE; i++) {
        g_assert_cmphex(io[i], ==, (uint8_t)(0x06 + i * 7));
    }
    assert_all(io, IO_PROM_SIZE, size, 0xff);
    assert_fresh_nvram(dir, "nvram0", before);
    assert_zero_store(dir, "nvram0-clock");
    /* The Origin 2000 build, and the deskside module's number 1. */
    assert_module_nvram(dir, "module0-nvram", 0, 1, 0);
    remove_tree(dir);
}

/*
 * An Onyx2 deskside's graphics slot keeps its InfiniteReality pipe's flash:
 * 512 KiB, zero apart from the header's state word, 2 big-endian at
 * 0x7ff1c, which the PROM requires before it accepts the pipe.
 */
static void test_onyx2_kona_flash(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "node1-flash", 1048576 },
        { "io0-flash", 1048576 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 }, { "module0-nvram", 2048 },
        { "io4-kona-flash", 524288 },
    };
    g_autofree char *dir = create_and_check(
        "onyx2", "onyx2,topology=onyx2-deskside,nodes=2", true, stores,
        ARRAY_SIZE(stores));
    gsize size;
    g_autofree uint8_t *flash = read_store(dir, "io4-kona-flash", &size);

    g_assert_cmpuint(size, ==, 524288);
    g_assert_cmphex(ldl_be_p(flash + 0x7ff1c), ==, 2);
    assert_all(flash, 0, 0x7ff1c, 0);
    assert_all(flash, 0x7ff20, size, 0);
    remove_tree(dir);
}

static void test_origin200_gigachannel(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "io0-flash", 1048576 },
        { "nvram0", 32768 }, { "nvram0-clock", 16 },
        { "module0-nvram", 2048 },
    };
    g_autofree char *dir = create_and_check(
        "o200-gigachannel", "origin200,topology=origin200-gigachannel,nodes=1",
        true, stores, ARRAY_SIZE(stores));

    remove_tree(dir);
}

static void check_ip35_flash(const char *dir)
{
    gsize size;
    g_autofree uint8_t *flash = read_store(dir, "node0-flash", &size);

    assert_starts_with_payload(flash, 0x27);
    g_assert_cmphex(flash[IP35_PROM_SIZE - 1], ==,
                    (uint8_t)(0x27 + (IP35_PROM_SIZE - 1) * 7));
    assert_all(flash, IP35_PROM_SIZE, IP35_PROM_SIZE + 0x1000, 0xff);
    /* The blank-media label in position one, and nothing else there. */
    g_assert_cmphex(ldl_be_p(flash + IP35_LABEL), ==, 0x504c4f49);
    assert_all(flash, 8 * 1024 * 1024, IP35_LABEL - 0x10, 0xff);
}

/*
 * @name holds a Disable record for each empty slot in @slots ("BD") in
 * order from the first record position, then erased bytes.
 */
static void check_disable_records(const char *dir, const char *name,
                                  const char *slots)
{
    static const char value[] = "32: CPU failed early init.";
    gsize size;
    g_autofree uint8_t *flash = read_store(dir, name, &size);
    const uint8_t *record = flash + IP35_RECORDS;

    for (; *slots; slots++, record += 64) {
        g_autofree char *slot_name = g_strdup_printf("Disable%c", *slots);

        g_assert_cmphex(record[0], ==, 0x10);
        g_assert_cmpstr((const char *)record + 1, ==, slot_name);
        assert_all(record, 1 + strlen(slot_name), 16, 0);
        g_assert_cmpstr((const char *)record + 16, ==, value);
        assert_all(record, 16 + sizeof(value), 64, 0);
    }
    assert_all(flash, record - flash, size, 0xff);
}

/* Create @machine's state for @population in the new directory @stem. */
static char *create_population(const char *stem, const char *machine,
                               const char *population)
{
    char *dir = scratch_path(stem);
    ToolRun run = run_tool("--machine", machine, "--population", population,
                           "--boot-prom", ip35_prom, dir, NULL);

    if (!run_succeeded(&run)) {
        g_printerr("%s", run.err);
    }
    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);
    return dir;
}

/*
 * The two-processor Origin 300, the default, fits slots A and C: its flash
 * records B and D as disabled. Four processors leave no slot empty.
 */
static void test_origin300_populations(void)
{
    g_autofree char *two = create_population(
        "o300-2", "origin300,topology=origin300,nodes=1", "2");
    g_autofree char *four = create_population(
        "o300-4", "origin300,topology=origin300,nodes=1", "4");

    check_ip35_flash(two);
    check_disable_records(two, "node0-flash", "BD");
    check_ip35_flash(four);
    check_disable_records(four, "node0-flash", "");
    remove_tree(two);
    remove_tree(four);
}

/*
 * Each chassis gets the records its own count leaves empty, including the
 * mixed pairs, which -M does not name. Each state goes before the next.
 */
static void test_origin300_pair_population(void)
{
    static const struct {
        const char *population, *node0, *node1;
    } cases[] = {
        { "2:2", "BD", "BD" }, { "4:2", "", "BD" }, { "2:4", "BD", "" },
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *dir = create_population(
            "o300-pair", "origin300,topology=origin300-two-chassis,nodes=2",
            cases[i].population);

        check_disable_records(dir, "node0-flash", cases[i].node0);
        check_disable_records(dir, "node1-flash", cases[i].node1);
        remove_tree(dir);
    }
}

/*
 * A population the selection does not offer, or spell as a plain count, is
 * refused before any file.
 */
static void test_population_refused(void)
{
    static const char *const spellings[] = { "3", "+2", "02", "2:" };
    int i;

    for (i = 0; i < ARRAY_SIZE(spellings); i++) {
        g_autofree char *dir = scratch_path("o300-refused");
        g_autofree char *message = g_strdup_printf(
            "origin300,topology=origin300,nodes=1 has no population '%s'",
            spellings[i]);
        ToolRun run = run_tool("--machine",
                               "origin300,topology=origin300,nodes=1",
                               "--population", spellings[i],
                               "--boot-prom", ip35_prom, dir, NULL);

        assert_refused(&run, message);
        g_assert_nonnull(strstr(run.err, "It offers 2, 4."));
        tool_run_clear(&run);
        g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
    }
}

/* A -M that names its population accepts the same one and refuses another. */
static void test_population_named_twice(void)
{
    static const char machine[] =
        "origin300,topology=origin300-two-chassis,nodes=2,population=4:2";
    g_autofree char *same = scratch_path("o300-named-same");
    g_autofree char *other = scratch_path("o300-named-other");
    ToolRun run = run_tool("--machine", machine, "--population", "4:2",
                           "--boot-prom", ip35_prom, same, NULL);

    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);
    check_disable_records(same, "node0-flash", "");
    check_disable_records(same, "node1-flash", "BD");
    remove_tree(same);

    run = run_tool("--machine", machine, "--population", "2:2",
                   "--boot-prom", ip35_prom, other, NULL);
    assert_refused(&run, "names a population, not '2:2'");
    tool_run_clear(&run);
    g_assert_false(g_file_test(other, G_FILE_TEST_EXISTS));
}

static void test_origin300(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 16777216 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 },
    };
    g_autofree char *dir = create_and_check(
        "o300", "origin300,topology=origin300,nodes=1", false, stores,
        ARRAY_SIZE(stores));

    check_ip35_flash(dir);
    check_disable_records(dir, "node0-flash", "BD");
    assert_zero_store(dir, "nvram0");
    remove_tree(dir);
}

typedef struct OfferingCase {
    const char *machine;
    uint32_t mode_word;
    uint32_t clock_hz;
} OfferingCase;

/*
 * Run @fn(case number + 1, @cases) for each of @count cases at once. A case
 * is a tool run that mostly waits on file writes and syncs, and on a loaded
 * host the waits dominate, so overlapping them cuts the wall time several
 * times.
 */
static void run_cases(GFunc fn, const OfferingCase *cases, size_t count)
{
    GThreadPool *pool = g_thread_pool_new(fn, (gpointer)cases, 8, FALSE,
                                          NULL);

    for (size_t i = 0; i < count; i++) {
        g_assert_true(g_thread_pool_push(pool, GSIZE_TO_POINTER(i + 1),
                                         NULL));
    }
    g_thread_pool_free(pool, FALSE, TRUE);
}

/*
 * Every IP53 and IP59 offering's flash carries the mode word and clock of
 * the processor it fits, not those of its topology's own part or of
 * another board: a topology name is unique, so it names the board too.
 * The IP53 Onyx 350's InfiniteReality slot adds that pipe's flash store.
 */
static void check_ip53_case(gpointer data, gpointer cases)
{
    static const StoreSize stores[] = {
        { "node0-flash", 16777216 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 }, { "widget-10-kona-flash", 524288 },
    };
    size_t i = GPOINTER_TO_SIZE(data) - 1;
    const OfferingCase *c = (const OfferingCase *)cases + i;
    bool kona = g_str_has_prefix(c->machine, "onyx350,topology=onyx350-ip53");
    size_t count = ARRAY_SIZE(stores) - !kona;
    g_autofree char *stem = g_strdup_printf("ip53-%zu", i);
    g_autofree char *dir = create_and_check(stem, c->machine, false, stores,
                                            count);
    uint8_t flash[IP27_CONFIG + 0x18];

    read_store_head(dir, "node0-flash", flash, sizeof(flash));
    g_assert_cmphex(ldl_be_p(flash + IP27_CONFIG + 0x04), ==, c->mode_word);
    g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x14), ==, c->clock_hz);
    remove_tree(dir);
}

static void test_ip53_offerings(void)
{
    static const OfferingCase cases[] = {
        { "origin350,topology=origin350-ip53,nodes=1", 0x589bad85,
          700000000 },
        { "origin350,topology=origin350-ip53,nodes=1,"
          "processor=r16000-800mhz-8mb-rev22", 0x549caf85, 800000000 },
        { "origin350,topology=origin350-ip59,nodes=1", 0x4aedb385,
          1000000000 },
        { "onyx350,topology=onyx350-ip53,nodes=1", 0x549caf85, 800000000 },
        { "onyx350,topology=onyx350-ip59,nodes=1", 0x4aedb385, 1000000000 },
        { "onyx4,topology=onyx4,nodes=1", 0x4aedb385, 1000000000 },
        { "tezro,topology=tezro-one-processor,nodes=1", 0x589bad85,
          700000000 },
        { "tezro,topology=tezro-ip53,nodes=1", 0x589bad85, 700000000 },
        { "tezro,topology=tezro-ip53,nodes=1,"
          "processor=r16000-800mhz-4mb-rev22", 0x549baf85, 800000000 },
        { "tezro,topology=tezro-ip53,nodes=1,"
          "processor=r16000-800mhz-8mb-rev22", 0x549caf85, 800000000 },
        { "tezro,topology=tezro-ip59,nodes=1", 0x4aedb385, 1000000000 },
        { "tezro,topology=tezro-rack-ip53,nodes=1", 0x589bad85, 700000000 },
        { "tezro,topology=tezro-rack-ip53,nodes=1,"
          "processor=r16000-800mhz-4mb-rev22", 0x549baf85, 800000000 },
        { "tezro,topology=tezro-rack-ip53,nodes=1,"
          "processor=r16000-800mhz-8mb-rev22", 0x549caf85, 800000000 },
        { "tezro,topology=tezro-rack-ip59,nodes=1", 0x4aedb385,
          1000000000 },
    };

    run_cases(check_ip53_case, cases, ARRAY_SIZE(cases));
}

/*
 * The Origin 3000's C-brick takes its clock and flash configuration word
 * from the processor option the offering selects, and the Cx-brick's from
 * its IP53 or IP59 board. Every node's flash carries them.
 */
static void check_origin3000_case(gpointer data, gpointer cases)
{
    static const StoreSize two_nodes[] = {
        { "node0-flash", 16777216 }, { "node1-flash", 16777216 },
        { "nvram0", 32768 }, { "nvram0-clock", 16 },
    };
    static const StoreSize four_nodes[] = {
        { "node0-flash", 16777216 }, { "node1-flash", 16777216 },
        { "node2-flash", 16777216 }, { "node3-flash", 16777216 },
        { "nvram0", 32768 }, { "nvram0-clock", 16 },
    };
    size_t i = GPOINTER_TO_SIZE(data) - 1;
    const OfferingCase *c = (const OfferingCase *)cases + i;
    bool four = strstr(c->machine, "nodes=4") != NULL;
    const StoreSize *stores = four ? four_nodes : two_nodes;
    size_t count = four ? ARRAY_SIZE(four_nodes) : ARRAY_SIZE(two_nodes);
    g_autofree char *stem = g_strdup_printf("o3000-%zu", i);
    g_autofree char *dir = create_and_check(stem, c->machine, false, stores,
                                            count);

    for (int node = 0; node < (four ? 4 : 2); node++) {
        g_autofree char *name = g_strdup_printf("node%d-flash", node);
        uint8_t flash[IP27_CONFIG + 0x18];

        read_store_head(dir, name, flash, sizeof(flash));
        g_assert_cmphex(ldl_be_p(flash + IP27_CONFIG + 0x04), ==,
                        c->mode_word);
        g_assert_cmpuint(ldl_be_p(flash + IP27_CONFIG + 0x14), ==,
                         c->clock_hz);
    }
    remove_tree(dir);
}

static void test_origin3000_offerings(void)
{
    static const OfferingCase cases[] = {
        { "origin3000,topology=origin3200,nodes=2", 0x5414a785, 400000000 },
        { "origin3000,topology=origin3200,nodes=2,"
          "processor=r14000-500mhz-8mb", 0x549ca985, 500000000 },
        { "origin3000,topology=origin3200,nodes=2,"
          "processor=r14000-600mhz-8mb", 0x549cab85, 600000000 },
        { "origin3000,topology=origin3200,nodes=2,"
          "processor=r16000-800mhz-8mb", 0x569caf85, 800000000 },
        { "origin3000,topology=onyx3000,nodes=2", 0x5414a785, 400000000 },
        { "origin3000,topology=onyx3000,nodes=2,"
          "processor=r14000-500mhz-8mb", 0x549ca985, 500000000 },
        { "origin3000,topology=onyx3000,nodes=2,"
          "processor=r14000-600mhz-8mb", 0x549cab85, 600000000 },
        { "origin3000,topology=onyx3000,nodes=2,"
          "processor=r16000-800mhz-8mb", 0x569caf85, 800000000 },
        { "origin3000,topology=origin3400,nodes=4", 0x5414a785, 400000000 },
        { "origin3000,topology=origin3400,nodes=4,"
          "processor=r14000-500mhz-8mb", 0x549ca985, 500000000 },
        { "origin3000,topology=origin3400,nodes=4,"
          "processor=r14000-600mhz-8mb", 0x549cab85, 600000000 },
        { "origin3000,topology=origin3400,nodes=4,"
          "processor=r16000-800mhz-8mb", 0x569caf85, 800000000 },
        { "origin3000,topology=origin3900-ip53,nodes=4", 0x549cad85,
          700000000 },
        { "origin3000,topology=origin3900-memory-node,nodes=4", 0x549cad85,
          700000000 },
        { "origin3000,topology=origin3900-ip59,nodes=4", 0x4aedb385,
          1000000000 },
    };

    run_cases(check_origin3000_case, cases, ARRAY_SIZE(cases));
}

/*
 * The O2's PROM is the flash array as supplied. Its state record starts as
 * zeroes, which the machine takes as a flash nothing has programmed, and the
 * DS1685's RAM and clock record start zeroed.
 */
static void test_o2(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", O2_PROM_SIZE }, { "node0-flash-state", 512 },
        { "nvram0", 512 }, { "nvram0-clock", 24 },
    };
    static const char *const machines[] = { "o2", "o2plus" };

    for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
        g_autofree char *dir = create_and_check("o2", machines[i], false,
                                                stores, ARRAY_SIZE(stores));
        gsize size;
        g_autofree uint8_t *flash = read_store(dir, "node0-flash", &size);

        g_assert_cmpuint(size, ==, O2_PROM_SIZE);
        for (size_t offset = 0; offset < size; offset++) {
            g_assert_cmphex(flash[offset], ==, (uint8_t)(0x31 + offset * 7));
        }
        assert_zero_store(dir, "node0-flash-state");
        assert_zero_store(dir, "nvram0");
        assert_zero_store(dir, "nvram0-clock");
        remove_tree(dir);
    }
}

/* The O2 flash with --prom-variable: the record at 0x4000, the rest kept. */
static void test_o2_prom_variable(void)
{
    static const char *const machines[] = { "o2", "o2plus" };

    for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
        g_autofree char *dir = scratch_path("o2-variable");
        g_autofree uint8_t *flash = NULL;
        ToolRun run = run_tool("--machine", machines[i], "--boot-prom", o2_prom,
                               "--prom-variable", "console=d",
                               "--prom-variable", "volume=90", dir, NULL);
        const uint8_t *rec;
        uint32_t sum = 0;
        gsize size;

        g_assert_true(run_succeeded(&run));
        tool_run_clear(&run);
        flash = read_store(dir, "node0-flash", &size);
        g_assert_cmpuint(size, ==, O2_PROM_SIZE);
        rec = flash + 0x4000;
        g_assert_cmpmem(rec + 8, 4, "\x53\x48\x44\x52", 4);
        for (size_t at = 0; at < 0x3f0; at += 4) {
            sum += ldl_be_p(rec + at);
            if (at == 0x3c) {
                g_assert_cmphex(sum, ==, 0);
                sum = 0;
            }
        }
        g_assert_cmphex(sum, ==, 0);
        g_assert_cmpstr((char *)rec + 0x40, ==, "AutoLoad=Yes");
        g_assert_cmpstr((char *)rec + 0x4d, ==, "console=d");
        g_assert_cmpstr((char *)rec + 0x6d, ==, "volume=90");
        for (size_t offset = 0; offset < size; offset++) {
            if (offset < 0x4000 || offset >= 0x4400) {
                g_assert_cmphex(flash[offset], ==,
                                (uint8_t)(0x31 + offset * 7));
            }
        }
        assert_zero_store(dir, "node0-flash-state");
        remove_tree(dir);
    }
}

/* A bad variable or an unfit record is refused before anything is made. */
static void test_o2_prom_variable_refused(void)
{
    g_autofree char *dir = scratch_path("o2-variable-refused");
    g_autofree char *big = g_strdup_printf("big=%01000d", 0);
    const char *const bad[] = { "bad name=1", "=1", "console=d\n", big };
    ToolRun run;

    for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
        run = run_tool("--machine", "o2", "--boot-prom", o2_prom,
                       "--prom-variable", bad[i], dir, NULL);
        assert_refused(&run, "PROM variable");
        tool_run_clear(&run);
        g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
    }
}

/* --print-prom-variables lists what --prom-variable wrote, one per line. */
static void test_o2_print_prom_variables(void)
{
    g_autofree char *dir = scratch_path("o2-print");
    g_autofree char *flash = scratch_path("o2-print/node0-flash.raw");
    g_autofree uint8_t *bytes = NULL;
    ToolRun run = run_tool("--machine", "o2", "--boot-prom", o2_prom,
                           "--prom-variable", "console=d", dir, NULL);
    gsize size;

    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);

    run = run_tool("--print-prom-variables", flash, NULL);
    g_assert_true(run_succeeded(&run));
    g_assert_cmpstr(run.out, ==,
                    "AutoLoad=Yes\nconsole=d\ndiskless=0\ndbaud=9600\n"
                    "volume=80\nsgilogo=y\nmonitor=h\nTimeZone=PST8PDT\n"
                    "netaddr=192.0.2.1\ncrt_option=1\n");
    tool_run_clear(&run);

    /* A record the PROM would discard lists nothing. */
    g_assert_true(g_file_get_contents(flash, (char **)&bytes, &size, NULL));
    bytes[0x4048] ^= 1;
    g_assert_true(g_file_set_contents(flash, (char *)bytes, size, NULL));
    run = run_tool("--print-prom-variables", flash, NULL);
    g_assert_true(run_succeeded(&run));
    g_assert_cmpstr(run.out, ==, "");
    tool_run_clear(&run);
    remove_tree(dir);
}

/* A file with no record, or not a flash, is refused; so is mixing modes. */
static void test_o2_print_prom_variables_refused(void)
{
    ToolRun run = run_tool("--print-prom-variables", o2_prom, NULL);

    assert_refused(&run, "no PROM environment record");
    tool_run_clear(&run);
    run = run_tool("--print-prom-variables", boot_prom, NULL);
    assert_refused(&run, "must be 524288 bytes");
    tool_run_clear(&run);
    run = run_tool("--print-prom-variables", o2_prom, "--machine", "o2", NULL);
    assert_refused(&run, "--print-prom-variables takes no other arguments");
    tool_run_clear(&run);
    run = run_tool("--print-prom-variables", "/nonexistent/flash.raw", NULL);
    assert_refused(&run, "/nonexistent/flash.raw");
    tool_run_clear(&run);
}

/* An O2 PROM of any other size is refused, and nothing is created. */
static void test_o2_prom_size(void)
{
    g_autofree char *dir = scratch_path("o2-short");
    ToolRun run = run_tool("--machine", "o2", "--boot-prom", boot_prom, dir,
                           NULL);
    g_autofree char *message = g_strdup_printf(
        "PROM image '%s' is %d bytes; the flash holds exactly %d", boot_prom,
        PAYLOAD_SIZE, O2_PROM_SIZE);

    assert_refused(&run, message);
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

/*
 * The Altix 350's 8 MiB flash: firmware at 0x200000, header at 0x10, the first
 * --prom-variable record at 0x100, the rest erased.
 */
static void test_altix350(void)
{
    static const StoreSize stores[] = { { "node0-flash", ALTIX_FLASH_SIZE } };
    g_autofree char *dir = create_and_check("altix", "altix350", false,
                                            stores, ARRAY_SIZE(stores));
    g_autofree char *variable_dir = scratch_path("altix-variable");
    g_autofree char *firmware = NULL;
    g_autofree uint8_t *flash = NULL;
    g_autofree uint8_t *with_variable = NULL;
    gsize size;
    ToolRun run;

    g_assert_true(g_file_get_contents(altix_prom, &firmware, &size, NULL));
    g_assert_cmpuint(size, ==, ALTIX_PROM_SIZE);
    flash = read_store(dir, "node0-flash", &size);
    g_assert_cmpuint(size, ==, ALTIX_FLASH_SIZE);
    assert_all(flash, 0, 0x10, 0xff);
    g_assert_cmpmem(flash + 0x10, 8, "IOLP\x01\0\0\0", 8);
    assert_all(flash, 0x18, ALTIX_FIRMWARE_OFFSET, 0xff);
    g_assert_cmpmem(flash + ALTIX_FIRMWARE_OFFSET, ALTIX_PROM_SIZE, firmware,
                    ALTIX_PROM_SIZE);

    run = run_tool("--machine", "altix350", "--boot-prom", altix_prom,
                   "--prom-variable", "NoACPIIO=1", variable_dir, NULL);
    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);
    with_variable = read_store(variable_dir, "node0-flash", &size);
    g_assert_cmpuint(size, ==, ALTIX_FLASH_SIZE);
    g_assert_cmpmem(with_variable + 0x10, 8, "IOLP\x01\0\0\0", 8);
    g_assert_cmphex(with_variable[0x100], ==, 1);
    g_assert_cmpstr((char *)with_variable + 0x101, ==, "NoACPIIO");
    g_assert_cmpstr((char *)with_variable + 0x110, ==, "1");
    g_assert_cmpmem(with_variable + ALTIX_FIRMWARE_OFFSET, ALTIX_PROM_SIZE,
                    firmware, ALTIX_PROM_SIZE);
    remove_tree(variable_dir);
    remove_tree(dir);
}

/* An Altix 350 firmware of any other size is refused, and nothing is made. */
static void test_altix350_prom_size(void)
{
    g_autofree char *dir = scratch_path("altix-short");
    ToolRun run = run_tool("--machine", "altix350", "--boot-prom", boot_prom,
                           dir, NULL);
    g_autofree char *message = g_strdup_printf(
        "PROM image '%s' is %d bytes; the firmware is exactly %d", boot_prom,
        PAYLOAD_SIZE, ALTIX_PROM_SIZE);

    assert_refused(&run, message);
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

/* An IP35 PROM the machine would refuse as -bios is refused here too. */
static void test_ip35_prom_size(void)
{
    g_autofree char *dir = scratch_path("o300-short");
    ToolRun run = run_tool("--machine", "origin300,topology=origin300,nodes=1",
                           "--boot-prom", boot_prom, dir, NULL);
    g_autofree char *message = g_strdup_printf(
        "boot PROM '%s' decodes to %d bytes; origin300,topology=origin300,"
        "nodes=1 needs exactly %d", boot_prom, PAYLOAD_SIZE, IP35_PROM_SIZE);

    assert_refused(&run, message);
    tool_run_clear(&run);
    g_assert_false(g_file_test(dir, G_FILE_TEST_EXISTS));
}

static void test_fuel(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 16777216 }, { "nvram0", 32768 },
        { "nvram0-clock", 16 },
    };
    g_autofree char *dir = create_and_check(
        "fuel", "fuel,topology=fuel,nodes=1", false, stores,
        ARRAY_SIZE(stores));

    check_ip35_flash(dir);
    check_disable_records(dir, "node0-flash", "");
    remove_tree(dir);
}

static void test_octane(void)
{
    static const StoreSize stores[] = {
        { "node0-flash", 1048576 }, { "nvram0", 512 },
        { "nvram0-clock", 24 },
    };
    g_autofree char *dir = create_and_check(
        "octane", "octane,topology=octane,nodes=1", false, stores,
        ARRAY_SIZE(stores));
    gsize size;
    g_autofree uint8_t *flash = read_store(dir, "node0-flash", &size);

    assert_starts_with_payload(flash, 0x27);
    assert_all(flash, PAYLOAD_SIZE, size, 0xff);
    assert_zero_store(dir, "nvram0");
    remove_tree(dir);
}

/*
 * A version-6 single-segment container holding the PAYLOAD_SIZE-byte
 * pattern make_image() writes for @seed, stored rather than compressed.
 * The header fields the decoder checks are filled; the others are
 * arbitrary.
 */
static char *make_container(const char *name, uint8_t seed)
{
    const size_t header = 4096;
    g_autofree uint8_t *bytes = g_malloc0(header + PAYLOAD_SIZE);
    char *path = scratch_path(name);
    uint64_t sum = 0;
    size_t i;

    for (i = 0; i < PAYLOAD_SIZE; i++) {
        bytes[header + i] = seed + i * 7;
        sum += bytes[header + i];
    }
    stl_be_p(bytes + 0x3c, 156);
    stq_be_p(bytes + 0x40, 0x4a464b535743534dULL);
    stq_be_p(bytes + 0x48, 6);
    stq_be_p(bytes + 0x50, header + PAYLOAD_SIZE);
    stl_be_p(bytes + 0x7c, 1);
    memcpy(bytes + 0x80, "synthetic-image", 16);
    stq_be_p(bytes + 0x90, 0x10);
    stq_be_p(bytes + 0x98, header);
    stq_be_p(bytes + 0xb0, PAYLOAD_SIZE);
    stq_be_p(bytes + 0xc0, sum);
    stq_be_p(bytes + 0xd0, PAYLOAD_SIZE);
    g_assert_true(g_file_set_contents(path, (char *)bytes,
                                      header + PAYLOAD_SIZE, NULL));
    return path;
}

/*
 * The Octane boot flash holds a container's decoded payload, as the
 * machine's -bios does, not the container file.
 */
static void test_octane_container(void)
{
    g_autofree char *prom = make_container("ip30-container", 0x31);
    g_autofree char *dir = scratch_path("octane-container");
    ToolRun run = run_tool("--machine", "octane,topology=octane,nodes=1",
                           "--boot-prom", prom, dir, NULL);
    gsize size;
    g_autofree uint8_t *flash = NULL;

    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);
    flash = read_store(dir, "node0-flash", &size);
    g_assert_cmpuint(size, ==, 1048576);
    assert_starts_with_payload(flash, 0x31);
    assert_all(flash, PAYLOAD_SIZE, size, 0xff);
    remove_tree(dir);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/*
 * The fresh image the Timekeeper datasheet gives for two dates: a month
 * whose leap-cycle record is 1 and one whose record is 2.
 */
static void test_fresh_ip27_nvram(void)
{
    g_autofree uint8_t *cell = g_malloc(M48T35_SIZE);
    struct tm september_2026 = { .tm_year = 126, .tm_mon = 8, .tm_mday = 1 };
    struct tm april_2024 = { .tm_year = 124, .tm_mon = 3, .tm_mday = 1 };
    size_t i;

    m48t35_ip27_fresh_image(cell, &september_2026);
    g_assert_cmphex(cell[0x3883], ==, 1);
    g_assert_cmphex(cell[0x4bc], ==, 0x6d);
    for (i = 0; i < M48T35_SIZE; i++) {
        if (i != 0x3883 && i != 0x4bc) {
            g_assert_cmphex(cell[i], ==, 0);
        }
    }
    m48t35_ip27_fresh_image(cell, &april_2024);
    g_assert_cmphex(cell[0x3883], ==, 2);
    g_assert_cmphex(cell[0x4bc], ==, 0xad);
}

/* "DIR/" creates DIR, not something inside it. */
static void test_trailing_slash(void)
{
    g_autofree char *dir = scratch_path("slash");
    g_autofree char *arg = g_strdup_printf("%s/", dir);
    ToolRun run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                           "--boot-prom", boot_prom, arg, NULL);

    g_assert_true(run_succeeded(&run));
    tool_run_clear(&run);
    g_assert_cmpuint(count_entries(dir), ==, 4);
    remove_tree(dir);
}

static void assert_existing_refused(const char *path)
{
    ToolRun run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                           "--boot-prom", boot_prom, path, NULL);
    g_autofree char *message = g_strdup_printf("'%s' already exists", path);

    assert_refused(&run, message);
    tool_run_clear(&run);
}

/* Whatever is already at DIR stays as it was, and nothing joins it. */
static void test_existing_refused(void)
{
    g_autofree char *parent = scratch_path("existing");
    g_autofree char *dir = g_build_filename(parent, "dir", NULL);
    g_autofree char *file = g_build_filename(parent, "file", NULL);
    g_autofree char *contents = NULL;
    unsigned int entries = 2;
#ifndef _WIN32
    /* Symbolic links need privileges a Windows test cannot assume. */
    g_autofree char *link = g_build_filename(parent, "link", NULL);
    g_autofree char *dangling = g_build_filename(parent, "dangling", NULL);
#endif

    g_assert_cmpint(g_mkdir(parent, 0700), ==, 0);
    g_assert_cmpint(g_mkdir(dir, 0700), ==, 0);
    g_assert_true(g_file_set_contents(file, "keep", -1, NULL));
#ifndef _WIN32
    g_assert_cmpint(symlink(dir, link), ==, 0);
    g_assert_cmpint(symlink("nowhere", dangling), ==, 0);
    entries += 2;
#endif

    assert_existing_refused(dir);
    assert_existing_refused(file);
#ifndef _WIN32
    assert_existing_refused(link);
    assert_existing_refused(dangling);
#endif

    g_assert_cmpuint(count_entries(dir), ==, 0);
    g_assert_true(g_file_get_contents(file, &contents, NULL, NULL));
    g_assert_cmpstr(contents, ==, "keep");
    g_assert_cmpuint(count_entries(parent), ==, entries);
#ifndef _WIN32
    g_assert_cmpint(g_unlink(dangling), ==, 0);
    g_assert_cmpint(g_unlink(link), ==, 0);
#endif
    g_assert_cmpint(g_unlink(file), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
    g_assert_cmpint(g_rmdir(parent), ==, 0);
}

#ifndef _WIN32
/*
 * Cap the files the tool may write well under a flash part, so the first
 * store fails with EFBIG part-way through the run. Windows has no
 * per-process file-size limit, so the case runs on POSIX hosts only.
 */
static void limit_file_size(gpointer opaque)
{
    struct rlimit limit = { .rlim_cur = 65536, .rlim_max = 65536 };

    signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &limit);
}

/* A failed write leaves neither DIR nor its private directory behind. */
static void test_failure_cleanup(void)
{
    g_autofree char *parent = scratch_path("failure");
    g_autofree char *dir = g_build_filename(parent, "machine", NULL);
    const char *args[] = {
        "--machine", "origin200,topology=origin200,nodes=1",
        "--boot-prom", boot_prom, dir, NULL,
    };
    ToolRun run;

    g_assert_cmpint(g_mkdir(parent, 0700), ==, 0);
    run = run_toolv(limit_file_size, args);
    assert_refused(&run, "cannot write 'node0-flash.raw'");
    tool_run_clear(&run);
    g_assert_cmpuint(count_entries(parent), ==, 0);
    g_assert_cmpint(g_rmdir(parent), ==, 0);
}
#endif

/* An image that does not decode stops the run before any file. */
static void test_bad_image_cleanup(void)
{
    g_autofree char *parent = scratch_path("bad-image");
    g_autofree char *dir = g_build_filename(parent, "machine", NULL);
    g_autofree char *bad = make_image("bad-prom", 4096, 0);
    ToolRun run;

    g_assert_cmpint(g_mkdir(parent, 0700), ==, 0);
    {
        g_autofree uint8_t *bytes = g_malloc0(4096);

        stq_be_p(bytes + 0x40, 0x4a464b535743534dULL);
        g_assert_true(g_file_set_contents(bad, (char *)bytes, 4096, NULL));
    }
    run = run_tool("--machine", "origin200,topology=origin200,nodes=1",
                   "--boot-prom", bad, dir, NULL);
    g_assert_false(run_succeeded(&run));
    tool_run_clear(&run);
    g_assert_cmpuint(count_entries(parent), ==, 0);

    g_assert_cmpint(g_rmdir(parent), ==, 0);
    g_assert_cmpint(g_unlink(bad), ==, 0);
}

int main(int argc, char **argv)
{
    g_autoptr(GError) error = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    tool = g_getenv("QEMU_SGI_MACHINE_INIT");
    g_assert_nonnull(tool);
    scratch = g_dir_make_tmp("sgi-machine-init-XXXXXX", &error);
    g_assert_no_error(error);

    g_test_add_func("/sgi-machine-init/help", test_help);
    g_test_add_func("/sgi-machine-init/machine-help", test_machine_help);
    g_test_add_func("/sgi-machine-init/usage-errors", test_usage_errors);
    g_test_add_func("/sgi-machine-init/unknown-machine",
                    test_unknown_machine);
    g_test_add_func("/sgi-machine-init/inputs-checked", test_inputs_checked);
    g_test_add_func("/sgi-machine-init/origin200", test_origin200);
    g_test_add_func("/sgi-machine-init/origin200-processor",
                    test_origin200_processor);
    g_test_add_func("/sgi-machine-init/origin2000", test_origin2000);
    g_test_add_func("/sgi-machine-init/onyx2-kona-flash",
                    test_onyx2_kona_flash);
    g_test_add_func("/sgi-machine-init/origin200-gigachannel",
                    test_origin200_gigachannel);
    g_test_add_func("/sgi-machine-init/origin300", test_origin300);
    g_test_add_func("/sgi-machine-init/ip53-offerings", test_ip53_offerings);
    g_test_add_func("/sgi-machine-init/origin3000-offerings",
                    test_origin3000_offerings);
    g_test_add_func("/sgi-machine-init/o2", test_o2);
    g_test_add_func("/sgi-machine-init/o2-prom-size", test_o2_prom_size);
    g_test_add_func("/sgi-machine-init/origin300-populations",
                    test_origin300_populations);
    g_test_add_func("/sgi-machine-init/origin300-pair-population",
                    test_origin300_pair_population);
    g_test_add_func("/sgi-machine-init/population-refused",
                    test_population_refused);
    g_test_add_func("/sgi-machine-init/population-named-twice",
                    test_population_named_twice);
    g_test_add_func("/sgi-machine-init/o2-prom-variable",
                    test_o2_prom_variable);
    g_test_add_func("/sgi-machine-init/o2-prom-variable-refused",
                    test_o2_prom_variable_refused);
    g_test_add_func("/sgi-machine-init/o2-print-prom-variables",
                    test_o2_print_prom_variables);
    g_test_add_func("/sgi-machine-init/o2-print-prom-variables-refused",
                    test_o2_print_prom_variables_refused);
    g_test_add_func("/sgi-machine-init/ip35-prom-size", test_ip35_prom_size);
    g_test_add_func("/sgi-machine-init/altix350", test_altix350);
    g_test_add_func("/sgi-machine-init/altix350-prom-size",
                    test_altix350_prom_size);
    g_test_add_func("/sgi-machine-init/fuel", test_fuel);
    g_test_add_func("/sgi-machine-init/octane", test_octane);
    g_test_add_func("/sgi-machine-init/octane-container",
                    test_octane_container);
    g_test_add_func("/sgi-machine-init/fresh-ip27-nvram",
                    test_fresh_ip27_nvram);
    g_test_add_func("/sgi-machine-init/trailing-slash", test_trailing_slash);
    g_test_add_func("/sgi-machine-init/existing-refused",
                    test_existing_refused);
#ifndef _WIN32
    g_test_add_func("/sgi-machine-init/failure-cleanup",
                    test_failure_cleanup);
#endif
    g_test_add_func("/sgi-machine-init/bad-image-cleanup",
                    test_bad_image_cleanup);
    boot_prom = make_image("boot-prom", PAYLOAD_SIZE, 0x27);
    ip35_prom = make_image("ip35-prom", IP35_PROM_SIZE, 0x27);
    o2_prom = make_image("o2-prom", O2_PROM_SIZE, 0x31);
    altix_prom = make_image("altix-prom", ALTIX_PROM_SIZE, 0x45);
    io_prom = make_image("io-prom", IO_PROM_SIZE, 0x06);
    ret = g_test_run();
    g_assert_cmpint(g_unlink(boot_prom), ==, 0);
    g_assert_cmpint(g_unlink(io_prom), ==, 0);
    g_assert_cmpint(g_unlink(ip35_prom), ==, 0);
    g_assert_cmpint(g_unlink(o2_prom), ==, 0);
    g_assert_cmpint(g_unlink(altix_prom), ==, 0);
    g_free(boot_prom);
    g_free(ip35_prom);
    g_free(o2_prom);
    g_free(altix_prom);
    g_free(io_prom);

    g_assert_cmpint(g_rmdir(scratch), ==, 0);
    g_free(scratch);
    return ret;
}
