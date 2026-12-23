/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI SN0 Hub ASIC: one 8 MB register window per node, reached through either
 * half of the crossbar's widget 1 window.
 */

#ifndef HW_MISC_SGI_HUB_H
#define HW_MISC_SGI_HUB_H

#include "qemu/units.h"
#include "hw/1wire/onewire.h"
#include "hw/core/clock.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "qemu/timer.h"
#include "qemu/seqlock.h"
#include "hw/core/sysbus.h"
#include "hw/char/serial-mm.h"
#include "hw/i2c/pcf8584.h"
#include "hw/misc/sgi-pio-forward.h"
#include "hw/misc/sgi-board-record.h"
#include "hw/misc/sgi-elsc.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/pi-gfx.h"
#include "system/memory.h"
#include "qom/object.h"

#define TYPE_SGI_HUB "sgi-hub"
OBJECT_DECLARE_SIMPLE_TYPE(SGIHubState, SGI_HUB)

/*
 * "slot-bits" for a node in no numbered slot: the slot-identity register
 * keeps its reset pattern.
 */
#define SGI_HUB_SLOT_BITS_UNDRIVEN 0xff

/*
 * The whole -serial assignment in one place: an index collision between two
 * files is invisible at either call site. Every module carries the same set
 * of serial connectors, so the lines are node-major with a fixed stride: node
 * n owns the block [6n, 6n+6). Within a block, port A of the base I/O
 * controller comes first (also the firmware console), then port B, then the
 * system controller's AUX port (where firmware redirects after a failed
 * diagnostic), then the bring-up port, then the two base I/O transmit
 * records. One physical connector per module means one backend per module, so
 * each module's ports take their own indices rather than sharing the first
 * module's: a machine that handed index 2 to two modules' controllers could
 * not launch with that backend provisioned. The six constants below are
 * offsets within a node's block; SN0_NODE_SERIAL() turns a (node, offset)
 * pair into the -serial index, and for node 0 the offset already is that
 * index. The bring-up port has no shipped connector and exists on node 0
 * only. The two record lines have no connector either: they are write-only
 * sinks taking what each serial port transmitted, so a console consumer that
 * stops reading cannot starve the record. The machine resolves these indices
 * and hands each Hub its own backend; the Hub never calls serial_hd() itself.
 */
#define SN0_SERIAL_LINES_PER_NODE  6

#define SN0_IOC3_SERIAL_A_CHARDEV  0
#define SN0_IOC3_SERIAL_B_CHARDEV  1
#define SN0_ELSC_CHARDEV           2
#define SN0_JUNK_UART_CHARDEV      3
#define SN0_IOC3_RECORD_A_CHARDEV  4
#define SN0_IOC3_RECORD_B_CHARDEV  5

#define SN0_NODE_SERIAL(node, offset) \
    ((node) * SN0_SERIAL_LINES_PER_NODE + (offset))

/* Timer callback argument: which processor's comparator fired. */
typedef struct SGIHubCounterLine {
    SGIHubState *hub;
    unsigned index;
} SGIHubCounterLine;

#define SGI_HUB_WINDOW_SIZE (8 * MiB)

/* Processor sockets a node has, which makes every A/B register a pair. */
#define SGI_HUB_PROCESSORS  2

#define SGI_HUB_META_ROUTES  32
#define SGI_HUB_LOCAL_ROUTES 16

/* The two pending banks, of 64 interrupt numbers each. */
#define SGI_HUB_PENDING_BANKS 2
#define SGI_HUB_BANK_BITS     64

/* The two identical block transfer engines in the Hub's I/O section. */
#define SGI_HUB_BTES 2

/* The memory/directory section's performance counters, 0 to 5. */
#define SGI_HUB_MD_PERF_CNTS 6

#define SGI_HUB_BWIN_ENTRIES 7
#define SGI_HUB_BWIN_SIZE    (512 * MiB)
#define SGI_HUB_BWIN_TOTAL   (SGI_HUB_BWIN_ENTRIES * SGI_HUB_BWIN_SIZE)

/*
 * The XIO widget numbers the Hub's window decode names, and its own: the
 * address map puts the Hub at widget 1, which is also what the widget
 * control register's number field resets to.
 */
