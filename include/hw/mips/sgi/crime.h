/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_CRIME_H
#define HW_MIPS_SGI_CRIME_H

#include "hw/core/sysbus.h"
#include "hw/display/sgi/sgi-ram.h"
#include "hw/mips/sgi/crime-engine.h"
#include "hw/mips/sgi/crime-iris.h"
#include "hw/mips/sgi/regs/crime.h"
#include "hw/mips/sgi/sgi-clock.h"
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
    MemoryRegion high_ram;
    MemoryRegion carrier_low_ram;
    MemoryRegion carrier_high_ram;
    MemoryRegion carrier_full_ram;
    MemoryRegion carrier_no_ecc_ram;
    MemoryRegion decoded_ram;
    MemoryRegion invalid_ram;
    MemoryRegion reset_low_ram;
    MemoryRegion bank_ram[SGI_CRIME_BANK_COUNT];
    MemoryRegion wrong_geometry[SGI_CRIME_BANK_COUNT];
    MemoryRegion bank_wrap[SGI_CRIME_BANK_COUNT][3];
    MemoryRegion empty_bank[SGI_CRIME_BANK_COUNT];
    uint64_t bank_size;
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
    char *timer_clock_name;
    SGIClockSource timer_clock;
    uint32_t memory_error_status;
    uint32_t memory_error_address;
    uint8_t control_check;
    uint8_t incoming_control_check;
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
    /* Raise the renderer idle and empty edges the legacy engine leaves out. */
    bool iris_irq;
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
    bool prom_id_word;
    bool alias_profile;
    bool carrier_aliases_initialized;
    bool ram_aliases_initialized;
    bool ram_aliases_mapped;
};

/* Pure qtest observation of the selected coverage approximation. */
bool sgi_crime_line_coverage(SGICrimeState *s, int x, int y, uint64_t *bits);

#endif
