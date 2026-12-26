/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * Adaptec AIC-7880 PCI SCSI controller, isolated initiator experiment.
 *
 * The downloaded sequencer controls selection, command delivery, status,
 * and Command Complete. This subset accepts one asynchronous narrow command
 * at a time. Paused host PIO supports manual DATA and status exchanges.
 * Isolated qtest peer events exercise disconnect/reselection; targets stay
 * connected. Host command PIO and target mode are unsupported.
 * Reset values transferred from the AIC-7870 manual are provisional.
 * The O2 qtest policy selects its sibling's BAR1 size and SWINT gating.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/cutils.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "hw/pci/pci_device.h"
#include "hw/core/resettable.h"
#include "hw/core/qdev-properties.h"
#include "hw/scsi/scsi.h"
#include "hw/scsi/aic7880.h"
#include "hw/scsi/sgi-scsi-cd.h"
#include "hw/mips/sgi/regs/aic7880.h"
#include "hw/mips/sgi/regs/aic7880_limits.h"
#include "scsi/constants.h"
#include "scsi/utils.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "system/qtest.h"
#include "trace.h"

#define TYPE_AIC7880 "aic7880"
OBJECT_DECLARE_SIMPLE_TYPE(AIC7880State, AIC7880)

#define AIC_REG_SPACE AIC7880_LIMITS_REGISTER_BLOCK_BYTES
#define AIC_SEQ_INSNS AIC7880_LIMITS_SEQUENCER_WORDS
#define AIC_SEQ_BYTES (AIC_SEQ_INSNS * AIC7880_LIMITS_SEQUENCER_WORD_BYTES)
#define AIC_SEQ_WORK_BUDGET 256
#define AIC_SEQ_HISTORY 128
#define AIC_SCB_PAGES AIC7880_LIMITS_SCB_PAGES_INTERNAL
#define AIC_SCB_EXTERNAL_PAGES AIC7880_LIMITS_SCB_PAGES_EXTERNAL_MAX
#define AIC_SCB_PAGE_BYTES AIC7880_LIMITS_SCB_PAGE_BYTES

/* SCSI-2 message codes. */
enum {
    MSG_COMMAND_COMPLETE = 0x00,
    MSG_EXTENDED = 0x01,
    MSG_SAVE_DATA_POINTER = 0x02,
    MSG_DISCONNECT = 0x04,
    MSG_INITIATOR_ERROR = 0x05,
    MSG_ABORT = 0x06,
    MSG_REJECT = 0x07,
    MSG_NOP = 0x08,
    MSG_PARITY_ERROR = 0x09,
    MSG_BUS_DEVICE_RESET = 0x0c,
    MSG_ABORT_TAG = 0x0d,
    MSG_CLEAR_QUEUE = 0x0e,
    MSG_SIMPLE_TAG = 0x20,
    MSG_HEAD_TAG = 0x21,
    MSG_ORDERED_TAG = 0x22,
    MSG_IDENTIFY = 0x80,
};

enum {
    EXT_SDTR = 0x01,
    EXT_WDTR = 0x03,
};

/* Ultra period factor (50 ns) and the sibling's largest offset. */
#define AIC_SYNC_PERIOD_MIN 0x0c
#define AIC_SYNC_OFFSET_MAX 0x0f

#define AIC_SENSE_LEN 18

/* What the target does once the current message exchange ends. */
enum {
    AIC_NEXT_COMMAND,
    AIC_NEXT_RECONNECT,         /* carry on with s->reconnect */
    AIC_NEXT_DATA,              /* carry on with s->req */
    AIC_NEXT_STATUS_DONE,       /* send COMMAND COMPLETE */
    AIC_NEXT_BUS_FREE,          /* COMMAND COMPLETE is out */
    AIC_NEXT_DISCONNECT,        /* send, or end, DISCONNECT */
};

/* A command whose target has left the bus, or is busy with messages. */
typedef struct AICNexus {
    SCSIRequest *req;           /* NULL once complete */
    uint8_t status;
    uint8_t sense_len;
    uint8_t sense[AIC_SENSE_LEN];
    uint8_t target;
    uint8_t lun;
    bool tagged;
    uint8_t tag;
    uint32_t data_len;          /* target data waiting for a reconnection */
    bool data_ready;
    bool in_data;               /* attention took it out of a data phase */
    bool complete;
    bool aborted;
    QTAILQ_ENTRY(AICNexus) next;
} AICNexus;

/* SCSISIGI values of the bus phases the model drives. */
#define SCSI_SIG_COMMAND (R_AIC7880_SCSISIGI_CDI_MASK | \
                          R_AIC7880_SCSISIGI_BSYI_MASK | \
                          R_AIC7880_SCSISIGI_REQI_MASK)
#define SCSI_SIG_DATA_IN (R_AIC7880_SCSISIGI_IOI_MASK | \
                          R_AIC7880_SCSISIGI_BSYI_MASK | \
                          R_AIC7880_SCSISIGI_REQI_MASK)
#define SCSI_SIG_DATA_OUT (R_AIC7880_SCSISIGI_BSYI_MASK | \
                           R_AIC7880_SCSISIGI_REQI_MASK)
#define SCSI_SIG_STATUS (SCSI_SIG_COMMAND | R_AIC7880_SCSISIGI_IOI_MASK)
#define SCSI_SIG_MSG_IN (SCSI_SIG_STATUS | R_AIC7880_SCSISIGI_MSGI_MASK)
#define SCSI_SIG_MSG_OUT (SCSI_SIG_COMMAND | R_AIC7880_SCSISIGI_MSGI_MASK)

enum {
    AIC_PHASE_BUS_FREE,
    AIC_PHASE_COMMAND,
    AIC_PHASE_DATA,
    AIC_PHASE_STATUS,
    AIC_PHASE_MSG_IN,
    AIC_PHASE_MSG_OUT,
};

struct AIC7880State {
    PCIDevice parent_obj;
    MemoryRegion io;
    MemoryRegion mem;
    MemoryRegion dspc_io;
    MemoryRegion dspc_mem[16];
    SCSIBus bus;
    QEMUTimer *seq_timer;
    int64_t seq_deadline_ns;
    bool seq_clocked;
    uint8_t seq_clocked_id;
    bool seq_waiting;
    bool seq_pure;
    unsigned seq_history_count;
    unsigned seq_history_head;
    uint64_t seq_generation;
    uint64_t seq_park_count;
    uint64_t seq_budget_yields;
    struct {
        uint16_t pc;
        uint8_t regs[AIC_REG_SPACE];
    } seq_history[AIC_SEQ_HISTORY];
    QEMUTimer *selection_timer;
    QEMUTimer *bus_free_timer;
    uint8_t regs[AIC_REG_SPACE];
    uint8_t seqram[AIC_SEQ_BYTES];
    uint8_t scb_ram[AIC_SCB_EXTERNAL_PAGES * AIC_SCB_PAGE_BYTES];
    uint8_t scb_parity[AIC_SCB_EXTERNAL_PAGES * AIC_SCB_PAGE_BYTES];
    bool parity_break_pending;
    bool external_scb_ram;
    bool external_scb_shared;
    uint32_t external_scb_size;
    uint8_t external_scb_width;
    uint16_t seqaddr;
    uint8_t seqbyte;
    uint8_t error;
    uint32_t error_serial;
    uint8_t cdb[16];
    uint8_t cdb_len;
    uint8_t cdb_need;
    bool command_dma_wait;
    bool command_fifo_stale;
    uint8_t target;
    uint8_t initiator;
    bool selection_wide;
    bool identity_valid;
    uint8_t lun;
    uint8_t phase;
    uint8_t expected_phase;
    uint8_t signal_outputs;
    uint8_t manual_data;
    bool manual_valid;
    uint8_t qout[256];
    uint8_t qin[256];
    uint8_t qin_head;
    uint8_t qin_tail;
    uint8_t qin_count;
    uint16_t return_pc[4];
    uint8_t return_ptr;
    uint8_t stack_byte;
    uint32_t scsi_data_len;
    uint32_t scsi_data_pos;
    uint8_t host_fifo[256];
    uint8_t host_fifo_read;
    uint8_t host_fifo_write;
    uint16_t host_fifo_len;
    bool host_fifo_scsi;
    bool host_dma_active;
    bool host_request_pending;
    uint8_t qout_head;
    uint8_t qout_tail;
    uint8_t qout_count;
    bool selected;
    bool selection_pending;
    bool initiator_atn;
    bool identify_seen;
    uint8_t message_out[5];
    uint8_t message_out_len;
    bool message_out_taken;     /* a byte has arrived in this Message Out */
    uint8_t next;               /* what follows the messages, AIC_NEXT_* */
    bool disconnect_allowed;
    bool peer_reselection;
    bool peer_nexus_disconnected;
    bool peer_nexus_saved;
    uint8_t peer_nexus_message;
    uint8_t peer_nexus_signal;
    uint32_t peer_nexus_saved_pos;
    bool peer_scsi_irq_latched;
    bool peer_hold_data_in;
    bool peer_messages_active;
    bool peer_message_hold;
    uint8_t peer_message_pos;
    uint8_t peer_messages[2];
    bool peer_data_in_pending;
    bool peer_last_parity_bad;
    bool peer_faulted_command;
    uint32_t peer_data_len;
    uint32_t peer_data_pos;
    bool test_peer;
    bool maskable_break_pending;
    bool error_pending;
    bool running;
    bool o2_pci_diagnostic;
    bool o2_storage_diagnostic;
    AIC7880DMAReporter dma_reporter;
    void *dma_reporter_opaque;
    SCSIRequest *req;
    QTAILQ_HEAD(, AICNexus) nexus;
    AICNexus *reconnect;        /* reselected, IDENTIFY not yet consumed */
    bool reselected;
    bool selection_armed;       /* ENSELO waiting for bus free */
    /* Sense that a later completion of a queued command would erase. */
    uint8_t held_sense[16][8][AIC_SENSE_LEN];
    uint8_t held_sense_len[16][8];
    bool tagged;
    uint8_t tag;
    uint8_t msg_in[5];
    uint8_t msg_in_len;
    uint8_t msg_in_pos;
};

void aic7880_set_storage_diagnostic_reporter(PCIDevice *pci,
                                             AIC7880DMAReporter reporter,
                                             void *opaque)
{
    AIC7880State *s = AIC7880(pci);

    g_assert(!DEVICE(pci)->realized);
    s->dma_reporter = reporter;
    s->dma_reporter_opaque = opaque;
}

static void aic7880_run(AIC7880State *s);
static uint64_t aic7880_read(void *opaque, hwaddr addr, unsigned size);
static void aic7880_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size);
static void aic7880_host_dma(AIC7880State *s);
static void aic7880_process_scsi_data(AIC7880State *s);
static void aic7880_process_command(AIC7880State *s);
static void aic7880_bus_arbitrate(AIC7880State *s);
static void aic7880_select(AIC7880State *s);
static void aic7880_transfer_data_impl(SCSIRequest *req, uint32_t len);
static void aic7880_complete_impl(AIC7880State *s, uint8_t status,
                                  const uint8_t *sense, unsigned sense_len);

static int64_t aic7880_seq_period_ns(AIC7880State *s)
{
    /* Selected 40 MHz AIC-7870 sibling clock, not measured AIC-7880 timing. */
    return (s->regs[A_AIC7880_SEQCTL] &
            R_AIC7880_SEQCTL_FASTMODE_MASK) ? 100 : 125;
}

static int64_t aic7880_event_time_ns(AIC7880State *s)
{
    return s->running && s->seq_clocked ? s->seq_deadline_ns :
                       qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static bool aic7880_seq_runnable(AIC7880State *s)
{
    return !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK) &&
           !(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_LOADRAM_MASK) &&
           !s->error_pending && !s->parity_break_pending;
}

static bool aic7880_seq_trace_count(uint64_t count)
{
    return count && !(count & (count - 1));
}

static void aic7880_seq_invalidate(AIC7880State *s)
{
    if (s->seq_waiting && aic7880_seq_trace_count(s->seq_park_count)) {
        trace_aic7880_seq_wait(PCI_DEVICE(s)->devfn, "wake", 0,
                              s->seq_park_count, s->seq_budget_yields);
    }
    s->seq_generation++;
    s->seq_waiting = false;
    s->seq_pure = false;
    s->seq_history_count = 0;
    s->seq_history_head = 0;
}

static bool aic7880_seq_local_read(uint8_t reg)
{
    if ((reg >= 0x20 && reg <= 0x5f) ||
        (reg >= A_AIC7880_STCNT && reg < A_AIC7880_STCNT + 3) ||
        (reg >= A_AIC7880_SHADDR && reg < A_AIC7880_SHADDR + 4) ||
        (reg >= 0x88 && reg <= 0x8e)) {
        return true;
    }
    switch (reg) {
    case A_AIC7880_SCSISEQ:
    case A_AIC7880_SXFRCTL0:
    case A_AIC7880_SXFRCTL1:
    case A_AIC7880_SCSISIGI:
    case A_AIC7880_SCSIRATE:
    case A_AIC7880_SCSIID:
    case A_AIC7880_SSTAT0:
    case A_AIC7880_SSTAT1:
    case A_AIC7880_SIMODE0:
    case A_AIC7880_SIMODE1:
    case A_AIC7880_SBLKCTL:
    case A_AIC7880_SEQCTL:
    case A_AIC7880_ACCUM:
    case A_AIC7880_SINDEX:
    case A_AIC7880_DINDEX:
    case A_AIC7880_FLAGS:
    case A_AIC7880_BRKADDR0:
    case A_AIC7880_BRKADDR1:
    case A_AIC7880_SCBPTR:
    case A_AIC7880_SCBCNT:
    case A_AIC7880_ALLONES:
    case A_AIC7880_ALLZEROS:
    case A_AIC7880_FUNCTION1:
    case A_AIC7880_QINCNT:
    case A_AIC7880_SELID:
    case A_AIC7880_DFCNTRL:
        return true;
    case A_AIC7880_DFSTATUS:
        /*
         * A DFSTATUS read recomputes DFSTATUS, SSTAT0.DMADONE and the
         * request latch from host_fifo_len, host_fifo_read, DSPCISTATUS,
         * DFCNTRL, HCNT, error_pending and the previous status.  The
         * recomputation reaches a fixpoint after one read, reads no time
         * or non-event state and consumes nothing.  No locally executed
         * instruction writes any of those inputs, and every other writer
         * is an external boundary that invalidates a parked wait or stops
         * the sequencer.  Any future timer or deferred completion that
         * changes one of these inputs must call aic7880_seq_invalidate().
         */
        return true;
    default:
        return false;
    }
}

static bool aic7880_seq_local_write(uint8_t reg)
{
    return (reg >= 0x20 && reg <= 0x5f) || reg == A_AIC7880_ACCUM ||
           reg == A_AIC7880_SINDEX || reg == A_AIC7880_DINDEX ||
           reg == A_AIC7880_SCBPTR || reg == A_AIC7880_SCBCNT ||
           reg == A_AIC7880_FUNCTION1 || reg == A_AIC7880_ALLZEROS;
}

static bool aic7880_seq_recurrent(AIC7880State *s, unsigned *span)
{
    unsigned head = s->seq_history_head;

    for (unsigned i = 0; i < s->seq_history_count; i++) {
        if (s->seq_history[i].pc == s->seqaddr &&
            !memcmp(s->seq_history[i].regs, s->regs, sizeof(s->regs))) {
            *span = (head + AIC_SEQ_HISTORY - i) % AIC_SEQ_HISTORY;
            if (!*span) {
                *span = AIC_SEQ_HISTORY;
            }
            return true;
        }
    }
    s->seq_history[head].pc = s->seqaddr;
    memcpy(s->seq_history[head].regs, s->regs, sizeof(s->regs));
    s->seq_history_head = (head + 1) % AIC_SEQ_HISTORY;
    s->seq_history_count = MIN(s->seq_history_count + 1, AIC_SEQ_HISTORY);
    return false;
}

static bool aic7880_seq_bus_due(AIC7880State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    return (timer_pending(s->selection_timer) &&
            timer_expire_time_ns(s->selection_timer) <= (uint64_t)now) ||
           (timer_pending(s->bus_free_timer) &&
            timer_expire_time_ns(s->bus_free_timer) <= (uint64_t)now);
}

static void aic7880_seq_stop(AIC7880State *s, const char *reason)
{
    aic7880_seq_invalidate(s);
    if (timer_pending(s->seq_timer) || s->running) {
        trace_aic7880_seq_clock(PCI_DEVICE(s)->devfn, reason,
            s->seq_deadline_ns, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
            aic7880_seq_period_ns(s), s->regs[A_AIC7880_HCNTRL],
            s->regs[A_AIC7880_SEQCTL], s->regs[A_AIC7880_INTSTAT]);
    }
    timer_del(s->seq_timer);
}

static bool aic7880_command_dma_owned(AIC7880State *s)
{
    return s->selected && s->phase == AIC_PHASE_COMMAND &&
           (s->regs[A_AIC7880_DFCNTRL] & 0x30);
}

static void aic7880_dma_done(AIC7880State *s)
{
    s->regs[A_AIC7880_SSTAT0] &= ~1;
    if ((s->regs[A_AIC7880_SSTAT0] & 4) &&
        (s->regs[A_AIC7880_DFSTATUS] & R_AIC7880_DFSTATUS_HDONE_MASK)) {
        s->regs[A_AIC7880_SSTAT0] |= 1;
    }
}

static bool aic7880_pio_pending(AIC7880State *s)
{
    if (!s->selected || (s->signal_outputs & 1)) {
        return false;
    }
    if (s->test_peer && s->peer_messages_active &&
        s->peer_message_pos == 1 && s->peer_message_hold) {
        return false;
    }
    if (s->phase == AIC_PHASE_DATA) {
        return !(s->regs[A_AIC7880_SXFRCTL0] & 8) &&
               !(s->regs[A_AIC7880_DFCNTRL] & 0x38) &&
               !s->peer_nexus_disconnected && s->req &&
               s->scsi_data_pos < s->scsi_data_len;
    }
    if (s->phase == AIC_PHASE_COMMAND) {
        return !s->req && (!s->cdb_need || s->cdb_len < s->cdb_need);
    }
    return s->phase == AIC_PHASE_STATUS ||
           s->phase == AIC_PHASE_MSG_IN ||
           s->phase == AIC_PHASE_MSG_OUT;
}

static bool aic7880_manual_busy(AIC7880State *s)
{
    return s->manual_valid || (s->signal_outputs & 1);
}

static bool aic7880_host_fifo_accessible(AIC7880State *s)
{
    return !(s->regs[A_AIC7880_DFCNTRL] & 0x30) &&
           !s->peer_nexus_disconnected && !aic7880_manual_busy(s);
}

/*
 * The stock sequencer writes an embedded CDB to DFDAT with SCSIEN and SDMAEN
 * already set; bytes the SCSI path put in the FIFO keep the port closed.
 */
static bool aic7880_cdb_fifo_writable(AIC7880State *s)
{
    return s->selected && (s->regs[A_AIC7880_DFCNTRL] & 0x3c) == 0x34 &&
           !s->host_fifo_scsi && !s->peer_nexus_disconnected &&
           !aic7880_manual_busy(s) &&
           ((s->cdb_need && s->cdb_len == s->cdb_need) ||
            (s->phase == AIC_PHASE_COMMAND && !s->req));
}

static void aic7880_manual_clear(AIC7880State *s)
{
    s->manual_valid = false;
    s->manual_data = 0;
}

static void aic7880_pio_retire(AIC7880State *s)
{
    s->regs[A_AIC7880_SSTAT1] &= ~0x11;
    s->regs[A_AIC7880_SSTAT0] &= ~2;
    s->regs[A_AIC7880_SCSISIGI] &= ~2;
}

static void aic7880_pio_phase(AIC7880State *s)
{
    s->regs[A_AIC7880_SSTAT1] &= ~0x10;
    if ((s->regs[A_AIC7880_SSTAT1] & 1) &&
        (s->regs[A_AIC7880_SCSISIGI] & AIC7880_PHASE_MASK) !=
        s->expected_phase) {
        s->regs[A_AIC7880_SSTAT1] |= 0x10;
    }
}

static uint32_t aic7880_count(AIC7880State *s, unsigned offset);

static bool aic7880_dma_answers(AIC7880State *s, uint8_t dfcntrl)
{
    return (dfcntrl & 0x30) == 0x30 && aic7880_count(s, A_AIC7880_STCNT);
}

static void aic7880_pio_present(AIC7880State *s)
{
    aic7880_pio_retire(s);
    if (aic7880_pio_pending(s)) {
        s->regs[A_AIC7880_SSTAT1] |= 1;
        s->regs[A_AIC7880_SCSISIGI] |= 2;
        if ((s->regs[A_AIC7880_SXFRCTL0] & 8) &&
            !aic7880_command_dma_owned(s)) {
            s->regs[A_AIC7880_SSTAT0] |= 2;
        }
        aic7880_pio_phase(s);
    } else if (s->selected && s->phase == AIC_PHASE_DATA &&
               !(s->signal_outputs & 1) && !s->peer_nexus_disconnected &&
               s->req && s->scsi_data_pos < s->scsi_data_len) {
        /* DATA requests are observable even when DMA owns their handshake. */
        s->regs[A_AIC7880_SCSISIGI] |= 2;
        /* With no SCSI DMA, or its count spent, nothing answers REQ. */
        if (s->command_dma_wait ||
            !aic7880_dma_answers(s, s->regs[A_AIC7880_DFCNTRL])) {
            s->regs[A_AIC7880_SSTAT1] |= 1;
            aic7880_pio_phase(s);
        }
    }
}

static bool aic7880_pio_enabled(AIC7880State *s)
{
    return (s->regs[A_AIC7880_SXFRCTL0] & 8) &&
           !(s->regs[A_AIC7880_SSTAT1] & 0x10);
}

static void aic7880_update_irq(AIC7880State *s)
{
    bool enabled = s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_INTEN_MASK;
    bool decoded = PCI_DEVICE(s)->config[PCI_COMMAND] &
                   (PCI_COMMAND_IO | PCI_COMMAND_MEMORY);
    bool swint = (s->regs[A_AIC7880_HCNTRL] &
                  R_AIC7880_HCNTRL_SWINT_MASK) && decoded;
    bool exception = (s->regs[A_AIC7880_INTSTAT] & 0x08) &&
                     (!s->maskable_break_pending || s->parity_break_pending ||
                      (s->error & 0x04) ||
                      (s->regs[A_AIC7880_SEQCTL] &
                       R_AIC7880_SEQCTL_BRKADRINTEN_MASK));
    bool scsiint = (s->regs[A_AIC7880_INTSTAT] & 0x04) &&
                   (!s->peer_scsi_irq_latched || decoded);
    bool pending = (s->regs[A_AIC7880_INTSTAT] & 0x03) || scsiint ||
                   exception || swint;

    bool level = enabled && pending &&
                 !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_POWRDN_MASK) &&
                 (PCI_DEVICE(s)->config[PCI_COMMAND] & PCI_COMMAND_MASTER);

    trace_aic7880_irq(PCI_DEVICE(s)->devfn, level, s->regs[A_AIC7880_INTSTAT],
                      s->regs[A_AIC7880_HCNTRL],
                      pci_get_word(PCI_DEVICE(s)->config + PCI_COMMAND));
    pci_set_irq(PCI_DEVICE(s), level);
}

