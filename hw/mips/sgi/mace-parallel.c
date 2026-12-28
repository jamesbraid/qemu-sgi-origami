/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * The O2's IEEE 1284 port: the Super I/O's registers, taken to be a
 * TL16PIR552's, and MACE's two-context DMA channel. The character backend is
 * a peripheral that is busy while the backend cannot take bytes, with no
 * address channel and no real host port behind it. Nibble and byte mode
 * reverse handshakes and run-length data are not modelled. Only DMA is paced.
 */
#include "qemu/osdep.h"
#include "chardev/char.h"
#include "hw/mips/sgi/crime.h"
#include "mace-parallel.h"
#include "hw/mips/sgi/regs/mace_isa.h"
#include "qemu/log.h"
#include "system/dma.h"

#define REG_DATA     0x00
#define REG_STATUS   0x01
#define REG_CONTROL  0x02
#define REG_EPP_ADDR 0x03
#define REG_EPP_DATA 0x04
#define REG_EPP_LAST 0x07
#define REG_FIFO     0x80
#define REG_CONFIG_B 0x81
#define REG_ECR      0x82

#define PORT_TIMEOUT 0x01
#define PORT_NBUSY   0x80
/* Ready: not busy, nAck high, selected, no fault. Empty: all pulled up. */
#define PORT_READY   0xd8
#define PORT_EMPTY   0x78

#define CONTROL_STROBE 0x01
#define CONTROL_INIT   0x04     /* clear drives nInit */
#define CONTROL_ACKINT 0x10
#define CONTROL_DIR    0x20
#define CONTROL_RESET  0xc0

#define ECR_EMPTY   0x01
#define ECR_FULL    0x02
#define ECR_SERVICE 0x04
#define ECR_DMA     0x08
#define ECR_MODE(v) ((v) >> 5)

enum {
    MODE_STANDARD, MODE_BYTE, MODE_FIFO, MODE_ECP, MODE_EPP,
    MODE_TEST = 6, MODE_CONFIG,
};

#define CONFIG_A 0x1f   /* 8-bit implementation */
#define CONFIG_B 0x0b   /* IRQ 7, DMA 3 */

/* The shortest cycles per byte the TL16PIR552's timing allows, in ns. */
#define FIFO_BYTE_NS    1550
#define ECP_BYTE_NS     765
#define ECP_IN_BYTE_NS  335

static void run(MACEParallel *p);

/* A backend with no peer is a port with no printer. */
static bool attached(MACEParallel *p)
{
    return qemu_chr_fe_backend_open(&p->chr);
}

static void lost(MACEParallel *p)
{
    if (!p->lost_logged) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-parallel: no printer, output data lost\n");
        p->lost_logged = true;
    }
}

static gboolean backend_ready(void *do_not_use, GIOCondition cond,
                              void *opaque)
{
    MACEParallel *p = opaque;

    p->watch = 0;
    /* A stopped machine's memory must not change: resuming carries on. */
    if (runstate_is_running()) {
        run(p);
    }
    return G_SOURCE_REMOVE;
}

/* Never waits: a short count leaves a watch to carry on from. */
static unsigned backend_write(MACEParallel *p, const uint8_t *buf,
                              unsigned len)
{
    int n = qemu_chr_fe_write(&p->chr, buf, len);

    if (n < 0 && errno != EAGAIN) {
        if (!attached(p)) {
            return 0;
        }
        lost(p);
        return len;
    }
    n = MAX(n, 0);
    if (n < len && !p->watch) {
        p->watch = qemu_chr_fe_add_watch(&p->chr, G_IO_OUT | G_IO_HUP,
                                         backend_ready, p);
        if (!p->watch) {
            lost(p);
            return len;
        }
    }
    return n;
}

/* Send what programmed output left behind, then acknowledge a strobe. */
static void flush(MACEParallel *p)
{
    while (p->out_num && attached(p)) {
        unsigned n = backend_write(p, p->out, p->out_num);

        if (!n) {
            return;
        }
        p->out_num -= n;
        memmove(p->out, p->out + n, p->out_num);
    }
    if (!p->out_num && p->ack_due) {
        p->ack_due = false;
        p->request = true;
    }
}

static void output(MACEParallel *p, uint8_t byte)
{
    if (!attached(p)) {
        lost(p);
    } else if (p->out_num < MACE_PARALLEL_FIFO) {
        p->out[p->out_num++] = byte;
        flush(p);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-mace-parallel: output full, "
                      "0x%02x dropped\n", byte);
    }
}

