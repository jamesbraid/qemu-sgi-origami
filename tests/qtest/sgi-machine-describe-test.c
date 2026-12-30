/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * query-sgi-machines, check-sgi-machine and the machine properties that
 * select what they describe.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qobject/qjson.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "sgi-configurations.h"
#include "sgi-launch.h"
#include "sgi-o2-product-fixture.h"
#include "sgi-test.h"

static QTestState *none;

static QDict *describe(void)
{
    g_autoptr(QDict) reply = qtest_qmp(none, "{'execute':'query-sgi-machines'}");

    return qobject_ref(qdict_get_qdict(reply, "return"));
}

static QDict *from_json(const char *arguments)
{
    return qobject_to(QDict, qobject_from_json(arguments, &error_abort));
}

static void test_description(void)
{
    g_autoptr(QDict) description = describe();
    QDict *schema = qdict_get_qdict(description, "schema");
    g_autoptr(GHashTable) types = g_hash_table_new(g_str_hash, g_str_equal);
    const QListEntry *e, *p;

    g_assert_cmpint(qdict_get_int(schema, "major"), ==, 5);
    g_assert_cmpstr(qdict_get_str(description, "target"), ==,
                    qtest_get_arch());
    QLIST_FOREACH_ENTRY(qdict_get_qlist(description, "modules"), e) {
        QDict *type = qobject_to(QDict, qlist_entry_obj(e));

        g_hash_table_add(types, (gpointer)qdict_get_str(type, "name"));
        g_assert_cmpint(qdict_get_int(type, "nodes") > 0, ==,
                        !qlist_empty(qdict_get_qlist(type, "processors")));
    }
    g_assert_false(qlist_empty(qdict_get_qlist(description, "machines")));
    QLIST_FOREACH_ENTRY(qdict_get_qlist(description, "machines"), e) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(e));
        g_autoptr(QDict) asked = qdict_new();
        g_autoptr(QDict) answer = NULL;
        unsigned int defaults = 0;

        g_assert_true(qtest_has_machine(qdict_get_str(machine, "name")));
        g_assert_false(qlist_empty(qdict_get_qlist(machine, "sizes")));
        QLIST_FOREACH_ENTRY(qdict_get_qlist(machine, "processors"), p) {
            defaults += qdict_get_bool(qobject_to(QDict, qlist_entry_obj(p)),
                                       "default");
        }
        g_assert_cmpuint(defaults, ==, 1);
        qdict_put_str(asked, "machine", qdict_get_str(machine, "name"));
        answer = sgi_check(none, asked);
        g_assert_cmpint(qdict_get_bool(qdict_get_qdict(answer,
                                                       "configuration"),
                                       "usb-input"), ==,
                        qdict_get_bool(machine, "usb-input"));
        if (qdict_haskey(machine, "modules")) {
            QLIST_FOREACH_ENTRY(qdict_get_qlist(machine, "modules"), p) {
                g_assert_true(g_hash_table_contains(types, qstring_get_str(
                    qobject_to(QString, qlist_entry_obj(p)))));
            }
        }
    }
}

/* Neither the O2 nor the Indigos count instructions unasked. */
static void test_default_clocks(void)
{
    static const struct {
        const char *machine;
        const char *clock;
    } expected[] = {
        { "indigo", "{'icount-shifts':[], 'icount-off':true,"
          " 'default-rtc':'host', 'rtc':['host', 'vm'],"
          " 'vm-needs-icount':false}" },
        { "o2", "{'icount-shifts':[], 'icount-off':true,"
          " 'default-rtc':'vm', 'rtc':['host', 'vm'],"
          " 'vm-needs-icount':false}" },
    };
    g_autoptr(QDict) description = describe();
    unsigned int checked = 0;
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(description, "machines"), e) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(e));

        for (size_t i = 0; i < G_N_ELEMENTS(expected); i++) {
            if (g_str_equal(qdict_get_str(machine, "name"),
                            expected[i].machine)) {
                g_autoptr(QDict) want = from_json(expected[i].clock);

                g_test_message("%s", expected[i].machine);
                g_assert_true(qobject_is_equal(QOBJECT(want),
                                               qdict_get(machine, "clock")));
                checked++;
            }
        }
    }
    g_assert_cmpuint(checked, ==, G_N_ELEMENTS(expected));
}

/* A graphics slot's carrier is a board some slot of the machine takes. */
static void check_requirements(QDict *found)
{
    QDict *graphics = qdict_get_qdict(found, "graphics");
    const QListEntry *s, *b, *p;

    if (!graphics) {
        return;
    }
    QLIST_FOREACH_ENTRY(qdict_get_qlist(graphics, "slots"), s) {
        QDict *need = qdict_get_qdict(qobject_to(QDict, qlist_entry_obj(s)),
                                      "requires-board");
        bool taken = !need;

        if (need) {
            QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "board-slots"), b) {
                QDict *slot = qobject_to(QDict, qlist_entry_obj(b));

                if (!g_str_equal(qdict_get_str(slot, "name"),
                                 qdict_get_str(need, "slot"))) {
                    continue;
                }
                QLIST_FOREACH_ENTRY(qdict_get_qlist(slot, "products"), p) {
                    taken |= g_str_equal(
                        qdict_get_str(qobject_to(QDict, qlist_entry_obj(p)),
                                      "product"),
                        qdict_get_str(need, "product"));
                }
            }
        }
        g_assert_true(taken);
    }
}

/* The location of the module that holds node board @node of @found. */
static const char *node_at(QDict *found, uint64_t node)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "modules"), e) {
        QDict *module = qobject_to(QDict, qlist_entry_obj(e));
        uint64_t boards = qdict_haskey(module, "nodes") ?
            qlist_size(qdict_get_qlist(module, "nodes")) : 0;

        if (node < boards) {
            return qdict_get_str(module, "at");
        }
        node -= boards;
    }
    g_assert_not_reached();
}

/*
 * Node boards are numbered in the order of the modules. The flash stores and
 * the system controllers' lines named by number belong to those same boards.
 */
static void check_numbering(QDict *found)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "stores"), e) {
        QDict *store = qobject_to(QDict, qlist_entry_obj(e));
        unsigned int node;
        int end = 0;

        if (qdict_haskey(store, "at") &&
            sscanf(qdict_get_str(store, "name"), "node%u-flash%n", &node,
                   &end) == 1 && end) {
            g_assert_cmpstr(qdict_get_str(store, "at"), ==,
                            node_at(found, node));
        }
    }
    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));
        unsigned int node;

        if (qdict_haskey(line, "at") &&
            sscanf(qdict_get_str(line, "name"), "l1-node%u", &node) == 1) {
            g_assert_cmpuint(node, ==, qdict_get_int(line, "node"));
            g_assert_cmpstr(qdict_get_str(line, "at"), ==,
                            node_at(found, node));
        }
    }
}

/* A slot named for module m<N> is in the Nth module listed. */
static void check_slot_modules(QDict *found)
{
    const QListEntry *e;

    if (!qdict_haskey(found, "board-slots")) {
        return;
    }
    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "board-slots"), e) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(e));
        const QListEntry *m =
            qlist_first(qdict_get_qlist(found, "modules"));
        unsigned int module;

        if (sscanf(qdict_get_str(slot, "name"), "m%u-", &module) != 1) {
            continue;
        }
        while (module--) {
            m = qlist_next(m);
        }
        g_assert_cmpstr(qdict_get_str(slot, "at"), ==,
                        qdict_get_str(qobject_to(QDict, qlist_entry_obj(m)),
                                      "at"));
    }
}

/* Each memory size @c lists passes the check. */
static void check_memory_sizes(QDict *c)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(qdict_get_qdict(c, "memory"),
                                        "accepted-mib"), e) {
        g_autoptr(QDict) sized =
            qdict_clone_shallow(qdict_get_qdict(c, "arguments"));
        g_autoptr(QDict) answer = NULL;

        qdict_put_obj(sized, "memory-per-node-mib",
                      qobject_ref(qlist_entry_obj(e)));
        answer = sgi_check(none, sized);
        g_assert_true(qlist_empty(qdict_get_qlist(answer, "problems")));
    }
}

/*
 * Each configuration passes the check, and each memory size. The modules and
 * cables an answer names give the same answer when asked for.
 */
static void test_described_pass(void)
{
    g_autoptr(QList) configurations =
        sgi_select_configurations(none, g_test_slow());
    g_autoptr(GHashTable) sized = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, NULL);
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));
        QDict *found = qdict_get_qdict(c, "configuration");

        g_test_message("%s", qdict_get_str(c, "id"));
        check_requirements(found);
        /* The processor alone decides which memory sizes a board takes. */
        if (g_hash_table_add(sized, g_strdup_printf("%s %s",
                qdict_get_str(c, "machine"),
                qdict_get_str(found, "processor"))) || g_test_slow()) {
            check_memory_sizes(c);
        }
        if (qdict_haskey(found, "modules")) {
            g_autoptr(QDict) written = qdict_new();
            g_autoptr(QDict) answer = NULL;

            check_numbering(found);
            check_slot_modules(found);
            qdict_put_str(written, "machine", qdict_get_str(c, "machine"));
            qdict_put_str(written, "processor",
                          qdict_get_str(found, "processor"));
            qdict_put(written, "modules",
                      qobject_ref(qdict_get_qlist(found, "modules")));
            qdict_put(written, "cables",
                      qobject_ref(qdict_get_qlist(found, "cables")));
            answer = sgi_check(none, written);
            g_assert_true(qobject_is_equal(
                QOBJECT(qdict_get_qdict(answer, "configuration")),
                QOBJECT(found)));
        }
    }
}

typedef struct Problem {
    const char *arguments;
    const char *code;       /* NULL when the machine would build */
    const char *part;
    const char *message;    /* where the wording is what matters */
} Problem;

