/* SPDX-License-Identifier: BSD-3-Clause */
/* The selection properties every catalogued SGI machine takes. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/mips/sgi/sgi-selection.h"

static bool sgi_selection_check_population(const SGITopology *t,
                                           const SGIProcessor *processor,
                                           const MachineState *machine,
                                           const char *text,
                                           unsigned int nodes, Error **errp)
{
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autoptr(uint32List) cpus = sgi_population_parse(text);
    unsigned int total = 0;

    for (const uint32List *n = cpus; n; n = n->next) {
        total += n->value;
    }
    if (!cpus || QAPI_LIST_LENGTH(cpus) != nodes ||
        !sgi_population_listed(t->populations, cpus) ||
        (processor->has_populations &&
         !sgi_population_listed(processor->populations, cpus))) {
        error_setg(errp, "%s: topology '%s' with %u node board%s and "
                   "processor '%s' accepts no population %s", name, t->name,
                   nodes, nodes == 1 ? "" : "s", processor->id, text);
        return false;
    }
    if (total != machine->smp.cpus) {
        error_setg(errp, "%s: population=%s and -smp %u disagree", name, text,
                   machine->smp.cpus);
        return false;
    }
    return true;
}

bool sgi_selection_check(const SGISelection *selection,
                         const MachineState *machine, const char *topology,
                         unsigned int nodes, Error **errp)
{
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autofree char *cpu_model = cpu_model_from_type(machine->cpu_type);
    const SGIProcessor *processor;
    const SGITopology *t;

    if (selection->topology && !g_str_equal(selection->topology, topology)) {
        error_setg(errp, "%s: unknown topology '%s'; the only topology is %s",
                   name, selection->topology, topology);
        return false;
    }
    if (selection->nodes && selection->nodes != nodes) {
        error_setg(errp, "%s: topology '%s' has %u node board%s, not %u",
                   name, topology, nodes, nodes == 1 ? "" : "s",
                   selection->nodes);
        return false;
    }
    if (!selection->population && !selection->processor) {
        return true;
    }
    t = sgi_topology_describe(topology);
    if (!t) {
        error_setg(errp, "%s: topology '%s' has no processor or population "
                   "choice", name, topology);
        return false;
    }
    processor = sgi_topology_processor(t, selection->processor);
    if (!processor) {
        error_setg(errp, "%s: topology '%s' offers no processor '%s'; the "
                   "default is '%s'", name, topology, selection->processor,
                   sgi_topology_processor(t, NULL)->id);
        return false;
    }
    if (!g_str_equal(cpu_model, processor->cpu_type)) {
        error_setg(errp, "%s: processor '%s' is an %s, but -cpu names %s; "
                   "pass -cpu %s", name, processor->id, processor->cpu_type,
                   cpu_model, processor->cpu_type);
        return false;
    }
    return !selection->population ||
           sgi_selection_check_population(t, processor, machine,
                                          selection->population, nodes, errp);
}

void sgi_selection_cleanup(SGISelection *selection)
{
    g_free(selection->topology);
    g_free(selection->population);
    g_free(selection->processor);
}

static SGISelection *sgi_selection(Object *obj, void *opaque)
{
    return (SGISelection *)((char *)obj + (uintptr_t)opaque);
}

static char **sgi_selection_text(Object *obj, void *opaque, const char *name)
{
    SGISelection *selection = sgi_selection(obj, opaque);

    return g_str_equal(name, "topology") ? &selection->topology :
           g_str_equal(name, "population") ? &selection->population :
           &selection->processor;
}

static void sgi_selection_get_text(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    char *value = *sgi_selection_text(obj, opaque, name);

    value = value ? value : (char *)"";
    visit_type_str(v, name, &value, errp);
}

static void sgi_selection_set_text(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    char **held = sgi_selection_text(obj, opaque, name);
    char *value;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "%s cannot change once the machine is built", name);
        return;
    }
    if (visit_type_str(v, name, &value, errp)) {
        g_free(*held);
        *held = *value ? g_strdup(value) : NULL;
        g_free(value);
    }
}

static void sgi_selection_get_nodes(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &sgi_selection(obj, opaque)->nodes, errp);
}

static void sgi_selection_set_nodes(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "%s cannot change once the machine is built", name);
        return;
    }
    visit_type_uint32(v, name, &sgi_selection(obj, opaque)->nodes, errp);
}

void sgi_selection_class_add_properties(ObjectClass *oc, size_t offset)
{
    static const struct {
        const char *name;
        const char *description;
    } text[] = {
        { "topology", "Topology to build (query-sgi-machines lists them)" },
        { "population", "Processors on each node board, in node order and "
          "colon-separated (4:2); it must agree with -smp" },
        { "processor", "Processor module to fit, by its query-sgi-machines "
          "id; -cpu must name its part" },
    };
    void *opaque = (void *)(uintptr_t)offset;

    for (size_t i = 0; i < ARRAY_SIZE(text); i++) {
        if (object_class_property_find(oc, text[i].name)) {
            continue;
        }
        object_class_property_add(oc, text[i].name, "str", NULL,
                                  sgi_selection_get_text,
                                  sgi_selection_set_text, NULL, opaque);
        object_class_property_set_description(oc, text[i].name,
                                              text[i].description);
    }
    if (!object_class_property_find(oc, "nodes")) {
        object_class_property_add(oc, "nodes", "uint32", NULL,
                                  sgi_selection_get_nodes,
                                  sgi_selection_set_nodes, NULL, opaque);
        object_class_property_set_description(oc, "nodes",
                                              "Node boards to fit");
    }
}
