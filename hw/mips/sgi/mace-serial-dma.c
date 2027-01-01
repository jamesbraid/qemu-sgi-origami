/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* MACE serial packet transport; UART state remains in the shared core. */
#include "qemu/osdep.h"
#include "mace-serial-dma.h"
#include "hw/mips/sgi/crime.h"
#include "hw/mips/sgi/regs/mace_serial_dma.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "system/dma.h"

#define CHANNEL_RESET R_MACE_SERIAL_DMA_CHANNEL_CONTROL_CHANNEL_RESET_MASK
#define CHANNEL_ENABLE R_MACE_SERIAL_DMA_CHANNEL_CONTROL_DMA_ENABLE_MASK
#define POINTER_MASK R_MACE_SERIAL_DMA_CHANNEL_READ_PTR_BLOCK_INDEX_MASK
#define CONTROL_MASK (CHANNEL_RESET | CHANNEL_ENABLE | \
                      R_MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_MASK)
#define RING_BASE_MASK (~(MACE_SERIAL_DMA_RING_BASE_ALIGN - 1))
#define RING_CAPACITY 0xfe0
#define UART_MCR_LOOP 0x10
#define UART_FCR_FIFO_ENABLE 0x01
/*
 * Above any gather: 16 arrivals, each restarting the time-out, of characters
 * at prescaler 31.5 and divisor 65535.
 */
#define RX_GATHER_MAX_NS (80 * 20 * NANOSECONDS_PER_SECOND)
#define THRESHOLD(name) MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_##name

static unsigned channel_depth(MACESerialChannel *c)
{
    return (c->write - c->read) & POINTER_MASK;
}

static bool channel_enabled(MACESerialChannel *c)
{
    return (c->control & (CHANNEL_RESET | CHANNEL_ENABLE)) == CHANNEL_ENABLE;
}

static bool channel_eligible(MACESerialChannel *c)
{
    MACESerialDMA *s = c->dma;

    return channel_enabled(c) && !c->fault && !(*s->ring_base & 1) &&
           !s->modem_pause[c->port];
}

static bool channel_threshold(MACESerialChannel *c)
{
    unsigned depth = channel_depth(c) / 32;
    unsigned selector =
        (c->control >> R_MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_SHIFT) &
        ((1U << R_MACE_SERIAL_DMA_CHANNEL_CONTROL_THRESHOLD_LENGTH) - 1);

    if (!channel_enabled(c) || c->fault) {
        return false;
    }
    switch (selector) {
    case THRESHOLD(OFF):
        return false;
    case THRESHOLD(DEPTH_QUARTER):
    case THRESHOLD(DEPTH_HALF):
    case THRESHOLD(DEPTH_THREE_QUARTER):
        return c->receive ? depth >= selector * 32 : depth < selector * 32;
    case THRESHOLD(EMPTY):
        return depth == 0;
    case THRESHOLD(NOT_EMPTY):
        return depth != 0;
    case THRESHOLD(FULL):
        return depth == 127;
    case THRESHOLD(NOT_FULL):
        return depth != 127;
    default:
        g_assert_not_reached();
    }
}

static void serial_update_irq(MACESerialDMA *s)
{
    uint32_t status = 0;

    for (unsigned p = 0; p < 2; p++) {
        MACESerialChannel *tx = &s->channel[2 * p];
        MACESerialChannel *rx = &s->channel[2 * p + 1];
        unsigned shift = 20 + p * 6;

        status |= (uint32_t)channel_threshold(tx) << (shift + 1);
        status |= (uint32_t)tx->event << (shift + 2);
        status |= (uint32_t)tx->fault << (shift + 3);
        status |= (uint32_t)channel_threshold(rx) << (shift + 4);
        status |= (uint32_t)rx->event << (shift + 5);
    }
    s->update_irq(s->opaque, status);
}