static void aic7880_update_scsi_irq(AIC7880State *s)
{
    if ((s->regs[A_AIC7880_SSTAT0] & s->regs[A_AIC7880_SIMODE0]) ||
        (s->regs[A_AIC7880_SSTAT1] & s->regs[A_AIC7880_SIMODE1])) {
        s->regs[A_AIC7880_INTSTAT] |= 0x04;
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        aic7880_seq_stop(s, "scsi-irq");
    }
    aic7880_update_irq(s);
}

static void aic7880_error(AIC7880State *s, const char *reason);

static void aic7880_write_config_impl(PCIDevice *pci, uint32_t addr,
                                  uint32_t val, int len)
{
    AIC7880State *s = AIC7880(pci);
    uint16_t before = pci_get_word(pci->config + PCI_COMMAND);

    if (s->external_scb_ram) {
        for (unsigned i = 0; i < len; i++) {
            uint8_t byte = val >> (i * 8);

            if ((addr + i == 0x40 && (byte & 0x10) &&
                 s->external_scb_width != 9) ||
                (addr + i == 0x42 && (byte & 1))) {
                aic7880_error(s,
                              "unsupported external SRAM configuration");
                return;
            }
        }
    }
    pci_default_write_config(pci, addr, val, len);
    if (pci_get_word(pci->config + PCI_COMMAND) != before) {
        trace_aic7880_pci_command(pci->devfn, before,
            pci_get_word(pci->config + PCI_COMMAND),
            ldl_le_p(&s->regs[0x88]),
            ldl_le_p(&s->regs[0x8c]) & 0xffffff,
            s->regs[A_AIC7880_DFCNTRL]);
        aic7880_update_irq(s);
        aic7880_host_dma(s);
        if (!s->error_pending &&
            !(pci_get_word(pci->config + PCI_STATUS) &
              (PCI_STATUS_REC_MASTER_ABORT | PCI_STATUS_REC_TARGET_ABORT))) {
            aic7880_process_scsi_data(s);
        }
    }
}

static void aic7880_write_config(PCIDevice *pci, uint32_t addr,
                                  uint32_t val, int len)
{
    AIC7880State *s = AIC7880(pci);

    aic7880_seq_invalidate(s);
    aic7880_write_config_impl(pci, addr, val, len);
    aic7880_run(s);
}

static uint32_t aic7880_count(AIC7880State *s, unsigned offset)
{
    return s->regs[offset] | (s->regs[offset + 1] << 8) |
           (s->regs[offset + 2] << 16);
}

static void aic7880_set_count(AIC7880State *s, unsigned offset,
                              uint32_t count)
{
    for (unsigned i = 0; i < 3; i++) {
        s->regs[offset + i] = count >> (i * 8);
    }
}

static void aic7880_fifo_status(AIC7880State *s)
{
    /* The selected default follows the sibling's three-word example. */
    static const unsigned thresholds[] = { 3, 16, 24, 32 };
    unsigned fifo_len = s->host_fifo_len;
    unsigned read = s->host_fifo_read;
    unsigned head = (8 - (read & 7)) & 7;
    unsigned capacity_words = sizeof(s->host_fifo) / 8;
    unsigned complete_words = fifo_len == sizeof(s->host_fifo) ?
                              capacity_words :
                              fifo_len >= head ? (fifo_len - head) / 8 : 0;
    unsigned occupied_words = fifo_len ?
        MIN(capacity_words, DIV_ROUND_UP((read & 7) + fifo_len, 8)) : 0;
    unsigned threshold = thresholds[s->regs[A_AIC7880_DSPCISTATUS] >> 6];
    uint8_t control = s->regs[A_AIC7880_DFCNTRL];
    bool from_memory = control & 0x04;
    bool ready = from_memory ? capacity_words - occupied_words >= threshold :
                              complete_words >= threshold;
    uint8_t status = s->regs[A_AIC7880_DFSTATUS] &
        ~(R_AIC7880_DFSTATUS_FIFOQWDEMP_MASK |
          R_AIC7880_DFSTATUS_FIFOFULL_MASK |
          R_AIC7880_DFSTATUS_FIFOEMP_MASK |
          R_AIC7880_DFSTATUS_DFTHRSH_MASK |
          R_AIC7880_DFSTATUS_MREQPEND_MASK);

    if (!complete_words) {
        status |= R_AIC7880_DFSTATUS_FIFOQWDEMP_MASK;
    }
    if (ready) {
        status |= R_AIC7880_DFSTATUS_DFTHRSH_MASK;
    }
    if (!(control & 0x08) || !aic7880_count(s, 0x8c) || s->error_pending ||
        (from_memory ? fifo_len == sizeof(s->host_fifo) : !fifo_len)) {
        s->host_request_pending = false;
    } else if (ready || (!from_memory &&
                         (control & R_AIC7880_DFCNTRL_FIFOFLUSH_MASK))) {
        s->host_request_pending = true;
    }
    /* A started request survives falling below its start threshold. */
    if (s->host_request_pending) {
        status |= R_AIC7880_DFSTATUS_MREQPEND_MASK;
    }
    if (fifo_len == sizeof(s->host_fifo)) {
        status |= R_AIC7880_DFSTATUS_FIFOFULL_MASK;
    }
    if (!fifo_len) {
        status |= R_AIC7880_DFSTATUS_FIFOEMP_MASK;
        s->command_fifo_stale = false;
        s->host_fifo_scsi = false;
    }
    s->regs[A_AIC7880_DFSTATUS] = status;
    aic7880_dma_done(s);
}

static void aic7880_stop_diagnostic(AIC7880State *s)
{
    s->error_serial++;
    s->error_pending = true;
    s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
    aic7880_seq_stop(s, "diagnostic");
    aic7880_update_irq(s);
}

static void aic7880_error(AIC7880State *s, const char *reason)
{
    uint8_t peer_flags = s->peer_reselection |
                         (s->peer_nexus_disconnected << 1) |
                         (s->peer_data_in_pending << 2) |
                         (s->peer_faulted_command << 3) |
                         (s->peer_nexus_saved << 4) |
                         (s->peer_hold_data_in << 5) |
                         (s->peer_scsi_irq_latched << 6);

    /* Trace events accept at most ten arguments. */
    trace_aic7880_error_state(PCI_DEVICE(s)->devfn, reason, s->phase,
        s->expected_phase, s->selected, s->regs[A_AIC7880_SXFRCTL0],
        s->regs[A_AIC7880_DFCNTRL], s->regs[A_AIC7880_SCSISIGI],
        s->signal_outputs, s->manual_valid);
    trace_aic7880_error_transfer(PCI_DEVICE(s)->devfn, s->target, s->lun,
        s->cdb_len, s->cdb_need, s->host_fifo_len, s->host_dma_active,
        s->host_request_pending, s->req != NULL, peer_flags);
    trace_aic7880_error_latch(PCI_DEVICE(s)->devfn, s->regs[A_AIC7880_SSTAT0],
        s->regs[A_AIC7880_SSTAT1], s->regs[A_AIC7880_SCSIDATL], s->manual_data,
        s->scsi_data_pos, s->scsi_data_len, s->command_dma_wait,
        s->command_fifo_stale, s->peer_nexus_message);
    if (s->running) {
        qemu_log_mask(LOG_GUEST_ERROR, "aic7880: %s at pc 0x%03x\n",
                      reason, s->seqaddr - 1);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "aic7880: %s\n", reason);
    }
    aic7880_stop_diagnostic(s);
}

static void aic7880_bad_opcode(AIC7880State *s, uint8_t opcode)
{
    qemu_log_mask(LOG_GUEST_ERROR,
                  "aic7880: illegal sequencer opcode %u\n", opcode);
    s->error_serial++;
    s->error |= 0x04;
    s->error_pending = true;
    s->regs[A_AIC7880_INTSTAT] |= 0x08;
    s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
    aic7880_seq_stop(s, "illegal-opcode");
    aic7880_update_irq(s);
}

static bool aic7880_dma_attempt(AIC7880State *s, PCIDevice *pci,
                                uint32_t addr, bool to_memory,
                                uint8_t *buf, uint32_t len)
{
    MemTxResult result;
    MemReentrancyGuard *guard = &DEVICE(s)->mem_reentrancy_guard;
    bool was_engaged = guard->engaged_in_io;

    guard->engaged_in_io = true;
    if (to_memory) {
        result = pci_dma_write(pci, addr, buf, len);
    } else {
        result = pci_dma_read(pci, addr, buf, len);
    }
    guard->engaged_in_io = was_engaged;
    trace_aic7880_dma(pci->devfn, addr, len, to_memory, result);

    if (s->o2_storage_diagnostic &&
        !s->dma_reporter(s->dma_reporter_opaque, pci, addr, to_memory,
                         len, result)) {
        aic7880_error(s, "PCI DMA diagnostic record was not retained");
        return false;
    }
    if (result != MEMTX_OK) {
        aic7880_error(s, "PCI DMA refused by bus address space");
        return false;
    }
    return true;
}

static void aic7880_host_dma(AIC7880State *s)
{
    PCIDevice *pci = PCI_DEVICE(s);
    uint8_t data[256];
    uint32_t addr = ldl_le_p(&s->regs[0x88]);
    uint32_t count = aic7880_count(s, 0x8c);
    uint8_t control = s->regs[A_AIC7880_DFCNTRL];
    bool from_memory = control & 0x04;
    /* A STATUS or message phase leaves received bytes to flush. */
    bool draining = !from_memory &&
                    (s->phase == AIC_PHASE_STATUS ||
                     s->phase == AIC_PHASE_MSG_IN ||
                     s->phase == AIC_PHASE_MSG_OUT);
    uint32_t len;
    bool success;

    aic7880_fifo_status(s);
    if (s->phase == AIC_PHASE_COMMAND && s->selected && !s->req &&
        !from_memory && count && (control & 0x30)) {
        aic7880_error(s, "COMMAND DMA direction is unsupported");
        return;
    }
    if ((s->phase == AIC_PHASE_DATA && s->command_dma_wait &&
         (control & 0x30)) ||
        (s->req && s->phase != AIC_PHASE_DATA && !draining &&
         !aic7880_host_fifo_accessible(s)) ||
        s->peer_nexus_disconnected || !s->host_request_pending ||
        (pci_get_word(pci->config + PCI_STATUS) &
         (PCI_STATUS_REC_MASTER_ABORT | PCI_STATUS_REC_TARGET_ABORT)) ||
        !(pci_get_word(pci->config + PCI_COMMAND) & PCI_COMMAND_MASTER) ||
        !(pci_get_word(pci->config + PCI_COMMAND) &
          (PCI_COMMAND_IO | PCI_COMMAND_MEMORY))) {
        return;
    }
    /* A short response can leave receive bytes for a STATUS flush. */
    if ((control & 0x30) && !s->req &&
        !(s->selected && s->phase == AIC_PHASE_COMMAND && from_memory) &&
        !draining) {
        return;
    }
    if ((s->selected && !s->req && !aic7880_host_fifo_accessible(s) &&
         s->phase != AIC_PHASE_COMMAND && !draining) ||
        count > UINT32_MAX - addr) {
        aic7880_error(s, "unsupported host-only DMA transfer");
        return;
    }
    if (from_memory) {
        unsigned first;

        len = MIN(count, sizeof(s->host_fifo) - s->host_fifo_len);
        if (!len) {
            return;
        }
        s->host_dma_active = true;
        success = aic7880_dma_attempt(s, pci, addr, false, data, len);
        s->host_dma_active = false;
        if (!success) {
            return;
        }
        first = MIN(len, sizeof(s->host_fifo) - s->host_fifo_write);
        memcpy(s->host_fifo + s->host_fifo_write, data, first);
        if (len > first) {
            memcpy(s->host_fifo, data + first, len - first);
        }
        s->host_fifo_write += len;
        s->host_fifo_len += len;
        s->host_fifo_scsi |= s->req && s->phase == AIC_PHASE_DATA &&
                             (control & 0x30);
    } else {
        unsigned first;

        len = MIN(count, s->host_fifo_len);
        if (!len) {
            return;
        }
        first = MIN(len, sizeof(s->host_fifo) - s->host_fifo_read);
        memcpy(data, s->host_fifo + s->host_fifo_read, first);
        if (len > first) {
            memcpy(data + first, s->host_fifo, len - first);
        }
        s->host_dma_active = true;
        success = aic7880_dma_attempt(s, pci, addr, true, data, len);
        s->host_dma_active = false;
        if (!success) {
            return;
        }
        s->host_fifo_read += len;
        s->host_fifo_len -= len;
        if (!s->host_fifo_len) {
            s->regs[A_AIC7880_DFCNTRL] &= ~R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
        }
    }
    stl_le_p(&s->regs[0x88], addr + len);
    aic7880_set_count(s, 0x8c, count - len);
    if (count == len) {
        s->regs[A_AIC7880_DFSTATUS] |= R_AIC7880_DFSTATUS_HDONE_MASK;
    }
    aic7880_fifo_status(s);
    if (!from_memory && !s->req && s->phase == AIC_PHASE_STATUS &&
        !s->host_fifo_len && !s->running) {
        aic7880_run(s);
    }
}

static void aic7880_advance_scsi(AIC7880State *s, uint32_t count)
{
    uint32_t shaddr = ldl_le_p(&s->regs[A_AIC7880_SHADDR]);
    uint32_t stcnt = aic7880_count(s, A_AIC7880_STCNT);

    if (!count) {
        return;
    }
    stl_le_p(&s->regs[A_AIC7880_SHADDR], shaddr + count);
    aic7880_set_count(s, A_AIC7880_STCNT, stcnt - count);
    if (stcnt == count) {
        s->regs[A_AIC7880_SSTAT0] |= 0x04;
        if (s->phase == AIC_PHASE_DATA && s->host_fifo_len &&
            !(s->regs[A_AIC7880_SBLKCTL] &
              R_AIC7880_SBLKCTL_AUTOFLUSHDIS_MASK)) {
            s->regs[A_AIC7880_DFCNTRL] |= R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
        }
    }
    aic7880_update_scsi_irq(s);
}

static AICNexus *aic7880_nexus_find(AIC7880State *s, SCSIRequest *req)
{
    AICNexus *n;

    QTAILQ_FOREACH(n, &s->nexus, next) {
        if (n->req == req) {
            return n;
        }
    }
    return NULL;
}

static void aic7880_nexus_drop(AIC7880State *s, AICNexus *n)
{
    QTAILQ_REMOVE(&s->nexus, n, next);
    if (s->reconnect == n) {
        s->reconnect = NULL;
    }
    scsi_req_unref(n->req);
    g_free(n);
}

/* Abort the disconnected commands of a target; -1 matches any LUN or tag. */
static void aic7880_nexus_abort(AIC7880State *s, int target, int lun, int tag)
{
    AICNexus *n;

    QTAILQ_FOREACH(n, &s->nexus, next) {
        n->aborted |= (target < 0 || n->target == target) &&
                      (lun < 0 || n->lun == lun) &&
                      (tag < 0 || (n->tagged && n->tag == tag));
    }
    /* A cancel can finish other commands, so each stays listed until then. */
    for (;;) {
        QTAILQ_FOREACH(n, &s->nexus, next) {
            if (n->aborted) {
                break;
            }
        }
        if (!n) {
            break;
        }
        QTAILQ_REMOVE(&s->nexus, n, next);
        if (s->reconnect == n) {
            s->reconnect = NULL;
        }
        if (n->req) {
            scsi_req_cancel(n->req);
            scsi_req_unref(n->req);
        }
        g_free(n);
    }
}

static void aic7880_msg_in_from(AIC7880State *s, unsigned pos)
{
    s->msg_in_pos = pos;
    s->phase = AIC_PHASE_MSG_IN;
    s->regs[A_AIC7880_SCSIDATL] = s->msg_in[pos];
    s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_MSG_IN;
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
}

/* Present the first byte of a target message. */
static void aic7880_msg_in(AIC7880State *s, const uint8_t *msg, unsigned len)
{
    memcpy(s->msg_in, msg, len);
    s->msg_in_len = len;
    aic7880_msg_in_from(s, 0);
}

/*
 * A tagged reselection, the only 3-byte message-in, is IDENTIFY then a queue
 * tag message: true while IDENTIFY is out and the tag is still owed.
 */
static bool aic7880_tag_owed(AIC7880State *s)
{
    return s->msg_in_len == 3 && !s->msg_in_pos;
}

/* Held from delivery until the next command: queued ones erase dev->sense. */
static void aic7880_hold_sense(AIC7880State *s, const uint8_t *sense,
                               unsigned len)
{
    unsigned id = s->target, lun = s->lun;

    s->held_sense_len[id][lun] = MIN(len, AIC_SENSE_LEN);
    memcpy(s->held_sense[id][lun], sense, s->held_sense_len[id][lun]);
}

/* Leaving a data phase pushes received bytes on to memory. */
static void aic7880_auto_flush(AIC7880State *s)
{
    if (s->host_fifo_len &&
        !(s->regs[A_AIC7880_SBLKCTL] & R_AIC7880_SBLKCTL_AUTOFLUSHDIS_MASK)) {
        s->regs[A_AIC7880_DFCNTRL] |= R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
    }
}

static void aic7880_complete_impl(AIC7880State *s, uint8_t status,
                                  const uint8_t *sense, unsigned sense_len)
{
    SCSIRequest *req = s->req;
    bool from_data = s->phase == AIC_PHASE_DATA;

    s->regs[A_AIC7880_SCSIDATL] = status;
    s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_STATUS;
    s->phase = AIC_PHASE_STATUS;
    aic7880_pio_present(s);
    if (s->regs[A_AIC7880_SSTAT1] & 0x10) {
        if (from_data) {
            aic7880_auto_flush(s);
        }
    } else if (from_data && s->host_fifo_len &&
               aic7880_count(s, A_AIC7880_STCNT) &&
               !(s->regs[A_AIC7880_SBLKCTL] &
                 R_AIC7880_SBLKCTL_AUTOFLUSHDIS_MASK)) {
        aic7880_error(s, "phase change without mismatch is unsupported");
    }
    if (status == CHECK_CONDITION && sense_len) {
        aic7880_hold_sense(s, sense, sense_len);
    }
    s->command_dma_wait = false;
    s->phase = AIC_PHASE_STATUS;
    if (!s->host_fifo_len) {
        s->regs[A_AIC7880_DFCNTRL] &= ~R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
    }
    aic7880_update_scsi_irq(s);
    s->req = NULL;
    s->scsi_data_len = s->scsi_data_pos = 0;
    if (req) {
        scsi_req_unref(req);
    }
    if (s->host_fifo_len && (s->regs[A_AIC7880_DFCNTRL] & 0x0a) == 0x0a) {
        aic7880_host_dma(s);
    } else if (!s->running) {
        aic7880_run(s);
    }
}

static void aic7880_complete(SCSIRequest *req, size_t residual)
{
    AIC7880State *s = req->hba_private;

    AICNexus *n = aic7880_nexus_find(s, req);

    sgi_scsi_cd_command_done(req);
    aic7880_seq_invalidate(s);
    if (n) {
        /* Nothing cancels a finished request, so keep nothing of its disk. */
        n->complete = true;
        n->status = req->status;
        n->sense_len = MIN(req->sense_len, AIC_SENSE_LEN);
        memcpy(n->sense, req->sense, n->sense_len);
        n->req = NULL;
        scsi_req_unref(req);
        aic7880_bus_arbitrate(s);
    } else {
        aic7880_complete_impl(s, req->status, req->sense, req->sense_len);
    }
    aic7880_run(s);
}

static void aic7880_cancel_impl(SCSIRequest *req)
{
    AIC7880State *s = req->hba_private;
    AICNexus *n = aic7880_nexus_find(s, req);

    if (n) {
        aic7880_nexus_drop(s, n);
    } else if (s->req == req) {
        s->peer_nexus_disconnected = false;
        s->peer_nexus_saved = false;
        s->peer_nexus_message = 0;
        s->scsi_data_len = s->scsi_data_pos = 0;
        s->regs[A_AIC7880_DFSTATUS] |= 1;
        s->regs[A_AIC7880_DFCNTRL] &= ~R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
        s->peer_data_in_pending = false;
        s->peer_data_len = s->peer_data_pos = 0;
        s->peer_messages_active = s->peer_message_hold = false;
        s->peer_message_pos = 0;
        s->req = NULL;
        scsi_req_unref(req);
        aic7880_pio_retire(s);
        aic7880_update_scsi_irq(s);
    }
}

static void aic7880_cancel(SCSIRequest *req)
{
    AIC7880State *s = req->hba_private;

    aic7880_seq_invalidate(s);
    aic7880_cancel_impl(req);
    aic7880_run(s);
}

/* SXFRCTL1 BITBUCKET: drop incoming data or supply zeros, past STCNT. */
static void aic7880_bit_bucket(AIC7880State *s)
{
    SCSIRequest *req = s->req;

    if (req->cmd.mode != SCSI_XFER_FROM_DEV) {
        memset(scsi_req_get_buf(req) + s->scsi_data_pos, 0,
               s->scsi_data_len - s->scsi_data_pos);
    }
    s->scsi_data_len = s->scsi_data_pos = 0;
    s->command_dma_wait = false;
    /* No request stands while the target fetches its next buffer. */
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
    scsi_req_continue(req);
}

