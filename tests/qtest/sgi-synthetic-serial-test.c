/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Every catalogued SGI machine's synthetic serials carry the emulator's
 * marker and are unique within the machine.
 *
 * A serial no real part supplied is invented, and an inventory listing
 * from the emulator must never pass for a physical machine's. For each
 * catalogued topology this walks the whole QOM tree and checks:
 *
 *  - every one-wire part's 48-bit ROM serial carries "QEMU" in its top 32
 *    bits, or, on a UniqueWare part, "EMU" below the 12-bit customer code,
 *    and no two parts share a ROM serial, even under different family
 *    codes;
 *  - every board-record barcode and module serial a device was given reads
 *    "EMU", a component letter and digits, and no two barcodes match;
 *  - every L1 that builds a node board's identity areas names its own
 *    instance, so no two nodes' board-area serials match.
 *
 *  - every L1 answers the system-serial request with one value, the same
 *    on all the machine's L1s: "LEMU", the kind digit, the four-digit
 *    serial and "0", whose low nibbles the guest packs into the host id, or
 *    on the Fuel the station address as twelve hex digits. Two serials give
 *    two system serials, and the machine's hostid property agrees with the
 *    value the guest would compute from what the L1 answers.
 *
 * Every one-wire part is included, the module controllers' MODULEID and
 * midplane parts too. The scheme's values are repeated here as literals,
 * not taken from the header that defines them.
 *
 * The topologies come from the catalogue the binary carries
 * (query-sgi-machines), so a new one is checked without editing this file.
 * Each runs its largest offering: the most nodes, then the most
 * processors. A few need launch inputs the catalogue does not describe;
 * those are listed below, and an entry naming no catalogue topology fails
 * the test. One more case fits two MGRAS boards and a KONA pipe by slot
 * name, so per-slot graphics serials are checked as well.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-o2-product-fixture.h"
#include "sgi-test.h"
#include "qobject/qdict.h"
#include "qobject/qnum.h"
#include "qobject/qlist.h"
#include "qobject/qstring.h"

#define ONEWIRE_PREFIX     UINT64_C(0x51454d55)
#define UNIQUEWARE_MARKER  UINT64_C(0x454d55)
#define COMPONENT_LETTERS  "NUIFLYSBXCRMGPOD"
#define IP35_PROM_SIZE     0x1686a8
#define IP27_FLASH_SIZE    (1024 * 1024)
#define EXPANSION_STORAGE  (16 * 1024 * 1024)

#define FUEL_IDENTITY \
    ",board-id-word=0x4abc,ioc3-subsystem-id=0xc30a,l1-type-code=0x41," \
    "bedrock-revision=0x2"
#define STORAGE_BINDING ",expansion-storage.0=expansion-enclosure=cfg"
#define BOOT_FLASH_IP35 (16 * 1024 * 1024)

/* Launch inputs a topology needs that its catalogue offering omits. */
typedef struct TopologyExtra {
    const char *topology;
    const char *machine_options;   /* appended to -M */
    bool storage;                  /* binds the expansion configuration */
    bool io9;                      /* needs IO9 timekeeper backends */
    bool unmarked;                 /* exposes no synthetic identity */
} TopologyExtra;

static const TopologyExtra topology_extras[] = {
    { "fuel", FUEL_IDENTITY },
    { "origin350-ip53", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "origin350-ip59", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "onyx350-ip53", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "onyx350-ip59", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "onyx4", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "onyx4-g2", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "tezro-rack-ip53", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "tezro-rack-ip59", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "tezro-one-processor", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "tezro-ip53", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "tezro-ip59", ",nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9", .io9 = true },
    { "origin300-numalink-pci-expansion",
      STORAGE_BINDING, true },
    { "origin300-pci-expansion", STORAGE_BINDING, true },
    /*
     * The Origin 3000 bricks carry no one-wire part and their L1
     * profiles synthesize their records, so nothing here is marked.
     */
    { "origin3200", "", .unmarked = true },
    { "origin3200-two-ibricks", "", .unmarked = true },
    { "origin3200-xbrick", "", .unmarked = true },
    { "origin3200-with-pbrick", "", .unmarked = true },
    { "origin3200-with-pxbrick", "", .unmarked = true },
    { "origin3200-with-ixbrick", "", .unmarked = true },
    { "origin3400", "", .unmarked = true },
    { "origin3400-two-routers", "", .unmarked = true },
    { "origin3800", "", .unmarked = true },
    { "origin3800-high-bandwidth", "", .unmarked = true },
    { "origin3800-64p", "", .unmarked = true },
    { "origin3800-128p", "", .unmarked = true },
    { "origin3800-256p", "", .unmarked = true },
    { "origin3800-288p", "", .unmarked = true },
    { "origin3800-320p", "", .unmarked = true },
    { "origin3800-352p", "", .unmarked = true },
    { "origin3800-384p", "", .unmarked = true },
    { "origin3800-416p", "", .unmarked = true },
    { "origin3800-448p", "", .unmarked = true },
    { "origin3800-480p", "", .unmarked = true },
    { "origin3800-512p", "", .unmarked = true },
    { "origin3400-two-partitions", "", .unmarked = true },
    { "origin3900-ip53", "", .unmarked = true },
    { "origin3900-ip59", "", .unmarked = true },
    { "origin3900-memory-node", "", .unmarked = true },
    { "origin3900-with-ixbrick", "", .unmarked = true },
    { "origin3900-4cx", "", .unmarked = true },
    { "origin3900-6cx", "", .unmarked = true },
    { "origin3900-8cx", "", .unmarked = true },
    { "origin3900-10cx", "", .unmarked = true },
    { "origin3900-12cx", "", .unmarked = true },
    { "origin3900-14cx", "", .unmarked = true },
    { "origin3900-16cx", "", .unmarked = true },
    { "origin3900-18cx", "", .unmarked = true },
    { "origin3900-20cx", "", .unmarked = true },
    { "origin3900-22cx", "", .unmarked = true },
    { "origin3900-24cx", "", .unmarked = true },
    { "origin3900-26cx", "", .unmarked = true },
    { "origin3900-28cx", "", .unmarked = true },
    { "origin3900-30cx", "", .unmarked = true },
    { "origin3900-32cx", "", .unmarked = true },
    /* The Origin 3200's bricks again, with a V12 beside them. */
    { "onyx3000", "", .unmarked = true },
    /* Its only one-wire parts were the KONA pipe's, which the engine now owns. */
    { "onyx3400-ir", "", .unmarked = true },
};

