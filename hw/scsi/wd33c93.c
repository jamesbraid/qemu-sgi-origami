/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * WD33C93A SCSI initiator; contract in hardware/wd33c93.rst. Select-and-
 * Transfer or Transfer Info steps the target's bus phases.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/irq.h"
#include "hw/core/qdev.h"
#include "hw/core/resettable.h"
#include "hw/scsi/scsi.h"
#include "hw/scsi/sgi-scsi-cd.h"
#include "hw/scsi/wd33c93.h"
#include "migration/blocker.h"
#include "migration/vmstate.h"
#include "scsi/utils.h"
#include "trace.h"

#define PORT_ADDRESS     2
#define PORT_DATA        6
#define PORT_SIZE        8

enum {
    R_OWN_ID = 0x00, R_CONTROL = 0x01, R_TIMEOUT = 0x02, R_CDB = 0x03,
    R_LUN = 0x0f, R_PHASE = 0x10, R_SYNC = 0x11, R_COUNT = 0x12,
    R_DEST = 0x15, R_SOURCE = 0x16, R_STATUS = 0x17, R_COMMAND = 0x18,
    R_DATA = 0x19, R_QUEUE_TAG = 0x1a,
    NUM_REGS = R_DATA,
};

#define AUX_INT  0x80
#define AUX_LCI  0x40
#define AUX_BSY  0x20
#define AUX_CIP  0x10
#define AUX_PE   0x02
#define AUX_DBR  0x01

#define OWN_ID_EAF     0x08
#define OWN_ID_RAF     0x20
#define REVISION_A     9
#define CONTROL_EDI    0x08
#define DEST_DPD       0x40
#define SOURCE_ER      0x80

enum {
    CMD_RESET = 0x00, CMD_ABORT, CMD_ASSERT_ATN, CMD_NEGATE_ACK,
    CMD_DISCONNECT, CMD_SELECT_ATN = 0x06, CMD_SELECT, CMD_SAT_ATN,
    CMD_SAT, CMD_TRANSFER_INFO = 0x20,
};

/* Status codes (data sheet 6.2.19); the low bits of some are an MCI phase. */
#define ST_RESET          0x00
#define ST_SELECTED       0x11
#define ST_SAT_DONE       0x16
#define ST_TRANSFER_DONE  0x18
#define ST_PAUSED         0x20
#define ST_SELECT_ABORT   0x22
#define ST_ABORTED        0x28
#define ST_INVALID        0x40
#define ST_DISCONNECT_BAD 0x41
#define ST_TIMEOUT        0x42
#define ST_UNEXPECTED     0x48
#define ST_DISCONNECTED   0x85
#define ST_REQUEST        0x88

/* The phases a target presents, as the chip's MCI codes. */
enum {
    PH_DOUT = 0, PH_DIN = 1, PH_CMD = 2, PH_STATUS = 3, PH_MSGOUT = 6,
    PH_MSGIN = 7, PH_NONE = 8,
};

enum { OP_NONE, OP_SAT, OP_TI, OP_TI_WAIT };

#define CP_SELECTED      0x10
#define CP_IDENTIFIED    0x20
#define CP_CMD_BASE      0x30
#define CP_DATA_DONE     0x46
#define CP_STATUS_DONE   0x50
#define CP_COMPLETE      0x60

struct WD33C93State {
    SysBusDevice parent_obj;

    MemoryRegion io;
    SCSIBus bus;
    qemu_irq irq;
    WD33C93DMAFunc dma;
    void *dma_opaque;

    uint8_t regs[NUM_REGS];
    uint8_t index;
    uint8_t aux;
    uint8_t next_status;
    bool advanced;
    uint8_t op;
    bool connected;
    bool selecting;
    bool atn;
    bool dma_wait;
    uint8_t phase;
    uint8_t ti_phase;
    uint8_t target;
    uint8_t buf[16];
    uint32_t xlen;
    uint32_t xpos;
    uint32_t ti_left;
    uint8_t *xbuf;
    SCSIRequest *req;
    bool advancing;
    bool again;
    /* Byte lanes whose accesses were logged, by direction: once each. */
    uint8_t lane_logged[2];
    /* Commands and registers the model drops that were logged, one bit each. */
    uint64_t unimp_logged;
    Error *migration_blocker;
};

static void wd_advance(WD33C93State *s);

