/* SPDX-License-Identifier: BSD-3-Clause */
/* The NUMAlink 4 router; see docs/system/ia64/nl4-router.rst. */
#include "qemu/osdep.h"
#include "hw/misc/sgi-nl4-router.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi-net-port.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/module.h"

#define NL4_PART 0x239
#define NL4_REVISION 1
#define NL4_PINS 0xf
#define NL4_MANUFACTURER 0x24

/* Bit 32 of a request's address selects the chip word: register 0. */
#define NL4_CHIP_WORD (1ULL << 32)
#define NL4_SPACE 0x10000000ULL
#define NL4_PORT_BASE 0x8000000ULL
#define NL4_PORT_SHIFT 24

#define NL4_REG_STATUS 0x0
#define NL4_MBOX_TX_STATUS 0x30
#define NL4_MBOX_TX_DATA 0x38
#define NL4_MBOX_RX_STATUS 0x40
#define NL4_MBOX_RX_DATA 0x48
#define NL4_SCRATCH 0x1000
#define NL4_SCRATCH_END 0x10a0
#define NL4_LB_ERROR_SUMMARY 0x2010
#define NL4_LB_ERROR_CLEAR 0x2018
/* In a port block: the link state, as a BX2 router's ports read. */
#define NL4_PORT_LLP_STATE 0x1898
#define NL4_LLP_STATE_UP 0x514eULL
#define NL4_LLP_STATE_DOWN 0x7f3ULL
#define NL4_PORT_ERROR_SUMMARY 0x2200
#define NL4_PORT_ERROR_CLEAR 0x2208
#define NL4_PORT_FIRST_ERROR 0x2210
#define NL4_PORT_POWER_NOT_OK 1ULL
#define NL4_LOCK 0x1030
#define NL4_LOCK_ALIAS 0x1038
/* Block 0's tables, and the tables at the start of each port block. */
#define NL4_BLOCK_TABLES 0x5000
#define NL4_BLOCK_TABLES_END 0x6800
#define NL4_PORT_TABLES_END 0x1840

#define NL4_GLOBAL_WORDS 1009
#define NL4_PORT_WORDS 841
#define NL4_WORDS (NL4_GLOBAL_WORDS + SGI_NL4_ROUTER_PORTS * NL4_PORT_WORDS)
#define NL4_RX_SIZE 512

typedef struct NL4Range {
    uint32_t start, end;
} NL4Range;

/* The PROM's registers, the table extents and the error clears; no others. */
static const NL4Range nl4_global[] = {
    { 0x0, 0x8 }, { 0x10, 0x18 }, { 0x20, 0x28 },
    { 0x1000, 0x10a0 }, { 0x2000, 0x2018 }, { 0x2020, 0x2028 },
    { 0x2030, 0x2038 }, { 0x2050, 0x2058 }, { 0x2060, 0x2068 },
    { 0x2700, 0x2708 }, { 0x4000, 0x4008 }, { 0x4010, 0x4018 },
    { 0x4020, 0x4028 }, { 0x4e00, 0x4f88 }, { 0x4f90, 0x4fb0 },
    { 0x5000, 0x6800 }, { 0x1001900, 0x1001940 }, { 0x1002700, 0x1002708 },
    { 0x1003000, 0x1003060 }, { 0x1003100, 0x1003108 },
    { 0x1004000, 0x1004008 }, { 0x1004080, 0x1004088 },
    { 0x1004100, 0x1004108 }, { 0x1004180, 0x1004188 },
    { 0x1004200, 0x1004208 }, { 0x1004280, 0x1004288 },
    { 0x1004300, 0x1004308 }, { 0x1004380, 0x1004388 },
    { 0x1004400, 0x1004408 }, { 0x1004480, 0x1004488 },
    { 0x1005000, 0x1005008 }, { 0x1005080, 0x1005088 },
    { 0x1005100, 0x1005108 }, { 0x1006000, 0x1006018 },
    { 0x1006020, 0x1006038 }, { 0x1006040, 0x1006058 },
    { 0x1007100, 0x1007118 }, { 0x1008000, 0x1008008 },
    { 0x1008080, 0x1008088 }, { 0x1080000, 0x1080008 },
    { 0x1090000, 0x1090008 }, { 0x10a0000, 0x10a0008 },
    { 0x10b0000, 0x10b0008 }, { 0x10c0000, 0x10c0008 },
    { 0x10d0000, 0x10d0008 }, { 0x10e0000, 0x10e0008 },
    { 0x10f0000, 0x10f0008 }, { 0x1100000, 0x1100008 },
    { 0x1100080, 0x1100088 }, { 0x1100100, 0x1100108 },
    { 0x1100180, 0x1100188 }, { 0x1100200, 0x1100280 },
    { 0x1110000, 0x1110008 }, { 0x1120000, 0x1120008 },
    { 0x1130000, 0x1130008 }, { 0x1140000, 0x1140008 },
    { 0x1150000, 0x1150008 }, { 0x1160000, 0x1160008 },
    { 0x1170000, 0x1170008 }, { 0x1180000, 0x1180008 },
    { 0x1190000, 0x1190008 }, { 0x1190080, 0x1190088 },
    { 0x2000010, 0x2000110 }, { 0x2000120, 0x2000160 },
    { 0x2000400, 0x2000450 }, { 0x2000500, 0x2000510 },
    { 0x2000600, 0x2000608 }, { 0x2000610, 0x2000618 },
    { 0x2000620, 0x2000628 }, { 0x2000630, 0x2000638 },
    { 0x2000640, 0x2000648 }, { 0x2000650, 0x2000658 },
    { 0x2000660, 0x2000668 }, { 0x2000670, 0x2000678 },
    { 0x2000680, 0x2000688 }, { 0x2002700, 0x2002708 },
    { 0x2002720, 0x2002728 }, { 0x2002740, 0x2002748 },
    { 0x2002760, 0x2002768 }, { 0x2002780, 0x2002788 },
    { 0x2002800, 0x2002808 },
};