static void aic7880_process_scsi_data(AIC7880State *s)
{
    SCSIRequest *req;
    bool from_target;

    aic7880_process_command(s);
    req = s->req;

    if (!req || !s->scsi_data_len || s->phase != AIC_PHASE_DATA ||
        s->peer_nexus_disconnected) {
        return;
    }
    if (s->regs[A_AIC7880_SXFRCTL1] & 0x80) {
        aic7880_bit_bucket(s);
        return;
    }
    if ((s->regs[A_AIC7880_DFCNTRL] & 0x30) != 0x30) {
        return;
    }
    if (s->command_dma_wait) {
        if (s->expected_phase !=
            (s->regs[A_AIC7880_SCSISIGI] & AIC7880_PHASE_MASK) ||
            !!(s->regs[A_AIC7880_DFCNTRL] & 4) ==
            (req->cmd.mode == SCSI_XFER_FROM_DEV) || s->command_fifo_stale ||
            (req->cmd.mode == SCSI_XFER_FROM_DEV && s->host_fifo_len)) {
            return;
        }
        s->command_dma_wait = false;
    }
    from_target = req->cmd.mode == SCSI_XFER_FROM_DEV;
    if (!!(s->regs[A_AIC7880_DFCNTRL] & 0x04) == from_target) {
        aic7880_error(s, "SCSI data direction does not match target");
        scsi_req_cancel(req);
        return;
    }
    for (;;) {
        uint32_t stcnt = aic7880_count(s, A_AIC7880_STCNT);
        uint32_t len = MIN(s->scsi_data_len - s->scsi_data_pos, stcnt);
        uint8_t *data = scsi_req_get_buf(req) + s->scsi_data_pos;

        aic7880_host_dma(s);
        if (s->error_pending) {
            scsi_req_cancel(req);
            return;
        }
        if ((s->regs[A_AIC7880_DFCNTRL] & 0x30) != 0x30) {
            return;
        }
        if (from_target) {
            len = MIN(len, sizeof(s->host_fifo) - s->host_fifo_len);
            if (len) {
                unsigned first = MIN(len,
                                     sizeof(s->host_fifo) - s->host_fifo_write);

                memcpy(s->host_fifo + s->host_fifo_write, data, first);
                if (len > first) {
                    memcpy(s->host_fifo, data + first, len - first);
                }
            }
            s->host_fifo_write += len;
            s->host_fifo_len += len;
            s->host_fifo_scsi |= len != 0;
        } else {
            len = MIN(len, s->host_fifo_len);
            if (len) {
                unsigned first = MIN(len,
                                     sizeof(s->host_fifo) - s->host_fifo_read);

                memcpy(data, s->host_fifo + s->host_fifo_read, first);
                if (len > first) {
                    memcpy(data + first, s->host_fifo, len - first);
                }
            }
            s->host_fifo_read += len;
            s->host_fifo_len -= len;
        }
        s->scsi_data_pos += len;
        aic7880_advance_scsi(s, len);
        if (len) {
            aic7880_pio_present(s);
            aic7880_update_scsi_irq(s);
        }
        aic7880_fifo_status(s);
        aic7880_host_dma(s);
        if (s->error_pending) {
            scsi_req_cancel(req);
            return;
        }
        if (s->scsi_data_pos == s->scsi_data_len) {
            if (from_target && s->host_fifo_len && !req->residual &&
                !aic7880_count(s, A_AIC7880_STCNT)) {
                return;
            }
            s->scsi_data_len = s->scsi_data_pos = 0;
            scsi_req_continue(req);
            return;
        }
        if (!len) {
            return;
        }
    }
}

static void aic7880_transfer_data_impl(SCSIRequest *req, uint32_t len)
{
    AIC7880State *s = req->hba_private;
    bool from_target = req->cmd.mode == SCSI_XFER_FROM_DEV;
    AICNexus *n = aic7880_nexus_find(s, req);

    if (n) {
        n->data_len = len;
        n->data_ready = true;
        aic7880_bus_arbitrate(s);
        return;
    }
    s->phase = AIC_PHASE_DATA;
    s->regs[A_AIC7880_SCSISIGI] = from_target ? SCSI_SIG_DATA_IN :
                             SCSI_SIG_DATA_OUT;
    if (s->test_peer && s->peer_hold_data_in && from_target && len) {
        s->peer_hold_data_in = false;
        s->peer_data_in_pending = true;
        s->peer_data_len = len;
        s->peer_data_pos = 0;
        aic7880_pio_present(s);
        return;
    }
    if (s->scsi_data_len) {
        aic7880_error(s, "overlapping SCSI data buffers");
        scsi_req_cancel(req);
        return;
    }
    if (!len) {
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
        scsi_req_continue(req);
        return;
    }
    s->peer_nexus_saved = false;
    s->scsi_data_len = len;
    s->scsi_data_pos = 0;
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
    aic7880_process_scsi_data(s);
}

static void aic7880_transfer_data(SCSIRequest *req, uint32_t len)
{
    AIC7880State *s = req->hba_private;

    aic7880_seq_invalidate(s);
    aic7880_transfer_data_impl(req, len);
    aic7880_run(s);
}

static void aic7880_start_request(AIC7880State *s)
{
    SCSIDevice *target = scsi_device_find(&s->bus, 0, s->target, s->lun);
    int32_t length;
    AICNexus *n;
    uint8_t *held;
    bool sense;

    if (!target) {
        s->regs[A_AIC7880_SSTAT1] |= 0x80;
        aic7880_update_scsi_irq(s);
        return;
    }
    sense = s->cdb[0] == REQUEST_SENSE && !s->tagged;
    QTAILQ_FOREACH(n, &s->nexus, next) {
        if (n->target == s->target && n->lun == s->lun &&
            (!s->tagged || !n->tagged || n->tag == s->tag) &&
            !(sense && n->tagged)) {
            aic7880_error(s, "overlapped SCSI command");
            return;
        }
    }
    held = &s->held_sense_len[s->target][s->lun];
    if (sense && *held) {
        memcpy(target->sense, s->held_sense[s->target][s->lun], *held);
        target->sense_len = *held;
        /* Reporting a unit attention is what raises MEDIUM CHANGED next. */
        target->sense_is_ua =
            scsi_parse_sense_buf(target->sense, *held).key == UNIT_ATTENTION;
    }
    /* Any command from the initiator ends the contingent allegiance. */
    *held = 0;
    s->req = scsi_req_new(target, s->tagged ? s->tag : 0, s->lun,
                          s->cdb, s->cdb_need, s);
    length = scsi_req_enqueue(s->req);
    if (length && s->req) {
        scsi_req_continue(s->req);
    }
    /* The target leaves the bus only when it has nothing to say yet. */
    if (s->req && s->phase == AIC_PHASE_COMMAND && s->disconnect_allowed &&
        !s->test_peer && !s->error_pending) {
        static const uint8_t disconnect = MSG_DISCONNECT;

        n = g_new0(AICNexus, 1);
        n->req = s->req;
        n->target = s->target;
        n->lun = s->lun;
        n->tagged = s->tagged;
        n->tag = s->tag;
        QTAILQ_INSERT_TAIL(&s->nexus, n, next);
        s->req = NULL;
        s->command_dma_wait = false;
        s->command_fifo_stale = false;
        s->reconnect = n;
        s->next = AIC_NEXT_DISCONNECT;
        aic7880_msg_in(s, &disconnect, 1);
    }
}

/* SCSI arbitration order: 7 down to 0, then 15 down to 8. */
static unsigned aic7880_id_priority(unsigned id)
{
    return id < 8 ? id + 8 : id - 8;
}

static void aic7880_reselect(AIC7880State *s, AICNexus *n)
{
    uint8_t msg[3] = { MSG_IDENTIFY | n->lun, MSG_SIMPLE_TAG, n->tag };

    timer_del(s->selection_timer);
    s->reconnect = n;
    s->reselected = true;
    s->selected = true;
    s->identity_valid = true;
    s->target = n->target;
    s->initiator = s->regs[A_AIC7880_SCSIID] & 0x0f;
    s->selection_wide = s->regs[A_AIC7880_SBLKCTL] &
                        R_AIC7880_SBLKCTL_SELWIDE_MASK;
    s->lun = n->lun;
    s->tagged = n->tagged;
    s->tag = n->tag;
    s->cdb_len = s->cdb_need = 0;
    s->initiator_atn = false;
    s->identify_seen = true;
    s->message_out_len = 0;
    s->next = AIC_NEXT_RECONNECT;
    s->regs[A_AIC7880_SELID] = n->target << 4;
    s->regs[A_AIC7880_SSTAT0] |= 0x20;
    aic7880_msg_in(s, msg, n->tagged ? 3 : 1);
}

/* The bus is free: a waiting selection or reselection takes it. */
static void aic7880_bus_arbitrate(AIC7880State *s)
{
    AICNexus *n = NULL, *i;

    if (s->selected || s->selection_pending || s->req || s->peer_reselection ||
        s->error_pending || timer_pending(s->bus_free_timer)) {
        return;
    }
    if (s->regs[A_AIC7880_SCSISEQ] & 0x10) {
        QTAILQ_FOREACH(i, &s->nexus, next) {
            if (!i->aborted && (i->data_ready || i->complete) &&
                (!n || aic7880_id_priority(i->target) >
                       aic7880_id_priority(n->target))) {
                n = i;
            }
        }
    }
    if (s->selection_armed && (s->regs[A_AIC7880_SCSISEQ] & 0x40) &&
        (!n || aic7880_id_priority(s->regs[A_AIC7880_SCSIID] & 0x0f) >
               aic7880_id_priority(n->target))) {
        s->selection_armed = false;
        aic7880_select(s);
    } else if (n) {
        aic7880_reselect(s, n);
    }
}

/* The reselected target's messages are in; continue its command. */
static void aic7880_resume(AIC7880State *s)
{
    AICNexus *n = s->reconnect;
    SCSIRequest *req = n->req;
    uint32_t len = n->data_len;
    uint8_t status = n->status, sense_len = n->sense_len;
    uint8_t sense[AIC_SENSE_LEN];
    bool complete = n->complete;
    bool in_data = n->in_data;
    bool ready = n->data_ready;

    s->reconnect = NULL;
    QTAILQ_REMOVE(&s->nexus, n, next);
    memcpy(sense, n->sense, sizeof(sense));
    g_free(n);
    s->req = req;
    s->next = AIC_NEXT_COMMAND;
    if (in_data) {
        s->phase = AIC_PHASE_DATA;
    }
    if (complete) {
        aic7880_complete_impl(s, status, sense, sense_len);
    } else if (ready) {
        aic7880_transfer_data_impl(req, len);
    } else {
        /* The target takes the phase back and waits for its device. */
        s->phase = in_data ? AIC_PHASE_DATA : AIC_PHASE_COMMAND;
        s->regs[A_AIC7880_SCSISIGI] =
            !in_data ? SCSI_SIG_COMMAND :
            req->cmd.mode == SCSI_XFER_FROM_DEV ? SCSI_SIG_DATA_IN :
            SCSI_SIG_DATA_OUT;
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
    }
}

static bool aic7880_collect_cdb(AIC7880State *s, uint8_t value)
{
    if (!s->selected || s->req || s->cdb_len >= sizeof(s->cdb) ||
        (s->cdb_need && s->cdb_len == s->cdb_need)) {
        aic7880_error(s, "CDB byte without an available selected command");
        return false;
    }
    if (!s->cdb_len) {
        int length = scsi_cdb_length(&value);

        if (length != 6 && length != 10 && length != 12 && length != 16) {
            aic7880_error(s, "unsupported CDB length");
            return false;
        }
        s->cdb_need = length;
    }
    s->cdb[s->cdb_len++] = value;
    return true;
}

static void aic7880_process_command(AIC7880State *s)
{
    uint32_t count;

    if (!s->selected || s->phase != AIC_PHASE_COMMAND || s->req ||
        s->error_pending || !(s->regs[A_AIC7880_DFCNTRL] & 0x10)) {
        return;
    }
    count = aic7880_count(s, A_AIC7880_STCNT);
    if (!count) {
        s->regs[A_AIC7880_SSTAT0] |= 4;
        aic7880_dma_done(s);
        return;
    }
    if (!(s->regs[A_AIC7880_DFCNTRL] & 0x20)) {
        return;
    }
    if (!(s->regs[A_AIC7880_DFCNTRL] & 4)) {
        aic7880_error(s, "COMMAND DMA direction is unsupported");
        return;
    }
    if (s->expected_phase != 0x80) {
        aic7880_update_scsi_irq(s);
        return;
    }
    while (count && !s->error_pending) {
        aic7880_host_dma(s);
        if (s->error_pending || !s->host_fifo_len) {
            break;
        }
        if (!aic7880_collect_cdb(s, s->host_fifo[s->host_fifo_read])) {
            break;
        }
        s->host_fifo_read++;
        s->host_fifo_len--;
        s->command_dma_wait = true;
        aic7880_pio_present(s);
        aic7880_advance_scsi(s, 1);
        aic7880_fifo_status(s);
        count--;
        if (s->cdb_len == s->cdb_need) {
            /* Publish COMMAND progress before the target can call back. */
            s->command_fifo_stale = s->host_fifo_len != 0;
            aic7880_start_request(s);
            return;
        }
    }
    aic7880_update_scsi_irq(s);
}

static void aic7880_release_identity(AIC7880State *s)
{
    s->reselected = false;
    s->tagged = false;
    s->identity_valid = false;
    s->target = s->initiator = 0;
    s->selection_wide = false;
}

static void aic7880_bus_free_qualify(AIC7880State *s)
{
    int64_t origin = aic7880_event_time_ns(s);

    timer_mod(s->bus_free_timer, origin + 400);
    trace_aic7880_bus_free(PCI_DEVICE(s)->devfn, false, origin,
                          qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                          s->regs[A_AIC7880_SSTAT1],
                          s->regs[A_AIC7880_SIMODE1]);
}

static void aic7880_bus_free_timer_cb_impl(void *opaque)
{
    AIC7880State *s = opaque;

    if (!s->selected && !s->selection_pending && !s->peer_reselection &&
        (!s->req || s->peer_nexus_disconnected)) {
        if (!s->peer_nexus_disconnected) {
            aic7880_release_identity(s);
        }
        s->expected_phase = 0;
        s->signal_outputs = 0;
        s->initiator_atn = false;
        aic7880_manual_clear(s);
        s->regs[A_AIC7880_SSTAT1] |= 0x08;
        trace_aic7880_bus_free(PCI_DEVICE(s)->devfn, true,
                              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                              s->regs[A_AIC7880_SSTAT1],
                              s->regs[A_AIC7880_SIMODE1]);
        aic7880_update_scsi_irq(s);
        aic7880_bus_arbitrate(s);
    }
}

static void aic7880_bus_free_timer_cb(void *opaque)
{
    AIC7880State *s = opaque;

    aic7880_seq_invalidate(s);
    aic7880_bus_free_timer_cb_impl(opaque);
    aic7880_run(s);
}

static void aic7880_selection_timer_cb_impl(void *opaque)
{
    AIC7880State *s = opaque;

    if (!s->selection_pending) {
        return;
    }
    s->selection_pending = false;
    s->regs[A_AIC7880_SCSISIGI] &= ~0x08;
    s->regs[A_AIC7880_SSTAT1] |= 0x80;
    aic7880_bus_free_qualify(s);
    aic7880_update_scsi_irq(s);
}

static void aic7880_selection_timer_cb(void *opaque)
{
    AIC7880State *s = opaque;

    aic7880_seq_invalidate(s);
    aic7880_selection_timer_cb_impl(opaque);
    aic7880_run(s);
}

static void aic7880_selection_timer_update(AIC7880State *s, uint8_t old)
{
    uint8_t control = s->regs[A_AIC7880_SXFRCTL1];
    int64_t interval;

    if (!s->selection_pending || !(control & 0x04)) {
        timer_del(s->selection_timer);
        return;
    }
    if (timer_pending(s->selection_timer) && !((old ^ control) & 0x1c)) {
        return;
    }
    /* Selected timing policy; the sibling's first table entry conflicts. */
    interval = 256000000LL >> ((control >> 3) & 3);
    timer_mod(s->selection_timer,
              aic7880_event_time_ns(s) + interval);
}

static void aic7880_cancel_selection(AIC7880State *s)
{
    timer_del(s->selection_timer);
    if (s->selection_pending) {
        s->selection_pending = false;
        s->regs[A_AIC7880_SCSISIGI] &= ~0x08;
        aic7880_bus_free_qualify(s);
    }
}

static void aic7880_select(AIC7880State *s)
{
    uint8_t target = (s->regs[A_AIC7880_SCSIID] >> 4) & 0x0f;
    uint8_t initiator = s->regs[A_AIC7880_SCSIID] & 0x0f;
    bool wide = s->regs[A_AIC7880_SBLKCTL] & R_AIC7880_SBLKCTL_SELWIDE_MASK;

    if (s->reselected) {
        s->selection_armed = true;
        return;
    }
    s->selection_armed = false;
    if (target == initiator || (!wide && initiator > 7)) {
        aic7880_error(s, "unsupported initiator selection address");
        return;
    }
    if (s->selected || s->selection_pending || s->req || s->peer_reselection) {
        aic7880_error(s, "selection while SCSI bus is occupied");
        return;
    }
    timer_del(s->selection_timer);
    if (timer_pending(s->bus_free_timer)) {
        /* Approximation: selected within 400 ns, the free bus still counts. */
        timer_del(s->bus_free_timer);
        s->regs[A_AIC7880_SSTAT1] |= 0x08;
    }
    s->target = target;
    s->initiator = initiator;
    s->selection_wide = wide;
    s->identity_valid = true;
    s->peer_nexus_disconnected = false;
    s->peer_nexus_saved = false;
    s->peer_nexus_message = 0;
    s->lun = 0;
    s->disconnect_allowed = false;
    s->cdb_len = s->cdb_need = 0;
    s->command_dma_wait = false;
    s->command_fifo_stale = false;
    s->initiator_atn = false;
    s->identify_seen = false;
    s->message_out_len = 0;
    s->message_out_taken = false;
    s->next = AIC_NEXT_COMMAND;
    s->tagged = false;
    s->msg_in_len = s->msg_in_pos = 0;
    s->selected = (wide || target < 8) &&
                  scsi_device_find(&s->bus, 0, target, 0) != NULL;
    if (s->selected) {
        s->initiator_atn = s->regs[A_AIC7880_SCSISEQ] & 0x08;
        s->phase = s->initiator_atn ? AIC_PHASE_MSG_OUT : AIC_PHASE_COMMAND;
        s->regs[A_AIC7880_SCSISIGI] = s->initiator_atn ? SCSI_SIG_MSG_OUT :
                                 SCSI_SIG_COMMAND;
        s->regs[A_AIC7880_SSTAT0] = (s->regs[A_AIC7880_SSTAT0] & ~0x10) | 0x42;
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
    } else {
        s->selection_pending = true;
        s->regs[A_AIC7880_SCSISIGI] = 0x08;
        s->regs[A_AIC7880_SSTAT0] = (s->regs[A_AIC7880_SSTAT0] & ~0x42) | 0x10;
        aic7880_selection_timer_update(s, 0);
        aic7880_update_scsi_irq(s);
    }
}

static bool aic7880_message_complete(AIC7880State *s)
{
    return s->message_out_len >= 2 &&
           s->message_out_len == s->message_out[1] + 2;
}

/* Answer a transfer negotiation with the initiator's values, within ours. */
static unsigned aic7880_negotiate(AIC7880State *s, uint8_t *reply)
{
    const uint8_t *m = s->message_out;

    memcpy(reply, m, s->message_out_len);
    /* message_out takes only these two. */
    if (m[2] == EXT_SDTR) {
        reply[3] = MAX(m[3], AIC_SYNC_PERIOD_MIN);
        reply[4] = MIN(m[4], AIC_SYNC_OFFSET_MAX);
    } else {
        reply[3] = s->selection_wide ? MIN(m[3], 1) : 0;
    }
    return s->message_out_len;
}

static void aic7880_next(AIC7880State *s);

static void aic7880_finish_message_out(AIC7880State *s)
{
    if (s->phase != AIC_PHASE_MSG_OUT || !s->identify_seen ||
        s->initiator_atn ||
        (s->message_out_len && !aic7880_message_complete(s))) {
        return;
    }
    if (aic7880_message_complete(s)) {
        uint8_t reply[sizeof(s->msg_in)];
        unsigned len = aic7880_negotiate(s, reply);

        s->message_out_len = 0;
        aic7880_msg_in(s, reply, len);
        return;
    }
    aic7880_next(s);
}

/* An aborting message ends the connection with no status. */
static void aic7880_leave_bus(AIC7880State *s)
{
    s->selected = false;
    s->initiator_atn = false;
    s->identify_seen = false;
    s->message_out_len = 0;
    s->msg_in_len = 0;
    s->next = AIC_NEXT_COMMAND;
    s->lun = 0;
    s->disconnect_allowed = false;
    s->phase = AIC_PHASE_BUS_FREE;
    s->signal_outputs = 0;
    aic7880_manual_clear(s);
    s->expected_phase = 0;
    s->regs[A_AIC7880_SCSISIGI] = 0;
    s->regs[A_AIC7880_SSTAT0] &= ~0x62;
    aic7880_release_identity(s);
    aic7880_bus_free_qualify(s);
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
}

/* A connection given up without status takes its command with it. */
static void aic7880_drop_connected(AIC7880State *s)
{
    AICNexus *n = s->reconnect;

    if (s->req) {
        scsi_req_cancel(s->req);
    }
    if (n) {
        s->reconnect = NULL;
        QTAILQ_REMOVE(&s->nexus, n, next);
        if (n->req) {
            scsi_req_cancel(n->req);
            scsi_req_unref(n->req);
        }
        g_free(n);
    }
}

static void aic7880_abort_connection(AIC7880State *s, uint8_t message)
{
    BusChild *kid;

    if (message == MSG_BUS_DEVICE_RESET) {
        aic7880_nexus_abort(s, s->target, -1, -1);
        QTAILQ_FOREACH(kid, &BUS(&s->bus)->children, sibling) {
            SCSIDevice *dev = SCSI_DEVICE(kid->child);

            if (dev->id == s->target) {
                device_cold_reset(DEVICE(dev));
                sgi_scsi_cd_device_reset(dev);
            }
        }
        memset(s->held_sense_len[s->target], 0,
               sizeof(s->held_sense_len[s->target]));
    } else if (!s->identify_seen) {
        /* No logical unit is named yet, so no command is affected. */
    } else if (message == MSG_ABORT_TAG) {
        if (s->tagged) {
            aic7880_nexus_abort(s, s->target, s->lun, s->tag);
        }
    } else {
        aic7880_nexus_abort(s, s->target, s->lun, -1);
        s->held_sense_len[s->target][s->lun] = 0;
    }
    aic7880_drop_connected(s);
    aic7880_leave_bus(s);
}

/* The target gives the command up so that the initiator can retry it. */
static void aic7880_initiator_error(AIC7880State *s)
{
    static const SCSISense sense = { .key = ABORTED_COMMAND, .asc = 0x48 };

    aic7880_drop_connected(s);
    s->next = AIC_NEXT_COMMAND;
    s->held_sense_len[s->target][s->lun] =
        scsi_build_sense_buf(s->held_sense[s->target][s->lun], AIC_SENSE_LEN,
                             sense, true);
    s->msg_in_len = s->msg_in_pos = 0;
    s->message_out_len = 0;
    s->phase = AIC_PHASE_STATUS;
    s->regs[A_AIC7880_SCSIDATL] = CHECK_CONDITION;
    s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_STATUS;
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
}