static void check_problems(const Problem *cases, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        g_autoptr(QDict) arguments = from_json(cases[i].arguments);
        g_autoptr(QDict) answer = sgi_check(none, arguments);
        QList *problems = qdict_get_qlist(answer, "problems");
        QDict *problem = qobject_to(QDict, qlist_peek(problems));

        g_test_message("%s", cases[i].arguments);
        g_assert_cmpuint(qlist_size(problems), ==, cases[i].code ? 1 : 0);
        g_assert_cmpint(qdict_haskey(answer, "configuration"), ==, !problem);
        if (problem) {
            g_assert_cmpstr(qdict_get_str(problem, "code"), ==,
                            cases[i].code);
            g_assert_cmpstr(qdict_get_str(problem, "part"), ==,
                            cases[i].part);
            g_assert_cmpstr(qdict_get_str(problem, "message"), !=, "");
            if (cases[i].message) {
                g_assert_cmpstr(qdict_get_str(problem, "message"), ==,
                                cases[i].message);
            }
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
        { "{'machine':'origin300','population':[3]}", "population", "0" },
        { "{'machine':'octane','smp':3}", "population", "3" },
        { "{'machine':'octane','smp':0}", "population", "0" },
        { "{'machine':'octane','nodes':0}", "population", "0" },
        { "{'machine':'octane','processor':''}", "processor", "" },
        /* No one-processor IP59 node board is known. */
        { "{'machine':'tezro','smp':1,'processor':'r16000-1000mhz-16mb'}",
          "population", "1" },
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
        { "{'machine':'origin2000-rack',"
          "'graphics':[{'slot':'io2-pci-1','family':'psitech',"
          "'product':'rad4-km'}]}", "graphics-slot", "io2-pci-1" },
        { "{'machine':'origin2000-rack',"
          "'graphics':[{'slot':'io2-pci-1','family':'psitech',"
          "'product':'rad4-km'}],'boards':[{'slot':'io2',"
          "'product':'pci-carrier'}]}", NULL },
        /* One node board leaves half the rack's XIO slots without a Hub. */
        { "{'machine':'onyx2-rack','population':[2],'boards':[{'slot':'io12',"
          "'product':'menet'}]}", "board-slot", "io12" },
        { "{'machine':'onyx2-rack','boards':[{'slot':'io12',"
          "'product':'menet'}]}", NULL },
        /* A module not fitted in the topology's first population. */
        { "{'machine':'origin200','processor':'r12000-270mhz-4mb'}", NULL },
        { "{'machine':'octane'}", NULL },
    };

    static const Problem ia64[] = {
        { "{'machine':'altix330','smp':3}", "population", "3" },
        { "{'machine':'altix4700','nodes':2}", "population", "2" },
        { "{'machine':'altix450','nodes':3}", NULL },
        { "{'machine':'altix450','nodes':2,'smp':8}", "population", "8" },
        /* A ring closes over two to eight modules; more need a router. */
        { "{'machine':'altix350','modules':["
          "{'type':'altix350-module','at':'1'},"
          "{'type':'altix350-module','at':'2'},"
          "{'type':'altix350-module','at':'3'}]}", NULL },
        { "{'machine':'altix350','modules':["
          "{'type':'altix350-module','at':'1'},"
          "{'type':'c-brick','at':'001c04'}]}", "module", "001c04" },
        /* An SN2 module's number has six bits too. */
        { "{'machine':'altix350','modules':["
          "{'type':'altix350-module','at':'36'},"
          "{'type':'altix350-module','at':'62'}]}", NULL },
        { "{'machine':'altix350','modules':["
          "{'type':'altix350-module','at':'36'},"
          "{'type':'altix350-module','at':'63'}]}", "module", "63" },
    };

    check_problems(any, G_N_ELEMENTS(any));
    if (g_str_equal(qtest_get_arch(), "ia64")) {
        check_problems(ia64, G_N_ELEMENTS(ia64));
    }
    if (g_str_equal(qtest_get_arch(), "mips64")) {
        check_problems(mips64, G_N_ELEMENTS(mips64));
    }
}

#define C(at) "{'type':'c-brick','at':'" at "'}"
#define I14 "{'type':'i-brick','at':'001i14'}"
#define R20 "{'type':'r-brick-six-port','at':'001r20'}"
#define O3200(modules, cables) "{'machine':'origin3200','modules':[" modules \
    "],'cables':[" cables "]}"
#define CABLE(a, b) "{'ends':['" a "','" b "']}"
#define RACK5(type) "{'type':'" type "','at':'1'},{'type':'" type "'," \
    "'at':'2'},{'type':'" type "','at':'3'},{'type':'" type "'," \
    "'at':'4'},{'type':'" type "','at':'5'}"

/* Which module, port or cable of a composition is wrong. */
static void test_composition_problems(void)
{
    static const Problem cases[] = {
        { "{'machine':'octane','modules':[" C("001c04") "]}", "module",
          "octane" },
        { "{'machine':'origin3200','modules':[{'type':'q-brick',"
          "'at':'001q04'}]}", "module", "001q04" },
        { "{'machine':'origin3200','modules':[{'type':'c-brick','at':'4'}]}",
          "module", "4" },
        { "{'machine':'origin3200','modules':[" C("001c04") "," C("001c04")
          "," I14 "]}", "module", "001c04" },
        { "{'machine':'origin3200','modules':[" I14 "]}", "module", "0" },
        { "{'machine':'origin3200','modules':[{'type':'c-brick',"
          "'at':'001c04','nodes':[4,4]}]}", "module", "001c04" },
        { "{'machine':'origin3200','modules':[{'type':'c-brick',"
          "'at':'001c04','nodes':[3]}]}", "population", "001c04" },
        { "{'machine':'origin3200','smp':8,'modules':[" C("001c04") ","
          I14 "]}", "population", "4" },
        /* One C-brick has one XIO port. */
        { "{'machine':'origin3200','modules':[" C("001c04") "," I14 ","
          "{'type':'p-brick','at':'001p11'}]}", "cable", "001p11/a" },
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/link", "001c07/link") ","
                CABLE("001c04/xio", "001i14/c")), "cable", "001i14/c" },
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/link", "001c09/link")), "cable",
          "001c09/link" },
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/link", "001c07/link") ","
                CABLE("001c04/link", "001c07/link") ","
                CABLE("001c04/xio", "001i14/a")), "cable", "001c04/link" },
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/link", "001i14/a")), "cable",
          "001c04/link-001i14/a" },
        /* An R-brick takes a C-brick on ports 2 to 5 only, and only four. */
        { O3200(C("001c04") "," C("001c07") "," R20 "," I14,
                CABLE("001c04/link", "001r20/1") ","
                CABLE("001c07/link", "001r20/2") ","
                CABLE("001c04/xio", "001i14/a")), "cable",
          "001c04/link-001r20/1", "port 1 of the r-brick-six-port at 001r20 "
          "takes no c-brick; the one at 001c04 goes on a port of 2, 3, 4, 5" },
        { "{'machine':'origin300','modules':["
          "{'type':'origin300-module','at':'1'},"
          "{'type':'origin300-module','at':'4'},"
          "{'type':'pci-expansion-module','at':'2'},"
          "{'type':'numalink-module','at':'3'}],'cables':["
          CABLE("1/link", "3/1") "," CABLE("4/link", "3/4") ","
          CABLE("2/link", "3/6") "]}", "cable", "2/link-3/6" },
        /* What the composed machines do not model. */
        { "{'machine':'origin300','modules':["
          "{'type':'origin300-module','at':'1'},"
          "{'type':'pci-expansion-module','at':'2'},"
          "{'type':'pci-expansion-module','at':'3'}]}", "module", "3",
          "SGI fits at most as many PCI expansion modules as compute "
          "modules, and origin300 has 1" },
        { "{'machine':'origin3200','modules':[" C("001c04")
          ",{'type':'cx-brick','at':'001c07'}," I14 "]}", "module",
          "001c07" },
        { "{'machine':'origin300','modules':["
          "{'type':'origin300-module','at':'1'},"
          "{'type':'origin300-module','at':'2'},"
          "{'type':'origin300-module','at':'3'},"
          "{'type':'numalink-module','at':'4'}],'cables':["
          CABLE("1/link", "4/1") "," CABLE("2/link", "4/6") ","
          CABLE("3/link", "4/2") "]}", NULL },
        { "{'machine':'origin300','modules':["
          "{'type':'origin300-module','at':'1'},"
          "{'type':'origin300-module','at':'2'},"
          "{'type':'numalink-module','at':'3'},"
          "{'type':'numalink-module','at':'4'}]}", "module", "4" },
        { "{'machine':'origin300','smp':36}", "population", "36" },
        /* Both of a G-brick's pipes are cabled. */
        { O3200(C("001c04") "," I14 ",{'type':'g-brick','at':'001g20'}",
                CABLE("001c04/xio", "001i14/a") ","
                CABLE("001i14/b", "001g20/pipe0")), "cable",
          "001g20/pipe1" },
        { "{'machine':'origin3200','modules':[" C("001c04") "," R20 ","
          I14 "]}", "module", "001r20" },
        /* The board with the console has a processor. */
        { "{'machine':'origin3200','modules':[{'type':'c-brick',"
          "'at':'001c04','nodes':[0]}," C("001c07") "," I14 "]}",
          "population", "001c04" },
        /* An IX-brick hosts no graphics pipe. */
        { O3200(C("001c04") ",{'type':'ix-brick','at':'001i14'},"
                "{'type':'g-brick','at':'001g20'}",
                CABLE("001c04/xio", "001i14/a") ","
                CABLE("001i14/b", "001g20/pipe0")), "cable",
          "001i14/b-001g20/pipe0" },
        { "{'machine':'origin3200','modules':[" C("001c04") "," C("001c07")
          "," C("001c10") "," C("001c21") "," C("001c24") "," C("001c27")
          "," R20 "," I14 "]}", "module", "001c24",
          "6 C-bricks need 2 R-bricks, not 1: each takes four" },
        /* A C-brick, and an I-brick, no cable reaches. */
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/xio", "001i14/a")), "cable", "001c07" },
        { O3200(C("001c04") "," C("001c07") "," I14,
                CABLE("001c04/link", "001c07/link")), "cable", "001i14" },
        /* The PROM has no number for rack 39 or unit 64, nor an L1 for 63. */
        { "{'machine':'origin3200','modules':[" C("039c04") "," I14 "]}",
          "module", "039c04" },
        { "{'machine':'origin3900','modules':[{'type':'cx-brick',"
          "'at':'001c61'}," I14 "]}", "module", "001c61" },
        { "{'machine':'origin3200','modules':[" C("001c63") "," I14 "]}",
          "module", "001c63" },
        /* No cables at all are not the standard ones. */
        { O3200(C("001c04") "," I14, ""), "cable", "001i14" },
        { "{'machine':'origin2000-rack','cables':[]}", NULL },
        /* A Cx-brick's four node boards take the units from its own up. */
        { "{'machine':'origin3900','modules':[{'type':'cx-brick',"
          "'at':'001c07'},{'type':'cx-brick','at':'001c10'}," I14 "]}",
          "module", "001c10" },
        /* A Cx-brick's L1 knows one I/O brick. */
        { "{'machine':'origin3900','modules':[{'type':'cx-brick',"
          "'at':'001c07'}," I14 ",{'type':'px-brick','at':'001p18'}]}",
          "cable", "001p18/a", "no C-brick or Cx-brick is left for 001p18/a" },
        { "{'machine':'origin3900','modules':[{'type':'cx-brick',"
          "'at':'001c07'}," I14 ",{'type':'px-brick','at':'001p18'}],"
          "'cables':[" CABLE("001c07/xio0", "001i14/a") ","
          CABLE("001c07/xio2", "001p18/a") "]}", "cable",
          "001c07/xio2-001p18/a", "the cx-brick at 001c07 has an I/O brick; "
          "how its L1 numbers a second is not known" },
        { "{'machine':'origin3900','modules':[{'type':'cx-brick',"
          "'at':'001c07'},{'type':'cx-brick','at':'001c20'}," I14
          ",{'type':'px-brick','at':'001p24'}]}", NULL },
        /* A machine modelled as one module takes that one, written out. */
        { "{'machine':'origin2000-rack','modules':[{'type':'origin2000',"
          "'at':'1','nodes':[2,1]}]}", NULL },
        { "{'machine':'origin2000-deskside','modules':["
          "{'type':'origin2000','at':'1'},{'type':'origin2000','at':'2'}]}",
          "module", "2" },
        /* Racks hold several, joined by the routers two node boards bring. */
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'7','nodes':[2,2,1]},"
          "{'type':'origin2000','at':'9','nodes':[1,1]}]}", NULL },
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'1','nodes':[2]},"
          "{'type':'origin2000','at':'2'}]}", "module", "1",
          "these modules have no standard cabling: the one at 1 has no "
          "routers, which take two node boards; list the cables" },
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'1','nodes':[2]},"
          "{'type':'origin2000','at':'2'}],'cables':["
          CABLE("1/r1-link1", "2/r1-link1") "]}", "cable", "1/r1-link1" },
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'0'},{'type':'origin2000','at':'2'}]}",
          "module", "0" },
        { "{'machine':'onyx2-rack','modules':[" RACK5("onyx2") "]}",
          "module", "1", "these modules have no standard cabling: no SGI "
          "drawing found has 5 modules; list the cables" },
        { "{'machine':'origin2000-rack','modules':[" RACK5("origin2000") ","
          RACK5("origin2000") "]}", "module", "10", "origin2000-rack takes "
          "at most 8 modules, not 10: SGI joins more through a Cray Router, "
          "whose own cabling has not been found yet" },
        { "{'machine':'origin3800','modules':[" C("001c04") "," C("001c07")
          "," I14 ",{'type':'r-brick','at':'001r19'},{'type':'repeat-router',"
          "'at':'001r22'}],'cables':[]}", "module", "001r22",
          "SGI fits a repeat-router only above 64 node boards, and origin3800 "
          "has 2" },
        { "{'machine':'onyx2-rack','smp':8,'modules':[{'type':'onyx2',"
          "'at':'1','nodes':[2,2]}]}", "population", "2:2" },
        { "{'machine':'origin350','modules':[{'type':'onyx350','at':'1'}]}",
          "module", "1" },
        /* An L1 can be given 62 at most, an Origin 2000 module any byte. */
        { "{'machine':'origin350','modules':[{'type':'origin350','at':'1'},"
          "{'type':'origin350','at':'63'}]}", "module", "63" },
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'18'},"
          "{'type':'origin2000','at':'255'}]}", NULL },
        { "{'machine':'origin2000-rack','modules':["
          "{'type':'origin2000','at':'1'},"
          "{'type':'origin2000','at':'256'}]}", "module", "256" },
        /* Origin 350 modules join in a pair or by one NUMAlink module. */
        { "{'machine':'origin350','modules':[{'type':'origin350','at':'1'},"
          "{'type':'origin350','at':'2'}]}", NULL },
        { "{'machine':'onyx350','modules':[{'type':'onyx350','at':'1'},"
          "{'type':'onyx350','at':'2'},{'type':'onyx350','at':'3'}]}",
          "module", "1", "these modules have no standard cabling: 3 compute, "
          "0 expansion and 0 router modules; list the cables" },
        { "{'machine':'tezro-rack','modules':[{'type':'tezro','at':'1'},"
          "{'type':'tezro','at':'2'}]}", "module", "2",
          "tezro-rack of more than one module is not modelled: its second "
          "enclosure has no processors and no IO9" },
    };

    check_problems(cases, G_N_ELEMENTS(cases));
}
#undef C
#undef I14

