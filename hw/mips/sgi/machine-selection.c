/* SPDX-License-Identifier: BSD-3-Clause */
/* The selection properties every catalogued SGI machine takes. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/visitor.h"
#include "qemu/units.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/mips/sgi/sgi-selection.h"
#include "sgi-compose.h"

/* An Itanium's id is its CPU model; a MIPS processor's is its part. */
static const char *sgi_selection_model(const SGIModelProcessor *processor)
{
    return g_str_equal(processor->kind, "MADISON") ||
           g_str_equal(processor->kind, "MONTECITO") ||
           g_str_equal(processor->kind, "MONTVALE") ? processor->id :
                                                      processor->kind;
}

bool sgi_selection_check_cpu(const SGIMachineBuild *build,
                             const MachineState *machine, Error **errp)
{
    g_autofree char *cpu = cpu_model_from_type(machine->cpu_type);
    const char *model = sgi_selection_model(build->processor);

    if (!g_str_equal(cpu, model)) {
        error_setg(errp, "%s: processor '%s' is an %s, but -cpu names %s; "
                   "leave -cpu out, or name another module with processor=",
                   MACHINE_GET_CLASS(machine)->name, build->processor->id,
                   model, cpu);
        return false;
    }
    return true;
}

/* -smp always sets smp.sockets, so 0 says that there was none. */
void sgi_selection_init(MachineState *machine)
{
    machine->smp.sockets = 0;
}

static SGIMachineBuild *sgi_selection_ask(const SGISelection *selection,
                                          const MachineState *machine,
                                          Error **errp)
{
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autoptr(uint32List) population = selection->population ?
        sgi_population_parse(selection->population) : NULL;
    SGIMachineRequest request = {
        .cpus = machine->smp.sockets ? machine->smp.cpus : 0,
        .nodes = selection->nodes,
        .population = population,
        .processor = selection->processor,
        .modules = selection->modules,
        .has_cables = selection->has_cables,
        .cables = selection->cables,
    };

    if (selection->population && !population) {
        error_setg(errp, "%s: population '%s' is not the processors on each "
                   "node board, colon-separated (4:2)", name,
                   selection->population);
        return NULL;
    }
    return sgi_machine_build_or_error(name, &request, errp);
}

SGIMachineBuild *sgi_selection_build(SGISelection *selection,
                                     MachineState *machine, Error **errp)
{
    g_autoptr(SGIMachineBuild) build =
        sgi_selection_ask(selection, machine, errp);

    if (!machine->smp.sockets) {
        machine->smp.sockets = machine->smp.max_cpus;
    }
    if (build && selection->processor &&
        !sgi_selection_check_cpu(build, machine, errp)) {
        return NULL;
    }
    if (build) {
        selection->nodes = QAPI_LIST_LENGTH(build->population);
    }
    return g_steal_pointer(&build);
}

const char *sgi_selection_cpu_type(const SGISelection *selection,
                                   const MachineClass *mc)
{
    const SGIMachineEntry *m = sgi_machine_entry(mc->name);
    const SGIProcessor *processor =
        sgi_machine_processor(m, selection->processor);
    const char *model = NULL;

    /*
     * Bricks that take no other processor choose it, with none asked. One the
     * machine does not take is refused when it is built.
     */
    for (const SGIModuleList *e = selection->modules;
         !selection->processor && !model && e; e = e->next) {
        const SGIModuleParsed *module = sgi_module_type(e->value->type);

        if (module && g_strv_contains(m->modules, e->value->type) &&
            module->type->processors) {
            model = module->type->processors->value->cpu_type;
        }
    }
    if (!model) {
        /* An unknown processor is refused when the machine is built. */
        model = (processor ? processor :
                 sgi_machine_processor(m, NULL))->cpu_type;
    }
    for (const char *const *type = mc->valid_cpu_types; *type; type++) {
        g_autofree char *valid = cpu_model_from_type(*type);

        if (g_str_equal(valid, model)) {
            return *type;
        }
    }
    g_assert_not_reached();
}

