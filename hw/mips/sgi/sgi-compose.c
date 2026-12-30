/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Assembles a machine's build record from modules (catalogue/modules) and the
 * cables between them, and knows each product's standard ones.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/clone-visitor.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qapi/qapi-visit-sgi-topologies.h"
#include "qemu/cutils.h"
#include "sgi-compose.h"

/* A node board starts with less memory in a machine larger than this. */
#define COMPOSE_SMALL_NODES 8
/* The most node boards SGI joins with no repeat router. */
#define REPEATER_NODES 64

typedef struct ComposePart {
    const SGIModule *ask;
    const SGIModuleParsed *module;
    const SGIModuleType *type;
    /* The module type's, or for a whole chassis its machine's own ones. */
    SGIModelTopology *const *records;
    /* The one it is built from, once its processor is known. */
    const SGIModelTopology *record;
    unsigned int rack, unit;
    /* Its place among the parts that share its name. */
    unsigned int ordinal;
    char *name;
    /* Where its parts start in the machine's lists. */
    unsigned int node, router, crossbar, board, peer;
} ComposePart;

typedef enum ComposePortKind {
    PORT_NODE, PORT_ROUTER, PORT_PEER, PORT_XIO, PORT_CROSSBAR, PORT_PIPE,
} ComposePortKind;

typedef struct ComposePort {
    ComposePortKind kind;
    const ComposePart *part;
    unsigned int index, port;
} ComposePort;

typedef struct Compose {
    ComposePart *part;
    unsigned int count;
    unsigned int nodes, routers, crossbars, boards, peers;
    /* The node each crossbar is cabled to, or -1. */
    int *host;
    /* The machine's own records, NULL-terminated. */
    SGIModelTopology **own;
    SGIModelTopology *record;
    SGIMachineProblemList **problems;
} Compose;

/* ---- Standard modules ---- */

typedef struct StandardModule {
    const char *type, *at;
} StandardModule;

typedef struct Standard Standard;
struct Standard {
    const char *machine;
    /* Its configurations, the default first, ending with an empty one. */
    SGIMachineSize sizes[24];
    void (*place)(SGIModuleList **tail, const Standard *standard,
                  const uint32List *cpus, unsigned int nodes);
    /* The node modules' locations in order, then the others'. */
    const StandardModule modules[16];
    /* Why it takes no more modules than its max-modules. */
    const char *limit;
};

static SGIModuleList ** G_GNUC_PRINTF(5, 6)
compose_add(SGIModuleList **tail, const char *type,
                                   const uint32List **cpus, unsigned int nodes,
                                   const char *format, ...)
{
    SGIModule *module = g_new0(SGIModule, 1);
    uint32List **count = &module->nodes;
    va_list args;

    va_start(args, format);
    module->type = g_strdup(type);
    module->at = g_strdup_vprintf(format, args);
    va_end(args);
    module->has_nodes = nodes;
    for (; nodes; nodes--, *cpus = (*cpus)->next) {
        QAPI_LIST_APPEND(count, (*cpus)->value);
    }
    QAPI_LIST_APPEND(tail, module);
    return tail;
}

/* The table's first node modules, and all of its others. */
static void place_listed(SGIModuleList **tail, const Standard *standard,
                         const uint32List *cpus, unsigned int nodes)
{
    for (const StandardModule *m = standard->modules; m->type; m++) {
        unsigned int each = sgi_module_type(m->type)->type->nodes;

        if (!each) {
            tail = compose_add(tail, m->type, NULL, 0, "%s", m->at);
        } else if (nodes) {
            tail = compose_add(tail, m->type, &cpus, each, "%s", m->at);
            nodes -= each;
        }
    }
}

/* Origin 3800 racks: 1 up, and from eight racks on a second row from 11. */
static unsigned int origin3800_rack(unsigned int index, unsigned int racks)
{
    unsigned int front = racks < 8 ? racks : (racks + 1) / 2;

    if (racks < 8) {
        return index + 1;
    }
    /* Four racks of each row, then the rest of the front row. */
    if (index < 8) {
        return index < 4 ? index + 1 : index + 7;
    }
    return index - 8 < front - 4 ? index - 3 : index - front + 11;
}

/*
 * How many R-bricks the router above rack pair @class of a row's second four
 * racks joins. More than two need a repeat router.
 */
static unsigned int origin3800_uplinks(unsigned int racks, unsigned int class)
{
    unsigned int front = (racks + 1) / 2, back = racks / 2, count = 0;

    for (unsigned int k = 4 + class; k < 8; k += 2) {
        count += (k < front) + (k < back);
    }
    return count;
}

static unsigned int origin3800_metarouter(unsigned int racks,
                                          unsigned int class)
{
    /* The repeat router takes the place of its metarouter. */
    if (origin3800_uplinks(racks, class) <= 2) {
        return 4 + class;
    }
    return class && origin3800_uplinks(racks, 0) > 2 ? 7 : 6;
}

static void place_origin3800(SGIModuleList **tail, const Standard *standard,
                             const uint32List *cpus, unsigned int nodes)
{
    static const uint8_t bay[] = { 10, 13, 16, 21, 24, 29, 32, 35 };
    unsigned int racks = DIV_ROUND_UP(nodes, 8);

    if (racks == 1) {
        place_listed(tail, standard, cpus, nodes);
        return;
    }
    for (unsigned int i = 0; i < nodes; i++) {
        tail = compose_add(tail, "c-brick", &cpus, 1, "%03uc%02u",
                           origin3800_rack(i / 8, racks), bay[i % 8]);
    }
    tail = compose_add(tail, "i-brick", NULL, 0, "101i20");
    for (unsigned int i = 0; i < racks * 2; i++) {
        tail = compose_add(tail, "r-brick", NULL, 0, "%03ur%02u",
                           origin3800_rack(i / 2, racks), i % 2 ? 27 : 19);
    }
    if (racks < 8) {
        return;
    }
    for (unsigned int row = 0; row < 2; row++) {
        for (unsigned int class = 0; class < 2; class++) {
            tail = compose_add(tail, "metarouter", NULL, 0, "%03ur38",
                               row * 10 + 2 + class);
        }
        for (unsigned int class = 0; class < 2; class++) {
            if (origin3800_uplinks(racks, class) > 2) {
                tail = compose_add(tail, "repeat-router", NULL, 0, "%03ur38",
                                   row * 10 + 4 + class);
            }
        }
        for (unsigned int class = 0; class < 2; class++) {
            if (origin3800_uplinks(racks, class)) {
                tail = compose_add(tail, "metarouter", NULL, 0, "%03ur38",
                                   row * 10 +
                                   origin3800_metarouter(racks, class));
            }
        }
    }
}

static void place_origin3900(SGIModuleList **tail, const Standard *standard,
                             const uint32List *cpus, unsigned int nodes)
{
    static const uint8_t second_level[] = { 8, 10, 16, 18, 24, 26, 28, 30 };
    unsigned int bricks = nodes / 4;

    if (bricks == 1) {
        tail = compose_add(tail, "cx-brick", &cpus, 4, "001c07");
        compose_add(tail, "i-brick", NULL, 0, "001i16");
        return;
    }
    if (bricks <= 8) {
        for (unsigned int i = 0; i < bricks; i++) {
            tail = compose_add(tail, "cx-brick", &cpus, 4, "001c%02u",
                               (i < 4 ? 1 : 17) + 4 * i);
        }
        tail = compose_add(tail, "i-brick", NULL, 0, "001i20");
        for (unsigned int i = 0; bricks > 4 && i < 2; i++) {
            tail = compose_add(tail, "metarouter", NULL, 0, "001r%02u",
                               30 + i);
        }
        return;
    }
    for (unsigned int i = 0; i < bricks; i++) {
        tail = compose_add(tail, "cx-brick", &cpus, 4, "%03uc%02u",
                           i / 2 % 4 + 1, 7 + i / 8 * 8 + i % 2 * 4);
    }
    tail = compose_add(tail, "i-brick", NULL, 0, "001i03");
    if (bricks <= 16) {
        for (unsigned int i = 0; i < 4; i++) {
            tail = compose_add(tail, "metarouter", NULL, 0, "002r%02u",
                               30 + 2 * i);
        }
        return;
    }
    for (unsigned int plane = 0; plane < 2; plane++) {
        for (unsigned int i = 0; i < DIV_ROUND_UP(bricks, 4); i++) {
            tail = compose_add(tail, "metarouter", NULL, 0, "%03ur%02u",
                               101 + plane, second_level[i]);
        }
    }
    for (unsigned int i = 0; i < 8; i++) {
        tail = compose_add(tail, "metarouter", NULL, 0, "%03ur%02u",
                           101 + i / 4, 32 + i % 4 * 2);
    }
}

/*
 * Numbered modules of one kind: from 1, but a lone Origin 200 or 300 is 0. An
 * Altix 350 of sixteen and an Origin 300 of three add a router.
 */
static void place_numbered(SGIModuleList **tail, const Standard *standard,
                           const uint32List *cpus, unsigned int nodes)
{
    bool altix = g_str_equal(standard->machine, "altix350");

    for (unsigned int i = 0; i < nodes; i++) {
        tail = compose_add(tail, standard->modules[0].type, &cpus, 1, "%u",
                           i + (altix || nodes > 1));
    }
    if (standard->modules[1].type && nodes > (altix ? 8 : 2)) {
        compose_add(tail, standard->modules[1].type, NULL, 0, "%u", nodes + 1);
    }
}

/* Full modules, numbered from 1. */
static void place_racks(SGIModuleList **tail, const Standard *standard,
                        const uint32List *cpus, unsigned int nodes)
{
    for (unsigned int i = 0; i < nodes / 4; i++) {
        tail = compose_add(tail, standard->modules[0].type, &cpus, 4, "%u",
                           i + 1);
    }
}

#define CRAY_ROUTER "SGI joins more through a Cray Router, whose own " \
                    "cabling has not been found yet"
#define RACK_SIZES { { 16, 8 }, { 24, 12 }, { 32, 16 }, { 64, 32 } }

#define NUMALINK_SIZES { { 8, 2 }, { 12, 3 }, { 16, 4 }, { 20, 5 }, \
                         { 24, 6 }, { 28, 7 }, { 32, 8 } }
#define NUMALINK_LIMIT "one NUMAlink module joins eight compute modules"

