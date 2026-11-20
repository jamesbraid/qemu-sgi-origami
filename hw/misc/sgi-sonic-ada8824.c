/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic ADA8 class converter box on ESSI0 of the Sonic HDSP card's DSP 2.
 *
 * The box answers the 16-bit command words DSP 2 sends on the link and
 * carries the 24-bit words DSP 2 sends in audio mode to a QEMU audiodev.
 * The card (sgi-sonic-hdsp-dsp.c) calls in with one word per ESSI slot.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-hdsp.rst
 * ("The converter box" and "Audio output").
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/qdev-properties.h"
#include "migration/vmstate.h"
#include "hw/misc/sgi-sonic-ada8824.h"
#include "qemu/main-loop.h"
#include "qemu/atomic.h"
#include "qemu/lockable.h"
#include "qemu/timer.h"
#include "trace.h"

/* A per-word condition would flood the log: say it once per site. */
#define LOG_UNIMP_ONCE(...) \
    do { \
        static bool once_; \
        if (!once_) { \
            once_ = true; \
            qemu_log_mask(LOG_UNIMP, __VA_ARGS__); \
        } \
    } while (0)

/*
 * A scan sends 0x0700, then commands 1 and 2 per address 1 to 31 (address
 * in bits 15:11).
 */
#define CMD_ADDRESS(w)  (((w) >> 11) & 0x1f)
#define CMD_COMMAND(w)  (((w) >> 8) & 7)

#define CMD_IDENTIFY    1       /* answers 288: the library's ADA8 test */
#define CMD_VERSION     2
#define CMD_BOARD       7
#define ADA8_ID         288

void sonic_ada8824_set_rate(SonicAda8824State *b, uint32_t hz)
{
    b->sample_rate = hz;
}

/* ------------------------------------------------------------------ */
/* Audio                                                              */
/* ------------------------------------------------------------------ */

/* The consumer side of the ring: the audio backend, on the main loop. */
static void ada_drain(SonicAda8824State *b)
{
    size_t bytes = b->audio_channels * sizeof(int32_t);
    uint32_t handed = 0;

    while (b->voice && qatomic_load_acquire(&b->ring_count)) {
        size_t n = audio_be_write(b->audio_be, b->voice,
                                  b->ring[b->ring_head], bytes);

        if (n < bytes) {
            break;              /* the backend is full: try at its callback */
        }
        b->ring_head = (b->ring_head + 1) % SONIC_ADA_RING_FRAMES;
        qatomic_dec(&b->ring_count);
        handed++;
    }
    if (handed) {
        /* Host monotonic time, for A/V sync against other devices' events. */
        b->frames_handed += handed;
        trace_sonic_ada8824_out(b->frames_handed, handed, get_clock());
    }
}

static void ada_audio_cb(void *opaque, int avail)
{
    ada_drain(opaque);
}

static bool ada_audio_open(SonicAda8824State *b)
{
    struct audsettings as = {
        .freq = b->sample_rate,
        .nchannels = b->audio_channels,
        .fmt = AUDIO_FORMAT_S32,
        .big_endian = HOST_BIG_ENDIAN,
    };

    if (!b->audio_be) {
        return false;
    }
    if (!b->voice) {
        b->voice = audio_be_open_out(b->audio_be, NULL, "sonic-ada8824", b,
                                     ada_audio_cb, &as);
        if (!b->voice) {
            return false;
        }
        audio_be_set_active_out(b->audio_be, b->voice, true);
    }
    return true;
}

static void ada_drain_bh(void *opaque)
{
    SonicAda8824State *b = opaque;

    if (ada_audio_open(b)) {
        ada_drain(b);
    }
}

/*
 * @slot is the network-mode slot or -1; only the first @audio_channels
 * words are kept (approximation).
 */
