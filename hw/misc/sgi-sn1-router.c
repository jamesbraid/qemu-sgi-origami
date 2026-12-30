/* SPDX-License-Identifier: BSD-3-Clause */
/* Eight-port SN1 register target and bounded M-mode forwarding. */
#include "qemu/osdep.h"
#include "hw/misc/sgi-sn1-router.h"
#include "hw/misc/sgi-sn1-router-sn2.h"
#include "hw/misc/sgi-l1.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "qemu/module.h"
#include "system/reset.h"
#include "trace.h"

#define ROUTER_SIZE 0x600008
#define PROTECTION_CONFIG_MASK UINT64_C(0x3fff)
#define PARAMETER_MASK ((UINT64_C(1) << 30) - 1)
#define CHANNEL_TEST_MASK UINT64_C(0x004000000fffffff)
#define REMOTE_RESET_MASK UINT64_C(0xff)
#define GLOBAL_PORT_DEF_MASK UINT64_C(0xffff)
#define INACTIVE_BARRIER_CONTEXTS 32
#define INACTIVE_BARRIER_MASK ((UINT64_C(1) << 26) - 1)
#define DEBUG_ADDRESS_MASK ((UINT64_C(1) << 10) - 1)
#define DEBUG_ADDRESS_FIXED (UINT64_C(0xffff) << 10)
/*
 * Three 4-bit slots in a local entry, one in a global; the SN2 mode and the
 * Origin 300 module router keep whole words (see full_tables()).
 */
#define LOCAL_TABLE_MASK UINT64_C(0xfff)
#define META_TABLE_MASK UINT64_C(0xf)
#define TABLE_TURN_MASK 7
#define ROLE_FIELD (UINT64_C(3) << 20)
#define LOCAL_ENTRIES 128
#define META_ENTRIES 16

struct SGISN1RouterState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    SGINetCableState *cable[SGI_SN1_ROUTER_PORTS];
    DeviceState *uart;
    AddressSpace uart_as;
    bool uart_as_ready;
    bool cables_locked;
    /*
     * The router brick's supply and reset hold, as its L1 drives them. The
     * chip answers nothing and its links read down while either is off.
     */
    bool unpowered;
    bool reset_held;
    uint8_t revision;
    /* Bit n-1 set: port n is switched off, as a six-port R-brick's 7 and 8. */
    uint8_t disabled_ports;
    /* The role nibble an L1 would drive onto the router's role pins. */
    uint8_t role;
    uint8_t synthetic_diagnostics;
    /* Keep only the table slots even in the diagnostic profile. */
    bool table_masks;
    /* Not migrated: only keeps the refused-destination log to one line. */
    bool meta_destination_logged;
    uint64_t diagnostic[3];
    uint64_t protection;
    uint64_t global[2];
    uint64_t global_port_def;
    uint64_t jbus_control;
    uint64_t scratch[5];
    uint64_t parameter[SGI_SN1_ROUTER_PORTS];
    uint64_t channel_test[SGI_SN1_ROUTER_PORTS];
    uint64_t remote_reset_mask[SGI_SN1_ROUTER_PORTS];
    uint64_t inactive_barrier[INACTIVE_BARRIER_CONTEXTS];
    uint64_t local[SGI_SN1_ROUTER_PORTS][LOCAL_ENTRIES];
    uint64_t meta[SGI_SN1_ROUTER_PORTS][META_ENTRIES];
    uint64_t generation;
    SGISN1RouterSN2 sn2;
    void (*changed)(void *, int destination);
    void *changed_opaque;
};

static const hwaddr bank[SGI_SN1_ROUTER_PORTS] = {
    0x10000, 0x10800, 0x20000, 0x20800,
    0x30000, 0x30800, 0x40000, 0x40800,
};

bool sgi_sn1_router_port_neighbor(SGISN1RouterState *s, unsigned port,
                                 Object **peer, unsigned *index)
{
    return port >= 1 && port <= SGI_SN1_ROUTER_PORTS && s->cable[port - 1] &&
        sgi_net_cable_neighbor(s->cable[port - 1], OBJECT(s), port,
                               peer, index);
}

void sgi_sn1_router_set_changed(SGISN1RouterState *s,
                               void (*changed)(void *, int), void *opaque)
{
    s->changed = changed;
    s->changed_opaque = opaque;
}

