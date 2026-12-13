/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Pure topology validation unit tests for sn-model-runtime.c: exercise the
 * structural, cable, router-port, L1, board-kind, memory-population, and
 * PIC/IO9 preflight rules in-process instead of spawning QEMU per refusal.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/util.h"
#include "hw/mips/sgi/sgi-machines.h"

static GPtrArray *test_allocs;

static void *test_remember(void *p)
{
    if (!test_allocs) {
        test_allocs = g_ptr_array_new();
    }
    g_ptr_array_add(test_allocs, p);
    return p;
}

#define test_new0(type) ((type *)test_remember(g_new0(type, 1)))
#define test_dup(type, src) \
    ((type *)test_remember(g_memdup2((src), sizeof(type))))

static uint32List *make_uint32_list(const unsigned int *items, size_t count)
{
    uint32List *head = NULL;
    uint32List **tail = &head;

    for (size_t i = 0; i < count; i++) {
        uint32List *entry = test_new0(uint32List);

        entry->value = items[i];
        *tail = entry;
        tail = &entry->next;
    }
    return head;
}

static uint8List *make_uint8_list(const uint8_t *items, size_t count)
{
    uint8List *head = NULL;
    uint8List **tail = &head;

    for (size_t i = 0; i < count; i++) {
        uint8List *entry = test_new0(uint8List);

        entry->value = items[i];
        *tail = entry;
        tail = &entry->next;
    }
    return head;
}

static uint64List *make_uint64_list(const uint64_t *items, size_t count)
{
    uint64List *head = NULL;
    uint64List **tail = &head;

    for (size_t i = 0; i < count; i++) {
        uint64List *entry = test_new0(uint64List);

        entry->value = items[i];
        *tail = entry;
        tail = &entry->next;
    }
    return head;
}

#define DEFINE_MAKE_LIST(fn, ListType, ElemType) \
static ListType *fn(ElemType *items, size_t count) \
{ \
    ListType *head = NULL; \
    ListType **tail = &head; \
    for (size_t i = 0; i < count; i++) { \
        ListType *entry = test_new0(ListType); \
        entry->value = &items[i]; \
        *tail = entry; \
        tail = &entry->next; \
    } \
    return head; \
}

DEFINE_MAKE_LIST(make_cpu_slot_list, SGIModelCpuSlotList, SGIModelCpuSlot)
DEFINE_MAKE_LIST(make_node_list, SGIModelNodeList, SGIModelNode)
DEFINE_MAKE_LIST(make_module_list, SGIModelModuleList, SGIModelModule)
DEFINE_MAKE_LIST(make_controller_list, SGIModelControllerList,
                 SGIModelController)
DEFINE_MAKE_LIST(make_crossbar_list, SGIModelCrossbarList, SGIModelCrossbar)
DEFINE_MAKE_LIST(make_router_list, SGIModelRouterList, SGIModelRouter)
DEFINE_MAKE_LIST(make_cable_list, SGIModelCableList, SGIModelCable)
DEFINE_MAKE_LIST(make_link_end_list, SGIModelLinkEndList, SGIModelLinkEnd)
DEFINE_MAKE_LIST(make_xio_attachment_list, SGIModelXioAttachmentList,
                 SGIModelXioAttachment)
DEFINE_MAKE_LIST(make_io_board_list, SGIModelIoBoardList, SGIModelIoBoard)
DEFINE_MAKE_LIST(make_pci_host_bridge_list, SGIModelPciHostBridgeList,
                 SGIModelPciHostBridge)

/* Fresh population row each call so population_view's pointer cache misses. */
static SGIModelNodePopulationList *make_whole_population(
    const SGIModelTopology *t, const unsigned int *cpus, size_t cpu_count)
{
    SGIModelNodePopulationList *pop_entry =
        test_new0(SGIModelNodePopulationList);
    SGIModelNodePopulation *row = test_new0(SGIModelNodePopulation);
    SGIModelCpuPopulationList *cpu_entry = test_new0(SGIModelCpuPopulationList);
    SGIModelCpuPopulation *cpu = test_new0(SGIModelCpuPopulation);
    uint32List **tail;

    tail = &row->nodes;
    for (unsigned int i = 0; i < QAPI_LIST_LENGTH(t->nodes); i++) {
        QAPI_LIST_APPEND(tail, i);
        test_remember(*tail);
    }
    tail = &row->routers;
    for (unsigned int i = 0; i < QAPI_LIST_LENGTH(t->routers); i++) {
        QAPI_LIST_APPEND(tail, i);
        test_remember(*tail);
    }
    tail = &row->cables;
    for (unsigned int i = 0; i < QAPI_LIST_LENGTH(t->cables); i++) {
        QAPI_LIST_APPEND(tail, i);
        test_remember(*tail);
    }
    cpu->cpus_per_node = make_uint32_list(cpus, cpu_count);
    cpu_entry->value = cpu;
    row->supported_cpu_populations = cpu_entry;
    row->grade = SGI_MODEL_EVIDENCE_GRADE_ESTABLISHED;
    pop_entry->value = row;
    return pop_entry;
}

static bool run_preflight(const SGIModelTopology *chassis, unsigned int nodes,
                          bool allow_ip53_fixture, bool allow_ip53_runtime,
                          bool second_pic, Error **errp)
{
    const SGIModelTopology *view;

    if (!sgi_model_check_runtime_endpoints(chassis, errp) ||
        !sgi_model_refuse_unbuilt_records(chassis, errp) ||
        !sgi_model_validate_module_controllers(chassis, errp) ||
        !sgi_model_validate_xio_cables(chassis, errp) ||
        !sgi_model_validate_router_ports(chassis, errp)) {
        return false;
    }
    view = sgi_model_resolve_population(chassis, nodes, errp);
    if (!view ||
        !sgi_model_preflight_io_descriptors(view, allow_ip53_fixture,
                                            allow_ip53_runtime,
                                            second_pic, errp) ||
        !sgi_model_validate_board_kinds(
            view, allow_ip53_fixture || allow_ip53_runtime,
            allow_ip53_runtime, errp)) {
        return false;
    }
    return true;
}

static void assert_preflight_refuses(const SGIModelTopology *chassis,
                                     unsigned int nodes,
                                     bool allow_ip53_fixture,
                                     bool allow_ip53_runtime,
                                     bool second_pic,
                                     const char *expected_substr)
{
    Error *err = NULL;
    bool ok = run_preflight(chassis, nodes, allow_ip53_fixture,
                            allow_ip53_runtime, second_pic, &err);

    g_assert_false(ok);
    g_assert_nonnull(err);
    if (!strstr(error_get_pretty(err), expected_substr)) {
        g_error("expected '%s' in '%s'", expected_substr,
                error_get_pretty(err));
    }
    error_free(err);
}

typedef struct BedrockContext {
    SGIModelTopology *t;
    SGIModelNode *nodes;
    SGIModelModule *modules;
    SGIModelController *controllers;
    SGIModelCrossbar *crossbars;
    SGIModelXioAttachment *xio;
    SGIModelIoBoard *boards;
    SGIModelXioCable *xio_cables;
    SGIModelXioEnd (*xio_ends)[2];
    size_t xio_cable_count;
} BedrockContext;

static SGIModelProcessor r14000_proc = {
    .id = (char *)"test-r14000",
    .clock_hz = 500000000,
    .kind = (char *)"R14000",
    .cache_clock_hz = 250000000,
    .cache_mib = 2,
    .has_mode_bits = true,
    .prid = 0x0f24,
};

static SGIModelFlash bedrock_flash = {
    .kind = SGI_MODEL_FLASH_KIND_AM29F080,
    .size = 0x100000,
};

static SGIModelAsicIdentity bedrock_id = {
    .has_widget_revision = true,
    .widget_revision = 2,
    .has_clock_hz = true,
    .clock_hz = 200000000,
};

static SGIModelBedrockConfig bedrock_cfg = {
    .has_board_id_word = true,
    .board_id_word = 0x8001,
    .installed_bank_mask = 0x0c,
};

