/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * What a launch may choose about one exact SGI machine (SGIMachineParts in
 * qapi/sgi-machines.json), worked out from the record it is built from.
 */

#include "qemu/osdep.h"
#include "qapi/clone-visitor.h"
#include "qapi/qapi-visit-sgi-machines.h"
#include "qemu/units.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/mips/sgi/sn-machine.h"
#include "hw/mips/sgi/sn-poll-sleep.h"
#include "hw/misc/sgi-bedrock-flash.h"
#include "hw/misc/sgi-kona-flash.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/nvram/sgi-elsc-nvram.h"

/* Each Timekeeper's NVRAM and clock record (hw/rtc/m48t35.h, ds1744.h). */
#define DESCRIBE_TIMEKEEPER_BYTES   (32 * KiB)
#define DESCRIBE_TIMEKEEPER_CLOCK_BYTES 16
#define DESCRIBE_DS1742_BYTES       (2 * KiB)
#define DESCRIBE_DS1742_CLOCK_BYTES 16
/* The BASEIO PROM flash part (hw/mips/sgi/baseio-flash.c). */
#define DESCRIBE_IO_FLASH_BYTES     (1 * MiB)
/* The Altix 350's one flash (include/hw/ia64/sgi-shub.h). */
#define DESCRIBE_SHUB_FLASH_BYTES   (8 * MiB)
/* 08:00:69:E, QEMU's kind 1, then the port (sgi-board-identity.h). */
#define DESCRIBE_DEFAULT_MAC        0x080069e10000ULL
#define DESCRIBE_ORIGIN300_DIMMS    2

typedef struct Describe {
    const SGIMachineBuild *build;
    const SGIModelTopology *t;
    const char *family;
    SGIMachineParts *parts;
    SGIStoreList **store;
    SGIScsiBusList **scsi;
    SGINetworkList **network;
    SGISerialLineList **line;
    SGIPropertyUseList **property;
    unsigned int scsi_count, network_count;
    unsigned int interfaces[2];
    unsigned int l2_count, l1_count;
} Describe;

static bool describe_family(const Describe *d, const char *family)
{
    return g_str_equal(d->family, family);
}

static const SGIModelModule *describe_module(const Describe *d,
                                             unsigned int index)
{
    const SGIModelModuleList *e = d->t->modules;

    while (e && index--) {
        e = e->next;
    }
    return e ? e->value : NULL;
}

/* The location of module @index, or NULL on a fixed machine. */
static char *describe_at(const Describe *d, unsigned int index)
{
    const SGIModelModule *module = describe_module(d, index);

    return module ? g_strdup(module->at) : NULL;
}

static unsigned int describe_node_module(const Describe *d, unsigned int node)
{
    const SGIModelNodeList *e = d->t->nodes;

    while (node--) {
        e = e->next;
    }
    return e->value->module_index;
}

/* The node board @board's crossbar or bridge hangs off. */
static unsigned int describe_board_node(const Describe *d,
                                        const SGIModelIoBoard *board)
{
    const SGIModelXioAttachmentList *a = d->t->xio_attachments;
    unsigned int index = board->attachment;

    if (board->has_pci_host_index) {
        const SGIModelPciHostBridgeList *h = d->t->pci_host_bridges;

        for (unsigned int i = board->pci_host_index; i; i--) {
            h = h->next;
        }
        index = h->value->xio_attachment_index;
    }
    while (index--) {
        a = a->next;
    }
    return a->value->node_index;
}

/* ---- Stores ---- */

/* Numbers the parts of one kind: in the machine, and in each module. */
typedef struct DescribeCount {
    unsigned int next, all, own;
    unsigned int module;
} DescribeCount;

/* The next such part, which is in @module. A module's are together. */
static void describe_count(DescribeCount *c, const Describe *d,
                           unsigned int module)
{
    const SGIModelModule *last = c->next ? describe_module(d, c->module) : NULL;
    const SGIModelModule *here = describe_module(d, module);
    bool same = c->next && (last == here || !g_strcmp0(last->at, here->at));

    c->own = same ? c->own + 1 : 0;
    c->all = c->next++;
    c->module = module;
}

static void describe_store(Describe *d, uint64_t size, SGIStoreInitial initial,
                           const char *at, char *name, char *local_name)
{
    SGIStore *store = g_new0(SGIStore, 1);

    store->name = name;
    store->local_name = local_name;
    store->size = size;
    store->initial = initial;
    store->at = g_strdup(at);
    QAPI_LIST_APPEND(d->store, store);
}

/* The store @kind<N>@suffix of the part @count is at. */
static void describe_counted_store(Describe *d, uint64_t size,
                                   SGIStoreInitial initial,
                                   const DescribeCount *count,
                                   const char *kind, const char *suffix)
{
    g_autofree char *at = describe_at(d, count->module);

    describe_store(d, size, initial, at,
                   g_strdup_printf("%s%u%s", kind, count->all, suffix),
                   g_strdup_printf("%s%u%s", kind, count->own, suffix));
}

static void describe_board_stores(Describe *d)
{
    const SGIModelTopology *t = d->t;
    DescribeCount flash = { 0 }, nvram = { 0 };

    for (const SGIModelIoBoardList *e = t->io_boards; e; e = e->next) {
        if (sgi_model_io_board_has_io_flash(e->value)) {
            describe_count(&flash, d, e->value->module_index);
            describe_counted_store(d, DESCRIBE_IO_FLASH_BYTES,
                                   SGI_STORE_INITIAL_IO_PROM, &flash, "io",
                                   "-flash");
        }
    }
    for (const SGIModelIoBoardList *e = t->io_boards; e; e = e->next) {
        const SGIModelSystemTimekeeper *part = e->value->system_timekeeper;

        if (sgi_model_io_board_has_nvram(e->value)) {
            describe_count(&nvram, d, e->value->module_index);
            /* An IOC3's own Timekeeper starts as an unbacked part does. */
            describe_counted_store(d, DESCRIBE_TIMEKEEPER_BYTES,
                                   part && !part->initial_ip27_fixture ?
                                   SGI_STORE_INITIAL_ZERO :
                                   SGI_STORE_INITIAL_IP27_NVRAM, &nvram,
                                   "nvram", "");
            describe_counted_store(d, DESCRIBE_TIMEKEEPER_CLOCK_BYTES,
                                   SGI_STORE_INITIAL_ZERO, &nvram, "nvram",
                                   "-clock");
        }
    }
    for (const SGIModelIoBoardList *e = t->io_boards; e; e = e->next) {
        if (e->value->ds1742) {
            g_autofree char *at = describe_at(d, e->value->module_index);

            describe_store(d, DESCRIBE_DS1742_BYTES, SGI_STORE_INITIAL_ZERO,
                           at, g_strdup_printf("ds1742-%s-data", e->value->id),
                           g_strdup("ds1742-data"));
            describe_store(d, DESCRIBE_DS1742_CLOCK_BYTES,
                           SGI_STORE_INITIAL_ZERO, at,
                           g_strdup_printf("ds1742-%s-clock", e->value->id),
                           g_strdup("ds1742-clock"));
        }
    }
}