/* The SN2 entry width is unknown: keep all 64 bits, as the diagnostics do. */
static bool full_tables(const SGISN1RouterState *s)
{
    return (s->synthetic_diagnostics && !s->table_masks) || s->sn2.enabled;
}

static bool router_offline(const SGISN1RouterState *s)
{
    return s->unpowered || s->reset_held;
}

static void router_changed(SGISN1RouterState *s)
{
    if (s->generation == sgi_net_port_flood_current()) {
        return;
    }
    s->generation = sgi_net_port_flood_current();
    if (s->changed) {
        s->changed(s->changed_opaque, -1);
    }
    for (unsigned p = 1; p <= SGI_SN1_ROUTER_PORTS; p++) {
        Object *peer;
        unsigned index;

        /* Notify the physically wired peer even when the cable is down. */
        if (s->cable[p - 1] &&
            sgi_net_cable_other_end(s->cable[p - 1], OBJECT(s), p,
                                     &peer, &index)) {
            sgi_net_port_peer_changed(peer, index);
        }
    }
}

static uint64_t router_status(SGISN1RouterState *s, unsigned ingress)
{
    uint64_t value = (UINT64_C(0x3017) << 12) |
        ((uint64_t)s->revision << 28) | ((uint64_t)ingress << 52);

    if (s->synthetic_diagnostics) {
        value |= (UINT64_C(0x24) << 1) | 1;
    } else if (s->sn2.enabled) {
        /* Bit 0 is forced to 1 in the PROM's register table. */
        value |= 1;
    }

    for (unsigned p = 1; p <= SGI_SN1_ROUTER_PORTS; p++) {
        Object *peer;
        unsigned index;

        if (sgi_sn1_router_port_neighbor(s, p, &peer, &index)) {
            value |= UINT64_C(1) << (35 + 2 * p);
        } else if (s->synthetic_diagnostics) {
            value |= UINT64_C(1) << (34 + 2 * p);
        }
    }
    return value;
}

static SGINetPacketResult refuse(SGINetPacket *packet,
                                 SGINetPacketFailure failure)
{
    packet->failure = failure;
    qemu_log_mask(LOG_UNIMP, "sgi-sn1-router: refusing operation %u at "
                  "0x%" HWADDR_PRIx " (failure %u)\n",
                  packet->op, packet->addr, failure);
    return SGI_NET_PACKET_ERROR;
}

static void router_reset_local(SGISN1RouterState *s)
{
    s->protection = 0;
    s->jbus_control = 0;
    memset(s->global, 0, sizeof(s->global));
    s->global_port_def = 0;
    memset(s->scratch, 0, sizeof(s->scratch));
    memset(s->inactive_barrier, 0, sizeof(s->inactive_barrier));
    memset(s->diagnostic, 0, sizeof(s->diagnostic));
}

