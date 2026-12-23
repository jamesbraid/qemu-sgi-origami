/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The abstract SGI Scalable Node family machine (QOM "sgi-sn-machine"): every
 * product's machine class parents this one, which carries the family's
 * machine properties once and the builder that constructs the machine an
 * SGIModelTopology (qapi/sgi-topologies.json) records.
 */

#ifndef HW_MIPS_SGI_SN_MACHINE_H
#define HW_MIPS_SGI_SN_MACHINE_H

#include "hw/core/boards.h"
#include "hw/mips/sgi/sgi-machines.h"

#define TYPE_SGI_SN_MACHINE MACHINE_TYPE_NAME("sgi-sn")

typedef struct SGIMachineState SGIMachineState;
typedef struct SGIMachineClass SGIMachineClass;

DECLARE_OBJ_CHECKERS(SGIMachineState, SGIMachineClass,
                     SGI_MACHINE, TYPE_SGI_SN_MACHINE)

struct SGIMachineClass {
    /* < private > */
    MachineClass parent_class;

    /* < public > */
    /* The family whose code builds it ("origin3000"). */
    const char *product;
    /*
     * The SN0 node board's bank wiring and sizes (sn0.h): Origin 200's IP29
     * or Origin 2000's IP27. NULL, as a fixture leaves it, is IP29.
     */
    const struct SN0ModelMemory *node_memory;
    /*
     * The record to build, in place of what the machine properties select.
     * Only a qtest machine type sets it, for a shape no product has.
     */
    const SGIModelTopology *test_topology;
};

/*
 * Exposed for the builder's fixture (tests/qtest/sn-builder-test.c): the real
 * builder, for a qtest-only machine class that sets test_topology and only
 * calls this when its property turns it on. It stays inert for qom-test and
 * test-hmp's blanket, property-free instantiation of every registered machine
 * type.
 */
void sgi_machine_init(MachineState *machine);

/* True once preflight has applied the topology's IP53 runtime profile. */
bool sgi_machine_ip53_runtime_enabled(MachineState *machine);

/*
 * Describe the machine type's class from its catalogue entry, and add the
 * properties that select and store what it builds. @family names the code
 * that builds it. Every product's class init calls this.
 */
void sgi_machine_class_set_product(ObjectClass *oc, const char *family);

/*
 * Copies the machine's chassis-eeprom/board-eeprom/spd-eeprom identity-record
 * file lists onto an L1 device before it is realized. Takes the L1 explicitly
 * because it lives on the node (sgi-sn1-node), while the file lists it reads
 * are machine properties. With several Bedrock nodes each list splits evenly,
 * node_index taking its share in order, since each chassis's L1 reads only
 * its chassis's parts; a list that does not divide evenly is refused.
 */
bool sgi_machine_set_l1_identity_records(MachineState *machine,
                                         DeviceState *l1,
                                         unsigned int node_index,
                                         Error **errp);

/*
 * Gives an L1 the machine's system serial before it is realized, unless the
 * device already has one. Every L1 of a machine gets the same text, which
 * the guest reads as its system id and licensing host id. A machine whose L1
 * answers with its station address (the Fuel) is left alone.
 */
void sgi_machine_set_l1_system_serial(MachineState *machine, DeviceState *l1);

/*
 * @node's position in the topology's node list, the index the identity
 * records and L1 defaults are split by. It need not equal the NASID; a
 * node the machine did not build from its topology answers its NASID.
 */
unsigned int sgi_machine_bedrock_node_index(MachineState *machine,
                                            DeviceState *node);

/*
 * The -serial lines a Bedrock node takes, a block of this many per node in
 * node order: its L1, then its IO-8's IOC3 port A, port B, and the two record
 * lines. Node 0's block is the one-chassis machine's lines 0 to 4.
 */
#define SGI_SN1_SERIAL_LINES_PER_NODE 5

static inline unsigned int sgi_sn1_serial_line(unsigned int node_index,
                                               unsigned int line)
{
    return node_index * SGI_SN1_SERIAL_LINES_PER_NODE + line;
}

#endif /* HW_MIPS_SGI_SN_MACHINE_H */