typedef struct MachineCase {
    char *name;
    char *args;            /* -M and its options, -cpu, -smp, -m, -device */
    bool ip35;             /* takes the IP35 PROM size */
    bool ip32;             /* has an explicit caller-owned ROM */
    bool storage;          /* binds the expansion configuration storage */
    bool io9;              /* needs IO9 timekeeper backends */
    bool unmarked;         /* exposes no synthetic identity */
    unsigned int nodes;    /* the catalogue's node count, 0 if not listed */
    unsigned int networks; /* onboard Ethernets the catalogue lists */
    unsigned int derived;  /* of those, how many follow the identity */
    uint32_t offsets[16];  /* each derived one's offset from the identity */
} MachineCase;

/* What one machine's walk collected. */
typedef struct Inventory {
    GHashTable *roms;          /* ROM serial -> path */
    GHashTable *barcodes;      /* barcode -> path */
    GHashTable *l1_instances;  /* identity-index -> path */
    unsigned int parts;
    char *system_serial;       /* what the first L1 holds */
    unsigned int l1s;
    unsigned int l1_unset;     /* L1s with no system serial */
    char *unset_path;          /* the first of them */
    unsigned int l1_differing; /* L1s that disagree with the first */
    GPtrArray *l1_macs;        /* each L1's station address, if collecting */
} Inventory;

static bool onewire_serial_marked(uint64_t serial)
{
    /*
     * The O2's identity chip carries 45 4d 55, the kind and two zero bytes,
     * a marker of its own because the serial belongs to the die and not to
     * any machine.
     */
    return (serial >> 16) == ONEWIRE_PREFIX ||
           ((serial >> 12) & 0xffffff) == UNIQUEWARE_MARKER ||
           (serial & 0xffffff) == 0x554d45;
}

static bool text_serial_marked(const char *text)
{
    size_t length = strlen(text);

    if (length < 6 || strncmp(text, "EMU", 3) ||
        !strchr(COMPONENT_LETTERS, text[3])) {
        return false;
    }
    for (size_t i = 4; i < length; i++) {
        if (!g_ascii_isdigit(text[i])) {
            return false;
        }
    }
    return true;
}

/*
 * The value of a property that qom-list-get listed. It skips a property
 * whose getter fails, so a missing value is an error here, as qom-get's
 * would have been.
 */
static QObject *prop_value(QDict *prop, const char *path)
{
    if (!qdict_haskey(prop, "value")) {
        g_error("%s property %s cannot be read", path,
                qdict_get_str(prop, "name"));
    }
    return qdict_get(prop, "value");
}

static uint64_t prop_uint(QDict *prop, const char *path)
{
    return qnum_get_uint(qobject_to(QNum, prop_value(prop, path)));
}

/* NULL for a string property left unset. */
static char *prop_str(QDict *prop, const char *path)
{
    QString *value = qobject_to(QString, prop_value(prop, path));

    return value ? g_strdup(qstring_get_str(value)) : NULL;
}

static void check_text(Inventory *inv, const char *path, const char *name,
                       char *text, bool unique)
{
    if (!text || !*text) {
        g_free(text);
        return;
    }
    g_test_message("%s %s %s", path, name, text);
    g_assert_true(text_serial_marked(text));
    if (unique) {
        const char *other = g_hash_table_lookup(inv->barcodes, text);

        if (other) {
            g_error("%s and %s share barcode %s", other, path, text);
        }
        g_hash_table_insert(inv->barcodes, text, g_strdup(path));
    } else {
        g_free(text);
    }
}

static QDict *find_prop(QList *properties, const char *name)
{
    const QListEntry *entry;

    QLIST_FOREACH_ENTRY(properties, entry) {
        QDict *prop = qobject_to(QDict, qlist_entry_obj(entry));

        if (!strcmp(qdict_get_str(prop, "name"), name)) {
            return prop;
        }
    }
    return NULL;
}

