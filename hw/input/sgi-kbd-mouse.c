/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* The Indigo's keyboard and mouse, on a Z85C30's channels. */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "chardev/char.h"
#include "chardev/char-fe.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/input/sgi-kbd-mouse.h"
#include "qapi/error.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "qapi/visitor.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "standard-headers/linux/input-event-codes.h"
#include "system/reset.h"
#include "ui/input.h"

#define MOUSE_BUTTON_LEFT   4
#define MOUSE_BUTTON_MIDDLE 2
#define MOUSE_BUTTON_RIGHT  1
/* A mouse packet's time on the line: 5 bytes of 10 bits at 4800 baud. */
#define MOUSE_PACKET_NS     10416667

/* Host key to the keyboard's key number; 0 is a key the keyboard lacks. */
static const uint8_t key_numbers[256] = {
    [KEY_LEFTCTRL] = 2, [KEY_CAPSLOCK] = 3, [KEY_RIGHTSHIFT] = 4,
    [KEY_LEFTSHIFT] = 5, [KEY_ESC] = 6, [KEY_1] = 7, [KEY_TAB] = 8,
    [KEY_Q] = 9, [KEY_A] = 10, [KEY_S] = 11, [KEY_2] = 13, [KEY_3] = 14,
    [KEY_W] = 15, [KEY_E] = 16, [KEY_D] = 17, [KEY_F] = 18, [KEY_Z] = 19,
    [KEY_X] = 20, [KEY_4] = 21, [KEY_5] = 22, [KEY_R] = 23, [KEY_T] = 24,
    [KEY_G] = 25, [KEY_H] = 26, [KEY_C] = 27, [KEY_V] = 28, [KEY_6] = 29,
    [KEY_7] = 30, [KEY_Y] = 31, [KEY_U] = 32, [KEY_J] = 33, [KEY_K] = 34,
    [KEY_B] = 35, [KEY_N] = 36, [KEY_8] = 37, [KEY_9] = 38, [KEY_I] = 39,
    [KEY_O] = 40, [KEY_L] = 41, [KEY_SEMICOLON] = 42, [KEY_M] = 43,
    [KEY_COMMA] = 44, [KEY_0] = 45, [KEY_MINUS] = 46, [KEY_P] = 47,
    [KEY_LEFTBRACE] = 48, [KEY_APOSTROPHE] = 49, [KEY_ENTER] = 50,
    [KEY_DOT] = 51, [KEY_SLASH] = 52, [KEY_EQUAL] = 53, [KEY_GRAVE] = 54,
    [KEY_RIGHTBRACE] = 55, [KEY_BACKSLASH] = 56, [KEY_KP1] = 57,
    [KEY_KP0] = 58, [KEY_BACKSPACE] = 60, [KEY_DELETE] = 61, [KEY_KP4] = 62,
    [KEY_KP2] = 63, [KEY_KP3] = 64, [KEY_KPDOT] = 65, [KEY_KP7] = 66,
    [KEY_KP8] = 67, [KEY_KP5] = 68, [KEY_KP6] = 69, [KEY_LEFT] = 72,
    [KEY_DOWN] = 73, [KEY_KP9] = 74, [KEY_KPMINUS] = 75, [KEY_RIGHT] = 79,
    [KEY_UP] = 80, [KEY_KPENTER] = 81, [KEY_SPACE] = 82, [KEY_LEFTALT] = 83,
    [KEY_RIGHTALT] = 84, [KEY_RIGHTCTRL] = 85, [KEY_F1] = 86, [KEY_F2] = 87,
    [KEY_F3] = 88, [KEY_F4] = 89, [KEY_F5] = 90, [KEY_F6] = 91,
    [KEY_F7] = 92, [KEY_F8] = 93, [KEY_F9] = 94, [KEY_F10] = 95,
    [KEY_F11] = 96, [KEY_F12] = 97, [KEY_SYSRQ] = 98, [KEY_PRINT] = 98,
    [KEY_SCROLLLOCK] = 99, [KEY_PAUSE] = 100, [KEY_INSERT] = 101,
    [KEY_HOME] = 102, [KEY_PAGEUP] = 103, [KEY_END] = 104,
    [KEY_PAGEDOWN] = 105, [KEY_NUMLOCK] = 106, [KEY_KPSLASH] = 107,
    [KEY_KPASTERISK] = 108, [KEY_KPPLUS] = 109,
};

