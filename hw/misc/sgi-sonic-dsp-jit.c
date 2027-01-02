/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Sonic boards' DSPs on the dsp56300 crate's JIT. Only this file sees the
 * crate's header, which clashes with the interpreter's DSP56300_REG_*.
 */

#include "qemu/osdep.h"
#include "sgi-sonic-dsp-jit.h"
/* The archive's names for what the interpreter also calls these. */
#define dsp56300_reset dsp56300_jit_reset
#define dsp56300_run dsp56300_jit_run
#define dsp56300_step dsp56300_jit_step
#include <dsp56300.h>

#define JIT_REGIONS_MAX 8

SonicDspJit *sonic_dsp_jit_create(void *owner, const SonicDspJitSpace *spaces)
{
    Dsp56300MemoryRegion r[3][JIT_REGIONS_MAX];
    Dsp56300CreateInfo info;

    for (unsigned sp = 0; sp < 3; sp++) {
        const SonicDspJitSpace *space = &spaces[sp];

        assert(space->nregions <= JIT_REGIONS_MAX);
        for (unsigned i = 0; i < space->nregions; i++) {
            const SonicDspJitRegion *from = &space->regions[i];
            Dsp56300MemoryRegion *to = &r[sp][i];

            to->start = from->start;
            to->end = from->end;
            if (from->words) {
                to->kind = DSP56300_REGION_BUFFER;
                to->data.buffer.base = from->words;
                to->data.buffer.offset = 0;
            } else {
                to->kind = DSP56300_REGION_CALLBACK;
                to->data.callback.opaque = owner;
                to->data.callback.read = space->read;
                to->data.callback.write = space->write;
            }
        }
    }
    info = (Dsp56300CreateInfo) {
        .memory_map = {
            .x_regions = r[0], .x_count = spaces[0].nregions,
            .y_regions = r[1], .y_count = spaces[1].nregions,
            .p_regions = r[2], .p_count = spaces[2].nregions,
        },
    };
    return (SonicDspJit *)dsp56300_create(&info);
}

void sonic_dsp_jit_destroy(SonicDspJit *j)
{
    if (j) {
        dsp56300_destroy((Dsp56300Jit *)j);
    }
}

void sonic_dsp_jit_reset(SonicDspJit *j, uint32_t boot_pc, uint32_t omr)
{
    Dsp56300State st;

    dsp56300_reset((Dsp56300Jit *)j);
    dsp56300_get_state((Dsp56300Jit *)j, &st);
    st.pc = boot_pc;
    st.registers[DSP56300_REG_OMR] = omr;
    dsp56300_set_state((Dsp56300Jit *)j, &st);
}

void sonic_dsp_jit_set_address_mask(SonicDspJit *j, uint32_t mask)
{
    dsp56300_set_address_bus((Dsp56300Jit *)j, mask);
}

void sonic_dsp_jit_set_irq_order(SonicDspJit *j, const uint8_t *vectors,
                                 unsigned n)
{
    dsp56300_set_interrupt_order((Dsp56300Jit *)j, vectors, n);
}

void sonic_dsp_jit_set_reset_hook(SonicDspJit *j, void (*fn)(void *),
                                  void *opaque)
{
    dsp56300_set_reset_hook((Dsp56300Jit *)j, fn, opaque);
}

void sonic_dsp_jit_take_irqs_taken(SonicDspJit *j, uint64_t taken[2])
{
    dsp56300_take_interrupts_taken((Dsp56300Jit *)j, taken);
}

void sonic_dsp_jit_run(SonicDspJit *j, uint64_t cycles)
{
    dsp56300_run((Dsp56300Jit *)j, MIN(cycles, INT32_MAX));
}

uint32_t sonic_dsp_jit_cycles(SonicDspJit *j)
{
    return dsp56300_cycle_count((Dsp56300Jit *)j);
}

uint32_t sonic_dsp_jit_block_cycles(SonicDspJit *j)
{
    return dsp56300_block_cycles((Dsp56300Jit *)j);
}

uint32_t sonic_dsp_jit_exit_reason(SonicDspJit *j)
{
    return dsp56300_exit_reason((Dsp56300Jit *)j);
}

void sonic_dsp_jit_set_idle_skip(SonicDspJit *j, bool on)
{
    dsp56300_set_idle_skip((Dsp56300Jit *)j, on);
}

void sonic_dsp_jit_set_keep_idle(SonicDspJit *j, bool on)
{
    dsp56300_set_keep_idle((Dsp56300Jit *)j, on);
}

