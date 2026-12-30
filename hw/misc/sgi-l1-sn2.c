/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * An SN2 brick's L1 controller on its nodes' 16550 links; see
 * docs/system/mips/sgi/hardware/sn2-l1.rst.
 */
#include "qemu/osdep.h"
#include "hw/misc/sgi-l1-frame.h"
#include "hw/misc/sgi-l1-sn2.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "chardev/char.h"
#include "chardev/char-fe.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "system/rtc.h"
#include "system/runstate.h"
#include "trace.h"

/* The class byte and up to 127 text bytes, then two check bytes. */
#define L1_SN2_FRAME_CAPACITY (128 + 2)
/* Encoded replies waiting for the node UART's receive FIFO. */
#define L1_SN2_TX_SIZE 1024
#define L1_SN2_COMMAND_SIZE 128
/* A C-brick opens two links, one per node; a CR-brick four. */
#define L1_SN2_MAX_LINKS 4
/* The CR-brick's routers answer on the channels after the nodes. */
#define L1_SN2_ROUTER_BASE L1_SN2_MAX_LINKS
#define L1_SN2_MAX_ROUTERS 2
#define L1_SN2_CHANNELS (L1_SN2_ROUTER_BASE + L1_SN2_MAX_ROUTERS)

#define TYPE_SGI_L1_SN2_LINK "chardev-sgi-l1-sn2"
OBJECT_DECLARE_SIMPLE_TYPE(SGIL1SN2Link, SGI_L1_SN2_LINK)

/* One channel: a node's link or a router's mailbox; its index is the slab. */
typedef struct SGIL1SN2Slab {
    Chardev *link;
    uint32_t cpus;
    bool dimms;
    SGIL1FrameState frame;
    /* The console index the last output used; typed input goes back to it. */
    uint8_t port_field;
    uint32_t tx_len;
    uint8_t tx[L1_SN2_TX_SIZE];
} SGIL1SN2Slab;

struct SGIL1SN2State {
    DeviceState parent_obj;
    CharFrontend chr;
    uint32_t links;
    uint32_t router_links;
    uint32_t brick_type;
    uint32_t io_brick_type;
    uint32_t board_type;
    uint32_t slot;
    uint32_t rack;
    uint32_t bay;
    uint32_t partition;
    SGIL1SN2Slab slab[L1_SN2_CHANNELS];
    /* The link typed input goes to: one target for the whole console. */
    uint8_t target;
    bool escaped;
    uint8_t command[L1_SN2_COMMAND_SIZE];
    uint32_t command_len;
    /* Console text the chardev has not taken yet, and its write watch. */
    GByteArray *out;
    guint out_watch;
    uint64_t out_dropped;
};

struct SGIL1SN2Link {
    Chardev parent_obj;
    SGIL1SN2State *controller;
    unsigned index;
};

/* A guest reset or power-off request: the main loop acts on it. */
static void l1_sn2_request_action(bool shutdown)
{
    if (shutdown) {
        qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
    } else {
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

/* Console text waits here, not in the vCPU thread, for a slow reader. */
#define L1_SN2_OUT_LIMIT (256 * KiB)

static void l1_sn2_out_drop(SGIL1SN2State *s, uint64_t n)
{
    if (!s->out_dropped) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-l1-sn2: console reader is not "
                      "draining output; dropping new console text\n");
    }
    s->out_dropped += n;
}

static gboolean l1_sn2_out_ready(void *do_not_use, GIOCondition cond,
                                 void *opaque)
{
    SGIL1SN2State *s = opaque;
    int n = 0;

    if (!(cond & G_IO_HUP) && s->out->len) {
        n = qemu_chr_fe_write(&s->chr, s->out->data, s->out->len);
        if (n < 0 && errno == EAGAIN) {
            return G_SOURCE_CONTINUE;
        }
    }
    if (n > 0) {
        g_byte_array_remove_range(s->out, 0, n);
    }
    if (n < 0 || (cond & G_IO_HUP)) {
        l1_sn2_out_drop(s, s->out->len);
        g_byte_array_set_size(s->out, 0);
    }
    if (s->out->len) {
        return G_SOURCE_CONTINUE;
    }
    s->out_dropped = 0;
    s->out_watch = 0;
    return G_SOURCE_REMOVE;
}

/*
 * Runs in the vCPU thread under the BQL, so never wait for the reader: queue,
 * then drop past the limit. Dropping is assumed, not read from an L1.
 */
static void l1_sn2_console_out(SGIL1SN2State *s, const uint8_t *buf, int len)
{
    int n = 0;

    if (!s->out->len) {
        n = qemu_chr_fe_write(&s->chr, buf, len);
        if (n < 0) {
            n = errno == EAGAIN ? 0 : len;
        }
        if (n == len) {
            s->out_dropped = 0;
        }
    }
    if (n < len) {
        uint64_t room = L1_SN2_OUT_LIMIT - s->out->len;
        uint64_t rest = len - n;

        if (rest > room) {
            l1_sn2_out_drop(s, rest - room);
            rest = room;
        }
        g_byte_array_append(s->out, buf + n, rest);
        if (!s->out_watch && s->out->len) {
            s->out_watch = qemu_chr_fe_add_watch(&s->chr,
                                                 G_IO_OUT | G_IO_HUP,
                                                 l1_sn2_out_ready, s);
            if (!s->out_watch) {
                l1_sn2_out_drop(s, s->out->len);
                g_byte_array_set_size(s->out, 0);
            }
        }
    }
}

