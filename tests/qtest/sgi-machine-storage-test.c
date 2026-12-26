/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Attach each SGI machine's writable stores as block nodes through the
 * machine property named for the catalogue's storage item, and check that a
 * store persists across QEMU processes, that a wrongly sized or unknown
 * backing is refused, and that the legacy -drive forms still work.
 */
#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "libqtest.h"
#include "sgi-compositions.h"
#include "sgi-configurations.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sgi-launch.h"
#include "sgi-test.h"

#define SN0_FLASH_SIZE (1024 * 1024)
#define SN0_FLASH_BASE UINT64_C(0x1fc00000)
#define SN0_FLASH_MARK 0x100
#define SN0_FLASH_PROBE 0x8000

#define O2K_DESKSIDE "origin2000-deskside,nodes=2"
#define O2K_DESKSIDE_SIZE "-smp 4 -m 128M"
#define O200_GIGACHANNEL ORIGIN200_GIGACHANNEL
#define O200_SIZE "-m 64M"

/* Origin 300's 16 MiB two-position flash and the PROM image -bios takes. */
#define SN1_FLASH_SIZE (16 * 1024 * 1024)
#define SN1_PROM_SIZE 0x1686a8
#define SN1_PROM_RESET UINT64_C(0x1fc00000)
#define SN1_FLASH_MARK 0x2000
#define SN1_MACHINE "-cpu R14000 -smp 2"

/* A module system controller's configuration NVRAM. */
#define MODULE_NVRAM_SIZE 2048

/* The m48t35 Timekeeper's NVRAM and the clock record kept beside it. */
#define NVRAM_SIZE (32 * 1024)
#define NVRAM_CLOCK_SIZE 16

static char *directory;

static char *store_path(const char *name)
{
    return g_strdup_printf("%s/%s.raw", directory, name);
}

/* An erased store of @size bytes with @mark at SN0_FLASH_MARK. */
static char *make_store(const char *name, size_t size, uint8_t mark)
{
    g_autofree char *bytes = g_malloc(size);
    char *path = store_path(name);

    memset(bytes, 0xff, size);
    if (size > SN0_FLASH_MARK) {
        bytes[SN0_FLASH_MARK] = mark;
    }
    g_assert_true(g_file_set_contents(path, bytes, size, NULL));
    return path;
}

static uint8_t file_byte(const char *path, size_t offset)
{
    g_autofree char *bytes = NULL;
    gsize length;

    g_assert_true(g_file_get_contents(path, &bytes, &length, NULL));
    g_assert_cmpuint(offset, <, length);
    return bytes[offset];
}

/* "-blockdev ..." for a raw file node named @node. */
static char *blockdev(const char *node, const char *path)
{
    return g_strdup_printf("driver=raw,node-name=%s,file.driver=file,"
                           "file.filename=%s", node, path);
}

static uint8_t sn0_flash_read(QTestState *qts, unsigned int cpu,
                              uint32_t offset)
{
    uint8_t value;

    g_assert_true(qtest_memread_cpu(qts, cpu, SN0_FLASH_BASE + offset,
                                    &value, sizeof(value)));
    return value;
}

static void sn0_flash_write(QTestState *qts, unsigned int cpu,
                            uint32_t offset, uint8_t value)
{
    g_assert_true(qtest_memwrite_cpu(qts, cpu, SN0_FLASH_BASE + offset,
                                     &value, sizeof(value)));
}

/* The AMD program sequence the node's Am29F080-class part answers. */
static void sn0_flash_program(QTestState *qts, unsigned int cpu,
                              uint32_t offset, uint8_t value)
{
    sn0_flash_write(qts, cpu, 0x555, 0xaa);
    sn0_flash_write(qts, cpu, 0x2aa, 0x55);
    sn0_flash_write(qts, cpu, 0x555, 0xa0);
    sn0_flash_write(qts, cpu, offset, value);
}

static QTestState *start_origin200_flash(const char *path)
{
    g_autofree char *node = blockdev("flash", path);

    return qtest_initf("-M origin200,node0-flash=flash " O200_SIZE
                       " -blockdev %s", node);
}

/*
 * The node flash reads its file, not a seeded image; a programmed byte
 * reaches the file and the next QEMU process reads it back.
 */
static void test_sn0_node_flash_persists(void)
{
    g_autofree char *path = make_store("o200-node0", SN0_FLASH_SIZE, 0x69);
    QTestState *qts = start_origin200_flash(path);

    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_MARK), ==, 0x69);
    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_PROBE), ==, 0xff);
    sn0_flash_program(qts, 0, SN0_FLASH_PROBE, 0x5a);
    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_PROBE), ==, 0x5a);
    qtest_quit(qts);

    g_assert_cmphex(file_byte(path, SN0_FLASH_PROBE), ==, 0x5a);
    qts = start_origin200_flash(path);
    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_PROBE), ==, 0x5a);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* Each node's property backs that node's own part. */
static void test_sn0_node_flash_per_node(void)
{
    g_autofree char *path0 = make_store("o2k-node0", SN0_FLASH_SIZE, 0x10);
    g_autofree char *path1 = make_store("o2k-node1", SN0_FLASH_SIZE, 0x11);
    g_autofree char *node0 = blockdev("n0", path0);
    g_autofree char *node1 = blockdev("n1", path1);
    QTestState *qts = qtest_initf(
        "-M " O2K_DESKSIDE ",node0-flash=n0,node1-flash=n1 "
        O2K_DESKSIDE_SIZE " "
        "-blockdev %s -blockdev %s", node0, node1);

    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_MARK), ==, 0x10);
    g_assert_cmphex(sn0_flash_read(qts, 2, SN0_FLASH_MARK), ==, 0x11);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path0), ==, 0);
    g_assert_cmpint(g_unlink(path1), ==, 0);
}

/*
 * With some node flash bound, -bios fills the rest: node 1 holds the -bios
 * payload while node 0 reads its own bound file.
 */
static void test_sn0_node_flash_partly_bound(void)
{
    g_autofree char *path0 = make_store("o2k-part0", SN0_FLASH_SIZE, 0x10);
    g_autofree char *prom = make_store("o2k-part-prom", 4096, 0x33);
    g_autofree char *node0 = blockdev("n0", path0);
    QTestState *qts = qtest_initf(
        "-M " O2K_DESKSIDE ",node0-flash=n0 " O2K_DESKSIDE_SIZE " "
        "-blockdev %s -bios %s", node0, prom);

    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_MARK), ==, 0x10);
    g_assert_cmphex(sn0_flash_read(qts, 2, SN0_FLASH_MARK), ==, 0x33);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path0), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/*
 * The same binding without -bios is refused: node 1 would boot a flash
 * with no PROM in it.
 */
