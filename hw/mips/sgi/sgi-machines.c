/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The embedded SGI machine catalogue, parsed a record at a time, and the one
 * place a request for a machine is turned into an exact one.
 * hw/uefi/var-service-json.c parses JSON the same way.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/clone-visitor.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/qapi-visit-sgi-topologies.h"
#include "qapi/qobject-input-visitor.h"
#include "qemu/cutils.h"
#include "qobject/qjson.h"
#include "qobject/qobject.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "sgi-compose.h"

/* The tables scripts/sgi-machines-embed.py writes. */
#include "sgi-machines-embed.c.inc"

static SGIMachine *machines[ARRAY_SIZE(sgi_machine_table)];
static SGIModuleParsed *modules[ARRAY_SIZE(sgi_module_table)];
static SGIModelTopology *builds[ARRAY_SIZE(sgi_build_table)];
static SGIMachineParts *parts[ARRAY_SIZE(sgi_build_table)];

const SGIMachineEntry *sgi_machine_entries(void)
{
    return sgi_machine_table;
}

const SGIMachineEntry *sgi_machine_entry(const char *name)
{
    for (const SGIMachineEntry *m = sgi_machine_table; m->name; m++) {
        if (g_str_equal(m->name, name)) {
            return m;
        }
    }
    return NULL;
}

const SGIMachinesSchema *sgi_machines_schema(void)
{
    return &sgi_schema;
}

const char *sgi_machines_properties(void)
{
    return sgi_properties_json;
}

static Visitor *sgi_visitor(const char *json)
{
    QObject *obj = qobject_from_json(json, &error_abort);
    Visitor *v = qobject_input_visitor_new(obj);

    qobject_unref(obj);
    return v;
}

const SGIMachine *sgi_machine_describe(const SGIMachineEntry *m)
{
    SGIMachine **machine = &machines[m - sgi_machine_table];
    SGIMachineSizeList **sizes;

    if (!*machine) {
        Visitor *v = sgi_visitor(m->describe);

        visit_type_SGIMachine(v, NULL, machine, &error_abort);
        visit_free(v);
        sizes = &(*machine)->sizes;
        while (*sizes) {
            sizes = &(*sizes)->next;
        }
        *sizes = sgi_compose_sizes(m->name);
    }
    return *machine;
}

static SGIModelTopology *sgi_parse_topology(const char *json)
{
    SGIModelTopology *t = NULL;
    Visitor *v = sgi_visitor(json);

    visit_type_SGIModelTopology(v, NULL, &t, &error_abort);
    visit_free(v);
    return t;
}

const SGIModuleParsed *sgi_module_type(const char *name)
{
    for (const SGIModuleEntry *e = sgi_module_table; e->name; e++) {
        SGIModuleParsed **module = &modules[e - sgi_module_table];
        g_autoptr(GPtrArray) records = NULL;
        Visitor *v;

        if (!g_str_equal(e->name, name)) {
            continue;
        }
        if (*module) {
            return *module;
        }
        *module = g_new0(SGIModuleParsed, 1);
        (*module)->root = e->root;
        v = sgi_visitor(e->type);
        visit_type_SGIModuleType(v, NULL, &(*module)->type, &error_abort);
        visit_free(v);
        records = g_ptr_array_new();
        for (const char *const *record = e->records; *record; record++) {
            g_ptr_array_add(records, sgi_parse_topology(*record));
        }
        g_ptr_array_add(records, NULL);
        (*module)->records =
            (SGIModelTopology **)g_ptr_array_steal(records, NULL);
        return *module;
    }
    return NULL;
}

SGIModuleTypeList *sgi_module_types(const char *target)
{
    SGIModuleTypeList *types = NULL, **tail = &types;

    for (const SGIModuleEntry *e = sgi_module_table; e->name; e++) {
        const SGIMachineEntry *m = sgi_machine_table;

        while (m->name && !(g_str_equal(m->target, target) && m->modules &&
                            g_strv_contains(m->modules, e->name))) {
            m++;
        }
        if (m->name) {
            QAPI_LIST_APPEND(tail, QAPI_CLONE(
                SGIModuleType, sgi_module_type(e->name)->type));
        }
    }
    return types;
}

