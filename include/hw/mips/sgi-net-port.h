/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The network port: a QOM interface for anything a network cable can join to
 * a peer: the Hub's one network interface port, each of a Router's six
 * numbered ports, and the IA-64 SHub's and NUMAlink 4 router's ports. This
 * interface carries the vector-routing protocol those devices use to reach a
 * register over the network. Who forwards and the contract's ratings are in
 * docs/system/mips/sgi/hardware/router.rst, "Network port contract".
 *
 * index selects among the several ports one device may answer for: the Hub
 * has one network port and always answers index 0; a Router has six, numbered
 * 1 to 6 as sgi-router.c already does (a Router's arrival-port numbering), so
 * index is that same port number there.
 *
 * A cable object (sgi-net-cable) is what actually joins two ports; this
 * interface carries no "connect" method of its own, matching the XIO
 * port interface's reasoning (hw/misc/sgi-xio-port.h): the machine wires
 * each device's cable-reference properties directly, and a cable resolves
 * "the other end" for whichever of its two ends calls into it.
 */

#ifndef HW_MIPS_SGI_NET_PORT_H
#define HW_MIPS_SGI_NET_PORT_H

#include "qom/object.h"
#include "exec/hwaddr.h"

#define TYPE_SGI_NET_PORT "sgi-net-port"
typedef struct SGINetPortClass SGINetPortClass;
DECLARE_CLASS_CHECKERS(SGINetPortClass, SGI_NET_PORT, TYPE_SGI_NET_PORT)

/*
 * A vector holds at most fifteen hops (the sixteen-nybble register, one
 * hop consumed per nybble, with the terminating nybble zero). Shared by
 * live packet forwarding and offline route derivation, both bounded the
 * * same way by the same hardware fact. SN2 takes the limit as the model's.
 */
#define SGI_NET_PORT_MAX_HOPS 15

typedef enum SGINetPacketOp {
    SGI_NET_PACKET_READ,
    SGI_NET_PACKET_WRITE,
    SGI_NET_PACKET_EXCHANGE,
    /* A type the protocol does not define: delivered, and refused. */
    SGI_NET_PACKET_INVALID,
} SGINetPacketOp;

typedef enum SGINetPacketResult {
    /*
     * Nothing answered: no device at the end of the route, an unsupported
     * * or malformed path, or a link down or disabled somewhere along it.
     */
    SGI_NET_PACKET_NONE,
    /* A device answered and refused the access. */
    SGI_NET_PACKET_ERROR,
    /* A device answered and performed the access. */
    SGI_NET_PACKET_OK,
} SGINetPacketResult;

/* Zero preserves the existing refusal policy for other chip families. */
typedef enum SGINetPacketFailure {
    SGI_NET_PACKET_FAILURE_DEFAULT = 0,
    SGI_NET_PACKET_FAILURE_ADDRESS = 4,
    SGI_NET_PACKET_FAILURE_COMMAND = 5,
    SGI_NET_PACKET_FAILURE_PROTECTION = 6,
} SGINetPacketFailure;

/*
 * A vector packet in flight. The launching Hub fills op/addr/data/vector and
 * zeroes the rest; each forwarding Router hop consumes one nybble of vector
 * and appends its arrival port to reply_vector (a Hub never forwards, so it
 * never appends). The terminal device fills value (a read or exchange) and
 * source.
 *
 * Reply-error charging (the data-error diagnostic bits) does not need a
 * recorded path: a Router that observes its sends_data_error bit set for the
 * port a packet arrived on charges the check error directly against whoever
 * sent it, the peer at the other end of that same arrival port's cable,
 * which the receiving Router already looks up locally at every hop, and the
 * launching Hub's write-time charge covers the first hop the same way. Every
 * intermediate and terminal Router hop is charged this way as the packet
 * unwinds back out through the same call chain it came in on, which visits
 * exactly the Router hops a recorded path would have, in the same order.
 */
typedef struct SGINetPacket {
    SGINetPacketOp op;
    SGINetPacketFailure failure;
    /* The destination Bedrock refused because its main power is off. */
    bool power_off_refusal;
    /* The register address, in the target's own width (bits 19:3 on SN0). */
    hwaddr addr;
    /* Write or exchange data in; read or exchange data out. */
    uint64_t data;
    uint64_t value;
    /* The programmed node number of the device that answered. */
    uint32_t source;
    /* The remaining outbound route, low nybble consumed next. */
    uint64_t vector;
    /*
     * Reply Router output ports, low nibble first; zero with no reply or no
     * Routers. This is transport metadata, not a Hub register latch.
     */
    uint64_t reply_vector;
    /* Hops forwarded so far, capped at SGI_NET_PORT_MAX_HOPS. */
    unsigned int hops;
} SGINetPacket;

/*
 * One warm reset travelling the network. It records the chips the reset has
 * reached so that a cabled loop visits each chip once.
 */
typedef struct SGINetWarmReset SGINetWarmReset;

typedef struct SGINetPortLinkState {
    /* Whether this port itself is administratively enabled. */
    bool enabled;
    /* Whether this port itself is forcing eight-bit mode. */
    bool eight_bit;
} SGINetPortLinkState;

struct SGINetPortClass {
    InterfaceClass parent_class;

    /*
     * Text naming this port for error messages, e.g. "node 0's Hub network
     * port" or "Router router-1 port 5". index selects among the several
     * ports one device may answer for; a port that is its device's only one
     * ignores it.
     */
    const char *(*describe)(Object *port, unsigned int index);

    /*
     * Whether this port forwards a nonzero vector onward (a Router's ports,
     * an SN2 SHub's) rather than only ever terminating an access (an SN0 or
     * SN1 Hub's port, always false).
     */
    bool (*forwards)(Object *port, unsigned int index);

    /*
     * What the peer across this port's cable should see: this port's
     * * own administrative enable and forced-width bits.
     */
    SGINetPortLinkState (*link_state)(Object *port, unsigned int index);

    /*
     * The peer across this port while the link is up (cable up, both ends
     * enabled), false for an index the device does not own. Optional. It
     * gives the SHub its link status.
     */
    bool (*neighbor)(Object *port, unsigned int index, Object **peer_port,
                     unsigned int *peer_index);

    /*
     * The peer's routing table, protection or diagnostic state, programmed
     * number, or enable changed, or the cable went down or up. Re-derive
     * whatever this port's owner caches (a Hub's node-number map and
     * link-up bit; a Router's per-port working and eight-bit status bits)
     * and, if this device itself forwards,
     * tell its other ports' peers in turn.
     */
    void (*peer_changed)(Object *port, unsigned int index);

    /*
     * The device at the other end of this port's cable has just reset the
     * link between them, and the link is up again. The two link layers
     * re-ran their reset handshake, so adopt the width
     * sgi_net_port_negotiate_eight_bit() gives for this link and latch
     * whatever this port's owner records for a link reset: a Hub's port
     * error link-reset bit, nothing on a Router. Optional; a port without it
     * keeps its state.
     */
    void (*link_reset)(Object *port, unsigned int index);

    /*
     * A vector packet arrived on this port. A Router consumes one nybble of a
     * nonzero packet->vector through its tables and forwards out the exit
     * port's cable; a zero packet->vector, on a Router or a Hub, is answered
     * directly. NONE and ERROR are both a refusal, but distinct guest-visible
     * outcomes (see SGINetPacketResult): a terminal Hub that declines its
     * register decode answers with an address error (ERROR); an unsupported
     * path, a dead end, or a terminal Router's declined access latches
     * nothing, as an unanswered poll would (NONE). errp is for a genuine
     * programming fault, not a protocol-level refusal.
     */
    SGINetPacketResult (*receive)(Object *port, unsigned int index,
                                  SGINetPacket *packet, Error **errp);

    /*
     * A warm reset arrives on this port from the device across its cable.
     * The device takes it or refuses it and returns whether it took it. A
     * chip first calls sgi_net_warm_reset_visit() with itself; when that
     * returns false the chip has already seen this reset and does nothing.
     * A Router that takes the reset passes it on out the ports its own
     * registers allow, by calling sgi_net_port_warm_reset() on each
     * neighbour. Optional; a port without it takes nothing.
     */
    bool (*warm_reset)(Object *port, unsigned int index,
                       SGINetWarmReset *event);

    /*
     * This port observed a reply-path data error and is charging it against
     * whoever sent to it (a Router's per-port diagnostic bit, checked by the
     * sender during a read's backward path walk).
     */
    void (*record_check_error)(Object *port, unsigned int index);
};

const char *sgi_net_port_describe(Object *port, unsigned int index);
bool sgi_net_port_forwards(Object *port, unsigned int index);
SGINetPortLinkState sgi_net_port_link_state(Object *port, unsigned int index);
void sgi_net_port_peer_changed(Object *port, unsigned int index);
void sgi_net_port_link_reset(Object *port, unsigned int index);

/* The peer across (port, index) when the link is up; false otherwise. */
bool sgi_net_port_neighbor(Object *port, unsigned int index,
                           Object **peer_port, unsigned int *peer_index);

/* Called by sgi_net_port_find() on each device reached; true counts it. */
typedef bool (*SGINetPortMatch)(Object *port, unsigned int index,
                                void *opaque);

/*
 * Count the devices match accepts, walking out from start across up links
 * and through forwarding ports, once each. The first match, in depth-first
 * order, goes in *found and *found_index (either may be NULL). It stops at
 * a device without a neighbor hook, as the SN0 and SN1 Routers are.
 */
unsigned int sgi_net_port_find(Object *start, SGINetPortMatch match,
                               void *opaque, Object **found,
                               unsigned int *found_index);

/*
 * Forward out of exit_index, which the caller decoded from the low nybble of
 * packet->vector: hop limit, reply path and a peer that cannot forward a
 * longer route are checked here.
 */
SGINetPacketResult sgi_net_port_forward(Object *port,
                                        unsigned int arrival_index,
                                        unsigned int exit_index,
                                        SGINetPacket *packet, Error **errp);

/*
 * The width a link between (port, index) and (peer_port, peer_index) comes
 * up at after a reset: each end offers sixteen bits unless its own
 * forced-width bit restricts it to eight, and the two settle on the widest
 * width both offer. Symmetric, so both ends derive the same answer.
 */
bool sgi_net_port_negotiate_eight_bit(Object *port, unsigned int index,
                                      Object *peer_port,
                                      unsigned int peer_index);
SGINetPacketResult sgi_net_port_receive(Object *port, unsigned int index,
                                        SGINetPacket *packet, Error **errp);
void sgi_net_port_record_check_error(Object *port, unsigned int index);

/*
 * Start a warm reset that leaves origin (which counts as visited), deliver it
 * to a port with sgi_net_port_warm_reset(), and free it with
 * sgi_net_warm_reset_end().
 */
SGINetWarmReset *sgi_net_warm_reset_begin(Object *origin);
void sgi_net_warm_reset_end(SGINetWarmReset *event);

/* Record chip as visited; false if this reset had already reached it. */
bool sgi_net_warm_reset_visit(SGINetWarmReset *event, Object *chip);

/*
 * A chip that is reset by the warm reset records itself, so the origin can
 * hand the set of chips to restart to whoever restarts them. The routers a
 * reset passes through are not recorded: they are not reset.
 */
void sgi_net_warm_reset_take(SGINetWarmReset *event, Object *chip);

/* The chips recorded so far, in the order they were reached. */
GPtrArray *sgi_net_warm_reset_taken(SGINetWarmReset *event);

/*
 * Deliver the reset to a port. Returns whether the chip behind it took the
 * reset; false for a refusal, a chip the reset had already reached, or a
 * port without a warm reset hook.
 */
bool sgi_net_port_warm_reset(Object *port, unsigned int index,
                             SGINetWarmReset *event);

/*
 * Append one hop's arrival port to the packet's reply vector, low nybble
 * first. A forwarding Router calls this for itself, once per hop it is
 * visited at, consuming the head vector field and appending the port it
 * entered on. Returns false, unmodified, once the reply vector would overflow
 * sixty-four bits.
 */
bool sgi_net_packet_append_reply(SGINetPacket *packet, unsigned int index);

/*
 * A monotonic generation counter for the peer_changed flood: a device that
 * forwards (a Router) stamps its last-seen generation and skips a
 * peer_changed it has already processed this flood, so a cyclic topology's
 * notification converges instead of recursing forever. Call
 * sgi_net_port_flood_start() once, at the point of a genuine local change,
 * before recomputing and notifying; a peer_changed implementation that
 * propagates further reads the same flood's generation back with
 * sgi_net_port_flood_current().
 */
uint64_t sgi_net_port_flood_start(void);
uint64_t sgi_net_port_flood_current(void);

#endif /* HW_MIPS_SGI_NET_PORT_H */
