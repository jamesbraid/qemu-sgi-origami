/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Original MSP scalar executor. Source: VICE Design Specification,
 * document 099-0123-003. Vector encodings and operations: crime repository
 * 59c88a6f, devices/vice/microcode.md; function codes: sgi-retools 1263facb.
 */
#include "qemu/osdep.h"
#include "hw/misc/sgi-vice-msp.h"
#include "qemu/timer.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/log.h"
#include "trace.h"

#define PC_MASK 0xfffc

enum {
    MSP_ALU,
    MSP_LOAD,
    MSP_STORE,
    MSP_BRANCH,
    MSP_COMMON_READ,
    MSP_COMMON_WRITE,
    MSP_BREAK,
    MSP_RI,
    MSP_VECTOR_MOVE,
    MSP_VECTOR_LOAD,
    MSP_VECTOR_STORE,
    MSP_VECTOR_COMPUTE,
    MSP_VECTOR_READ,
    MSP_VECTOR_CONTROL,
    MSP_KINDS,
};

/* What the last issued instruction can still pair with. */
enum { VICE_VSAW = 29 };
enum { GROUP_CLOSED, GROUP_LOAD, GROUP_OTHER, GROUP_COMPUTE };

/* Inferred names by function code; a gap is an unplaced code. */
static const char *const vector_compute[64] = {
    "VMULF", "VMULU", "VRNDP", "VMULQ", "VMUDL", "VMUDM", "VMUDN", "VMUDH",
    "VMACF", "VMACU", "VRNDN", "VMACQ", "VMADL", "VMADM", "VMADN", "VMADH",
    "VADD", "VSUB", "VSUT", "VABS", "VADDC", "VSUBC", "VADDB", "VSUBB",
    "VACCB", "VSUCB", "VSAD", "VSAC", "VSUM", "VSAW", "VACC", "VSUC",
    "VLT", "VEQ", "VNE", "VGE", "VCL", "VCR", "VMRG", "VCH",
    "VAND", "VNAND", "VOR", "VNOR", "VXOR", "VXNOR",
    [50] = "VMULB", "VMULBN", "VMACB", "VMSUCB",
};

/* By type code. */
enum {
    VT_QUAD = 4,
    VT_REST = 5,
    VT_PACKED = 6,
    VT_PACKED_UNSIGNED = 7,
    VT_PACKED_SIGNED = 8,
    VT_ZERO = 9,
    VT_HALF = 10,
    VT_FOURTH = 11,
    VT_ALTERNATE = 12,
    VT_TRANSPOSE = 13,
    VT_WRAP = 14,
    VT_STORE_15 = 15,
};

static const struct {
    const char *load, *store;
    uint8_t size;
    bool loads, stores;
} vector_transfer[] = {
    { "LBV", "SBV", 1, true, true }, { "LSV", "SSV", 2, true, true },
    { "LLV", "SLV", 4, true, true }, { "LDV", "SDV", 8, true, true },
    { "LQV", "SQV", 16, true, true }, { "LRV", "SRV", 16, true, true },
    { "LPV", "SPV", 8, true, true }, { "LUV", "SUV", 8, true, true },
    { "LXV", "SXV", 8, true, true }, { "LZV", "SZV", 8, true, true },
    { "LHV", "SHV", 16, true, true }, { "LFV", "SFV", 16, true, true },
    { "LAV", "SAV", 16, true, true }, { "LTV", "STV", 16, true, true },
    { "LTWV", "SWV", 16, false, true },
    { "type 15", "type 15", 16, false, true },
};

/* What the pages leave open and the model picks; each is logged once. */
enum {
    APPROX_ROUNDING = BIT(0),
    APPROX_SELECTOR = BIT(1),
    APPROX_CLIP = BIT(2),
    APPROX_BYTE = BIT(3),
    APPROX_ACC = BIT(4),
    APPROX_LOW_CLAMP = BIT(5),
    APPROX_ABS = BIT(6),
    APPROX_DOUBLE = BIT(7),
    APPROX_RESERVED = BIT(8),
    APPROX_LINE = BIT(9),
    APPROX_BANK = BIT(10),
};

static void approximate(SGIViceMsp *m, unsigned what, const char *text)
{
    if (!(m->approximated & what)) {
        m->approximated |= what;
        qemu_log_mask(LOG_UNIMP, "sgi-vice: approximated %s\n", text);
    }
}

typedef struct MspEvent {
    uint8_t bits;
    uint16_t pc;
    uint32_t address;
    bool delay;
} MspEvent;

/* How a traced job ended. */
enum { JOB_EXCEPTION, JOB_HALT, JOB_RESET, JOB_HELD };

static void job_end(SGIViceMsp *m, int end)
{
    int64_t now, in_pass;

    if (!m->job_open) {
        return;
    }
    m->job_open = false;
    now = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
    in_pass = m->job_pass_ns;
    if (m->pass_start_ns) {
        in_pass += now - MAX(m->pass_start_ns, m->job_host_ns);
    }
    trace_sgi_vice_msp_job(m->cycles - m->job_cycles,
        (now - m->job_host_ns) / 1000, in_pass / 1000,
        (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - m->job_guest_ns) / 1000,
        m->late_passes, end, m->flags);
}

static bool held(SGIViceMsp *m, const char *reason, uint16_t pc)
{
    /* An older instruction's exception comes before the model's refusal. */
    if (m->speculative) {
        return false;
    }
    if (m->wb.valid && m->wb.faults) {
        m->ls.valid = m->ex.valid = false;
        return false;
    }
    if (m->ls.valid && m->ls.faults) {
        m->ex.valid = false;
        return false;
    }
    m->model_blocked = true;
    job_end(m, JOB_HELD);
    m->ops->held(m->opaque, reason, pc);
    return false;
}

/* A host write the chip would not act on: log it and leave the MSP be. */
static bool ignored(const char *reason)
{
    qemu_log_mask(LOG_GUEST_ERROR, "sgi-vice: ignored %s\n", reason);
    return true;
}

static void next_tick(SGIViceMsp *m, bool first)
{
    uint64_t period = clock_get(m->clock);
    uint64_t fraction;

    if (!m->running || m->model_blocked) {
        m->pending = false;
        return;
    }
    if (first) {
        m->next_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        m->next_fraction = 0;
    }
    fraction = (uint64_t)m->next_fraction + (uint32_t)period;
    m->next_ns += (period >> 32) + (fraction >> 32);
    m->next_fraction = fraction;
    m->pending = true;
}

void sgi_vice_msp_init(SGIViceMsp *m, const SGIViceMspOps *ops,
                       void *opaque, Clock *clock)
{
    m->ops = ops;
    m->opaque = opaque;
    m->clock = clock;
    sgi_vice_msp_reset(m);
}