uint64_t sgi_model_ram(const SGIModelTopology *t)
{
    uint64_t mib = 0;

    for (const SGIModelNodeList *node = t->nodes; node; node = node->next) {
        mib += sgi_model_node_mib(node->value);
    }
    return mib * MiB;
}

bool sgi_selection_create_memdev(MachineState *machine, const char *path,
                                 uint64_t bytes, Error **errp)
{
    MachineClass *base = MACHINE_CLASS(object_class_by_name(TYPE_MACHINE));

    if (machine->ram_size == SGI_RAM_UNSET) {
        machine->ram_size = bytes;
    }
    /* A memory backend leaves maxram_size at the unset default. */
    if (machine->maxram_size == SGI_RAM_UNSET) {
        machine->maxram_size = machine->ram_size;
    }
    if (machine->ram_slots || machine->maxram_size != machine->ram_size) {
        error_setg(errp, "%s: the memory has no hotplug, so -m maxmem= and "
                   "slots= are not supported",
                   MACHINE_GET_CLASS(machine)->name);
        return false;
    }
    return base->create_default_memdev(machine, path, errp);
}

void sgi_selection_cleanup(SGISelection *selection)
{
    g_free(selection->population);
    g_free(selection->processor);
    qapi_free_SGIModuleList(selection->modules);
    qapi_free_SGICableList(selection->cables);
}

static SGISelection *sgi_selection(Object *obj, void *opaque)
{
    return (SGISelection *)((char *)obj + (uintptr_t)opaque);
}

/* The machine is built from these, so none can change afterwards. */
static bool sgi_selection_fixed(const char *name, Error **errp)
{
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "%s cannot change once the machine is built", name);
        return true;
    }
    return false;
}

/*
 * With no -smp, give @obj the processors that its selection has so far. The
 * accelerator reads their number before the machine is built.
 */
static void sgi_selection_count(Object *obj, void *opaque)
{
    MachineState *machine = MACHINE(obj);
    g_autoptr(SGIMachineBuild) build = NULL;

    if (machine->smp.sockets ||
        !sgi_machine_entry(MACHINE_GET_CLASS(machine)->name)) {
        return;
    }
    build = sgi_selection_ask(sgi_selection(obj, opaque), machine, NULL);
    if (build) {
        machine->smp.cpus = 0;
        for (const uint32List *n = build->population; n; n = n->next) {
            machine->smp.cpus += n->value;
        }
        machine->smp.max_cpus = machine->smp.cpus;
    }
}

