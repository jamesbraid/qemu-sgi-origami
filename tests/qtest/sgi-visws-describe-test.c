/* SPDX-License-Identifier: BSD-3-Clause */
/* query-sgi-machines and check-sgi-machine on the Visual Workstations. */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qobject/qjson.h"
#include "qemu/units.h"
#include "sgi-configurations.h"

static QTestState *none;

static const struct {
    const char *name;
    int64_t max_cpus, max_mib, ide_buses;
    const char *cpu;
} products[] = {
    { "visws320", 2, 1024, 2, "pentium2" },
    { "visws540", 4, 2048, 1, "pentium3" },
};

static QDict *describe(void)
{
    g_autoptr(QDict) reply = qtest_qmp(none,
                                       "{'execute':'query-sgi-machines'}");

    return qobject_ref(qdict_get_qdict(reply, "return"));
}

static QDict *find_machine(QDict *description, const char *name)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(description, "machines"), e) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(machine, "name"), name)) {
            return machine;
        }
    }
    return NULL;
}

static void test_description(void)
{
    g_autoptr(QDict) description = describe();

    g_assert_cmpint(qdict_get_int(qdict_get_qdict(description, "schema"),
                                  "major"), ==, 5);
    g_assert_cmpstr(qdict_get_str(description, "target"), ==, "i386");
    g_assert_cmpuint(qlist_size(qdict_get_qlist(description, "machines")), ==,
                     G_N_ELEMENTS(products));
    for (size_t i = 0; i < G_N_ELEMENTS(products); i++) {
        QDict *machine = find_machine(description, products[i].name);
        QDict *processor, *memory;

        g_assert_nonnull(machine);
        g_assert_true(qtest_has_machine(products[i].name));
        g_assert_cmpstr(qdict_get_str(machine, "hostid-source"), ==, "none");
        g_assert_true(qdict_get_bool(machine, "usb-input"));
        g_assert_cmpuint(qlist_size(qdict_get_qlist(machine, "sizes")), ==,
                         products[i].max_cpus);
        g_assert_cmpuint(qlist_size(qdict_get_qlist(machine, "processors")),
                         ==, 1);
        processor = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(machine, "processors")));
        g_assert_true(qdict_get_bool(processor, "default"));
        g_assert_cmpstr(qdict_get_str(processor, "cpu-type"), ==,
                        products[i].cpu);
        memory = qdict_get_qdict(processor, "memory");
        g_assert_cmpint(qdict_get_int(memory, "default-mib"), ==, 128);
        g_assert_cmpint(qnum_get_int(qobject_to(QNum, qlist_peek(
            qdict_get_qlist(memory, "accepted-mib")))), ==, 128);
    }
}

/* The PROM is the flash image: required, 512 KiB, bound by -bios. */
static void test_firmware(void)
{
    for (size_t i = 0; i < G_N_ELEMENTS(products); i++) {
        g_autoptr(QDict) asked = qdict_new();
        g_autoptr(QDict) answer = NULL;
        QDict *found, *firmware;
        QList *buses;

        qdict_put_str(asked, "machine", products[i].name);
        answer = sgi_check(none, asked);
        found = qdict_get_qdict(answer, "configuration");
        g_assert_nonnull(found);
        g_assert_cmpint(qdict_get_int(found, "memory-per-node-mib"), ==, 128);
        g_assert_true(qdict_get_bool(found, "usb-input"));
        g_assert_cmpuint(qlist_size(qdict_get_qlist(found, "firmware")), ==, 1);
        firmware = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(found, "firmware")));
        g_assert_cmpstr(qdict_get_str(firmware, "name"), ==, "boot-prom");
        g_assert_cmpstr(qdict_get_str(firmware, "kind"), ==, "visws-prom");
        g_assert_true(qdict_get_bool(firmware, "required"));
        g_assert_cmpint(qdict_get_int(firmware, "size"), ==, 512 * KiB);
        g_assert_false(qdict_haskey(firmware, "property"));
        buses = qdict_get_qlist(found, "scsi-buses");
        g_assert_cmpuint(qlist_size(buses), ==, products[i].ide_buses);
        g_assert_cmpstr(qdict_get_str(qobject_to(QDict, qlist_peek(buses)),
                                      "type"), ==, "ide");
        g_assert_cmpstr(qdict_get_str(qobject_to(QDict, qlist_peek(
            qdict_get_qlist(found, "networks"))), "nic-model"), ==, "i82557b");
    }
}

