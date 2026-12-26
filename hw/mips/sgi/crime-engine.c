/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * SGI CRIME rendering and memory transfer engine. The shell in crime.c
 * lends it RAM through CrimeEngineHost and logs its refusals.
 */
#include "qemu/osdep.h"
#include "crime-engine-rust.h"
#include "hw/mips/sgi/crime-engine.h"
#include "qemu/bswap.h"
#include "qemu/bitops.h"
#include "qemu/host-utils.h"
#include "qemu/units.h"

/* Absolute CRIME offsets, and offsets from the first render register. */
#define RE_ABS(reg) CRIME_RE_ABS(CRIME_RE_##reg)
#define MTE_ABS(reg) CRIME_RE_ABS(CRIME_MTE_##reg)
#define RE_PARAM(reg) CRIME_RE_PARAM(CRIME_RE_##reg)
#define RE_REG(reg) (A_CRIME_RE_##reg - A_CRIME_RE_BUFMODE_SRC)
#define RE_ELEM(reg, i) (RE_REG(reg) + (i) * CRIME_RE_##reg##_STRIDE)
#define MTE_REG(reg) (A_CRIME_MTE_##reg - A_CRIME_MTE_MODE)

#define CRIME_CLIP_TLB RE_ABS(TLB_CID)
#define CRIME_LINEAR_TLB RE_ABS(TLB_LIN_A)
#define CRIME_TRANSFER MTE_ABS(MODE)
#define CRIME_TRANSFER_PARAMETERS 10
#define CRIME_RENDER_TLB RE_ABS(TLB_FB_A)
#define CRIME_TEXTURE_TLB RE_ABS(TLB_TEX)
#define CRIME_RENDER_REGS RE_ABS(BUFMODE_SRC)
#define CRIME_DRAW_UPLOAD \
    (R_CRIME_RE_DRAWMODE_GL_MASK | R_CRIME_RE_DRAWMODE_PIXEL_XFER_MASK)
#define CRIME_BUFMODE_FIELDS \
    (R_CRIME_RE_BUFMODE_BUF_TYPE_MASK | R_CRIME_RE_BUFMODE_BUF_DEPTH_MASK | \
     R_CRIME_RE_BUFMODE_PIX_TYPE_MASK | R_CRIME_RE_BUFMODE_PIX_DEPTH_MASK | \
     R_CRIME_RE_BUFMODE_DOUBLE_PIX_MASK | \
     R_CRIME_RE_BUFMODE_DOUBLE_PIX_SEL_MASK)

static MemTxResult crime_transfer_fail(CrimeEngine *s, hwaddr offset,
                                       const char *reason)
{
    s->refusal->reason = reason;
    s->refusal->offset = offset;
    return MEMTX_ERROR;
}

static void crime_note(CrimeEngine *s, CrimeNote note, uint64_t a, uint64_t b,
                       uint64_t c)
{
    s->host->note(s->host->opaque, note, a, b, c);
}

/* Each distinct state is handed to the shell's log once. */
static void crime_render_skip(CrimeEngine *s, hwaddr offset,
                              const char *reason, const uint64_t *p,
                              uint64_t value, unsigned size, uint64_t where)
{
    uint64_t key = (uintptr_t)reason * 1000003 ^ where;

    key = key * 1000003 ^ p[RE_PARAM(DRAWMODE)];
    key = key * 1000003 ^ p[RE_PARAM(PRIMITIVE)] >>
                          R_CRIME_RE_PRIMITIVE_OP_SHIFT;
    key = key * 1000003 ^ p[RE_PARAM(CLIPMODE)];
    key = key * 1000003 ^ p[RE_PARAM(BUFMODE_DST)];
    for (unsigned i = 0; i < MIN(s->skip_count, ARRAY_SIZE(s->skip_seen));
         i++) {
        if (s->skip_seen[i] == key) {
            return;
        }
    }
    if (s->skip_count > ARRAY_SIZE(s->skip_seen)) {
        return;
    }
    if (s->skip_count == ARRAY_SIZE(s->skip_seen)) {
        /* Say once that the log is now incomplete. */
        reason = "skip log full, further states are not shown";
    } else {
        s->skip_seen[s->skip_count] = key;
    }
    s->skip_count++;
    s->refusal->reason = reason;
    s->refusal->skipped = true;
    s->refusal->offset = offset;
    s->refusal->value = value;
    s->refusal->size = size;
    memcpy(s->refusal->params, p, sizeof(s->refusal->params));
}

