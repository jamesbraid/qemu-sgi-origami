/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The port contract on synthetic devices over real cables: a Hub that never
 * forwards, and a forwarding node with ports 1 and 2.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/qdev.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/mips/sgi/net-cable.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "system/memory.h"

#define TYPE_TEST_HUB "test-net-hub"
OBJECT_DECLARE_SIMPLE_TYPE(TestHubState, TEST_HUB)
#define TYPE_TEST_NODE "test-net-node"
OBJECT_DECLARE_SIMPLE_TYPE(TestNodeState, TEST_NODE)
#define TYPE_TEST_BARE "test-net-bare"

struct TestHubState {
    DeviceState parent_obj;
    uint32_t id;
    unsigned int received;
    SGINetCableState *cable;
};

struct TestNodeState {
    DeviceState parent_obj;
    uint32_t id;
    bool enabled;
    SGINetCableState *cable[3];
};

static bool test_cable_neighbor(SGINetCableState *cable, Object *port,
                                unsigned int index, Object **peer_port,
                                unsigned int *peer_index)
{
    return cable &&
           sgi_net_cable_neighbor(cable, port, index, peer_port, peer_index);
}

static SGINetPacketResult test_hub_receive(Object *port, unsigned int index,
                                           SGINetPacket *packet, Error **errp)
{
    TestHubState *hub = TEST_HUB(port);

    hub->received++;
    if (packet->vector) {
        return SGI_NET_PACKET_NONE;
    }
    packet->value = hub->id;
    return SGI_NET_PACKET_OK;
}

static bool test_hub_neighbor(Object *port, unsigned int index,
                              Object **peer_port, unsigned int *peer_index)
{
    return test_cable_neighbor(TEST_HUB(port)->cable, port, index, peer_port,
                               peer_index);
}

static void test_hub_class_init(ObjectClass *oc, const void *data)
{
    SGINetPortClass *pc = SGI_NET_PORT_CLASS(oc);

    pc->receive = test_hub_receive;
    pc->neighbor = test_hub_neighbor;
}

/* The next nybble names the exit port. */
static SGINetPacketResult test_node_receive(Object *port, unsigned int index,
                                            SGINetPacket *packet,
                                            Error **errp)
{
    TestNodeState *node = TEST_NODE(port);
    unsigned int nybble = packet->vector & 0xf;

    if (!packet->vector) {
        packet->value = node->id;
        packet->source = index;
        return SGI_NET_PACKET_OK;
    }
    if (nybble < 1 || nybble > 2) {
        return SGI_NET_PACKET_NONE;
    }
    return sgi_net_port_forward(port, index, nybble, packet, errp);
}

static bool test_node_forwards(Object *port, unsigned int index)
{
    return true;
}

static SGINetPortLinkState test_node_link_state(Object *port,
                                                unsigned int index)
{
    return (SGINetPortLinkState) { .enabled = TEST_NODE(port)->enabled };
}

static bool test_node_neighbor(Object *port, unsigned int index,
                               Object **peer_port, unsigned int *peer_index)
{
    return index >= 1 && index <= 2 &&
           test_cable_neighbor(TEST_NODE(port)->cable[index], port, index,
                               peer_port, peer_index);
}

static void test_node_class_init(ObjectClass *oc, const void *data)
{
    SGINetPortClass *pc = SGI_NET_PORT_CLASS(oc);

    pc->receive = test_node_receive;
    pc->forwards = test_node_forwards;
    pc->link_state = test_node_link_state;
    pc->neighbor = test_node_neighbor;
}

static const TypeInfo test_types[] = {
    {
        .name = TYPE_TEST_HUB,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(TestHubState),
        .class_init = test_hub_class_init,
        .interfaces = (const InterfaceInfo[]) { { TYPE_SGI_NET_PORT }, { } },
    },
    {
        .name = TYPE_TEST_NODE,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(TestNodeState),
        .class_init = test_node_class_init,
        .interfaces = (const InterfaceInfo[]) { { TYPE_SGI_NET_PORT }, { } },
    },
    {
        /* Implements the interface and none of its hooks. */
        .name = TYPE_TEST_BARE,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(DeviceState),
        .interfaces = (const InterfaceInfo[]) { { TYPE_SGI_NET_PORT }, { } },
    },
};

void memory_region_transaction_begin(void)
{
}

void memory_region_transaction_commit(void)
{
}

static Object *container_new(void)
{
    static unsigned int serial;
    g_autofree char *name = g_strdup_printf("case%u", serial++);

    return object_property_add_new_container(object_get_root(), name);
}

static TestHubState *hub_new(Object *parent, const char *name, uint32_t id)
{
    DeviceState *dev = qdev_new(TYPE_TEST_HUB);

    TEST_HUB(dev)->id = id;
    object_property_add_child(parent, name, OBJECT(dev));
    qdev_realize(dev, NULL, &error_abort);
    return TEST_HUB(dev);
}