static const Standard standards[] = {
    { "origin2000-rack", RACK_SIZES, place_racks, { { "origin2000" } },
      CRAY_ROUTER },
    { "onyx2-rack", RACK_SIZES, place_racks, { { "onyx2" } }, CRAY_ROUTER },
    { "origin3200", { { 8, 2 }, { 4, 2 }, { 6, 2 } }, place_listed,
      { { "c-brick", "001c04" }, { "c-brick", "001c07" },
        { "i-brick", "001i14" } } },
    { "onyx3000", { { 8, 2 } }, place_listed,
      { { "c-brick", "001c04" }, { "c-brick", "001c07" },
        { "i-brick", "001i14" }, { "v-brick", "001x10" } } },
    { "origin3400", { { 16, 4 }, { 8, 2 }, { 12, 3 } }, place_listed,
      { { "c-brick", "001c04" }, { "c-brick", "001c07" },
        { "c-brick", "001c10" }, { "c-brick", "001c13" },
        { "i-brick", "001i16" }, { "r-brick", "001r20" } } },
    { "onyx3400", { { 16, 4 } }, place_listed,
      { { "c-brick", "001c04" }, { "c-brick", "001c07" },
        { "c-brick", "001c10" }, { "c-brick", "001c13" },
        { "i-brick", "001i16" }, { "n-brick", "001n22" },
        { "g-brick", "001g25" }, { "g-brick", "001g28" },
        { "r-brick", "001r19" } } },
    { "origin3800",
      { { 32, 8 }, { 16, 4 }, { 24, 6 }, { 64, 16 }, { 128, 32 },
        { 256, 64 }, { 288, 72 }, { 320, 80 }, { 352, 88 }, { 384, 96 },
        { 416, 104 }, { 448, 112 }, { 480, 120 }, { 512, 128 } },
      place_origin3800,
      { { "c-brick", "001c10" }, { "c-brick", "001c13" },
        { "c-brick", "001c16" }, { "c-brick", "001c21" },
        { "c-brick", "001c24" }, { "c-brick", "001c29" },
        { "c-brick", "001c32" }, { "c-brick", "001c35" },
        { "i-brick", "001i04" }, { "r-brick", "001r19" },
        { "r-brick", "001r27" } } },
    { "origin3900",
      { { 16, 4 }, { 64, 16 }, { 96, 24 }, { 128, 32 }, { 160, 40 },
        { 192, 48 }, { 224, 56 }, { 256, 64 }, { 288, 72 }, { 320, 80 },
        { 352, 88 }, { 384, 96 }, { 416, 104 }, { 448, 112 }, { 480, 120 },
        { 512, 128 } }, place_origin3900 },
    { "origin300",
      { { 2, 1 }, { 4, 1 }, { 4, 2 }, { 6, 2 }, { 8, 2 }, { 12, 3 },
        { 16, 4 }, { 20, 5 }, { 24, 6 }, { 28, 7 }, { 32, 8 } },
      place_numbered, { { "origin300-module" }, { "numalink-module" } } },
    { "origin350", NUMALINK_SIZES, place_numbered,
      { { "origin350" }, { "numalink-module" } }, NUMALINK_LIMIT },
    { "onyx350", NUMALINK_SIZES, place_numbered,
      { { "onyx350" }, { "numalink-module" } }, NUMALINK_LIMIT },
    { "origin200", { { 1, 1 }, { 2, 1 }, { 4, 2 } }, place_numbered,
      { { "origin200-module" } } },
    { "altix350",
      { { 1, 1 }, { 2, 1 }, { 4, 2 }, { 6, 3 }, { 8, 4 }, { 10, 5 },
        { 12, 6 }, { 14, 7 }, { 16, 8 }, { 32, 16 } }, place_numbered,
      { { "altix350-module" }, { "altix350-router" } } },
};

static const Standard *compose_standard(const char *machine)
{
    for (unsigned int i = 0; i < ARRAY_SIZE(standards); i++) {
        if (g_str_equal(standards[i].machine, machine)) {
            return &standards[i];
        }
    }
    return NULL;
}

SGIMachineSizeList *sgi_compose_sizes(const char *machine)
{
    const Standard *standard = compose_standard(machine);
    SGIMachineSizeList *sizes = NULL, **tail = &sizes;

    for (const SGIMachineSize *s = standard ? standard->sizes : NULL;
         s && s->smp; s++) {
        QAPI_LIST_APPEND(tail, g_memdup2(s, sizeof(*s)));
    }
    return sizes;
}

uint32List *sgi_spread_processors(unsigned int cpus, unsigned int nodes)
{
    uint32List *counts = NULL, **tail = &counts;

    for (unsigned int i = 0; i < nodes; i++) {
        unsigned int left = nodes - i;
        unsigned int n = cpus % 2 ? DIV_ROUND_UP(cpus, left) :
                         DIV_ROUND_UP(cpus / 2, left) * 2;

        QAPI_LIST_APPEND(tail, n);
        cpus -= n;
    }
    return counts;
}

SGIModuleList *sgi_compose_modules(const char *machine,
                                   const SGIMachineRequest *request)
{
    const Standard *standard = compose_standard(machine);
    unsigned int nodes = request->population ?
        QAPI_LIST_LENGTH(request->population) : request->nodes;
    g_autoptr(uint32List) counts = NULL;
    const SGIMachineSize *size = standard->sizes;
    SGIModuleList *modules = NULL;

    for (; size->smp; size++) {
        if ((!nodes || size->nodes == nodes) &&
            (request->population || !request->cpus ||
             size->smp == request->cpus)) {
            break;
        }
    }
    if (!size->smp) {
        return NULL;
    }
    if (!request->population) {
        counts = sgi_spread_processors(size->smp, size->nodes);
    }
    standard->place(&modules, standard,
                    counts ? counts : request->population, size->nodes);
    return modules;
}

/* ---- Modules and their locations ---- */

/* A brick's L1 uses 63 for no bay at all. */
#define L1_LAST_BAY 62

/*
 * The racks the PROM has a module number for: 1 to 8 of each ten up to 38,
 * and from 101 on 1 to 4 of each ten.
 */
static bool compose_rack_encodes(unsigned int rack)
{
    unsigned int unit = rack % 10;

    return unit && (rack < 40 ? unit <= 8 :
                    rack > 100 && rack < 180 && unit <= 4);
}

/* A node board after a brick's first takes the unit above. */
static unsigned int compose_last_unit(const ComposePart *part)
{
    return part->unit +
           (part->type->letter ? MAX(part->type->nodes, 1) - 1 : 0);
}

/* How many node boards @part has: a chassis need not be full. */
static unsigned int compose_nodes(const ComposePart *part)
{
    return part->ask->has_nodes ? QAPI_LIST_LENGTH(part->ask->nodes) :
                                  part->type->nodes;
}

static bool compose_locate(Compose *c, ComposePart *part)
{
    const char *at = part->ask->at, *digits = at;
    const char *letter = part->type->letter;
    /* An SN0 module's own controller keeps a byte. */
    unsigned int last = part->records[0]->generation ==
                        SGI_MODEL_GENERATION_SN0 ? 255 : L1_LAST_BAY;

    part->rack = 1;
    if (letter) {
        if (strlen(at) != 6 || at[3] != *letter || !g_ascii_isdigit(at[0]) ||
            !g_ascii_isdigit(at[1]) || !g_ascii_isdigit(at[2]) ||
            !g_ascii_isdigit(at[4]) || !g_ascii_isdigit(at[5])) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                at, "%s is not the location of a%s %s, which "
                                "is three digits for the rack, %s and two "
                                "digits for the unit (001%s04)", at,
                                *letter == 'i' ? "n" : "", part->type->name,
                                letter, letter);
            return false;
        }
        part->rack = g_ascii_strtoull(at, NULL, 10);
        digits = at + 4;
    }
    if (qemu_strtoui(digits, NULL, 10, &part->unit) || part->unit > last ||
        !part->rack ||
        (!part->unit && (letter || !part->module->records[0]))) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE, at,
                            "%s is not a module number", at);
        return false;
    }
    if (letter && (!compose_rack_encodes(part->rack) ||
                   compose_last_unit(part) > 63)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE, at,
                            "%s: the PROM has no number for a module there",
                            at);
        return false;
    }
    for (const ComposePart *other = c->part; other != part; other++) {
        if (other->rack == part->rack &&
            other->unit <= compose_last_unit(part) &&
            part->unit <= compose_last_unit(other)) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                at, "%s is taken by the %s at %s", at,
                                other->type->name, other->ask->at);
            return false;
        }
    }
    return true;
}

/* How many processors a node board of @part may have, most first. */
static const uint32List *compose_cpus(const ComposePart *part)
{
    return part->type->processors->value->cpus_per_node;
}

static bool compose_counts(Compose *c, const ComposePart *part)
{
    const SGIModule *ask = part->ask;
    size_t given = QAPI_LIST_LENGTH(ask->nodes);

    if (ask->has_nodes &&
        (part->module->records[0] ? given != part->type->nodes :
         !given || given > part->type->nodes)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            ask->at, "the %s at %s has %s%u node board%s, "
                            "not %zu", ask->type, ask->at,
                            part->module->records[0] ? "" : "1 to ",
                            part->type->nodes,
                            part->type->nodes == 1 ? "" : "s", given);
        return false;
    }
    for (const uint32List *n = ask->nodes; n; n = n->next) {
        const uint32List *allowed = compose_cpus(part);

        while (allowed && allowed->value != n->value) {
            allowed = allowed->next;
        }
        if (!allowed) {
            sgi_machine_problem(c->problems,
                                SGI_MACHINE_PROBLEM_CODE_POPULATION, ask->at,
                                "a node board of the %s at %s does not hold "
                                "%u processors", ask->type, ask->at, n->value);
            return false;
        }
    }
    if (ask->has_partition &&
        (g_strcmp0(part->module->root, "c") || !ask->partition ||
         ask->partition > 63)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            ask->at, "the %s at %s takes no partition %u: a "
                            "C-brick holds 1 to 63", ask->type, ask->at,
                            ask->partition);
        return false;
    }
    return true;
}

bool sgi_module_numbered(const SGIModuleParsed *module)
{
    return module->type->nodes || g_str_equal(module->root, "gbrick");
}

bool sgi_module_has_slot(const SGIModuleType *type,
                         const SGIModelGraphicsSlot *slot)
{
    return type->letter || g_str_has_prefix(slot->local_name, "io");
}

/* The records of @m's own configurations, for a module that is all of one. */
static SGIModelTopology **compose_own_records(const SGIMachineEntry *m)
{
    size_t count = m->builds ? g_strv_length((char **)m->builds) : 0;
    SGIModelTopology **records = g_new0(SGIModelTopology *, count + 1);

    for (size_t i = 0; i < count; i++) {
        records[i] = (SGIModelTopology *)sgi_model_find_topology(m->builds[i]);
    }
    return records;
}

