/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef HW_MISC_SGI_VICE_MSP_H
#define HW_MISC_SGI_VICE_MSP_H

#include "hw/core/clock.h"
#include "migration/vmstate.h"

typedef enum SGIViceMspIssue {
    VICE_MSP_SCALAR,
    VICE_MSP_BRANCH,
    VICE_MSP_VECTOR_SCALAR,
    VICE_MSP_VECTOR_COMPUTE,
    VICE_MSP_UNCLASSIFIED,
} SGIViceMspIssue;

/* The registers a word waits for while a load is still on its way. */
static inline uint32_t sgi_vice_msp_interlock_reads(uint32_t word)
{
    unsigned op = word >> 26;
    uint32_t reads;

    /* A vector arithmetic word reads no scalar register. */
    if (op == 0x12 && (word & (1u << 25))) {
        return 0;
    }
    reads = 1u << ((word >> 21) & 31);
    if (!(op >= 8 && op <= 15) && op != 0x32 && op != 0x3a) {
        reads |= 1u << ((word >> 16) & 31);
    }
    return reads;
}

static inline bool sgi_vice_msp_interlock_match(uint32_t word, unsigned dest)
{
    return sgi_vice_msp_interlock_reads(word) & (1u << dest);
}

typedef struct SGIViceMspOps {
    bool (*fetch)(void *opaque, uint16_t pc, uint32_t words[2]);
    bool (*local)(void *opaque, uint32_t address, uint32_t *value,
                  unsigned size, bool write);
    /* Optional: a whole transfer's bytes, or NULL if local must move it. */
    uint8_t *(*span)(void *opaque, uint32_t address, unsigned length,
                     bool write);
    bool (*common)(void *opaque, unsigned slot, uint32_t *value, bool write);
    uint32_t (*grants)(void *opaque);
    bool (*admitted)(void *opaque);
    void (*held)(void *opaque, const char *reason, uint32_t pc);
    void (*exception)(void *opaque);
} SGIViceMspOps;

typedef struct SGIViceMspStage {
    uint32_t word;
    uint32_t a;
    uint32_t b;
    uint32_t result;
    uint32_t address;
    uint32_t sources;
    uint16_t pc;
    uint16_t target;
    uint16_t common_slot;
    uint8_t kind;
    uint8_t dest;
    uint8_t size;
    uint8_t faults;
    bool valid;
    bool delay;
    bool writes;
    bool loadlike;
    bool result_ready;
    bool ex_done;
    bool ls_done;
    bool wb_done;
    bool after_load;
} SGIViceMspStage;

typedef struct SGIViceMsp {
    const SGIViceMspOps *ops;
    void *opaque;
    Clock *clock;
    uint32_t gpr[32];
    uint8_t vreg[32][16]; /* byte 0 is the most significant of element 0 */
    int64_t acc[8];        /* 48 bits a lane */
    int32_t bacc[16];      /* 18 bits, one for each byte of a lane */
    uint16_t vcc;
    uint16_t vco;
    uint8_t vce;
    uint16_t approximated; /* choices already logged for this start */
    uint32_t words[2];
    uint16_t pcs[2];
    bool fetch_fault[2];
    uint8_t count;
    uint16_t fetch_pc;
    uint16_t decode_pc;
    uint32_t bad_address;
    uint32_t watch;
    uint16_t epc;
    uint32_t cause;
    uint8_t flags;
    bool reset_held;
    int64_t reset_start;
    bool fresh_pc;
    bool running;
    bool draining;
    bool fault_drain;
    bool model_blocked;
    bool speculative;      /* older instructions are in flight */
    bool pending;
    int64_t next_ns;
    uint32_t next_fraction;
    uint64_t cycles;
    /* What sgi_vice_msp_job reports; not migrated. */
    bool job_open;
    uint64_t job_cycles;
    int64_t job_host_ns;
    int64_t job_guest_ns;
    int64_t job_pass_ns;
    int64_t pass_start_ns; /* 0 outside a timer pass */
    uint32_t late_passes;
    SGIViceMspStage ex;
    SGIViceMspStage ls;
    SGIViceMspStage wb;
    bool branch_taken;
    uint16_t branch_target;
    uint16_t branch_sequential;
    bool delay_pending;
    uint16_t delay_pc;
    uint8_t issue_group;
    uint8_t shadow_reg;
    uint8_t shadow[16];
    /* Loaded registers, by the issue cycle: the last and two before it. */
    uint32_t loads[3];
    uint8_t penalty;
    uint8_t reserved_banks;
    int64_t reservation_start_ns;
    uint32_t reservation_start_fraction;
    int64_t reservation_end_ns;
    uint32_t reservation_end_fraction;
} SGIViceMsp;

void sgi_vice_msp_init(SGIViceMsp *m, const SGIViceMspOps *ops,
                       void *opaque, Clock *clock);
void sgi_vice_msp_reset(SGIViceMsp *m);
void sgi_vice_msp_tick(SGIViceMsp *m);
bool sgi_vice_msp_host_read(SGIViceMsp *m, unsigned slot, uint32_t *value);
bool sgi_vice_msp_host_write(SGIViceMsp *m, unsigned slot, uint32_t value,
                             uint32_t mask);
bool sgi_vice_msp_reserved(SGIViceMsp *m, unsigned bank,
                           int64_t ns, uint32_t fraction);
/* Put the engine's deadlines later without changing their order. */
void sgi_vice_msp_slip(SGIViceMsp *m, int64_t delta);
bool sgi_vice_msp_rebase(SGIViceMsp *m, int64_t delta);
extern const VMStateDescription vmstate_sgi_vice_msp;

#endif
