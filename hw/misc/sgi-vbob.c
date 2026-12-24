/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The video breakout box's control slave, behind the TVO and DM5 options.
 * Messages, ratings and what is unknown: vbob-hd-options.rst.
 */

#include "qemu/osdep.h"
#include "hw/misc/sgi-vbob.h"
#include "migration/vmstate.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/cutils.h"

/* The commands the shipped software sends; what each does is unknown. */
static bool vbob_known_command(uint8_t cmd)
{
    switch (cmd) {
    case 0x40:
    case 0x98 ... 0x9b:
    case 0x9d:
    case 0xa0 ... 0xa4:
    case 0xa9:
        return true;
    }
    return false;
}

/* A message is complete when it holds the length byte and that many more. */
static void vbob_message_done(SGIVbobState *s)
{
    uint8_t length = s->body[0];

    s->last_flag = s->body[1];
    s->last_command = s->body[2];
    s->last_payload_len = length - 2;
    memcpy(s->last_payload, &s->body[3], s->last_payload_len);
    s->messages++;
    if (!vbob_known_command(s->last_command)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-vbob: command 0x%02x is not one "
                      "the shipped software sends\n", s->last_command);
    }
    qemu_log_mask(LOG_UNIMP, "sgi-vbob: command 0x%02x flag %u with %u "
                  "payload bytes kept; its effect in the box is unknown\n",
                  s->last_command, s->last_flag, s->last_payload_len);
}

static int vbob_event(I2CSlave *i2c, enum i2c_event event)
{
    SGIVbobState *s = SGI_VBOB(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->body_len = 0;
        s->done = false;
        break;
    case I2C_FINISH:
        /* A message cut short, or one with bytes after its end, is dropped. */
        if (s->body_len && (!s->done || s->body_len > s->body[0] + 1u)) {
            s->malformed++;
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-vbob: a message of %u bytes "
                          "with length byte 0x%02x is not framed as length, "
                          "flag, command, payload\n", s->body_len, s->body[0]);
        }
        s->body_len = 0;
        s->done = false;
        break;
    default:
        break;
    }
    return 0;
}

/*
 * The length byte says where the message ends, so a bus that gives no stop
 * still delivers it; a stop after it only checks nothing follows.
 */
static int vbob_send(I2CSlave *i2c, uint8_t data)
{
    SGIVbobState *s = SGI_VBOB(i2c);

    if (s->body_len < ARRAY_SIZE(s->body)) {
        s->body[s->body_len] = data;
    }
    s->body_len++;
    if (!s->done && s->body[0] >= 2 &&
        s->body[0] + 1u <= ARRAY_SIZE(s->body) &&
        s->body_len == s->body[0] + 1u) {
        s->done = true;
        vbob_message_done(s);
    }
    return 0;
}

/*
 * No shipped caller uses a reply and its contents are unknown: answer a length
 * of 0, which both readers treat as no reply, and say so.
 */
static uint8_t vbob_recv(I2CSlave *i2c)
{
    SGIVbobState *s = SGI_VBOB(i2c);

    if (!s->reply_reads++) {
        qemu_log_mask(LOG_UNIMP, "sgi-vbob: read of a reply from 0xef; its "
                      "contents are unknown, so it answers no data\n");
    }
    return 0;
}

static char *vbob_get_last_message(Object *obj, Error **errp)
{
    SGIVbobState *s = SGI_VBOB(obj);
    GString *str = g_string_new(NULL);

    g_string_printf(str, "%02x %02x", s->last_command, s->last_flag);
    for (uint32_t i = 0; i < s->last_payload_len; i++) {
        g_string_append_printf(str, " %02x", s->last_payload[i]);
    }
    return g_string_free(str, false);
}

static void vbob_reset_hold(Object *obj, ResetType type)
{
    SGIVbobState *s = SGI_VBOB(obj);

    s->body_len = 0;
    s->done = false;
    s->last_flag = s->last_command = 0;
    s->last_payload_len = 0;
    s->messages = s->malformed = s->reply_reads = 0;
}

static void vbob_init(Object *obj)
{
    SGIVbobState *s = SGI_VBOB(obj);

    object_property_add_uint32_ptr(obj, "messages", &s->messages,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "malformed", &s->malformed,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "reply-reads", &s->reply_reads,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_str(obj, "last-message", vbob_get_last_message, NULL);
}

static const VMStateDescription vmstate_vbob = {
    .name = TYPE_SGI_VBOB,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, SGIVbobState),
        VMSTATE_UINT8_ARRAY(body, SGIVbobState, SGI_VBOB_MAX_BODY + 1),
        VMSTATE_UINT32(body_len, SGIVbobState),
        VMSTATE_BOOL(done, SGIVbobState),
        VMSTATE_UINT8(last_flag, SGIVbobState),
        VMSTATE_UINT8(last_command, SGIVbobState),
        VMSTATE_UINT8_ARRAY(last_payload, SGIVbobState, SGI_VBOB_MAX_BODY),
        VMSTATE_UINT32(last_payload_len, SGIVbobState),
        VMSTATE_UINT32(messages, SGIVbobState),
        VMSTATE_UINT32(malformed, SGIVbobState),
        VMSTATE_UINT32(reply_reads, SGIVbobState),
        VMSTATE_END_OF_LIST()
    },
};

static void vbob_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI video breakout box control slave";
    dc->vmsd = &vmstate_vbob;
    /* A part of the TVO or DM5 port: only the owning device creates it. */
    dc->user_creatable = false;
    sc->event = vbob_event;
    sc->send = vbob_send;
    sc->recv = vbob_recv;
    rc->phases.hold = vbob_reset_hold;
}

static const TypeInfo vbob_types[] = {
    {
        .name = TYPE_SGI_VBOB,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(SGIVbobState),
        .instance_init = vbob_init,
        .class_init = vbob_class_init,
    },
};

DEFINE_TYPES(vbob_types)