static void ada_audio_word(SonicAda8824State *b, uint32_t word, int slot)
{
    if (slot >= 0) {
        if (slot <= b->last_slot) {
            b->net_words = 0;           /* a new frame sync */
        }
        b->last_slot = slot;
        if (b->net_words++ >= b->audio_channels) {
            return;
        }
    }
    /* 24 significant bits, carried left aligned in a signed 32-bit sample. */
    b->frame[b->frame_pos++] = (int32_t)(word << 8);
    if (b->frame_pos < b->audio_channels) {
        return;
    }
    b->frame_pos = 0;
    qatomic_set(&b->frames_out, b->frames_out + 1);
    if (qatomic_load_acquire(&b->ring_count) == SONIC_ADA_RING_FRAMES) {
        qatomic_set(&b->frames_dropped, b->frames_dropped + 1);
        return;
    }
    memcpy(b->ring[b->ring_tail], b->frame, sizeof(b->frame));
    b->ring_tail = (b->ring_tail + 1) % SONIC_ADA_RING_FRAMES;
    qatomic_inc(&b->ring_count);        /* a full barrier: the frame first */
    if (bql_locked()) {
        ada_drain_bh(b);
    } else if (!qatomic_read(&b->voice)) {
        /* A DSP thread: the main loop opens the voice; its callback drains. */
        qemu_bh_schedule(b->drain_bh);
    }
}

/* ------------------------------------------------------------------ */
/* The link                                                           */
/* ------------------------------------------------------------------ */

static void ada_command(SonicAda8824State *b, uint32_t word)
{
    qatomic_set(&b->commands, b->commands + 1);
    b->reply_valid = false;
    if (CMD_ADDRESS(word) != b->address) {
        return;             /* not ours: the box drives no reply */
    }
    b->reply_valid = true;
    switch (CMD_COMMAND(word)) {
    case CMD_IDENTIFY:
        b->reply = ADA8_ID;
        break;
    case CMD_VERSION:
        b->reply = b->cmd2_reply;
        break;
    case CMD_BOARD:
        b->reply = 0;
        break;
    default:
        LOG_UNIMP_ONCE("sonic-ada8824: command %u at address %u not "
                       "modelled\n", CMD_COMMAND(word), b->address);
        b->reply = 0;
        break;
    }
}

void sonic_ada8824_tx(SonicAda8824State *b, uint32_t word, unsigned wl,
                      int slot)
{
    QEMU_LOCK_GUARD(&b->lock);
    switch (wl) {
    case 16:
        ada_command(b, word & 0xffff);
        break;
    case 24:
        ada_audio_word(b, word & 0xffffff, slot);
        break;
    default:
        LOG_UNIMP_ONCE("sonic-ada8824: %u-bit word not modelled\n", wl);
        break;
    }
}