#define SGI_HUB_XIO_WIDGETS 16
#define SGI_HUB_XIO_WIDGET  1
#define SGI_HUB_XIO_WIDGET_SHIFT 34

#define SGI_HUB_POPULATION_I2C_CONTROLLER   (1U << 0)
#define SGI_HUB_POPULATION_ELSC               (1U << 1)
#define SGI_HUB_POPULATION_ALL               ((1U << 2) - 1)

typedef enum SGIHubOneWireKind {
    SGI_HUB_ONEWIRE_NONE = 0,
    SGI_HUB_ONEWIRE_BLANK_DS2505,
} SGIHubOneWireKind;

/* The four uncached spaces a node-qualified physical address selects. */
#define SGI_HUB_CLAIM_SPACES  4

/*
 * The views the Hub's claim aliases fill: one per attached processor, and one
 * for the Hub's own engines, which address memory as a processor does minus
 * the per-processor pieces.
 */
#define SGI_HUB_CLAIM_VIEWS   (SGI_HUB_PROCESSORS + 1)
#define SGI_HUB_DEVICE_VIEW   SGI_HUB_PROCESSORS

/*
 * The nameless low window the cached-alias size bounds: the memory space's,
 * one per processor view. The register's domain is the cached space alone
 * (CALIAS_BASE is the cached base in the public alias table). The machine
 * pre-creates each window at the largest size the register encodes; the Hub
 * only resizes and gates it.
 */
#define SGI_HUB_CALIAS_MAX_SIZE (64 * MiB)

struct SGIHubState {
    SysBusDevice parent_obj;

    MemoryRegion regs;

    /*
     * The PCF8584 mapped over this window's I2C addresses; embedded because
     * the bus it masters belongs to this node.
     */
    PCF8584State i2c;

    /* Properties selecting the board population and I2C placement. */
    uint32_t population;
    uint64_t i2c_controller_offset;
    uint8_t i2c_elsc_addr;
    uint8_t i2c_nvram_first_addr;
    uint32_t i2c_nvram_pages;
    /*
     * The ELSC's configuration NVRAM: the block node or drive backing it,
     * or NULL, and the configuration, module and clock-select bytes an
     * unbacked store starts with.
     */
    char *i2c_nvram_drive;
    uint8_t i2c_nvram_config;
    uint8_t i2c_nvram_module;
    uint8_t i2c_nvram_clock;
    uint8_t onewire_kind;

    /* Diagnostic reference; the I2C bus retains object ownership. */
    SGIElscState *elsc;

    /* The seven big windows, as one region for the machine to place. */
    MemoryRegion bwin;
    MemoryRegion bwin_window[SGI_HUB_BWIN_ENTRIES];
    MemoryRegion bwin_io_window[SGI_HUB_BWIN_ENTRIES];
    MemoryRegion bwin_empty;

    /*
     * The widget-addressed XIO space the small and big windows reach, and
     * the widget stride within it, both the machine's to define. This
     * Hub's I/O interface fills it from its link peer.
     */
    MemoryRegion *xio;
    uint32_t xio_widget_shift;

    /*
     * The I/O interface's XIO port. Its two receiving faces: packet_face
     * takes an inbound 48-bit XIO address into the memory or I/O view,
     * and widget_face answers a peer's programmed I/O to this Hub's own
     * widget number. Within packet_face, packet_memory maps the memory view
     * straight onto the engines' claim view and packet_decode handles the
     * rest: interrupt-modify writes, the identity probe and refusals.
     * io_out carries a big window whose translation entry selects the
     * widget's I/O space, turning its widget-addressed access into a packet
     * on the link. The rest is what the link peer offered:
     * its processor face, placed in the XIO space, and its packet fabric.
     */
    MemoryRegion ii_packet_face;
    MemoryRegion ii_packet_decode;
    MemoryRegion ii_packet_memory;
    MemoryRegion ii_widget_face;
    MemoryRegion ii_io_out;
    MemoryRegion ii_peer_widget[SGI_HUB_XIO_WIDGETS];
    MemoryRegion ii_local_register_view;
    AddressSpace ii_inbound_as;
    AddressSpace ii_local_registers_as;
    AddressSpace ii_peer_packets_as;
    bool ii_connected;
    /* The far end's reset input, where a warm reset from ILCSR goes. */
    qemu_irq ii_reset_out;