typedef struct Problem {
    const char *arguments;
    const char *code;       /* NULL when the machine would build */
    const char *part;
} Problem;

static void test_problems(void)
{
    static const Problem cases[] = {
        { "{'machine':'none'}", "unknown-machine", "none" },
        { "{'machine':'octane'}", "unknown-machine", "octane" },
        { "{'machine':'visws320','smp':2,'memory-per-node-mib':1024}", NULL },
        { "{'machine':'visws320','smp':3}", "population", "3" },
        { "{'machine':'visws320','memory-per-node-mib':1152}", "memory",
          "1152" },
        { "{'machine':'visws320','memory-per-node-mib':192}", "memory", "192" },
        { "{'machine':'visws540','smp':4,'memory-per-node-mib':2048}", NULL },
        { "{'machine':'visws540','smp':5}", "population", "5" },
        { "{'machine':'visws540','memory-per-node-mib':2176}", "memory",
          "2176" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autoptr(QDict) arguments = qobject_to(
            QDict, qobject_from_json(cases[i].arguments, &error_abort));
        g_autoptr(QDict) answer = sgi_check(none, arguments);
        QList *problems = qdict_get_qlist(answer, "problems");
        QDict *problem = qobject_to(QDict, qlist_peek(problems));

        g_test_message("%s", cases[i].arguments);
        g_assert_cmpuint(qlist_size(problems), ==, !!cases[i].code);
        g_assert_cmpint(qdict_haskey(answer, "configuration"), ==, !problem);
        if (problem) {
            g_assert_cmpstr(qdict_get_str(problem, "code"), ==, cases[i].code);
            g_assert_cmpstr(qdict_get_str(problem, "part"), ==, cases[i].part);
        }
    }
}

/* Each machine starts as described, with the most it takes. */
static void test_starts(void)
{
    g_autofree char *prom = NULL;
    g_autofree char *zeros = g_malloc0(512 * KiB);
    int fd = g_file_open_tmp("visws-prom-XXXXXX", &prom, NULL);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    g_assert_true(g_file_set_contents(prom, zeros, 512 * KiB, NULL));
    for (size_t i = 0; i < G_N_ELEMENTS(products); i++) {
        g_autofree char *command = g_strdup_printf(
            "-M %s -smp %" PRId64 " -m %" PRId64 "M -bios %s -nic none "
            "-device ide-cd,bus=ide.0,unit=1", products[i].name,
            products[i].max_cpus, products[i].max_mib, prom);
        QTestState *qts = qtest_init(command);
        g_autoptr(QDict) cpus = qtest_qmp(qts,
                                          "{'execute':'query-cpus-fast'}");

        g_assert_cmpuint(qlist_size(qdict_get_qlist(cpus, "return")), ==,
                         products[i].max_cpus);
        qtest_quit(qts);
    }
    unlink(prom);
}

int main(int argc, char **argv)
{
    int result;

    g_test_init(&argc, &argv, NULL);
    none = qtest_init("-M none");
    qtest_add_func("/sgi-visws-describe/description", test_description);
    qtest_add_func("/sgi-visws-describe/firmware", test_firmware);
    qtest_add_func("/sgi-visws-describe/problems", test_problems);
    qtest_add_func("/sgi-visws-describe/starts", test_starts);
    result = g_test_run();
    qtest_quit(none);
    return result;
}