/* Offsets inside each of the eight port blocks. */
static const NL4Range nl4_port[] = {
    { 0x0, 0x1870 }, { 0x1888, 0x18e8 }, { 0x2000, 0x2008 },
    { 0x2100, 0x2108 }, { 0x2200, 0x2220 }, { 0x2700, 0x2708 },
    { 0x7000, 0x7140 },
};

struct SGINL4RouterState {
    SysBusDevice parent_obj;

    SGINetCableState *cable[SGI_NL4_ROUTER_PORTS];
    CharFrontend chr;
    uint64_t regs[NL4_WORDS];
    /* Reply bytes from the L1, and the word the PROM is looking at. */
    uint8_t rx[NL4_RX_SIZE];
    uint32_t rx_len;
    uint64_t rx_word;
    bool rx_full;
    uint64_t generation;
    /* Not migrated: only keeps each log to one line. */
    bool tables_noted;
    bool no_l1_noted;
};

/* The word of a register in the dense array; false for an unnamed offset. */
static bool nl4_find(const NL4Range *ranges, unsigned count, hwaddr offset,
                     unsigned *word)
{
    unsigned base = 0;

    for (unsigned i = 0; i < count; i++) {
        if (offset >= ranges[i].start && offset < ranges[i].end) {
            *word = base + (offset - ranges[i].start) / 8;
            return true;
        }
        base += (ranges[i].end - ranges[i].start) / 8;
    }
    return false;
}

/* *table is set for a route table entry. */
static bool nl4_slot(hwaddr offset, unsigned *word, bool *table)
{
    hwaddr ports = (hwaddr)SGI_NL4_ROUTER_PORTS << NL4_PORT_SHIFT;

    if (offset >= NL4_PORT_BASE && offset < NL4_PORT_BASE + ports) {
        hwaddr inner = offset & ((1ULL << NL4_PORT_SHIFT) - 1);
        unsigned port = (offset - NL4_PORT_BASE) >> NL4_PORT_SHIFT;
        unsigned index;

        if (!nl4_find(nl4_port, ARRAY_SIZE(nl4_port), inner, &index)) {
            return false;
        }
        *word = NL4_GLOBAL_WORDS + port * NL4_PORT_WORDS + index;
        *table = inner < NL4_PORT_TABLES_END;
        return true;
    }
    *table = offset >= NL4_BLOCK_TABLES && offset < NL4_BLOCK_TABLES_END;
    return nl4_find(nl4_global, ARRAY_SIZE(nl4_global), offset, word);
}

static bool nl4_neighbor(SGINL4RouterState *s, unsigned port, Object **peer,
                         unsigned *peer_index)
{
    return port >= 1 && port <= SGI_NL4_ROUTER_PORTS && s->cable[port - 1] &&
           sgi_net_cable_neighbor(s->cable[port - 1], OBJECT(s), port, peer,
                                  peer_index);
}