static const SGIBuildEntry *sgi_build_entry(const char *name)
{
    for (const SGIBuildEntry *e = sgi_build_table; e->name; e++) {
        if (g_str_equal(e->name, name)) {
            return e;
        }
    }
    return NULL;
}

const SGIModelTopology *sgi_model_find_topology(const char *name)
{
    const SGIBuildEntry *e = sgi_build_entry(name);
    SGIModelTopology **t = e ? &builds[e - sgi_build_table] : NULL;

    if (e && !*t) {
        *t = sgi_parse_topology(e->build);
    }
    return e ? *t : NULL;
}

/* The parts the catalogue lists for record @name, or NULL. */
static const SGIMachineParts *sgi_build_parts(const char *name)
{
    const SGIBuildEntry *e = sgi_build_entry(name);
    SGIMachineParts **p = &parts[e - sgi_build_table];

    if (e->parts && !*p) {
        Visitor *v = sgi_visitor(e->parts);

        visit_type_SGIMachineParts(v, NULL, p, &error_abort);
        visit_free(v);
    }
    return *p;
}

void sgi_machine_problem(SGIMachineProblemList **problems,
                         SGIMachineProblemCode code, const char *part,
                         const char *format, ...)
{
    SGIMachineProblem *problem = g_new0(SGIMachineProblem, 1);
    va_list args;

    while (*problems) {
        problems = &(*problems)->next;
    }
    va_start(args, format);
    problem->code = code;
    problem->part = g_strdup(part);
    problem->message = g_strdup_vprintf(format, args);
    va_end(args);
    QAPI_LIST_APPEND(problems, problem);
}

/* ---- Processor counts ---- */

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

static bool sgi_population_equal(const uint32List *a, const uint32List *b)
{
    while (a && b && a->value == b->value) {
        a = a->next;
        b = b->next;
    }
    return !a && !b;
}

static unsigned int sgi_population_total(const uint32List *cpus)
{
    unsigned int total = 0;

    for (; cpus; cpus = cpus->next) {
        total += cpus->value;
    }
    return total;
}

unsigned int sgi_machine_default_cpus(const SGIMachineEntry *m)
{
    return sgi_machine_describe(m)->sizes->value->smp;
}

unsigned int sgi_machine_max_cpus(const SGIMachineEntry *m)
{
    unsigned int most = 0;

    for (const SGIMachineSizeList *e = sgi_machine_describe(m)->sizes; e;
         e = e->next) {
        most = MAX(most, e->value->smp);
    }
    /* Bricks can be added to any machine made of them. */
    return !m->builds && sgi_module_type(m->modules[0])->type->letter ?
           SGI_COMPOSED_MAX_NODES * 4 : most;
}

static const SGIProcessor *sgi_processor_named(const SGIProcessorList *list,
                                               const char *id)
{
    while (list && !g_str_equal(list->value->id, id)) {
        list = list->next;
    }
    return list ? list->value : NULL;
}

const SGIProcessor *sgi_machine_processor(const SGIMachineEntry *m,
                                          const char *id)
{
    const SGIProcessorList *own = sgi_machine_describe(m)->processors;
    const SGIProcessor *processor;

    if (!id) {
        while (!own->value->q_default) {
            own = own->next;
        }
        return own->value;
    }
    /* Any brick of the family may be fitted, with its own processors. */
    processor = sgi_processor_named(own, id);
    for (const char *const *type = m->modules; !processor && type && *type;
         type++) {
        const SGIModuleType *kind = sgi_module_type(*type)->type;

        processor = sgi_processor_named(kind->processors, id);
    }
    return processor;
}

bool sgi_processor_takes_memory(const SGIProcessor *processor, uint64_t mib)
{
    const uint32List *size = processor->memory->accepted_mib;

    while (size && size->value != mib) {
        size = size->next;
    }
    return size;
}

uint64_t sgi_model_node_mib(const SGIModelNode *node)
{
    uint64_t total = 0;

    for (const uint64List *bank = node->bank_mib; bank; bank = bank->next) {
        total += bank->value;
    }
    return total;
}

/* ---- From a request to an exact machine ---- */

static const SGIModelProcessor *sgi_first_processor(const SGIModelTopology *t)
{
    for (const SGIModelNodeList *n = t->nodes; n; n = n->next) {
        for (const SGIModelCpuSlotList *s = n->value->cpu_slots; s;
             s = s->next) {
            if (s->value->assembly) {
                return s->value->assembly;
            }
        }
    }
    return NULL;
}

