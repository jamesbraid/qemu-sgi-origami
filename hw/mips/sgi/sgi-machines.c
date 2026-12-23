/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The embedded SGI machine catalogue, parsed a record at a time.
 * hw/uefi/var-service-json.c parses JSON the same way.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/qapi-visit-sgi-topologies.h"
#include "qapi/qobject-input-visitor.h"
#include "qemu/cutils.h"
#include "qobject/qjson.h"
#include "qobject/qobject.h"
#include "hw/mips/sgi/sgi-machines.h"

/* The tables scripts/sgi-machines-embed.py writes. */
#include "sgi-machines-embed.c.inc"

static SGITopology *descriptions[ARRAY_SIZE(sgi_topology_table)];
static SGIModelTopology *topologies[ARRAY_SIZE(sgi_topology_table)];

const SGIMachineEntry *sgi_machine_entries(void)
{
    return sgi_machine_table;
}

const SGITopologyEntry *sgi_topology_entries(void)
{
    return sgi_topology_table;
}

const SGIMachinesSchema *sgi_machines_schema(void)
{
    return &sgi_schema;
}

const char *sgi_machines_properties(void)
{
    return sgi_properties_json;
}

char *sgi_machine_topology_names(const char *machine)
{
    GString *names = g_string_new(NULL);

    for (const SGITopologyEntry *e = sgi_topology_table; e->name; e++) {
        if (g_str_equal(e->machine, machine)) {
            g_string_append_printf(names, "%s%s", names->len ? ", " : "",
                                   e->name);
        }
    }
    return g_string_free(names, false);
}

static const SGITopologyEntry *sgi_topology_entry(const char *name)
{
    for (const SGITopologyEntry *e = sgi_topology_table; e->name; e++) {
        if (g_str_equal(e->name, name)) {
            return e;
        }
    }
    return NULL;
}

static Visitor *sgi_visitor(const char *json)
{
    QObject *obj = qobject_from_json(json, &error_abort);
    Visitor *v = qobject_input_visitor_new(obj);

    qobject_unref(obj);
    return v;
}

const SGITopology *sgi_topology_describe(const char *name)
{
    const SGITopologyEntry *e = sgi_topology_entry(name);
    SGITopology **t = e ? &descriptions[e - sgi_topology_table] : NULL;

    if (e && !*t) {
        Visitor *v = sgi_visitor(e->describe);

        visit_type_SGITopology(v, NULL, t, &error_abort);
        visit_free(v);
    }
    return e ? *t : NULL;
}

static const SGIModelTopology *sgi_topology_build(const SGITopologyEntry *e)
{
    SGIModelTopology **t = &topologies[e - sgi_topology_table];

    if (!*t) {
        Visitor *v = sgi_visitor(e->build);

        visit_type_SGIModelTopology(v, NULL, t, &error_abort);
        visit_free(v);
    }
    return *t;
}

const SGIModelTopology *sgi_model_find_topology(const char *name)
{
    const SGITopologyEntry *e = sgi_topology_entry(name);

    return e ? sgi_topology_build(e) : NULL;
}

const SGIModelTopology *sgi_model_find_product_topology(const char *machine,
                                                        const char *name)
{
    const SGITopologyEntry *e = sgi_topology_entry(name);

    return e && g_str_equal(e->machine, machine) ? sgi_topology_build(e) :
           NULL;
}

const char *sgi_model_default_topology(const char *machine)
{
    for (const SGIMachineEntry *m = sgi_machine_table; m->name; m++) {
        if (g_str_equal(m->name, machine)) {
            return m->default_topology;
        }
    }
    return NULL;
}

const SGIModelTopology *sgi_model_machine_topology(const char *machine)
{
    for (const SGITopologyEntry *e = sgi_topology_table; e->name; e++) {
        if (e->describes_machine && g_str_equal(e->machine, machine)) {
            return sgi_topology_build(e);
        }
    }
    return NULL;
}

unsigned int sgi_machine_product_min_cpus(const char *machine)
{
    unsigned int min_cpus = UINT_MAX;

    for (const SGITopologyEntry *e = sgi_topology_table; e->name; e++) {
        if (g_str_equal(e->machine, machine)) {
            min_cpus = MIN(min_cpus, e->min_cpus);
        }
    }
    g_assert(min_cpus != UINT_MAX);
    return min_cpus;
}

unsigned int sgi_machine_product_max_cpus(const char *machine)
{
    unsigned int max_cpus = 0;

    for (const SGITopologyEntry *e = sgi_topology_table; e->name; e++) {
        if (g_str_equal(e->machine, machine)) {
            max_cpus = MAX(max_cpus, e->max_cpus);
        }
    }
    return max_cpus;
}

const SGIProcessor *sgi_topology_processor(const SGITopology *t,
                                           const char *id)
{
    for (const SGIProcessorList *p = t->processors; p; p = p->next) {
        if (id ? g_str_equal(p->value->id, id) : p->value->q_default) {
            return p->value;
        }
    }
    return NULL;
}

bool sgi_population_equal(const uint32List *a, const uint32List *b)
{
    while (a && b && a->value == b->value) {
        a = a->next;
        b = b->next;
    }
    return !a && !b;
}

bool sgi_population_listed(const SGIPopulationList *list,
                           const uint32List *cpus)
{
    while (list && !sgi_population_equal(list->value->u.cpus_per_node, cpus)) {
        list = list->next;
    }
    return list;
}

uint32List *sgi_first_population(const SGITopology *t,
                                 const SGIProcessor *processor,
                                 unsigned int nodes)
{
    const SGIPopulationList *p = processor && processor->has_populations ?
        processor->populations : t->populations;

    while (p && nodes &&
           QAPI_LIST_LENGTH(p->value->u.cpus_per_node) != nodes) {
        p = p->next;
    }
    return p ? p->value->u.cpus_per_node : NULL;
}

bool sgi_processor_takes_memory(const SGIProcessor *processor, uint64_t mib)
{
    const uint32List *size = processor->memory->accepted_mib;

    while (size && size->value != mib) {
        size = size->next;
    }
    return size;
}

char *sgi_population_text(const uint32List *cpus)
{
    GString *text = g_string_new(NULL);

    for (; cpus; cpus = cpus->next) {
        g_string_append_printf(text, "%s%u", text->len ? ":" : "",
                               cpus->value);
    }
    return g_string_free(text, false);
}

uint32List *sgi_population_parse(const char *text)
{
    g_auto(GStrv) counts = g_strsplit(text, ":", -1);
    g_autoptr(uint32List) cpus = NULL;
    uint32List **tail = &cpus;

    for (char **count = counts; *count; count++) {
        unsigned int value;

        /* Plain counts only: no sign, space or leading zero. */
        if (!g_ascii_isdigit(**count) || (**count == '0' && (*count)[1]) ||
            qemu_strtoui(*count, NULL, 10, &value) < 0) {
            return NULL;
        }
        QAPI_LIST_APPEND(tail, value);
    }
    return g_steal_pointer(&cpus);
}
