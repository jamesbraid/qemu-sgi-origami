/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * CRIME rendering and memory transfer engine, apart from the memory
 * controller. The shell lends it RAM through CrimeEngineHost.
 */
#ifndef HW_MIPS_SGI_CRIME_ENGINE_H
#define HW_MIPS_SGI_CRIME_ENGINE_H

#include "exec/hwaddr.h"
#include "exec/memattrs.h"
#include "hw/mips/sgi/regs/mte.h"
#include "hw/mips/sgi/regs/re.h"

/* CRIME offset of the render engine; the generated offsets count from it. */
#define CRIME_RE_BASE 0x1000000
#define CRIME_RE_ABS(reg) (CRIME_RE_BASE + A_##reg)
/* Index of a render register in the engine's 32-bit parameter words. */
#define CRIME_RE_PARAM(reg) ((A_##reg - A_CRIME_RE_BUFMODE_SRC) / 4)

#define CRIME_RENDER_STATUS CRIME_RE_ABS(CRIME_RE_STATUS)
#define CRIME_EMPTY_RENDER_STATUS \
    (R_CRIME_RE_STATUS_IDLE_MASK | R_CRIME_RE_STATUS_SETUP_IDLE_MASK | \
     R_CRIME_RE_STATUS_PIXPIPE_IDLE_MASK | R_CRIME_RE_STATUS_MTE_IDLE_MASK)

typedef struct CrimeTransferState {
    uint64_t tlb[32];
    uint32_t parameter[10];
    uint64_t ecc_enable;
    uint64_t clip[4];
} CrimeTransferState;

typedef struct CrimeRenderState {
    uint64_t tlb[192];
    uint64_t parameter[128];
    uint64_t texture[28];
    uint64_t ifb_data[64];
    uint64_t ifb_address[64];
    uint8_t ifb_head;
} CrimeRenderState;

/* Notices the engine raises and the shell words; offsets are CRIME-relative. */
typedef enum CrimeNote {
    CRIME_NOTE_HEALTHY_MEMORY,
    CRIME_NOTE_LINEAR_CLEAR_SUPPRESSED, /* pages, validity clear, outside */
    CRIME_NOTE_GL_TRANSFER_RESERVED,    /* primitive, ignored bits */
    CRIME_NOTE_MODE_RESERVED,           /* role (1 destination), raw, bits */
    CRIME_NOTE_FRAGMENTS_SUPPRESSED,    /* kind (0 point .. 3 rect), count */
    CRIME_NOTE_RENDERER_WRITE_UNSUPPORTED, /* offset, size, value */
    CRIME_NOTE_RENDERER_READ_UNSUPPORTED,  /* offset, size */
    CRIME_NOTE_RENDERER_WRITE_REJECTED,    /* offset, size, value */
    CRIME_NOTE_IFB_DIAGNOSTIC_READ,        /* offset, size */
    CRIME_NOTE_IFB_CONTROL_WRITE,          /* offset, size, value */
    CRIME_NOTE_ZERO_WRITE_NOOP,            /* offset */
    CRIME_NOTE_STATUS_BANK_WRITE,          /* offset, size, value */
    CRIME_NOTE_TRIANGLE_UNSTIPPLED,        /* draw word */
    CRIME_NOTE_CLIP_PLANE_UNMAPPED,
    CRIME_NOTE_AA_LINE_WIDTH,
} CrimeNote;

/* Why queued drawing must finish; CPU_TAKEOVER has no caller yet. */
typedef enum CrimeDrainReason {
    CRIME_DRAIN_REGISTER_READ,
    CRIME_DRAIN_TLB_WRITE,
    CRIME_DRAIN_BANK_WRITE,
    CRIME_DRAIN_CPU_TAKEOVER,
    CRIME_DRAIN_RESET,
    CRIME_DRAIN_MIGRATION,
    CRIME_DRAIN_DEADLINE,
    CRIME_DRAIN_SCAN_OUT,
    CRIME_DRAIN_REASONS,
} CrimeDrainReason;

