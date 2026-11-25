/* SPDX-License-Identifier: BSD-3-Clause */
/* The SN2-only registers of sgi-sn1-router; see sn1-router.rst. */
#include "qemu/osdep.h"
#include "hw/misc/sgi-sn1-router-sn2.h"
#include "hw/core/qdev.h"
#include "migration/vmstate.h"
#include "qapi/error.h"

#define PORT_WORD 0x18
#define REG_50000 0x50000
#define UART_BASE 0x240
#define UART_REGS 8
#define REG_SHIFT 3
#define PORT_STATUS 0x8

/* The port blocks' formula from the PROM's register map: ports 1 to 8. */
static hwaddr port_block(unsigned port)
{
    return ((port + 1) & 0xe) << 15 | ((port + 1) & 1) << 11;
}

static void uart_access(SGISN1RouterSN2 *sn2, SGINetPacket *packet)
{
    unsigned reg = (packet->addr - UART_BASE) >> REG_SHIFT;

    if (packet->op == SGI_NET_PACKET_READ) {
        packet->value = serial_io_ops.read(&sn2->serial, reg, 1);
    } else {
        serial_io_ops.write(&sn2->serial, reg, packet->data & 0xff, 1);
    }
}

SGISN1RouterSN2Result sgi_sn1_router_sn2_access(SGISN1RouterSN2 *sn2,
    SGINetPacket *packet, SGINetPacketFailure *failure)
{
    hwaddr a = packet->addr;
    bool write = packet->op == SGI_NET_PACKET_WRITE;

    if (a >= UART_BASE && a < UART_BASE + (UART_REGS << REG_SHIFT)) {
        uart_access(sn2, packet);
        return SGI_SN1_ROUTER_SN2_OK;
    }
    if (a == REG_50000) {
        if (write) {
            *failure = SGI_NET_PACKET_FAILURE_COMMAND;
            return SGI_SN1_ROUTER_SN2_REFUSED;
        }
        packet->value = 0;
        return SGI_SN1_ROUTER_SN2_OK;
    }
    if (a == PORT_WORD) {
        if (write) {
            sn2->port_word = packet->data;
        } else {
            packet->value = sn2->port_word;
        }
        return SGI_SN1_ROUTER_SN2_OK;
    }
    for (unsigned p = 1; p <= SGI_SN1_ROUTER_PORTS; p++) {
        if (a == port_block(p) + PORT_STATUS) {
            if (write) {
                sn2->port_status[p - 1] = packet->data;
            } else {
                packet->value = sn2->port_status[p - 1];
            }
            return SGI_SN1_ROUTER_SN2_OK;
        }
    }
    return SGI_SN1_ROUTER_SN2_UNHANDLED;
}

void sgi_sn1_router_sn2_enable(SGISN1RouterSN2 *sn2, Object *owner)
{
    sn2->enabled = true;
    object_initialize_child(owner, "sn2-uart", &sn2->serial, TYPE_SERIAL);
    object_property_add_alias(owner, "chardev", OBJECT(&sn2->serial),
                              "chardev");
}

bool sgi_sn1_router_sn2_realize(SGISN1RouterSN2 *sn2, Error **errp)
{
    return qdev_realize(DEVICE(&sn2->serial), NULL, errp);
}

void sgi_sn1_router_sn2_reset(SGISN1RouterSN2 *sn2)
{
    sn2->port_word = 0;
    memset(sn2->port_status, 0, sizeof(sn2->port_status));
    if (sn2->enabled && DEVICE(&sn2->serial)->realized) {
        serial_reset_device(&sn2->serial);
    }
}

const VMStateDescription vmstate_sgi_sn1_router_sn2 = {
    .name = "sgi-sn1-router/sn2-state",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT(serial, SGISN1RouterSN2, 0, vmstate_serial,
                       SerialState),
        VMSTATE_UINT64(port_word, SGISN1RouterSN2),
        VMSTATE_UINT64_ARRAY(port_status, SGISN1RouterSN2,
                             SGI_SN1_ROUTER_PORTS),
        VMSTATE_END_OF_LIST()
    },
};