/* The node's 16550 takes only what its receive FIFO has room for. */
static void l1_sn2_pump(SGIL1SN2State *s, unsigned link)
{
    SGIL1SN2Slab *l = &s->slab[link];

    while (l->tx_len) {
        int room = qemu_chr_be_can_write(l->link);
        unsigned n = MIN(room > 0 ? room : 0, l->tx_len);

        if (!n) {
            return;
        }
        qemu_chr_be_write(l->link, l->tx, n);
        l->tx_len -= n;
        memmove(l->tx, l->tx + n, l->tx_len);
    }
    if (qemu_chr_fe_backend_connected(&s->chr)) {
        qemu_chr_fe_accept_input(&s->chr);
    }
}

static void l1_sn2_emit(SGIL1SN2State *s, unsigned link,
                        const uint8_t *payload, unsigned length)
{
    SGIL1SN2Slab *l = &s->slab[link];
    uint8_t encoded[2 * (128 + 2) + 2];
    unsigned n;

    /* The firmware's frame is 128 payload bytes including the header. */
    assert(length <= 128);
    /* The SN2 link escapes neither CR nor XON/XOFF. */
    n = sgi_l1_frame_encode(encoded, payload, length, false);
    if (n > sizeof(l->tx) - l->tx_len) {
        qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: node link reply queue full, "
                      "reply dropped\n");
        return;
    }
    memcpy(l->tx + l->tx_len, encoded, n);
    l->tx_len += n;
    l1_sn2_pump(s, link);
}

static void l1_sn2_reply(SGIL1SN2State *s, unsigned link, uint8_t channel,
                         int32_t code, unsigned count, const uint8_t *fields,
                         unsigned length)
{
    uint8_t payload[128];

    assert(length <= sizeof(payload) - 6);
    payload[0] = 0x20 | channel;
    stl_be_p(payload + 1, code);
    payload[5] = count;
    if (length) {
        memcpy(payload + 6, fields, length);
    }
    l1_sn2_emit(s, link, payload, length + 6);
}

/*
 * Console input: one frame per character, header = the console index the
 * last output used, no class bits (inferred from the PROM's receiver).
 */
static int l1_sn2_console_can_read(void *opaque)
{
    SGIL1SN2State *s = opaque;

    return (sizeof(s->slab[0].tx) - s->slab[s->target].tx_len) / 16;
}

/* The operator's L1 mode: Ctrl-T enters it; only "pwr d" is modelled. */
static void l1_sn2_operator_byte(SGIL1SN2State *s, uint8_t byte)
{
    if (byte == '\r' || byte == '\n') {
        s->command[s->command_len] = 0;
        s->escaped = false;
        s->command_len = 0;
        if (!strcmp((char *)s->command, "pwr d")) {
            l1_sn2_request_action(true);
            return;
        }
        qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: operator command \"%s\" is not "
                      "modelled\n", (char *)s->command);
    } else if (byte == SGI_L1_SN2_CONSOLE_KEY) {
        s->escaped = false;
        s->command_len = 0;
    } else if (byte == 8 || byte == 0x7f) {
        if (s->command_len) {
            s->command_len--;
        }
    } else if (s->command_len < sizeof(s->command) - 1) {
        s->command[s->command_len++] = byte;
    }
}

static void l1_sn2_console_read(void *opaque, const uint8_t *buf, int size)
{
    SGIL1SN2State *s = opaque;

    warn_report_once("sgi-l1-sn2: console input frames are inferred");
    for (int i = 0; i < size; i++) {
        uint8_t payload[2] = { s->slab[s->target].port_field & 0x1f, buf[i] };

        if (s->escaped) {
            l1_sn2_operator_byte(s, buf[i]);
            continue;
        }
        if (buf[i] == 0x14) {
            s->escaped = true;
            s->command_len = 0;
            continue;
        }
        l1_sn2_emit(s, s->target, payload, sizeof(payload));
    }
}