/* @t's choice of processor @id, or with none asked its first. */
static const SGIModelProcessorOption *sgi_processor_option(
    const SGIModelTopology *t, const char *id)
{
    const SGIModelProcessorOptionList *o = t->processor_options;

    while (o && id && !g_str_equal(o->value->assembly->id, id)) {
        o = o->next;
    }
    return o ? o->value : NULL;
}

static bool sgi_takes_processor(const SGIModelTopology *t, const char *id)
{
    const SGIModelProcessor *own = sgi_first_processor(t);

    return !id || sgi_processor_option(t, id) ||
           (!t->processor_options && own && g_str_equal(own->id, id));
}

/*
 * Whether @option's processors come in the sizes @cpus asks of node boards.
 * If not, @refused is the first that they do not.
 */
static bool sgi_option_fits(const SGIModelProcessorOption *option,
                            const uint32List *cpus, unsigned int *refused)
{
    for (; option && cpus; cpus = cpus->next) {
        const uint32List *size = option->cpus_per_node;

        while (size && size->value != cpus->value) {
            size = size->next;
        }
        /* A node board with none takes any. */
        if (!size && cpus->value) {
            *refused = cpus->value;
            return false;
        }
    }
    return true;
}

/* Fit the processor @id asks for to @build's record. */
static void sgi_fit_processor(SGIMachineBuild *build, const char *id)
{
    build->option = sgi_processor_option(build->record, id);
    if (id && build->option &&
        build->record->generation == SGI_MODEL_GENERATION_SN1) {
        sgi_model_fit_processor_option(build->record, build->option);
    }
    build->processor = build->option ? build->option->assembly :
                                       sgi_first_processor(build->record);
}

SGIMachineBuild *sgi_machine_build_record(const SGIModelTopology *t,
                                          const SGIMachineRequest *request,
                                          Error **errp)
{
    const SGIModelProcessorOption *option =
        sgi_processor_option(t, request->processor);
    unsigned int refused;

    if (!sgi_takes_processor(t, request->processor)) {
        return NULL;
    }
    for (const SGIModelNodePopulationList *r = t->node_populations; r;
         r = r->next) {
        const SGIModelNodePopulation *row = r->value;

        if (row->grade == SGI_MODEL_EVIDENCE_GRADE_UNKNOWN ||
            (request->nodes &&
             request->nodes != QAPI_LIST_LENGTH(row->nodes))) {
            continue;
        }
        for (const SGIModelCpuPopulationList *p =
             row->supported_cpu_populations; p; p = p->next) {
            const uint32List *cpus = p->value->cpus_per_node;
            const SGIModelTopology *view;
            SGIMachineBuild *build;

            if ((request->population &&
                 !sgi_population_equal(request->population, cpus)) ||
                (request->cpus &&
                 request->cpus != sgi_population_total(cpus)) ||
                !sgi_option_fits(option, cpus, &refused)) {
                continue;
            }
            view = sgi_model_population_view(t, row, errp);
            if (!view) {
                return NULL;
            }
            build = g_new0(SGIMachineBuild, 1);
            build->record = QAPI_CLONE(SGIModelTopology, view);
            build->population = QAPI_CLONE(uint32List, cpus);
            sgi_fit_processor(build, request->processor);
            return build;
        }
    }
    return NULL;
}

static SGIMachineBuild *sgi_build_listed(const SGIMachineEntry *m,
                                         const SGIMachineRequest *request)
{
    for (const char *const *name = m->builds; *name; name++) {
        SGIMachineBuild *build = sgi_machine_build_record(
            sgi_model_find_topology(*name), request, &error_abort);

        if (build) {
            /* Messages name the machine, not which of its records this is. */
            g_free(build->record->name);
            build->record->name = g_strdup(m->name);
            build->parts = sgi_build_parts(*name);
            return build;
        }
    }
    return NULL;
}