/* Log once per device what the guest used and the model leaves out. */
static void wd_unimp_once(WD33C93State *s, unsigned key, const char *what,
                          unsigned id)
{
    if (!(s->unimp_logged & BIT_ULL(key))) {
        s->unimp_logged |= BIT_ULL(key);
        qemu_log_mask(LOG_UNIMP, "wd33c93: %s 0x%02x is not modelled\n", what,
                      id);
    }
}

static bool phase_is_in(uint8_t phase)
{
    return phase == PH_DIN || phase == PH_STATUS || phase == PH_MSGIN;
}

static uint32_t wd_count(WD33C93State *s)
{
    return s->regs[R_COUNT] << 16 | s->regs[R_COUNT + 1] << 8 |
           s->regs[R_COUNT + 2];
}

static void wd_set_count(WD33C93State *s, uint32_t count)
{
    s->regs[R_COUNT] = count >> 16;
    s->regs[R_COUNT + 1] = count >> 8;
    s->regs[R_COUNT + 2] = count;
}

static void wd_set_irq(WD33C93State *s)
{
    qemu_set_irq(s->irq, !!(s->aux & AUX_INT));
}

/* A command ended: show its status, which holds until it is read. */
static void wd_raise(WD33C93State *s, uint8_t status)
{
    trace_wd33c93_interrupt(status);
    s->regs[R_STATUS] = status;
    s->aux = (s->aux & ~(AUX_BSY | AUX_CIP | AUX_DBR)) | AUX_INT;
    s->op = OP_NONE;
    wd_set_irq(s);
}

static uint8_t wd_read_status(WD33C93State *s)
{
    uint8_t status = s->regs[R_STATUS];

    s->aux &= ~AUX_INT;
    wd_set_irq(s);
    if (s->next_status) {
        uint8_t next = s->next_status;

        s->next_status = 0;
        wd_raise(s, next);
    }
    return status;
}

/* A request in flight cannot be migrated: hold migration off meanwhile. */
static void wd_block_migration(WD33C93State *s)
{
    Error *err = NULL;

    if (s->migration_blocker) {
        return;
    }
    error_setg(&s->migration_blocker, "wd33c93: a SCSI request is in flight");
    if (migrate_add_blocker(&s->migration_blocker, &err) < 0) {
        /* A migration already runs; pre_save refuses it if it gets here. */
        error_free(err);
    }
}

static void wd_unblock_migration(WD33C93State *s)
{
    if (s->migration_blocker) {
        migrate_del_blocker(&s->migration_blocker);
    }
}

/* The bus goes free: the target is gone and any request with it. */
static void wd_release(WD33C93State *s, bool cancel)
{
    if (s->req) {
        if (cancel) {
            scsi_req_cancel(s->req);
        }
        scsi_req_unref(s->req);
        s->req = NULL;
        wd_unblock_migration(s);
    }
    s->connected = false;
    s->selecting = false;
    s->atn = false;
    s->dma_wait = false;
    s->phase = PH_NONE;
    s->xbuf = NULL;
}

static void wd_present(WD33C93State *s, uint8_t phase, uint8_t *buf,
                       uint32_t len)
{
    s->phase = phase;
    s->xbuf = buf;
    s->xlen = len;
    s->xpos = 0;
    wd_advance(s);
}

/* The target has had everything it asked for in this phase. */
static void wd_start_request(WD33C93State *s)
{
    uint8_t lun = s->regs[R_LUN] & 7;
    SCSIDevice *dev = scsi_device_find(&s->bus, 0, s->target, lun);
    int32_t xfer;

    if (!dev) {
        wd_release(s, false);
        wd_raise(s, ST_DISCONNECT_BAD);
        return;
    }
    s->req = scsi_req_new(dev, 0, lun, s->buf, s->xpos, s);
    wd_block_migration(s);
    xfer = scsi_req_enqueue(s->req);
    if (xfer) {
        scsi_req_continue(s->req);
    }
}

static void wd_phase_done(WD33C93State *s)
{
    uint8_t phase = s->phase;

    s->phase = PH_NONE;
    switch (phase) {
    case PH_MSGOUT:
        wd_present(s, PH_CMD, s->buf, sizeof(s->buf));
        break;
    case PH_CMD:
        wd_start_request(s);
        break;
    case PH_DIN:
    case PH_DOUT:
        scsi_req_continue(s->req);
        break;
    case PH_STATUS:
        s->buf[0] = 0;
        wd_present(s, PH_MSGIN, s->buf, 1);
        break;
    case PH_MSGIN:
        wd_release(s, false);
        break;
    }
}

