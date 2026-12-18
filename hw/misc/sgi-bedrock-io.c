/* SPDX-License-Identifier: BSD-3-Clause */
/* Bedrock I/O interface: Crosstalk inbound access, widget PIO and block
 * transfer engines. */
#include "qemu/osdep.h"
#include "hw/misc/sgi-bedrock-io.h"
#include "hw/misc/sgi-bedrock.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/sgi-xio-port.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "system/dma.h"
#include "system/replay.h"
#include "hw/core/cpu.h"
#include "hw/misc/sgi-xio-widget.h"
#include "trace.h"

/*
 * The identification, status and control slots of the block every XIO
 * widget begins with (hw/misc/sgi-xio-widget.h); the rest are the I/O
 * interface's own.
 */
#define II_WIDGET_ID       SGI_XIO_WIDGET_ID
#define II_WIDGET_STATUS   SGI_XIO_WIDGET_STATUS
#define II_WIDGET_CONTROL  SGI_XIO_WIDGET_CONTROL
#define II_LOCAL_PROTECT   0x00100
#define II_OUT_ACCESS      0x00110
#define II_IN_ACCESS       0x00118
#define II_DEVICE_MASK     0x00120
#define II_LINK_STATUS     0x00128
#define II_LINK_LOG        0x00130
#define II_INTERRUPT_DEST  0x00138
#define II_SCRATCH0        0x00150
#define II_ITTE0           0x00160
#define II_REQBUF0         0x00198
#define II_MISC_ERROR_MASK 0x001e8
#define II_CREDIT_TIMEOUT  0x001e0
#define II_TAIL_TIMEOUT    0x001f0
#define II_ERROR_CLEAR     0x001f8
#define II_BTE_CONTROL     0x00200
#define II_REQ_MANAGEMENT  0x003a8
#define II_REQ_CONTROL     0x003b0
#define II_REQ_TIMEOUT     0x003b8
#define II_REQ_PRESCALER   0x003c0
#define II_BTE0            0x10000
#define II_BTE1            0x20000

/* Bit 0 is set in the PROM register table's reset word. */
#define II_WIDGET_ID_VALUE ((UINT64_C(0xc110) << 12) | \
    (UINT64_C(0x24) << 1) | 1)
#define II_WIDGET_CONTROL_MASK UINT64_C(0x7fe01f)
/* Tag mode 1 and destination credit 2; bits 3:0 come from host-widget. */
#define II_WIDGET_CONTROL_RESET UINT64_C(0x4010)
#define II_LINK_STATUS_MASK UINT64_C(0x3ff0fff7d3f)
/* The PROM table's 0x3fc03ff040a with the link up and remote power bits set. */
#define II_LINK_RESET UINT64_C(0x3fc03ff640a)
#define II_LINK_UP (UINT64_C(1) << 13)
#define II_REMOTE_POWER (UINT64_C(1) << 14)
#define II_BTE_BUSY (UINT64_C(1) << 20)
#define II_BTE_ERROR (UINT64_C(1) << 16)
#define II_BTE_LENGTH_MASK UINT64_C(0xffff)
#define II_BTE_ADDR_MASK UINT64_C(0xffffffff80)
#define II_PASSWORD UINT64_C(0x53474972756c6573)

/*
 * Widget 0 and both block transfer engines start enabled.  No source
 * states the reset value; it is inferred.  The hub clears one of these
 * bits to shut its source down after an error and software sets it again,
 * and the vendor's system-level diagnostic fails a freshly booted node
 * whose engine bits are clear without having written them.  The model
 * never shuts a source down, so the bits stay set until reset.
 */
#define II_MISC_ERROR_MASK_RESET UINT64_C(0x111)

/*
 * XIO bit 47 selects register space over memory. The address map puts
 * the target node in bits 46:39 and the
 * Bedrock's own registers in small window 1 of the node's I/O space in the
 * checked remote form (bit 23), 8 MB wide,
 * with the second processor interface 0x200000 above the first.
*/
#define II_XIO_REGISTER   (UINT64_C(1) << 47)
#define II_XIO_NODE_SHIFT 39
#define II_XIO_NODE_WIDTH 8
#define II_XIO_HUB_WINDOW UINT64_C(0x1800000)
#define II_XIO_HUB_MASK   UINT64_C(0x7fffff)

static int ii_retained_index(hwaddr offset)
{
    static const hwaddr singleton[] = {
        0x208, 0x210, 0x218, 0x220, 0x228, 0x300,
        0x140, 0x148, 0x388, 0x390, 0x398, 0x3a0, 0x600, 0x608, 0x610,
        0x30000, 0x30008,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(singleton); i++) {
        if (offset == singleton[i]) {
            return i;
        }
    }
    if (offset >= 0x308 && offset < 0x348 && !(offset & 7)) {
        return 17 + (offset - 0x308) / 8;
    }
    if (offset >= 0x400 && offset <= 0x5d8 && !(offset & 7)) {
        return 25 + (offset - 0x400) / 8;
    }
    return -1;
}

/* The graphics node-widget map, kept as written in the retained set. */
#define II_GFX_MAP0        0x00140

uint64_t sgi_bedrock_io_gfx_map(SGIBedrockIOState *s, unsigned int entry)
{
    g_assert(entry < 2);
    return s->retained[ii_retained_index(II_GFX_MAP0 + 8 * entry)];
}

static unsigned ii_reqbuf_index(hwaddr offset)
{
    if (offset == II_REQBUF0) {
        return 0;
    }
    if (offset >= II_REQBUF0 + 8 && offset <= II_REQBUF0 + 64) {
        return 1 + (offset - II_REQBUF0 - 8) / 8;
    }
    return 9;
}

static SGIBedrockIOBTE *ii_bte(SGIBedrockIOState *s, hwaddr *offset)
{
    if (*offset >= II_BTE0 && *offset < II_BTE0 + 0x30) {
        *offset -= II_BTE0;
        return &s->bte[0];
    }
    if (*offset >= II_BTE1 && *offset < II_BTE1 + 0x30) {
        *offset -= II_BTE1;
        return &s->bte[1];
    }
    return NULL;
}

/*
 * The node number XIO register packets are decoded against. Composed
 * into a Bedrock it is the one the local
 * block's revision word carries, which the firmware writes when it assigns
 * the node; a standalone unit keeps its
 * property.
*/
static unsigned ii_node_number(SGIBedrockIOState *s)
{
    return s->bedrock ? sgi_bedrock_node_number(s->bedrock) : s->node_number;
}

void sgi_bedrock_io_set_claimant(SGIBedrockIOState *s,
                                 SGIBedrockIOState *(*claimant)(void *opaque,
                                                                unsigned int),
                                 void *opaque)
{
    s->claimant = claimant;
    s->claimant_opaque = opaque;
}

/* The interface serving this number: this one, another node's, or none. */
static SGIBedrockIOState *ii_serving(SGIBedrockIOState *s, unsigned number)
{
    SGIBedrockIOState *other;

    if (number == ii_node_number(s)) {
        return s;
    }
    if (!s->claimant) {
        return NULL;
    }
    other = s->claimant(s->claimant_opaque, number);
    return other && ii_node_number(other) == number ? other : NULL;
}