SGINetPacketResult sgi_sn1_router_access(SGISN1RouterState *s,
    unsigned ingress, SGINetPacket *packet)
{
    hwaddr address = packet->addr;
    uint64_t *storage = NULL;
    uint64_t *table = NULL;
    uint64_t mask = UINT64_MAX;
    bool write = packet->op == SGI_NET_PACKET_WRITE;
    /* The node a local route table write names: the only routing state. */
    int destination = -1;

    if (router_offline(s)) {
        /* No reply at all, as for a vector request into a dead chip. */
        return SGI_NET_PACKET_NONE;
    }
    if (packet->op != SGI_NET_PACKET_READ && !write) {
        return refuse(packet, SGI_NET_PACKET_FAILURE_COMMAND);
    }
    if (ingress > SGI_SN1_ROUTER_PORTS || (address & 7)) {
        return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
    }
    if (!address || address == 0x600000 ||
        (s->sn2.enabled && address == SGI_SN1_ROUTER_SN2_CHIP_WORD)) {
        if (write) {
            return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
        }
        packet->value = router_status(s, ingress);
        return SGI_NET_PACKET_OK;
    }
    if (s->sn2.enabled) {
        SGINetPacketFailure failure;

        switch (sgi_sn1_router_sn2_access(&s->sn2, packet, &failure)) {
        case SGI_SN1_ROUTER_SN2_OK:
            return SGI_NET_PACKET_OK;
        case SGI_SN1_ROUTER_SN2_REFUSED:
            return refuse(packet, failure);
        default:
            break;
        }
    }
    if (s->synthetic_diagnostics && address >= 0x30 && address <= 0x48) {
        if (address == 0x30) {
            if (write) {
                return refuse(packet, SGI_NET_PACKET_FAILURE_COMMAND);
            }
            packet->value = 0;
            return SGI_NET_PACKET_OK;
        }
        unsigned index = (address - 0x38) / 8;
        mask = index == 0 ? DEBUG_ADDRESS_MASK :
            (UINT64_C(1) << (32 + index)) - 1;

        if (write) {
            s->diagnostic[index] = packet->data & mask;
        } else {
            packet->value = s->diagnostic[index] |
                (index == 0 ? DEBUG_ADDRESS_FIXED : 0);
        }
        return SGI_NET_PACKET_OK;
    }
    if (address == 0x18 && s->synthetic_diagnostics) {
        if (write) {
            s->global_port_def = packet->data & GLOBAL_PORT_DEF_MASK;
        } else {
            packet->value = s->global_port_def;
        }
        return SGI_NET_PACKET_OK;
    }
    if (address == 0x8 && write && s->synthetic_diagnostics) {
        if (packet->data == 1) {
            router_reset_local(s);
            return SGI_NET_PACKET_OK;
        }
    }
    if (address == 0x8 || address == 0x18 || address == 0x30) {
        if (write) {
            return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
        }
        packet->value = 0;
        return SGI_NET_PACKET_OK;
    }
    if (address == 0x518 && !write) {
        packet->value = s->scratch[3];
        s->scratch[3] = 1;
        return SGI_NET_PACKET_OK;
    }
    if (address >= 0x240 && address <= 0x278 && s->uart_as_ready) {
        uint64_t value = cpu_to_be64(packet->data & 0xff);
        MemTxResult result = address_space_rw(&s->uart_as, address - 0x240,
            MEMTXATTRS_UNSPECIFIED, &value, sizeof(value), write);

        if (result != MEMTX_OK) {
            return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
        }
        packet->value = be64_to_cpu(value) & 0xff;
        return SGI_NET_PACKET_OK;
    }
    switch (address) {
    case 0x10:
        storage = &s->protection;
        mask = s->synthetic_diagnostics ? PROTECTION_CONFIG_MASK : UINT64_MAX;
        break;
    case 0x20:
    case 0x28:
        storage = &s->global[(address - 0x20) / 8];
        break;
    case 0x50:
        if (!write) {
            /* Bits 21:20 are the role nibble's low bits (inferred). */
            packet->value = (s->jbus_control & ~ROLE_FIELD) |
                ((uint64_t)(s->role & 3) << 20);
            return SGI_NET_PACKET_OK;
        }
        storage = &s->jbus_control;
        break;
    case 0x100 ... 0x120:
        storage = &s->scratch[(address - 0x100) / 8];
        mask = address >= 0x118 ? 1 : UINT64_MAX;
        break;
    case 0x8000 ... 0x80f8:
        if (write && !s->synthetic_diagnostics &&
            (packet->data & ~INACTIVE_BARRIER_MASK)) {
            return refuse(packet, SGI_NET_PACKET_FAILURE_COMMAND);
        }
        storage = &s->inactive_barrier[(address - 0x8000) / 8];
        break;
    default:
        for (unsigned p = 0; p < SGI_SN1_ROUTER_PORTS; p++) {
            if (address == bank[p]) {
                storage = &s->parameter[p];
                mask = PARAMETER_MASK;
                break;
            }
            if (s->synthetic_diagnostics && address == bank[p] + 0x10) {
                storage = &s->channel_test[p];
                mask = CHANNEL_TEST_MASK;
                break;
            }
            if (address == bank[p] + 0x18) {
                /*
                 * Per-link partition reset fence mask, present on every
                 * router. Bits 7:0 are the per-link permits and must read
                 * back what was written. The reset value and bits 63:8 are
                 * unknown; zero reset and an 0xff storage mask are model
                 * choices.
                 */
                storage = &s->remote_reset_mask[p];
                mask = REMOTE_RESET_MASK;
                break;
            }
            /* SN1 only: a zero write to status or a histogram is dropped. */
            if (!s->sn2.enabled &&
                (address == bank[p] + 8 || address == bank[p] + 0x20 ||
                 address == bank[p] + 0x28)) {
                if (write && packet->data) {
                    return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
                }
                packet->value = 0;
                return SGI_NET_PACKET_OK;
            }
            if (address == bank[p] + 8 || address == bank[p] + 0x88) {
                if (write) {
                    return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
                }
                packet->value = 0;
                return SGI_NET_PACKET_OK;
            }
            if (address >= bank[p] + 0x100 &&
                address < bank[p] + 0x180) {
                table = &s->meta[p][(address - bank[p] - 0x100) / 8];
                mask = full_tables(s) ? UINT64_MAX : META_TABLE_MASK;
            } else if (address >= bank[p] + 0x200 &&
                       address < bank[p] + 0x600) {
                table = &s->local[p][(address - bank[p] - 0x200) / 8];
                mask = full_tables(s) ? UINT64_MAX : LOCAL_TABLE_MASK;
                destination = (address - bank[p] - 0x200) / 8;
            }
        }
    }
    if (!storage && !table) {
        return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
    }
    if (write) {
        uint8_t turn = table ? *table & TABLE_TURN_MASK : 0;

        if (table) {
            *table = packet->data & mask;
        } else {
            *storage = packet->data & mask;
        }
        trace_sgi_sn1_router_write(s, ingress, address,
                                   table ? *table : *storage);
        /*
         * Only routes to this destination can move, and only through the
         * turn bits. The map is the machine's, so no neighbour need hear.
         */
        if (destination >= 0 && (*table & TABLE_TURN_MASK) != turn &&
            s->changed) {
            s->changed(s->changed_opaque, destination);
        }
    } else {
        packet->value = table ? *table : *storage;
    }
    return SGI_NET_PACKET_OK;
}