static void wd_unexpected(WD33C93State *s)
{
    wd_raise(s, ST_UNEXPECTED | s->phase);
}

static uint32_t wd_dma(WD33C93State *s, uint32_t len)
{
    return s->dma ? s->dma(s->dma_opaque, s->xbuf + s->xpos, len,
                           s->phase == PH_DIN) : 0;
}

static uint32_t wd_cdb_len(WD33C93State *s)
{
    switch (s->regs[R_CDB] >> 5) {
    case 0:
        return 6;
    case 1:
        return 10;
    case 5:
        return 12;
    default:
        return s->advanced && (s->regs[R_OWN_ID] & 15) ?
               MIN(s->regs[R_OWN_ID] & 15, 12) : 6;
    }
}

/* Select-and-Transfer: act on the phase the target is presenting. */
static void wd_sat(WD33C93State *s)
{
    uint32_t count = wd_count(s);
    uint32_t len, n, moved;
    bool wrong_way;

    switch (s->phase) {
    case PH_MSGOUT:
        s->buf[0] = 0x80 | (s->regs[R_SOURCE] & SOURCE_ER ? 0x40 : 0) |
                    (s->regs[R_LUN] & 7);
        s->regs[R_PHASE] = CP_IDENTIFIED;
        wd_phase_done(s);
        break;
    case PH_CMD:
        len = wd_cdb_len(s);
        memcpy(s->buf, &s->regs[R_CDB], len);
        s->xpos = len;
        s->regs[R_PHASE] = CP_CMD_BASE + len;
        wd_phase_done(s);
        break;
    case PH_DIN:
    case PH_DOUT:
        wrong_way = s->advanced &&
                    !!(s->regs[R_DEST] & DEST_DPD) != (s->phase == PH_DIN);
        if (!count || wrong_way) {
            wd_unexpected(s);
            break;
        }
        n = MIN(count, s->xlen - s->xpos);
        moved = wd_dma(s, n);
        s->xpos += moved;
        wd_set_count(s, count - moved);
        if (count == moved) {
            s->regs[R_PHASE] = CP_DATA_DONE;
        }
        if (moved < n) {
            s->dma_wait = true;
        } else if (s->xpos == s->xlen) {
            wd_phase_done(s);
        } else {
            wd_unexpected(s);
        }
        break;
    case PH_STATUS:
        if (count && s->regs[R_PHASE] != CP_DATA_DONE) {
            wd_unexpected(s);
            break;
        }
        s->regs[R_LUN] = s->buf[0];
        s->regs[R_PHASE] = CP_STATUS_DONE;
        wd_phase_done(s);
        break;
    case PH_MSGIN:
        s->regs[R_PHASE] = CP_COMPLETE;
        wd_phase_done(s);
        if (!(s->regs[R_CONTROL] & CONTROL_EDI)) {
            s->next_status = ST_DISCONNECTED;
        }
        wd_raise(s, ST_SAT_DONE);
        break;
    default:
        wd_unexpected(s);
    }
}

/* A Transfer Info has moved all it was asked to. */
static void wd_ti_complete(WD33C93State *s)
{
    s->aux &= ~AUX_DBR;
    if (s->phase == PH_MSGIN) {
        wd_raise(s, ST_PAUSED);
    } else if (s->phase == PH_CMD || s->phase == PH_MSGOUT ||
               s->xpos == s->xlen) {
        s->op = OP_TI_WAIT;
        wd_phase_done(s);
    } else {
        wd_raise(s, ST_TRANSFER_DONE | s->phase);
    }
}

/* @moved bytes went between the host and the phase's buffer. */
static void wd_ti_account(WD33C93State *s, uint32_t moved)
{
    uint32_t count = wd_count(s);

    s->xpos += moved;
    s->ti_left -= moved;
    if (count) {
        wd_set_count(s, count - MIN(moved, count));
    }
    if (!s->ti_left) {
        wd_ti_complete(s);
    } else if (s->xpos == s->xlen) {
        s->aux &= ~AUX_DBR;
        wd_phase_done(s);
    }
}

static void wd_ti(WD33C93State *s)
{
    if (s->ti_phase != PH_NONE && s->phase != s->ti_phase) {
        wd_unexpected(s);
        return;
    }
    s->ti_phase = s->phase;
    if ((s->phase == PH_DIN || s->phase == PH_DOUT) &&
        (s->regs[R_CONTROL] >> 5)) {
        uint32_t n = MIN(s->ti_left, s->xlen - s->xpos);
        uint32_t moved = wd_dma(s, n);

        if (moved < n) {
            s->dma_wait = true;
        }
        wd_ti_account(s, moved);
        return;
    }
    s->aux |= AUX_DBR;
}