static void update(MACEParallel *p)
{
    p->update_status(p->opaque,
        (p->request ? MACE_PARALLEL_STATUS_IRQ : 0) |
        (p->done & 1 ? MACE_PARALLEL_STATUS_DONE_A : 0) |
        (p->done & 2 ? MACE_PARALLEL_STATUS_DONE_B : 0) |
        (p->error ? MACE_PARALLEL_STATUS_ERROR : 0));
}

static void fifo_push(MACEParallel *p, uint8_t byte)
{
    if (p->num == MACE_PARALLEL_FIFO) {
        /* The part's overrun behaviour is unspecified: drop the oldest. */
        p->head = (p->head + 1) % MACE_PARALLEL_FIFO;
        p->num--;
    }
    p->fifo[(p->head + p->num++) % MACE_PARALLEL_FIFO] = byte;
}

static uint8_t fifo_pop(MACEParallel *p)
{
    uint8_t byte = p->fifo[p->head];

    p->head = (p->head + 1) % MACE_PARALLEL_FIFO;
    p->num--;
    return byte;
}

/* Whether the peripheral may put bytes in the FIFO. */
static bool receiving(MACEParallel *p)
{
    unsigned mode = ECR_MODE(p->ecr);

    return !(*p->ring_base & 1) &&
           (mode == MODE_EPP ||
            (mode == MODE_ECP && (p->control & CONTROL_DIR)));
}

/* Terminal count or a FIFO threshold: DMA and service stop until rearmed. */
static void service(MACEParallel *p)
{
    p->ecr |= ECR_SERVICE;
    p->request = true;
}

/* The FIFO the guest sees holds unsent bytes when it runs forwards. */
static unsigned fifo_level(MACEParallel *p)
{
    unsigned mode = ECR_MODE(p->ecr);

    return mode == MODE_FIFO ||
           (mode == MODE_ECP && !(p->control & CONTROL_DIR)) ?
           p->out_num : p->num;
}

/* Programmed I/O asks for service with 12 bytes to take or to give. */
static void check_service(MACEParallel *p)
{
    unsigned mode = ECR_MODE(p->ecr);

    if ((mode == MODE_FIFO || mode == MODE_ECP) &&
        !(p->ecr & (ECR_SERVICE | ECR_DMA)) &&
        (p->control & CONTROL_DIR ? p->num >= 12 :
         MACE_PARALLEL_FIFO - p->out_num >= 12)) {
        service(p);
    }
}

/* Returns false while the current context has to wait. */
static bool dma_context(MACEParallel *p)
{
    uint64_t context = p->context[p->current];
    unsigned len = FIELD_EX64(context, MACE_ISA_PAR_CONTEXT_A, LENGTH) + 1;
    dma_addr_t addr = FIELD_EX64(context, MACE_ISA_PAR_CONTEXT_A,
                                 BASE_ADDRESS) + p->offset;
    uint8_t buf[4096];
    MemTxResult result = MEMTX_OK;
    unsigned n = 0;

    /* IRIX gives a buffer in the low alias by the processor's address. */
    if (addr < CRIME_PHYS_LOW_ALIAS_BYTES && *p->low_alias) {
        addr += 0x40000000;
    }
    if (p->dma_control & R_MACE_ISA_PAR_CNTL_STAT_DIRECTION_MASK) {
        while (p->num && p->offset + n < len) {
            buf[n++] = fifo_pop(p);
        }
        if (n) {
            result = dma_memory_write(p->dma, addr, buf, n,
                                      MEMTXATTRS_UNSPECIFIED);
        }
    } else {
        /* A loaded stream could carry an offset past the context. */
        n = p->offset < len ? len - p->offset : 0;
        result = dma_memory_read(p->dma, addr, buf, n, MEMTXATTRS_UNSPECIFIED);
        if (result == MEMTX_OK) {
            n = backend_write(p, buf, n);
        }
    }
    if (result != MEMTX_OK) {
        sgi_crime_mace_dma_result(result, SGI_CRIME_MACE_PARALLEL);
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-parallel: DMA failed at 0x%" PRIx64 "\n",
                      (uint64_t)addr);
        p->error = true;
        return false;
    }
    p->offset += n;
    return p->offset >= len;
}