static void test_sn0_node_flash_partly_bound_needs_bios(void)
{
    g_autofree char *path0 = make_store("o2k-part1", SN0_FLASH_SIZE, 0x10);
    g_autofree char *node0 = blockdev("n0", path0);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", O2K_DESKSIDE ",node0-flash=n0",
        "-smp", "4", "-m", "128M", "-display", "none", "-S", "-qmp", "stdio",
        "-blockdev", node0, NULL,
    };

    assert_launch_rejected(args, "origin2000-deskside: 1 of 2 boot flashes are "
                           "bound; pass -bios to fill the rest, or bind "
                           "node<N>-flash for every node");
    g_assert_cmpint(g_unlink(path0), ==, 0);
}

/* The legacy pflash drive still backs the node flash. */
static void test_sn0_node_flash_legacy_drive(void)
{
    g_autofree char *path = make_store("o200-legacy", SN0_FLASH_SIZE, 0x42);
    QTestState *qts = qtest_initf("-M origin200 " O200_SIZE " "
                                  "-drive if=pflash,file=%s,format=raw",
                                  path);

    g_assert_cmphex(sn0_flash_read(qts, 0, SN0_FLASH_MARK), ==, 0x42);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void assert_rejected(const char *machine, const char *extra_option,
                            const char *extra_value, const char *message)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", machine, "-display", "none", "-S",
        "-qmp", "stdio", extra_option, extra_value, NULL,
    };

    assert_launch_rejected(args, message);
}

static void test_sn0_node_flash_refusals(void)
{
    g_autofree char *small = make_store("o200-small", SN0_FLASH_SIZE / 2, 0);
    g_autofree char *right = make_store("o200-right", SN0_FLASH_SIZE, 0);
    g_autofree char *small_node = blockdev("flash", small);
    g_autofree char *right_node = blockdev("flash", right);
    g_autofree char *legacy = g_strdup_printf("if=pflash,file=%s,format=raw",
                                              right);
    const char *both[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,node0-flash=flash",
        "-display", "none", "-S", "-qmp", "stdio",
        "-blockdev", right_node, "-drive", legacy, NULL,
    };
    /* With the only boot flash bound, -bios has nothing to fill. */
    const char *bios[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,node0-flash=flash",
        "-display", "none", "-S", "-qmp", "stdio",
        "-blockdev", right_node, "-bios", small, NULL,
    };

    assert_rejected("origin200,node0-flash=flash", "-blockdev", small_node,
                    "origin200: node0-flash is 524288 bytes; it must be "
                    "exactly 1048576");
    assert_rejected("origin200,node0-flash=missing", "-blockdev", right_node,
                    "origin200: node0-flash names 'missing', which is no "
                    "block node or drive");
    assert_rejected("origin200,node1-flash=flash", "-blockdev", right_node,
                    "origin200: this machine, with 1 node board, has "
                    "no node1-flash");
    assert_launch_rejected(both, "node0-flash and -drive if=pflash,unit=0 "
                           "both back node 0's flash");
    assert_launch_rejected(bios, "origin200: -bios has no unbound boot flash "
                           "to fill; the bound boot flash already holds the "
                           "PROM");
    g_assert_cmpint(g_unlink(small), ==, 0);
    g_assert_cmpint(g_unlink(right), ==, 0);
}

/*
 * "-M <machine>,help" lists the storage properties, as it lists io-prom,
 * and Octane's own machine properties too.
 */
static void test_machine_help_lists_storage(void)
{
    static const char *const origin200_props[] = {
        "node0-flash=", "module0-nvram=", NULL,
    };
    static const char *const origin2000_props[] = {
        "module0-nvram=", "io0-flash=", NULL,
    };
    static const char *const onyx2_props[] = {
        "module0-nvram=", "nvram0-clock=", NULL,
    };
    static const char *const origin300_props[] = { "node1-flash=", NULL };
    static const char *const fuel_props[] = { "nvram0=", NULL };
    static const char *const octane_props[] = {
        "node0-flash=", "nvram0-clock=", "x-uncatalogued-graphics=",
        "bank3-size=", "flash-strap=", "nodes=", NULL,
    };
    static const char *const octane2_props[] = {
        "nvram0=", "bank0-size=", NULL,
    };
    static const struct {
        const char *machine;
        const char *const *props;
    } expected[] = {
        { "origin200", origin200_props },
        { "origin2000", origin2000_props },
        { "onyx2", onyx2_props },
        { "origin300", origin300_props },
        { "fuel", fuel_props },
        { "octane", octane_props },
        { "octane2", octane2_props },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(expected); i++) {
        g_autofree char *machine = g_strdup_printf("%s,help",
                                                   expected[i].machine);
        const char *argv[] = {
            qtest_qemu_binary(NULL), "-M", machine, NULL,
        };
        g_autofree char *out = NULL;
        g_autoptr(GError) error = NULL;
        int status;

        g_assert_true(g_spawn_sync(NULL, (char **)argv, NULL,
                                   G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                                   &out, NULL, &status, &error));
        g_assert_no_error(error);
        g_assert_true(g_spawn_check_exit_status(status, NULL));
        for (size_t j = 0; expected[i].props[j]; j++) {
            g_assert_nonnull(strstr(out, expected[i].props[j]));
        }
    }
}

static QTestState *shared_none_qts;
static QDict *shared_description;
static GHashTable *type_props_cache;

static void props_table_free(gpointer p)
{
    if (p) {
        g_hash_table_unref(p);
    }
}

static QTestState *none_qts(QDict **description)
{
    if (!shared_none_qts) {
        shared_none_qts = qtest_init("-M none");
        shared_description = qtest_qmp(shared_none_qts,
                                     "{'execute': 'query-sgi-machines'}");
    }
    *description = qdict_get_qdict(shared_description, "return");
    return shared_none_qts;
}

static GHashTable *cached_type_props(QTestState *qts, const char *type)
{
    GHashTable *props;
    g_autoptr(QDict) reply = NULL;
    const QListEntry *entry;

    if (!type_props_cache) {
        type_props_cache = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                 g_free, props_table_free);
    }
    if (g_hash_table_lookup_extended(type_props_cache, type, NULL,
                                     (gpointer *)&props)) {
        return props;
    }
    reply = qtest_qmp(qts,
        "{'execute': 'qom-list-properties', 'arguments': {'typename': %s}}",
        type);
    if (!qdict_haskey(reply, "return")) {
        g_hash_table_insert(type_props_cache, g_strdup(type), NULL);
        return NULL;
    }
    props = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    QLIST_FOREACH_ENTRY(qdict_get_qlist(reply, "return"), entry) {
        QDict *property = qobject_to(QDict, qlist_entry_obj(entry));

        g_hash_table_insert(props, g_strdup(qdict_get_str(property, "name")),
                            g_strdup(qdict_get_str(property, "type")));
    }
    g_hash_table_insert(type_props_cache, g_strdup(type), props);
    return props;
}