/* Micron MT9VDDT6472A 512 MB SPD: datasheet Table 21, bytes 0 to 71. */
#define L1_SN2_SPD_SIZE 256
static const uint8_t l1_sn2_spd[L1_SN2_SPD_SIZE] = {
    0x80, 0x08, 0x07, 0x0d, 0x0b, 0x01, 0x48, 0x00,
    0x04, 0x50, 0x70, 0x02, 0x82, 0x08, 0x08, 0x01,
    0x0e, 0x04, 0x1c, 0x01, 0x02, 0x20, 0xc0, 0x60,
    0x70, 0x75, 0x75, 0x3c, 0x28, 0x3c, 0x28, 0x80,
    0x60, 0x60, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x37, 0x46, 0x30, 0x28, 0x50, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0xd3,
    0x2c, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

/* The 4700's DDR2-style record; bytes 9, 29, 31, 40 match the DDR1 table. */
static const uint8_t l1_sn2_spd_ddr2[L1_SN2_SPD_SIZE] = {
    0x80, 0x08, 0x08, 0x0d, 0x0b, 0x60, 0x48, 0x00,
    0x04, 0x50, 0x70, 0x02, 0x82, 0x08, 0x08, 0x01,
    0x0e, 0x04, 0x18, 0x01, 0x02, 0x20, 0xc0, 0x50,
    0x70, 0x00, 0x75, 0x3c, 0x28, 0x3c, 0x28, 0x80,
    0x60, 0x60, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x37, 0x69, 0x30, 0x28, 0x50, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0xcd,
    0x2c, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

/*
 * The SHub 2 PROM adds up the nodes' weights and halts a system above the
 * limit (its export compliance check). The unit on hardware is unknown; here
 * it is 0.00001 weighted teraflops of Adjusted Peak Performance: 0.3 times 6.4
 * Gflops for a 1.6 GHz Madison, against the 0.75 of the PROM's time.
 */
#define L1_SN2_WEIGHT_PER_CPU 192
#define L1_SN2_WEIGHT_LIMIT   75000

/* Argument-free requests: a blank L1's answers (sn2-l1.rst, "Replies"). */
static const struct {
    uint16_t command;
    int32_t status;
    uint8_t count;
    uint32_t value[4];
} l1_sn2_plain[] = {
    { 0x0001, 0, 1, { 0 } },
    /* The module word and partition follow the rack, bay and partition. */
    { 0x0003, 0, 2, { 0, 'O' } },
    /* Firmware version: 1.62.1, a real L1's (the SHub 2 PROM wants 1.50.5). */
    { 0x0005, 0, 3, { 1, 62, 1 } },
    { 0x0008, -104, 0, { 0 } },
    { 0x0009, 0, 1, { 0 } },
    { 0x000e, 0, 1, { 0 } },
    { 0x0012, 0, 1, { 0 } },
    { 0x0013, 0, 2, { 0, 'O' } },
    { 0x0015, 0, 1, { 0 } },
    /* The node's performance weight, then the system's limit and a flag. */
    { 0x0016, 0, 1, { 0 } },
    { 0x0017, 0, 2, { L1_SN2_WEIGHT_LIMIT, 0 } },
};

/*
 * The board (selector 2) and chassis (selector 1) information areas of an IPMI
 * FRU, each from its own first byte: the PROM takes byte 1 as the area's
 * length in 8 bytes and sums that much to zero, and repeats a read it rejects.
 * Every text field is empty, the contents being unknown. The board's custom
 * fields are the ones the PROM reads: a revision, one byte, and one more text.
 */
static const uint8_t l1_sn2_board_area[24] = {
    0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0xc0, 0xc0,
    0xc0, 0xc0, 0xc0, 0xc0, 0xc1, 0x00, 0xc0, 0xc1,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3a,
};

static const uint8_t l1_sn2_chassis_area[8] = {
    0x01, 0x01, 0x00, 0xc0, 0xc0, 0xc1, 0x00, 0xbd,
};

/* Answer a read of up to 64 bytes: the bytes left, then the raw window. */
static bool l1_sn2_window(SGIL1SN2State *s, unsigned link, uint8_t channel,
                          const uint8_t *data, unsigned size, uint32_t offset,
                          uint32_t length)
{
    uint8_t fields[70];
    unsigned n, left;

    if (offset >= size) {
        l1_sn2_reply(s, link, channel, -105, 0, NULL, 0);
        return true;
    }
    n = (uint64_t)offset + length > size ? size - offset : length;
    left = size - offset - n;
    if (n > 64) {
        return false;
    }
    fields[0] = 0;
    stl_be_p(fields + 1, left);
    if (n) {
        fields[5] = 0x80 | n;
        memcpy(fields + 6, data + offset, n);
    }
    l1_sn2_reply(s, link, channel, 0, n ? 2 : 1, fields, n ? 6 + n : 5);
    return true;
}

/* EEPROM read: id, selector, offset, length. False if contents unknown. */
static bool l1_sn2_eeprom(SGIL1SN2State *s, unsigned link, uint8_t channel,
                          const uint8_t *args, unsigned args_len,
                          unsigned count)
{
    uint32_t v[4];

    if (count < 4) {
        l1_sn2_reply(s, link, channel, -100, 0, NULL, 0);
        return true;
    }
    if (count != 4 || args_len != 20) {
        return false;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (args[i * 5]) {
            return false;
        }
        v[i] = ldl_be_p(args + i * 5 + 1);
    }
    if (v[0] == 1 && v[1] == 2) {
        warn_report_once("sgi-l1-sn2: the board information area is empty "
                         "(approximation)");
        return l1_sn2_window(s, link, channel, l1_sn2_board_area,
                             sizeof(l1_sn2_board_area), v[2], v[3]);
    }
    if (v[0] == 1 && v[1] == 1) {
        warn_report_once("sgi-l1-sn2: the chassis area is empty "
                         "(approximation)");
        return l1_sn2_window(s, link, channel, l1_sn2_chassis_area,
                             sizeof(l1_sn2_chassis_area), v[2], v[3]);
    }
    if (v[0] == 98 && v[1] == 2) {
        /* No riser fitted (the strap, *inferred*): the record is absent. */
        warn_report_once("sgi-l1-sn2: no riser record (approximation)");
        l1_sn2_reply(s, link, channel, -104, 0, NULL, 0);
        return true;
    }
    if (v[0] < 8 || v[0] > 23) {
        return false;
    }
    if (!s->slab[link].dimms) {
        l1_sn2_reply(s, link, channel, -104, 0, NULL, 0);
        return true;
    }
    /* Bank 0 holds the only DIMMs; every other slot reads as empty. */
    if (v[0] != 8 && v[0] != 16 && v[0] != 9 && v[0] != 17) {
        l1_sn2_reply(s, link, channel, -104, 0, NULL, 0);
        return true;
    }
    if (v[1] != 4) {
        l1_sn2_reply(s, link, channel, v[1] > 4 ? -105 : -104, 0, NULL, 0);
        return true;
    }
    warn_report_once("sgi-l1-sn2: the DIMM records are a chosen %spart "
                     "(approximation)",
                     s->brick_type == 'c' ? "DDR2-style " : "");
    return l1_sn2_window(s, link, channel,
                         s->brick_type == 'c' ? l1_sn2_spd_ddr2 : l1_sn2_spd,
                         L1_SN2_SPD_SIZE, v[2], v[3]);
}

/* True when some link of the L1 has a processor behind it. */
static bool l1_sn2_has_cpus(SGIL1SN2State *s)
{
    for (unsigned i = 0; i < s->links; i++) {
        if (s->slab[i].cpus) {
            return true;
        }
    }
    return false;
}

/* Answer the SN2 node's task-6 requests the PROM sends. */
static bool l1_sn2_request(SGIL1SN2State *s, unsigned link, uint8_t channel,
                           uint32_t address, uint16_t command,
                           const uint8_t *args, unsigned args_len,
                           unsigned count)
{
    unsigned controller = address >> 28;
    /* Controller type 4 is the node's attached I/O brick, not this L1. */
    uint32_t type = controller == 4 && s->io_brick_type ? s->io_brick_type
                                                        : s->brick_type;

    if ((address & 0x1f) == 6 && controller != 0 && controller != 4) {
        qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: link %u controller type %u "
                      "answered as type 0\n", link, controller);
    }
    if (command == 0x0008 && !count && s->brick_type == 'c') {
        /* The SHub 2 PROM wants a string: this one is a model choice. */
        static const char serial[] = "N0004700";
        uint8_t text[1 + sizeof(serial)] = { 1 };

        memcpy(text + 1, serial, sizeof(serial));
        l1_sn2_reply(s, link, channel, 0, 1, text, sizeof(text));
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(l1_sn2_plain); i++) {
        uint8_t fields[20];
        uint32_t value[4];

        if (l1_sn2_plain[i].command != command || count) {
            continue;
        }
        warn_report_once("sgi-l1-sn2: node identity replies are "
                         "approximations");
        memcpy(value, l1_sn2_plain[i].value, sizeof(value));
        if (command == 0x0003) {
            value[0] = (s->rack << 6) | s->bay;
            value[1] = type;
        } else if (command == 0x0013) {
            /* A blade names its board; a brick repeats its type letter. */
            value[0] = s->slot;
            value[1] = s->board_type && controller != 4 ? s->board_type : type;
        } else if (command == 0x000e) {
            value[0] = link;
        } else if (command == 0x0009) {
            value[0] = s->partition;
        } else if (command == 0x0016) {
            value[0] = s->slab[link].cpus * L1_SN2_WEIGHT_PER_CPU;
        }
        for (unsigned j = 0; j < l1_sn2_plain[i].count; j++) {
            fields[j * 5] = 0;
            stl_be_p(fields + j * 5 + 1, value[j]);
        }
        l1_sn2_reply(s, link, channel, l1_sn2_plain[i].status,
                     l1_sn2_plain[i].count, fields,
                     l1_sn2_plain[i].count * 5);
        return true;
    }
    switch (command) {
    case 0x0010: {
        /* Nodes, processors, then presence and enable of every slab. */
        uint8_t fields[5 * (2 + 2 * L1_SN2_MAX_LINKS)];
        uint32_t value[2 + 2 * L1_SN2_MAX_LINKS] = { s->links };
        unsigned n = 2;

        if (count) {
            return false;
        }
        for (unsigned i = 0; i < s->links; i++) {
            /*
             * A brick has one processor per front-side bus, at slices 0 and
             * 2; a blade has one bus, with processors from slice 0.
             */
            uint32_t mask = s->board_type ? MAKE_64BIT_MASK(0, s->slab[i].cpus)
                          : s->slab[i].cpus > 1 ? 0x5 : s->slab[i].cpus ? 1 : 0;

            value[1] += s->slab[i].cpus;
            value[n++] = mask;
            value[n++] = mask;
        }
        for (unsigned i = 0; i < n; i++) {
            fields[i * 5] = 0;
            stl_be_p(fields + i * 5 + 1, value[i]);
        }
        l1_sn2_reply(s, link, channel, 0, n, fields, n * 5);
        return true;
    }
    case 0x0000:
        /* The PROM probes for an L2 with "version"; this 350 has none. */
        if (address == 0x1ffff003) {
            if (count != 1 || !args_len || args[0] != 1 ||
                !memchr(args + 1, 0, args_len - 1) ||
                strcmp((char *)args + 1, "version")) {
                return false;
            }
            l1_sn2_reply(s, link, channel, -1, 0, NULL, 0);
            return true;
        }
        /* Reboot: "* rst" (no L2) or "p <partition> rst", to task 3. */
        if (address != 0x0ffff003 || count != 1 || !args_len || args[0] != 1 ||
            !memchr(args + 1, 0, args_len - 1) ||
            (strcmp((char *)args + 1, "* rst") &&
             !(g_str_has_prefix((char *)args + 1, "p ") &&
               g_str_has_suffix((char *)args + 1, " rst")))) {
            return false;
        }
        l1_sn2_reply(s, link, channel, 0, 0, NULL, 0);
        l1_sn2_request_action(false);
        return true;
    case 0x200e: {
        /* Get the time: six integers, the standard RTC clock's UTC. */
        struct tm tm;
        uint8_t fields[30];
        int v[6];

        if (count) {
            l1_sn2_reply(s, link, channel, -100, 0, NULL, 0);
            return true;
        }
        qemu_get_timedate(&tm, 0);
        v[0] = tm.tm_year + 1900;
        v[1] = tm.tm_mon + 1;
        v[2] = tm.tm_mday;
        v[3] = tm.tm_hour;
        v[4] = tm.tm_min;
        v[5] = tm.tm_sec;
        for (unsigned i = 0; i < 6; i++) {
            fields[i * 5] = 0;
            stl_be_p(fields + i * 5 + 1, v[i]);
        }
        l1_sn2_reply(s, link, channel, 0, 6, fields, sizeof(fields));
        return true;
    }
    case 0x200d:
        /* Set the time: the 'O' L1's helper does nothing and returns 0. */
        l1_sn2_reply(s, link, channel, 0, 0, NULL, 0);
        return true;
    case 0x0006:
        return l1_sn2_eeprom(s, link, channel, args, args_len, count);
    case 0x100b:
        /*
         * A router's L1 has no processor on any link and stays silent; a
         * compute L1's processor-less link (a TIO's) is answered below.
         */
        if (!l1_sn2_has_cpus(s)) {
            qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: link %u request 0x100b not "
                          "answered, the L1 sends no reply\n", link);
            return true;
        }
        /*
         * ESTIMATE: the real L1 may send no reply (unknown for a TIO) and
         * the PROM then takes its die path and goes on.
         */
        if (count != 3) {
            l1_sn2_reply(s, link, channel, -100, 0, NULL, 0);
            return true;
        }
        qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: request 0x100b answered by "
                      "approximation, the L1 sends no reply\n");
        trace_sgi_l1_sn2_estimate(command);
        l1_sn2_reply(s, link, channel, 0, 0, NULL, 0);
        return true;
    case 0x1005:
        /* Display text: the L1 acks it and shows it. */
        if (count < 1) {
            l1_sn2_reply(s, link, channel, -100, 0, NULL, 0);
            return true;
        }
        if (args[0] != 1) {
            l1_sn2_reply(s, link, channel, -102, 0, NULL, 0);
            return true;
        }
        trace_sgi_l1_sn2_display((const char *)args + 1);
        l1_sn2_reply(s, link, channel, 0, 0, NULL, 0);
        return true;
    case 0x1007:
        /* The event subchannel the kernel opened: acked, no events follow. */
        l1_sn2_reply(s, link, channel, count == 1 ? 0 : -100, 0, NULL, 0);
        return true;
    default:
        return false;
    }
}

