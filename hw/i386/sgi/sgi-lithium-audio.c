/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Lithium audio engine: the MMIO pages, guest memory and the host voice.
 *
 * Every register is rated in docs/system/i386/sgi/lithium.rst. The codec
 * link, the DMA rings, the time counter and the interrupt status are in
 * rust/hw/i386/sgi-lithium-audio, which sees only the virtual clock.
 */

#include "qemu/osdep.h"
#include "qemu/audio.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "migration/vmstate.h"
#include "system/memory.h"
#include "hw/core/registerfields.h"
#include "hw/core/resettable.h"
#include "sgi-lithium.h"
#include "sgi-lithium-audio.h"
#include "lithium.h"

/* Not in the generated file. */
#define AUDIO_PAGE 0x1000

#define REGS_SPAN (A_LITHIUM_AUDIO2_MSC + 4)
#define CTL_ENABLE R_LITHIUM_COMM2_CTL_DMA_ENABLE_MASK
#define RING_MAX (8 * KiB)
#define TICK_NS (1 * SCALE_MS)
#define FIFO_MAX (64 * KiB)
/* The host delivers in bursts: record after this much, keep this much. */
#define IN_PREFILL_MS 20
#define IN_KEEP_MS 40

struct SGILithiumAudioState {
    SysBusDevice parent_obj;

    MemoryRegion regs_mr;
    MemoryRegion silence_mr;
    MemoryRegion words_mr;
    MemoryRegion window_mr;
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    qemu_irq irq;
    AudioBackend *audio_be;
    SWVoiceOut *voice;
    uint32_t voice_rate;
    SWVoiceIn *voice_in;
    uint32_t voice_in_rate;
    bool in_failed, in_warned, in_primed;
    QEMUTimer *timer;
    SGILithiumAudioCore core;
    /* The clock when the state was saved, so a restore can re-base times. */
    int64_t save_now;
    /* Both words are write-only in the definitions; kept readable here. */
    uint8_t silence[4];     /* silence_word, on the second page */
    uint8_t words[LITHIUM_DMA_POINTER_COPY_COUNT *
                  LITHIUM_DMA_POINTER_COPY_STRIDE];     /* third page */
    /* Samples waiting for the host voice; not migrated. */
    uint8_t fifo[FIFO_MAX];
    uint32_t fifo_len;
    /* 16-bit stereo frames from the host, waiting for the input ring. */
    uint8_t in_fifo[FIFO_MAX];
    uint32_t in_len;
    uint8_t ring[RING_MAX];
    uint8_t pcm[RING_MAX * 4];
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
    return off < A_LITHIUM_HOST_CTL + 4 ||
           (off >= A_LITHIUM_INTR_STATUS && off < A_LITHIUM_CODEC_DATA + 4) ||
           (off >= A_LITHIUM_COMM1_BASE && off < A_LITHIUM_COMM2_CFG + 4) ||
           (off >= A_LITHIUM_UST_LOW && off < A_LITHIUM_UST_HIGH + 4) ||
           (off >= A_LITHIUM_AUDIO1_UST && off < REGS_SPAN);
}

static int64_t audio_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void audio_flush(SGILithiumAudioState *s)
{
    while (s->voice && s->fifo_len) {
        size_t done = audio_be_write(s->audio_be, s->voice, s->fifo,
                                     s->fifo_len);

        if (!done) {
            break;
        }
        s->fifo_len -= done;
        memmove(s->fifo, s->fifo + done, s->fifo_len);
    }
}

/* The backend has room: hand over what the ring produced meanwhile. */
static void audio_output(void *opaque, int avail)
{
    audio_flush(opaque);
}

/* Take what the host captured; audio_sync keeps only the recent part. */
static void audio_input(void *opaque, int avail)
{
    SGILithiumAudioState *s = opaque;

    while (s->voice_in && avail >= 4 && FIFO_MAX - s->in_len >= 4) {
        size_t got = audio_be_read(s->audio_be, s->voice_in,
                                   s->in_fifo + s->in_len,
                                   MIN(avail, FIFO_MAX - s->in_len) & ~3);

        if (!got) {
            break;
        }
        s->in_len += got;
        avail -= got;
    }
}

