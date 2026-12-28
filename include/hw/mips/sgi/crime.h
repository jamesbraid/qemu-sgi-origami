/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_CRIME_H
#define HW_MIPS_SGI_CRIME_H

#include "hw/core/sysbus.h"
#include "hw/display/sgi/sgi-ram.h"
#include "hw/mips/sgi/crime-engine.h"
#include "hw/mips/sgi/crime-iris.h"
#include "hw/mips/sgi/regs/crime.h"
#include "qapi/error.h"
#include "qemu/timer.h"

#define TYPE_SGI_CRIME "sgi-crime"
#define SGI_CRIME_BANK_COUNT CRIME_MEM_BANK_CONTROL_COUNT
OBJECT_DECLARE_SIMPLE_TYPE(SGICrimeState, SGI_CRIME)

void sgi_crime_update_mace_inputs(DeviceState *dev, uint16_t mask,
                                  uint16_t value);

/* The one CRIME in the machine, NULL if there is none or more than one. */
SGICrimeState *sgi_crime_find(void);
/* Finish queued drawing before the GBE reads RAM; a no-op without a CRIME. */
void sgi_crime_drain_scan_out(SGICrimeState *crime);
/*
 * Record a memory address error and raise its interrupt. status is one
 * MEM_ERROR_STAT requester (with its ID) and one INVALID_ADDR type; BQL held.
 */
void sgi_crime_memory_address_error(SGICrimeState *s, hwaddr address,
                                    uint32_t status);
/*
 * A MACE DMA block calls this after a transfer to an unmatched address; it
 * replaces the processor attribution the failed access recorded.
 */
void sgi_crime_memory_error(DeviceState *dev, hwaddr address, bool write,
                            uint8_t mace_id);
/* False for a monitor or debugger access, which must change no guest state. */
bool sgi_crime_guest_access(MemTxAttrs attrs);
/* For a MACE block whose DMA returned @result and left CRIME naming the CPU. */
void sgi_crime_mace_dma_result(MemTxResult result, uint8_t mace_id);

/* MACE source IDs; inferred, see the CRIME manual page. */
#define SGI_CRIME_MACE_VIDEO_IN1   0x01
#define SGI_CRIME_MACE_VIDEO_IN2   0x03
#define SGI_CRIME_MACE_VIDEO_OUT   0x05
#define SGI_CRIME_MACE_ETH_TX_DATA 0x09
#define SGI_CRIME_MACE_ETH_STATUS  0x0a
#define SGI_CRIME_MACE_ETH_RX_DATA 0x0d
#define SGI_CRIME_MACE_ETH_TX_RING 0x0e /* plus the slot's low bit */
#define SGI_CRIME_MACE_AUDIO_OUT1  0x12 /* output 2 follows */
#define SGI_CRIME_MACE_SERIAL_TX   0x14 /* plus the port */
#define SGI_CRIME_MACE_PARALLEL    0x16
#define SGI_CRIME_MACE_AUDIO_IN    0x17
#define SGI_CRIME_MACE_SERIAL_RX   0x18 /* plus the port */
#define SGI_CRIME_MACE_PCI         0x20 /* the first of 16 buffers */

typedef struct CrimeMigrationState {
    uint32_t hardware;
    uint32_t enable;
    uint32_t software;
    uint32_t timer_base;
    uint32_t timer_fraction;
} CrimeMigrationState;

typedef struct CrimeProfileState {
    uint32_t inputs;
    uint32_t latched;
    uint64_t cpu_error_address;
    uint32_t cpu_error_status;
    uint32_t memory_error_status;
    uint32_t memory_error_address;
} CrimeProfileState;

typedef struct CrimeUnclaimed {
    MemoryRegion mr;
    struct SGICrimeState *crime;
    hwaddr base;
} CrimeUnclaimed;

