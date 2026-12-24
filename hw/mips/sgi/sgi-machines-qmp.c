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
#include "hw/mips/sgi/sgi-machines.h"

/* Whether this emulator both runs @m's firmware and was built with it. */
static bool sgi_machine_registered(const SGIMachineEntry *m)
{
    g_autofree char *type = g_strconcat(m->name, TYPE_MACHINE_SUFFIX, NULL);

    return g_str_equal(m->target, target_name()) &&
           object_class_by_name(type);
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
            QAPI_LIST_APPEND(tail, QAPI_CLONE(SGIMachine,
                                              sgi_machine_describe(m)));
        }
    }
    machines->modules = sgi_module_types(target_name());
    visit_type_SGIPropertyDefinitionList(v, NULL, &machines->properties,
                                         &error_abort);
    visit_free(v);
    qobject_unref(properties);
    return machines;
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

static void sgi_check_pipe(SGIMachineProblemList **problems,
                           const SGIModelGraphics *graphics,
                           const SGICheckGraphics *pipe,
                           const SGICheckBoardList *boards)
{
    const SGIModelGraphicsSlotList *s = graphics ? graphics->slots : NULL;
    const SGIModelGraphicsSlot *slot;
    const char *reason;

    while (s && !g_str_equal(s->value->name, pipe->slot)) {
        s = s->next;
    }
    if (!s) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT,
                            pipe->slot, "the machine has no graphics slot "
                            "'%s'", pipe->slot);
        return;
    }
    slot = s->value;
    if (slot->requires_board &&
        !sgi_board_fitted(boards, slot->requires_board->slot,
                          slot->requires_board->product)) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT,
                            pipe->slot, "graphics slot '%s' needs a %s in "
                            "slot %s", pipe->slot,
                            slot->requires_board->product,
                            slot->requires_board->slot);
    }
    reason = sgi_graphics_reason(slot, pipe);
    if (reason || !sgi_graphics_offered(slot, pipe)) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_GRAPHICS_BOARD,
                            pipe->slot, "graphics slot '%s' takes no %s "
                            "%s%s%s", pipe->slot, pipe->family, pipe->product,
                            reason ? ": " : "", reason ? reason : "");
    }
}

static void sgi_check_board(SGIMachineProblemList **problems,
                            const SGIModelBoardSlotList *s,
                            const SGICheckBoard *board)
{
    while (s && !g_str_equal(s->value->name, board->slot)) {
        s = s->next;
    }
    if (!s) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_BOARD_SLOT,
                            board->slot, "the machine has no board slot '%s'",
                            board->slot);
        return;
    }
    for (const SGIModelBoardProductList *p = s->value->products; p;
         p = p->next) {
        if (g_str_equal(p->value->product, board->product)) {
            return;
        }
    }
    sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_BOARD, board->slot,
                        "board slot '%s' takes no '%s'", board->slot,
                        board->product);
}

/* A slot takes one board, whether a graphics pipe or another. */
static void sgi_check_slot_use(SGIMachineProblemList **problems,
                               const SGICheckGraphicsList *graphics,
                               const SGICheckBoardList *boards)
{
    g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);

    for (; graphics; graphics = graphics->next) {
        if (!g_hash_table_add(used, graphics->value->slot)) {
            sgi_machine_problem(problems,
                                SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT,
                                graphics->value->slot, "slot '%s' is given "
                                "twice", graphics->value->slot);
        }
    }
    for (; boards; boards = boards->next) {
        if (!g_hash_table_add(used, boards->value->slot)) {
            sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_BOARD_SLOT,
                                boards->value->slot, "slot '%s' is given "
                                "twice", boards->value->slot);
        }
    }
}

static void sgi_check_memory(SGIMachineProblemList **problems,
                             const SGIMachineBuild *build, uint32_t mib)
{
    const SGIProcessor *processor =
        sgi_machine_processor(build->machine, build->processor->id);
    g_autofree char *part = g_strdup_printf("%u", mib);

    if (!sgi_processor_takes_memory(processor, mib)) {
        sgi_machine_problem(problems, SGI_MACHINE_PROBLEM_CODE_MEMORY, part,
                            "a node board of the %s does not take %u MiB",
                            build->machine->name, mib);
    }
}