static void wd_step(WD33C93State *s)
{
    if (s->phase == PH_NONE) {
        return;
    }
    switch (s->op) {
    case OP_SAT:
        wd_sat(s);
        break;
    case OP_TI:
        wd_ti(s);
        break;
    case OP_TI_WAIT:
        wd_raise(s, ST_TRANSFER_DONE | s->phase);
        break;
    }
}

/* Steps nest through the target's callbacks: run them one at a time. */
static void wd_advance(WD33C93State *s)
{
    if (s->advancing) {
        s->again = true;
        return;
    }
    s->advancing = true;
    do {
        s->again = false;
        wd_step(s);
    } while (s->again);
    s->advancing = false;
}

static void wd_transfer_data(SCSIRequest *req, uint32_t len)
{
    WD33C93State *s = container_of(req->bus, WD33C93State, bus);

    if (req == s->req) {
        wd_present(s, req->cmd.mode == SCSI_XFER_TO_DEV ? PH_DOUT : PH_DIN,
                   scsi_req_get_buf(req), len);
    }
}

static void wd_complete(SCSIRequest *req, size_t resid)
{
    WD33C93State *s = container_of(req->bus, WD33C93State, bus);

    sgi_scsi_cd_command_done(req);
    if (req == s->req) {
        s->buf[0] = req->status;
        wd_present(s, PH_STATUS, s->buf, 1);
    }
}

static const struct SCSIBusInfo wd_scsi_info = {
    .tcq = false,
    .max_target = 7,
    .max_lun = 7,
    .transfer_data = wd_transfer_data,
    .complete = wd_complete,
};

static void wd_hard_reset(WD33C93State *s)
{
    wd_release(s, true);
    s->op = OP_NONE;
    s->next_status = 0;
    s->advanced = false;
    s->regs[R_OWN_ID] = 0;
    /* ER, ES and DSP clear; bits 3:0 are not affected. */
    s->regs[R_SOURCE] &= 0x1f;
    s->aux = 0;
    wd_raise(s, ST_RESET);
}

static void wd_reset_command(WD33C93State *s)
{
    wd_release(s, true);
    s->next_status = 0;
    memset(&s->regs[R_CONTROL], 0, R_COMMAND + 1 - R_CONTROL);
    s->advanced = s->regs[R_OWN_ID] & OWN_ID_EAF;
    /* Index 3 reads the revision after a Reset with own ID bit 5 set. */
    s->regs[R_CDB] = (s->regs[R_OWN_ID] & OWN_ID_RAF) ? REVISION_A : 0;
    s->aux = 0;
    wd_raise(s, s->advanced ? 1 : ST_RESET);
}

static void wd_select(WD33C93State *s, bool atn, bool transfer)
{
    uint8_t id = s->regs[R_DEST] & 7;

    if (s->connected || s->op != OP_NONE) {
        wd_raise(s, ST_INVALID);
        return;
    }
    s->aux |= AUX_BSY;
    if (!scsi_device_find(&s->bus, 0, id, 0)) {
        s->regs[R_PHASE] = 0;
        if (s->regs[R_TIMEOUT]) {
            wd_raise(s, ST_TIMEOUT);
        } else {
            s->selecting = true;
        }
        return;
    }
    s->connected = true;
    s->target = id;
    s->atn = atn;
    s->regs[R_PHASE] = CP_SELECTED;
    s->op = transfer ? OP_SAT : OP_NONE;
    wd_present(s, atn ? PH_MSGOUT : PH_CMD, s->buf, sizeof(s->buf));
    if (!transfer) {
        s->next_status = ST_REQUEST | s->phase;
        wd_raise(s, ST_SELECTED);
    }
}

static void wd_abort(WD33C93State *s)
{
    uint8_t phase = s->phase;

    if (s->connected) {
        if (s->req) {
            scsi_req_cancel(s->req);
            scsi_req_unref(s->req);
            s->req = NULL;
            wd_unblock_migration(s);
        }
        s->phase = PH_NONE;
        s->dma_wait = false;
        wd_raise(s, phase < 8 ? ST_ABORTED | phase : ST_PAUSED);
    } else {
        s->selecting = false;
        wd_raise(s, ST_SELECT_ABORT);
    }
}