static void describe_stores(Describe *d)
{
    const SGIModelTopology *t = d->t;
    DescribeCount nodes = { 0 }, nvram = { 0 };
    unsigned int module = 0;

    for (const SGIModelNodeList *e = t->nodes; e; e = e->next) {
        uint64_t size = t->generation == SGI_MODEL_GENERATION_SN1 ?
                        SGI_BEDROCK_FLASH_SIZE :
                        t->generation == SGI_MODEL_GENERATION_IA64 ?
                        DESCRIBE_SHUB_FLASH_BYTES : e->value->flash->size;

        describe_count(&nodes, d, e->value->module_index);
        describe_counted_store(d, size, SGI_STORE_INITIAL_BOOT_PROM, &nodes,
                               "node", "-flash");
    }
    describe_board_stores(d);
    for (const SGIModelIoAssemblyList *e = t->io_assemblies; e; e = e->next) {
        if (e->value->has_configuration_storage) {
            const SGIModelModule *box = describe_module(
                d, e->value->module_index);

            describe_store(d, SGI_BEDROCK_FLASH_SIZE, SGI_STORE_INITIAL_ZERO,
                           box->at, g_strdup_printf("%s-flash", box->id),
                           g_strdup("enclosure-flash"));
        }
    }
    for (const SGIModelModuleList *e = t->modules; e; e = e->next, module++) {
        if (sgi_model_module_has_nvram(t, e->value)) {
            describe_count(&nvram, d, module);
            describe_counted_store(d, SGI_ELSC_NVRAM_BYTES,
                                   SGI_STORE_INITIAL_CONTROLLER_NVRAM, &nvram,
                                   "module", "-nvram");
        }
    }
    for (const SGIModelGraphicsSlotList *e = t->graphics ?
         t->graphics->slots : NULL; e; e = e->next) {
        const SGIModelGraphicsFamilyList *f = e->value->families;

        while (f && f->value->family != SGI_MODEL_GRAPHICS_FAMILY_KIND_KONA) {
            f = f->next;
        }
        if (f) {
            describe_store(d, SGI_KONA_FLASH_SIZE,
                           SGI_STORE_INITIAL_KONA_FLASH, e->value->at,
                           g_strdup_printf("%s-kona-flash", e->value->name),
                           g_strdup_printf("%s-kona-flash",
                                           e->value->local_name));
        }
    }
}

SGIStoreList *sgi_describe_stores(const SGIModelTopology *t)
{
    SGIStoreList *stores = NULL;
    Describe d = { .t = t, .store = &stores };

    describe_stores(&d);
    return stores;
}

static void describe_firmware(Describe *d)
{
    SGIFirmwareList **tail = &d->parts->firmware;
    SGIFirmware *firmware = g_new0(SGIFirmware, 1);

    firmware->name = g_strdup("boot-prom");
    firmware->kind = d->t->generation == SGI_MODEL_GENERATION_SN0 ?
                     SGI_FIRMWARE_KIND_IP27_PROM :
                     d->t->generation == SGI_MODEL_GENERATION_SN1 ?
                     SGI_FIRMWARE_KIND_IP35_PROM : SGI_FIRMWARE_KIND_SNPROM;
    firmware->required = true;
    firmware->has_size = true;
    firmware->size = d->t->nodes->value->flash->size;
    QAPI_LIST_APPEND(tail, firmware);
    for (const SGIStoreList *e = d->parts->stores; e; e = e->next) {
        if (e->value->initial == SGI_STORE_INITIAL_IO_PROM) {
            firmware = g_new0(SGIFirmware, 1);
            firmware->name = g_strdup("io-prom");
            firmware->kind = SGI_FIRMWARE_KIND_IO6_PROM;
            firmware->required = true;
            firmware->property = g_strdup("io-prom");
            QAPI_LIST_APPEND(tail, firmware);
            return;
        }
    }
}

/* ---- Disk buses and Ethernets ---- */

/* A bus with targets @first to @last, or with none a launch may use. */
static void describe_scsi(Describe *d, const char *type, unsigned int first,
                          unsigned int last, unsigned int module)
{
    SGIScsiBus *bus = g_new0(SGIScsiBus, 1);
    uint32List **tail = &bus->targets;

    bus->type = g_strdup(type);
    bus->bus = g_strdup_printf("scsi.%u", d->scsi_count++);
    bus->at = describe_at(d, module);
    for (unsigned int id = first; id <= last; id++) {
        QAPI_LIST_APPEND(tail, id);
    }
    /* The PROM boots the first disk, which a launcher puts at target 1. */
    bus->has_boot_target = last;
    bus->boot_target = last ? 1 : 0;
    QAPI_LIST_APPEND(d->scsi, bus);
}

typedef enum DescribeNic { NIC_IOC3, NIC_BCM5701, NIC_ALTIX } DescribeNic;

static void describe_nic(Describe *d, DescribeNic kind, bool derived,
                         unsigned int module)
{
    static const struct {
        const char *kind, *model, *interface;
    } nics[] = {
        [NIC_IOC3] = { "ioc3-ethernet", "sgi-ioc3-eth", "ef" },
        [NIC_BCM5701] = { "bcm5701-ethernet", "bcm570x", "tg" },
        [NIC_ALTIX] = { "bcm5701-ethernet", "bcm570x", "eth" },
    };
    SGINetwork *net = g_new0(SGINetwork, 1);
    unsigned int offset = d->network_count++;

    net->kind = g_strdup(nics[kind].kind);
    net->nic_model = g_strdup(nics[kind].model);
    net->nic_mac_option = g_strdup("macaddr");
    net->index = d->interfaces[kind != NIC_IOC3]++;
    net->interface = g_strdup_printf("%s%" PRIu32, nics[kind].interface,
                                     net->index);
    net->q_default = !offset;
    net->at = describe_at(d, module);
    net->mac = g_new0(SGINetworkMac, 1);
    net->mac->derived = derived;
    if (derived) {
        uint64_t mac = DESCRIBE_DEFAULT_MAC + offset;

        net->mac->machine_property = g_strdup("mac");
        net->mac->has_offset = true;
        net->mac->offset = offset;
        net->mac->default_address = g_strdup_printf(
            "%02x:%02x:%02x:%02x:%02x:%02x", (int)(mac >> 40) & 0xff,
            (int)(mac >> 32) & 0xff, (int)(mac >> 24) & 0xff,
            (int)(mac >> 16) & 0xff, (int)(mac >> 8) & 0xff, (int)mac & 0xff);
    }
    if (kind == NIC_ALTIX) {
        /* No source gives an Altix station address. */
        net->mac->default_provenance = g_strdup("approximated");
    } else if (kind == NIC_BCM5701) {
        /* The IP53 PROM's driver rejects an address outside SGI's block. */
        net->mac->required_prefix = g_strdup("08:00:69");
    }
    QAPI_LIST_APPEND(d->network, net);
}

bool sgi_describe_ethernet(const SGIModelIoBoard *board, bool *bcm5701)
{
    bool found = board->preset == SGI_MODEL_IO_BOARD_PRESET_IP29_IO ||
                 board->preset == SGI_MODEL_IO_BOARD_PRESET_IP29_IO_CROSSTOWN ||
                 board->preset == SGI_MODEL_IO_BOARD_PRESET_IO6 ||
                 board->preset == SGI_MODEL_IO_BOARD_PRESET_IO6G ||
                 board->preset == SGI_MODEL_IO_BOARD_PRESET_IO7;
    bool bcm = false;

    for (const SGIModelPciFunctionList *e = board->pci_functions; e;
         e = e->next) {
        bcm |= e->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_BCM5701;
        found |= bcm || e->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_IOC3;
    }
    if (bcm5701) {
        *bcm5701 = bcm;
    }
    return found && board->populated;
}

static void describe_board_ports(Describe *d, const SGIModelIoBoard *board)
{
    /* The machine addresses an I-brick's Ethernet itself, not from an L1. */
    bool derived = board->preset == SGI_MODEL_IO_BOARD_PRESET_IO7 ||
                   !board->has_mac_source ||
                   board->mac_source != SGI_MODEL_MAC_SOURCE_NONE;
    bool bcm5701;

    for (const SGIModelPciFunctionList *e = board->pci_functions; e;
         e = e->next) {
        if (e->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_ISP12160) {
            describe_scsi(d, "scsi", 1, 15, board->module_index);
        }
    }
    switch (board->preset) {
    case SGI_MODEL_IO_BOARD_PRESET_IP29_IO:
    case SGI_MODEL_IO_BOARD_PRESET_IP29_IO_CROSSTOWN:
    case SGI_MODEL_IO_BOARD_PRESET_IO6:
    case SGI_MODEL_IO_BOARD_PRESET_IO6G:
        /* Two ISP1040s, whose bus widths are not known: the narrow range. */
        describe_scsi(d, "scsi", 1, 7, board->module_index);
        describe_scsi(d, "scsi", 1, 7, board->module_index);
        break;
    case SGI_MODEL_IO_BOARD_PRESET_IO7:
        /* An ISP2200: a loop disk's target is its loop ID. */
        describe_scsi(d, "fc-loop", 0, 125, board->module_index);
        break;
    default:
        break;
    }
    if (sgi_describe_ethernet(board, &bcm5701)) {
        describe_nic(d, bcm5701 ? NIC_BCM5701 : NIC_IOC3, derived,
                     board->module_index);
    }
}