static TestNodeState *node_new(Object *parent, const char *name, uint32_t id)
{
    DeviceState *dev = qdev_new(TYPE_TEST_NODE);

    TEST_NODE(dev)->id = id;
    TEST_NODE(dev)->enabled = true;
    object_property_add_child(parent, name, OBJECT(dev));
    qdev_realize(dev, NULL, &error_abort);
    return TEST_NODE(dev);
}

static SGINetCableState *cable_new(Object *parent, const char *name,
                                   Object *a, unsigned int a_index,
                                   Object *b, unsigned int b_index)
{
    DeviceState *dev = qdev_new(TYPE_SGI_NET_CABLE);
    SGINetCableState *cable = SGI_NET_CABLE(dev);

    object_property_add_child(parent, name, OBJECT(dev));
    sgi_net_cable_set_end(cable, 0, a, a_index);
    sgi_net_cable_set_end(cable, 1, b, b_index);
    qdev_realize(dev, NULL, &error_abort);
    return cable;
}

/* Join node a's port 2 to node b's port 1. */
static SGINetCableState *node_chain(Object *parent, const char *name,
                                    TestNodeState *a, TestNodeState *b)
{
    a->cable[2] = b->cable[1] = cable_new(parent, name, OBJECT(a), 2,
                                          OBJECT(b), 1);
    return a->cable[2];
}

static SGINetCableState *node_hub(Object *parent, const char *name,
                                  TestNodeState *node, unsigned int port,
                                  TestHubState *hub)
{
    node->cable[port] = hub->cable = cable_new(parent, name, OBJECT(node),
                                               port, OBJECT(hub), 0);
    return hub->cable;
}

static bool match_id(Object *port, unsigned int index, void *opaque)
{
    uint32_t id = *(uint32_t *)opaque;

    if (object_dynamic_cast(port, TYPE_TEST_NODE)) {
        return TEST_NODE(port)->id == id;
    }
    return TEST_HUB(port)->id == id;
}

static bool match_any(Object *port, unsigned int index, void *opaque)
{
    return true;
}

/* A Hub of the SN0 and SN1 families never forwards, so it ends every walk. */
static void test_hub_never_forwards(void)
{
    Object *parent = container_new();
    TestHubState *hub = hub_new(parent, "hub", 7);
    TestNodeState *node = node_new(parent, "node", 1);
    SGINetPacket packet = { .op = SGI_NET_PACKET_READ };
    DeviceState *bare = qdev_new(TYPE_TEST_BARE);
    Object *peer;
    unsigned int peer_index;

    g_assert_false(sgi_net_port_forwards(OBJECT(hub), 0));
    g_assert_true(sgi_net_port_forwards(OBJECT(node), 0));

    /* A route that ends at the Hub reaches it. */
    node_hub(parent, "cable", node, 2, hub);
    g_assert_cmpuint(sgi_net_port_find(OBJECT(node), match_any, NULL, &peer,
                                       &peer_index), ==, 1);
    g_assert_true(peer == OBJECT(hub));
    g_assert_cmpuint(sgi_net_port_find(OBJECT(hub), match_any, NULL, NULL,
                                       NULL), ==, 1);
    packet.vector = 0x2;
    g_assert_cmpint(sgi_net_port_receive(OBJECT(node), 1, &packet,
                                         &error_abort), ==,
                    SGI_NET_PACKET_OK);
    g_assert_cmpuint(packet.value, ==, 7);
    g_assert_cmpuint(hub->received, ==, 1);

    /* A route that goes on past it is refused before the Hub sees it. */
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x12 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(node), 1, &packet,
                                         &error_abort), ==,
                    SGI_NET_PACKET_NONE);
    g_assert_cmphex(packet.reply_vector, ==, 0);
    g_assert_cmpuint(hub->received, ==, 1);

    /* A device with none of the hooks forwards nothing and has no link. */
    object_property_add_child(parent, "bare", OBJECT(bare));
    qdev_realize(bare, NULL, &error_abort);
    g_assert_false(sgi_net_port_forwards(OBJECT(bare), 0));
    g_assert_false(sgi_net_port_neighbor(OBJECT(bare), 0, &peer,
                                         &peer_index));
    g_assert_cmpuint(sgi_net_port_find(OBJECT(bare), match_any, NULL, NULL,
                                       NULL), ==, 0);
    object_unparent(parent);
}

