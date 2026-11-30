/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * R10000-family processor state
 *
 * The R10000, R12000 and R14000 add state to the shared MIPS core that no
 * other processor has: writable-bit masks a reset copies from the CPU
 * definition, the secondary and primary cache diagnostic arrays a CACHE
 * instruction reaches, and a handful of CP0 registers the family defines.
 * A CPUMIPSState carries a pointer to one of these, allocated only for an
 * R10000-family CPU (env->r10k) and NULL on every other processor, so the
 * multi-megabyte cache arrays cost nothing on a machine built from other
 * cores.
 *
 */

#ifndef MIPS_R10K_H
#define MIPS_R10K_H

#include "hw/mips/r10k-coherence.h"

/* External secondary-cache geometry used by R10000-family definitions. */
#define R10K_SCACHE_SIZE       (1024 * 1024)
#define R14K_SCACHE_SIZE       (2 * 1024 * 1024)
#define R10K_SCACHE_4M_SIZE    (4 * 1024 * 1024)
#define R10K_SCACHE_MAX_SIZE   (16 * 1024 * 1024)
#define R10K_SCACHE_LINE_SIZE  128
#define R10K_SCACHE_WAYS       2
#define R10K_SCACHE_SETS       (R10K_SCACHE_SIZE / R10K_SCACHE_LINE_SIZE / \
                                R10K_SCACHE_WAYS)
#define R10K_SCACHE_TAGS       (R10K_SCACHE_SETS * R10K_SCACHE_WAYS)
#define R10K_SCACHE_QUADWORDS  (R10K_SCACHE_SIZE / 16)
#define R10K_SCACHE_DWORDS     (R10K_SCACHE_SIZE / 8)
#define R14K_SCACHE_SETS       (R14K_SCACHE_SIZE / R10K_SCACHE_LINE_SIZE / \
                                R10K_SCACHE_WAYS)
#define R14K_SCACHE_TAGS       (R14K_SCACHE_SETS * R10K_SCACHE_WAYS)
#define R14K_SCACHE_QUADWORDS  (R14K_SCACHE_SIZE / 16)
#define R14K_SCACHE_DWORDS     (R14K_SCACHE_SIZE / 8)
#define R10K_SCACHE_4M_SETS    (R10K_SCACHE_4M_SIZE / \
                                R10K_SCACHE_LINE_SIZE / R10K_SCACHE_WAYS)
#define R10K_SCACHE_4M_TAGS    (R10K_SCACHE_4M_SETS * R10K_SCACHE_WAYS)
#define R10K_SCACHE_4M_QUADWORDS (R10K_SCACHE_4M_SIZE / 16)
#define R10K_SCACHE_4M_DWORDS  (R10K_SCACHE_4M_SIZE / 8)
#define R10K_SCACHE_MAX_SETS   (R10K_SCACHE_MAX_SIZE / \
                                R10K_SCACHE_LINE_SIZE / R10K_SCACHE_WAYS)
#define R10K_SCACHE_MAX_TAGS   (R10K_SCACHE_MAX_SETS * R10K_SCACHE_WAYS)
#define R10K_SCACHE_MAX_QUADWORDS (R10K_SCACHE_MAX_SIZE / 16)
#define R10K_SCACHE_MAX_DWORDS (R10K_SCACHE_MAX_SIZE / 8)
#define CP0St_R10K_DE          16
static inline bool r10k_scache_size_valid(uint32_t size)
{
    return size >= 512 * 1024 && size <= R10K_SCACHE_MAX_SIZE &&
           !(size & (size - 1));
}

/*
 * A part left at the R10000's 1 MiB default takes the capacity its Config
 * SS selects: codes 1 to 5 are 1 to 16 MiB. Code 0 (512 KiB) is not
 * modelled and the reserved 6 and 7 keep the default too. A part
 * configured with its own size keeps it.
 */
static inline uint32_t r10k_scache_capacity(uint32_t configured_size,
                                            uint32_t size_code)
{
    uint32_t size = configured_size;

    if (configured_size == R10K_SCACHE_SIZE && size_code >= 1 &&
        size_code <= 5) {
        size = (R10K_SCACHE_SIZE / 2) << size_code;
    }
    return r10k_scache_size_valid(size) ? size : 0;
}

#define R10K_SCACHE_TAGLO_MASK 0xffffcdff
#define R10K_SCACHE_TAGHI_MASK 0x8000000f