    /*
     * The processor interface's I/O-space path: each processor's own
     * physical view (the machine's to define, one per populated slice),
     * reached through a Hub region the machine places over that
     * processor's uncached I/O space, so every I/O-space request a
     * processor makes passes the Hub, which records one that fails.
     */
    MemoryRegion *cpu_sysmem[SGI_HUB_PROCESSORS];
    uint64_t io_space_base;
    struct SGIHubProcessorPath {
        struct SGIHubState *hub;
        unsigned int slice;
    } pi_path[SGI_HUB_PROCESSORS];
    AddressSpace pi_view_as[SGI_HUB_PROCESSORS];
    /* Each slice's I/O-space forwarding into pi_view_as. */
    SGIPioForward pi_forward[SGI_HUB_PROCESSORS];
    MemoryRegion pi_io[SGI_HUB_PROCESSORS];
    bool pi_io_installed;

    /* The engines' view of the fabric: the device claim view, as a space. */
    AddressSpace bte_as;

    /*
     * This Hub's one network port's cable, and the fixed physical position
     * (the machine bus stride, its own node index) this Hub itself sits at,
     * independent of whatever node number firmware programs. Every other Hub
     * in the machine, including this one, in the same canonical stride order,
     * for the claim-alias walk below; set once before realize with
     * sgi_hub_set_net_peers().
     */
    SGINetCableState *net_cable;
    uint32_t stride;
    SGIHubState **net_peers;
    unsigned int net_peer_count;

    /*
     * The claim overlays: per view, one alias per uncached space per peer
     * Hub, placed at the node number that peer currently holds. This Hub
     * discovers that number by a hop-by-hop walk through its own port and
     * aims the alias at the peer's own stride in the canonical map, over an
     * error floor across every stride. The machine wires the per-view
     * containers, the canonical map the aliases resolve into, and the
     * geometry; the Hub owns the regions and moves them whenever its own
     * derived reachability changes.
     */
    MemoryRegion *claim_view[SGI_HUB_CLAIM_VIEWS];
    MemoryRegion *claim_target;
    uint32_t claim_node_shift;
    uint32_t claim_space_shift;
    MemoryRegion *claim_alias[SGI_HUB_CLAIM_VIEWS][SGI_HUB_CLAIM_SPACES];
    MemoryRegion claim_error[SGI_HUB_CLAIM_VIEWS][SGI_HUB_CLAIM_SPACES];
    bool claim_ready;

    /*
     * The nameless low memory window this Hub's cached-alias size bounds, per
     * processor view, pre-created and placed by the machine; an unwired slot
     * is a view the register does not reach.
     */
    MemoryRegion *calias_window[SGI_HUB_PROCESSORS];

    /*
     * One level-triggered line per processor per pending bank, published as
     * the named GPIO outputs "bank0" and "bank1", indexed by processor.
     */
    qemu_irq bank_irq[SGI_HUB_PENDING_BANKS][SGI_HUB_PROCESSORS];

    /*
     * Per-processor comparator line, hardware interrupt 2, level-triggered;
     * the named GPIO output "rt", indexed by processor.
     */
    qemu_irq rt_irq[SGI_HUB_PROCESSORS];

    /*
     * Per-processor profiling line, hardware interrupt 3, level-triggered;
     * the named GPIO output "prof", indexed by processor.
     */
    qemu_irq prof_irq[SGI_HUB_PROCESSORS];

    /*
     * One edge per processor for the Hub's non-maskable interrupt and soft
     * reset triggers (the named GPIO outputs "nmi" and "soft-reset"), and
     * one for a write of the port reset register with bit 0 set (the output
     * "machine-restart"), which the machine carries out.
     */
    qemu_irq nmi_irq[SGI_HUB_PROCESSORS];
    qemu_irq soft_reset_irq[SGI_HUB_PROCESSORS];
    qemu_irq machine_restart_irq;
    /*
     * The Hub's module has no power: its registers do not answer and its
     * port is down at the peer. Derived from the controller, so not
     * migrated.
     */
    bool unpowered;

    /* Node number preprogrammed by synthesized firmware, or zero at reset. */
    uint32_t nasid;

    /*
     * What the midplane drives on the slot-identity pins, the low three
     * bits of the slot-identity register, or SGI_HUB_SLOT_BITS_UNDRIVEN
     * where the node sits in no numbered slot (the Origin 200).
     */
    uint8_t slot_bits;