/* An L1 can number 256 modules' boards apart, and no more. */
static void test_most_modules(void)
{
    g_autoptr(QDict) asked = from_json("{'machine':'origin3800','smp':512}");
    g_autoptr(QDict) answer = sgi_check(none, asked);
    QList *modules = qdict_get_qlist(qdict_get_qdict(answer, "configuration"),
                                     "modules");
    unsigned int first;

    qdict_put(asked, "modules", qobject_ref(modules));
    first = qlist_size(modules);
    for (unsigned int n = first; n < 257; n++) {
        unsigned int place = n - first;
        g_autofree char *at = g_strdup_printf(
            "%up%02u", 101 + place / 8 % 4 + place / 32 * 10,
            10 + place % 8 * 4);
        g_autoptr(QDict) result = NULL;
        QDict *brick = qdict_new();

        qdict_put_str(brick, "type", "p-brick");
        qdict_put_str(brick, "at", at);
        qlist_append(modules, brick);
        if (n < 255) {
            continue;
        }
        result = sgi_check(none, asked);
        if (n == 255) {
            g_assert_true(qdict_haskey(result, "configuration"));
        } else {
            g_assert_cmpstr(qdict_get_str(qobject_to(QDict, qlist_peek(
                qdict_get_qlist(result, "problems"))), "message"), ==,
                "origin3800 takes at most 256 modules, not 257");
        }
    }
}

/* A Cx-brick may be the 100th module and not the 101st. */
static void test_cx_brick_place(void)
{
    for (unsigned int before = 99; before <= 100; before++) {
        g_autoptr(GString) modules = g_string_new(NULL);
        g_autoptr(GString) cables = g_string_new(NULL);
        g_autofree char *last = g_strdup("001c07/1"), *text = NULL;
        g_autoptr(QDict) asked = NULL, result = NULL;

        /* A chain of routers from the Cx-brick, which is listed last. */
        for (unsigned int n = 0; n < before; n++) {
            g_autofree char *at = g_strdup_printf(
                "%ur%02u", 101 + n / 8 % 4 + n / 32 * 10, 10 + n % 8 * 4);

            g_string_append_printf(modules, "{'type':'metarouter',"
                                   "'at':'%s'},", at);
            g_string_append_printf(cables, ",{'ends':['%s','%s/1']}",
                                   last, at);
            g_free(last);
            last = g_strdup_printf("%s/2", at);
        }
        text = g_strdup_printf("{'machine':'origin3900','modules':[%s"
                               "{'type':'cx-brick','at':'001c07'},"
                               "{'type':'i-brick','at':'001i16'}],"
                               "'cables':[{'ends':['001c07/xio0',"
                               "'001i16/a']}%s]}", modules->str, cables->str);
        asked = from_json(text);
        result = sgi_check(none, asked);
        if (before == 99) {
            g_assert_true(qdict_haskey(result, "configuration"));
        } else {
            g_assert_cmpstr(qdict_get_str(qobject_to(QDict, qlist_peek(
                qdict_get_qlist(result, "problems"))), "message"), ==,
                "the cx-brick at 001c07 must be among the first 100 modules");
        }
    }
}

/* The standard cables of what @asked names, joined by "; ". */
static char *standard_cables(const char *asked)
{
    g_autoptr(QDict) arguments = from_json(asked);
    g_autoptr(QDict) answer = sgi_check(none, arguments);
    QDict *found = qdict_get_qdict(answer, "configuration");
    GString *text = g_string_new(NULL);
    const QListEntry *e;

    g_assert_nonnull(found);
    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "cables"), e) {
        QList *ends = qdict_get_qlist(qobject_to(QDict, qlist_entry_obj(e)),
                                      "ends");
        const QListEntry *first = qlist_first(ends);

        g_string_append_printf(text, "%s %s; ",
            qstring_get_str(qobject_to(QString, qlist_entry_obj(first))),
            qstring_get_str(qobject_to(QString,
                                       qlist_entry_obj(qlist_next(first)))));
    }
    return g_string_free(text, false);
}

/* The standard cabling is the same wherever the NUMAlink module is listed. */
static void test_router_order(void)
{
    static const struct {
        const char *machine, *type, *cables;
    } cases[] = {
        { "origin300", "origin300-module", "1/link 4/1; 2/link 4/6; "
          "3/link 4/7; " },
        { "origin350", "origin350", "1/link 4/6; 2/link 4/7; 3/link 4/8; " },
        { "onyx350", "onyx350", "1/link 4/6; 2/link 4/7; 3/link 4/8; " },
    };
    const char *const router = "{'type':'numalink-module','at':'4'}";

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases) * 2; i++) {
        const char *type = cases[i / 2].type;
        bool last = i % 2;
        g_autofree char *modules = g_strdup_printf(
            "{'type':'%s','at':'1'},{'type':'%s','at':'2'},"
            "{'type':'%s','at':'3'}", type, type, type);
        const char *first = last ? modules : router;
        const char *second = last ? router : modules;
        g_autofree char *asked = g_strdup_printf(
            "{'machine':'%s','modules':[%s,%s]}", cases[i / 2].machine,
            first, second);
        g_autofree char *cables = standard_cables(asked);

        g_test_message("%s", asked);
        g_assert_cmpstr(cables, ==, cases[i / 2].cables);
    }
}

/* The exact payload every IP35 machine's -bios must be. */
#define IP35_PROM_SIZE 1476264

/* The processors on each node board, as "4-2-0". */
static char *population_text(QDict *c)
{
    GString *text = g_string_new(NULL);
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(c, "population"), e) {
        g_string_append_printf(text, "%s%" PRId64, text->len ? "-" : "",
            qnum_get_int(qobject_to(QNum, qlist_entry_obj(e))));
    }
    return g_string_free(text, false);
}

/* Start -M @options with no -smp and count its processors. */
static void assert_processors(const char *options, unsigned int count)
{
    off_t size = g_str_has_prefix(options, "origin200") ? 1 * MiB :
                 g_str_has_prefix(options, "altix350") ? 6 * MiB :
                 IP35_PROM_SIZE;
    g_autofree char *prom = NULL;
    g_autoptr(QDict) cpus = NULL;
    QTestState *qts;
    int fd = g_file_open_tmp("sgi-prom-XXXXXX", &prom, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, size), ==, 0);
    close(fd);
    g_test_message("%s", options);
    qts = qtest_initf("-M %s -bios %s -nodefaults -S", options, prom);
    cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    g_assert_cmpuint(qlist_size(qdict_get_qlist(cpus, "return")), ==, count);
    qtest_quit(qts);
    unlink(prom);
}