SGIBedrockIOState *sgi_bedrock_io_serving(SGIBedrockIOState *s,
                                          unsigned int number)
{
    return ii_serving(s, number);
}

/*
 * The engine's interrupt-address register names where its completion
 * interrupt lands: bit 0 selects the processor
 * interface, bits 8:1 the node and bits 22:16 the level. The hub delivers it
 * by setting that level in the interface's interrupt-pending register through
 * the node's register window, offset 0x90 for interface 0 and
 * 0x200090 for interface 1; the same modify register an external widget's
 * interrupt packet reaches. A modify
 * write carries the level in bits 6:0 and sets it with bit 8.
*/
static void ii_bte_interrupt(SGIBedrockIOState *s, SGIBedrockIOBTE *bte)
{
    unsigned node = extract64(bte->interrupt, 1, 8);
    unsigned level = extract64(bte->interrupt, 16, 7);
    hwaddr offset = (bte->interrupt & 1) ? 0x200090 : 0x90;
    SGIBedrockIOState *target = ii_serving(s, node);
    uint8_t buffer[8];

    if (!sgi_bedrock_available(s->bedrock) ||
        (target && !sgi_bedrock_available(target->bedrock))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: powered-off BTE interrupt refused\n");
        return;
    }
    if (!target) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: BTE completion "
                      "interrupt to node %u reaches no node\n", node);
        return;
    }
    if (!target->hub_as_initialized) {
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: BTE completion interrupt "
                      "with no hub registers linked\n");
        return;
    }
    stq_be_p(buffer, (UINT64_C(1) << 8) | level);
    if (address_space_write(&target->hub_as, offset, MEMTXATTRS_UNSPECIFIED,
                            buffer, sizeof(buffer)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: BTE completion interrupt not delivered\n");
    }
}

/*
 * A finished engine reports completion the way its launch selected. With the
 * notify control bit it writes the final
 * length-status word to the notification line; without it it raises the
 * completion interrupt the interrupt-address
 * register names. The interrupt lands in the node's own register window,
 * which reaches this I/O interface again.
 * Every launch finishes inside the launching MMIO write (ii_bte_run), and a
 * self-directed completion writes back
 * into this device; either way QEMU's re-entrancy guard would drop the write.
 * Deliver the interrupt from a bottom
 * half that runs once the launching access has returned. The
 * notification-line write targets ordinary memory and
 * stays synchronous.
*/
static MemTxResult ii_bte_memory_rw(SGIBedrockIOState *s, hwaddr address,
                                    void *buffer, size_t size, bool write)
{
    MemTxResult result;

    if (s->bte_local_rw &&
        s->bte_local_rw(s->bte_local_opaque, address, buffer, size, write,
                        &result)) {
        return result;
    }
    return write ? dma_memory_write(s->dma_as, address, buffer, size,
                                    MEMTXATTRS_UNSPECIFIED) :
                   dma_memory_read(s->dma_as, address, buffer, size,
                                   MEMTXATTRS_UNSPECIFIED);
}

static void ii_bte_signal(SGIBedrockIOState *s, SGIBedrockIOBTE *bte)
{
    uint64_t value;

    if (!sgi_bedrock_available(s->bedrock)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: powered-off BTE completion refused\n");
        return;
    }
    if (!(bte->control & (1 << 4))) {
        bte->signal_pending = true;
        replay_bh_schedule_event(bte->signal_bh);
        return;
    }
    value = cpu_to_be64(bte->status);
    if (ii_bte_memory_rw(s, bte->notification, &value, sizeof(value),
                          true) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: BTE notification write failed\n");
    }
}

/*
 * Scheduled through record/replay, so a replay raises the interrupt at the
 * same instruction its recording did. A replay event outlives
 * qemu_bh_cancel(), so a reset that cleared signal_pending is what stops a
 * completion queued before it.
 */
static void ii_bte_signal_bh(void *opaque)
{
    SGIBedrockIOBTE *bte = opaque;

    if (!bte->signal_pending) {
        return;
    }
    bte->signal_pending = false;
    ii_bte_interrupt(bte->io, bte);
}

/*
 * A started engine moves its whole transfer, one 128-byte line at a time,
 * before the write that starts it returns.
 * The PROM's hub BTE check starts both engines on equal copies, waits for
 * engine 0's completion interrupt alone,
 * then compares both copies. It relies on engine 1 finishing close behind
 * engine 0, which on hardware is inferred
 * from the two starting stores issuing back to back, not measured. An engine
 * paced by a timer instead runs on the
 * host's clock, in the main loop, and the processor can fall arbitrarily far
 * behind it: the store that starts
 * engine 1 has landed milliseconds after engine 0 started, and the check then
 * compared engine 1's copy before it
 * was done. Finishing the data inside the starting access means no register
 * read or completion signal can show a
 * transfer in progress.
*/
static void ii_bte_run(SGIBedrockIOState *s, SGIBedrockIOBTE *bte)
{
    uint8_t buffer[128] = { 0 };
    uint64_t remaining = bte->status & II_BTE_LENGTH_MASK;

    while (remaining) {
        MemTxResult result = MEMTX_OK;

        if (!sgi_bedrock_available(s->bedrock)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-bedrock-io: powered-off BTE transfer refused\n");
            return;
        }
        if (!(bte->control & 1)) {
            result = ii_bte_memory_rw(s, bte->source, buffer,
                                       sizeof(buffer), false);
        }
        if (result == MEMTX_OK) {
            result = ii_bte_memory_rw(s, bte->destination, buffer,
                                        sizeof(buffer), true);
        }
        if (result != MEMTX_OK) {
            /* The failed line and those after it are still owed. */
            bte->status = remaining | II_BTE_ERROR;
            ii_bte_signal(s, bte);
            return;
        }
        remaining--;
        bte->source = (bte->source + 128) & II_BTE_ADDR_MASK;
        bte->destination = (bte->destination + 128) & II_BTE_ADDR_MASK;
    }
    bte->status = 0;
    ii_bte_signal(s, bte);
}

/*
 * With the peer held or unpowered the link reads down: bit 13 (link up) and
 * bit 14 (remote power) clear (inferred from their names and the PROM's use
 * of bit 13; the physical values are unmeasured). The stored bits are kept,
 * so the link comes back as it was when the peer does.
 */
static uint64_t ii_link_status_read(const SGIBedrockIOState *s)
{
    return s->peer_down ? s->link_status & ~(II_LINK_UP | II_REMOTE_POWER) :
                          s->link_status;
}