static bool crime_transfer_parameter(unsigned offset, unsigned *index)
{
    switch (offset) {
    case MTE_REG(MODE): case MTE_REG(BYTEMASK): case MTE_REG(FG):
    case MTE_REG(SRC0): case MTE_REG(SRC1): case MTE_REG(DST0):
    case MTE_REG(DST1): case MTE_REG(SRC_YSTEP): case MTE_REG(DST_YSTEP):
        *index = offset / 8;
        return true;
    default:
        return false;
    }
}

static MemTxResult crime_transfer_commit(CrimeEngine *s, hwaddr offset,
                                          unsigned index, uint32_t value)
{
    const char *reason = NULL;

    QEMU_BUILD_BUG_ON(sizeof(CrimeTransferState) != 336);
    QEMU_BUILD_BUG_ON(offsetof(CrimeTransferState, parameter) != 256);
    QEMU_BUILD_BUG_ON(offsetof(CrimeTransferState, clip) != 304);
    QEMU_BUILD_BUG_ON(sizeof(CrimeEngineHost) != 72);
    QEMU_BUILD_BUG_ON(sizeof(CrimeTriangleOutput) != 20);
    QEMU_BUILD_BUG_ON(sizeof(CrimeRenderPixel) != 72);
    QEMU_BUILD_BUG_ON(offsetof(CrimeRenderPixel, destination_id) != 24);
    QEMU_BUILD_BUG_ON(offsetof(CrimeRenderPixel, mask) != 32);
    QEMU_BUILD_BUG_ON(offsetof(CrimeRenderPixel, x) != 40);
    QEMU_BUILD_BUG_ON(offsetof(CrimeRenderPixel, sz_address) != 48);
    QEMU_BUILD_BUG_ON(offsetof(CrimeRenderPixel, sz_value) != 64);
    QEMU_BUILD_BUG_ON(CRIME_NOTE_HEALTHY_MEMORY != 0 ||
                      CRIME_NOTE_LINEAR_CLEAR_SUPPRESSED != 1 ||
                      CRIME_NOTE_GL_TRANSFER_RESERVED != 2 ||
                      CRIME_NOTE_FRAGMENTS_SUPPRESSED != 4 ||
                      CRIME_NOTE_TRIANGLE_UNSTIPPLED != 12 ||
                      CRIME_NOTE_CLIP_PLANE_UNMAPPED != 13 ||
                      CRIME_NOTE_AA_LINE_WIDTH != 14);

    switch (sgi_crime_mte_commit(&s->transfer, s->render.tlb,
                                 &s->healthy_memory_reported,
                                 s->legacy_software, index, value, s->host,
                                 &reason)) {
    case CRIME_OUTCOME_SKIP:
        crime_render_skip(s, offset, reason, s->render.parameter, value, 4, 0);
        /* fall through */
    case CRIME_OUTCOME_OK:
        return MEMTX_OK;
    case CRIME_OUTCOME_STOP:
        return crime_transfer_fail(s, offset, reason);
    case CRIME_OUTCOME_DECLINED:
        break;
    }
    g_assert_not_reached();
}

/* One log line per register, direction and width. */
static void crime_access_skip(CrimeEngine *s, hwaddr offset,
                              const char *reason, uint64_t value,
                              unsigned size)
{
    crime_render_skip(s, offset, reason, s->render.parameter, value, size,
                      offset * 16 + size);
}

static bool crime_renderer_touches(hwaddr offset, unsigned size,
                                    hwaddr start, unsigned length)
{
    return offset < start + length && start < offset + size;
}

/* The admitted state is sparse; padding is not another writable register. */
typedef struct CrimeRenderRegister {
    unsigned offset;
    unsigned size;
    bool readable;
    bool native_only;
} CrimeRenderRegister;

