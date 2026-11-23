/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_NET_SEEQ8003_H
#define HW_NET_SEEQ8003_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SEEQ8003 "seeq8003"
OBJECT_DECLARE_SIMPLE_TYPE(Seeq8003State, SEEQ8003)

/* Input lines: high resets the chip; high means the transmit channel runs. */
#define SEEQ8003_GPIO_RESET   0
#define SEEQ8003_GPIO_TX_RUN  1

/* The chip's registers; the Rust crate defines the same layout. */
typedef struct SeeqCore {
    uint8_t station[6];
    uint8_t hash[8];
    uint8_t tx_cmd;
    uint8_t rx_cmd;
    uint8_t gap;
    uint8_t control;
    uint8_t config;
    uint8_t tx_status;
    uint8_t rx_status;
} SeeqCore;

void seeq_core_reset(SeeqCore *core);
uint8_t seeq_core_read(const SeeqCore *core, uint32_t reg);
bool seeq_core_write(SeeqCore *core, uint32_t reg, uint8_t value);
bool seeq_core_receive(SeeqCore *core, const uint8_t *frame, size_t len,
                       uint8_t *status, bool *interrupt);
uint8_t seeq_core_transmitted(SeeqCore *core, bool *interrupt);

/* The HPC1 whose Ethernet channels carry the chip's frames. */
void seeq8003_set_hpc1(Seeq8003State *s, DeviceState *hpc1);

/* The HPC1's side of that link, in rust/hw/misc/sgi-hpc1. */
uint32_t sgi_hpc1_enet_tx_fetch(DeviceState *hpc1, uint8_t *buf, uint32_t cap);
void sgi_hpc1_enet_tx_done(DeviceState *hpc1, uint8_t status, bool interrupt);
bool sgi_hpc1_enet_rx(DeviceState *hpc1, const uint8_t *frame, uint32_t len,
                      uint8_t status, bool interrupt);
void sgi_hpc1_set_eaddr(DeviceState *hpc1, const uint8_t mac[6]);

#endif