/* Machines no standard size covers are built as asked for. */
static void test_compositions_build(void)
{
    static const struct {
        const char *options, *population, *smp, *memory;
        unsigned int cables, io_bricks;
        bool no_usb;
    } cases[] = {
        /* Six C-bricks: four on the first R-brick, two on the second. */
        { "origin3800" SGI_MODULE(0, "c-brick", "001c10")
          SGI_MODULE(1, "c-brick", "001c13") SGI_MODULE(2, "c-brick", "001c16")
          SGI_MODULE(3, "c-brick", "001c21") SGI_MODULE(4, "c-brick", "001c24")
          SGI_MODULE(5, "c-brick", "001c29") SGI_MODULE(6, "i-brick", "001i14")
          SGI_MODULE(7, "r-brick", "001r19") SGI_MODULE(8, "r-brick", "001r27"),
          "4-4-4-4-4-4", "24", "3072", 9, 1 },
        { "origin3400,population=4:2:4:2", "4-2-4-2", "12", "2048",
          5, 1 },
        /* A C-brick with memory and no processors. */
        { "origin3400" SGI_MODULE(0, "c-brick", "001c04")
          SGI_MODULE(1, "c-brick", "001c07") ",modules.1.nodes.0=0"
          SGI_MODULE(2, "i-brick", "001i16") SGI_MODULE(3, "r-brick", "001r20"),
          "4-0", "4", "1024", 3, 1 },
        /* Bricks of PIC bridges beside each other. */
        { "origin3400" SGI_MODULE(0, "c-brick", "001c04")
          SGI_MODULE(1, "c-brick", "001c07") SGI_MODULE(2, "c-brick", "001c10")
          SGI_MODULE(3, "i-brick", "001i16")
          SGI_MODULE(4, "px-brick", "001p24")
          SGI_MODULE(5, "px-brick", "001p28")
          SGI_MODULE(6, "r-brick", "001r20"),
          "4-4-4", "12", "1536", 6, 3 },
        { "origin3200" SGI_MODULE(0, "c-brick", "001c04")
          SGI_MODULE(1, "c-brick", "001c07")
          SGI_MODULE(2, "ix-brick", "001i14")
          SGI_MODULE(3, "px-brick", "001p18"),
          "4-4", "8", "1024", 3, 2, true },
        /* A second and a third I/O brick on a machine of three C-bricks. */
        { "origin3400" SGI_MODULE(0, "c-brick", "001c04")
          SGI_MODULE(1, "c-brick", "001c07") SGI_MODULE(2, "c-brick", "001c10")
          SGI_MODULE(3, "i-brick", "001i16") SGI_MODULE(4, "p-brick", "001p24")
          SGI_MODULE(5, "x-brick", "001x28") SGI_MODULE(6, "r-brick", "001r20"),
          "4-4-4", "12", "1536", 6, 3 },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *prom = NULL;
        g_autofree char *usb = NULL;
        QTestState *qts;
        g_autoptr(QDict) cpus = NULL;
        int fd = g_file_open_tmp("sgi-prom-XXXXXX", &prom, NULL);

        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(ftruncate(fd, IP35_PROM_SIZE), ==, 0);
        close(fd);
        if (strstr(cases[i].options, "modules")) {
            g_autoptr(QDict) asked =
                sgi_composition_arguments(cases[i].options);
            g_autoptr(QDict) answer = sgi_check(none, asked);
            QDict *found = qdict_get_qdict(answer, "configuration");
            g_autofree char *population = NULL;
            unsigned int io_bricks = 0;
            const QListEntry *e;

            g_assert_nonnull(found);
            population = population_text(found);
            g_assert_cmpstr(population, ==, cases[i].population);
            g_assert_cmpuint(qlist_size(qdict_get_qlist(found, "cables")), ==,
                             cases[i].cables);
            QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "modules"), e) {
                const char *type = qdict_get_str(
                    qobject_to(QDict, qlist_entry_obj(e)), "type");

                io_bricks += !g_str_equal(type, "c-brick") &&
                             !g_str_has_prefix(type, "r-brick");
            }
            g_assert_cmpuint(io_bricks, ==, cases[i].io_bricks);
            g_assert_cmpint(qdict_get_bool(found, "usb-input"), ==,
                            !cases[i].no_usb);
        }
        qts = qtest_initf("-M %s -smp %s -m %s -bios %s -nodefaults -S",
                          cases[i].options, cases[i].smp, cases[i].memory,
                          prom);
        cpus = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
        g_assert_cmpuint(qlist_size(qdict_get_qlist(cpus, "return")), ==,
                         atoi(cases[i].smp));
        usb = qtest_hmp(qts, "info usb");
        g_assert_cmpint(!strstr(usb, "not enabled"), ==, !cases[i].no_usb);
        qtest_quit(qts);
        unlink(prom);
    }
}

/* An -M value for the bricks at @locations, separated by spaces. */
static char *bricks_at(const char *machine, const char *locations)
{
    g_auto(GStrv) at = g_strsplit(locations, " ", -1);
    GString *options = g_string_new(machine);

    for (unsigned int i = 0; at[i]; i++) {
        g_string_append_printf(options, ",modules.%u.type=%s,modules.%u.at=%s",
                               i, g_str_has_suffix(at[i], "r38") ?
                               "metarouter" : at[i][3] == 'c' ? "c-brick" :
                               at[i][3] == 'i' ? "i-brick" : "r-brick",
                               i, at[i]);
    }
    return g_string_free(options, false);
}

/* Where bricks may be with no cables listed, checked and launched. */
static void test_brick_locations(void)
{
#define RACK(n) n "c10 " n "r19 " n "r27 "
#define UNCABLED(why) "these modules have no standard cabling: " why \
    "; list the cables"
    static const struct {
        const char *at, *message;
    } cases[] = {
        { RACK("001") RACK("002") "101i20", NULL },
        /* Not the racks the standard cabling is drawn for. */
        { RACK("001") RACK("003") "101i20",
          UNCABLED("2 racks need R-bricks in rack 002") },
        { RACK("001") RACK("011") "101i20",
          UNCABLED("2 racks need R-bricks in rack 002") },
        { RACK("001") RACK("008") "101i20",
          UNCABLED("2 racks need R-bricks in rack 002") },
        { RACK("001") RACK("002") RACK("003") RACK("004") RACK("005")
          RACK("006") RACK("007") RACK("008")
          "002r38 003r38 012r38 013r38 101i20",
          UNCABLED("8 racks need R-bricks in rack 011") },
        /* A compute rack takes an I-brick, and an I/O rack a C-brick. */
        { "001c10 001i20", NULL },
        { "101c10 101i20", NULL },
        { "001c40 001i62", NULL },
        { "001c62 001i40", NULL },
        { "001c63 001i14", "001c63 is not a module number" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *options = bricks_at("origin3800", cases[i].at);
        g_autoptr(QDict) asked = sgi_composition_arguments(options);
        g_autoptr(QDict) answer = sgi_check(none, asked);
        QDict *problem = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(answer, "problems")));

        g_test_message("%s", cases[i].at);
        if (cases[i].message) {
            const char *args[] = {
                qtest_qemu_binary(NULL), "-M", options, "-nodefaults",
                "-display", "none", "-S", "-qmp", "stdio", "-accel", "qtest",
                NULL,
            };

            g_assert_nonnull(problem);
            g_assert_cmpstr(qdict_get_str(problem, "message"), ==,
                            cases[i].message);
            assert_launch_rejected(args, cases[i].message);
        } else {
            g_assert_null(problem);
            assert_processors(options, strstr(cases[i].at, "002") ? 8 : 4);
        }
    }
#undef RACK
#undef UNCABLED
}

/* The standard repeat routers pass; one that has lost a cable does not. */
static void test_repeater_pairs(void)
{
    g_autoptr(QDict) asked = from_json("{'machine':'origin3800','smp':416}");
    g_autoptr(QDict) standard = sgi_check(none, asked);
    QDict *found = qdict_get_qdict(standard, "configuration");
    g_autoptr(QList) kept = qlist_new();
    g_autoptr(QDict) answer = NULL;
    const char *lost = NULL;
    const QListEntry *e, *end;

    g_assert_nonnull(found);
    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "cables"), e) {
        QDict *cable = qobject_to(QDict, qlist_entry_obj(e));
        const char *repeater = NULL;

        QLIST_FOREACH_ENTRY(qdict_get_qlist(cable, "ends"), end) {
            const char *name = qstring_get_str(
                qobject_to(QString, qlist_entry_obj(end)));

            repeater = g_str_has_prefix(name, "004r38/") ? name : repeater;
        }
        if (repeater && !lost) {
            lost = repeater;
        } else {
            qlist_append(kept, qobject_ref(cable));
        }
    }
    g_assert_nonnull(lost);
    qdict_put(asked, "modules", qobject_ref(qdict_get_qlist(found, "modules")));
    qdict_put(asked, "cables", qobject_ref(kept));
    answer = sgi_check(none, asked);
    g_assert_nonnull(strstr(
        qdict_get_str(qobject_to(QDict, qlist_peek(
            qdict_get_qlist(answer, "problems"))), "message"),
        "of the repeat-router at 004r38 go to the same port of two "
        "routers"));
}

/* With no -smp, the processors are those of the rest of the selection. */
static void test_processors_follow(void)
{
    static const struct {
        const char *arch, *machine;
        unsigned int processors;
    } cases[] = {
        { "mips64", "origin3400" SGI_MODULE(0, "c-brick", "001c04")
          SGI_MODULE(1, "i-brick", "001i16") ",modules.0.nodes.0=2", 2 },
        /* The least memory: a builder cannot reserve the default. */
        { "mips64", "origin3800,nodes=8 -m 4096", 32 },
        { "mips64", "origin3400,population=4:2:4:2 -m 2048", 12 },
        /* Here the default is the one processor that -smp 1 asks for. */
        { "mips64", "origin200" SGI_MODULE(0, "origin200-module", "1")
          SGI_MODULE(1, "origin200-module", "2"), 4 },
        { "ia64", "altix350" SGI_MODULE(0, "altix350-module", "1"), 2 },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        if (g_str_equal(cases[i].arch, qtest_get_arch())) {
            assert_processors(cases[i].machine, cases[i].processors);
        }
    }
}

/*
 * The selection properties of a machine type that is one fixed unit: each
 * value is checked, though there is only one of most.
 */
static void test_selection_refused(void)
{
    static const struct {
        const char *arch, *machine, *smp, *message;
    } cases[] = {
        { "mips64", "octane,nodes=2", "1", "takes 1 node board, not 2" },
        { "mips64", "octane,nodes=0", "1", "nodes must be at least 1" },
        { "mips64", "octane,processor=", "1", "takes no processor ''" },
        { "mips64", "origin200" SGI_MODULE(0, "origin200-module", "1")
          SGI_MODULE(1, "origin200-module", "2"), "1", "not the 1 asked for" },
        { "mips64", "octane,population=1:1", "2",
          "octane takes no population '1:1'" },
        { "mips64", "octane,population=2", "1",
          "population '2' is 2 processors on 1 node board" },
        { "mips64", "octane,processor=r5000-200mhz-1mb", "1",
          "takes no processor 'r5000-200mhz-1mb'" },
        { "mips64", "indigo,population=2", "1",
          "population '2' is 2 processors on 1 node board" },
        { "mips64", "octane,population=02", "2",
          "population '02' is not the processors on each node board" },
        { "mips64", "origin200,population=02", "2",
          "population '02' is not the processors on each node board" },
        { "mips64", "fuel" SGI_MODULE(0, "c-brick", "001c04"), "1",
          "Property 'fuel-machine.modules' not found" },
        { "mips64", "tezro" SGI_MODULE(0, "c-brick", "001c04"), "4",
          "tezro takes no module 'c-brick'; it takes tezro" },
        { "mips64", "onyx2-deskside" SGI_MODULE(0, "onyx2", "1")
          SGI_MODULE(1, "onyx2", "2"), "4",
          "onyx2-deskside of more than one module is not modelled" },
        { "mips64", "origin2000-rack" SGI_MODULE(0, "origin2000", "2"), "4",
          "the only module of origin2000-rack is at 1, not 2" },
        { "mips64", "origin2000-rack" SGI_MODULE(0, "origin2000", "1")
          ",cables.0.ends.0=1/0,cables.0.ends.1=1/1", "4",
          "origin2000-rack has no modules to cable together" },
        { "mips64", "origin3200" SGI_MODULE(0, "c-brick", "001x04"), "4",
          "001x04 is not the location of a c-brick" },
        { "mips64el", "magnum,nodes=1,memory.size=256M", "1",
          "does not take this much memory" },
        { "mips64el", "magnum,nodes=2", "1", "takes 1 node board, not 2" },
        { "ia64", "altix350,population=1", "2",
          "population '1' is 1 processor on 1 node board" },
        { "ia64", "altix350,population=x", "2",
          "population 'x' is not the processors on each node board" },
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

/* A blank image for @found's PROM, added to the options. */
static char *blank_prom(QDict *found, GString *machine, GString *devices)
{
    QDict *firmware = qobject_to(QDict, qlist_peek(
        qdict_get_qlist(found, "firmware")));
    char *prom;
    int fd = g_file_open_tmp("sgi-prom-XXXXXX", &prom, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, qdict_get_int(firmware, "size")), ==, 0);
    close(fd);
    if (qdict_haskey(firmware, "property")) {
        g_string_append_printf(machine, ",%s=%s",
                               qdict_get_str(firmware, "property"), prom);
    } else {
        g_string_append_printf(devices, " -bios %s", prom);
    }
    return prom;
}

/* The least memory @c takes: a builder cannot reserve some defaults. */
static void append_least_memory(GString *options, QDict *c)
{
    int64_t least = INT64_MAX;
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(qdict_get_qdict(c, "memory"),
                                        "accepted-mib"), e) {
        least = MIN(least, qnum_get_int(qobject_to(QNum, qlist_entry_obj(e))));
    }
    g_string_append_printf(options, " -m %" PRId64,
                           qdict_get_int(c, "nodes") * least);
}