typedef struct SGIKbdChardev {
    Chardev parent;
    void *core;
    QEMUTimer *timer;
    QemuInputHandlerState *hs;
} SGIKbdChardev;

typedef struct SGIMouseChardev {
    Chardev parent;
    void *core;
    QEMUTimer *timer;
    QemuInputHandlerState *hs;
    /* The guest wrote to the mouse: logged once. */
    bool write_logged;
} SGIMouseChardev;

DECLARE_INSTANCE_CHECKER(SGIKbdChardev, SGI_KBD_CHARDEV, TYPE_CHARDEV_SGI_KBD)
DECLARE_INSTANCE_CHECKER(SGIMouseChardev, SGI_MOUSE_CHARDEV,
                         TYPE_CHARDEV_SGI_MOUSE)

static void kbd_flush(SGIKbdChardev *k)
{
    Chardev *chr = CHARDEV(k);
    uint8_t byte;

    while (qemu_chr_be_can_write(chr) > 0 && sgi_kbd_pop(k->core, &byte)) {
        qemu_chr_be_write(chr, &byte, 1);
    }
}

/* Apply the repeat timer order the last event left, then pass bytes on. */
static void kbd_changed(SGIKbdChardev *k)
{
    uint64_t ns = 0;

    switch (sgi_kbd_take_timer(k->core, &ns)) {
    case SGI_KBD_TIMER_ARM:
        timer_mod_ns(k->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + ns);
        break;
    case SGI_KBD_TIMER_CANCEL:
        timer_del(k->timer);
        break;
    }
    kbd_flush(k);
}

static void kbd_repeat_expired(void *opaque)
{
    SGIKbdChardev *k = opaque;

    sgi_kbd_repeat(k->core);
    kbd_changed(k);
}

static int kbd_chr_write(Chardev *chr, const uint8_t *buf, int len)
{
    SGIKbdChardev *k = SGI_KBD_CHARDEV(chr);

    for (int i = 0; i < len; i++) {
        sgi_kbd_host_byte(k->core, buf[i]);
    }
    kbd_changed(k);
    return len;
}

static void kbd_chr_accept_input(Chardev *chr)
{
    kbd_flush(SGI_KBD_CHARDEV(chr));
}

static void kbd_input_event(DeviceState *dev, QemuConsole *src,
                            QemuInputEvent *evt)
{
    SGIKbdChardev *k = (SGIKbdChardev *)dev;
    unsigned int code = evt->key.key;

    if (code < ARRAY_SIZE(key_numbers) && key_numbers[code]) {
        sgi_kbd_key(k->core, key_numbers[code], evt->key.down);
        kbd_changed(k);
    }
}

static const QemuInputHandler kbd_handler = {
    .name  = "SGI Indigo keyboard",
    .mask  = INPUT_EVENT_MASK_KEY,
    .event = kbd_input_event,
};

static void kbd_reset(void *opaque)
{
    SGIKbdChardev *k = opaque;

    sgi_kbd_reset(k->core);
    kbd_changed(k);
}

static void kbd_prop_get(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    SGIKbdChardev *k = SGI_KBD_CHARDEV(obj);
    SGIKeyboardInfo info = {};
    uint32_t n = 0;
    bool b = false;

    /* qom-test reads the properties of an object that was never opened. */
    if (k->core) {
        sgi_kbd_info(k->core, &info);
    }
    if (!strcmp(name, "lamps")) {
        n = info.lamps;
    } else if (!strcmp(name, "dip")) {
        n = info.dip;
    } else if (!strcmp(name, "short-beeps")) {
        n = info.short_beeps;
    } else if (!strcmp(name, "long-beeps")) {
        n = info.long_beeps;
    } else if (!strcmp(name, "legacy")) {
        b = info.legacy;
    } else {
        b = info.auto_repeat;
    }
    if (opaque) {
        visit_type_bool(v, name, &b, errp);
    } else {
        visit_type_uint32(v, name, &n, errp);
    }
}

