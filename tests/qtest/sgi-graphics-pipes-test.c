/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI graphics pipes against the machine catalogue (docs/system/mips/sgi/sn.rst,
 * Graphics pipes): one -device per pipe, product= and the product's
 * settings, each machine's default pipe, -vga none, and every refusal the
 * catalogue's records give a reason for.
 *
 * The catalogue's own records drive the default and offer cases, so a
 * record that changes is tested as it lands; the record cases pin what the
 * first implementation lists, word for word where a launcher shows it.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-compositions.h"
#include "sgi-configurations.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qjson.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"
#include "sgi-test.h"

#define OCTANE2_CPU "R12000,r12000-prid=0xe24,r12000-fpu-id=0x7654," \
    "reset-mode=0x1aa683"

/* The IP53 PIC fabric's Crossbow link registers for widget w. */
#define IP53_XBOW_LINK_STATUS(w) (0x100 + ((w) - 8) * 0x40 + 0x10 + 4)
#define IP53_XBOW_LINK_AUX(w) (0x100 + ((w) - 8) * 0x40 + 0x38 + 4)
#define IP53_XBOW_LINK_ALIVE (1u << 31)
#define IP53_XBOW_AUX_PRESENT (1u << 5)

static char *octane_flash;
static char *sn1_prom;
static char *ip53_data;
static char *ip53_clock;
static QList *configurations;
static GHashTable *offered_slots;
static GHashTable *offered_products;
static GHashTable *offered_settings;

static void offered_mark(GHashTable **table, const char *key)
{
    if (!*table) {
        *table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    }
    g_hash_table_add(*table, g_strdup(key));
}

static bool offered_seen(GHashTable *table, const char *key)
{
    return table && g_hash_table_contains(table, key);
}

static void mark_offered_pipe(const char *name, const char *slot,
                              const char *device, const char *product)
{
    g_autofree char *skey = g_strdup_printf("%s/%s", name, slot);
    g_autofree char *pkey = g_strdup_printf("%s/%s", device, product);

    offered_mark(&offered_slots, skey);
    offered_mark(&offered_products, pkey);
}

/* How to launch each machine that has a graphics record. */
typedef struct Launch {
    const char *name;
    const char *machine;
    const char *extra;
    enum { NO_BIOS, OCTANE_FLASH, SN1_PROM } bios;
    /* Where its default pipe sits, or NULL for a machine with none. */
    const char *default_path;
    /* Whether it needs the IP53 IO9's DS1742 storage. */
    bool ip53_io9;
} Launch;

static const Launch launches[] = {
    { "origin200", "origin200", "", NO_BIOS, NULL },
    { "origin200-dual", "origin200,nodes=2",
      "-smp 4 -m 128M", NO_BIOS, NULL },
    { "origin200-gigachannel", ORIGIN200_GIGACHANNEL,
      "", NO_BIOS, NULL },
    { "origin200-gigachannel-loopback",
      ORIGIN200_GIGACHANNEL_LOOPBACK, "", NO_BIOS,
      NULL },
    { "origin2000-deskside", "origin2000-deskside",
      "-smp 8", NO_BIOS, NULL },
    { "origin2000-rack", "origin2000-rack", "-smp 8", NO_BIOS, NULL },
    { "onyx2-deskside", "onyx2-deskside",
      "-smp 4 -m 128M", NO_BIOS, "/machine/module0/io4" },
    { "onyx2-rack", "onyx2-rack", "", NO_BIOS, "/machine/module0/io3" },
    { "octane", "octane", "-m 128M -cpu R10000", OCTANE_FLASH,
      "/machine/module0/widget-11" },
    { "octane2", "octane2", "-m 256M -cpu " OCTANE2_CPU, OCTANE_FLASH,
      "/machine/module0/widget-11" },
    { "fuel", "fuel", "-cpu R14000 -smp 1 -m 512M",
      SN1_PROM, "/machine/module0/graphics-slot" },
    { "onyx350", "onyx350,"
      "nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9",
      "-cpu R16000,reset-mode=0x009caf85"
      " -smp 4 -m 8G", SN1_PROM, NULL, true },
    { "tezro", "tezro,"
      "nvram0=sgi-ds1742-data-io9,"
      "nvram0-clock=sgi-ds1742-clock-io9",
      "-cpu R16000,reset-mode=0x009bad85"
      " -smp 4 -m 4G", SN1_PROM, NULL, true },
    { "onyx3400-ir", "onyx3400",
      "-cpu R12000 -smp 16 " SGI_UNRESERVED_RAM("16384M"), SN1_PROM,
      "/machine/module6/gbrick0-pipe0-pipe" },
};

static const Launch origin300 = {
    "origin300", "origin300", "-cpu R14000 -smp 2", SN1_PROM, NULL,
};

static const Launch origin2000_one_node = {
    "origin2000-rack", "origin2000-rack,nodes=1", "-smp 2 -m 64M", NO_BIOS, NULL,
};

static const Launch onyx350_ip59 = {
    "onyx350-ip59", "onyx350,processor=r16000-1000mhz-16mb,"
    "nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9",
    "-cpu R16000,reset-mode=0x00edb385 -smp 4 -m 8G", SN1_PROM, NULL, true,
};

static const Launch tezro_ip59 = {
    "tezro-ip59", "tezro,processor=r16000-1000mhz-16mb,"
    "nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9",
    "-cpu R16000,reset-mode=0x00edb385 -smp 4 -m 4G", SN1_PROM, NULL, true,
};

static const Launch tezro_one_processor = {
    "tezro-one-processor", "tezro,"
    "nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9",
    "-cpu R16000,reset-mode=0x009bad85 -smp 1 -m 4G", SN1_PROM, NULL, true,
};

static const Launch *launch_for(const char *name)
{
    for (size_t i = 0; i < G_N_ELEMENTS(launches); i++) {
        if (g_str_equal(launches[i].name, name)) {
            return &launches[i];
        }
    }
    g_error("no launch listed for %s", name);
}

static const char *bios_path(const Launch *l)
{
    return l->bios == OCTANE_FLASH ? octane_flash :
           l->bios == SN1_PROM ? sn1_prom : NULL;
}

/* The IP53 IO9's DS1742 data and clock drives, for @l if it needs them. */
static char *ip53_storage(const Launch *l)
{
    return l->ip53_io9 ?
        g_strdup_printf("-drive if=none,id=sgi-ds1742-data-io9,file=%s,"
                        "format=raw -drive if=none,id=sgi-ds1742-clock-io9,"
                        "file=%s,format=raw", ip53_data, ip53_clock) :
        g_strdup("");
}

/* Start @l's machine with @more on its command line. */
static QTestState *start(const Launch *l, const char *more)
{
    const char *bios = bios_path(l);
    g_autofree char *quoted = bios ? g_shell_quote(bios) : NULL;
    g_autofree char *storage = ip53_storage(l);

    return qtest_initf("-M %s -display none -S %s %s%s %s %s", l->machine,
                       l->extra, bios ? "-bios " : "", bios ? quoted : "",
                       storage, more);
}

/* The same launch as an argument vector, expecting refusal @message. */
static void assert_refused(const Launch *l, const char *more,
                           const char *message)
{
    const char *bios = bios_path(l);
    g_autofree char *storage = ip53_storage(l);
    g_autofree char *line = g_strdup_printf("%s %s %s", l->extra, storage,
                                            more);
    g_auto(GStrv) words = g_strsplit(line, " ", -1);
    g_autoptr(GPtrArray) args = g_ptr_array_new();

    g_ptr_array_add(args, (gpointer)qtest_qemu_binary(NULL));
    g_ptr_array_add(args, (gpointer)"-M");
    g_ptr_array_add(args, (gpointer)l->machine);
    for (char **word = words; *word; word++) {
        if (**word) {
            g_ptr_array_add(args, *word);
        }
    }
    if (bios) {
        g_ptr_array_add(args, (gpointer)"-bios");
        g_ptr_array_add(args, (gpointer)bios);
    }
    g_ptr_array_add(args, (gpointer)"-accel");
    g_ptr_array_add(args, (gpointer)"qtest");
    g_ptr_array_add(args, (gpointer)"-display");
    g_ptr_array_add(args, (gpointer)"none");
    g_ptr_array_add(args, (gpointer)"-S");
    g_ptr_array_add(args, (gpointer)"-qmp");
    g_ptr_array_add(args, (gpointer)"stdio");
    g_ptr_array_add(args, NULL);
    assert_launch_rejected((const char *const *)args->pdata, message);
}

static QDict *find(QList *list, const char *key, const char *value)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(list, e) {
        QDict *d = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(d, key), value)) {
            return d;
        }
    }
    return NULL;
}

/* What check-sgi-machine answers for the machine launch @name starts. */
static QDict *machine_record(const char *name)
{
    /* The launches that are not their machine's default configuration. */
    static const struct {
        const char *launch, *machine, *processor;
        int smp;
    } others[] = {
        { "origin200-dual", "origin200", NULL, 4 },
        { "onyx3400-ir", "onyx3400" },
        { "onyx350-ip59", "onyx350", "r16000-1000mhz-16mb" },
        { "tezro-ip59", "tezro", "r16000-1000mhz-16mb" },
        { "tezro-one-processor", "tezro", NULL, 1 },
    };
    const char *machine = name, *processor = NULL;
    const QListEntry *e;
    int smp = 0;

    for (size_t i = 0; i < G_N_ELEMENTS(others); i++) {
        if (g_str_equal(others[i].launch, name)) {
            machine = others[i].machine;
            processor = others[i].processor;
            smp = others[i].smp;
        }
    }
    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(c, "name"), machine) &&
            (!smp || qdict_get_int(c, "smp") == smp) &&
            (!processor || g_str_equal(qdict_get_str(qdict_get_qdict(
                               c, "processor"), "id"), processor))) {
            return qdict_get_qdict(c, "configuration");
        }
    }
    g_assert_not_reached();
}

static QDict *graphics_record(const char *name)
{
    return qdict_get_qdict(machine_record(name), "graphics");
}

static QDict *slot_record(const char *name, const char *slot)
{
    QDict *s = find(qdict_get_qlist(graphics_record(name), "slots"),
                    "name", slot);

    g_assert_nonnull(s);
    return s;
}

