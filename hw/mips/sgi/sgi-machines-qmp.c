/* SPDX-License-Identifier: BSD-3-Clause */
/* query-sgi-machines and check-sgi-machine (qapi/sgi-machines.json). */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/clone-visitor.h"
#include "qapi/qapi-commands-sgi-machines.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/qobject-input-visitor.h"
#include "qemu/target-info.h"
#include "qobject/qjson.h"
#include "qobject/qobject.h"
#include "hw/core/boards.h"
#include "hw/mips/sgi/sgi-selection.h"

/* Whether this emulator both runs @m's firmware and was built with it. */
static bool sgi_machine_registered(const SGIMachineEntry *m)
{
    g_autofree char *type = g_strconcat(m->name, TYPE_MACHINE_SUFFIX, NULL);

    return g_str_equal(m->target, target_name()) &&
           object_class_by_name(type);
}

static SGIMachine *sgi_machine_describe(const SGIMachineEntry *m)
{
    SGIMachine *machine = g_new0(SGIMachine, 1);
    SGITopologyList **tail = &machine->topologies;

    machine->name = g_strdup(m->name);
    machine->default_topology = g_strdup(m->default_topology);
    for (const SGITopologyEntry *t = sgi_topology_entries(); t->name; t++) {
        if (g_str_equal(t->machine, m->name)) {
            QAPI_LIST_APPEND(tail, QAPI_CLONE(SGITopology,
                                              sgi_topology_describe(t->name)));
        }
    }
    return machine;
}

SGIMachines *qmp_query_sgi_machines(Error **errp)
{
    SGIMachines *machines = g_new0(SGIMachines, 1);
    SGIMachineList **tail = &machines->machines;
    QObject *properties = qobject_from_json(sgi_machines_properties(),
                                            &error_abort);
    Visitor *v = qobject_input_visitor_new(properties);

    machines->schema = QAPI_CLONE(SGIMachinesSchema, sgi_machines_schema());
    machines->target = g_strdup(target_name());
    for (const SGIMachineEntry *m = sgi_machine_entries(); m->name; m++) {
        if (sgi_machine_registered(m)) {
            QAPI_LIST_APPEND(tail, sgi_machine_describe(m));
        }
    }
    visit_type_SGIPropertyDefinitionList(v, NULL, &machines->properties,
                                         &error_abort);
    visit_free(v);
    qobject_unref(properties);
    return machines;
}

static void G_GNUC_PRINTF(4, 5)
sgi_problem(SGIMachineCheck *check, SGIMachineProblemCode code,
            const char *part, const char *format, ...)
{
    SGIMachineProblem *problem = g_new0(SGIMachineProblem, 1);
    SGIMachineProblemList **tail = &check->problems;
    va_list args;

    while (*tail) {
        tail = &(*tail)->next;
    }
    va_start(args, format);
    problem->code = code;
    problem->part = g_strdup(part);
    problem->message = g_strdup_vprintf(format, args);
    va_end(args);
    QAPI_LIST_APPEND(tail, problem);
}

static const SGITopology *sgi_check_topology(SGIMachineCheck *check,
                                             const char *machine,
                                             const char *topology)
{
    const SGIMachineEntry *m = sgi_machine_entries();
    g_autofree char *names = NULL;

    while (m->name && !g_str_equal(m->name, machine)) {
        m++;
    }
    if (!m->name || !sgi_machine_registered(m)) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_UNKNOWN_MACHINE, machine,
                    "qemu-system-%s has no SGI machine type '%s'",
                    target_name(), machine);
        return NULL;
    }
    topology = topology ? topology : m->default_topology;
    for (const SGITopologyEntry *t = sgi_topology_entries(); t->name; t++) {
        if (topology && g_str_equal(t->name, topology) &&
            g_str_equal(t->machine, machine)) {
            return sgi_topology_describe(topology);
        }
    }
    names = sgi_machine_topology_names(machine);
    sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_UNKNOWN_TOPOLOGY,
                topology ? topology : machine,
                topology ? "%s does not build topology '%s'; it builds %s" :
                "%s has no default topology%s; name one of %s", machine,
                topology ? topology : "", names);
    return NULL;
}