static bool compose_parts(Compose *c, const char *machine,
                          const SGIModuleList *modules)
{
    const SGIMachineEntry *m = sgi_machine_entry(machine);
    g_autoptr(GHashTable) named = g_hash_table_new(g_str_hash, g_str_equal);
    unsigned int count = QAPI_LIST_LENGTH(modules), limit;
    unsigned int boards = 0;
    unsigned int most_modules = sgi_machine_describe(m)->max_modules;
    const char *most = NULL;
    bool ok = true;

    if (most_modules && count > most_modules) {
        g_autofree char *part = g_strdup_printf("%u", count);

        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            part, "%s takes at most %u modules, not %u: %s",
                            machine, most_modules, count,
                            compose_standard(machine)->limit);
        return false;
    }
    if (count > SGI_COMPOSED_MAX_MODULES) {
        g_autofree char *part = g_strdup_printf("%u", count);

        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            part, "%s takes at most %u modules, not %u",
                            machine, SGI_COMPOSED_MAX_MODULES, count);
        return false;
    }
    c->part = g_new0(ComposePart, MAX(count, 1));
    c->own = compose_own_records(m);
    for (; modules; modules = modules->next) {
        ComposePart *part = &c->part[c->count];

        part->ask = modules->value;
        part->module = sgi_module_type(part->ask->type);
        if (!part->module ||
            !g_strv_contains(m->modules, part->ask->type)) {
            g_autofree char *types = g_strjoinv(", ", (char **)m->modules);

            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "%s takes no module '%s'; it "
                                "takes %s", machine, part->ask->type, types);
            ok = false;
            continue;
        }
        part->type = part->module->type;
        part->records = part->module->records[0] ? part->module->records :
                                                   c->own;
        if (!compose_locate(c, part) || !compose_counts(c, part)) {
            ok = false;
            continue;
        }
        /* Its two L1s number their boards by its place, to 99. */
        if (c->count > 99 && g_str_equal(part->type->name, "cx-brick")) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "the cx-brick at %s must be "
                                "among the first 100 modules", part->ask->at);
            ok = false;
            continue;
        }
        part->ordinal = GPOINTER_TO_UINT(
            g_hash_table_lookup(named, part->module->root));
        g_hash_table_insert(named, (gpointer)part->module->root,
                            GUINT_TO_POINTER(part->ordinal + 1));
        part->node = c->nodes;
        c->nodes += compose_nodes(part);
        c->count++;
    }
    for (unsigned int i = 0; ok && i < c->count; i++) {
        const SGIModule *ask = c->part[i].ask;

        if (!c->part[i].type->nodes) {
            continue;
        }
        if (ask->nodes && !ask->nodes->value) {
            sgi_machine_problem(c->problems,
                                SGI_MACHINE_PROBLEM_CODE_POPULATION, ask->at,
                                "the first node board of the %s at %s runs "
                                "the console and needs a processor",
                                ask->type, ask->at);
            ok = false;
        }
        break;
    }
    if (!ok) {
        return false;
    }
    limit = c->count && c->part[0].type->letter ? SGI_COMPOSED_MAX_NODES :
            SGI_COMPOSED_MAX_CHASSIS * MAX(c->part[0].type->nodes, 1);
    if (!c->nodes || c->nodes > limit) {
        g_autofree char *part = g_strdup_printf("%u", c->nodes);

        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            part, "%s has 1 to %u node boards, not %u",
                            machine, limit, c->nodes);
        return false;
    }
    for (unsigned int i = 0; i < c->count; i++) {
        const ComposePart *part = &c->part[i];
        const SGIModelTopology *record = part->records[0];

        if (record->routers && c->nodes < 2) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "the %s at %s needs two node "
                                "boards to join", part->type->name,
                                part->ask->at);
            return false;
        }
        if (record->io_assemblies && part->ordinal >= c->nodes) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "SGI fits at most as many PCI "
                                "expansion modules as compute modules, and "
                                "%s has %u", machine, c->nodes);
            return false;
        }
        /* In a small network the PROM finds no route through one. */
        if (g_str_equal(part->type->name, "repeat-router") &&
            c->nodes <= REPEATER_NODES) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "SGI fits a repeat-router only "
                                "above %u node boards, and %s has %u",
                                REPEATER_NODES, machine, c->nodes);
            return false;
        }
        if (g_str_equal(part->type->name, "numalink-module") &&
            part->ordinal) {
            most = "one numalink-module";
        } else if (g_str_equal(part->type->name, "altix350-router") &&
                   part->ordinal == 2) {
            most = "two altix350-routers";
        } else if (part->type->nodes) {
            /* A machine has one processor type, and they take none alike. */
            most = boards && boards != part->type->nodes ?
                   "one of c-brick and cx-brick" : NULL;
            boards = part->type->nodes;
        }
        if (most) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                part->ask->at, "%s with more than %s is not "
                                "modelled", machine, most);
            return false;
        }
    }
    for (unsigned int i = 0; i < c->count; i++) {
        const char *letter = c->part[i].type->letter;

        if ((!g_strcmp0(letter, "i") || !g_strcmp0(letter, "g")) &&
            c->part[i].ordinal == SGI_COMPOSED_MAX_BRICKS) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                                c->part[i].ask->at, "at most %u %ss fit",
                                SGI_COMPOSED_MAX_BRICKS,
                                c->part[i].type->name);
            return false;
        }
    }
    for (unsigned int i = 0; i < c->count; i++) {
        ComposePart *part = &c->part[i];
        bool numbered = sgi_module_numbered(part->module) ||
                        GPOINTER_TO_UINT(g_hash_table_lookup(
                            named, part->module->root)) > 1;

        part->name = numbered ?
            g_strdup_printf("%s%u", part->module->root, part->ordinal) :
            g_strdup(part->module->root);
    }
    return true;
}

/* ---- Standard cabling ---- */

static void compose_join(SGICableList ***tail, const ComposePart *a,
                         const char *a_port, const ComposePart *b,
                         const char *b_port)
{
    SGICable *cable = g_new0(SGICable, 1);
    strList **end = &cable->ends;

    QAPI_LIST_APPEND(end, g_strdup_printf("%s/%s", a->ask->at, a_port));
    QAPI_LIST_APPEND(end, g_strdup_printf("%s/%s", b->ask->at, b_port));
    QAPI_LIST_APPEND(*tail, cable);
}

/* Router port @a_port of @a to router port @b_port of @b. */
static void compose_route(SGICableList ***tail, const ComposePart *a,
                          unsigned int a_port, const ComposePart *b,
                          unsigned int b_port)
{
    g_autofree char *from = g_strdup_printf("%u", a_port);
    g_autofree char *to = g_strdup_printf("%u", b_port);

    compose_join(tail, a, from, b, to);
}

static void compose_link(SGICableList ***tail, const ComposePart *node,
                         const char *link, const ComposePart *router,
                         unsigned int port)
{
    g_autofree char *to = g_strdup_printf("%u", port);

    compose_join(tail, node, link, router, to);
}

static bool G_GNUC_PRINTF(2, 3)
compose_uncabled(Compose *c, const char *format, ...)
{
    g_autofree char *why = NULL;
    va_list args;

    va_start(args, format);
    why = g_strdup_vprintf(format, args);
    va_end(args);
    sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                        c->part[0].ask->at, "these modules have no standard "
                        "cabling: %s; list the cables", why);
    return false;
}

/* The parts of @type, or of a type starting with it, NULL-terminated. */
static const ComposePart **compose_of_type(const Compose *c, const char *type,
                                           unsigned int *count)
{
    const ComposePart **found = g_new0(const ComposePart *, c->count + 1);

    *count = 0;
    for (unsigned int i = 0; i < c->count; i++) {
        if (g_str_has_prefix(c->part[i].type->name, type)) {
            found[(*count)++] = &c->part[i];
        }
    }
    return found;
}

/* The first part with node boards, of which there is one. */
static const ComposePart *compose_first_compute(const Compose *c)
{
    const ComposePart *part = c->part;

    while (!part->type->nodes) {
        part++;
    }
    return part;
}

static const ComposePart *compose_at(const Compose *c, unsigned int rack,
                                     unsigned int unit)
{
    for (unsigned int i = 0; i < c->count; i++) {
        if (c->part[i].rack == rack && c->part[i].unit == unit) {
            return &c->part[i];
        }
    }
    return NULL;
}

/* The bricks of one Origin 3800 rack on its R-bricks, four to each. */
static bool cable_rack(Compose *c, SGICableList ***tail,
                       const ComposePart **bricks, unsigned int brick_count,
                       const ComposePart **routers, unsigned int router_count)
{
    /* A six-port pair shares its C-bricks; an eight-port one fills first. */
    unsigned int each = g_str_equal(routers[0]->type->name, "r-brick") ? 4 :
                        MIN(4, DIV_ROUND_UP(brick_count, router_count));

    if (router_count > 2 || brick_count > each * router_count) {
        return compose_uncabled(c, "rack %u has %u C-bricks and %u R-brick%s",
                                routers[0]->rack, brick_count, router_count,
                                router_count == 1 ? "" : "s");
    }
    if (router_count == 2) {
        compose_route(tail, routers[0], 1, routers[1], 1);
        compose_route(tail, routers[0], 6, routers[1], 6);
    }
    for (unsigned int i = 0; i < brick_count; i++) {
        compose_link(tail, bricks[i], "link", routers[i / each],
                     2 + i % each);
    }
    return true;
}

/*
 * Origin 3800 racks (007-4240-002, "Router configurations"): port 7 joins the
 * neighbouring rack, port 8 the next pair or, from eight racks, a metarouter.
 */