static void stop_pace(MACEParallel *p)
{
    p->due = 0;
    timer_del(p->timer);
}

/* Whether the port has had time to carry what is left of the context. */
static bool paced(MACEParallel *p, unsigned len)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    unsigned ns = ECR_MODE(p->ecr) == MODE_FIFO ? FIFO_BYTE_NS :
        p->dma_control & R_MACE_ISA_PAR_CNTL_STAT_DIRECTION_MASK ?
        ECP_IN_BYTE_NS : ECP_BYTE_NS;

    if (!p->due) {
        p->due = now + (int64_t)(len - MIN(p->offset, len)) * ns;
    }
    if (now >= p->due) {
        return true;
    }
    timer_mod(p->timer, p->due);
    return false;
}

static void dma_run(MACEParallel *p)
{
    unsigned mode = ECR_MODE(p->ecr);

    while ((p->dma_control & (R_MACE_ISA_PAR_CNTL_STAT_RESET_MASK |
                              R_MACE_ISA_PAR_CNTL_STAT_DMA_ENABLE_MASK)) ==
           R_MACE_ISA_PAR_CNTL_STAT_DMA_ENABLE_MASK &&
           (p->ecr & (ECR_DMA | ECR_SERVICE)) == ECR_DMA &&
           (mode == MODE_FIFO || mode == MODE_ECP) && !p->error) {
        bool input = p->dma_control &
                     R_MACE_ISA_PAR_CNTL_STAT_DIRECTION_MASK;
        bool due, last;
        uint8_t bit;

        if (!p->active) {
            if (!p->valid) {
                return;
            }
            if (!(p->valid & (1u << p->current))) {
                p->current ^= 1;
            }
            p->active = true;
            p->offset = 0;
            stop_pace(p);
        }
        /* Nothing on the cable never acknowledges a byte. */
        if (!input && (!attached(p) || p->out_num)) {
            stop_pace(p);
            return;
        }
        due = paced(p, FIELD_EX64(p->context[p->current],
                                  MACE_ISA_PAR_CONTEXT_A, LENGTH) + 1);
        /* Output leaves when its time is up; input fills as it arrives. */
        if ((!input && !due) || !dma_context(p) || !due) {
            return;
        }
        bit = 1u << p->current;
        last = FIELD_EX64(p->context[p->current], MACE_ISA_PAR_CONTEXT_A, LAST);
        p->valid &= ~bit;
        p->done |= bit;
        p->active = false;
        p->current ^= 1;
        if (last) {
            service(p);
        }
    }
    stop_pace(p);
}

static void port_due(void *opaque)
{
    run(opaque);
}

static void run(MACEParallel *p)
{
    flush(p);
    dma_run(p);
    check_service(p);
    update(p);
    if (receiving(p) && p->num < MACE_PARALLEL_FIFO) {
        qemu_chr_fe_accept_input(&p->chr);
    }
}

static int can_receive(void *opaque)
{
    MACEParallel *p = opaque;

    /* A stopped machine takes no input: it would write to guest memory. */
    return runstate_is_running() && receiving(p) ?
           MACE_PARALLEL_FIFO - p->num : 0;
}

static void receive(void *opaque, const uint8_t *buf, int size)
{
    MACEParallel *p = opaque;

    for (int i = 0; i < size; i++) {
        fifo_push(p, buf[i]);
    }
    dma_run(p);
    check_service(p);
    update(p);
}

/* An EPP cycle with no one to answer times out in the part. */
static uint8_t epp_read(MACEParallel *p, bool address)
{
    if (!address && p->num) {
        return fifo_pop(p);
    }
    p->epp_timeout = true;
    return 0xff;
}

static void epp_write(MACEParallel *p, bool address, uint8_t byte)
{
    if (!attached(p)) {
        p->epp_timeout = true;
    } else if (address) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-parallel: EPP address 0x%02x dropped\n", byte);
    } else {
        output(p, byte);
    }
}