static QDict *product_record(QDict *slot, const char *family,
                             const char *product)
{
    QDict *f = find(qdict_get_qlist(slot, "families"), "family", family);

    return f ? find(qdict_get_qlist(f, "products"), "product", product) :
           NULL;
}

/* The -device that fits the board @slot's requires-board names, or "". */
static char *board_for(const char *name, QDict *slot)
{
    QDict *need = qobject_to(QDict, qdict_get(slot, "requires-board"));
    QDict *board, *product;

    if (!need) {
        return g_strdup("");
    }
    board = find(qdict_get_qlist(machine_record(name), "board-slots"),
                 "name", qdict_get_str(need, "slot"));
    g_assert_nonnull(board);
    product = find(qdict_get_qlist(board, "products"), "product",
                   qdict_get_str(need, "product"));
    g_assert_nonnull(product);
    return g_strdup_printf("-device %s,slot=%s,id=%s ",
                           qdict_get_str(product, "device"),
                           qdict_get_str(need, "slot"),
                           qdict_get_str(need, "slot"));
}

/* "slot=io4" or "bus=pci,addr=5": how -device names @slot. */
static char *placement(QDict *slot)
{
    GString *text = g_string_new(NULL);
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "placement"), e) {
        QDict *p = qobject_to(QDict, qlist_entry_obj(e));

        g_string_append_printf(text, "%s%s=%s", text->len ? "," : "",
                               qdict_get_str(p, "name"),
                               qdict_get_str(p, "value"));
    }
    return g_string_free(text, false);
}

/* The refusal reason @slot gives for @product of @family, or NULL. */
static const char *refusal_reason(QDict *slot, const char *family,
                                  const char *product, const char *setting,
                                  const char *value)
{
    QList *refusals = qdict_get_qlist(slot, "refusals");
    const QListEntry *e;

    if (!refusals) {
        return NULL;
    }
    QLIST_FOREACH_ENTRY(refusals, e) {
        QDict *r = qobject_to(QDict, qlist_entry_obj(e));
        QList *settings = qdict_get_qlist(r, "settings");
        QDict *first = settings ?
            qobject_to(QDict, qlist_peek(settings)) : NULL;

        if (!g_str_equal(qdict_get_str(r, "family"), family) ||
            (qdict_haskey(r, "product") &&
             (!product || !g_str_equal(qdict_get_str(r, "product"),
                                       product))) ||
            !!first != !!setting ||
            (first && (!g_str_equal(qdict_get_str(first, "name"), setting) ||
                       !g_str_equal(qdict_get_str(first, "value"), value)))) {
            continue;
        }
        return qdict_get_str(r, "reason");
    }
    return NULL;
}

/* qom-get @path's @property as text, or NULL when there is none. */
static char *qom_text(QTestState *qts, const char *path, const char *property)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, property);
    QObject *value = qdict_get(response, "return");
    g_autoptr(GString) text = NULL;

    if (!value) {
        return NULL;
    }
    if (qobject_type(value) == QTYPE_QSTRING) {
        return g_strdup(qstring_get_str(qobject_to(QString, value)));
    }
    text = qobject_to_json(value);
    return g_strdup(text->str);
}

static char *qom_type(QTestState *qts, const char *path)
{
    return qom_text(qts, path, "type");
}

/* The pipe at @path is @product of @device with every setting in @pipe. */
static void assert_pipe(QTestState *qts, const char *path,
                        const char *device, QDict *pipe)
{
    g_autofree char *type = qom_type(qts, path);
    g_autofree char *product = qom_text(qts, path, "product");
    const QListEntry *e;

    g_assert_cmpstr(type, ==, device);
    g_assert_cmpstr(product, ==, qdict_get_str(pipe, "product"));
    QLIST_FOREACH_ENTRY(qdict_get_qlist(pipe, "settings"), e) {
        QDict *s = qobject_to(QDict, qlist_entry_obj(e));
        g_autofree char *value = qom_text(qts, path,
                                          qdict_get_str(s, "name"));

        g_assert_cmpstr(value, ==, qdict_get_str(s, "value"));
    }
}

/*
 * Where the pipe -device id=pipe created sits: a PCI card under the
 * peripherals, an XIO board under the module its slot is in.
 */
static char *pipe_path(QTestState *qts, const char *device)
{
    if (g_str_equal(device, "psitech-rad4")) {
        return g_strdup("/machine/peripheral/pipe");
    }
    for (unsigned module = 0; module < 8; module++) {
        g_autofree char *path = g_strdup_printf("/machine/module%u/pipe",
                                                module);
        g_autofree char *type = qom_type(qts, path);

        if (type) {
            g_assert_cmpstr(type, ==, device);
            return g_steal_pointer(&path);
        }
    }
    g_error("no %s pipe in any module", device);
}

static const char *device_for(const char *family)
{
    return g_str_equal(family, "mgras") ? "sgi-mgras" :
           g_str_equal(family, "odyssey") ? "sgi-odyssey" :
           g_str_equal(family, "kona") ? "sgi-kona" : "psitech-rad4";
}

/*
 * What the first implementation lists: which machines a launcher offers
 * without graphics and why not the rest, each default, the refusals a
 * launcher shows, and nothing QEMU does not build.
 */
static void test_catalogue_records(void)
{
    static const struct {
        const char *name;
        bool headless;
        const char *reason;
    } headless[] = {
        { "origin200", true, NULL },
        { "origin200-dual", true, NULL },
        { "origin200-gigachannel", true, NULL },
        { "origin200-gigachannel-loopback", true, NULL },
        { "origin2000-deskside", true, NULL },
        { "origin2000-rack", true, NULL },
        { "octane", true, NULL },
        { "octane2", true, NULL },
        { "onyx2-deskside", false,
          "SGI sold no Onyx2 without an InfiniteReality pipe, and an Onyx2 "
          "with no pipe is an Origin 2000, so use origin2000-deskside or "
          "origin2000-rack" },
        { "onyx2-rack", false,
          "SGI sold no Onyx2 without an InfiniteReality pipe, and an Onyx2 "
          "with no pipe is an Origin 2000, so use origin2000-deskside or "
          "origin2000-rack" },
        { "onyx350", true, NULL },
        { "tezro", true, NULL },
        { "fuel", false,
          "every Fuel has its VPro graphics slot at widget 13" },
    };
    static const char *const unbuilt[] = {
        "v6", "v8", "ir", "reality", "rad4c-km", "rad1",
    };
    const QListEntry *e;
    QDict *slot, *product;

    for (size_t i = 0; i < G_N_ELEMENTS(headless); i++) {
        QDict *g = graphics_record(headless[i].name);

        g_assert_nonnull(g);
        g_assert_cmpint(qdict_get_int(g, "max-pipes"), ==,
                        g_str_equal(headless[i].name, "onyx2-rack") ?
                        2 : 1);
        g_assert_cmpint(qdict_get_bool(g, "headless"), ==,
                        headless[i].headless);
        if (headless[i].reason) {
            g_assert_cmpstr(qdict_get_str(g, "headless-refused"), ==,
                            headless[i].reason);
        } else {
            g_assert_false(qdict_haskey(g, "headless-refused"));
        }
    }
    g_assert_cmpint(qdict_get_int(graphics_record("onyx3400-ir"),
                                  "max-pipes"), ==, 4);
    /* The Origin 300's XIO connector is a cable port, not a slot. */
    g_assert_null(qdict_get(machine_record("origin300"), "graphics"));

    /* Nothing QEMU does not build appears, offered or refused. */
    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));
        QDict *g = qdict_get_qdict(qdict_get_qdict(c, "configuration"),
                                   "graphics");
        g_autoptr(GString) text = NULL;

        if (!g) {
            continue;
        }
        text = qobject_to_json(QOBJECT(g));
        for (size_t i = 0; i < G_N_ELEMENTS(unbuilt); i++) {
            g_autofree char *quoted = g_strdup_printf("\"%s\"", unbuilt[i]);

            g_assert_null(strstr(text->str, quoted));
        }
        /* The GVO is only a display board's identity, never a product. */
        g_assert_null(strstr(text->str, "\"gvo\""));
        g_assert_null(strstr(text->str, "\"changeable\": true"));
    }

    /* The deskside's default is the real Onyx2 deskside capture's pipe. */
    slot = slot_record("onyx2-deskside", "io4");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(slot, "default"),
                                  "product"), ==, "ir2");
    product = product_record(slot, "kona", "ir2");
    g_assert_cmpstr(qdict_get_str(product, "assembly"), ==, "030-1129-002");
    g_assert_nonnull(product_record(slot, "kona", "ir2e"));
    g_assert_null(product_record(slot, "kona", "ir3"));
    g_assert_cmpstr(refusal_reason(slot, "kona", NULL, "rm-count", "4"), ==,
                    "a pipe with no Ktown is an Onyx2 deskside pipe, which "
                    "holds at most two raster managers");
    g_assert_cmpstr(refusal_reason(slot, "kona", "ir3", NULL, NULL), ==,
                    "no manual or capture places an InfiniteReality3 in an "
                    "Onyx2 deskside");

    /*
     * The rack's default is the real Onyx2 rack capture's pipe with a
     * plain DG5-2 in place of its DG5-2 with GVO.
     */
    slot = slot_record("onyx2-rack", "io3");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(slot, "default"),
                                  "product"), ==, "ir3");
    g_assert_null(product_record(slot, "kona", "ir2"));
    g_assert_nonnull(refusal_reason(slot, "kona", "ir2", NULL, NULL));
    {
        QDict *ir3 = product_record(slot, "kona", "ir3");
        QDict *display = find(qdict_get_qlist(ir3, "settings"), "name",
                              "display");
        QList *values = qdict_get_qlist(display, "values");

        g_assert_cmpstr(qdict_get_str(display, "default"), ==, "dg5-2");
        g_assert_cmpstr(qdict_get_str(find(values, "value", "dg5-2"),
                                      "evidence"), ==,
                        "030-1055-001");
        g_assert_nonnull(find(values, "value", "dg5-8"));
        g_assert_cmpstr(qdict_get_str(find(values, "value", "dg5-2-gvo"),
                                      "evidence"), ==, "030-1242-001");
        g_assert_cmpint(qlist_size(values), ==, 3);
    }

    slot = slot_record("octane", "widget-11");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(slot, "default"),
                                  "product"), ==, "si");
    g_assert_cmpstr(refusal_reason(slot, "odyssey", NULL, NULL, NULL), ==,
                    "VPro V12 needs Crossbow 1.4, the ER power supply "
                    "060-0035-00x and PROM 4.5 (007-4210-003), and this "
                    "Octane presents Crossbow revision code 4 and the SR "
                    "supply");
    slot = slot_record("octane2", "widget-11");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(slot, "default"),
                                  "product"), ==, "v12");
    g_assert_nonnull(product_record(slot, "mgras", "si"));
    g_assert_null(product_record(slot_record("octane2", "widget-9"),
                                 "odyssey", "v12"));
    g_assert_null(product_record(slot, "odyssey", "v10"));
    g_assert_cmpstr(refusal_reason(slot, "odyssey", "v10", NULL, NULL), ==,
                    "no Octane2 V10 inventory has been reviewed for the "
                    "catalogue");

    /*
     * Only the Fuel offers the V10, next to its default V12. Every other
     * VPro slot refuses it with its reason, and no slot offers a V6 or V8.
     */
    slot = slot_record("fuel", "widget-13");
    product = product_record(slot, "odyssey", "v10");
    g_assert_nonnull(product);
    g_assert_cmpstr(qdict_get_str(product, "fidelity"), ==, "implemented");
    g_assert_cmpstr(qdict_get_str(product, "pairing"), ==, "established");
    g_assert_nonnull(product_record(slot, "odyssey", "v12"));
    g_assert_null(product_record(slot, "odyssey", "v6"));
    g_assert_null(product_record(slot, "odyssey", "v8"));
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(slot, "default"),
                                  "product"), ==, "v12");
    for (size_t i = 0; i < 2; i++) {
        static const char *const tezro[] = { "tezro", "tezro-ip59" };

        slot = slot_record(tezro[i], "widget-12");
        g_assert_null(product_record(slot, "odyssey", "v10"));
        g_assert_cmpstr(refusal_reason(slot, "odyssey", "v10", NULL, NULL),
                        ==, "the Tezro specification lists the V12; the one "
                        "Tezro V10 capture is a Fuel board its owner fitted "
                        "as a stopgap");
    }
    slot = slot_record("tezro-one-processor", "widget-12");
    g_assert_null(product_record(slot, "odyssey", "v10"));
    g_assert_cmpstr(refusal_reason(slot, "odyssey", "v10", NULL, NULL), ==,
                    "no capture shows a one-processor Tezro");
    slot = slot_record("onyx3000", "vbrick-v12");
    g_assert_null(product_record(slot, "odyssey", "v10"));
    g_assert_cmpstr(refusal_reason(slot, "odyssey", "v10", NULL, NULL), ==,
                    "the Onyx 3000 guide describes the V-brick with V12 "
                    "boards");
    g_assert_nonnull(refusal_reason(slot_record("onyx350", "widget-12"),
                                    "odyssey", "v10", NULL, NULL));
    g_assert_nonnull(refusal_reason(slot_record("onyx350-ip59", "widget-12"),
                                    "odyssey", "v10", NULL, NULL));

    slot = slot_record("origin2000-rack", "io3");
    g_assert_cmpstr(refusal_reason(slot, "kona", NULL, NULL, NULL), ==,
                    "an Origin 2000 with an InfiniteReality pipe is an "
                    "Onyx2, so use onyx2-rack");
    slot = slot_record("origin200-gigachannel", "io6");
    g_assert_cmpstr(refusal_reason(slot, "kona", NULL, NULL, NULL), ==,
                    "SGI did not offer InfiniteReality on the Origin 200, "
                    "and the known GIGAchannel pipe is an owner conversion "
                    "the model does not build");
    g_assert_cmpstr(qdict_get_str(product_record(
        slot_record("origin200", "pci-5"), "psitech", "rad4"), "fidelity"),
        ==, "validated");
    {
        g_autofree char *where = placement(slot_record("origin200-dual",
                                                       "pci-6"));

        g_assert_cmpstr(where, ==, "bus=pci,addr=6");
    }
    /* The Origin 2000's PCI carrier: both are the guide's pairings. */
    {
        QDict *carrier = slot_record("origin2000-rack", "io2-pci-1");
        QDict *need = qdict_get_qdict(carrier, "requires-board");
        g_autofree char *where = placement(carrier);

        g_assert_cmpstr(where, ==, "bus=io2.0,addr=1");
        g_assert_cmpstr(qdict_get_str(need, "product"), ==, "pci-carrier");
        g_assert_cmpstr(qdict_get_str(need, "slot"), ==, "io2");
        g_assert_false(qdict_haskey(slot_record("origin2000-rack", "io3"),
                                    "requires-board"));
        g_assert_false(qdict_haskey(slot_record("origin200", "pci-5"),
                                    "requires-board"));
        g_assert_cmpstr(qdict_get_str(product_record(
            slot_record("origin2000-rack", "io2-pci-1"), "psitech",
            "rad4-km"), "pairing"), ==, "established");
        g_assert_cmpstr(qdict_get_str(product_record(
            slot_record("origin2000-deskside", "io2-pci-2"), "psitech",
            "rad4"), "pairing"), ==, "established");
    }
}