/* A ring nobody empties loses audio; so does the host's lead. */
static void audio_in_trim(SGILithiumAudioState *s)
{
    uint32_t keep = (uint64_t)s->voice_in_rate * 4 * IN_KEEP_MS / 1000 & ~3;

    if (s->in_len > keep) {
        memmove(s->in_fifo, s->in_fifo + s->in_len - keep, keep);
        s->in_len = keep;
    }
}

static void audio_voice_in_update(SGILithiumAudioState *s)
{
    uint32_t rate = sgi_lithium_audio_rate(&s->core, 0);
    bool rec = s->audio_be && rate && (s->core.chan[0].ctl & CTL_ENABLE);

    if (!rec) {
        s->in_failed = s->in_warned = s->in_primed = false;
    } else if (!s->voice_in || s->voice_in_rate != rate) {
        struct audsettings as = {
            .freq = rate,
            .nchannels = 2,
            .fmt = AUDIO_FORMAT_S16,
            .big_endian = false,
        };

        if (!s->in_failed || s->voice_in_rate != rate) {
            s->voice_in = audio_be_open_in(s->audio_be, s->voice_in,
                                           "sgi-lithium-audio", s,
                                           audio_input, &as);
            s->in_failed = !s->voice_in;
            s->voice_in_rate = rate;
            s->in_len = 0;
        }
    }
    if (s->voice_in && audio_be_is_active_in(s->audio_be, s->voice_in) != rec) {
        audio_be_set_active_in(s->audio_be, s->voice_in, rec);
        s->in_len = 0;
        s->in_primed = false;
    }
}

static void audio_voice_update(SGILithiumAudioState *s)
{
    uint32_t rate = sgi_lithium_audio_rate(&s->core, 1);
    bool play = s->audio_be && rate && (s->core.chan[1].ctl & CTL_ENABLE);

    if (play && (!s->voice || s->voice_rate != rate)) {
        struct audsettings as = {
            .freq = rate,
            .nchannels = 2,
            .fmt = AUDIO_FORMAT_S16,
            .big_endian = false,
        };

        s->voice = audio_be_open_out(s->audio_be, s->voice,
                                     "sgi-lithium-audio", s, audio_output,
                                     &as);
        s->voice_rate = rate;
        s->fifo_len = 0;
    }
    if (s->voice && audio_be_is_active_out(s->audio_be, s->voice) != play) {
        audio_be_set_active_out(s->audio_be, s->voice, play);
        if (!play) {
            s->fifo_len = 0;
        }
    }
}

static void audio_move(SGILithiumAudioState *s, const SGILithiumAudioMove *m,
                       bool audible)
{
    MemTxResult res;

    if (m->chan == 0) {
        size_t need = sgi_lithium_audio_host_bytes(m->cfg, m->len);
        size_t used;

        /* Silence until the host has a head start, again after it runs dry. */
        if (s->in_len >=
            (uint64_t)s->voice_in_rate * 4 * IN_PREFILL_MS / 1000) {
            s->in_primed = true;
        }
        used = sgi_lithium_audio_convert_in(m->cfg, m->gain[0], m->gain[1],
                                            s->in_fifo,
                                            s->in_primed ? s->in_len : 0,
                                            s->ring, m->len);
        if (used < need) {
            s->in_primed = false;
        }
        if (s->audio_be && !s->in_warned &&
            sgi_lithium_audio_input_unmodelled(&s->core)) {
            s->in_warned = true;
            qemu_log_mask(LOG_UNIMP, "sgi-lithium-audio: an ADC source has "
                          "no host input: recording silence\n");
        }
        s->in_len -= used;
        memmove(s->in_fifo, s->in_fifo + used, s->in_len);
        res = address_space_write(&s->dma_as, m->addr, MEMTXATTRS_UNSPECIFIED,
                                  s->ring, m->len);
    } else {
        res = address_space_read(&s->dma_as, m->addr, MEMTXATTRS_UNSPECIFIED,
                                 s->ring, m->len);
        if (res == MEMTX_OK && audible && s->voice) {
            size_t n = sgi_lithium_audio_convert_out(m->cfg, m->gain[0],
                                                     m->gain[1], s->ring,
                                                     m->len, s->pcm);

            if (n <= FIFO_MAX - s->fifo_len) {
                memcpy(s->fifo + s->fifo_len, s->pcm, n);
                s->fifo_len += n;
            }
        }
    }
    if (res != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-lithium-audio: ring at 0x%"
                      PRIx64 " is not memory\n", m->addr);
    }
}