static bool cable_racks(Compose *c, SGICableList ***tail,
                        const ComposePart **routers, unsigned int racks)
{
    /* A rack's R-bricks, by row, place in the row and unit. */
    const ComposePart *at[2][8][2] = { };
    /* A row's metarouters, by half of the row and rack pair class. */
    const ComposePart *meta[2][2][2] = { };

    if (racks > 16 || (racks > 4 && racks < 8)) {
        return compose_uncabled(c, "%u racks", racks);
    }
    for (unsigned int i = 0; i < racks; i++) {
        unsigned int rack = origin3800_rack(i, racks), r = 0;

        while (r < racks * 2 && routers[r]->rack != rack) {
            r += 2;
        }
        if (r == racks * 2) {
            return compose_uncabled(c, "%u racks need R-bricks in rack %03u",
                                    racks, rack);
        }
        at[(rack - 1) / 10][(rack - 1) % 10][0] = routers[r];
        at[(rack - 1) / 10][(rack - 1) % 10][1] = routers[r + 1];
    }
    for (unsigned int row = 0; row < 2 && racks >= 8; row++) {
        for (unsigned int half = 0; half < 2; half++) {
            for (unsigned int class = 0; class < 2; class++) {
                unsigned int rack = half ? origin3800_metarouter(racks, class) :
                                           2 + class;

                if (half && !origin3800_uplinks(racks, class)) {
                    continue;
                }
                meta[row][half][class] = compose_at(c, row * 10 + rack, 38);
                if (!meta[row][half][class]) {
                    return compose_uncabled(c, "%u racks need a metarouter "
                                            "at %03ur38", racks,
                                            row * 10 + rack);
                }
            }
        }
    }
    for (unsigned int row = 0; row < 2; row++) {
        for (unsigned int k = 0; k < 8; k++) {
            unsigned int half = k / 4, pair = k % 4 / 2;
            const ComposePart **own = at[row][k];
            bool swap;

            if (!own[0]) {
                continue;
            }
            for (unsigned int unit = 0; unit < 2; unit++) {
                if (!(k & 1) && at[row][k ^ 1][0]) {
                    compose_route(tail, own[unit], 7, at[row][k ^ 1][unit], 7);
                }
                if (racks == 2 && !k) {
                    compose_route(tail, own[unit], 8, at[row][1][!unit], 8);
                } else if (racks < 8 && k < 2 && at[row][k ^ 2][0]) {
                    compose_route(tail, own[unit], 8, at[row][k ^ 2][unit], 8);
                }
            }
            if (racks < 8) {
                continue;
            }
            /* The rows' ports swap on the second metarouters of 9 to 12. */
            swap = row ^ (half && racks <= 12);
            compose_route(tail, own[0], 8, meta[row][half][k % 2],
                          swap ? 4 - pair : 3 + pair);
            compose_route(tail, own[1], 8, meta[!row][half][k % 2],
                          swap ? 8 - pair : 7 + pair);
        }
    }
    for (unsigned int row = 0; row < 2 && racks >= 8; row++) {
        static const uint8_t up[] = { 1, 2, 5, 6 };
        static const uint8_t low[] = { 8, 1, 2, 3 }, high[] = { 4, 5, 6, 7 };

        for (unsigned int class = 0; class < 2; class++) {
            unsigned int uplinks = origin3800_uplinks(racks, class);
            const ComposePart *repeat = uplinks > 2 ?
                compose_at(c, row * 10 + 4 + class, 38) : NULL;

            if (uplinks > 2 && !repeat) {
                return compose_uncabled(c, "%u racks need a repeat router at "
                                        "%03ur38", racks, row * 10 + 4 + class);
            }
            for (unsigned int i = 0; i < uplinks; i++) {
                if (repeat) {
                    compose_route(tail, meta[row][0][class], up[i], repeat,
                                  row ? high[i] : low[i]);
                    compose_route(tail, meta[row][1][class], up[i], repeat,
                                  row ? low[i] : high[i]);
                } else {
                    compose_route(tail, meta[row][0][class], up[i],
                                  meta[row][1][class], up[i]);
                }
            }
        }
    }
    return true;
}

static bool cable_c_bricks(Compose *c, SGICableList ***tail)
{
    unsigned int brick_count, router_count, racks = 0, all_routers = 0;
    g_autofree const ComposePart **bricks =
        compose_of_type(c, "c-brick", &brick_count);
    g_autofree const ComposePart **routers =
        compose_of_type(c, "r-brick", &router_count);
    bool one_rack = true;

    for (unsigned int i = 0; i < c->count; i++) {
        all_routers += !g_strcmp0(c->part[i].type->letter, "r");
    }
    if (brick_count > (all_routers ? 4 * all_routers : 2)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            bricks[all_routers ? 4 * all_routers : 2]->ask->at,
                            "%u C-bricks need %zu R-bricks, not %u: each "
                            "takes four", brick_count,
                            DIV_ROUND_UP(brick_count, (size_t)4), all_routers);
        return false;
    }
    if (!router_count) {
        if (brick_count == 2) {
            compose_join(tail, bricks[0], "link", bricks[1], "link");
        }
        return true;
    }
    for (unsigned int i = 0; i < router_count; i++) {
        one_rack &= routers[i]->rack == routers[0]->rack;
    }
    if (one_rack) {
        return cable_rack(c, tail, bricks, brick_count, routers,
                          router_count);
    }
    for (unsigned int i = 0; i < router_count; i += 2, racks++) {
        g_autofree const ComposePart **own =
            g_new0(const ComposePart *, brick_count + 1);
        unsigned int count = 0;

        if (i + 1 == router_count || routers[i]->rack != routers[i + 1]->rack) {
            return compose_uncabled(c, "rack %u needs two R-bricks",
                                    routers[i]->rack);
        }
        for (unsigned int b = 0; b < brick_count; b++) {
            if (bricks[b]->rack == routers[i]->rack) {
                own[count++] = bricks[b];
            }
        }
        if (!cable_rack(c, tail, own, count, &routers[i], 2)) {
            return false;
        }
    }
    return cable_racks(c, tail, routers, racks);
}

/*
 * Origin 3900 Cx-bricks (007-4653-001, "System configurations"): pairs join
 * through ports 1 and 6, and ports 7 and 8 lead to two planes of routers.
 */
static bool cable_cx_bricks(Compose *c, SGICableList ***tail)
{
    unsigned int count, router_count, groups, want;
    g_autofree const ComposePart **cx =
        compose_of_type(c, "cx-brick", &count);
    g_autofree const ComposePart **meta =
        compose_of_type(c, "metarouter", &router_count);

    groups = DIV_ROUND_UP(count, 4);
    want = count <= 4 ? 0 : count <= 8 ? 2 : count <= 16 ? 4 : 2 * groups + 8;
    if (count > 32 || (count > 1 && count % 2) || router_count != want) {
        return compose_uncabled(c, "%u Cx-bricks and %u metarouters", count,
                                router_count);
    }
    for (unsigned int i = 0; i + 1 < count; i += 2) {
        compose_route(tail, cx[i], 1, cx[i + 1], 1);
        compose_route(tail, cx[i], 6, cx[i + 1], 6);
    }
    for (unsigned int i = 0; i < count; i++) {
        for (unsigned int plane = 0; plane < 2; plane++) {
            if (count <= 4) {
                /* Four: port 7 joins 0-2 and 1-3, port 8 joins 0-3 and 1-2. */
                if (i + 2 < count) {
                    compose_route(tail, cx[i], 7 + plane,
                                  cx[plane ? 3 - i : i + 2], 7 + plane);
                }
            } else if (count <= 8) {
                compose_route(tail, cx[i], 7 + plane, meta[plane], i + 1);
            } else if (count <= 16) {
                compose_route(tail, cx[i], 7 + plane,
                              meta[(i % 2 ? 0 : 2) + plane], i / 2 + 1);
            } else {
                compose_route(tail, cx[i], 7 + plane,
                              meta[plane * groups + i / 4], i % 4 + 1);
            }
        }
    }
    /* Above sixteen bricks each plane has a third level of four routers. */
    for (unsigned int g = 0; count > 16 && g < 2 * groups; g++) {
        for (unsigned int i = 0; i < 4; i++) {
            compose_route(tail, meta[g], 5 + i,
                          meta[2 * groups + g / groups * 4 + i],
                          g % groups + 1);
        }
    }
    return true;
}

/* Up to eight Altix 350 modules chained through both of their ports. */
static void cable_altix350_ring(SGICableList ***tail, const ComposePart **m,
                                unsigned int count)
{
    /* The guide draws four modules another way (007-4660-002 Figure 2-7). */
    static const uint8_t four[][4] = {
        { 0, 0, 1, 0 }, { 0, 1, 2, 1 }, { 1, 1, 3, 1 }, { 2, 0, 3, 0 },
    };
    static const char *const link[] = { "link0", "link1" };

    if (count == 2) {
        compose_join(tail, m[0], link[0], m[1], link[0]);
        compose_join(tail, m[0], link[1], m[1], link[1]);
        return;
    }
    for (unsigned int i = 0; count == 4 && i < 4; i++) {
        compose_join(tail, m[four[i][0]], link[four[i][1]], m[four[i][2]],
                     link[four[i][3]]);
    }
    if (count == 4 || count < 3) {
        return;
    }
    /* The odd modules chain one way round and the even ones the other. */
    compose_join(tail, m[0], link[1], m[1], link[0]);
    for (unsigned int i = 0; i + 2 < count; i++) {
        compose_join(tail, m[i], link[i % 2], m[i + 2], link[!(i % 2)]);
    }
    compose_join(tail, m[count - 2], link[count % 2], m[count - 1],
                 link[!(count % 2)]);
}

static bool cable_altix350(Compose *c, SGICableList ***tail)
{
    unsigned int count, planes;
    g_autofree const ComposePart **m =
        compose_of_type(c, "altix350-module", &count);
    g_autofree const ComposePart **routers =
        compose_of_type(c, "altix350-router", &planes);

    if (!planes && count <= 8) {
        cable_altix350_ring(tail, m, count);
        return true;
    }
    if (count != 16 || !planes || planes > 2) {
        return compose_uncabled(c, "%u modules and %u routers", count, planes);
    }
    for (unsigned int i = 0; i < 8; i++) {
        unsigned int first = i < 4 ? i : i + 4;

        compose_join(tail, m[first], "link0", m[first + 4], "link0");
    }
    for (unsigned int i = 0; i < 8; i++) {
        compose_link(tail, m[i + 4], "link1", routers[0], i + 1);
    }
    for (unsigned int i = 0; planes == 2 && i < 8; i++) {
        compose_link(tail, m[i < 4 ? i : i + 8], "link1", routers[1], i + 1);
    }
    return true;
}

/*
 * Modules joined in pairs or by one router. An Origin 300 module may be on any
 * of its ports and an expansion module on 2 to 5 (007-4498-002, page 10); the
 * order within that is a choice. Origin 350 starts at 6 and 7 (007-4566-001,
 * page 47).
 */
