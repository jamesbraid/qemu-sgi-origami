/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The video breakout box's control slave: the one two-wire device behind the
 * TVO and DM5 options. Registers and ratings: vbob-hd-options.rst.
 */
#ifndef HW_MISC_SGI_VBOB_H
#define HW_MISC_SGI_VBOB_H

#include "hw/i2c/i2c.h"
#include "qom/object.h"

#define TYPE_SGI_VBOB "sgi-vbob"
OBJECT_DECLARE_SIMPLE_TYPE(SGIVbobState, SGI_VBOB)

/* The slave's 7-bit address: bus bytes 0xee to write and 0xef to read. */
#define SGI_VBOB_ADDRESS 0x77

/* A message is the length byte, a flag, a command and the payload. */
#define SGI_VBOB_MAX_BODY 0x28

struct SGIVbobState {
    I2CSlave parent_obj;

    /* The message being received: the bytes after the address. */
    uint8_t body[SGI_VBOB_MAX_BODY + 1];
    uint32_t body_len;
    bool done;                  /* the message has all its bytes */

    /* The last complete message, and counts of what arrived. */
    uint8_t last_flag;
    uint8_t last_command;
    uint8_t last_payload[SGI_VBOB_MAX_BODY];
    uint32_t last_payload_len;
    uint32_t messages;
    uint32_t malformed;
    uint32_t reply_reads;
};

#endif