static uint64_t ii_read(void *opaque, hwaddr offset, unsigned size)
{
    SGIBedrockIOState *s = opaque;
    SGIBedrockIOBTE *bte;
    unsigned index = ii_reqbuf_index(offset);
    int retained = ii_retained_index(offset);

    if (retained >= 0) {
        return s->retained[retained];
    }
    if (index < 9) {
        return s->request_buffer[index];
    }
    bte = ii_bte(s, &offset);
    if (bte) {
        switch (offset) {
        case 0: return bte->status;
        case 8: return bte->source;
        case 0x10: return bte->destination;
        case 0x18:
            /*
             * Reading control terminates a transfer in progress. None
             * outlives its starting write here, so this only drops the
             * busy bit of an engine armed but never started.
            */
            bte->status &= ~II_BTE_BUSY;
            return bte->control;
        case 0x20: return bte->notification;
        case 0x28: return bte->interrupt;
        }
    }
    switch (offset) {
    case II_WIDGET_ID: return II_WIDGET_ID_VALUE | (uint64_t)s->revision << 28;
    case II_WIDGET_STATUS:
        /* No request pending, no timeout, retry or error detected. */
        return 0;
    case II_WIDGET_CONTROL: return s->widget_control;
    case II_LOCAL_PROTECT: return s->local_protect;
    case II_OUT_ACCESS: return s->outbound_access;
    case II_IN_ACCESS: return s->inbound_access;
    case II_DEVICE_MASK: return s->device_mask;
    case II_LINK_STATUS: return ii_link_status_read(s);
    case II_LINK_LOG: return s->link_log;
    case II_INTERRUPT_DEST: return s->interrupt_destination & ~(1 << 28);
    case II_SCRATCH0:
    case II_SCRATCH0 + 8: {
        unsigned scratch = (offset - II_SCRATCH0) / 8;

        uint64_t value = qatomic_load_acquire(&s->scratch[scratch]);

        trace_sgi_bedrock_io_scratch_read(current_cpu ? current_cpu->cpu_index
                                                      : -1,
                                          scratch, value);
        return value;
    }
    case II_MISC_ERROR_MASK: return s->misc_error_mask;
    case II_CREDIT_TIMEOUT: return s->credit_timeout;
    case II_TAIL_TIMEOUT: return s->tail_timeout;
    case II_BTE_CONTROL: return s->bte_control;
    case II_REQ_MANAGEMENT: return s->request_management;
    case II_REQ_CONTROL: return s->request_control;
    case II_REQ_TIMEOUT: return s->request_timeout;
    case II_REQ_PRESCALER: return s->request_prescaler;
    case II_ERROR_CLEAR: return 0;
    default:
        if (offset >= II_ITTE0 && offset < II_ITTE0 + 7 * 8) {
            return s->itte[(offset - II_ITTE0) / 8];
        }
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: unsupported read at 0x%"
                      HWADDR_PRIx "\n", offset);
        return 0;
    }
}

/*
 * Bit 13 of link control and status is the crosstalk link-up status. With no
 * XIO peer cabled it is taken to read 0 (inferred; the physical value is
 * unmeasured) and nothing software writes can raise it. The rest of the word
 * is the same either way.
 */
static uint64_t ii_link_status_fixup(const SGIBedrockIOState *s,
                                     uint64_t value)
{
    return s->xio_peer ? value : value & ~II_LINK_UP;
}

static void ii_peer_power(void *opaque, int line, int level)
{
    SGI_BEDROCK_IO(opaque)->peer_down = !level;
}

static void ii_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    SGIBedrockIOState *s = opaque;
    SGIBedrockIOBTE *bte;
    unsigned index = ii_reqbuf_index(offset);
    int retained = ii_retained_index(offset);

    /* Both keep all 64 bits: model policy, not an established field map. */
    if (retained >= 0) {
        if (s->bedrock &&
            (offset == II_GFX_MAP0 || offset == II_GFX_MAP0 + 8)) {
            sgi_bedrock_gfx_map_written(s->bedrock,
                                        (offset - II_GFX_MAP0) / 8, value);
        }
        s->retained[retained] = value;
        return;
    }
    if (index < 9) {
        s->request_buffer[index] = value;
        return;
    }
    bte = ii_bte(s, &offset);
    if (bte) {
        switch (offset) {
        case 0:
            bte->status = value & (II_BTE_LENGTH_MASK | II_BTE_BUSY);
            return;
        case 8:
            bte->source = value & II_BTE_ADDR_MASK;
            return;
        case 0x10:
            bte->destination = value & II_BTE_ADDR_MASK;
            return;
        case 0x18:
            bte->control = value & 0x111;
            if (bte->control & (1 << 8)) {
                qemu_log_mask(LOG_UNIMP,
                              "sgi-bedrock-io: BTE poison is unsupported\n");
                return;
            }
            if (!(bte->status & II_BTE_BUSY)) {
                return;
            }
            if (!(bte->status & II_BTE_LENGTH_MASK)) {
                bte->status = 0;
                qemu_log_mask(LOG_UNIMP,
                              "sgi-bedrock-io: zero-count BTE start\n");
                return;
            }
            {
                uint64_t bytes = (bte->status & II_BTE_LENGTH_MASK) * 128;
                bool source_overflow = !(bte->control & 1) &&
                    bte->source > (UINT64_C(1) << 40) - bytes;
                bool destination_overflow =
                    bte->destination > (UINT64_C(1) << 40) - bytes;

                if (source_overflow || destination_overflow) {
                    bte->status = (bte->status & II_BTE_LENGTH_MASK) |
                                  II_BTE_ERROR;
                    ii_bte_signal(s, bte);
                    return;
                }
            }
            ii_bte_run(s, bte);
            return;
        case 0x20:
            bte->notification = value & II_BTE_ADDR_MASK;
            return;
        case 0x28:
            bte->interrupt = value & 0x7f01ff;
            return;
        }
    }
    switch (offset) {
    case II_WIDGET_ID:
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: write to the "
                      "read-only widget identification ignored\n");
        return;
    case II_WIDGET_STATUS:
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: widget status write "
                      "ignored, no error state to clear\n");
        return;
    case II_WIDGET_CONTROL:
        s->widget_control = value & II_WIDGET_CONTROL_MASK;
        return;
    case II_LOCAL_PROTECT:
        s->local_protect = value;
        return;
    case II_LOCAL_PROTECT + 8:
        if (value == II_PASSWORD) {
            s->local_protect |= UINT64_C(1) << s->local_region;
        }
        return;
    case II_OUT_ACCESS:
        s->outbound_access = value;
        return;
    case II_IN_ACCESS:
        s->inbound_access = value;
        return;
    case II_DEVICE_MASK:
        s->device_mask |= value;
        return;
    case II_LINK_STATUS:
        value &= II_LINK_STATUS_MASK;
        if (s->peer_down) {
            /* The bits read as down; a write-back of them must not stick. */
            value = (value & ~(II_LINK_UP | II_REMOTE_POWER)) |
                    (s->link_status & (II_LINK_UP | II_REMOTE_POWER));
        }
        s->link_status = ii_link_status_fixup(s, value);
        return;
    case II_LINK_LOG:
        if (value == 0) {
            s->link_log = 0;
        } else {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-bedrock-io: nonzero link-log write\n");
        }
        return;
    case II_INTERRUPT_DEST:
        s->interrupt_destination = value & UINT64_C(0x101ff7f);
        return;
    case II_SCRATCH0:
    case II_SCRATCH0 + 8: {
        unsigned scratch = (offset - II_SCRATCH0) / 8;

        qatomic_store_release(&s->scratch[scratch], value);
        trace_sgi_bedrock_io_scratch_write(current_cpu ? current_cpu->cpu_index
                                                       : -1,
                                           scratch, value);
        /*
         * Scratch 0 is where the stock PROM publishes an interface's fitted
         * processors; the owning node joins its
         * processors on that publication under multi-threaded TCG
         * (sgi_bedrock_presence_published()). The value is already
         * stored. A standalone device has no owning node.
        */
        if (scratch == 0 && s->bedrock) {
            sgi_bedrock_presence_published(s->bedrock);
        }
        return;
    }
    case II_MISC_ERROR_MASK:
        s->misc_error_mask |= value & 0x1111;
        return;
    case II_CREDIT_TIMEOUT:
        s->credit_timeout = value & 0x3ffffff;
        return;
    case II_TAIL_TIMEOUT:
        s->tail_timeout = value & UINT64_C(0x0fffffff03ffffff);
        return;
    case II_ERROR_CLEAR:
        if (value) {
            qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: error clear 0x%" PRIx64
                          " ignored, no error state to clear\n", value);
        }
        return;
    case II_BTE_CONTROL:
        s->bte_control = value & 0x10f;
        return;
    case II_REQ_MANAGEMENT:
        s->request_management = value & UINT64_C(0x13ffffffff30f3);
        return;
    case II_REQ_CONTROL:
        s->request_control = value & 0x1ff0f;
        return;
    case II_REQ_TIMEOUT:
        s->request_timeout = value & 0xff;
        return;
    case II_REQ_PRESCALER:
        s->request_prescaler = value & 0xffffff;
        return;
    default:
        if (offset >= II_ITTE0 && offset < II_ITTE0 + 7 * 8) {
            s->itte[(offset - II_ITTE0) / 8] = value & 0x1f1f;
            return;
        }
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: unsupported write at 0x%"
                      HWADDR_PRIx " value 0x%" PRIx64 "\n", offset, value);
    }
}