/* The controller tasks the PROM talks to: 6, and 3 with request code 0. */
static bool l1_sn2_routed(uint32_t address, uint16_t command)
{
    return (address & 0x1f) == 6 ||
           ((address & 0x1f) == 3 && !command) ||
           (address == 0x1ffff003 && !command);
}

/* A console frame retargets input: the lowest slab at index 4, else sender. */
static void l1_sn2_retarget(SGIL1SN2State *s, unsigned sender)
{
    s->target = sender;
    for (unsigned i = 0; i < s->links; i++) {
        if ((s->slab[i].port_field & 0x1f) == 4) {
            s->target = i;
            break;
        }
    }
}

static void l1_sn2_request_frame(SGIL1SN2State *s, unsigned link,
                                 const uint8_t *p, unsigned length)
{
    SGIL1SN2Slab *l = &s->slab[link];
    uint8_t channel = p[0] & 0x1f;
    uint32_t address;
    uint16_t command;

    if ((p[0] >> 5) == 2 && qemu_chr_fe_backend_connected(&s->chr)) {
        /* Console text from the PROM: the bytes after the class byte. */
        l->port_field = (l->port_field & 0x60) | channel;
        l1_sn2_retarget(s, link);
        /* Several nodes share the console only in console mode. */
        if (s->links == 1 || !s->escaped) {
            l1_sn2_console_out(s, p + 1, length - 1);
        }
        return;
    }
    if (p[0] >> 5) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-l1-sn2: unsupported class=%u index=%u length=%u\n",
                      p[0] >> 5, channel, length);
        return;
    }
    if (length < 7) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-l1-sn2: short request\n");
        return;
    }
    if (length == 7) {
        /* The PROM sends no argument count for a request with none. */
        uint8_t padded[8];

        memcpy(padded, p, 7);
        padded[7] = 0;
        l1_sn2_request_frame(s, link, padded, 8);
        return;
    }
    address = ldl_be_p(p + 1);
    command = lduw_be_p(p + 5);
    if (trace_event_get_state_backends(TRACE_SGI_L1_REQUEST)) {
        g_autofree char *hex = g_malloc(length * 2 + 1);

        qemu_hexdump_to_buffer(hex, length * 2 + 1, p + 8, length - 8);
        trace_sgi_l1_request("sn2", s->rack, s->bay, link, address, command,
                             p[7], hex);
    }
    if (command >= 0x3001 && command <= 0x3003) {
        qemu_log_mask(LOG_UNIMP, "sgi-l1-sn2: unsupported chunk code=0x%04x\n",
                      command);
    } else if (!sgi_l1_arguments_valid(p + 8, length - 8, p[7])) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-l1-sn2: malformed arguments code=0x%04x\n", command);
    } else if (!l1_sn2_routed(address, command) ||
               !l1_sn2_request(s, link, channel, address, command, p + 8,
                               length - 8, p[7])) {
        g_autofree char *hex = g_malloc(length * 2 + 1);

        qemu_hexdump_to_buffer(hex, length * 2 + 1, p + 8, length - 8);
        qemu_log_mask(LOG_UNIMP,
                      "sgi-l1-sn2: unsupported request link=%u index=%u "
                      "address=0x%08x code=0x%04x args=%u bytes=%s\n",
                      link, channel, address, command, p[7], hex);
    }
}