bool sgi_sn1_router_route(SGISN1RouterState *s, unsigned ingress,
    uint8_t turn, uint8_t destination, unsigned *output, uint8_t *next_turn)
{
    if (router_offline(s) ||
        ingress < 1 || ingress > SGI_SN1_ROUTER_PORTS || turn > 7) {
        return false;
    }
    if (destination > 127) {
        /*
         * The meta part of a destination and the global table's use are
         * unknown, so such a packet is refused, not guessed.
         */
        if (!s->meta_destination_logged) {
            s->meta_destination_logged = true;
            qemu_log_mask(LOG_UNIMP, "sgi-sn1-router: not routing "
                          "destination %u: meta routing is not modelled "
                          "(logged once)\n", destination);
        }
        return false;
    }
    *output = 1 + ((ingress - 1 + turn) % SGI_SN1_ROUTER_PORTS);
    /*
     * Look-ahead: the table of the link the packet entered by names the
     * turn at the next router. That is where the stock PROM writes it: the
     * next router's turn on each link a hub's traffic enters by, and 0xf
     * on the links toward the next router. How the silicon indexes its
     * tables is not documented; this follows what the firmware programs.
     */
    *next_turn = s->local[ingress - 1][destination] & TABLE_TURN_MASK;
    trace_sgi_sn1_router_route(s, ingress, turn, destination, *output,
                               *next_turn);
    return true;
}

static SGINetPacketResult router_receive(Object *port, unsigned ingress,
                                         SGINetPacket *packet, Error **errp)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER(port);
    Object *peer;
    unsigned index;
    unsigned output;
    SGINetPacketResult result;
    uint64_t reply_vector;

    if (router_offline(s)) {
        return SGI_NET_PACKET_NONE;
    }
    if (ingress < 1 || ingress > SGI_SN1_ROUTER_PORTS) {
        return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
    }
    if (!packet->vector) {
        return sgi_sn1_router_access(s, ingress, packet);
    }
    output = packet->vector & 15;
    if (output < 1 || output > SGI_SN1_ROUTER_PORTS ||
        packet->hops >= SGI_NET_PORT_MAX_HOPS ||
        !sgi_sn1_router_port_neighbor(s, output, &peer, &index) ||
        !sgi_net_packet_append_reply(packet, ingress)) {
        return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
    }
    packet->vector >>= 4;
    packet->hops++;
    reply_vector = packet->reply_vector;
    result = sgi_net_port_receive(peer, index, packet, errp);
    if (result == SGI_NET_PACKET_NONE) {
        packet->reply_vector = reply_vector;
        return refuse(packet, SGI_NET_PACKET_FAILURE_ADDRESS);
    }
    return result;
}

