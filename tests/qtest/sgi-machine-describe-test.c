/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * query-sgi-machines and check-sgi-machine, and the machine properties
 * that select what they describe: topology=, nodes=, population= and
 * processor=.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qobject/qjson.h"
#include "sgi-configurations.h"
#include "sgi-launch.h"
#include "sgi-o2-product-fixture.h"

static QTestState *none;

static QDict *describe(void)
{
    g_autoptr(QDict) reply = qtest_qmp(none, "{'execute':'query-sgi-machines'}");

    return qobject_ref(qdict_get_qdict(reply, "return"));
}

static QList *check(QDict *arguments)
{
    g_autoptr(QDict) reply = qtest_qmp(none,
        "{'execute':'check-sgi-machine','arguments':%p}", arguments);

    return qobject_ref(qdict_get_qlist(qdict_get_qdict(reply, "return"),
                                       "problems"));
}

static void test_description(void)
{
    g_autoptr(QDict) machines = describe();
    QDict *schema = qdict_get_qdict(machines, "schema");
    const QListEntry *m, *t;

    g_assert_cmpint(qdict_get_int(schema, "major"), ==, 4);
    g_assert_cmpstr(qdict_get_str(machines, "target"), ==, qtest_get_arch());
    g_assert_false(qlist_empty(qdict_get_qlist(machines, "machines")));
    QLIST_FOREACH_ENTRY(qdict_get_qlist(machines, "machines"), m) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(m));
        const char *name = qdict_get_str(machine, "name");
        const char *first = qdict_get_try_str(machine, "default-topology");
        bool found = !first;

        g_assert_true(qtest_has_machine(name));
        QLIST_FOREACH_ENTRY(qdict_get_qlist(machine, "topologies"), t) {
            QDict *topology = qobject_to(QDict, qlist_entry_obj(t));

            found |= !g_strcmp0(qdict_get_str(topology, "name"), first);
        }
        g_assert_true(found);
    }
}

/* Each configuration described passes the check, with each memory size. */
static void test_described_pass(void)
{
    g_autoptr(QList) configurations = sgi_query_configurations(none);
    const QListEntry *e, *size;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));

        QLIST_FOREACH_ENTRY(qdict_get_qlist(qdict_get_qdict(c, "memory"),
                                            "accepted-mib"), size) {
            QDict *arguments = qdict_new();
            g_autoptr(QList) problems = NULL;

            qdict_put_str(arguments, "machine", qdict_get_str(c, "machine"));
            qdict_put_str(arguments, "topology", qdict_get_str(
                qdict_get_qdict(c, "topology"), "name"));
            qdict_put_str(arguments, "processor", qdict_get_str(
                qdict_get_qdict(c, "processor"), "id"));
            qdict_put(arguments, "population",
                      qobject_ref(qdict_get_qlist(c, "population")));
            qdict_put_obj(arguments, "memory-per-node-mib",
                          qobject_ref(qlist_entry_obj(size)));
            problems = check(arguments);
            g_assert_true(qlist_empty(problems));
        }
    }
}

typedef struct Problem {
    const char *arguments;
    const char *code;       /* NULL when the machine would build */
    const char *part;
} Problem;

static void check_problems(const Problem *cases, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        g_autoptr(QList) problems = check(qobject_to(QDict,
            qobject_from_json(cases[i].arguments, &error_abort)));
        QDict *problem = qobject_to(QDict, qlist_peek(problems));

        g_test_message("%s", cases[i].arguments);
        g_assert_cmpuint(qlist_size(problems), ==, cases[i].code ? 1 : 0);
        if (problem) {
            g_assert_cmpstr(qdict_get_str(problem, "code"), ==,
                            cases[i].code);
            g_assert_cmpstr(qdict_get_str(problem, "part"), ==,
                            cases[i].part);
            g_assert_cmpstr(qdict_get_str(problem, "message"), !=, "");
        }
    }
}

