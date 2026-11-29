/* SPDX-License-Identifier: BSD-3-Clause */
/* The Visual Workstation's analog video chips behind an I2C master. */
#ifndef HW_I386_SGI_SGI_JACK_H
#define HW_I386_SGI_SGI_JACK_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_JACK "sgi-jack"
OBJECT_DECLARE_SIMPLE_TYPE(SGIJackState, SGI_JACK)

#define SGI_JACK_BASE 0xff005000
#define SGI_JACK_SIZE 0x20

/* Mirror of the Rust structure; sgi_jack_size() checks it. */
typedef struct SGIJackCore {
    uint32_t reg[SGI_JACK_SIZE / 4];
    uint32_t phase, chip, pointer;
    uint8_t decoder[0x20];
    uint8_t encoder[0x80];
    uint32_t expander;
} SGIJackCore;

/* Present the serial digital board's expander byte; set before realize. */
void sgi_jack_set_sd1100(SGIJackState *s, bool fitted);

size_t sgi_jack_size(void);
void sgi_jack_reset(SGIJackCore *s);
void sgi_jack_fit_sd1100(SGIJackCore *s);
uint32_t sgi_jack_read(const SGIJackCore *s, uint32_t off);
void sgi_jack_write(SGIJackCore *s, uint32_t off, uint32_t val,
                    uint32_t lanes);

#endif