void sgi_vice_msp_reset(SGIViceMsp *m)
{
    const SGIViceMspOps *ops = m->ops;
    void *opaque = m->opaque;
    Clock *clock = m->clock;

    job_end(m, JOB_RESET);
    memset(m, 0, sizeof(*m));
    m->ops = ops;
    m->opaque = opaque;
    m->clock = clock;
    m->reset_held = true;
    m->reset_start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static bool empty(SGIViceMsp *m)
{
    return !m->ex.valid && !m->ls.valid && !m->wb.valid;
}

static void stop(SGIViceMsp *m)
{
    bool exception = m->fault_drain;

    m->running = false;
    m->draining = false;
    m->fault_drain = false;
    m->pending = false;
    m->fresh_pc = false;
    job_end(m, exception ? JOB_EXCEPTION : JOB_HALT);
    if (exception) {
        m->ops->exception(m->opaque);
    }
}

bool sgi_vice_msp_host_read(SGIViceMsp *m, unsigned slot, uint32_t *value)
{
    switch (slot) {
    case 0x40:
        *value = m->reset_held ? 0 : 2 | m->running;
        break;
    case 0x48:
        *value = m->flags;
        break;
    case 0x50:
        *value = m->decode_pc;
        break;
    case 0x58:
        *value = m->bad_address;
        break;
    case 0x60:
        *value = m->watch;
        break;
    case 0x68:
        *value = m->epc;
        break;
    case 0x70:
        *value = m->cause;
        break;
    default:
        return false;
    }
    return true;
}

bool sgi_vice_msp_host_write(SGIViceMsp *m, unsigned slot, uint32_t value,
                             uint32_t mask)
{
    int64_t elapsed;

    switch (slot) {
    case 0x40:
        if (!(mask & 3)) {
            return true;
        }
        /* Read-running is state, not an unwritten GO command. */
        value = ((m->reset_held ? 0 : 2 | m->running) & ~mask) |
                (value & mask);
        if (!(value & 2)) {
            if (!m->reset_held) {
                sgi_vice_msp_reset(m);
            }
            return true;
        }
        if (m->reset_held) {
            elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - m->reset_start;
            if (!m->ops->admitted(m->opaque) || elapsed < 0 ||
                ((unsigned __int128)elapsed << 32) <
                (unsigned __int128)16 * clock_get(m->clock)) {
                return ignored("MSP short or unstable reset release");
            }
            m->reset_held = false;
            m->model_blocked = false;
        }
        if (mask & value & 1) {
            if (!m->ops->admitted(m->opaque) || m->running || m->draining) {
                return ignored("MSP start while busy or in reset");
            }
            m->approximated = 0;
            if (!m->fresh_pc) {
                /* The PC of a halted MSP is indeterminate; it still runs. */
                ignored("missing MSP PC write before start");
            }
            m->running = true;
            m->fresh_pc = false;
            m->draining = false;
            m->fault_drain = false;
            m->model_blocked = false;
            m->count = 0;
            m->delay_pending = false;
            m->penalty = 0;
            m->issue_group = GROUP_CLOSED;
            memset(m->loads, 0, sizeof(m->loads));
            m->job_open = true;
            m->job_cycles = m->cycles;
            m->job_pass_ns = 0;
            m->job_host_ns = qemu_clock_get_ns(QEMU_CLOCK_REALTIME);
            m->job_guest_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            m->late_passes = 0;
            next_tick(m, true);
        } else if ((mask & 1) && m->running && !m->model_blocked) {
            /* A held MSP runs until a reset, at whichever stage it held. */
            m->draining = true;
            m->fresh_pc = false;
            if (empty(m)) {
                stop(m);
            }
        }
        return true;
    case 0x48:
        mask &= 0xff;
        m->flags = (m->flags & ~mask) | (value & mask);
        return true;
    case 0x50:
        mask &= PC_MASK;
        if (!mask) {
            return true;
        }
        if (m->running || m->draining) {
            return ignored("MSP PC write while running");
        }
        /* Fetch is writable; decode remains the independent read view. */
        m->fetch_pc = (m->fetch_pc & ~mask) | (value & mask);
        m->fresh_pc = true;
        return true;
    case 0x60:
        mask &= ~7U;
        m->watch = (m->watch & ~mask) | (value & mask);
        return true;
    default:
        g_assert_not_reached();     /* the device refuses the other slots */
    }
}

static bool fetchable(uint16_t pc)
{
    return pc >= 0x2000 && pc <= 0x2ffc;
}

static bool fetch(SGIViceMsp *m)
{
    uint16_t pc;
    uint32_t words[2];

    if (m->count == 2 || (m->count && m->fetch_fault[0]) ||
        (m->count && m->delay_pending)) {
        return true;
    }
    pc = m->count ? m->pcs[0] : m->fetch_pc;
    if (!fetchable(pc)) {
        m->pcs[0] = pc;
        m->words[0] = 0;
        m->fetch_fault[0] = true;
        m->count = 1;
        return true;
    }
    if (pc == 0x2ffc) {
        return held(m, "MSP last-word fetch pair", pc);
    }
    if (!m->ops->fetch(m->opaque, pc, words)) {
        return held(m, "MSP instruction store unavailable", pc);
    }
    if (!m->count) {
        m->words[0] = words[0];
        m->pcs[0] = pc;
        m->fetch_fault[0] = false;
    }
    m->words[1] = words[1];
    m->pcs[1] = (pc + 4) & PC_MASK;
    m->fetch_fault[1] = false;
    m->count = 2;
    m->fetch_pc = (pc + 8) & PC_MASK;
    return true;
}

static bool unmodelled(SGIViceMsp *m, const char *what, const char *name,
                       uint16_t pc)
{
    g_autofree char *reason = g_strdup_printf("MSP %s %s", what, name);

    return held(m, reason, pc);
}

/* The register and element forms whose lane placement is known. */
static bool vector_shape(unsigned type, unsigned vt, unsigned element,
                         unsigned size)
{
    switch (type) {
    case VT_REST:
        return !element;
    case VT_TRANSPOSE:
        return !(element & 1);
    case VT_WRAP:
    case VT_STORE_15:
        return true;
    case VT_PACKED:
    case VT_PACKED_UNSIGNED:
    case VT_PACKED_SIGNED:
    case VT_ZERO:
    case VT_HALF:
        return !element;
    case VT_FOURTH:
    case VT_ALTERNATE:
        return !(element & 7);
    default:
        return element + size <= 16;
    }
}

static SGIViceMspIssue classify(uint32_t w)
{
    unsigned op = w >> 26, rs = (w >> 21) & 31, fn = w & 63;

    if (op == 0x12) {
        if (rs >= 16) {
            return VICE_MSP_VECTOR_COMPUTE;
        }
        if (rs == 0 || rs == 2 || rs == 4 || rs == 6) {
            return VICE_MSP_VECTOR_SCALAR;
        }
        return VICE_MSP_UNCLASSIFIED;
    }
    if (op == 0x32 || op == 0x3a) {
        return VICE_MSP_VECTOR_SCALAR;
    }
    if ((op >= 1 && op <= 7) || (!op && (fn == 8 || fn == 9))) {
        return VICE_MSP_BRANCH;
    }
    return VICE_MSP_SCALAR;
}

static bool decode(SGIViceMsp *m, SGIViceMspStage *s, uint32_t w)
{
    unsigned op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
    unsigned rd = (w >> 11) & 31, sa = (w >> 6) & 31, fn = w & 63;

    s->word = w;
    s->kind = MSP_ALU;
    s->dest = rt;
    s->writes = true;
    if (!op) {
        s->dest = rd;
        switch (fn) {
        case 0:
        case 2:
        case 3:
            if (rs) {
                goto noncanonical;
            }
            s->sources = BIT(rt);
            return true;
        case 4:
        case 6:
        case 7:
            if (sa) {
                goto noncanonical;
            }
            s->sources = BIT(rs) | BIT(rt);
            return true;
        case 8:
        case 9:
            if (rt || sa || (fn == 8 && rd)) {
                goto noncanonical;
            }
            if (fn == 9 && rs == rd) {
                return held(m, "MSP JALR source/link alias", s->pc);
            }
            s->kind = MSP_BRANCH;
            s->writes = fn == 9;
            s->sources = BIT(rs);
            return true;
        case 13:
            s->kind = MSP_BREAK;
            s->writes = false;
            return true;
        case 32:
        case 33:
        case 34:
        case 35:
        case 36:
        case 37:
        case 38:
        case 39:
        case 42:
        case 43:
            if (sa) {
                goto noncanonical;
            }
            s->sources = BIT(rs) | BIT(rt);
            return true;
        default:
            s->kind = MSP_RI;
            s->writes = false;
            return true;
        }
    }
    switch (op) {
    case 1:
        if (rt != 0 && rt != 1 && rt != 16 && rt != 17) {
            goto noncanonical;
        }
        if (rt >= 16 && rs == 31) {
            return held(m, "MSP branch source/link alias", s->pc);
        }
        s->writes = rt >= 16;
        s->dest = 31;
        s->sources = BIT(rs);
        s->kind = MSP_BRANCH;
        return true;
    case 2:
    case 3:
        s->writes = op == 3;
        s->dest = 31;
        s->kind = MSP_BRANCH;
        return true;
    case 4:
    case 5:
    case 6:
    case 7:
        if (op >= 6 && rt) {
            goto noncanonical;
        }
        s->writes = false;
        s->sources = BIT(rs) | (op <= 5 ? BIT(rt) : 0);
        s->kind = MSP_BRANCH;
        return true;
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 13:
    case 14:
        s->sources = BIT(rs);
        return true;
    case 15:
        if (rs) {
            goto noncanonical;
        }
        return true;
    case 0x20:
    case 0x21:
    case 0x23:
    case 0x24:
    case 0x25:
        s->kind = MSP_LOAD;
        s->sources = BIT(rs);
        s->loadlike = true;
        s->size = op == 0x23 ? 4 : (op & 1) ? 2 : 1;
        return true;
    case 0x28:
    case 0x29:
    case 0x2b:
        s->kind = MSP_STORE;
        s->sources = BIT(rs) | BIT(rt);
        s->writes = false;
        s->size = op == 0x2b ? 4 : (op & 1) ? 2 : 1;
        return true;
    case 0x11:
    case 0x13:
        if ((w & 0x7ff) || (rs != 0 && rs != 2 && rs != 4 && rs != 6)) {
            goto noncanonical;
        }
        if (op == 0x11 && rs != 2 && rs != 6) {
            return held(m, "MSP COP1 alias", s->pc);
        }
        s->writes = rs == 0 || rs == 2;
        s->loadlike = s->writes;
        s->sources = s->writes ? 0 : BIT(rt);
        s->kind = s->writes ? MSP_COMMON_READ : MSP_COMMON_WRITE;
        s->common_slot = op == 0x11 ? 0x100 + rd * 8 :
                         ((rs == 2 || rs == 6) ? 0x1100 : 0x1000) + rd * 8;
        return true;
    case 0x12:
        s->writes = false;
        if (rs >= 16) {
            s->kind = MSP_VECTOR_COMPUTE;
            return true;
        }
        if (rs == 0 || rs == 2) {
            /* MFC2 and CFC2 */
            s->kind = MSP_VECTOR_READ;
            s->dest = rt;
            s->writes = s->loadlike = true;
            if ((w & 0x7f) || (rs == 0 && (sa >> 1 & 1)) ||
                (rs == 2 && ((w & 0x7ff) || rd > 2))) {
                goto noncanonical;
            }
            return true;
        }
        s->sources = BIT(rt);
        s->dest = rd;
        if (rs == 6) {
            s->kind = MSP_VECTOR_CONTROL;
            if ((w & 0x7ff) || rd > 2) {
                goto noncanonical;
            }
            return true;
        }
        /* The element of a move is an even byte offset. */
        s->kind = MSP_VECTOR_MOVE;
        if (rs != 4 || (w & 0x7f) || (sa >> 1 & 1)) {
            goto noncanonical;
        }
        return true;
    case 0x32:
    case 0x3a:
        s->kind = op == 0x32 ? MSP_VECTOR_LOAD : MSP_VECTOR_STORE;
        s->writes = false;
        s->sources = BIT(rs);
        if (rd >= ARRAY_SIZE(vector_transfer)) {
            goto noncanonical;
        }
        s->size = vector_transfer[rd].size;
        if (!(op == 0x32 ? vector_transfer[rd].loads :
              vector_transfer[rd].stores) ||
            !vector_shape(rd, rt, (w >> 7) & 15, s->size)) {
            return unmodelled(m, "vector transfer",
                              op == 0x32 ? vector_transfer[rd].load :
                              vector_transfer[rd].store, s->pc);
        }
        return true;
    default:
        s->kind = MSP_RI;
        s->writes = false;
        return true;
    }
noncanonical:
    return held(m, "MSP noncanonical encoding", s->pc);
}

/*
 * A vector compute issued as a pair with a vector load reads the unloaded
 * register.  VSAW issuing alone is what makes the shipped programs agree.
 */
static bool pairs(const SGIViceMsp *m, const SGIViceMspStage *s)
{
    bool compute = s->kind == MSP_VECTOR_COMPUTE;
    bool alone = compute && (s->word & 63) == VICE_VSAW;

    return !alone && !s->delay && m->issue_group != GROUP_CLOSED &&
           (m->issue_group == GROUP_COMPUTE) != compute;
}

static void issue_pair(SGIViceMsp *m, SGIViceMspStage *s)
{
    bool compute = s->kind == MSP_VECTOR_COMPUTE;
    bool alone = compute && (s->word & 63) == VICE_VSAW;
    bool paired = pairs(m, s);

    s->after_load = paired && m->issue_group == GROUP_LOAD;
    if (paired || alone || s->delay || s->kind == MSP_BRANCH) {
        m->issue_group = GROUP_CLOSED;
    } else if (compute) {
        m->issue_group = GROUP_COMPUTE;
    } else if (s->kind == MSP_VECTOR_LOAD) {
        m->issue_group = GROUP_LOAD;
    } else {
        m->issue_group = GROUP_OTHER;
    }
}

static void vector_compute_stage(SGIViceMsp *m, uint32_t w);

static void paired_compute_stage(SGIViceMsp *m, uint32_t w)
{
    uint8_t *reg = m->vreg[m->shadow_reg], loaded[16];

    memcpy(loaded, reg, sizeof(loaded));
    memcpy(reg, m->shadow, sizeof(m->shadow));
    vector_compute_stage(m, w);
    if (((w >> 6) & 31) != m->shadow_reg) {
        memcpy(reg, loaded, sizeof(loaded));
    }
}

/* A loaded register is two issue cycles late; a partner shares the last. */
static bool interlocked(SGIViceMsp *m, const SGIViceMspStage *s)
{
    uint32_t late = pairs(m, s) ? m->loads[1] | m->loads[2]
                                : m->loads[0] | m->loads[1];

    return late & sgi_vice_msp_interlock_reads(s->word);
}

static bool operand(SGIViceMsp *m, unsigned reg, uint32_t *value)
{
    SGIViceMspStage *writers[] = { &m->ex, &m->ls, &m->wb };

    if (!reg) {
        *value = 0;
        return true;
    }
    for (unsigned i = 0; i < 3; i++) {
        SGIViceMspStage *s = writers[i];

        if (s->valid && s->writes && s->dest == reg) {
            if (!s->result_ready) {
                return false;
            }
            *value = s->result;
            return true;
        }
    }
    *value = m->gpr[reg];
    return true;
}

static bool execute(SGIViceMsp *m, SGIViceMspStage *s)
{
    uint32_t w = s->word, a = s->a, b = s->b, result = 0;
    unsigned op = w >> 26, fn = w & 63, sa = (w >> 6) & 31;
    int32_t imm = (int16_t)w;
    bool taken = true;

    if (!s->valid || s->ex_done) {
        return true;
    }
    if (s->kind == MSP_ALU) {
        if (!op) {
            switch (fn) {
            case 0:
                result = b << sa;
                break;
            case 2:
                result = b >> sa;
                break;
            case 3:
                result = (int32_t)b >> sa;
                break;
            case 4:
                result = b << (a & 31);
                break;
            case 6:
                result = b >> (a & 31);
                break;
            case 7:
                result = (int32_t)b >> (a & 31);
                break;
            case 32: /* Signed forms wrap too: an approximation. */
            case 33:
                result = a + b;
                break;
            case 34:
            case 35:
                result = a - b;
                break;
            case 36:
                result = a & b;
                break;
            case 37:
                result = a | b;
                break;
            case 38:
                result = a ^ b;
                break;
            case 39:
                result = ~(a | b);
                break;
            case 42:
                result = (int32_t)a < (int32_t)b;
                break;
            case 43:
                result = a < b;
                break;
            }
        } else {
            switch (op) {
            case 8:
            case 9:
                result = a + imm;
                break;
            case 10:
                result = (int32_t)a < imm;
                break;
            case 11:
                result = a < (uint32_t)imm;
                break;
            case 12:
                result = a & (uint16_t)w;
                break;
            case 13:
                result = a | (uint16_t)w;
                break;
            case 14:
                result = a ^ (uint16_t)w;
                break;
            case 15:
                result = (uint32_t)(uint16_t)w << 16;
                break;
            }
        }
        s->result = result;
        s->result_ready = true;
    } else if (s->kind == MSP_LOAD || s->kind == MSP_STORE) {
        s->address = a + imm;
    } else if (s->kind == MSP_VECTOR_LOAD || s->kind == MSP_VECTOR_STORE) {
        s->address = a + (w & 0x7f) * s->size;
        if ((a ^ s->address) & ~0x7ffU) {
            approximate(m, APPROX_BANK,
                        "a vector offset that leaves its base's bank");
        }
    } else if (s->kind == MSP_BRANCH) {
        if (op == 1) {
            taken = ((w >> 16) & 1) ? (int32_t)a >= 0 : (int32_t)a < 0;
        } else if (op == 4) {
            taken = a == b;
        } else if (op == 5) {
            taken = a != b;
        } else if (op == 6) {
            taken = (int32_t)a <= 0;
        } else if (op == 7) {
            taken = (int32_t)a > 0;
        }
        m->branch_taken = taken;
        s->result = s->pc + 8;
        s->result_ready = s->writes;
    }
    s->ex_done = true;
    return true;
}

static void reserve(SGIViceMsp *m, uint32_t address, unsigned length)
{
    uint64_t period = clock_get(m->clock);
    uint64_t fraction = (uint64_t)m->next_fraction + (uint32_t)period;

    m->reserved_banks = BIT((address - 0x8000) / 0x800) |
                        BIT((address + length - 1 - 0x8000) / 0x800);
    m->reservation_start_ns = m->next_ns;
    m->reservation_start_fraction = m->next_fraction;
    m->reservation_end_ns = m->next_ns + (period >> 32) + (fraction >> 32);
    m->reservation_end_fraction = fraction;
}

/* The span of memory a transfer touches, from its effective address. */
static unsigned vector_span(unsigned type)
{
    switch (type) {
    case VT_HALF:
        return 15;
    case VT_FOURTH:
        return 13;
    case VT_ALTERNATE:
        return 14;
    default:
        return vector_transfer[type].size;
    }
}

/* Loads and stores that move one lane at a time; stores do not clamp. */
static bool vector_lanes(SGIViceMsp *m, SGIViceMspStage *s, unsigned type,
                         unsigned vt, unsigned element, bool write,
                         uint8_t *bytes)
{
    unsigned count = type == VT_FOURTH || type == VT_ALTERNATE ? 4 : 8;
    unsigned stride = type == VT_HALF ? 2 :
                      type == VT_FOURTH || type == VT_ALTERNATE ? 4 : 1;
    unsigned width = type == VT_ALTERNATE ? 2 : 1;

    for (unsigned i = 0; i < count; i++) {
        unsigned lane = (element / 2 + i) & 7;
        uint8_t *reg = &m->vreg[vt][2 * lane];
        uint32_t value = 0;

        if (write) {
            uint16_t half = lduw_be_p(reg);

            if (type == VT_ALTERNATE) {
                value = half;
            } else if (type == VT_PACKED) {
                value = half >> 8;
            } else if (type == VT_PACKED_SIGNED || type == VT_ZERO) {
                value = half & 0xff;
            } else {
                value = (half >> 7) & 0xff;
            }
        }
        if (bytes) {
            if (write) {
                stn_be_p(bytes + i * stride, width, value);
            } else {
                value = ldn_be_p(bytes + i * stride, width);
            }
        } else if (!m->ops->local(m->opaque, s->address + i * stride, &value,
                                  width, write)) {
            return false;
        }
        if (write) {
            continue;
        }
        switch (type) {
        case VT_ALTERNATE:
        case VT_ZERO:
            break;
        case VT_PACKED:
            value <<= 8;
            break;
        case VT_PACKED_SIGNED:
            value = (int8_t)value;
            break;
        default:
            value <<= 7;
            break;
        }
        stw_be_p(reg, value);
    }
    return true;
}

static bool vector_stage(SGIViceMsp *m, SGIViceMspStage *s)
{
    uint32_t address = s->address;
    bool write = s->kind == MSP_VECTOR_STORE;
    unsigned type = (s->word >> 11) & 31, vt = (s->word >> 16) & 31;
    unsigned element = (s->word >> 7) & 15, length, lane = element;
    unsigned align, chunk;
    uint8_t line[16] = { 0 };
    bool swapped = type == VT_STORE_15;
    uint8_t *bytes;

    /*
     * Store type 15 is a quadword store with each halfword's bytes swapped:
     * OpenGL needs a lane 0x00n0 to land as 0xn000.
     */
    if (swapped) {
        type = VT_QUAD;
        element = lane = 0;
    }
    length = vector_span(type);
    if (type == VT_TRANSPOSE) {
        /* The programs name a line start and, for STV, a lane in vt. */
        if (address & 15) {
            approximate(m, APPROX_LINE, "an unaligned LTV or STV address");
            address &= ~15;
        }
        vt &= ~7;
    }
    align = address & (vector_transfer[type].size - 1);
    /* LQV reads up to the quadword boundary; LRV and SRV go below. */
    if (type == VT_REST) {
        length = address & 15;
        address &= ~15;
        lane = 16 - length;
    } else if (type == VT_QUAD && !element) {
        /* A quadword access stops at the boundary, loads and stores. */
        length = 16 - align;
    } else if (type >= VT_PACKED && type <= VT_ALTERNATE) {
        if (type == VT_ALTERNATE && (address & 1)) {
            return held(m, "MSP unaligned vector transfer", s->pc);
        }
    } else if (align && type >= VT_QUAD) {
        /* Smaller ones move in one access from any address. */
        return held(m, "MSP unaligned vector transfer", s->pc);
    }
    if (m->watch && address <= m->watch + 7 &&
        address + length > m->watch) {
        s->faults |= BIT(3);
    }
    if (address < 0x8000 || (uint64_t)address + MAX(length, 1) > 0x9800) {
        s->faults |= BIT(write ? 1 : 0);
        return true;
    }
    for (uint32_t a = address; a < address + MAX(length, 1);
         a = (a | 0x7ff) + 1) {
        if (!(m->ops->grants(m->opaque) & BIT((a - 0x8000) / 0x800))) {
            s->faults |= BIT(6);
            return true;
        }
    }
    if (!length) {
        return true;
    }
    reserve(m, address, length);
    bytes = m->ops->span ?
            m->ops->span(m->opaque, address, length, write) : NULL;
    if (type >= VT_PACKED && type <= VT_ALTERNATE) {
        if (!vector_lanes(m, s, type, vt, element, write, bytes)) {
            return held(m, "MSP local memory transport", s->pc);
        }
        return true;
    }
    if (write && type == VT_TRANSPOSE) {
        /* Halfword i is lane i of the i-th register from the element's. */
        for (unsigned i = 0; i < 8; i++) {
            unsigned k = (element / 2 + i) % 8;

            memcpy(&line[2 * i], &m->vreg[vt + k][2 * i], 2);
        }
    } else if (write) {
        for (unsigned i = 0; i < length; i++) {
            /* Only SWV runs past byte 15, and it rotates. */
            line[i] = m->vreg[vt][((lane + i) & 15) ^ swapped];
        }
    }
    chunk = (address | length) & 3 ? 1 : 4;
    if (bytes) {
        if (write) {
            memcpy(bytes, line, length);
        } else {
            memcpy(line, bytes, length);
        }
    }
    for (unsigned i = 0; !bytes && i < length; i += chunk) {
        uint32_t value = write ? ldn_be_p(line + i, chunk) : 0;

        if (!m->ops->local(m->opaque, address + i, &value, chunk, write)) {
            return held(m, "MSP local memory transport", s->pc);
        }
        if (!write) {
            stn_be_p(line + i, chunk, value);
        }
    }
    if (write) {
        return true;
    }
    if (type == VT_TRANSPOSE) {
        for (unsigned i = 0; i < 8; i++) {
            unsigned k = (element / 2 + i) % 8;

            memcpy(&m->vreg[vt + k][2 * i], &line[2 * k], 2);
        }
    } else {
        memcpy(&m->vreg[vt][lane], line, length);
    }
    return true;
}

static int16_t clamp_signed(int64_t v)
{
    return MIN(MAX(v, INT16_MIN), INT16_MAX);
}

static uint16_t clamp_unsigned(int64_t v)
{
    return MIN(MAX(v, 0), UINT16_MAX);
}

/* VMULQ and VMACQ: bits 36:21 as a 12-bit value, written times 16. */
static uint16_t quantised(int64_t acc)
{
    return MIN(MAX(acc >> 21, -2048), 2047) * 16;
}

/* Lane of vt that selector e gives lane i; 1 is unknown, taken as none. */
static unsigned vector_select(unsigned e, unsigned i)
{
    if (e >= 8) {
        return e - 8;
    } else if (e >= 4) {
        return (i & ~3) + e - 4;
    } else if (e >= 2) {
        return (i & ~1) + e - 2;
    }
    return i;
}

/* Third 0 is the high 16 bits of a lane's accumulator, 2 the low. */
static uint16_t third(int64_t acc, unsigned t)
{
    return acc >> (32 - 16 * t);
}

/* A byte operation works on the two bytes of each lane separately. */
static void vector_bytes(SGIViceMsp *m, unsigned fn, unsigned e, unsigned vd,
                         unsigned vs, unsigned vt)
{
    bool product = fn >= 50;
    uint8_t out[16];

    approximate(m, APPROX_BYTE, "byte accumulators and unsigned byte operands");
    for (unsigned i = 0; i < 16; i++) {
        unsigned from = product ? 2 * vector_select(e, i / 2) + i % 2 : i;
        int a = m->vreg[vs][i], b = m->vreg[vt][from];
        int32_t acc = m->bacc[i], v;

        if (!product) {
            /* e is a right shift that also rounds. */
            int sum = fn & 1 ? a - b : a + b;

            acc = fn <= 23 ? sum + (e ? 1 << (e - 1) : 0) : acc + sum;
            v = sextract32(acc, 0, 18) >> (e & 7);
        } else {
            acc = fn == 50 ? a * b : fn == 51 ? -(a * b) :
                  fn == 52 ? acc + a * b : acc - a * b;
            v = sextract32(acc, 0, 18) >> 8;
        }
        m->bacc[i] = sextract32(acc, 0, 18);
        out[i] = MIN(MAX(v, 0), 255);
    }
    memcpy(m->vreg[vd], out, sizeof(out));
}

static inline QEMU_ALWAYS_INLINE void vector_op(SGIViceMsp *m, uint32_t w,
                                               unsigned fn)
{
    unsigned vd = (w >> 6) & 31, vs = (w >> 11) & 31;
    unsigned vt = (w >> 16) & 31, e = (w >> 21) & 15;
    /* A third, a shift or unused: these do not select lanes of vt. */
    bool special = (fn >= 22 && fn <= 29);
    unsigned t = MIN(e, 2);
    uint16_t vcc = 0, vco = 0;
    uint8_t vce = 0;
    uint16_t out[8];
    int64_t total = 0;

    if (!special && e == 1) {
        approximate(m, APPROX_SELECTOR, "element selector 1 as none");
    }
    if ((fn == 28 || fn == 29) && e > 2) {
        approximate(m, APPROX_SELECTOR, "an accumulator third above 2");
    }
    if ((fn >= 22 && fn <= 25) || (fn >= 50 && fn <= 53)) {
        vector_bytes(m, fn, e, vd, vs, vt);
        return;
    }
    if (fn == 4 || fn == 6 || fn == 12 || fn == 14) {
        approximate(m, APPROX_LOW_CLAMP, "the clamp of an ACC[15:0] result");
    }
    if (fn == 36 || fn == 37 || fn == 39) {
        approximate(m, APPROX_CLIP, "the clips' codes and flags");
    }
    if ((fn >= 17 && fn <= 21) || (fn >= 32 && fn <= 45)) {
        approximate(m, APPROX_ACC, "accumulator bits the pages leave open");
    }
    if (fn >= 32 && fn <= 35 && m->vco) {
        approximate(m, APPROX_DOUBLE, "a double-precision compare");
    }
    for (unsigned i = 0; fn == 28 && i < 8; i++) {
        uint16_t part = third(m->acc[i], t);

        total += t == 2 ? part : (int16_t)part;
    }
    for (unsigned i = 0; i < 8; i++) {
        unsigned from = special ? i : vector_select(e, i);
        int32_t a = (int16_t)lduw_be_p(&m->vreg[vs][2 * i]);
        int32_t b = (int16_t)lduw_be_p(&m->vreg[vt][2 * from]);
        uint32_t ua = (uint16_t)a, ub = (uint16_t)b;
        /* VCC and VCO bits run against the lanes. */
        unsigned bit = 7 - i;
        bool carry = m->vco & BIT(bit), ne = m->vco & BIT(bit + 8);
        int64_t acc = m->acc[i], p;
        uint16_t r = 0;

        switch (fn) {
        case 0:     /* VMULF */
        case 1:     /* VMULU */
            acc = 2 * (int64_t)a * b + 0x8000;
            r = fn ? clamp_unsigned(acc >> 16) : clamp_signed(acc >> 16);
            break;
        case 2:     /* VRNDP */
        case 10:    /* VRNDN: the vs field is the shift flag */
            p = vs & 1 ? (int64_t)b * 65536 : b;
            if (fn == 2 ? acc >= 0 : acc < 0) {
                acc += p;
            }
            r = clamp_signed(acc >> 16);
            break;
        case 3:     /* VMULQ: VMACQ reads the rounded negative product */
            p = (int64_t)a * b;
            acc = (p + (p < 0 ? 31 : 0)) * 65536;
            r = quantised(acc);
            break;
        case 4:     /* VMUDL */
        case 12:    /* VMADL */
            p = ((uint64_t)ua * ub) >> 16;
            acc = fn == 4 ? p : acc + p;
            r = (acc >> 16) == (int16_t)(acc >> 16) ? (uint16_t)acc :
                acc < 0 ? 0x8000 : 0x7fff;
            break;
        case 5:     /* VMUDM */
        case 13:    /* VMADM */
            p = (int64_t)a * ub;
            acc = fn == 5 ? p : acc + p;
            r = clamp_signed(acc >> 16);
            break;
        case 6:     /* VMUDN: vt unsigned too.  Approximation. */
        case 14:    /* VMADN */
            p = (int64_t)ua * (fn == 6 ? (int64_t)ub : b);
            acc = fn == 6 ? p : acc + p;
            r = (acc >> 16) == (int16_t)(acc >> 16) ? (uint16_t)acc :
                acc < 0 ? 0x8000 : 0x7fff;
            break;
        case 7:     /* VMUDH */
        case 15:    /* VMADH */
            p = (int64_t)a * b * 65536;
            acc = fn == 7 ? p : acc + p;
            r = clamp_signed(acc >> 16);
            break;
        case 8:     /* VMACF: only VMULF rounds.  Approximation. */
            acc += 2 * (int64_t)a * b;
            r = clamp_signed(acc >> 16);
            break;
        case 9:     /* VMACU */
            acc += 2 * (int64_t)a * b;
            r = clamp_unsigned(acc >> 16);
            break;
        case 11:    /* VMACQ: oddification */
            if (!(acc & BIT(21)) && (acc >> 21)) {
                acc += (acc < 0 ? 31 : -32) * 65536;
            }
            r = quantised(acc);
            break;
        case 16:    /* VADD, VSUB, VSUT take VCO's carry in */
        case 17:
        case 18:
        case 30:    /* VACC and VSUC accumulate */
        case 31:
            p = fn == 16 || fn == 30 ? a + b + carry :
                fn == 18 ? b - a - carry : a - b - carry;
            acc = fn >= 30 ? acc + p * 65536 : p * 65536;
            r = clamp_signed(acc >> 16);
            break;
        case 19:    /* VABS */
            if (!a) {
                approximate(m, APPROX_ABS, "VABS of a zero vs lane as zero");
            }
            p = a < 0 ? -b : a ? b : 0;
            acc = p * 65536;
            r = clamp_signed(p);
            break;
        case 20:    /* VADDC */
            r = ua + ub;
            vco |= (ua + ub > UINT16_MAX) << bit;
            break;
        case 21:    /* VSUBC */
            r = ua - ub;
            vco |= (ua < ub) << bit | (ua != ub) << (bit + 8);
            break;
        case 26:    /* VSAD and VSAC leave vd holding vs */
        case 27:
            p = abs((a & 0xff) - (b & 0xff)) +
                abs(((a >> 8) & 0xff) - ((b >> 8) & 0xff));
            acc = fn == 26 ? p : acc + p;
            r = a;
            break;
        case 28:    /* VSUM: the total is in lane 7 */
            r = i == 7 ? clamp_signed(total) : 0;
            break;
        case 29:    /* VSAW reads the third, then writes it */
            r = third(acc, t);
            acc &= ~(0xffffLL << (32 - 16 * t));
            acc |= (int64_t)ua << (32 - 16 * t);
            break;
        case 32:    /* VLT, VEQ, VNE, VGE */
        case 33:
        case 34:
        case 35: {
            bool flag = fn == 32 ? a < b || (a == b && ne && carry) :
                        fn == 33 ? a == b && !ne :
                        fn == 34 ? a != b || ne :
                        a > b || (a == b && !(ne && carry));

            vcc |= flag << bit;
            r = flag ? a : b;
            break;
        }
        case 36:    /* VCL, VCR, VCH: low byte direction, high byte out */
        case 37:
        case 39: {
            /* VCR's lower bound is ~vt, the others' -vt. */
            bool lower = (a ^ b) < 0;
            int32_t bound = !lower ? b : fn == 37 ? ~b : -b;
            bool out_of_range = lower ? a < bound : a > bound;

            r = out_of_range ? clamp_signed(bound) : a;
            vcc |= lower << bit | out_of_range << (bit + 8);
            if (fn == 39) {
                vco |= lower << bit;
                vce |= (lower && a + b == -1) << bit;
            }
            break;
        }
        case 38:    /* VMRG */
            r = m->vcc & BIT(bit) ? a : b;
            break;
        case 40:
            r = a & b;
            break;
        case 41:
            r = ~(a & b);
            break;
        case 42:
            r = a | b;
            break;
        case 43:
            r = ~(a | b);
            break;
        case 44:
            r = a ^ b;
            break;
        case 45:
            r = ~(a ^ b);
            break;
        }
        if (fn >= 40 && fn <= 45) {
            acc = (acc & ~0xffffLL) | r;
        }
        /* Accumulators are 48 bits. */
        m->acc[i] = (int64_t)((uint64_t)acc << 16) >> 16;
        out[i] = r;
    }
    for (unsigned i = 0; i < 8; i++) {
        stw_be_p(&m->vreg[vd][2 * i], out[i]);
    }
    if (fn == 16 || fn == 17 || fn == 18 || fn == 30 || fn == 31) {
        m->vco = 0;
    } else if (fn == 20 || fn == 21) {
        m->vco = vco;
    } else if (fn >= 32 && fn <= 37) {
        m->vco = 0;
        m->vcc = vcc;
        m->vce = 0;
    } else if (fn == 39) {
        m->vco = vco;
        m->vcc = vcc;
        m->vce = vce;
    }
}

/*
 * A constant function number lets the compiler drop the choice it would
 * otherwise make again in every lane.
 */
static void vector_compute_stage(SGIViceMsp *m, uint32_t w)
{
#define OP(n) case n: vector_op(m, w, n)
    switch (w & 63) {
    OP(0); return;
    OP(1); return;
    OP(2); return;
    OP(3); return;
    OP(4); return;
    OP(5); return;
    OP(6); return;
    OP(7); return;
    OP(8); return;
    OP(9); return;
    OP(10); return;
    OP(11); return;
    OP(12); return;
    OP(13); return;
    OP(14); return;
    OP(15); return;
    OP(16); return;
    OP(17); return;
    OP(18); return;
    OP(19); return;
    OP(20); return;
    OP(21); return;
    OP(26); return;
    OP(27); return;
    OP(28); return;
    OP(29); return;
    OP(30); return;
    OP(31); return;
    OP(32); return;
    OP(33); return;
    OP(34); return;
    OP(35); return;
    OP(36); return;
    OP(37); return;
    OP(38); return;
    OP(39); return;
    OP(40); return;
    OP(41); return;
    OP(42); return;
    OP(43); return;
    OP(44); return;
    OP(45); return;
    default:
        vector_op(m, w, w & 63);
    }
#undef OP
}

static bool memory_stage(SGIViceMsp *m, SGIViceMspStage *s)
{
    uint32_t value = 0, address = s->address;
    bool write = s->kind == MSP_STORE;
    unsigned op = s->word >> 26;
    bool valid;

    if (!s->valid || s->ls_done) {
        return true;
    }
    if (s->kind == MSP_VECTOR_MOVE) {
        stw_be_p(&m->vreg[s->dest][(s->word >> 7) & 14], s->b);
    } else if (s->kind == MSP_VECTOR_COMPUTE) {
        if (s->after_load) {
            paired_compute_stage(m, s->word);
        } else {
            vector_compute_stage(m, s->word);
        }
    } else if (s->kind == MSP_VECTOR_READ) {
        unsigned rd = (s->word >> 11) & 31;

        if ((s->word >> 21) & 2) {
            s->result = rd == 0 ? m->vcc : rd == 1 ? m->vco : m->vce;
        } else {
            s->result = (int16_t)lduw_be_p(&m->vreg[rd][(s->word >> 7) & 14]);
        }
        s->result_ready = true;
    } else if (s->kind == MSP_VECTOR_CONTROL) {
        if (s->dest == 0) {
            m->vcc = s->b;
        } else if (s->dest == 1) {
            m->vco = s->b;
        } else {
            m->vce = s->b;
        }
    } else if (s->kind == MSP_VECTOR_LOAD || s->kind == MSP_VECTOR_STORE) {
        if (s->kind == MSP_VECTOR_LOAD) {
            m->shadow_reg = (s->word >> 16) & 31;
            memcpy(m->shadow, m->vreg[m->shadow_reg], sizeof(m->shadow));
        }
        if (!vector_stage(m, s)) {
            return false;
        }
    } else if (s->kind == MSP_COMMON_READ || s->kind == MSP_COMMON_WRITE) {
        value = s->b;
        if (!m->ops->common(m->opaque, s->common_slot, &value,
                             s->kind == MSP_COMMON_WRITE)) {
            return held(m, "MSP common-bus operation", s->pc);
        }
        s->result = value;
        s->result_ready = s->loadlike;
    } else if (s->kind == MSP_LOAD || s->kind == MSP_STORE) {
        valid = address >= 0x8000 && (uint64_t)address + s->size <= 0x9800 &&
                !(address & (s->size - 1));
        if (m->watch && (address & ~7U) == m->watch) {
            s->faults |= BIT(3);
        }
        if (!valid) {
            s->faults |= BIT(write ? 1 : 0);
        } else if (!(m->ops->grants(m->opaque) &
                     BIT((address - 0x8000) / 0x800))) {
            s->faults |= BIT(6);
        } else {
            reserve(m, address, s->size);
            value = s->b;
            if (!m->ops->local(m->opaque, address, &value, s->size, write)) {
                return held(m, "MSP local memory transport", s->pc);
            }
        }
        if (!write) {
            if (s->faults & (BIT(0) | BIT(6))) {
                value = 0;
            } else if (op == 0x20) {
                value = (int8_t)value;
            } else if (op == 0x21) {
                value = (int16_t)value;
            }
            s->result = value;
            s->result_ready = true;
        }
    }
    s->ls_done = true;
    return true;
}

static void events(SGIViceMsp *m, MspEvent wb, MspEvent rd)
{
    static const uint8_t priority[] = { 7, 2, 4, 5, 6, 0, 1, 3 };
    uint8_t bits = wb.bits | rd.bits;

    if (!bits) {
        return;
    }
    if (!m->flags) {
        for (unsigned i = 0; i < G_N_ELEMENTS(priority); i++) {
            unsigned code = priority[i];
            MspEvent *chosen = rd.bits & BIT(code) ? &rd : &wb;

            if (bits & BIT(code)) {
                m->epc = chosen->pc;
                m->cause = code << 2 | (chosen->delay ? BIT(31) : 0);
                if (code <= 1) {
                    m->bad_address = chosen->address;
                }
                break;
            }
        }
    }
    m->flags |= bits;
    m->draining = true;
    m->fault_drain = true;
    m->fresh_pc = false;
}

void sgi_vice_msp_tick(SGIViceMsp *m)
{
    SGIViceMspStage next = { 0 };
    MspEvent wb_event = { 0 }, rd_event = { 0 };
    bool admitted = false, blocked = false, shared = false;
    uint32_t loaded = 0;

    m->pending = false;
    if (!m->running || m->model_blocked) {
        return;
    }
    m->cycles++;
    if (m->wb.valid && !m->wb.wb_done) {
        if (m->wb.writes && m->wb.dest) {
            m->gpr[m->wb.dest] = m->wb.result;
        }
        wb_event = (MspEvent) { m->wb.faults, m->wb.pc,
                               m->wb.address, m->wb.delay };
        m->wb.wb_done = true;
    }
    if (!memory_stage(m, &m->ls) || !execute(m, &m->ex)) {
        events(m, wb_event, rd_event);
        next_tick(m, false);
        return;
    }
    if (!m->draining && m->count) {
        uint16_t pc = m->pcs[0];
        bool delay = m->delay_pending && pc == m->delay_pc;
        SGIViceMspIssue first = classify(m->words[0]);
        m->decode_pc = pc;
        next.pc = pc;
        next.delay = delay;
        next.valid = true;
        /* A refusal waits until nothing older can still fault. */
        m->speculative = !empty(m);
        if (m->fetch_fault[0]) {
            rd_event = (MspEvent) { BIT(7), pc, 0, delay };
        } else if (first == VICE_MSP_VECTOR_COMPUTE &&
                   !vector_compute[m->words[0] & 63]) {
            approximate(m, APPROX_RESERVED, "an unknown vector function as "
                        "a reserved instruction");
            rd_event = (MspEvent) { BIT(5), pc, 0, delay };
        } else if (first == VICE_MSP_VECTOR_COMPUTE &&
                   (m->words[0] & 63) >= 22 && (m->words[0] & 63) <= 25 &&
                   (m->words[0] >> 21 & 15) >= 8) {
            held(m, "MSP byte add or subtract element above 7", pc);
            blocked = true;
        } else if (first == VICE_MSP_UNCLASSIFIED) {
            held(m, "MSP unclassified coprocessor 2 word", pc);
            blocked = true;
        } else if (!decode(m, &next, m->words[0])) {
            blocked = true;
        } else if (delay && (next.kind == MSP_BRANCH ||
                             next.kind == MSP_BREAK)) {
            held(m, "MSP prohibited branch-delay operation", pc);
            blocked = true;
        } else if (next.kind == MSP_RI) {
            rd_event = (MspEvent) { BIT(4), pc, 0, delay };
        } else if (!interlocked(m, &next)) {
            unsigned rs = (next.word >> 21) & 31;
            unsigned rt = (next.word >> 16) & 31;
            unsigned op = next.word >> 26;
            bool ready = (!(next.sources & BIT(rs)) ||
                          operand(m, rs, &next.a)) &&
                         (!(next.sources & BIT(rt)) ||
                          operand(m, rt, &next.b));

            if (!ready) {
                /* Nothing issues until the operands are there. */
            } else if (next.kind == MSP_BREAK) {
                rd_event = (MspEvent) { BIT(2), pc, 0, delay };
            } else {
                if (next.kind == MSP_BRANCH) {
                    if (!op) {
                        next.target = next.a & PC_MASK;
                    } else if (op == 2 || op == 3) {
                        next.target = (((pc + 4) & 0xf0000000) |
                                      ((next.word & 0x3ffffff) << 2)) & PC_MASK;
                    } else {
                        next.target = (pc + 4 + (int16_t)next.word * 4) &
                                      PC_MASK;
                    }
                    if (op != 0 && op != 2 && op != 3 &&
                        (!fetchable(next.target) || next.target == 0x2ffc)) {
                        held(m, "MSP speculative conditional fetch", pc);
                        blocked = true;
                    }
                }
                if (!blocked) {
                    admitted = true;
                }
            }
        }
        if (!admitted) {
            /* A stalled instruction starts a new pair. */
            m->issue_group = GROUP_CLOSED;
        }
    }
    m->speculative = false;
    events(m, wb_event, rd_event);
    m->wb = m->ls;
    m->ls = m->ex;
    memset(&m->ex, 0, sizeof(m->ex));
    if (admitted && !m->draining && !blocked) {
        /* The second of a pair issues in its partner's cycle. */
        shared = pairs(m, &next);
        loaded = next.loadlike ? BIT(next.dest) : 0;
        issue_pair(m, &next);
        m->ex = next;
        if (next.kind == MSP_BRANCH) {
            m->branch_target = next.target;
            m->branch_sequential = (next.pc + 8) & PC_MASK;
            m->delay_pending = true;
            m->delay_pc = (next.pc + 4) & PC_MASK;
        }
        m->count--;
        if (m->count) {
            m->words[0] = m->words[1];
            m->pcs[0] = m->pcs[1];
            m->fetch_fault[0] = m->fetch_fault[1];
        }
        if (next.delay) {
            m->count = 0;
            m->fetch_pc = m->branch_taken ? m->branch_target :
                          m->branch_sequential;
            m->penalty = m->branch_taken ? 0 : 1;
            m->delay_pending = false;
        }
    }
    m->gpr[0] = 0;
    if (m->model_blocked) {
        return;
    }
    if (m->draining) {
        if (empty(m)) {
            stop(m);
        }
    } else if (m->penalty) {
        m->penalty--;
    } else {
        /* A refusal that yields to an older fault still needs the next tick. */
        fetch(m);
    }
    if (shared) {
        /* No time passes before the next tick. */
        m->loads[0] |= loaded;
        m->cycles--;
        m->pending = m->running && !m->model_blocked;
        return;
    }
    m->loads[2] = m->loads[1];
    m->loads[1] = m->loads[0];
    m->loads[0] = loaded;
    next_tick(m, false);
}

bool sgi_vice_msp_reserved(SGIViceMsp *m, unsigned bank,
                           int64_t ns, uint32_t fraction)
{
    return (m->reserved_banks & BIT(bank)) &&
        (ns > m->reservation_start_ns ||
         (ns == m->reservation_start_ns &&
          fraction >= m->reservation_start_fraction)) &&
        (ns < m->reservation_end_ns ||
         (ns == m->reservation_end_ns &&
          fraction < m->reservation_end_fraction));
}

void sgi_vice_msp_slip(SGIViceMsp *m, int64_t delta)
{
    m->next_ns += delta;
    m->reservation_start_ns += delta;
    m->reservation_end_ns += delta;
}

bool sgi_vice_msp_rebase(SGIViceMsp *m, int64_t delta)
{
    SGIViceMspStage *stages[] = { &m->ex, &m->ls, &m->wb };

    if (m->count > 2 ||
        m->reserved_banks > 7 || m->gpr[0] || m->shadow_reg >= 32 ||
        m->issue_group > GROUP_COMPUTE) {
        return false;
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(stages); i++) {
        SGIViceMspStage *s = stages[i];

        if (s->valid && (s->dest >= 32 || s->kind >= MSP_KINDS ||
            ((s->kind == MSP_VECTOR_LOAD || s->kind == MSP_VECTOR_STORE) &&
             /* Only a transfer the model can issue has a safe register span. */
             (((s->word >> 11) & 31) >= ARRAY_SIZE(vector_transfer) ||
              !(s->kind == MSP_VECTOR_LOAD ?
                vector_transfer[(s->word >> 11) & 31].loads :
                vector_transfer[(s->word >> 11) & 31].stores) ||
              s->size != vector_transfer[(s->word >> 11) & 31].size ||
              !s->size ||
              !vector_shape((s->word >> 11) & 31, (s->word >> 16) & 31,
                            (s->word >> 7) & 15, s->size))) ||
            ((s->kind == MSP_LOAD || s->kind == MSP_STORE) &&
             s->size != 1 && s->size != 2 && s->size != 4))) {
            return false;
        }
    }
    m->reset_start += delta;
    sgi_vice_msp_slip(m, delta);
    return true;
}

static const VMStateDescription vmstate_msp_stage = {
    .name = "sgi-vice-msp/stage",
    .version_id = 2,
    .minimum_version_id = 2,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(word, SGIViceMspStage),
        VMSTATE_UINT32(a, SGIViceMspStage),
        VMSTATE_UINT32(b, SGIViceMspStage),
        VMSTATE_UINT32(result, SGIViceMspStage),
        VMSTATE_UINT32(address, SGIViceMspStage),
        VMSTATE_UINT32(sources, SGIViceMspStage),
        VMSTATE_UINT16(pc, SGIViceMspStage),
        VMSTATE_UINT16(target, SGIViceMspStage),
        VMSTATE_UINT16(common_slot, SGIViceMspStage),
        VMSTATE_UINT8(kind, SGIViceMspStage),
        VMSTATE_UINT8(dest, SGIViceMspStage),
        VMSTATE_UINT8(size, SGIViceMspStage),
        VMSTATE_UINT8(faults, SGIViceMspStage),
        VMSTATE_BOOL(valid, SGIViceMspStage),
        VMSTATE_BOOL(delay, SGIViceMspStage),
        VMSTATE_BOOL(writes, SGIViceMspStage),
        VMSTATE_BOOL(loadlike, SGIViceMspStage),
        VMSTATE_BOOL(result_ready, SGIViceMspStage),
        VMSTATE_BOOL(ex_done, SGIViceMspStage),
        VMSTATE_BOOL(ls_done, SGIViceMspStage),
        VMSTATE_BOOL(wb_done, SGIViceMspStage),
        VMSTATE_BOOL(after_load, SGIViceMspStage),
        VMSTATE_END_OF_LIST()
    },
};