static const CrimeRenderRegister crime_render_registers[] = {
    { RE_REG(BUFMODE_SRC), 4, true }, { RE_REG(BUFMODE_DST), 4, true },
    { RE_REG(CLIPMODE), 4, true }, { RE_REG(DRAWMODE), 4, true },
    { RE_ELEM(SCRMASK, 0), 8, true }, { RE_ELEM(SCRMASK, 1), 8, true },
    { RE_ELEM(SCRMASK, 2), 8, true },
    { RE_ELEM(SCRMASK, 3), 8, true }, { RE_ELEM(SCRMASK, 4), 8, true },
    { RE_REG(SCISSOR), 8, true },
    { RE_REG(WINOFFSET_SRC), 4, true }, { RE_REG(WINOFFSET_DST), 4, true },
    { RE_REG(PRIMITIVE), 4, false }, { RE_ELEM(VERTEX_X, 0), 4, false },
    { RE_ELEM(VERTEX_X, 1), 4, false },
    { RE_ELEM(VERTEX_X, 2), 4, false }, { RE_REG(XFER_SRC_ADDR), 4, false },
    { RE_REG(XFER_SRC_XSTEP), 4, false }, { RE_REG(XFER_SRC_YSTEP), 4, false },
    { RE_REG(XFER_DST_ADDR), 4, false }, { RE_REG(XFER_DST_STRIDE), 4, false },
    { RE_REG(STIPPLE_MODE), 4, true }, { RE_REG(STIPPLE_PATTERN), 4, true },
    { RE_REG(FG_COLOR), 4, false }, { RE_REG(BG_COLOR), 4, true },
    { RE_REG(LOGICOP), 4, true }, { RE_REG(COLORMASK), 4, true },
    /* Parameter retention does not admit additional START commands. */
    { RE_ELEM(VERTEX_GL, 0), 4, false, true },
    { RE_ELEM(VERTEX_GL, 1), 4, false, true },
    { RE_ELEM(VERTEX_GL, 2), 4, false, true },
    { RE_ELEM(VERTEX_GL, 3), 4, false, true },
    { RE_ELEM(VERTEX_GL, 4), 4, false, true },
    { RE_ELEM(VERTEX_GL, 5), 4, false, true },
    { RE_ELEM(SHADE_START, 0), 4, false, true },
    { RE_ELEM(SHADE_START, 1), 4, false, true },
    { RE_ELEM(SHADE_START, 2), 4, false, true },
    { RE_ELEM(SHADE_START, 3), 4, false, true },
    { RE_REG(SHADE_DRDX), 4, false, true },
    { RE_REG(SHADE_DGDX), 4, false, true },
    { RE_REG(SHADE_DRDY), 4, false, true },
    { RE_REG(SHADE_DGDY), 4, false, true },
    { RE_REG(SHADE_DBDX), 4, false, true },
    { RE_REG(SHADE_DADX), 4, false, true },
    { RE_REG(SHADE_DBDY), 4, false, true },
    { RE_REG(SHADE_DADY), 4, false, true },
    { RE_REG(TEX_MODE), 4, true, true }, { RE_REG(TEX_FORMAT), 8, true, true },
    { RE_REG(TEX_SQS), 8, false, true }, { RE_REG(TEX_TQS), 8, false, true },
    { RE_REG(TEX_QS), 4, false, true },
    { RE_REG(TEX_STFLAGS), 4, false, true },
    { RE_REG(TEX_DSQDX), 8, false, true },
    { RE_REG(TEX_DSQDY), 8, false, true },
    { RE_REG(TEX_DTQDX), 8, false, true },
    { RE_REG(TEX_DTQDY), 8, false, true },
    { RE_REG(TEX_DQDX), 4, false, true },
    { RE_REG(TEX_DQDY), 4, false, true },
    { RE_REG(TEX_BORDER), 4, true, true },
    { RE_REG(TEX_ENVCOLOR), 4, true, true },
    { RE_REG(FOG_COLOR), 4, true, true },
    { RE_REG(FOG_FS), 4, false, true }, { RE_REG(FOG_DFDX), 4, false, true },
    { RE_REG(FOG_DFDY), 4, false, true }, { RE_REG(AA_LINE), 4, false, true },
    { RE_REG(AA_COV), 4, false, true }, { RE_REG(ALPHATEST), 4, true, true },
    { RE_REG(BLEND_COLOR), 4, true, true },
    { RE_REG(BLEND_FUNC), 4, true, true },
    { RE_REG(DEPTH_FUNC), 4, true, true },
    { RE_REG(DEPTH_ZS), 8, false, true },
    { RE_REG(DEPTH_DZDX), 8, false, true },
    { RE_REG(DEPTH_DZDY), 8, false, true },
    { RE_REG(STENCIL_MODE), 4, true, true },
    { RE_REG(STENCIL_MASK), 4, true, true },
};