/*
 * Start @c with a board in each slot, the @nth each slot lists, from the
 * description alone. Return whether any slot lists that many.
 */
static bool start_boards(QDict *c, unsigned int nth)
{
    QDict *found = qdict_get_qdict(c, "configuration");
    QList *slots = qdict_get_qlist(found, "board-slots");
    g_autoptr(GString) machine = g_string_new(qdict_get_str(c, "options"));
    g_autoptr(GString) devices = g_string_new(NULL);
    g_autoptr(QDict) arguments = NULL;
    g_autoptr(QDict) answer = NULL;
    g_autofree char *prom = NULL;
    QList *boards = qlist_new();
    const QListEntry *s, *p;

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
        return false;
    }
    arguments = qdict_clone_shallow(qdict_get_qdict(c, "arguments"));
    qdict_put(arguments, "boards", boards);
    answer = sgi_check(none, arguments);
    g_assert_true(qlist_empty(qdict_get_qlist(answer, "problems")));
    prom = blank_prom(found, machine, devices);
    append_least_memory(devices, c);
    qtest_quit(qtest_initf("-M %s -cpu %s -smp %" PRId64 " -nodefaults -S%s",
                           machine->str, qdict_get_str(c, "cpu"),
                           qdict_get_int(c, "smp"), devices->str));
    unlink(prom);
    return true;
}

/*
 * Every board described starts in every slot of the sizes this run checks, up
 * to two modules of a rack: a larger rack repeats their slots.
 */
static void test_boards_start(void)
{
    g_autoptr(QList) configurations =
        sgi_select_configurations(none, g_test_slow());
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal,
                                                       g_free, NULL);
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));

        if (qdict_haskey(qdict_get_qdict(c, "configuration"), "board-slots") &&
            qdict_get_bool(qdict_get_qdict(c, "processor"), "default") &&
            qdict_get_int(c, "nodes") <= 8 &&
            g_hash_table_add(seen, g_strdup_printf("%s %" PRId64,
                qdict_get_str(c, "name"), qdict_get_int(c, "nodes")))) {
            for (unsigned int nth = 0; start_boards(c, nth); nth++) {
                g_test_message("%s, board %u", qdict_get_str(c, "id"), nth);
            }
        }
    }
    g_assert_cmpuint(g_hash_table_size(seen), >, 0);
}

/*
 * Every I/O board port that takes a -serial is described, and where it is.
 * "info qtree" lists an IOC4's ports and an IOC3's records, and an Origin 200
 * or I-brick shows no more of its ports.
 */
static void test_module_serial_lines(void)
{
#define C2 SGI_MODULE(0, "c-brick", "001c04") SGI_MODULE(1, "c-brick", "001c07")
    static const struct {
        const char *machine;
        unsigned int smp, ports;
        /* One of them. */
        int serial;
        const char *name, *at;
    } cases[] = {
        { "origin2000-rack" SGI_MODULE(0, "origin2000", "1")
          SGI_MODULE(1, "origin2000", "2"), 16, 8,
          25, "ioc3-b-node4", "2" },
        { "onyx2-rack" SGI_MODULE(0, "onyx2", "1")
          SGI_MODULE(1, "onyx2", "2"), 16, 8,
          29, "ioc3-b-node4-record", "2" },
        { "origin200" SGI_MODULE(0, "origin200-module", "1")
          SGI_MODULE(1, "origin200-module", "2"), 4, 8,
          10, "ioc3-a-node1-record", "2" },
        { "origin3200" C2 SGI_MODULE(2, "i-brick", "001i14"), 8, 2,
          3, "ioc3-a-record", "001i14" },
        { "origin3200" C2 SGI_MODULE(2, "ix-brick", "001i14"), 8, 4,
          4, "ioc4-serial-3", "001i14" },
        { "origin3200" C2 SGI_MODULE(2, "ix-brick", "001i14")
          SGI_MODULE(3, "ix-brick", "001i20"), 8, 8,
          6, "ioc4-serial-0-node1", "001i20" },
        { "origin3200" C2 SGI_MODULE(2, "i-brick", "001i14")
          SGI_MODULE(3, "ix-brick", "001i20"), 8, 6,
          9, "ioc4-serial-3-node1", "001i20" },
    };
#undef C2

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(QDict) asked = sgi_composition_arguments(cases[i].machine);
        g_autoptr(QDict) answer = NULL;
        g_autoptr(GString) machine = g_string_new(cases[i].machine);
        g_autoptr(GString) options = g_string_new(NULL);
        g_autofree char *tree = NULL, *prom = NULL;
        QDict *c;
        const QListEntry *e;
        unsigned int ports = 0;
        uint64_t described = 0;
        bool found = false;
        QTestState *qts;

        qdict_put_int(asked, "smp", cases[i].smp);
        answer = sgi_check(none, asked);
        c = qdict_get_qdict(answer, "configuration");
        QLIST_FOREACH_ENTRY(qdict_get_qlist(c, "serial-lines"), e) {
            QDict *line = qobject_to(QDict, qlist_entry_obj(e));
            int64_t serial = qdict_get_try_int(line, "serial", -1);

            if (serial < 0) {
                continue;
            }
            described |= UINT64_C(1) << serial;
            ports += g_str_has_prefix(qdict_get_str(line, "name"), "ioc");
            if (serial == cases[i].serial) {
                g_assert_cmpstr(qdict_get_str(line, "name"), ==,
                                cases[i].name);
                g_assert_cmpstr(qdict_get_str(line, "at"), ==, cases[i].at);
                found = true;
            }
        }
        g_assert_true(found);
        g_assert_cmpuint(ports, ==, cases[i].ports);
        for (unsigned int line = 0; line < 48; line++) {
            g_string_append(options, " -serial null");
        }
        prom = blank_prom(c, machine, options);
        qts = qtest_initf("-M %s -smp %u -nodefaults -S%s", machine->str,
                          cases[i].smp, options->str);
        unlink(prom);
        tree = qtest_hmp(qts, "info qtree");
        qtest_quit(qts);
        for (unsigned int line = 0; line < 48; line++) {
            g_autofree char *label = g_strdup_printf("\"serial%u\"", line);

            g_assert_true(!strstr(tree, label) || described >> line & 1);
        }
    }
}

/* The console and default port are the PROM's; nothing else follows them. */
static void test_console_module(void)
{
#define C(n, at) SGI_MODULE(n, "c-brick", at)
#define I14 SGI_MODULE(2, "i-brick", "001i14")
#define LINK SGI_CABLE(0, "001c04/link", "001c07/link")
#define XIO(at) SGI_CABLE(1, at "/xio", "001i14/a")
    static const struct {
        const char *machine;
        unsigned int smp;
        const char *console, *first, *port;
    } cases[] = {
        { "origin300" SGI_MODULE(0, "origin300-module", "1")
          SGI_MODULE(1, "origin300-module", "2"), 4, "1", "1" },
        { "origin300" SGI_MODULE(0, "origin300-module", "10")
          SGI_MODULE(1, "origin300-module", "9"), 4, "9", "10" },
        { "origin350" SGI_MODULE(0, "origin350", "1")
          SGI_MODULE(1, "origin350", "2"), 8, "1", "1" },
        { "origin350" SGI_MODULE(0, "origin350", "2")
          SGI_MODULE(1, "origin350", "1"), 8, "1", "2" },
        { "origin3200" C(0, "001c04") C(1, "001c07") I14 LINK XIO("001c04"),
          8, "001c04", "001c04" },
        { "origin3200" C(0, "001c04") C(1, "001c07") I14 LINK XIO("001c07"),
          8, "001c07", "001c04" },
        { "origin3200" C(0, "001c07") C(1, "001c04") I14 LINK XIO("001c04"),
          8, "001c04", "001c07" },
        { "origin3200" C(0, "001c07") C(1, "001c04") I14 LINK XIO("001c07"),
          8, "001c07", "001c07" },
        /* The first module's: seen on these two, not checked on the rest. */
        { "origin2000-rack" SGI_MODULE(0, "origin2000", "2")
          SGI_MODULE(1, "origin2000", "1"), 16, "2", "2" },
        { "origin200" SGI_MODULE(0, "origin200-module", "2")
          SGI_MODULE(1, "origin200-module", "1"), 4, "2", "2" },
        { "onyx350" SGI_MODULE(0, "onyx350", "2")
          SGI_MODULE(1, "onyx350", "1"), 8, "2", "2" },
        /* Two I-bricks: the PROM boots from the one on its C-brick. */
        { "origin3200" C(0, "001c04") C(1, "001c07") I14
          SGI_MODULE(3, "i-brick", "001i17") LINK XIO("001c07")
          SGI_CABLE(2, "001c04/xio", "001i17/a"),
          8, "001c04", "001c04", "001i17" },
        { "origin3200" C(0, "001c04") C(1, "001c07")
          SGI_MODULE(2, "i-brick", "001i11") SGI_MODULE(3, "i-brick", "001i14")
          LINK SGI_CABLE(1, "001c07/xio", "001i11/a")
          SGI_CABLE(2, "001c04/xio", "001i14/a"),
          8, "001c04", "001c04", "001i14" },
        { "origin3200" C(0, "001c04") C(1, "001c07") I14
          SGI_MODULE(3, "i-brick", "001i17") LINK XIO("001c04")
          SGI_CABLE(2, "001c07/xio", "001i17/a"),
          8, "001c04", "001c04", "001i14" },
        /* Not started with a PROM, so the first port stays the default. */
        { "origin3200" C(0, "001c07") C(1, "001c04") I14
          SGI_MODULE(3, "i-brick", "001i17") LINK XIO("001c04")
          SGI_CABLE(2, "001c07/xio", "001i17/a"), 8, "001c07", "001c07" },
        { "origin3200" C(0, "001c04") C(1, "001c07") ",modules.1.nodes.0=0" I14
          SGI_MODULE(3, "i-brick", "001i17") LINK XIO("001c07")
          SGI_CABLE(2, "001c04/xio", "001i17/a"), 4, "001c04", "001c04" },
        { "origin3200" C(0, "001c04") ",modules.0.partition=1"
          C(1, "001c07") ",modules.1.partition=1" I14 LINK XIO("001c07"),
          8, "001c04", "001c04" },
        { "origin3200" C(0, "001c04") C(1, "001c07") ",modules.1.nodes.0=0" I14
          LINK XIO("001c07"), 4, "001c04", "001c04" },
        { "origin3200" C(0, "001c04") C(1, "001c07")
          SGI_MODULE(2, "ix-brick", "001i14") LINK XIO("001c07"),
          8, "001c04", "001c04" },
        { "altix350" SGI_MODULE(0, "altix350-module", "1")
          SGI_MODULE(1, "altix350-module", "2"), 4, "1", "1" },
        { "altix350" SGI_MODULE(0, "altix350-module", "2")
          SGI_MODULE(1, "altix350-module", "1"), 4, "1", "2" },
    };
#undef C
#undef I14
#undef LINK
#undef XIO
    bool sn2 = g_str_equal(qtest_get_arch(), "ia64");

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        const char *machine = cases[i].machine;
        const char *console = cases[i].console, *first = cases[i].first;
        g_autoptr(QDict) asked = sgi_composition_arguments(machine);
        g_autoptr(QDict) answer = NULL;
        const char *port = g_str_has_prefix(machine, "origin300") ||
                           g_str_has_prefix(machine, "origin350") ?
                           console : cases[i].port;
        const QListEntry *e;
        unsigned int consoles = 0, ports = 0, index = 0;

        if (g_str_has_prefix(machine, "altix") != sn2) {
            continue;
        }
        g_test_message("%s", machine);
        qdict_put_int(asked, "smp", cases[i].smp);
        answer = sgi_check(none, asked);
        QLIST_FOREACH_ENTRY(qdict_get_qlist(qdict_get_qdict(answer,
                            "configuration"), "serial-lines"), e) {
            QDict *line = qobject_to(QDict, qlist_entry_obj(e));
            const char *kind = qdict_get_str(line, "kind");

            if (!qdict_haskey(line, "serial")) {
                continue;
            }
            if (g_str_equal(kind, "console")) {
                g_assert_cmpstr(qdict_get_str(line, "at"), ==, console);
                consoles++;
            }
            if (!qdict_get_int(line, "serial")) {
                g_assert_cmpstr(qdict_get_str(line, "at"), ==, first);
                g_assert_cmpint(qdict_get_int(line, "node"), ==, 0);
                g_assert_cmpstr(kind, ==, g_str_equal(first, console) ?
                                "console" : "system-controller");
            }
        }
        g_assert_cmpuint(consoles, ==, 1);
        /* Where no other port is named, the first stays the default. */
        QLIST_FOREACH_ENTRY(qdict_get_qlist(qdict_get_qdict(answer,
                            "configuration"), "networks"), e) {
            QDict *net = qobject_to(QDict, qlist_entry_obj(e));

            g_assert_cmpint(qdict_get_int(net, "index"), ==, index);
            if (qdict_get_bool(net, "default")) {
                if (port) {
                    g_assert_cmpstr(qdict_get_str(net, "at"), ==, port);
                } else {
                    g_assert_cmpuint(index, ==, 0);
                }
                ports++;
            }
            index++;
        }
        g_assert_cmpuint(ports, ==, 1);
    }
}