static bool router_forwards(Object *port, unsigned index)
{
    return index >= 1 && index <= SGI_SN1_ROUTER_PORTS;
}

/*
 * A router with no supply, or held in reset, has no link to bring up: its
 * neighbours read the port down. Grade I: the link protocol needs both ends
 * powered, and no capture shows a port facing an unpowered router.
 */
static SGINetPortLinkState router_link_state(Object *port, unsigned index)
{
    return (SGINetPortLinkState) {
        .enabled = !router_offline(SGI_SN1_ROUTER(port)),
    };
}

static bool router_neighbor(Object *port, unsigned index, Object **peer,
                            unsigned *peer_index)
{
    return sgi_sn1_router_port_neighbor(SGI_SN1_ROUTER(port), index, peer,
                                        peer_index);
}

static void router_peer_changed(Object *port, unsigned index)
{
    router_changed(SGI_SN1_ROUTER(port));
}

/*
 * A warm reset arrives on port `arrival`. The permit is protection
 * configuration bit arrival-1 (name and position established, meaning
 * inferred); the reset may leave by port n when n's remote reset mask has
 * bit arrival-1 set (working reading, approximated). Each chip is visited
 * once per reset. The router's own registers are never touched: whether an
 * accepted warm reset clears them is unknown, and keeping them is the
 * model's choice.
 */
static bool router_warm_reset(Object *port, unsigned arrival,
                              SGINetWarmReset *event)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER(port);
    uint64_t bit;

    if (router_offline(s) || arrival < 1 || arrival > SGI_SN1_ROUTER_PORTS ||
        !sgi_net_warm_reset_visit(event, port)) {
        return false;
    }
    bit = UINT64_C(1) << (arrival - 1);
    if (!(s->protection & bit)) {
        return false;
    }
    for (unsigned n = 1; n <= SGI_SN1_ROUTER_PORTS; n++) {
        Object *peer;
        unsigned index;

        if (n != arrival && (s->remote_reset_mask[n - 1] & bit) &&
            sgi_sn1_router_port_neighbor(s, n, &peer, &index)) {
            sgi_net_port_warm_reset(peer, index, event);
        }
    }
    return true;
}

static MemTxResult router_read(void *opaque, hwaddr offset, uint64_t *value,
                               unsigned size, MemTxAttrs attrs)
{
    SGINetPacket packet = { .op = SGI_NET_PACKET_READ, .addr = offset };
    SGINetPacketResult result = sgi_sn1_router_access(opaque, 0, &packet);

    *value = packet.value;
    return result == SGI_NET_PACKET_OK ? MEMTX_OK : MEMTX_DECODE_ERROR;
}

static MemTxResult router_write(void *opaque, hwaddr offset, uint64_t value,
                                unsigned size, MemTxAttrs attrs)
{
    SGINetPacket packet = {
        .op = SGI_NET_PACKET_WRITE, .addr = offset, .data = value,
    };

    return sgi_sn1_router_access(opaque, 0, &packet) == SGI_NET_PACKET_OK ?
        MEMTX_OK : MEMTX_DECODE_ERROR;
}

static const MemoryRegionOps router_ops = {
    .read_with_attrs = router_read,
    .write_with_attrs = router_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

static void router_cold_reset(SGISN1RouterState *s)
{
    /*
     * Cold-zero is a model choice. The reset value of the protection
     * configuration and the per-link reset masks, and bits 63:8 of the
     * masks, are unknown.
     */
    router_reset_local(s);
    memset(s->parameter, 0, sizeof(s->parameter));
    memset(s->channel_test, 0, sizeof(s->channel_test));
    memset(s->remote_reset_mask, 0, sizeof(s->remote_reset_mask));
    memset(s->local, 0, sizeof(s->local));
    memset(s->meta, 0, sizeof(s->meta));
    sgi_sn1_router_sn2_reset(&s->sn2);
}

static void router_reset_enter(Object *obj, ResetType type)
{
    router_cold_reset(SGI_SN1_ROUTER(obj));
}

/*
 * The L1 raises either line on its own: a change that leaves the router online
 * or offline as it was does nothing. Going offline loses the registers, so
 * they are cold whenever the router comes back (Approximated: the order of the
 * release is known but not which registers a held chip keeps, so cold-zero is
 * the model's choice, as for any reset).
 */
static void router_set_line(SGISN1RouterState *s, bool *line, bool value)
{
    bool was_offline = router_offline(s);

    *line = value;
    if (router_offline(s) == was_offline) {
        return;
    }
    if (!was_offline) {
        router_cold_reset(s);
    }
    sgi_net_port_flood_start();
    router_changed(s);
}

static void router_power_in(void *opaque, int n, int level)
{
    SGISN1RouterState *s = opaque;

    router_set_line(s, &s->unpowered, !level);
}

static void router_reset_hold_in(void *opaque, int n, int level)
{
    SGISN1RouterState *s = opaque;

    router_set_line(s, &s->reset_held, level);
}

/* The role pins of a router an L1 drives: the nibble, bits 7:4 of its byte. */
static void router_role_in(void *opaque, int n, int level)
{
    SGISN1RouterState *s = opaque;

    if (level != 0xf && level != 0xe && level != 0xc) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-sn1-router: role pins driven to 0x%x\n", level);
        return;
    }
    s->role = level;
}