/* RAM as the board decodes it. All four calls take bus addresses. */
typedef struct CrimeEngineHost {
    void *opaque;
    /*
     * Side effect free; true only if the range is wholly the board's writable
     * RAM, with *identity its RAM-relative offset, equal across aliases.
     */
    bool (*resolve)(void *opaque, uint64_t bus, unsigned length,
                    uint64_t *identity);
    bool (*read)(void *opaque, uint64_t bus, void *data, unsigned length);
    bool (*write)(void *opaque, uint64_t bus, const void *data,
                  unsigned length);
    void (*note)(void *opaque, CrimeNote note, uint64_t a, uint64_t b,
                 uint64_t c);
    /*
     * Optional: read and write for a run within one board RAM section, else
     * false with nothing done. A write run marks RAM dirty once.
     */
    bool (*read_run)(void *opaque, uint64_t bus, void *data, unsigned length);
    bool (*write_run)(void *opaque, uint64_t bus, const void *data,
                      unsigned length);
    /*
     * Optional, with mark: RAM identity 0 and *size bytes of it, or NULL
     * if not served.
     */
    uint8_t *(*ram_base)(void *opaque, uint64_t *size);
    /* After a write in place: mark [ram, ram + length) as a store would. */
    void (*mark)(void *opaque, uint64_t ram, uint64_t length);
} CrimeEngineHost;

/*
 * Why an access failed: reason NULL on MEMTX_ERROR is a soft error; else a
 * static string, and the shell stops the VM.  skipped goes with MEMTX_OK: a
 * command not drawn, which the shell logs with its parameter words.
 */
typedef struct CrimeRefusal {
    const char *reason;
    bool skipped;
    uint64_t offset;
    uint64_t value;
    unsigned size;
    uint64_t params[128];
} CrimeRefusal;

typedef struct CrimeEngine {
    CrimeRenderState render;
    CrimeTransferState transfer;
    /* Not migrated; cleared by reset and after a load. */
    bool healthy_memory_reported;
    bool clip_unmapped_reported;
    /* States already logged as not drawn. */
    uint64_t skip_seen[64];
    unsigned skip_count;
    uint8_t render_mode_reported;
    /* Values the shell has already logged. */
    uint64_t note_seen[64];
    unsigned note_count;
    /* Profile, fixed before realize. */
    bool legacy_software;
    bool functional;
    /* Valid only inside an entry point. */
    const CrimeEngineHost *host;
    CrimeRefusal *refusal;
} CrimeEngine;

MemTxResult crime_engine_read(CrimeEngine *s, const CrimeEngineHost *host,
                              hwaddr offset, uint64_t *value, unsigned size,
                              CrimeRefusal *refusal);
MemTxResult crime_engine_write(CrimeEngine *s, const CrimeEngineHost *host,
                               hwaddr offset, uint64_t value, unsigned size,
                               CrimeRefusal *refusal);
void crime_engine_reset(CrimeEngine *s);

/*
 * True if drawing is queued: a lock-free hint, so a queue must keep it
 * correct without a lock. Always false while every START completes at once.
 */
static inline bool crime_engine_pending(const CrimeEngine *s)
{
    return false;
}

/* Finish all queued drawing, so RAM and status are as the guest would see. */
void crime_engine_drain(CrimeEngine *s, const CrimeEngineHost *host,
                        CrimeDrainReason reason);

/* True if the access touches a TLB bank (frame, texture, clip, linear). */
bool crime_engine_tlb_access(hwaddr offset, unsigned size);
bool crime_engine_register(unsigned offset, unsigned *size);
/*
 * Rust (fork_join.rs): false if a render worker variable in the environment
 * is out of range; *name, *low and *high then say which and what it may be.
 */
bool sgi_crime_wide_check(const char **name, uint64_t *low, uint64_t *high);
#endif