static void kbd_prop_set(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    SGIKbdChardev *k = SGI_KBD_CHARDEV(obj);
    SGIKeyboardInfo info;
    uint32_t n;
    bool b;

    if (!k->core) {
        error_setg(errp, "the keyboard is not open");
        return;
    }
    sgi_kbd_info(k->core, &info);
    if (opaque) {
        if (visit_type_bool(v, name, &b, errp)) {
            sgi_kbd_configure(k->core, info.dip, b);
        }
    } else if (visit_type_uint32(v, name, &n, errp)) {
        if (n > 255) {
            error_setg(errp, "dip must be 0 to 255");
            return;
        }
        sgi_kbd_configure(k->core, n, info.legacy);
    }
}

static bool kbd_chr_open(Chardev *chr, ChardevBackend *backend, Error **errp)
{
    SGIKbdChardev *k = SGI_KBD_CHARDEV(chr);

    k->core = sgi_kbd_new();
    k->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, kbd_repeat_expired, k);
    k->hs = qemu_input_handler_register((DeviceState *)k, &kbd_handler);
    qemu_input_handler_activate(k->hs);
    qemu_register_reset(kbd_reset, k);
    return true;
}

static void kbd_finalize(Object *obj)
{
    SGIKbdChardev *k = SGI_KBD_CHARDEV(obj);

    qemu_unregister_reset(kbd_reset, k);
    if (k->hs) {
        qemu_input_handler_unregister(k->hs);
    }
    timer_free(k->timer);
    if (k->core) {
        sgi_kbd_free(k->core);
    }
}

static void kbd_class_init(ObjectClass *oc, const void *data)
{
    ChardevClass *cc = CHARDEV_CLASS(oc);

    cc->chr_open = kbd_chr_open;
    cc->chr_write = kbd_chr_write;
    cc->chr_accept_input = kbd_chr_accept_input;
    object_class_property_add(oc, "lamps", "uint32", &uint32_type_info,
                              kbd_prop_get, NULL, NULL, NULL);
    object_class_property_add(oc, "short-beeps", "uint32", &uint32_type_info,
                              kbd_prop_get, NULL, NULL, NULL);
    object_class_property_add(oc, "long-beeps", "uint32", &uint32_type_info,
                              kbd_prop_get, NULL, NULL, NULL);
    object_class_property_add(oc, "auto-repeat", "bool", &bool_type_info,
                              kbd_prop_get, NULL, NULL,
                              GINT_TO_POINTER(1));
    object_class_property_add(oc, "dip", "uint32", &uint32_type_info,
                              kbd_prop_get, kbd_prop_set, NULL, NULL);
    object_class_property_add(oc, "legacy", "bool", &bool_type_info,
                              kbd_prop_get, kbd_prop_set, NULL,
                              GINT_TO_POINTER(1));
}

static void mouse_flush(SGIMouseChardev *m)
{
    Chardev *chr = CHARDEV(m);
    uint8_t byte;

    while (qemu_chr_be_can_write(chr) > 0 && sgi_mouse_pop(m->core, &byte)) {
        qemu_chr_be_write(chr, &byte, 1);
    }
}

/* One packet per line time; motion in between adds up. */
static void mouse_kick(SGIMouseChardev *m)
{
    mouse_flush(m);
    if (!timer_pending(m->timer) && sgi_mouse_packet(m->core)) {
        mouse_flush(m);
        timer_mod_ns(m->timer,
                     qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + MOUSE_PACKET_NS);
    }
}

static void mouse_timer_expired(void *opaque)
{
    mouse_kick(opaque);
}

static int mouse_chr_write(Chardev *chr, const uint8_t *buf, int len)
{
    SGIMouseChardev *m = SGI_MOUSE_CHARDEV(chr);

    if (!m->write_logged) {
        m->write_logged = true;
        qemu_log_mask(LOG_UNIMP, "sgi-mouse: a guest write to the mouse "
                      "channel (first byte 0x%02x) is dropped\n",
                      len > 0 ? buf[0] : 0);
    }
    return len;
}