/*
 * A machine that ships with graphics fits its catalogue default, with the
 * product and every setting the record gives; a server machine fits none.
 */
static void test_default(const void *data)
{
    const Launch *l = data;
    QDict *g = graphics_record(l->name);
    QTestState *qts = start(l, "");
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(g, "slots"), e) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(e));
        QDict *pipe = qdict_get_qdict(slot, "default");

        if (pipe) {
            const char *device = device_for(qdict_get_str(pipe, "family"));

            g_assert_nonnull(l->default_path);
            assert_pipe(qts, l->default_path, device, pipe);
            mark_offered_pipe(l->name, qdict_get_str(slot, "name"), device,
                              qdict_get_str(pipe, "product"));
        }
    }
    /* A machine with no default pipe leaves every XIO slot empty. */
    QLIST_FOREACH_ENTRY(qdict_get_qlist(g, "slots"), e) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(e));
        g_autofree char *path = g_strdup_printf("/machine/module0/%s",
                                                qdict_get_str(slot, "name"));
        g_autofree char *type = NULL;

        if (l->default_path ||
            !g_str_has_prefix(qdict_get_str(slot, "name"), "io")) {
            continue;
        }
        type = qom_type(qts, path);
        g_assert_null(type);
    }
    qtest_quit(qts);
}

/*
 * -vga none skips the default on every machine, whatever the catalogue's
 * headless flag tells a launcher; -nographic does not.
 */
static void test_vga_none(void)
{
    static const char *const names[] = {
        "octane", "octane2", "origin2000-rack", "origin200",
        "onyx2-deskside", "onyx2-rack", "fuel",
    };

    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        const Launch *l = launch_for(names[i]);
        QTestState *qts = start(l, "-vga none");
        g_autofree char *type = qom_type(qts, l->default_path ?
                                         l->default_path :
                                         "/machine/module0/widget-11");

        g_assert_null(type);
        qtest_quit(qts);
    }
    /* -nodefaults drops the default too. */
    {
        QTestState *qts = start(launch_for("octane2"), "-nodefaults");
        g_autofree char *type = qom_type(qts, "/machine/module0/widget-11");

        g_assert_null(type);
        qtest_quit(qts);
    }
    /* -nographic keeps the default pipe: it changes consoles, not -vga. */
    {
        QTestState *qts = start(launch_for("octane2"), "-nographic");
        g_autofree char *type = qom_type(qts, "/machine/module0/widget-11");

        g_assert_cmpstr(type, ==, "sgi-odyssey");
        qtest_quit(qts);
    }
    /* A pipe -device beside -vga none is still a pipe. */
    {
        QTestState *qts = start(launch_for("onyx2-rack"),
                                "-vga none -device sgi-kona,slot=io3");
        g_autofree char *type = qom_type(qts, "/machine/module0/io3");

        g_assert_cmpstr(type, ==, "sgi-kona");
        qtest_quit(qts);
    }
}

/* Every other -vga value is refused on every SGI machine. */
static void test_vga_other_refused(void)
{
    static const char *const names[] = {
        "octane", "onyx2-deskside", "origin200", "fuel",
    };

    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        assert_refused(launch_for(names[i]), "-vga std",
                       "-vga std is not a display an SGI machine takes; use "
                       "-vga none for no graphics, or a graphics -device "
                       "such as sgi-mgras");
    }
}