static const CrimeRenderRegister *crime_render_register(unsigned offset)
{
    for (unsigned i = 0; i < ARRAY_SIZE(crime_render_registers); i++) {
        if (crime_render_registers[i].offset == offset) {
            return &crime_render_registers[i];
        }
    }
    return NULL;
}

bool crime_engine_register(unsigned offset, unsigned *size)
{
    const CrimeRenderRegister *reg = crime_render_register(offset);

    if (reg) {
        *size = reg->size;
    }
    return reg;
}

static bool crime_render_texture_start(unsigned offset)
{
    switch (offset) {
    case 0x120: case 0x128: case 0x130:
    case 0x138: case 0x140: case 0x148: case 0x150:
    case 0x158: case 0x15c:
        return true;
    default:
        return false;
    }
}

bool crime_engine_tlb_access(hwaddr offset, unsigned size)
{
    return crime_renderer_touches(offset, size, CRIME_RENDER_TLB, 0x800);
}

static bool crime_render_state_access(hwaddr offset, unsigned size)
{
    if (crime_engine_tlb_access(offset, size)) {
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(crime_render_registers); i++) {
        const CrimeRenderRegister *reg = &crime_render_registers[i];

        if (crime_renderer_touches(offset, size,
                                   CRIME_RENDER_REGS + reg->offset,
                                   reg->size)) {
            return true;
        }
    }
    return false;
}

static MemTxResult crime_render_de_commit(CrimeEngine *s, hwaddr offset,
                                           unsigned index, uint64_t value,
                                           unsigned words,
                                           unsigned access_size)
{
    uint64_t p[128];
    uint32_t draw;
    bool copy;
    const char *reason = NULL;

    memcpy(p, s->render.parameter, sizeof(p));
    if (words) {
        p[index] = words == 2 ? value >> 32 : value;
    }
    if (words == 2) {
        p[index + 1] = (uint32_t)value;
    }
    draw = p[RE_PARAM(DRAWMODE)];
    copy = draw & R_CRIME_RE_DRAWMODE_PIXEL_XFER_MASK;
    for (unsigned role = 0; role < 2; role++) {
        uint32_t raw = p[role ? RE_PARAM(BUFMODE_DST) :
                             RE_PARAM(BUFMODE_SRC)];
        uint32_t ignored = raw & ~(uint32_t)CRIME_BUFMODE_FIELDS;

        if ((role || copy) && ignored &&
            !(s->render_mode_reported & (1U << role))) {
            crime_note(s, CRIME_NOTE_MODE_RESERVED, role, raw, ignored);
            s->render_mode_reported |= 1U << role;
        }
    }
    switch (sgi_crime_render_commit(s->render.tlb, s->transfer.tlb,
                                    s->render.texture, s->transfer.clip,
                                    s->legacy_software, p, index, words,
                                    s->host, &reason)) {
    case CRIME_OUTCOME_SKIP:
        crime_render_skip(s, offset, reason, p, value, access_size, 0);
        /* fall through */
    case CRIME_OUTCOME_OK:
        for (unsigned i = 0; i < words; i++) {
            s->render.parameter[index + i] = p[index + i];
        }
        return MEMTX_OK;
    case CRIME_OUTCOME_STOP:
        return crime_transfer_fail(s, offset, reason);
    case CRIME_OUTCOME_DECLINED:
        break;
    }
    /* The chain gives every command an owner. */
    g_assert_not_reached();
}

static uint64_t *crime_render_translation_word(CrimeEngine *s,
                                                 hwaddr offset)
{
    if (offset < CRIME_RENDER_TLB || offset >= 0x1001800) {
        return NULL;
    }
    if (offset < CRIME_TEXTURE_TLB) {
        return &s->render.tlb[(offset - CRIME_RENDER_TLB) / 8];
    }
    if (offset < CRIME_CLIP_TLB) {
        return &s->render.texture[(offset - CRIME_TEXTURE_TLB) / 8];
    }
    if (offset < CRIME_LINEAR_TLB) {
        return &s->transfer.clip[(offset - CRIME_CLIP_TLB) / 8];
    }
    return &s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8];
}