/* Adds "LOCATION LOCAL-NAME" of each entry of @list, which no two share. */
static void add_local_names(GHashTable *found, const char *kind, QList *list)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(list, e) {
        QDict *entry = qobject_to(QDict, qlist_entry_obj(e));
        const char *at = qdict_get_try_str(entry, "at");

        g_assert_true(g_hash_table_add(found, g_strdup_printf(
            "%s %s %s", at ? at : "-", kind,
            qdict_get_str(entry, "local-name"))));
    }
}

static GHashTable *local_names(const char *options)
{
    g_autoptr(QDict) asked = sgi_composition_arguments(options);
    g_autoptr(QDict) answer = sgi_check(none, asked);
    QDict *c = qdict_get_qdict(answer, "configuration");
    GHashTable *found = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                              NULL);

    g_test_message("%s", options);
    g_assert_nonnull(c);
    add_local_names(found, "store", qdict_get_qlist(c, "stores"));
    add_local_names(found, "line", qdict_get_qlist(c, "serial-lines"));
    if (qdict_haskey(c, "board-slots")) {
        add_local_names(found, "slot", qdict_get_qlist(c, "board-slots"));
    }
    if (qdict_haskey(c, "graphics")) {
        add_local_names(found, "pipe", qdict_get_qlist(qdict_get_qdict(
                            c, "graphics"), "slots"));
    }
    return found;
}

/*
 * Whether only some modules of a type have the line @name is: the first alone
 * has the bring-up and MediaIO lines, and an L1 runs its firmware only on a
 * machine without an R-brick.
 */
static bool depends_on_machine(const char *name)
{
    static const char *const kinds[] = {
        " line bringup", " line mio-", " line l1-", " line l2-link",
    };

    for (unsigned int i = 0; i < G_N_ELEMENTS(kinds); i++) {
        if (strstr(name, kinds[i])) {
            return true;
        }
    }
    return false;
}

/* Every part in @one of a module that @two has too is in @two. */
static void check_same_names(GHashTable *one, GHashTable *two)
{
    g_autoptr(GHashTable) modules = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, NULL);
    GHashTableIter iter;
    gpointer name;

    g_hash_table_iter_init(&iter, two);
    while (g_hash_table_iter_next(&iter, &name, NULL)) {
        g_hash_table_add(modules, g_strndup(name, strcspn(name, " ")));
    }
    g_hash_table_iter_init(&iter, one);
    while (g_hash_table_iter_next(&iter, &name, NULL)) {
        g_autofree char *at = g_strndup(name, strcspn(name, " "));

        if (g_hash_table_contains(modules, at) && !depends_on_machine(name) &&
            !g_hash_table_contains(two, name)) {
            g_error("'%s' is gone", (char *)name);
        }
    }
}

/*
 * A part's location and local name are its own, and stay so when modules are
 * added, taken away or listed in another order.
 */
static void test_local_names(void)
{
#define CBRICK(n, at) SGI_MODULE(n, "c-brick", at)
#define IO(n, type, at) SGI_MODULE(n, type "-brick", at)
    static const struct {
        /* The first of each machine is what the rest are held to. */
        const char *options[6];
        /* Some of what it has. */
        const char *names[6];
    } cases[] = {
        { { "origin2000-rack" SGI_MODULE(0, "origin2000", "1")
            SGI_MODULE(1, "origin2000", "2"),
            "origin2000-rack" SGI_MODULE(0, "origin2000", "2")
            SGI_MODULE(1, "origin2000", "1"),
            "origin2000-rack" SGI_MODULE(0, "origin2000", "1"),
            "origin2000-rack" SGI_MODULE(0, "origin2000", "4")
            SGI_MODULE(1, "origin2000", "3") SGI_MODULE(2, "origin2000", "2")
            SGI_MODULE(3, "origin2000", "1") },
          { "2 store node1-flash", "2 store io0-flash", "2 slot io5",
            "2 pipe io3", "2 line ioc3-a", "1 line ioc3-a" } },
        { { "onyx2-rack" SGI_MODULE(0, "onyx2", "1")
            SGI_MODULE(1, "onyx2", "2"),
            "onyx2-rack" SGI_MODULE(0, "onyx2", "2")
            SGI_MODULE(1, "onyx2", "1"),
            "onyx2-rack" SGI_MODULE(0, "onyx2", "1") },
          { "1 store io3-kona-flash", "2 store io3-kona-flash",
            "2 pipe io7", "2 line elsc", "2 store module0-nvram" } },
        { { "origin300" SGI_MODULE(0, "origin300-module", "1")
            SGI_MODULE(1, "origin300-module", "2"),
            "origin300" SGI_MODULE(0, "origin300-module", "2")
            SGI_MODULE(1, "origin300-module", "1"),
            "origin300" SGI_MODULE(0, "origin300-module", "2"),
            "origin300" SGI_MODULE(0, "numalink-module", "4")
            SGI_MODULE(1, "origin300-module", "3")
            SGI_MODULE(2, "origin300-module", "2")
            SGI_MODULE(3, "origin300-module", "1"),
            "origin300" SGI_MODULE(0, "origin300-module", "2")
            SGI_MODULE(1, "pci-expansion-module", "5") },
          { "1 store node0-flash", "2 store node0-flash", "2 store nvram0",
            "2 line l1", "2 line ioc3-b-record" } },
        { { "origin350" SGI_MODULE(0, "origin350", "1")
            SGI_MODULE(1, "origin350", "2"),
            "origin350" SGI_MODULE(0, "origin350", "2")
            SGI_MODULE(1, "origin350", "1"),
            "origin350" SGI_MODULE(0, "origin350", "1") },
          { "2 store nvram0-clock", "2 line ioc4-serial-3" } },
        { { "onyx350" SGI_MODULE(0, "onyx350", "1")
            SGI_MODULE(1, "onyx350", "2"),
            "onyx350" SGI_MODULE(0, "onyx350", "2")
            SGI_MODULE(1, "onyx350", "1"),
            "onyx350" SGI_MODULE(0, "onyx350", "1") },
          { "2 store node0-flash", "2 line ioc4-serial-3",
            "- pipe widget-10", "- pipe widget-12",
            "- store widget-10-kona-flash" } },
        { { "origin200" SGI_MODULE(0, "origin200-module", "1")
            SGI_MODULE(1, "origin200-module", "2"),
            "origin200" SGI_MODULE(0, "origin200-module", "2")
            SGI_MODULE(1, "origin200-module", "1"),
            "origin200" SGI_MODULE(0, "origin200-module", "2") },
          { "2 store node0-flash", "2 line ioc3-b", "- pipe pci-5",
            "- pipe pci-7" } },
        { { "origin3200" CBRICK(0, "001c04") CBRICK(1, "001c07")
            IO(2, "i", "001i14") IO(3, "ix", "001i20"),
            "origin3200" IO(0, "ix", "001i20") IO(1, "i", "001i14")
            CBRICK(2, "001c07") CBRICK(3, "001c04"),
            "origin3200" CBRICK(0, "001c07") IO(1, "i", "001i14"),
            "origin3200" CBRICK(0, "001c04") CBRICK(1, "001c07")
            IO(2, "ix", "001i20") },
          { "001c07 store node0-flash", "001i14 slot pci1-2",
            "001i20 line ioc4-serial-2", "001c07 line l1",
            "001i14 store nvram0" } },
    };
#undef CBRICK
#undef IO

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(GHashTable) all = local_names(cases[i].options[0]);

        for (unsigned int n = 0; n < G_N_ELEMENTS(cases[i].names) &&
             cases[i].names[n]; n++) {
            if (!g_hash_table_contains(all, cases[i].names[n])) {
                g_error("no '%s'", cases[i].names[n]);
            }
        }
        for (unsigned int n = 1; n < G_N_ELEMENTS(cases[i].options) &&
             cases[i].options[n]; n++) {
            g_autoptr(GHashTable) some = local_names(cases[i].options[n]);

            check_same_names(all, some);
            check_same_names(some, all);
        }
    }
}

static unsigned int last_octet(const char *mac)
{
    return g_ascii_strtoull(strrchr(mac, ':') + 1, NULL, 16);
}

/*
 * Each I/O brick has the Ethernet address its description gives, which QEMU
 * holds a -nic to and an L1 of its own firmware is started with. No two I- or
 * IX-bricks, nor P- or PX-bricks, number their boards alike.
 */
