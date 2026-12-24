/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The SGI machine catalogue: hw/mips/sgi/catalogue, embedded into the
 * emulator at build time. A machine type is either built from one of a few
 * fixed records (qapi/sgi-topologies.json) or assembled from modules.
 * qapi/sgi-machines.json is the public side.
 */

#ifndef HW_MIPS_SGI_SGI_MACHINES_H
#define HW_MIPS_SGI_SGI_MACHINES_H

#include "qapi/qapi-types-sgi-machines.h"
#include "qapi/qapi-types-sgi-topologies.h"
#include "qapi/error.h"

/* One machine type. */
typedef struct SGIMachineEntry {
    const char *name;
    /* The emulator that runs its firmware: qemu-system-@target. */
    const char *target;
    /* Its fixed records, or NULL for a machine assembled from @modules. */
    const char *const *builds;
    const char *const *modules;
    /* Its SGIMachine, without @sizes when it is assembled. */
    const char *describe;
} SGIMachineEntry;

/* One fixed record. */
typedef struct SGIBuildEntry {
    const char *name;
    const char *build;
    /* Its SGIMachineParts, or NULL for sgi_describe_parts() to work out. */
    const char *parts;
} SGIBuildEntry;

/* One module type: what its parts are named for, and a record per board. */
typedef struct SGIModuleEntry {
    const char *name;
    const char *root;
    const char *type;
    const char *const *records;
} SGIModuleEntry;

/* A machine asked for. Zero and NULL members are left to the machine. */
typedef struct SGIMachineRequest {
    unsigned int cpus;
    unsigned int nodes;
    const uint32List *population;
    const char *processor;
    const SGIModuleList *modules;
    /* Whether @cables, which may be empty, replace the standard ones. */
    bool has_cables;
    const SGICableList *cables;
} SGIMachineRequest;

/* The one exact machine a request gives. */
typedef struct SGIMachineBuild {
    const SGIMachineEntry *machine;
    /* The record it is built from, with its processors fitted. */
    SGIModelTopology *record;
    uint32List *population;
    /* Its processors, and the choice that brought them where there is one. */
    const SGIModelProcessor *processor;
    const SGIModelProcessorOption *option;
    /* What it is assembled from; NULL for a fixed machine. */
    SGIModuleList *modules;
    SGICableList *cables;
    /* The fixed record's SGIMachineParts, or NULL. */
    const SGIMachineParts *parts;
} SGIMachineBuild;

/* Every machine type, ending with a NULL name. */
const SGIMachineEntry *sgi_machine_entries(void);

/* Machine type @name, or NULL. */
const SGIMachineEntry *sgi_machine_entry(const char *name);

/* The description of @m, parsed on first use. */
const SGIMachine *sgi_machine_describe(const SGIMachineEntry *m);

/* The module types the machines of qemu-system-@target are assembled from. */
SGIModuleTypeList *sgi_module_types(const char *target);

/* The version of the description, and its property definitions' JSON. */
const SGIMachinesSchema *sgi_machines_schema(void);
const char *sgi_machines_properties(void);

/*
 * The machine @request asks of machine type @machine, or NULL with why not
 * added to @problems. Free it with sgi_machine_build_free().
 */
SGIMachineBuild *sgi_machine_build(const char *machine,
                                   const SGIMachineRequest *request,
                                   SGIMachineProblemList **problems);

/* sgi_machine_build(), with the first problem as an error. */
SGIMachineBuild *sgi_machine_build_or_error(const char *machine,
                                            const SGIMachineRequest *request,
                                            Error **errp);

/*
 * The configuration of fixed record @t that @request asks for, the first
 * there is where it leaves a choice. NULL without an error when @t has none.
 */
SGIMachineBuild *sgi_machine_build_record(const SGIModelTopology *t,
                                          const SGIMachineRequest *request,
                                          Error **errp);
void sgi_machine_build_free(SGIMachineBuild *build);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(SGIMachineBuild, sgi_machine_build_free)

/* Add a problem to the end of @problems. */
void G_GNUC_PRINTF(4, 5) sgi_machine_problem(SGIMachineProblemList **problems,
                                             SGIMachineProblemCode code,
                                             const char *part,
                                             const char *format, ...);

/* What a launch may choose about @build: its stores, buses, slots and so on. */
SGIMachineParts *sgi_describe_parts(const SGIMachineBuild *build);

/* The stores of a machine of record @t, or of one module of its record. */
SGIStoreList *sgi_describe_stores(const SGIModelTopology *t);

/*
 * Whether @board has an Ethernet that takes the machine's address plus its
 * place among them, with in @bcm5701, unless NULL, whether that is a BCM5701.
 */