/* Bring the engine up to now and apply what changed. */
static void audio_sync(SGILithiumAudioState *s)
{
    int64_t now = audio_now();
    SGILithiumAudioMoves moves;
    bool audible;

    sgi_lithium_audio_advance(&s->core, now, &moves);
    audio_voice_update(s);
    audio_voice_in_update(s);
    audible = sgi_lithium_audio_audible(&s->core, now);
    for (unsigned i = 0; i < moves.n; i++) {
        audio_move(s, &moves.mv[i], audible);
    }
    audio_in_trim(s);
    audio_flush(s);
    qemu_set_irq(s->irq, sgi_lithium_audio_irq(&s->core));
    if (sgi_lithium_audio_busy(&s->core)) {
        timer_mod(s->timer, now + TICK_NS);
    } else {
        timer_del(s->timer);
    }
}

static void audio_timer(void *opaque)
{
    audio_sync(opaque);
}

static uint64_t regs_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumAudioState *s = opaque;

    for (unsigned i = 0; i < size; i++) {
        if (!regs_known(addr + i)) {
            audio_unimp("register", addr, size, false);
            return 0;
        }
    }
    audio_sync(s);
    return extract32(sgi_lithium_audio_read(&s->core, audio_now(), addr & ~3),
                     (addr & 3) * 8, size * 8);
}

static void regs_write(void *opaque, hwaddr addr, uint64_t val,
                       unsigned size)
{
    SGILithiumAudioState *s = opaque;
    uint32_t lanes = ((1u << size) - 1) << (addr & 3);
    uint32_t fx;

    for (unsigned i = 0; i < size; i++) {
        if (!regs_known(addr + i)) {
            audio_unimp("register", addr, size, true);
            return;
        }
    }
    audio_sync(s);
    fx = sgi_lithium_audio_write(&s->core, audio_now(), addr & ~3,
                                 (uint32_t)val << ((addr & 3) * 8), lanes);
    if (fx & SGI_LITHIUM_AUDIO_FX_CODEC_DROPPED) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-lithium-audio: codec access "
                      "refused: link down, INIT, power-down or bad register\n");
    }
    audio_sync(s);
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

    if (!word_known(A_LITHIUM_SILENCE_WORD, addr, size, sizeof(s->silence))) {
        audio_unimp("silence page", addr, size, false);
        return 0;
    }
    return load_bytes(s->silence + addr - A_LITHIUM_SILENCE_WORD, size);
}

static void silence_write(void *opaque, hwaddr addr, uint64_t val,
                          unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(A_LITHIUM_SILENCE_WORD, addr, size, sizeof(s->silence))) {
        audio_unimp("silence page", addr, size, true);
        return;
    }
    store_bytes(s->silence + addr - A_LITHIUM_SILENCE_WORD, size, val);
}

static uint64_t words_read(void *opaque, hwaddr addr, unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(A_LITHIUM_DMA_POINTER_COPY, addr, size, sizeof(s->words))) {
        audio_unimp("third page", addr, size, false);
        return 0;
    }
    return load_bytes(s->words + addr - A_LITHIUM_DMA_POINTER_COPY, size);
}

static void words_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    SGILithiumAudioState *s = opaque;

    if (!word_known(A_LITHIUM_DMA_POINTER_COPY, addr, size, sizeof(s->words))) {
        audio_unimp("third page", addr, size, true);
        return;
    }
    store_bytes(s->words + addr - A_LITHIUM_DMA_POINTER_COPY, size, val);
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

    sgi_lithium_audio_reset(&s->core, audio_now());
    memset(s->silence, 0, sizeof(s->silence));
    memset(s->words, 0, sizeof(s->words));
    s->fifo_len = 0;
    s->in_len = 0;
    s->in_primed = false;
    if (s->timer) {
        audio_sync(s);
    }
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
    sysbus_init_irq(sbd, &s->irq);
}