static SGIModelL1Revision bedrock_l1_rev = {
    .major = 1, .minor = 18, .patch = 5,
};

static SGIModelL1Config cbrick_l1 = {
    .has_reported_type = true,
    .reported_type = 0x43,
    .revision = &bedrock_l1_rev,
};

static SGIModelXioEnd node_end(unsigned int node)
{
    return (SGIModelXioEnd) {
        .kind = SGI_MODEL_XIO_END_KIND_NODE, .index = node,
    };
}

static SGIModelXioEnd crossbar_end(unsigned int crossbar, uint8_t port)
{
    return (SGIModelXioEnd) {
        .kind = SGI_MODEL_XIO_END_KIND_CROSSBAR, .index = crossbar,
        .has_port = true, .port = port,
    };
}

static SGIModelXioEnd board_end(unsigned int board)
{
    return (SGIModelXioEnd) {
        .kind = SGI_MODEL_XIO_END_KIND_IO_BOARD, .index = board,
    };
}

static void add_xio_cable(BedrockContext *ctx, const char *name,
                          SGIModelXioEnd a, SGIModelXioEnd b)
{
    size_t i = ctx->xio_cable_count++;
    SGIModelXioEndList *ends;
    SGIModelXioCableList *entry;
    SGIModelXioCableList **tail = &ctx->t->xio_cables;

    g_assert(i < 8);
    ctx->xio_ends[i][0] = a;
    ctx->xio_ends[i][1] = b;
    ends = test_new0(SGIModelXioEndList);
    ends->value = &ctx->xio_ends[i][0];
    ends->next = test_new0(SGIModelXioEndList);
    ends->next->value = &ctx->xio_ends[i][1];
    ctx->xio_cables[i] = (SGIModelXioCable) {
        .name = (char *)name, .ends = ends,
    };
    entry = test_new0(SGIModelXioCableList);
    entry->value = &ctx->xio_cables[i];
    while (*tail) {
        tail = &(*tail)->next;
    }
    *tail = entry;
    ctx->t->has_xio_cables = true;
}

static void publish_bedrock(BedrockContext *ctx, size_t modules,
                            size_t crossbars, size_t xio, size_t boards)
{
    ctx->t->modules = make_module_list(ctx->modules, modules);
    ctx->t->crossbars = crossbars ?
        make_crossbar_list(ctx->crossbars, crossbars) : NULL;
    ctx->t->xio_attachments = xio ? make_xio_attachment_list(ctx->xio, xio) : NULL;
    ctx->t->io_boards = boards ? make_io_board_list(ctx->boards, boards) : NULL;
}

static void init_two_bedrock_base(BedrockContext *ctx)
{
    static const uint64_t bank_mib[8] = { 64 };
    static SGIModelCpuSlot slots[] = {
        { .interface = 0, .slot = 0, .assembly = &r14000_proc },
    };
    static const unsigned int cpus[] = { 1, 1 };

    memset(ctx, 0, sizeof(*ctx));
    ctx->t = test_new0(SGIModelTopology);
    ctx->t->name = (char *)"sn-builder-bedrock-test";
    ctx->t->generation = SGI_MODEL_GENERATION_SN1;
    ctx->t->junk_uart = -1;
    ctx->nodes = (SGIModelNode *)test_remember(g_new0(SGIModelNode, 4));
    ctx->modules = (SGIModelModule *)test_remember(g_new0(SGIModelModule, 8));
    ctx->controllers = (SGIModelController *)test_remember(
        g_new0(SGIModelController, 6));
    ctx->crossbars = (SGIModelCrossbar *)test_remember(
        g_new0(SGIModelCrossbar, 4));
    ctx->xio = (SGIModelXioAttachment *)test_remember(
        g_new0(SGIModelXioAttachment, 8));
    ctx->boards = (SGIModelIoBoard *)test_remember(g_new0(SGIModelIoBoard, 4));
    ctx->xio_cables = (SGIModelXioCable *)test_remember(
        g_new0(SGIModelXioCable, 8));
    ctx->xio_ends = test_remember(g_malloc0(sizeof(SGIModelXioEnd[8][2])));

    for (unsigned int i = 0; i < 2; i++) {
        ctx->nodes[i] = (SGIModelNode) {
            .id = (char *)(i ? "n1" : "n0"),
            .module_index = i,
            .slot = i,
            .asic_kind = SGI_MODEL_ASIC_KIND_BEDROCK,
            .flash = &bedrock_flash,
            .identity = &bedrock_id,
            .bedrock = &bedrock_cfg,
            .cpu_slots = make_cpu_slot_list(slots, 1),
            .bank_mib = make_uint64_list(bank_mib, 8),
        };
        ctx->controllers[i] = (SGIModelController) {
            .id = (char *)(i ? "l1-n1" : "l1-n0"),
            .module_index = i,
            .kind = SGI_MODEL_CONTROLLER_KIND_L1,
            .l1 = &cbrick_l1,
        };
        ctx->modules[i] = (SGIModelModule) {
            .id = (char *)(i ? "module-n1" : "module-n0"),
            .controller_index = i,
            .nodes = make_uint32_list((unsigned int[]){ i }, 1),
        };
    }
    ctx->t->nodes = make_node_list(ctx->nodes, 2);
    ctx->t->controllers = make_controller_list(ctx->controllers, 2);
    publish_bedrock(ctx, 2, 0, 0, 0);
    ctx->t->node_populations = make_whole_population(ctx->t, cpus, 2);
}

static void init_cbrick_nodes(BedrockContext *ctx, unsigned int count)
{
    static const char *const node_ids[] = { "c0", "c1", "c2", "c3" };
    static const char *const mod_ids[] = {
        "cbrick-c0", "cbrick-c1", "cbrick-c2", "cbrick-c3",
    };
    static const char *const l1_ids[] = { "l1-c0", "l1-c1", "l1-c2", "l1-c3" };
    static const unsigned int cpus[] = { 1, 1, 1, 1 };
    SGIModelLinkEnd *ends = test_remember(g_new0(SGIModelLinkEnd, 4));
    SGIModelCable *cables = test_remember(g_new0(SGIModelCable, 2));

    init_two_bedrock_base(ctx);
    for (unsigned int i = 0; i < count; i++) {
        ctx->nodes[i] = ctx->nodes[MIN(i, 1)];
        ctx->nodes[i].id = (char *)node_ids[i];
        ctx->nodes[i].module_index = i;
        ctx->nodes[i].slot = i;
        ctx->nodes[i].has_board_kind = true;
        ctx->nodes[i].board_kind = SGI_MODEL_BOARD_KIND_IP35;
        ctx->controllers[i] = (SGIModelController) {
            .id = (char *)l1_ids[i], .module_index = i,
            .kind = SGI_MODEL_CONTROLLER_KIND_L1, .l1 = &cbrick_l1,
        };
        ctx->modules[i] = (SGIModelModule) {
            .id = (char *)mod_ids[i], .controller_index = i,
            .nodes = make_uint32_list((unsigned int[]){ i }, 1),
        };
    }
    for (unsigned int i = 0; i < count / 2; i++) {
        ends[2 * i] = (SGIModelLinkEnd) {
            .kind = SGI_MODEL_LINK_END_KIND_NODE, .index = 2 * i,
        };
        ends[2 * i + 1] = (SGIModelLinkEnd) {
            .kind = SGI_MODEL_LINK_END_KIND_NODE, .index = 2 * i + 1,
        };
        cables[i] = (SGIModelCable) {
            .name = (char *)(i ? "c2-c3-numalink" : "c0-c1-numalink"),
            .kind = SGI_MODEL_CABLE_KIND_CABLE,
            .ends = make_link_end_list(&ends[2 * i], 2),
        };
    }
    ctx->t->nodes = make_node_list(ctx->nodes, count);
    ctx->t->controllers = make_controller_list(ctx->controllers, count);
    ctx->t->cables = make_cable_list(cables, count / 2);
    publish_bedrock(ctx, count, 0, 0, 0);
    ctx->t->node_populations = make_whole_population(ctx->t, cpus, count);
}