void sonic_dsp_jit_set_halt(SonicDspJit *j, bool halt)
{
    dsp56300_set_halt_requested((Dsp56300Jit *)j, halt);
}

void sonic_dsp_jit_clear_idle(SonicDspJit *j)
{
    dsp56300_clear_idle((Dsp56300Jit *)j);
}

uint32_t sonic_dsp_jit_idle_mark(SonicDspJit *j)
{
    return dsp56300_idle_mark((Dsp56300Jit *)j);
}

bool sonic_dsp_jit_idle_armed(SonicDspJit *j)
{
    return dsp56300_idle_armed((Dsp56300Jit *)j);
}

bool sonic_dsp_jit_idle_reads_ram(SonicDspJit *j)
{
    return dsp56300_idle_reads_ram((Dsp56300Jit *)j);
}

void sonic_dsp_jit_set_idle_report(SonicDspJit *j, bool on)
{
    dsp56300_set_idle_report((Dsp56300Jit *)j, on);
}

uint32_t sonic_dsp_jit_idle_period(SonicDspJit *j)
{
    return dsp56300_idle_period((Dsp56300Jit *)j);
}

void sonic_dsp_jit_set_step_below(SonicDspJit *j, int32_t cycles)
{
    dsp56300_set_step_below((Dsp56300Jit *)j, cycles);
}

void sonic_dsp_jit_set_fit_budget(SonicDspJit *j, bool on)
{
    dsp56300_set_fit_budget((Dsp56300Jit *)j, on);
}

void sonic_dsp_jit_end_budget_by(SonicDspJit *j, int32_t cycles)
{
    dsp56300_end_budget_by((Dsp56300Jit *)j, cycles);
}

void sonic_dsp_jit_set_clock_pub(SonicDspJit *j, uint64_t *clock,
                                 uint64_t *base, uint32_t *base_cc)
{
    dsp56300_set_clock_pub((Dsp56300Jit *)j, clock, base, base_cc);
}

void sonic_dsp_jit_set_irq_gate(SonicDspJit *j, uint64_t *at, int32_t *ipl,
                                uint64_t *base, uint32_t *base_cc)
{
    dsp56300_set_irq_gate((Dsp56300Jit *)j, at, ipl, base, base_cc);
}

uint32_t sonic_dsp_jit_gate_owed(SonicDspJit *j)
{
    return dsp56300_gate_owed((Dsp56300Jit *)j);
}

void sonic_dsp_jit_take_owed(SonicDspJit *j)
{
    dsp56300_take_owed((Dsp56300Jit *)j);
}

uint64_t sonic_dsp_jit_steps(SonicDspJit *j)
{
    return dsp56300_steps((Dsp56300Jit *)j);
}

uint64_t sonic_dsp_jit_blocks(SonicDspJit *j)
{
    Dsp56300JitStats st;

    dsp56300_get_jit_stats((Dsp56300Jit *)j, &st);
    return st.block_entries;
}

/* Blocks translated, content-cache reuse not counted. */
uint64_t sonic_dsp_jit_compiles(SonicDspJit *j)
{
    Dsp56300JitStats st;

    dsp56300_get_jit_stats((Dsp56300Jit *)j, &st);
    return st.compiles;
}

void sonic_dsp_jit_set_budget_absolute(SonicDspJit *j, bool on)
{
    dsp56300_set_budget_absolute((Dsp56300Jit *)j, on);
}

void sonic_dsp_jit_set_refill(SonicDspJit *j, int32_t (*refill)(void *),
                              void *opaque)
{
    dsp56300_set_refill((Dsp56300Jit *)j, refill, opaque);
}

void sonic_dsp_jit_irq_raise(SonicDspJit *j, uint32_t vector, unsigned ipl,
                             bool level)
{
    dsp56300_raise_interrupt((Dsp56300Jit *)j, vector, ipl, level);
}

void sonic_dsp_jit_irq_lower(SonicDspJit *j, uint32_t vector)
{
    dsp56300_lower_interrupt((Dsp56300Jit *)j, vector);
}

bool sonic_dsp_jit_irq_pending(SonicDspJit *j, uint32_t vector)
{
    return dsp56300_interrupt_pending((Dsp56300Jit *)j, vector);
}

void sonic_dsp_jit_invalidate(SonicDspJit *j)
{
    dsp56300_invalidate_cache((Dsp56300Jit *)j);
}

void sonic_dsp_jit_p_write(SonicDspJit *j, uint32_t addr, uint32_t val)
{
    dsp56300_write_memory((Dsp56300Jit *)j, DSP56300_MEM_SPACE_P, addr, val);
}