/* MESSAGE PARITY ERROR asks for the whole last message again. */
static void aic7880_resend_message(AIC7880State *s)
{
    if (!s->msg_in_len) {
        /* Nothing was sent: the target goes to bus free. */
        aic7880_drop_connected(s);
        aic7880_leave_bus(s);
        return;
    }
    s->message_out_len = 0;
    aic7880_msg_in_from(s, s->msg_in_len == 3 && s->msg_in_pos ? 1 : 0);
}

static void aic7880_message_out(AIC7880State *s, uint8_t val)
{
    unsigned n = s->message_out_len;

    s->message_out_taken = true;
    if (!s->identify_seen) {
        if (val == MSG_ABORT || val == MSG_ABORT_TAG ||
            val == MSG_CLEAR_QUEUE || val == MSG_BUS_DEVICE_RESET) {
            aic7880_abort_connection(s, val);
            return;
        }
        if ((val & 0xb8) != MSG_IDENTIFY) {
            aic7880_error(s, "unsupported Message Out byte");
            return;
        }
        s->lun = val & 7;
        s->disconnect_allowed = val & 0x40;
        s->identify_seen = true;
    } else if (!n && (val & 0xb8) == MSG_IDENTIFY && (val & 7) == s->lun) {
        /* SCSI-2 6.6.7: a second one may change only the privilege. */
        s->disconnect_allowed = val & 0x40;
    } else if (!n && (val == MSG_ABORT || val == MSG_ABORT_TAG ||
                      val == MSG_CLEAR_QUEUE || val == MSG_BUS_DEVICE_RESET)) {
        aic7880_abort_connection(s, val);
        return;
    } else if (!n && val == MSG_INITIATOR_ERROR) {
        aic7880_initiator_error(s);
        return;
    } else if (!n && val == MSG_PARITY_ERROR) {
        aic7880_resend_message(s);
        return;
    } else if (!n && (val == MSG_NOP || val == MSG_REJECT)) {
        /* A rejected DISCONNECT keeps the target on the bus. */
        if (val == MSG_REJECT && s->next == AIC_NEXT_DISCONNECT &&
            s->msg_in[0] == MSG_DISCONNECT) {
            s->next = AIC_NEXT_RECONNECT;
        }
        /* With ATN up the target wants another byte before CLRATNO ends. */
        s->message_out_taken = false;
    } else if (!n && ((val == MSG_EXTENDED && !aic7880_tag_owed(s)) ||
                      (val >= MSG_SIMPLE_TAG && val <= MSG_ORDERED_TAG))) {
        s->message_out[s->message_out_len++] = val;
    } else if (n == 1 && s->message_out[0] >= MSG_SIMPLE_TAG) {
        s->tagged = true;
        s->tag = val;
        s->message_out_len = 0;
        s->message_out_taken = false;
    } else {
        if (!n || aic7880_message_complete(s) || n == sizeof(s->message_out) ||
            (n == 1 && val != 2 && val != 3) ||
            (n == 2 && val != (s->message_out[1] == 3 ? EXT_SDTR
                                                      : EXT_WDTR))) {
            aic7880_error(s, "unsupported extended Message Out");
            return;
        }
        s->message_out[s->message_out_len++] = val;
    }
    aic7880_pio_present(s);
    aic7880_finish_message_out(s);
}

static void aic7880_scsi_reset(AIC7880State *s)
{
    timer_del(s->selection_timer);
    timer_del(s->bus_free_timer);
    s->selection_pending = false;
    /* Before the cancels, which arbitrate for the bus. */
    s->selection_armed = false;
    aic7880_release_identity(s);
    if (s->req) {
        scsi_req_cancel(s->req);
    }
    aic7880_nexus_abort(s, -1, -1, -1);
    memset(s->held_sense_len, 0, sizeof(s->held_sense_len));
    /* A bus reset restarts a stopped chip; only CHIPRST clears ILLOPCODE. */
    s->error_pending = s->error & 0x04;
    s->msg_in_len = s->msg_in_pos = 0;
    bus_cold_reset(BUS(&s->bus));
    sgi_scsi_cd_bus_reset(&s->bus);
    s->selected = false;
    s->lun = 0;
    s->disconnect_allowed = false;
    s->initiator_atn = false;
    s->identify_seen = false;
    s->message_out_len = 0;
    s->message_out_taken = false;
    s->next = AIC_NEXT_COMMAND;
    s->peer_reselection = false;
    s->peer_nexus_disconnected = false;
    s->peer_nexus_saved = false;
    s->peer_nexus_message = 0;
    s->peer_messages_active = s->peer_message_hold = false;
    s->peer_message_pos = 0;
    s->peer_hold_data_in = false;
    s->peer_data_in_pending = false;
    s->peer_faulted_command = false;
    s->peer_data_len = s->peer_data_pos = 0;
    s->phase = AIC_PHASE_BUS_FREE;
    s->signal_outputs = 0;
    aic7880_manual_clear(s);
    s->expected_phase = 0;
    s->cdb_len = s->cdb_need = 0;
    s->command_dma_wait = false;
    s->command_fifo_stale = false;
    s->regs[A_AIC7880_SCSISEQ] = 1;
    s->regs[A_AIC7880_SCSISIGI] = 0;
    s->regs[A_AIC7880_SSTAT0] = 0;
    s->regs[A_AIC7880_SSTAT1] = 0x08 | (s->regs[A_AIC7880_SSTAT1] & 0x04);
    aic7880_update_scsi_irq(s);
}

static void aic7880_chip_reset(AIC7880State *s)
{
    aic7880_seq_stop(s, "reset");
    s->seq_deadline_ns = 0;
    timer_del(s->selection_timer);
    timer_del(s->bus_free_timer);
    s->selection_pending = false;
    s->selection_armed = false;
    aic7880_release_identity(s);
    if (s->req) {
        scsi_req_cancel(s->req);
    }
    s->tagged = false;
    memset(s->held_sense_len, 0, sizeof(s->held_sense_len));
    s->tag = 0;
    s->msg_in_len = s->msg_in_pos = 0;
    memset(s->regs, 0, sizeof(s->regs));
    memset(s->cdb, 0, sizeof(s->cdb));
    s->error = 0;
    s->parity_break_pending = false;
    s->error_serial = 0;
    s->cdb_len = s->cdb_need = s->target = 0;
    s->command_dma_wait = false;
    s->command_fifo_stale = false;
    s->phase = AIC_PHASE_BUS_FREE;
    s->signal_outputs = 0;
    aic7880_manual_clear(s);
    s->expected_phase = 0;
    s->qout_head = s->qout_tail = s->qout_count = 0;
    s->qin_head = s->qin_tail = s->qin_count = 0;
    memset(s->return_pc, 0, sizeof(s->return_pc));
    s->return_ptr = 0;
    s->stack_byte = 0;
    s->scsi_data_len = s->scsi_data_pos = 0;
    s->host_fifo_read = 0;
    s->host_fifo_write = 0;
    s->host_fifo_len = 0;
    s->host_fifo_scsi = false;
    s->host_dma_active = false;
    s->host_request_pending = false;
    s->selected = false;
    s->lun = 0;
    s->disconnect_allowed = false;
    s->initiator_atn = false;
    s->identify_seen = false;
    s->message_out_len = 0;
    s->message_out_taken = false;
    s->next = AIC_NEXT_COMMAND;
    s->peer_reselection = false;
    s->peer_nexus_disconnected = false;
    s->peer_nexus_saved = false;
    s->peer_nexus_message = 0;
    s->peer_scsi_irq_latched = false;
    s->peer_messages_active = s->peer_message_hold = false;
    s->peer_message_pos = 0;
    s->peer_hold_data_in = false;
    s->peer_data_in_pending = false;
    s->peer_last_parity_bad = false;
    s->peer_faulted_command = false;
    s->peer_data_len = s->peer_data_pos = 0;
    s->maskable_break_pending = false;
    s->error_pending = false;
    s->regs[A_AIC7880_DFSTATUS] =
        R_AIC7880_DFSTATUS_FIFOQWDEMP_MASK |
        R_AIC7880_DFSTATUS_FIFOEMP_MASK;
    s->regs[A_AIC7880_SBLKCTL] = 0xc2; /* Selected native wide connection. */
    s->regs[A_AIC7880_SEQCTL] = AIC7880_SEQCTL_RESET;
    s->regs[A_AIC7880_BRKADDR1] = AIC7880_BRKADDR1_RESET;
    s->regs[A_AIC7880_HCNTRL] = R_AIC7880_HCNTRL_PAUSE_MASK |
                                R_AIC7880_HCNTRL_CHIPRST_MASK;
    s->seqaddr = 0;
    s->seqbyte = 0;
    /* After the pause is set, so a cancel cannot restart the sequencer. */
    aic7880_nexus_abort(s, -1, -1, -1);
    pci_set_irq(PCI_DEVICE(s), 0);
}

static void aic7880_reset_hold_impl(Object *obj, ResetType type)
{
    AIC7880State *s = AIC7880(obj);

    memset(s->seqram, 0, sizeof(s->seqram));
    memset(s->scb_ram, 0, sizeof(s->scb_ram));
    if (s->external_scb_ram) {
        pci_set_long(PCI_DEVICE(s)->config + 0x40, 0x600);
    }
    aic7880_chip_reset(s);
}

static void aic7880_reset_hold(Object *obj, ResetType type)
{
    AIC7880State *s = AIC7880(obj);

    aic7880_seq_invalidate(s);
    aic7880_reset_hold_impl(obj, type);
    sgi_scsi_cd_adapter_reset(DEVICE(s));
    aic7880_run(s);
}

static uint8_t aic7880_pci_status(AIC7880State *s)
{
    uint16_t status = pci_get_word(PCI_DEVICE(s)->config + PCI_STATUS);

    return ((status >> 11) & 0x1f) | ((status >> 3) & 0x20);
}

static uint8_t aic7880_error_status(AIC7880State *s)
{
    return s->error | (aic7880_pci_status(s) ? 0x40 : 0);
}

static void aic7880_nexus_message(AIC7880State *s, uint8_t message)
{
    s->peer_nexus_message = message;
    s->phase = AIC_PHASE_MSG_IN;
    s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_MSG_IN;
    s->regs[A_AIC7880_SCSIDATL] = message;
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
}

static void aic7880_nexus_message_done(AIC7880State *s)
{
    uint8_t message = s->peer_nexus_message;

    s->peer_nexus_message = 0;
    if (message == 4) { /* DISCONNECT. */
        s->peer_nexus_disconnected = true;
        s->selected = false;
        s->initiator_atn = false;
        s->phase = AIC_PHASE_BUS_FREE;
        s->signal_outputs = 0;
        aic7880_manual_clear(s);
        s->expected_phase = 0;
        s->regs[A_AIC7880_SCSISIGI] = 0;
        s->regs[A_AIC7880_SSTAT0] &= ~0x62;
        aic7880_bus_free_qualify(s);
    } else {
        if (message == 2) { /* SAVE DATA POINTER. */
            s->peer_nexus_saved = true;
            s->peer_nexus_saved_pos = s->scsi_data_pos;
        } else if (message == 3) { /* RESTORE POINTERS. */
            s->scsi_data_pos = s->peer_nexus_saved_pos;
        } else {
            s->peer_nexus_disconnected = false; /* IDENTIFY accepted. */
        }
        s->phase = AIC_PHASE_DATA;
        s->regs[A_AIC7880_SCSISIGI] = s->peer_nexus_signal;
    }
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
    if (message != 4) {
        aic7880_process_scsi_data(s);
    }
}

static unsigned aic7880_queue_slots(AIC7880State *s)
{
    return s->external_scb_ram ? 256 : AIC_SCB_PAGES;
}

static unsigned aic7880_queue_limit(AIC7880State *s)
{
    return s->external_scb_ram ? 255 : AIC_SCB_PAGES;
}

static unsigned aic7880_scb_index(AIC7880State *s, unsigned offset)
{
    /* High internal page bits alias under the selected model approximation. */
    unsigned pages = s->external_scb_ram ?
                     s->external_scb_size / AIC_SCB_PAGE_BYTES : AIC_SCB_PAGES;

    return (s->regs[A_AIC7880_SCBPTR] % pages) * AIC_SCB_PAGE_BYTES + offset;
}

static uint8_t aic7880_scb_parity(uint8_t value)
{
    return 1 ^ parity8(value);
}

static bool aic7880_scb_parity_bad(AIC7880State *s, unsigned index)
{
    return s->external_scb_width == 9 &&
           (PCI_DEVICE(s)->config[0x40] & 0x10) &&
           (s->regs[A_AIC7880_DSCOMMAND] & 0x20) &&
           s->scb_parity[index] != aic7880_scb_parity(s->scb_ram[index]);
}

static void aic7880_check_scb_parity(AIC7880State *s, unsigned index)
{
    if (!aic7880_scb_parity_bad(s, index)) {
        return;
    }
    s->error |= 0x20;
    if (!(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_FAILDIS_MASK)) {
        s->parity_break_pending = true;
        s->regs[A_AIC7880_INTSTAT] |= 8;
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        aic7880_seq_stop(s, "pause");
    }
    aic7880_update_irq(s);
}

static void aic7880_message_out_phase(AIC7880State *s)
{
    s->phase = AIC_PHASE_MSG_OUT;
    s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_MSG_OUT;
    s->identify_seen = true;
    s->message_out_len = 0;
    s->message_out_taken = false;
    /* A byte sampled or staged but not yet acknowledged is offered again. */
    aic7880_manual_clear(s);
    aic7880_pio_present(s);
    aic7880_update_scsi_irq(s);
}

/* The request waits as a disconnected one does, with the target still here. */
static void aic7880_park(AIC7880State *s, bool in_data)
{
    AICNexus *n = g_new0(AICNexus, 1);

    n->req = s->req;
    n->target = s->target;
    n->lun = s->lun;
    n->tagged = s->tagged;
    n->tag = s->tag;
    n->in_data = in_data;
    QTAILQ_INSERT_TAIL(&s->nexus, n, next);
    s->req = NULL;
    s->reconnect = n;
    s->command_dma_wait = false;
    s->command_fifo_stale = false;
    s->next = AIC_NEXT_RECONNECT;
}

/*
 * Go to Message Out from COMMAND or a data phase.  STATUS and Message In
 * finish their byte or message first (aic7880_pio_advance).
 */
static void aic7880_attention(AIC7880State *s)
{
    if (!s->initiator_atn || !s->selected || (s->signal_outputs & 1)) {
        return;
    }
    if (s->phase == AIC_PHASE_COMMAND) {
        s->msg_in_len = 0;
        if (s->req) {
            aic7880_park(s, false);
        }
        aic7880_message_out_phase(s);
    } else if (s->phase == AIC_PHASE_DATA) {
        s->msg_in_len = 0;
        if (s->req && s->req->cmd.mode == SCSI_XFER_FROM_DEV) {
            aic7880_auto_flush(s);
        }
        if (s->scsi_data_len || !s->req) {
            /* A cancelled request leaves nothing to park: next() frees. */
            s->next = AIC_NEXT_DATA;
        } else {
            aic7880_park(s, true);
        }
        aic7880_message_out_phase(s);
        if ((s->regs[A_AIC7880_DFCNTRL] & 0x0a) == 0x0a) {
            aic7880_host_dma(s);
        }
    }
}

/* The messages are over and ATN is clear. */
static void aic7880_next(AIC7880State *s)
{
    if (aic7880_tag_owed(s)) {
        aic7880_msg_in_from(s, 1);
        return;
    }
    if (s->next == AIC_NEXT_STATUS_DONE) {
        static const uint8_t complete = MSG_COMMAND_COMPLETE;

        s->next = AIC_NEXT_BUS_FREE;
        aic7880_msg_in(s, &complete, 1);
        return;
    }
    if (s->next == AIC_NEXT_DISCONNECT) {
        static const uint8_t disconnect = MSG_DISCONNECT;

        /* Sent with ATN clear, it frees the bus; otherwise say it again. */
        if (s->phase != AIC_PHASE_MSG_IN || s->msg_in[0] != disconnect) {
            aic7880_msg_in(s, &disconnect, 1);
            return;
        }
        s->reconnect = NULL;
        s->next = AIC_NEXT_BUS_FREE;
    }
    s->msg_in_len = 0;
    if (s->next == AIC_NEXT_BUS_FREE) {
        aic7880_leave_bus(s);
    } else if (s->next == AIC_NEXT_RECONNECT && s->reconnect) {
        aic7880_resume(s);
    } else if (s->next == AIC_NEXT_DATA && s->req) {
        s->next = AIC_NEXT_COMMAND;
        s->phase = AIC_PHASE_DATA;
        s->regs[A_AIC7880_SCSISIGI] =
            s->req->cmd.mode == SCSI_XFER_FROM_DEV ? SCSI_SIG_DATA_IN :
            SCSI_SIG_DATA_OUT;
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
        if (s->scsi_data_len && s->scsi_data_pos == s->scsi_data_len &&
            !s->host_fifo_len) {
            SCSIRequest *req = s->req;

            s->scsi_data_len = s->scsi_data_pos = 0;
            aic7880_pio_present(s);
            scsi_req_continue(req);
        } else {
            aic7880_process_scsi_data(s);
        }
    } else if (!s->req && (s->next != AIC_NEXT_COMMAND ||
                           (s->cdb_need && s->cdb_len == s->cdb_need))) {
        /* The command is gone: cancelled, or its device unplugged. */
        aic7880_leave_bus(s);
    } else {
        s->next = AIC_NEXT_COMMAND;
        s->phase = AIC_PHASE_COMMAND;
        s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_COMMAND;
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
    }
}

static void aic7880_pio_advance(AIC7880State *s)
{
    if (s->phase == AIC_PHASE_DATA) {
        if (s->initiator_atn) {
            aic7880_attention(s);
        } else if (s->req && s->scsi_data_len &&
                   s->scsi_data_pos == s->scsi_data_len) {
            SCSIRequest *req = s->req;

            s->scsi_data_len = s->scsi_data_pos = 0;
            aic7880_pio_present(s);
            aic7880_update_scsi_irq(s);
            scsi_req_continue(req);
        } else {
            aic7880_pio_present(s);
            aic7880_update_scsi_irq(s);
        }
        return;
    }
    if (s->test_peer && s->peer_messages_active &&
        s->phase == AIC_PHASE_MSG_IN) {
        s->peer_message_pos++;
        if (s->peer_message_pos == ARRAY_SIZE(s->peer_messages)) {
            s->peer_messages_active = false;
            s->phase = AIC_PHASE_DATA;
            s->regs[A_AIC7880_SCSISIGI] = s->peer_nexus_signal;
            aic7880_pio_present(s);
        } else if (s->peer_message_hold) {
            /* Withhold REQ while retaining the previous latch/readiness. */
            s->regs[A_AIC7880_SCSISIGI] &= ~2;
            s->regs[A_AIC7880_SSTAT1] &= ~0x11;
        } else {
            s->regs[A_AIC7880_SCSIDATL] = s->peer_messages[s->peer_message_pos];
            aic7880_pio_present(s);
        }
        aic7880_update_scsi_irq(s);
        return;
    }
    if (s->phase == AIC_PHASE_MSG_IN && s->peer_nexus_message) {
        aic7880_nexus_message_done(s);
    } else if (s->phase == AIC_PHASE_STATUS) {
        s->next = AIC_NEXT_STATUS_DONE;
        s->msg_in_len = 0;
        if (s->initiator_atn) {
            aic7880_message_out_phase(s);
        } else {
            aic7880_next(s);
        }
    } else if (s->phase == AIC_PHASE_MSG_IN &&
               s->msg_in_pos + 1 < s->msg_in_len &&
               !(s->initiator_atn && aic7880_tag_owed(s))) {
        s->regs[A_AIC7880_SCSIDATL] = s->msg_in[++s->msg_in_pos];
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
    } else if (s->phase == AIC_PHASE_MSG_IN) {
        if (s->initiator_atn) {
            /* msg_in stays for a MESSAGE PARITY ERROR. */
            aic7880_message_out_phase(s);
        } else {
            aic7880_next(s);
        }
    }
}

static const char *aic7880_manual_refusal(AIC7880State *s)
{
    if (!s->selected ||
        ((s->regs[A_AIC7880_SXFRCTL0] & 8) &&
         s->phase != AIC_PHASE_STATUS && s->phase != AIC_PHASE_MSG_IN) ||
        (s->regs[A_AIC7880_DFCNTRL] & 0x38) || s->peer_reselection ||
        s->peer_nexus_disconnected || s->peer_data_in_pending ||
        s->peer_faulted_command ||
        (s->phase != AIC_PHASE_DATA && s->phase != AIC_PHASE_STATUS &&
         s->phase != AIC_PHASE_MSG_IN)) {
        return "manual PIO without an admitted selected phase";
    }
    if (s->phase == AIC_PHASE_DATA &&
        (s->host_fifo_len || s->host_dma_active || s->host_request_pending)) {
        return "manual DATA conflicts with FIFO or DMA";
    }
    return NULL;
}

static bool aic7880_manual_admitted(AIC7880State *s)
{
    const char *refusal = aic7880_manual_refusal(s);

    if (refusal) {
        aic7880_error(s, refusal);
    }
    return !refusal;
}

static bool aic7880_incoming(AIC7880State *s)
{
    return s->phase == AIC_PHASE_STATUS || s->phase == AIC_PHASE_MSG_IN ||
           (s->phase == AIC_PHASE_DATA && s->req &&
            s->req->cmd.mode == SCSI_XFER_FROM_DEV);
}

static uint8_t aic7880_bus_data(AIC7880State *s)
{
    if (s->signal_outputs & 1) {
        return s->manual_data;
    }
    if (s->phase == AIC_PHASE_DATA) {
        return scsi_req_get_buf(s->req)[s->scsi_data_pos];
    }
    return s->regs[A_AIC7880_SCSIDATL];
}

