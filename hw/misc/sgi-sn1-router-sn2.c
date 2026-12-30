/* SPDX-License-Identifier: BSD-3-Clause */
/* The SN2-only registers of sgi-sn1-router; see sn1-router.rst. */
#include "qemu/osdep.h"
#include "hw/misc/sgi-sn1-router-sn2.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/log.h"

#define PORT_WORD 0x18
#define REG_50000 0x50000
/* The controller's mailbox: four registers of 0x240 + 8 * i, as on the NL4. */
#define MBOX_TX_DATA 0x240
#define MBOX_TX_STATUS 0x248
#define MBOX_RX_DATA 0x250
#define MBOX_RX_STATUS 0x258
#define PORT_STATUS 0x8

/* The port blocks' formula from the PROM's register map: ports 1 to 8. */
static hwaddr port_block(unsigned port)
{
    return ((port + 1) & 0xe) << 15 | ((port + 1) & 1) << 11;
}

/* Present the next eight reply bytes, padded with the frame flag. */
static void sn2_rx_refill(SGISN1RouterSN2 *sn2)
{
    unsigned n = MIN(8, sn2->rx_len);

    if (sn2->rx_full || !n) {
        return;
    }
    sn2->rx_word = 0x7e7e7e7e7e7e7e7eULL;
    for (unsigned i = 0; i < n; i++) {
        sn2->rx_word &= ~(0xffULL << 8 * i);
        sn2->rx_word |= (uint64_t)sn2->rx[i] << 8 * i;
    }
    sn2->rx_len -= n;
    memmove(sn2->rx, sn2->rx + n, sn2->rx_len);
    sn2->rx_full = true;
}

static int sn2_can_read(void *opaque)
{
    SGISN1RouterSN2 *sn2 = opaque;

    return sizeof(sn2->rx) - sn2->rx_len;
}

static void sn2_receive_bytes(void *opaque, const uint8_t *buf, int size)
{
    SGISN1RouterSN2 *sn2 = opaque;

    memcpy(sn2->rx + sn2->rx_len, buf, size);
    sn2->rx_len += size;
    sn2_rx_refill(sn2);
}

/* A frame goes out as 64-bit words, first byte in bits 7:0. */
static void sn2_mailbox_send(SGISN1RouterSN2 *sn2, uint64_t word)
{
    uint8_t bytes[8];

    if (!qemu_chr_fe_backend_connected(&sn2->chr)) {
        if (!sn2->no_l1_noted) {
            sn2->no_l1_noted = true;
            qemu_log_mask(LOG_UNIMP, "sgi-sn1-router: mailbox word dropped, "
                          "no L1 is attached\n");
        }
        return;
    }
    stq_le_p(bytes, word);
    qemu_chr_fe_write_all(&sn2->chr, bytes, sizeof(bytes));
}

/* Answer a mailbox request; false is a refusal. */
static bool sn2_mailbox(SGISN1RouterSN2 *sn2, SGINetPacket *packet)
{
    bool write = packet->op == SGI_NET_PACKET_WRITE;

    switch (packet->addr) {
    case MBOX_TX_STATUS:
        /* Bit 0 is busy; a word goes out at once, so it reads idle. */
        packet->value = 0;
        return !write;
    case MBOX_TX_DATA:
        if (write) {
            sn2_mailbox_send(sn2, packet->data);
        }
        return write;
    case MBOX_RX_STATUS:
        if (!write) {
            packet->value = sn2->rx_full;
            return true;
        }
        /* The PROM writes 0 to take a word; nothing else is known. */
        if (packet->data) {
            return false;
        }
        sn2->rx_full = false;
        sn2_rx_refill(sn2);
        if (qemu_chr_fe_backend_connected(&sn2->chr)) {
            qemu_chr_fe_accept_input(&sn2->chr);
        }
        return true;
    default:
        if (write) {
            return false;
        }
        if (!sn2->rx_full) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-sn1-router: reply word read "
                          "with none waiting\n");
        }
        packet->value = sn2->rx_full ? sn2->rx_word : 0;
        return true;
    }
}

SGISN1RouterSN2Result sgi_sn1_router_sn2_access(SGISN1RouterSN2 *sn2,
    SGINetPacket *packet, SGINetPacketFailure *failure)
{
    hwaddr a = packet->addr;
    bool write = packet->op == SGI_NET_PACKET_WRITE;

    if (a >= MBOX_TX_DATA && a <= MBOX_RX_STATUS) {
        if (!sn2_mailbox(sn2, packet)) {
            *failure = SGI_NET_PACKET_FAILURE_COMMAND;
            return SGI_SN1_ROUTER_SN2_REFUSED;
        }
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

void sgi_sn1_router_sn2_enable(SGISN1RouterSN2 *sn2)
{
    sn2->enabled = true;
}

bool sgi_sn1_router_sn2_realize(SGISN1RouterSN2 *sn2, Error **errp)
{
    qemu_chr_fe_set_handlers(&sn2->chr, sn2_can_read, sn2_receive_bytes, NULL,
                             NULL, sn2, NULL, true);
    return true;
}

void sgi_sn1_router_sn2_reset(SGISN1RouterSN2 *sn2)
{
    sn2->port_word = 0;
    memset(sn2->port_status, 0, sizeof(sn2->port_status));
    sn2->rx_len = 0;
    sn2->rx_word = 0;
    sn2->rx_full = false;
}

static int sn2_post_load(void *opaque, int version_id)
{
    SGISN1RouterSN2 *sn2 = opaque;

    return sn2->rx_len > sizeof(sn2->rx) ? -EINVAL : 0;
}

const VMStateDescription vmstate_sgi_sn1_router_sn2 = {
    .name = "sgi-sn1-router/sn2-state",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = sn2_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(rx, SGISN1RouterSN2, SGI_SN1_ROUTER_SN2_RX_SIZE),
        VMSTATE_UINT32(rx_len, SGISN1RouterSN2),
        VMSTATE_UINT64(rx_word, SGISN1RouterSN2),
        VMSTATE_BOOL(rx_full, SGISN1RouterSN2),
        VMSTATE_UINT64(port_word, SGISN1RouterSN2),
        VMSTATE_UINT64_ARRAY(port_status, SGISN1RouterSN2,
                             SGI_SN1_ROUTER_PORTS),
        VMSTATE_END_OF_LIST()
    },
};
