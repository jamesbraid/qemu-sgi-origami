/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Seeq 8003 behind an HPC1; contract in hardware/seeq8003.rst. The Rust crate
 * holds the registers; this shell is the bus window and network client.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/net/seeq8003.h"
#include "migration/vmstate.h"
#include "net/net.h"

#define SEEQ_REGS       8
/* One register to a 32-bit slot, the byte in bits 7:0. */
#define SEEQ_WINDOW     (SEEQ_REGS * 4)
/* An Ethernet frame without its FCS; shorter ones are padded to this. */
#define SEEQ_MIN_FRAME  60
#define SEEQ_MAX_FRAME  4096

struct Seeq8003State {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    NICState *nic;
    NICConf conf;
    SeeqCore core;
    DeviceState *hpc1;
    /* Registers whose unmodelled writes are logged: once each. */
    uint8_t unmodelled_logged;
};

static uint64_t seeq_read(void *opaque, hwaddr addr, unsigned size)
{
    Seeq8003State *s = opaque;
    unsigned shift = 8 * (4 - (addr & 3) - size);
    uint32_t mask = UINT32_MAX >> (32 - 8 * size);

    return ((uint32_t)seeq_core_read(&s->core, addr >> 2) >> shift) & mask;
}

static void seeq_write(void *opaque, hwaddr addr, uint64_t value,
                       unsigned size)
{
    Seeq8003State *s = opaque;
    unsigned shift = 8 * (4 - (addr & 3) - size);
    uint8_t byte = value;

    /* Only a store that reaches bits 7:0 of the slot reaches the register. */
    if (shift == 0 && !seeq_core_write(&s->core, addr >> 2, byte) &&
        !(s->unmodelled_logged & BIT(addr >> 2))) {
        s->unmodelled_logged |= BIT(addr >> 2);
        qemu_log_mask(LOG_UNIMP, "seeq8003: write of 0x%02x to register "
                      "%u is not modelled\n", byte, (unsigned)(addr >> 2));
    }
}

static const MemoryRegionOps seeq_ops = {
    .read = seeq_read,
    .write = seeq_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static ssize_t seeq_receive(NetClientState *nc, const uint8_t *buf,
                            size_t size)
{
    Seeq8003State *s = qemu_get_nic_opaque(nc);
    uint8_t padded[SEEQ_MIN_FRAME] = { 0 };
    uint8_t status;
    bool interrupt;
    size_t len = size;

    /* A wire carries no frame under 64 bytes with its FCS; hosts do not pad. */
    if (size < SEEQ_MIN_FRAME) {
        memcpy(padded, buf, size);
        buf = padded;
        len = SEEQ_MIN_FRAME;
    }
    if (s->hpc1 && seeq_core_receive(&s->core, buf, len, &status, &interrupt)) {
        sgi_hpc1_enet_rx(s->hpc1, buf, len, status, interrupt);
    }
    return size;
}

static NetClientInfo seeq_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .receive = seeq_receive,
};

/* The HPC1 started its transmit channel: send every frame it holds. */
static void seeq_gpio(void *opaque, int line, int level)
{
    Seeq8003State *s = opaque;
    uint8_t frame[SEEQ_MAX_FRAME];
    uint32_t len;

    if (!level) {
        return;
    }
    if (line == SEEQ8003_GPIO_RESET) {
        seeq_core_reset(&s->core);
        return;
    }
    while ((len = sgi_hpc1_enet_tx_fetch(s->hpc1, frame, sizeof(frame)))) {
        bool interrupt;
        uint8_t status;

        qemu_send_packet(qemu_get_queue(s->nic), frame, len);
        status = seeq_core_transmitted(&s->core, &interrupt);
        sgi_hpc1_enet_tx_done(s->hpc1, status, interrupt);
    }
}

void seeq8003_set_hpc1(Seeq8003State *s, DeviceState *hpc1)
{
    s->hpc1 = hpc1;
}

static void seeq_reset_hold(Object *obj, ResetType type)
{
    seeq_core_reset(&SEEQ8003(obj)->core);
}

static void seeq_realize(DeviceState *dev, Error **errp)
{
    Seeq8003State *s = SEEQ8003(dev);

    memory_region_init_io(&s->mmio, OBJECT(dev), &seeq_ops, s, "seeq8003",
                          SEEQ_WINDOW);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mmio);
    qdev_init_gpio_in(dev, seeq_gpio, 2);
    s->nic = qemu_new_nic(&seeq_net_info, &s->conf,
                          object_get_typename(OBJECT(dev)), dev->id,
                          &dev->mem_reentrancy_guard, s);
    qemu_format_nic_info_str(qemu_get_queue(s->nic), s->conf.macaddr.a);
}

static void seeq_unrealize(DeviceState *dev)
{
    qemu_del_nic(SEEQ8003(dev)->nic);
}

static const VMStateDescription vmstate_seeq = {
    .name = "seeq8003",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(core.station, Seeq8003State, 6),
        VMSTATE_UINT8_ARRAY(core.hash, Seeq8003State, 8),
        VMSTATE_UINT8(core.tx_cmd, Seeq8003State),
        VMSTATE_UINT8(core.rx_cmd, Seeq8003State),
        VMSTATE_UINT8(core.gap, Seeq8003State),
        VMSTATE_UINT8(core.control, Seeq8003State),
        VMSTATE_UINT8(core.config, Seeq8003State),
        VMSTATE_UINT8(core.tx_status, Seeq8003State),
        VMSTATE_UINT8(core.rx_status, Seeq8003State),
        VMSTATE_END_OF_LIST()
    },
};

static const Property seeq_properties[] = {
    DEFINE_NIC_PROPERTIES(Seeq8003State, conf),
};

static void seeq_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = seeq_realize;
    dc->unrealize = seeq_unrealize;
    dc->vmsd = &vmstate_seeq;
    dc->desc = "Seeq 8003 Ethernet controller";
    dc->user_creatable = false;
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
    device_class_set_props(dc, seeq_properties);
    rc->phases.hold = seeq_reset_hold;
}

static const TypeInfo seeq_types[] = {
    {
        .name = TYPE_SEEQ8003,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(Seeq8003State),
        .class_init = seeq_class_init,
    },
};

DEFINE_TYPES(seeq_types)