    /* Whether this processor module is the Origin 200 slave chassis. */
    bool slave_module;

    /* How many processor sockets this node has populated. */
    uint32_t cpus;

    /* Physical ELSC DIP switches, expressed as asserted switch bits. */
    uint8_t elsc_dip_switches;
    uint32_t elsc_start_delay_ms;

    /* Global QEMU CPU index of this node's slice A. */
    uint32_t cpu_base;

    /*
     * This node's processors. qemu_get_cpu() walks the machine's whole
     * processor list, and the polled reads ask for them on every poll, so
     * they are resolved once and kept. Derived from the machine's topology,
     * which outlives the device, so neither reset state nor migration state.
     */
    CPUState *cpu[SGI_HUB_PROCESSORS];

    /* Revision reported in the widget identity. */
    uint8_t widget_revision;

    /*
     * Widget manufacturer: the two sources disagree, so the machine chooses.
     */
    uint32_t manufacturer;

    uint64_t pi_region_present;
    uint32_t pi_calias_size;
    /* Readable without the BQL; sgi_hub_int_modify() publishes changes. */
    uint64_t pi_int_pend[2];
    bool pi_int_pend1_primary_credit;
    uint64_t pi_int_mask[4];
    uint8_t pi_cpu_enable[2];

    /*
     * Each processor's last-read value of each pending bank, for the
     * unchanged re-read handoff. Not guest-visible and not migrated.
     */
    uint64_t pi_int_pend_seen[SGI_HUB_PROCESSORS][SGI_HUB_PENDING_BANKS];
    bool pi_int_pend_seen_valid[SGI_HUB_PROCESSORS][SGI_HUB_PENDING_BANKS];

    /*
     * The clock the counter counts, and the virtual-clock time at which it
     * read zero. The rate is the machine's, not this device's: the Hub clock
     * is a separate domain because no source relates the two.
     */
    Clock *rt_clk;
    int64_t pi_rt_origin_ns;

    /*
     * The counter's reciprocal: the clock period it was computed for, the
     * multiplier that turns the counter's division into one multiply, and the
     * largest elapsed time the multiplier is exact over. Derived from the
     * clock and rebuilt whenever the period changes, so they are neither
     * reset state nor migrated state.
     */
    uint64_t rt_period;
    uint64_t rt_reciprocal;
    uint64_t rt_reciprocal_limit_ns;

    /*
     * Guards the origin and the reciprocal for a counter read made without
     * the BQL. Writers already hold the BQL, which orders them.
     */
    QemuSeqLock rt_seq;

    /* A match pends whether or not enabled; enable only gates the line. */
    uint64_t pi_rt_compare[SGI_HUB_PROCESSORS];
    uint8_t pi_rt_pending[SGI_HUB_PROCESSORS];
    uint8_t pi_rt_enable[SGI_HUB_PROCESSORS];

    /*
     * The profiling comparator: one compare for the node, and a pending and
     * an enable bit per processor. A match pends both processors.
     */
    uint64_t pi_prof_compare;
    uint8_t pi_prof_pending[SGI_HUB_PROCESSORS];
    uint8_t pi_prof_enable[SGI_HUB_PROCESSORS];