static void channel_reset(MACESerialChannel *c)
{
    timer_del(c->timer);
    c->control = CHANNEL_RESET;
    c->read = c->write = 0;
    memset(c->data, 0, sizeof(c->data));
    c->count = c->pair = 0;
    c->staged = c->fault = c->event = c->delaying = false;
    c->delay_remaining = c->delay_deadline = 0;
    c->rx_window = 0;
    c->rx_counted = 0;
}

uint64_t mace_serial_dma_read(MACESerialDMA *s, unsigned port, unsigned reg)
{
    MACESerialChannel *c = &s->channel[2 * port + (reg >= 4)];

    switch (reg & 3) {
    case R_MACE_SERIAL_DMA_CHANNEL_CONTROL:
        return c->control;
    case R_MACE_SERIAL_DMA_CHANNEL_READ_PTR:
        return c->read;
    case R_MACE_SERIAL_DMA_CHANNEL_WRITE_PTR:
        return c->write;
    case R_MACE_SERIAL_DMA_CHANNEL_DEPTH:
        return channel_depth(c);
    default:
        g_assert_not_reached();
    }
}

void mace_serial_dma_write(MACESerialDMA *s, unsigned port, unsigned reg,
                           uint64_t value)
{
    MACESerialChannel *c = &s->channel[2 * port + (reg >= 4)];
    unsigned pointer = value & POINTER_MASK;
    unsigned advance;

    switch (reg & 3) {
    case R_MACE_SERIAL_DMA_CHANNEL_CONTROL:
        if (value & CHANNEL_RESET) {
            channel_reset(c);
        } else {
            c->control = value & CONTROL_MASK;
        }
        break;
    case R_MACE_SERIAL_DMA_CHANNEL_READ_PTR:
    case R_MACE_SERIAL_DMA_CHANNEL_WRITE_PTR:
        if ((reg & 3) == (c->receive ? 2 : 1)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-mace: write to hardware serial DMA pointer\n");
            return;
        }
        advance = (pointer - (c->receive ? c->read : c->write)) & POINTER_MASK;
        if (advance > (c->receive ? channel_depth(c) :
                       RING_CAPACITY - channel_depth(c))) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-mace: serial DMA pointer exceeds ring capacity\n");
            return;
        }
        if (c->receive) {
            c->read = pointer;
        } else {
            c->write = pointer;
        }
        break;
    case R_MACE_SERIAL_DMA_CHANNEL_DEPTH:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace: write to serial DMA depth register\n");
        return;
    }
    mace_serial_dma_service(s);
}

bool mace_serial_dma_base_allowed(MACESerialDMA *s, uint32_t value)
{
    if (((value ^ *s->ring_base) & RING_BASE_MASK) == 0) {
        return true;
    }
    for (unsigned i = 0; i < 4; i++) {
        if (!(s->channel[i].control & CHANNEL_RESET)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-mace: ring base change with serial DMA out of reset\n");
            return false;
        }
    }
    return true;
}

void mace_serial_dma_ack(MACESerialDMA *s, uint32_t value)
{
    for (unsigned p = 0; p < 2; p++) {
        if (!(value & (1U << (22 + 6 * p)))) {
            s->channel[2 * p].event = false;
        }
    }
    serial_update_irq(s);
}