/*
 * A processor's PIO request leaves on the XIO link to the widget its
 * address names. The hand-on into that widget's view goes through an
 * SGIPioForward: it calls the handlers address_space_write() would reach,
 * in the same order, remembering the page between topology changes.
 */
static MemTxResult ii_pio_rw(SGIBedrockIOState *s, hwaddr offset,
                             uint64_t *data, unsigned size, bool write)
{
    uint8_t buffer[8];
    unsigned widget;
    hwaddr target;
    MemTxResult result;

    if (!sgi_bedrock_available(s->bedrock)) {
        return MEMTX_ACCESS_ERROR;
    }
    if (offset < 0x10000000) {
        widget = offset >> 24;
        target = offset & 0xffffff;
    } else if (offset >= 0x20000000) {
        unsigned entry = (offset >> 29) - 1;
        uint64_t itte;

        if (entry >= 7) {
            return MEMTX_DECODE_ERROR;
        }
        itte = s->itte[entry];
        widget = extract64(itte, 8, 4);
        target = (extract64(itte, 0, 5) << 29) | (offset & 0x1fffffff);
        if (itte & (1 << 12)) {
            target |= UINT64_C(1) << 47;
        }
    } else {
        return MEMTX_DECODE_ERROR;
    }
    if (!(s->local_protect & (UINT64_C(1) << s->local_region)) ||
        !(s->outbound_access & (UINT64_C(1) << widget))) {
        return MEMTX_ACCESS_ERROR;
    }
    if (widget == 1 && target == 0) {
        uint64_t identity = II_WIDGET_ID_VALUE | (uint64_t)s->revision << 28;

        if (!write) {
            *data = identity;
        }
        return MEMTX_OK;
    }
    if (write) {
        switch (size) {
        case 1:
            buffer[0] = *data;
            break;
        case 2:
            stw_be_p(buffer, *data);
            break;
        case 4:
            stl_be_p(buffer, *data);
            break;
        case 8:
            stq_be_p(buffer, *data);
            break;
        default:
            return MEMTX_DECODE_ERROR;
        }
        if (!s->widget_as_initialized[widget]) {
            return MEMTX_DECODE_ERROR;
        }
        return sgi_pio_forward_write(&s->widget_forward[widget], target,
                                     MEMTXATTRS_UNSPECIFIED, buffer, size);
    }
    if (!s->widget_as_initialized[widget]) {
        return MEMTX_DECODE_ERROR;
    }
    result = sgi_pio_forward_read(&s->widget_forward[widget], target,
                                  MEMTXATTRS_UNSPECIFIED, buffer, size);
    if (result != MEMTX_OK) {
        return result;
    }
    switch (size) {
    case 1:
        *data = buffer[0];
        break;
    case 2:
        *data = lduw_be_p(buffer);
        break;
    case 4:
        *data = ldl_be_p(buffer);
        break;
    case 8:
        *data = ldq_be_p(buffer);
        break;
    }
    return MEMTX_OK;
}

static MemTxResult ii_inbound_register(SGIBedrockIOState *s, hwaddr address,
                                       void *buffer, size_t size, bool write)
{
    unsigned node = extract64(address, II_XIO_NODE_SHIFT, II_XIO_NODE_WIDTH);
    hwaddr window = extract64(address, 0, II_XIO_NODE_SHIFT);
    SGIBedrockIOState *target = ii_serving(s, node);

    if (!target) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: XIO register "
                      "access to node %u arrives nowhere\n", node);
        return MEMTX_DECODE_ERROR;
    }
    if (!sgi_bedrock_available(target->bedrock)) {
        return MEMTX_ACCESS_ERROR;
    }
    /* Another node's packet: that node's interface serves it as its own. */
    s = target;
    if ((window & ~II_XIO_HUB_MASK) != II_XIO_HUB_WINDOW) {
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: unsupported XIO "
                      "register access at 0x%" HWADDR_PRIx "\n", window);
        return MEMTX_DECODE_ERROR;
    }
    if (!s->hub_as_initialized) {
        qemu_log_mask(LOG_UNIMP, "sgi-bedrock-io: hub-registers not linked\n");
        return MEMTX_DECODE_ERROR;
    }
    if (write) {
        return address_space_write(&s->hub_as, window & II_XIO_HUB_MASK,
                                   MEMTXATTRS_UNSPECIFIED, buffer, size);
    }
    return address_space_read(&s->hub_as, window & II_XIO_HUB_MASK,
                              MEMTXATTRS_UNSPECIFIED, buffer, size);
}

/* The shared window must check every possible source before forwarding. */
static bool ii_inbound_permitted(SGIBedrockIOState *s, unsigned widget,
                                 unsigned device)
{
    if (widget > 15 || device > 7 ||
        !(s->inbound_access & (UINT64_C(1) << widget))) {
        return false;
    }
    if (widget >= 8 &&
        !(s->device_mask & (UINT64_C(1) << ((widget - 8) * 8 + device)))) {
        return false;
    }
    return true;
}

MemTxResult sgi_bedrock_io_inbound_rw(SGIBedrockIOState *s, unsigned widget,
                                      unsigned device, hwaddr address,
                                      void *buffer, size_t size, bool write)
{
    if (!sgi_bedrock_available(s->bedrock)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: main power off\n");
        return MEMTX_ACCESS_ERROR;
    }
    if (!ii_inbound_permitted(s, widget, device)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: inbound %s from "
                      "widget %u device %u at 0x%" HWADDR_PRIx " refused "
                      "(inbound-access=0x%" PRIx64 " device-mask=0x%" PRIx64
                      ")\n", write ? "write" : "read", widget, device,
                      address, s->inbound_access, s->device_mask);
        return MEMTX_ACCESS_ERROR;
    }
    if (address & II_XIO_REGISTER) {
        return ii_inbound_register(s, address, buffer, size, write);
    }
    if (write) {
        return address_space_write(s->dma_as, address, MEMTXATTRS_UNSPECIFIED,
                                   buffer, size);
    }
    return address_space_read(s->dma_as, address, MEMTXATTRS_UNSPECIFIED,
                              buffer, size);
}