/* A frame closed on a good check: serve it, then reopen for the next. */
static void l1_sn2_parse(SGIL1SN2State *s, unsigned link, uint8_t byte)
{
    SGIL1FrameState *frame = &s->slab[link].frame;
    bool ends_data = byte == 0x7e && frame->in_frame &&
                     (frame->length || frame->escape || frame->overflow);

    if (sgi_l1_frame_parse(frame, L1_SN2_FRAME_CAPACITY, byte)) {
        l1_sn2_request_frame(s, link, frame->data, frame->length - 2);
        sgi_l1_frame_restart(frame);
    } else if (ends_data) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-l1-sn2: invalid frame\n");
    }
}

static int l1_sn2_link_write(Chardev *chr, const uint8_t *buf, int len)
{
    SGIL1SN2Link *lk = SGI_L1_SN2_LINK(chr);
    SGIL1SN2State *s = lk->controller;

    /* The platform's 16550 calls this synchronously under the BQL. */
    if (s && DEVICE(s)->realized && !resettable_is_in_reset(OBJECT(s))) {
        for (int i = 0; i < len; i++) {
            l1_sn2_parse(s, lk->index, buf[i]);
        }
    }
    return len;
}

static void l1_sn2_link_accept_input(Chardev *chr)
{
    SGIL1SN2Link *lk = SGI_L1_SN2_LINK(chr);

    if (lk->controller) {
        l1_sn2_pump(lk->controller, lk->index);
    }
}