static MemTxResult channel_transfer(MACESerialChannel *c)
{
    MACESerialDMA *s = c->dma;
    hwaddr ring = (*s->ring_base & RING_BASE_MASK) + 0x4000ULL +
                  0x2000 * c->port + (c->receive ? 0x1000 : 0);
    unsigned pointer = c->receive ? c->write : c->read;
    hwaddr raw = ring + pointer;
    hwaddr address = raw;
    size_t length = sizeof(c->data);
    MemTxResult result = MEMTX_DECODE_ERROR;

    if (pointer > 0x1000 - length || raw > UINT32_MAX - (length - 1) ||
        (raw >> 30) != ((raw + length - 1) >> 30) || raw >= 0xc0000000) {
        goto out;
    }
    if (raw < 0x40000000) {
        if (!s->ring_offsets) {
            goto out;
        }
        /* Selected legacy compatibility policy, not a physical DMA alias. */
        address += 0x40000000;
    }
    if (c->receive) {
        result = dma_memory_write(s->as, address, c->data, length,
                                  MEMTXATTRS_UNSPECIFIED);
    } else {
        result = dma_memory_read(s->as, address, c->data, length,
                                 MEMTXATTRS_UNSPECIFIED);
    }
out:
    if (result != MEMTX_OK) {
        sgi_crime_mace_dma_result(result, c->port + (c->receive ?
                                  SGI_CRIME_MACE_SERIAL_RX :
                                  SGI_CRIME_MACE_SERIAL_TX));
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace: port %u %s DMA raw=0x%08" HWADDR_PRIx
                      " address=0x%08" HWADDR_PRIx " length=%zu result=%u\n",
                      c->port + 1, c->receive ? "RX" : "TX", raw, address,
                      length, result);
    }
    return result;
}

static void channel_fault(MACESerialChannel *c)
{
    c->fault = true;
}

static void delay_update(MACESerialChannel *c)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!c->delaying) {
        return;
    }
    if (c->delay_deadline) {
        c->delay_remaining = MAX(c->delay_deadline - now, 0);
    }
    if (!channel_eligible(c) || !c->delay_remaining) {
        timer_del(c->timer);
        c->delay_deadline = 0;
    } else if (!c->delay_deadline) {
        c->delay_deadline = now + c->delay_remaining;
        timer_mod(c->timer, c->delay_deadline);
    }
}

static void rx_restart(MACESerialChannel *c);
static unsigned rx_fifo_used(SerialState *uart);

static void serial_notify(void *opaque)
{
    MACESerialDMA *s = opaque;

    if (!s->loading) {
        for (unsigned p = 0; p < 2; p++) {
            bool paused = serial_modem_irq_pending(s->uart[p]);
            MACESerialChannel *rx = &s->channel[2 * p + 1];

            if (paused != s->modem_pause[p]) {
                s->modem_pause[p] = paused;
                /* Preserve event time even when service is deferred. */
                delay_update(&s->channel[2 * p]);
            }
            /* A FIFO reset or PIO read: what comes next is timed afresh. */
            if (!s->servicing && rx->delaying &&
                rx_fifo_used(s->uart[p]) < rx->rx_counted) {
                rx_restart(rx);
            }
        }
    }
    qemu_bh_schedule(s->bh);
}

static void tx_service(MACESerialChannel *c)
{
    MACESerialDMA *s = c->dma;
    SerialState *uart = s->uart[c->port];

    delay_update(c);
    /* A callback cannot monopolize the main loop on a ring of skips. */
    for (unsigned work = 0; work < 128 && channel_eligible(c); work++) {
        unsigned index;
        uint8_t command, byte;

        if (!c->staged) {
            if (!channel_depth(c)) {
                return;
            }
            if (channel_transfer(c) != MEMTX_OK) {
                channel_fault(c);
                return;
            }
            c->staged = true;
            c->pair = 0;
        }
        index = (c->pair / 4) * 8 + c->pair % 4;
        command = c->data[index];
        byte = c->data[index + 4];
        switch (command >> 6) {
        case 0:
            break;
        case 1:
            if (!serial_dma_write(uart, byte)) {
                return;
            }
            break;
        case 2:
            serial_dma_modem_control(uart, byte);
            break;
        case 3:
            if (!c->delaying) {
                c->delaying = true;
                c->delay_remaining = byte * SCALE_MS;
                delay_update(c);
            }
            if (c->delay_remaining) {
                return;
            }
            c->delaying = false;
            break;
        }
        if (command & 0x20) {
            c->event = true;
        }
        c->pair++;
        if (c->pair == 16) {
            c->read = (c->read + 32) & POINTER_MASK;
            c->staged = false;
            c->pair = 0;
        }
        /* An accepted MCR command may itself change modem interrupt state. */
        if (serial_modem_irq_pending(uart)) {
            s->modem_pause[c->port] = true;
            delay_update(c);
            return;
        }
    }
    if (channel_eligible(c) && channel_depth(c)) {
        qemu_bh_schedule(s->bh);
    }
}