/* RAM registers a block by name, so it waits until the device is realized. */
static void audio_realize(DeviceState *dev, Error **errp)
{
    SGILithiumAudioState *s = SGI_LITHIUM_AUDIO(dev);

    if (!s->dma_mr) {
        error_setg(errp, "sgi-lithium-audio: the dma-memory link is not set");
        return;
    }
    g_assert(sgi_lithium_audio_core_size() == sizeof(s->core));
    g_assert(sgi_lithium_audio_moves_size() == sizeof(SGILithiumAudioMoves));
    if (!memory_region_init_ram(&s->window_mr, OBJECT(dev),
                                "sgi-lithium-audio.window",
                                LITHIUM_TABLE_WINDOW_SIZE, errp)) {
        return;
    }
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->window_mr);
    address_space_init(&s->dma_as, s->dma_mr, "sgi-lithium-audio.dma");
    /* With no backend to be had the engine still runs, silently. */
    if (!audio_be_check(&s->audio_be, NULL)) {
        s->audio_be = NULL;
    }
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, audio_timer, s);
}

static void audio_unrealize(DeviceState *dev)
{
    SGILithiumAudioState *s = SGI_LITHIUM_AUDIO(dev);

    if (s->voice) {
        audio_be_close_out(s->audio_be, s->voice);
    }
    if (s->voice_in) {
        audio_be_close_in(s->audio_be, s->voice_in);
    }
    timer_free(s->timer);
    address_space_destroy(&s->dma_as);
}

static int audio_pre_save(void *opaque)
{
    SGILithiumAudioState *s = opaque;

    s->save_now = audio_now();
    return 0;
}

/* The destination's virtual clock need not match the source's: move every time. */
static int audio_post_load(void *opaque, int version_id)
{
    SGILithiumAudioState *s = opaque;
    int64_t delta = audio_now() - s->save_now;
    SGILithiumAudioCore *c = &s->core;

    c->ust_epoch_ns += delta;
    c->init_at += c->init_at < 0 ? 0 : delta;
    c->power_at += c->power_at < 0 ? 0 : delta;
    for (unsigned i = 0; i < 2; i++) {
        c->chan[i].last_ns += delta;
    }
    audio_sync(s);
    return 0;
}

static const VMStateDescription audio_channel_vmstate = {
    .name = "sgi-lithium-audio-channel",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(credit, SGILithiumAudioChannel),
        VMSTATE_INT64(last_ns, SGILithiumAudioChannel),
        VMSTATE_UINT32(base, SGILithiumAudioChannel),
        VMSTATE_UINT32(ctl, SGILithiumAudioChannel),
        VMSTATE_UINT32(cfg, SGILithiumAudioChannel),
        VMSTATE_UINT32(stamp, SGILithiumAudioChannel),
        VMSTATE_UINT32(count, SGILithiumAudioChannel),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription audio_vmstate = {
    .name = "sgi-lithium-audio",
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save = audio_pre_save,
    .post_load = audio_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(save_now, SGILithiumAudioState),
        VMSTATE_UINT64(core.ust_base, SGILithiumAudioState),
        VMSTATE_INT64(core.ust_epoch_ns, SGILithiumAudioState),
        VMSTATE_INT64(core.init_at, SGILithiumAudioState),
        VMSTATE_INT64(core.power_at, SGILithiumAudioState),
        VMSTATE_STRUCT_ARRAY(core.chan, SGILithiumAudioState, 2, 1,
                             audio_channel_vmstate, SGILithiumAudioChannel),
        VMSTATE_UINT32(core.host_ctl, SGILithiumAudioState),
        VMSTATE_UINT32(core.intr_status, SGILithiumAudioState),
        VMSTATE_UINT32(core.intr_mask, SGILithiumAudioState),
        VMSTATE_UINT32(core.cmd, SGILithiumAudioState),
        VMSTATE_UINT32(core.data, SGILithiumAudioState),
        VMSTATE_UINT32(core.power_down, SGILithiumAudioState),
        VMSTATE_UINT16_ARRAY(core.codec, SGILithiumAudioState, 32),
        VMSTATE_BUFFER(silence, SGILithiumAudioState),
        VMSTATE_BUFFER(words, SGILithiumAudioState),
        VMSTATE_END_OF_LIST()
    }
};

static const Property audio_properties[] = {
    DEFINE_PROP_LINK("dma-memory", SGILithiumAudioState, dma_mr,
                     TYPE_MEMORY_REGION, MemoryRegion *),
    DEFINE_AUDIO_PROPERTIES(SGILithiumAudioState, audio_be),
};

static void audio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI Lithium audio engine";
    device_class_set_props(dc, audio_properties);
    dc->realize = audio_realize;
    dc->unrealize = audio_unrealize;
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