/* Register 0: part, revision, the port this request came in on, the pins. */
static uint64_t nl4_status(SGINL4RouterState *s, unsigned arrival)
{
    /* Bit 0 is fixed; the error bits 56:48 and bit 57 read 0 on hardware. */
    uint64_t value = 1 | NL4_MANUFACTURER << 1 | (uint64_t)NL4_PART << 12 |
                     (uint64_t)NL4_REVISION << 28 | (uint64_t)arrival << 40 |
                     (uint64_t)NL4_PINS << 44;

    for (unsigned p = 1; p <= SGI_NL4_ROUTER_PORTS; p++) {
        Object *peer;
        unsigned peer_index;

        if (nl4_neighbor(s, p, &peer, &peer_index)) {
            value |= 1ULL << (31 + p);
        }
    }
    return value;
}

static bool nl4_refuse(const SGINetPacket *packet)
{
    qemu_log_mask(LOG_UNIMP, "sgi-nl4-router: unsupported %s of 0x%"
                  HWADDR_PRIx "\n",
                  packet->op == SGI_NET_PACKET_WRITE ? "write" : "read",
                  packet->addr);
    return false;
}

/* Present the next eight reply bytes, padded with the frame flag. */
static void nl4_rx_refill(SGINL4RouterState *s)
{
    unsigned n = MIN(8, s->rx_len);

    if (s->rx_full || !n) {
        return;
    }
    s->rx_word = 0x7e7e7e7e7e7e7e7eULL;
    for (unsigned i = 0; i < n; i++) {
        s->rx_word &= ~(0xffULL << 8 * i);
        s->rx_word |= (uint64_t)s->rx[i] << 8 * i;
    }
    s->rx_len -= n;
    memmove(s->rx, s->rx + n, s->rx_len);
    s->rx_full = true;
}

static int nl4_can_read(void *opaque)
{
    SGINL4RouterState *s = opaque;

    return sizeof(s->rx) - s->rx_len;
}

static void nl4_receive_bytes(void *opaque, const uint8_t *buf, int size)
{
    SGINL4RouterState *s = opaque;

    memcpy(s->rx + s->rx_len, buf, size);
    s->rx_len += size;
    nl4_rx_refill(s);
}

/* The PROM sends a frame as 64-bit words, first byte in bits 7:0. */
static void nl4_mailbox_send(SGINL4RouterState *s, uint64_t word)
{
    uint8_t bytes[8];

    if (!qemu_chr_fe_backend_connected(&s->chr)) {
        if (!s->no_l1_noted) {
            s->no_l1_noted = true;
            qemu_log_mask(LOG_UNIMP, "sgi-nl4-router: mailbox word dropped, "
                          "no L1 is attached\n");
        }
        return;
    }
    stq_le_p(bytes, word);
    qemu_chr_fe_write_all(&s->chr, bytes, sizeof(bytes));
}

/* Answer a terminal request; false is a refusal. */
static bool nl4_mailbox(SGINL4RouterState *s, SGINetPacket *packet)
{
    bool write = packet->op == SGI_NET_PACKET_WRITE;

    switch (packet->addr) {
    case NL4_MBOX_TX_STATUS:
        /* Bit 0 is busy; a word goes out at once, so it reads idle. */
        packet->value = 0;
        return !write;
    case NL4_MBOX_TX_DATA:
        if (write) {
            nl4_mailbox_send(s, packet->data);
        }
        return write;
    case NL4_MBOX_RX_STATUS:
        if (!write) {
            packet->value = s->rx_full;
            return true;
        }
        /* The PROM writes 0 to take a word; nothing else is known. */
        if (packet->data) {
            return false;
        }
        s->rx_full = false;
        nl4_rx_refill(s);
        if (qemu_chr_fe_backend_connected(&s->chr)) {
            qemu_chr_fe_accept_input(&s->chr);
        }
        return true;
    default:
        if (write) {
            return false;
        }
        if (!s->rx_full) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-nl4-router: reply word read "
                          "with none waiting\n");
        }
        packet->value = s->rx_full ? s->rx_word : 0;
        return true;
    }
}