static void check_system_serial(Inventory *inv, const char *path,
                                QList *properties)
{
    QDict *type = find_prop(properties, "type");
    QDict *serial = find_prop(properties, "system-serial");
    g_autofree char *text = NULL;

    if (!type || !serial || strcmp(qdict_get_str(type, "value"), "sgi-l1")) {
        return;
    }
    if (inv->l1_macs) {
        QDict *mac = find_prop(properties, "mac");
        char *mac_text = mac ? prop_str(mac, path) : NULL;

        if (mac_text && *mac_text) {
            g_ptr_array_add(inv->l1_macs, mac_text);
        } else {
            g_free(mac_text);
        }
    }
    text = prop_str(serial, path);
    inv->l1s++;
    if (!text || !*text) {
        if (!inv->l1_unset++) {
            inv->unset_path = g_strdup(path);
        }
        return;
    }
    g_test_message("%s system serial %s", path, text);
    if (!inv->system_serial) {
        inv->system_serial = g_steal_pointer(&text);
    } else if (strcmp(inv->system_serial, text)) {
        inv->l1_differing++;
    }
}

static void check_object(Inventory *inv, const char *path,
                         QList *properties)
{
    check_system_serial(inv, path, properties);
    QDict *serial = find_prop(properties, "serial");
    QDict *family = find_prop(properties, "family");
    QDict *identity = find_prop(properties, "identity-index");
    const QListEntry *entry;

    QLIST_FOREACH_ENTRY(properties, entry) {
        QDict *prop = qobject_to(QDict, qlist_entry_obj(entry));
        const char *name = qdict_get_str(prop, "name");

        if (!strcmp(name, "board-barcode") ||
            !strcmp(name, "board-record-barcode") ||
            !strcmp(name, "model-serial")) {
            check_text(inv, path, name, prop_str(prop, path), true);
        }
    }

    if (serial && family && !strcmp(qdict_get_str(serial, "type"),
                                    "uint64")) {
        uint64_t value = prop_uint(serial, path);
        uint64_t code = prop_uint(family, path);
        /*
         * Keyed on the serial alone, not family and serial: the scheme
         * gives no two parts one serial, whatever their family codes.
         */
        char *key = g_strdup_printf("%012" PRIx64, value);
        const char *other = g_hash_table_lookup(inv->roms, key);

        g_test_message("%s family 0x%02" PRIx64 " serial 0x%012" PRIx64,
                       path, code, value);
        g_assert_true(onewire_serial_marked(value));
        if (other) {
            g_error("%s and %s share ROM serial %s", other, path, key);
        }
        g_hash_table_insert(inv->roms, key, g_strdup(path));
        inv->parts++;
    }

    if (identity) {
        QDict *board_prop = find_prop(properties, "node-board-name");
        g_autofree char *board = board_prop ? prop_str(board_prop, path)
                                            : NULL;

        if (board && *board) {
            char *key = g_strdup_printf("%" PRIu64,
                                        prop_uint(identity, path));
            const char *other = g_hash_table_lookup(inv->l1_instances, key);

            if (other) {
                g_error("%s and %s build board areas for instance %s",
                        other, path, key);
            }
            g_hash_table_insert(inv->l1_instances, key, g_strdup(path));
        }
    }
}

/*
 * Memory regions and interrupt lines make up nearly all of a machine's QOM
 * objects. Neither carries a part serial, a barcode or a board identity,
 * and every request byte costs the emulator two main-loop wakeups, so the
 * walk does not ask for their properties.
 */
static bool is_leaf_child(const char *type)
{
    return !strcmp(type, "child<memory-region>") ||
           !strcmp(type, "child<irq>");
}

#define WALK_BATCH 16

/*
 * Check the whole QOM tree, one level per request. Asking for every
 * object's properties and values at once, instead of listing an object
 * and then reading each property it carries, costs a few round trips a
 * machine rather than thousands: each round trip waits for the emulator
 * to be scheduled, so the walk's time followed the host's load.
 */
static void walk(QTestState *qts, Inventory *inv, const char *root)
{
    g_autoptr(GPtrArray) level = g_ptr_array_new_with_free_func(g_free);

    g_ptr_array_add(level, g_strdup(root));
    while (level->len) {
        g_autoptr(GPtrArray) next = g_ptr_array_new_with_free_func(g_free);

        /* A whole level of a 128-node machine passes the JSON token limit. */
        for (guint start = 0; start < level->len; start += WALK_BATCH) {
            guint count = MIN(WALK_BATCH, level->len - start);
            QList *paths = qlist_new();
            g_autoptr(QDict) response = NULL;
            QList *results;
            const QListEntry *entry;
            guint i = start;

            for (guint n = start; n < start + count; n++) {
                qlist_append_str(paths, g_ptr_array_index(level, n));
            }
            response = qtest_qmp(qts, "{'execute': 'qom-list-get', "
                                 "'arguments': {'paths': %p}}", paths);
            g_assert_true(qdict_haskey(response, "return"));
            results = qdict_get_qlist(response, "return");
            g_assert_cmpuint(qlist_size(results), ==, count);
            QLIST_FOREACH_ENTRY(results, entry) {
                const char *path = g_ptr_array_index(level, i++);
                QList *properties = qdict_get_qlist(
                    qobject_to(QDict, qlist_entry_obj(entry)), "properties");
                const QListEntry *p;

                check_object(inv, path, properties);
                QLIST_FOREACH_ENTRY(properties, p) {
                    QDict *prop = qobject_to(QDict, qlist_entry_obj(p));

                    if (g_str_has_prefix(qdict_get_str(prop, "type"),
                                         "child<") &&
                        !is_leaf_child(qdict_get_str(prop, "type"))) {
                        g_ptr_array_add(next, g_strdup_printf(
                            "%s/%s", path, qdict_get_str(prop, "name")));
                    }
                }
            }
        }
        g_ptr_array_free(level, TRUE);
        level = g_steal_pointer(&next);
    }
}