static void l1_sn2_link_class_init(ObjectClass *klass, const void *data)
{
    CHARDEV_CLASS(klass)->chr_write = l1_sn2_link_write;
    CHARDEV_CLASS(klass)->chr_accept_input = l1_sn2_link_accept_input;
}

static void l1_sn2_reset_enter(Object *obj, ResetType type)
{
    SGIL1SN2State *s = SGI_L1_SN2(obj);

    for (unsigned i = 0; i < L1_SN2_CHANNELS; i++) {
        memset(&s->slab[i].frame, 0, sizeof(s->slab[i].frame));
        s->slab[i].tx_len = 0;
        s->slab[i].port_field = 0;
    }
    s->target = 0;
    s->escaped = sgi_l1_sn2_starts_at_prompt(s->links);
    s->command_len = 0;
}

static bool l1_sn2_slab_valid(const SGIL1SN2Slab *l)
{
    return l->frame.length <= L1_SN2_FRAME_CAPACITY &&
           l->tx_len <= sizeof(l->tx) && l->port_field <= 0x7f;
}

static int l1_sn2_post_load(void *opaque, int version_id)
{
    SGIL1SN2State *s = opaque;

    if (!l1_sn2_slab_valid(&s->slab[0]) ||
        s->command_len >= sizeof(s->command)) {
        return -EINVAL;
    }
    return 0;
}

static bool l1_sn2_links_needed(void *opaque)
{
    SGIL1SN2State *s = opaque;

    return s->links > 1;
}