static bool cable_chassis(Compose *c, SGICableList ***tail)
{
    static const uint8_t base_ports[][8] = { { 1, 6, 7, 8, 2, 3, 5, 4 },
                                             { 6, 7, 8, 1, 2, 3, 5, 4 } };
    const char *type = compose_first_compute(c)->type->name;
    bool ip53 = g_str_has_suffix(type, "350");
    unsigned int count, expansions, routers;
    g_autofree const ComposePart **m = compose_of_type(c, type, &count);
    g_autofree const ComposePart **e =
        compose_of_type(c, "pci-expansion-module", &expansions);
    g_autofree const ComposePart **r =
        compose_of_type(c, "numalink-module", &routers);

    if (!routers && count + expansions == 1) {
        return true;
    }
    if (!routers && count + expansions == 2) {
        compose_join(tail, m[0], "link", count == 2 ? m[1] : e[0], "link");
        return true;
    }
    if (routers != 1 || count + expansions > ARRAY_SIZE(base_ports[0])) {
        return compose_uncabled(c, "%u compute, %u expansion and %u router "
                                "modules", count, expansions, routers);
    }
    for (unsigned int i = 0; i < count; i++) {
        compose_link(tail, m[i], "link", r[0], base_ports[ip53][i]);
    }
    for (unsigned int i = 0; i < expansions; i++) {
        compose_link(tail, e[i], "link", r[0], base_ports[ip53][7 - i]);
    }
    return true;
}

/*
 * Each I/O brick goes on the next C- or Cx-brick, the base I/O ones first as
 * the first has the console. Pipes go on I-brick and N-brick crossbars.
 */
static bool cable_io(Compose *c, SGICableList ***tail)
{
    g_autoptr(GPtrArray) hosts = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) bricks = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) pipes = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) heads = g_ptr_array_new_with_free_func(g_free);
    GPtrArray *joined[2][2] = { { hosts, bricks }, { pipes, heads } };

    for (unsigned int base = 0; base < 2; base++) {
        for (unsigned int i = 0; i < c->count; i++) {
            const ComposePart *part = &c->part[i];
            const char *type = part->type->name;
            bool first = g_str_equal(type, "i-brick"), hosted = false;

            for (const strList *p = part->type->ports; p; p = p->next) {
                bool pipe = g_str_has_prefix(p->value, "pipe");
                GPtrArray *list = NULL;

                if (g_str_has_prefix(p->value, "xio")) {
                    list = base || hosted ? NULL : hosts;
                    hosted = true;
                } else if (pipe) {
                    list = base ? NULL : pipes;
                } else if (*p->value == 'a' && first == !base) {
                    list = bricks;
                } else if (*p->value == 'b' && first == !base &&
                           (first || g_str_equal(type, "n-brick"))) {
                    list = heads;
                }
                if (list) {
                    g_ptr_array_add(list, g_strdup_printf(
                        "%s/%s", part->ask->at, p->value));
                }
            }
        }
    }
    if (bricks->len > hosts->len || pipes->len > heads->len) {
        const char *part = bricks->len > hosts->len ?
            g_ptr_array_index(bricks, hosts->len) :
            g_ptr_array_index(pipes, heads->len);

        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, part,
                            "no %s is left for %s", bricks->len > hosts->len ?
                            "C-brick or Cx-brick" : "I-brick or N-brick port",
                            part);
        return false;
    }
    for (unsigned int kind = 0; kind < 2; kind++) {
        GPtrArray *from = kind ? joined[1][1] : joined[0][0];
        GPtrArray *to = kind ? joined[1][0] : joined[0][1];

        for (unsigned int i = 0; i < to->len; i++) {
            SGICable *cable = g_new0(SGICable, 1);
            strList **end = &cable->ends;

            QAPI_LIST_APPEND(end, g_strdup(g_ptr_array_index(from, i)));
            QAPI_LIST_APPEND(end, g_strdup(g_ptr_array_index(to, i)));
            QAPI_LIST_APPEND(*tail, cable);
        }
    }
    return true;
}

/*
 * Origin 2000 modules, two to a rack from the lower one of the first rack up
 * (108-0174-001, figures 6-24 to 6-35). Link 1 joins a rack's two modules,
 * link 3 neighbouring racks and link 2 rack pairs, each like router to like;
 * a third module's link 2 crosses to the second's instead.
 */
static bool cable_routers(Compose *c, SGICableList ***tail)
{
    static const char *const ports[2][3] = {
        { "r1-link1", "r1-link2", "r1-link3" },
        { "r2-link1", "r2-link2", "r2-link3" },
    };
    unsigned int count = c->count;

    if (count > 4 && count != 8) {
        return compose_uncabled(c, "no SGI drawing found has %u modules",
                                count);
    }
    for (unsigned int i = 0; i < count; i++) {
        if (compose_nodes(&c->part[i]) < 2) {
            return compose_uncabled(c, "the one at %s has no routers, which "
                                    "take two node boards",
                                    c->part[i].ask->at);
        }
    }
    for (unsigned int r = 0; r < 2; r++) {
        const char *const *port = ports[r];

        for (unsigned int i = 0; i < count; i++) {
            const ComposePart *part = &c->part[i];

            if (!(i & 1) && i + 1 < count) {
                compose_join(tail, part, port[0], part + 1, port[0]);
            }
            if (!(i & 2) && i + 2 < count) {
                compose_join(tail, part, port[2], part + 2, port[2]);
            }
            if (!(i & 4) && i + 4 < count) {
                compose_join(tail, part, port[1], part + 4, port[1]);
            }
        }
        if (count == 3) {
            compose_join(tail, &c->part[1], port[1], &c->part[2],
                         ports[!r][1]);
        }
    }
    return true;
}

static SGICableList *compose_cables(Compose *c)
{
    g_autoptr(SGICableList) cables = NULL;
    SGICableList **tail = &cables;
    unsigned int count;
    g_autofree const ComposePart **cx = compose_of_type(c, "cx-brick", &count);
    const char *first = c->part[0].type->name;
    const strList *ports = c->part[0].type->ports;
    bool ok = g_str_has_prefix(first, "altix350") ? cable_altix350(c, &tail) :
              ports && g_str_has_prefix(ports->value, "r1") ?
              cable_routers(c, &tail) :
              !c->part[0].type->letter ? cable_chassis(c, &tail) :
              count ? cable_cx_bricks(c, &tail) : cable_c_bricks(c, &tail);

    return ok && cable_io(c, &tail) ? g_steal_pointer(&cables) : NULL;
}

/* ---- The record ---- */

/* @record as it is with @part's node boards. */
static const SGIModelTopology *compose_fitted(const ComposePart *part,
                                              const SGIModelTopology *record)
{
    for (const SGIModelNodePopulationList *r = record->node_populations; r;
         r = r->next) {
        if (QAPI_LIST_LENGTH(r->value->nodes) == compose_nodes(part)) {
            return sgi_model_population_view(record, r->value, &error_abort);
        }
    }
    return record;
}

/* The module's build record for processor @id, or its first. */
static const SGIModelTopology *compose_record(Compose *c,
                                              const ComposePart *part,
                                              const char *id)
{
    g_autoptr(GString) ids = g_string_new(NULL);

    for (SGIModelTopology *const *r = part->records; *r; r++) {
        const SGIModelProcessorOptionList *o = (*r)->processor_options;

        if (!part->type->nodes || !id) {
            return compose_fitted(part, *r);
        }
        if (!o) {
            const char *own =
                (*r)->nodes->value->cpu_slots->value->assembly->id;

            if (g_str_equal(own, id)) {
                return compose_fitted(part, *r);
            }
            g_string_append_printf(ids, "%s%s", ids->len ? ", " : "", own);
        }
        for (; o; o = o->next) {
            if (g_str_equal(o->value->assembly->id, id)) {
                return compose_fitted(part, *r);
            }
            g_string_append_printf(ids, "%s%s", ids->len ? ", " : "",
                                   o->value->assembly->id);
        }
    }
    sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_PROCESSOR, id,
                        "the %s at %s takes no processor '%s'; it takes %s",
                        part->type->name, part->ask->at, id, ids->str);
    return NULL;
}

/*
 * "@-l1" of the part named c0 is "c0-l1", and "router-1" of the whole
 * chassis module0 is "module0-router-1".
 */
static void compose_rename(char **id, const ComposePart *part)
{
    if (*id && (**id == '@' || !part->module->records[0])) {
        char *name = **id == '@' ? g_strconcat(part->name, *id + 1, NULL) :
                     g_strdup_printf("%s-%s", part->name, *id);

        g_free(*id);
        *id = name;
    }
}

/* A chassis' XIO slots have the same labels in every module. */
static void compose_relabel(char **label, const ComposePart *part)
{
    if (part->module->records[0]) {
        compose_rename(label, part);
    }
}

/* The name sgi_model_slot_name() gives slot @name in topology @module. */
static void compose_place(char **name, const ComposePart *part,
                          unsigned int module)
{
    if (**name == '@') {
        compose_rename(name, part);
    } else if (!part->module->records[0] && g_str_has_prefix(*name, "io")) {
        char *own = g_strdup_printf("m%u-%s", module, *name);

        g_free(*name);
        *name = own;
    }
}

/*
 * How far apart two like modules number their boards' parts. A serial's low
 * byte is the number, and the one above it the kind of part.
 */
static uint64_t compose_serial_step(const SGIModelTopology *record)
{
    uint64_t most = 0;

    for (const SGIModelIoBoardList *a = record->io_boards; a; a = a->next) {
        for (const SGIModelIoBoardList *b = a->next; b; b = b->next) {
            uint64_t one = a->value->serial, two = b->value->serial;

            if (one >> 8 == two >> 8) {
                most = MAX(most, MAX(one, two) - MIN(one, two));
            }
        }
    }
    return most ? most * 2 : 1;
}

static void compose_add_nodes(Compose *c, const ComposePart *part,
                              SGIModelTopology *own, unsigned int module,
                              bool small)
{
    const uint32List *counts = part->ask->nodes;
    unsigned int index = part->node;

    for (SGIModelNodeList *e = own->nodes; e; e = e->next, index++) {
        SGIModelNode *node = e->value;
        unsigned int cpus = counts ? counts->value :
                                     compose_cpus(part)->value;

        compose_rename(&node->id, part);
        node->has_module_index = true;
        node->module_index = module;
        node->slave_role = index != 0;
        if (node->identity) {
            node->identity->serial += part->node;
        }
        if (!cpus) {
            node->has_role = true;
            node->role = SGI_MODEL_NODE_ROLE_MEMORY;
            for (SGIModelCpuSlotList *s = node->cpu_slots; s; s = s->next) {
                g_clear_pointer(&s->value->assembly,
                                qapi_free_SGIModelProcessor);
            }
        }
        /* 512 GiB is a poor default for a machine of 128 node boards. */
        if (!small && g_str_equal(part->module->root, "c")) {
            unsigned int bank = 0;

            for (uint64List *b = node->bank_mib; b; b = b->next, bank++) {
                b->value = bank < 2 ? b->value : 0;
            }
            node->bedrock->installed_bank_mask &= 3;
        }
        counts = counts ? counts->next : NULL;
    }
}

#define COMPOSE_TAIL(list) ({                   \
        typeof(&(list)) tail_ = &(list);        \
        while (*tail_) {                        \
            tail_ = &(*tail_)->next;            \
        }                                       \
        tail_;                                  \
    })