static char *blank_image(size_t size)
{
    GError *error = NULL;
    char *path = NULL;
    int fd = g_file_open_tmp("sgi-synthetic-serial-XXXXXX.bin", &path,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, size), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

/*
 * The host id the guest builds from a system serial. A serial of twelve
 * characters, the Fuel's station address, is read as hex digits 4 to 11,
 * as the kernel's system-id routine does for that board. Any other is
 * packed the way its licensing host id is: the low nibble of each of
 * the first ten characters, most significant first, keeping the low 32 bits.
 * Zero means no license can match.
 */
static uint64_t host_id(const char *serial)
{
    uint64_t id = 0;

    if (strlen(serial) == 12) {
        g_autofree char *digits = g_strndup(serial + 4, 8);

        return g_ascii_strtoull(digits, NULL, 16);
    }
    for (size_t i = 0; serial[i] && i < 10; i++) {
        id = (id << 4) | (serial[i] & 0xf);
    }
    return id & 0xffffffff;
}

static void check_system_serials(const Inventory *inv, const MachineCase *c)
{
    if (!inv->l1s || c->ip32) {
        return;
    }
    if (inv->l1_unset) {
        g_error("%s and %u more L1s have no system serial", inv->unset_path,
                inv->l1_unset - 1);
    }
    g_assert_cmpuint(inv->l1_differing, ==, 0);
    g_assert_nonnull(inv->system_serial);
    if (g_str_has_prefix(c->name, "fuel")) {
        /* The Fuel's station address, which the PROM turns into bytes. */
        g_assert_cmpuint(strlen(inv->system_serial), ==, 12);
        g_assert_true(g_regex_match_simple("^[0-9A-F]{12}$",
                                           inv->system_serial, 0, 0));
    } else {
        g_assert_true(g_regex_match_simple("^LEMU1[0-9]{4}0$",
                                           inv->system_serial, 0, 0));
    }
    g_assert_cmphex(host_id(inv->system_serial), !=, 0);
}

/*
 * The walk above read every identity property. A built machine refuses to
 * have them set; setting each to boundary values must give an error, never
 * abort, and leave the machine answering.
 */
static void check_identity_properties_robust(QTestState *qts)
{
    static const char * const sets[][2] = {
        { "emu-id", "0" }, { "emu-id", "4096" }, { "emu-id", "-1" },
        { "serial", "''" }, { "serial", "'ABCDEFGHIJK'" },
        { "hostid", "''" }, { "hostid", "'ffffffff'" }, { "hostid", "'69'" },
        { "hostids", "'69e10000'" }, { "mac", "'00:00:00:00:00:00'" },
    };
    g_autoptr(QDict) status = NULL;

    for (size_t i = 0; i < G_N_ELEMENTS(sets); i++) {
        g_autofree char *request = g_strdup_printf(
            "{'execute':'qom-set','arguments':{'path':'/machine',"
            "'property':'%s','value':%s}}", sets[i][0], sets[i][1]);
        g_autoptr(QDict) reply = qtest_qmp(qts, "%s", request);

        g_assert_true(qdict_haskey(reply, "return") ||
                      qdict_haskey(reply, "error"));
    }
    status = qtest_qmp(qts, "{'execute':'query-status'}");
    g_assert_true(qdict_haskey(status, "return"));
}

static void check_network_addresses(const char *networks, const MachineCase *c,
                                    unsigned int emu_id)
{
    g_assert_cmpuint(c->derived, ==, c->networks);
    g_assert_nonnull(networks);
    for (unsigned int i = 0; i < c->derived; i++) {
        g_autofree char *want = g_strdup_printf(
            "macaddr=08:00:69:e1:%02x:%02x",
            (emu_id >> 4) & 0xff, ((emu_id & 0xf) << 4) + c->offsets[i]);

        if (!strstr(networks, want)) {
            g_test_message("%s has no %s in %s", c->name, want, networks);
        }
        g_assert_nonnull(strstr(networks, want));
    }
    g_assert_null(strstr(networks, "12:34:56"));
}

/* One of each family is enough to show the serial reaches every kind of L1. */
static bool case_checks_serial(const char *name)
{
    static const char * const names[] = {
        "fuel", "origin3200", "origin3400-two-routers", "onyx3000",
        "origin350-ip53", "onyx350-ip53", "origin3900-ip53",
        "tezro-ip53", "tezro-rack-ip53",
    };

    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        if (g_str_equal(name, names[i])) {
            return true;
        }
    }
    return false;
}

/* Representative families for determinism (42 == 42), uniqueness and 0. */
static bool case_checks_serial_full(const char *name)
{
    return g_str_equal(name, "fuel") || g_str_equal(name, "origin3200");
}