/* Whether @request takes several of the chassis that @m's own records are. */
static bool sgi_is_racked(const SGIMachineEntry *m,
                          const SGIMachineRequest *request)
{
    const SGIMachine *machine = sgi_machine_describe(m);
    unsigned int boards = request->population ?
        QAPI_LIST_LENGTH(request->population) : request->nodes;

    if (!m->builds || machine->max_modules < 2) {
        return false;
    }
    if (request->modules) {
        return request->modules->next;
    }
    for (const SGIMachineSizeList *s = machine->sizes; s && !boards;
         s = s->next) {
        boards = s->value->smp == request->cpus ? s->value->nodes : 0;
    }
    return boards > sgi_module_type(m->modules[0])->type->nodes;
}

/*
 * "1, 2 or 4": the numbers of processors, or of @boards, that @m comes with
 * where the rest of @request is met. NULL if none does.
 */
static char *sgi_machine_sizes_text(const SGIMachineEntry *m,
                                    const SGIMachineRequest *request,
                                    bool boards)
{
    const SGIMachineSizeList *sizes = sgi_machine_describe(m)->sizes;
    g_autofree unsigned int *found = g_new(unsigned int,
                                           QAPI_LIST_LENGTH(sizes));
    unsigned int count = 0;
    GString *text;

    for (const SGIMachineSizeList *s = sizes; s; s = s->next) {
        unsigned int value = boards ? s->value->nodes : s->value->smp, at = 0;
        SGIMachineRequest one = {
            .cpus = s->value->smp, .nodes = s->value->nodes,
            .processor = request->processor,
        };
        g_autoptr(SGIMachineBuild) build =
            m->builds ? sgi_build_listed(m, &one) : NULL;

        if ((m->builds && !build && !sgi_is_racked(m, &one)) ||
            (!boards && request->nodes && request->nodes != s->value->nodes)) {
            continue;
        }
        while (at < count && found[at] < value) {
            at++;
        }
        if (at == count || found[at] != value) {
            memmove(&found[at + 1], &found[at], (count - at) * sizeof(*found));
            found[at] = value;
            count++;
        }
    }
    if (!count) {
        return NULL;
    }
    text = g_string_new(NULL);
    for (unsigned int i = 0; i < count; i++) {
        g_string_append_printf(text, "%s%u", !i ? "" :
                               i + 1 == count ? " or " : ", ", found[i]);
    }
    return g_string_free(text, false);
}

/* Report that @m comes in no size that meets @request. */
static void sgi_refuse_size(const SGIMachineEntry *m,
                            const SGIMachineRequest *request,
                            SGIMachineProblemList **problems)
{
    const char *processor = request->processor;
    g_autofree char *part = NULL, *sizes = NULL;
    const char *what = "processor";

    if (request->population) {
        part = sgi_population_text(request->population);
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            part, "%s%s%s takes no population '%s'", m->name,
                            processor ? " with processor " : "",
                            processor ? processor : "", part);
        return;
    }
    sizes = sgi_machine_sizes_text(m, request, false);
    if (!sizes) {
        sizes = sgi_machine_sizes_text(m, request, true);
        what = "node board";
        part = g_strdup_printf("%u", request->nodes);
    } else {
        part = g_strdup_printf("%u", request->cpus);
    }
    sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION, part,
                        "%s%s%s takes %s %s%s, not %s%s", m->name,
                        processor ? " with processor " : "",
                        processor ? processor : "", sizes, what,
                        g_str_equal(sizes, "1") ? "" : "s", part,
                        m->builds && sgi_machine_describe(m)->max_modules < 2 ?
                        "" : ", unless modules= lays it out");
}

/* The number of a machine's only module. */
#define SGI_ONLY_MODULE "1"

/* Whether @modules is the one module that a fixed machine @m is. */
static bool sgi_check_only_module(const SGIMachineEntry *m,
                                  const SGIModuleList *modules,
                                  SGIMachineProblemList **problems)
{
    const SGIModule *module = modules->value;

    if (!m->modules) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            m->name, "%s is not made of modules", m->name);
    } else if (!g_str_equal(module->type, m->modules[0])) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            module->at, "%s takes no module '%s'; it takes %s",
                            m->name, module->type, m->modules[0]);
    } else if (modules->next) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            modules->next->value->at, "%s of more than one "
                            "module is not modelled%s", m->name,
                            g_str_equal(m->name, "tezro-rack") ?
                            ": its second enclosure has no processors and "
                            "no IO9" : "");
    } else if (!g_str_equal(module->at, SGI_ONLY_MODULE)) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            module->at, "the only module of %s is at "
                            SGI_ONLY_MODULE ", not %s", m->name, module->at);
    } else if (module->has_partition) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            module->at, "%s has no partitions", m->name);
    } else {
        return true;
    }
    return false;
}