/* The QOM type of property @name of @type, or NULL if it has none. */
static char *property_type(QTestState *qts, const char *type,
                           const char *name)
{
    GHashTable *props = cached_type_props(qts, type);

    return props ? g_strdup(g_hash_table_lookup(props, name)) : NULL;
}

static QDict *property_definition(QList *definitions, const char *name)
{
    const QListEntry *entry;

    QLIST_FOREACH_ENTRY(definitions, entry) {
        QDict *definition = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(definition, "name"), name)) {
            return definition;
        }
    }
    g_error("no property definition named %s", name);
}

/*
 * Every serial line of @described that property @setting turns on binds
 * through a property the machine type has, and at least one line names it.
 * Only the firmware L1's own console lines (named l1*), its l1-board and
 * its l1-cable lines have none.
 */
static void check_serial_line_properties(QTestState *qts, QDict *described,
                                         const char *setting,
                                         const char *machine)
{
    const QListEntry *line;
    unsigned int lines = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(described, "serial-lines"), line) {
        QDict *l = qobject_to(QDict, qlist_entry_obj(line));
        g_autofree char *found = NULL;
        const char *property;
        g_autofree char *base = NULL;

        if (g_strcmp0(qdict_get_try_str(l, "setting"), setting)) {
            continue;
        }
        if (!qdict_haskey(l, "property")) {
            const char *kind = qdict_get_str(l, "kind");

            g_assert_true(g_str_equal(kind, "l1-cable") ||
                          g_str_equal(kind, "l1-board") ||
                          ((g_str_equal(kind, "console") ||
                            g_str_equal(kind, "system-controller")) &&
                           g_str_has_prefix(qdict_get_str(l, "name"), "l1")));
            continue;
        }
        property = qdict_get_str(l, "property");
        /* A list slot, "name.N", is a property "name". */
        base = g_strndup(property, strcspn(property, "."));
        found = property_type(qts, machine, base);
        if (!found) {
            g_error("line %s of %s names property %s, which %s lacks",
                    qdict_get_str(l, "name"), setting, property, machine);
        }
        lines++;
    }
    g_assert_cmpuint(lines, >, 0);
}

/*
 * Every property in @uses exists on the machine type, the global device type
 * or the processor part's CPU type, with a QOM type its kind and form can
 * set, so a launcher can take the list instead of keeping its own.
 */
static unsigned int check_properties(QTestState *qts, QList *definitions,
                                     QDict *described, const char *machine,
                                     const char *cpu_type, QList *uses)
{
    unsigned int checked = 0;
    const QListEntry *item;

    QLIST_FOREACH_ENTRY(uses, item) {
        QDict *use = qobject_to(QDict, qlist_entry_obj(item));
        const char *name = qdict_get_str(use, "name");
        QDict *definition = property_definition(definitions, name);
        QDict *target = qdict_get_qdict(definition, "target");
        const char *kind = qdict_get_str(definition, "kind");
        const char *where = qdict_get_str(target, "kind");
        g_autofree char *cpu = NULL;
        g_autofree char *cpu_property = NULL;
        g_autofree char *found = NULL;
        const char *form, *property, *type;

        checked++;
        if (g_str_equal(where, "serial-lines")) {
            /* Each line names its own property; the target carries none. */
            g_assert_false(qdict_haskey(target, "property"));
            g_assert_false(qdict_haskey(target, "form"));
            check_serial_line_properties(qts, described, name, machine);
            continue;
        }
        form = qdict_get_str(target, "form");
        property = qdict_get_str(target, "property");
        if (g_str_equal(where, "cpu")) {
            /* One prid and one fpu-id; the part names the property. */
            g_autofree char *lower = g_ascii_strdown(cpu_type, -1);

            cpu = g_strdup_printf("%s-mips64-cpu", cpu_type);
            cpu_property = g_strdup_printf("%s-%s", lower, property);
            property = cpu_property;
            type = cpu;
        } else if (g_str_equal(where, "global")) {
            type = qdict_get_str(target, "device");
        } else {
            type = machine;
        }
        /* A default says how well it is known, and only a default. */
        g_assert_cmpint(qdict_haskey(use, "default"), ==,
                        qdict_haskey(use, "default-provenance"));
        found = property_type(qts, type, property);
        if (!found) {
            g_error("%s lists %s, whose property %s %s lacks", machine, name,
                    property, type);
        }
        if (!g_str_equal(form, "plain")) {
            g_assert_true(g_str_equal(found, "strList") ||
                          g_str_equal(found, "list"));
        } else if (g_str_equal(kind, "integer")) {
            g_assert_true(g_str_has_prefix(found, "uint"));
        } else if (g_str_equal(kind, "boolean")) {
            g_assert_cmpstr(found, ==, "bool");
        } else {
            g_assert_true(g_str_has_prefix(found, "str"));
        }
    }
    return checked;
}

static void test_described_properties_exist(void)
{
    QDict *description;
    QTestState *qts = none_qts(&description);
    g_autoptr(QList) configurations = sgi_query_configurations(qts);
    QList *definitions = qdict_get_qlist(description, "properties");
    const QListEntry *e;
    unsigned int checked = 0;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));
        QDict *found = qdict_get_qdict(c, "configuration");
        g_autofree char *type = g_strdup_printf(
            "%s-machine", qdict_get_str(c, "machine"));

        checked += check_properties(qts, definitions, found, type,
                                    qdict_get_str(c, "cpu"),
                                    qdict_get_qlist(found, "properties"));
    }
    g_assert_cmpuint(checked, >, 0);
}