static MemTxResult crime_render_state_read(CrimeEngine *s, hwaddr offset,
                                            uint64_t *value, unsigned size)
{
    const CrimeRenderRegister *reg;
    uint64_t *word = crime_render_translation_word(s, offset);

    if (word && size == 8 && !(offset & 7)) {
        *value = *word;
        return MEMTX_OK;
    }
    reg = crime_render_register(offset - CRIME_RENDER_REGS);
    if (reg && reg->readable && size == reg->size) {
        *value = s->render.parameter[reg->offset / 4];
        return MEMTX_OK;
    }
    crime_access_skip(s, offset, "invalid renderer state read", 0, size);
    *value = 0;
    return MEMTX_OK;
}

static MemTxResult crime_render_state_write(CrimeEngine *s, hwaddr offset,
                                             uint64_t value, unsigned size)
{
    const CrimeRenderRegister *reg;
    uint64_t *word = crime_render_translation_word(s, offset);

    if (word && size == 8 && !(offset & 7)) {
        *word = value;
        return MEMTX_OK;
    }
    reg = crime_render_register(offset - CRIME_RENDER_REGS);
    if (reg && size == reg->size) {
        s->render.parameter[reg->offset / 4] = value;
        return MEMTX_OK;
    }
    if (reg && reg->size == 4 && size == 8 && !(offset & 7)) {
        unsigned index = reg->offset / 4;

        /* Selected big-endian transport policy, not silicon lane behavior. */
        switch (reg->offset) {
        case 0x000: case 0x008: case 0x010: case 0x018:
        case 0x050: case 0x058: case 0x060: case 0x078:
        case 0x0d0: case 0x0d8: case 0x1b0: case 0x1b8:
            s->render.parameter[index] = value >> 32;
            return MEMTX_OK;
        case 0x070:
        case 0x080: case 0x088: case 0x090:
        case 0x0e0: case 0x0e8: case 0x0f0: case 0x0f8:
        case 0x100: case 0x108: case 0x190:
        case 0x0a8:
        case 0x0c0: {
            const CrimeRenderRegister *second =
                crime_render_register(reg->offset + 4);

            if (!second || second->size != 4) {
                break;
            }
            /* Validate both members before publishing either logical word. */
            s->render.parameter[index] = value >> 32;
            s->render.parameter[second->offset / 4] = (uint32_t)value;
            return MEMTX_OK;
        }
        default:
            break;
        }
    }
    crime_access_skip(s, offset, "invalid renderer state write", value,
                      size);
    return MEMTX_OK;
}

static bool crime_renderer_must_stop(hwaddr offset, unsigned size, bool write)
{
    offset -= CRIME_RE_BASE;
    /* Bad setup must stop before a later command can use stale state. */
    return crime_renderer_touches(offset, size, A_CRIME_RE_TLB_CID, 0x20) ||
           crime_renderer_touches(offset, size, 0x1ee0, 0x20) ||
           crime_renderer_touches(offset, size, A_CRIME_RE_TLB_LIN_A, 0x100) ||
           crime_renderer_touches(offset, size, 0x2800, 0x800) ||
           crime_renderer_touches(offset, size, A_CRIME_MTE_MODE, 0x80) ||
           crime_renderer_touches(offset, size, 0x3800, 0x800) ||
           crime_renderer_touches(offset, size, A_CRIME_RE_STATUS, 0x1000) ||
           (write &&
            (crime_renderer_touches(offset, size, A_CRIME_RE_IB_CTL, 4) ||
             crime_renderer_touches(offset, size,
                                    A_CRIME_RE_PIXPIPE_NULL, 4) ||
             crime_renderer_touches(offset, size,
                                    A_CRIME_RE_PIXPIPE_FLUSH, 4)));
}