static SGIMachineBuild *sgi_build_fixed(const SGIMachineEntry *m,
                                        const SGIMachineRequest *request,
                                        SGIMachineProblemList **problems)
{
    SGIMachineBuild *build;

    if (request->cables) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_CABLE,
                            m->name, "%s has no modules to cable together",
                            m->name);
        return NULL;
    }
    build = sgi_build_listed(m, request);
    if (!build) {
        sgi_refuse_size(m, request, problems);
    } else if (m->modules) {
        SGIModule *module = g_new0(SGIModule, 1);

        module->type = g_strdup(m->modules[0]);
        module->at = g_strdup(SGI_ONLY_MODULE);
        module->has_nodes = true;
        module->nodes = QAPI_CLONE(uint32List, build->population);
        QAPI_LIST_PREPEND(build->modules, module);
        build->record->modules->value->at = g_strdup(SGI_ONLY_MODULE);
        for (SGIModelGraphicsSlotList *e = build->record->graphics ?
             build->record->graphics->slots : NULL; e; e = e->next) {
            if (sgi_module_has_slot(sgi_module_type(module->type)->type,
                                    e->value)) {
                e->value->at = g_strdup(SGI_ONLY_MODULE);
            }
        }
    }
    return build;
}

/* Whether a node board of @type may have @cpus processors, and has some. */
static bool sgi_type_takes(const SGIModuleType *type, unsigned int cpus)
{
    const uint32List *n = type->processors->value->cpus_per_node;

    while (n && n->value != cpus) {
        n = n->next;
    }
    return n && cpus;
}

/*
 * Write out the processors modules leave open: their share of @cpus where it
 * comes out as counts their type has, or else what the type comes with.
 */
static void sgi_fill_modules(SGIModuleList *list, unsigned int cpus)
{
    g_autoptr(uint32List) counts = NULL;
    unsigned int said = 0, open = 0;
    const uint32List *share;
    bool fits = true;

    for (const SGIModuleList *e = list; e; e = e->next) {
        const SGIModuleParsed *type = sgi_module_type(e->value->type);

        if (e->value->has_nodes) {
            said += sgi_population_total(e->value->nodes);
        } else if (type) {
            open += type->type->nodes;
        }
    }
    if (cpus > said) {
        counts = sgi_spread_processors(cpus - said, open);
    }
    share = counts;
    for (const SGIModuleList *e = list; e && fits; e = e->next) {
        const SGIModuleParsed *type = sgi_module_type(e->value->type);

        for (unsigned int i = 0;
             type && !e->value->has_nodes && i < type->type->nodes; i++) {
            fits = share && sgi_type_takes(type->type, share->value);
            share = share ? share->next : NULL;
        }
    }
    share = fits ? counts : NULL;
    for (; list; list = list->next) {
        const SGIModuleParsed *type = sgi_module_type(list->value->type);
        uint32List **tail = &list->value->nodes;

        if (!type || list->value->has_nodes) {
            continue;
        }
        list->value->has_nodes = type->type->nodes;
        for (unsigned int i = 0; i < type->type->nodes; i++) {
            QAPI_LIST_APPEND(
                tail, share ? share->value :
                type->type->processors->value->cpus_per_node->value);
            share = share ? share->next : NULL;
        }
    }
}