static bool rx_publish(MACESerialChannel *c)
{
    if (!c->count || channel_depth(c) == RING_CAPACITY) {
        return false;
    }
    if (channel_transfer(c) != MEMTX_OK) {
        channel_fault(c);
        return false;
    }
    c->write = (c->write + 32) & POINTER_MASK;
    c->count = 0;
    c->staged = false;
    return true;
}

static void rx_append(MACESerialChannel *c, uint8_t byte, uint8_t status)
{
    unsigned index;

    if (!c->count) {
        for (unsigned i = 0; i < 4; i++) {
            memset(c->data + i * 8, 0, 4);
            memset(c->data + i * 8 + 4, 0xff, 4);
        }
        c->staged = true;
    }
    index = c->count / 4 * 8 + c->count % 4;
    c->data[index] = 0x80 | ((status >> 1) & 0xf);
    c->data[index + 4] = byte;
    c->count++;
}

static unsigned rx_fifo_used(SerialState *uart)
{
    return uart->fcr & UART_FCR_FIFO_ENABLE ?
           fifo8_num_used(&uart->recv_fifo) :
           serial_dma_line_status(uart) & 1;
}

static int64_t rx_char_ns(MACESerialChannel *c)
{
    return c->dma->uart[c->port]->char_transmit_time;
}

/*
 * True once the UART would ask for service: the wire has delivered its FIFO
 * trigger level, or the line has been quiet for four character times.
 */
static bool rx_due(MACESerialChannel *c)
{
    SerialState *uart = c->dma->uart[c->port];
    bool fifo = uart->fcr & UART_FCR_FIFO_ENABLE;
    unsigned used = rx_fifo_used(uart);
    unsigned trigger = fifo ? uart->recv_fifo_itl : 1;
    int64_t ns = rx_char_ns(c);

    if (!used) {
        c->delaying = c->delaying && c->delay_remaining;
        return false;
    }
    if (!c->delaying) {
        /* The first character spent its time on the wire before we saw it. */
        c->delaying = true;
        c->delay_remaining = 0;
        c->rx_window = ns;
        c->rx_counted = 0;
    }
    if (used > c->rx_counted) {
        int64_t elapsed = c->rx_window - c->delay_remaining;

        c->rx_window = used >= trigger ? trigger * ns :
                       MAX(elapsed, used * ns) + 4 * ns;
        c->delay_remaining = MAX(c->rx_window - elapsed, 0);
        c->rx_counted = used;
        c->delay_deadline = 0;
        delay_update(c);
    }
    return !c->delay_remaining;
}

/* Time the next block from this one, at least one character time away. */
static void rx_restart(MACESerialChannel *c)
{
    c->delaying = true;
    c->rx_window = c->delay_remaining = rx_char_ns(c);
    c->rx_counted = 0;
    c->delay_deadline = 0;
    delay_update(c);
    rx_due(c);
}

static void rx_service(MACESerialChannel *c)
{
    SerialState *uart = c->dma->uart[c->port];
    /* The model's loopback TX is unpaced, so receive must be too. */
    bool wire = !(uart->mcr & UART_MCR_LOOP);
    bool overrun;

    delay_update(c);
    if (!channel_eligible(c)) {
        return;
    }
    overrun = serial_dma_line_status(uart) & 2;
    if (c->count && channel_depth(c) != RING_CAPACITY) {
        if (!rx_publish(c)) {
            return;
        }
    }
    if (channel_depth(c) != RING_CAPACITY &&
        (!wire || overrun || rx_due(c))) {
        unsigned group = wire && (uart->fcr & UART_FCR_FIFO_ENABLE) ?
                         uart->recv_fifo_itl : 16;

        while (c->count < group) {
            uint8_t byte, status;

            if (serial_modem_irq_pending(uart)) {
                c->dma->modem_pause[c->port] = true;
                break;
            }
            if (!serial_dma_read(uart, &byte, &status)) {
                break;
            }
            overrun |= !!(status & 2);
            rx_append(c, byte, status);
            /* Without the FIFO each read frees the register for one more. */
            if (overrun || (wire && !(uart->fcr & UART_FCR_FIFO_ENABLE))) {
                break;
            }
        }
        if (c->count && !c->dma->modem_pause[c->port]) {
            rx_publish(c);
            if (wire) {
                rx_restart(c);
            }
        }
    }
    if (overrun) {
        c->fault = true;
        c->event = true;
    }
    if (channel_eligible(c) && channel_depth(c) != RING_CAPACITY &&
        !c->delaying && (serial_dma_line_status(uart) & 1)) {
        qemu_bh_schedule(c->dma->bh);
    }
}