/* Each refusal carries what the design's table says it does. */
static void test_refusals(void)
{
    /* No slot given: the machine's graphics slots. */
    assert_refused(launch_for("octane"), "-device sgi-mgras",
                   "sgi-mgras needs slot= naming one of the graphics slots "
                   "of topology 'octane': widget-11 (slot=widget-11), "
                   "widget-9 (slot=widget-9), widget-10 (slot=widget-10), "
                   "widget-12 (slot=widget-12)");
    assert_refused(launch_for("origin200"), "-device psitech-rad4,bus=pci",
                   "psitech-rad4 needs bus= and addr= naming one of the "
                   "graphics slots of topology 'origin200': pci-5 "
                   "(bus=pci,addr=5), pci-6 (bus=pci,addr=6), pci-7 "
                   "(bus=pci,addr=7)");
    /* The carrier's slots exist only with the carrier fitted. */
    assert_refused(launch_for("origin2000-rack"),
                   "-device psitech-rad4,bus=io2.0,addr=0",
                   "Bus 'io2.0' not found");
    /* A carrier anywhere but IO2 is not a graphics slot. */
    assert_refused(launch_for("origin2000-rack"),
                   "-device sgi-pci-carrier,slot=io3,id=io3 "
                   "-device psitech-rad4,bus=io3.0,addr=0",
                   "topology 'origin2000-rack' has no graphics slot at "
                   "bus=io3.0,addr=0");
    /* A slot the record does not list. */
    assert_refused(launch_for("origin200"),
                   "-device psitech-rad4,bus=pci,addr=3",
                   "topology 'origin200' has no graphics slot at "
                   "bus=pci,addr=3; its graphics slots are pci-5 "
                   "(bus=pci,addr=5)");
    assert_refused(launch_for("origin200-gigachannel"),
                   "-device sgi-mgras,slot=io3",
                   "topology 'origin200' has no graphics slot io3; its "
                   "graphics slots are io6 (slot=io6)");
    /* A family the slot does not take, with the record's reason. */
    assert_refused(launch_for("origin2000-rack"),
                   "-device sgi-kona,slot=io3",
                   "graphics slot io3 of topology 'origin2000-rack' takes "
                   "sgi-mgras, not sgi-kona: an Origin 2000 with an "
                   "InfiniteReality pipe is an Onyx2, so use onyx2-rack");
    /*
     * ... including at a slot whose refusals name a setting the requested
     * family does not have.
     */
    assert_refused(launch_for("onyx2-deskside"),
                   "-device sgi-mgras,slot=io4",
                   "graphics slot io4 of topology 'onyx2-deskside' takes "
                   "sgi-kona, not sgi-mgras");
    assert_refused(launch_for("onyx2-deskside"),
                   "-device sgi-odyssey,slot=io4",
                   "graphics slot io4 of topology 'onyx2-deskside' takes "
                   "sgi-kona, not sgi-odyssey");
    assert_refused(launch_for("origin200-gigachannel"),
                   "-device sgi-kona,slot=io6",
                   "takes sgi-mgras, not sgi-kona: SGI did not offer "
                   "InfiniteReality on the Origin 200, and the known "
                   "GIGAchannel pipe is an owner conversion the model does "
                   "not build");
    /* A product the slot does not offer, with the record's reason. */
    assert_refused(launch_for("onyx2-deskside"),
                   "-device sgi-kona,slot=io4,product=ir3",
                   "graphics slot io4 of topology 'onyx2-deskside' does not "
                   "offer sgi-kona product=ir3; it offers ir2 and ir2e: no "
                   "manual or capture places an InfiniteReality3 in an Onyx2 "
                   "deskside");
    assert_refused(launch_for("onyx2-rack"),
                   "-device sgi-kona,slot=io3,product=ir2",
                   "does not offer sgi-kona product=ir2; it offers ir2e and "
                   "ir3: no manual or capture places a GE14 InfiniteReality2 "
                   "in an Onyx2 rack");
    /* Unmodelled hardware is refused as not offered, with no reason. */
    assert_refused(launch_for("onyx2-rack"),
                   "-device sgi-kona,slot=io3,product=ir4",
                   "does not offer sgi-kona product=ir4; it offers ir2e and "
                   "ir3");
    assert_refused(launch_for("octane2"),
                   "-device sgi-odyssey,slot=widget-11,product=v8",
                   "does not offer sgi-odyssey product=v8; it offers v12");
    assert_refused(launch_for("fuel"),
                   "-device sgi-odyssey,slot=widget-13,product=v8",
                   "graphics slot widget-13 of topology 'fuel' does not "
                   "offer sgi-odyssey product=v8; it offers v10 and v12");
    assert_refused(launch_for("tezro"),
                   "-device sgi-odyssey,slot=widget-12,product=v6",
                   "graphics slot widget-12 of topology 'tezro' does "
                   "not offer sgi-odyssey product=v6; it offers v12");
    assert_refused(launch_for("tezro"),
                   "-device sgi-odyssey,slot=widget-12,product=v10",
                   "does not offer sgi-odyssey product=v10; it offers v12: "
                   "the Tezro specification lists the V12; the one Tezro V10 "
                   "capture is a Fuel board its owner fitted as a stopgap");
    assert_refused(&tezro_ip59,
                   "-device sgi-odyssey,slot=widget-12,product=v10",
                   "does not offer sgi-odyssey product=v10; it offers v12: "
                   "the Tezro specification lists the V12; the one Tezro V10 "
                   "capture is a Fuel board its owner fitted as a stopgap");
    assert_refused(&tezro_one_processor,
                   "-device sgi-odyssey,slot=widget-12,product=v10",
                   "does not offer sgi-odyssey product=v10; it offers v12: "
                   "no capture shows a one-processor Tezro");
    assert_refused(launch_for("octane2"),
                   "-device sgi-odyssey,slot=widget-11,product=v10",
                   "does not offer sgi-odyssey product=v10; it offers v12: "
                   "no Octane2 V10 inventory has been reviewed for the "
                   "catalogue");
    assert_refused(launch_for("onyx2-rack"),
                   "-device sgi-kona,slot=io3,display=dg5-2-dplex",
                   "does not offer sgi-kona product=ir3 with "
                   "display=dg5-2-dplex; it offers dg5-2, dg5-8 and "
                   "dg5-2-gvo");
    /* A setting value the slot does not offer, with the record's reason. */
    assert_refused(launch_for("onyx2-deskside"),
                   "-device sgi-kona,slot=io4,product=ir2,rm-count=4",
                   "does not offer sgi-kona product=ir2 with rm-count=4; it "
                   "offers 1 and 2: a pipe with no Ktown is an Onyx2 "
                   "deskside pipe, which holds at most two raster managers");
    assert_refused(launch_for("onyx2-deskside"),
                   "-device sgi-kona,slot=io4,product=ir2e,geometry=ge14-4",
                   "does not offer sgi-kona product=ir2e with "
                   "geometry=ge14-4; it offers ge16-4");
    /* More pipes than the machine builds. */
    assert_refused(launch_for("octane"),
                   "-device sgi-mgras,slot=widget-9 "
                   "-device sgi-mgras,slot=widget-10",
                   "topology 'octane' builds at most 1 graphics pipe, and "
                   "widget-9 already holds one");
    /* A slot this machine's node boards do not fit. */
    assert_refused(&origin2000_one_node, "-device sgi-mgras,slot=io7",
                   "topology 'origin2000-rack' has no graphics slot io7");
    /* A machine with no graphics record. */
    assert_refused(&origin300, "-device sgi-odyssey,slot=widget-11",
                   "topology 'origin300' has no graphics slots, so it takes "
                   "no sgi-odyssey");
}

/*
 * Every product each slot offers is built there, and every value each
 * setting offers: across tests that run in the same invocation, one launch
 * per slot, per (device, product), and per further non-default setting value.
 */
static void test_offered(const void *data)
{
    const Launch *l = data;
    QDict *g = graphics_record(l->name);
    const QListEntry *s, *f, *p, *v;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(g, "slots"), s) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(s));
        const char *slot_name = qdict_get_str(slot, "name");
        g_autofree char *skey = g_strdup_printf("%s/%s", l->name,
                                                slot_name);
        g_autofree char *where = placement(slot);
        bool slot_tried = offered_seen(offered_slots, skey);

        QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "families"), f) {
            QDict *family = qobject_to(QDict, qlist_entry_obj(f));
            const char *device = qdict_get_str(family, "device");

            QLIST_FOREACH_ENTRY(qdict_get_qlist(family, "products"), p) {
                QDict *product = qobject_to(QDict, qlist_entry_obj(p));
                const char *name = qdict_get_str(product, "product");
                g_autofree char *pkey = g_strdup_printf("%s/%s", device, name);
                bool need_prod = !slot_tried ||
                                 !offered_seen(offered_products, pkey);
                bool need_setting = false;
                QTestState *qts;
                g_autofree char *base = NULL;
                g_autofree char *carrier = NULL;

                QLIST_FOREACH_ENTRY(qdict_get_qlist(product, "settings"), v) {
                    QDict *setting = qobject_to(QDict, qlist_entry_obj(v));
                    const char *sname = qdict_get_str(setting, "name");
                    const char *def = qdict_get_str(setting, "default");
                    const QListEntry *value;

                    QLIST_FOREACH_ENTRY(qdict_get_qlist(setting, "values"),
                                        value) {
                        QDict *one = qobject_to(QDict,
                                                qlist_entry_obj(value));
                        const char *vstr = qdict_get_str(one, "value");
                        g_autofree char *vkey =
                            g_strdup_printf("%s/%s=%s", pkey, sname, vstr);

                        if (!g_str_equal(vstr, def) &&
                            !offered_seen(offered_settings, vkey)) {
                            need_setting = true;
                            break;
                        }
                    }
                    if (need_setting) {
                        break;
                    }
                }
                if (!need_prod && !need_setting) {
                    continue;
                }
                carrier = board_for(l->name, slot);
                base = g_strdup_printf("%s-device %s,id=pipe,%s,product=%s",
                                       carrier, device, where, name);
                if (need_prod) {
                    qts = start(l, base);
                    {
                        g_autofree char *path = pipe_path(qts, device);
                        g_autofree char *given = qom_text(qts, path, "product");

                        g_assert_cmpstr(given, ==, name);
                    }
                    qtest_quit(qts);
                    slot_tried = true;
                    mark_offered_pipe(l->name, slot_name, device, name);
                }
                QLIST_FOREACH_ENTRY(qdict_get_qlist(product, "settings"), v) {
                    QDict *setting = qobject_to(QDict, qlist_entry_obj(v));
                    const char *sname = qdict_get_str(setting, "name");
                    const char *def = qdict_get_str(setting, "default");
                    const QListEntry *value;

                    QLIST_FOREACH_ENTRY(qdict_get_qlist(setting, "values"),
                                        value) {
                        QDict *one = qobject_to(QDict,
                                                qlist_entry_obj(value));
                        const char *vstr = qdict_get_str(one, "value");
                        g_autofree char *vkey =
                            g_strdup_printf("%s/%s=%s", pkey, sname, vstr);
                        g_autofree char *line = NULL;

                        if (g_str_equal(vstr, def) ||
                            offered_seen(offered_settings, vkey)) {
                            continue;
                        }
                        offered_mark(&offered_settings, vkey);
                        line = g_strdup_printf("%s,%s=%s", base, sname, vstr);
                        qts = start(l, line);
                        qtest_quit(qts);
                    }
                }
            }
        }
    }
}

static char *temporary(const char *name, gsize size, uint8_t fill)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc(size);
    char *path = NULL;
    int fd = g_file_open_tmp(name, &path, &error);

    g_assert_no_error(error);
    memset(image, fill, size);
    g_assert_cmpint(write(fd, image, size), ==, (ssize_t)size);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

/*
 * The quad Tezro and the Onyx 350 take an optional V12 in graphics slot
 * widget-12 on the IP53 PIC fabric and fit none by default: the port then
 * reports no widget. A V12 -device there answers its identity at widget
 * 12, shows present and alive on the PXBOW port across a reset, and
 * raises its interrupt through the node's Bedrock PI.
 */