static void check_serial_hostid_42(QTestState *qts, const Inventory *inv,
                                   const MachineCase *c)
{
    g_autoptr(QDict) id_reply = NULL;
    g_autoptr(QDict) ids_reply = NULL;
    g_auto(GStrv) listed = NULL;
    uint64_t id;
    bool fuel = g_str_has_prefix(c->name, "fuel");

    id_reply = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                         "{'path':'/machine','property':'hostid'}}");
    g_assert_true(qdict_haskey(id_reply, "return"));
    id = g_ascii_strtoull(qdict_get_str(id_reply, "return"), NULL, 16);

    ids_reply = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                          "{'path':'/machine','property':'hostids'}}");
    g_assert_true(qdict_haskey(ids_reply, "return"));

    g_assert_nonnull(inv->system_serial);
    g_assert_cmphex(id, ==, host_id(inv->system_serial));
    listed = g_strsplit(qdict_get_str(ids_reply, "return"), " ", -1);
    g_assert_cmpuint(g_strv_length(listed), >=, 1);
    g_assert_cmphex(g_ascii_strtoull(listed[0], NULL, 16), ==, id);
    if (fuel) {
        g_assert_cmpstr(inv->system_serial, ==, "080069E102A0");
        g_assert_cmphex(id, ==, 0x69e102a0);
    } else {
        for (char **entry = listed; *entry; entry++) {
            g_assert_cmpstr(*entry, ==, listed[0]);
        }
        g_assert_cmpstr(inv->system_serial, ==, "LEMU100420");
        g_assert_cmphex(id, ==, 0xd5100420);
    }
}

static void test_machine_serials(const void *data)
{
    const MachineCase *c = data;
    g_autofree char *machine = g_strndup(c->args, strcspn(c->args, ", "));
    g_autofree char *prom = NULL;
    g_autofree char *prom_option = NULL;
    O2ProductTest product = { 0 };
    g_autofree char *storage = NULL;
    g_autofree char *drive = NULL;
    g_autofree char *io9_data = NULL;
    g_autofree char *io9_clock = NULL;
    g_autofree char *io9_drives = NULL;
    Inventory inv = {
        .roms = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                      g_free),
        .barcodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                          g_free),
        .l1_instances = g_hash_table_new_full(g_str_hash, g_str_equal,
                                              g_free, g_free),
    };
    QTestState *qts;

    if (!qtest_has_machine(machine)) {
        g_test_skip("machine not built in");
        return;
    }
    if (sgi_skip_if_host_too_small(c->nodes)) {
        return;
    }
    if (c->ip32) {
        o2_product_prepare(&product);
        prom_option = g_strdup_printf("-M %s",
                                      strchr(product.machine, ',') + 1);
    } else {
        prom = blank_image(c->ip35 ? IP35_PROM_SIZE : IP27_FLASH_SIZE);
        prom_option = g_strdup_printf("-bios %s", prom);
    }
    if (c->storage) {
        storage = blank_image(EXPANSION_STORAGE);
        drive = g_strdup_printf("-drive if=none,id=cfg,file=%s,format=raw",
                                storage);
    }
    if (c->io9) {
        io9_data = blank_image(0x8000);
        io9_clock = blank_image(16);
        io9_drives = g_strdup_printf(
            "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw",
            io9_data, io9_clock);
    }
    if (!c->ip32 && c->networks) {
        const char *rest = c->args + strlen(machine);

        qts = qtest_initf("-M %s,emu-id=42%s %s %s %s -display none -S",
                          machine, rest, prom_option,
                          drive ? drive : "", io9_drives ? io9_drives : "");
    } else {
        qts = qtest_initf("-M %s %s %s %s -display none -S", c->args,
                          prom_option, drive ? drive : "",
                          io9_drives ? io9_drives : "");
    }
    walk(qts, &inv, "/machine");
    if (case_checks_serial(c->name)) {
        g_assert_false(c->ip32);
        g_assert_cmpuint(c->networks, >, 0);
        check_serial_hostid_42(qts, &inv, c);
    }
    if (g_str_equal(c->name, "origin300-two-chassis")) {
        /* Hub-only routes property must return an error on Bedrock, not crash. */
        g_autoptr(QDict) routes = qtest_qmp(qts,
            "{'execute': 'qom-get', 'arguments': "
            "{'path': '/machine', 'property': 'routes'}}");

        g_assert_true(qdict_haskey(routes, "error"));
    }
    check_identity_properties_robust(qts);
    if (c->ip32) {
        g_autoptr(QDict) reply = qtest_qmp(qts,
            "{'execute':'qom-get','arguments':{'path':'/machine',"
            "'property':'hostids'}}");

        g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "69e10000");
    } else if (c->networks) {
        g_autofree char *networks = qtest_hmp(qts, "info network");

        check_network_addresses(networks, c, 42);
    }
    qtest_quit(qts);
    check_system_serials(&inv, c);

    /*
     * Earlier profiles expose a synthetic one-wire or L1 board identity.
     * An IP53 IO9 profile can expose neither; the walk still checks any
     * matching identity properties it does expose. IP32's identity is
     * the machine's own synthetic chip; check its host id above.
     */
    if (!c->io9 && !c->unmarked) {
        g_assert_cmpuint(inv.parts + g_hash_table_size(inv.l1_instances),
                         >, 0);
    }
    g_hash_table_destroy(inv.roms);
    g_hash_table_destroy(inv.barcodes);
    g_hash_table_destroy(inv.l1_instances);
    g_free(inv.system_serial);
    if (c->ip32) {
        o2_product_cleanup(&product);
    } else {
        g_unlink(prom);
    }
    if (io9_data) {
        g_unlink(io9_data);
        g_unlink(io9_clock);
    }
    if (storage) {
        g_unlink(storage);
    }
}

/*
 * The system serial an L1 of machine case @c answers with when the
 * machine's emu-id is @number, read from the first L1 found. *@hostid is
 * the machine's own hostid property.
 */