/* @parts with the choices that led to them, taking over what both hold. */
static SGIConfiguration *sgi_check_configuration(SGIMachineBuild *build,
                                                 SGIMachineParts *parts,
                                                 uint32_t memory)
{
    SGIConfiguration *c = g_new0(SGIConfiguration, 1);

    *qapi_SGIConfiguration_base(c) = *parts;
    g_free(parts);
    c->population = g_steal_pointer(&build->population);
    c->processor = g_strdup(build->processor->id);
    c->memory_per_node_mib = memory;
    c->usb_input = sgi_describe_usb_input(build->record);
    c->has_modules = c->has_cables = build->modules;
    c->modules = g_steal_pointer(&build->modules);
    c->cables = g_steal_pointer(&build->cables);
    return c;
}

SGIMachineCheck *qmp_check_sgi_machine(
    const char *machine, bool has_smp, uint32_t smp, bool has_nodes,
    uint32_t nodes, bool has_population, uint32List *population,
    const char *processor, bool has_memory, uint32_t memory, bool has_modules,
    SGIModuleList *modules, bool has_cables, SGICableList *cables,
    bool has_graphics, SGICheckGraphicsList *graphics, bool has_boards,
    SGICheckBoardList *boards, Error **errp)
{
    SGIMachineCheck *check = g_new0(SGIMachineCheck, 1);
    SGIMachineRequest request = {
        .cpus = smp, .nodes = nodes, .population = population,
        .processor = processor, .modules = modules,
        .has_cables = has_cables, .cables = cables,
    };
    const SGIMachineEntry *m = sgi_machine_entry(machine);
    g_autoptr(SGIMachineBuild) build = NULL;
    SGIMachineParts *parts;
    unsigned int most;

    if (!m || !sgi_machine_registered(m)) {
        sgi_machine_problem(&check->problems,
                            SGI_MACHINE_PROBLEM_CODE_UNKNOWN_MACHINE, machine,
                            "qemu-system-%s has no SGI machine type '%s'",
                            target_name(), machine);
        return check;
    }
    if ((has_smp && !smp) || (has_nodes && !nodes)) {
        sgi_machine_problem(&check->problems,
                            SGI_MACHINE_PROBLEM_CODE_POPULATION, "0",
                            "%s must be at least 1",
                            has_smp && !smp ? "smp" : "nodes");
        return check;
    }
    build = sgi_machine_build(machine, &request, &check->problems);
    if (!build) {
        return check;
    }
    if (has_memory) {
        sgi_check_memory(&check->problems, build, memory);
    }
    parts = sgi_describe_parts(build);
    most = parts->graphics ? parts->graphics->max_pipes : 0;
    if (parts->graphics && QAPI_LIST_LENGTH(graphics) > most) {
        g_autofree char *part = g_strdup_printf("%zu",
                                                QAPI_LIST_LENGTH(graphics));

        sgi_machine_problem(&check->problems,
                            SGI_MACHINE_PROBLEM_CODE_GRAPHICS_SLOT, part,
                            "the machine takes at most %u graphics pipe%s",
                            most, most == 1 ? "" : "s");
    }
    sgi_check_slot_use(&check->problems, graphics, boards);
    for (const SGICheckGraphicsList *g = graphics; g; g = g->next) {
        sgi_check_pipe(&check->problems, parts->graphics, g->value, boards);
    }
    for (const SGICheckBoardList *b = boards; b; b = b->next) {
        sgi_check_board(&check->problems, parts->board_slots, b->value);
    }
    if (check->problems) {
        qapi_free_SGIMachineParts(parts);
        return check;
    }
    check->configuration = sgi_check_configuration(
        build, parts, has_memory ? memory :
        sgi_model_node_mib(build->record->nodes->value));
    return check;
}