static uint8_t register_read(MACEParallel *p, unsigned reg)
{
    unsigned mode = ECR_MODE(p->ecr);

    switch (reg) {
    case REG_DATA:
        /* Reversed lines that nobody drives are pulled up. */
        return (p->control & CONTROL_DIR) && mode != MODE_STANDARD &&
               mode != MODE_FIFO ? 0xff : p->data;
    case REG_STATUS:
        return (!attached(p) ? PORT_EMPTY :
                p->out_num ? PORT_READY & ~PORT_NBUSY : PORT_READY) |
               (p->epp_timeout ? PORT_TIMEOUT : 0);
    case REG_CONTROL:
        return p->control;
    case REG_EPP_ADDR ... REG_EPP_LAST:
        if (mode == MODE_EPP) {
            return epp_read(p, reg == REG_EPP_ADDR);
        }
        break;
    case REG_FIFO:
        if (mode == MODE_CONFIG) {
            return CONFIG_A;
        }
        if (mode >= MODE_FIFO && mode != MODE_EPP && p->num) {
            return fifo_pop(p);
        }
        break;
    case REG_CONFIG_B:
        if (mode == MODE_CONFIG) {
            return CONFIG_B;
        }
        break;
    case REG_ECR:
        return p->ecr | (fifo_level(p) ? 0 : ECR_EMPTY) |
               (fifo_level(p) == MACE_PARALLEL_FIFO ? ECR_FULL : 0);
    }
    qemu_log_mask(LOG_UNIMP,
                  "sgi-mace-parallel: read of register 0x%x in mode %u\n",
                  reg, mode);
    return 0;
}

static void register_write(MACEParallel *p, unsigned reg, uint8_t value)
{
    unsigned mode = ECR_MODE(p->ecr);
    uint8_t old;

    switch (reg) {
    case REG_DATA:
        if (mode == MODE_ECP) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-mace-parallel: ECP address 0x%02x dropped\n",
                          value);
            return;
        }
        p->data = value;
        return;
    case REG_STATUS:
        p->epp_timeout = false;
        return;
    case REG_CONTROL:
        old = p->control;
        p->control = value;
        if ((mode == MODE_STANDARD || mode == MODE_BYTE) &&
            !(old & CONTROL_STROBE) && (value & CONTROL_STROBE) &&
            (value & CONTROL_INIT) && !(value & CONTROL_DIR) && attached(p)) {
            output(p, p->data);
            if (value & CONTROL_ACKINT) {
                p->ack_due = true;
                flush(p);
            }
        }
        return;
    case REG_EPP_ADDR ... REG_EPP_LAST:
        if (mode == MODE_EPP) {
            epp_write(p, reg == REG_EPP_ADDR, value);
            return;
        }
        break;
    case REG_FIFO:
        if (mode == MODE_TEST) {
            fifo_push(p, value);
            return;
        }
        if (mode == MODE_FIFO ||
            (mode == MODE_ECP && !(p->control & CONTROL_DIR))) {
            output(p, value);
            return;
        }
        break;
    case REG_ECR:
        if (ECR_MODE(value) != mode) {
            stop_pace(p);
        }
        p->ecr = value & ~(ECR_EMPTY | ECR_FULL);
        if (ECR_MODE(value) <= MODE_BYTE) {
            p->head = p->num = 0;
        }
        return;
    }
    qemu_log_mask(LOG_UNIMP, "sgi-mace-parallel: write of 0x%02x to register "
                  "0x%x in mode %u\n", value, reg, mode);
}

static bool held_in_reset(MACEParallel *p)
{
    if (*p->ring_base & 1) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-mace-parallel: access while "
                      "external reset is asserted\n");
        return true;
    }
    return false;
}

static MemTxResult port_read(void *opaque, hwaddr offset, uint64_t *data,
                             unsigned size, MemTxAttrs attrs)
{
    MACEParallel *p = opaque;
    unsigned reg = offset >> 8;
    bool guest = sgi_crime_guest_access(attrs);

    *data = 0;
    if (held_in_reset(p)) {
        return MEMTX_OK;
    }
    /* A debugger must not take a byte from the FIFO or run the port. */
    if (!guest &&
        ((reg >= REG_EPP_ADDR && reg <= REG_EPP_LAST) ||
         (reg == REG_FIFO && ECR_MODE(p->ecr) != MODE_CONFIG))) {
        return MEMTX_OK;
    }
    *data = register_read(p, reg);
    if (guest) {
        run(p);
    }
    return MEMTX_OK;
}

static void port_write(void *opaque, hwaddr offset, uint64_t value,
                       unsigned size)
{
    MACEParallel *p = opaque;

    if (held_in_reset(p)) {
        return;
    }
    register_write(p, offset >> 8, value);
    run(p);
}

