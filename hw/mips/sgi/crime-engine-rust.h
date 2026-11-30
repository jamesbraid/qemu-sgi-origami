/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_CRIME_ENGINE_RUST_H
#define HW_MIPS_SGI_CRIME_ENGINE_RUST_H

#include "hw/mips/sgi/crime-engine.h"

/* DECLINED: Rust does not handle the command yet; it changed nothing. */
typedef enum CrimeOutcome {
    CRIME_OUTCOME_OK,
    CRIME_OUTCOME_STOP,         /* refused; *reason is a static string */
    CRIME_OUTCOME_DECLINED,
    CRIME_OUTCOME_STOP_DUMP,    /* as STOP, and the shell logs the words */
} CrimeOutcome;

/* A tiled output buffer's format; the Rust mirror is color::Output. */
typedef struct CrimeTriangleOutput {
    unsigned bank, bytes, format, shift;
    uint32_t mask;
} CrimeTriangleOutput;

/*
 * One pixel of a render plan, filled by the C planner and committed by
 * plan.rs; plan::Pixel mirrors it, with no padding.
 */
typedef struct CrimeRenderPixel {
    uint64_t source;
    uint64_t destination;
    uint64_t source_id;
    uint64_t destination_id;
    uint32_t mask;
    uint32_t color;
    unsigned x, y;
    uint64_t sz_address, sz_identity;
    uint32_t sz_value, sz_mask;
} CrimeRenderPixel;

/*
 * rust/hw/mips/sgi-crime/src/mte.rs and tiled.rs: every transfer command, so
 * the result is OK or STOP. render_tlb is the 192 tiled translation words.
 */
CrimeOutcome sgi_crime_mte_commit(CrimeTransferState *transfer,
                                  const uint64_t *render_tlb,
                                  bool *healthy_memory_reported,
                                  bool legacy_software, unsigned index,
                                  uint32_t value, const CrimeEngineHost *host,
                                  const char **reason);

/*
 * Run a render command (render.rs). p holds the prospective parameter
 * words; the caller publishes them after OK. DECLINED is never returned.
 */
CrimeOutcome sgi_crime_render_commit(const uint64_t *render_tlb,
                                     const uint64_t *linear_tlb,
                                     const uint64_t *texture_tlb,
                                     bool legacy_software,
                                     const uint64_t *p, unsigned index,
                                     unsigned words,
                                     const CrimeEngineHost *host,
                                     const char **reason);

/*
 * The float64 bits of the area an anti-aliased line covers of pixel (x, y);
 * false if p describes no such line or the area is out of range.
 */
bool sgi_crime_aa_line_area(const uint64_t *p, int x, int y, uint64_t *bits);

/*
 * Whole-plan checks and commits (plan.rs): a false check refuses the plan; a
 * Stop result names the failed access and nothing is published.
 */
bool sgi_crime_plan_validate(const CrimeRenderPixel *pixels, unsigned count,
                             unsigned bytes, bool check_overlap,
                             bool *overlap);
/* p holds the 128 prospective words, for the output format's blend. */
CrimeOutcome sgi_crime_plan_execute_planned(CrimeRenderPixel *pixels,
                                            unsigned count, unsigned bytes,
                                            const CrimeTriangleOutput *output,
                                            const uint64_t *p,
                                            unsigned operation, bool sz,
                                            const CrimeEngineHost *host,
                                            const char **reason);

#endif
