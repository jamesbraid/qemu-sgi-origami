/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_SCSI_WD33C93_H
#define HW_SCSI_WD33C93_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_WD33C93 "wd33c93"
OBJECT_DECLARE_SIMPLE_TYPE(WD33C93State, WD33C93)

/* Input lines: a high level resets the chip; high means the host DMA runs. */
#define WD33C93_GPIO_RESET    0
#define WD33C93_GPIO_DMA_RUN  1

/* Move up to @len bytes between @buf and memory; return how many moved. */
typedef uint32_t (*WD33C93DMAFunc)(void *opaque, uint8_t *buf, uint32_t len,
                                   bool to_memory);

void wd33c93_set_dma(WD33C93State *s, WD33C93DMAFunc fn, void *opaque);

#endif