static void describe_ports(Describe *d)
{
    for (const SGIModelIoBoardList *e = d->t->io_boards; e; e = e->next) {
        describe_board_ports(d, e->value);
    }
    if (d->t->generation == SGI_MODEL_GENERATION_IA64) {
        /* Each module's base I/O card; the PROM boots its first channel. */
        for (const SGIModelNodeList *e = d->t->nodes; e; e = e->next) {
            describe_scsi(d, "scsi", 1, 15, e->value->module_index);
            describe_scsi(d, "scsi", 1, 0, e->value->module_index);
            describe_nic(d, NIC_ALTIX, true, e->value->module_index);
        }
    }
}

bool sgi_describe_usb_input(const SGIModelTopology *t)
{
    /* The Visual Workstations' PIIX4 carries a UHCI controller. */
    if (t->generation == SGI_MODEL_GENERATION_VISWS) {
        return true;
    }
    for (const SGIModelIoBoardList *e = t->io_boards; e; e = e->next) {
        const SGIModelIoBoard *board = e->value;

        if (board->preset == SGI_MODEL_IO_BOARD_PRESET_IO7 ||
            board->preset == SGI_MODEL_IO_BOARD_PRESET_IO8) {
            return true;
        }
        for (const SGIModelPciFunctionList *f = board->pci_functions; f;
             f = f->next) {
            if (f->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_LUCENT_OHCI ||
                f->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_NEC_OHCI) {
                return true;
            }
        }
    }
    return false;
}

/* ---- Serial lines ---- */

/*
 * A line at -serial position @serial, or with -1 bound some other way. Its
 * module calls it @local_name.
 */
static SGISerialLine * G_GNUC_PRINTF(7, 8)
describe_line(Describe *d, SGISerialKind kind, unsigned int node,
              unsigned int module, int serial, const char *local_name,
              const char *format, ...)
{
    SGISerialLine *line = g_new0(SGISerialLine, 1);
    va_list args;

    va_start(args, format);
    line->name = g_strdup_vprintf(format, args);
    va_end(args);
    line->local_name = g_strdup(local_name);
    line->chardev = g_strdelimit(g_strdup(line->name), "-", '_');
    line->kind = kind;
    line->node = node;
    line->at = describe_at(d, module);
    line->has_serial = serial >= 0;
    line->serial = serial >= 0 ? serial : 0;
    QAPI_LIST_APPEND(d->line, line);
    return line;
}

static void describe_bound(SGISerialLine *line, unsigned int controller,
                           const char *setting)
{
    line->has_controller = true;
    line->controller = controller;
    line->setting = g_strdup(setting);
}

/* The one node board whose L1 @controller is, or -1. */
static int describe_l1_node(const Describe *d, const SGIModelController *c)
{
    const SGIModelModule *module = describe_module(d, c->module_index);

    if (c->kind != SGI_MODEL_CONTROLLER_KIND_L1 ||
        (c->has_owner && c->owner == SGI_MODEL_CONTROLLER_OWNER_MODULE) ||
        QAPI_LIST_LENGTH(module->nodes) != 1) {
        return -1;
    }
    return module->nodes->value;
}

/*
 * The link from each C-brick's L1 to the rack's L2, which is optional without
 * an R-brick (007-4311-002 p. 42; 007-4240-002 p. 6, 15, 75, 82-83).
 */
static void describe_l2_links(Describe *d)
{
    unsigned int index = 0;

    for (const SGIModelControllerList *e = d->t->controllers; e;
         e = e->next, index++) {
        int node = describe_l1_node(d, e->value);
        SGISerialLine *line;

        if (node < 0) {
            continue;
        }
        line = describe_line(d, SGI_SERIAL_KIND_L2_LINK, node,
                             e->value->module_index, -1, "l2-link",
                             node ? "l2-link-node%d" : "l2-link", node);
        g_free(line->chardev);
        line->chardev = node ? g_strdup_printf("l2_node%d", node) :
                               g_strdup("l2");
        line->property = g_strdup_printf("controller-l2-chardev.%u",
                                         d->l2_count++);
        describe_bound(line, index, "l2-controller");
    }
}

/* The code C-brick firmware reads for a module, inferred from its part. */
static unsigned int describe_pimm_code(const SGIModelProcessor *p)
{
    static const struct {
        const char *kind;
        unsigned int mhz, code;
    } codes[] = {
        { "R12000", 400, 2 }, { "R14000", 500, 1 }, { "R14000", 600, 3 },
        { "R16000", 800, 5 },
    };

    for (unsigned int i = 0; i < ARRAY_SIZE(codes); i++) {
        if (g_str_equal(codes[i].kind, p->kind) && p->cache_mib == 8 &&
            codes[i].mhz == p->clock_hz / 1000000) {
            return codes[i].code;
        }
    }
    return 0;
}

/*
 * The board one L1's firmware runs on. A brick's system serial is its letter
 * (an I-brick's L to R), a digit 0 to 3 and six more.
 */
static SGIL1Board *describe_l1_board(SGISerialLine *line,
                                     const SGIModelModule *module,
                                     bool cbrick)
{
    SGIL1Board *board = g_new0(SGIL1Board, 1);

    line->has_firmware_package = true;
    line->board = board;
    line->system_serial_pattern = g_strdup_printf(
        "%s(?!0{7}$)(?!3999999$)[0-3][0-9]{6}", cbrick ? "L" : "[L-R]");
    g_free(line->chardev);
    line->chardev = g_strdup("");
    board->brick_type = g_strdup(cbrick ? "cbrick" : "ibrick");
    board->board_peers = g_strdup("on");
    board->rack = module->has_rack ? module->rack : 1;
    board->slot = module->initial_module_number;
    return board;
}

static bool describe_takes_firmware_l1(const Describe *d)
{
    const SGIModelTopology *t = d->t;

    if (t->routers || t->io_assemblies) {
        return false;
    }
    for (const SGIModelControllerList *e = t->controllers; e; e = e->next) {
        const SGIModelController *c = e->value;

        if (c->kind == SGI_MODEL_CONTROLLER_KIND_L1 &&
            ((c->has_owner && c->owner == SGI_MODEL_CONTROLLER_OWNER_MODULE) ||
             (c->l1 && c->l1->has_partition))) {
            return false;
        }
    }
    return true;
}

static void describe_l1_cable(Describe *d, unsigned int node,
                              unsigned int module, unsigned int from,
                              unsigned int to, unsigned int channel)
{
    SGISerialLine *line = describe_line(d, SGI_SERIAL_KIND_L1_CABLE, node,
                                        module, -1, "l1-cable",
                                        "l1-cable-%u-%u", from, to);

    describe_bound(line, from, "l1-controller");
    line->has_channel = line->has_peer = line->has_peer_channel = true;
    line->channel = channel;
    line->peer = to;
}

/* The node of the one C-brick module @index's crossbar is cabled to. */
static int describe_brick_host(const Describe *d, unsigned int index)
{
    int host = -1;

    for (const SGIModelXioCableList *e = d->t->xio_cables; e; e = e->next) {
        const SGIModelXioEnd *a = e->value->ends->value;
        const SGIModelXioEnd *b = e->value->ends->next->value;
        const SGIModelCrossbarList *x = d->t->crossbars;

        if (a->kind != SGI_MODEL_XIO_END_KIND_NODE ||
            b->kind != SGI_MODEL_XIO_END_KIND_CROSSBAR) {
            continue;
        }
        for (unsigned int i = b->index; i; i--) {
            x = x->next;
        }
        if (x->value->module_index == index) {
            if (host >= 0) {
                return -1;
            }
            host = a->index;
        }
    }
    return host;
}