static void init_cbrick(BedrockContext *ctx)
{
    init_cbrick_nodes(ctx, 2);
    ctx->modules[2] = (SGIModelModule) {
        .id = (char *)"ibrick", .controller_index = -1,
        .has_controller = true, .controller = SGI_MODEL_MODULE_CONTROLLER_ABSENT,
    };
    ctx->crossbars[0] = (SGIModelCrossbar) {
        .id = (char *)"ibrick-xbridge", .module_index = 2,
        .kind = SGI_MODEL_CROSSBAR_KIND_XBRIDGE, .widget_revision = 2,
    };
    ctx->xio[0] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = 14, .node_index = 0,
    };
    ctx->xio[1] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = 15, .node_index = 0,
    };
    publish_bedrock(ctx, 3, 1, 2, 0);
    add_xio_cable(ctx, "c0-to-ibrick", node_end(0), crossbar_end(0, 0xa));
}

static void fit_cbrick_board(BedrockContext *ctx, uint8_t port)
{
    ctx->xio[0] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = port, .node_index = 0,
    };
    ctx->boards[0] = (SGIModelIoBoard) {
        .id = (char *)(port == 8 ? "xbrick-board" : "port-b-board"),
        .module_index = port == 8 ? 2 : 3,
        .populated = true,
        .preset = SGI_MODEL_IO_BOARD_PRESET_PCI_CARRIER,
        .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
        .has_attachment = true, .attachment = 0,
        .has_serial = true, .serial = 0x5c0000000001ULL,
    };
    if (port == 8) {
        ctx->modules[2].id = (char *)"xbrick";
        ctx->crossbars[0].id = (char *)"xbrick-xbridge";
        publish_bedrock(ctx, 3, 1, 1, 1);
    } else {
        ctx->modules[3] = (SGIModelModule) {
            .id = (char *)"board-brick", .controller_index = -1,
            .has_controller = true,
            .controller = SGI_MODEL_MODULE_CONTROLLER_ABSENT,
        };
        publish_bedrock(ctx, 4, 1, 3, 1);
    }
    add_xio_cable(ctx, "crossbar-to-board",
                  crossbar_end(0, port), board_end(0));
}

static void init_rbrick(BedrockContext *ctx, unsigned int port1)
{
    static const uint8_t node_ports[] = { 2, 3, 4, 5 };
    static const unsigned int cpus[] = { 1, 1 };
    SGIModelRouter *router = test_new0(SGIModelRouter);
    SGIModelLinkEnd (*ends)[2] = test_remember(g_malloc0(sizeof(SGIModelLinkEnd[2][2])));
    SGIModelCable *cables = test_remember(g_new0(SGIModelCable, 2));

    init_cbrick_nodes(ctx, 2);
    *router = (SGIModelRouter) {
        .id = (char *)"rbrick-router", .module_index = 2, .part = 0x3017,
        .revision = 1, .serial = 0x5200000001ULL,
        .node_ports = make_uint8_list(node_ports, 4),
    };
    ctx->controllers[2] = (SGIModelController) {
        .id = (char *)"l1-rbrick", .module_index = 2,
        .kind = SGI_MODEL_CONTROLLER_KIND_L1,
    };
    ctx->modules[2] = (SGIModelModule) {
        .id = (char *)"rbrick", .controller_index = 2,
    };
    for (unsigned int i = 0; i < 2; i++) {
        ends[i][0] = (SGIModelLinkEnd) {
            .kind = SGI_MODEL_LINK_END_KIND_NODE, .index = i,
        };
        ends[i][1] = (SGIModelLinkEnd) {
            .kind = SGI_MODEL_LINK_END_KIND_ROUTER, .index = 0,
            .port = i ? port1 : 2,
        };
        cables[i] = (SGIModelCable) {
            .name = (char *)(i ? "c1-to-router" : "c0-to-router"),
            .kind = SGI_MODEL_CABLE_KIND_CABLE,
            .ends = make_link_end_list(ends[i], 2),
        };
    }
    ctx->t->controllers = make_controller_list(ctx->controllers, 3);
    ctx->t->routers = make_router_list(router, 1);
    ctx->t->cables = make_cable_list(cables, 2);
    publish_bedrock(ctx, 3, 0, 0, 0);
    ctx->t->node_populations = make_whole_population(ctx->t, cpus, 2);
}

static void init_memory_node(BedrockContext *ctx)
{
    static const uint64_t bank_mib[8] = { 0, 0, 32, 32 };
    static SGIModelCpuSlot empty_slot = { .interface = 0, .slot = 0 };
    static const unsigned int cpus[] = { 1, 0 };

    init_cbrick_nodes(ctx, 2);
    for (unsigned int i = 0; i < 2; i++) {
        ctx->nodes[i].bank_mib = make_uint64_list(bank_mib, 8);
    }
    ctx->nodes[1].has_role = true;
    ctx->nodes[1].role = SGI_MODEL_NODE_ROLE_MEMORY;
    ctx->nodes[1].cpu_slots = make_cpu_slot_list(&empty_slot, 1);
    ctx->t->node_populations = make_whole_population(ctx->t, cpus, 2);
}

static void init_pic_enclosure(BedrockContext *ctx, const char *fault)
{
    uint8_t lower_port = g_str_equal(fault, "outer-on-port-8") ? 8 : 0xc;

    init_cbrick_nodes(ctx, 2);
    ctx->t->cables = NULL;
    ctx->modules[2] = (SGIModelModule) {
        .id = (char *)"pxbrick", .controller_index = -1,
        .has_controller = true, .controller = SGI_MODEL_MODULE_CONTROLLER_ABSENT,
    };
    ctx->crossbars[0] = (SGIModelCrossbar) {
        .id = (char *)"enclosure-pic", .module_index = 2,
        .kind = SGI_MODEL_CROSSBAR_KIND_PIC, .widget_revision = 5,
    };
    ctx->xio[0] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = 15, .node_index = 1,
    };
    ctx->xio[1] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = lower_port, .node_index = 1,
    };
    ctx->xio[2] = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = 0xd, .node_index = 1,
    };
    for (unsigned int i = 0; i < 2; i++) {
        ctx->boards[i] = (SGIModelIoBoard) {
            .id = (char *)(i ? "pxbrick-pic-upper" : "pxbrick-pic-lower"),
            .module_index = 2, .populated = true,
            .preset = SGI_MODEL_IO_BOARD_PRESET_PIC,
            .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
            .has_attachment = true, .attachment = 1 + i,
        };
    }
    publish_bedrock(ctx, 3, 1, 3, 2);
    add_xio_cable(ctx, "c1-to-enclosure", node_end(1), crossbar_end(0, 0xa));
    add_xio_cable(ctx, "middle-to-lower",
                  crossbar_end(0, lower_port), board_end(0));
    add_xio_cable(ctx, "middle-to-upper", crossbar_end(0, 0xd), board_end(1));
    if (g_str_equal(fault, "second-host")) {
        add_xio_cable(ctx, "c0-to-enclosure", node_end(0), crossbar_end(0, 0xb));
    } else if (g_str_equal(fault, "origin350-host")) {
        ctx->nodes[1].board_kind = SGI_MODEL_BOARD_KIND_IP53;
    }
}