static MemTxResult crime_renderer_unsupported(CrimeEngine *s, hwaddr offset,
                                              unsigned size, bool write,
                                              uint64_t value)
{
    if (s->legacy_software && s->functional &&
        offset >= CRIME_RE_BASE && offset + size <= 0x1005000 &&
        (!crime_renderer_must_stop(offset, size, write) ||
         (!write && offset == MTE_ABS(NULL) && size == 4))) {
        if (write) {
            crime_note(s, CRIME_NOTE_RENDERER_WRITE_UNSUPPORTED, offset, size,
                       value);
        } else {
            crime_note(s, CRIME_NOTE_RENDERER_READ_UNSUPPORTED, offset, size,
                       0);
        }
    } else if (write) {
        crime_note(s, CRIME_NOTE_RENDERER_WRITE_REJECTED, offset, size,
                   value);
    }
    crime_access_skip(s, offset, write ?
                      "unsupported transfer register write" :
                      "unsupported transfer register read", value, size);
    return MEMTX_OK;
}

static MemTxResult crime_ifb_access(CrimeEngine *s, hwaddr offset,
                                    uint64_t *value, unsigned size, bool write)
{
    uint64_t *word;
    unsigned index;

    if ((size != 4 && size != 8) || (offset & (size - 1)) ||
        offset < CRIME_RE_BASE || offset + size > 0x1000400) {
        if (!write) {
            *value = 0;
        }
        return crime_renderer_unsupported(s, offset, size, write,
                                           write ? *value : 0);
    }
    index = (offset - CRIME_RE_BASE) / 8;
    word = index < 64 ? &s->render.ifb_data[index] :
                        &s->render.ifb_address[index - 64];
    if (write) {
        if (size == 8) {
            *word = *value;
        } else {
            unsigned shift = offset & 4 ? 0 : 32;
            uint64_t mask = (uint64_t)UINT32_MAX << shift;

            *word = (*word & ~mask) | ((uint64_t)(uint32_t)*value << shift);
        }
    } else {
        *value = size == 8 ? *word :
                 offset & 4 ? (uint32_t)*word : *word >> 32;
    }
    return MEMTX_OK;
}

static void crime_ifb_record(CrimeEngine *s, hwaddr offset,
                             uint64_t value, unsigned size)
{
    unsigned head = s->render.ifb_head;
    unsigned width = size == 8 ? 3 : offset & 4 ? 1 : 2;
    uint32_t header = ((offset & 0x7f8) >> 3) |
                      (((offset >> 12) & 7) << 8) | (width << 11) |
                      (!!(offset & 0x800) << 13);

    g_assert(size == 4 || size == 8);
    s->render.ifb_data[head] = size == 8 ? value :
        (uint64_t)(uint32_t)value << (offset & 4 ? 0 : 32);
    s->render.ifb_address[head] = (uint64_t)header << 32;
    s->render.ifb_head = (head + 1) & 63;
}

static MemTxResult crime_transfer_read(CrimeEngine *s, hwaddr offset,
                                       uint64_t *value, unsigned size)
{
    unsigned index;

    if (s->legacy_software &&
        crime_renderer_touches(offset, size, CRIME_RE_BASE, 0x400)) {
        return crime_ifb_access(s, offset, value, size, false);
    }
    if (s->legacy_software && offset == RE_ABS(IB_CTL) && size == 4) {
        crime_note(s, CRIME_NOTE_IFB_DIAGNOSTIC_READ, offset, size, 0);
        /* Bit 0 reads 1: IRIX derives "CRM revision C" from it. */
        *value = 1;
        return MEMTX_OK;
    }
    if (s->legacy_software && crime_render_state_access(offset, size)) {
        return crime_render_state_read(s, offset, value, size);
    }
    if (offset >= CRIME_LINEAR_TLB && offset < CRIME_LINEAR_TLB + 256 &&
        size == 8 && !(offset & 7)) {
        *value = s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8];
        return MEMTX_OK;
    }
    if (offset == CRIME_RENDER_STATUS && size == 4) {
        unsigned head = s->legacy_software ? s->render.ifb_head : 0;

        *value = CRIME_EMPTY_RENDER_STATUS | head | (head << 6) | (head << 12);
        return MEMTX_OK;
    }
    if (offset >= CRIME_TRANSFER && offset < CRIME_TRANSFER + 0x50 &&
        size == 4 &&
        crime_transfer_parameter(offset - CRIME_TRANSFER, &index) &&
        index != 6 && index != 7) {
        *value = s->transfer.parameter[index];
        return MEMTX_OK;
    }
    *value = 0;
    return crime_renderer_unsupported(s, offset, size, false, 0);
}