static void wd_command(WD33C93State *s, uint8_t val)
{
    uint8_t cmd = val & 0x7f;

    trace_wd33c93_command(val);
    s->regs[R_COMMAND] = val;
    if (s->aux & (AUX_INT | AUX_CIP)) {
        s->aux |= AUX_LCI;
        return;
    }
    s->aux &= ~(AUX_LCI | AUX_PE);
    switch (cmd) {
    case CMD_RESET:
        wd_reset_command(s);
        break;
    case CMD_ABORT:
        wd_abort(s);
        break;
    case CMD_ASSERT_ATN:
        wd_unimp_once(s, cmd, "command", cmd);
        break;
    case CMD_NEGATE_ACK:
        if (s->connected && s->phase == PH_MSGIN && s->xpos == s->xlen) {
            wd_phase_done(s);
            wd_raise(s, ST_DISCONNECTED);
        }
        break;
    case CMD_DISCONNECT:
        wd_release(s, true);
        s->op = OP_NONE;
        s->aux &= ~AUX_BSY;
        break;
    case CMD_SELECT_ATN:
    case CMD_SELECT:
        wd_select(s, cmd == CMD_SELECT_ATN, false);
        break;
    case CMD_SAT_ATN:
    case CMD_SAT:
        if (s->connected && s->op == OP_NONE) {
            s->aux |= AUX_BSY;
            s->op = OP_SAT;
            wd_advance(s);
        } else {
            wd_select(s, cmd == CMD_SAT_ATN, true);
        }
        break;
    case CMD_TRANSFER_INFO:
        if (!s->connected || s->op != OP_NONE) {
            wd_raise(s, ST_INVALID);
            break;
        }
        s->aux |= AUX_BSY;
        s->op = OP_TI;
        s->ti_phase = PH_NONE;
        s->ti_left = val & 0x80 || !wd_count(s) ? 1 : wd_count(s);
        wd_advance(s);
        break;
    default:
        wd_unimp_once(s, MIN(cmd, CMD_TRANSFER_INFO + 1), "command", cmd);
        wd_raise(s, ST_INVALID);
    }
}

static uint8_t wd_data_read(WD33C93State *s)
{
    uint8_t v = 0;

    if (s->op == OP_TI && (s->aux & AUX_DBR) && phase_is_in(s->phase)) {
        v = s->xbuf[s->xpos];
        wd_ti_account(s, 1);
    }
    return v;
}

static void wd_data_write(WD33C93State *s, uint8_t v)
{
    if (s->op == OP_TI && (s->aux & AUX_DBR) && !phase_is_in(s->phase)) {
        s->xbuf[s->xpos] = v;
        wd_ti_account(s, 1);
    }
}

static uint8_t wd_reg_read(WD33C93State *s)
{
    uint8_t idx = s->index;
    uint8_t v;

    switch (idx) {
    case R_STATUS:
        v = wd_read_status(s);
        break;
    case R_DATA:
        v = wd_data_read(s);
        break;
    default:
        if (idx > R_DATA) {
            wd_unimp_once(s, CMD_TRANSFER_INFO + 2 + idx - R_QUEUE_TAG,
                          "register", idx);
        }
        v = idx < NUM_REGS ? s->regs[idx] : 0xff;
    }
    if (idx != R_COMMAND && idx != R_DATA) {
        s->index = (idx + 1) & 0x1f;
    }
    trace_wd33c93_register(false, idx, v);
    return v;
}

static void wd_reg_write(WD33C93State *s, uint8_t v)
{
    uint8_t idx = s->index;

    trace_wd33c93_register(true, idx, v);
    if (idx == R_COMMAND) {
        wd_command(s, v);
    } else if (idx == R_DATA) {
        wd_data_write(s, v);
    } else if (idx < R_STATUS) {
        s->regs[idx] = v;
    } else if (idx > R_DATA) {
        wd_unimp_once(s, CMD_TRANSFER_INFO + 2 + idx - R_QUEUE_TAG,
                      "register", idx);
    }
    if (idx != R_COMMAND && idx != R_DATA) {
        s->index = (idx + 1) & 0x1f;
    }
}

