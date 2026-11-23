/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Intel PIIX4 as the Visual Workstation wires it.
 */

#ifndef HW_I386_SGI_PIIX4_H
#define HW_I386_SGI_PIIX4_H

#define TYPE_SGI_PIIX4 "sgi-piix4-isa"
/* Its power management function, created by the device itself. */
#define TYPE_SGI_PIIX4_PM "sgi-piix4-pm"
/* Its USB function, created by the device itself. */
#define TYPE_SGI_PIIX4_USB "sgi-piix4-usb-uhci"

/* Named GPIO output "gpo": line n is GPO[n]. */
#define SGI_PIIX4_GPO_LINES 31

/* Named GPIO output "ide-irq": the primary and secondary channels. */
#define SGI_PIIX4_IDE_CHANNELS 2

/*
 * Lines of the output "bios-decode" and bits of its property. The top 64 KiB
 * below 4 GiB always decodes.
 */
enum {
    SGI_PIIX4_BIOS_LOWER,    /* 0xfffe0000-0xfffeffff, XBCS bit 6 */
    SGI_PIIX4_BIOS_EXTENDED, /* 0xfff80000-0xfffdffff, XBCS bit 7 */
    SGI_PIIX4_BIOS_1M,       /* 0xfff00000-0xfff7ffff, XBCS bit 9 */
    SGI_PIIX4_BIOS_WRITE,    /* BIOSCS# on writes too, XBCS bit 2 */
    SGI_PIIX4_BIOS_LINES
};

#endif
