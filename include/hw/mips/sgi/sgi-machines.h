/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The SGI machine catalogue: hw/mips/sgi/catalogue, embedded into the
 * emulator at build time. Each topology has the record a machine builds
 * from (qapi/sgi-topologies.json) and the public description
 * query-sgi-machines returns (qapi/sgi-machines.json).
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
    /* What it builds with no topology=, or NULL where one must be named. */
    const char *default_topology;
} SGIMachineEntry;

/* What machine class set-up reads of one topology, and its records' JSON. */
typedef struct SGITopologyEntry {
    const char *name;
    const char *machine;
    /* Every store any node count fits, NULL-terminated. */
    const char *const *stores;
    unsigned int min_cpus;
    unsigned int max_cpus;
    /* Whether sgi_model_machine_topology() of @machine is this one. */
    bool describes_machine;
    const char *describe;
    const char *build;
} SGITopologyEntry;

/* Every machine type and topology, each ending with a NULL name. */
const SGIMachineEntry *sgi_machine_entries(void);
const SGITopologyEntry *sgi_topology_entries(void);

/* The version of the description, and its property definitions' JSON. */
const SGIMachinesSchema *sgi_machines_schema(void);
const char *sgi_machines_properties(void);

/* "a, b, c": the topologies machine type @machine builds, for a refusal. */
char *sgi_machine_topology_names(const char *machine);

/* The description of topology @name, parsed on first use, or NULL. */
const SGITopology *sgi_topology_describe(const char *name);

/* Processor module @id of @t, or its default when @id is NULL, or NULL. */
const SGIProcessor *sgi_topology_processor(const SGITopology *t,
                                           const char *id);

/* Whether @a and @b are the same counts. */
bool sgi_population_equal(const uint32List *a, const uint32List *b);

/* Whether @list holds a population of exactly the counts of @cpus. */
bool sgi_population_listed(const SGIPopulationList *list,
                           const uint32List *cpus);

/*
 * The first population @processor is fitted in, or the first of all @t's
 * when it is NULL, on @nodes node boards or, when 0, on any number of them.
 * NULL when there is none.
 */
uint32List *sgi_first_population(const SGITopology *t,
                                 const SGIProcessor *processor,
                                 unsigned int nodes);

/* Whether a node board with @processor takes @mib MiB of memory. */
bool sgi_processor_takes_memory(const SGIProcessor *processor, uint64_t mib);

/* "4:2", the population= spelling of @cpus. */
char *sgi_population_text(const uint32List *cpus);

/* The counts of a population= value, or NULL when it is not one. */
uint32List *sgi_population_parse(const char *text);

/* The build record of topology @name, parsed on first use, or NULL. */
const SGIModelTopology *sgi_model_find_topology(const char *name);

/* sgi_model_find_topology() if @machine builds @name, else NULL. */
const SGIModelTopology *sgi_model_find_product_topology(const char *machine,
                                                        const char *name);

/* The topology @machine builds with no topology=, or NULL. */
const char *sgi_model_default_topology(const char *machine);

/*
 * The topology -M @machine describes itself and sizes its -smp and -m
 * defaults from, whether or not it also requires topology=.
 */
const SGIModelTopology *sgi_model_machine_topology(const char *machine);

/* The fewest or most processors any topology of @machine takes. */
unsigned int sgi_machine_product_min_cpus(const char *machine);
unsigned int sgi_machine_product_max_cpus(const char *machine);

/*
 * Refuse endpoints whose runtime construction is not implemented, before
 * population selection can drop or misclassify their records.
 */
bool sgi_model_check_runtime_endpoints(const SGIModelTopology *t, Error **errp);

/*
 * The topology a machine builds from chassis @chassis with @nodes node
 * boards, or with its most node boards when @nodes is zero: the
 * population view of the matching row. NULL with @errp set when an
 * endpoint is not implemented, no row fits @nodes, or the row rests on
 * unknown evidence. The machine and standalone tools resolve through
 * this one function, so they agree on what a selection builds.
 */
const SGIModelTopology *sgi_model_resolve_population(
    const SGIModelTopology *chassis, unsigned int nodes, Error **errp);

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
 * The processor option @t offers under catalogue id @id, or NULL with
 * @errp naming the ids it does offer.
 */
const SGIModelProcessorOption *sgi_model_find_processor_option(
    const SGIModelTopology *t, const char *id, Error **errp);

/*
 * @view as built with @option's processor fitted: a Bedrock topology's
 * soldered-on processors are its option's, and so are the flash word and
 * node board that go with them. The option's own firmware word and node
 * board replace the topology's where it carries them. @view comes from
 * sgi_model_resolve_population() and is not modified.
 */
const SGIModelTopology *sgi_model_fit_processor_option(
    const SGIModelTopology *view, const SGIModelProcessorOption *option);

/* @t's node-population row fitting exactly @nodes node boards, or NULL. */
const SGIModelNodePopulation *sgi_model_find_population(
    const SGIModelTopology *t, unsigned int nodes);

/* @t's row with the most node boards: what a machine fits by default. */
const SGIModelNodePopulation *sgi_model_default_population(
    const SGIModelTopology *t);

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

/* Pure topology preflight validators run before machine construction. */
bool sgi_model_refuse_unbuilt_records(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_module_controllers(const SGIModelTopology *t,
                                           Error **errp);
bool sgi_model_validate_router_ports(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_xio_cables(const SGIModelTopology *t, Error **errp);
bool sgi_model_validate_board_kinds(const SGIModelTopology *t,
                                    bool allow_ip53, bool runtime,
                                    Error **errp);
bool sgi_model_preflight_io_descriptors(
    const SGIModelTopology *t, bool allow_ip53_fixture,
    bool allow_ip53_runtime, bool second_pic, Error **errp);

#endif /* HW_MIPS_SGI_SGI_MACHINES_H */