static void test_io_brick_identities(void)
{
#define C2 SGI_MODULE(0, "c-brick", "001c04") SGI_MODULE(1, "c-brick", "001c07")
    static const char *const cases[] = {
        "origin3200" C2 SGI_MODULE(2, "ix-brick", "001i14")
        SGI_MODULE(3, "ix-brick", "001i20"),
        "origin3200" C2 SGI_MODULE(2, "ix-brick", "001i14")
        SGI_MODULE(3, "i-brick", "001i20"),
        "origin3200" SGI_MODULE(0, "ix-brick", "001i14")
        SGI_MODULE(1, "i-brick", "001i20") SGI_MODULE(2, "c-brick", "001c04")
        SGI_MODULE(3, "c-brick", "001c07"),
        "origin3400" C2 SGI_MODULE(2, "c-brick", "001c10")
        SGI_MODULE(3, "px-brick", "001p24") SGI_MODULE(4, "px-brick", "001p28")
        SGI_MODULE(5, "i-brick", "001i16") SGI_MODULE(6, "r-brick", "001r20"),
        "origin3400" C2 SGI_MODULE(2, "c-brick", "001c10")
        SGI_MODULE(3, "p-brick", "001p24") SGI_MODULE(4, "p-brick", "001p28")
        SGI_MODULE(5, "i-brick", "001i16") SGI_MODULE(6, "r-brick", "001r20"),
    };
#undef C2

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(QDict) asked = sgi_composition_arguments(cases[i]);
        g_autoptr(QDict) answer = sgi_check(none, asked);
        QDict *found = qdict_get_qdict(answer, "configuration");
        g_autoptr(GString) machine = g_string_new(cases[i]);
        g_autoptr(GString) nics = g_string_new(NULL);
        g_autofree char *prom = NULL;
        g_autoptr(GHashTable) at = g_hash_table_new(g_str_hash, g_str_equal);
        g_autoptr(GHashTable) seen = g_hash_table_new_full(
            g_str_hash, g_str_equal, g_free, NULL);
        unsigned int module = 0, smp = i < 3 ? 8 : 12;
        unsigned int base = UINT_MAX, boards = 0;
        const QListEntry *e;
        QTestState *qts;

        g_assert_nonnull(found);
        g_test_message("%s", cases[i]);
        QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "networks"), e) {
            QDict *net = qobject_to(QDict, qlist_entry_obj(e));
            const char *mac = qdict_get_str(qdict_get_qdict(net, "mac"),
                                            "default-address");

            g_hash_table_insert(at, (gpointer)qdict_get_str(net, "at"),
                                (gpointer)mac);
            base = MIN(base, last_octet(mac));
            g_string_append_printf(nics, " -nic hubport,hubid=0,model=%s,"
                                   "mac=%s", qdict_get_str(net, "nic-model"),
                                   mac);
        }
        QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "serial-lines"), e) {
            QDict *line = qobject_to(QDict, qlist_entry_obj(e));

            if (qdict_get_try_bool(line, "station-address", false)) {
                const char *mac = g_hash_table_lookup(
                    at, qdict_get_str(line, "at"));

                g_assert_nonnull(mac);
                g_assert_cmpuint(last_octet(mac) - base, ==,
                                 qdict_get_try_int(qdict_get_qdict(
                                     line, "board"), "nic-index", 0));
                boards++;
            }
        }
        /* Only an I-brick on a machine without R-bricks has one. */
        g_assert_cmpuint(boards, ==, i == 1 || i == 2);
        prom = blank_prom(found, machine, nics);
        qts = qtest_initf("-M %s -smp %d -nodefaults -S%s", machine->str,
                          smp, nics->str);
        unlink(prom);
        QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "modules"), e) {
            QDict *m = qobject_to(QDict, qlist_entry_obj(e));
            const char *type = qdict_get_str(m, "type");
            const char *mac = g_hash_table_lookup(at, qdict_get_str(m, "at"));
            g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                                  module++);
            g_autoptr(QDict) index = NULL;

            if (!g_str_has_prefix(type, "i") && *type != 'p') {
                continue;
            }
            index = qtest_qmp(qts, "{'execute':'qom-get','arguments':{"
                "'path':%s,'property':'identity-index'}}", l1);
            g_assert_true(g_hash_table_add(seen, g_strdup_printf(
                "%c %" PRId64, *type, qdict_get_int(index, "return"))));
            if (mac) {
                g_autoptr(QDict) own = qtest_qmp(qts, "{'execute':'qom-get',"
                    "'arguments':{'path':%s,'property':'mac'}}", l1);

                g_assert_cmpstr(qdict_get_str(own, "return"), ==, mac);
                g_assert_true(g_hash_table_add(seen, g_strdup(mac)));
            }
        }
        qtest_quit(qts);
    }
}

/* The largest Origin 3800 starts with a second I/O brick, its 174th module. */
static void test_second_io_brick_of_512(void)
{
    static const char *const bricks[] = { "i-brick", "ix-brick" };

    if (sgi_skip_if_host_too_small(128)) {
        return;
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(bricks); i++) {
        g_autoptr(QDict) asked = from_json(
            "{'machine':'origin3800','smp':512}");
        g_autoptr(QDict) answer = sgi_check(none, asked);
        g_autoptr(QDict) index = NULL;
        g_autoptr(GString) machine = g_string_new("origin3800");
        g_autoptr(GString) options = g_string_new("");
        g_autofree char *prom = NULL, *l1 = NULL;
        QDict *found = qdict_get_qdict(answer, "configuration");
        unsigned int module = 0;
        const QListEntry *e;
        QTestState *qts;

        QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "modules"), e) {
            QDict *m = qobject_to(QDict, qlist_entry_obj(e));

            g_string_append_printf(machine, ",modules.%u.type=%s,"
                                   "modules.%u.at=%s", module,
                                   qdict_get_str(m, "type"), module,
                                   qdict_get_str(m, "at"));
            module++;
        }
        g_string_append_printf(machine, ",modules.%u.type=%s,"
                               "modules.%u.at=101i10", module, bricks[i],
                               module);
        prom = blank_prom(found, machine, options);
        qts = qtest_initf("-M %s -smp 512 -nodefaults -S%s "
                          SGI_UNRESERVED_RAM("65536M"), machine->str,
                          options->str);
        unlink(prom);
        l1 = g_strdup_printf("/machine/module%u/l1", module);
        index = qtest_qmp(qts, "{'execute':'qom-get','arguments':{"
            "'path':%s,'property':'identity-index'}}", l1);
        g_assert_cmpint(qdict_get_int(index, "return"), ==, module);
        qtest_quit(qts);
    }
}

/* A card goes in an I-brick's card slots only, by itself or by address. */
static void test_ibrick_card_slots(void)
{
    g_autoptr(QDict) asked = from_json("{'machine':'origin3200'}");
    g_autoptr(QDict) answer = sgi_check(none, asked);
    g_autoptr(GString) options = g_string_new("");
    g_autofree char *prom = blank_prom(qdict_get_qdict(answer,
                                       "configuration"), options, options);
    const char *const args[] = {
        qtest_qemu_binary(NULL), "-M", "origin3200", "-smp", "8", "-display",
        "none", "-S", "-qmp", "stdio", "-accel", "qtest", "-bios",
        prom, "-device",
        "qlogic-isp2200,bus=ibrick-brick-head-f.0,addr=0", NULL
    };
    QTestState *qts = qtest_initf("-M origin3200 -smp 8 -S%s "
                                  "-device qlogic-isp2200,id=card",
                                  options->str);
    g_autoptr(QDict) devfn = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{"
        "'path':'/machine/peripheral/card','property':'addr'}}");

    g_assert_cmpint(qdict_get_int(devfn, "return"), ==, 2 << 3);
    qtest_quit(qts);
    assert_launch_rejected(args, "PCI: slot 0 function 0 not available for "
                           "qlogic-isp2200");
    unlink(prom);
}

#ifndef _WIN32
#define SN2_NASID(n) (0x800000000ULL + ((uint64_t)(n) << 38))
#define SN2_UART 0x7fed40000ULL
#define SN2_UART_LSR 0x28
#define SN2_LOCAL 0x8000000000ULL

/* Number the node at the far end of node 0's NI @port, as the PROM does. */
static void number_sn2_node1(QTestState *qts, unsigned port)
{
    qtest_writeq(qts, SN2_LOCAL + 0x110066000ULL,
                 0x30000000ULL | 2ULL << 32);
    qtest_writeq(qts, SN2_LOCAL + 0x110066100ULL, 0xf00000000ULL);
    qtest_writeq(qts, SN2_LOCAL + 0x110066080ULL,
                 3ULL << 62 | 0x1c8ULL << 35 | 0x110060580ULL |
                 (uint64_t)port << 1 | 1);
}

#define SHUB2_RX_DATA 0x10038100ULL
#define SHUB2_RX_STATUS 0x10038180ULL

/* Number a SHub 2 IRU as the PROM does: its I/O blade 1, the others 2, 4, 6. */
static void number_shub2_nodes(QTestState *qts, unsigned int nodes)
{
    const uint64_t local = 0x210067000ULL;

    for (unsigned int slot = 0; slot <= nodes; slot++) {
        if (slot == 1) {
            continue;
        }
        qtest_writeq(qts, local, slot ? (slot - 1ULL) << 33 :
                     1ULL << 32 | 2ULL << 28);
        qtest_writeq(qts, local + 0x100, 6 - slot);
        qtest_writeq(qts, local + 0x80, 1ULL << 62 | 1 |
                     (slot ? 0x10060f00ULL : 0x90060e80ULL));
    }
}

/*
 * Type "a", the line's start-input and "b" at an SN2 L1, and expect the node
 * to receive "a" only on a line described as starting at the console. Then a
 * Ctrl-D, which the console passes on.
 */
static void type_at_sn2_line(QTestState *qts, QDict *line, int fd,
                             unsigned port, unsigned int shub2_nodes)
{
    uint64_t uart = SN2_NASID(qdict_get_int(line, "node") * 2) + SN2_UART;
    uint64_t shub2 = qdict_get_int(line, "node") << 41 | 0x300000000ULL;
    QList *start = qdict_get_qlist(line, "start-input");
    g_autoptr(GByteArray) sent = g_byte_array_new();
    g_autoptr(GByteArray) got = g_byte_array_new();
    gint64 deadline = g_get_monotonic_time() + 60 * G_USEC_PER_SEC;
    const QListEntry *e;

    if (shub2_nodes) {
        number_shub2_nodes(qts, shub2_nodes);
    } else if (qdict_get_int(line, "node")) {
        number_sn2_node1(qts, port);
    }
    g_byte_array_append(sent, (const uint8_t *)"a", 1);
    if (start) {
        QLIST_FOREACH_ENTRY(start, e) {
            uint8_t byte = qnum_get_int(qobject_to(QNum, qlist_entry_obj(e)));

            g_byte_array_append(sent, &byte, 1);
        }
    }
    g_byte_array_append(sent, (const uint8_t *)"b\x04z", 3);
    g_assert_cmpint(qemu_write_full(fd, sent->data, sent->len), ==, sent->len);
    while (!memmem(got->data, got->len, "\0z", 2)) {
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        if (shub2_nodes) {
            /* It arrives eight bytes to a word. */
            if (qtest_readq(qts, shub2 + SHUB2_RX_STATUS)) {
                uint64_t word = cpu_to_le64(qtest_readq(qts, shub2 +
                                                        SHUB2_RX_DATA));

                g_byte_array_append(got, (const uint8_t *)&word, 8);
                qtest_writeq(qts, shub2 + SHUB2_RX_STATUS, 0);
            }
        } else if (qtest_readb(qts, uart + SN2_UART_LSR) & 1) {
            uint8_t byte = qtest_readb(qts, uart);

            g_byte_array_append(got, &byte, 1);
        }
    }
    g_assert_cmpint(!memmem(got->data, got->len, "\0a", 2), ==, !!start);
    g_assert_nonnull(memmem(got->data, got->len, "\0b", 2));
    g_assert_nonnull(memmem(got->data, got->len, "\0\x04", 2));
}

