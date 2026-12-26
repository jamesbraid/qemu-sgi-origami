/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The standard sizes with the processors that come in them, and the tests'
 * compositions, as a launcher resolves them with check-sgi-machine.
 */
#ifndef SGI_CONFIGURATIONS_H
#define SGI_CONFIGURATIONS_H

#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/keyval.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "sgi-compositions.h"

static inline QDict *sgi_check(QTestState *qts, QDict *arguments)
{
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{'execute':'check-sgi-machine','arguments':%p}",
        qobject_ref(arguments));

    g_assert_true(qdict_haskey(reply, "return"));
    return qobject_ref(qdict_get_qdict(reply, "return"));
}

/* An -M value as check-sgi-machine's arguments. */
static inline QDict *sgi_composition_arguments(const char *options)
{
    QDict *arguments = keyval_parse(options, "machine", NULL, &error_abort);
    const QListEntry *m, *n;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(arguments, "modules"), m) {
        QDict *module = qobject_to(QDict, qlist_entry_obj(m));
        const char *partition = qdict_get_try_str(module, "partition");

        if (partition) {
            qdict_put_int(module, "partition", atoi(partition));
        }
        if (qdict_haskey(module, "nodes")) {
            QList *nodes = qlist_new();

            QLIST_FOREACH_ENTRY(qdict_get_qlist(module, "nodes"), n) {
                qlist_append_int(nodes, atoi(qstring_get_str(
                    qobject_to(QString, qlist_entry_obj(n)))));
            }
            qdict_put(module, "nodes", nodes);
        }
    }
    return arguments;
}

/*
 * One machine as a launch needs it: "arguments" are check-sgi-machine's and
 * "configuration" its answer. NULL if the check refuses it.
 */
static inline QDict *sgi_configuration(QTestState *qts, QDict *machine,
                                       QDict *processor, const char *name,
                                       const char *options, QDict *arguments)
{
    static const char *const parts[] = {
        "population", "stores", "scsi-buses", "networks", "serial-lines"
    };
    g_autoptr(QDict) answer = sgi_check(qts, arguments);
    QDict *found = qdict_get_qdict(answer, "configuration");
    g_autoptr(GString) label = g_string_new(name);
    const QListEntry *e;
    int64_t smp = 0;
    QDict *c;

    if (!found) {
        return NULL;
    }
    c = qdict_new();
    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "population"), e) {
        int64_t cpus = qnum_get_int(qobject_to(QNum, qlist_entry_obj(e)));

        g_string_append_printf(label, "%c%" PRId64, smp ? '-' : '.', cpus);
        smp += cpus;
    }
    if (qlist_size(qdict_get_qlist(machine, "processors")) > 1) {
        g_string_append_printf(label, ".%s", qdict_get_str(processor, "id"));
    }
    for (size_t i = 0; i < G_N_ELEMENTS(parts); i++) {
        qdict_put(c, parts[i], qobject_ref(qdict_get_qlist(found, parts[i])));
    }
    qdict_put_str(c, "id", label->str);
    qdict_put_str(c, "name", name);
    qdict_put_str(c, "machine", qdict_get_str(machine, "name"));
    qdict_put(c, "arguments", qobject_ref(arguments));
    qdict_put_str(c, "options", options);
    qdict_put_str(c, "cpu", qdict_get_str(processor, "cpu-type"));
    qdict_put_int(c, "smp", smp);
    qdict_put_int(c, "nodes", qlist_size(qdict_get_qlist(c, "population")));
    qdict_put(c, "memory", qobject_ref(qdict_get_qdict(processor, "memory")));
    qdict_put(c, "processor", qobject_ref(processor));
    qdict_put(c, "configuration", qobject_ref(found));
    return c;
}

/* How many of @sizes are smaller than @size. */
static inline size_t sgi_size_rank(QList *sizes, QDict *size)
{
    int64_t nodes = qdict_get_int(size, "nodes");
    int64_t smp = qdict_get_int(size, "smp");
    const QListEntry *e;
    size_t rank = 0;

    QLIST_FOREACH_ENTRY(sizes, e) {
        QDict *other = qobject_to(QDict, qlist_entry_obj(e));
        int64_t boards = qdict_get_int(other, "nodes");

        rank += boards < nodes ||
                (boards == nodes && qdict_get_int(other, "smp") < smp);
    }
    return rank;
}

/*
 * Without @every, only the smallest, default, middle and largest size, and
 * each processor but the default in one of them.
 */
