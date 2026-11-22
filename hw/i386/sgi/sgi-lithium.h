/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI Lithium, the Visual Workstation I/O chip: two PCI bridges and audio. */
#ifndef HW_I386_SGI_SGI_LITHIUM_H
#define HW_I386_SGI_SGI_LITHIUM_H

#include "hw/core/sysbus.h"
#include "hw/pci/pci.h"
#include "qom/object.h"

#define TYPE_SGI_LITHIUM "sgi-lithium"
OBJECT_DECLARE_SIMPLE_TYPE(SGILithiumState, SGI_LITHIUM)

/*
 * Sysbus MMIO region indices, and where the machine maps each. The regions
 * with a port number go into the CPU I/O space, the rest into memory.
 */
#define SGI_LITHIUM_MMIO_WINDOW_A 0     /* 0xfc000000, 4 KiB */
#define SGI_LITHIUM_MMIO_WINDOW_B 1     /* 0xfd000000, 4 KiB */
#define SGI_LITHIUM_MMIO_PCI_MEM_A 2    /* 0xf0000000, 64 MiB */
#define SGI_LITHIUM_MMIO_PCI_MEM_B 3    /* 0xf4000000, 64 MiB */
#define SGI_LITHIUM_MMIO_PCI_IO_A 4     /* port 0x8000, 0x8000 ports */
#define SGI_LITHIUM_MMIO_PCI_IO_B 5     /* port 0, 0x8000 ports */
#define SGI_LITHIUM_MMIO_CFG_ADDR 6     /* port 0xcf8, 4 ports */
#define SGI_LITHIUM_MMIO_CFG_DATA 7     /* port 0xcfc, 4 ports */
#define SGI_LITHIUM_MMIO_GENERATION 8   /* 0xff01c000, 4 KiB */

#define SGI_LITHIUM_WINDOW_A_BASE 0xfc000000
#define SGI_LITHIUM_WINDOW_B_BASE 0xfd000000
#define SGI_LITHIUM_PCI_MEM_A_BASE 0xf0000000
#define SGI_LITHIUM_PCI_MEM_B_BASE 0xf4000000
#define SGI_LITHIUM_PCI_IO_A_BASE 0x8000
#define SGI_LITHIUM_PCI_IO_B_BASE 0x0000
#define SGI_LITHIUM_CFG_ADDR_PORT 0xcf8
#define SGI_LITHIUM_CFG_DATA_PORT 0xcfc
#define SGI_LITHIUM_GENERATION_BASE 0xff01c000

/*
 * The PCI buses: bridge B, bus 0 and the PIIX4's, is named "pci.0", and
 * bridge A "pci.1". Both are found with sgi_lithium_pci_bus() once realized.
 */
#define SGI_LITHIUM_BRIDGE_A 0
#define SGI_LITHIUM_BRIDGE_B 1
PCIBus *sgi_lithium_pci_bus(SGILithiumState *s, unsigned bridge);

/*
 * GPIO outputs, unnamed, numbered by Cobalt interrupt controller entry: 0 to
 * 15, the entries a bridge can raise. Connect output n to Cobalt input n.
 * GPIO inputs, unnamed and numbered the same way, carry sources that are not
 * PCI functions (the IDE channels, the 8259 pair); the bridge enable bit for
 * the entry gates them like a PCI source.
 */
#define SGI_LITHIUM_LINES 16

/* The "dma-memory" link property names the memory bus masters reach. */

/* The audio engine is a second sysbus device. It raises no interrupt. */
#define TYPE_SGI_LITHIUM_AUDIO "sgi-lithium-audio"
OBJECT_DECLARE_SIMPLE_TYPE(SGILithiumAudioState, SGI_LITHIUM_AUDIO)

#define SGI_LITHIUM_AUDIO_MMIO_REGS 0       /* 0xff001000, 4 KiB */
#define SGI_LITHIUM_AUDIO_MMIO_SILENCE 1    /* 0xff00f000, 4 KiB */
#define SGI_LITHIUM_AUDIO_MMIO_WORDS 2      /* 0xff010000, 4 KiB */
#define SGI_LITHIUM_AUDIO_MMIO_WINDOW 3     /* 0xff018000, 16 KiB */

#define SGI_LITHIUM_AUDIO_REGS_BASE 0xff001000
#define SGI_LITHIUM_AUDIO_SILENCE_BASE 0xff00f000
#define SGI_LITHIUM_AUDIO_WORDS_BASE 0xff010000
#define SGI_LITHIUM_AUDIO_WINDOW_BASE 0xff018000

#endif