static void describe_firmware_cbrick(Describe *d, const SGIModelController *c,
                                     unsigned int index, unsigned int node)
{
    g_autofree char *suffix = node ? g_strdup_printf("-node%u", node) :
                                     g_strdup("");
    unsigned int code = describe_pimm_code(d->build->processor);
    const uint32List *cpus = d->build->population;
    SGISerialLine *line;
    SGIL1Board *board;

    for (unsigned int i = node; i; i--) {
        cpus = cpus->next;
    }
    line = describe_line(d, SGI_SERIAL_KIND_L1_BOARD, node, c->module_index,
                         -1, "l1-board", "l1-board%s", suffix);
    describe_bound(line, index, "l1-controller");
    board = describe_l1_board(line, describe_module(d, c->module_index), true);
    board->node_board_name = g_strdup(c->l1->node_board->name);
    /* Each C-brick's own serial: the PROM names a Hub by it. */
    board->has_identity_index = true;
    board->identity_index = node;
    board->has_pimm0_psc = code && cpus->value;
    board->pimm0_psc = board->has_pimm0_psc ? code : 0;
    board->has_pimm1_psc = code && cpus->value > 2;
    board->pimm1_psc = board->has_pimm1_psc ? code : 0;

    line = describe_line(d, SGI_SERIAL_KIND_L1_NODE_LINK, node,
                         c->module_index, -1, "l1-node-link", "l1-node-link%s",
                         suffix);
    line->property = g_strdup_printf("controller-l1-node-chardev.%u",
                                     d->l1_count);
    line->has_transport = true;
    describe_bound(line, index, "l1-controller");
    line = describe_line(d, SGI_SERIAL_KIND_L1_SIGNALS, node, c->module_index,
                         -1, "l1-signals", "l1-signals%s", suffix);
    line->property = g_strdup_printf("controller-l1-signal-chardev.%u",
                                     d->l1_count++);
    describe_bound(line, index, "l1-controller");
}

/*
 * The boards, links and cables of L1s that run their own firmware, on a
 * machine whose every C-brick's L1 can.
 */
static void describe_firmware_l1s(Describe *d)
{
    const SGIModelTopology *t = d->t;
    unsigned int index = 0, ibricks = 0, nic = 0, count = 0;
    g_autofree int *node = g_new(int, QAPI_LIST_LENGTH(t->controllers) + 1);
    g_autofree int *of_node = g_new(int, QAPI_LIST_LENGTH(t->nodes) + 1);

    if (!describe_takes_firmware_l1(d)) {
        return;
    }
    for (const SGIModelControllerList *e = t->controllers; e;
         e = e->next, index++) {
        const SGIModelL1Config *l1 = e->value->l1;

        node[index] = l1 && l1->node_board ? describe_l1_node(d, e->value) : -1;
        if (node[index] >= 0) {
            of_node[node[index]] = index;
            count++;
        }
        ibricks += l1 && l1->has_profile &&
                   (l1->profile == SGI_MODEL_L1_PROFILE_IBRICK ||
                    l1->profile == SGI_MODEL_L1_PROFILE_IXBRICK);
    }
    if (!count) {
        return;
    }
    for (SGISerialLineList *e = d->parts->serial_lines; e; e = e->next) {
        SGISerialLine *line = e->value;

        if (g_str_equal(line->name, "l1") ||
            line->kind == SGI_SERIAL_KIND_SYSTEM_CONTROLLER) {
            describe_bound(line, of_node[line->node], "l1-controller");
        }
    }
    index = 0;
    for (const SGIModelControllerList *e = t->controllers; e;
         e = e->next, index++) {
        if (node[index] >= 0) {
            describe_firmware_cbrick(d, e->value, index, node[index]);
        }
    }
    for (const SGIModelL1PeerLinkList *e = t->l1_peer_links; e; e = e->next) {
        unsigned int from = e->value->source_controller_index;
        unsigned int to = e->value->target_controller_index;

        /* From the lower location, whatever order the modules came in. */
        if (node[from] >= 0 && node[to] >= 0) {
            unsigned int module = describe_node_module(d, node[from]);
            unsigned int peer = describe_node_module(d, node[to]);

            if (strcmp(describe_module(d, module)->at,
                       describe_module(d, peer)->at) < 0) {
                describe_l1_cable(d, node[from], module, from, to, 0);
            }
        }
    }
    index = 0;
    for (const SGIModelControllerList *e = t->controllers; e;
         e = e->next, index++) {
        const SGIModelL1Config *l1 = e->value->l1;
        unsigned int module = e->value->module_index;
        SGISerialLine *line;
        SGIL1Board *board;
        int host;

        if (!l1 || !l1->has_profile ||
            l1->profile != SGI_MODEL_L1_PROFILE_IBRICK) {
            continue;
        }
        nic = 0;
        for (const SGIModelIoBoardList *b = t->io_boards;
             b && b->value->module_index != module; b = b->next) {
            nic += sgi_describe_ethernet(b->value, NULL);
        }
        host = describe_brick_host(d, module);
        if (host < 0) {
            continue;
        }
        line = describe_line(d, SGI_SERIAL_KIND_L1_BOARD, host, module, -1,
                             "l1-board", "l1-board-ibrick%u", module);
        describe_bound(line, index, "l1-controller");
        line->has_station_address = line->station_address = true;
        board = describe_l1_board(line, describe_module(d, module), false);
        /* The machine numbers I-bricks beside another I- or IX-brick. */
        board->has_identity_index = ibricks > 1;
        board->identity_index = ibricks > 1 ? module : 0;
        board->has_nic_index = nic;
        board->nic_index = nic;
        describe_l1_cable(d, host, module, of_node[host], index, 1);
        line = describe_line(d, SGI_SERIAL_KIND_CONSOLE, host, module, -1,
                             "l1", "l1-ibrick%u", module);
        describe_bound(line, index, "l1-controller");
    }
}

static const char *const ioc3_ports[] = { "ioc3-a", "ioc3-b" };
static const char *const ioc3_records[] = { "ioc3-a-record", "ioc3-b-record" };
static const char *const ioc4_ports[] = {
    "ioc4-serial-0", "ioc4-serial-1", "ioc4-serial-2", "ioc4-serial-3",
};

/* How many ports of I/O board @board take a -serial, and if they are IOC4s. */
static unsigned int describe_serial_ports(const SGIModelIoBoard *board,
                                          bool *ioc4)
{
    *ioc4 = board->preset == SGI_MODEL_IO_BOARD_PRESET_IO9;
    for (const SGIModelPciFunctionList *e = board->pci_functions; e;
         e = e->next) {
        *ioc4 |= e->value->kind == SGI_MODEL_PCI_FUNCTION_KIND_IOC4;
    }
    if (*ioc4) {
        return 4;
    }
    switch (board->preset) {
    case SGI_MODEL_IO_BOARD_PRESET_IO7:
        return 1;
    case SGI_MODEL_IO_BOARD_PRESET_IO8:
    case SGI_MODEL_IO_BOARD_PRESET_FUEL:
        return board->populated ? 2 : 0;
    default:
        return 0;
    }
}