static uint64_t wd_io_read(void *opaque, hwaddr addr, unsigned size)
{
    WD33C93State *s = opaque;

    switch (addr) {
    case PORT_ADDRESS:
        return s->aux;
    case PORT_DATA:
        return wd_reg_read(s);
    }
    if (!(s->lane_logged[0] & BIT(addr))) {
        s->lane_logged[0] |= BIT(addr);
        qemu_log_mask(LOG_GUEST_ERROR, "wd33c93: read of unmodelled byte lane "
                      "%" HWADDR_PRIx "\n", addr);
    }
    return 0;
}

static void wd_io_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    WD33C93State *s = opaque;

    switch (addr) {
    case PORT_ADDRESS:
        s->index = val & 0x1f;
        return;
    case PORT_DATA:
        wd_reg_write(s, val);
        return;
    }
    if (!(s->lane_logged[1] & BIT(addr))) {
        s->lane_logged[1] |= BIT(addr);
        qemu_log_mask(LOG_GUEST_ERROR, "wd33c93: write to unmodelled byte lane "
                      "%" HWADDR_PRIx "\n", addr);
    }
}

static const MemoryRegionOps wd_io_ops = {
    .read = wd_io_read,
    .write = wd_io_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 1 },
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static void wd_gpio(void *opaque, int line, int level)
{
    WD33C93State *s = opaque;

    if (line == WD33C93_GPIO_RESET) {
        if (level) {
            wd_hard_reset(s);
        }
    } else if (level && s->dma_wait) {
        s->dma_wait = false;
        wd_advance(s);
    }
}

void wd33c93_set_dma(WD33C93State *s, WD33C93DMAFunc fn, void *opaque)
{
    s->dma = fn;
    s->dma_opaque = opaque;
}

static void wd_reset_hold(Object *obj, ResetType type)
{
    WD33C93State *s = WD33C93(obj);

    wd_hard_reset(s);
    sgi_scsi_cd_adapter_reset(DEVICE(s));
}

static void wd_realize(DeviceState *dev, Error **errp)
{
    WD33C93State *s = WD33C93(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    memory_region_init_io(&s->io, OBJECT(dev), &wd_io_ops, s, "wd33c93",
                          PORT_SIZE);
    sysbus_init_mmio(sbd, &s->io);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_in(dev, wd_gpio, 2);
    scsi_bus_init_named(&s->bus, sizeof(s->bus), dev, &wd_scsi_info, "scsi.0");
}

static bool wd_pre_save(void *opaque, Error **errp)
{
    WD33C93State *s = opaque;

    if (s->req) {
        error_setg(errp, "wd33c93: cannot migrate with a SCSI request in "
                   "flight");
        return false;
    }
    return true;
}

static int wd_post_load(void *opaque, int version_id)
{
    WD33C93State *s = opaque;

    s->xbuf = s->phase == PH_NONE ? NULL : s->buf;
    wd_set_irq(s);
    return 0;
}

static const VMStateDescription vmstate_wd33c93 = {
    .name = "wd33c93",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = wd_pre_save,
    .post_load = wd_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(regs, WD33C93State, NUM_REGS),
        VMSTATE_UINT8(index, WD33C93State),
        VMSTATE_UINT8(aux, WD33C93State),
        VMSTATE_UINT8(next_status, WD33C93State),
        VMSTATE_BOOL(advanced, WD33C93State),
        VMSTATE_UINT8(op, WD33C93State),
        VMSTATE_BOOL(connected, WD33C93State),
        VMSTATE_BOOL(selecting, WD33C93State),
        VMSTATE_BOOL(atn, WD33C93State),
        VMSTATE_BOOL(dma_wait, WD33C93State),
        VMSTATE_UINT8(phase, WD33C93State),
        VMSTATE_UINT8(ti_phase, WD33C93State),
        VMSTATE_UINT8(target, WD33C93State),
        VMSTATE_UINT8_ARRAY(buf, WD33C93State, 16),
        VMSTATE_UINT32(xlen, WD33C93State),
        VMSTATE_UINT32(xpos, WD33C93State),
        VMSTATE_UINT32(ti_left, WD33C93State),
        VMSTATE_END_OF_LIST()
    },
};

static void wd_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = wd_realize;
    dc->vmsd = &vmstate_wd33c93;
    dc->desc = "WD33C93A SCSI controller";
    dc->user_creatable = false;
    rc->phases.hold = wd_reset_hold;
}

static const TypeInfo wd_types[] = {
    {
        .name = TYPE_WD33C93,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(WD33C93State),
        .class_init = wd_class_init,
    },
};

DEFINE_TYPES(wd_types)
