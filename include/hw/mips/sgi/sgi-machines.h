/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The compiled SGI machine catalogue: hw/mips/sgi/sgi-machines.json,
 * embedded into the emulator at build time and parsed into the
 * QAPI-generated types qapi/sgi-machines.json declares.
 */

#ifndef HW_MIPS_SGI_SGI_MACHINES_H
#define HW_MIPS_SGI_SGI_MACHINES_H

#include "qapi/qapi-types-sgi-machines.h"
#include "qapi/error.h"

/*
 * The catalogue version this reader understands: 3, under which every
 * topology name is unique, so a name selects one record and its board.
 * A reader of another version would take the first record of a name,
 * so it must refuse.
 */
#define SGI_MACHINES_VERSION 3

/*
 * The whole catalogue, parsed on first use: slow, so machines use the
 * summaries below. Never NULL: a malformed embedded catalogue aborts.
 */
const SGIMachines *sgi_machines(void);

/*
 * Every record in order, partial: only the members the embed script lists
 * are set, the rest NULL or 0. sgi_model_find_topology() gives a whole one.
 */
const SGIModelTopologyList *sgi_model_partial_topologies(void);
const SGIModelOfferingList *sgi_model_partial_offerings(void);

/* The catalogue's topology named @name, parsed on first use, or NULL. */
const SGIModelTopology *sgi_model_find_topology(const char *name);

/*
 * The topology name a product boots with when topology= is omitted, or NULL
 * when @product has no unambiguous default: a topology named exactly like
 * @product is its default; a product with only one topology has an unambiguous
 * default regardless of its name.
 */
const char *sgi_model_default_topology(const char *product);

/*
 * The topology @product's -M machine class describes itself and sizes its
 * -smp and -m defaults from, whether or not the product also requires
 * topology=; NULL when the catalogue names none.
 */
const SGIModelTopology *sgi_model_machine_topology(const char *product);

/*
 * Refuse endpoints whose runtime construction is not implemented, before
 * population selection can drop or misclassify their records.
 */
bool sgi_model_check_runtime_endpoints(const SGIModelTopology *t, Error **errp);

/*
 * Whether @t is one of @product's topologies: topology= is product-scoped,
 * so a name is @product itself or starts with "@product-".
 */
bool sgi_model_topology_matches_product(const SGIModelTopology *t,
                                        const char *product);

/*
 * @machines' topology named @name if it is one of @product's, or NULL.
 * A topology name is unique in the catalogue, so it fixes the record,
 * its board included.
 */
const SGIModelTopology *sgi_model_product_topology(
    const SGIMachines *machines, const char *product, const char *name);

/*
 * sgi_model_product_topology() on the embedded catalogue, parsing only one
 * record.
 */
static inline const SGIModelTopology *sgi_model_find_product_topology(
    const char *product, const char *name)
{
    const SGIModelTopology *t = sgi_model_find_topology(name);

    return t && sgi_model_topology_matches_product(t, product) ? t : NULL;
}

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
 * The offering a -M option string selects: "<machine>[,topology=T]
 * [,nodes=N][,processor=P]", resolved as the machine resolves it. The
 * product's offerings supply the default when topology= is absent. An
 * absent processor= selects the nodes' own part. Any other option is
 * refused, since the catalogue does not describe it. Offerings of one
 * topology, node count and processor differ only in CPU population, so
 * this returns the first; its storage and init-inputs describe them all.
 * The option string carries no CPU count, so for a topology with board
 * variants the offering may be any board's: those differ in more than
 * population, and a caller that needs one board must match the -smp
 * itself.
 */
const SGIModelOffering *sgi_model_resolve_options(const SGIMachines *machines,
                                                  const char *options,
                                                  Error **errp);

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
