/* SPDX-License-Identifier: BSD-3-Clause */
/* Bedrock processor-interface register and interrupt state. */
#ifndef HW_MISC_SGI_BEDROCK_PI_H
#define HW_MISC_SGI_BEDROCK_PI_H

#include "hw/core/sysbus.h"
#include "hw/mips/sgi/pi-gfx.h"
#include "qemu/notify.h"
#include "qemu/seqlock.h"
#include "qemu/thread.h"
#include "qemu/timer.h"

#define TYPE_SGI_BEDROCK_PI "sgi-bedrock-pi"
OBJECT_DECLARE_SIMPLE_TYPE(SGIBedrockPIState, SGI_BEDROCK_PI)

/*
 * The last performance register ends at 0x50218. The span from 0x30108 to
 * 0x40200, and the gap after the A set, is not decoded (pi_accepts()).
 */
#define SGI_BEDROCK_PI_SIZE 0x50218
#define SGI_BEDROCK_PI_PERF_REGS 6
#define SGI_BEDROCK_PI_PROCESSORS 2
#define SGI_BEDROCK_PI_HW_IRQS 5
#define SGI_BEDROCK_PI_LEVEL_SOURCES 256
#define SGI_BEDROCK_PI_INTERRUPT_LEVELS 128

typedef struct SGIBedrockPITimerLine {
    struct SGIBedrockPIState *pi;
    uint8_t cpu;
} SGIBedrockPITimerLine;

bool sgi_bedrock_pi_select_pending_route(SGIBedrockPIState *s,
                                         uint32_t origin_count, Error **errp);

struct SGIBedrockPIState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq hardware_irq[SGI_BEDROCK_PI_PROCESSORS *
                           SGI_BEDROCK_PI_HW_IRQS];
    qemu_irq nmi[SGI_BEDROCK_PI_PROCESSORS];
    qemu_irq cpu_enable_out[SGI_BEDROCK_PI_PROCESSORS];

    uint8_t pending_route_selected;
    uint32_t pending_route_origins;
    uint32_t interface;
    /*
     * The vCPU index in each of this interface's two slots, -1 when the slot
     * is empty. The CPU number register answers with the reading processor's
     * own slot, so the interface has to be told which processor that is
     * rather than deriving it from the population.
    */
    int32_t slot_cpu_index[SGI_BEDROCK_PI_PROCESSORS];
    uint32_t processor_count;
    uint32_t processor_mask;
    uint8_t cpu_enable_initial;
    uint32_t request_region;
    uint64_t cpu_protect;
    uint64_t io_protect;
    uint64_t region_present;
    uint8_t cached_alias;
    /*
     * Told when the cached-alias size changes, by a write or a load: the
     * node's address decode (sn1-node.c) sizes the alias window from it.
    */
    NotifierList cached_alias_notifiers;
    uint8_t rq_timeout_max;
    uint32_t rq_timeout_scale;
    uint8_t cpu_enable[2];
    uint64_t pending[2];
    /*
     * The two pending registers as a reader sees them, composed from
     * pending[] and the lines folded into it whenever any of them changes
     * (sgi_bedrock_pi_recompute()). Derived state: not migrated.
     */
    uint64_t pending_word[2];
    uint8_t level_source[SGI_BEDROCK_PI_LEVEL_SOURCES];
    int64_t level_rearm_due[SGI_BEDROCK_PI_INTERRUPT_LEVELS];
    QEMUTimer *level_rearm_timer;
    uint64_t cc_pend[2];
    uint64_t cc_pend_mask;
    uint64_t mask[2][2];
    uint8_t remap;
    uint64_t error_pending;
    uint64_t error_mask[2];
    uint64_t error_stack[2];
    uint8_t error_stack_size;
    uint64_t error_status[2][2];
    uint64_t nack_count[2];
    uint32_t nack_compare;
    uint8_t spool_mask;
    /*
     * Performance control, counter 0 and counter 1 of slot A, then of slot
     * B. Plain storage: nothing counts (see the manual page).
     */
    uint64_t perf[SGI_BEDROCK_PI_PERF_REGS];
    uint8_t err_check_enable;
    uint64_t spurious_header[2];
    /* rt_base, rt_base_ns and rt_held change together under rt_seq. */
    QemuSeqLock rt_seq;
    uint64_t rt_base;
    int64_t rt_base_ns;
    /* Stopped by the local block: rt_base is then the count it holds. */
    bool rt_held;
    uint64_t rt_migrate_count;
    uint16_t rt_migrate_phase_ns;
    /* Nanoseconds per count, from the local block's maximum count. */
    uint32_t rt_tick_ns;
    uint64_t rt_compare[2];
    uint32_t profile_compare;
    uint8_t rt_pending[2];
    uint8_t profile_pending[2];
    uint8_t rt_enable[2];
    uint8_t profile_enable[2];
    QEMUTimer *rt_timer[2];
    QEMUTimer *profile_timer;
    SGIBedrockPITimerLine rt_line[2];
    bool rt_timer_match[2];
    /*
     * Graphics flow control, per slot, and the credit-mode bit. The
     * owning node counts stores into it and routes returns to it.
     */
    SGIPIGfx gfx;
    uint8_t gfx_credit_mode;
    /* Broadcast when a stopped graphics slot is released. */
    QemuCond gfx_cond;
    /* Each slot's interrupt counter reaching its compare. */
    QEMUTimer *gfx_int_timer[SGI_BEDROCK_PI_PROCESSORS];
    SGIBedrockPITimerLine gfx_int_line[SGI_BEDROCK_PI_PROCESSORS];
    bool lb_error;
    bool ni_error;
    bool xb_error;
    bool uart_irq;
    /*
     * The owning node, when this device is one of sgi-bedrock's children: a
     * plain pointer, as the I/O interface's is. Real-time compare writes and
     * real-time counter reads are reported to the presence join's partner
     * wait (sgi_bedrock_rt_compare_written(), sgi_bedrock_rt_counter_read());
     * see sgi-bedrock.h. NULL for a standalone device.
    */
    struct SGIBedrockState *bedrock;
};

