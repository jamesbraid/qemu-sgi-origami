/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_NET_SGI_MACE_ETH_H
#define HW_NET_SGI_MACE_ETH_H

#include "hw/core/sysbus.h"
#include "hw/net/ics1890.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "net/net.h"

#define TYPE_SGI_MACE_ETH "sgi-mace-eth"
OBJECT_DECLARE_SIMPLE_TYPE(SGIMACEEthState, SGI_MACE_ETH)

typedef void (*SGIMACEEthIRQRequest)(void *opaque, uint32_t value);
typedef void (*SGIMACEEthResetIRQ)(void *opaque);

void sgi_mace_eth_set_irq_handlers(SGIMACEEthState *s, void *opaque,
                                   SGIMACEEthIRQRequest request,
                                   SGIMACEEthResetIRQ reset);
/* Recompute IRQs after MACE has restored its IRQ baseline. */
void sgi_mace_eth_restore_post_load(SGIMACEEthState *s);

struct SGIMACEEthState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    uint64_t mac_control;
    uint64_t dma_control;
    uint64_t station;
    uint64_t secondary_station;
    uint64_t multicast_mask;
    uint64_t tx_diag[8];
    uint8_t rx_delay;
    uint8_t rx_host_flow_control;
    uint64_t tx_base;
    uint32_t int_status;
    uint64_t tx_vector;
    void *irq_opaque;
    SGIMACEEthIRQRequest irq_request;
    SGIMACEEthResetIRQ irq_reset;
    bool defer_post_load;
    uint16_t tx_read;
    uint16_t tx_write;
    uint8_t tx_reinit_seen;
    bool tx_stopped;
    bool rx_stopped;
    uint8_t rx_reinit_seen;
    uint32_t rx_fifo[16];
    uint8_t rx_read;
    uint8_t rx_write;
    uint8_t rx_count;
    uint8_t rx_sequence;
    bool rx_read_generation;
    bool rx_write_generation;
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    NICConf conf;
    /* Set with mac when the address came from the default generator. */
    bool mac_generated;
    NICState *nic;
    ICS1890State *phy;
    QEMUTimer *mdio_timer;
    QEMUTimer *rx_timer;
    QEMUTimer *rx_underflow_timer;
    QEMUTimer *tx_done_timer;
    /* When a wire would have finished the frames delivered so far. */
    int64_t rx_wire_ns;
    bool rx_pending;
    bool rx_gather_open;
    uint32_t rx_gather_address;
    uint16_t rx_gather_cursor;
    uint8_t rx_gather_sequence;
    QEMUBH *flush_bh;
    bool flush_rx_only;
    uint16_t mdio_data;
    uint16_t mdio_address;
    uint16_t mdio_pending_value;
    uint8_t phy_address;
    bool phy_ics1890;
    bool mdio_busy;
    bool mdio_pending_read;
};

#endif