static void aic7880_signal_write(AIC7880State *s, uint8_t val)
{
    bool rising = (val & 1) && !(s->signal_outputs & 1);
    bool falling = !(val & 1) && (s->signal_outputs & 1);
    bool new_atn = (val & R_AIC7880_SCSISIGI_ATNI_MASK) && !s->initiator_atn;

    if (new_atn && s->peer_nexus_disconnected) {
        aic7880_error(s, "unsupported SCSISIGO attention request");
        return;
    }
    if (new_atn && !s->selected) {
        /* No target to hear it. */
        new_atn = false;
    }
    if (rising && (!aic7880_manual_admitted(s) ||
                   !(s->regs[A_AIC7880_SCSISIGI] & 2) ||
                   (!aic7880_incoming(s) && !s->manual_valid))) {
        aic7880_error(s, "manual ACK without a sampled or staged request");
        return;
    }
    s->expected_phase = val & AIC7880_PHASE_MASK;
    aic7880_pio_phase(s);
    if (new_atn) {
        s->initiator_atn = true;
        /* With ACK going up too, the byte moves first. */
        if (!rising) {
            aic7880_attention(s);
        }
    }
    /* A new expected phase qualifies this ACK before it can consume data. */
    if (rising && (s->regs[A_AIC7880_SSTAT1] & 0x10)) {
        s->signal_outputs = val & 0x0c;
        aic7880_attention(s);
        aic7880_update_scsi_irq(s);
        return;
    }
    if (rising && aic7880_incoming(s)) {
        s->manual_data = aic7880_bus_data(s);
        s->manual_valid = true;
    }
    s->signal_outputs = val & 0x0d; /* Initiator REQO has no effect. */
    if (rising) {
        if (s->phase == AIC_PHASE_DATA) {
            if (!aic7880_incoming(s)) {
                scsi_req_get_buf(s->req)[s->scsi_data_pos] = s->manual_data;
            }
            s->scsi_data_pos++;
        }
        s->regs[A_AIC7880_SCSISIGI] &= ~2;
        s->regs[A_AIC7880_SSTAT1] &= ~0x11;
        /* Explicit ACK is not a data-latch access. */
        if (!(s->regs[A_AIC7880_SXFRCTL0] & 8)) {
            s->regs[A_AIC7880_SSTAT0] &= ~2;
        }
    } else if (falling) {
        aic7880_manual_clear(s);
        aic7880_pio_advance(s);
    }
    aic7880_update_scsi_irq(s);
}

static uint8_t aic7880_dscommand(AIC7880State *s)
{
    uint16_t cmd = pci_get_word(PCI_DEVICE(s)->config + PCI_COMMAND);

    return (s->regs[A_AIC7880_DSCOMMAND] & 0xf0) |
           ((cmd & PCI_COMMAND_MASTER) ? 1 : 0) |
           ((cmd & PCI_COMMAND_INVALIDATE) ? 2 : 0) |
           ((cmd & PCI_COMMAND_PARITY) ? 4 : 0) |
           ((cmd & PCI_COMMAND_SERR) ? 8 : 0);
}

/* No SEEPROM and no other port user: granted at once, MD0 pulled up. */
static uint8_t aic7880_seectl(AIC7880State *s)
{
    uint8_t ctl = s->regs[A_AIC7880_SEECTL] & 0x2e;

    return ctl | 0x10 | ((ctl & 0x20) ? 0x01 : 0x40);
}

static uint8_t aic7880_qinfifo_pop(AIC7880State *s)
{
    unsigned int count_before = s->qin_count;
    uint8_t id = 0xff;

    if (s->qin_count) {
        id = s->qin[s->qin_head];
        s->qin_head = (s->qin_head + 1) % aic7880_queue_slots(s);
        s->qin_count--;
    }
    trace_aic7880_qinfifo(PCI_DEVICE(s)->devfn, false, id, count_before,
                          s->qin_count, s->regs[A_AIC7880_HCNTRL] &
                          R_AIC7880_HCNTRL_PAUSE_MASK, s->running,
                          count_before != 0);
    return id;
}

static uint8_t aic7880_odd_read(const char *reason, uint8_t value)
{
    qemu_log_mask(LOG_GUEST_ERROR, "aic7880: %s\n", reason);
    return value;
}

static uint64_t aic7880_read_impl(void *opaque, hwaddr addr, unsigned size)
{
    AIC7880State *s = opaque;

    addr &= AIC_REG_SPACE - 1;
    if (addr == A_AIC7880_QINFIFO) {
        /* IRIX drains the queue before it resets the bus. */
        return aic7880_qinfifo_pop(s);
    }
    if (addr == A_AIC7880_HCNTRL || addr == A_AIC7880_INTSTAT ||
        addr == A_AIC7880_ERROR || addr == A_AIC7880_QOUTCNT) {
        uint8_t value = addr == A_AIC7880_QOUTCNT ? s->qout_count :
                        addr == A_AIC7880_ERROR ? aic7880_error_status(s) :
                        s->regs[addr];

        trace_aic7880_host_reg(PCI_DEVICE(s)->devfn, false, addr, value,
                               ldl_le_p(&s->regs[0x88]),
                               aic7880_count(s, 0x8c),
                               s->regs[A_AIC7880_DFCNTRL],
                               s->regs[A_AIC7880_INTSTAT]);
    }

    if (addr == A_AIC7880_SCSIDATL) {
        uint8_t data = s->regs[A_AIC7880_SCSIDATL];

        /* A read with nothing to take returns the latch: it never stops. */
        if (!s->running &&
            !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK)) {
            return aic7880_odd_read("unpaused host SCSIDATL read", data);
        }
        if (!aic7880_incoming(s) || s->peer_reselection ||
            s->peer_data_in_pending || s->peer_faulted_command) {
            return aic7880_odd_read(
                "SCSIDATL read outside incoming PIO phase", data);
        }
        if ((s->signal_outputs & 1) && s->manual_valid) {
            if (s->regs[A_AIC7880_SXFRCTL0] & 8) {
                s->regs[A_AIC7880_SSTAT0] &= ~2;
            }
            return s->manual_data;
        }
        if (!s->selected || !(s->regs[A_AIC7880_SCSISIGI] & 2)) {
            return aic7880_odd_read("input data latch without target REQ",
                                    data);
        }
        if (!(s->regs[A_AIC7880_SXFRCTL0] & 8)) {
            const char *refusal = aic7880_manual_refusal(s);

            if (refusal) {
                return aic7880_odd_read(refusal, data);
            }
            data = aic7880_bus_data(s);
            if (!(s->signal_outputs & 1)) {
                s->manual_data = data;
                s->manual_valid = true;
            }
            return data;
        }
        if (s->phase == AIC_PHASE_DATA) {
            /* Automatic DATA PIO is unsupported: show the byte, no ACK. */
            return aic7880_odd_read("automatic DATA PIO is unsupported",
                                    aic7880_bus_data(s));
        }
        if (aic7880_pio_enabled(s)) {
            if (s->test_peer && s->peer_messages_active) {
                /* A held peer need not publish a replacement request. */
                s->regs[A_AIC7880_SSTAT0] &= ~2;
            }
            aic7880_pio_advance(s);
        }
        return data;
    }
    if (addr >= A_AIC7880_SCB &&
        addr < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES) {
        unsigned offset = (s->regs[A_AIC7880_SCBCNT] & 0x80) ?
                          s->regs[A_AIC7880_SCBCNT] & 0x1f :
                          addr - A_AIC7880_SCB;
        unsigned index = aic7880_scb_index(s, offset);
        uint8_t data = s->scb_ram[index];

        if (s->external_scb_ram) {
            aic7880_check_scb_parity(s, index);
        }
        if (s->regs[A_AIC7880_SCBCNT] & 0x80) {
            s->regs[A_AIC7880_SCBCNT] = 0x80 | ((offset + 1) & 0x1f);
        }
        return data;
    }
    if ((addr >= A_AIC7880_SHADDR && addr < A_AIC7880_SHADDR + 4) ||
        (addr >= 0x88 && addr <= 0x8e) ||
        addr == A_AIC7880_DFCNTRL ||
        (addr >= 0x20 && addr <= 0x5f)) {
        return s->regs[addr];
    }
    if (addr == A_AIC7880_DFSTATUS) {
        aic7880_fifo_status(s);
        trace_aic7880_host_reg(PCI_DEVICE(s)->devfn, false, addr,
                               s->regs[addr],
                               ldl_le_p(&s->regs[0x88]),
                               aic7880_count(s, 0x8c),
                               s->regs[A_AIC7880_DFCNTRL],
                               s->regs[A_AIC7880_INTSTAT]);
        return s->regs[addr];
    }
    switch (addr) {
    case A_AIC7880_DSVENDID0 ... A_AIC7880_DSDEVID1:
        return PCI_DEVICE(s)->config[addr - A_AIC7880_DSVENDID0];
    case A_AIC7880_DSCOMMAND:
        return aic7880_dscommand(s);
    case A_AIC7880_DSLATTIME:
        /* Bits 7:2 copy the latency timer; HADDLDSEL reads 0 (no high page). */
        return PCI_DEVICE(s)->config[PCI_LATENCY_TIMER] & 0xfc;
    case A_AIC7880_BRDCTL:
        /* With BRDRW set, BRDDAT[7:5] read the undriven board pins. */
        return s->regs[addr] & ((s->regs[addr] & 4) ? 0x1c : 0xfc);
    case A_AIC7880_SEECTL:
        return aic7880_seectl(s);
    case A_AIC7880_SLEEPCTL:
        qemu_log_mask(LOG_UNIMP,
                      "aic7880: read of SLEEPCTL at 0x1c\n");
        return 0;
    case A_AIC7880_ALLONES:
        return 0xff;
    case A_AIC7880_ALLZEROS:
        return 0;
    case A_AIC7880_FUNCTION1:
        return 1u << ((s->regs[addr] >> 4) & 7);
    case A_AIC7880_SELID:
        return s->regs[addr];
    case A_AIC7880_SCSISIGI:
        return s->regs[addr] | s->signal_outputs |
               (s->initiator_atn ? R_AIC7880_SCSISIGI_ATNI_MASK : 0);
    case A_AIC7880_SCSISEQ:
    case A_AIC7880_SXFRCTL0:
    case A_AIC7880_SXFRCTL1:
    case A_AIC7880_SCSIID:
    case A_AIC7880_STCNT:
    case A_AIC7880_STCNT + 1:
    case A_AIC7880_STCNT + 2:
    case A_AIC7880_SCSIRATE:
    case A_AIC7880_SSTAT1:
    case A_AIC7880_SIMODE0:
    case A_AIC7880_SIMODE1:
    case A_AIC7880_SBLKCTL:
    case A_AIC7880_SEQCTL:
    case A_AIC7880_ACCUM:
    case A_AIC7880_SINDEX:
    case A_AIC7880_DINDEX:
    case A_AIC7880_FLAGS:
    case A_AIC7880_BRKADDR0:
    case A_AIC7880_BRKADDR1:
    case A_AIC7880_HCNTRL:
    case A_AIC7880_SCBPTR:
    case A_AIC7880_SCBCNT:
    case A_AIC7880_INTSTAT:
        return s->regs[addr];
    case A_AIC7880_SSTAT0:
        aic7880_dma_done(s);
        return s->regs[addr];
    case A_AIC7880_SCSIBUSL:
        if (!s->running &&
            !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "aic7880: unpaused host SCSIBUSL read\n");
        }
        if (s->phase == AIC_PHASE_DATA && aic7880_incoming(s) &&
            !aic7880_manual_refusal(s) &&
            ((s->signal_outputs & 1) || (s->regs[A_AIC7880_SCSISIGI] & 2))) {
            return aic7880_bus_data(s);
        }
        if (s->selected &&
            (s->phase == AIC_PHASE_MSG_IN || s->phase == AIC_PHASE_STATUS)) {
            if ((s->signal_outputs & 1) && s->manual_valid) {
                return s->manual_data;
            }
            if (s->regs[A_AIC7880_SCSISIGI] & 2) {
                return s->regs[A_AIC7880_SCSIDATL];
            }
        }
        /* Nothing drives a free bus; otherwise show the last byte latched. */
        return aic7880_odd_read("unqualified SCSIBUSL data",
                                s->selected ? s->regs[A_AIC7880_SCSIDATL] : 0);
    case A_AIC7880_DSPCISTATUS:
        return (s->regs[addr] & 0xc0) | aic7880_pci_status(s);
    case A_AIC7880_SEQRAM:
        if (!(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_LOADRAM_MASK) ||
            s->seqaddr >= AIC_SEQ_INSNS) {
            return 0xff;
        }
        addr = s->seqaddr * 4 + s->seqbyte;
        s->seqbyte = (s->seqbyte + 1) & 3;
        if (s->seqbyte == 0) {
            s->seqaddr++;
        }
        return s->seqram[addr];
    case A_AIC7880_SEQADDR0:
        return s->seqaddr & 0xff;
    case A_AIC7880_SEQADDR1:
        return (s->seqaddr >> 8) & 1;
    case A_AIC7880_STACK: {
        uint8_t data = s->return_pc[s->return_ptr] >> (8 * s->stack_byte);

        if (s->stack_byte) {
            s->return_ptr = (s->return_ptr + 1) % ARRAY_SIZE(s->return_pc);
        }
        s->stack_byte ^= 1;
        return data;
    }
    case A_AIC7880_ERROR:
        return aic7880_error_status(s);
    case A_AIC7880_RSVD_8F:
        return 0;
    case A_AIC7880_DFDAT:
        if (!aic7880_host_fifo_accessible(s)) {
            aic7880_error(s, "DFDAT mixed with SCSI data path");
            return 0xff;
        }
        if (!s->host_fifo_len) {
            aic7880_error(s, "DFDAT read from empty FIFO");
            return 0xff;
        }
        uint8_t data = s->host_fifo[s->host_fifo_read++];

        s->host_fifo_len--;
        aic7880_fifo_status(s);
        aic7880_host_dma(s);
        return data;
    case A_AIC7880_QOUTFIFO:
        if (s->qout_count) {
            uint8_t id = s->qout[s->qout_head];

            s->qout_head = (s->qout_head + 1) % aic7880_queue_slots(s);
            s->qout_count--;
            return id;
        }
        return 0xff;
    case A_AIC7880_QOUTCNT:
        return s->qout_count;
    case A_AIC7880_QINCNT:
        return s->qin_count;
    case A_AIC7880_DINDIR:
        qemu_log_mask(LOG_UNIMP,
                      "aic7880: host read of DINDIR is unsupported\n");
        aic7880_stop_diagnostic(s);
        return 0xff;
    default:
        qemu_log_mask(LOG_UNIMP, "aic7880: read of unsupported register "
                      "0x%02" HWADDR_PRIx "\n", addr);
        aic7880_stop_diagnostic(s);
        return 0xff;
    }
}

static uint64_t aic7880_read(void *opaque, hwaddr addr, unsigned size)
{
    AIC7880State *s = opaque;
    uint64_t value;

    aic7880_seq_invalidate(s);
    value = aic7880_read_impl(opaque, addr, size);
    aic7880_run(s);
    return value;
}