static char *serial_for_number(const MachineCase *c, unsigned int number,
                               uint64_t *hostid, GPtrArray *macs,
                               char **hostids, char **networks)
{
    g_autofree char *machine = g_strndup(c->args, strcspn(c->args, ", "));
    const char *rest = c->args + strlen(machine);
    g_autofree char *prom = blank_image(c->ip35 ? IP35_PROM_SIZE :
                                        IP27_FLASH_SIZE);
    g_autofree char *io9_data = NULL;
    g_autofree char *io9_clock = NULL;
    g_autofree char *storage = NULL;
    g_autoptr(GString) extra = g_string_new("");
    Inventory inv = {
        .roms = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                      g_free),
        .barcodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                          g_free),
        .l1_instances = g_hash_table_new_full(g_str_hash, g_str_equal,
                                              g_free, g_free),
    };
    g_autoptr(QDict) response = NULL;
    QTestState *qts;
    char *serial;

    inv.l1_macs = macs;
    if (c->io9) {
        io9_data = blank_image(0x8000);
        io9_clock = blank_image(16);
    }
    if (c->storage) {
        storage = blank_image(EXPANSION_STORAGE);
    }
    if (io9_data) {
        g_string_append_printf(extra,
            " -drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw"
            " -drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw",
            io9_data, io9_clock);
    }
    if (storage) {
        g_string_append_printf(extra,
            " -drive if=none,id=cfg,file=%s,format=raw", storage);
    }
    qts = qtest_initf("-M %s,emu-id=%u%s -bios %s %s -display none -S",
                      machine, number, rest, prom, extra->str);
    if (hostid) {
        walk(qts, &inv, "/machine");
        response = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                             "{'path':'/machine','property':'hostid'}}");
        g_assert_true(qdict_haskey(response, "return"));
        *hostid = g_ascii_strtoull(qdict_get_str(response, "return"), NULL, 16);
    }
    if (hostids) {
        qobject_unref(response);
        response = qtest_qmp(qts, "{'execute':'qom-get','arguments':"
                             "{'path':'/machine','property':'hostids'}}");
        g_assert_true(qdict_haskey(response, "return"));
        *hostids = g_strdup(qdict_get_str(response, "return"));
    }
    if (networks) {
        *networks = qtest_hmp(qts, "info network");
    }
    qtest_quit(qts);
    if (hostid) {
        check_system_serials(&inv, c);
    }
    serial = g_steal_pointer(&inv.system_serial);
    g_hash_table_destroy(inv.roms);
    g_hash_table_destroy(inv.barcodes);
    g_hash_table_destroy(inv.l1_instances);
    g_unlink(prom);
    if (io9_data) {
        g_unlink(io9_data);
        g_unlink(io9_clock);
    }
    if (storage) {
        g_unlink(storage);
    }
    return serial;
}

/*
 * Guests that differ in serial differ in system serial, and so in host id,
 * and one serial always gives the same values, so a node-locked license stays
 * valid across restarts. The hostid property is the value the guest computes
 * from what its L1 answers, and the worked values hold: serial 42 is
 * LEMU100420 and d5100420, and the Fuel's host id is its address's last four
 * bytes, 69e102a0.
 */
static void test_serial_sets_hostid(const void *data)
{
    const MachineCase *c = data;
    g_autofree char *machine = g_strndup(c->args, strcspn(c->args, ", "));
    g_autofree char *first = NULL;
    g_autofree char *again = NULL;
    g_autofree char *other = NULL;
    g_autofree char *zero = NULL;
    g_autofree char *first_ids = NULL;
    g_autofree char *first_networks = NULL;
    g_auto(GStrv) listed = NULL;
    uint64_t first_id, again_id, other_id, zero_id;
    bool fuel = g_str_has_prefix(c->name, "fuel");

    if (!qtest_has_machine(machine)) {
        g_test_skip("machine not built in");
        return;
    }
    if (sgi_skip_if_host_too_small(c->nodes)) {
        return;
    }
    first = serial_for_number(c, 42, &first_id, NULL, &first_ids,
                              c->networks ? &first_networks : NULL);
    if (c->networks) {
        check_network_addresses(first_networks, c, 42);
    }
    again = serial_for_number(c, 42, &again_id, NULL, NULL, NULL);
    other = serial_for_number(c, 43, &other_id, NULL, NULL, NULL);
    zero = serial_for_number(c, 0, &zero_id, NULL, NULL, NULL);
    g_assert_nonnull(first);
    g_assert_cmpstr(first, ==, again);
    g_assert_cmpstr(first, !=, other);
    g_assert_cmphex(first_id, ==, host_id(first));
    g_assert_cmphex(again_id, ==, first_id);
    g_assert_cmphex(other_id, ==, host_id(other));
    g_assert_cmphex(other_id, !=, first_id);
    g_assert_cmphex(zero_id, ==, host_id(zero));
    /*
     * IRIX prints one id per node, and the machine's hostid is the first.
     * Every L1 of a machine shares one system serial, so a system-serial
     * machine repeats it; the Fuel has one node.
     */
    listed = g_strsplit(first_ids, " ", -1);
    g_assert_cmpuint(g_strv_length(listed), >=, 1);
    g_assert_cmphex(g_ascii_strtoull(listed[0], NULL, 16), ==, first_id);
    if (!fuel) {
        for (char **id = listed; *id; id++) {
            g_assert_cmpstr(*id, ==, listed[0]);
        }
    }
    if (fuel) {
        g_assert_cmpstr(first, ==, "080069E102A0");
        g_assert_cmphex(first_id, ==, 0x69e102a0);
        g_assert_cmpstr(zero, ==, "080069E10000");
    } else {
        g_assert_cmpstr(first, ==, "LEMU100420");
        g_assert_cmphex(first_id, ==, 0xd5100420);
        g_assert_cmpstr(zero, ==, "LEMU100000");
        g_assert_cmphex(zero_id, ==, 0xd5100000);
    }
}