static MemTxResult crime_transfer_write(CrimeEngine *s, hwaddr offset,
                                        uint64_t value, unsigned size)
{
    unsigned index;

    if (s->legacy_software &&
        crime_renderer_touches(offset, size, CRIME_RE_BASE, 0x400)) {
        return crime_ifb_access(s, offset, &value, size, true);
    }
    if (s->legacy_software) {
        const CrimeRenderRegister *reg =
            crime_render_register(offset - 0x1002800);
        bool starts = reg && (!reg->native_only ||
            (reg->offset >= 0xe0 && reg->offset <= 0x10c) ||
            (reg->offset >= 0x1c0 && reg->offset <= 0x1e8) ||
            reg->offset == 0x190 || reg->offset == 0x194 ||
            crime_render_texture_start(reg->offset));

        if (offset == RE_ABS(IB_CTL) && size == 4) {
            crime_note(s, CRIME_NOTE_IFB_CONTROL_WRITE, offset, size, value);
            return MEMTX_OK;
        }
        if (offset == RE_ABS(IB_RESET) && size == 4 && !value) {
            /*
             * Guest init and error recovery write zero here (a reset, inferred);
             * nothing is queued, so it has no effect.
             */
            crime_note(s, CRIME_NOTE_ZERO_WRITE_NOOP, offset, 0, 0);
            return MEMTX_OK;
        }
        if (offset == MTE_ABS(STIPPLEMASK) && size == 4) {
            s->transfer.parameter[2] = value;
            return MEMTX_OK;
        }
        if (offset == CRIME_RENDER_STATUS + 8 && size == 4) {
            crime_note(s, CRIME_NOTE_STATUS_BANK_WRITE, offset, size, value);
            return MEMTX_OK;
        }
        if (crime_render_state_access(offset, size)) {
            return crime_render_state_write(s, offset, value, size);
        }
        if (reg && reg->offset >= 0x080 && reg->offset <= 0x094 &&
            (size == 4 || (size == 8 && !(offset & 7)))) {
            const uint64_t *p = s->render.parameter;
            unsigned opcode = p[RE_PARAM(PRIMITIVE)] >>
                                R_CRIME_RE_PRIMITIVE_OP_SHIFT;
            unsigned source_bank = FIELD_EX64(p[RE_PARAM(BUFMODE_SRC)],
                                              CRIME_RE_BUFMODE, BUF_TYPE);
            /* Drivers start any GL primitive from a vertex register. */
            bool gl = (p[RE_PARAM(DRAWMODE)] &
                       (R_CRIME_RE_DRAWMODE_GL_MASK |
                        R_CRIME_RE_DRAWMODE_PIXEL_XFER_MASK)) ==
                      R_CRIME_RE_DRAWMODE_GL_MASK;
            bool upload = opcode == CRIME_RE_PRIMITIVE_OP_RECT &&
                (p[RE_PARAM(DRAWMODE)] & CRIME_DRAW_UPLOAD) ==
                CRIME_DRAW_UPLOAD &&
                (source_bank == CRIME_RE_BUFMODE_BUF_TYPE_LIN_A ||
                 source_bank == CRIME_RE_BUFMODE_BUF_TYPE_LIN_B);

            if (gl || upload) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, size / 4, size);
            }
        }
        if (starts) {
            bool paired = size == 8 &&
                (reg->offset == 0x070 || reg->offset == 0x0a8 ||
                 reg->offset == 0x0c0 || reg->offset == 0x190);

            if (size == reg->size || paired) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, paired ? 2 : 1, size);
            }
        }
        if (reg && !starts) {
            /* Our choice: store it like a plain write and start nothing. */
            crime_access_skip(s, offset, "unsupported transfer register write",
                              value, size);
            return crime_render_state_write(s, offset - 0x800, value, size);
        }
        if (size == 4) {
            if (offset == RE_ABS(PIXPIPE_NULL) ||
                offset == MTE_ABS(NULL) ||
                ((!value) && (offset == RE_ABS(PIXPIPE_FLUSH) ||
                              offset == MTE_ABS(FLUSH)))) {
                return MEMTX_OK;
            }
            if (offset == 0x10029f0) {
                return crime_render_de_commit(s, offset, 0, value, 0, size);
            }
            if (offset == CRIME_TRANSFER + 0x870) {
                return crime_transfer_commit(s, offset,
                                               CRIME_TRANSFER_PARAMETERS, 0);
            }
            if (offset == CRIME_TRANSFER + 0x810) {
                uint32_t mode = s->transfer.parameter[0];

                if ((mode & 0x800) || ((mode >> 2) & 7) >= 3) {
                    crime_render_skip(s, offset,
                                      "stipple START requires tiled clear",
                                      s->render.parameter, value, size, 0);
                    s->transfer.parameter[2] = value;
                    return MEMTX_OK;
                }
                return crime_transfer_commit(s, offset, 2, value);
            }
            if (offset >= CRIME_TRANSFER + 0x800 &&
                offset < CRIME_TRANSFER + 0x850 &&
                crime_transfer_parameter(offset - CRIME_TRANSFER - 0x800,
                                           &index)) {
                return crime_transfer_commit(s, offset, index, value);
            }
        }
    }
    if (offset >= CRIME_LINEAR_TLB && offset < CRIME_LINEAR_TLB + 256 &&
        size == 8 && !(offset & 7)) {
        s->transfer.tlb[(offset - CRIME_LINEAR_TLB) / 8] = value;
        return MEMTX_OK;
    }
    if ((offset == CRIME_TRANSFER + 0x800 ||
         offset == CRIME_TRANSFER + 0x838) && size == 4) {
        index = (offset - CRIME_TRANSFER - 0x800) / 8;
        return crime_transfer_commit(s, offset, index, value);
    }
    if (offset >= CRIME_TRANSFER && offset < CRIME_TRANSFER + 0x50 &&
        size == 4 &&
        crime_transfer_parameter(offset - CRIME_TRANSFER, &index)) {
        s->transfer.parameter[index] = value;
        return MEMTX_OK;
    }
    return crime_renderer_unsupported(s, offset, size, true, value);
}