void sgi_bedrock_io_set_destination(SGIBedrockIOState *s,
                                   SGIBedrockIODestinationRW rw, void *opaque)
{
    s->destination_rw = rw;
    s->destination_opaque = opaque;
}

MemTxResult sgi_bedrock_io_source_rw(SGIBedrockIOState *s,
                                    const SGIXioSource *source,
                                    hwaddr address, void *buffer, size_t size,
                                    bool write,
                                    SGIXioPacketAttrs packet_attrs)
{
    SGIBedrockIOState *target = s;
    unsigned first, last;
    MemTxResult result;

    if (!sgi_bedrock_available(s->bedrock)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: main power off\n");
        return MEMTX_ACCESS_ERROR;
    }
    if (!source || !source->widget_known || source->widget > 15 ||
        (source->device_known && source->device > 7)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: explicit packet has unknown source\n");
        return MEMTX_ACCESS_ERROR;
    }
    if (address >= SGI_BEDROCK_IO_INBOUND_SIZE ||
        size > SGI_BEDROCK_IO_INBOUND_SIZE - address) {
        return MEMTX_DECODE_ERROR;
    }
    if (address & II_XIO_REGISTER) {
        target = ii_serving(s, extract64(address, II_XIO_NODE_SHIFT,
                                         II_XIO_NODE_WIDTH));
        if (!target) {
            return MEMTX_DECODE_ERROR;
        }
    }
    if (!sgi_bedrock_available(target->bedrock)) {
        return MEMTX_ACCESS_ERROR;
    }
    first = source->device_known ? source->device : 0;
    last = source->device_known ? source->device : 7;
    for (unsigned device = first; device <= last; device++) {
        if (!ii_inbound_permitted(s, source->widget, device) ||
            !ii_inbound_permitted(target, source->widget, device)) {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-bedrock-io: explicit packet from widget %u "
                          "device %u refused\n", source->widget, device);
            return MEMTX_ACCESS_ERROR;
        }
    }
    /* The typed operation has no MemoryRegion dispatch to hold this guard. */
    if (DEVICE(s)->mem_reentrancy_guard.engaged_in_io ||
        DEVICE(target)->mem_reentrancy_guard.engaged_in_io) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-bedrock-io: reentrant explicit packet refused\n");
        return MEMTX_ACCESS_ERROR;
    }
    DEVICE(s)->mem_reentrancy_guard.engaged_in_io = true;
    DEVICE(target)->mem_reentrancy_guard.engaged_in_io = true;
    if (s->destination_rw) {
        result = s->destination_rw(s->destination_opaque, source, address,
                                    buffer, size, write, packet_attrs);
    } else {
        result = sgi_bedrock_io_inbound_rw(s, source->widget, first, address,
                                          buffer, size, write);
    }
    DEVICE(target)->mem_reentrancy_guard.engaged_in_io = false;
    DEVICE(s)->mem_reentrancy_guard.engaged_in_io = false;
    return result;
}

void sgi_bedrock_io_disable_device(SGIBedrockIOState *s, unsigned widget,
                                    unsigned device)
{
    if (widget >= 8 && widget <= 15 && device < 8) {
        s->device_mask &= ~(UINT64_C(1) << ((widget - 8) * 8 + device));
    }
}

/* With no source ID on the shared window, a denied candidate must block
 * it. */
static bool ii_inbound_pick_widget(SGIBedrockIOState *s, unsigned *widget)
{
    bool found = false;

    for (unsigned candidate = 0; candidate < 16; candidate++) {
        if (!(s->inbound_widget_mask & (1U << candidate))) {
            continue;
        }
        if (!ii_inbound_permitted(s, candidate, s->inbound_device)) {
            return false;
        }
        if (!found) {
            *widget = candidate;
            found = true;
        }
    }
    return found;
}

static MemTxResult ii_inbound_read(void *opaque, hwaddr offset, uint64_t *value,
                                   unsigned size, MemTxAttrs attrs)
{
    SGIBedrockIOState *s = opaque;
    uint8_t buffer[8] = { 0 };
    MemTxResult result;
    unsigned widget;

    if (!ii_inbound_pick_widget(s, &widget)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: inbound read at 0x%"
                      HWADDR_PRIx " refused for widget mask 0x%x "
                      "(inbound-access=0x%" PRIx64 " device-mask=0x%" PRIx64
                      ")\n", offset, s->inbound_widget_mask,
                      s->inbound_access, s->device_mask);
        return MEMTX_ACCESS_ERROR;
    }
    result = sgi_bedrock_io_inbound_rw(s, widget, s->inbound_device, offset,
                                       buffer, size, false);
    if (result != MEMTX_OK) {
        return result;
    }
    switch (size) {
    case 1:
        *value = buffer[0];
        break;
    case 2:
        *value = lduw_be_p(buffer);
        break;
    case 4:
        *value = ldl_be_p(buffer);
        break;
    case 8:
        *value = ldq_be_p(buffer);
        break;
    }
    return MEMTX_OK;
}

static MemTxResult ii_inbound_write(void *opaque, hwaddr offset, uint64_t value,
                                    unsigned size, MemTxAttrs attrs)
{
    SGIBedrockIOState *s = opaque;
    uint8_t buffer[8];
    unsigned widget;

    switch (size) {
    case 1:
        buffer[0] = value;
        break;
    case 2:
        stw_be_p(buffer, value);
        break;
    case 4:
        stl_be_p(buffer, value);
        break;
    case 8:
        stq_be_p(buffer, value);
        break;
    default:
        return MEMTX_DECODE_ERROR;
    }
    if (!ii_inbound_pick_widget(s, &widget)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-bedrock-io: inbound write at 0x%"
                      HWADDR_PRIx " refused for widget mask 0x%x "
                      "(inbound-access=0x%" PRIx64 " device-mask=0x%" PRIx64
                      ")\n", offset, s->inbound_widget_mask,
                      s->inbound_access, s->device_mask);
        return MEMTX_ACCESS_ERROR;
    }
    return sgi_bedrock_io_inbound_rw(s, widget, s->inbound_device, offset,
                                     buffer, size, true);
}

/*
 * The buffer form of sgi_bedrock_io_inbound_rw(): how much of a range from
 * this source can move as one buffer. It is the memory class only, and only
 * while the unit is powered and the source permitted. Everything else is
 * zero, with nothing changed and nothing logged, and the per-access path
 * then refuses, logs or decodes it exactly as before.
 *
 * One check for the whole buffer gives the answer one check per access
 * would. A buffer transfer runs under the BQL from start to finish, and so
 * does everything that changes this check's inputs: register writes, reset,
 * power and migration load.
 */
static hwaddr ii_inbound_buffer_span(SGIBedrockIOState *s, unsigned widget,
                                     unsigned device, hwaddr address,
                                     hwaddr size)
{
    if (!sgi_bedrock_available(s->bedrock) ||
        !ii_inbound_permitted(s, widget, device) ||
        address >= II_XIO_REGISTER) {
        return 0;
    }
    return MIN(size, II_XIO_REGISTER - address);
}