/* A family's gpu-property is a bool on the family's device. */
static void test_gpu_properties_exist(void)
{
    QDict *description;
    QTestState *qts = none_qts(&description);
    g_autoptr(QList) configurations = sgi_query_configurations(qts);
    const QListEntry *e, *s, *f;
    unsigned int boards = 0;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *graphics = qdict_get_qdict(qdict_get_qdict(
            qobject_to(QDict, qlist_entry_obj(e)), "configuration"),
            "graphics");

        if (!graphics) {
            continue;
        }
        QLIST_FOREACH_ENTRY(qdict_get_qlist(graphics, "slots"), s) {
            QDict *slot = qobject_to(QDict, qlist_entry_obj(s));

            QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "families"), f) {
                QDict *family = qobject_to(QDict, qlist_entry_obj(f));
                const char *device = qdict_get_str(family, "device");
                g_autofree char *found = NULL;

                if (!qdict_haskey(family, "gpu-property")) {
                    continue;
                }
                found = property_type(qts, device,
                                      qdict_get_str(family, "gpu-property"));
                g_assert_cmpstr(found, ==, "bool");
                boards++;
            }
        }
    }
    g_assert_cmpuint(boards, >, 0);
}

/* One block node cannot back two stores. */
static void test_shared_node_refused(void)
{
    g_autofree char *path = make_store("shared", SN0_FLASH_SIZE, 0);
    g_autofree char *node = blockdev("flash", path);

    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin2000-deskside,nodes=2,"
        "node0-flash=flash,node1-flash=flash", "-smp", "4", "-m", "128M",
        "-display", "none", "-S", "-qmp", "stdio", "-blockdev", node, NULL,
    };

    assert_launch_rejected(args, "origin2000-deskside: node0-flash and "
                           "node1-flash both name 'flash'");
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* A zero-filled stand-in for the IP35 PROM -bios requires. */
static char *make_sn1_prom(void)
{
    g_autofree char *bytes = g_malloc0(SN1_PROM_SIZE);
    char *path = store_path("ip35-prom");

    g_assert_true(g_file_set_contents(path, bytes, SN1_PROM_SIZE, NULL));
    return path;
}

/* A 16 MiB flash image with @mark at SN1_FLASH_MARK of position zero. */
static char *make_sn1_flash(const char *name, size_t size, uint8_t mark)
{
    g_autofree char *bytes = g_malloc(size);
    char *path = store_path(name);

    memset(bytes, 0xff, size);
    bytes[SN1_FLASH_MARK] = mark;
    g_assert_true(g_file_set_contents(path, bytes, size, NULL));
    return path;
}