/*
 * The R10000's on-chip primary caches, both 32 Kbytes and two-way set
 * associative: the instruction cache in 64-byte blocks holding predecoded
 * 36-bit instructions, the data cache in 32-byte blocks. Their index
 * diagnostic operations use the virtual address — VA[13:6] or VA[13:5]
 * names the set, VA[13:2] a word, and VA[0] the way. The tag masks are the
 * defined TagLo/TagHi bits of each cache's tag format; the
 * least-recently-used bit at TagLo[3] belongs to the set rather than to a
 * way, like the secondary cache's most-recently-used bit, and is kept
 * aside the same way.
 */
#define R10K_PCACHE_SIZE       (32 * 1024)
#define R10K_PCACHE_WAYS       2
#define R10K_PCACHE_WORDS      (R10K_PCACHE_SIZE / 4)
#define R10K_ICACHE_LINE_SIZE  64
#define R10K_ICACHE_SETS       (R10K_PCACHE_SIZE / R10K_ICACHE_LINE_SIZE / \
                                R10K_PCACHE_WAYS)
#define R10K_ICACHE_TAGS       (R10K_ICACHE_SETS * R10K_PCACHE_WAYS)
#define R10K_DCACHE_LINE_SIZE  32
#define R10K_DCACHE_SETS       (R10K_PCACHE_SIZE / R10K_DCACHE_LINE_SIZE / \
                                R10K_PCACHE_WAYS)
#define R10K_DCACHE_TAGS       (R10K_DCACHE_SETS * R10K_PCACHE_WAYS)
#define R10K_PCACHE_TAGLO_LRU  (1 << 3)
#define R10K_ICACHE_TAGLO_MASK 0xffffff4d
#define R10K_ICACHE_TAGHI_MASK 0x0000000f
#define R10K_DCACHE_TAGLO_MASK 0xffffffcf
#define R10K_DCACHE_TAGHI_MASK 0xe000000f

/*
 * The branch prediction table the Diagnostic register operates on: 512
 * two-bit entries, indexed by VA[11:3] of a branch, initialized in lines of
 * eight entries named by the upper six index bits.
 */
#define R10K_BPT_ENTRIES  512
#define R12K_BPT_ENTRIES  2048
#define R10K_BPT_LINE     8

/*
 * How many pages filled from non-global TLB entries r10k_note_fill() lists
 * between ASID changes before it gives up and lets the change flush whole
 * mmu indexes instead.
 */
#define R10K_ASID_PAGES   256

/* The R12000 identity a board supplies; its mode word is reset_mode. */
enum {
    R12000_PRID,
    R12000_FPU_ID,
    R12000_PROFILE_FIELDS,
};

typedef enum R12000SecondaryPath {
    R12000_SECONDARY_REFILL,
    R12000_SECONDARY_WRITEBACK,
    R12000_SECONDARY_OTHER,
} R12000SecondaryPath;

typedef enum R12000SecondaryError {
    R12000_SECONDARY_GOOD,
    R12000_SECONDARY_CORRECTED,
    R12000_SECONDARY_UNCORRECTABLE,
} R12000SecondaryError;

typedef struct R12000SecondaryReport {
    R12000SecondaryPath path;
    R12000SecondaryError error;
    bool cache_op;
    uint32_t syndrome;
} R12000SecondaryReport;

/* Immutable configuration and the definition copy owned by this CPU. */
typedef struct R10KCPUProfile {
    /* r10000-prid, r14000-prid or r16000-prid: the PRId reset installs. */
    uint32_t prid;
    uint32_t values[R12000_PROFILE_FIELDS];
    bool set[R12000_PROFILE_FIELDS];
    uint32_t migration_profile[R12000_PROFILE_FIELDS];
    bool r12000a;
    /* Fresh-instance zero is policy, not a physical healthy/reset value. */
    uint16_t r12000a_syndrome;
    bool r12000a_captured;
    /* Incoming staging, validated before publishing the captured state. */
    uint8_t migration_r12000_variant;
    uint16_t migration_r12000_syndrome;
    uint8_t migration_r12000_captured;
    bool migration_r12000_profile_seen;
    /* Transient: cleared before load, set by the R16000 subsection. */
    bool migration_r16000_profile_seen;
    /*
     * reset-mode: the board's Config0 bits 24:0, whose SS and SB fields
     * also select the secondary cache. The R12000 and R16000 profile
     * subsections carry it to check the destination's agrees.
     */
    uint32_t reset_mode;
    bool reset_mode_set;
    uint32_t migration_reset_mode;
    /* x-r12000-dsd, x-r12000-sysclk-div: folded into reset_mode at realize. */
    uint32_t dsd, sysclk_div;
    bool dsd_set, sysclk_div_set;
    struct mips_def_t *cpu_model;
    bool valid;
} R10KCPUProfile;

