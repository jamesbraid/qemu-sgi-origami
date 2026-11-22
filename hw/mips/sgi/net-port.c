/* SPDX-License-Identifier: BSD-3-Clause */
/* The network port interface; see the header for the contract. */

#include "qemu/osdep.h"
#include "hw/mips/sgi-net-port.h"
#include "qemu/log.h"
#include "qemu/module.h"

const char *sgi_net_port_describe(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    return pc->describe ? pc->describe(port, index) : "a network port";
}

bool sgi_net_port_forwards(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    return pc->forwards && pc->forwards(port, index);
}

SGINetPortLinkState sgi_net_port_link_state(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    if (pc->link_state) {
        return pc->link_state(port, index);
    }
    return (SGINetPortLinkState) { .enabled = true, .eight_bit = false };
}

void sgi_net_port_peer_changed(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    if (pc->peer_changed) {
        pc->peer_changed(port, index);
    }
}

void sgi_net_port_link_reset(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    if (pc->link_reset) {
        pc->link_reset(port, index);
    }
}

bool sgi_net_port_neighbor(Object *port, unsigned int index,
                           Object **peer_port, unsigned int *peer_index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    return pc->neighbor && pc->neighbor(port, index, peer_port, peer_index);
}

typedef struct SGINetPortWalk {
    GPtrArray *visited;
    SGINetPortMatch match;
    void *opaque;
    unsigned int count;
    Object **found;
    unsigned int *found_index;
} SGINetPortWalk;

static void sgi_net_port_walk(SGINetPortWalk *walk, Object *from)
{
    unsigned int index;

    for (index = 0; index < 32; index++) {
        Object *peer;
        unsigned int peer_index;

        if (!sgi_net_port_neighbor(from, index, &peer, &peer_index) ||
            g_ptr_array_find(walk->visited, peer, NULL)) {
            continue;
        }
        g_ptr_array_add(walk->visited, peer);
        if (walk->match(peer, peer_index, walk->opaque)) {
            if (!walk->count++) {
                if (walk->found) {
                    *walk->found = peer;
                }
                if (walk->found_index) {
                    *walk->found_index = peer_index;
                }
            }
        }
        if (sgi_net_port_forwards(peer, peer_index)) {
            sgi_net_port_walk(walk, peer);
        }
    }
}

unsigned int sgi_net_port_find(Object *start, SGINetPortMatch match,
                               void *opaque, Object **found,
                               unsigned int *found_index)
{
    SGINetPortWalk walk = {
        .visited = g_ptr_array_new(),
        .match = match,
        .opaque = opaque,
        .found = found,
        .found_index = found_index,
    };
    unsigned int count;

    g_ptr_array_add(walk.visited, start);
    sgi_net_port_walk(&walk, start);
    count = walk.count;
    g_ptr_array_free(walk.visited, true);
    return count;
}

SGINetPacketResult sgi_net_port_forward(Object *port,
                                        unsigned int arrival_index,
                                        unsigned int exit_index,
                                        SGINetPacket *packet, Error **errp)
{
    uint64_t remaining = packet->vector >> 4;
    Object *peer_port;
    unsigned int peer_index;

    if (packet->hops == SGI_NET_PORT_MAX_HOPS ||
        !sgi_net_packet_append_reply(packet, arrival_index)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-net-port: refusing unsupported vector path\n");
        return SGI_NET_PACKET_NONE;
    }
    if (!sgi_net_port_neighbor(port, exit_index, &peer_port, &peer_index)) {
        return SGI_NET_PACKET_NONE;
    }
    if (remaining && !sgi_net_port_forwards(peer_port, peer_index)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-net-port: refusing unsupported vector path\n");
        return SGI_NET_PACKET_NONE;
    }
    packet->vector = remaining;
    packet->hops++;
    return sgi_net_port_receive(peer_port, peer_index, packet, errp);
}

bool sgi_net_port_negotiate_eight_bit(Object *port, unsigned int index,
                                      Object *peer_port,
                                      unsigned int peer_index)
{
    return sgi_net_port_link_state(port, index).eight_bit ||
           sgi_net_port_link_state(peer_port, peer_index).eight_bit;
}

SGINetPacketResult sgi_net_port_receive(Object *port, unsigned int index,
                                        SGINetPacket *packet, Error **errp)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);
    SGINetPacketResult result = SGI_NET_PACKET_NONE;

    if (pc->receive) {
        result = pc->receive(port, index, packet, errp);
    }
    if (result == SGI_NET_PACKET_NONE) {
        /*
         * Refused at any hop: no partial reply path survives, at any
         * * level of the recursive forwarding chain this unwinds through.
         */
        packet->reply_vector = 0;
    }
    return result;
}

void sgi_net_port_record_check_error(Object *port, unsigned int index)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    if (pc->record_check_error) {
        pc->record_check_error(port, index);
    }
}

struct SGINetWarmReset {
    GPtrArray *visited;
    GPtrArray *taken;
};

SGINetWarmReset *sgi_net_warm_reset_begin(Object *origin)
{
    SGINetWarmReset *event = g_new0(SGINetWarmReset, 1);

    event->visited = g_ptr_array_new();
    event->taken = g_ptr_array_new();
    sgi_net_warm_reset_visit(event, origin);
    return event;
}

void sgi_net_warm_reset_end(SGINetWarmReset *event)
{
    if (event) {
        g_ptr_array_free(event->visited, true);
        g_ptr_array_free(event->taken, true);
        g_free(event);
    }
}

bool sgi_net_warm_reset_visit(SGINetWarmReset *event, Object *chip)
{
    if (g_ptr_array_find(event->visited, chip, NULL)) {
        return false;
    }
    g_ptr_array_add(event->visited, chip);
    return true;
}

void sgi_net_warm_reset_take(SGINetWarmReset *event, Object *chip)
{
    g_ptr_array_add(event->taken, chip);
}

GPtrArray *sgi_net_warm_reset_taken(SGINetWarmReset *event)
{
    return event->taken;
}

bool sgi_net_port_warm_reset(Object *port, unsigned int index,
                             SGINetWarmReset *event)
{
    SGINetPortClass *pc = SGI_NET_PORT_GET_CLASS(port);

    return pc->warm_reset && pc->warm_reset(port, index, event);
}

bool sgi_net_packet_append_reply(SGINetPacket *packet, unsigned int index)
{
    if (packet->reply_vector > (UINT64_MAX >> 4)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-net-port: refusing overflowing vector reply "
                      "path\n");
        return false;
    }
    packet->reply_vector = (packet->reply_vector << 4) | index;
    return true;
}

static uint64_t sgi_net_port_flood_generation;

uint64_t sgi_net_port_flood_start(void)
{
    return ++sgi_net_port_flood_generation;
}

uint64_t sgi_net_port_flood_current(void)
{
    return sgi_net_port_flood_generation;
}

static const TypeInfo sgi_net_port_types[] = {
    {
        .name = TYPE_SGI_NET_PORT,
        .parent = TYPE_INTERFACE,
        .class_size = sizeof(SGINetPortClass),
    },
};

DEFINE_TYPES(sgi_net_port_types)