/*
 * The memory class moves on with the buffer-only transfers, so a part of the
 * DMA space that needs an ordinary access stops the buffer there and is left
 * to the per-access path, at its own widths.
 */
static hwaddr ii_inbound_read_buffer_from(SGIBedrockIOState *s,
                                          unsigned widget, unsigned device,
                                          hwaddr address, void *buffer,
                                          hwaddr size, MemTxResult *result)
{
    hwaddr span = ii_inbound_buffer_span(s, widget, device, address, size);
    MemTxResult part = MEMTX_OK;
    hwaddr moved;

    if (!span) {
        return 0;
    }
    moved = address_space_read_buffer_only(s->dma_as, address,
                                           MEMTXATTRS_UNSPECIFIED, buffer,
                                           span, &part);
    trace_sgi_bedrock_io_inbound_buffer(widget, device, address, span, false,
                                        moved);
    if (moved) {
        *result = part;
    }
    return moved;
}

static hwaddr ii_inbound_write_buffer_from(SGIBedrockIOState *s,
                                           unsigned widget, unsigned device,
                                           hwaddr address, const void *buffer,
                                           hwaddr size, MemTxResult *result)
{
    hwaddr span = ii_inbound_buffer_span(s, widget, device, address, size);
    MemTxResult part = MEMTX_OK;
    hwaddr moved;

    if (!span) {
        return 0;
    }
    moved = address_space_write_buffer_only(s->dma_as, address,
                                            MEMTXATTRS_UNSPECIFIED, buffer,
                                            span, &part);
    trace_sgi_bedrock_io_inbound_buffer(widget, device, address, span, true,
                                        moved);
    if (moved) {
        *result = part;
    }
    return moved;
}

/* The shared window's buffers take the same candidate rule as its accesses. */
static hwaddr ii_inbound_read_buffer(void *opaque, hwaddr offset, void *buffer,
                                     hwaddr len, MemTxAttrs attrs,
                                     MemTxResult *result)
{
    SGIBedrockIOState *s = opaque;
    unsigned widget;

    if (!ii_inbound_pick_widget(s, &widget)) {
        return 0;
    }
    return ii_inbound_read_buffer_from(s, widget, s->inbound_device, offset,
                                       buffer, len, result);
}

static hwaddr ii_inbound_write_buffer(void *opaque, hwaddr offset,
                                      const void *buffer, hwaddr len,
                                      MemTxAttrs attrs, MemTxResult *result)
{
    SGIBedrockIOState *s = opaque;
    unsigned widget;

    if (!ii_inbound_pick_widget(s, &widget)) {
        return 0;
    }
    return ii_inbound_write_buffer_from(s, widget, s->inbound_device, offset,
                                        buffer, len, result);
}

static MemTxResult ii_pio_read(void *opaque, hwaddr offset, uint64_t *value,
                               unsigned size, MemTxAttrs attrs)
{
    *value = 0;
    return ii_pio_rw(opaque, offset, value, size, false);
}

static MemTxResult ii_pio_write(void *opaque, hwaddr offset, uint64_t value,
                                unsigned size, MemTxAttrs attrs)
{
    return ii_pio_rw(opaque, offset, &value, size, true);
}

static MemTxResult ii_register_read(void *opaque, hwaddr offset,
                                    uint64_t *value, unsigned size,
                                    MemTxAttrs attrs)
{
    SGIBedrockIOState *s = opaque;

    if (!sgi_bedrock_available(s->bedrock)) {
        return MEMTX_ACCESS_ERROR;
    }
    *value = ii_read(opaque, offset, size);
    return MEMTX_OK;
}

static MemTxResult ii_register_write(void *opaque, hwaddr offset,
                                     uint64_t value, unsigned size,
                                     MemTxAttrs attrs)
{
    SGIBedrockIOState *s = opaque;

    if (!sgi_bedrock_available(s->bedrock)) {
        return MEMTX_ACCESS_ERROR;
    }
    ii_write(opaque, offset, value, size);
    return MEMTX_OK;
}

static const MemoryRegionOps ii_ops = {
    .read_with_attrs = ii_register_read,
    .write_with_attrs = ii_register_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

/* A polled read: one acquire load, paired with the write's release store. */
static MemTxResult ii_scratch_read(void *opaque, hwaddr offset,
                                   uint64_t *value, unsigned size,
                                   MemTxAttrs attrs)
{
    return ii_register_read(opaque, II_SCRATCH0 + offset, value, size, attrs);
}

static MemTxResult ii_scratch_write(void *opaque, hwaddr offset,
                                    uint64_t value, unsigned size,
                                    MemTxAttrs attrs)
{
    BQL_LOCK_GUARD();
    return ii_register_write(opaque, II_SCRATCH0 + offset, value, size, attrs);
}

static const MemoryRegionOps ii_scratch_ops = {
    .read_with_attrs = ii_scratch_read,
    .write_with_attrs = ii_scratch_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 8, .max_access_size = 8 },
    .impl = { .min_access_size = 8, .max_access_size = 8 },
};