/* The ports of the base I/O boards of node 0, or with @later of the others. */
static void describe_sn1_io_lines(Describe *d, bool later)
{
    for (const SGIModelIoBoardList *e = d->t->io_boards; e; e = e->next) {
        const SGIModelIoBoard *board = e->value;
        bool ioc4;
        unsigned int ports = describe_serial_ports(board, &ioc4);
        unsigned int node = board->has_attachment || board->has_pci_host_index ?
                            describe_board_node(d, board) : 0;
        g_autofree char *suffix = node ? g_strdup_printf("-node%u", node) :
                                         g_strdup("");

        for (unsigned int port = 0; later == !!node && port < ports; port++) {
            unsigned int line = sgi_sn1_serial_line(node, port + 1);
            bool tablet = !ioc4 && port && !node;

            if (ioc4) {
                describe_line(d, SGI_SERIAL_KIND_SECOND_PORT, node,
                              board->module_index, line, ioc4_ports[port],
                              "ioc4-serial-%u%s", port, suffix);
                continue;
            }
            describe_line(d, tablet ? SGI_SERIAL_KIND_TABLET :
                          SGI_SERIAL_KIND_SECOND_PORT, node,
                          board->module_index, line, ioc3_ports[port],
                          "ioc3-%c%s", 'a' + port, suffix);
            describe_line(d, SGI_SERIAL_KIND_RECORD, node,
                          board->module_index, line + 2, ioc3_records[port],
                          "ioc3-%c%s-record", 'a' + port, suffix);
        }
    }
}

static void describe_sn1_lines(Describe *d)
{
    describe_line(d, SGI_SERIAL_KIND_CONSOLE, 0, describe_node_module(d, 0), 0,
                  "l1", "l1");
    describe_sn1_io_lines(d, false);
    for (const SGIModelControllerList *e = d->t->controllers; e; e = e->next) {
        unsigned int module = e->value->module_index;
        const uint32List *nodes = describe_module(d, module)->nodes;

        if (e->value->kind == SGI_MODEL_CONTROLLER_KIND_L1 && nodes &&
            nodes->value) {
            describe_line(d, SGI_SERIAL_KIND_SYSTEM_CONTROLLER, nodes->value,
                          module, sgi_sn1_serial_line(nodes->value, 0),
                          "l1", "l1-node%u", nodes->value);
        }
    }
    describe_sn1_io_lines(d, true);
    if (describe_family(d, "origin3000")) {
        describe_l2_links(d);
        describe_firmware_l1s(d);
    }
}

/*
 * Node n's block of the SN0 -serial positions starts at 6n: IOC3 A and B,
 * the system controller's AUX, the bring-up UART and the two records.
 */
static void describe_sn0_lines(Describe *d)
{
    const SGIModelTopology *t = d->t;
    unsigned int module = describe_node_module(d, 0);

    describe_line(d, SGI_SERIAL_KIND_CONSOLE, 0, module, 0, "ioc3-a",
                  "ioc3-a");
    describe_line(d, SGI_SERIAL_KIND_TABLET, 0, module, 1, "ioc3-b",
                  "ioc3-b");
    describe_line(d, SGI_SERIAL_KIND_SYSTEM_CONTROLLER, 0, module, 2, "elsc",
                  "elsc");
    if (t->junk_uart != -1) {
        describe_line(d, SGI_SERIAL_KIND_BRING_UP, t->junk_uart, module, 3,
                      "bringup", "bringup");
    }
    describe_line(d, SGI_SERIAL_KIND_RECORD, 0, module, 4, "ioc3-a-record",
                  "ioc3-a-record");
    describe_line(d, SGI_SERIAL_KIND_RECORD, 0, module, 5, "ioc3-b-record",
                  "ioc3-b-record");
    module = 1;
    for (const SGIModelModuleList *e = t->modules->next; e;
         e = e->next, module++) {
        if (e->value->nodes) {
            unsigned int node = e->value->nodes->value;

            describe_line(d, SGI_SERIAL_KIND_SYSTEM_CONTROLLER, node, module,
                          6 * node + 2, "elsc", "elsc-node%u", node);
            /* The module's own base I/O is on its first node board. */
            for (unsigned int port = 0; port < 2; port++) {
                describe_line(d, SGI_SERIAL_KIND_SECOND_PORT, node, module,
                              6 * node + port, ioc3_ports[port],
                              "ioc3-%c-node%u", 'a' + port, node);
                describe_line(d, SGI_SERIAL_KIND_RECORD, node, module,
                              6 * node + port + 4, ioc3_records[port],
                              "ioc3-%c-node%u-record", 'a' + port, node);
            }
        }
    }
    if (!describe_family(d, "origin200")) {
        static const char *const ports[][2] = {
            { "mio-a", "sgi-xio-baseio.mio-chardev-a" },
            { "mio-b", "sgi-xio-baseio.mio-chardev-b" },
            { "mio-parallel", "parallel" },
        };

        /* The BaseIO-G's MediaIO ports. */
        for (unsigned int i = 0; i < ARRAY_SIZE(ports); i++) {
            SGISerialLine *line = describe_line(
                d, SGI_SERIAL_KIND_MEDIA_IO, 0, 0, -1, ports[i][0], "%s",
                ports[i][0]);

            line->property = g_strdup(ports[i][1]);
        }
    }
}

static void describe_ia64_lines(Describe *d)
{
    DescribeCount count = { 0 };

    for (const SGIModelNodeList *e = d->t->nodes; e; e = e->next) {
        g_autofree char *local = NULL;

        describe_count(&count, d, e->value->module_index);
        local = count.own ? g_strdup_printf("l1-node%u", count.own) :
                            g_strdup("l1");
        describe_line(d, count.all ? SGI_SERIAL_KIND_SYSTEM_CONTROLLER :
                      SGI_SERIAL_KIND_CONSOLE, count.all, count.module,
                      count.all, local, count.all ? "l1-node%u" : "l1",
                      count.all);
    }
}

/*
 * The module the PROM puts its console on, for the machines on which starts
 * with a PROM have shown a rule, or NULL.
 */
static const char *describe_console_at(const Describe *d)
{
    const SGIModule *found = NULL;
    const char *brick = NULL, *machine;
    const uint32List *cpus = d->build->population;
    unsigned int cbricks = 0, index = 0;
    bool cabled;
    int host;

    if (!d->build->modules) {
        return NULL;
    }
    machine = d->build->machine->name;
    cabled = g_str_equal(machine, "origin3200");
    if (!cabled && !g_str_equal(machine, "origin300") &&
        !g_str_equal(machine, "origin350") &&
        !g_str_equal(machine, "altix350")) {
        return NULL;
    }
    for (const SGIModuleList *e = d->build->modules; e; e = e->next) {
        const SGIModule *m = e->value;

        if (m->has_partition) {
            return NULL;
        }
        if (cabled) {
            if (g_str_equal(m->type, "c-brick")) {
                cbricks++;
            } else if (g_str_equal(m->type, "i-brick") && !brick) {
                brick = m->at;
            } else {
                return NULL;
            }
        } else if (m->nodes && m->nodes->value &&
                   (!found || g_ascii_strtoull(m->at, NULL, 10) <
                              g_ascii_strtoull(found->at, NULL, 10))) {
            /* The lowest number with a processor to run the PROM. */
            found = m;
        }
    }
    if (!cabled) {
        return found ? found->at : NULL;
    }
    if (cbricks != 2 || !brick) {
        return NULL;
    }
    while (!g_str_equal(describe_module(d, index)->at, brick)) {
        index++;
    }
    host = describe_brick_host(d, index);
    if (host < 0) {
        return NULL;
    }
    for (int i = host; i; i--) {
        cpus = cpus->next;
    }
    return cpus->value ?
           describe_module(d, describe_node_module(d, host))->at : NULL;
}