bool sonic_ada8824_rx(SonicAda8824State *b, uint32_t *word, unsigned wl)
{
    QEMU_LOCK_GUARD(&b->lock);
    if (wl == 24) {
        *word = 0;          /* the box's input side delivers silence */
        return true;
    }
    if (wl == 16 && b->reply_valid) {
        *word = b->reply & 0xffff;
        b->reply_valid = false;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Device                                                             */
/* ------------------------------------------------------------------ */

static void ada_realize(DeviceState *dev, Error **errp)
{
    SonicAda8824State *b = SGI_SONIC_ADA8824(dev);

    if (b->address > 0x1f) {
        error_setg(errp, "sonic-ada8824: address must be 0 to 31");
        return;
    }
    if (!b->audio_channels || b->audio_channels > SONIC_ADA_MAX_CHANNELS) {
        error_setg(errp, "sonic-ada8824: audio-channels must be 1 to %d",
                   SONIC_ADA_MAX_CHANNELS);
        return;
    }
    if (b->audio_be && !audio_be_check(&b->audio_be, errp)) {
        return;
    }
    if (!b->sample_rate) {
        b->sample_rate = 48000;
    }
    b->drain_bh = qemu_bh_new_guarded(ada_drain_bh, b,
                                      &DEVICE(b)->mem_reentrancy_guard);
}

static void ada_unrealize(DeviceState *dev)
{
    SonicAda8824State *b = SGI_SONIC_ADA8824(dev);

    if (b->voice) {
        audio_be_close_out(b->audio_be, b->voice);
        b->voice = NULL;
    }
    qemu_bh_delete(b->drain_bh);
    b->drain_bh = NULL;
}

static ResettablePhases ada_parent_phases;

static void ada_reset_hold(Object *obj, ResetType type)
{
    SonicAda8824State *b = SGI_SONIC_ADA8824(obj);

    if (ada_parent_phases.hold) {
        ada_parent_phases.hold(obj, type);
    }
    qemu_mutex_lock(&b->lock);          /* DSP 2's thread may be producing */
    b->reply_valid = false;
    b->reply = 0;
    b->frame_pos = 0;
    b->net_words = 0;
    b->last_slot = -1;
    b->ring_head = b->ring_tail = b->ring_count = 0;
    b->frames_handed = 0;
    qemu_mutex_unlock(&b->lock);
}

/* The counters move on DSP 2's thread: read them atomically. */
static void ada_get_count(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    uint64_t val = qatomic_read((uint64_t *)opaque);

    visit_type_uint64(v, name, &val, errp);
}

static void ada_instance_finalize(Object *obj)
{
    qemu_mutex_destroy(&SGI_SONIC_ADA8824(obj)->lock);
}

static void ada_instance_init(Object *obj)
{
    SonicAda8824State *b = SGI_SONIC_ADA8824(obj);

    qemu_mutex_init(&b->lock);
    object_property_add(obj, "frames-out", "uint64", NULL, ada_get_count,
                        NULL, NULL, &b->frames_out);
    object_property_add(obj, "commands", "uint64", NULL, ada_get_count,
                        NULL, NULL, &b->commands);
    object_property_add(obj, "frames-dropped", "uint64", NULL, ada_get_count,
                        NULL, NULL, &b->frames_dropped);
}

static int ada_post_load(void *opaque, int version_id)
{
    SonicAda8824State *b = opaque;

    if (b->frame_pos >= SONIC_ADA_MAX_CHANNELS) {
        return -EINVAL;
    }
    /* Frames queued for the backend are not migrated: the stream restarts. */
    b->ring_head = b->ring_tail = b->ring_count = 0;
    return 0;
}

static const VMStateDescription vmstate_sonic_ada8824 = {
    .name = "sonic-ada8824",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = ada_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(reply_valid, SonicAda8824State),
        VMSTATE_UINT32(reply, SonicAda8824State),
        VMSTATE_INT32_ARRAY(frame, SonicAda8824State, SONIC_ADA_MAX_CHANNELS),
        VMSTATE_UINT32(frame_pos, SonicAda8824State),
        VMSTATE_END_OF_LIST()
    }
};

static const Property ada_properties[] = {
    DEFINE_PROP_UINT32("address", SonicAda8824State, address, 1),
    DEFINE_PROP_UINT32("x-cmd2-reply", SonicAda8824State, cmd2_reply, 0x0100),
    DEFINE_PROP_UINT32("audio-channels", SonicAda8824State, audio_channels, 2),
    DEFINE_AUDIO_PROPERTIES(SonicAda8824State, audio_be),
};

static void ada_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = ada_realize;
    dc->unrealize = ada_unrealize;
    dc->vmsd = &vmstate_sonic_ada8824;
    resettable_class_set_parent_phases(rc, NULL, ada_reset_hold, NULL,
                                       &ada_parent_phases);
    device_class_set_props(dc, ada_properties);
    dc->desc = "Sonic ADA8 class converter box (Lucid 8824)";
    set_bit(DEVICE_CATEGORY_SOUND, dc->categories);
}

static const TypeInfo ada_info = {
    .name = TYPE_SGI_SONIC_ADA8824,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(SonicAda8824State),
    .instance_init = ada_instance_init,
    .instance_finalize = ada_instance_finalize,
    .class_init = ada_class_init,
};

static void sonic_ada8824_register_types(void)
{
    type_register_static(&ada_info);
}

type_init(sonic_ada8824_register_types)
