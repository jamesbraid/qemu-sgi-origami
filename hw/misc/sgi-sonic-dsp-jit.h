/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Sonic boards' JIT engine, sgi-sonic-dsp-jit.c. Opaque pointers only:
 * the crate's header and the interpreter's cannot share a translation unit.
 */
#ifndef HW_MISC_SGI_SONIC_DSP_JIT_H
#define HW_MISC_SGI_SONIC_DSP_JIT_H

typedef struct SonicDspJit SonicDspJit;

/*
 * While a core's run is live (a callback, the refill hook or a suspended
 * x-dsp-exact run), any call here but destroy, reset, run and invalidate
 * may be made on that core.
 */

/* Addresses @start to @end: words the JIT uses in place, or callbacks. */
typedef struct SonicDspJitRegion {
    uint32_t start, end;
    uint32_t *words;            /* the word at @start; NULL: callbacks */
} SonicDspJitRegion;

/* One address space: its regions in address order, and its callbacks. */
typedef struct SonicDspJitSpace {
    const SonicDspJitRegion *regions;
    unsigned nregions;
    uint32_t (*read)(void *owner, uint32_t addr);
    void (*write)(void *owner, uint32_t addr, uint32_t val);
} SonicDspJitSpace;

/* @spaces is X, Y and P; @owner is passed to the callbacks. */
SonicDspJit *sonic_dsp_jit_create(void *owner, const SonicDspJitSpace *spaces);
void sonic_dsp_jit_destroy(SonicDspJit *j);
/* @omr is the operating mode register, which the mode pins set. */
void sonic_dsp_jit_reset(SonicDspJit *j, uint32_t boot_pc, uint32_t omr);
/*
 * For a DSP56000-family part: its address bus, its interrupt order within a
 * level (as dsp56300_irq_set_order()), and what its RESET instruction calls.
 */
void sonic_dsp_jit_set_address_mask(SonicDspJit *j, uint32_t mask);
void sonic_dsp_jit_set_irq_order(SonicDspJit *j, const uint8_t *vectors,
                                 unsigned n);
void sonic_dsp_jit_set_reset_hook(SonicDspJit *j, void (*fn)(void *),
                                  void *opaque);
/* Interrupts taken since the last call, a bit per vector pair. */
void sonic_dsp_jit_take_irqs_taken(SonicDspJit *j, uint64_t taken[2]);
void sonic_dsp_jit_run(SonicDspJit *j, uint64_t cycles);
/* @refill is asked for more cycles when a run spends its budget. */
void sonic_dsp_jit_set_refill(SonicDspJit *j, int32_t (*refill)(void *),
                              void *opaque);
void sonic_dsp_jit_set_keep_idle(SonicDspJit *j, bool on);
void sonic_dsp_jit_clear_idle(SonicDspJit *j);
void sonic_dsp_jit_set_halt(SonicDspJit *j, bool halt);
bool sonic_dsp_jit_idle_armed(SonicDspJit *j);
uint32_t sonic_dsp_jit_idle_mark(SonicDspJit *j);
bool sonic_dsp_jit_idle_reads_ram(SonicDspJit *j);
void sonic_dsp_jit_set_idle_report(SonicDspJit *j, bool on);
uint32_t sonic_dsp_jit_idle_period(SonicDspJit *j);
void sonic_dsp_jit_set_step_below(SonicDspJit *j, int32_t cycles);
/* Dispatch a block only if its bound fits: a run ends at its deadline. */
void sonic_dsp_jit_set_fit_budget(SonicDspJit *j, bool on);
/* In a callback: end the run's stretch @cycles after the access, if sooner. */
void sonic_dsp_jit_end_budget_by(SonicDspJit *j, int32_t cycles);
/*
 * Store (*base + cycles - *base_cc) << 1 at @clock before each dispatch; a
 * callback may change *base and *base_cc. Not while the core runs.
 */
void sonic_dsp_jit_set_clock_pub(SonicDspJit *j, uint64_t *clock,
                                 uint64_t *base, uint32_t *base_cc);
/*
 * Past *at, run only through boundaries where a source of level *ipl (below
 * 0: none) cannot be taken; the clock is as for the clock above. Not while
 * the core runs.
 */
void sonic_dsp_jit_set_irq_gate(SonicDspJit *j, uint64_t *at, int32_t *ipl,
                                uint64_t *base, uint32_t *base_cc);
/* At the gate: the clocks of the instruction it stopped after unarbitrated. */
uint32_t sonic_dsp_jit_gate_owed(SonicDspJit *j);
void sonic_dsp_jit_take_owed(SonicDspJit *j);
uint64_t sonic_dsp_jit_steps(SonicDspJit *j);
/* Compiled blocks dispatched, the run loop's unit of work. */
uint64_t sonic_dsp_jit_blocks(SonicDspJit *j);
/* Blocks compiled, counted for the x-compiles property. */
uint64_t sonic_dsp_jit_compiles(SonicDspJit *j);
/* Time is counted from the cycle count: a new budget replaces the overrun. */
void sonic_dsp_jit_set_budget_absolute(SonicDspJit *j, bool on);
void sonic_dsp_jit_set_idle_skip(SonicDspJit *j, bool on);
/* The core's cycle count. */
uint32_t sonic_dsp_jit_cycles(SonicDspJit *j);
/* In a callback: the clocks its block spent before the access. */
uint32_t sonic_dsp_jit_block_cycles(SonicDspJit *j);
/* Why the last run returned, as the crate numbers it. */
typedef enum SonicDspJitExit {
    SONIC_DSP_JIT_BUDGET,       /* the budget is spent */
    SONIC_DSP_JIT_IDLE,         /* an idle poll was found */
    SONIC_DSP_JIT_WAIT,         /* in WAIT, nothing to wake it */
    SONIC_DSP_JIT_STOP,         /* in STOP */
    SONIC_DSP_JIT_HALT,         /* a halt was requested */
    SONIC_DSP_JIT_GATE,         /* at its gate, where IRQC could be taken */
} SonicDspJitExit;
uint32_t sonic_dsp_jit_exit_reason(SonicDspJit *j);
void sonic_dsp_jit_irq_raise(SonicDspJit *j, uint32_t vector, unsigned ipl,
                             bool level);
void sonic_dsp_jit_irq_lower(SonicDspJit *j, uint32_t vector);
bool sonic_dsp_jit_irq_pending(SonicDspJit *j, uint32_t vector);
void sonic_dsp_jit_invalidate(SonicDspJit *j);
void sonic_dsp_jit_p_write(SonicDspJit *j, uint32_t addr, uint32_t val);

#endif