/* Move @own's @member list to the end of the machine's. */
#define COMPOSE_MOVE(c, own, member) do {                       \
        *COMPOSE_TAIL((c)->record->member) = (own)->member;     \
        (own)->member = NULL;                                   \
    } while (0)

/* Add @element at the end of @list. */
#define COMPOSE_APPEND(list, element) do {                      \
        typeof(&(list)) end_ = COMPOSE_TAIL(list);              \
        QAPI_LIST_APPEND(end_, element);                        \
    } while (0)

static void compose_add_part(Compose *c, ComposePart *part,
                             const SGIModelTopology *record, bool small)
{
    SGIModelTopology *own = QAPI_CLONE(SGIModelTopology, record);
    SGIModelTopology *t = c->record;
    unsigned int module = QAPI_LIST_LENGTH(t->modules);
    unsigned int controller = QAPI_LIST_LENGTH(t->controllers);
    unsigned int attachment = QAPI_LIST_LENGTH(t->xio_attachments);
    unsigned int bridge = QAPI_LIST_LENGTH(t->pci_host_bridges);
    uint64_t step = compose_serial_step(own) * part->ordinal;

    part->router = c->routers;
    part->crossbar = c->crossbars;
    part->board = c->boards;
    part->peer = c->peers;
    compose_add_nodes(c, part, own, module, small);
    for (SGIModelModuleList *e = own->modules; e; e = e->next) {
        SGIModelModule *m = e->value;

        compose_rename(&m->id, part);
        m->at = g_strdup(part->ask->at);
        if (part->type->letter) {
            m->has_rack = true;
            m->rack = part->rack;
        }
        /* An Origin 200 has no module number. */
        if (m->initial_module_number ||
            t->generation != SGI_MODEL_GENERATION_SN0) {
            m->initial_module_number = part->unit;
        }
        m->identity_serial += m->has_identity_serial ? part->ordinal : 0;
        m->midplane_serial += m->has_midplane_serial ? part->ordinal : 0;
        m->controller_index += m->controller_index >= 0 ? controller : 0;
        for (uint32List *n = m->nodes; n; n = n->next) {
            n->value += part->node;
        }
        for (uint32List *p = m->io_peers; p; p = p->next) {
            p->value += part->peer;
        }
    }
    for (SGIModelRouterList *e = own->routers; e; e = e->next) {
        compose_rename(&e->value->id, part);
        e->value->module_index = module;
        e->value->serial += part->router;
        c->routers++;
    }
    for (SGIModelCrossbarList *e = own->crossbars; e; e = e->next) {
        compose_rename(&e->value->id, part);
        e->value->module_index += module;
        c->crossbars++;
    }
    for (SGIModelXioAttachmentList *e = own->xio_attachments; e; e = e->next) {
        SGIModelXioAttachment *a = e->value;

        if (a->crossbar_index >= 0) {
            a->crossbar_index += part->crossbar;
        }
        /* A brick's crossbar is another brick's node board's. */
        a->node_index = part->type->letter && a->crossbar_index >= 0 ?
                        c->host[a->crossbar_index] : a->node_index + part->node;
    }
    for (SGIModelPciHostBridgeList *e = own->pci_host_bridges; e;
         e = e->next) {
        compose_rename(&e->value->id, part);
        e->value->xio_attachment_index += attachment;
    }
    for (SGIModelXioSlotList *e = own->xio_slots; e; e = e->next) {
        compose_rename(&e->value->id, part);
        compose_relabel(&e->value->label, part);
        e->value->crossbar_index += part->crossbar;
        e->value->controlling_node = part->type->letter ?
            c->host[e->value->crossbar_index] :
            e->value->controlling_node + part->node;
    }
    for (SGIModelIoBoardList *e = own->io_boards; e; e = e->next) {
        SGIModelIoBoard *b = e->value;

        compose_rename(&b->id, part);
        compose_relabel(&b->label, part);
        b->module_index += module;
        b->attachment += b->has_attachment ? attachment : 0;
        b->pci_host_index += b->has_pci_host_index ? bridge : 0;
        b->serial += b->has_serial ? step : 0;
        b->ioc3_serial += b->has_ioc3_serial ? step : 0;
        c->boards++;
    }
    for (SGIModelControllerList *e = own->controllers; e; e = e->next) {
        compose_rename(&e->value->id, part);
        e->value->module_index += module;
        if (part->ask->has_partition) {
            e->value->l1->has_partition = true;
            e->value->l1->partition = part->ask->partition;
        }
    }
    for (SGIModelIoPeerList *e = own->io_peers; e; e = e->next) {
        compose_rename(&e->value->id, part);
        e->value->module_index += module;
        e->value->identity->serial += c->nodes + c->peers++;
    }
    for (SGIModelIoAssemblyList *e = own->io_assemblies; e; e = e->next) {
        SGIModelIoAssembly *a = e->value;

        a->module_index += module;
        a->controller_index += controller;
        a->placement = c->nodes + a->peer_index + part->peer;
        a->peer_index += part->peer;
        a->bic_identity += a->peer_index;
    }
    for (SGIModelCableList *e = own->cables; e; e = e->next) {
        compose_rename(&e->value->name, part);
        for (SGIModelLinkEndList *end = e->value->ends; end; end = end->next) {
            end->value->index +=
                end->value->kind == SGI_MODEL_LINK_END_KIND_NODE ?
                part->node : part->router;
        }
    }
    for (SGIModelXioCableList *e = own->xio_cables; e; e = e->next) {
        compose_rename(&e->value->name, part);
        for (SGIModelXioEndList *end = e->value->ends; end; end = end->next) {
            end->value->index +=
                end->value->kind == SGI_MODEL_XIO_END_KIND_CROSSBAR ?
                part->crossbar : part->board;
        }
    }
    if (own->graphics && t->graphics &&
        !sgi_module_has_slot(part->type, own->graphics->slots->value)) {
        /* The slots are on the PCI bus of the first module only. */
        g_clear_pointer(&own->graphics, qapi_free_SGIModelGraphics);
    }
    if (own->graphics) {
        for (SGIModelGraphicsSlotList *e = own->graphics->slots; e;
             e = e->next) {
            compose_place(&e->value->name, part, module);
            if (sgi_module_has_slot(part->type, e->value)) {
                e->value->at = g_strdup(part->ask->at);
            }
            for (SGIModelGraphicsPropertyList *p = e->value->placement; p;
                 p = p->next) {
                compose_place(&p->value->value, part, module);
            }
            if (e->value->requires_board) {
                compose_place(&e->value->requires_board->slot, part, module);
            }
            /* The machine fits one pipe of its own. */
            if (t->graphics) {
                g_clear_pointer(&e->value->q_default,
                                qapi_free_SGIModelGraphicsPipe);
            }
        }
        if (t->graphics) {
            t->graphics->max_pipes += own->graphics->max_pipes;
            *COMPOSE_TAIL(t->graphics->slots) = own->graphics->slots;
            own->graphics->slots = NULL;
        } else {
            t->graphics = g_steal_pointer(&own->graphics);
        }
    }
    COMPOSE_MOVE(c, own, nodes);
    COMPOSE_MOVE(c, own, modules);
    COMPOSE_MOVE(c, own, routers);
    COMPOSE_MOVE(c, own, crossbars);
    COMPOSE_MOVE(c, own, xio_attachments);
    COMPOSE_MOVE(c, own, pci_host_bridges);
    COMPOSE_MOVE(c, own, xio_slots);
    COMPOSE_MOVE(c, own, io_boards);
    COMPOSE_MOVE(c, own, controllers);
    COMPOSE_MOVE(c, own, io_peers);
    COMPOSE_MOVE(c, own, io_assemblies);
    COMPOSE_MOVE(c, own, cables);
    COMPOSE_MOVE(c, own, xio_cables);
    qapi_free_SGIModelTopology(own);
}

static bool compose_port(Compose *c, const char *text, ComposePort *port)
{
    const char *slash = strchr(text, '/');
    g_autofree char *at = slash ? g_strndup(text, slash - text) : NULL;
    const char *name = slash ? slash + 1 : "";
    const char *digits = name + strcspn(name, "0123456789");
    const strList *listed;
    unsigned int number = 0;

    *port = (ComposePort) { };
    for (unsigned int i = 0; at && i < c->count && !port->part; i++) {
        if (g_str_equal(c->part[i].ask->at, at)) {
            port->part = &c->part[i];
        }
    }
    if (!port->part) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, text,
                            "cable end '%s' names no module of the machine; "
                            "it is LOCATION/PORT", text);
        return false;
    }
    listed = port->part->type->ports;
    while (listed && !g_str_equal(listed->value, name)) {
        listed = listed->next;
    }
    if (!listed) {
        g_autoptr(GString) known = g_string_new(NULL);

        for (listed = port->part->type->ports; listed; listed = listed->next) {
            g_string_append_printf(known, "%s%s", known->len ? ", " : "",
                                   listed->value);
        }
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, text,
                            "the %s at %s has no port '%s'; it has %s",
                            port->part->type->name, at, name,
                            known->len ? known->str : "none");
        return false;
    }
    if (*digits) {
        qemu_strtoui(digits, NULL, 10, &number);
    }
    port->index = number;
    switch (*name) {
    case 'r':
        /* Port 2 of the second router is "r2-link2". */
        port->index = name[1] - '1';
        port->kind = PORT_ROUTER;
        qemu_strtoui(strrchr(name, 'k') + 1, NULL, 10, &port->port);
        if (port->index >= QAPI_LIST_LENGTH(port->part->record->routers)) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE,
                                text, "the %s at %s needs a second node board "
                                "to have routers", port->part->type->name, at);
            return false;
        }
        break;
    case 'l':
        port->kind = port->part->type->nodes ? PORT_NODE : PORT_PEER;
        port->index = 0;
        port->port = number;
        break;
    case 'x':
        port->kind = PORT_XIO;
        break;
    case 'a':
    case 'b':
        port->kind = PORT_CROSSBAR;
        port->port = 0xa + *name - 'a';
        break;
    case 'p':
        port->kind = PORT_PIPE;
        break;
    default:
        port->kind = PORT_ROUTER;
        port->index = 0;
        port->port = number;
        break;
    }
    return true;
}

/* Whether port @port of @router takes a node board or network device. */
static bool compose_router_takes(const ComposePart *router,
                                 ComposePortKind kind, unsigned int port)
{
    return kind == PORT_PEER ? port >= 2 && port <= 5 :
           sgi_model_router_takes_node(
               router->records[0]->routers->value, port);
}