static void sgi_check_processor(SGIMachineCheck *check, const SGITopology *t,
                                const char *id, const uint32List *population,
                                const uint32_t *memory)
{
    const SGIProcessor *processor = sgi_topology_processor(t, id);
    g_autofree char *text = sgi_population_text(population);

    if (!sgi_population_listed(t->populations, population)) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_POPULATION, text,
                    "topology '%s' accepts no population %s", t->name, text);
    }
    if (!processor) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_PROCESSOR, id,
                    "topology '%s' takes no processor '%s'", t->name, id);
        return;
    }
    if (processor->has_populations &&
        !sgi_population_listed(processor->populations, population)) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_POPULATION, text,
                    "topology '%s' accepts no population %s of processor "
                    "'%s'", t->name, text, processor->id);
    }
    if (memory && !sgi_processor_takes_memory(processor, *memory)) {
        g_autofree char *part = g_strdup_printf("%u", *memory);

        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_MEMORY, part,
                    "a node board of topology '%s' does not take %u MiB",
                    t->name, *memory);
    }
}

static bool sgi_board_fitted(const SGICheckBoardList *boards,
                             const char *slot, const char *product)
{
    for (; boards; boards = boards->next) {
        if (g_str_equal(boards->value->slot, slot) &&
            g_str_equal(boards->value->product, product)) {
            return true;
        }
    }
    return false;
}

/* The slot's own reason for refusing @pipe whole, or NULL. */
static const char *sgi_graphics_reason(const SGIModelGraphicsSlot *slot,
                                       const SGICheckGraphics *pipe)
{
    const char *const *families = SGIModelGraphicsFamilyKind_lookup.array;

    for (const SGIModelGraphicsRefusalList *r = slot->refusals; r;
         r = r->next) {
        if (g_str_equal(families[r->value->family], pipe->family) &&
            (!r->value->product ||
             g_str_equal(r->value->product, pipe->product)) &&
            !r->value->has_settings) {
            return r->value->reason;
        }
    }
    return NULL;
}

static bool sgi_graphics_offered(const SGIModelGraphicsSlot *slot,
                                 const SGICheckGraphics *pipe)
{
    const char *const *families = SGIModelGraphicsFamilyKind_lookup.array;

    for (const SGIModelGraphicsFamilyList *f = slot->families; f;
         f = f->next) {
        if (!g_str_equal(families[f->value->family], pipe->family)) {
            continue;
        }
        for (const SGIModelGraphicsProductList *p = f->value->products; p;
             p = p->next) {
            if (g_str_equal(p->value->product, pipe->product)) {
                return true;
            }
        }
    }
    return false;
}

static void sgi_check_pipe(SGIMachineCheck *check, const SGITopology *t,
                           const SGICheckGraphics *pipe, unsigned int nodes,
                           const SGICheckBoardList *boards)
{
    const SGIModelGraphicsSlotList *s = t->graphics ? t->graphics->slots :
                                                      NULL;
    const SGIModelGraphicsSlot *slot;
    const char *reason;

    while (s && !g_str_equal(s->value->name, pipe->slot)) {
        s = s->next;
    }
    if (!s) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT, pipe->slot,
                    "topology '%s' has no graphics slot '%s'", t->name,
                    pipe->slot);
        return;
    }
    slot = s->value;
    if (slot->requires && slot->requires->has_min_nodes &&
        nodes < slot->requires->min_nodes) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT, pipe->slot,
                    "graphics slot '%s' needs %u node boards, not %u",
                    pipe->slot, slot->requires->min_nodes, nodes);
    }
    if (slot->requires_board &&
        !sgi_board_fitted(boards, slot->requires_board->slot,
                          slot->requires_board->product)) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT, pipe->slot,
                    "graphics slot '%s' needs a %s in slot %s", pipe->slot,
                    slot->requires_board->product,
                    slot->requires_board->slot);
    }
    reason = sgi_graphics_reason(slot, pipe);
    if (reason || !sgi_graphics_offered(slot, pipe)) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_BOARD, pipe->slot,
                    "graphics slot '%s' takes no %s %s%s%s", pipe->slot,
                    pipe->family, pipe->product, reason ? ": " : "",
                    reason ? reason : "");
    }
}