static void test_ip53_v12(void)
{
    static const char *const names[] = {
        "onyx350", "tezro",
    };
    const uint64_t vpro = SPACE_IO + UINT64_C(12) * UINT64_C(0x1000000);
    const uint64_t bedrock = SPACE_IO + UINT64_C(0x01800000);
    const uint64_t bit = UINT64_C(1) << 5;

    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        const Launch *l = launch_for(names[i]);
        /* The host's crossbar widget: 11 on the Onyx 350, 10 on a Tezro. */
        const uint32_t host = i ? 10u : 11u;
        QTestState *qts = start(l, "");
        g_autofree char *type = qom_type(qts, "/machine/module0/widget-12");
        g_autofree char *product = NULL;
        g_autofree char *keyboard = qom_type(qts,
                                             "/machine/io9-io9-d1-f0/kbc/kbd");

        g_assert_null(type);
        /* The IO9 keyboard is there with or without a pipe. */
        g_assert_cmpstr(keyboard, ==, "ps2-kbd");
        g_assert_cmphex(qtest_readl(qts, vpro + 0x0004), !=,
                        UINT32_C(0xac013047));
        g_assert_cmphex(qtest_readl(qts, SPACE_IO + IP53_XBOW_LINK_AUX(12)) &
                        IP53_XBOW_AUX_PRESENT, ==, 0);
        g_assert_cmphex(qtest_readl(qts,
                                    SPACE_IO + IP53_XBOW_LINK_STATUS(12)) &
                        IP53_XBOW_LINK_ALIVE, ==, 0);
        qtest_quit(qts);

        qts = start(l, "-device sgi-odyssey,slot=widget-12,product=v12");
        product = qom_text(qts, "/machine/module0/widget-12", "product");
        g_assert_cmpstr(product, ==, "v12");
        g_assert_cmphex(qtest_readl(qts, vpro + 0x0004), ==,
                        UINT32_C(0xac013047));
        g_assert_cmphex(qtest_readl(qts, vpro + 0x0024) & 0xf, ==, 12);
        for (int reset = 0; reset < 2; reset++) {
            if (reset) {
                qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
            }
            g_assert_cmphex(qtest_readl(qts,
                                        SPACE_IO + IP53_XBOW_LINK_AUX(12)) &
                            IP53_XBOW_AUX_PRESENT, ==, IP53_XBOW_AUX_PRESENT);
            g_assert_cmphex(qtest_readl(qts,
                                        SPACE_IO + IP53_XBOW_LINK_STATUS(12)) &
                            IP53_XBOW_LINK_ALIVE, ==, IP53_XBOW_LINK_ALIVE);
        }
        /* The flag source raises through the routed destination, vector 5. */
        qtest_writel(qts, vpro + 0x1044,
                     (host << 25) |
                     (uint32_t)(((UINT64_C(1) << 47) |
                                 UINT64_C(0x01800000) | 0x90) >> 32));
        qtest_writel(qts, vpro + 0x104c,
                     (uint32_t)((UINT64_C(1) << 47) |
                                UINT64_C(0x01800000) | 0x90));
        qtest_writel(qts, vpro + 0x1054, 5);
        g_assert_cmphex(qtest_readq(qts, bedrock + 0x98) & bit, ==, 0);
        qtest_writel(qts, vpro + 0x1034, 0x200);
        g_assert_cmphex(qtest_readq(qts, bedrock + 0x98) & bit, ==, bit);
        qtest_writel(qts, vpro + 0x101c, 0x200);
        g_assert_cmphex(qtest_readq(qts, bedrock + 0x98) & bit, ==, 0);
        qtest_quit(qts);
        mark_offered_pipe(names[i], "widget-12", "sgi-odyssey", "v12");
    }
}

/*
 * The Onyx 3400's four G-brick pipes, each on its own N-brick or I-brick
 * chip's free Crosstown2 port (widget 0xb) behind the C-brick cabled to
 * that chip's port A. Processors 4k to 4k+3 sit on C-brick k.
 */
static const char *const gbrick_slots[] = {
    "gbrick0-pipe0-pipe", "gbrick0-pipe1-pipe",
    "gbrick1-pipe0-pipe", "gbrick1-pipe1-pipe",
};

#define GBRICK_PIPE_WIDGET(off) (SPACE_IO + (UINT64_C(0xb) << 24) + (off))
#define GBRICK_PIPE_ID      0x04
#define GBRICK_PIPE_CONTROL 0x24

static uint32_t cpu_readl(QTestState *qts, unsigned cpu, uint64_t addr)
{
    uint8_t bytes[4];

    g_assert_true(qtest_memread_cpu(qts, cpu, addr, bytes, sizeof(bytes)));
    return ldl_be_p(bytes);
}

static void cpu_writel(QTestState *qts, unsigned cpu, uint64_t addr,
                       uint32_t value)
{
    uint8_t bytes[4];

    stl_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, cpu, addr, bytes, sizeof(bytes)));
}

/* Capture @device's console @head, failing the test if it has none. */
static void assert_console(QTestState *qts, const char *device, int head)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sgi-pipes-dump-XXXXXX", &error);
    g_autofree char *path = NULL;

    g_assert_no_error(error);
    path = g_build_filename(dir, "dump.ppm", NULL);
    qtest_qmp_assert_success(qts,
        "{'execute':'screendump','arguments':{'filename':%s,'device':%s,"
        "'head':%d}}", path, device, head);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    g_unlink(path);
    g_rmdir(dir);
}

/*
 * Four pipes realize together on onyx3400-ir. Each answers the
 * InfiniteReality identity at its chip's free port, and a value each
 * C-brick writes to its own pipe's control register reads back only
 * there, so every pipe is its own widget on its own node. Each has its
 * consoles under its slot's name. A fifth pipe is refused by the limit,
 * and a pipe in a slot already holding one by the slot.
 */
static void test_multi_onyx3400_ir(void)
{
    const Launch *l = launch_for("onyx3400-ir");
    g_autoptr(GString) all = g_string_new(NULL);
    g_autofree char *five = NULL;
    QTestState *qts;

    for (size_t k = 0; k < G_N_ELEMENTS(gbrick_slots); k++) {
        g_string_append_printf(all, " -device sgi-kona,slot=%s",
                               gbrick_slots[k]);
    }
    qts = start(l, all->str);
    for (unsigned k = 0; k < G_N_ELEMENTS(gbrick_slots); k++) {
        g_autofree char *path = g_strdup_printf("/machine/module%u/%s",
                                                6 + k / 2, gbrick_slots[k]);
        g_autofree char *type = qom_type(qts, path);
        uint32_t id = cpu_readl(qts, 4 * k, GBRICK_PIPE_WIDGET(GBRICK_PIPE_ID));

        g_assert_cmpstr(type, ==, "sgi-kona");
        g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc102);
        g_assert_cmphex((id >> 1) & 0x7ff, ==, 0x2aa);
        cpu_writel(qts, 4 * k, GBRICK_PIPE_WIDGET(GBRICK_PIPE_CONTROL),
                   0x100u << k);
        assert_console(qts, gbrick_slots[k], 0);
        mark_offered_pipe("onyx3400-ir", gbrick_slots[k], "sgi-kona", "ir3");
    }
    for (unsigned k = 0; k < G_N_ELEMENTS(gbrick_slots); k++) {
        g_assert_cmphex(cpu_readl(qts, 4 * k,
                                  GBRICK_PIPE_WIDGET(GBRICK_PIPE_CONTROL)),
                        ==, 0x100u << k);
    }
    qtest_quit(qts);

    five = g_strdup_printf("%s -device sgi-kona,slot=gbrick0-pipe0-pipe",
                           all->str);
    assert_refused(l, five,
                   "topology 'onyx3400' builds at most 4 graphics pipes, "
                   "and gbrick0-pipe0-pipe already holds one");
    assert_refused(l, "-device sgi-kona,slot=gbrick0-pipe0-pipe "
                   "-device sgi-kona,slot=gbrick1-pipe0-pipe "
                   "-device sgi-kona,slot=gbrick0-pipe0-pipe",
                   "graphics slot gbrick0-pipe0-pipe already holds a pipe");
}

/*
 * A graphics slot's <slot>-kona-flash store backs the flash of whichever
 * InfiniteReality pipe sits in it: the default pipe, or a -device there
 * with no drive of its own. A -device that names its own drive as well is
 * refused, and so is a store of another size than the 512 KiB flash.
 */
static void test_multi_onyx3400_ir_slot_flash(void)
{
    const Launch *l = launch_for("onyx3400-ir");
    g_autofree char *image = temporary("sgi-pipes-kona-flash-XXXXXX",
                                       0x80000, 0);
    g_autofree char *small = temporary("sgi-pipes-kona-small-XXXXXX",
                                       0x1000, 0);
    g_autofree char *bound = g_strdup_printf(
        "-blockdev driver=file,filename=%s,node-name=pipeflash "
        "-machine gbrick0-pipe0-pipe-kona-flash=pipeflash", image);
    g_autofree char *both = g_strdup_printf(
        "%s -blockdev driver=file,filename=%s,node-name=ownflash "
        "-device sgi-kona,slot=gbrick0-pipe0-pipe,drive=ownflash", bound,
        small);
    g_autofree char *wrong = g_strdup_printf(
        "-blockdev driver=file,filename=%s,node-name=pipeflash "
        "-machine gbrick0-pipe0-pipe-kona-flash=pipeflash", small);
    g_autofree char *device = g_strdup_printf(
        "%s -device sgi-kona,slot=gbrick0-pipe0-pipe", bound);
    const char *path = "/machine/module6/gbrick0-pipe0-pipe";
    char *drive;
    QTestState *qts;

    qts = start(l, bound);
    drive = qom_text(qts, path, "drive");
    g_assert_cmpstr(drive, ==, "pipeflash");
    g_free(drive);
    qtest_quit(qts);
    qts = start(l, device);
    drive = qom_text(qts, path, "drive");
    g_assert_cmpstr(drive, ==, "pipeflash");
    g_free(drive);
    qtest_quit(qts);
    assert_refused(l, both, "gbrick0-pipe0-pipe-kona-flash and the pipe's "
                   "drive ownflash both back the pipe's flash");
    assert_refused(l, wrong, "gbrick0-pipe0-pipe-kona-flash");
    unlink(image);
    unlink(small);
}

/*
 * Every chip a pipe sits behind presents its two PCI heads, widgets 14 and
 * 15, to the C-brick cabled to it, whether the chip is the I-brick's or one
 * of the N-brick's. The crossbar reports both links alive and the C-brick
 * reads each head's XBridge identity there. Without the heads, the stock
 * IP35 PROM recorded no I/O brick board for the crossbar on this model, and
 * IRIX 6.5.30 panicked bringing up a pipe behind it.
 */