const MemoryRegionOps mace_parallel_port_ops = {
    .read_with_attrs = port_read,
    .write = port_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static uint64_t dma_read(void *opaque, hwaddr offset, unsigned size)
{
    MACEParallel *p = opaque;
    unsigned len;

    if (size == 8) {
        switch (offset) {
        case 0x00:
        case 0x08:
            return p->context[offset / 8];
        case 0x10:
            return p->dma_control |
                (p->valid & 1 ?
                 R_MACE_ISA_PAR_CNTL_STAT_CONTEXT_A_VALID_MASK : 0) |
                (p->valid & 2 ?
                 R_MACE_ISA_PAR_CNTL_STAT_CONTEXT_B_VALID_MASK : 0);
        case 0x18:
            len = FIELD_EX64(p->context[p->current], MACE_ISA_PAR_CONTEXT_A,
                             LENGTH) + 1;
            return FIELD_DP64(0, MACE_ISA_PAR_DIAGNOSTIC, COUNTER,
                              p->active ? len - p->offset : 0) |
                   (p->active ?
                    R_MACE_ISA_PAR_DIAGNOSTIC_CONTEXT_ACTIVE_MASK : 0) |
                   p->current;
        }
    }
    qemu_log_mask(LOG_UNIMP, "sgi-mace-parallel: DMA read at 0x%" HWADDR_PRIx
                  " size %u\n", offset, size);
    return 0;
}

/* Bits 0 and 1 are the done bits, 2 and 3 mark those a status read returned. */
static void drop_done(MACEParallel *p, unsigned contexts)
{
    p->done &= ~(contexts | contexts << 2);
}

static void channel_reset(MACEParallel *p)
{
    p->valid = p->done = p->current = 0;
    p->active = p->error = p->request = false;
    p->offset = 0;
    p->head = p->num = 0;
    stop_pace(p);
}

static void dma_write(void *opaque, hwaddr offset, uint64_t value,
                      unsigned size)
{
    MACEParallel *p = opaque;
    unsigned i = offset / 8;

    if (size != 8 || offset > 0x10) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-parallel: DMA write at 0x%"
                      HWADDR_PRIx " size %u\n", offset, size);
        return;
    }
    if (offset == 0x10) {
        if ((value ^ p->dma_control) &
            R_MACE_ISA_PAR_CNTL_STAT_DIRECTION_MASK) {
            stop_pace(p);
        }
        p->dma_control = value & (R_MACE_ISA_PAR_CNTL_STAT_RESET_MASK |
                                  R_MACE_ISA_PAR_CNTL_STAT_DMA_ENABLE_MASK |
                                  R_MACE_ISA_PAR_CNTL_STAT_DIRECTION_MASK);
        if (p->dma_control & R_MACE_ISA_PAR_CNTL_STAT_RESET_MASK) {
            channel_reset(p);
        }
    } else {
        /* The diagnostic expects a context to read back, reset or not. */
        p->context[i] = value;
        if (i == p->current) {
            p->active = false;
        }
        if (!(p->dma_control & R_MACE_ISA_PAR_CNTL_STAT_RESET_MASK)) {
            /* The spec's example leaves a context unused by zeroing it. */
            p->valid = value ? p->valid | (1u << i) : p->valid & ~(1u << i);
            drop_done(p, 1u << i);
        }
    }
    run(p);
}

const MemoryRegionOps mace_parallel_dma_ops = {
    .read = dma_read,
    .write = dma_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
};

void mace_parallel_status_read(MACEParallel *p)
{
    p->done |= (p->done & 3) << 2;
}

void mace_parallel_mask_write(MACEParallel *p, uint32_t mask)
{
    unsigned wanted = (mask / MACE_PARALLEL_STATUS_DONE_A) & 3;

    /* IRIX unmasks only what it waits for: the other, once read, is handled. */
    if (wanted == 1 || wanted == 2) {
        drop_done(p, (p->done >> 2) & ~wanted);
        update(p);
    }
}

void mace_parallel_ack(MACEParallel *p, uint32_t value)
{
    if (!(value & MACE_PARALLEL_STATUS_IRQ)) {
        /* A job's end: IRIX clears this after taking the done bits. */
        if (p->request && !p->valid) {
            drop_done(p, p->done >> 2);
        }
        p->request = false;
    }
    update(p);
}