static SGIMachineBuild *sgi_build_composed(const SGIMachineEntry *m,
                                           const SGIMachineRequest *request,
                                           SGIMachineProblemList **problems)
{
    g_autoptr(SGIMachineBuild) build = g_new0(SGIMachineBuild, 1);
    g_autofree char *cpus = NULL;
    uint32List **tail = &build->population;
    unsigned int total, refused;

    build->modules = request->modules ?
        QAPI_CLONE(SGIModuleList, request->modules) :
        sgi_compose_modules(m->name, request);
    if (!build->modules) {
        sgi_refuse_size(m, request, problems);
        return NULL;
    }
    sgi_fill_modules(build->modules, request->cpus);
    for (const SGIModuleList *e = build->modules; e; e = e->next) {
        for (const uint32List *n = e->value->nodes; n; n = n->next) {
            QAPI_LIST_APPEND(tail, n->value);
        }
    }
    build->cables = QAPI_CLONE(SGICableList, request->cables);
    build->record = sgi_compose(m->name, request->processor, build->modules,
                                !request->has_cables, &build->cables,
                                problems);
    if (!build->record) {
        return NULL;
    }
    total = sgi_population_total(build->population);
    cpus = sgi_population_text(build->population);
    if (total > sgi_machine_max_cpus(m)) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            cpus, "%s holds at most %u processors, not %u",
                            m->name, sgi_machine_max_cpus(m), total);
        return NULL;
    }
    if (request->cpus && request->cpus != total) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            cpus, "the modules' node boards hold %s "
                            "processors, %u in all, not the %u asked for",
                            cpus, total, request->cpus);
        return NULL;
    }
    if (!total ||
        (request->nodes &&
         request->nodes != QAPI_LIST_LENGTH(build->population)) ||
        (request->population &&
         !sgi_population_equal(request->population, build->population))) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            cpus, "the modules' node boards hold %s "
                            "processors, %u in all, which is not what is "
                            "asked for", cpus, total);
        return NULL;
    }
    sgi_fit_processor(build, request->processor);
    if (!sgi_option_fits(build->option, build->population, &refused)) {
        g_autoptr(GString) known = g_string_new(NULL);

        for (const uint32List *n = build->option->cpus_per_node; n;
             n = n->next) {
            g_string_append_printf(known, "%s%u", known->len ? " or " : "",
                                   n->value);
        }
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            cpus, "processor '%s' comes %s to a node board, "
                            "not %u", build->processor->id, known->str,
                            refused);
        return NULL;
    }
    return g_steal_pointer(&build);
}

/* The first standard size of @m, on @nodes if not 0, @processor comes in. */
static SGIMachineBuild *sgi_build_default(const SGIMachineEntry *m,
                                          const char *processor,
                                          unsigned int nodes)
{
    const SGIMachineSizeList *size = sgi_machine_describe(m)->sizes;
    SGIMachineBuild *build = NULL;

    for (; size && !build; size = size->next) {
        SGIMachineRequest one = {
            .cpus = size->value->smp, .nodes = size->value->nodes,
            .processor = processor,
        };
        SGIMachineProblemList *none = NULL;

        if (nodes && size->value->nodes != nodes) {
            continue;
        }
        build = sgi_build_composed(m, &one, &none);
        qapi_free_SGIMachineProblemList(none);
    }
    return build;
}

SGIMachineBuild *sgi_machine_build(const char *machine,
                                   const SGIMachineRequest *asked,
                                   SGIMachineProblemList **problems)
{
    const SGIMachineEntry *m = sgi_machine_entry(machine);
    SGIMachineRequest fixed = *asked;
    const SGIMachineRequest *request = &fixed;
    unsigned int total, boards;
    SGIMachineBuild *build = NULL;
    bool composed;

    composed = !m->builds || sgi_is_racked(m, asked);
    /* A fixed machine's module says no more than a population does. */
    if (!composed && asked->modules) {
        const SGIModule *module = asked->modules->value;

        if (!sgi_check_only_module(m, asked->modules, problems)) {
            return NULL;
        }
        if (module->has_nodes) {
            fixed.population = module->nodes;
        }
    }
    total = sgi_population_total(request->population);
    boards = QAPI_LIST_LENGTH(request->population);

    if (request->population && ((request->cpus && request->cpus != total) ||
                                (request->nodes && request->nodes != boards))) {
        g_autofree char *text = sgi_population_text(request->population);

        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_POPULATION,
                            text, "population '%s' is %u processor%s on %u "
                            "node board%s, which is not what is asked for",
                            text, total, total == 1 ? "" : "s", boards,
                            boards == 1 ? "" : "s");
        return NULL;
    }
    if (request->processor && !sgi_machine_processor(m, request->processor)) {
        g_autoptr(GString) ids = g_string_new(NULL);

        for (const SGIProcessorList *p = sgi_machine_describe(m)->processors;
             p; p = p->next) {
            g_string_append_printf(ids, "%s%s", ids->len ? ", " : "",
                                   p->value->id);
        }
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_PROCESSOR,
                            request->processor, "%s takes no processor '%s'; "
                            "it takes %s", machine, request->processor,
                            ids->str);
        return NULL;
    }
    if (!m->builds && request->processor && !request->cpus &&
        !request->population && !request->modules) {
        build = sgi_build_default(m, request->processor, request->nodes);
    }
    if (!build) {
        build = composed ? sgi_build_composed(m, request, problems) :
                           sgi_build_fixed(m, request, problems);
    }
    if (build) {
        build->machine = m;
    }
    return build;
}