/* The I-brick an Origin 3200 tries to boot from, in the layouts started. */
static const char *describe_boot_brick(const Describe *d)
{
    const uint32List *cpus = d->build->population;
    const char *cbrick = NULL, *boot = NULL;
    unsigned int cbricks = 0, hosts = 0, index = 0;

    if (!d->build->modules ||
        !g_str_equal(d->build->machine->name, "origin3200")) {
        return NULL;
    }
    for (const SGIModuleList *e = d->build->modules; e; e = e->next) {
        const SGIModule *m = e->value;

        if (m->has_partition) {
            return NULL;
        }
        if (g_str_equal(m->type, "c-brick")) {
            if (cbrick && strcmp(cbrick, m->at) > 0) {
                return NULL;
            }
            cbrick = m->at;
            cbricks++;
        } else if (!g_str_equal(m->type, "i-brick")) {
            return NULL;
        }
    }
    if (cbricks != 2 || !cpus->value || !cpus->next->value) {
        return NULL;
    }
    for (const SGIModelModuleList *e = d->t->modules; e; e = e->next) {
        int host = describe_brick_host(d, index++);

        if (host >= 0) {
            hosts |= 1 << host;
            cbricks--;
            boot = host ? boot : e->value->at;
        }
    }
    return !cbricks && hosts == 3 ? boot : NULL;
}

/* Marks the port at @at, which the PROM tries to boot from, if there is one. */
static void describe_boot_port(Describe *d, const char *at)
{
    SGINetworkList *port = d->parts->networks;

    while (port && g_strcmp0(port->value->at, at)) {
        port = port->next;
    }
    if (port) {
        d->parts->networks->value->q_default = false;
        port->value->q_default = true;
    }
}

/* Names the PROM's console, which is the first module's until here. */
static void describe_console(Describe *d)
{
    const char *at = describe_console_at(d), *brick = describe_boot_brick(d);
    SGISerialLine *first = NULL, *master = NULL;

    for (SGISerialLineList *e = d->parts->serial_lines; at && e; e = e->next) {
        SGISerialLine *line = e->value;

        if (line->has_serial && line->kind == SGI_SERIAL_KIND_CONSOLE) {
            first = line;
        } else if (line->kind == SGI_SERIAL_KIND_SYSTEM_CONTROLLER &&
                   g_str_equal(line->at, at)) {
            master = line;
        }
    }
    if (first && master) {
        first->kind = SGI_SERIAL_KIND_SYSTEM_CONTROLLER;
        master->kind = SGI_SERIAL_KIND_CONSOLE;
        if (g_str_equal(d->build->machine->name, "origin300") ||
            g_str_equal(d->build->machine->name, "origin350")) {
            describe_boot_port(d, at);
        }
    }
    if (brick) {
        describe_boot_port(d, brick);
    }
}

/*
 * A SHub 1 module's L1 links to each of its nodes, and an XG2N's to the TIO
 * too. A SHub 2 blade has an L1 of its own.
 */
static void describe_ia64_start_input(Describe *d)
{
    for (SGISerialLineList *e = d->parts->serial_lines; e; e = e->next) {
        const SGIModelModule *module;
        SGISerialLine *line = e->value;
        uint32_t links = 1;

        if (d->t->modules &&
            d->t->nodes->value->asic_kind != SGI_MODEL_ASIC_KIND_SHUB2) {
            module = describe_module(d, describe_node_module(d, line->node));
            links = QAPI_LIST_LENGTH(module->nodes);
        }
        if (d->t->graphics && line->kind == SGI_SERIAL_KIND_SYSTEM_CONTROLLER) {
            links++;
        }
        if (sgi_l1_sn2_starts_at_prompt(links)) {
            line->has_start_input = true;
            QAPI_LIST_PREPEND(line->start_input, SGI_L1_SN2_CONSOLE_KEY);
        }
    }
}

/* Listed lines are the largest size's, in node order: drop absent nodes'. */
static void describe_fitted_lines(Describe *d)
{
    SGISerialLineList **e = &d->parts->serial_lines;
    unsigned int nodes = QAPI_LIST_LENGTH(d->t->nodes);

    while (*e && (*e)->value->node < nodes) {
        e = &(*e)->next;
    }
    qapi_free_SGISerialLineList(*e);
    *e = NULL;
}

/* ---- Slots for other boards ---- */

static void describe_setting(SGIModelGraphicsPropertyList ***tail,
                             const char *name, const char *value)
{
    SGIModelGraphicsProperty *property = g_new0(SGIModelGraphicsProperty, 1);

    property->name = g_strdup(name);
    property->value = g_strdup(value);
    QAPI_LIST_APPEND(*tail, property);
}

/* A product a slot takes, with one property when @name is not NULL. */
static SGIModelBoardProduct *describe_product(const char *product,
                                              const char *description,
                                              const char *device,
                                              const char *name,
                                              const char *value)
{
    SGIModelBoardProduct *p = g_new0(SGIModelBoardProduct, 1);
    SGIModelGraphicsPropertyList **tail = &p->properties;

    p->product = g_strdup(product);
    p->description = g_strdup(description);
    p->kind = device ? SGI_MODEL_BOARD_FIT_DEVICE :
                       SGI_MODEL_BOARD_FIT_MACHINE_PROPERTY;
    p->device = g_strdup(device);
    if (name) {
        describe_setting(&tail, name, value);
    }
    return p;
}

/* The BaseIO's own slot, whose card QEMU builds before any -device. */
static SGIModelBoardSlot *describe_baseio_slot(bool plain)
{
    SGIModelBoardSlot *slot = g_new0(SGIModelBoardSlot, 1);
    SGIModelBoardProductList **tail = &slot->products;
    /* With one card to fit there is no property to pick it by. */
    const char *name = plain ? "baseio-preset" : NULL;

    slot->name = g_strdup("io1");
    slot->local_name = g_strdup("io1");
    slot->description = g_strdup("the BaseIO slot, which holds the machine's "
                                 "own base I/O board");
    slot->q_default = g_strdup(plain ? "io6" : "io6g");
    if (plain) {
        QAPI_LIST_APPEND(tail, describe_product("io6", "the plain BaseIO",
                                                NULL, name, "io6"));
    }
    QAPI_LIST_APPEND(tail, describe_product("io6g", "the BaseIO-G, with a "
                                            "second MediaIO IOC3 and four "
                                            "PS/2 ports", NULL, name, "io6g"));
    return slot;
}

static SGIModelBoardSlot *describe_xio_slot(const char *label,
                                            const char *local_name)
{
    static const struct {
        const char *product, *description, *device, *name, *value;
    } cards[] = {
        { "menet", "the MENET XIO card, a BaseIO-family board",
          "sgi-xio-baseio", "preset", "menet" },
        { "mscsi", "the MSCSI XIO card, a BaseIO-family board",
          "sgi-xio-baseio", "preset", "mscsi" },
        { "pci-carrier", "a PCI carrier on an XIO slot", "sgi-pci-carrier" },
        { "pci-shoehorn", "a PCI shoehorn carrying a Cad Duo in PCI slot 1",
          "sgi-pci-shoehorn", "cad-duo-slot", "1" },
        { "pci-expansion", "a PCI expansion board", "sgi-pci-expansion" },
    };
    SGIModelBoardSlot *slot = g_new0(SGIModelBoardSlot, 1);
    SGIModelBoardProductList **tail = &slot->products;
    SGIModelGraphicsPropertyList **place = &slot->placement;

    slot->name = g_strdup(label);
    slot->local_name = g_strdup(local_name);
    slot->description = g_strdup("an empty XIO slot");
    slot->has_placement = true;
    describe_setting(&place, "slot", label);
    for (unsigned int i = 0; i < ARRAY_SIZE(cards); i++) {
        QAPI_LIST_APPEND(tail, describe_product(cards[i].product,
                                                cards[i].description,
                                                cards[i].device,
                                                cards[i].name,
                                                cards[i].value));
    }
    return slot;
}