static void init_sn0_console(SGIModelTopology **out_t,
                             SGIModelNode **out_nodes,
                             SGIModelModule **out_modules,
                             SGIModelIoBoard **out_boards,
                             SGIModelXioAttachment **out_xio,
                             SGIModelPciHostBridge **out_hosts)
{
    static SGIModelProcessor r10k = {
        .id = (char *)"r10000-180mhz-1mb", .kind = (char *)"R10000",
        .clock_hz = 180000000, .cache_clock_hz = 180000000,
        .cache_mib = 1, .prid = 0x0926, .fpu_prid = 0x0900,
    };
    static SGIModelFlash hub_flash = {
        .kind = SGI_MODEL_FLASH_KIND_AM29F080, .size = 0x100000,
    };
    static SGIModelAsicIdentity hub_id = {
        .has_ni_revision = true, .has_widget_revision = true,
    };
    static const uint64_t bank[8] = { 64 };
    static const unsigned int cpus[] = { 2, 2 };
    SGIModelTopology *t = test_new0(SGIModelTopology);
    SGIModelNode *nodes = test_remember(g_new0(SGIModelNode, 2));
    SGIModelModule *modules = test_remember(g_new0(SGIModelModule, 2));
    SGIModelIoBoard *boards = test_remember(g_new0(SGIModelIoBoard, 4));
    SGIModelXioAttachment *xio = test_remember(g_new0(SGIModelXioAttachment, 3));
    SGIModelPciHostBridge *hosts = test_remember(
        g_new0(SGIModelPciHostBridge, 2));
    SGIModelCpuSlot *slot = test_new0(SGIModelCpuSlot);

    *slot = (SGIModelCpuSlot) { .interface = 0, .slot = 0, .assembly = &r10k };
    t->name = (char *)"sn-builder-console-test";
    t->generation = SGI_MODEL_GENERATION_SN0;
    t->console = 1;
    t->junk_uart = -1;
    for (unsigned int i = 0; i < 2; i++) {
        nodes[i] = (SGIModelNode) {
            .id = (char *)(i ? "node1-hub" : "node0-hub"),
            .module_index = i, .slot = i,
            .asic_kind = SGI_MODEL_ASIC_KIND_HUB,
            .flash = &hub_flash, .identity = &hub_id,
            .cpu_slots = make_cpu_slot_list(slot, 1),
            .bank_mib = make_uint64_list(bank, 8),
        };
        modules[i] = (SGIModelModule) {
            .id = (char *)(i ? "node1-cpu-module" : "node0-cpu-module"),
            .controller_index = -1,
            .nodes = make_uint32_list((unsigned int[]){ i }, 1),
        };
        xio[i] = (SGIModelXioAttachment) {
            .crossbar_index = -1, .widget = 8, .node_index = i,
        };
        boards[i] = (SGIModelIoBoard) {
            .id = (char *)(i ? "node1-io" : "node0-io"),
            .module_index = i, .populated = true,
            .preset = SGI_MODEL_IO_BOARD_PRESET_IP29_IO,
            .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
            .has_attachment = true, .attachment = i,
            .has_ioc3_serial = true, .ioc3_serial = 0x100 + i,
        };
    }
    xio[2] = (SGIModelXioAttachment) {
        .crossbar_index = -1, .widget = 9, .node_index = 0,
    };
    hosts[0] = (SGIModelPciHostBridge) {
        .id = (char *)"fixture-pic", .kind = SGI_MODEL_PCI_HOST_KIND_PIC,
        .xio_attachment_index = 2,
    };
    hosts[1] = (SGIModelPciHostBridge) {
        .id = (char *)"fixture-pic-second", .kind = SGI_MODEL_PCI_HOST_KIND_PIC,
        .xio_attachment_index = 2,
    };
    boards[2] = (SGIModelIoBoard) {
        .id = (char *)"fixture-io9", .module_index = 0, .populated = false,
        .preset = SGI_MODEL_IO_BOARD_PRESET_IO9,
        .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
        .has_pci_host_index = true, .pci_host_index = 0,
        .has_pci_head = true, .pci_head = 0,
    };
    boards[3] = boards[2];
    boards[3].id = (char *)"fixture-io9-second";
    t->nodes = make_node_list(nodes, 2);
    t->modules = make_module_list(modules, 2);
    t->xio_attachments = make_xio_attachment_list(xio, 2);
    t->io_boards = make_io_board_list(boards, 2);
    t->node_populations = make_whole_population(t, cpus, 2);

    if (out_t) {
        *out_t = t;
    }
    if (out_nodes) {
        *out_nodes = nodes;
    }
    if (out_modules) {
        *out_modules = modules;
    }
    if (out_boards) {
        *out_boards = boards;
    }
    if (out_xio) {
        *out_xio = xio;
    }
    if (out_hosts) {
        *out_hosts = hosts;
    }
}