static bool nl4_access(SGINL4RouterState *s, unsigned arrival,
                       SGINetPacket *packet)
{
    hwaddr a = packet->addr;
    bool write = packet->op == SGI_NET_PACKET_WRITE;
    uint64_t mask = UINT64_MAX;
    unsigned word = 0;
    unsigned in_port = a & ((1ULL << NL4_PORT_SHIFT) - 1);
    bool table, clear;

    if (!write && packet->op != SGI_NET_PACKET_READ) {
        return nl4_refuse(packet);
    }
    if (a == NL4_CHIP_WORD) {
        a = NL4_REG_STATUS;
    }
    if ((a & 7) || a >= NL4_SPACE) {
        return nl4_refuse(packet);
    }
    if (a == NL4_REG_STATUS) {
        packet->value = nl4_status(s, arrival);
        return !write || nl4_refuse(packet);
    }
    if (a >= NL4_MBOX_TX_STATUS && a <= NL4_MBOX_RX_DATA) {
        return nl4_mailbox(s, packet) || nl4_refuse(packet);
    }
    if (a == NL4_LOCK_ALIAS && !write) {
        /* A read takes the lock (inferred); it is a 1-bit register. */
        nl4_slot(NL4_LOCK, &word, &table);
        packet->value = s->regs[word];
        s->regs[word] |= 1;
        return true;
    }
    /* The clears read their summary; a one written to them clears its bit. */
    clear = a == NL4_LB_ERROR_CLEAR ||
            (a >= NL4_PORT_BASE && in_port == NL4_PORT_ERROR_CLEAR);
    if (clear) {
        a -= NL4_LB_ERROR_CLEAR - NL4_LB_ERROR_SUMMARY;
        in_port -= NL4_PORT_ERROR_CLEAR - NL4_PORT_ERROR_SUMMARY;
    }
    /* The other aliases have no known access. */
    if ((a >= NL4_SCRATCH && a < NL4_SCRATCH_END && (a & 8)) ||
        !nl4_slot(a, &word, &table)) {
        return nl4_refuse(packet);
    }
    if (!write) {
        packet->value = s->regs[word];
        if (a >= NL4_PORT_BASE) {
            Object *peer;
            unsigned peer_index;
            unsigned port = ((a - NL4_PORT_BASE) >> NL4_PORT_SHIFT) + 1;
            bool up = nl4_neighbor(s, port, &peer, &peer_index);

            if (in_port == NL4_PORT_LLP_STATE) {
                packet->value = up ? NL4_LLP_STATE_UP : NL4_LLP_STATE_DOWN;
            } else if (!up && (in_port == NL4_PORT_ERROR_SUMMARY ||
                               in_port == NL4_PORT_FIRST_ERROR)) {
                packet->value |= NL4_PORT_POWER_NOT_OK;
            }
        }
        return true;
    }
    if (clear) {
        s->regs[word] &= ~packet->data;
        return true;
    }
    if (a >= NL4_SCRATCH && a < NL4_SCRATCH_END) {
        /* Scratch 0 to 2 are 64 bits, 3 and 4 one bit, 5 to 9 eight. */
        unsigned n = (a - NL4_SCRATCH) >> 4;

        mask = n < 3 ? UINT64_MAX : n < 5 ? 1 : 0xff;
    }
    s->regs[word] = packet->data & mask;
    if (table && !s->tables_noted) {
        s->tables_noted = true;
        qemu_log_mask(LOG_UNIMP, "sgi-nl4-router: route table entries are "
                      "stored but not used for routing\n");
    }
    return true;
}

static SGINetPacketResult nl4_net_receive(Object *port, unsigned index,
                                          SGINetPacket *packet, Error **errp)
{
    SGINL4RouterState *s = SGI_NL4_ROUTER(port);
    unsigned exit = packet->vector & 0xf;

    if (index < 1 || index > SGI_NL4_ROUTER_PORTS) {
        return SGI_NET_PACKET_NONE;
    }
    if (packet->vector) {
        /* The nibble is the absolute port the request leaves by. */
        if (exit < 1 || exit > SGI_NL4_ROUTER_PORTS) {
            qemu_log_mask(LOG_UNIMP, "sgi-nl4-router: unsupported route "
                          "nibble %u\n", exit);
            return SGI_NET_PACKET_NONE;
        }
        return sgi_net_port_forward(port, index, exit, packet, errp);
    }
    return nl4_access(s, index, packet) ? SGI_NET_PACKET_OK :
                                          SGI_NET_PACKET_ERROR;
}

static const char *nl4_net_describe(Object *port, unsigned index)
{
    return "a NUMAlink 4 router port";
}

