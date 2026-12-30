/* SPDX-License-Identifier: BSD-3-Clause */
/* An SN2 brick's L1 controller: one link per node, one per CR-brick router. */
#ifndef HW_MISC_SGI_L1_SN2_H
#define HW_MISC_SGI_L1_SN2_H

#include "qom/object.h"
#include "qemu/bitops.h"

#define TYPE_SGI_L1_SN2 "sgi-l1-sn2"
OBJECT_DECLARE_SIMPLE_TYPE(SGIL1SN2State, SGI_L1_SN2)

/* The link chardev the device creates, for the node 16550's "chardev". */
typedef struct Chardev Chardev;
Chardev *sgi_l1_sn2_link(SGIL1SN2State *s);
/* The chardev of link @index, which is also the slab its node answers as. */
Chardev *sgi_l1_sn2_link_at(SGIL1SN2State *s, unsigned index);

/*
 * The chardev of a CR-brick router's mailbox, @router 0 or 1. The L1 answers
 * it as slab 4 or 5, after the four nodes.
 */
Chardev *sgi_l1_sn2_router_link(SGIL1SN2State *s, unsigned router);

/* An L1 with several links starts, and resets, outside console mode. */
static inline bool sgi_l1_sn2_starts_at_prompt(uint32_t links)
{
    return links > 1;
}

/* The key that enters console mode: Ctrl-D. */
#define SGI_L1_SN2_CONSOLE_KEY 4

/* The SH_SCRATCH2 word: rack, bay, slab, partition, low byte 0x6c. */
static inline uint64_t sgi_l1_sn2_identity_word_slab(unsigned rack,
                                                     unsigned bay,
                                                     unsigned slab,
                                                     unsigned partition)
{
    return ((uint64_t)(rack >> 6 & 0xf) << 32) |
           ((uint64_t)(rack & 0x1ff) << 26) |
           ((uint64_t)(bay & 0x3f) << 20) |
           ((uint64_t)(slab & 0x7) << 16) |
           ((uint64_t)(partition & 0xff) << 8) | 0x6c;
}

/* The same word for a blade: the SHub 2 PROM takes its slot from bits 38:35. */
static inline uint64_t sgi_l1_sn2_identity_word_blade(unsigned rack,
                                                      unsigned bay,
                                                      unsigned slot,
                                                      unsigned slab,
                                                      unsigned partition)
{
    return (uint64_t)(slot & 0xf) << 35 |
           (sgi_l1_sn2_identity_word_slab(rack, bay, slab, partition) &
            MAKE_64BIT_MASK(0, 35));
}

static inline uint64_t sgi_l1_sn2_identity_word(unsigned rack, unsigned bay,
                                                unsigned partition)
{
    return sgi_l1_sn2_identity_word_slab(rack, bay, 0, partition);
}

#endif