void mace_parallel_isa_reset(MACEParallel *p)
{
    p->data = 0;
    p->control = CONTROL_RESET;
    p->ecr = 0;
    p->epp_timeout = false;
    p->head = p->num = 0;
    p->out_num = 0;
    p->ack_due = false;
    stop_pace(p);
}

void mace_parallel_reset(MACEParallel *p)
{
    g_clear_handle_id(&p->watch, g_source_remove);
    memset(p->context, 0, sizeof(p->context));
    channel_reset(p);
    mace_parallel_isa_reset(p);
    p->dma_control = R_MACE_ISA_PAR_CNTL_STAT_RESET_MASK;
}

static void backend_event(void *opaque, QEMUChrEvent event)
{
    MACEParallel *p = opaque;

    if (event == CHR_EVENT_OPENED) {
        p->lost_logged = false;
        if (runstate_is_running()) {
            run(p);
        }
    } else if (event == CHR_EVENT_CLOSED) {
        /* This can arrive from inside a write: do not move data here. */
        g_clear_handle_id(&p->watch, g_source_remove);
        if (p->out_num) {
            lost(p);
        }
        p->out_num = 0;
        p->ack_due = false;
        update(p);
    }
}

static int backend_change(void *opaque);

static void set_handlers(MACEParallel *p)
{
    qemu_chr_fe_set_handlers(&p->chr, can_receive, receive, backend_event,
                             backend_change, p, NULL, true);
}

static int backend_change(void *opaque)
{
    MACEParallel *p = opaque;

    g_clear_handle_id(&p->watch, g_source_remove);
    set_handlers(p);
    if (runstate_is_running()) {
        run(p);
    }
    return 0;
}

/* A transfer held at migration has no watch here, and may get no access. */
static void vm_state_change(void *opaque, bool running, RunState state)
{
    if (running) {
        run(opaque);
    }
}

void mace_parallel_realize(MACEParallel *p)
{
    p->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, port_due, p);
    set_handlers(p);
    p->vm_handler = qemu_add_vm_change_state_handler(vm_state_change, p);
}

void mace_parallel_unrealize(MACEParallel *p)
{
    g_clear_handle_id(&p->watch, g_source_remove);
    qemu_del_vm_change_state_handler(p->vm_handler);
    qemu_chr_fe_set_handlers(&p->chr, NULL, NULL, NULL, NULL, NULL, NULL,
                             true);
    timer_free(p->timer);
}

static int post_load(void *opaque, int version_id)
{
    MACEParallel *p = opaque;

    if (p->head < MACE_PARALLEL_FIFO && p->num <= MACE_PARALLEL_FIFO &&
        p->out_num <= MACE_PARALLEL_FIFO && p->current < 2 &&
        p->valid <= 3 && p->offset <= 4096) {
        return 0;
    }
    /* The device outlives a refused load: leave nothing to overrun. */
    p->head = p->num = p->out_num = p->current = p->offset = p->valid = 0;
    return -EINVAL;
}

const VMStateDescription vmstate_mace_parallel = {
    .name = "sgi-mace-parallel",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(data, MACEParallel),
        VMSTATE_UINT8(control, MACEParallel),
        VMSTATE_UINT8(ecr, MACEParallel),
        VMSTATE_BOOL(epp_timeout, MACEParallel),
        VMSTATE_BOOL(request, MACEParallel),
        VMSTATE_UINT8_ARRAY(fifo, MACEParallel, MACE_PARALLEL_FIFO),
        VMSTATE_UINT8(head, MACEParallel),
        VMSTATE_UINT8(num, MACEParallel),
        VMSTATE_UINT8_ARRAY(out, MACEParallel, MACE_PARALLEL_FIFO),
        VMSTATE_UINT8(out_num, MACEParallel),
        VMSTATE_BOOL(ack_due, MACEParallel),
        VMSTATE_UINT64_ARRAY(context, MACEParallel, 2),
        VMSTATE_UINT8(dma_control, MACEParallel),
        VMSTATE_UINT8(valid, MACEParallel),
        VMSTATE_UINT8(done, MACEParallel),
        VMSTATE_UINT8(current, MACEParallel),
        VMSTATE_BOOL(active, MACEParallel),
        VMSTATE_BOOL(error, MACEParallel),
        VMSTATE_UINT16(offset, MACEParallel),
        VMSTATE_INT64(due, MACEParallel),
        VMSTATE_END_OF_LIST()
    },
};