void mace_serial_dma_service(MACESerialDMA *s)
{
    if (s->servicing || s->loading) {
        return;
    }
    s->servicing = true;
    for (unsigned p = 0; p < 2; p++) {
        s->modem_pause[p] = serial_modem_irq_pending(s->uart[p]);
        tx_service(&s->channel[2 * p]);
        rx_service(&s->channel[2 * p + 1]);
    }
    serial_update_irq(s);
    s->servicing = false;
}

static void serial_service_bh(void *opaque)
{
    mace_serial_dma_service(opaque);
}

static void delay_expired(void *opaque)
{
    MACESerialChannel *c = opaque;

    mace_serial_dma_service(c->dma);
}

void mace_serial_dma_init(MACESerialDMA *s, SerialState *uart,
                          AddressSpace *as, uint32_t *ring_base,
                          void (*update_irq)(void *, uint32_t), void *opaque)
{
    s->as = as;
    s->ring_base = ring_base;
    s->update_irq = update_irq;
    s->opaque = opaque;
    s->bh = qemu_bh_new(serial_service_bh, s);
    for (unsigned p = 0; p < 2; p++) {
        s->uart[p] = &uart[p];
    }
    for (unsigned i = 0; i < 4; i++) {
        MACESerialChannel *c = &s->channel[i];

        c->dma = s;
        c->port = i / 2;
        c->receive = i & 1;
        c->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, delay_expired, c);
        channel_reset(c);
    }
    for (unsigned p = 0; p < 2; p++) {
        serial_set_service_notify(s->uart[p], serial_notify, s);
    }
}

void mace_serial_set_prescale(MACESerialDMA *s, unsigned port, uint8_t value)
{
    SerialState *uart = s->uart[port];

    s->prescale[port] = value;
    /* Values below 1 divide by 1. */
    uart->baudbase = 2 * MACE_SERIAL_CLOCK_HZ / 16 / MAX(value, 2);
    /* Rewriting LCR recomputes the line speed and reports it to the backend. */
    serial_io_ops.write(uart, 3, uart->lcr, 1);
}

void mace_serial_dma_reset(MACESerialDMA *s)
{
    s->loading = false;
    qemu_bh_cancel(s->bh);
    for (unsigned i = 0; i < 4; i++) {
        channel_reset(&s->channel[i]);
    }
    s->modem_pause[0] = s->modem_pause[1] = false;
    mace_serial_set_prescale(s, 0, MACE_SERIAL_PRESCALE_DEFAULT);
    mace_serial_set_prescale(s, 1, MACE_SERIAL_PRESCALE_DEFAULT);
    serial_update_irq(s);
}

void mace_serial_dma_cleanup(MACESerialDMA *s)
{
    for (unsigned p = 0; p < 2; p++) {
        serial_set_service_notify(s->uart[p], NULL, NULL);
    }
    qemu_bh_delete(s->bh);
    for (unsigned i = 0; i < 4; i++) {
        timer_free(s->channel[i].timer);
    }
}

int mace_serial_dma_pre_save(MACESerialDMA *s)
{
    for (unsigned i = 0; i < 4; i++) {
        delay_update(&s->channel[i]);
    }
    return 0;
}