static void aic7880_write_impl(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    AIC7880State *s = opaque;
    uint8_t val = value;

    addr &= AIC_REG_SPACE - 1;
    if (s->running && (addr == A_AIC7880_SINDEX || addr == A_AIC7880_DINDEX ||
                       addr == A_AIC7880_SCBPTR || addr == A_AIC7880_SCBCNT)) {
        uint16_t at = s->seqaddr - 1;

        trace_aic7880_seq_index_write(PCI_DEVICE(s)->devfn, at,
            ldl_le_p(&s->seqram[at * 4]), addr, val,
            s->regs[A_AIC7880_SCBPTR], s->regs[A_AIC7880_SCBCNT]);
    }
    if ((addr >= 0x88 && addr <= 0x8e) ||
        addr == A_AIC7880_DFCNTRL || addr == A_AIC7880_HCNTRL) {
        trace_aic7880_host_reg(PCI_DEVICE(s)->devfn, true, addr, val,
                               ldl_le_p(&s->regs[0x88]),
                               aic7880_count(s, 0x8c),
                               s->regs[A_AIC7880_DFCNTRL],
                               s->regs[A_AIC7880_INTSTAT]);
    }

    if (addr >= A_AIC7880_SCB &&
        addr < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES) {
        unsigned offset = (s->regs[A_AIC7880_SCBCNT] & 0x80) ?
                          s->regs[A_AIC7880_SCBCNT] & 0x1f :
                          addr - A_AIC7880_SCB;

        unsigned index = aic7880_scb_index(s, offset);

        s->scb_ram[index] = val;
        if (s->external_scb_ram && s->external_scb_width == 9) {
            s->scb_parity[index] = aic7880_scb_parity(val);
        }
        if (s->regs[A_AIC7880_SCBCNT] & 0x80) {
            s->regs[A_AIC7880_SCBCNT] = 0x80 | ((offset + 1) & 0x1f);
        }
        return;
    }
    if ((addr >= 0x20 && addr <= 0x5f) ||
        (addr >= A_AIC7880_SHADDR && addr < A_AIC7880_SHADDR + 4) ||
        (addr >= 0x88 && addr <= 0x8e) ||
        (addr >= A_AIC7880_STCNT && addr < A_AIC7880_STCNT + 3)) {
        s->regs[addr] = val;
        if (addr >= 0x88 && addr <= 0x8b) {
            s->regs[A_AIC7880_SHADDR + addr - 0x88] = val;
        }
        if (addr >= A_AIC7880_STCNT && addr < A_AIC7880_STCNT + 3) {
            if (aic7880_count(s, A_AIC7880_STCNT)) {
                s->regs[A_AIC7880_SSTAT0] &= ~0x04;
            } else if (aic7880_command_dma_owned(s) &&
                       (s->regs[A_AIC7880_DFCNTRL] & 0x10)) {
                s->regs[A_AIC7880_SSTAT0] |= 0x04;
            }
            aic7880_dma_done(s);
            aic7880_update_scsi_irq(s);
        }
        if (addr >= 0x8c && addr <= 0x8e && aic7880_count(s, 0x8c)) {
            s->regs[A_AIC7880_DFSTATUS] &= ~R_AIC7880_DFSTATUS_HDONE_MASK;
            aic7880_dma_done(s);
        }
        return;
    }
    switch (addr) {
    case A_AIC7880_DSVENDID0 ... A_AIC7880_DSDEVID1:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "aic7880: write to read-only register 0x%02" HWADDR_PRIx
                      "\n", addr);
        break;
    case A_AIC7880_BRDCTL:
        s->regs[addr] = val & 0xfc;
        break;
    case A_AIC7880_SEECTL:
        s->regs[addr] = val & 0x2e;
        break;
    case A_AIC7880_SLEEPCTL:
        qemu_log_mask(LOG_UNIMP,
                      "aic7880: write to SLEEPCTL at 0x1c\n");
        break;
    case A_AIC7880_DSCOMMAND:
        /* Bits 3:0 mirror PCI COMMAND; bits 7:4 are stored, only 5 acts. */
        s->regs[addr] = val & 0xf0;
        break;
    case A_AIC7880_SCSIRATE:
        s->regs[addr] = val;
        break;
    case A_AIC7880_CLRSINT0:
        s->regs[A_AIC7880_SSTAT0] &= ~(val & 0x7a);
        aic7880_update_scsi_irq(s);
        break;
    case A_AIC7880_CLRSINT1:
        s->regs[A_AIC7880_SSTAT1] &= ~(val & 0xef);
        if (val & 1) {
            s->regs[A_AIC7880_SSTAT1] &= ~0x10;
        }
        if ((val & 0x04) && s->peer_last_parity_bad) {
            s->regs[A_AIC7880_SSTAT1] |= 0x04;
        }
        if (val & 0x40) {
            s->initiator_atn = false;
            /* A Message Out with no byte yet still owes one. */
            if (s->message_out_taken) {
                aic7880_finish_message_out(s);
            }
        }
        aic7880_update_scsi_irq(s);
        break;
    case A_AIC7880_SIMODE0:
        if (val & ~0x66) {
            aic7880_error(s, "unsupported SIMODE0 event mask");
            break;
        }
        s->regs[addr] = val;
        aic7880_update_scsi_irq(s);
        break;
    case A_AIC7880_SIMODE1:
        if (val & ~0xbd) {
            aic7880_error(s, "unsupported SIMODE1 event mask");
            break;
        }
        s->regs[addr] = val;
        aic7880_update_scsi_irq(s);
        break;
    case A_AIC7880_SXFRCTL0: {
        bool pio_was_enabled = s->regs[addr] & 8;

        /* FAST20 (0x20) only clocks the bus faster, which is not modelled. */
        if (val & ~0xba) {
            aic7880_error(s, "unsupported SXFRCTL0 control");
            break;
        }
        if (((val ^ s->regs[addr]) & 8) && aic7880_manual_busy(s)) {
            aic7880_error(s, "PIO mode change during a manual byte");
            break;
        }
        if ((val & R_AIC7880_SXFRCTL0_CLRCHN_MASK) &&
            ((s->signal_outputs & 1) || (s->regs[A_AIC7880_DFCNTRL] & 0x30))) {
            aic7880_error(s, "channel clear during ACK or SCSI DMA");
            break;
        }
        if (val & R_AIC7880_SXFRCTL0_CLRSTCNT_MASK) {
            memset(&s->regs[A_AIC7880_STCNT], 0, 3);
            memset(&s->regs[A_AIC7880_SHADDR], 0, 4);
            s->regs[A_AIC7880_SSTAT0] &= ~0x04;
        }
        if (val & R_AIC7880_SXFRCTL0_CLRCHN_MASK) {
            /* The target request and PCI FIFO have separate ownership. */
            aic7880_manual_clear(s);
        }
        /* DFON is a latch; REQ#/ACK# filter timing is not modeled. */
        s->regs[addr] = val & 0xa8;
        if (!(val & 0x08)) {
            s->regs[A_AIC7880_SSTAT0] &= ~0x02;
            if (pio_was_enabled && s->phase == AIC_PHASE_DATA) {
                aic7880_pio_present(s);
            }
        } else if (!pio_was_enabled) {
            aic7880_pio_present(s);
        }
        if (!s->selected) {
            aic7880_pio_present(s);
        }
        aic7880_update_scsi_irq(s);
        break;
    }
    case A_AIC7880_SXFRCTL1: {
        uint8_t old = s->regs[addr];

        /* Neither O2 driver sets SWRAPEN. */
        if (val & 0x40) {
            aic7880_error(s, "unsupported SXFRCTL1 control");
            break;
        }
        /*
         * Ordinary targets lack parity metadata. ACTNEGEN/STPWEN are synthetic
         * electrical latches.
         */
        s->regs[addr] = val;
        aic7880_selection_timer_update(s, old);
        if (val & 0x80) {
            aic7880_process_scsi_data(s);
        }
        break;
    }
    case A_AIC7880_SCSISIGO:
        if (!s->running &&
            !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK)) {
            aic7880_error(s, "unpaused host SCSISIGO write");
            break;
        }
        aic7880_signal_write(s, val);
        aic7880_process_scsi_data(s);
        break;
    case A_AIC7880_SBLKCTL:
        if (val & ~0xea) {
            aic7880_error(s, "unsupported SBLKCTL control");
            break;
        }
        if (((val ^ s->regs[addr]) & R_AIC7880_SBLKCTL_SELWIDE_MASK) &&
            (s->identity_valid || s->req || s->peer_reselection ||
             s->phase == AIC_PHASE_DATA)) {
            aic7880_error(s, "connection width change on an occupied bus");
            break;
        }
        s->regs[addr] = val & ~0x08; /* SELBUSB is inert on one channel. */
        break;
    case A_AIC7880_DFCNTRL: {
        uint8_t old = s->regs[addr];
        bool command_was_owned = aic7880_command_dma_owned(s);

        if ((val & 0x38) && aic7880_manual_busy(s)) {
            aic7880_error(s, "DMA enable during a manual byte");
            break;
        }
        if (val & ~0x7f) {
            aic7880_error(s, "unsupported DFCNTRL control");
            break;
        }
        /* AIC-7870 DIRECTIONACK changes only with all enables clear. */
        if (s->regs[addr] & 0x38) {
            val = (val & ~0x04) | (s->regs[addr] & 0x04);
        }
        if ((s->regs[addr] & R_AIC7880_DFCNTRL_FIFOFLUSH_MASK) &&
            s->host_fifo_len &&
            !(val & (R_AIC7880_DFCNTRL_FIFORESET_MASK | 0x04))) {
            val |= R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
        }
        if (!(val & 0x10)) {
            s->regs[A_AIC7880_SSTAT0] &= ~4;
        }
        s->regs[addr] = val & ~R_AIC7880_DFCNTRL_FIFORESET_MASK;
        if (command_was_owned != aic7880_command_dma_owned(s)) {
            aic7880_pio_present(s);
        }
        if (val & R_AIC7880_DFCNTRL_FIFORESET_MASK) {
            /* A reset drops only the SCSI path's bytes with its request. */
            if (s->host_fifo_len && s->host_fifo_scsi && s->req &&
                !s->command_fifo_stale && !s->command_dma_wait) {
                scsi_req_cancel(s->req);
            }
            s->host_fifo_read = s->regs[0x88] & 7;
            s->host_fifo_write = s->host_fifo_read;
            s->host_fifo_len = 0;
            s->command_fifo_stale = false;
            s->host_request_pending = false;
            s->regs[A_AIC7880_DFSTATUS] =
                (s->regs[A_AIC7880_DFSTATUS] & ~R_AIC7880_DFSTATUS_HDONE_MASK) |
                R_AIC7880_DFSTATUS_FIFOQWDEMP_MASK |
                R_AIC7880_DFSTATUS_FIFOEMP_MASK;
            aic7880_fifo_status(s);
        }
        if ((val & R_AIC7880_DFCNTRL_FIFOFLUSH_MASK) &&
            (!s->host_fifo_len || (s->regs[addr] & 0x04))) {
            s->regs[addr] &= ~R_AIC7880_DFCNTRL_FIFOFLUSH_MASK;
        }
        /* REQINIT returns with a new REQ, not after CLRREQINIT. */
        if (s->phase == AIC_PHASE_DATA &&
            aic7880_dma_answers(s, old) != aic7880_dma_answers(s, val)) {
            aic7880_pio_present(s);
        }
        aic7880_host_dma(s);
        aic7880_process_scsi_data(s);
        aic7880_update_scsi_irq(s);
        break;
    }
    case A_AIC7880_DFDAT: {
        bool cdb_fifo = aic7880_cdb_fifo_writable(s);
        bool cdb_sent = s->cdb_need && s->cdb_len == s->cdb_need;

        if (!cdb_fifo && !aic7880_host_fifo_accessible(s)) {
            aic7880_error(s, "DFDAT mixed with SCSI data path");
            break;
        }
        if (s->host_fifo_len == sizeof(s->host_fifo)) {
            aic7880_error(s, "DFDAT write to full FIFO");
            break;
        }
        s->host_fifo[s->host_fifo_write++] = val;
        s->host_fifo_len++;
        aic7880_fifo_status(s);
        if (cdb_fifo) {
            /* Bytes past the CDB stay behind, as with command DMA. */
            s->command_fifo_stale |= cdb_sent;
            aic7880_process_scsi_data(s);
        }
        aic7880_host_dma(s);
        break;
    }
    case A_AIC7880_SCSIID:
    case A_AIC7880_SCBPTR:
    case A_AIC7880_SINDEX:
    case A_AIC7880_DINDEX:
    case A_AIC7880_BRKADDR0:
    case A_AIC7880_ACCUM:
    case A_AIC7880_FUNCTION1:
        s->regs[addr] = val;
        break;
    case A_AIC7880_NONE:
        break;
    case A_AIC7880_DSPCISTATUS:
        if (s->running) {
            aic7880_error(s, "sequencer write to DSPCISTATUS is unsupported");
            break;
        }
        s->regs[addr] = val & 0xc0;
        aic7880_host_dma(s);
        aic7880_process_scsi_data(s);
        break;
    case A_AIC7880_RSVD_8F:
        if (s->running) {
            aic7880_error(s, "sequencer write to reserved HCNT byte");
        }
        break;
    case A_AIC7880_DINDIR:
        qemu_log_mask(LOG_UNIMP,
                      "aic7880: host write to DINDIR is unsupported\n");
        aic7880_stop_diagnostic(s);
        break;
    case A_AIC7880_FLAGS:
        aic7880_error(s, "FLAGS is read-only");
        break;
    case A_AIC7880_BRKADDR1:
        if (val & 0x7e) {
            aic7880_error(s, "unsupported breakpoint control");
            break;
        }
        s->regs[addr] = val;
        break;
    case A_AIC7880_SCBCNT:
        s->regs[addr] = val & 0x9f;
        break;
    case A_AIC7880_QINFIFO: {
        unsigned int count_before = s->qin_count;
        bool paused = s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK;

        if (s->external_scb_ram &&
            s->qin_count == aic7880_queue_limit(s)) {
            break;
        }
        if (s->running || (!s->external_scb_ram && val >= AIC_SCB_PAGES) ||
            s->qin_count == aic7880_queue_limit(s)) {
            trace_aic7880_qinfifo(PCI_DEVICE(s)->devfn, true, val,
                                  count_before, count_before, paused,
                                  s->running, false);
            aic7880_error(s, "unsupported queue-in entry");
            break;
        }
        s->qin[s->qin_tail] = val;
        s->qin_tail = (s->qin_tail + 1) % aic7880_queue_slots(s);
        s->qin_count++;
        trace_aic7880_qinfifo(PCI_DEVICE(s)->devfn, true, val,
                              count_before, s->qin_count, paused,
                              s->running, true);
        if (!(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK) &&
            !(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_LOADRAM_MASK)) {
            aic7880_run(s);
        }
        break;
    }
    case A_AIC7880_SCSISEQ: {
        bool select = (val & 0x40) && !(s->regs[addr] & 0x40);

        if (val != 1 && (val & ~0x5a)) {
            aic7880_error(s, "unsupported SCSISEQ control");
            break;
        }
        if ((val & 0x40) && !s->running) {
            aic7880_error(s, "manual SCSI selection is unsupported");
            break;
        }
        if ((val & 1) && !(s->regs[addr] & 1)) {
            aic7880_scsi_reset(s);
        }
        s->regs[addr] = val;
        if (select && s->host_fifo_len && !s->reselected) {
            aic7880_error(s, "SCSI selection with host-only FIFO data");
        } else if (select) {
            aic7880_select(s);
        } else if (!(val & 0x40)) {
            s->selection_armed = false;
            aic7880_cancel_selection(s);
        }
        aic7880_bus_arbitrate(s);
        break;
    }
    case A_AIC7880_SCSIDATL:
        if (aic7880_command_dma_owned(s)) {
            aic7880_error(s, "command PIO while DMA owns the byte path");
            break;
        }
        if (!s->running &&
            !(s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK)) {
            aic7880_error(s, "unpaused host SCSIDATL write");
            break;
        }
        if (s->signal_outputs & 1) {
            aic7880_error(s, "SCSIDATL write while ACK is asserted");
            break;
        }
        if (s->phase == AIC_PHASE_DATA &&
            !(s->regs[A_AIC7880_SXFRCTL0] & 8)) {
            if (!aic7880_manual_admitted(s) || aic7880_incoming(s) ||
                !(s->regs[A_AIC7880_SCSISIGI] & 2)) {
                aic7880_error(s, "manual output without target DATA OUT REQ");
                break;
            }
            s->manual_data = val;
            s->manual_valid = true;
            break;
        }
        if (s->phase == AIC_PHASE_STATUS || s->phase == AIC_PHASE_MSG_IN) {
            aic7880_error(s, "SCSIDATL write in incoming PIO phase");
            break;
        }
        /* ATN drops before the last message byte, still a Message Out. */
        if (s->phase == AIC_PHASE_COMMAND && !s->req && !s->cdb_len &&
            s->identify_seen && s->expected_phase == 0xa0) {
            s->phase = AIC_PHASE_MSG_OUT;
            s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_MSG_OUT;
            aic7880_pio_present(s);
        }
        if (aic7880_pio_pending(s) && !aic7880_pio_enabled(s)) {
            break;
        }
        if (!s->running && s->phase != AIC_PHASE_MSG_OUT) {
            aic7880_error(s, "manual command PIO is unsupported");
            break;
        }
        if (s->phase == AIC_PHASE_MSG_OUT && s->selected) {
            aic7880_message_out(s, val);
            break;
        }
        if (s->phase != AIC_PHASE_COMMAND) {
            aic7880_error(s, "command PIO outside COMMAND phase");
            break;
        }
        aic7880_pio_retire(s);
        if (!aic7880_collect_cdb(s, val)) {
            break;
        }
        if (s->cdb_len == s->cdb_need) {
            aic7880_start_request(s);
        } else {
            aic7880_pio_present(s);
        }
        aic7880_update_scsi_irq(s);
        break;
    case A_AIC7880_SEQCTL: {
        uint8_t old = s->regs[A_AIC7880_SEQCTL];

        if (!s->running && (val & R_AIC7880_SEQCTL_PAUSEDIS_MASK)) {
            qemu_log_mask(LOG_UNIMP,
                          "aic7880: unsupported host SEQCTL control 0x%02x\n",
                          val);
            aic7880_stop_diagnostic(s);
            break;
        }
        if (val & R_AIC7880_SEQCTL_LOADRAM_MASK) {
            aic7880_seq_stop(s, "load");
        }
        if (val & R_AIC7880_SEQCTL_SEQRESET_MASK) {
            s->seqaddr = 0;
            s->seqbyte = 0;
        }
        if ((val ^ s->regs[A_AIC7880_SEQCTL]) & R_AIC7880_SEQCTL_LOADRAM_MASK) {
            s->seqbyte = 0;
        }
        s->regs[A_AIC7880_SEQCTL] = val & ~R_AIC7880_SEQCTL_SEQRESET_MASK;
        if ((old ^ val) & R_AIC7880_SEQCTL_FASTMODE_MASK) {
            trace_aic7880_seq_clock(PCI_DEVICE(s)->devfn, "rate",
                s->seq_deadline_ns, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                aic7880_seq_period_ns(s), s->regs[A_AIC7880_HCNTRL],
                s->regs[A_AIC7880_SEQCTL], s->regs[A_AIC7880_INTSTAT]);
        }
        aic7880_update_irq(s);
        aic7880_run(s);
        break;
    }
    case A_AIC7880_SEQRAM:
        if (!(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_LOADRAM_MASK) ||
            s->seqaddr >= AIC_SEQ_INSNS) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "aic7880: sequencer RAM write outside load mode\n");
            return;
        }
        s->seqram[s->seqaddr * 4 + s->seqbyte] = val;
        s->seqbyte = (s->seqbyte + 1) & 3;
        if (s->seqbyte == 0) {
            s->seqaddr++;
        }
        break;
    case A_AIC7880_SEQADDR0:
        s->seqaddr = (s->seqaddr & 0x100) | val;
        s->seqbyte = 0;
        break;
    case A_AIC7880_SEQADDR1:
        s->seqaddr = (s->seqaddr & 0xff) | ((val & 1) << 8);
        s->seqbyte = 0;
        break;
    case A_AIC7880_HCNTRL:
        if (val & R_AIC7880_HCNTRL_CHIPRST_MASK) {
            aic7880_chip_reset(s);
        } else {
            bool was_paused = s->regs[A_AIC7880_HCNTRL] &
                              R_AIC7880_HCNTRL_PAUSE_MASK;

            s->regs[A_AIC7880_HCNTRL] = val &
                (R_AIC7880_HCNTRL_INTEN_MASK | R_AIC7880_HCNTRL_PAUSE_MASK |
                 R_AIC7880_HCNTRL_SWINT_MASK | R_AIC7880_HCNTRL_POWRDN_MASK);
            if (val & R_AIC7880_HCNTRL_PAUSE_MASK) {
                aic7880_seq_stop(s, "pause");
            }
            aic7880_update_irq(s);
            if (was_paused && !(val & R_AIC7880_HCNTRL_PAUSE_MASK)) {
                aic7880_run(s);
            }
        }
        break;
    case A_AIC7880_CLRINT:
        if (s->external_scb_ram && (val & 0x10)) {
            s->error &= ~0x20;
            if (s->parity_break_pending && !(s->error & 4) &&
                !aic7880_pci_status(s) && !s->maskable_break_pending) {
                s->regs[A_AIC7880_INTSTAT] &= ~8;
            }
            s->parity_break_pending = false;
        }
        s->regs[A_AIC7880_INTSTAT] &= ~(val & 0x0f);
        if (s->parity_break_pending) {
            s->regs[A_AIC7880_INTSTAT] |= 8;
        }
        if ((val & 0x04) &&
            !(s->regs[A_AIC7880_SSTAT0] & s->regs[A_AIC7880_SIMODE0] & 0x20) &&
            !(s->regs[A_AIC7880_SSTAT1] & s->regs[A_AIC7880_SIMODE1] & 0x04)) {
            s->peer_scsi_irq_latched = false;
        }
        if (val & 0x08) {
            s->maskable_break_pending = false;
        }
        aic7880_update_scsi_irq(s);
        break;
    default:
        if (s->running) {
            aic7880_error(s, "unsupported sequencer destination");
        } else {
            qemu_log_mask(LOG_UNIMP, "aic7880: write to unsupported register "
                          "0x%02" HWADDR_PRIx "\n", addr);
            aic7880_stop_diagnostic(s);
        }
        break;
    }
}

static void aic7880_write(void *opaque, hwaddr addr, uint64_t value,
                          unsigned size)
{
    AIC7880State *s = opaque;

    aic7880_seq_invalidate(s);
    aic7880_write_impl(opaque, addr, value, size);
    aic7880_run(s);
}

static void aic7880_seq_write(AIC7880State *s, uint8_t reg, uint8_t value)
{
    if (!aic7880_seq_local_write(reg)) {
        s->seq_pure = false;
    }
    aic7880_write_impl(s, reg, value, 1);
}

static uint8_t aic7880_seq_read(AIC7880State *s, uint8_t reg)
{
    uint16_t at = s->seqaddr - 1;
    uint32_t insn = ldl_le_p(&s->seqram[at * 4]);
    uint8_t value, scbptr, scbcnt, fifo_read;
    uint16_t fifo_len;

    if (reg != A_AIC7880_SINDIR && !aic7880_seq_local_read(reg)) {
        s->seq_pure = false;
    }
    if (reg == A_AIC7880_DINDIR) {
        aic7880_error(s, "sequencer read of write-only DINDIR");
        return 0xff;
    }
    if (reg == A_AIC7880_SINDIR) {
        uint8_t indexed = s->regs[A_AIC7880_SINDEX]++;

        trace_aic7880_seq_indirect(PCI_DEVICE(s)->devfn, at, insn,
            indexed, s->regs[A_AIC7880_DINDEX], s->regs[A_AIC7880_SCBPTR],
            s->regs[A_AIC7880_SCBCNT]);
        if (indexed == A_AIC7880_SINDIR) {
            aic7880_error(s, "self-referential SINDIR source");
            return 0xff;
        }
        return aic7880_seq_read(s, indexed);
    }
    switch (reg) {
    case A_AIC7880_DSPCISTATUS:
    case A_AIC7880_HCNTRL:
    case A_AIC7880_INTSTAT:
    case A_AIC7880_ERROR:
    case A_AIC7880_QOUTFIFO:
    case A_AIC7880_QOUTCNT:
        trace_aic7880_seq_host_only(PCI_DEVICE(s)->devfn, at, insn,
            (insn >> 8) & 0xff, (insn >> 16) & 0xff, reg,
            s->regs[A_AIC7880_SINDEX], s->regs[A_AIC7880_DINDEX],
            s->regs[A_AIC7880_SCBPTR], s->regs[A_AIC7880_SCBCNT]);
        if (reg == A_AIC7880_INTSTAT) {
            qemu_log_mask(LOG_UNIMP,
                          "aic7880: unsupported sequencer read at pc 0x%03x "
                          "of host-only register 0x%02x\n", at, reg);
            aic7880_stop_diagnostic(s);
        } else {
            aic7880_error(s, "sequencer read of host-only register");
        }
        return 0xff;
    default:
        break;
    }
    if (reg == A_AIC7880_QINFIFO) {
        bool empty = !s->qin_count;
        uint8_t id = aic7880_qinfifo_pop(s);

        if (empty && !s->external_scb_ram) {
            aic7880_error(s, "sequencer read of empty queue-in FIFO");
        }
        return id;
    }
    if (reg == A_AIC7880_ALLZEROS) {
        return 0;
    }
    if (reg == A_AIC7880_ALLONES) {
        return 0xff;
    }
    scbptr = s->regs[A_AIC7880_SCBPTR];
    scbcnt = s->regs[A_AIC7880_SCBCNT];
    fifo_read = s->host_fifo_read;
    fifo_len = s->host_fifo_len;
    value = aic7880_read_impl(s, reg, 1);

    if ((reg >= 0x20 && reg <= 0x5f) || reg == A_AIC7880_DFDAT ||
        (reg >= A_AIC7880_SCB && reg < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES)) {
        trace_aic7880_seq_data(PCI_DEVICE(s)->devfn, at, insn, reg, value,
            scbptr, scbcnt, fifo_read, fifo_len);
    }
    return value;
}

typedef enum AICShiftKind {
    AIC_SHIFT_INVALID,
    AIC_SHIFT_SHL,
    AIC_SHIFT_SHR,
    AIC_SHIFT_ROL,
    AIC_SHIFT_ROR,
} AICShiftKind;

static AICShiftKind aic7880_decode_shift(uint8_t control, unsigned *count)
{
    unsigned high = control >> 4;
    unsigned low = control & 0x0f;

    switch (control) {
    case 0xf0:
        *count = 8;
        return AIC_SHIFT_SHL;
    case 0xf8:
        *count = 8;
        return AIC_SHIFT_SHR;
    case 0x00:
        *count = 8;
        return AIC_SHIFT_ROL;
    case 0x08:
        *count = 8;
        return AIC_SHIFT_ROR;
    default:
        break;
    }
    if (high == 0 && low >= 1 && low <= 7) {
        *count = low;
        return AIC_SHIFT_ROL;
    }
    if (high == 0 && low >= 9) {
        *count = 16 - low;
        return AIC_SHIFT_ROR;
    }
    if (high >= 1 && high <= 7 && low == high) {
        *count = high;
        return AIC_SHIFT_SHL;
    }
    if (high >= 1 && high <= 7 && low == 16 - high) {
        *count = high;
        return AIC_SHIFT_SHR;
    }
    return AIC_SHIFT_INVALID;
}

static uint8_t aic7880_shift_byte(AICShiftKind kind, unsigned count,
                                  uint8_t source)
{
    /* The selected old-format controls have no modeled flag/carry effects. */
    switch (kind) {
    case AIC_SHIFT_SHL:
        return source << count;
    case AIC_SHIFT_SHR:
        return source >> count;
    case AIC_SHIFT_ROL:
        return (source << count) | (source >> (8 - count));
    case AIC_SHIFT_ROR:
        return (source >> count) | (source << (8 - count));
    default:
        g_assert_not_reached();
    }
}

static bool aic7880_dindir_target_supported(uint8_t reg)
{
    if ((reg >= A_AIC7880_STCNT && reg < A_AIC7880_STCNT + 3) ||
        (reg >= A_AIC7880_SHADDR && reg < A_AIC7880_SHADDR + 4) ||
        (reg >= 0x20 && reg <= 0x5f) ||
        (reg >= 0x88 && reg <= 0x8e)) {
        return true;
    }
    if (reg >= A_AIC7880_SCB && reg < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES) {
        return true;
    }
    /* Pointer aliases and unselected write paths remain unsupported. */
    switch (reg) {
    case A_AIC7880_SCSISEQ:
    case A_AIC7880_SXFRCTL0:
    case A_AIC7880_SXFRCTL1:
    case A_AIC7880_SCSISIGI:
    case A_AIC7880_SCSIID:
    case A_AIC7880_SCSIRATE:
    case A_AIC7880_SCSIDATL:
    case A_AIC7880_SSTAT0:
    case A_AIC7880_SSTAT1:
    case A_AIC7880_SIMODE0:
    case A_AIC7880_SIMODE1:
    case A_AIC7880_SBLKCTL:
    case A_AIC7880_SEQCTL:
    case A_AIC7880_SEQADDR0:
    case A_AIC7880_SEQADDR1:
    case A_AIC7880_ACCUM:
    case A_AIC7880_BRKADDR0:
    case A_AIC7880_BRKADDR1:
    case A_AIC7880_ALLZEROS:
    case A_AIC7880_FUNCTION1:
    case A_AIC7880_SCBPTR:
    case A_AIC7880_SCBCNT:
    case A_AIC7880_DFCNTRL:
    case A_AIC7880_INTSTAT:
    case A_AIC7880_QOUTFIFO:
        return true;
    default:
        return false;
    }
}

static bool aic7880_dindir_equal_target_supported(uint8_t reg)
{
    /* Only scratch and the fixed low HADDR bytes have selected alias order. */
    return (reg >= 0x20 && reg <= 0x5f) ||
           (reg >= 0x88 && reg <= 0x8b);
}

static void aic7880_run(AIC7880State *s)
{
    if (s->parity_break_pending) {
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        aic7880_seq_stop(s, "parity");
        return;
    }
    if (s->error_pending) {
        aic7880_stop_diagnostic(s);
        return;
    }
    if (!aic7880_seq_runnable(s) || s->running || s->seq_waiting ||
        timer_pending(s->seq_timer)) {
        return;
    }
    s->seq_deadline_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                         (s->seq_clocked ? aic7880_seq_period_ns(s) : 0);
    timer_mod(s->seq_timer, s->seq_deadline_ns);
    trace_aic7880_seq_clock(PCI_DEVICE(s)->devfn, "start",
        s->seq_deadline_ns, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
        aic7880_seq_period_ns(s), s->regs[A_AIC7880_HCNTRL],
        s->regs[A_AIC7880_SEQCTL], s->regs[A_AIC7880_INTSTAT]);
}