static void test_multi_onyx3400_ir_heads(void)
{
    QTestState *qts = start(launch_for("onyx3400-ir"),
                            "-device sgi-kona,slot=gbrick0-pipe0-pipe "
                            "-device sgi-kona,slot=gbrick0-pipe1-pipe");

    for (unsigned k = 0; k < 4; k++) {
        for (unsigned widget = 14; widget <= 15; widget++) {
            uint32_t id = cpu_readl(qts, 4 * k,
                                    SPACE_IO + ((uint64_t)widget << 24) + 4);

            g_assert_cmphex(cpu_readl(qts, 4 * k,
                                      SPACE_IO +
                                      IP53_XBOW_LINK_STATUS(widget)) &
                            IP53_XBOW_LINK_ALIVE, ==, IP53_XBOW_LINK_ALIVE);
            g_assert_cmphex((id >> 12) & 0xffff, ==, 0xd002);
        }
    }
    qtest_quit(qts);
}

/*
 * A G-brick's pipe 1 takes one or two raster managers; only pipe 0 takes
 * four.
 */
static void test_multi_rm_count(void)
{
    const Launch *l = launch_for("onyx3400-ir");
    QTestState *qts;
    g_autofree char *count = NULL;

    assert_refused(l, "-device sgi-kona,slot=gbrick0-pipe1-pipe,rm-count=4",
                   "does not offer sgi-kona product=ir3 with rm-count=4; it "
                   "offers 1 and 2: a G-brick's pipe 1 takes one or two "
                   "raster managers; only pipe 0 takes four");
    qts = start(l, "-device sgi-kona,slot=gbrick0-pipe0-pipe,rm-count=4 "
                "-device sgi-kona,slot=gbrick0-pipe1-pipe,rm-count=2");
    count = qom_text(qts, "/machine/module6/gbrick0-pipe1-pipe", "rm-count");
    g_assert_cmpstr(count, ==, "2");
    qtest_quit(qts);
}

/*
 * The default pipe has two raster managers; the rm-count machine option sets
 * its own, and is refused with a -device pipe or -vga none.
 */
static void test_default_pipe_rm_count(void)
{
    Launch l = *launch_for("onyx3400-ir");
    g_autofree char *count = NULL;
    QTestState *qts;

    qts = start(&l, "");
    count = qom_text(qts, l.default_path, "rm-count");
    g_assert_cmpstr(count, ==, "2");
    qtest_quit(qts);

    l.machine = "onyx3400,rm-count=4";
    qts = start(&l, "");
    g_free(count);
    count = qom_text(qts, l.default_path, "rm-count");
    g_assert_cmpstr(count, ==, "4");
    qtest_quit(qts);

    assert_refused(&l, "-device sgi-kona,slot=gbrick0-pipe0-pipe",
                   "rm-count=4 sets the default pipe, and this launch has "
                   "none (a pipe -device replaces it)");
    assert_refused(&l, "-vga none",
                   "rm-count=4 sets the default pipe, and this launch has "
                   "none\n");
}

/*
 * The default pipe overwrites the properties the catalogue sets on it, so a
 * -global for one is refused there, and still honoured by a -device pipe.
 */
static void test_default_pipe_global(void)
{
    const Launch *l = launch_for("onyx3400-ir");
    Launch with_option = *l;
    g_autofree char *count = NULL;
    QTestState *qts;

    assert_refused(l, "-global sgi-kona.rm-count=4",
                   "default pipe property 'rm-count' is set by the catalogue "
                   "and cannot be overridden with -global sgi-kona.rm-count");
    /* The machine option is no hint once the launch has used it. */
    with_option.machine = "onyx3400,rm-count=2";
    assert_refused(&with_option, "-global sgi-kona.rm-count=4",
                   "Name the pipe with -device.\n");
    qts = start(l, "-global sgi-kona.rm-count=4 "
                "-device sgi-kona,slot=gbrick0-pipe0-pipe");
    count = qom_text(qts, l->default_path, "rm-count");
    g_assert_cmpstr(count, ==, "4");
    qtest_quit(qts);
}

/*
 * A -global display picks the display generator of the default pipe and of
 * a -device pipe in either rack slot, and a value the slot does not offer
 * is refused.
 */
static void test_display_global(void)
{
    const Launch *l = launch_for("onyx2-rack");
    g_autofree char *display = NULL;
    QTestState *qts;

    qts = start(l, "");
    display = qom_text(qts, l->default_path, "display");
    g_assert_cmpstr(display, ==, "dg5-2");
    qtest_quit(qts);

    qts = start(l, "-global sgi-kona.display=dg5-2-gvo");
    g_free(display);
    display = qom_text(qts, l->default_path, "display");
    g_assert_cmpstr(display, ==, "dg5-2-gvo");
    qtest_quit(qts);

    qts = start(l, "-global sgi-kona.display=dg5-2-gvo "
                "-device sgi-kona,slot=io7");
    g_free(display);
    display = qom_text(qts, "/machine/module0/io7", "display");
    g_assert_cmpstr(display, ==, "dg5-2-gvo");
    qtest_quit(qts);

    /* Choosing the display must not hide the refusal of what follows it. */
    assert_refused(l, "-global sgi-kona.display=dg5-2-gvo "
                   "-global sgi-kona.product=ir2e",
                   "default pipe property 'product' is set by the catalogue "
                   "and cannot be overridden with -global sgi-kona.product");
    assert_refused(l, "-global sgi-kona.display=dg5-9",
                   "does not offer sgi-kona product=ir3 with display=dg5-9; "
                   "it offers dg5-2, dg5-8 and dg5-2-gvo");
    assert_refused(l, "-global sgi-kona.display=dg5-9 "
                   "-device sgi-kona,slot=io7",
                   "graphics slot io7 of topology 'onyx2-rack' does not "
                   "offer sgi-kona product=ir2e with display=dg5-9");

    /* The TVO option board is an Onyx 3000 pipe's, not the rack's. */
    assert_refused(l, "-global sgi-kona.display=dg5-2-tvo",
                   "does not offer sgi-kona product=ir3 with "
                   "display=dg5-2-tvo; it offers dg5-2, dg5-8 and dg5-2-gvo");
    l = launch_for("onyx3400-ir");
    qts = start(l, "-global sgi-kona.display=dg5-2-tvo");
    g_free(display);
    display = qom_text(qts, l->default_path, "display");
    g_assert_cmpstr(display, ==, "dg5-2-tvo");
    qtest_quit(qts);
}

#define G_SERIAL(n) (UINT64_C(0x51454d554700) | (n))
#define RACK_IO3(off)       (SPACE_IO + (UINT64_C(15) << 24) + (off))

#define KONA_ONEWIRE_REG    0x98
#define ONEWIRE_DONE        (1u << 1)
#define ONEWIRE_LEVEL       (1u << 0)

static bool onewire_slot(QTestState *qts, uint64_t reg, unsigned pulse,
                         unsigned sample)
{
    uint32_t value;

    cpu_writel(qts, 0, reg, pulse << 10 | sample << 2);
    value = cpu_readl(qts, 0, reg);
    g_assert_cmphex(value & ONEWIRE_DONE, ==, ONEWIRE_DONE);
    return value & ONEWIRE_LEVEL;
}

static void onewire_write(QTestState *qts, uint64_t reg, uint8_t byte)
{
    for (int i = 0; i < 8; i++) {
        if ((byte >> i) & 1) {
            onewire_slot(qts, reg, 6, 13);
        } else {
            onewire_slot(qts, reg, 80, 30);
        }
    }
}

static uint8_t onewire_read(QTestState *qts, uint64_t reg)
{
    uint8_t byte = 0;

    for (int i = 0; i < 8; i++) {
        byte |= onewire_slot(qts, reg, 6, 13) << i;
    }
    return byte;
}

static uint8_t onewire_crc8(const uint8_t *buf, size_t len)
{
    uint8_t crc = 0;

    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
        }
    }
    return crc;
}

/*
 * The geometry board's one-wire record, read as the PROM does through +0x98:
 * the part is the text at 21 and 35, the revision at 38.
 */
static char *geometry_board(QTestState *qts, uint64_t base)
{
    uint64_t reg = base + KONA_ONEWIRE_REG;
    uint8_t rom[8] = { 0x09 };
    uint8_t cmd[3] = { 0xf0, 0, 0 };
    uint8_t rec[64];

    for (int i = 0; i < 6; i++) {
        rom[1 + i] = (G_SERIAL(0) >> (8 * i)) & 0xff;
    }
    rom[7] = onewire_crc8(rom, 7);
    g_assert_false(onewire_slot(qts, reg, 520, 65));
    onewire_write(qts, reg, 0x55);
    for (size_t i = 0; i < sizeof(rom); i++) {
        onewire_write(qts, reg, rom[i]);
    }
    for (size_t i = 0; i < sizeof(cmd); i++) {
        onewire_write(qts, reg, cmd[i]);
    }
    g_assert_cmphex(onewire_read(qts, reg), ==,
                    onewire_crc8(cmd, sizeof(cmd)));
    for (size_t i = 0; i < sizeof(rec); i++) {
        rec[i] = onewire_read(qts, reg);
    }
    return g_strdup_printf("%.9s%.3s rev %.1s", &rec[21], &rec[35], &rec[38]);
}

/*
 * The Onyx2 rack's GE16-4 reads 030-1398-001 rev E, and an Onyx 3000
 * pipe's reads the 030-1398-002 rev B its catalogue configures.
 */
static void test_geometry_board_part(void)
{
    g_autofree char *board = NULL;
    QTestState *qts = start(launch_for("onyx2-rack"),
                            "-device sgi-kona,slot=io3,product=ir3");

    board = geometry_board(qts, RACK_IO3(0));
    g_assert_cmpstr(board, ==, "030-1398-001 rev E");
    qtest_quit(qts);

    qts = start(launch_for("onyx3400-ir"),
                "-device sgi-kona,slot=gbrick0-pipe0-pipe,product=ir3");
    g_free(board);
    board = geometry_board(qts, GBRICK_PIPE_WIDGET(0));
    g_assert_cmpstr(board, ==, "030-1398-002 rev B");
    qtest_quit(qts);
}