static void test_cbrick_pure_refusals(void)
{
    BedrockContext ctx;

    init_cbrick(&ctx);
    ctx.xio_ends[0][1].index = 7;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'c0-to-ibrick' names an end out of range");

    init_cbrick(&ctx);
    add_xio_cable(&ctx, "c0-again", node_end(0), crossbar_end(0, 0xb));
    assert_preflight_refuses(ctx.t, 0, true, false, false,
                             "node 'c0' carries more than one XIO cable");

    init_cbrick(&ctx);
    add_xio_cable(&ctx, "c1-on-port-a", node_end(1), crossbar_end(0, 0xa));
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "crossbar 'ibrick-xbridge' port 0xa carries more than one XIO cable");

    init_cbrick(&ctx);
    add_xio_cable(&ctx, "c1-on-port-b", node_end(1), crossbar_end(0, 0xb));
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XBridge 'ibrick-xbridge' takes one host node; node 'c1' on port 0xb "
        "would be a second");

    init_cbrick(&ctx);
    ctx.xio_ends[0][1].port = 8;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'c0-to-ibrick' meets crossbar 'ibrick-xbridge' at port "
        "0x8; a node's cable meets port A or B");

    init_cbrick(&ctx);
    ctx.xio_ends[0][1] = node_end(1);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'c0-to-ibrick' joins node 'c0' to node 'c1'; a node's "
        "cable meets an XBridge port A or B");

    init_cbrick(&ctx);
    ctx.t->has_xio_cables = false;
    ctx.t->xio_cables = NULL;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "crossbar 'ibrick-xbridge' has XIO attachments and no XIO cable from "
        "a node");

    init_cbrick(&ctx);
    ctx.xio[1].node_index = 1;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO attachment on crossbar 'ibrick-xbridge' names node 'c1', which "
        "no XIO cable joins to it");

    /* P-brick port reuse inside Figure 2-24 links. */
    init_cbrick(&ctx);
    ctx.modules[2].id = (char *)"pbrick";
    for (unsigned int i = 0; i < 3; i++) {
        ctx.crossbars[i] = (SGIModelCrossbar) {
            .id = (char *)(i == 0 ? "pbrick-u0" :
                           i == 1 ? "pbrick-u1" : "pbrick-u2"),
            .module_index = 2, .kind = SGI_MODEL_CROSSBAR_KIND_XBRIDGE,
            .widget_revision = 2,
        };
    }
    publish_bedrock(&ctx, 3, 3, 0, 0);
    add_xio_cable(&ctx, "u0-d-to-u2-d", crossbar_end(0, 0xd),
                  crossbar_end(2, 0xd));
    add_xio_cable(&ctx, "u0-c-to-u2-8", crossbar_end(0, 0xc),
                  crossbar_end(2, 8));
    add_xio_cable(&ctx, "u0-9-to-u1-8", crossbar_end(0, 9),
                  crossbar_end(1, 8));
    add_xio_cable(&ctx, "u0-8-to-u1-d", crossbar_end(0, 8),
                  crossbar_end(1, 8));
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "crossbar 'pbrick-u1' port 0x8 carries more than one XIO cable");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 8);
    add_xio_cable(&ctx, "crossbar-to-board-again", crossbar_end(0, 9),
                  board_end(0));
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "I/O board 'xbrick-board' carries more than one XIO cable");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 8);
    ctx.xio[0].widget = 9;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'crossbar-to-board' meets I/O board 'xbrick-board' at "
        "crossbar 'xbrick-xbridge' port 0x8, but the board's XIO attachment "
        "is not there");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 8);
    ctx.xio_ends[1][0].port = 0xe;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'crossbar-to-board' meets crossbar 'xbrick-xbridge' at "
        "port 0xe; a board's cable meets a link port, 0x8 to 0xd");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 8);
    ctx.t->xio_cables->next = NULL;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "I/O board 'xbrick-board' sits at crossbar 'xbrick-xbridge' port 0x8, "
        "which no XIO cable reaches");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 8);
    ctx.boards[0].preset = SGI_MODEL_IO_BOARD_PRESET_MGRAS;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "I/O board 'xbrick-board' is cabled to crossbar 'xbrick-xbridge'; "
        "preset 'mgras' is not built on an enclosure crossbar yet");

    for (unsigned int port = 1; port <= 8; port++) {
        g_autofree char *msg = NULL;

        if (port >= 2 && port <= 5) {
            continue;
        }
        init_rbrick(&ctx, port);
        msg = g_strdup_printf(
            "node 'c1' is cabled to router 'rbrick-router' port %u; it takes "
            "a node only on ports 2, 3, 4, 5", port);
        assert_preflight_refuses(ctx.t, 0, true, false, false, msg);
    }

    init_memory_node(&ctx);
    ctx.t->console = 1;
    assert_preflight_refuses(ctx.t, 0, true, false, false,
                             "memory node 'c1' cannot be the console node");

    init_memory_node(&ctx);
    ctx.nodes[1].cpu_slots = ctx.nodes[0].cpu_slots;
    assert_preflight_refuses(ctx.t, 0, true, false, false,
                             "memory node 'c1' has a fitted processor");

    init_memory_node(&ctx);
    ctx.nodes[1].bank_mib = make_uint64_list((uint64_t[8]){ 0 }, 8);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "memory node 'c1' has no populated memory bank");

    init_cbrick_nodes(&ctx, 2);
    ctx.controllers[0].has_owner = true;
    ctx.controllers[0].owner = SGI_MODEL_CONTROLLER_OWNER_MODULE;
    ctx.t->controllers->next = NULL;
    ctx.nodes[1].module_index = 0;
    ctx.modules[0].nodes = make_uint32_list((unsigned int[]){ 0, 1 }, 2);
    publish_bedrock(&ctx, 1, 0, 0, 0);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "controller 'l1-c0' is owned by module 'cbrick-c0', which lists 2 "
        "nodes; no reviewed L1 attachment for several nodes");

    init_rbrick(&ctx, 3);
    ctx.controllers[2].has_owner = true;
    ctx.controllers[2].owner = SGI_MODEL_CONTROLLER_OWNER_MODULE;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "controller 'l1-rbrick' is owned by module 'rbrick', which lists no "
        "node to link it into");

    init_cbrick(&ctx);
    fit_cbrick_board(&ctx, 0xb);
    ctx.boards[0].preset = SGI_MODEL_IO_BOARD_PRESET_KONA;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "pipe 'port-b-board' on crossbar 'ibrick-xbridge' has no slot label "
        "for a pipe to claim");

    init_cbrick(&ctx);
    ctx.nodes[0].has_board_kind = false;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "node 'c0' has an XBridge on its own board; only an IP35 or Cx-brick "
        "node takes an XIO cable");

    init_cbrick(&ctx);
    ctx.xio[2] = (SGIModelXioAttachment) {
        .crossbar_index = -1, .widget = 15, .node_index = 0,
    };
    ctx.boards[0] = (SGIModelIoBoard) {
        .id = (char *)"io8-n0", .module_index = 0, .populated = true,
        .preset = SGI_MODEL_IO_BOARD_PRESET_IO8,
        .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
        .has_attachment = true, .attachment = 2,
    };
    publish_bedrock(&ctx, 3, 1, 3, 1);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "node 'c0' has an XIO attachment on its own board; an IP35 or "
        "Cx-brick board has no XBridge");

    init_cbrick(&ctx);
    ctx.nodes[0].has_option_intx_map = true;
    ctx.nodes[0].option_intx_map = make_uint8_list(
        (uint8_t[]){ 0, 1, 2, 3, 0, 1, 2, 3 }, 8);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "IP35 node 'c0' selects an option INTx map; an IP35 board has no "
        "option slots");

    init_cbrick(&ctx);
    ctx.boards[0] = (SGIModelIoBoard) {
        .id = (char *)"vbrick", .module_index = 2, .populated = true,
        .preset = SGI_MODEL_IO_BOARD_PRESET_VBRICK,
        .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
        .has_attachment = true, .attachment = 0,
    };
    publish_bedrock(&ctx, 3, 1, 2, 1);
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "the experimental vbrick preset is Origin 300-only, and topology "
        "'sn-builder-bedrock-test' has XIO cables");

    init_cbrick(&ctx);
    ctx.modules[2].has_controller = false;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "module 'ibrick' has controller index -1 and no controller record; "
        "an SN1 module has a controller or is marked absent");

    init_cbrick(&ctx);
    ctx.modules[1].has_controller = true;
    ctx.modules[1].controller = SGI_MODEL_MODULE_CONTROLLER_ABSENT;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "module 'cbrick-c1' has controller: absent but lists a node or I/O "
        "peer");

    init_cbrick(&ctx);
    ctx.modules[2].controller_index = 1;
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "module 'ibrick' has controller: absent but controller index 1");

    init_pic_enclosure(&ctx, "second-host");
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'c0-to-enclosure' meets PIC crossbar 'enclosure-pic' at "
        "port 0xb; only single attachment at port 0xa is built");

    init_pic_enclosure(&ctx, "origin350-host");
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "node 'c1' is an Origin 350 compute module; it cannot be named as an "
        "I/O attachment of PIC crossbar 'enclosure-pic'");

    init_pic_enclosure(&ctx, "outer-on-port-8");
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "XIO cable 'middle-to-lower' meets PIC crossbar 'enclosure-pic' at "
        "port 0x8; its outer PICs are on ports 0xc and 0xd");

    {
        SGIModelTopology *t;
        SGIModelModule *modules;

        init_sn0_console(&t, NULL, &modules, NULL, NULL, NULL);
        modules[1].has_controller = true;
        modules[1].controller = SGI_MODEL_MODULE_CONTROLLER_ABSENT;
        assert_preflight_refuses(
            t, 0, false, false, false,
            "module 'node1-cpu-module' has controller: absent, which only an "
            "SN1 topology builds");
    }
}