static void test_find(void)
{
    Object *parent = container_new();
    TestNodeState *n0 = node_new(parent, "n0", 0);
    TestNodeState *n1 = node_new(parent, "n1", 2);
    TestNodeState *n2 = node_new(parent, "n2", 4);
    SGINetCableState *c12;
    uint32_t id;
    Object *found;
    unsigned int found_index;

    node_chain(parent, "c01", n0, n1);
    c12 = node_chain(parent, "c12", n1, n2);

    /* A chain: the walk goes through the middle node to the far one. */
    id = 4;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, &found,
                                       &found_index), ==, 1);
    g_assert_true(found == OBJECT(n2));
    g_assert_cmpuint(found_index, ==, 1);
    id = 2;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, &found,
                                       &found_index), ==, 1);
    g_assert_true(found == OBJECT(n1));
    id = 0;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 0);

    /* A down cable cuts the walk. */
    object_property_set_bool(OBJECT(c12), "down", true, &error_abort);
    id = 4;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 0);
    object_property_set_bool(OBJECT(c12), "down", false, &error_abort);
    id = 4;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 1);

    /* A disabled port cuts it too. */
    n2->enabled = false;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 0);
    n2->enabled = true;

    /* Closing the ring visits each node once and never matches the start. */
    n2->cable[2] = n0->cable[1] = cable_new(parent, "c20", OBJECT(n2), 2,
                                            OBJECT(n0), 1);
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_any, NULL, NULL,
                                       NULL), ==, 2);
    id = 4;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 1);
    id = 0;
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 0);
    object_unparent(parent);
}

/* Two holders of one id are counted twice, so a caller can refuse. */
static void test_find_duplicate(void)
{
    Object *parent = container_new();
    TestNodeState *n0 = node_new(parent, "n0", 0);
    TestNodeState *n1 = node_new(parent, "n1", 2);
    TestNodeState *n2 = node_new(parent, "n2", 2);
    uint32_t id = 2;

    node_chain(parent, "c01", n0, n1);
    node_chain(parent, "c12", n1, n2);
    g_assert_cmpuint(sgi_net_port_find(OBJECT(n0), match_id, &id, NULL,
                                       NULL), ==, 2);
    object_unparent(parent);
}

static void test_forward(void)
{
    Object *parent = container_new();
    TestNodeState *n0 = node_new(parent, "n0", 0);
    TestNodeState *n1 = node_new(parent, "n1", 2);
    TestNodeState *n2 = node_new(parent, "n2", 4);
    SGINetCableState *c12 = node_chain(parent, "c12", n1, n2);
    SGINetPacket packet = { .op = SGI_NET_PACKET_READ, .vector = 0x2 };

    node_chain(parent, "c01", n0, n1);

    /* Entering n1 on port 1, the nybble names port 2, which ends at n2. */
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_OK);
    g_assert_cmpuint(packet.value, ==, 4);
    g_assert_cmpuint(packet.source, ==, 1);
    g_assert_cmpuint(packet.hops, ==, 1);
    g_assert_cmphex(packet.vector, ==, 0);
    g_assert_cmphex(packet.reply_vector, ==, 1);

    /* Entering on port 2, the nybble names port 1, and the reply notes 2. */
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x1 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 2, &packet, &error_abort),
                    ==, SGI_NET_PACKET_OK);
    g_assert_cmpuint(packet.value, ==, 0);
    g_assert_cmphex(packet.reply_vector, ==, 2);

    /* Two hops: out of n0 port 2 into n1, then out of n1 port 2 to n2. */
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x22 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n0), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_OK);
    g_assert_cmpuint(packet.value, ==, 4);
    g_assert_cmpuint(packet.hops, ==, 2);
    g_assert_cmphex(packet.reply_vector, ==, 0x11);

    /* A link that is down answers nothing and leaves no reply path. */
    object_property_set_bool(OBJECT(c12), "down", true, &error_abort);
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x2 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_NONE);
    g_assert_cmphex(packet.reply_vector, ==, 0);
    object_property_set_bool(OBJECT(c12), "down", false, &error_abort);

    /* A nybble that names no port is refused. */
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x3 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_NONE);

    /* The fifteen-hop limit holds. */
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x2,
                              .hops = SGI_NET_PORT_MAX_HOPS };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_NONE);
    packet = (SGINetPacket) { .op = SGI_NET_PACKET_READ, .vector = 0x2,
                              .hops = SGI_NET_PORT_MAX_HOPS - 1 };
    g_assert_cmpint(sgi_net_port_receive(OBJECT(n1), 1, &packet, &error_abort),
                    ==, SGI_NET_PACKET_OK);
    object_unparent(parent);
}

int main(int argc, char **argv)
{
    Object *machine;

    g_test_init(&argc, &argv, NULL);
    qemu_init_main_loop(&error_abort);
    module_call_init(MODULE_INIT_QOM);
    type_register_static_array(test_types, ARRAY_SIZE(test_types));
    machine = object_property_add_new_container(object_get_root(), "machine");
    object_property_add_new_container(machine, "unattached");
    g_test_add_func("/sgi-net-port/hub-never-forwards",
                    test_hub_never_forwards);
    g_test_add_func("/sgi-net-port/find", test_find);
    g_test_add_func("/sgi-net-port/find-duplicate", test_find_duplicate);
    g_test_add_func("/sgi-net-port/forward", test_forward);
    return g_test_run();
}