bool sgi_describe_ethernet(const SGIModelIoBoard *board, bool *bcm5701);

/* Whether a base I/O board carries a USB controller. */
bool sgi_describe_usb_input(const SGIModelTopology *t);

/* Every store of any machine of type @m, NULL-terminated. */
char **sgi_machine_store_names(const SGIMachineEntry *m);

/* The fixed record @name, parsed on first use, or NULL. */
const SGIModelTopology *sgi_model_find_topology(const char *name);

/* The processors @m has with no -smp, and the most any -smp can ask for. */
unsigned int sgi_machine_default_cpus(const SGIMachineEntry *m);
unsigned int sgi_machine_max_cpus(const SGIMachineEntry *m);

/* Processor @id of @m, or its default when @id is NULL, or NULL. */
const SGIProcessor *sgi_machine_processor(const SGIMachineEntry *m,
                                          const char *id);

/* Whether a node board of @processor's takes @mib of memory. */
bool sgi_processor_takes_memory(const SGIProcessor *processor, uint64_t mib);

/*
 * What a launch calls the board or XIO slot @label of module @module: its IRIX
 * name (io5), or m<module>-io5 where another module has one of the same name.
 */
char *sgi_model_slot_name(const SGIModelTopology *t, unsigned int module,
                          const char *label);

/* Memory the record gives @node, in MiB. */
uint64_t sgi_model_node_mib(const SGIModelNode *node);

/* "4:2", the population= spelling of @cpus. */
char *sgi_population_text(const uint32List *cpus);

/* The counts of a population= value, or NULL when it is not one. */
uint32List *sgi_population_parse(const char *text);

/*
 * Refuse endpoints whose runtime construction is not implemented, before
 * population selection can drop or misclassify their records.
 */
bool sgi_model_check_runtime_endpoints(const SGIModelTopology *t, Error **errp);

/*
 * Whether @board fits a BASEIO PROM flash (an io<N>-flash store) or a
 * Timekeeper whose NVRAM persists (an nvram<N> store), by the rule the
 * catalogue generator applies when it lists a configuration's storage.
 */
bool sgi_model_io_board_has_io_flash(const SGIModelIoBoard *board);
bool sgi_model_io_board_has_nvram(const SGIModelIoBoard *board);

/*
 * The N of @board's io<N>-flash or nvram<N> store: how many of @t's
 * io_boards before @board @has accepts.
 */
unsigned int sgi_model_io_board_index(
    const SGIModelTopology *t, const SGIModelIoBoard *board,
    bool (*has)(const SGIModelIoBoard *board));

/*
 * A module system controller's configuration NVRAM (a module<N>-nvram
 * store), by the rule the catalogue generator applies: a module whose
 * Origin 2000 or Onyx2 module controller (MSC) the topology lists, or an
 * Origin 200 module one of whose fitted nodes' Hubs embeds the ELSC.
 * The store's N counts the modules before it that have one. On success
 * sgi_model_module_nvram_seed() gives the configuration, module and
 * clock-select (0x70b) bytes a new store starts with: the controller's own
 * power-up defaults, 0x02, 0 and 0x78 for the Origin 200 build, and 0 and
 * the module's initial module number for the Origin 2000 build, whose
 * 0x70b stays 0 (see sgi-sn0-module-management.c). A two-module Origin
 * 200's slave store is seeded like the master's, an approximation: its
 * controller does not initialize it, so its contents are unknown (an
 * erased part usually reads 0xff), and which store the slave Hub reaches
 * is unknown too.
 */
bool sgi_model_module_has_nvram(const SGIModelTopology *t,
                                const SGIModelModule *module);
unsigned int sgi_model_module_nvram_index(const SGIModelTopology *t,
                                          const SGIModelModule *module);
void sgi_model_module_nvram_seed(const SGIModelTopology *t,
                                 const SGIModelModule *module,
                                 uint8_t *config, uint8_t *module_number,
                                 uint8_t *clock);

/*
 * Fit @option's processor to @t: a Bedrock topology's soldered-on processors
 * are its option's, and so are the flash word, board identity word and node
 * board that go with them.
 */
void sgi_model_fit_processor_option(SGIModelTopology *t,
                                    const SGIModelProcessorOption *option);

/*
 * The topology a machine builds for @row of chassis @t: only the row's
 * node boards, Routers, cables and usable XIO slots, every index
 * renumbered to those, and a Crossbow no fitted Hub reaches left out.
 * Its node_populations holds that one row in its own numbering. Built
 * once per row and kept for the process lifetime, like the catalogue
 * itself; NULL with @errp set when the row names a record out of range
 * or keeps one that needs a node board it does not fit. I/O peers require
 * the full node, Router and cable population and retain their indices.
 * This structural view does not authorize runtime construction: machine
 * callers must separately check sgi_model_check_runtime_endpoints().
 */
