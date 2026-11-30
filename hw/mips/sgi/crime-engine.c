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

#define CRIME_CLIP_TLB 0x10016e0
#define CRIME_LINEAR_TLB 0x1001700
#define CRIME_TRANSFER 0x1003000
#define CRIME_TRANSFER_PARAMETERS 10

static MemTxResult crime_transfer_fail(CrimeEngine *s, hwaddr offset,
                                       const char *reason)
{
    s->refusal->reason = reason;
    s->refusal->dump = false;
    s->refusal->offset = offset;
    return MEMTX_ERROR;
}

static void crime_note(CrimeEngine *s, CrimeNote note, uint64_t a, uint64_t b,
                       uint64_t c)
{
    s->host->note(s->host->opaque, note, a, b, c);
}

static bool crime_transfer_parameter(unsigned offset, unsigned *index)
{
    switch (offset) {
    case 0x00: case 0x08: case 0x18: case 0x20: case 0x28:
    case 0x30: case 0x38: case 0x40: case 0x48:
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
    QEMU_BUILD_BUG_ON(sizeof(CrimeEngineHost) != 40);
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
                      CRIME_NOTE_FRAGMENTS_SUPPRESSED != 4);

    if (sgi_crime_mte_commit(&s->transfer, s->render.tlb,
                             &s->healthy_memory_reported, s->legacy_software,
                             index, value, s->host, &reason) ==
        CRIME_OUTCOME_OK) {
        return MEMTX_OK;
    }
    return crime_transfer_fail(s, offset, reason);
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
    { 0x000, 4, true }, { 0x008, 4, true },
    { 0x010, 4, true }, { 0x018, 4, true },
    { 0x020, 8, true }, { 0x028, 8, true }, { 0x030, 8, true },
    { 0x038, 8, true }, { 0x040, 8, true }, { 0x048, 8, true },
    { 0x050, 4, true }, { 0x058, 4, true },
    { 0x060, 4, false }, { 0x070, 4, false }, { 0x074, 4, false },
    { 0x078, 4, false }, { 0x0a0, 4, false },
    { 0x0a8, 4, false }, { 0x0ac, 4, false },
    { 0x0b0, 4, false }, { 0x0b4, 4, false },
    { 0x0c0, 4, true }, { 0x0c4, 4, true },
    { 0x0d0, 4, false }, { 0x0d8, 4, true },
    { 0x1b0, 4, true }, { 0x1b8, 4, true },
    /* Parameter retention does not admit additional START commands. */
    { 0x080, 4, false, true }, { 0x084, 4, false, true },
    { 0x088, 4, false, true }, { 0x08c, 4, false, true },
    { 0x090, 4, false, true }, { 0x094, 4, false, true },
    { 0x0e0, 4, false, true }, { 0x0e4, 4, false, true },
    { 0x0e8, 4, false, true }, { 0x0ec, 4, false, true },
    { 0x0f0, 4, false, true }, { 0x0f4, 4, false, true },
    { 0x0f8, 4, false, true }, { 0x0fc, 4, false, true },
    { 0x100, 4, false, true }, { 0x104, 4, false, true },
    { 0x108, 4, false, true }, { 0x10c, 4, false, true },
    { 0x110, 4, true, true }, { 0x118, 8, true, true },
    { 0x120, 8, false, true }, { 0x128, 8, false, true },
    { 0x130, 4, false, true }, { 0x134, 4, false, true },
    { 0x138, 8, false, true },
    { 0x140, 8, false, true }, { 0x148, 8, false, true },
    { 0x150, 8, false, true }, { 0x158, 4, false, true },
    { 0x15c, 4, false, true }, { 0x160, 4, true, true },
    { 0x168, 4, true, true }, { 0x170, 4, true, true },
    { 0x178, 4, false, true }, { 0x180, 4, false, true },
    { 0x188, 4, false, true }, { 0x190, 4, false, true },
    { 0x194, 4, false, true }, { 0x198, 4, true, true },
    { 0x1a0, 4, true, true }, { 0x1a8, 4, true, true },
    { 0x1c0, 4, true, true }, { 0x1c8, 8, false, true },
    { 0x1d0, 8, false, true }, { 0x1d8, 8, false, true },
    { 0x1e0, 4, true, true }, { 0x1e8, 4, true, true },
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

static bool crime_render_state_access(hwaddr offset, unsigned size)
{
    if (crime_renderer_touches(offset, size, 0x1001000, 0x800)) {
        return true;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(crime_render_registers); i++) {
        const CrimeRenderRegister *reg = &crime_render_registers[i];

        if (crime_renderer_touches(offset, size, 0x1002000 + reg->offset,
                                    reg->size)) {
            return true;
        }
    }
    return false;
}

static MemTxResult crime_render_fail(CrimeEngine *s, hwaddr offset,
                                     const char *reason, const uint64_t *p,
                                     uint64_t value, unsigned access_size)
{
    s->refusal->reason = reason;
    s->refusal->dump = true;
    s->refusal->offset = offset;
    s->refusal->value = value;
    s->refusal->size = access_size;
    memcpy(s->refusal->params, p, sizeof(s->refusal->params));
    return MEMTX_ERROR;
}

bool crime_engine_line_coverage(const CrimeEngine *s, int x, int y,
                                uint64_t *bits)
{
    return s->legacy_software && s->functional &&
           sgi_crime_aa_line_area(s->render.parameter, x, y, bits);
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
    draw = p[0x18 / 4];
    copy = draw & 0x200000;
    for (unsigned role = 0; role < 2; role++) {
        uint32_t raw = p[role ? 8 / 4 : 0];
        uint32_t ignored = raw & 0xffffe000U;

        if ((role || copy) && ignored &&
            !(s->render_mode_reported & (1U << role))) {
            crime_note(s, CRIME_NOTE_MODE_RESERVED, role, raw, ignored);
            s->render_mode_reported |= 1U << role;
        }
    }
    switch (sgi_crime_render_commit(s->render.tlb, s->transfer.tlb,
                                    s->render.texture, s->legacy_software,
                                    p, index, words, s->host, &reason)) {
    case CRIME_OUTCOME_OK:
        for (unsigned i = 0; i < words; i++) {
            s->render.parameter[index + i] = p[index + i];
        }
        return MEMTX_OK;
    case CRIME_OUTCOME_STOP:
        return crime_transfer_fail(s, offset, reason);
    case CRIME_OUTCOME_STOP_DUMP:
        return crime_render_fail(s, offset, reason, p, value, access_size);
    case CRIME_OUTCOME_DECLINED:
        break;
    }
    /* The chain gives every command an owner. */
    g_assert_not_reached();
}

static uint64_t *crime_render_translation_word(CrimeEngine *s,
                                                 hwaddr offset)
{
    if (offset < 0x1001000 || offset >= 0x1001800) {
        return NULL;
    }
    if (offset < 0x1001600) {
        return &s->render.tlb[(offset - 0x1001000) / 8];
    }
    if (offset < 0x10016e0) {
        return &s->render.texture[(offset - 0x1001600) / 8];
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
    reg = crime_render_register(offset - 0x1002000);
    if (reg && reg->readable && size == reg->size) {
        *value = s->render.parameter[reg->offset / 4];
        return MEMTX_OK;
    }
    return crime_transfer_fail(s, offset, "invalid renderer state read");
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
    reg = crime_render_register(offset - 0x1002000);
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
    return crime_transfer_fail(s, offset, "invalid renderer state write");
}

static bool crime_renderer_must_stop(hwaddr offset, unsigned size, bool write)
{
    offset -= 0x1000000;
    /* Bad setup must stop before a later command can use stale state. */
    return crime_renderer_touches(offset, size, 0x16e0, 0x20) ||
           crime_renderer_touches(offset, size, 0x1ee0, 0x20) ||
           crime_renderer_touches(offset, size, 0x1700, 0x100) ||
           crime_renderer_touches(offset, size, 0x2800, 0x800) ||
           crime_renderer_touches(offset, size, 0x3000, 0x80) ||
           crime_renderer_touches(offset, size, 0x3800, 0x800) ||
           crime_renderer_touches(offset, size, 0x4000, 0x1000) ||
           (write &&
            (crime_renderer_touches(offset, size, 0x400, 4) ||
             crime_renderer_touches(offset, size, 0x21f0, 4) ||
             crime_renderer_touches(offset, size, 0x21f8, 4)));
}

static MemTxResult crime_renderer_unsupported(CrimeEngine *s, hwaddr offset,
                                              unsigned size, bool write,
                                              uint64_t value)
{
    if (s->legacy_software && s->functional &&
        offset >= 0x1000000 && offset + size <= 0x1005000 &&
        (!crime_renderer_must_stop(offset, size, write) ||
         (!write && offset == CRIME_TRANSFER + 0x70 && size == 4))) {
        if (write) {
            crime_note(s, CRIME_NOTE_RENDERER_WRITE_UNSUPPORTED, offset, size,
                       value);
        } else {
            crime_note(s, CRIME_NOTE_RENDERER_READ_UNSUPPORTED, offset, size,
                       0);
        }
        return MEMTX_ERROR;
    }
    if (write) {
        crime_note(s, CRIME_NOTE_RENDERER_WRITE_REJECTED, offset, size,
                   value);
    }
    return crime_transfer_fail(s, offset, write ?
                               "unsupported transfer register write" :
                               "unsupported transfer register read");
}

static MemTxResult crime_ifb_access(CrimeEngine *s, hwaddr offset,
                                    uint64_t *value, unsigned size, bool write)
{
    uint64_t *word;
    unsigned index;

    if ((size != 4 && size != 8) || (offset & (size - 1)) ||
        offset < 0x1000000 || offset + size > 0x1000400) {
        return crime_renderer_unsupported(s, offset, size, write,
                                           write ? *value : 0);
    }
    index = (offset - 0x1000000) / 8;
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
        crime_renderer_touches(offset, size, 0x1000000, 0x400)) {
        return crime_ifb_access(s, offset, value, size, false);
    }
    if (s->legacy_software && offset == 0x1000400 && size == 4) {
        crime_note(s, CRIME_NOTE_IFB_DIAGNOSTIC_READ, offset, size, 0);
        *value = 0;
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
    return crime_renderer_unsupported(s, offset, size, false, 0);
}

static MemTxResult crime_transfer_write(CrimeEngine *s, hwaddr offset,
                                        uint64_t value, unsigned size)
{
    unsigned index;

    if (s->legacy_software &&
        crime_renderer_touches(offset, size, 0x1000000, 0x400)) {
        return crime_ifb_access(s, offset, &value, size, true);
    }
    if (s->legacy_software) {
        const CrimeRenderRegister *reg =
            crime_render_register(offset - 0x1002800);

        if (offset == 0x1000400 && size == 4) {
            crime_note(s, CRIME_NOTE_IFB_CONTROL_WRITE, offset, size, value);
            return MEMTX_OK;
        }
        if (offset == 0x1000408 && size == 4 && !value) {
            /*
             * Guest init and error recovery write zero here (a reset, inferred);
             * nothing is queued, so it has no effect.
             */
            crime_note(s, CRIME_NOTE_ZERO_WRITE_NOOP, offset, 0, 0);
            return MEMTX_OK;
        }
        if (offset == CRIME_TRANSFER + 0x10 && size == 4) {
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
            unsigned opcode = p[0x60 / 4] >> 24;
            unsigned source_bank = (p[0] >> 10) & 7;
            bool point = !opcode && (p[0x18 / 4] & 0x400000);
            bool upload = opcode == 3 &&
                (p[0x18 / 4] & 0x600000) == 0x600000 &&
                (source_bank == 4 || source_bank == 5);

            if (point || upload) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, size / 4, size);
            }
        }
        if (reg && (!reg->native_only ||
                    (reg->offset >= 0xe0 && reg->offset <= 0x10c) ||
                    (reg->offset >= 0x1c0 && reg->offset <= 0x1e8) ||
                    reg->offset == 0x190 || reg->offset == 0x194 ||
                    crime_render_texture_start(reg->offset))) {
            bool paired = size == 8 &&
                (reg->offset == 0x070 || reg->offset == 0x0a8 ||
                 reg->offset == 0x0c0 || reg->offset == 0x190);

            if (size == reg->size || paired) {
                return crime_render_de_commit(s, offset, reg->offset / 4,
                                               value, paired ? 2 : 1, size);
            }
        }
        if (size == 4) {
            if (offset == 0x10021f0 || offset == CRIME_TRANSFER + 0x70 ||
                ((!value) && (offset == 0x10021f8 ||
                              offset == CRIME_TRANSFER + 0x78))) {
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
                    return crime_transfer_fail(s, offset,
                                               "stipple START requires tiled clear");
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
    refusal->dump = false;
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
        offset >= 0x1001000 && offset < 0x1004000) {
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
    s->render_mode_reported = 0;
}