static int l1_sn2_links_post_load(void *opaque, int version_id)
{
    SGIL1SN2State *s = opaque;

    if (!l1_sn2_slab_valid(&s->slab[1]) || s->target >= s->links) {
        return -EINVAL;
    }
    return 0;
}

/* The second node's link and the console target; absent for one link. */
static const VMStateDescription vmstate_l1_sn2_links = {
    .name = "sgi-l1-sn2/links",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = l1_sn2_links_needed,
    .post_load = l1_sn2_links_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(target, SGIL1SN2State),
        VMSTATE_BUFFER_UNSAFE(slab[1].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[1].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[1].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[1].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[1].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[1].port_field, SGIL1SN2State),
        VMSTATE_UINT32(slab[1].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[1].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_END_OF_LIST()
    },
};

static bool l1_sn2_upper_links_needed(void *opaque)
{
    SGIL1SN2State *s = opaque;

    return s->links > 2;
}

static int l1_sn2_upper_links_post_load(void *opaque, int version_id)
{
    SGIL1SN2State *s = opaque;

    if (!l1_sn2_slab_valid(&s->slab[2]) || !l1_sn2_slab_valid(&s->slab[3])) {
        return -EINVAL;
    }
    return 0;
}

static bool l1_sn2_router_links_needed(void *opaque)
{
    SGIL1SN2State *s = opaque;

    return s->router_links > 0;
}

static int l1_sn2_router_links_post_load(void *opaque, int version_id)
{
    SGIL1SN2State *s = opaque;

    for (unsigned i = 0; i < L1_SN2_MAX_ROUTERS; i++) {
        if (!l1_sn2_slab_valid(&s->slab[L1_SN2_ROUTER_BASE + i])) {
            return -EINVAL;
        }
    }
    return 0;
}