/* The board's mode word for a cold reset: true and @word, or false if none. */
typedef bool (*R10KModeWordFn)(void *opaque, uint32_t *word);

typedef struct R10KState {
    /*
     * Writable-bit masks, copied from the CPU definition at reset. Not
     * migrated: a reset re-derives them from the model.
     */
    int32_t CP0_TagLo_rw_bitmask;
    int32_t CP0_ECC_rw_bitmask;
    /* The Config bits a write preserves; it only ever sets the kseg0 field. */
    int32_t CP0_Config0_preserve_bitmask;
    /* The PageMask bits a write can set; the rest read back as zero. */
    int32_t CP0_PageMask_rw_bitmask;
    /*
     * The FrameMask bits this processor implements. r4k_fill_tlb() masks
     * with this as well as helper_mtc0_framemask().
     */
    int32_t CP0_Framemask_rw_bitmask;
    /*
     * Writable EntryLo bits beyond those the physical address mask names.
     * The R10000 family's uncached attribute sits there.
     */
    uint64_t CP0_EntryLo_extra_rw_bitmask;
    /* The last address xkseg maps, derived from the CPU definition at reset. */
    target_ulong xkseg_limit;

    /*
     * The timer's own contribution to Cause.IP7: raised when Count reaches
     * Compare, cleared by a Compare write. Kept apart from Cause because on
     * the R10000 family the performance counters share IP[7], so the line
     * is the OR of this and the counters' overflow condition, and neither
     * source may clear what the other asserted.
     */
    uint32_t cp0_timer_ip7;

    /*
     * CP0 Register 22, the Diagnostic register. Architecturally 64 bits wide,
     * and not all of its fields lie in the low half: the instruction TLB miss
     * counter sits at bits 51:48. The model never moves that counter — there
     * is no instruction TLB behind it — but the register is stored at its
     * architectural width so a doubleword read is a read of the whole register
     * rather than a sign extension of half of it.
     */
    uint64_t CP0_Diagnostic;
    /*
     * The branch prediction table the Diagnostic register's operation fields
     * read and write. The model predicts no branches, so the entries hold
     * what the operations put there.
     */
    uint8_t bpt[R12K_BPT_ENTRIES];

    /*
     * A Watch exception the R10000 postponed because EXL or ERL was set when
     * the watched doubleword was referenced. The latch is architecturally
     * invisible; it drains into a Watch exception when both bits clear, and
     * a system reset or an MTC0 to WatchLo empties it.
     */
    uint32_t CP0_R10K_DelayedWatch;

    /* CP0 CacheErr is copied from the reporting cache on exception delivery. */
    int32_t CP0_CacheErr;

    /*
     * R10000 primary-cache diagnostic state. The tag arrays keep each tag's
     * defined TagLo bits except the set-wide least-recently-used bit, which
     * lives in its own per-set array; the data arrays keep a predecoded
     * 36-bit instruction or a 32-bit word per entry with the parity bits
     * software staged through the ECC register beside them.
     */
    uint32_t icache_taglo[R10K_ICACHE_TAGS];
    uint8_t icache_taghi[R10K_ICACHE_TAGS];
    uint8_t icache_lru[R10K_ICACHE_SETS];
    uint64_t icache_data[R10K_PCACHE_WORDS];
    uint8_t icache_parity[R10K_PCACHE_WORDS];
    uint32_t dcache_taglo[R10K_DCACHE_TAGS];
    uint32_t dcache_taghi[R10K_DCACHE_TAGS];
    uint8_t dcache_lru[R10K_DCACHE_SETS];
    uint32_t dcache_data[R10K_PCACHE_WORDS];
    uint8_t dcache_parity[R10K_PCACHE_WORDS];

    /*
     * What QEMU's own TLB holds that an ASID change or a cleared Status
     * segment enable would make wrong; r10k_helper.c explains the
     * bookkeeping. Not migrated: an incoming migration starts from an empty
     * QEMU TLB, and a stale record costs only flushes that find nothing.
     *
     * asid_pages lists the pages filled from a non-global TLB entry since
     * the last ASID change, each page address carrying in its low bits the
     * mmu indexes it was filled under; asid_idxmap is the union of those
     * indexes and stays exact after the list overflows. ux_idxmap,
     * sx_idxmap and kx_idxmap name the indexes holding a page that only
     * Status UX, SX or KX makes reachable. fill_asid_dependent carries the
     * TLB lookup's answer from r10k_map_address() to r10k_note_fill().
     */
    uint64_t asid_pages[R10K_ASID_PAGES];
    uint32_t asid_npages;
    bool asid_pages_overflow;
    bool fill_asid_dependent;
    uint32_t asid_idxmap;
    uint32_t ux_idxmap;
    uint32_t sx_idxmap;
    uint32_t kx_idxmap;

    /* Board links survive reset. */
    R10KBusSystemRequestFn bus_request;
    void *bus_request_opaque;
    uint16_t requester_id;
    R10KModeWordFn mode_word;
    void *mode_word_opaque;
    bool mode_word_default_big;
    bool mode_word_logged;

    /*
     * Secondary-cache storage, allocated at realize to the fitted capacity
     * in scache_size. That capacity is fixed for the CPU's life: every
     * index bound uses it, never a re-decoded Config0 SS field.
     */
    uint32_t scache_size;
    /*
     * The geometry that capacity and the line size give, worked out once
     * at realize: the CACHE instruction needs it for every line an
     * operating system writes back, and neither input ever changes.
     */
    uint32_t scache_line_size;
    uint32_t scache_sets;
    uint32_t scache_quad_sets;
    bool scache_geometry_valid;
    uint32_t *scache_taglo;
    uint8_t *scache_taghi;
    uint8_t *scache_mru;
    uint64_t *scache_data;
    uint16_t *scache_ecc;

    /*
     * Pages that hold at least one staged secondary-cache line, keyed by
     * physical page number, each mapped to its line count. Derived from the
     * tag array above, so it is neither migrated nor part of reset's
     * clearing: reset and an incoming migration rebuild it.
     * r10k_helper.c explains the view this index drives.
     */
    GHashTable *staged_pages;
    /* Enables cached accesses to guest-staged secondary-cache lines. */
    bool staging;
    /*
     * Copies of staged pages' staged lines, which instruction fetch runs
     * from (r10k_helper.c). code_pages maps a physical page number to its
     * slot plus one, code_slot_page holds each slot's page and
     * code_slots_used the slots in use. Derived from the arrays like
     * staged_pages: neither migrated nor cleared by reset's memset, and
     * emptied by a rebuild.
     */
    GHashTable *code_pages;
    uint64_t *code_slot_page;
    unsigned long *code_slots_used;
    uint32_t code_nslots;
    /*
     * The TB key (cs_base) this processor's blocks are made under: zero
     * unless a page holds a staged line, then unique to the processor.
     */
    uint64_t tb_key;
} R10KState;