static void router_reset_exit(Object *obj, ResetType type)
{
    sgi_net_port_flood_start();
    router_changed(SGI_SN1_ROUTER(obj));
}

static int router_post_load(void *opaque, int version_id)
{
    SGISN1RouterState *s = opaque;

    if ((s->global_port_def & ~GLOBAL_PORT_DEF_MASK) ||
        (!s->synthetic_diagnostics && s->global_port_def) ||
        s->scratch[3] > 1 || s->scratch[4] > 1) {
        return -EINVAL;
    }
    for (unsigned p = 0; p < SGI_SN1_ROUTER_PORTS; p++) {
        for (unsigned i = 0; !full_tables(s) && i < LOCAL_ENTRIES;
             i++) {
            if (s->local[p][i] & ~LOCAL_TABLE_MASK) {
                return -EINVAL;
            }
        }
        for (unsigned i = 0; !full_tables(s) && i < META_ENTRIES;
             i++) {
            if (s->meta[p][i] & ~META_TABLE_MASK) {
                return -EINVAL;
            }
        }
        if (s->parameter[p] & ~PARAMETER_MASK) {
            return -EINVAL;
        }
        if (s->channel_test[p] & ~CHANNEL_TEST_MASK ||
            s->remote_reset_mask[p] & ~REMOTE_RESET_MASK) {
            return -EINVAL;
        }
    }
    for (unsigned context = 0; context < INACTIVE_BARRIER_CONTEXTS; context++) {
        if (!s->synthetic_diagnostics &&
            (s->inactive_barrier[context] & ~INACTIVE_BARRIER_MASK)) {
            return -EINVAL;
        }
    }
    sgi_net_port_flood_start();
    router_changed(s);
    return 0;
}

static bool router_lines_needed(void *opaque)
{
    return router_offline(opaque);
}

/* A subsection, so a router online at both ends keeps the stream as it was. */
static const VMStateDescription vmstate_router_lines = {
    .name = TYPE_SGI_SN1_ROUTER "/lines",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = router_lines_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(unpowered, SGISN1RouterState),
        VMSTATE_BOOL(reset_held, SGISN1RouterState),
        VMSTATE_END_OF_LIST()
    },
};

typedef struct RouterTableMasksTmp {
    SGISN1RouterState *parent;
    bool table_masks;
} RouterTableMasksTmp;

static bool router_table_masks_needed(void *opaque)
{
    return ((SGISN1RouterState *)opaque)->synthetic_diagnostics;
}

static int router_table_masks_pre_save(void *opaque)
{
    RouterTableMasksTmp *tmp = opaque;

    tmp->table_masks = tmp->parent->table_masks;
    return 0;
}

/* The wire value only checks the profile; the property stays as realized. */
static bool router_table_masks_post_load(void *opaque, int version_id,
                                         Error **errp)
{
    RouterTableMasksTmp *tmp = opaque;

    if (tmp->table_masks != tmp->parent->table_masks) {
        error_setg(errp, "table-masks differs: stream %d, device %d",
                   tmp->table_masks, tmp->parent->table_masks);
        return false;
    }
    return true;
}

static const VMStateDescription vmstate_router_table_masks_tmp = {
    .name = TYPE_SGI_SN1_ROUTER "/table-masks/tmp",
    .pre_save = router_table_masks_pre_save,
    .post_load_errp = router_table_masks_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(table_masks, RouterTableMasksTmp),
        VMSTATE_END_OF_LIST()
    },
};