struct SGICrimeState {
    SysBusDevice parent_obj;
    MemoryRegion registers;
    MemoryRegion *ram;
    SGIRamProvider *ram_provider;
    MemoryRegion *alias_target;
    MemoryRegion *decoded_carrier;
    MemoryRegion *alias_carrier;
    MemoryRegion low_ram;
    MemoryRegion full_ram;
    MemoryRegion no_ecc_ram;
    MemoryRegion no_ecc_repeat;
    MemoryRegion high_ram;
    MemoryRegion carrier_low_ram;
    MemoryRegion carrier_high_ram;
    MemoryRegion carrier_full_ram;
    MemoryRegion carrier_no_ecc_ram;
    MemoryRegion decoded_ram;
    /* The banks alone, so a view of them can answer a miss itself. */
    MemoryRegion ram_banks;
    MemoryRegion invalid_ram;
    CrimeUnclaimed unclaimed[2];
    MemoryRegion reset_low_ram;
    MemoryRegion bank_ram[SGI_CRIME_BANK_COUNT];
    MemoryRegion wrong_geometry[SGI_CRIME_BANK_COUNT];
    MemoryRegion bank_wrap[SGI_CRIME_BANK_COUNT][3];
    MemoryRegion empty_bank[SGI_CRIME_BANK_COUNT];
    /* 128 MiB banks come first, then 32 MiB banks. */
    unsigned big_banks;
    unsigned banks;
    qemu_irq cpu_ip[5];
    uint32_t inputs;
    uint32_t latched;
    uint32_t cpu_error_status;
    uint64_t cpu_error_address;
    uint32_t hardware;
    uint32_t enable;
    uint32_t software;
    uint32_t timer_base;
    uint32_t timer_fraction;
    int64_t timer_epoch_ns;
    uint32_t memory_error_status;
    uint32_t memory_error_address;
    /* The writable control bits and the refresh count. */
    uint16_t control;
    uint16_t refresh;
    /* The watchdog register as of the epoch. */
    uint32_t watchdog;
    uint32_t incoming_watchdog;
    /* Stream values, applied only once the whole stream is accepted. */
    uint16_t incoming_control;
    uint16_t incoming_refresh;
    uint32_t incoming_ib_control;
    bool incoming_ib_programmed;
    uint16_t incoming_bank_control[SGI_CRIME_BANK_COUNT];
    bool incoming_reset_low_ram_active;
    /* The interface buffer control word holds the interrupt thresholds. */
    uint32_t ib_control;
    bool ib_programmed;
    int64_t watchdog_epoch_ns;
    QEMUTimer watchdog_timer;
    qemu_irq cpu_soft_reset;
    bool system_state_received;
    uint8_t ecc_replacement;
    uint64_t incoming_ecc_replacement;
    bool ecc_state_received;
    uint64_t decoded_base;
    uint64_t alias_base;
    uint16_t bank_control[SGI_CRIME_BANK_COUNT];
    uint8_t interface_revision;
    uint8_t transfer_policy;
    uint8_t profile_id;
    uint8_t configuration;
    bool legacy_software;
    bool cpu_big_endian;
    bool profile_state_received;
    CrimeProfileState incoming_profile;
    bool eight_128m_banks;
    bool reset_low_ram_approx;
    bool reset_low_ram_active;
    bool empty_renderer_status;
    bool functional_memory_transfer;
    bool transfer_state_received;
    bool render_state_received;
    bool bank_state_received;
    CrimeEngine engine;
    CrimeEngineHost engine_host;
    /* The iris renderer, when x-engine is iris; the legacy engine is unused. */
    bool iris_selected;
    /* Threads the iris engine draws on in all; 0 keeps its default. */
    uint32_t iris_threads;
    CrimeIris *iris;
    CrimeIrisHost iris_host;
    /* Test aid: microseconds the engine waits before each MTE transfer. */
    uint32_t iris_transfer_lag_us;
    VMChangeStateEntry *iris_vm_state;
    /* The engine's threads are ended (machine stopped or state saved). */
    bool iris_halted;
    uint64_t map_generation;
    QEMUBH *iris_bh;
    /* Set by the engine thread at busy, taken by the BH raising idle. */
    bool iris_active;
    /* The last status read found it busy and nothing was written since. */
    bool iris_polled_busy;
    bool iris_state_received;
    /* The engine's state for the stream: allocated by save, or by load. */
    uint32_t iris_state_words;
    uint32_t *iris_state;
    /* The last RAM page the engine resolved, valid within one engine entry. */
    uint64_t resolve_bus;
    uint64_t resolve_identity;
    bool resolve_valid;
    /* RAM stored to but not yet reported dirty; empty when mark_end is 0. */
    uint64_t mark_start;
    uint64_t mark_end;
    QEMUTimer drain_deadline;
    CrimeRenderState incoming_render;
    CrimeMigrationState incoming;
    CrimeTransferState incoming_transfer;
    uint32_t incoming_memory_error_status;
    uint32_t incoming_memory_error_address;
    /* Whether the last unmatched-bank access set the error registers. */
    bool miss_recorded;
    bool prom_id_word;
    bool alias_profile;
    bool carrier_aliases_initialized;
    bool ram_aliases_initialized;
    bool ram_aliases_mapped;
};

#endif