/* An SN1 L1 says it leaves console mode, which it must have been in. */
static void type_at_sn1_line(int fd)
{
    g_autoptr(GString) got = g_string_new(NULL);
    GPollFD wait = { .fd = fd, .events = G_IO_IN };

    g_assert_cmpint(qemu_write_full(fd, "\x14", 1), ==, 1);
    while (!strstr(got->str, "escaping to L1 system controller")) {
        char text[256];
        ssize_t length;

        g_assert_cmpint(g_poll(&wait, 1, 60 * 1000), ==, 1);
        length = read(fd, text, sizeof(text));
        g_assert_cmpint(length, >, 0);
        g_string_append_len(got, text, length);
    }
    g_assert_cmpint(qemu_write_full(fd, "\x04", 1), ==, 1);
}

/* Each L1's line starts, and restarts, where the description says. */
static void check_start_input(QDict *c)
{
    QDict *found = qdict_get_qdict(c, "configuration");
    bool sn2 = g_str_equal(qtest_get_arch(), "ia64");
    g_autoptr(GString) machine = g_string_new(qdict_get_str(c, "options"));
    g_autoptr(GString) devices = g_string_new(NULL);
    /* Under qtest an Altix needs no PROM. */
    g_autofree char *prom = sn2 ? NULL : blank_prom(found, machine, devices);
    g_autoptr(GPtrArray) lines = g_ptr_array_new();
    unsigned int positions = 0;
    /* A Prism's node 0 reaches node 1 by NI1; its NI0 leads to a TIO. */
    unsigned int port = g_str_equal(qdict_get_str(c, "machine"), "prism");
    /* The Altix 4700 and 450. */
    bool shub2 = g_str_has_prefix(qdict_get_str(c, "machine"), "altix4");
    const QListEntry *e;
    QTestState *qts;
    int sv[32][2];

    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));
        unsigned int n = lines->len;

        /* The line's name says whether it is an L1's or a node's own port. */
        if (!g_str_has_prefix(qdict_get_str(line, "name"), "l1") ||
            !qdict_haskey(line, "serial")) {
            g_assert_false(qdict_haskey(line, "start-input"));
            continue;
        }
        /* Only node 0 and the one on its NI0 are numbered here. */
        if (g_str_equal(qdict_get_str(c, "machine"), "altix350") &&
            qdict_get_int(line, "node")) {
            g_assert_false(qdict_haskey(line, "start-input"));
            continue;
        }
        g_assert_cmpuint(n, <, G_N_ELEMENTS(sv));
        g_assert_cmpint(socketpair(PF_UNIX, SOCK_STREAM, 0, sv[n]), ==, 0);
        while (positions < qdict_get_int(line, "serial")) {
            g_string_append(devices, " -serial none");
            positions++;
        }
        g_string_append_printf(devices, " -chardev socket,id=line%u,fd=%d"
                               " -serial chardev:line%u", n, sv[n][1], n);
        positions++;
        g_ptr_array_add(lines, line);
    }
    g_assert_cmpuint(lines->len, >, 0);
    append_least_memory(devices, c);
    qts = qtest_initf("-M %s -cpu %s -smp %" PRId64 " -nodefaults%s",
                      machine->str, qdict_get_str(c, "cpu"),
                      qdict_get_int(c, "smp"), devices->str);
    for (unsigned int start = 0; start < 2; start++) {
        for (unsigned int i = 0; i < lines->len; i++) {
            QDict *line = g_ptr_array_index(lines, i);

            if (sn2) {
                type_at_sn2_line(qts, line, sv[i][0], port,
                                 shub2 ? qdict_get_int(c, "nodes") : 0);
            } else {
                g_assert_false(qdict_haskey(line, "start-input"));
                type_at_sn1_line(sv[i][0]);
            }
        }
        if (!start) {
            qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
            qtest_qmp_eventwait(qts, "RESET");
        }
    }
    qtest_quit(qts);
    if (prom) {
        unlink(prom);
    }
    for (unsigned int i = 0; i < lines->len; i++) {
        close(sv[i][0]);
        close(sv[i][1]);
    }
}

/* A SHub 2 blade's line is its own console, whatever else the IRU holds. */
static void test_shub2_parts(void)
{
    for (unsigned int nodes = 0; nodes <= 4; nodes++) {
        g_autoptr(QDict) asked = qdict_new();
        g_autoptr(QDict) answer = NULL;
        QDict *found, *prom;
        QList *stores;
        const QListEntry *e;
        unsigned int line = 0;

        qdict_put_str(asked, "machine", nodes ? "altix450" : "altix4700");
        qdict_put_int(asked, "nodes", MAX(nodes, 1));
        answer = sgi_check(none, asked);
        found = qdict_get_qdict(answer, "configuration");
        QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "serial-lines"), e) {
            QDict *l1 = qobject_to(QDict, qlist_entry_obj(e));

            g_assert_cmpint(qdict_get_int(l1, "node"), ==, line);
            g_assert_cmpint(qdict_get_int(l1, "serial"), ==, line);
            g_assert_cmpstr(qdict_get_str(l1, "kind"), ==,
                            line ? "system-controller" : "console");
            g_assert_false(qdict_haskey(l1, "start-input"));
            line++;
        }
        g_assert_cmpuint(line, ==, MAX(nodes, 1));
        /* Only the 4700's flash is a store; the PROM is -bios on both. */
        stores = qdict_get_qlist(found, "stores");
        g_assert_cmpuint(qlist_size(stores), ==, nodes ? 0 : 1);
        if (!nodes) {
            QDict *flash = qobject_to(QDict, qlist_peek(stores));

            g_assert_cmpstr(qdict_get_str(flash, "name"), ==, "node0-flash");
            g_assert_cmpint(qdict_get_int(flash, "size"), ==, 4 * MiB);
        }
        prom = qobject_to(QDict, qlist_peek(qdict_get_qlist(found,
                                                            "firmware")));
        g_assert_cmpstr(qdict_get_str(prom, "kind"), ==, "snprom-shub2");
        g_assert_cmpint(qdict_get_int(prom, "size"), ==, 12 * MiB);
        g_assert_false(qdict_haskey(prom, "property"));
    }
}

/* Every Altix and Prism, and Origins with one brick and with partitions. */
static void test_start_input(void)
{
    bool sn2 = g_str_equal(qtest_get_arch(), "ia64");
    g_autoptr(QList) configurations =
        sgi_select_configurations(none, sn2 || g_test_slow());
    unsigned int partitioned = 0, started = 0;
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));
        const char *name = qdict_get_str(c, "name");
        bool parts = strstr(qdict_get_str(c, "options"), ".partition=");

        if (!qdict_get_bool(qdict_get_qdict(c, "processor"), "default") ||
            (sn2 ? qdict_get_int(c, "nodes") > 2 &&
                   !g_str_has_prefix(name, "altix4") :
             !parts && (qdict_get_int(c, "nodes") > 1 ||
                        (!g_str_equal(name, "origin300") &&
                         !g_str_equal(name, "fuel"))))) {
            continue;
        }
        /* A SHub 2 has no UART: its console is the L1's word link. */
        if (g_str_equal(qdict_get_str(c, "machine"), "altix4700")) {
            continue;
        }
        g_test_message("%s", qdict_get_str(c, "id"));
        check_start_input(c);
        partitioned += parts;
        started++;
    }
    g_assert_cmpuint(started, >, 2);
    g_assert_cmpint(partitioned > 0, ==, !sn2);
}
#endif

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

/* The Altix 330 offers one default NIC, and the machine fits it. */
static void test_altix330_default_nic(void)
{
    g_autoptr(QDict) asked = from_json("{'machine':'altix330'}");
    g_autoptr(QDict) answer = sgi_check(none, asked);
    QList *nets = qdict_get_qlist(qdict_get_qdict(answer, "configuration"),
                                  "networks");
    QDict *net;
    g_autofree char *pci = NULL;
    QTestState *qts;

    g_assert_cmpuint(qlist_size(nets), ==, 1);
    net = qobject_to(QDict, qlist_entry_obj(qlist_first(nets)));
    g_assert_true(qdict_get_bool(net, "default"));
    g_assert_cmpstr(qdict_get_str(net, "nic-model"), ==, "bcm570x");
    qts = qtest_initf("-M altix330 -nodefaults -nic user,model=%s,mac=%s",
                      qdict_get_str(net, "nic-model"),
                      qdict_get_str(qdict_get_qdict(net, "mac"),
                                    "default-address"));
    pci = qtest_hmp(qts, "info pci");
    g_assert_nonnull(strstr(pci, "14e4:1648"));
    qtest_quit(qts);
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
    qtest_add_func("/sgi-machine-describe/processors-follow",
                   test_processors_follow);
    if (!g_str_equal(qtest_get_arch(), "mips64el")) {
        qtest_add_func("/sgi-machine-describe/console-module",
                       test_console_module);
#ifndef _WIN32
        qtest_add_func("/sgi-machine-describe/start-input", test_start_input);
#endif
    }
    if (g_str_equal(qtest_get_arch(), "ia64")) {
        qtest_add_func("/sgi-machine-describe/shub2-parts", test_shub2_parts);
        qtest_add_func("/sgi-machine-describe/altix330-default-nic",
                       test_altix330_default_nic);
    }
    if (g_str_equal(qtest_get_arch(), "mips64")) {
        qtest_add_func("/sgi-machine-describe/default-clocks",
                       test_default_clocks);
        qtest_add_func("/sgi-machine-describe/composition-problems",
                       test_composition_problems);
        qtest_add_func("/sgi-machine-describe/most-modules",
                       test_most_modules);
        qtest_add_func("/sgi-machine-describe/cx-brick-place",
                       test_cx_brick_place);
        qtest_add_func("/sgi-machine-describe/repeater-pairs",
                       test_repeater_pairs);
        qtest_add_func("/sgi-machine-describe/brick-locations",
                       test_brick_locations);
        qtest_add_func("/sgi-machine-describe/compositions-build",
                       test_compositions_build);
        qtest_add_func("/sgi-machine-describe/boards-start",
                       test_boards_start);
        qtest_add_func("/sgi-machine-describe/router-order",
                       test_router_order);
        qtest_add_func("/sgi-machine-describe/module-serial-lines",
                       test_module_serial_lines);
        qtest_add_func("/sgi-machine-describe/local-names",
                       test_local_names);
        qtest_add_func("/sgi-machine-describe/io-brick-identities",
                       test_io_brick_identities);
        if (g_test_slow()) {
            qtest_add_func("/sgi-machine-describe/second-io-brick-of-512",
                           test_second_io_brick_of_512);
        }
        qtest_add_func("/sgi-machine-describe/ibrick-card-slots",
                       test_ibrick_card_slots);
        qtest_add_func("/sgi-machine-describe/o2-rom-alone",
                       test_o2_rom_alone);
    }
    result = g_test_run();
    qtest_quit(none);
    return result;
}
