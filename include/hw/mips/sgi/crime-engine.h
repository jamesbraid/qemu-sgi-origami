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

#define CRIME_RENDER_STATUS 0x01004000
#define CRIME_EMPTY_RENDER_STATUS 0x1e000000U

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
} CrimeNote;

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
} CrimeEngineHost;

/*
 * Why an access failed: reason NULL on MEMTX_ERROR is a soft error; else a
 * static string, and the shell stops the VM, dump adding the words.
 */
typedef struct CrimeRefusal {
    const char *reason;
    bool dump;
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
    uint8_t render_mode_reported;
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
bool crime_engine_register(unsigned offset, unsigned *size);
bool crime_engine_line_coverage(const CrimeEngine *s, int x, int y,
                                uint64_t *bits);

#endif