/* The reset view answers from the bound flash, with no -bios. */
static void test_sn1_node_flash_bound(void)
{
    g_autofree char *path = make_sn1_flash("o300-node0", SN1_FLASH_SIZE,
                                           0x35);
    g_autofree char *node = blockdev("flash", path);
    QTestState *qts = qtest_initf("-M origin300,node0-flash=flash "
                                  SN1_MACHINE " -blockdev %s", node);

    g_assert_cmphex(qtest_readb(qts, SN1_PROM_RESET + SN1_FLASH_MARK), ==,
                    0x35);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* A protocol node backs the flash as well as a raw one, as on the Hub. */
static void test_sn1_node_flash_protocol_node(void)
{
    g_autofree char *path = make_sn1_flash("o300-file", SN1_FLASH_SIZE,
                                           0x36);
    QTestState *qts = qtest_initf("-M origin300,node0-flash=flash "
                                  SN1_MACHINE " -blockdev "
                                  "driver=file,node-name=flash,filename=%s",
                                  path);

    g_assert_cmphex(qtest_readb(qts, SN1_PROM_RESET + SN1_FLASH_MARK), ==,
                    0x36);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_sn1_node_flash_legacy_drive(void)
{
    g_autofree char *path = make_sn1_flash("o300-legacy", SN1_FLASH_SIZE,
                                           0x53);
    QTestState *qts = qtest_initf("-M origin300 " SN1_MACHINE
                                  " -drive if=pflash,file=%s,format=raw",
                                  path);

    g_assert_cmphex(qtest_readb(qts, SN1_PROM_RESET + SN1_FLASH_MARK), ==,
                    0x53);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_sn1_node_flash_refusals(void)
{
    g_autofree char *prom = make_sn1_prom();
    g_autofree char *small = make_sn1_flash("o300-small", SN1_FLASH_SIZE / 2,
                                            0);
    g_autofree char *right = make_sn1_flash("o300-right", SN1_FLASH_SIZE, 0);
    g_autofree char *small_node = blockdev("flash", small);
    g_autofree char *right_node = blockdev("flash", right);
    g_autofree char *legacy = g_strdup_printf("if=pflash,file=%s,format=raw",
                                              right);
    const char *wrong_size[] = {
        qtest_qemu_binary(NULL), "-M", "origin300,node0-flash=flash",
        "-cpu", "R14000", "-smp", "2", "-display", "none",
        "-S", "-qmp", "stdio", "-blockdev", small_node, NULL,
    };
    const char *both[] = {
        qtest_qemu_binary(NULL), "-M", "origin300,node0-flash=flash",
        "-cpu", "R14000", "-smp", "2", "-display", "none",
        "-S", "-qmp", "stdio", "-blockdev", right_node, "-drive", legacy,
        NULL,
    };
    g_autofree char *stray = g_strdup_printf("if=pflash,unit=1,file=%s,"
                                             "format=raw", right);
    const char *extra[] = {
        qtest_qemu_binary(NULL), "-M", "origin300,node0-flash=flash",
        "-cpu", "R14000", "-smp", "2", "-display", "none",
        "-S", "-qmp", "stdio", "-blockdev", right_node, "-drive", stray,
        NULL,
    };
    /* With the one boot flash bound, -bios has nothing to fill. */
    const char *bios[] = {
        qtest_qemu_binary(NULL), "-M", "origin300,node0-flash=flash",
        "-cpu", "R14000", "-smp", "2", "-bios", prom, "-display", "none",
        "-S", "-qmp", "stdio", "-blockdev", right_node, NULL,
    };

    assert_launch_rejected(wrong_size, "origin300: node0-flash is 8388608 "
                           "bytes; it must be exactly 16777216");
    assert_launch_rejected(both, "origin300: node0-flash and -drive "
                           "if=pflash,unit=0 both back node 0's flash");
    assert_launch_rejected(extra, "origin300 accepts one 16 MiB pflash "
                           "image per node");
    assert_launch_rejected(bios, "origin300: -bios has no unbound boot flash "
                           "to fill; the bound boot flash already holds the "
                           "PROM");
    {
        const char *nothing[] = {
            qtest_qemu_binary(NULL), "-M", "origin300", "-cpu", "R14000",
            "-smp", "2", "-display", "none", "-S", "-qmp", "stdio", NULL,
        };

        assert_launch_rejected(nothing, "origin300: no boot PROM: pass -bios, "
                               "or bind node<N>-flash for every node");
    }
    g_assert_cmpint(g_unlink(small), ==, 0);
    g_assert_cmpint(g_unlink(right), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/*
 * How many block backends with node or drive id @node are attached to a
 * device whose canonical path ends in @suffix.
 */
static unsigned int attached_count(QTestState *qts, const char *node,
                                   const char *suffix)
{
    QDict *response = qtest_qmp(qts, "{'execute': 'query-block'}");
    QList *blocks = qdict_get_qlist(response, "return");
    const QListEntry *entry;
    unsigned int count = 0;

    QLIST_FOREACH_ENTRY(blocks, entry) {
        QDict *block = qobject_to(QDict, qlist_entry_obj(entry));
        QDict *inserted = qdict_get_qdict(block, "inserted");

        if (qdict_haskey(block, "qdev") && inserted &&
            g_str_has_suffix(qdict_get_str(block, "qdev"), suffix) &&
            (g_str_equal(qdict_get_str(block, "device"), node) ||
             g_str_equal(qdict_get_str(inserted, "node-name"), node))) {
            count++;
        }
    }
    qobject_unref(response);
    return count;
}

/*
 * The canonical path of the device a block backend whose node is @node, or
 * whose drive id is @node, is attached to; NULL when none is.
 */
static char *attached_device(QTestState *qts, const char *node)
{
    QDict *response = qtest_qmp(qts, "{'execute': 'query-block'}");
    QList *blocks = qdict_get_qlist(response, "return");
    const QListEntry *entry;
    char *path = NULL;

    QLIST_FOREACH_ENTRY(blocks, entry) {
        QDict *block = qobject_to(QDict, qlist_entry_obj(entry));
        QDict *inserted = qdict_get_qdict(block, "inserted");

        if (!qdict_haskey(block, "qdev") || !inserted) {
            continue;
        }
        if (g_str_equal(qdict_get_str(block, "device"), node) ||
            g_str_equal(qdict_get_str(inserted, "node-name"), node)) {
            path = g_strdup(qdict_get_str(block, "qdev"));
            break;
        }
    }
    qobject_unref(response);
    return path;
}

static void assert_attached_to(QTestState *qts, const char *node,
                               const char *suffix)
{
    g_autofree char *path = attached_device(qts, node);

    g_assert_nonnull(path);
    g_assert_true(g_str_has_suffix(path, suffix));
}

/* The io0-flash binding reaches the BaseIO card's and cabinet's part. */
static void test_io_flash_bound(void)
{
    g_autofree char *path = make_store("io0", SN0_FLASH_SIZE, 0x06);
    g_autofree char *node = blockdev("io0", path);
    QTestState *qts = qtest_initf("-M " O2K_DESKSIDE ",io0-flash=io0 "
                                  O2K_DESKSIDE_SIZE " -blockdev %s", node);

    assert_attached_to(qts, "io0", "/flash");
    qtest_quit(qts);

    qts = qtest_initf("-M " O200_GIGACHANNEL ",io0-flash=io0 " O200_SIZE
                      " -blockdev %s", node);
    assert_attached_to(qts, "io0", "io7/flash");
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_io_flash_legacy_drive(void)
{
    g_autofree char *path = make_store("io0-legacy", SN0_FLASH_SIZE, 0x06);
    QTestState *qts = qtest_initf(
        "-M " O2K_DESKSIDE " " O2K_DESKSIDE_SIZE " -drive if=none,"
        "id=sgi-baseio-flash0,file=%s,format=raw", path);

    assert_attached_to(qts, "sgi-baseio-flash0", "/flash");
    qtest_quit(qts);

    qts = qtest_initf("-M " O200_GIGACHANNEL " " O200_SIZE " -drive if=none,"
                      "id=sgi-gigachannel-flash0,file=%s,format=raw", path);
    assert_attached_to(qts, "sgi-gigachannel-flash0", "io7/flash");
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_io_flash_refusals(void)
{
    g_autofree char *small = make_store("io0-small", SN0_FLASH_SIZE / 2, 0);
    g_autofree char *right = make_store("io0-right", SN0_FLASH_SIZE, 0);
    g_autofree char *small_node = blockdev("io0", small);
    g_autofree char *right_node = blockdev("io0", right);
    /* Outside qtest the machine wants a PROM before it builds the I/O. */
    g_autofree char *prom = make_store("io0-prom", 4096, 0);
    g_autofree char *legacy = g_strdup_printf(
        "if=none,id=sgi-gigachannel-flash0,file=%s,format=raw", small);
    const char *both[] = {
        qtest_qemu_binary(NULL), "-M", O200_GIGACHANNEL ",io0-flash=io0",
        "-bios", prom, "-display", "none", "-S", "-qmp", "stdio",
        "-blockdev", right_node, "-drive", legacy, NULL,
    };

    assert_rejected(O200_GIGACHANNEL ",io0-flash=io0", "-blockdev",
                    small_node, "origin200: io0-flash is 524288 bytes; it "
                    "must be exactly 1048576");
    assert_rejected("origin200,io0-flash=io0", "-blockdev", right_node,
                    "origin200: this machine, with 1 node board, has "
                    "no io0-flash");
    assert_launch_rejected(both, "origin200: io0-flash and -drive "
                           "id=sgi-gigachannel-flash0 both back the same "
                           "BASEIO PROM flash");
    g_assert_cmpint(g_unlink(small), ==, 0);
    g_assert_cmpint(g_unlink(right), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

typedef struct NvramStores {
    char *nvram;
    char *clock;
    char *nvram_node;
    char *clock_node;
} NvramStores;

static void nvram_stores_init(NvramStores *stores, const char *stem)
{
    g_autofree char *nvram = g_strdup_printf("%s-nvram", stem);
    g_autofree char *clock = g_strdup_printf("%s-clock", stem);

    stores->nvram = make_store(nvram, NVRAM_SIZE, 0);
    stores->clock = make_store(clock, NVRAM_CLOCK_SIZE, 0);
    stores->nvram_node = blockdev("nv", stores->nvram);
    stores->clock_node = blockdev("nvclock", stores->clock);
}

static void nvram_stores_cleanup(NvramStores *stores)
{
    g_assert_cmpint(g_unlink(stores->nvram), ==, 0);
    g_assert_cmpint(g_unlink(stores->clock), ==, 0);
    g_free(stores->nvram);
    g_free(stores->clock);
    g_free(stores->nvram_node);
    g_free(stores->clock_node);
}

/* Both stores reach the board's Timekeeper. */
static void assert_nvram_attached(QTestState *qts)
{
    g_assert_cmpuint(attached_count(qts, "nv", "/rtc"), ==, 1);
    g_assert_cmpuint(attached_count(qts, "nvclock", "/rtc"), ==, 1);
}

/*
 * nvram0 and nvram0-clock reach the Timekeeper on Origin 200's onboard
 * I/O, an Origin 2000 BaseIO card and an Origin 300 IO-8.
 */
static void test_nvram_bound(void)
{
    g_autofree char *prom = make_sn1_prom();
    NvramStores stores;
    QTestState *qts;

    nvram_stores_init(&stores, "bound");
    qts = qtest_initf("-M origin200,nvram0=nv,nvram0-clock=nvclock "
                      O200_SIZE " -blockdev %s -blockdev %s",
                      stores.nvram_node, stores.clock_node);
    assert_nvram_attached(qts);
    qtest_quit(qts);

    qts = qtest_initf("-M " O2K_DESKSIDE ",nvram0=nv,nvram0-clock=nvclock "
                      O2K_DESKSIDE_SIZE " -blockdev %s -blockdev %s",
                      stores.nvram_node, stores.clock_node);
    assert_nvram_attached(qts);
    qtest_quit(qts);

    qts = qtest_initf("-M origin300,nvram0=nv,nvram0-clock=nvclock "
                      SN1_MACHINE " -bios %s -blockdev %s -blockdev %s",
                      prom, stores.nvram_node, stores.clock_node);
    assert_nvram_attached(qts);
    qtest_quit(qts);
    nvram_stores_cleanup(&stores);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/* The NVRAM can go without its clock record, as before. */
static void test_nvram_without_clock(void)
{
    NvramStores stores;
    QTestState *qts;

    nvram_stores_init(&stores, "no-clock");
    qts = qtest_initf("-M origin200,nvram0=nv " O200_SIZE " -blockdev %s",
                      stores.nvram_node);
    g_assert_cmpuint(attached_count(qts, "nv", "/rtc"), ==, 1);
    qtest_quit(qts);
    nvram_stores_cleanup(&stores);
}

/* A drive id, with its "-clock" partner, still reaches the Timekeeper. */
static void test_nvram_legacy_drive(void)
{
    NvramStores stores;
    QTestState *qts;

    nvram_stores_init(&stores, "legacy");
    qts = qtest_initf("-M origin200 " O200_SIZE " "
                      "-drive if=none,id=sgi-nvram0,file=%s,format=raw "
                      "-drive if=none,id=sgi-nvram0-clock,file=%s,format=raw",
                      stores.nvram, stores.clock);
    g_assert_cmpuint(attached_count(qts, "sgi-nvram0", "/rtc"), ==, 1);
    g_assert_cmpuint(attached_count(qts, "sgi-nvram0-clock", "/rtc"), ==, 1);
    qtest_quit(qts);
    nvram_stores_cleanup(&stores);
}

static void test_nvram_refusals(void)
{
    g_autofree char *small = make_store("nvram-small", NVRAM_SIZE / 2, 0);
    g_autofree char *empty = store_path("nvram-empty-clock");
    g_autofree char *small_node = blockdev("nv", small);
    g_autofree char *empty_node = blockdev("nvclock", empty);
    g_autofree char *prom = make_store("nvram-prom", 4096, 0);
    g_autofree char *legacy = NULL;
    NvramStores stores;

    nvram_stores_init(&stores, "refused");
    legacy = g_strdup_printf("if=none,id=sgi-nvram0,file=%s,format=raw",
                             small);
    g_assert_true(g_file_set_contents(empty, "", 0, NULL));
    assert_rejected("origin200,nvram0=nv", "-blockdev", small_node,
                    "origin200: nvram0 is 16384 bytes; it must be exactly "
                    "32768");
    assert_rejected("origin200,nvram0-clock=nvclock", "-blockdev",
                    empty_node, "origin200: nvram0-clock is 0 bytes; it "
                    "must be at least 16");
    assert_rejected("origin200,nvram1=nv", "-blockdev", stores.nvram_node,
                    "origin200: this machine, with 1 node board, has "
                    "no nvram1");
    {
        const char *clock_only[] = {
            qtest_qemu_binary(NULL), "-M", "origin200,nvram0-clock=nvclock",
            "-bios", prom, "-display", "none", "-S", "-qmp", "stdio",
            "-blockdev", stores.clock_node, NULL,
        };
        const char *both[] = {
            qtest_qemu_binary(NULL), "-M", "origin200,nvram0=nv", "-bios",
            prom, "-display", "none", "-S", "-qmp", "stdio",
            "-blockdev", stores.nvram_node, "-drive", legacy, NULL,
        };

        assert_launch_rejected(clock_only,
                               "origin200: nvram0-clock needs nvram0");
        assert_launch_rejected(both, "origin200: nvram0 and -drive "
                               "id=sgi-nvram0 both back the same Timekeeper "
                               "NVRAM");
    }
    nvram_stores_cleanup(&stores);
    g_assert_cmpint(g_unlink(small), ==, 0);
    g_assert_cmpint(g_unlink(empty), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/*
 * The block layer rounds a file's length up to a 512-byte sector, so the
 * size check must read the real one: a 256-byte file is not a 512-byte
 * NVRAM, nor an eight-byte file a 24-byte clock record.
 */
static void test_nvram_short_of_a_sector_refused(void)
{
    g_autofree char *half = make_store("octane-nvram-half", 256, 0);
    g_autofree char *whole = make_store("octane-nvram-whole", 512, 0);
    g_autofree char *clock = make_store("octane-clock-short", 8, 0);
    g_autofree char *prom = make_store("octane-nvram-prom", 4096, 0);
    g_autofree char *half_node = blockdev("nv", half);
    g_autofree char *whole_node = blockdev("nv", whole);
    g_autofree char *clock_node = blockdev("nvclock", clock);
    QTestState *qts;

    assert_rejected("octane,nvram0=nv", "-blockdev", half_node,
                    "octane: nvram0 is 256 bytes; it must be exactly 512");
    assert_rejected("octane,nvram0-clock=nvclock", "-blockdev", clock_node,
                    "octane: nvram0-clock is 8 bytes; it must be at least "
                    "24");

    /* The sector-sized file the check is meant to accept still starts. */
    qts = qtest_initf("-M octane,nvram0=nv -bios %s -blockdev %s", prom,
                      whole_node);
    g_assert_cmpuint(attached_count(qts, "nv", ""), ==, 1);
    qtest_quit(qts);

    g_assert_cmpint(g_unlink(half), ==, 0);
    g_assert_cmpint(g_unlink(whole), ==, 0);
    g_assert_cmpint(g_unlink(clock), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/*
 * A module controller's configuration NVRAM binds through module<N>-nvram
 * and reaches the controller's store: the Hub's embedded ELSC on Origin 200,
 * the shared module controller on Origin 2000.
 */
static void test_module_nvram_bound(void)
{
    g_autofree char *path = make_store("module-nvram", MODULE_NVRAM_SIZE, 0);
    g_autofree char *node = blockdev("mnv", path);
    g_autofree char *device = NULL;
    QTestState *qts;

    qts = qtest_initf("-M origin200,module0-nvram=mnv " O200_SIZE
                      " -blockdev %s", node);
    device = attached_device(qts, "mnv");
    g_assert_cmpstr(device, ==, "/machine/node0/hub/nvram");
    qtest_quit(qts);
    g_free(device);

    qts = qtest_initf("-M " O2K_DESKSIDE ",module0-nvram=mnv "
                      O2K_DESKSIDE_SIZE " -blockdev %s", node);
    device = attached_device(qts, "mnv");
    g_assert_cmpstr(device, ==, "/machine/module-management/nvram");
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

static void test_module_nvram_refusals(void)
{
    g_autofree char *small = make_store("module-nvram-small",
                                        MODULE_NVRAM_SIZE / 2, 0);
    g_autofree char *small_node = blockdev("mnv", small);

    assert_rejected("origin200,module0-nvram=mnv", "-blockdev", small_node,
                    "origin200: module0-nvram is 1024 bytes; it must be "
                    "exactly 2048");
    assert_rejected("origin200,module1-nvram=mnv", "-blockdev", small_node,
                    "origin200: this machine, with 1 node board, has "
                    "no module1-nvram");
    g_assert_cmpint(g_unlink(small), ==, 0);
}

#define DS1742_CLOCK_SIZE 16

/* Onyx 350 selects a DS1744-compatible IO9 timekeeper through nvram0. */
#define ONYX350 "onyx350"
#define DS1744_SIZE 32768
/* The registers follow the SRAM; the test maps the part at a free address. */
#define DS1744_CLOCK 0x7ff8
#define DS1744_SECONDS 0x7ff9
#define DS1744_TEST_BASE UINT64_C(0x50000000000)

static void test_ds1744_bound(void)
{
    g_autofree char *prom = make_sn1_prom();
    g_autofree char *data = make_store("ds1744-data", DS1744_SIZE, 0);
    g_autofree char *clock = make_store("ds1744-clock", DS1742_CLOCK_SIZE, 0);
    g_autofree char *data_node = blockdev("rtc", data);
    g_autofree char *clock_node = blockdev("rtc-clock", clock);
    QTestState *qts = qtest_initf(
        "-M " ONYX350 ",nvram0=rtc,nvram0-clock=rtc-clock "
        "-cpu R16000 -smp 4 " SGI_UNRESERVED_RAM("8192M") " -bios %s "
        "-display none -S -blockdev %s -blockdev %s", prom, data_node,
        clock_node);

    assert_attached_to(qts, "rtc", "/ds1744-io9");
    assert_attached_to(qts, "rtc-clock", "/ds1744-io9");
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(data), ==, 0);
    g_assert_cmpint(g_unlink(clock), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/* With no stores the IO9 boards still get a blank SRAM and a running clock. */
static void test_ds1744_unbacked(void)
{
    static const char *const machines[] = {
        "origin350 -smp 4 " SGI_UNRESERVED_RAM("2048M"),
        ONYX350 " -smp 4 " SGI_UNRESERVED_RAM("8192M"),
        "onyx4 -smp 4 " SGI_UNRESERVED_RAM("8192M"),
        "tezro -smp 4 " SGI_UNRESERVED_RAM("4096M"),
    };
    g_autofree char *prom = make_sn1_prom();
    g_autofree uint8_t *sram = g_malloc(DS1744_CLOCK);

    for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
        QTestState *qts = qtest_initf("-M %s -cpu R16000 -bios %s -S "
                                      "-rtc base=2024-01-01T00:00:00,clock=vm "
                                      "-display none", machines[i], prom);
        uint8_t second;

        qtest_sysbus_mmio_map(qts, "/machine/ds1744-io9", 0, DS1744_TEST_BASE);
        /* The century register shows the part answers here. */
        g_assert_cmphex(qtest_readb(qts, DS1744_TEST_BASE + DS1744_CLOCK),
                        ==, 0x20);
        qtest_memread(qts, DS1744_TEST_BASE, sram, DS1744_CLOCK);
        g_assert_true(buffer_is_zero(sram, DS1744_CLOCK));
        second = qtest_readb(qts, DS1744_TEST_BASE + DS1744_SECONDS);
        qtest_clock_step(qts, 2000000000);
        g_assert_cmphex(qtest_readb(qts, DS1744_TEST_BASE + DS1744_SECONDS),
                        !=, second);
        qtest_quit(qts);
    }
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

/* An Origin 300 PCI expansion module's configuration storage. */
#define EXPANSION ORIGIN300_PCI_EXPANSION

static void test_expansion_flash_bound(void)
{
    g_autofree char *prom = make_sn1_prom();
    g_autofree char *store = make_store("expansion", SN1_FLASH_SIZE, 0);
    g_autofree char *node = blockdev("config", store);
    QTestState *qts = qtest_initf(
        "-M " EXPANSION ",expansion-enclosure-flash=config "
        SN1_MACHINE " -bios %s -display none -S -blockdev %s", prom, node);

    g_assert_cmpuint(attached_count(qts, "config", ""), ==, 1);
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(store), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

static bool commands_power(QTestState *qts, unsigned int node)
{
    g_autofree char *path = g_strdup_printf("/machine/node%u/l1", node);
    g_autoptr(QDict) reply = qtest_qmp(qts, "{'execute':'qom-get',"
        "'arguments':{'path':%s,'property':'power-command-reachable'}}", path);

    return qdict_get_bool(reply, "return");
}

static uint64_t get_uint(QTestState *qts, const char *path,
                         const char *property)
{
    g_autoptr(QDict) reply = qtest_qmp(qts, "{'execute':'qom-get',"
        "'arguments':{'path':%s,'property':%s}}", path, property);

    return qdict_get_uint(reply, "return");
}

/* Each of two expansion modules has a store of its own. */
static void test_two_expansion_flashes(void)
{
    g_autofree char *prom = make_sn1_prom();
    g_autofree char *first = make_store("expansion0", SN1_FLASH_SIZE, 0);
    g_autofree char *second = make_store("expansion1", SN1_FLASH_SIZE, 0);
    g_autofree char *first_node = blockdev("config0", first);
    g_autofree char *second_node = blockdev("config1", second);
    QTestState *qts = qtest_initf(
        "-M origin300" SGI_MODULE(0, "origin300-module", "1")
        SGI_MODULE(1, "origin300-module", "2")
        SGI_MODULE(2, "pci-expansion-module", "4")
        SGI_MODULE(3, "pci-expansion-module", "5")
        SGI_MODULE(4, "numalink-module", "6")
        SGI_MODULE(5, "origin300-module", "3")
        ",expansion0-enclosure-flash=config0"
        ",expansion1-enclosure-flash=config1 "
        "-cpu R14000 -smp 6 -bios %s -display none -S "
        "-blockdev %s -blockdev %s", prom, first_node, second_node);

    assert_attached_to(qts, "config0", "/module2/assembly");
    assert_attached_to(qts, "config1", "/module3/assembly");
    /* Their boards' serials and their controllers' addresses differ. */
    g_assert_cmpint(get_uint(qts, "/machine/module2/l1", "identity-index"), !=,
                    get_uint(qts, "/machine/module3/l1", "identity-index"));
    g_assert_cmphex(get_uint(qts, "/machine/module2/board-interface",
                             "identity"), !=,
                    get_uint(qts, "/machine/module3/board-interface",
                             "identity"));
    /* The first two base modules have one each, and the third has none. */
    g_assert_true(commands_power(qts, 0));
    g_assert_true(commands_power(qts, 1));
    g_assert_false(commands_power(qts, 2));
    qtest_quit(qts);
    g_assert_cmpint(g_unlink(first), ==, 0);
    g_assert_cmpint(g_unlink(second), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

static void test_expansion_flash_refusals(void)
{
    g_autofree char *prom = make_sn1_prom();
    g_autofree char *store = make_store("expansion", SN1_FLASH_SIZE, 0);
    g_autofree char *node = blockdev("config", store);
    g_autofree char *legacy = g_strdup_printf(
        "if=none,id=cfg,file=%s,format=raw", store);
    const char *both[] = {
        qtest_qemu_binary(NULL), "-M",
        EXPANSION ",expansion-enclosure-flash=config,"
        "expansion-storage.0=expansion-enclosure=cfg",
        "-cpu", "R14000", "-smp", "2", "-bios", prom, "-display", "none",
        "-S", "-qmp", "stdio", "-blockdev", node, "-drive", legacy, NULL,
    };

    assert_launch_rejected(both, "expansion-enclosure-flash and "
                           "expansion-storage both back the expansion "
                           "configuration storage");
    g_assert_cmpint(g_unlink(store), ==, 0);
    g_assert_cmpint(g_unlink(prom), ==, 0);
}

int main(int argc, char **argv)
{
    g_autoptr(GError) error = NULL;
    int ret;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-machine-storage-XXXXXX", &error);
    g_assert_no_error(error);

    qtest_add_func("/sgi-machine-storage/sn0-node-flash/persists",
                   test_sn0_node_flash_persists);
    qtest_add_func("/sgi-machine-storage/sn0-node-flash/per-node",
                   test_sn0_node_flash_per_node);
    qtest_add_func("/sgi-machine-storage/sn0-node-flash/partly-bound",
                   test_sn0_node_flash_partly_bound);
    qtest_add_func("/sgi-machine-storage/sn0-node-flash/partly-bound-no-bios",
                   test_sn0_node_flash_partly_bound_needs_bios);
    qtest_add_func("/sgi-machine-storage/sn0-node-flash/legacy-drive",
                   test_sn0_node_flash_legacy_drive);
    qtest_add_func("/sgi-machine-storage/sn0-node-flash/refusals",
                   test_sn0_node_flash_refusals);
    qtest_add_func("/sgi-machine-storage/machine-help",
                   test_machine_help_lists_storage);
    qtest_add_func("/sgi-machine-storage/described-properties-exist",
                   test_described_properties_exist);
    qtest_add_func("/sgi-machine-storage/gpu-properties-exist",
                   test_gpu_properties_exist);
    qtest_add_func("/sgi-machine-storage/shared-node-refused",
                   test_shared_node_refused);
    qtest_add_func("/sgi-machine-storage/sn1-node-flash/bound",
                   test_sn1_node_flash_bound);
    qtest_add_func("/sgi-machine-storage/sn1-node-flash/protocol-node",
                   test_sn1_node_flash_protocol_node);
    qtest_add_func("/sgi-machine-storage/sn1-node-flash/legacy-drive",
                   test_sn1_node_flash_legacy_drive);
    qtest_add_func("/sgi-machine-storage/sn1-node-flash/refusals",
                   test_sn1_node_flash_refusals);
    qtest_add_func("/sgi-machine-storage/io-flash/bound",
                   test_io_flash_bound);
    qtest_add_func("/sgi-machine-storage/io-flash/legacy-drive",
                   test_io_flash_legacy_drive);
    qtest_add_func("/sgi-machine-storage/io-flash/refusals",
                   test_io_flash_refusals);
    qtest_add_func("/sgi-machine-storage/nvram/bound", test_nvram_bound);
    qtest_add_func("/sgi-machine-storage/module-nvram/bound",
                   test_module_nvram_bound);
    qtest_add_func("/sgi-machine-storage/module-nvram/refusals",
                   test_module_nvram_refusals);
    qtest_add_func("/sgi-machine-storage/nvram/without-clock",
                   test_nvram_without_clock);
    qtest_add_func("/sgi-machine-storage/nvram/legacy-drive",
                   test_nvram_legacy_drive);
    qtest_add_func("/sgi-machine-storage/nvram/refusals",
                   test_nvram_refusals);
    qtest_add_func("/sgi-machine-storage/nvram/short-of-a-sector-refused",
                   test_nvram_short_of_a_sector_refused);
    qtest_add_func("/sgi-machine-storage/ds1744/bound", test_ds1744_bound);
    qtest_add_func("/sgi-machine-storage/ds1744/unbacked",
                   test_ds1744_unbacked);
    qtest_add_func("/sgi-machine-storage/expansion-flash/bound",
                   test_expansion_flash_bound);
    qtest_add_func("/sgi-machine-storage/expansion-flash/two-modules",
                   test_two_expansion_flashes);
    qtest_add_func("/sgi-machine-storage/expansion-flash/refusals",
                   test_expansion_flash_refusals);
    ret = g_test_run();
    if (shared_description) {
        qobject_unref(shared_description);
    }
    if (shared_none_qts) {
        qtest_quit(shared_none_qts);
    }
    if (type_props_cache) {
        g_hash_table_unref(type_props_cache);
    }
    g_assert_cmpint(g_rmdir(directory), ==, 0);
    g_free(directory);
    return ret;
}