/*
 * Stop or restart the real-time counter, as the local block's clock control
 * does. A stopped counter keeps its count, stores set that count only, and
 * the compares and the profile compare match nothing.
 */
void sgi_bedrock_pi_set_rt_clock(SGIBedrockPIState *s, bool running,
                                 uint32_t tick_ns);
void sgi_bedrock_pi_set_lb_error(SGIBedrockPIState *s, bool level);
void sgi_bedrock_pi_set_ni_error(SGIBedrockPIState *s, bool level);
void sgi_bedrock_pi_set_xb_error(SGIBedrockPIState *s, bool level);
void sgi_bedrock_pi_set_uart_irq(SGIBedrockPIState *s, bool level);
/*
 * Set one bit a Bedrock unit raises directly in a pending bank, which
 * software then clears through the pending-modify register: the memory unit's
 * correctable-error bit, bank 1 bit 61.
*/
void sgi_bedrock_pi_set_pending(SGIBedrockPIState *s, unsigned bank,
                                unsigned bit);
void sgi_bedrock_pi_set_level_source(SGIBedrockPIState *s, unsigned source,
                                     unsigned level, bool active);
/*
 * The memory unit found an uncorrectable error: raise the error-interrupt
 * pending register's memory-uncorrectable bit, bit 24, the one bit of that
 * register software cannot set through the writable view and clears by
 * writing it back to the pending register.
*/
void sgi_bedrock_pi_set_memory_uncorrectable(SGIBedrockPIState *s);
void sgi_bedrock_pi_recompute(SGIBedrockPIState *s);

/*
 * Graphics flow control on this interface. sgi_bedrock_pi_gfx_store(): a
 * processor in 'slot' made an uncached I/O store at physical address
 * 'addr'; charges a credit when the slot's page covers it and returns
 * whether it did. It may wait, with the big lock let go, while the slot
 * is stopped below its bias. sgi_bedrock_pi_gfx_return(): 'credits'
 * returned to 'slot'. Both are called with the big lock held.
 */
bool sgi_bedrock_pi_gfx_store(SGIBedrockPIState *s, unsigned slot,
                              hwaddr addr);
void sgi_bedrock_pi_gfx_return(SGIBedrockPIState *s, unsigned slot,
                               uint32_t credits);
/*
 * An I/O-issued write to the interrupt-pending-modify register from a
 * requester in @region. Applied like a processor write when I/O protect
 * permits the region; otherwise logged and dropped, returning false.
*/
bool sgi_bedrock_pi_io_modify(SGIBedrockPIState *s, uint64_t value,
                              unsigned region);

/* Call notifier whenever the cached-alias size register changes. */
void sgi_bedrock_pi_add_cached_alias_notifier(SGIBedrockPIState *s,
                                              Notifier *notifier);

#endif