static bool vector_needed(void *opaque)
{
    SGIViceMsp *m = opaque;

    return !buffer_is_zero(m->vreg, sizeof(m->vreg)) ||
           !buffer_is_zero(m->acc, sizeof(m->acc)) ||
           !buffer_is_zero(m->bacc, sizeof(m->bacc)) || m->vcc || m->vco ||
           m->vce;
}

static const VMStateDescription vmstate_msp_vector = {
    .name = "sgi-vice-msp/vector",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = vector_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_2DARRAY(vreg, SGIViceMsp, 32, 16),
        VMSTATE_INT64_ARRAY(acc, SGIViceMsp, 8),
        VMSTATE_INT32_ARRAY(bacc, SGIViceMsp, 16),
        VMSTATE_UINT16(vcc, SGIViceMsp),
        VMSTATE_UINT16(vco, SGIViceMsp),
        VMSTATE_UINT8(vce, SGIViceMsp),
        VMSTATE_END_OF_LIST()
    },
};

const VMStateDescription vmstate_sgi_vice_msp = {
    .name = "sgi-vice-msp",
    .version_id = 6,
    .minimum_version_id = 6,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(gpr, SGIViceMsp, 32),
        VMSTATE_UINT32_ARRAY(words, SGIViceMsp, 2),
        VMSTATE_UINT16_ARRAY(pcs, SGIViceMsp, 2),
        VMSTATE_BOOL_ARRAY(fetch_fault, SGIViceMsp, 2),
        VMSTATE_UINT8(count, SGIViceMsp),
        VMSTATE_UINT16(fetch_pc, SGIViceMsp),
        VMSTATE_UINT16(decode_pc, SGIViceMsp),
        VMSTATE_UINT32(bad_address, SGIViceMsp),
        VMSTATE_UINT32(watch, SGIViceMsp),
        VMSTATE_UINT16(epc, SGIViceMsp),
        VMSTATE_UINT32(cause, SGIViceMsp),
        VMSTATE_UINT8(flags, SGIViceMsp),
        VMSTATE_BOOL(reset_held, SGIViceMsp),
        VMSTATE_INT64(reset_start, SGIViceMsp),
        VMSTATE_BOOL(fresh_pc, SGIViceMsp),
        VMSTATE_BOOL(running, SGIViceMsp),
        VMSTATE_BOOL(draining, SGIViceMsp),
        VMSTATE_BOOL(fault_drain, SGIViceMsp),
        VMSTATE_BOOL(model_blocked, SGIViceMsp),
        VMSTATE_BOOL(pending, SGIViceMsp),
        VMSTATE_INT64(next_ns, SGIViceMsp),
        VMSTATE_UINT32(next_fraction, SGIViceMsp),
        VMSTATE_UINT64(cycles, SGIViceMsp),
        VMSTATE_STRUCT(ex, SGIViceMsp, 0, vmstate_msp_stage, SGIViceMspStage),
        VMSTATE_STRUCT(ls, SGIViceMsp, 0, vmstate_msp_stage, SGIViceMspStage),
        VMSTATE_STRUCT(wb, SGIViceMsp, 0, vmstate_msp_stage, SGIViceMspStage),
        VMSTATE_BOOL(branch_taken, SGIViceMsp),
        VMSTATE_UINT16(branch_target, SGIViceMsp),
        VMSTATE_UINT16(branch_sequential, SGIViceMsp),
        VMSTATE_BOOL(delay_pending, SGIViceMsp),
        VMSTATE_UINT16(delay_pc, SGIViceMsp),
        VMSTATE_UINT8(issue_group, SGIViceMsp),
        VMSTATE_UINT8(shadow_reg, SGIViceMsp),
        VMSTATE_UINT8_ARRAY(shadow, SGIViceMsp, 16),
        VMSTATE_UINT32_ARRAY(loads, SGIViceMsp, 3),
        VMSTATE_UINT8(penalty, SGIViceMsp),
        VMSTATE_UINT8(reserved_banks, SGIViceMsp),
        VMSTATE_INT64(reservation_start_ns, SGIViceMsp),
        VMSTATE_UINT32(reservation_start_fraction, SGIViceMsp),
        VMSTATE_INT64(reservation_end_ns, SGIViceMsp),
        VMSTATE_UINT32(reservation_end_fraction, SGIViceMsp),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_msp_vector,
        NULL
    },
};