static bool nl4_net_forwards(Object *port, unsigned index)
{
    return true;
}

static bool nl4_net_neighbor(Object *port, unsigned index, Object **peer_port,
                             unsigned *peer_index)
{
    return nl4_neighbor(SGI_NL4_ROUTER(port), index, peer_port, peer_index);
}

/* Nothing is cached here; pass the flood on, once, to the wired peers. */
static void nl4_net_peer_changed(Object *port, unsigned index)
{
    SGINL4RouterState *s = SGI_NL4_ROUTER(port);

    if (s->generation == sgi_net_port_flood_current()) {
        return;
    }
    s->generation = sgi_net_port_flood_current();
    for (unsigned p = 1; p <= SGI_NL4_ROUTER_PORTS; p++) {
        Object *peer;
        unsigned peer_index;

        if (s->cable[p - 1] &&
            sgi_net_cable_other_end(s->cable[p - 1], port, p, &peer,
                                    &peer_index)) {
            sgi_net_port_peer_changed(peer, peer_index);
        }
    }
}

static void nl4_reset_hold(Object *obj, ResetType type)
{
    SGINL4RouterState *s = SGI_NL4_ROUTER(obj);

    memset(s->regs, 0, sizeof(s->regs));
    s->rx_len = 0;
    s->rx_word = 0;
    s->rx_full = false;
}

static void nl4_realize(DeviceState *dev, Error **errp)
{
    SGINL4RouterState *s = SGI_NL4_ROUTER(dev);

    qemu_chr_fe_set_handlers(&s->chr, nl4_can_read, nl4_receive_bytes, NULL,
                             NULL, s, NULL, true);
}

static int nl4_post_load(void *opaque, int version_id)
{
    SGINL4RouterState *s = opaque;

    return s->rx_len > sizeof(s->rx) ? -EINVAL : 0;
}

static const VMStateDescription vmstate_nl4 = {
    .name = TYPE_SGI_NL4_ROUTER,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = nl4_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64_ARRAY(regs, SGINL4RouterState, NL4_WORDS),
        VMSTATE_UINT8_ARRAY(rx, SGINL4RouterState, NL4_RX_SIZE),
        VMSTATE_UINT32(rx_len, SGINL4RouterState),
        VMSTATE_UINT64(rx_word, SGINL4RouterState),
        VMSTATE_BOOL(rx_full, SGINL4RouterState),
        VMSTATE_END_OF_LIST()
    },
};

#define NL4_CABLE(n) \
    DEFINE_PROP_LINK("port" #n "-cable", SGINL4RouterState, cable[n - 1], \
                     TYPE_SGI_NET_CABLE, SGINetCableState *)

static const Property nl4_properties[] = {
    DEFINE_PROP_CHR("chardev", SGINL4RouterState, chr),
    NL4_CABLE(1), NL4_CABLE(2), NL4_CABLE(3), NL4_CABLE(4),
    NL4_CABLE(5), NL4_CABLE(6), NL4_CABLE(7), NL4_CABLE(8),
};

static unsigned nl4_words(const NL4Range *ranges, unsigned count)
{
    unsigned words = 0;

    for (unsigned i = 0; i < count; i++) {
        words += (ranges[i].end - ranges[i].start) / 8;
    }
    return words;
}

static void nl4_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    SGINetPortClass *npc = SGI_NET_PORT_CLASS(oc);

    g_assert(nl4_words(nl4_global, ARRAY_SIZE(nl4_global)) ==
             NL4_GLOBAL_WORDS);
    g_assert(nl4_words(nl4_port, ARRAY_SIZE(nl4_port)) == NL4_PORT_WORDS);
    dc->desc = "SGI NUMAlink 4 router";
    dc->realize = nl4_realize;
    dc->vmsd = &vmstate_nl4;
    device_class_set_props(dc, nl4_properties);
    rc->phases.hold = nl4_reset_hold;
    npc->describe = nl4_net_describe;
    npc->forwards = nl4_net_forwards;
    npc->neighbor = nl4_net_neighbor;
    npc->peer_changed = nl4_net_peer_changed;
    npc->receive = nl4_net_receive;
}

static const TypeInfo nl4_type = {
    .name = TYPE_SGI_NL4_ROUTER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGINL4RouterState),
    .class_init = nl4_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_NET_PORT },
        { }
    },
};

static void nl4_register_types(void)
{
    type_register_static(&nl4_type);
}

type_init(nl4_register_types)