static void aic7880_execute_one(AIC7880State *s)
{
    uint32_t insn;
    uint16_t at = s->seqaddr;
    uint8_t op, imm, result;
    uint8_t updated_flags = s->regs[A_AIC7880_FLAGS];
    uint8_t src, dst;
    uint32_t error_before;
    AICShiftKind shift_kind = AIC_SHIFT_INVALID;
    unsigned shift_count = 0;
    bool indirect_dest = false;
    bool scb_rmw;
    uint8_t scb_counter;
    uint8_t source;

    if (!aic7880_seq_runnable(s)) {
        return;
    }
    if (at >= AIC_SEQ_INSNS) {
        aic7880_error(s, "sequencer ran past instruction RAM");
        goto done;
    }
    if (!(s->regs[A_AIC7880_BRKADDR1] & 0x80) &&
        at == (s->regs[A_AIC7880_BRKADDR0] |
               ((s->regs[A_AIC7880_BRKADDR1] & 1) << 8))) {
        s->maskable_break_pending = true;
        s->regs[A_AIC7880_INTSTAT] |= 0x08;
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        aic7880_update_irq(s);
        goto done;
    }
    insn = ldl_le_p(&s->seqram[at * 4]);
    s->seqaddr = at + 1;
    op = (insn >> 25) & 0x0f;
    imm = insn;
    src = (insn >> 8) & 0xff;
    dst = (insn >> 16) & 0xff;
    if (op == AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_CALL ||
        (op < 8 && (insn & (1u << 24)))) {
        s->seq_pure = false;
    }
    if (op >= 0x08) {
        uint16_t target = (insn >> 16) & 0x1ff;
        uint8_t mask = imm ? imm : s->regs[A_AIC7880_ACCUM];
        uint8_t value = 0;
        bool taken;

        value = aic7880_seq_read(s, src);
        if (s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK) {
            goto done;
        }
        switch (op) {
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JMP:
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JC:
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNC:
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_CALL:
            value |= imm;
            aic7880_seq_write(s, A_AIC7880_SINDEX, value);
            /* Selected transfer flag policy; fitted effects are unknown. */
            s->regs[A_AIC7880_FLAGS] =
                (updated_flags & R_AIC7880_FLAGS_CARRY_MASK) |
                (value == 0 ? R_AIC7880_FLAGS_ZERO_MASK : 0);
            if (op == AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JC) {
                taken = updated_flags & R_AIC7880_FLAGS_CARRY_MASK;
            } else {
                taken = op != AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNC ||
                        !(updated_flags & R_AIC7880_FLAGS_CARRY_MASK);
            }
            break;
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNE:
            taken = value != mask;
            break;
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JNZ:
            taken = (value & mask) != 0;
            break;
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JE:
            taken = value == mask;
            break;
        case AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_JZ:
            taken = (value & mask) == 0;
            break;
        default:
            aic7880_bad_opcode(s, op);
            goto done;
        }
        if (taken) {
            if (op == AIC7880_SEQ_BRANCH_INSTRUCTION_OPCODE_CALL) {
                s->return_ptr = (s->return_ptr +
                                 ARRAY_SIZE(s->return_pc) - 1) %
                                ARRAY_SIZE(s->return_pc);
                s->return_pc[s->return_ptr] = s->seqaddr &
                                              (AIC_SEQ_INSNS - 1);
            }
            s->seqaddr = target;
        }
        if (s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_STEP_MASK) {
            s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
            goto done;
        }
        goto done;
    }
    if (op > 5) {
        aic7880_bad_opcode(s, op);
        goto done;
    }
    if (dst == A_AIC7880_HCNTRL) {
        aic7880_error(s, "sequencer write to host-only HCNTRL");
        goto done;
    }
    if (dst == A_AIC7880_CLRINT) {
        aic7880_error(s, "sequencer write to host-only CLRINT");
        goto done;
    }
    if (dst == A_AIC7880_FLAGS) {
        aic7880_error(s, "sequencer write to read-only FLAGS");
        goto done;
    }
    if (op == 5) {
        shift_kind = aic7880_decode_shift(imm, &shift_count);
        if (shift_kind == AIC_SHIFT_INVALID) {
            aic7880_error(s, "unsupported sequencer shift control");
            goto done;
        }
    }
    if (dst == A_AIC7880_DINDIR) {
        uint8_t target = s->regs[A_AIC7880_DINDEX];

        /* Other source and destination aliases have no reviewed order. */
        if (!aic7880_dindir_target_supported(target) ||
            target == src ||
            (src == A_AIC7880_SINDIR &&
             target == s->regs[A_AIC7880_SINDEX] &&
             !aic7880_dindir_equal_target_supported(target))) {
            aic7880_error(s, "unsupported DINDIR destination");
            goto done;
        }
        dst = target;
        indirect_dest = true;
    }
    if (!aic7880_seq_local_write(dst)) {
        s->seq_pure = false;
    }
    source = src == A_AIC7880_SINDIR ? s->regs[A_AIC7880_SINDEX] : src;
    scb_counter = s->regs[A_AIC7880_SCBCNT];
    scb_rmw = s->external_scb_ram && (scb_counter & 0x80) &&
              source >= A_AIC7880_SCB &&
              source < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES &&
              dst >= A_AIC7880_SCB &&
              dst < A_AIC7880_SCB + AIC_SCB_PAGE_BYTES;
    if (scb_rmw && aic7880_scb_parity_bad(s,
                      aic7880_scb_index(s, scb_counter & 0x1f))) {
        /* Fault-time RMW ordering is unqualified; start neither half. */
        aic7880_error(s, "parity-faulting automatic SCB read-modify-write "
                        "is unsupported");
        goto done;
    }
    result = aic7880_seq_read(s, src);
    if (s->regs[A_AIC7880_HCNTRL] & R_AIC7880_HCNTRL_PAUSE_MASK) {
        goto done;
    }
    if (op == 0) {
        result |= imm ? imm : s->regs[A_AIC7880_ACCUM];
    } else if (op == 1) {
        result &= imm ? imm : s->regs[A_AIC7880_ACCUM];
    } else if (op >= 2 && op <= 4) {
        uint8_t operand = imm ? imm : s->regs[A_AIC7880_ACCUM];

        /* Synthetic flag policy; fitted AIC-7880 effects are unknown. */
        if (op == 2) {
            result ^= operand;
            updated_flags = (updated_flags & R_AIC7880_FLAGS_CARRY_MASK) |
                            (result == 0 ? R_AIC7880_FLAGS_ZERO_MASK : 0);
        } else {
            unsigned sum = (unsigned)result + operand +
                           (op == 4 &&
                            (updated_flags & R_AIC7880_FLAGS_CARRY_MASK));

            result = sum;
            updated_flags = (sum > 0xff ? R_AIC7880_FLAGS_CARRY_MASK : 0) |
                            (result == 0 ? R_AIC7880_FLAGS_ZERO_MASK : 0);
        }
    } else {
        result = aic7880_shift_byte(shift_kind, shift_count, result);
    }
    error_before = s->error_serial;
    if (dst == A_AIC7880_INTSTAT) {
        /* The code goes with each write: IRIX polls for a clear INTSTAT. */
        s->regs[A_AIC7880_INTSTAT] = (s->regs[A_AIC7880_INTSTAT] & 0x0f) |
                                     result;
        if (result & 0x0d) {
            s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        }
        aic7880_update_irq(s);
    } else if (dst == A_AIC7880_QOUTFIFO) {
        if (!s->external_scb_ram && result >= AIC_SCB_PAGES) {
            aic7880_error(s, "unsupported completion identifier");
            goto done;
        }
        if (s->qout_count == aic7880_queue_limit(s)) {
            if (!s->external_scb_ram) {
                aic7880_error(s, "completion queue full");
                goto done;
            }
        } else {
            s->qout[s->qout_tail] = result;
            s->qout_tail = (s->qout_tail + 1) % aic7880_queue_slots(s);
            s->qout_count++;
        }
    } else {
        if (scb_rmw) {
            /* One logical access reads and writes the selected byte. */
            s->regs[A_AIC7880_SCBCNT] = scb_counter;
        }
        aic7880_seq_write(s, dst, result);
    }
    if (indirect_dest && s->error_serial == error_before) {
        s->regs[A_AIC7880_DINDEX]++;
    }
    if (op >= 2 && op <= 4 && s->error_serial == error_before) {
        s->regs[A_AIC7880_FLAGS] = updated_flags;
    }
    if ((insn & (1u << 24)) && s->error_serial == error_before) {
        s->seqaddr = s->return_pc[s->return_ptr];
        s->return_ptr = (s->return_ptr + 1) % ARRAY_SIZE(s->return_pc);
    }
    if (s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_STEP_MASK) {
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        goto done;
    }

done:
    return;
}

static void aic7880_seq_timer_cb(void *opaque)
{
    AIC7880State *s = opaque;
    unsigned budget = s->seq_clocked ? 1 : AIC_SEQ_WORK_BUDGET;
    unsigned executed = 0;

    if (!aic7880_seq_runnable(s)) {
        return;
    }
    s->running = true;
    while (executed < budget) {
        unsigned span;
        uint64_t generation = s->seq_generation;

        if (!s->seq_clocked && aic7880_seq_bus_due(s)) {
            break;
        }
        s->seq_pure = true;
        aic7880_execute_one(s);
        executed++;
        if (!aic7880_seq_runnable(s)) {
            break;
        }
        if (!s->seq_clocked) {
            if (!s->seq_pure || generation != s->seq_generation) {
                s->seq_history_count = s->seq_history_head = 0;
            } else if (aic7880_seq_recurrent(s, &span)) {
                s->seq_waiting = true;
                if (s->seq_park_count != UINT64_MAX) {
                    s->seq_park_count++;
                }
                if (aic7880_seq_trace_count(s->seq_park_count)) {
                    trace_aic7880_seq_wait(PCI_DEVICE(s)->devfn, "park", span,
                                          s->seq_park_count,
                                          s->seq_budget_yields);
                }
                break;
            }
        }
    }
    if (!aic7880_seq_runnable(s)) {
        aic7880_seq_stop(s, "instruction-pause");
    } else if (!s->seq_waiting) {
        if (s->seq_clocked) {
            /* Keep reference time independent of dispatch latency. */
            s->seq_deadline_ns += aic7880_seq_period_ns(s);
        } else {
            /* Scheduler backoff, not an instruction or bus latency. */
            s->seq_deadline_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 1;
            if (executed == budget) {
                if (s->seq_budget_yields != UINT64_MAX) {
                    s->seq_budget_yields++;
                }
                if (aic7880_seq_trace_count(s->seq_budget_yields)) {
                    trace_aic7880_seq_wait(PCI_DEVICE(s)->devfn, "budget", 0,
                                          s->seq_park_count,
                                          s->seq_budget_yields);
                }
            }
        }
        timer_mod(s->seq_timer, s->seq_deadline_ns);
    }
    s->running = false;
}

static MemTxResult aic7880_dspc_read(void *opaque, hwaddr addr,
                                    uint64_t *value, unsigned size,
                                    MemTxAttrs attrs)
{
    if (size != 1) {
        aic7880_error(opaque, "unsupported DSPCISTATUS width");
        *value = 0xffff;
        return MEMTX_ERROR;
    }
    *value = aic7880_read(opaque, A_AIC7880_DSPCISTATUS + addr, size);
    return MEMTX_OK;
}

static MemTxResult aic7880_dspc_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned size, MemTxAttrs attrs)
{
    if (size != 1) {
        aic7880_error(opaque, "unsupported DSPCISTATUS width");
        return MEMTX_ERROR;
    }
    aic7880_write(opaque, A_AIC7880_DSPCISTATUS + addr, value, size);
    return MEMTX_OK;
}

static const MemoryRegionOps aic7880_dspc_ops = {
    .read_with_attrs = aic7880_dspc_read,
    .write_with_attrs = aic7880_dspc_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 2,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
};

static MemTxResult aic7880_external_read(void *opaque, hwaddr addr,
                                        uint64_t *value, unsigned size,
                                        MemTxAttrs attrs)
{
    if (size != 1) {
        aic7880_error(opaque, "unsupported register read width");
        *value = UINT64_MAX;
        return MEMTX_ERROR;
    }
    *value = aic7880_read(opaque, addr, 1);
    return MEMTX_OK;
}

static MemTxResult aic7880_external_write_impl(void *opaque, hwaddr addr,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    AIC7880State *s = opaque;
    unsigned reg = addr & (AIC_REG_SPACE - 1);

    if (size == 1) {
        aic7880_write_impl(s, addr, value, 1);
        return MEMTX_OK;
    }
    if (size != 4 || (addr & 3) || reg < A_AIC7880_SCB ||
        reg > A_AIC7880_SCB + AIC_SCB_PAGE_BYTES - 4 ||
        !(s->regs[A_AIC7880_SCBCNT] & 0x80)) {
        aic7880_error(s, "unsupported register write width");
        return MEMTX_ERROR;
    }
    for (unsigned lane = 0; lane < 4; lane++) {
        aic7880_write_impl(s, addr, value >> (lane * 8), 1);
    }
    return MEMTX_OK;
}

static MemTxResult aic7880_external_write(void *opaque, hwaddr addr,
                                         uint64_t value, unsigned size,
                                         MemTxAttrs attrs)
{
    AIC7880State *s = opaque;
    MemTxResult result;

    aic7880_seq_invalidate(s);
    result = aic7880_external_write_impl(opaque, addr, value, size, attrs);
    aic7880_run(s);
    return result;
}

static const MemoryRegionOps aic7880_external_ops = {
    .read_with_attrs = aic7880_external_read,
    .write_with_attrs = aic7880_external_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
    .impl.unaligned = true,
};

static const MemoryRegionOps aic7880_regs_ops = {
    .read = aic7880_read,
    .write = aic7880_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
};

static int aic7880_pre_save(void *opaque)
{
    AIC7880State *s = opaque;
    int ret = ((s->signal_outputs & 1) || s->req || s->running ||
            s->scsi_data_len || s->command_fifo_stale ||
            s->phase == AIC_PHASE_DATA ||
            (s->selected && s->host_fifo_len) || s->host_dma_active ||
            ((s->regs[A_AIC7880_DFCNTRL] & 8) && aic7880_count(s, 0x8c)) ||
            s->peer_reselection || s->peer_data_in_pending ||
            s->peer_faulted_command || s->peer_hold_data_in ||
            !QTAILQ_EMPTY(&s->nexus) || s->reselected || s->tagged ||
            s->peer_scsi_irq_latched || s->initiator_atn ||
            (s->regs[A_AIC7880_SSTAT1] & 0x04) ||
            s->phase == AIC_PHASE_MSG_OUT) ? -EBUSY : 0;

    if (!ret && s->seq_waiting) {
        aic7880_seq_invalidate(s);
        aic7880_run(s);
    }
    return ret;
}

static void aic7880_peer_event_set_impl(Object *obj, const char *value,
                                   Error **errp)
{
    AIC7880State *s = AIC7880(obj);
    g_auto(GStrv) parts = g_strsplit(value, ":", -1);
    unsigned long target_id, initiator_id, position, byte;

    if (g_strv_length(parts) == 6 && g_str_equal(parts[0], "messages")) {
        unsigned long second, hold;

        if (qemu_strtoul(parts[1], NULL, 10, &target_id) ||
            qemu_strtoul(parts[2], NULL, 10, &position) ||
            qemu_strtoul(parts[3], NULL, 16, &byte) || byte > UINT8_MAX ||
            qemu_strtoul(parts[4], NULL, 16, &second) || second > UINT8_MAX ||
            qemu_strtoul(parts[5], NULL, 10, &hold) || hold > 1 ||
            target_id != s->target || position != s->lun || !s->req ||
            !s->selected || s->phase != AIC_PHASE_DATA ||
            !s->scsi_data_len || s->peer_nexus_disconnected ||
            s->peer_nexus_message || s->peer_messages_active ||
            s->peer_data_in_pending || s->peer_faulted_command ||
            aic7880_manual_busy(s) || (s->regs[A_AIC7880_DFCNTRL] & 0x38)) {
            error_setg(errp, "invalid synthetic incoming message stream");
            return;
        }
        s->peer_nexus_signal = s->regs[A_AIC7880_SCSISIGI];
        s->peer_messages[0] = byte;
        s->peer_messages[1] = second;
        s->peer_message_pos = 0;
        s->peer_message_hold = hold;
        s->peer_messages_active = true;
        s->phase = AIC_PHASE_MSG_IN;
        s->regs[A_AIC7880_SCSISIGI] = SCSI_SIG_MSG_IN;
        s->regs[A_AIC7880_SCSIDATL] = byte;
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
        return;
    }
    if (g_str_equal(value, "release-messages") && s->peer_messages_active &&
        s->peer_message_pos == 1 && s->peer_message_hold) {
        s->peer_message_hold = false;
        s->regs[A_AIC7880_SCSIDATL] = s->peer_messages[1];
        aic7880_pio_present(s);
        aic7880_update_scsi_irq(s);
        return;
    }
    if (g_strv_length(parts) == 3 &&
        (g_str_equal(parts[0], "save") ||
         g_str_equal(parts[0], "restore") ||
         g_str_equal(parts[0], "disconnect"))) {
        uint8_t message = g_str_equal(parts[0], "save") ? 2 :
                          g_str_equal(parts[0], "restore") ? 3 : 4;

        if (qemu_strtoul(parts[1], NULL, 10, &target_id) ||
            qemu_strtoul(parts[2], NULL, 10, &position) ||
            target_id != s->target || position != s->lun || !s->req ||
            !s->selected || s->phase != AIC_PHASE_DATA ||
            !s->scsi_data_len || s->peer_nexus_disconnected ||
            s->peer_nexus_message ||
            (message == 4 && !s->disconnect_allowed) ||
            (message == 3 && (!s->peer_nexus_saved ||
                              s->peer_nexus_saved_pos > s->scsi_data_len))) {
            error_setg(errp, "invalid synthetic nexus message");
            return;
        }
        s->peer_nexus_signal = s->regs[A_AIC7880_SCSISIGI];
        aic7880_nexus_message(s, message);
        return;
    }
    if (g_strv_length(parts) == 4 && g_str_equal(parts[0], "reselect")) {
        if (qemu_strtoul(parts[1], NULL, 10, &target_id) ||
            qemu_strtoul(parts[2], NULL, 10, &initiator_id) ||
            qemu_strtoul(parts[3], NULL, 10, &position) ||
            target_id != s->target || position != s->lun ||
            target_id > 7 || initiator_id > 7 ||
            initiator_id == target_id || initiator_id != s->initiator ||
            !s->req || !s->peer_nexus_disconnected || s->selected ||
            s->phase != AIC_PHASE_BUS_FREE || s->peer_nexus_message ||
            !(s->regs[A_AIC7880_SCSISEQ] & 0x10)) {
            error_setg(errp, "invalid synthetic nexus reselection");
            return;
        }
        timer_del(s->bus_free_timer);
        s->selected = true;
        s->regs[A_AIC7880_SSTAT0] = (s->regs[A_AIC7880_SSTAT0] & ~0xa0) | 0x20;
        aic7880_nexus_message(s, 0x80 | s->lun);
        return;
    }

    if (g_strv_length(parts) == 3 && g_str_equal(parts[0], "reselect")) {
        if (qemu_strtoul(parts[1], NULL, 10, &target_id) ||
            qemu_strtoul(parts[2], NULL, 10, &initiator_id) ||
            target_id > 7 || initiator_id > 7 ||
            target_id == initiator_id ||
            target_id != ((s->regs[A_AIC7880_SCSIID] >> 4) & 15) ||
            initiator_id != (s->regs[A_AIC7880_SCSIID] & 15) ||
            !scsi_device_find(&s->bus, 0, target_id, 0) ||
            !(s->regs[A_AIC7880_SCSISEQ] & 0x10) ||
            s->phase != AIC_PHASE_BUS_FREE || s->selected || s->req ||
            s->peer_reselection) {
            error_setg(errp, "invalid synthetic SCSI reselection");
            return;
        }
        timer_del(s->bus_free_timer);
        s->regs[A_AIC7880_SELID] = target_id << 4;
        s->peer_reselection = true;
        s->initiator_atn = false;
        s->regs[A_AIC7880_SCSISIGI] = 0;
        s->regs[A_AIC7880_SSTAT0] = (s->regs[A_AIC7880_SSTAT0] & ~0xe0) | 0x20;
        s->regs[A_AIC7880_SSTAT1] &= ~0x08;
        if (s->regs[A_AIC7880_SIMODE0] & 0x20) {
            s->peer_scsi_irq_latched = true;
        }
        aic7880_update_scsi_irq(s);
        return;
    }
    if (g_str_equal(value, "release") && s->peer_reselection) {
        s->expected_phase = 0;
        s->peer_reselection = false;
        s->peer_nexus_disconnected = false;
        s->peer_nexus_saved = false;
        s->peer_nexus_message = 0;
        s->initiator_atn = false;
        s->regs[A_AIC7880_SSTAT0] &= ~0x20;
        s->regs[A_AIC7880_SCSISIGI] = 0;
        aic7880_bus_free_qualify(s);
        aic7880_update_scsi_irq(s);
        return;
    }
    if (g_str_equal(value, "hold-data-in") &&
        s->phase == AIC_PHASE_BUS_FREE && !s->selected && !s->req &&
        !s->peer_reselection && !s->peer_hold_data_in) {
        s->peer_hold_data_in = true;
        return;
    }
    if (g_strv_length(parts) == 4 &&
        (g_str_equal(parts[0], "bad") || g_str_equal(parts[0], "good")) &&
        !qemu_strtoul(parts[2], NULL, 10, &position) &&
        !qemu_strtoul(parts[3], NULL, 16, &byte) && byte <= UINT8_MAX &&
        s->selected && !s->peer_reselection) {
        uint8_t expected;
        bool data_phase = false;

        if (g_str_equal(parts[1], "data-in") &&
            s->phase == AIC_PHASE_DATA && s->peer_data_in_pending &&
            s->req && position == s->peer_data_pos &&
            position < s->peer_data_len) {
            expected = scsi_req_get_buf(s->req)[position];
            data_phase = true;
        } else if (position == 0 &&
                   ((g_str_equal(parts[1], "status") &&
                     s->phase == AIC_PHASE_STATUS) ||
                    (g_str_equal(parts[1], "msg-in") &&
                     s->phase == AIC_PHASE_MSG_IN))) {
            expected = s->regs[A_AIC7880_SCSIDATL];
        } else {
            error_setg(errp, "synthetic SCSI sample has no pending byte");
            return;
        }
        if (byte != expected) {
            error_setg(errp, "synthetic SCSI sample byte differs from target");
            return;
        }
        if (data_phase) {
            s->peer_data_pos++;
        }
        s->peer_last_parity_bad = g_str_equal(parts[0], "bad") &&
                                  (s->regs[A_AIC7880_SXFRCTL1] & 0x20);
        if (s->peer_last_parity_bad) {
            s->peer_faulted_command = true;
            s->regs[A_AIC7880_SSTAT1] |= 0x04;
            if (s->regs[A_AIC7880_SCSISEQ] & 0x02) {
                s->initiator_atn = true;
            }
            if (s->regs[A_AIC7880_SIMODE1] & 0x04) {
                s->peer_scsi_irq_latched = true;
            }
        }
        aic7880_update_scsi_irq(s);
        return;
    }
    if (g_str_equal(value, "release") && s->peer_data_in_pending) {
        scsi_req_cancel(s->req);
        s->peer_data_in_pending = false;
        s->peer_data_len = s->peer_data_pos = 0;
        s->peer_faulted_command = false;
        s->selected = false;
        aic7880_release_identity(s);
        s->lun = 0;
        s->disconnect_allowed = false;
        s->initiator_atn = false;
        s->phase = AIC_PHASE_BUS_FREE;
        s->signal_outputs = 0;
        aic7880_manual_clear(s);
        s->expected_phase = 0;
        s->regs[A_AIC7880_SCSISIGI] = 0;
        s->regs[A_AIC7880_SSTAT0] &= ~0x62;
        aic7880_bus_free_qualify(s);
        aic7880_update_scsi_irq(s);
        return;
    }
    error_setg(errp, "unsupported synthetic SCSI peer event");
}