/* Whether router port @port takes the cable @name from @end. */
static bool compose_check_router_port(Compose *c, const ComposePort *port,
                                      const ComposePort *end, const char *name)
{
    g_autoptr(GPtrArray) allowed = NULL;
    g_autofree char *list = NULL, *text = NULL;

    if (compose_router_takes(port->part, end->kind, port->port)) {
        return true;
    }
    allowed = g_ptr_array_new();
    for (const strList *p = port->part->type->ports; p; p = p->next) {
        if (compose_router_takes(port->part, end->kind, atoi(p->value))) {
            g_ptr_array_add(allowed, p->value);
        }
    }
    g_ptr_array_add(allowed, NULL);
    list = g_strjoinv(", ", (char **)allowed->pdata);
    text = g_strdup_printf("the one at %s goes on a port of %s",
                           end->part->ask->at, list);
    sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, name,
                        "port %u of the %s at %s takes no %s%s%s", port->port,
                        port->part->type->name, port->part->ask->at,
                        end->part->type->name, *list ? "; " : "",
                        *list ? text : "");
    return false;
}

/* A brick of PIC bridges has no crossbar for a graphics pipe. */
static bool compose_hosts_pipe(const ComposePort *port)
{
    return SGI_MODEL_NTH(port->part->records[0]->crossbars,
                         port->index)->kind != SGI_MODEL_CROSSBAR_KIND_PIC;
}

static bool compose_check_cable(Compose *c, const SGICable *cable,
                                GHashTable *used, ComposePort *end)
{
    g_autofree char *name = NULL;
    bool network;

    if (QAPI_LIST_LENGTH(cable->ends) != 2) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE,
                            cable->ends ? cable->ends->value : "",
                            "a cable has two ends");
        return false;
    }
    for (const strList *e = cable->ends; e; e = e->next) {
        if (!compose_port(c, e->value, e == cable->ends ? &end[0] : &end[1])) {
            return false;
        }
        if (!g_hash_table_add(used, e->value)) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE,
                                e->value, "two cables meet at %s", e->value);
            return false;
        }
    }
    name = g_strdup_printf("%s-%s", cable->ends->value,
                           cable->ends->next->value);
    network = end[0].kind <= PORT_PEER && end[1].kind <= PORT_PEER;
    /* An I/O cable starts at the node board or the crossbar's port B. */
    if (!network && (end[1].kind == PORT_XIO || end[0].kind == PORT_PIPE ||
                     (end[1].kind == PORT_CROSSBAR && end[1].port == 0xb))) {
        ComposePort first = end[0];

        end[0] = end[1];
        end[1] = first;
    }
    if (network ? end[0].part == end[1].part :
        !(end[0].kind == PORT_XIO && end[1].kind == PORT_CROSSBAR &&
          end[1].port == 0xa) &&
        !(end[0].kind == PORT_CROSSBAR && end[0].port == 0xb &&
          end[1].kind == PORT_PIPE && compose_hosts_pipe(&end[0]))) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, name,
                            "no cable joins %s and %s", cable->ends->value,
                            cable->ends->next->value);
        return false;
    }
    if (end[0].kind == PORT_XIO &&
        !g_hash_table_add(used, end[0].part->ask->at)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE, name,
                            "the %s at %s has an I/O brick; how its L1 "
                            "numbers a second is not known",
                            end[0].part->type->name, end[0].part->ask->at);
        return false;
    }
    for (unsigned int side = 0; side < 2; side++) {
        const ComposePort *port = &end[side], *other = &end[!side];

        if (port->kind == PORT_ROUTER && other->kind != PORT_ROUTER &&
            !compose_check_router_port(c, port, other, name)) {
            return false;
        }
    }
    return true;
}

/* What a cable calls the part at @end: a chassis has two routers. */
static char *compose_end_name(const ComposePort *end)
{
    return end->kind == PORT_ROUTER && end->part->type->nodes &&
           !end->part->module->records[0] ?
           g_strdup_printf("%s-r%u", end->part->name, end->index + 1) :
           g_strdup(end->part->name);
}

static void compose_network_cable(Compose *c, const ComposePort *end)
{
    static const SGIModelLinkEndKind kinds[] = {
        [PORT_NODE] = SGI_MODEL_LINK_END_KIND_NODE,
        [PORT_ROUTER] = SGI_MODEL_LINK_END_KIND_ROUTER,
        [PORT_PEER] = SGI_MODEL_LINK_END_KIND_IO_PEER,
    };
    SGIModelCable *cable = g_new0(SGIModelCable, 1);
    SGIModelLinkEndList **tail = &cable->ends;
    g_autofree char *from = compose_end_name(&end[0]);
    g_autofree char *to = compose_end_name(&end[1]);

    cable->kind = SGI_MODEL_CABLE_KIND_CABLE;
    cable->name = g_strdup_printf("%s-%u-%s-%u-cable", from, end[0].port, to,
                                  end[1].port);
    for (unsigned int side = 0; side < 2; side++) {
        const ComposePart *part = end[side].part;
        SGIModelLinkEnd *own = g_new0(SGIModelLinkEnd, 1);

        own->kind = kinds[end[side].kind];
        own->index = end[side].kind == PORT_NODE ? part->node :
                     end[side].kind == PORT_ROUTER ?
                     part->router + end[side].index : part->peer;
        own->port = end[side].port;
        QAPI_LIST_APPEND(tail, own);
    }
    COMPOSE_APPEND(c->record->cables, cable);

    /* Two C-bricks' or chassis' L1s talk over a cable that joins them. */
    if (c->record->generation == SGI_MODEL_GENERATION_SN1 &&
        end[0].kind == PORT_NODE && end[1].kind == PORT_NODE) {
        for (unsigned int side = 0; side < 2; side++) {
            SGIModelL1PeerLink *link = g_new0(SGIModelL1PeerLink, 1);

            link->source_controller_index = SGI_MODEL_NTH(
                c->record->modules, end[side].part - c->part)->controller_index;
            link->target_controller_index = SGI_MODEL_NTH(
                c->record->modules,
                end[!side].part - c->part)->controller_index;
            COMPOSE_APPEND(c->record->l1_peer_links, link);
        }
    }
}

static SGIModelXioEnd *compose_xio_end(SGIModelXioEndKind kind,
                                       unsigned int index, unsigned int port)
{
    SGIModelXioEnd *end = g_new0(SGIModelXioEnd, 1);

    end->kind = kind;
    end->index = index;
    end->has_port = port != 0;
    end->port = port;
    return end;
}

static void compose_xio_cable(Compose *c, const ComposePort *end)
{
    SGIModelXioCable *cable = g_new0(SGIModelXioCable, 1);
    SGIModelXioEndList **tail = &cable->ends;

    if (end[0].kind == PORT_XIO) {
        cable->name = g_strdup_printf("%s-to-%s", end[0].part->name,
                                      end[1].part->name);
        QAPI_LIST_APPEND(tail, compose_xio_end(
            SGI_MODEL_XIO_END_KIND_NODE, end[0].part->node + end[0].index, 0));
        QAPI_LIST_APPEND(tail, compose_xio_end(
            SGI_MODEL_XIO_END_KIND_CROSSBAR,
            end[1].part->crossbar + end[1].index, end[1].port));
    } else {
        unsigned int crossbar = end[0].part->crossbar + end[0].index;
        unsigned int board = end[1].part->board + end[1].index;
        SGIModelIoBoard *pipe = SGI_MODEL_NTH(c->record->io_boards, board);
        SGIModelXioAttachment *place = g_new0(SGIModelXioAttachment, 1);

        cable->name = g_strdup_printf("%s-pipe%u-xg-cable", end[1].part->name,
                                      end[1].index);
        QAPI_LIST_APPEND(tail, compose_xio_end(
            SGI_MODEL_XIO_END_KIND_CROSSBAR, crossbar, end[0].port));
        QAPI_LIST_APPEND(tail, compose_xio_end(
            SGI_MODEL_XIO_END_KIND_IO_BOARD, board, 0));
        pipe->has_attachment = true;
        pipe->attachment = QAPI_LIST_LENGTH(c->record->xio_attachments);
        place->crossbar_index = crossbar;
        place->widget = end[0].port;
        place->node_index = c->host[crossbar];
        COMPOSE_APPEND(c->record->xio_attachments, place);
    }
    COMPOSE_APPEND(c->record->xio_cables, cable);
}

/*
 * The PROM asks several compute modules' L1s for each expansion. An L1 has
 * one attached brick, so the first has the first expansion's, and so on.
 */
static void compose_l1_management(Compose *c)
{
    SGIModelTopology *t = c->record;
    SGIModelL1Management *l1 = g_new0(SGIModelL1Management, 1);
    SGIModelL1OwnerList **owner = &l1->owners;
    SGIModelL1AssociationList **association = &l1->associations;
    SGIModelL1AttachmentList **attachment = &l1->attachments;
    g_autofree unsigned int *compute = g_new(unsigned int, c->count);
    unsigned int identity = 101, count = 0, expansion = 0;

    for (const SGIModelModuleList *m = t->modules; m; m = m->next) {
        SGIModelL1Owner *own = g_new0(SGIModelL1Owner, 1);

        own->controller_index = m->value->controller_index;
        own->identity = identity++;
        QAPI_LIST_APPEND(owner, own);
        if (m->value->nodes) {
            compute[count++] = m->value->controller_index;
        }
    }
    for (const SGIModelIoAssemblyList *a = t->io_assemblies; a; a = a->next) {
        unsigned int ends[] = { compute[expansion],
                                a->value->controller_index };

        a->value->power_command_issuer = compute[expansion++];
        for (unsigned int side = 0; side < 2; side++) {
            SGIModelL1Association *seen = g_new0(SGIModelL1Association, 1);
            SGIModelL1Attachment *reach = g_new0(SGIModelL1Attachment, 1);

            seen->from = ends[side];
            seen->to = ends[!side];
            seen->reachable = true;
            QAPI_LIST_APPEND(association, seen);
            reach->issuer = ends[side];
            reach->owner = ends[!side];
            QAPI_LIST_APPEND(attachment, reach);
        }
        for (unsigned int i = 0; i < count; i++) {
            SGIModelL1Association *seen;

            if (compute[i] == ends[0]) {
                continue;
            }
            seen = g_new0(SGIModelL1Association, 1);
            seen->from = compute[i];
            seen->to = ends[1];
            seen->reachable = true;
            QAPI_LIST_APPEND(association, seen);
        }
    }
    t->l1_management = l1;
}