/* An I-brick's free card slots: slot N of a bus is PCI device N there. */
static void describe_ibrick_slots(Describe *d, const SGIModelIoBoard *io7,
                                  SGIModelBoardSlotList ***tail)
{
    static const struct {
        char head;
        unsigned int bus, slot;
    } slots[] = { { 'f', 1, 1 }, { 'f', 1, 2 }, { 'f', 1, 3 },
                  { 'e', 2, 1 }, { 'e', 2, 2 } };
    const SGIModelModule *module = describe_module(d, io7->module_index);

    /* The brick's own Fibre Channel card is in the first. */
    for (unsigned int i = io7->fibre_channel; i < ARRAY_SIZE(slots); i++) {
        SGIModelBoardSlot *slot = g_new0(SGIModelBoardSlot, 1);
        SGIModelBoardProductList **products = &slot->products;
        SGIModelGraphicsPropertyList **place = &slot->placement;
        g_autofree char *bus = g_strdup_printf("%s-head-%c.0", module->id,
                                               slots[i].head);
        g_autofree char *addr = g_strdup_printf("%u", slots[i].slot);

        slot->name = g_strdup_printf("m%u-pci%u-%u", io7->module_index,
                                     slots[i].bus, slots[i].slot);
        slot->local_name = g_strdup_printf("pci%u-%u", slots[i].bus,
                                           slots[i].slot);
        slot->description = g_strdup_printf("PCI bus %u slot %u of an I-brick",
                                            slots[i].bus, slots[i].slot);
        slot->at = g_strdup(module->at);
        slot->has_placement = true;
        describe_setting(&place, "bus", bus);
        describe_setting(&place, "addr", addr);
        QAPI_LIST_APPEND(products, describe_product(
            "fibre-channel", "a QLogic ISP2200 Fibre Channel adapter",
            "qlogic-isp2200", NULL, NULL));
        QAPI_LIST_APPEND(*tail, slot);
    }
}

static void describe_board_slots(Describe *d)
{
    SGIModelBoardSlotList **tail = &d->parts->board_slots;

    /* The base I/O choice is every module's, so it is at none of them. */
    for (const SGIModelIoBoardList *e = d->t->io_boards;
         e && !d->parts->board_slots; e = e->next) {
        SGIModelIoBoardPreset preset = e->value->preset;

        if (!g_strcmp0(e->value->label, "io1") &&
            (preset == SGI_MODEL_IO_BOARD_PRESET_IO6 ||
             preset == SGI_MODEL_IO_BOARD_PRESET_IO6G)) {
            QAPI_LIST_APPEND(tail, describe_baseio_slot(
                preset == SGI_MODEL_IO_BOARD_PRESET_IO6));
        }
    }
    for (const SGIModelXioSlotList *e = d->t->xio_slots; e; e = e->next) {
        unsigned int module = SGI_MODEL_NTH(
            d->t->crossbars, e->value->crossbar_index)->module_index;
        g_autofree char *name = sgi_model_slot_name(d->t, module,
                                                    e->value->label);
        SGIModelBoardSlot *slot = describe_xio_slot(name, e->value->label);

        slot->at = describe_at(d, module);
        QAPI_LIST_APPEND(tail, slot);
    }
    for (const SGIModelIoBoardList *e = d->t->io_boards; e; e = e->next) {
        if (e->value->preset == SGI_MODEL_IO_BOARD_PRESET_IO7) {
            describe_ibrick_slots(d, e->value, &tail);
        }
    }
    d->parts->has_board_slots = d->parts->board_slots;
}

/* ---- Properties ---- */

/* Property @name, and with a default how well that one is known. */
static SGIPropertyUse *describe_use(Describe *d, const char *name,
                                    const char *value, const char *provenance)
{
    SGIPropertyUse *use = g_new0(SGIPropertyUse, 1);

    use->name = g_strdup(name);
    use->q_default = g_strdup(value);
    use->default_provenance = g_strdup(value ? provenance : NULL);
    QAPI_LIST_APPEND(d->property, use);
    return use;
}

static void describe_choice(Describe *d, const char *name, const char *value)
{
    describe_use(d, name, value, "approximated");
}

static void G_GNUC_PRINTF(3, 4)
describe_key(SGIPropertySlots *slots, char *key, const char *label, ...)
{
    strList **keys = &slots->keys, **labels = &slots->labels;
    va_list args;

    while (*keys) {
        keys = &(*keys)->next;
        labels = &(*labels)->next;
    }
    va_start(args, label);
    QAPI_LIST_APPEND(keys, key);
    QAPI_LIST_APPEND(labels, g_strdup_vprintf(label, args));
    va_end(args);
}

static SGIPropertySlots *describe_slots(SGIPropertyUse *use,
                                        SGIPropertyScope scope)
{
    use->slots = g_new0(SGIPropertySlots, 1);
    use->slots->scope = scope;
    return use->slots;
}

/*
 * The board records the L1 takes: a Fuel's or IP53 machine's node board's,
 * and for each Origin 300 module its node and I/O boards'.
 */
static void describe_identity_records(Describe *d)
{
    static const char *const names[] = { "chassis-eeprom", "board-eeprom" };
    unsigned int nodes = QAPI_LIST_LENGTH(d->t->nodes);
    bool io = describe_family(d, "origin300");
    bool fuel = describe_family(d, "fuel");

    if (!fuel && !io && !d->t->ip53_runtime) {
        return;
    }
    for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
        SGIPropertyUse *use = describe_use(d, names[i], NULL, NULL);
        SGIPropertySlots *slots = describe_slots(use,
                                                 SGI_PROPERTY_SCOPE_BOARD);

        use->group = g_strdup(fuel ? "fuel-node-records" : NULL);
        for (unsigned int b = 0; b < (io ? 2 * nodes : 1); b++) {
            describe_key(slots, g_strdup_printf("%u", b), "node %u %s-board",
                         b / 2, b % 2 ? "io" : "node");
        }
    }
    if (fuel) {
        static const char *const members[] = { "chassis-eeprom",
                                               "board-eeprom" };
        SGIPropertyGroup *group = g_new0(SGIPropertyGroup, 1);
        strList **member = &group->members;
        SGIPropertyGroupList **tail = &d->parts->property_groups;

        group->name = g_strdup("fuel-node-records");
        for (unsigned int i = 0; i < ARRAY_SIZE(members); i++) {
            QAPI_LIST_APPEND(member, g_strdup(members[i]));
        }
        QAPI_LIST_APPEND(tail, group);
        describe_use(d, "fuel-mac-eeprom", NULL, NULL);
    }
}

static void describe_origin300_properties(Describe *d)
{
    unsigned int dimms = DESCRIBE_ORIGIN300_DIMMS *
                         QAPI_LIST_LENGTH(d->t->nodes);
    SGIPropertySlots *slots = describe_slots(
        describe_use(d, "spd-eeprom", NULL, NULL), SGI_PROPERTY_SCOPE_DIMM);
    SGIPropertySlots *parts;

    for (unsigned int i = 0; i < dimms; i++) {
        describe_key(slots, g_strdup_printf("%u", i), "node %u DIMM %u",
                     i / DESCRIBE_ORIGIN300_DIMMS,
                     i % DESCRIBE_ORIGIN300_DIMMS);
    }
    describe_use(d, "brick-serial", NULL, NULL);
    describe_choice(d, "debug-switches", "0");
    describe_choice(d, "origin300-l1cmd-compat", "off");
    if (!d->t->io_assemblies) {
        return;
    }
    slots = describe_slots(describe_use(d, "controller-brick-serial", NULL,
                                        NULL), SGI_PROPERTY_SCOPE_CONTROLLER);
    parts = describe_slots(describe_use(d, "controller-board-eeprom", NULL,
                                        NULL),
                           SGI_PROPERTY_SCOPE_CONTROLLER_COMPONENT);
    for (const SGIModelIoAssemblyList *e = d->t->io_assemblies; e;
         e = e->next) {
        unsigned int c = e->value->controller_index;

        describe_key(slots, g_strdup_printf("%u", c),
                     "expansion controller %u", c);
        for (unsigned int k = 0; k < 4; k++) {
            describe_key(parts, g_strdup_printf("%u/%u", c, k),
                         "expansion controller %u component %u", c, k);
        }
    }
}