/*
 * gfxinit's configuration request reaches host memory through the Bedrock's
 * inbound window, a callback region the worker's RAM-only DMA cannot cross.
 */
static void test_onyx3400_ir_config_answer(void)
{
    const char *path = "/machine/module6/gbrick0-pipe0-pipe";
    const uint64_t page = 0x320000;
    QTestState *qts = start(launch_for("onyx3400-ir"),
                            "-device sgi-kona,slot=gbrick0-pipe0-pipe");
    QDict *rsp;
    uint8_t word[4] = { 0 }, config[8];
    g_autofree char *inline_mode = NULL;

    /* Node 0's first bank pair on, so the answer has RAM to land in. */
    stq_be_p(config, 0x33);
    g_assert_true(qtest_memwrite_cpu(qts, 0, SPACE_IO + 0x1f80008, config,
                                     sizeof(config)));
    qtest_memwrite(qts, page, word, sizeof(word));
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc00108), 0x30000);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000), 0x1f2);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc00108), 0x10000);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000),
               0x10000000 | (uint32_t)(page >> 12));
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000), 0x9000);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000), 0x4000);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc00108), 0);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000), 0x1e9);
    cpu_writel(qts, 0, GBRICK_PIPE_WIDGET(0xc10000), 0);
    rsp = qtest_qmp(qts, "{'execute':'qom-set','arguments':{'path':%s,"
                    "'property':'x-test-device-fence','value':true}}", path);
    qobject_unref(rsp);
    qtest_memread(qts, page, word, sizeof(word));
    g_assert_cmphex(ldl_be_p(word), ==, 1);
    inline_mode = qom_text(qts, path, "x-engine-inline");
    g_assert_cmpstr(inline_mode, ==, "true");
    qtest_quit(qts);
}

/*
 * An InfiniteReality pipe in the Onyx 350's widget-10 slot: absent until
 * fitted, then alive at its PIC port with the KONA identity, across a reset.
 */
static void test_ip53_kona(void)
{
    static const struct {
        const char *product, *board;
        uint32_t class_word;
    } cases[] = {
        { "ir3", "030-1398-002 rev B", 1 },
        { "ir4", "030-1398-002 rev B", 2 },
    };
    const Launch *l = launch_for("onyx350");
    const uint64_t pipe = SPACE_IO + UINT64_C(10) * UINT64_C(0x1000000);
    QTestState *qts = start(l, "");

    g_assert_cmphex(qtest_readl(qts, SPACE_IO + IP53_XBOW_LINK_AUX(10)) &
                    IP53_XBOW_AUX_PRESENT, ==, 0);
    g_assert_cmphex(qtest_readl(qts, SPACE_IO + IP53_XBOW_LINK_STATUS(10)) &
                    IP53_XBOW_LINK_ALIVE, ==, 0);
    qtest_quit(qts);

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *more = g_strdup_printf(
            "-device sgi-kona,slot=widget-10,product=%s", cases[i].product);
        g_autofree char *board = NULL;
        g_autofree char *product = NULL;
        g_autofree char *hub = NULL;
        g_autofree char *ktown2 = NULL;
        uint32_t id;

        qts = start(l, more);
        product = qom_text(qts, "/machine/module0/widget-10", "product");
        g_assert_cmpstr(product, ==, cases[i].product);
        /* The Ktown2 cable and the Bedrock's crossbar port are the host's. */
        ktown2 = qom_text(qts, "/machine/module0/widget-10", "ktown2");
        g_assert_cmpstr(ktown2, ==, "true");
        hub = qom_text(qts, "/machine/module0/widget-10",
                       "fabric-hub-widget");
        g_assert_cmpstr(hub, ==, "11");
        id = qtest_readl(qts, pipe + 4);
        g_assert_cmphex((id >> 12) & 0xffff, ==, 0xc102);
        g_assert_cmphex((id >> 1) & 0x7ff, ==, 0x2aa);
        g_assert_cmphex(qtest_readl(qts, pipe + 0x64) & 7, ==, 0);
        for (int reset = 0; reset < 2; reset++) {
            if (reset) {
                qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
            }
            g_assert_cmphex(qtest_readl(qts,
                                        SPACE_IO + IP53_XBOW_LINK_AUX(10)) &
                            IP53_XBOW_AUX_PRESENT, ==, IP53_XBOW_AUX_PRESENT);
            g_assert_cmphex(qtest_readl(qts,
                                        SPACE_IO + IP53_XBOW_LINK_STATUS(10)) &
                            IP53_XBOW_LINK_ALIVE, ==, IP53_XBOW_LINK_ALIVE);
        }
        qtest_writel(qts, pipe + 0x8003c0, 0x8800);
        g_assert_cmphex(qtest_readl(qts, pipe + 0x8003d0) & 3, ==,
                        cases[i].class_word);
        board = geometry_board(qts, pipe);
        g_assert_cmpstr(board, ==, cases[i].board);
        qtest_quit(qts);
        mark_offered_pipe("onyx350", "widget-10", "sgi-kona",
                          cases[i].product);
    }
    /* One pipe at most: a V12 beside the InfiniteReality pipe is refused. */
    assert_refused(l, "-device sgi-kona,slot=widget-10,product=ir4 "
                   "-device sgi-odyssey,slot=widget-12,product=v12",
                   "builds at most 1 graphics pipe");
}

/*
 * The Odyssey's DMA uses the machine's physical space, so unlike KONA's it
 * never crosses the Bedrock's inbound window: its worker's fence lands.
 */
static void test_odyssey_worker_dma(void)
{
    static const Launch onyx3000 = {
        "onyx3000", "onyx3000",
        "-cpu R12000 -smp 8 -m 8192", SN1_PROM,
    };
    /* The V-brick's pipe hangs off node 1, which processor 4 reaches. */
    static const struct {
        const char *name;
        const Launch *own;
        const char *device;
        unsigned widget;
        unsigned cpu;
        const char *path;
    } boards[] = {
        { "fuel", NULL, "", 13, 0, "/machine/module0/graphics-slot" },
        { "onyx350", NULL, "-device sgi-odyssey,slot=widget-12", 12, 0,
          "/machine/module0/widget-12" },
        { "tezro", NULL, "-device sgi-odyssey,slot=widget-12", 12, 0,
          "/machine/module0/widget-12" },
        { NULL, &onyx350_ip59, "-device sgi-odyssey,slot=widget-12", 12, 0,
          "/machine/module0/widget-12" },
        { NULL, &tezro_ip59, "-device sgi-odyssey,slot=widget-12", 12, 0,
          "/machine/module0/widget-12" },
        { NULL, &onyx3000, "", 8, 4, NULL },
    };
    const uint64_t node0 = SPACE_IO + UINT64_C(0x01800000);
    const uint64_t base = 0xb70000;

    for (size_t i = 0; i < G_N_ELEMENTS(boards); i++) {
        g_autofree char *log = NULL, *text = NULL, *more = NULL;
        const uint64_t board = SPACE_IO +
                               boards[i].widget * UINT64_C(0x1000000);
        const unsigned cpu = boards[i].cpu;
        QTestState *qts;
        int fd = g_file_open_tmp("sgi-pipes-odyssey-XXXXXX.log", &log, NULL);

        g_assert_cmpint(fd, >=, 0);
        close(fd);
        more = g_strdup_printf("%s -d guest_errors -D %s", boards[i].device,
                               log);
        qts = start(boards[i].own ?: launch_for(boards[i].name), more);
        if (boards[i].path) {
            g_autofree char *inline_mode = qom_text(qts, boards[i].path,
                                                    "x-engine-inline");

            g_assert_cmpstr(inline_mode, ==, "false");
        }
        /* A bank of node 0's RAM on, so the fence has RAM to land in. */
        g_assert_true(qtest_memwrite_cpu(qts, 0, node0 + 0x780008,
                      (uint8_t[]){ 0, 0, 0, 0, 0, 0, 0, 0x33 }, 8));
        cpu_writel(qts, cpu, board + 0x4034, 0);
        cpu_writel(qts, cpu, board + 0x403c, base);
        cpu_writel(qts, cpu, board + 0x110000, 0x00010a5a);
        cpu_writel(qts, cpu, board + 0x110000, 2);
        cpu_writel(qts, cpu, board + 0x110000, 0x5a00);
        for (int tries = 0; tries < 500 && !qtest_readw(qts, base + 4);
             tries++) {
            g_usleep(10000);
        }
        g_assert_cmphex(qtest_readw(qts, base + 4), ==, 0x5a00);
        qtest_quit(qts);
        g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
        g_assert_null(strstr(text, "reached no RAM"));
        unlink(log);
    }
}

/*
 * The Onyx2 rack's second pipe, Crossbow 1 widget E (io7), which node
 * board 2 controls. Processors 2 and 3 sit on node board 2, and each
 * processor's own I/O space reaches its own Hub's Crossbow.
 */
#define RACK_IO7(off)        (SPACE_IO + (UINT64_C(14) << 24) + (off))
#define RACK_N2_CPU          2

static const Launch onyx2_rack_one_node = {
    "onyx2-rack", "onyx2-rack,nodes=1", "-smp 2", NO_BIOS, NULL,
};

static const Launch onyx2_rack_two_nodes = {
    "onyx2-rack", "onyx2-rack,nodes=2", "-smp 4", NO_BIOS, NULL,
};

/*
 * The rack's graphics module holds two pipes: io3 under node board 1 and
 * io7 under node board 2, which a one-node rack does not have. With two
 * node boards both fit. io7 answers its identity to node board 2's
 * processors, and is configured to compose its packets for that node's
 * Hub port on Crossbow 1 (widget A) and to return its credits to that
 * node's processor interface, where io3's go to node board 1's. A DMA
 * landing through that Hub is not exercised here.
 */