static const MemoryRegionOps ii_pio_ops = {
    .read_with_attrs = ii_pio_read,
    .write_with_attrs = ii_pio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

static const MemoryRegionOps ii_inbound_ops = {
    .read_with_attrs = ii_inbound_read,
    .write_with_attrs = ii_inbound_write,
    .read_buffer = ii_inbound_read_buffer,
    .write_buffer = ii_inbound_write_buffer,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * Add an XIO widget view after realization. The composing machine retains
 * the endpoint for the lifetime of this interface.
 */
bool sgi_bedrock_io_set_widget(SGIBedrockIOState *s, unsigned int widget,
                               MemoryRegion *region, Error **errp)
{
    g_autofree char *name = NULL;

    if (widget >= ARRAY_SIZE(s->widget_as) || !region) {
        error_setg(errp, "Bedrock widget attachment has an invalid widget "
                   "or region");
        return false;
    }
    if (!qdev_is_realized(DEVICE(s))) {
        error_setg(errp, "Bedrock widget attachment requires a realized "
                   "interface");
        return false;
    }
    if (s->widget_as_initialized[widget] || s->widget_mr[widget]) {
        error_setg(errp, "Bedrock widget %u is already attached", widget);
        return false;
    }

    name = g_strdup_printf("sgi-bedrock-io.widget%u", widget);
    s->widget_mr[widget] = region;
    address_space_init(&s->widget_as[widget], region, name);
    sgi_pio_forward_init(&s->widget_forward[widget], &s->widget_as[widget],
                         name);
    s->widget_as_initialized[widget] = true;
    return true;
}

/* A composing parent may hand over its DMA address space before realize. */
void sgi_bedrock_io_set_dma_as(SGIBedrockIOState *s, AddressSpace *as)
{
    assert(!DEVICE(s)->realized);
    s->dma_as = as;
}

void sgi_bedrock_io_set_bte_local_rw(SGIBedrockIOState *s,
                                     SGIBedrockIOBTELocalRW rw,
                                     void *opaque)
{
    s->bte_local_rw = rw;
    s->bte_local_opaque = opaque;
}

static void ii_reset_enter(Object *obj, ResetType type)
{
    SGIBedrockIOState *s = SGI_BEDROCK_IO(obj);

    s->widget_control = II_WIDGET_CONTROL_RESET | s->host_widget;
    /* The PROM register table resets 60 bits, not 64. */
    s->local_protect = UINT64_C(0x0fffffffffffffff);
    s->outbound_access = UINT64_MAX;
    s->inbound_access = UINT64_MAX;
    s->device_mask = s->device_mask_reset;
    s->link_status = ii_link_status_fixup(s, II_LINK_RESET);
    s->link_log = 0;
    s->interrupt_destination = 0;
    s->credit_timeout = 0;
    s->tail_timeout = 0;
    s->bte_control = 0;
    s->request_management = 0;
    s->request_control = 0;
    s->request_timeout = 0;
    s->request_prescaler = 0;
    s->misc_error_mask = II_MISC_ERROR_MASK_RESET;
    memset(s->scratch, 0, sizeof(s->scratch));
    memset(s->itte, 0, sizeof(s->itte));
    memset(s->request_buffer, 0, sizeof(s->request_buffer));
    memset(s->retained, 0, sizeof(s->retained));
    for (unsigned i = 0; i < 2; i++) {
        qemu_bh_cancel(s->bte[i].signal_bh);
        s->bte[i].status = 0;
        s->bte[i].source = 0;
        s->bte[i].destination = 0;
        s->bte[i].control = 0;
        s->bte[i].notification = 0;
        s->bte[i].interrupt = 0;
        s->bte[i].signal_pending = false;
    }
}

static const VMStateDescription vmstate_ii_bte = {
    .name = "sgi-bedrock-io/bte", .version_id = 3, .minimum_version_id = 3,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(status, SGIBedrockIOBTE),
        VMSTATE_UINT64(source, SGIBedrockIOBTE),
        VMSTATE_UINT64(destination, SGIBedrockIOBTE),
        VMSTATE_UINT64(control, SGIBedrockIOBTE),
        VMSTATE_UINT64(notification, SGIBedrockIOBTE),
        VMSTATE_UINT64(interrupt, SGIBedrockIOBTE),
        VMSTATE_BOOL(signal_pending, SGIBedrockIOBTE),
        VMSTATE_END_OF_LIST()
    },
};

static int ii_post_load(void *opaque, int version_id)
{
    SGIBedrockIOState *s = opaque;

    /* A completion that had not yet delivered its interrupt resumes here. */
    for (unsigned i = 0; i < 2; i++) {
        if (s->bte[i].signal_pending) {
            qemu_bh_schedule(s->bte[i].signal_bh);
        }
    }
    return 0;
}

static const VMStateDescription vmstate_ii = {
    .name = TYPE_SGI_BEDROCK_IO, .version_id = 3, .minimum_version_id = 3,
    .post_load = ii_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(widget_control, SGIBedrockIOState),
        VMSTATE_UINT64(local_protect, SGIBedrockIOState),
        VMSTATE_UINT64(outbound_access, SGIBedrockIOState),
        VMSTATE_UINT64(inbound_access, SGIBedrockIOState),
        VMSTATE_UINT64(device_mask, SGIBedrockIOState),
        VMSTATE_UINT64(link_status, SGIBedrockIOState),
        VMSTATE_UINT64(link_log, SGIBedrockIOState),
        VMSTATE_UINT64(interrupt_destination, SGIBedrockIOState),
        VMSTATE_UINT64(credit_timeout, SGIBedrockIOState),
        VMSTATE_UINT64(tail_timeout, SGIBedrockIOState),
        VMSTATE_UINT64(bte_control, SGIBedrockIOState),
        VMSTATE_UINT64(request_management, SGIBedrockIOState),
        VMSTATE_UINT64(request_control, SGIBedrockIOState),
        VMSTATE_UINT64(request_timeout, SGIBedrockIOState),
        VMSTATE_UINT64(request_prescaler, SGIBedrockIOState),
        VMSTATE_UINT64(misc_error_mask, SGIBedrockIOState),
        VMSTATE_UINT64_ARRAY(scratch, SGIBedrockIOState, 2),
        VMSTATE_UINT64_ARRAY(itte, SGIBedrockIOState, 7),
        VMSTATE_UINT64_ARRAY(request_buffer, SGIBedrockIOState, 9),
        VMSTATE_UINT64_ARRAY(retained, SGIBedrockIOState, 96),
        VMSTATE_STRUCT_ARRAY(bte, SGIBedrockIOState, 2, 1, vmstate_ii_bte,
                             SGIBedrockIOBTE),
        VMSTATE_END_OF_LIST()
    },
};

static void ii_init(Object *obj)
{
    SGIBedrockIOState *s = SGI_BEDROCK_IO(obj);

    memory_region_init_io(&s->regs, obj, &ii_ops, s, TYPE_SGI_BEDROCK_IO,
                          SGI_BEDROCK_IO_REG_SIZE);
    /* Lockless drops the reentrancy guard; no scratch access starts another. */
    memory_region_init_io(&s->scratch_regs, obj, &ii_scratch_ops, s,
                          TYPE_SGI_BEDROCK_IO "-scratch",
                          sizeof(s->scratch));
    memory_region_enable_lockless_io(&s->scratch_regs);
    memory_region_add_subregion(&s->regs, II_SCRATCH0, &s->scratch_regs);
    memory_region_init_io(&s->pio, obj, &ii_pio_ops, s,
                          TYPE_SGI_BEDROCK_IO "-pio", SGI_BEDROCK_IO_PIO_SIZE);
    /*
     * A widget reached through this window may answer synchronously, with DMA
     * or an interrupt packet that returns
     * through our own inbound region. The re-entrancy guard is per device, so
     * an outer PIO callback would block that
     * second dispatch. Inbound stays guarded.
    */
    s->pio.disable_reentrancy_guard = true;
    memory_region_init_io(&s->inbound, obj, &ii_inbound_ops, s,
                          TYPE_SGI_BEDROCK_IO "-inbound",
                          SGI_BEDROCK_IO_INBOUND_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->regs);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->pio);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->inbound);
    qdev_init_gpio_in_named_with_opaque(DEVICE(obj), ii_peer_power, s,
                                        "xio-peer-power", 1);
    for (unsigned i = 0; i < 2; i++) {
        s->bte[i].io = s;
        s->bte[i].signal_bh = qemu_bh_new_guarded(ii_bte_signal_bh, &s->bte[i],
                                      &DEVICE(obj)->mem_reentrancy_guard);
    }
}

static void ii_unrealize(DeviceState *dev)
{
    SGIBedrockIOState *s = SGI_BEDROCK_IO(dev);

    for (unsigned i = 0; i < ARRAY_SIZE(s->bte); i++) {
        qemu_bh_cancel(s->bte[i].signal_bh);
        s->bte[i].signal_pending = false;
    }
    if (s->linked_dma_as_initialized) {
        address_space_destroy(&s->linked_dma_as);
        s->linked_dma_as_initialized = false;
    }
    if (s->hub_as_initialized) {
        address_space_destroy(&s->hub_as);
        s->hub_as_initialized = false;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(s->widget_as); i++) {
        if (s->widget_as_initialized[i]) {
            sgi_pio_forward_destroy(&s->widget_forward[i]);
            address_space_destroy(&s->widget_as[i]);
            s->widget_as_initialized[i] = false;
        }
    }
}