/* The firmware's names for the switch values; a launch ORs the ones named. */
static void describe_dip_switches(Describe *d)
{
    static const struct {
        const char *name;
        unsigned int value;
        const char *description;
    } switches[] = {
        { "no-diag", 0x01, "skip the PROM's power-on diagnostics" },
        { "heavy-diag", 0x02 }, { "mfg-diag", 0x03 }, { "verbose", 0x04 },
        { "global-pod", 0x08, "stop in power-on diagnostics mode on a machine "
          "of several node boards, which arbitrates across its modules" },
        { "local-pod", 0x10, "stop in power-on diagnostics mode on a machine "
          "of one node board" },
        { "no-mem-pod", 0x18 }, { "default-env", 0x20 },
        { "bypass-io6", 0x40 }, { "no-global-master", 0x80 },
    };
    SGIPropertyUse *use = describe_use(d, "dip-switches", NULL, NULL);
    SGIPropertyChoiceList **tail = &use->choices;

    use->has_choices = true;
    for (unsigned int i = 0; i < ARRAY_SIZE(switches); i++) {
        SGIPropertyChoice *choice = g_new0(SGIPropertyChoice, 1);

        choice->name = g_strdup(switches[i].name);
        choice->value = switches[i].value;
        choice->description = switches[i].description ?
            g_strdup(switches[i].description) :
            g_strdup_printf("the firmware's %s switch", switches[i].name);
        QAPI_LIST_APPEND(tail, choice);
    }
}

/* The default pipe's raster managers, and the depth of every pipe. */
static void describe_graphics_properties(Describe *d)
{
    const SGIModelGraphicsSlotList *slots =
        d->t->graphics ? d->t->graphics->slots : NULL;
    const SGIModelGraphicsPropertyList *setting = NULL;
    bool kona = false;

    for (const SGIModelGraphicsSlotList *e = slots; e; e = e->next) {
        if (e->value->q_default && !setting) {
            setting = e->value->q_default->settings;
        }
        for (const SGIModelGraphicsFamilyList *f = e->value->families; f;
             f = f->next) {
            kona |= f->value->family == SGI_MODEL_GRAPHICS_FAMILY_KIND_KONA;
        }
    }
    while (setting && !g_str_equal(setting->value->name, "rm-count")) {
        setting = setting->next;
    }
    if (setting && describe_family(d, "origin3000")) {
        describe_use(d, "rm-count", setting->value->value, "inferred");
    }
    if (kona) {
        describe_use(d, "pixel-depth", NULL, NULL);
        describe_use(d, "display", NULL, NULL);
    }
}

static void describe_properties(Describe *d)
{
    const SGIModelTopology *t = d->t;
    unsigned int cpus = 0;
    bool l2 = false, l1 = false;

    if (t->generation == SGI_MODEL_GENERATION_IA64) {
        return;
    }
    if (t->generation == SGI_MODEL_GENERATION_SN0) {
        describe_dip_switches(d);
    } else {
        describe_use(d, "bedrock-revision", NULL, NULL);
        describe_use(d, "l1-type-code", NULL, NULL);
        describe_use(d, "l1-revision", NULL, NULL);
    }
    if (describe_family(d, "origin300") || describe_family(d, "fuel")) {
        describe_use(d, "ioc3-subsystem-id", NULL, NULL);
    }
    describe_identity_records(d);
    if (describe_family(d, "origin300")) {
        describe_origin300_properties(d);
    } else if (describe_family(d, "origin3000")) {
        for (const uint32List *n = d->build->population; n; n = n->next) {
            cpus += n->value;
        }
        describe_choice(d, "poll-sleep",
                        cpus >= SGI_POLL_SLEEP_DEFAULT_ON_CPUS ? "on" : "off");
    }
    for (const SGISerialLineList *e = d->parts->serial_lines; e; e = e->next) {
        l2 |= !g_strcmp0(e->value->setting, "l2-controller");
        l1 |= !g_strcmp0(e->value->setting, "l1-controller");
    }
    if (l2) {
        describe_choice(d, "l2-controller", "off");
    }
    if (l1) {
        describe_choice(d, "l1-controller", "behavioural");
    }
    if (t->junk_uart != -1) {
        describe_use(d, "junk-uart", NULL, NULL);
    }
    describe_graphics_properties(d);
    describe_choice(d, "idle-detect", "off");
}

/* How well a C-brick processor module's own values are known. */
static const char *describe_processor_basis(const Describe *d,
                                            const char *name, uint64_t value)
{
    if (!describe_family(d, "origin3000")) {
        return g_str_equal(name, "board-id-word") ? "approximated" :
                                                    "inferred";
    }
    if (g_str_equal(name, "board-id-word")) {
        return value == 3 ? "inferred" : "approximated";
    }
    /* The R14000's revisions are established for the part. */
    return g_str_equal(name, "prid") && (value == 0xf14 || value == 0xf24) ?
           "established" : "inferred";
}

static void describe_register(Describe *d, const char *name, bool known,
                              uint64_t value, const char *format)
{
    g_autofree char *text = !known ? NULL :
        *format == 'x' ? g_strdup_printf("0x%" PRIx64, value) :
                         g_strdup_printf("%" PRIu64, value);

    describe_use(d, name, text, describe_processor_basis(d, name, value));
}

/* The properties the fitted processor brings, on every machine. */
static void describe_processor_properties(Describe *d)
{
    const SGIModelProcessor *p = d->build->processor;
    const SGIModelBedrockConfig *bedrock = d->t->nodes->value->bedrock;

    switch (d->t->generation) {
    case SGI_MODEL_GENERATION_SN1:
        describe_register(d, "board-id-word",
                          bedrock && bedrock->has_board_id_word,
                          bedrock ? bedrock->board_id_word : 0, "u");
        /* fall through */
    case SGI_MODEL_GENERATION_SN0:
    case SGI_MODEL_GENERATION_IP30:
        describe_register(d, "prid", p->has_prid, p->prid, "x");
        if (g_str_equal(p->kind, "R12000")) {
            describe_register(d, "fpu-id", p->has_fpu_prid, p->fpu_prid, "x");
        }
        break;
    case SGI_MODEL_GENERATION_IP32:
        /* The R12000's configuration word stays big-endian. */
        if (!g_str_equal(p->kind, "R12000")) {
            describe_use(d, "big-endian", NULL, NULL);
        }
        break;
    case SGI_MODEL_GENERATION_IP12:
        describe_choice(d, "aud1", "off");
        break;
    default:
        break;
    }
}

SGIMachineParts *sgi_describe_parts(const SGIMachineBuild *build)
{
    Describe d = {
        .build = build,
        .t = build->record,
        .family = build->record->product,
    };

    d.parts = build->parts ? QAPI_CLONE(SGIMachineParts, build->parts) :
                             g_new0(SGIMachineParts, 1);
    if (d.t->graphics) {
        d.parts->graphics = QAPI_CLONE(SGIModelGraphics, d.t->graphics);
    }
    d.property = &d.parts->properties;
    if (build->parts) {
        describe_fitted_lines(&d);
        if (d.t->generation == SGI_MODEL_GENERATION_IA64) {
            describe_ia64_start_input(&d);
        }
        while (*d.property) {
            d.property = &(*d.property)->next;
        }
        describe_processor_properties(&d);
        return d.parts;
    }
    d.scsi = &d.parts->scsi_buses;
    d.network = &d.parts->networks;
    d.line = &d.parts->serial_lines;
    d.parts->stores = sgi_describe_stores(d.t);
    describe_firmware(&d);
    describe_board_slots(&d);
    describe_ports(&d);
    if (d.t->generation == SGI_MODEL_GENERATION_IA64) {
        describe_ia64_lines(&d);
        describe_console(&d);
        describe_ia64_start_input(&d);
    } else if (d.t->generation == SGI_MODEL_GENERATION_SN1) {
        describe_sn1_lines(&d);
        describe_console(&d);
    } else {
        describe_sn0_lines(&d);
    }
    describe_properties(&d);
    describe_processor_properties(&d);
    return d.parts;
}