const SGIModelTopology *sgi_model_population_view(
    const SGIModelTopology *t, const SGIModelNodePopulation *row,
    Error **errp);

/* The @index'th element of a QAPI list, which the caller has range-checked. */
#define SGI_MODEL_NTH(list, index) ({                                  \
    typeof_strip_qual(list) nth_ = (list);                              \
    for (size_t i_ = 0; i_ < (index); i_++) {                           \
        nth_ = nth_->next;                                              \
    }                                                                   \
    nth_->value;                                                        \
})

/* Hardware link and port bounds checked by pure topology validation. */
#define SGI_MODEL_L1_CX_BOARDS     4
#define SGI_MODEL_SN1_ROUTER_PORTS 8
#define SGI_MODEL_XIO_WIDGETS      16
#define SGI_MODEL_XIO_LINK_FIRST   0x8
#define SGI_MODEL_XIO_LINK_LAST    0xd

#define SGI_MODEL_DECLARE_LIST_ARRAY(Type, name) \
    const Type **sgi_model_##name##_array(const Type##List *list, size_t *count)

SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelNode, node);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelModule, module);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelRouter, router);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelCable, cable);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelCrossbar, crossbar);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelPciHostBridge, pci_host_bridge);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelXioAttachment, xio_attachment);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelXioSlot, xio_slot);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelIoBoard, io_board);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelPciFunction, pci_function);
SGI_MODEL_DECLARE_LIST_ARRAY(SGIModelController, controller);
#undef SGI_MODEL_DECLARE_LIST_ARRAY

unsigned int *sgi_model_array_uint32(const uint32List *list, size_t *count);
uint64_t *sgi_model_array_uint64(const uint64List *list, size_t *count);

/* IO9 PCI function descriptors shared between preflight and wiring. */
typedef struct SGIModelIo9PciKind {
    SGIModelPciFunctionKind kind;
    const char *type;
    uint8_t revision;
    bool bridge;
} SGIModelIo9PciKind;

const SGIModelIo9PciKind *sgi_model_io9_pci_kind(SGIModelPciFunctionKind kind);
unsigned int sgi_model_io9_functions_at(const SGIModelIoBoard *board,
                                        const SGIModelPciFunction *function);
const SGIModelPciFunction *sgi_model_io9_ehci_of(
    const SGIModelIoBoard *board, const SGIModelPciFunction *ohci);
unsigned int sgi_model_io9_irq_line(const SGIModelPciFunction *function);

bool sgi_model_controller_module_owned(const SGIModelController *c);
bool sgi_model_controller_cx(const SGIModelController *c);
bool sgi_model_node_is_memory(const SGIModelNode *node);
bool sgi_model_node_is_cabled(const SGIModelNode *node);
bool sgi_model_topology_has_ip53(const SGIModelTopology *t);
SGIModelPicCompatibilityProfile sgi_model_ip53_pic_profile(
    const SGIModelTopology *t, bool runtime);
uint8_t sgi_model_ip53_host_widget(const SGIModelTopology *t);

uint64_t *sgi_model_node_accepted_mib(
    const SGIModelNode *node, const SGIModelProcessorOption *option,
    size_t *count);
const SGIModelNode *sgi_model_refuse_memory_population(
    const SGIModelTopology *t, const SGIModelProcessorOption *option,
    uint64_t per_node_mib);
char *sgi_model_accepted_memory(
    const SGIModelNode *node, const SGIModelProcessorOption *option);

/*
 * Pure topology preflight validators run before machine construction. The
 * first runs all that do not depend on the machine type.
 */
bool sgi_model_validate(const SGIModelTopology *t, Error **errp);
bool sgi_model_refuse_unbuilt_records(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_module_controllers(const SGIModelTopology *t,
                                           Error **errp);
bool sgi_model_router_takes_node(const SGIModelRouter *router,
                                 unsigned int port);
bool sgi_model_validate_router_ports(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_xio_cables(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_board_kinds(const SGIModelTopology *t,
                                    bool allow_ip53, bool runtime,
                                    Error **errp);
bool sgi_model_preflight_io_descriptors(
    const SGIModelTopology *t, bool allow_ip53_fixture,
    bool allow_ip53_runtime, bool second_pic, Error **errp);

#endif /* HW_MIPS_SGI_SGI_MACHINES_H */