/* Only the diagnostic profile reads the property, so only it sends this. */
static const VMStateDescription vmstate_router_table_masks = {
    .name = TYPE_SGI_SN1_ROUTER "/table-masks",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = router_table_masks_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_WITH_TMP(SGISN1RouterState, RouterTableMasksTmp,
                         vmstate_router_table_masks_tmp),
        VMSTATE_END_OF_LIST()
    },
};

static bool router_sn2_needed(void *opaque)
{
    return ((SGISN1RouterState *)opaque)->sn2.enabled;
}

/* Refuse before the nested UART loads into a router that never built one. */
static bool router_sn2_pre_load(void *opaque, Error **errp)
{
    if (!((SGISN1RouterState *)opaque)->sn2.enabled) {
        error_setg(errp, "stream carries SN2 state but SN2 mode is off");
        return false;
    }
    return true;
}

static const VMStateDescription vmstate_router_sn2 = {
    .name = TYPE_SGI_SN1_ROUTER "/sn2",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = router_sn2_needed,
    .pre_load_errp = router_sn2_pre_load,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(sn2, SGISN1RouterState, 1,
                       vmstate_sgi_sn1_router_sn2, SGISN1RouterSN2),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_router = {
    .name = TYPE_SGI_SN1_ROUTER,
    .version_id = 4,
    .minimum_version_id = 4,
    .post_load = router_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(revision, SGISN1RouterState),
        VMSTATE_UINT8_EQUAL(synthetic_diagnostics, SGISN1RouterState),
        VMSTATE_UINT64_ARRAY(diagnostic, SGISN1RouterState, 3),
        VMSTATE_UINT64(protection, SGISN1RouterState),
        VMSTATE_UINT64_ARRAY(global, SGISN1RouterState, 2),
        VMSTATE_UINT64(global_port_def, SGISN1RouterState),
        VMSTATE_UINT64(jbus_control, SGISN1RouterState),
        VMSTATE_UINT64_ARRAY(scratch, SGISN1RouterState, 5),
        VMSTATE_UINT64_ARRAY(parameter, SGISN1RouterState,
                             SGI_SN1_ROUTER_PORTS),
        VMSTATE_UINT64_ARRAY(channel_test, SGISN1RouterState,
                             SGI_SN1_ROUTER_PORTS),
        VMSTATE_UINT64_ARRAY(remote_reset_mask, SGISN1RouterState,
                             SGI_SN1_ROUTER_PORTS),
        VMSTATE_UINT64_ARRAY(inactive_barrier, SGISN1RouterState,
                             INACTIVE_BARRIER_CONTEXTS),
        VMSTATE_UINT64_2DARRAY(local, SGISN1RouterState,
                             SGI_SN1_ROUTER_PORTS, LOCAL_ENTRIES),
        VMSTATE_UINT64_2DARRAY(meta, SGISN1RouterState,
                             SGI_SN1_ROUTER_PORTS, META_ENTRIES),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_router_lines,
        &vmstate_router_sn2,
        &vmstate_router_table_masks,
        NULL
    },
};

static void router_realize(DeviceState *dev, Error **errp)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER(dev);

    if (s->revision != 1) {
        error_setg(errp, "SN1 router supports only inferred chip revision one");
        return;
    }
    if (s->role != 0xf && s->role != 0xe && s->role != 0xc) {
        error_setg(errp, "SN1 router role must be 0xf, 0xe or 0xc");
        return;
    }
    if (s->sn2.enabled && s->uart) {
        error_setg(errp, "SN2 mode and l1-uart cannot be combined");
        return;
    }
    if (s->sn2.enabled && s->synthetic_diagnostics) {
        error_setg(errp, "SN2 mode and synthetic diagnostics cannot be "
                   "combined");
        return;
    }
    if (s->uart) {
        if (!s->uart->realized) {
            error_setg(errp, "SN1 router L1 UART must be realized first");
            return;
        }
        address_space_init(&s->uart_as,
            sysbus_mmio_get_region(SYS_BUS_DEVICE(s->uart), 0),
            "sn1-router.uart");
        s->uart_as_ready = true;
    }
    if (s->sn2.enabled) {
        if (!sgi_sn1_router_sn2_realize(&s->sn2, errp)) {
            return;
        }
    }
    qemu_register_resettable(OBJECT(dev));
}

