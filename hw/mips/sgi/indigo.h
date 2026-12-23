/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* The Indigo: the IP20 board (indigo.c) and the IP12 board (indigo-r3000.c). */
#ifndef HW_MIPS_SGI_INDIGO_H
#define HW_MIPS_SGI_INDIGO_H

#include "hw/core/boards.h"
#include "system/block-backend.h"
#include "hw/misc/sgi-mc.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-graphics.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/mips/sgi/sgi-selection.h"

/* The catalogue product, and the machine type's name. */
#define INDIGO_PRODUCT    "indigo"
/* The test device that drives the IP20 board's memory controller. */
#define INDIGO_MC_GDMA_TEST "sgi-mc-gdma-test"
#define INDIGO_PROM_BASE  0x1fc00000ULL
#define INDIGO_INT2_BASE  0x1fb801c0ULL
#define INDIGO_HPC1_BASE  0x1fb80000ULL
/* Two Z85C30 blocks, one register to a 32-bit slot; the third is not fitted. */
#define INDIGO_SCC_OFFSET 0xd00
#define INDIGO_SCC_BLOCKS 2
#define INDIGO_SCC_SIZE   0x10
/* The clock's 32 registers, one byte to a 32-bit slot. */
#define INDIGO_RTC_OFFSET 0xe00
/* INT2 local 0 bit 5 takes the blocks' interrupts, ORed. */
#define INDIGO_INT2_SERIAL 5
/* The WD33C93's two byte ports, and its interrupt in INT2 local 0. */
#define INDIGO_SCSI_OFFSET 0x120
#define INDIGO_INT2_SCSI 2
/* The Ethernet chip's eight registers, and its interrupt in INT2 local 0. */
#define INDIGO_ENET_OFFSET 0x100
#define INDIGO_INT2_ENET 3
/* The GIO bus's three interrupt lines, shared by the slots. */
#define INDIGO_GIO_LINES  3
#define INDIGO_GIO_SLOTS  3
/* The DSP's interrupt is INT2 local 1 bit 4, source line 8 + 4. */
#define INDIGO_INT2_DSP 12
/* The Express board's retrace status is INT2's VME status bit 0, line 16. */
#define INDIGO_INT2_RETRACE_STATUS 16
/* The graphics window: Entry boards at its end, 32 KiB a head; Express all. */
#define INDIGO_GFX_BASE   0x1f000000ULL
#define INDIGO_GFX_SIZE   (4 * MiB)
#define INDIGO_LG1_BASE   0x1f3f0000ULL
#define INDIGO_LG1_SIZE   0x8000ULL
#define INDIGO_LG1_HEADS  2
/* The empty option slots, 0x1f400000 up to the HPC1 windows' bases. */
#define INDIGO_OPTION_BASE 0x1f400000ULL
#define INDIGO_OPTION_SIZE (6 * MiB)

typedef struct IndigoGioWindow {
    const char *what;
    hwaddr base;
    SGIMCState *mc;
    unsigned logged;
    GHashTable *seen;
} IndigoGioWindow;

/* A GIO window nothing answers raises PIC1's bus error; graphics is silent. */
typedef struct IndigoEmptyGio {
    const char *what;
    hwaddr base;
    DeviceState *pic1;
    bool silent;
    unsigned logged;
} IndigoEmptyGio;

/* The board processor= picked; set once the machine initialises. */
typedef enum IndigoBoard {
    INDIGO_BOARD_IP20,
    INDIGO_BOARD_IP12,
} IndigoBoard;

typedef struct IndigoMachineState {
    MachineState parent;
    IndigoBoard board;
    /* What the machine properties ask for, and the machine they give. */
    SGISelection selection;
    SGIMachineBuild *build;
    MemoryRegion ram_alias;
    MemoryRegion prom;
    MemoryRegion gio_graphics;
    MemoryRegion gio_options;
    IndigoGioWindow gfx_window;
    IndigoGioWindow option_window;
    SGIGraphicsPipes pipes;
    /* The Entry board at each head of the graphics window, by head. */
    DeviceState *lg1[INDIGO_LG1_HEADS];
    /* The Express board, which takes the whole window. */
    DeviceState *gr2;
    /* mac=, or NULL for the derived default. */
    char *mac;
    SGIBoardIdentityInputs identity;
    /* Catalogue storage item name -> the block node or drive it binds. */
    GHashTable *storage;
    /* nvram0's block backend; NULL without a store or before migration ends. */
    BlockBackend *nvram;
    DeviceState *nvram_hpc1;
    /* aud1= is the IP12 board's; aud1_set lets the IP20 board refuse it. */
    bool aud1;
    bool aud1_set;
    /* IP12 board only. */
    MemoryRegion board_id;
    MemoryRegion gio_empty[3];
    IndigoEmptyGio empty[3];
    DeviceState *hpc1;
} IndigoMachineState;

/* Refuse -kernel, a bad identity or store, and a RAM size the board lacks. */
void indigo_check_launch(MachineState *machine);
/* -bios as a read-only PROM of exactly @size bytes at 0x1fc00000. */
void indigo_load_prom(IndigoMachineState *s, uint64_t size);
void indigo_cpu_reset(void *opaque);

/* The IP12 board: its init, and what a graphics board adds to it. */
void indigo_r3000_init(MachineState *machine);
void indigo_r3000_plugged(IndigoMachineState *s);
/* The graphics reset line the memory controller drives, to each board. */
void indigo_gfx_reset(void *opaque, int n, int level);

/* An HPC1 window at @base; the first one carries the board's parts. */
DeviceState *indigo_create_hpc1(MachineState *machine, const char *name,
                                hwaddr base, bool present);
/* Open nvram0 and give @hpc1 the serial EEPROM's contents and its writer. */
void indigo_bind_nvram(IndigoMachineState *s, DeviceState *hpc1);
/* INT2, mapped; the board wires its four outputs and the sources it has. */
DeviceState *indigo_create_int2_device(MachineState *machine);
void indigo_create_gio_irqs(MachineState *machine, DeviceState *int2);
void indigo_create_scc(MachineState *machine, DeviceState *int2);
void indigo_wire_dsp(MachineState *machine, DeviceState *int2);
DeviceState *indigo_audio_new(MachineState *machine);
void indigo_audio_realize(MachineState *machine, DeviceState *audio);
void indigo_create_rtc(MachineState *machine);
void indigo_create_scsi(MachineState *machine, DeviceState *int2);
/* The station address is bytes @eaddr_offset to +5 of the serial EEPROM. */
void indigo_create_enet(MachineState *machine, DeviceState *int2,
                        unsigned eaddr_offset);

#endif