static void test_problems(void)
{
    static const Problem any[] = {
        { "{'machine':'none'}", "unknown-machine", "none" },
    };
    static const Problem mips64[] = {
        /* Another target's machine does not exist in this emulator. */
        { "{'machine':'altix350'}", "unknown-machine", "altix350" },
        { "{'machine':'tezro'}", "unknown-topology", "tezro" },
        { "{'machine':'octane','topology':'octane2'}", "unknown-topology",
          "octane2" },
        { "{'machine':'origin300','population':[3]}", "population", "3" },
        { "{'machine':'octane','processor':'r5000-200mhz-1mb'}",
          "processor", "r5000-200mhz-1mb" },
        { "{'machine':'octane','memory-per-node-mib':65}", "memory", "65" },
        { "{'machine':'octane','graphics':[{'slot':'io4',"
          "'family':'mgras','product':'si'}]}", "graphics-slot", "io4" },
        { "{'machine':'octane','graphics':[{'slot':'widget-11',"
          "'family':'odyssey','product':'v12'}]}", "graphics-board",
          "widget-11" },
        { "{'machine':'octane','graphics':[{'slot':'widget-11',"
          "'family':'mgras','product':'si'},{'slot':'widget-9',"
          "'family':'mgras','product':'si'}]}", "graphics-slot", "2" },
        { "{'machine':'octane','graphics':[{'slot':'widget-9',"
          "'family':'mgras','product':'si'}],'boards':[{'slot':'widget-9',"
          "'product':'pci-shoehorn'}]}", "board-slot", "widget-9" },
        { "{'machine':'octane','boards':[{'slot':'io4',"
          "'product':'pci-shoehorn'}]}", "board-slot", "io4" },
        { "{'machine':'octane','boards':[{'slot':'widget-9',"
          "'product':'menet'}]}", "board", "widget-9" },
        /* The carrier's PCI slots exist only with the carrier fitted. */
        { "{'machine':'origin2000','topology':'origin2000-rack',"
          "'graphics':[{'slot':'io2-pci-1','family':'psitech',"
          "'product':'rad4-km'}]}", "graphics-slot", "io2-pci-1" },
        { "{'machine':'origin2000','topology':'origin2000-rack',"
          "'graphics':[{'slot':'io2-pci-1','family':'psitech',"
          "'product':'rad4-km'}],'boards':[{'slot':'io2',"
          "'product':'pci-carrier'}]}", NULL },
        /* One node board leaves half the rack's XIO slots without a Hub. */
        { "{'machine':'onyx2','population':[2],'boards':[{'slot':'io12',"
          "'product':'menet'}]}", "board-slot", "io12" },
        { "{'machine':'onyx2','boards':[{'slot':'io12',"
          "'product':'menet'}]}", NULL },
        /* A module not fitted in the topology's first population. */
        { "{'machine':'origin200','processor':'r12000-270mhz-4mb'}", NULL },
        { "{'machine':'octane'}", NULL },
    };

    check_problems(any, G_N_ELEMENTS(any));
    if (g_str_equal(qtest_get_arch(), "mips64")) {
        check_problems(mips64, G_N_ELEMENTS(mips64));
    }
}

/*
 * The selection properties of a machine type with one topology: each value
 * is checked, though there is only one of most.
 */
static void test_selection_refused(void)
{
    static const struct {
        const char *arch, *machine, *smp, *message;
    } cases[] = {
        { "mips64", "octane,topology=octane2", "1",
          "unknown topology 'octane2'" },
        { "mips64", "octane,nodes=2", "1", "node board, not 2" },
        { "mips64", "octane,population=3", "3", "octane" },
        { "mips64", "octane,population=2", "1",
          "population=2 and -smp 1 disagree" },
        { "mips64", "octane,processor=r5000-200mhz-1mb", "1",
          "offers no processor 'r5000-200mhz-1mb'" },
        { "mips64", "indigo,population=2", "1", "accepts no population 2" },
        { "mips64", "octane,population=02", "2",
          "accepts no population 02" },
        { "mips64", "origin200,population=02", "2",
          "accepts no population 02" },
        { "mips64el", "magnum,nodes=1,memory.size=256M", "1",
          "does not take this much memory" },
        { "mips64el", "magnum,topology=octane", "1",
          "unknown topology 'octane'" },
        { "mips64el", "magnum,nodes=2", "1", "node board, not 2" },
        { "ia64", "altix330,topology=altix350", "2",
          "unknown topology 'altix350'" },
        { "ia64", "altix330,population=1", "2",
          "population=1 and -smp 2 disagree" },
        { "ia64", "altix330,population=x", "2", "accepts no population x" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", cases[i].machine, "-smp",
            cases[i].smp, "-nodefaults", "-display", "none", "-S", "-qmp",
            "stdio", "-accel", "qtest", NULL,
        };

        if (g_str_equal(cases[i].arch, qtest_get_arch())) {
            g_test_message("%s", cases[i].machine);
            assert_launch_rejected(args, cases[i].message);
        }
    }
}

static void append_properties(GString *text, QList *properties)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(properties, e) {
        QDict *p = qobject_to(QDict, qlist_entry_obj(e));

        g_string_append_printf(text, ",%s=%s", qdict_get_str(p, "name"),
                               qdict_get_str(p, "value"));
    }
}

/*
 * Start @c with a board in each slot, the @nth each slot lists, from the
 * description alone. Return whether any slot lists that many.
 */