static void sgi_check_board(SGIMachineCheck *check, const SGITopology *t,
                            const SGICheckBoard *board, unsigned int nodes)
{
    const SGIModelBoardSlotList *s = t->board_slots;

    while (s && !g_str_equal(s->value->name, board->slot)) {
        s = s->next;
    }
    if (!s) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_BOARD_SLOT, board->slot,
                    "topology '%s' has no board slot '%s'", t->name,
                    board->slot);
        return;
    }
    if (s->value->has_min_nodes && nodes < s->value->min_nodes) {
        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_BOARD_SLOT, board->slot,
                    "board slot '%s' needs %u node boards, not %u",
                    board->slot, s->value->min_nodes, nodes);
    }
    for (const SGIModelBoardProductList *p = s->value->products; p;
         p = p->next) {
        if (g_str_equal(p->value->product, board->product)) {
            return;
        }
    }
    sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_BOARD, board->slot,
                "board slot '%s' takes no '%s'", board->slot, board->product);
}

/* A slot takes one board, whether a graphics pipe or another. */
static void sgi_check_slot_use(SGIMachineCheck *check,
                               const SGICheckGraphicsList *graphics,
                               const SGICheckBoardList *boards)
{
    g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);

    for (; graphics; graphics = graphics->next) {
        if (!g_hash_table_add(used, graphics->value->slot)) {
            sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT,
                        graphics->value->slot, "slot '%s' is given twice",
                        graphics->value->slot);
        }
    }
    for (; boards; boards = boards->next) {
        if (!g_hash_table_add(used, boards->value->slot)) {
            sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_BOARD_SLOT,
                        boards->value->slot, "slot '%s' is given twice",
                        boards->value->slot);
        }
    }
}

SGIMachineCheck *qmp_check_sgi_machine(
    const char *machine, const char *topology, bool has_population,
    uint32List *population, const char *processor, bool has_memory,
    uint32_t memory, bool has_graphics, SGICheckGraphicsList *graphics,
    bool has_boards, SGICheckBoardList *boards, Error **errp)
{
    SGIMachineCheck *check = g_new0(SGIMachineCheck, 1);
    const SGITopology *t = sgi_check_topology(check, machine, topology);
    unsigned int nodes;

    if (!t) {
        return check;
    }
    if (!has_population) {
        population = sgi_first_population(
            t, sgi_topology_processor(t, processor), 0);
    }
    nodes = QAPI_LIST_LENGTH(population);
    sgi_check_processor(check, t, processor, population,
                        has_memory ? &memory : NULL);
    if (t->graphics && QAPI_LIST_LENGTH(graphics) > t->graphics->max_pipes) {
        g_autofree char *part = g_strdup_printf("%zu",
                                                QAPI_LIST_LENGTH(graphics));

        sgi_problem(check, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT, part,
                    "topology '%s' takes at most %u graphics pipe%s", t->name,
                    t->graphics->max_pipes,
                    t->graphics->max_pipes == 1 ? "" : "s");
    }
    sgi_check_slot_use(check, graphics, boards);
    for (const SGICheckGraphicsList *g = graphics; g; g = g->next) {
        sgi_check_pipe(check, t, g->value, nodes, boards);
    }
    for (const SGICheckBoardList *b = boards; b; b = b->next) {
        sgi_check_board(check, t, b->value, nodes);
    }
    return check;
}