static void crime_engine_enter(CrimeEngine *s, const CrimeEngineHost *host,
                               CrimeRefusal *refusal)
{
    refusal->reason = NULL;
    refusal->skipped = false;
    s->host = host;
    s->refusal = refusal;
}

static void crime_engine_leave(CrimeEngine *s)
{
    s->host = NULL;
    s->refusal = NULL;
}

MemTxResult crime_engine_read(CrimeEngine *s, const CrimeEngineHost *host,
                              hwaddr offset, uint64_t *value, unsigned size,
                              CrimeRefusal *refusal)
{
    MemTxResult result;

    crime_engine_enter(s, host, refusal);
    result = crime_transfer_read(s, offset, value, size);
    crime_engine_leave(s);
    return result;
}

MemTxResult crime_engine_write(CrimeEngine *s, const CrimeEngineHost *host,
                               hwaddr offset, uint64_t value, unsigned size,
                               CrimeRefusal *refusal)
{
    MemTxResult result;

    crime_engine_enter(s, host, refusal);
    result = crime_transfer_write(s, offset, value, size);
    if (result == MEMTX_OK && s->legacy_software &&
        (size == 4 || size == 8) && !(offset & (size - 1)) &&
        offset >= CRIME_RENDER_TLB &&
        offset < CRIME_RENDER_STATUS) {
        crime_ifb_record(s, offset - 0x1000000, value, size);
    }
    crime_engine_leave(s);
    return result;
}

void crime_engine_reset(CrimeEngine *s)
{
    memset(&s->transfer, 0, sizeof(s->transfer));
    memset(&s->render, 0, sizeof(s->render));
    s->healthy_memory_reported = false;
    s->clip_unmapped_reported = false;
    s->skip_count = 0;
    s->render_mode_reported = 0;
    s->note_count = 0;
}

void crime_engine_drain(CrimeEngine *s, const CrimeEngineHost *host,
                        CrimeDrainReason reason)
{
    /* Nothing to finish: every START has completed by the time it returns. */
}