static void router_unrealize(DeviceState *dev)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER(dev);

    qemu_unregister_resettable(OBJECT(dev));
    if (s->uart_as_ready) {
        address_space_destroy(&s->uart_as);
        s->uart_as_ready = false;
    }
}

void sgi_sn1_router_lock_cables(SGISN1RouterState *s)
{
    s->cables_locked = true;
}

void sgi_sn1_router_enable_synthetic_diagnostics(SGISN1RouterState *s)
{
    g_assert(!DEVICE(s)->realized);
    s->synthetic_diagnostics = 1;
}

void sgi_sn1_router_enable_sn2_mode(SGISN1RouterState *s)
{
    g_assert(!DEVICE(s)->realized);
    if (!s->sn2.enabled) {
        static const Property chardev_prop =
            DEFINE_PROP_CHR("chardev", SGISN1RouterState, sn2.chr);

        sgi_sn1_router_sn2_enable(&s->sn2);
        qdev_property_add_static(DEVICE(s), &chardev_prop);
    }
}

static void router_check_cable(const Object *obj, const char *name,
                                Object *value, Error **errp)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER((Object *)obj);
    unsigned port;

    if (sscanf(name, "port%u-cable", &port) != 1 ||
        port < 1 || port > SGI_SN1_ROUTER_PORTS) {
        error_setg(errp, "invalid router cable property");
        return;
    }
    if (value && (s->disabled_ports >> (port - 1) & 1)) {
        error_setg(errp, "router port %u is disabled", port);
        return;
    }
    if (s->cables_locked && value != OBJECT(s->cable[port - 1])) {
        error_setg(errp, "machine network attachments are fixed");
    }
}

static void router_init(Object *obj)
{
    SGISN1RouterState *s = SGI_SN1_ROUTER(obj);

    memory_region_init_io(&s->mmio, obj, &router_ops, s,
                          TYPE_SGI_SN1_ROUTER, ROUTER_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->mmio);
    for (unsigned p = 1; p <= SGI_SN1_ROUTER_PORTS; p++) {
        g_autofree char *name = g_strdup_printf("port%u-cable", p);

        object_property_add_link(obj, name, TYPE_SGI_NET_CABLE,
            (Object **)&s->cable[p - 1], router_check_cable, 0);
    }
    /* Levels from the brick's L1: power is high when on, hold when held. */
    qdev_init_gpio_in_named(DEVICE(obj), router_power_in, "power", 1);
    qdev_init_gpio_in_named(DEVICE(obj), router_reset_hold_in,
                            "reset-hold", 1);
    qdev_init_gpio_in_named(DEVICE(obj), router_role_in, "role", 1);
    object_property_add_link(obj, "l1-uart", TYPE_SGI_L1_UART,
        (Object **)&s->uart, qdev_prop_allow_set_link_before_realize,
        OBJ_PROP_LINK_STRONG);
}

static const Property router_properties[] = {
    DEFINE_PROP_UINT8("chip-revision", SGISN1RouterState, revision, 1),
    DEFINE_PROP_UINT8("role", SGISN1RouterState, role, 0xf),
    DEFINE_PROP_UINT8("disabled-ports", SGISN1RouterState, disabled_ports, 0),
    DEFINE_PROP_BOOL("table-masks", SGISN1RouterState, table_masks, false),
};

static void router_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGINetPortClass *pc = SGI_NET_PORT_CLASS(oc);

    dc->desc = "Eight-port SN1 NUMAlink router (bounded functional model)";
    dc->realize = router_realize;
    dc->unrealize = router_unrealize;
    dc->vmsd = &vmstate_router;
    dc->user_creatable = true;
    device_class_set_props(dc, router_properties);
    rc->phases.enter = router_reset_enter;
    rc->phases.exit = router_reset_exit;
    pc->forwards = router_forwards;
    pc->link_state = router_link_state;
    pc->neighbor = router_neighbor;
    pc->peer_changed = router_peer_changed;
    pc->receive = router_receive;
    pc->warm_reset = router_warm_reset;
}

static const TypeInfo router_info = {
    .name = TYPE_SGI_SN1_ROUTER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGISN1RouterState),
    .instance_init = router_init,
    .class_init = router_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_NET_PORT }, { }
    },
};

static void router_register(void)
{
    type_register_static(&router_info);
}

type_init(router_register)