static void test_pic_io9_descriptor_refusals(void)
{
    static const struct {
        const char *fault;
        const char *message;
    } cases[] = {
        { "pic-io9", "has unsupported PIC/IO9 descriptors" },
        { "pic-host-only", "has unsupported PIC/IO9 descriptors" },
        { "io9-with-xio-reference", "has inconsistent XIO and PCI references" },
        { "io9-missing-pci-head", "has inconsistent XIO and PCI references" },
        { "io9-no-pci-host", "has inconsistent XIO and PCI references" },
        { "io9-bad-pci-host",
          "gives I/O board 'fixture-io9' a PCI host index out of range" },
        { "io9-bad-pci-head", "has out-of-range PCI head 2" },
        { "io9-duplicate-host-head",
          "assigns PCI host/head pair 0/0 to multiple IO9 boards" },
        { "pic-duplicate-xio",
          "topology 'sn-builder-console-test' assigns XIO attachment 2 to "
          "more than one PCI host" },
        { "pic-xio-out-of-range",
          "topology 'sn-builder-console-test' gives PCI host 'fixture-pic' "
          "an XIO attachment index out of range" },
        { "io9-empty-host-array",
          "topology 'sn-builder-console-test' gives I/O board 'fixture-io9' "
          "a PCI host index out of range" },
        { "legacy-without-attachment",
          "has inconsistent XIO and PCI references" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        SGIModelTopology *t;
        SGIModelIoBoard *boards;
        SGIModelXioAttachment *xio;
        SGIModelPciHostBridge *hosts;
        const char *f = cases[i].fault;

        init_sn0_console(&t, NULL, NULL, &boards, &xio, &hosts);
        if (!g_str_equal(f, "legacy-without-attachment")) {
            size_t host_count = g_str_equal(f, "io9-empty-host-array") ? 0 :
                                g_str_equal(f, "pic-duplicate-xio") ? 2 : 1;
            size_t board_count = g_str_equal(f, "pic-host-only") ||
                                 g_str_equal(f, "pic-duplicate-xio") ||
                                 g_str_equal(f, "pic-xio-out-of-range") ? 2 : 3;

            t->xio_attachments = make_xio_attachment_list(xio, 3);
            t->pci_host_bridges = host_count ?
                make_pci_host_bridge_list(hosts, host_count) : NULL;
            t->has_pci_host_bridges = true;
            t->io_boards = make_io_board_list(boards, board_count);
            if (g_str_equal(f, "io9-with-xio-reference")) {
                boards[2].has_attachment = true;
                boards[2].attachment = 0;
            } else if (g_str_equal(f, "io9-missing-pci-head")) {
                boards[2].has_pci_head = false;
            } else if (g_str_equal(f, "io9-no-pci-host")) {
                boards[2].has_pci_host_index = false;
            } else if (g_str_equal(f, "io9-bad-pci-host")) {
                boards[2].pci_host_index = 1;
            } else if (g_str_equal(f, "io9-bad-pci-head")) {
                boards[2].pci_head = 2;
            } else if (g_str_equal(f, "io9-duplicate-host-head")) {
                t->io_boards = make_io_board_list(boards, 4);
            } else if (g_str_equal(f, "pic-xio-out-of-range")) {
                hosts[0].xio_attachment_index = 3;
            }
        } else {
            boards[0].has_attachment = false;
        }
        assert_preflight_refuses(t, 0, false, false, false, cases[i].message);
    }
}

typedef struct Ip53Fixture {
    SGIModelTopology *t;
    SGIModelNode *node;
    SGIModelPciHostBridge *pic;
    SGIModelPciFunction *ioc4;
    SGIModelPciFunction *bridge;
    SGIModelPciFunction *audio;
    SGIModelPciFunction *ohci1;
    SGIModelPciFunction *ehci;
    SGIModelPciFunction *ehci2;
    SGIModelXioAttachment *extra_xio;
    SGIModelCrossbar *extra_crossbar;
} Ip53Fixture;

static void init_ip53_fixture(Ip53Fixture *f, bool include_profile,
                              bool with_usb, bool with_behind)
{
    static const uint64_t bank_mib[8] = { 0, 0, 64 };
    static const unsigned int cpus[] = { 1 };
    SGIModelCpuSlot *slot = test_new0(SGIModelCpuSlot);
    SGIModelModule *mod = test_new0(SGIModelModule);
    SGIModelController *ctrl = test_new0(SGIModelController);
    SGIModelIoBoard *io9 = test_new0(SGIModelIoBoard);
    SGIModelXioAttachment *xio = test_new0(SGIModelXioAttachment);
    SGIModelPciFunction *isp, *bcm, *ohci0;
    SGIModelPciFunction *funcs[7];
    size_t n = 0;

    memset(f, 0, sizeof(*f));
    *slot = (SGIModelCpuSlot) { .assembly = &r14000_proc };
    f->t = test_new0(SGIModelTopology);
    f->t->name = (char *)"sn-builder-bedrock-test";
    f->t->generation = SGI_MODEL_GENERATION_SN1;
    f->t->junk_uart = -1;

    f->node = test_new0(SGIModelNode);
    *f->node = (SGIModelNode) {
        .id = (char *)"n0", .module_index = 0, .slot = 0,
        .asic_kind = SGI_MODEL_ASIC_KIND_BEDROCK,
        .has_board_kind = true, .board_kind = SGI_MODEL_BOARD_KIND_IP53,
        .flash = &bedrock_flash, .identity = &bedrock_id,
        .bedrock = &bedrock_cfg,
        .cpu_slots = make_cpu_slot_list(slot, 1),
        .bank_mib = make_uint64_list(bank_mib, 8),
    };
    *ctrl = (SGIModelController) {
        .id = (char *)"l1-n0", .module_index = 0,
        .kind = SGI_MODEL_CONTROLLER_KIND_L1, .l1 = &cbrick_l1,
    };
    *mod = (SGIModelModule) {
        .id = (char *)"module-n0", .controller_index = 0,
        .nodes = make_uint32_list((unsigned int[]){ 0 }, 1),
    };
    *xio = (SGIModelXioAttachment) {
        .crossbar_index = -1, .widget = 9, .node_index = 0,
    };
    f->pic = test_new0(SGIModelPciHostBridge);
    *f->pic = (SGIModelPciHostBridge) {
        .id = (char *)"fixture-pic",
        .kind = SGI_MODEL_PCI_HOST_KIND_PIC,
        .xio_attachment_index = 0,
        .has_compatibility_profile = include_profile,
        .compatibility_profile =
            SGI_MODEL_PIC_COMPATIBILITY_PROFILE_PIC_REV3_BEDROCK,
    };

    f->ioc4 = test_new0(SGIModelPciFunction);
    *f->ioc4 = (SGIModelPciFunction) {
        .kind = SGI_MODEL_PCI_FUNCTION_KIND_IOC4, .revision = 0x53,
        .has_pci_device = true, .pci_device = 1,
        .has_pci_function = true, .pci_function = 0,
        .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA,
        .has_pic_input = true, .pic_input = 0,
        .has_clock_hz = true, .clock_hz = 33333333,
        .has_serial_dma_experimental = true, .serial_dma_experimental = true,
    };
    isp = test_new0(SGIModelPciFunction);
    *isp = (SGIModelPciFunction) {
        .kind = SGI_MODEL_PCI_FUNCTION_KIND_ISP12160, .revision = 0x06,
        .has_pci_device = true, .pci_device = 2,
        .has_pci_function = true, .pci_function = 0,
        .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA,
        .has_pic_input = true, .pic_input = 1,
    };
    bcm = test_new0(SGIModelPciFunction);
    *bcm = (SGIModelPciFunction) {
        .kind = SGI_MODEL_PCI_FUNCTION_KIND_BCM5701, .revision = 0x00,
        .has_pci_device = true, .pci_device = 3,
        .has_pci_function = true, .pci_function = 0,
        .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA,
        .has_pic_input = true, .pic_input = 2,
    };
    funcs[n++] = f->ioc4;
    funcs[n++] = isp;
    funcs[n++] = bcm;

    if (with_usb) {
        ohci0 = test_new0(SGIModelPciFunction);
        *ohci0 = (SGIModelPciFunction) {
            .kind = SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI, .revision = 0x43,
            .has_pci_device = true, .pci_device = 4,
            .has_pci_function = true, .pci_function = 0,
            .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA,
            .has_pic_input = true, .pic_input = 3,
        };
        f->ohci1 = test_new0(SGIModelPciFunction);
        *f->ohci1 = *ohci0;
        f->ohci1->pci_function = 1;
        f->ohci1->intx_pin = SGI_MODEL_PCI_INTX_PIN_INTB;
        f->ohci1->pic_input = 7;
        f->ehci = test_new0(SGIModelPciFunction);
        *f->ehci = (SGIModelPciFunction) {
            .kind = SGI_MODEL_PCI_FUNCTION_KIND_NEC_EHCI, .revision = 0x04,
            .has_pci_device = true, .pci_device = 4,
            .has_pci_function = true, .pci_function = 2,
            .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTC,
            .has_pic_input = true, .pic_input = 3,
        };
        f->ehci2 = test_new0(SGIModelPciFunction);
        *f->ehci2 = *f->ehci;
        f->ehci2->pci_function = 3;
        funcs[n++] = ohci0;
        funcs[n++] = f->ohci1;
        funcs[n++] = f->ehci;
    } else if (with_behind) {
        f->bridge = test_new0(SGIModelPciFunction);
        *f->bridge = (SGIModelPciFunction) {
            .kind = SGI_MODEL_PCI_FUNCTION_KIND_TI_PCI2050, .revision = 0x01,
            .has_pci_device = true, .pci_device = 4,
            .has_pci_function = true, .pci_function = 0,
        };
        f->audio = test_new0(SGIModelPciFunction);
        *f->audio = (SGIModelPciFunction) {
            .kind = SGI_MODEL_PCI_FUNCTION_KIND_ICE1724, .revision = 0x01,
            .has_pci_device = true, .pci_device = 2,
            .has_pci_function = true, .pci_function = 0,
            .has_intx_pin = true, .intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA,
            .has_behind = true, .behind = 4,
            .has_head_pin = true, .head_pin = SGI_MODEL_PCI_INTX_PIN_INTC,
            .has_pic_input = true, .pic_input = 3,
        };
        funcs[n++] = f->bridge;
        funcs[n++] = f->audio;
    }

    *io9 = (SGIModelIoBoard) {
        .id = (char *)"fixture-io9", .module_index = 0,
        .preset = SGI_MODEL_IO_BOARD_PRESET_IO9,
        .carrier = SGI_MODEL_IO_BOARD_CARRIER_MACHINE_PLACED,
        .has_pci_host_index = true, .pci_host_index = 0,
        .has_pci_head = true, .pci_head = 0,
        .populated = true, .has_ds1742 = true, .ds1742 = true,
    };
    {
        SGIModelPciFunctionList **tail = &io9->pci_functions;

        for (size_t i = 0; i < n; i++) {
            SGIModelPciFunctionList *entry = test_new0(SGIModelPciFunctionList);

            entry->value = funcs[i];
            *tail = entry;
            tail = &entry->next;
        }
    }

    f->t->nodes = make_node_list(f->node, 1);
    f->t->modules = make_module_list(mod, 1);
    f->t->controllers = make_controller_list(ctrl, 1);
    f->t->xio_attachments = make_xio_attachment_list(xio, 1);
    f->t->pci_host_bridges = make_pci_host_bridge_list(f->pic, 1);
    f->t->has_pci_host_bridges = true;
    f->t->io_boards = make_io_board_list(io9, 1);
    f->t->node_populations = make_whole_population(f->t, cpus, 1);
}

static void append_pci_function(Ip53Fixture *f, SGIModelPciFunction *fn)
{
    SGIModelPciFunctionList **tail = &f->t->io_boards->value->pci_functions;
    SGIModelPciFunctionList *entry = test_new0(SGIModelPciFunctionList);

    entry->value = fn;
    while (*tail) {
        tail = &(*tail)->next;
    }
    *tail = entry;
}

static void test_ip53_descriptor_refusals(void)
{
    Ip53Fixture f;

    init_ip53_fixture(&f, false, false, false);
    assert_preflight_refuses(f.t, 0, true, false, false,
                             "PCI host 'fixture-pic' has no compatibility "
                             "profile");

    init_ip53_fixture(&f, false, false, false);
    assert_preflight_refuses(f.t, 0, false, false, false,
                             "IP53 construction requires an IP53 runtime "
                             "profile or a qtest fixture");

    {
        static const unsigned int slots[] = { 0, 5, 31 };

        for (size_t i = 0; i < ARRAY_SIZE(slots); i++) {
            init_ip53_fixture(&f, true, false, false);
            f.ioc4->pci_device = slots[i];
            assert_preflight_refuses(
                f.t, 0, true, false, false,
                "IO9 board 'fixture-io9' has incomplete PCI position or route");
        }
    }

    init_ip53_fixture(&f, true, false, false);
    f.ioc4->intx_pin = SGI_MODEL_PCI_INTX_PIN_INTB;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a PCI function on a pin its part does "
        "not raise");

    init_ip53_fixture(&f, true, false, false);
    f.ioc4->intx_pin = SGI_MODEL_PCI_INTX_PIN_INTB;
    f.ioc4->pic_input = 4;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a PCI function on a pin its part does "
        "not raise");

    init_ip53_fixture(&f, true, true, false);
    f.ehci->pic_input = 7;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a PCI function whose interrupt input "
        "disagrees with the route rule");

    init_ip53_fixture(&f, true, true, false);
    /* Drop EHCI so OHCI lacks a companion controller. */
    f.t->io_boards->value->pci_functions->next->next->next->next->next = NULL;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has an nec-ohci with no nec-ehci at its "
        "device");

    init_ip53_fixture(&f, true, true, false);
    f.ohci1->intx_pin = SGI_MODEL_PCI_INTX_PIN_INTA;
    f.ohci1->pic_input = 3;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a PCI function on a pin its part does "
        "not raise");

    init_ip53_fixture(&f, true, true, false);
    append_pci_function(&f, f.ehci2);
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a duplicate interrupt route");

    init_ip53_fixture(&f, true, true, false);
    f.ehci2->pci_function = 2;
    append_pci_function(&f, f.ehci2);
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a duplicate PCI position");

    init_ip53_fixture(&f, true, false, true);
    f.audio->head_pin = SGI_MODEL_PCI_INTX_PIN_INTA;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has incomplete PCI position or route");

    init_ip53_fixture(&f, true, false, true);
    f.audio->behind = 2;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has incomplete PCI position or route");

    init_ip53_fixture(&f, true, false, true);
    f.bridge->has_intx_pin = true;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has incomplete PCI position or route");

    init_ip53_fixture(&f, true, false, true);
    f.audio->pci_device = 16;
    f.audio->head_pin = SGI_MODEL_PCI_INTX_PIN_INTA;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has incomplete PCI position or route");

    init_ip53_fixture(&f, true, false, true);
    f.audio->pci_device = 1;
    f.audio->head_pin = SGI_MODEL_PCI_INTX_PIN_INTB;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has incomplete PCI position or route");

    init_ip53_fixture(&f, true, false, true);
    f.audio->pic_input = 6;
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a PCI function whose interrupt input "
        "disagrees with the route rule");

    init_ip53_fixture(&f, true, false, true);
    {
        SGIModelPciFunction *dup_route =
            test_dup(SGIModelPciFunction, f.audio);

        dup_route->pci_function = 1;
        append_pci_function(&f, dup_route);
        assert_preflight_refuses(
            f.t, 0, true, false, false,
            "IO9 board 'fixture-io9' has a duplicate interrupt route");
    }

    init_ip53_fixture(&f, true, false, true);
    append_pci_function(&f, test_dup(SGIModelPciFunction, f.audio));
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IO9 board 'fixture-io9' has a duplicate PCI position");

    init_ip53_fixture(&f, true, true, false);
    f.extra_xio = test_new0(SGIModelXioAttachment);
    *f.extra_xio = (SGIModelXioAttachment) {
        .crossbar_index = -1, .widget = 14, .node_index = 0,
    };
    {
        SGIModelXioAttachmentList *entry = test_new0(SGIModelXioAttachmentList);

        entry->value = f.extra_xio;
        f.t->xio_attachments->next = entry;
    }
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IP53 construction has unowned XIO attachment");

    init_ip53_fixture(&f, true, true, false);
    /* Population view only retains crossbars referenced by an attachment. */
    f.extra_xio = test_new0(SGIModelXioAttachment);
    *f.extra_xio = (SGIModelXioAttachment) {
        .crossbar_index = 0, .widget = 14, .node_index = 0,
    };
    {
        SGIModelXioAttachmentList *entry = test_new0(SGIModelXioAttachmentList);

        entry->value = f.extra_xio;
        f.t->xio_attachments->next = entry;
    }
    f.extra_crossbar = test_new0(SGIModelCrossbar);
    *f.extra_crossbar = (SGIModelCrossbar) {
        .id = (char *)"fixture-crossbar", .module_index = 0,
        .kind = SGI_MODEL_CROSSBAR_KIND_XBOW, .widget_revision = 1,
    };
    f.t->crossbars = make_crossbar_list(f.extra_crossbar, 1);
    assert_preflight_refuses(
        f.t, 0, true, false, false,
        "IP53 construction does not support XIO crossbars");

    /* Non-Bedrock board-kind refusal (both SN0 and mixed Bedrock/Hub). */
    {
        SGIModelTopology *t;
        SGIModelNode *nodes;

        init_sn0_console(&t, &nodes, NULL, NULL, NULL, NULL);
        nodes[0].has_board_kind = true;
        nodes[0].board_kind = SGI_MODEL_BOARD_KIND_IP34;
        assert_preflight_refuses(t, 0, false, false, false,
                                 "board-kind on a non-Bedrock node");
    }
}