    /*
     * The multi-threaded comparator hold, host-only and discarded across
     * reset and migration. Per processor: whether the other has read its
     * comparator since the value changed; how often its comparator has been
     * written; the other's write count at its last read and at its last post
     * hold; and its active hold, zero for none, with the hold's kind. A
     * withdrawal hold also carries the comparator value its processor wrote,
     * which lands when the hold ends. That is a write the guest has already
     * made, so migration lands it before saving rather than discarding it
     * with the rest.
     */
    bool pi_rt_seen[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_writes[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_read_at[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_held_at[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_hold[SGI_HUB_PROCESSORS];
    uint8_t pi_rt_hold_kind[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_hold_seq;
    /* Hub accesses by each slice, written only by that slice's thread. */
    uint64_t pi_slice_accesses[SGI_HUB_PROCESSORS];
    bool pi_rt_withheld_valid[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_withheld[SGI_HUB_PROCESSORS];
    /* Round-robin holds halt the processor; the partner's count at the halt. */
    bool pi_rt_parked[SGI_HUB_PROCESSORS];
    uint64_t pi_rt_park_accesses;
    QEMUTimer *pi_rt_park_timer;

    /*
     * Whether the first processor has given its alive signal since reset.
     * Unlike the hold itself it cannot be re-derived from the registers;
     * firmware clears the alive bit again later, so it is migrated.
     */
    bool pi_rt_alive_seen;

    /*
     * The counter's clock control. Bit 16 resets set; see the definition.
     */
    uint64_t pi_rt_local_ctrl;

    /*
     * Graphics flow-control block, per processor slot: page, credit
     * counter, bias, interrupt counter and interrupt compare. A slot's
     * uncached I/O store into its page costs a credit on the processor
     * path; a head's return comes in through the graphics node-widget map
     * (io_gfx_init).
     */
    SGIPIGfx pi_gfx;

    QEMUTimer *rt_timer[SGI_HUB_PROCESSORS];
    QEMUTimer *prof_timer;
    SGIHubCounterLine rt_line[SGI_HUB_PROCESSORS];
    uint8_t ni_revision;
    uint64_t ni_status;

    /*
     * The network interface's two 64-bit general-purpose scratch registers.
     */
    uint64_t ni_scratch[2];

    /* Direct-link vector PIO request and completion registers. */
    uint64_t ni_vector;
    uint64_t ni_vector_data;
    uint64_t ni_vector_status;
    uint64_t ni_return_vector;
    uint64_t ni_vector_read_data;

    /* The LLP port parameters and traffic-driven error counters. */
    uint64_t ni_port_parms;
    uint64_t ni_port_error;
    uint64_t ni_ageing[8];

    /*
     * PIO protection: region-permission storage nothing consults. The
     * write-only override beside it keeps no state at all.
     */
    uint64_t ni_io_protect;

    /*
     * Reset permission (one bit, resets permissive, never consulted) and link
     * diagnostics (nineteen bits stored, never acted on).
     */
    uint64_t ni_protection;
    uint64_t ni_diag_parms;
    uint8_t ni_meta_route[SGI_HUB_META_ROUTES];
    uint8_t ni_local_route[SGI_HUB_LOCAL_ROUTES];
    uint32_t ni_meta_route_written;
    uint16_t ni_local_route_written;

    uint64_t io_link_status;
    uint64_t io_widget_control;
    uint64_t io_xtalk_timeout;
    uint64_t io_xtalk_prescale;
    uint32_t io_bwin[SGI_HUB_BWIN_ENTRIES];

    /* Graphics node/widget routing, two entries; plain storage. */
    uint32_t io_gfx_init[2];
    /* Graphics credits each widget owes (sgi_hub_store_gfx_init()). */
    uint32_t gfx_owed[16];

    /*
     * The I/O interface's access protection, widget access, device error
     * mask, interrupt destination and error-shutdown enables: stored,
     * none of them enforced.
     */
    uint64_t io_local_access;
    uint64_t io_outbound_access;
    uint64_t io_inbound_access;
    uint64_t io_device_error_mask;
    uint64_t io_int_dest;

    /* The engines' six registers each, the whole of an engine's state. */
    uint64_t bte_length[SGI_HUB_BTES];
    uint64_t bte_source[SGI_HUB_BTES];
    uint64_t bte_dest[SGI_HUB_BTES];
    uint64_t bte_control[SGI_HUB_BTES];
    uint64_t bte_notify[SGI_HUB_BTES];
    uint64_t bte_interrupt[SGI_HUB_BTES];

    /* The I/O interface's two general-purpose scratch registers. */
    uint64_t io_scratch[2];

    /* Memory/directory performance counters 0 to 5. */
    uint64_t md_perf_cnt[SGI_HUB_MD_PERF_CNTS];

    /* Memory/directory configuration register. Reset value is not zero. */
    uint64_t md_config;

    /*
     * Error spool addresses; firmware parks a reset marker in processor B's.
     */
    uint64_t pi_err_spool[SGI_HUB_PROCESSORS];
    uint32_t pi_err_mask[SGI_HUB_PROCESSORS];
    uint8_t pi_err_spool_size;
    uint64_t pi_err_status0[SGI_HUB_PROCESSORS];

    uint64_t md_onewire;

    /*
     * When the slot underway finishes. A slot must not complete inside the
     * write that starts it, so completion is derived from this deadline when
     * the register is read rather than delivered into it. INT64_MAX while no
     * slot has been started.
     */
    int64_t md_onewire_deadline_ns;

    /*
     * The wire itself, and the responder on it: the PIMM manufacturing-record
     * part, DS2505-compatible. The serial is a synthetic per-unit property
     * the machine wires, from which the part derives its ROM identity at
     * realize. The machine stores the node's board record in it where that
     * record is known; otherwise the part is left unprogrammed.
     */
    OneWireBus *onewire_bus;
    /*
     * The module's midplane net, when this Hub's slot is wired to it: the
     * module controller owns the parts on it, and this Hub's line reaches
     * them as well as its own.
     */
    OneWireBus *midplane_bus;
    uint64_t onewire_serial;
    uint8_t board_record[SGI_BOARD_RECORD_SIZE];
    bool has_board_record;
    bool onewire_level;    /* what the wire sampled in the slot underway */

    /* Bring-up UART, off by default: firmware probes it as first console. */
    bool junk_uart_present;
    Chardev *junk_uart_chr;

    /* The port itself, the QOM child "uart"; realized only when fitted. */
    SerialMM junk_uart;

    /*
     * The backend behind this node's system-controller AUX connector,
     * resolved and handed in by the machine. NULL is a connector with no
     * cable.
     */
    Chardev *elsc_chr;
};

uint32_t sgi_hub_programmed_nasid(const SGIHubState *s);
bool sgi_hub_sends_data_error(const SGIHubState *s);
void sgi_hub_latch_port_error(SGIHubState *s, uint64_t errors);
void sgi_hub_record_port_check_error(SGIHubState *s);
bool sgi_hub_first_turn(const SGIHubState *s, uint32_t destination,
                         uint8_t *turn);
/*
 * Whether this Hub's own tables currently reach destination, and by what
 * vector. Only the machine's "routes" diagnostic property uses it.
 */
bool sgi_hub_route(SGIHubState *s, uint32_t destination, uint64_t *vector);
MemoryRegion *sgi_hub_processor_io(SGIHubState *s, unsigned int slice);
/* Re-drive the held lines and halts of processors reset outside a Hub reset. */
void sgi_hub_resync_cpus(SGIHubState *s);
/*
 * Set a processor's enable. A processor that is paused changes at once when
 * @synchronous is set (a system reset pauses them all); a running one is
 * never waited for, since that deadlocks under record/replay, and the change
 * is queued on it.
 */
void sgi_hub_set_cpu_enable(SGIHubState *s, unsigned int cpu, bool enabled,
                            bool synchronous);
/* Whether the processor runs no guest code now (see the definition). */
bool sgi_hub_cpu_paused(SGIHubState *s, unsigned int cpu);
/*
 * Clear a processor's enable because its module lost power: the processor
 * is reset and halted, a state no interrupt ends.
 */
void sgi_hub_power_off_cpu(SGIHubState *s, unsigned int cpu);

/* The Hub's module has power or has not; see the definition. */
void sgi_hub_set_power(SGIHubState *s, bool on);
/*
 * Wire this Hub's one-wire line to a module's midplane net, whose parts the
 * module controller owns: an Origin 2000 module's n1 node reaches its
 * MODULEID and midplane parts this way.
 */
bool sgi_hub_attach_midplane_onewire(SGIHubState *s, OneWireBus *bus,
                                     Error **errp);
/*
 * Store the node's board record in the Hub's family-0x0b part: the fitted
 * PIMM's on an Origin 200, the IP27 node board's on an Origin 2000. Must
 * run before this Hub realizes.
 */
bool sgi_hub_attach_board_record(SGIHubState *s, const SGIBoardRecord *record,
                                 Error **errp);

/*
 * Every Hub in the machine, in canonical stride order (this Hub's own
 * "stride" property is its index in that same order), this one included.
 * Copied; must run before this Hub realizes.
 */
void sgi_hub_set_net_peers(SGIHubState *s, SGIHubState *const *peers,
                           unsigned int count);

/*
 * The target's half of a vector operation delivered through this Hub's
 * network port, whether directly or after a Router forwarded it.
 */
bool sgi_hub_vector_access(SGIHubState *target, SGINetPacket *packet);

#endif /* HW_MISC_SGI_HUB_H */