static void ii_finalize(Object *obj)
{
    SGIBedrockIOState *s = SGI_BEDROCK_IO(obj);

    ii_unrealize(DEVICE(obj));
    qemu_bh_delete(s->bte[0].signal_bh);
    qemu_bh_delete(s->bte[1].signal_bh);
}

static const Property ii_properties[] = {
    DEFINE_PROP_UINT8("local-region", SGIBedrockIOState, local_region, 0),
    DEFINE_PROP_UINT8("node-number", SGIBedrockIOState, node_number, 0),
    DEFINE_PROP_UINT8("revision", SGIBedrockIOState, revision, 1),
    DEFINE_PROP_UINT8("host-widget", SGIBedrockIOState, host_widget, 0xa),
    /*
     * Default to the two widget numbers an XBridge presents to its host port
     * (0xe and 0xf: hw/pci-host/sgi-xbridge.c
     * CHIP_HEAD_E/F, matching every populated SN1 xbridge_widgets list to
     * date). Nothing in a Bedrock+XBridge machine
     * is ever wired to widget 8.
    */
    DEFINE_PROP_UINT16("inbound-widget-mask", SGIBedrockIOState,
                       inbound_widget_mask, (1U << 0xe) | (1U << 0xf)),
    DEFINE_PROP_UINT8("inbound-device", SGIBedrockIOState, inbound_device, 0),
    DEFINE_PROP_UINT64("device-mask-reset", SGIBedrockIOState,
                       device_mask_reset, UINT64_MAX),
    /*
     * Whether an XIO peer is cabled to the interface. Without one the
     * crosstalk link is taken to read down in link control and status
     * (inferred; the physical value is unmeasured).
     */
    DEFINE_PROP_BOOL("xio-peer", SGIBedrockIOState, xio_peer, true),
    DEFINE_PROP_LINK("dma-memory", SGIBedrockIOState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("hub-registers", SGIBedrockIOState, hub_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-0", SGIBedrockIOState, widget_mr[0],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-1", SGIBedrockIOState, widget_mr[1],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-2", SGIBedrockIOState, widget_mr[2],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-3", SGIBedrockIOState, widget_mr[3],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-4", SGIBedrockIOState, widget_mr[4],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-5", SGIBedrockIOState, widget_mr[5],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-6", SGIBedrockIOState, widget_mr[6],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-7", SGIBedrockIOState, widget_mr[7],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-8", SGIBedrockIOState, widget_mr[8],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-9", SGIBedrockIOState, widget_mr[9],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-10", SGIBedrockIOState, widget_mr[10],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-11", SGIBedrockIOState, widget_mr[11],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-12", SGIBedrockIOState, widget_mr[12],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-13", SGIBedrockIOState, widget_mr[13],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-14", SGIBedrockIOState, widget_mr[14],
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_PROP_LINK("widget-15", SGIBedrockIOState, widget_mr[15],
                     TYPE_MEMORY_REGION, MemoryRegion *),
};

static void ii_realize(DeviceState *dev, Error **errp)
{
    SGIBedrockIOState *s = SGI_BEDROCK_IO(dev);

    if (s->local_region >= 64) {
        error_setg(errp, "local-region must be below 64");
        return;
    }
    if (s->node_number >= 128) {
        error_setg(errp, "node-number must be below 128");
        return;
    }
    if (s->host_widget >= 16) {
        error_setg(errp, "host-widget must be below 16");
        return;
    }
    if (s->revision >= 16) {
        error_setg(errp, "revision must fit four bits");
        return;
    }
    if (s->inbound_device >= 8) {
        error_setg(errp, "inbound-device must be below 8");
        return;
    }
    if (s->dma_mr) {
        address_space_init(&s->linked_dma_as, s->dma_mr,
                           "sgi-bedrock-io.dma");
        s->linked_dma_as_initialized = true;
        s->dma_as = &s->linked_dma_as;
    } else if (!s->dma_as) {
        error_setg(errp, TYPE_SGI_BEDROCK_IO " 'dma-memory' link not set");
        return;
    }
    if (s->hub_mr) {
        address_space_init(&s->hub_as, s->hub_mr,
                           "sgi-bedrock-io.hub-registers");
        s->hub_as_initialized = true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(s->widget_mr); i++) {
        if (s->widget_mr[i]) {
            g_autofree char *name =
                g_strdup_printf("sgi-bedrock-io.widget%u", i);

            address_space_init(&s->widget_as[i], s->widget_mr[i], name);
            sgi_pio_forward_init(&s->widget_forward[i], &s->widget_as[i],
                                 name);
            s->widget_as_initialized[i] = true;
        }
    }
}

/*
 * ---- The XIO port interface ----
 *
 * Nothing in this model addresses the Bedrock as a widget from the XIO
 * side; the host is the originator of widget-relative traffic, never
 * its destination here, so cpu_face() has nothing to answer with.
 * packet_face() is the shared inbound window (sgi_bedrock_io_inbound_rw()'s
 * own decode): what an XBridge's interrupt and register-modify packets,
 * addressed by XIO offset rather than by widget position, reach to land on
 * this node. The interface takes the widgets it decodes as per-widget
 * views ("widget-N"), which the machine chooses, so its own side of the
 * link needs nothing from the peer and implements no connect().
 */

static const char *ii_xio_port_describe(Object *port, unsigned int index)
{
    return "the Bedrock's I/O interface";
}

static MemoryRegion *ii_xio_port_cpu_face(Object *port, unsigned int index)
{
    return NULL;
}

static MemoryRegion *ii_xio_port_packet_face(Object *port,
                                             unsigned int index)
{
    return &SGI_BEDROCK_IO(port)->inbound;
}

static MemTxResult ii_xio_packet_rw(Object *port, unsigned int index,
                                     hwaddr address, void *buffer, size_t size,
                                     bool write, const SGIXioSource *source,
                                     SGIXioPacketAttrs packet_attrs)
{
    return sgi_bedrock_io_source_rw(SGI_BEDROCK_IO(port), source, address,
                                    buffer, size, write, packet_attrs);
}

static void ii_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);
    SGIXioPortClass *pc = SGI_XIO_PORT_CLASS(klass);

    dc->desc = "SGI Bedrock I/O interface";
    dc->vmsd = &vmstate_ii;
    dc->user_creatable = true;
    dc->realize = ii_realize;
    dc->unrealize = ii_unrealize;
    rc->phases.enter = ii_reset_enter;
    device_class_set_props(dc, ii_properties);
    pc->describe = ii_xio_port_describe;
    pc->cpu_face = ii_xio_port_cpu_face;
    pc->packet_face = ii_xio_port_packet_face;
    pc->packet_rw = ii_xio_packet_rw;
}

static const TypeInfo ii_info = {
    .name = TYPE_SGI_BEDROCK_IO, .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGIBedrockIOState), .instance_init = ii_init,
    .instance_finalize = ii_finalize, .class_init = ii_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { TYPE_SGI_XIO_PORT },
        { }
    },
};

static void ii_register_types(void)
{
    type_register_static(&ii_info);
}
type_init(ii_register_types)