static inline void sgi_add_standard(QTestState *qts, QList *all,
                                    QDict *machine, bool every)
{
    const char *name = qdict_get_str(machine, "name");
    QList *sizes = qdict_get_qlist(machine, "sizes");
    QList *processors = qdict_get_qlist(machine, "processors");
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    size_t count = qlist_size(sizes);
    const QListEntry *s, *p;

    QLIST_FOREACH_ENTRY(sizes, s) {
        QDict *size = qobject_to(QDict, qlist_entry_obj(s));
        size_t rank = sgi_size_rank(sizes, size);

        /* The default size is the first listed. */
        if (!every && s != qlist_first(sizes) &&
            rank && rank != count / 2 && rank != count - 1) {
            continue;
        }
        QLIST_FOREACH_ENTRY(processors, p) {
            QDict *processor = qobject_to(QDict, qlist_entry_obj(p));
            const char *id = qdict_get_str(processor, "id");
            int64_t nodes = qdict_get_int(size, "nodes");
            g_autoptr(QDict) arguments = qdict_new();
            g_autofree char *options = g_strdup_printf(
                "%s,nodes=%" PRId64 ",processor=%s", name, nodes, id);
            QDict *c;

            if (!every && !qdict_get_bool(processor, "default") &&
                g_hash_table_contains(seen, id)) {
                continue;
            }
            qdict_put_str(arguments, "machine", name);
            qdict_put_int(arguments, "smp", qdict_get_int(size, "smp"));
            qdict_put_int(arguments, "nodes", nodes);
            qdict_put_str(arguments, "processor", id);
            c = sgi_configuration(qts, machine, processor, name, options,
                                  arguments);
            if (c) {
                qlist_append(all, c);
                g_hash_table_add(seen, (gpointer)id);
            } else {
                g_assert_false(qdict_get_bool(processor, "default"));
            }
        }
    }
    g_assert_cmpuint(g_hash_table_size(seen), ==, qlist_size(processors));
}

static inline void sgi_add_composition(QTestState *qts, QList *all,
                                       QList *machines, const char *id,
                                       const char *options)
{
    g_autoptr(QDict) arguments = sgi_composition_arguments(options);
    const QListEntry *m, *p;

    QLIST_FOREACH_ENTRY(machines, m) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(m));

        if (!g_str_equal(qdict_get_str(machine, "name"),
                         qdict_get_str(arguments, "machine"))) {
            continue;
        }
        QLIST_FOREACH_ENTRY(qdict_get_qlist(machine, "processors"), p) {
            QDict *processor = qobject_to(QDict, qlist_entry_obj(p));

            if (qdict_get_bool(processor, "default")) {
                QDict *c = sgi_configuration(qts, machine, processor, id,
                                             options, arguments);

                g_assert_nonnull(c);
                qdict_put_str(c, "id", id);
                qlist_append(all, c);
            }
        }
    }
}

/* The configurations sgi_add_standard() picks, and the others. */
static inline QList *sgi_select_configurations(QTestState *qts, bool every)
{
    static const struct {
        const char *id, *options;
    } compositions[] = {
        { "origin200-gigachannel", ORIGIN200_GIGACHANNEL },
        { "origin200-gigachannel-loopback", ORIGIN200_GIGACHANNEL_LOOPBACK },
        { "origin300-pci-expansion", ORIGIN300_PCI_EXPANSION },
        { "origin300-numalink-pci-expansion",
          ORIGIN300_NUMALINK_PCI_EXPANSION },
        { "origin3200-two-ibricks", ORIGIN3200_TWO_IBRICKS },
        { "origin3200-with-ixbrick", ORIGIN3200_WITH_IXBRICK },
        { "origin3200-with-pbrick", ORIGIN3200_WITH_PBRICK },
        { "origin3200-with-pxbrick", ORIGIN3200_WITH_PXBRICK },
        { "origin3200-xbrick", ORIGIN3200_XBRICK },
        { "origin3400-two-partitions", ORIGIN3400_TWO_PARTITIONS },
        { "origin3400-two-routers", ORIGIN3400_TWO_ROUTERS },
        { "origin3800-high-bandwidth", ORIGIN3800_HIGH_BANDWIDTH },
        { "origin3900-memory-node", ORIGIN3900_MEMORY_NODE },
        { "origin3900-with-ixbrick", ORIGIN3900_WITH_IXBRICK },
    };
    g_autoptr(QDict) reply = qtest_qmp(qts, "{'execute':'query-sgi-machines'}");
    QList *machines = qdict_get_qlist(qdict_get_qdict(reply, "return"),
                                      "machines");
    QList *all = qlist_new();
    const QListEntry *m;

    QLIST_FOREACH_ENTRY(machines, m) {
        sgi_add_standard(qts, all, qobject_to(QDict, qlist_entry_obj(m)),
                         every);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(compositions); i++) {
        sgi_add_composition(qts, all, machines, compositions[i].id,
                            compositions[i].options);
    }
    return all;
}

/* Every configuration the emulator under test reports, and the others. */
static inline QList *sgi_query_configurations(QTestState *qts)
{
    return sgi_select_configurations(qts, true);
}

#endif /* SGI_CONFIGURATIONS_H */