static void mouse_chr_accept_input(Chardev *chr)
{
    mouse_kick(SGI_MOUSE_CHARDEV(chr));
}

static void mouse_input_event(DeviceState *dev, QemuConsole *src,
                              QemuInputEvent *evt)
{
    SGIMouseChardev *m = (SGIMouseChardev *)dev;

    if (evt->type == INPUT_EVENT_KIND_REL) {
        int v = evt->rel.value;

        sgi_mouse_motion(m->core, evt->rel.axis == INPUT_AXIS_X ? v : 0,
                         evt->rel.axis == INPUT_AXIS_Y ? v : 0);
    } else if (evt->type == INPUT_EVENT_KIND_BTN) {
        switch (evt->btn.button) {
        case INPUT_BUTTON_LEFT:
            sgi_mouse_button(m->core, MOUSE_BUTTON_LEFT, evt->btn.down);
            break;
        case INPUT_BUTTON_MIDDLE:
            sgi_mouse_button(m->core, MOUSE_BUTTON_MIDDLE, evt->btn.down);
            break;
        case INPUT_BUTTON_RIGHT:
            sgi_mouse_button(m->core, MOUSE_BUTTON_RIGHT, evt->btn.down);
            break;
        default:
            break;
        }
    }
}

static void mouse_input_sync(DeviceState *dev)
{
    mouse_kick((SGIMouseChardev *)dev);
}

static const QemuInputHandler mouse_handler = {
    .name  = "SGI Indigo mouse",
    .mask  = INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_REL,
    .event = mouse_input_event,
    .sync  = mouse_input_sync,
};

static void mouse_reset(void *opaque)
{
    SGIMouseChardev *m = opaque;

    sgi_mouse_reset(m->core);
    timer_del(m->timer);
}

static bool mouse_chr_open(Chardev *chr, ChardevBackend *backend, Error **errp)
{
    SGIMouseChardev *m = SGI_MOUSE_CHARDEV(chr);

    m->core = sgi_mouse_new();
    m->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, mouse_timer_expired, m);
    m->hs = qemu_input_handler_register((DeviceState *)m, &mouse_handler);
    qemu_input_handler_activate(m->hs);
    qemu_register_reset(mouse_reset, m);
    return true;
}

static void mouse_finalize(Object *obj)
{
    SGIMouseChardev *m = SGI_MOUSE_CHARDEV(obj);

    qemu_unregister_reset(mouse_reset, m);
    if (m->hs) {
        qemu_input_handler_unregister(m->hs);
    }
    timer_free(m->timer);
    if (m->core) {
        sgi_mouse_free(m->core);
    }
}

static void mouse_class_init(ObjectClass *oc, const void *data)
{
    ChardevClass *cc = CHARDEV_CLASS(oc);

    cc->chr_open = mouse_chr_open;
    cc->chr_write = mouse_chr_write;
    cc->chr_accept_input = mouse_chr_accept_input;
}

void sgi_kbd_mouse_attach(DeviceState *scc)
{
    Chardev *kbd = qemu_chardev_new(SGI_KBD_CHARDEV_ID, TYPE_CHARDEV_SGI_KBD,
                                    NULL, NULL, &error_abort);
    Chardev *mouse = qemu_chardev_new(SGI_MOUSE_CHARDEV_ID,
                                      TYPE_CHARDEV_SGI_MOUSE, NULL, NULL,
                                      &error_abort);

    qdev_prop_set_chr(scc, "chrA", kbd);
    qdev_prop_set_chr(scc, "chrB", mouse);
}

static const TypeInfo sgi_kbd_mouse_types[] = {
    {
        .name = TYPE_CHARDEV_SGI_KBD,
        .parent = TYPE_CHARDEV,
        .instance_size = sizeof(SGIKbdChardev),
        .instance_finalize = kbd_finalize,
        .class_init = kbd_class_init,
    },
    {
        .name = TYPE_CHARDEV_SGI_MOUSE,
        .parent = TYPE_CHARDEV,
        .instance_size = sizeof(SGIMouseChardev),
        .instance_finalize = mouse_finalize,
        .class_init = mouse_class_init,
    },
};

DEFINE_TYPES(sgi_kbd_mouse_types)