static void init_cx_l1(BedrockContext *ctx, const char *variant)
{
    static unsigned int boards[] = { 0, 1 };
    static const uint64_t bank_mib[8] = { 0, 0, 16 };
    static const unsigned int cpus[] = { 1, 1 };

    init_two_bedrock_base(ctx);
    for (unsigned int i = 0; i < 2; i++) {
        ctx->nodes[i].module_index = 0;
        ctx->nodes[i].slot = i ? 2 : 0;
        ctx->nodes[i].has_board_kind = true;
        ctx->nodes[i].board_kind = SGI_MODEL_BOARD_KIND_IP53;
        ctx->nodes[i].bank_mib = make_uint64_list(bank_mib, 8);
    }
    ctx->modules[0].nodes = make_uint32_list(boards, 2);
    ctx->controllers[0].has_owner = true;
    ctx->controllers[0].owner = SGI_MODEL_CONTROLLER_OWNER_MODULE;
    ctx->controllers[0].has_profile = true;
    ctx->controllers[0].profile = SGI_MODEL_MODULE_L1_PROFILE_CX_BRICK;
    ctx->t->controllers->next = NULL;
    publish_bedrock(ctx, 1, 0, 0, 0);
    ctx->t->node_populations = make_whole_population(ctx->t, cpus, 2);

    if (g_str_equal(variant, "-node-owned")) {
        ctx->controllers[0].has_owner = false;
    } else if (g_str_equal(variant, "-slot-reused")) {
        ctx->nodes[1].slot = 0;
    } else if (g_str_equal(variant, "-slot-4")) {
        ctx->nodes[1].slot = 4;
    } else if (g_str_equal(variant, "-not-ip53")) {
        ctx->nodes[1].has_board_kind = false;
    }
}