static void test_multi_onyx2_rack(void)
{
    g_autofree char *io3 = NULL, *io7 = NULL, *hub = NULL;
    g_autofree char *io3_pi = NULL, *io7_pi = NULL;
    g_autofree char *io3_inline = NULL, *io7_inline = NULL;
    QTestState *qts;

    assert_refused(&onyx2_rack_one_node,
                   "-device sgi-kona,slot=io7,product=ir3",
                   "topology 'onyx2-rack' has no graphics slot io7");
    qts = start(&onyx2_rack_two_nodes,
                "-device sgi-kona,slot=io3,product=ir3 "
                "-device sgi-kona,slot=io7,product=ir3,rm-count=2");
    io3 = qom_type(qts, "/machine/module0/io3");
    io7 = qom_type(qts, "/machine/module0/io7");
    g_assert_cmpstr(io3, ==, "sgi-kona");
    g_assert_cmpstr(io7, ==, "sgi-kona");
    g_assert_cmphex((cpu_readl(qts, RACK_N2_CPU, RACK_IO7(4)) >> 12) &
                    0xffff, ==, 0xc102);
    hub = qom_text(qts, "/machine/module0/io7", "fabric-hub-widget");
    g_assert_cmpstr(hub, ==, "10");
    io3_pi = qom_text(qts, "/machine/module0/io3", "pi");
    io7_pi = qom_text(qts, "/machine/module0/io7", "pi");
    g_assert_cmpstr(io3_pi, ==, "/machine/node0/hub");
    g_assert_cmpstr(io7_pi, ==, "/machine/node1/hub");
    /* Each Hub's window reaches RAM directly, so both pipes keep a worker. */
    io3_inline = qom_text(qts, "/machine/module0/io3", "x-engine-inline");
    io7_inline = qom_text(qts, "/machine/module0/io7", "x-engine-inline");
    g_assert_cmpstr(io3_inline, ==, "false");
    g_assert_cmpstr(io7_inline, ==, "false");
    qtest_quit(qts);
}

#define KONA_CONFIG_SIZE  0x778
#define KONA_RECORD_RM0   0x3e8
#define KONA_RECORD_DG    0x6e0

#define KONA_WIDGET_CONTROL 0x24

/* The migration status @s reports. */
static char *migration_status(QTestState *s)
{
    QDict *ret = qtest_qmp_assert_success_ref(s,
        "{ 'execute': 'query-migrate' }");
    char *status = g_strdup(qdict_get_try_str(ret, "status"));

    qobject_unref(ret);
    return status;
}

/*
 * Migrate an Onyx2 rack with pipes in io3 and io7 into a destination
 * whose pipes are given in @order, and return the destination, stopped,
 * once it has finished loading: "completed" or "failed".
 */
static QTestState *rack_migrate(const char *order, char **status)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sgi-pipes-migrate-XXXXXX",
                                          &error);
    g_autofree char *uri = NULL;
    g_autofree char *more = NULL;
    QTestState *from, *to;
    int64_t deadline = g_get_monotonic_time() +
                       SGI_MIGRATION_WAIT_MIN_S * G_TIME_SPAN_SECOND;

    g_assert_no_error(error);
    uri = g_strdup_printf("unix:%s/migration.sock", dir);
    from = start(&onyx2_rack_two_nodes,
                 "-device sgi-kona,slot=io3,product=ir3 "
                 "-device sgi-kona,slot=io7,product=ir3");
    cpu_writel(from, 0, RACK_IO3(KONA_WIDGET_CONTROL), 0x1003);
    cpu_writel(from, RACK_N2_CPU, RACK_IO7(KONA_WIDGET_CONTROL), 0x1007);
    more = g_strdup_printf("-incoming defer %s", order);
    to = start(&onyx2_rack_two_nodes, more);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s,"
        "'exit-on-error':false}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    for (;;) {
        *status = migration_status(to);
        if (g_str_equal(*status, "completed") ||
            g_str_equal(*status, "failed")) {
            break;
        }
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        g_free(*status);
        g_usleep(1000);
    }
    qtest_quit(from);
    g_unlink(uri + strlen("unix:"));
    g_rmdir(dir);
    return to;
}

/*
 * A pipe's migration stream carries its slot. A destination given the
 * same pipes in the same order loads each pipe's own state; one given
 * them in the other order would load io3's state into io7 and the
 * reverse, and is refused instead.
 */
static void test_multi_migration(void)
{
    g_autofree char *status = NULL;
    QTestState *to;

    to = rack_migrate("-device sgi-kona,slot=io3,product=ir3 "
                      "-device sgi-kona,slot=io7,product=ir3", &status);
    g_assert_cmpstr(status, ==, "completed");
    g_assert_cmphex(cpu_readl(to, 0, RACK_IO3(KONA_WIDGET_CONTROL)), ==,
                    0x1003);
    g_assert_cmphex(cpu_readl(to, RACK_N2_CPU, RACK_IO7(KONA_WIDGET_CONTROL)),
                    ==, 0x1007);
    qtest_quit(to);
    g_free(status);

    to = rack_migrate("-device sgi-kona,slot=io7,product=ir3 "
                      "-device sgi-kona,slot=io3,product=ir3", &status);
    g_assert_cmpstr(status, ==, "failed");
    qtest_quit(to);
}

/* KONA's X command slots and the GC, pixel setup, write and finish. */
#define KONA_COMMAND_DATA     0xc1000c
#define KONA_COMMAND_SLOT(t)  (0xc1000c + 0x20 * (uint64_t)(t))
#define KONA_TOKEN_GC         0x129
#define KONA_TOKEN_SETUP      0x136
#define KONA_TOKEN_WRITE      0x139
#define KONA_TOKEN_FINISH     0x13a
#define KONA_FB_WIDTH         1280
#define KONA_FB_HEIGHT        1024

/* System reset returns a register written on both pipes to its value. */
static void test_multi_reset(void)
{
    QTestState *qts = start(&onyx2_rack_two_nodes,
                            "-device sgi-kona,slot=io3,product=ir3 "
                            "-device sgi-kona,slot=io7,product=ir3");
    uint32_t io3 = cpu_readl(qts, 0, RACK_IO3(KONA_WIDGET_CONTROL));
    uint32_t io7 = cpu_readl(qts, RACK_N2_CPU,
                             RACK_IO7(KONA_WIDGET_CONTROL));

    cpu_writel(qts, 0, RACK_IO3(KONA_WIDGET_CONTROL), io3 ^ 0x1000);
    cpu_writel(qts, RACK_N2_CPU, RACK_IO7(KONA_WIDGET_CONTROL),
               io7 ^ 0x1000);
    g_assert_cmphex(cpu_readl(qts, 0, RACK_IO3(KONA_WIDGET_CONTROL)), ==,
                    io3 ^ 0x1000);
    g_assert_cmphex(cpu_readl(qts, RACK_N2_CPU,
                              RACK_IO7(KONA_WIDGET_CONTROL)), ==,
                    io7 ^ 0x1000);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(cpu_readl(qts, 0, RACK_IO3(KONA_WIDGET_CONTROL)), ==,
                    io3);
    g_assert_cmphex(cpu_readl(qts, RACK_N2_CPU,
                              RACK_IO7(KONA_WIDGET_CONTROL)), ==, io7);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    QTestState *qts;
    int result;

    g_test_init(&argc, &argv, NULL);
    octane_flash = temporary("sgi-pipes-flash-XXXXXX", 4, 0xff);
    sn1_prom = temporary("sgi-pipes-prom-XXXXXX.bin", PROM_SIZE, 0);
    ip53_data = temporary("sgi-pipes-ip53-data-XXXXXX", 0x8000, 0);
    ip53_clock = temporary("sgi-pipes-ip53-clock-XXXXXX", 16, 0);

    qts = qtest_init("-M none");
    configurations = sgi_query_configurations(qts);
    qtest_quit(qts);

    qtest_add_func("/sgi-graphics-pipes/catalogue", test_catalogue_records);
    qtest_add_func("/sgi-graphics-pipes/vga-none", test_vga_none);
    qtest_add_func("/sgi-graphics-pipes/vga-other", test_vga_other_refused);
    qtest_add_func("/sgi-graphics-pipes/refusals", test_refusals);
    qtest_add_func("/sgi-graphics-pipes/ip53-v12", test_ip53_v12);
    qtest_add_func("/sgi-graphics-pipes/multi/onyx3400-ir",
                   test_multi_onyx3400_ir);
    qtest_add_func("/sgi-graphics-pipes/multi/onyx3400-ir-heads",
                   test_multi_onyx3400_ir_heads);
    qtest_add_func("/sgi-graphics-pipes/multi/onyx3400-ir-slot-flash",
                   test_multi_onyx3400_ir_slot_flash);
    qtest_add_func("/sgi-graphics-pipes/multi/rm-count", test_multi_rm_count);
    qtest_add_func("/sgi-graphics-pipes/default-pipe-rm-count",
                   test_default_pipe_rm_count);
    qtest_add_func("/sgi-graphics-pipes/default-pipe-global",
                   test_default_pipe_global);
    qtest_add_func("/sgi-graphics-pipes/display-global", test_display_global);
    qtest_add_func("/sgi-graphics-pipes/onyx3400-ir-config-answer",
                   test_onyx3400_ir_config_answer);
    qtest_add_func("/sgi-graphics-pipes/multi/geometry-board-part",
                   test_geometry_board_part);
    qtest_add_func("/sgi-graphics-pipes/ip53-kona", test_ip53_kona);
    qtest_add_func("/sgi-graphics-pipes/odyssey-worker-dma",
                   test_odyssey_worker_dma);
    qtest_add_func("/sgi-graphics-pipes/multi/migration",
                   test_multi_migration);
    qtest_add_func("/sgi-graphics-pipes/multi/reset", test_multi_reset);
    qtest_add_func("/sgi-graphics-pipes/multi/onyx2-rack",
                   test_multi_onyx2_rack);
    for (size_t i = 0; i < G_N_ELEMENTS(launches); i++) {
        g_autofree char *path = g_strdup_printf(
            "/sgi-graphics-pipes/default/%s", launches[i].name);
        g_autofree char *offered = g_strdup_printf(
            "/sgi-graphics-pipes/offered/%s", launches[i].name);

        qtest_add_data_func(path, &launches[i], test_default);
        qtest_add_data_func(offered, &launches[i], test_offered);
    }
    result = g_test_run();
    g_clear_pointer(&offered_slots, g_hash_table_destroy);
    g_clear_pointer(&offered_products, g_hash_table_destroy);
    g_clear_pointer(&offered_settings, g_hash_table_destroy);
    qobject_unref(configurations);
    unlink(octane_flash);
    unlink(sn1_prom);
    unlink(ip53_data);
    unlink(ip53_clock);
    g_free(octane_flash);
    g_free(sn1_prom);
    g_free(ip53_data);
    g_free(ip53_clock);
    return result;
}
