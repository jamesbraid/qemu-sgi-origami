/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Lithium audio engine: host control, the codec port and plain storage.
 *
 * Every register is rated in docs/system/i386/sgi/lithium.rst. No samples
 * move and there is no host audio output.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "migration/vmstate.h"
#include "hw/core/resettable.h"
#include "sgi-lithium.h"

#define AUDIO_PAGE 0x1000
#define WINDOW_SIZE (16 * KiB)
#define REGS_SPAN 0x310
#define CODEC_REGS 128

#define R_HOST 0x00
#define R_CODEC_CMD 0x18
#define R_CODEC_DATA 0x1c
#define R_IN_CTL 0x104
#define R_OUT_CTL 0x110
#define HOST_LINK_ENABLE BIT(14)
#define HOST_READY BIT(0)
#define HOST_NO_BITS (BIT(1) | BIT(2))      /* codec absent, link failed */
#define CODEC_READ BIT(7)
#define CODEC_BUSY BIT(15)
#define CTL_ENABLE BIT(27)
#define CTL_POINTERS 0xffff

struct SGILithiumAudioState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    MemoryRegion silence_mr;
    MemoryRegion words_mr;
    MemoryRegion window_mr;
    uint8_t regs[REGS_SPAN];
    uint8_t silence[4];     /* +0x500 of the second page */
    uint8_t words[8];       /* +0x98 and +0x9c of the third page */
    uint16_t codec[CODEC_REGS];
    bool busy;
};

static void audio_unimp(const char *what, hwaddr addr, unsigned size,
                        bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-lithium-audio: %s %s of %u bytes at 0x%"
                  HWADDR_PRIx " is not modelled\n", what,
                  write ? "write" : "read", size, addr);
}

static uint64_t load_bytes(const uint8_t *p, unsigned size)
{
    uint64_t val = 0;

    for (unsigned i = 0; i < size; i++) {
        val |= (uint64_t)p[i] << (8 * i);
    }
    return val;
}

static void store_bytes(uint8_t *p, unsigned size, uint64_t val)
{
    for (unsigned i = 0; i < size; i++) {
        p[i] = val >> (8 * i);
    }
}

static bool word_known(hwaddr base, hwaddr addr, unsigned size, hwaddr len)
{
    return addr >= base && addr + size <= base + len;
}

/* The registers of the first page that the page rates, as byte ranges. */
static bool regs_known(hwaddr off)
{
    return off < 4 || (off >= 0x10 && off < 0x20) ||
           (off >= 0x100 && off < 0x118) || (off >= 0x200 && off < 0x208) ||
           (off >= 0x300 && off < REGS_SPAN);
}

static uint32_t host_control(SGILithiumAudioState *s)
{
    uint32_t val = ldl_le_p(s->regs + R_HOST) & ~HOST_NO_BITS;

    return val | (val & HOST_LINK_ENABLE ? HOST_READY : 0);
}

static uint64_t regs_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumAudioState *s = opaque;
    uint8_t bytes[4] = { };
    uint32_t word;
    hwaddr base = addr & ~3;

    for (unsigned i = 0; i < size; i++) {
        if (!regs_known(addr + i)) {
            audio_unimp("register", addr, size, false);
            return 0;
        }
    }
    memcpy(bytes, s->regs + base, 4);
    if (base == R_HOST) {
        stl_le_p(bytes, host_control(s));
    } else if (base == R_CODEC_CMD && s->busy) {
        stw_le_p(bytes, lduw_le_p(bytes) | CODEC_BUSY);
    }
    if (base >= R_CODEC_CMD && base <= R_CODEC_DATA) {
        s->busy = false;
    }
    word = ldl_le_p(bytes);
    return extract32(word, (addr & 3) * 8, size * 8);
}

static void regs_write(void *opaque, hwaddr addr, uint64_t val,
                       unsigned size)
{
    SGILithiumAudioState *s = opaque;

    for (unsigned i = 0; i < size; i++) {
        if (!regs_known(addr + i)) {
            audio_unimp("register", addr, size, true);
            return;
        }
    }
    store_bytes(s->regs + addr, size, val);
    if (addr >= R_CODEC_CMD && addr <= R_CODEC_DATA + 3) {
        s->busy = false;
    }
    if (addr <= R_CODEC_CMD && addr + size > R_CODEC_CMD) {
        unsigned reg = s->regs[R_CODEC_CMD] & (CODEC_REGS - 1);

        if (s->regs[R_CODEC_CMD] & CODEC_READ) {
            stw_le_p(s->regs + R_CODEC_DATA, s->codec[reg]);
        } else {
            s->codec[reg] = lduw_le_p(s->regs + R_CODEC_DATA);
        }
        s->busy = true;
    }
    if (size == 4 && (addr == R_IN_CTL || addr == R_OUT_CTL)) {
        /* A whole-word store of the control word sets both pointers to 0. */
        stl_le_p(s->regs + addr, (uint32_t)val & ~CTL_POINTERS);
        if (val & CTL_ENABLE) {
            audio_unimp("sample transfer of an enabled channel", addr, size,
                        true);
        }
    }
}