/* The staged-line window spans more than the R10000 family's 40-bit space. */
#define R10K_STAGED_SPAN       (UINT64_C(1) << 48)

#if defined(CONFIG_TCG) && !defined(CONFIG_USER_ONLY)
void r10k_staged_window_init(MIPSCPU *cpu);
void r10k_staged_window_destroy(MIPSCPU *cpu);
#endif

void r10k_cpu_set_bus_handler(MIPSCPU *cpu,
                              R10KBusSystemRequestFn handler,
                              void *opaque);
void r10k_cpu_set_requester_id(MIPSCPU *cpu, uint16_t requester_id);
void r10k_cpu_set_mode_word_source(MIPSCPU *cpu, R10KModeWordFn source,
                                   void *opaque);
bool mips_r12000a_enabled(const MIPSCPU *cpu);
bool mips_r10k_has_syndrome(const MIPSCPU *cpu);
#ifndef CONFIG_USER_ONLY
/*
 * Consume a qualified detector report before its notification/completion.
 * No matching production detector is wired yet. This neither detects nor
 * corrects ECC and must not be connected to the R10000 ECC decoder.
 */
bool mips_r12000a_report_secondary_error(MIPSCPU *cpu,
                                        const R12000SecondaryReport *report,
                                        Error **errp);
#endif

#endif /* MIPS_R10K_H */