SGIMachineBuild *sgi_machine_build_or_error(const char *machine,
                                            const SGIMachineRequest *request,
                                            Error **errp)
{
    g_autoptr(SGIMachineProblemList) problems = NULL;
    SGIMachineBuild *build = sgi_machine_build(machine, request, &problems);

    if (!build) {
        error_setg(errp, "%s", problems->value->message);
    }
    return build;
}

void sgi_machine_build_free(SGIMachineBuild *build)
{
    if (build) {
        qapi_free_SGIModelTopology(build->record);
        qapi_free_uint32List(build->population);
        qapi_free_SGIModuleList(build->modules);
        qapi_free_SGICableList(build->cables);
        g_free(build);
    }
}

/* ---- The stores of every configuration of a machine ---- */

/* @name as it is on the @index'th of several of @module. */
static char *sgi_store_name(const SGIModuleParsed *module, const char *name,
                            unsigned int index)
{
    size_t kind = strcspn(name, "0123456789");

    if (*name == '@') {
        return g_strdup_printf("%s%u%s", module->root, index, name + 1);
    }
    return g_strdup_printf("%.*s%u%s", (int)kind, name, index,
                           name + kind + strspn(name + kind, "0123456789"));
}

/* The stores of as many modules of type @module as @m can have. */
static void sgi_add_module_stores(GPtrArray *names, const SGIMachineEntry *m,
                                  const SGIModuleParsed *module)
{
    g_autoptr(SGIStoreList) stores = sgi_describe_stores(module->records[0]);
    unsigned int most = !module->type->letter ?
        MIN(SGI_COMPOSED_MAX_CHASSIS, sgi_machine_max_cpus(m)) :
        module->type->nodes ? SGI_COMPOSED_MAX_NODES : SGI_COMPOSED_MAX_BRICKS;

    for (const SGIStoreList *s = stores; s; s = s->next) {
        if (*s->value->name == '@' && !sgi_module_numbered(module)) {
            /* One alone has no number. */
            g_ptr_array_add(names, g_strconcat(module->root,
                                               s->value->name + 1, NULL));
        }
        for (unsigned int i = 0; i < most; i++) {
            g_ptr_array_add(names, sgi_store_name(module, s->value->name, i));
        }
    }
}

static void sgi_add_stores(GPtrArray *names, SGIMachineBuild *build)
{
    g_autoptr(SGIMachineParts) described = sgi_describe_parts(build);

    for (const SGIStoreList *s = described->stores; s; s = s->next) {
        g_ptr_array_add(names, g_strdup(s->value->name));
    }
}

char **sgi_machine_store_names(const SGIMachineEntry *m)
{
    g_autoptr(GPtrArray) names = g_ptr_array_new();

    for (const char *const *type = m->modules; !m->builds && *type; type++) {
        sgi_add_module_stores(names, m, sgi_module_type(*type));
    }
    for (const char *const *name = m->builds; name && *name; name++) {
        g_autoptr(SGIMachineBuild) build = sgi_machine_build_record(
            sgi_model_find_topology(*name), &(SGIMachineRequest) { },
            &error_abort);

        build->parts = sgi_build_parts(*name);
        sgi_add_stores(names, build);
    }
    if (m->builds && sgi_machine_describe(m)->max_modules > 1) {
        /* A second module changes the names of what both have. */
        g_autoptr(SGIMachineBuild) build = sgi_machine_build_or_error(
            m->name, &(SGIMachineRequest) {
                .cpus = sgi_machine_max_cpus(m) }, &error_abort);

        sgi_add_stores(names, build);
    }
    g_ptr_array_add(names, NULL);
    return (char **)g_ptr_array_steal(names, NULL);
}