static void test_cx_l1_refusals(void)
{
    static const struct {
        const char *variant;
        const char *message;
    } cases[] = {
        { "-node-owned",
          "controller 'l1-n0' has the Cx-brick L1 profile but is not owned "
          "by its module" },
        { "-slot-reused",
          "Cx-brick node 'n1' has slot 0; each board takes a distinct slot "
          "0 to 3" },
        { "-slot-4",
          "Cx-brick node 'n1' has slot 4; each board takes a distinct slot "
          "0 to 3" },
        { "-not-ip53",
          "module 'module-n0' lists a node that is not an IP53 board" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        BedrockContext ctx;

        init_cx_l1(&ctx, cases[i].variant);
        assert_preflight_refuses(ctx.t, 0, true, false, false,
                                 cases[i].message);
    }
}

static void test_unbuilt_and_row_refusals(void)
{
    BedrockContext ctx;

    init_two_bedrock_base(&ctx);
    ctx.nodes[1].flash = NULL;
    assert_preflight_refuses(ctx.t, 0, true, false, false,
                             "node 'n1' has no boot flash");

    init_two_bedrock_base(&ctx);
    ctx.modules[1].brick_type = (char *)"C";
    assert_preflight_refuses(
        ctx.t, 0, true, false, false,
        "module 'module-n1' names L1 brick type 'C'; brick types from the "
        "catalogue are not built yet");

    /* Unknown population row is refused before construction. */
    init_two_bedrock_base(&ctx);
    {
        SGIModelNodePopulationList *entry =
            test_new0(SGIModelNodePopulationList);
        SGIModelNodePopulation *row = test_new0(SGIModelNodePopulation);
        SGIModelCpuPopulationList *cpu_entry =
            test_new0(SGIModelCpuPopulationList);
        SGIModelCpuPopulation *cpu = test_new0(SGIModelCpuPopulation);

        row->nodes = make_uint32_list((unsigned int[]){ 0 }, 1);
        cpu->cpus_per_node = make_uint32_list((unsigned int[]){ 1 }, 1);
        cpu_entry->value = cpu;
        row->supported_cpu_populations = cpu_entry;
        row->grade = SGI_MODEL_EVIDENCE_GRADE_UNKNOWN;
        entry->value = row;
        entry->next = ctx.t->node_populations;
        ctx.t->node_populations = entry;
        assert_preflight_refuses(
            ctx.t, 1, true, false, false,
            "topology 'sn-builder-bedrock-test' with 1 node board rests on "
            "evidence that does not settle its wiring; it is not built");
    }

    /* Row omitting a node required by an I/O board is refused. */
    {
        SGIModelTopology *t;
        SGIModelNodePopulationList *entry =
            test_new0(SGIModelNodePopulationList);
        SGIModelNodePopulation *row = test_new0(SGIModelNodePopulation);
        SGIModelCpuPopulationList *cpu_entry =
            test_new0(SGIModelCpuPopulationList);
        SGIModelCpuPopulation *cpu = test_new0(SGIModelCpuPopulation);

        init_sn0_console(&t, NULL, NULL, NULL, NULL, NULL);
        row->nodes = make_uint32_list((unsigned int[]){ 0 }, 1);
        cpu->cpus_per_node = make_uint32_list((unsigned int[]){ 1 }, 1);
        cpu_entry->value = cpu;
        row->supported_cpu_populations = cpu_entry;
        row->grade = SGI_MODEL_EVIDENCE_GRADE_ESTABLISHED;
        entry->value = row;
        entry->next = t->node_populations;
        t->node_populations = entry;
        assert_preflight_refuses(
            t, 1, false, false, false,
            "topology 'sn-builder-console-test': an I/O board needs node 1, "
            "which a node-population row leaves out");
    }
}

static void test_memory_population_helpers(void)
{
    static const uint64_t node0_banks[8] = { 64, 64 };
    static const uint64_t node1_accepted[] = { 128, 256, 512 };
    static const uint64_t opt_accepted[] = { 64, 128 };
    SGIModelNode nodes[2] = {
        { .id = (char *)"n0", .bank_mib = make_uint64_list(node0_banks, 8) },
        {
            .id = (char *)"n1",
            .bank_mib = make_uint64_list(node0_banks, 8),
            .accepted_memory_mib = make_uint64_list(node1_accepted, 3),
        },
    };
    SGIModelTopology t = { .nodes = make_node_list(nodes, 2) };
    SGIModelProcessorOption opt = {
        .accepted_memory_mib = make_uint64_list(opt_accepted, 2),
    };
    g_autofree char *n1_str = sgi_model_accepted_memory(&nodes[1], NULL);
    g_autofree char *opt_str = sgi_model_accepted_memory(&nodes[1], &opt);

    g_assert_null(sgi_model_refuse_memory_population(&t, NULL, 128));
    g_assert_true(sgi_model_refuse_memory_population(&t, NULL, 256) ==
                  &nodes[0]);
    g_assert_null(sgi_model_refuse_memory_population(&t, &opt, 64));
    g_assert_true(sgi_model_refuse_memory_population(&t, &opt, 256) ==
                  &nodes[0]);
    g_assert_cmpstr(n1_str, ==, "128, 256 or 512");
    g_assert_cmpstr(opt_str, ==, "64 or 128");
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sn/builder/unit/cbrick-refusals",
                    test_cbrick_pure_refusals);
    g_test_add_func("/sn/builder/unit/pic-io9-descriptor-refusals",
                    test_pic_io9_descriptor_refusals);
    g_test_add_func("/sn/builder/unit/ip53-descriptor-refusals",
                    test_ip53_descriptor_refusals);
    g_test_add_func("/sn/builder/unit/cx-l1-refusals",
                    test_cx_l1_refusals);
    g_test_add_func("/sn/builder/unit/unbuilt-and-row-refusals",
                    test_unbuilt_and_row_refusals);
    g_test_add_func("/sn/builder/unit/memory-population",
                    test_memory_population_helpers);
    return g_test_run();
}
