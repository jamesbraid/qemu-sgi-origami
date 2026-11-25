/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Parse the embedded sgi-machines.json into qapi/sgi-machines.json's types,
 * a record at a time. hw/uefi/var-service-json.c parses JSON the same way.
 */

#include "qemu/osdep.h"
#include "qapi/clone-visitor.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-sgi-machines.h"
#include "qapi/qapi-types-sgi-machines.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/qobject-input-visitor.h"
#include "qapi/util.h"
#include "qemu/error-report.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qobject.h"
#include "hw/mips/sgi/sgi-machines.h"

/* The head, record and summary strings from scripts/sgi-machines-embed.py. */
#include "sgi-machines-embed.c.inc"

static SGIMachines *machines;
static SGIModelTopologyList *topology_summaries;
static SGIModelOfferingList *offering_summaries;
static SGIModelTopology *topologies[ARRAY_SIZE(sgi_topology_json)];

static QObject *sgi_parse(const char *json)
{
    return qobject_from_json(json, &error_abort);
}

/* The members besides the two record lists. */
static QDict *sgi_catalogue_head(void)
{
    QDict *head = qobject_to(QDict, sgi_parse(sgi_machines_head));

    /* A build defect, as a parse failure is: the catalogue is embedded. */
    if (qdict_get_int(head, "version") != SGI_MACHINES_VERSION) {
        error_report("SGI machine catalogue version %" PRId64 ", but this "
                     "build reads version %u", qdict_get_int(head, "version"),
                     SGI_MACHINES_VERSION);
        abort();
    }
    return head;
}

static QList *sgi_parse_records(const char *const *json, size_t count)
{
    QList *list = qlist_new();

    for (size_t i = 0; i < count; i++) {
        qlist_append_obj(list, sgi_parse(json[i]));
    }
    return list;
}

static void sgi_machines_load(void)
{
    QDict *doc;
    Visitor *v;

    if (machines) {
        return;
    }

    doc = sgi_catalogue_head();
    qdict_put(doc, "topologies", sgi_parse_records(
        sgi_topology_json, ARRAY_SIZE(sgi_topology_json)));
    qdict_put(doc, "offerings", sgi_parse_records(
        sgi_offering_json, ARRAY_SIZE(sgi_offering_json)));
    v = qobject_input_visitor_new(QOBJECT(doc));
    visit_type_SGIMachines(v, NULL, &machines, &error_fatal);
    visit_free(v);
    qobject_unref(doc);
}

const SGIMachines *sgi_machines(void)
{
    sgi_machines_load();
    return machines;
}

/* Records holding only the members the embed script's summaries list. */
static void sgi_summaries_load(void)
{
    SGIModelTopologyList **tt = &topology_summaries;
    SGIModelOfferingList **ot = &offering_summaries;
    const QListEntry *entry;
    QList *list;

    if (topology_summaries) {
        return;
    }

    /* Refuse a mismatched version as the whole catalogue's load does. */
    qobject_unref(sgi_catalogue_head());
    list = qobject_to(QList, sgi_parse(sgi_topology_summaries_json));
    QLIST_FOREACH_ENTRY(list, entry) {
        QDict *q = qobject_to(QDict, qlist_entry_obj(entry));
        SGIModelTopology *t = g_new0(SGIModelTopology, 1);
        Visitor *v = qobject_input_visitor_new(
            qdict_get(q, "node-populations"));

        t->name = g_strdup(qdict_get_str(q, "name"));
        t->product = g_strdup(qdict_get_str(q, "product"));
        t->has_machine_default = qdict_haskey(q, "machine-default");
        t->machine_default = t->has_machine_default &&
                             qdict_get_bool(q, "machine-default");
        visit_type_SGIModelNodePopulationList(v, NULL, &t->node_populations,
                                              &error_fatal);
        visit_free(v);
        QAPI_LIST_APPEND(tt, t);
    }
    qobject_unref(list);

    list = qobject_to(QList, sgi_parse(sgi_offering_summaries_json));
    QLIST_FOREACH_ENTRY(list, entry) {
        QDict *q = qobject_to(QDict, qlist_entry_obj(entry));
        SGIModelOffering *o = g_new0(SGIModelOffering, 1);
        Visitor *v = qobject_input_visitor_new(qdict_get(q, "storage"));

        o->product = g_strdup(qdict_get_str(q, "product"));
        o->topology = g_strdup(qdict_get_str(q, "topology"));
        o->nodes = qdict_get_int(q, "nodes");
        o->smp = qdict_get_int(q, "smp");
        if (qdict_haskey(q, "default-topology")) {
            o->default_topology =
                g_strdup(qdict_get_str(q, "default-topology"));
        }
        visit_type_SGIModelStorageItemList(v, NULL, &o->storage, &error_fatal);
        visit_free(v);
        if (qdict_haskey(q, "launch-recipe")) {
            const char *recipe = qdict_get_str(q, "launch-recipe");

            o->has_launch_recipe = true;
            o->launch_recipe = qapi_enum_parse(&SGIModelLaunchRecipe_lookup,
                                               recipe, -1, &error_abort);
        }
        QAPI_LIST_APPEND(ot, o);
    }
    qobject_unref(list);
}

const SGIModelTopologyList *sgi_model_partial_topologies(void)
{
    sgi_summaries_load();
    return topology_summaries;
}

const SGIModelOfferingList *sgi_model_partial_offerings(void)
{
    sgi_summaries_load();
    return offering_summaries;
}

/* Topology @index in the catalogue's order, parsed on first use. */
static const SGIModelTopology *sgi_topology(size_t index)
{
    if (!topologies[index]) {
        QObject *obj = sgi_parse(sgi_topology_json[index]);
        Visitor *v = qobject_input_visitor_new(obj);

        visit_type_SGIModelTopology(v, NULL, &topologies[index], &error_fatal);
        visit_free(v);
        qobject_unref(obj);
    }
    return topologies[index];
}

const SGIModelTopology *sgi_model_find_topology(const char *name)
{
    const SGIModelTopologyList *entry;
    size_t index = 0;

    for (entry = sgi_model_partial_topologies(); entry;
         entry = entry->next, index++) {
        if (!strcmp(entry->value->name, name)) {
            return sgi_topology(index);
        }
    }
    return NULL;
}

const char *sgi_model_default_topology(const char *product)
{
    const SGIModelOfferingList *entry;

    for (entry = sgi_model_partial_offerings(); entry; entry = entry->next) {
        if (!strcmp(entry->value->product, product) &&
            entry->value->default_topology) {
            return entry->value->default_topology;
        }
    }
    return NULL;
}

const SGIModelTopology *sgi_model_machine_topology(const char *product)
{
    const SGIModelTopologyList *entry;
    size_t index = 0;

    for (entry = sgi_model_partial_topologies(); entry;
         entry = entry->next, index++) {
        if (!strcmp(entry->value->product, product) &&
            entry->value->has_machine_default &&
            entry->value->machine_default) {
            return sgi_topology(index);
        }
    }
    return NULL;
}

SGIMachines *qmp_query_sgi_machines(Error **errp)
{
    return QAPI_CLONE(SGIMachines, sgi_machines());
}