/* The name must not start with another subsection's: names match by prefix. */
static const VMStateDescription vmstate_l1_sn2_upper_links = {
    .name = "sgi-l1-sn2/upper-links",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = l1_sn2_upper_links_needed,
    .post_load = l1_sn2_upper_links_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER_UNSAFE(slab[2].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[2].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[2].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[2].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[2].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[2].port_field, SGIL1SN2State),
        VMSTATE_UINT32(slab[2].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[2].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_BUFFER_UNSAFE(slab[3].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[3].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[3].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[3].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[3].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[3].port_field, SGIL1SN2State),
        VMSTATE_UINT32(slab[3].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[3].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_END_OF_LIST()
    },
};

/* The routers' channels, sent only when the brick has routers. */
static const VMStateDescription vmstate_l1_sn2_router_links = {
    .name = "sgi-l1-sn2/router-links",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = l1_sn2_router_links_needed,
    .post_load = l1_sn2_router_links_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER_UNSAFE(slab[4].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[4].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[4].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[4].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[4].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[4].port_field, SGIL1SN2State),
        VMSTATE_UINT32(slab[4].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[4].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_BUFFER_UNSAFE(slab[5].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[5].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[5].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[5].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[5].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[5].port_field, SGIL1SN2State),
        VMSTATE_UINT32(slab[5].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[5].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_l1_sn2 = {
    .name = "sgi-l1-sn2",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = l1_sn2_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER_UNSAFE(slab[0].frame.data, SGIL1SN2State, 0,
                              L1_SN2_FRAME_CAPACITY),
        VMSTATE_UINT32(slab[0].frame.length, SGIL1SN2State),
        VMSTATE_BOOL(slab[0].frame.in_frame, SGIL1SN2State),
        VMSTATE_BOOL(slab[0].frame.escape, SGIL1SN2State),
        VMSTATE_BOOL(slab[0].frame.overflow, SGIL1SN2State),
        VMSTATE_UINT8(slab[0].port_field, SGIL1SN2State),
        VMSTATE_BOOL(escaped, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(command, SGIL1SN2State, L1_SN2_COMMAND_SIZE),
        VMSTATE_UINT32(command_len, SGIL1SN2State),
        VMSTATE_UINT32(slab[0].tx_len, SGIL1SN2State),
        VMSTATE_UINT8_ARRAY(slab[0].tx, SGIL1SN2State, L1_SN2_TX_SIZE),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_l1_sn2_links,
        &vmstate_l1_sn2_upper_links,
        &vmstate_l1_sn2_router_links,
        NULL
    },
};

static void l1_sn2_unrealize(DeviceState *dev)
{
    SGIL1SN2State *s = SGI_L1_SN2(dev);

    if (s->out_watch) {
        g_source_remove(s->out_watch);
        s->out_watch = 0;
    }
    if (s->out) {
        g_byte_array_free(s->out, true);
        s->out = NULL;
    }
    for (unsigned i = 0; i < L1_SN2_CHANNELS; i++) {
        Chardev *link = s->slab[i].link;

        if (!link) {
            continue;
        }
        qemu_chr_be_event(link, CHR_EVENT_CLOSED);
        SGI_L1_SN2_LINK(link)->controller = NULL;
        object_unparent(OBJECT(link));
        s->slab[i].link = NULL;
    }
}

static void l1_sn2_realize(DeviceState *dev, Error **errp)
{
    SGIL1SN2State *s = SGI_L1_SN2(dev);

    if (s->links < 1 || s->links > L1_SN2_MAX_LINKS) {
        error_setg(errp, "sgi-l1-sn2 links must be 1 to %d", L1_SN2_MAX_LINKS);
        return;
    }
    if (s->router_links > L1_SN2_MAX_ROUTERS) {
        error_setg(errp, "sgi-l1-sn2 router-links must be 0 to %d",
                   L1_SN2_MAX_ROUTERS);
        return;
    }
    for (unsigned i = 0; i < s->links; i++) {
        if (s->slab[i].cpus > 2) {
            error_setg(errp, "sgi-l1-sn2 link %u cpus must be 0 to 2", i);
            return;
        }
    }
    s->out = g_byte_array_new();
    for (unsigned c = 0; c < s->links + s->router_links; c++) {
        /* The routers follow the nodes' channels, from slab 4. */
        unsigned i = c < s->links ? c : L1_SN2_ROUTER_BASE + c - s->links;
        /* The id is generated; the machine gets the chardev by accessor. */
        Chardev *link = qemu_chardev_new(NULL, TYPE_SGI_L1_SN2_LINK, NULL,
                                         NULL, errp);

        if (!link) {
            l1_sn2_unrealize(dev);
            return;
        }
        SGI_L1_SN2_LINK(link)->controller = s;
        SGI_L1_SN2_LINK(link)->index = i;
        s->slab[i].link = link;
        qemu_chr_be_event(link, CHR_EVENT_OPENED);
    }
    qemu_chr_fe_set_handlers(&s->chr, l1_sn2_console_can_read,
                             l1_sn2_console_read, NULL, NULL, s, NULL, true);
}

Chardev *sgi_l1_sn2_link(SGIL1SN2State *s)
{
    return s->slab[0].link;
}

Chardev *sgi_l1_sn2_link_at(SGIL1SN2State *s, unsigned index)
{
    return index < s->links ? s->slab[index].link : NULL;
}

Chardev *sgi_l1_sn2_router_link(SGIL1SN2State *s, unsigned router)
{
    return router < s->router_links ?
           s->slab[L1_SN2_ROUTER_BASE + router].link : NULL;
}

static const Property l1_sn2_properties[] = {
    DEFINE_PROP_CHR("chardev", SGIL1SN2State, chr),
    DEFINE_PROP_UINT32("links", SGIL1SN2State, links, 1),
    DEFINE_PROP_UINT32("router-links", SGIL1SN2State, router_links, 0),
    DEFINE_PROP_UINT32("brick-type", SGIL1SN2State, brick_type, 'O'),
    DEFINE_PROP_UINT32("io-brick-type", SGIL1SN2State, io_brick_type, 0),
    DEFINE_PROP_UINT32("board-type", SGIL1SN2State, board_type, 0),
    DEFINE_PROP_UINT32("slot", SGIL1SN2State, slot, 0),
    DEFINE_PROP_UINT32("cpus", SGIL1SN2State, slab[0].cpus, 1),
    DEFINE_PROP_BOOL("dimms", SGIL1SN2State, slab[0].dimms, true),
    DEFINE_PROP_UINT32("link1-cpus", SGIL1SN2State, slab[1].cpus, 1),
    DEFINE_PROP_BOOL("link1-dimms", SGIL1SN2State, slab[1].dimms, true),
    DEFINE_PROP_UINT32("link2-cpus", SGIL1SN2State, slab[2].cpus, 1),
    DEFINE_PROP_BOOL("link2-dimms", SGIL1SN2State, slab[2].dimms, true),
    DEFINE_PROP_UINT32("link3-cpus", SGIL1SN2State, slab[3].cpus, 1),
    DEFINE_PROP_BOOL("link3-dimms", SGIL1SN2State, slab[3].dimms, true),
    DEFINE_PROP_UINT32("rack", SGIL1SN2State, rack, 1),
    DEFINE_PROP_UINT32("bay", SGIL1SN2State, bay, 1),
    DEFINE_PROP_UINT32("partition", SGIL1SN2State, partition, 0),
};

static void l1_sn2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "SGI SN2 brick L1 controller";
    dc->realize = l1_sn2_realize;
    dc->unrealize = l1_sn2_unrealize;
    dc->vmsd = &vmstate_l1_sn2;
    dc->user_creatable = true;
    dc->hotpluggable = false;
    device_class_set_props(dc, l1_sn2_properties);
    rc->phases.enter = l1_sn2_reset_enter;
}

static const TypeInfo l1_sn2_types[] = {
    {
        .name = TYPE_SGI_L1_SN2_LINK,
        .parent = TYPE_CHARDEV,
        .instance_size = sizeof(SGIL1SN2Link),
        .class_init = l1_sn2_link_class_init,
    },
    {
        .name = TYPE_SGI_L1_SN2,
        .parent = TYPE_DEVICE,
        .instance_size = sizeof(SGIL1SN2State),
        .class_init = l1_sn2_class_init,
    },
};

DEFINE_TYPES(l1_sn2_types)