static char **sgi_selection_text(Object *obj, void *opaque, const char *name)
{
    SGISelection *selection = sgi_selection(obj, opaque);

    return g_str_equal(name, "population") ? &selection->population :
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

    if (!sgi_selection_fixed(name, errp) &&
        visit_type_str(v, name, &value, errp)) {
        g_free(*held);
        *held = value;
        sgi_selection_count(obj, opaque);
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
    uint32_t value;

    if (sgi_selection_fixed(name, errp) ||
        !visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (!value) {
        error_setg(errp, "nodes must be at least 1");
        return;
    }
    sgi_selection(obj, opaque)->nodes = value;
    sgi_selection_count(obj, opaque);
}

static void sgi_selection_get_modules(Object *obj, Visitor *v,
                                      const char *name, void *opaque,
                                      Error **errp)
{
    visit_type_SGIModuleList(v, name, &sgi_selection(obj, opaque)->modules,
                             errp);
}

static void sgi_selection_set_modules(Object *obj, Visitor *v,
                                      const char *name, void *opaque,
                                      Error **errp)
{
    SGIModuleList **held = &sgi_selection(obj, opaque)->modules, *value;

    if (!sgi_selection_fixed(name, errp) &&
        visit_type_SGIModuleList(v, name, &value, errp)) {
        qapi_free_SGIModuleList(*held);
        *held = value;
        sgi_selection_count(obj, opaque);
    }
}

static void sgi_selection_get_cables(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    visit_type_SGICableList(v, name, &sgi_selection(obj, opaque)->cables,
                            errp);
}

static void sgi_selection_set_cables(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    SGICableList **held = &sgi_selection(obj, opaque)->cables, *value;

    if (!sgi_selection_fixed(name, errp) &&
        visit_type_SGICableList(v, name, &value, errp)) {
        qapi_free_SGICableList(*held);
        *held = value;
        sgi_selection(obj, opaque)->has_cables = true;
        sgi_selection_count(obj, opaque);
    }
}

void sgi_selection_class_add_properties(ObjectClass *oc, size_t offset)
{
    const SGIMachineEntry *m = sgi_machine_entry(MACHINE_CLASS(oc)->name);
    void *opaque = (void *)(uintptr_t)offset;

    object_class_property_add(oc, "nodes", "uint32", NULL,
                              sgi_selection_get_nodes,
                              sgi_selection_set_nodes, NULL, opaque);
    object_class_property_set_description(oc, "nodes",
        "Node boards to fit, to pick between configurations with as many "
        "processors");
    object_class_property_add(oc, "population", "str", NULL,
                              sgi_selection_get_text, sgi_selection_set_text,
                              NULL, opaque);
    object_class_property_set_description(oc, "population",
        "Processors on each node board, in node order and colon-separated "
        "(4:2); -smp is their sum");
    object_class_property_add(oc, "processor", "str", NULL,
                              sgi_selection_get_text, sgi_selection_set_text,
                              NULL, opaque);
    object_class_property_set_description(oc, "processor",
        "Processor module to fit, by its query-sgi-machines id; it brings its "
        "own -cpu");
    if (!m || !m->modules) {
        return;
    }
    object_class_property_add(oc, "modules", "SGIModuleList", NULL,
                              sgi_selection_get_modules,
                              sgi_selection_set_modules, NULL, opaque);
    object_class_property_set_description(oc, "modules",
        "The machine's modules, in place of the standard ones: "
        "modules.0.type=c-brick,modules.0.at=001c04,modules.0.nodes.0=4 and "
        "so on");
    object_class_property_add(oc, "cables", "SGICableList", NULL,
                              sgi_selection_get_cables,
                              sgi_selection_set_cables, NULL, opaque);
    object_class_property_set_description(oc, "cables",
        "Every cable between the modules, in place of the standard ones: "
        "cables.0.ends.0=001c04/xio,cables.0.ends.1=001i14/a and so on");
}

static void sgi_selection_add_cpu_types(GPtrArray *types,
                                        const SGIProcessorList *processors,
                                        const char *suffix)
{
    for (; processors; processors = processors->next) {
        g_autofree char *type = g_strconcat(processors->value->cpu_type,
                                            suffix, NULL);
        const char *name = g_intern_string(type);

        if (!g_ptr_array_find(types, name, NULL)) {
            g_ptr_array_add(types, (void *)name);
        }
    }
}

void sgi_selection_class_init(ObjectClass *oc, size_t offset,
                              const char *cpu_suffix)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    const SGIMachineEntry *m = sgi_machine_entry(mc->name);
    const SGIMachine *machine = sgi_machine_describe(m);
    GPtrArray *types = g_ptr_array_new();
    g_autofree char *standard = g_strconcat(
        sgi_machine_processor(m, NULL)->cpu_type, cpu_suffix, NULL);

    mc->default_cpu_type = g_intern_string(standard);
    sgi_selection_add_cpu_types(types, machine->processors, cpu_suffix);
    for (const char *const *type = m->modules; type && *type; type++) {
        sgi_selection_add_cpu_types(types,
                                    sgi_module_type(*type)->type->processors,
                                    cpu_suffix);
    }
    g_ptr_array_add(types, NULL);
    mc->valid_cpu_types = (const char *const *)g_ptr_array_free(types, false);
    mc->desc = machine->description;
    mc->default_cpus = sgi_machine_default_cpus(m);
    mc->max_cpus = sgi_machine_max_cpus(m);
    sgi_selection_class_add_properties(oc, offset);
}
