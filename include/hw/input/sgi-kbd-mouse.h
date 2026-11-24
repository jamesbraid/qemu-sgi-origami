/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_INPUT_SGI_KBD_MOUSE_H
#define HW_INPUT_SGI_KBD_MOUSE_H

#include "hw/core/qdev.h"

#define TYPE_CHARDEV_SGI_KBD   "chardev-sgi-kbd"
#define TYPE_CHARDEV_SGI_MOUSE "chardev-sgi-mouse"
#define SGI_KBD_CHARDEV_ID     "sgi-indigo-kbd"
#define SGI_MOUSE_CHARDEV_ID   "sgi-indigo-mouse"

enum { SGI_KBD_TIMER_KEEP, SGI_KBD_TIMER_ARM, SGI_KBD_TIMER_CANCEL };

typedef struct SGIKeyboardInfo {
    uint8_t lamps;
    uint8_t dip;
    bool auto_repeat;
    bool legacy;
    uint32_t short_beeps;
    uint32_t long_beeps;
} SGIKeyboardInfo;

void *sgi_kbd_new(void);
void sgi_kbd_free(void *k);
void sgi_kbd_reset(void *k);
void sgi_kbd_host_byte(void *k, uint8_t byte);
void sgi_kbd_key(void *k, uint8_t number, bool down);
void sgi_kbd_repeat(void *k);
bool sgi_kbd_pop(void *k, uint8_t *byte);
int sgi_kbd_take_timer(void *k, uint64_t *ns);
void sgi_kbd_info(void *k, SGIKeyboardInfo *info);
void sgi_kbd_configure(void *k, uint8_t dip, bool legacy);

void *sgi_mouse_new(void);
void sgi_mouse_free(void *m);
void sgi_mouse_reset(void *m);
void sgi_mouse_motion(void *m, int32_t dx, int32_t dy);
void sgi_mouse_button(void *m, uint8_t mask, bool down);
bool sgi_mouse_packet(void *m);
bool sgi_mouse_pending(void *m);
bool sgi_mouse_pop(void *m, uint8_t *byte);

/* Put the keyboard on an SGI Z85C30's channel A and the mouse on B. */
void sgi_kbd_mouse_attach(DeviceState *scc);

#endif