static void aic7880_peer_event_set(Object *obj, const char *value,
                                   Error **errp)
{
    AIC7880State *s = AIC7880(obj);

    aic7880_seq_invalidate(s);
    aic7880_peer_event_set_impl(obj, value, errp);
    aic7880_run(s);
}

static int aic7880_post_load(void *opaque, int version_id)
{
    AIC7880State *s = opaque;

    if (s->seq_deadline_ns < 0 ||
        timer_pending(s->seq_timer) != aic7880_seq_runnable(s) ||
        (timer_pending(s->seq_timer) &&
         timer_expire_time_ns(s->seq_timer) != (uint64_t)s->seq_deadline_ns)) {
        return -EINVAL;
    }
    if (s->msg_in_len > sizeof(s->msg_in) ||
        (s->msg_in_len && s->msg_in_pos >= s->msg_in_len) ||
        s->message_out_len > sizeof(s->message_out) ||
        s->next > AIC_NEXT_DISCONNECT ||
        (s->next == AIC_NEXT_BUS_FREE && s->phase != AIC_PHASE_MSG_IN)) {
        return -EINVAL;
    }
    if ((s->cdb_len && (!s->cdb_need || s->cdb_len > s->cdb_need ||
                        scsi_cdb_length(s->cdb) != s->cdb_need)) ||
        (!s->cdb_len && s->cdb_need) ||
        (s->command_dma_wait &&
         (!s->selected || s->phase != AIC_PHASE_COMMAND || !s->cdb_len ||
          s->cdb_len == s->cdb_need)) ||
        s->command_fifo_stale) {
        return -EINVAL;
    }
    if (s->seqaddr > AIC_SEQ_INSNS ||
        s->seqbyte >= 4 ||
        s->phase >= AIC_PHASE_MSG_OUT || s->lun > 7 || s->target > 15 ||
        s->initiator > 15 || (s->regs[A_AIC7880_SBLKCTL] & ~0xe2) ||
        s->cdb_len > sizeof(s->cdb) ||
        s->cdb_need > sizeof(s->cdb) ||
        s->qout_count > aic7880_queue_limit(s) ||
        s->qout_head >= aic7880_queue_slots(s) ||
        s->qout_tail >= aic7880_queue_slots(s)) {
        return -EINVAL;
    }
    if ((!s->identity_valid &&
         (s->selected || s->selection_pending || s->target || s->initiator ||
          s->selection_wide)) ||
        (s->identity_valid &&
         (s->target == s->initiator ||
          (!s->selection_wide && (s->initiator > 7 ||
                                 (s->selected && s->target > 7))) ||
          s->selection_wide !=
          !!(s->regs[A_AIC7880_SBLKCTL] & R_AIC7880_SBLKCTL_SELWIDE_MASK) ||
          (!s->selected && !s->selection_pending &&
           !timer_pending(s->bus_free_timer))))) {
        return -EINVAL;
    }
    if (s->selection_pending &&
        (s->selected || s->req || !(s->regs[A_AIC7880_SCSISEQ] & 0x40))) {
        return -EINVAL;
    }
    if (s->qin_count > aic7880_queue_limit(s) ||
        s->qin_head >= aic7880_queue_slots(s) ||
        s->qin_tail >= aic7880_queue_slots(s)) {
        return -EINVAL;
    }
    if (s->return_ptr >= ARRAY_SIZE(s->return_pc) || s->stack_byte > 1) {
        return -EINVAL;
    }
    if (s->host_fifo_len > sizeof(s->host_fifo) ||
        (uint8_t)(s->host_fifo_read + s->host_fifo_len) !=
        s->host_fifo_write) {
        return -EINVAL;
    }
    if (s->host_request_pending &&
        (!(s->regs[A_AIC7880_DFCNTRL] & 8) || !aic7880_count(s, 0x8c) ||
         s->error_pending ||
         ((s->regs[A_AIC7880_DFCNTRL] & 4) ?
          s->host_fifo_len == sizeof(s->host_fifo) : !s->host_fifo_len))) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(s->return_pc); i++) {
        if (s->return_pc[i] >= AIC_SEQ_INSNS) {
            return -EINVAL;
        }
    }
    for (unsigned id = 0; id < ARRAY_SIZE(s->held_sense_len); id++) {
        for (unsigned lun = 0; lun < 8; lun++) {
            if (s->held_sense_len[id][lun] > AIC_SENSE_LEN) {
                return -EINVAL;
            }
        }
    }
    s->req = NULL;
    s->scsi_data_len = s->scsi_data_pos = 0;
    s->running = false;
    aic7880_seq_invalidate(s);
    s->error_serial = 0;
    aic7880_fifo_status(s);
    aic7880_update_scsi_irq(s);
    return 0;
}

static bool aic7880_msg_in_needed(void *opaque)
{
    AIC7880State *s = opaque;

    return s->msg_in_len > 1 ||
           (s->msg_in_len && s->phase == AIC_PHASE_MSG_IN);
}

static const VMStateDescription vmstate_aic7880_msg_in = {
    .name = "aic7880/msg-in",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = aic7880_msg_in_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(msg_in, AIC7880State, 5),
        VMSTATE_UINT8(msg_in_len, AIC7880State),
        VMSTATE_UINT8(msg_in_pos, AIC7880State),
        VMSTATE_END_OF_LIST()
    }
};

static bool aic7880_next_needed(void *opaque)
{
    AIC7880State *s = opaque;

    return s->next != AIC_NEXT_COMMAND;
}

static const VMStateDescription vmstate_aic7880_next = {
    .name = "aic7880/next",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = aic7880_next_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(next, AIC7880State),
        VMSTATE_END_OF_LIST()
    }
};

static bool aic7880_selection_armed_needed(void *opaque)
{
    AIC7880State *s = opaque;

    return s->selection_armed;
}

static const VMStateDescription vmstate_aic7880_selection_armed = {
    .name = "aic7880/selection-armed",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = aic7880_selection_armed_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(selection_armed, AIC7880State),
        VMSTATE_END_OF_LIST()
    }
};

static bool aic7880_held_sense_needed(void *opaque)
{
    AIC7880State *s = opaque;

    return !buffer_is_zero(s->held_sense_len, sizeof(s->held_sense_len));
}

static const VMStateDescription vmstate_aic7880_held_sense = {
    .name = "aic7880/held-sense",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = aic7880_held_sense_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER_UNSAFE(held_sense, AIC7880State, 1,
                              16 * 8 * AIC_SENSE_LEN),
        VMSTATE_BUFFER_UNSAFE(held_sense_len, AIC7880State, 1, 16 * 8),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_aic7880 = {
    .name = "aic7880",
    .version_id = 2,
    .minimum_version_id = 2,
    .pre_save = aic7880_pre_save,
    .post_load = aic7880_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, AIC7880State),
        VMSTATE_UINT8_ARRAY(regs, AIC7880State, AIC_REG_SPACE),
        VMSTATE_UINT8_ARRAY(seqram, AIC7880State, AIC_SEQ_BYTES),
        VMSTATE_UINT32_EQUAL(external_scb_size, AIC7880State),
        VMSTATE_UINT8_EQUAL(external_scb_width, AIC7880State),
        VMSTATE_UINT8_ARRAY(scb_ram, AIC7880State,
                            AIC_SCB_EXTERNAL_PAGES * AIC_SCB_PAGE_BYTES),
        VMSTATE_UINT8_ARRAY(scb_parity, AIC7880State,
                            AIC_SCB_EXTERNAL_PAGES * AIC_SCB_PAGE_BYTES),
        VMSTATE_BOOL(parity_break_pending, AIC7880State),
        VMSTATE_UINT16(seqaddr, AIC7880State),
        VMSTATE_TIMER_PTR(seq_timer, AIC7880State),
        VMSTATE_INT64(seq_deadline_ns, AIC7880State),
        VMSTATE_UINT8_EQUAL(seq_clocked_id, AIC7880State),
        VMSTATE_TIMER_PTR(selection_timer, AIC7880State),
        VMSTATE_TIMER_PTR(bus_free_timer, AIC7880State),
        VMSTATE_BOOL(selection_pending, AIC7880State),
        VMSTATE_UINT8(seqbyte, AIC7880State),
        VMSTATE_UINT8(error, AIC7880State),
        VMSTATE_UINT8_ARRAY(cdb, AIC7880State, 16),
        VMSTATE_UINT8(cdb_len, AIC7880State),
        VMSTATE_UINT8(cdb_need, AIC7880State),
        VMSTATE_BOOL(command_dma_wait, AIC7880State),
        VMSTATE_BOOL(command_fifo_stale, AIC7880State),
        VMSTATE_UINT8(target, AIC7880State),
        VMSTATE_UINT8(initiator, AIC7880State),
        VMSTATE_BOOL(selection_wide, AIC7880State),
        VMSTATE_BOOL(identity_valid, AIC7880State),
        VMSTATE_UINT8(lun, AIC7880State),
        VMSTATE_BOOL(disconnect_allowed, AIC7880State),
        VMSTATE_BOOL(identify_seen, AIC7880State),
        VMSTATE_UINT8_ARRAY(message_out, AIC7880State, 5),
        VMSTATE_UINT8(message_out_len, AIC7880State),
        VMSTATE_UNUSED(1),
        VMSTATE_UINT8(phase, AIC7880State),
        VMSTATE_UINT8(expected_phase, AIC7880State),
        VMSTATE_UINT8(signal_outputs, AIC7880State),
        VMSTATE_UINT8(manual_data, AIC7880State),
        VMSTATE_BOOL(manual_valid, AIC7880State),
        VMSTATE_UINT8_ARRAY(qout, AIC7880State, 256),
        VMSTATE_UINT8(qout_head, AIC7880State),
        VMSTATE_UINT8(qout_tail, AIC7880State),
        VMSTATE_UINT8(qout_count, AIC7880State),
        VMSTATE_UINT8_ARRAY(qin, AIC7880State, 256),
        VMSTATE_UINT8(qin_head, AIC7880State),
        VMSTATE_UINT8(qin_tail, AIC7880State),
        VMSTATE_UINT8(qin_count, AIC7880State),
        VMSTATE_UINT16_ARRAY(return_pc, AIC7880State, 4),
        VMSTATE_UINT8(return_ptr, AIC7880State),
        VMSTATE_UINT8(stack_byte, AIC7880State),
        VMSTATE_UINT8_ARRAY(host_fifo, AIC7880State, 256),
        VMSTATE_UINT8(host_fifo_read, AIC7880State),
        VMSTATE_UINT8(host_fifo_write, AIC7880State),
        VMSTATE_UINT16(host_fifo_len, AIC7880State),
        VMSTATE_BOOL(host_fifo_scsi, AIC7880State),
        VMSTATE_BOOL(host_request_pending, AIC7880State),
        VMSTATE_BOOL(selected, AIC7880State),
        VMSTATE_BOOL(maskable_break_pending, AIC7880State),
        VMSTATE_BOOL(error_pending, AIC7880State),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_aic7880_msg_in,
        &vmstate_aic7880_selection_armed,
        &vmstate_aic7880_held_sense,
        &vmstate_aic7880_next,
        NULL
    }
};

static const SCSIBusInfo aic7880_scsi_info = {
    .tcq = true,
    .max_target = 15,
    .max_lun = 7,
    .transfer_data = aic7880_transfer_data,
    .complete = aic7880_complete,
    .cancel = aic7880_cancel,
};

static void aic7880_test_pci_error_set_impl(Object *obj, const char *value,
                                       Error **errp)
{
    PCIDevice *pci = PCI_DEVICE(obj);
    AIC7880State *s = AIC7880(obj);

    if (!g_str_equal(value, "received-master-abort")) {
        error_setg(errp, "unsupported synthetic PCI error");
        return;
    }
    pci_word_test_and_set_mask(pci->config + PCI_STATUS,
                              PCI_STATUS_REC_MASTER_ABORT);
    if (!(s->regs[A_AIC7880_SEQCTL] & R_AIC7880_SEQCTL_FAILDIS_MASK)) {
        s->regs[A_AIC7880_INTSTAT] |= 0x08;
        s->maskable_break_pending = true;
        s->regs[A_AIC7880_HCNTRL] |= R_AIC7880_HCNTRL_PAUSE_MASK;
        aic7880_seq_stop(s, "pause");
    }
    aic7880_update_irq(s);
}

static void aic7880_test_pci_error_set(Object *obj, const char *value,
                                       Error **errp)
{
    AIC7880State *s = AIC7880(obj);

    aic7880_seq_invalidate(s);
    aic7880_test_pci_error_set_impl(obj, value, errp);
    aic7880_run(s);
}

static void aic7880_test_scb_parity_set_impl(Object *obj, const char *value,
                                        Error **errp)
{
    AIC7880State *s = AIC7880(obj);
    unsigned page, offset;
    char extra;
    unsigned pages = s->external_scb_size / AIC_SCB_PAGE_BYTES;

    if (sscanf(value, "invert:%u:%u%c", &page, &offset, &extra) != 2 ||
        page > 255 || offset >= AIC_SCB_PAGE_BYTES) {
        error_setg(errp, "expected invert:page:offset within SCB space");
        return;
    }
    s->scb_parity[(page % pages) * AIC_SCB_PAGE_BYTES + offset] ^= 1;
}

static void aic7880_test_scb_parity_set(Object *obj, const char *value,
                                        Error **errp)
{
    AIC7880State *s = AIC7880(obj);

    aic7880_seq_invalidate(s);
    aic7880_test_scb_parity_set_impl(obj, value, errp);
    aic7880_run(s);
}

static char *aic7880_test_selection_get(Object *obj, Error **errp)
{
    AIC7880State *s = AIC7880(obj);

    if (!s->identity_valid) {
        return g_strdup("none");
    }
    return g_strdup_printf("%u:%u:%u:%u", s->target, s->initiator, s->lun,
                            s->selection_wide);
}

static bool aic7880_test_sequencer_waiting_get(Object *obj, Error **errp)
{
    return AIC7880(obj)->seq_waiting;
}

static void aic7880_realize(PCIDevice *pci, Error **errp)
{
    AIC7880State *s = AIC7880(pci);
    unsigned dspc_windows;

    s->seq_clocked_id = s->seq_clocked;
    if (s->external_scb_ram) {
        if (s->external_scb_size != KiB && s->external_scb_size != 2 * KiB &&
            s->external_scb_size != 4 * KiB &&
            s->external_scb_size != 8 * KiB) {
            error_setg(errp, "external SCB SRAM requires 1, 2, 4 or 8 KiB");
            return;
        }
        if (s->external_scb_width != 8 && s->external_scb_width != 9) {
            error_setg(errp, "external SCB SRAM requires 8 or 9 data bits");
            return;
        }
        if (s->external_scb_shared) {
            error_setg(errp, "shared external SCB SRAM is unsupported");
            return;
        }
    } else if (s->external_scb_size || s->external_scb_width != 8 ||
               s->external_scb_shared) {
        error_setg(errp, "external SCB parameters require external-scb-ram");
        return;
    }

    if (s->o2_pci_diagnostic && s->o2_storage_diagnostic) {
        error_setg(errp, "AIC PCI and storage diagnostics are exclusive");
        return;
    }
    if (s->o2_pci_diagnostic && !qtest_enabled()) {
        error_setg(errp, "AIC PCI diagnostic requires QTest");
        return;
    }
    if (s->o2_storage_diagnostic && !s->dma_reporter) {
        error_setg(errp, "AIC storage diagnostic requires O2 machine reporter");
        return;
    }
    if (s->test_peer && (!qtest_enabled() || s->o2_pci_diagnostic ||
                         s->o2_storage_diagnostic)) {
        error_setg(errp, "AIC test peer requires isolated QTest");
        return;
    }
    if (s->test_peer) {
        object_property_add_str(OBJECT(s), "x-test-peer-event", NULL,
                                aic7880_peer_event_set);
    }
    if (qtest_enabled() && s->external_scb_ram && s->external_scb_width == 9) {
        object_property_add_str(OBJECT(s), "x-test-scb-parity", NULL,
                                aic7880_test_scb_parity_set);
    }
    if (qtest_enabled()) {
        object_property_add_str(OBJECT(s), "x-test-selection",
                                aic7880_test_selection_get, NULL);
        object_property_add_str(OBJECT(s), "x-test-pci-error", NULL,
                                aic7880_test_pci_error_set);
        object_property_add_bool(OBJECT(s), "x-test-sequencer-waiting",
                                 aic7880_test_sequencer_waiting_get, NULL);
    }
    s->seq_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                aic7880_seq_timer_cb, s);
    s->selection_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                     aic7880_selection_timer_cb, s);
    s->bus_free_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                    aic7880_bus_free_timer_cb, s);
    pci->config[PCI_INTERRUPT_PIN] = 1;
    pci->wmask[PCI_LATENCY_TIMER] = (uint8_t)~AIC7880_LATTIME_RO;
    if (s->external_scb_ram) {
        memset(pci->wmask + 0x40, 0, 4);
        pci->wmask[0x40] = 0x30;
    }
    pci->wmask[0x41] &= ~0x06;
    /* Parity and MWRICEN are writable; INTX disable is not (sibling book). */
    pci_word_test_and_set_mask(pci->wmask + PCI_COMMAND,
                               PCI_COMMAND_PARITY | PCI_COMMAND_INVALIDATE);
    pci_word_test_and_clear_mask(pci->wmask + PCI_COMMAND,
                                 PCI_COMMAND_INTX_DISABLE);
    memory_region_init_io(&s->io, OBJECT(s),
                          s->external_scb_ram ? &aic7880_external_ops :
                                                &aic7880_regs_ops, s,
                          "aic7880-io", AIC_REG_SPACE);
    /* The fitted AIC-7880 BAR1 mask is unknown; use the selected sibling. */
    memory_region_init_io(&s->mem, OBJECT(s),
                          s->external_scb_ram ? &aic7880_external_ops :
                                                &aic7880_regs_ops, s,
                          "aic7880-mmio", 4 * KiB);
    /* Keep a word at 0x86 intact for byte-only validation. */
    memory_region_init_io(&s->dspc_io, OBJECT(s), &aic7880_dspc_ops, s,
                          "aic7880-dspc-io", 2);
    memory_region_add_subregion(&s->io, A_AIC7880_DSPCISTATUS, &s->dspc_io);
    dspc_windows = ARRAY_SIZE(s->dspc_mem);
    for (unsigned i = 0; i < dspc_windows; i++) {
        g_autofree char *name = g_strdup_printf("aic7880-dspc-mmio-%u", i);

        memory_region_init_io(&s->dspc_mem[i], OBJECT(s), &aic7880_dspc_ops,
                              s, name, 2);
        memory_region_add_subregion(&s->mem, i * AIC_REG_SPACE +
                                    A_AIC7880_DSPCISTATUS, &s->dspc_mem[i]);
    }
    pci_register_bar(pci, 0, PCI_BASE_ADDRESS_SPACE_IO, &s->io);
    pci_register_bar(pci, 1, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->mem);
    QTAILQ_INIT(&s->nexus);
    scsi_bus_init(&s->bus, sizeof(s->bus), DEVICE(s), &aic7880_scsi_info);
}

static void aic7880_exit(PCIDevice *pci)
{
    AIC7880State *s = AIC7880(pci);
    AICNexus *n, *next;

    /* Unplugging the disks left only finished commands. */
    QTAILQ_FOREACH_SAFE(n, &s->nexus, next, next) {
        QTAILQ_REMOVE(&s->nexus, n, next);
        g_free(n);
    }
    timer_free(s->seq_timer);
    timer_free(s->selection_timer);
    timer_free(s->bus_free_timer);
}

static const Property aic7880_properties[] = {
    DEFINE_PROP_BOOL("x-sequencer-clocked", AIC7880State, seq_clocked, false),
    DEFINE_PROP_BOOL("external-scb-ram", AIC7880State, external_scb_ram, false),
    DEFINE_PROP_UINT32("external-scb-size", AIC7880State, external_scb_size, 0),
    DEFINE_PROP_UINT8("external-scb-width", AIC7880State,
                      external_scb_width, 8),
    DEFINE_PROP_BOOL("external-scb-shared", AIC7880State,
                     external_scb_shared, false),
    DEFINE_PROP_BOOL("x-test-peer", AIC7880State, test_peer, false),
    DEFINE_PROP_BOOL("o2-pci-diagnostic", AIC7880State,
                     o2_pci_diagnostic, false),
    DEFINE_PROP_BOOL("o2-storage-diagnostic", AIC7880State,
                     o2_storage_diagnostic, false),
};

static void aic7880_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    pc->realize = aic7880_realize;
    pc->exit = aic7880_exit;
    pc->config_write = aic7880_write_config;
    pc->vendor_id = AIC7880_LIMITS_PCI_VENDOR_ID;
    pc->device_id = AIC7880_LIMITS_PCI_DEVICE_ID;
    pc->class_id = PCI_CLASS_STORAGE_SCSI;
    rc->phases.hold = aic7880_reset_hold;
    dc->desc = "Adaptec AIC-7880 SCSI host adapter";
    dc->vmsd = &vmstate_aic7880;
    device_class_set_props(dc, aic7880_properties);
    set_bit(DEVICE_CATEGORY_STORAGE, dc->categories);
}

static const TypeInfo aic7880_info = {
    .name = TYPE_AIC7880,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(AIC7880State),
    .class_init = aic7880_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void aic7880_register_types(void)
{
    type_register_static(&aic7880_info);
}

type_init(aic7880_register_types)
