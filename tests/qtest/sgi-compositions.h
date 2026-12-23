/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * -M values for machines that are not a standard size of their product. A
 * module that says nothing of its processors has all of them.
 */
#ifndef SGI_COMPOSITIONS_H
#define SGI_COMPOSITIONS_H

#define SGI_MODULE(n, type, at) \
    ",modules." #n ".type=" type ",modules." #n ".at=" at

#define ORIGIN200_GIGACHANNEL \
    "origin200" SGI_MODULE(0, "origin200-gigachannel-module", "0")
#define ORIGIN200_GIGACHANNEL_LOOPBACK \
    "origin200" SGI_MODULE(0, "origin200-gigachannel-loopback-module", "0") \
    ",modules.0.nodes.0=1"

#define ORIGIN300_PCI_EXPANSION \
    "origin300" SGI_MODULE(0, "origin300-module", "1") \
    SGI_MODULE(1, "pci-expansion-module", "2")
#define ORIGIN300_NUMALINK_PCI_EXPANSION \
    "origin300" SGI_MODULE(0, "origin300-module", "1") \
    ",modules.0.nodes.0=2" SGI_MODULE(1, "origin300-module", "2") \
    ",modules.1.nodes.0=2" SGI_MODULE(2, "pci-expansion-module", "3") \
    SGI_MODULE(3, "numalink-module", "20")

/* Cables of ORIGIN300_PCI_EXPANSION and the routed machine, by their ends. */
#define EXPANSION_CABLE "module0-0-expansion-0-cable"
#define ROUTED_NODE0_CABLE "module0-0-router-1-cable"
#define ROUTED_NODE1_CABLE "module1-0-router-6-cable"
#define ROUTED_EXPANSION_CABLE "expansion-0-router-4-cable"

#define ORIGIN3200_WITH(brick, at) \
    "origin3200" SGI_MODULE(0, "c-brick", "001c04") \
    SGI_MODULE(1, "c-brick", "001c07") SGI_MODULE(2, "i-brick", "001i14") \
    SGI_MODULE(3, brick, at)
#define ORIGIN3200_TWO_IBRICKS ORIGIN3200_WITH("i-brick", "001i11")
#define ORIGIN3200_WITH_IXBRICK ORIGIN3200_WITH("ix-brick", "001i11")
#define ORIGIN3200_WITH_PBRICK ORIGIN3200_WITH("p-brick", "001p11")
#define ORIGIN3200_WITH_PXBRICK ORIGIN3200_WITH("px-brick", "001p11")
#define ORIGIN3200_XBRICK ORIGIN3200_WITH("x-brick", "001x11")

#define ORIGIN3400_TWO_PARTITIONS \
    "origin3400" SGI_MODULE(0, "c-brick", "001c04") \
    ",modules.0.partition=1" SGI_MODULE(1, "c-brick", "001c07") \
    ",modules.1.partition=2" SGI_MODULE(2, "i-brick", "001i16") \
    SGI_MODULE(3, "i-brick", "001i18") SGI_MODULE(4, "r-brick", "001r20")
#define ORIGIN3400_TWO_ROUTERS \
    "origin3400" SGI_MODULE(0, "c-brick", "001c04") \
    SGI_MODULE(1, "c-brick", "001c07") SGI_MODULE(2, "c-brick", "001c10") \
    SGI_MODULE(3, "c-brick", "001c13") SGI_MODULE(4, "i-brick", "001i16") \
    SGI_MODULE(5, "r-brick-six-port", "001r19") \
    SGI_MODULE(6, "r-brick-six-port", "001r25")

#define ORIGIN3900_MEMORY_NODE \
    "origin3900" SGI_MODULE(0, "cx-brick", "001c07") \
    ",modules.0.nodes.0=4,modules.0.nodes.1=4,modules.0.nodes.2=4" \
    ",modules.0.nodes.3=0" SGI_MODULE(1, "i-brick", "001i16")
#define ORIGIN3900_WITH_IXBRICK \
    "origin3900" SGI_MODULE(0, "cx-brick", "001c07") \
    SGI_MODULE(1, "ix-brick", "001i16")

#define SGI_CABLE(n, a, b) \
    ",cables." #n ".ends.0=" a ",cables." #n ".ends.1=" b

/*
 * Two R-bricks joined by all four router ports, which no manual sells as an
 * Origin 3800 of this size.
 */
#define ORIGIN3800_HIGH_BANDWIDTH \
    "origin3800" \
    SGI_MODULE(0, "c-brick", "001c10") \
    SGI_MODULE(1, "c-brick", "001c13") \
    SGI_MODULE(2, "c-brick", "001c16") \
    SGI_MODULE(3, "c-brick", "001c21") \
    SGI_MODULE(4, "c-brick", "001c24") \
    SGI_MODULE(5, "c-brick", "001c29") \
    SGI_MODULE(6, "c-brick", "001c32") \
    SGI_MODULE(7, "c-brick", "001c35") \
    SGI_MODULE(8, "i-brick", "001i04") \
    SGI_MODULE(9, "r-brick", "001r19") \
    SGI_MODULE(10, "r-brick", "001r27") \
    SGI_CABLE(0, "001r19/1", "001r27/1") \
    SGI_CABLE(1, "001r19/6", "001r27/6") \
    SGI_CABLE(2, "001r19/7", "001r27/7") \
    SGI_CABLE(3, "001r19/8", "001r27/8") \
    SGI_CABLE(4, "001c10/link", "001r19/2") \
    SGI_CABLE(5, "001c13/link", "001r19/3") \
    SGI_CABLE(6, "001c16/link", "001r19/4") \
    SGI_CABLE(7, "001c21/link", "001r19/5") \
    SGI_CABLE(8, "001c24/link", "001r27/2") \
    SGI_CABLE(9, "001c29/link", "001r27/3") \
    SGI_CABLE(10, "001c32/link", "001r27/4") \
    SGI_CABLE(11, "001c35/link", "001r27/5") \
    SGI_CABLE(12, "001c10/xio", "001i04/a")

#endif /* SGI_COMPOSITIONS_H */
