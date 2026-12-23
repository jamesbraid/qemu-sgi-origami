/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Every machine query-sgi-machines says this emulator builds: each topology
 * with each of its processors in each population, composed as a launcher
 * composes it.
 */
#ifndef SGI_CONFIGURATIONS_H
#define SGI_CONFIGURATIONS_H

#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"

/* The topologies of @machines, a query-sgi-machines answer: a new list. */
static inline QList *sgi_described_topologies(QDict *machines)
{
    QList *all = qlist_new();
    const QListEntry *m, *t;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(machines, "machines"), m) {
        QLIST_FOREACH_ENTRY(qdict_get_qlist(qobject_to(QDict,
                                qlist_entry_obj(m)), "topologies"), t) {
            qlist_append_obj(all, qobject_ref(qlist_entry_obj(t)));
        }
    }
    return all;
}

/* The entries of @list a machine of @nodes node boards has. */
static inline QList *sgi_configuration_fitted(QList *list, int64_t nodes)
{
    QList *fitted = qlist_new();
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(list, e) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(e));

        if (qdict_get_try_int(item, "min-nodes", 1) <= nodes) {
            qlist_append(fitted, qobject_ref(item));
        }
    }
    return fitted;
}

/*
 * One machine: its "id" ("origin300.4-2", with the processor's id where the
 * topology takes several), "machine", "options" (the -M value), "cpu",
 * "smp", "nodes", "population", "memory" (per node), its "stores", "scsi-buses",
 * "networks" and "serial-lines", and its "topology" and "processor" records.
 */
static inline QDict *sgi_configuration(QDict *machine, QDict *topology,
                                       QDict *processor, QList *population)
{
    static const char *const fitted[] = {
        "stores", "scsi-buses", "networks", "serial-lines"
    };
    const char *name = qdict_get_str(topology, "name");
    const char *id = qdict_get_str(processor, "id");
    int64_t nodes = qlist_size(population), smp = 0;
    g_autoptr(GString) split = g_string_new(NULL);
    g_autoptr(GString) label = g_string_new(name);
    g_autofree char *options = NULL;
    QDict *c = qdict_new();
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(population, e) {
        int64_t cpus = qnum_get_int(qobject_to(QNum, qlist_entry_obj(e)));

        g_string_append_printf(split, "%s%" PRId64, split->len ? ":" : "",
                               cpus);
        smp += cpus;
    }
    g_string_append_printf(label, ".%s", split->str);
    g_strdelimit(label->str + strlen(name), ":", '-');
    if (qlist_size(qdict_get_qlist(topology, "processors")) > 1) {
        g_string_append_printf(label, ".%s", id);
    }
    options = g_strdup_printf(
        "%s,topology=%s,nodes=%" PRId64 ",population=%s,processor=%s",
        qdict_get_str(machine, "name"), name, nodes, split->str, id);
    qdict_put_str(c, "id", label->str);
    qdict_put_str(c, "machine", qdict_get_str(machine, "name"));
    qdict_put_str(c, "options", options);
    qdict_put_str(c, "cpu", qdict_get_str(processor, "cpu-type"));
    qdict_put_int(c, "smp", smp);
    qdict_put_int(c, "nodes", nodes);
    qdict_put(c, "population", qobject_ref(population));
    qdict_put(c, "memory", qobject_ref(qdict_get_qdict(processor, "memory")));
    qdict_put(c, "topology", qobject_ref(topology));
    qdict_put(c, "processor", qobject_ref(processor));
    for (size_t i = 0; i < G_N_ELEMENTS(fitted); i++) {
        qdict_put(c, fitted[i], sgi_configuration_fitted(
            qdict_get_qlist(topology, fitted[i]), nodes));
    }
    return c;
}

/* Every configuration of @machines, a query-sgi-machines answer. */
static inline QList *sgi_configurations(QDict *machines)
{
    QList *all = qlist_new();
    const QListEntry *m, *t, *p, *n;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(machines, "machines"), m) {
        QDict *machine = qobject_to(QDict, qlist_entry_obj(m));

        QLIST_FOREACH_ENTRY(qdict_get_qlist(machine, "topologies"), t) {
            QDict *topology = qobject_to(QDict, qlist_entry_obj(t));

            QLIST_FOREACH_ENTRY(qdict_get_qlist(topology, "processors"), p) {
                QDict *processor = qobject_to(QDict, qlist_entry_obj(p));
                QList *populations = qdict_get_qlist(processor,
                                                     "populations");

                if (!populations) {
                    populations = qdict_get_qlist(topology, "populations");
                }
                QLIST_FOREACH_ENTRY(populations, n) {
                    qlist_append(all, sgi_configuration(
                        machine, topology, processor,
                        qobject_to(QList, qlist_entry_obj(n))));
                }
            }
        }
    }
    return all;
}

/* Every configuration the emulator under test reports. */
static inline QList *sgi_query_configurations(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute':'query-sgi-machines'}");
    QList *all = sgi_configurations(qdict_get_qdict(reply, "return"));

    qobject_unref(reply);
    return all;
}

#endif /* SGI_CONFIGURATIONS_H */