static bool start_boards(QDict *c, unsigned int nth)
{
    g_autoptr(QList) slots = sgi_configuration_fitted(
        qdict_get_qlist(qdict_get_qdict(c, "topology"), "board-slots"),
        qdict_get_int(c, "nodes"));
    g_autoptr(GString) machine = g_string_new(qdict_get_str(c, "options"));
    g_autoptr(GString) devices = g_string_new(NULL);
    g_autoptr(QList) problems = NULL;
    QDict *firmware = qobject_to(QDict, qlist_peek(qdict_get_qlist(
        qdict_get_qdict(c, "topology"), "firmware")));
    g_autofree char *prom = NULL;
    QDict *arguments = qdict_new();
    QList *boards = qlist_new();
    const QListEntry *s, *p;
    int fd;

    QLIST_FOREACH_ENTRY(slots, s) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(s));
        unsigned int skip = nth;

        QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "products"), p) {
            QDict *product = qobject_to(QDict, qlist_entry_obj(p));
            QList *properties = qdict_get_qlist(product, "properties");
            QDict *board;

            if (skip--) {
                continue;
            }
            board = qdict_new();
            qdict_put_str(board, "slot", qdict_get_str(slot, "name"));
            qdict_put_str(board, "product", qdict_get_str(product, "product"));
            qlist_append(boards, board);
            if (g_str_equal(qdict_get_str(product, "kind"), "device")) {
                g_string_append_printf(devices, " -device %s",
                                       qdict_get_str(product, "device"));
                append_properties(devices, qdict_get_qlist(slot, "placement"));
                append_properties(devices, properties);
            } else {
                append_properties(machine, properties);
            }
            break;
        }
    }
    if (qlist_empty(boards)) {
        qobject_unref(boards);
        qobject_unref(arguments);
        return false;
    }
    qdict_put_str(arguments, "machine", qdict_get_str(c, "machine"));
    qdict_put_str(arguments, "topology", qdict_get_str(
        qdict_get_qdict(c, "topology"), "name"));
    qdict_put(arguments, "population",
              qobject_ref(qdict_get_qlist(c, "population")));
    qdict_put(arguments, "boards", boards);
    problems = check(arguments);
    g_assert_true(qlist_empty(problems));
    fd = g_file_open_tmp("sgi-prom-XXXXXX", &prom, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, qdict_get_int(firmware, "size")), ==, 0);
    close(fd);
    if (qdict_haskey(firmware, "property")) {
        g_string_append_printf(machine, ",%s=%s",
                               qdict_get_str(firmware, "property"), prom);
    } else {
        g_string_append_printf(devices, " -bios %s", prom);
    }
    qtest_quit(qtest_initf("-M %s -cpu %s -smp %" PRId64 " -nodefaults -S%s",
                           machine->str, qdict_get_str(c, "cpu"),
                           qdict_get_int(c, "smp"), devices->str));
    unlink(prom);
    return true;
}

/* Every board described starts in every slot, on each number of nodes. */
static void test_boards_start(void)
{
    g_autoptr(QList) configurations = sgi_query_configurations(none);
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                       g_free, NULL);
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));
        QDict *topology = qdict_get_qdict(c, "topology");

        if (qdict_haskey(topology, "board-slots") &&
            qdict_get_bool(qdict_get_qdict(c, "processor"), "default") &&
            g_hash_table_add(seen, g_strdup_printf("%s %" PRId64,
                qdict_get_str(topology, "name"), qdict_get_int(c, "nodes")))) {
            for (unsigned int nth = 0; start_boards(c, nth); nth++) {
                g_test_message("%s, board %u", qdict_get_str(c, "id"), nth);
            }
        }
    }
    g_assert_cmpuint(g_hash_table_size(seen), >, 0);
}

/* The O2's ROM placement and jumper inputs need no launch options. */
static void test_o2_rom_alone(void)
{
    static const char *const machines[] = { "o2", "o2plus" };
    O2ProductTest t = { 0 };

    o2_product_prepare(&t);
    for (size_t i = 0; i < G_N_ELEMENTS(machines); i++) {
        QTestState *qts = qtest_initf("-M %s,rom-image=%s -nodefaults -S",
                                      machines[i], t.rom);

        /* The PROM's first and last bytes, through the boot window. */
        g_assert_cmphex(qtest_readb(qts, 0x1fc00000), ==, 0x5a);
        g_assert_cmphex(qtest_readb(qts, 0x1fc7ffff), ==, 0xa5);
        qtest_quit(qts);
    }
    o2_product_cleanup(&t);
}

int main(int argc, char **argv)
{
    int result;

    g_test_init(&argc, &argv, NULL);
    none = qtest_init("-M none");
    qtest_add_func("/sgi-machine-describe/description", test_description);
    qtest_add_func("/sgi-machine-describe/described-pass",
                   test_described_pass);
    qtest_add_func("/sgi-machine-describe/problems", test_problems);
    qtest_add_func("/sgi-machine-describe/selection-refused",
                   test_selection_refused);
    if (g_str_equal(qtest_get_arch(), "mips64")) {
        qtest_add_func("/sgi-machine-describe/boards-start",
                       test_boards_start);
        qtest_add_func("/sgi-machine-describe/o2-rom-alone",
                       test_o2_rom_alone);
    }
    result = g_test_run();
    qtest_quit(none);
    return result;
}