static const MemoryRegionOps regs_ops = {
    .read = regs_read,
    .write = regs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/* The words of the other two pages are stored and read back, nothing else. */
static uint64_t silence_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(0x500, addr, size, sizeof(s->silence))) {
        audio_unimp("silence page", addr, size, false);
        return 0;
    }
    return load_bytes(s->silence + addr - 0x500, size);
}

static void silence_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(0x500, addr, size, sizeof(s->silence))) {
        audio_unimp("silence page", addr, size, true);
        return;
    }
    store_bytes(s->silence + addr - 0x500, size, val);
}

static uint64_t words_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(0x98, addr, size, sizeof(s->words))) {
        audio_unimp("third page", addr, size, false);
        return 0;
    }
    return load_bytes(s->words + addr - 0x98, size);
}

static void words_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(0x98, addr, size, sizeof(s->words))) {
        audio_unimp("third page", addr, size, true);
        return;
    }
    store_bytes(s->words + addr - 0x98, size, val);
}

static const MemoryRegionOps silence_ops = {
    .read = silence_read,
    .write = silence_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static const MemoryRegionOps words_ops = {
    .read = words_read,
    .write = words_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void audio_reset_hold(Object *obj, ResetType type)
{
    SGILithiumAudioState *s = SGI_LITHIUM_AUDIO(obj);

    memset(s->regs, 0, sizeof(s->regs));
    memset(s->silence, 0, sizeof(s->silence));
    memset(s->words, 0, sizeof(s->words));
    memset(s->codec, 0, sizeof(s->codec));
    s->busy = false;
}

static void audio_init(Object *obj)
{
    SGILithiumAudioState *s = SGI_LITHIUM_AUDIO(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->regs_mr, obj, &regs_ops, s,
                          "sgi-lithium-audio.regs", AUDIO_PAGE);
    memory_region_init_io(&s->silence_mr, obj, &silence_ops, s,
                          "sgi-lithium-audio.silence", AUDIO_PAGE);
    memory_region_init_io(&s->words_mr, obj, &words_ops, s,
                          "sgi-lithium-audio.words", AUDIO_PAGE);
    sysbus_init_mmio(sbd, &s->regs_mr);
    sysbus_init_mmio(sbd, &s->silence_mr);
    sysbus_init_mmio(sbd, &s->words_mr);
}

/* RAM registers a block by name, so it waits until the device is realized. */
static void audio_realize(DeviceState *dev, Error **errp)
{
    SGILithiumAudioState *s = SGI_LITHIUM_AUDIO(dev);

    if (!memory_region_init_ram(&s->window_mr, OBJECT(dev),
                                "sgi-lithium-audio.window", WINDOW_SIZE,
                                errp)) {
        return;
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->window_mr);
}

static const VMStateDescription audio_vmstate = {
    .name = "sgi-lithium-audio",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BUFFER(regs, SGILithiumAudioState),
        VMSTATE_BUFFER(silence, SGILithiumAudioState),
        VMSTATE_BUFFER(words, SGILithiumAudioState),
        VMSTATE_UINT16_ARRAY(codec, SGILithiumAudioState, CODEC_REGS),
        VMSTATE_BOOL(busy, SGILithiumAudioState),
        VMSTATE_END_OF_LIST()
    }
};

static void audio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Lithium audio engine";
    dc->realize = audio_realize;
    dc->vmsd = &audio_vmstate;
    rc->phases.hold = audio_reset_hold;
}

static const TypeInfo audio_type = {
    .name = TYPE_SGI_LITHIUM_AUDIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SGILithiumAudioState),
    .instance_init = audio_init,
    .class_init = audio_class_init,
};

static void audio_register_types(void)
{
    type_register_static(&audio_type);
}

type_init(audio_register_types)