/* The machine is one row: everything in it, populated as asked. */
static void compose_population(Compose *c)
{
    SGIModelTopology *t = c->record;
    SGIModelNodePopulation *row = g_new0(SGIModelNodePopulation, 1);
    SGIModelCpuPopulation *cpus = g_new0(SGIModelCpuPopulation, 1);
    uint32List **node = &row->nodes, **router = &row->routers;
    uint32List **cable = &row->cables, **count = &cpus->cpus_per_node;
    SGIModelPopulationSlotList **slot = &row->xio_slots;
    unsigned int i = 0;

    for (unsigned int p = 0; p < c->count; p++) {
        const ComposePart *part = &c->part[p];
        const uint32List *given = part->ask->nodes;

        for (unsigned int n = 0; n < compose_nodes(part); n++) {
            QAPI_LIST_APPEND(node, part->node + n);
            QAPI_LIST_APPEND(count, given ? given->value :
                             compose_cpus(part)->value);
            given = given ? given->next : NULL;
        }
    }
    for (i = 0; i < c->routers; i++) {
        QAPI_LIST_APPEND(router, i);
    }
    for (i = 0; i < QAPI_LIST_LENGTH(t->cables); i++) {
        QAPI_LIST_APPEND(cable, i);
    }
    i = 0;
    for (const SGIModelXioSlotList *e = t->xio_slots; e; e = e->next) {
        SGIModelPopulationSlot *place = g_new0(SGIModelPopulationSlot, 1);

        place->slot = i++;
        place->controlling_node = e->value->controlling_node;
        QAPI_LIST_APPEND(slot, place);
    }
    row->grade = SGI_MODEL_EVIDENCE_GRADE_ESTABLISHED;
    QAPI_LIST_PREPEND(row->supported_cpu_populations, cpus);
    QAPI_LIST_PREPEND(t->node_populations, row);
}

/* The parts of the record the machine has one of, from its first nodes. */
static SGIModelTopology *compose_start(const char *machine,
                                       const SGIModelTopology *first)
{
    g_autofree SGIModelTopology *head = g_memdup2(first, sizeof(*first));
    SGIModelTopology *record;

    head->name = (char *)machine;
    head->nodes = NULL;
    head->modules = NULL;
    head->has_io_peers = head->has_io_assemblies = false;
    head->has_pci_host_bridges = head->has_xio_cables = false;
    head->io_peers = NULL;
    head->io_assemblies = NULL;
    head->pci_host_bridges = NULL;
    head->xio_cables = NULL;
    head->routers = NULL;
    head->cables = NULL;
    head->crossbars = NULL;
    head->xio_attachments = NULL;
    head->xio_slots = NULL;
    head->io_boards = NULL;
    head->controllers = NULL;
    head->graphics = NULL;
    head->node_populations = NULL;
    record = QAPI_CLONE(SGIModelTopology, head);
    return record;
}

/* Every node board, router and network device is on one network. */
static bool compose_check_joined(Compose *c, const ComposePort *ends,
                                 unsigned int count)
{
    g_autofree bool *joined = g_new0(bool, c->count);
    bool first = true, more = true;

    for (unsigned int i = 0; i < c->count; i++) {
        const SGIModelTopology *record = c->part[i].record;
        bool network = record->nodes || record->routers || record->io_peers;

        joined[i] = !network || first;
        first &= !network;
    }
    while (more) {
        more = false;
        for (unsigned int i = 0; i < count; i++) {
            size_t a = ends[2 * i].part - c->part;
            size_t b = ends[2 * i + 1].part - c->part;

            if (ends[2 * i].kind <= PORT_PEER && joined[a] != joined[b]) {
                joined[a] = joined[b] = more = true;
            }
        }
    }
    for (unsigned int i = 0; i < c->count; i++) {
        const char *at = c->part[i].ask->at;

        if (!joined[i]) {
            sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_CABLE,
                                at, "no cable joins the %s at %s to the rest "
                                "of the machine", c->part[i].type->name, at);
            return false;
        }
    }
    return true;
}

/*
 * The PROM takes a repeat router's ports p and p + 4 only on the same port of
 * two other routers.
 */
static bool compose_check_repeaters(Compose *c, const ComposePort *ends,
                                    unsigned int cables)
{
    for (unsigned int i = 0; i < c->count; i++) {
        const ComposePort *peer[8] = { NULL };
        const char *at = c->part[i].ask->at;

        if (!g_str_equal(c->part[i].type->name, "repeat-router")) {
            continue;
        }
        for (unsigned int e = 0; e < 2 * cables; e++) {
            if (ends[e].part == &c->part[i]) {
                peer[ends[e].port - 1] = &ends[e ^ 1];
            }
        }
        for (unsigned int p = 0; p < 8; p++) {
            const ComposePort *end = peer[p], *mate = peer[p ^ 4];

            if (end && (!mate || mate->part == end->part ||
                        mate->port != end->port)) {
                sgi_machine_problem(c->problems,
                                    SGI_MACHINE_PROBLEM_CODE_CABLE, at,
                                    "ports %u and %u of the repeat-router at "
                                    "%s go to the same port of two "
                                    "routers", (p & 3) + 1, (p & 3) + 5,
                                    at);
                return false;
            }
        }
    }
    return true;
}

static bool compose_link_parts(Compose *c, const char *machine,
                               const SGICableList *cables,
                               const char *processor)
{
    g_autofree ComposePort *ends = g_new0(ComposePort,
                                          2 * QAPI_LIST_LENGTH(cables) + 1);
    g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);
    const SGIModelTopology *first = NULL;
    unsigned int count = 0, crossbar = 0;
    bool ok = true;

    for (unsigned int i = 0; i < c->count; i++) {
        c->part[i].crossbar = crossbar;
        c->part[i].record = compose_record(c, &c->part[i], processor);
        if (!c->part[i].record) {
            return false;
        }
        crossbar += QAPI_LIST_LENGTH(c->part[i].record->crossbars);
        if (!first && c->part[i].type->nodes) {
            first = c->part[i].record;
        }
    }
    c->host = g_new(int, MAX(crossbar, 1));
    for (unsigned int i = 0; i < c->count; i++) {
        size_t own = QAPI_LIST_LENGTH(c->part[i].record->crossbars);

        /* A chassis's own node board drives the crossbars inside it. */
        for (unsigned int x = 0; x < own; x++) {
            c->host[c->part[i].crossbar + x] =
                c->part[i].type->letter ? -1 : c->part[i].node;
        }
    }
    for (const SGICableList *e = cables; e; e = e->next, count++) {
        ComposePort *end = &ends[2 * count];

        if (!compose_check_cable(c, e->value, used, end)) {
            ok = false;
        } else if (end[0].kind == PORT_XIO) {
            c->host[end[1].part->crossbar + end[1].index] =
                end[0].part->node + end[0].index;
        }
    }
    for (unsigned int i = 0; ok && i < c->count; i++) {
        size_t own = QAPI_LIST_LENGTH(c->part[i].record->crossbars);

        for (unsigned int x = 0; x < own; x++) {
            if (c->host[c->part[i].crossbar + x] < 0) {
                sgi_machine_problem(c->problems,
                                    SGI_MACHINE_PROBLEM_CODE_CABLE,
                                    c->part[i].ask->at, "no cable joins the "
                                    "%s at %s to a node board",
                                    c->part[i].type->name, c->part[i].ask->at);
                ok = false;
            }
        }
    }
    for (unsigned int i = 0; ok && i < c->count; i++) {
        for (const strList *p = c->part[i].type->ports; p; p = p->next) {
            g_autofree char *port = g_strdup_printf("%s/%s",
                                                    c->part[i].ask->at,
                                                    p->value);

            if (g_str_has_prefix(p->value, "pipe") &&
                !g_hash_table_contains(used, port)) {
                sgi_machine_problem(c->problems,
                                    SGI_MACHINE_PROBLEM_CODE_CABLE, port,
                                    "no cable joins %s to an I-brick or "
                                    "N-brick", port);
                ok = false;
            }
        }
    }
    if (!ok) {
        return false;
    }
    if (!compose_check_joined(c, ends, count) ||
        !compose_check_repeaters(c, ends, count)) {
        return false;
    }
    c->record = compose_start(machine, first);
    for (unsigned int i = 0; i < c->count; i++) {
        compose_add_part(c, &c->part[i], c->part[i].record,
                         c->nodes <= COMPOSE_SMALL_NODES);
    }
    for (unsigned int i = 0; i < count; i++) {
        if (ends[2 * i].kind <= PORT_PEER) {
            compose_network_cable(c, &ends[2 * i]);
        } else {
            compose_xio_cable(c, &ends[2 * i]);
        }
    }
    return true;
}

/* What depends on the machine as a whole, once every part is in. */
static void compose_finish(Compose *c)
{
    SGIModelTopology *t = c->record;

    t->has_io_peers = t->io_peers;
    t->has_io_assemblies = t->io_assemblies;
    t->has_l1_peer_links = t->l1_peer_links;
    t->has_pci_host_bridges = t->pci_host_bridges;
    t->has_xio_cables = t->xio_cables;
    if (t->io_assemblies) {
        compose_l1_management(c);
    }
    for (SGIModelControllerList *e = t->controllers; t->routers && e;
         e = e->next) {
        /* A C-brick's L1 names its node board only to run as firmware. */
        if (e->value->l1 && e->value->l1->has_profile &&
            e->value->l1->profile == SGI_MODEL_L1_PROFILE_CBRICK) {
            g_clear_pointer(&e->value->l1->node_board,
                            qapi_free_SGIModelIp53NodeBoard);
        }
    }
    compose_population(c);
}

static bool compose_validate(Compose *c)
{
    Error *err = NULL;

    if (!sgi_model_validate(c->record, &err)) {
        sgi_machine_problem(c->problems, SGI_MACHINE_PROBLEM_CODE_MODULE,
                            c->part[0].ask->at, "%s", error_get_pretty(err));
        error_free(err);
        return false;
    }
    return true;
}

SGIModelTopology *sgi_compose(const char *machine, const char *processor,
                              const SGIModuleList *modules,
                              bool standard, SGICableList **cables,
                              SGIMachineProblemList **problems)
{
    Compose c = { .problems = problems };
    bool ok = compose_parts(&c, machine, modules);

    if (ok && standard) {
        *cables = compose_cables(&c);
        ok = !*problems;
    }
    ok = ok && compose_link_parts(&c, machine, *cables, processor);
    if (ok) {
        compose_finish(&c);
        ok = compose_validate(&c);
    }
    for (unsigned int i = 0; i < c.count; i++) {
        g_free(c.part[i].name);
    }
    g_free(c.part);
    g_free(c.own);
    g_free(c.host);
    if (!ok) {
        qapi_free_SGIModelTopology(c.record);
        return NULL;
    }
    return c.record;
}