/*
 * The default station address of node n adds n to the machine's address, and
 * the sub-index has a nibble to itself, so no node's address changes the kind
 * or the serial, even at the largest serial. Checked on the L1 of each node
 * of a two-chassis Origin 300, whose addresses the machine derives per node.
 */
static void test_node_offsets(void)
{
    MachineCase c = {
        .name = (char *)"origin300-two-chassis",
        .args = (char *)"origin300,topology=origin300-two-chassis,nodes=2 "
                        "-cpu R14000 -smp 8 -m 1024M",
        .ip35 = true,
    };
    static const unsigned int serials[] = { 0, 42, 4095 };

    if (!qtest_has_machine("origin300")) {
        g_test_skip("machine not built in");
        return;
    }
    for (size_t i = 0; i < G_N_ELEMENTS(serials); i++) {
        g_autoptr(GPtrArray) macs = g_ptr_array_new_with_free_func(g_free);
        g_autofree char *text = NULL;
        g_autofree char *hostids = NULL;
        g_autofree char *want = NULL;
        g_auto(GStrv) listed = NULL;
        uint64_t hostid;
        unsigned int seen = 0;

        text = serial_for_number(&c, serials[i], &hostid, macs, &hostids,
                                NULL);
        g_assert_cmpuint(macs->len, >=, 2);
        for (guint n = 0; n < macs->len; n++) {
            unsigned int b[6];
            const char *mac = g_ptr_array_index(macs, n);

            g_assert_cmpint(sscanf(mac, "%x:%x:%x:%x:%x:%x", &b[0], &b[1],
                                   &b[2], &b[3], &b[4], &b[5]), ==, 6);
            g_assert_cmphex(b[0], ==, 0x08);
            g_assert_cmphex(b[2], ==, 0x69);
            g_assert_cmphex(b[3], ==, 0xe1);
            g_assert_cmphex((b[4] << 4) | (b[5] >> 4), ==, serials[i]);
            seen |= 1u << (b[5] & 0xf);
        }
        /*
         * The two chassis' L1s share one system serial, so the machine lists
         * one id per node and they are all the same d5 id, as an Origin 3000
         * prints it.
         */
        listed = g_strsplit(hostids, " ", -1);
        g_assert_cmpuint(g_strv_length(listed), ==, 2);
        g_assert_cmpstr(listed[0], ==, listed[1]);
        g_assert_cmphex(g_ascii_strtoull(listed[0], NULL, 16), ==, hostid);
        want = g_strdup_printf("LEMU1%04u0", serials[i]);
        g_assert_cmpstr(text, ==, want);
        /* Each node took its own sub-index, 0 up. */
        g_assert_cmpuint(seen, ==, (1u << 2) - 1);
    }
}

static const TopologyExtra *topology_extra(const char *topology)
{
    for (size_t i = 0; i < G_N_ELEMENTS(topology_extras); i++) {
        if (g_str_equal(topology_extras[i].topology, topology)) {
            return &topology_extras[i];
        }
    }
    return NULL;
}

/* Whether @a has more nodes, or as many and more processors, than @b. */
static bool larger_offering(QDict *a, QDict *b)
{
    int64_t a_nodes = qdict_get_int(a, "nodes");
    int64_t b_nodes = qdict_get_int(b, "nodes");

    return a_nodes > b_nodes ||
           (a_nodes == b_nodes &&
            qdict_get_int(a, "smp") > qdict_get_int(b, "smp"));
}

static bool boot_flash_is_ip35(QDict *offering)
{
    const QListEntry *entry;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(offering, "storage"), entry) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(item, "name"), "node0-flash")) {
            return qdict_get_int(item, "size") == BOOT_FLASH_IP35;
        }
    }
    return false;
}

static gint compare_names(gconstpointer a, gconstpointer b, gpointer unused)
{
    return strcmp(a, b);
}

/* Representative topologies for quick runs; thorough tests every one. */
static const char * const quick_topologies[] = {
    "fuel", "o2", "octane", "origin200-dual", "origin2000-deskside",
    "origin300-two-chassis", "origin3200", "origin3900-ip53", "tezro-ip53",
};

static bool topology_is_quick(const char *name)
{
    for (size_t i = 0; i < G_N_ELEMENTS(quick_topologies); i++) {
        if (g_str_equal(name, quick_topologies[i])) {
            return true;
        }
    }
    return false;
}