int mace_serial_dma_post_load(MACESerialDMA *s)
{
    for (unsigned i = 0; i < 4; i++) {
        MACESerialChannel *c = &s->channel[i];

        if ((c->read & ~POINTER_MASK) || (c->write & ~POINTER_MASK) ||
            (c->control & ~CONTROL_MASK) || c->count > 16 || c->pair >= 16 ||
            c->delay_remaining < 0 ||
            c->delay_remaining > (c->receive ? RX_GATHER_MAX_NS :
                                  255 * SCALE_MS) ||
            c->rx_window < 0 || c->rx_window > RX_GATHER_MAX_NS ||
            c->rx_counted > 16 ||
            (c->receive && c->delaying &&
             c->rx_window < c->delay_remaining) ||
            (c->receive && (c->pair || (c->staged && !c->count))) ||
            (!c->receive && c->count) ||
            (!c->staged && (c->count || c->pair)) ||
            (!c->receive && c->delaying &&
             (!c->staged ||
              c->data[c->pair / 4 * 8 + c->pair % 4] >> 6 != 3))) {
            return -EINVAL;
        }
        timer_del(c->timer);
        c->delay_deadline = 0;
    }
    s->loading = false;
    /* Parent post-load runs after the embedded UART state has loaded. */
    for (unsigned p = 0; p < 2; p++) {
        mace_serial_set_prescale(s, p, s->prescale[p]);
        s->modem_pause[p] = serial_modem_irq_pending(s->uart[p]);
    }
    serial_update_irq(s);
    qemu_bh_schedule(s->bh);
    return 0;
}

static const VMStateDescription vmstate_mace_serial_channel = {
    .name = "sgi-mace/serial-channel",
    .version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(control, MACESerialChannel),
        VMSTATE_UINT16(read, MACESerialChannel),
        VMSTATE_UINT16(write, MACESerialChannel),
        VMSTATE_UINT8_ARRAY(data, MACESerialChannel, 32),
        VMSTATE_UINT8(count, MACESerialChannel),
        VMSTATE_UINT8(pair, MACESerialChannel),
        VMSTATE_BOOL(staged, MACESerialChannel),
        VMSTATE_BOOL(fault, MACESerialChannel),
        VMSTATE_BOOL(event, MACESerialChannel),
        VMSTATE_INT64(delay_remaining, MACESerialChannel),
        VMSTATE_BOOL(delaying, MACESerialChannel),
        VMSTATE_INT64(rx_window, MACESerialChannel),
        VMSTATE_UINT8(rx_counted, MACESerialChannel),
        VMSTATE_END_OF_LIST()
    },
};

static bool serial_prescale_needed(void *opaque)
{
    MACESerialDMA *s = opaque;

    return s->prescale[0] != MACE_SERIAL_PRESCALE_DEFAULT ||
           s->prescale[1] != MACE_SERIAL_PRESCALE_DEFAULT;
}

static const VMStateDescription vmstate_mace_serial_prescale = {
    .name = "sgi-mace/serial-dma/prescale",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = serial_prescale_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(prescale, MACESerialDMA, 2),
        VMSTATE_END_OF_LIST()
    },
};

/* A stream without the subsection has the default. */
static int serial_dma_pre_load(void *opaque)
{
    MACESerialDMA *s = opaque;

    s->prescale[0] = s->prescale[1] = MACE_SERIAL_PRESCALE_DEFAULT;
    return 0;
}

const VMStateDescription vmstate_mace_serial_dma = {
    .name = "sgi-mace/serial-dma",
    .version_id = 1,
    .pre_load = serial_dma_pre_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_EQUAL(ring_offsets, MACESerialDMA),
        VMSTATE_STRUCT_ARRAY(channel, MACESerialDMA, 4, 0,
                             vmstate_mace_serial_channel, MACESerialChannel),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_mace_serial_prescale,
        NULL
    },
};