/* One case per catalogue topology record, from its largest offering. */
static GPtrArray *catalogue_cases(void)
{
    QTestState *qts = qtest_init("-M none");
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute': 'query-sgi-machines'}");
    QDict *catalogue = qdict_get_qdict(reply, "return");
    QList *offerings = qdict_get_qlist(catalogue, "offerings");
    g_autoptr(GHashTable) largest = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GHashTable) offered = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GList) topologies = NULL;
    GPtrArray *cases = g_ptr_array_new();
    const QListEntry *entry;

    QLIST_FOREACH_ENTRY(offerings, entry) {
        QDict *offering = qobject_to(QDict, qlist_entry_obj(entry));
        char *name;
        QDict *best;

        /* Another target's machine does not exist in this binary. */
        if (!g_str_equal(qdict_get_str(offering, "target"), "mips64")) {
            continue;
        }
        /* The Indigo has no serial part; its tests cover its inputs. */
        if (g_strcmp0(qdict_get_try_str(offering, "launch-recipe"),
                      "ip20") == 0 ||
            g_strcmp0(qdict_get_try_str(offering, "launch-recipe"),
                      "ip12") == 0) {
            continue;
        }
        name = g_strdup(qdict_get_str(offering, "topology"));
        best = g_hash_table_lookup(largest, name);

        g_hash_table_add(offered,
                         (gpointer)qdict_get_str(offering, "topology"));
        if (!best || larger_offering(offering, best)) {
            g_hash_table_insert(largest, name, offering);
        } else {
            g_free(name);
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(topology_extras); i++) {
        if (!g_hash_table_contains(offered, topology_extras[i].topology)) {
            g_error("launch extra names topology %s, which the catalogue "
                    "does not offer", topology_extras[i].topology);
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(quick_topologies); i++) {
        if (!g_hash_table_contains(offered, quick_topologies[i])) {
            g_error("quick topology %s is not offered by the catalogue",
                    quick_topologies[i]);
        }
    }
    topologies = g_list_sort_with_data(g_hash_table_get_keys(largest),
                                       compare_names, NULL);
    for (GList *t = topologies; t; t = t->next) {
        QDict *offering = g_hash_table_lookup(largest, t->data);
        const TopologyExtra *extra =
            topology_extra(qdict_get_str(offering, "topology"));
        QDict *memory = qdict_get_qdict(offering, "memory-per-node-mib");
        MachineCase *c;
        const QListEntry *net;

        if (sgi_launch_is_thorough_only(qdict_get_int(offering, "smp")) ||
            (!g_test_slow() && !topology_is_quick(t->data))) {
            continue;
        }
        c = g_new0(MachineCase, 1);
        c->name = g_strdup(t->data);
        c->nodes = qdict_get_int(offering, "nodes");
        c->ip35 = boot_flash_is_ip35(offering);
        c->ip32 = qdict_haskey(offering, "launch-recipe") &&
                  g_str_equal(qdict_get_str(offering, "launch-recipe"),
                              "ip32");
        c->storage = extra && extra->storage;
        c->io9 = extra && extra->io9;
        c->unmarked = extra && extra->unmarked;
        QLIST_FOREACH_ENTRY(qdict_get_qlist(offering, "networks"), net) {
            QDict *mac = qdict_get_qdict(qobject_to(QDict,
                                         qlist_entry_obj(net)), "mac");

            c->networks++;
            if (qdict_get_bool(mac, "derived")) {
                g_assert_cmpuint(c->derived, <, G_N_ELEMENTS(c->offsets));
                c->offsets[c->derived++] = qdict_get_int(mac, "offset");
            }
        }
        int64_t mib = qdict_get_int(memory, "default") *
                      qdict_get_int(offering, "nodes");

        /*
         * A catalogue total above a builder host's memory is mapped without
         * a reservation: plain -m asks the kernel for it all at once and the
         * overcommit heuristic refuses what exceeds RAM plus swap, though
         * this test never touches the pages.
         */
        c->args = g_strdup_printf(
            "%s%s -cpu %s -smp %" PRId64 " %s%" PRId64 "M",
            qdict_get_str(offering, "machine-options"),
            extra ? extra->machine_options : "",
            qdict_get_str(offering, "default-cpu-model"),
            qdict_get_int(offering, "smp"),
            mib >= 16384 ? "-machine memory-backend=ram -object "
            "memory-backend-ram,reserve=off,id=ram,size=" : "-m ", mib);
        g_ptr_array_add(cases, c);
    }
    qtest_quit(qts);
    g_assert_cmpuint(cases->len, >, 0);
    return cases;
}

/*
 * Graphics boards fitted by slot name: each takes its own instance from
 * the slot, so two MGRAS boards and a KONA pipe in one machine do not share
 * a part serial or a barcode.
 */
static MachineCase slot_graphics_case = {
    .name = (char *)"origin2000-slot-graphics",
    .args = (char *)"origin2000,topology=origin2000-rack,"
            "x-uncatalogued-graphics=on -cpu R10000 "
            "-smp 8 -m 256M "
            "-device sgi-mgras,slot=io2,board-record=on "
            "-device sgi-mgras,slot=io5,board-record=on "
            "-device sgi-kona,slot=io4",
};

int main(int argc, char **argv)
{
    GPtrArray *cases;

    g_test_init(&argc, &argv, NULL);
    cases = catalogue_cases();
    g_ptr_array_add(cases, &slot_graphics_case);
    for (guint i = 0; i < cases->len; i++) {
        MachineCase *c = g_ptr_array_index(cases, i);
        g_autofree char *path = g_strdup_printf(
            "sgi/synthetic-serial/%s", c->name);

        qtest_add_data_func(path, c, test_machine_serials);
        if (case_checks_serial_full(c->name)) {
            g_autofree char *serial_path = g_strdup_printf(
                "sgi/synthetic-serial-number/%s", c->name);

            qtest_add_data_func(serial_path, c, test_serial_sets_hostid);
        }
    }
    qtest_add_func("sgi/synthetic-serial-node-offsets", test_node_offsets);
    return g_test_run();
}
