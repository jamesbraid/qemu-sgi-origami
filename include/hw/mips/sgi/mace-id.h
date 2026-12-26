/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_MACE_ID_H
#define HW_MIPS_SGI_MACE_ID_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_MACE_ID "sgi-mace-id"
OBJECT_DECLARE_SIMPLE_TYPE(SGIMACEIDState, SGI_MACE_ID)

/* The Rust core's whole state, so a load resumes a half-done identity read. */
typedef struct SGIMACEIDMigrationState {
    int64_t low_start_ns;
    int64_t startup_low_start_ns;
    int64_t high_start_ns;
    int64_t presence_start_ns;
    int64_t presence_end_ns;
    int64_t sample_start_ns;
    int64_t sample_end_ns;
    uint32_t led_control;
    bool password_clear_input;
    bool flash_write_enabled;
    bool released;
    bool high_seen;
    bool reset_ready;
    bool startup_pending;
    bool startup_low_valid;
    bool session;
    bool slot_pull;
} SGIMACEIDMigrationState;

enum {
    SGI_MACE_ID_WRITE_DECODE_ERROR = -1,
    SGI_MACE_ID_WRITE_NOOP = -2,
};

/* Rust writes return the flash IRQ level, or one of the negative results. */

/* The control bits of the miscellaneous register, as last written. */
uint32_t sgi_mace_id_misc(DeviceState *dev);

void *sgi_mace_id_new(void *bus, bool part, bool misc_word_pio,
                      bool password_clear_input);
void sgi_mace_id_free(void *core);
void sgi_mace_id_set_input(void *core, bool level);
bool sgi_mace_id_reset(void *core);
/* The line level the guest drives: true once it has released the line. */
bool sgi_mace_id_released(void *core);
int sgi_mace_id_read(void *core, int64_t now, uint64_t offset, uint32_t size,
                     uint64_t *value);
/* @left_out: host stalls that @now leaves out since the last edge. */
int sgi_mace_id_write(void *core, int64_t now, int64_t left_out,
                      uint64_t offset, uint32_t size, uint64_t value);
/* Saved timestamps are offsets from @now, the line clock at save. */
void sgi_mace_id_export(void *core, int64_t now,
                        SGIMACEIDMigrationState *state);
/* Returns the flash write-enable level, or -1 for state it rejects. */
int sgi_mace_id_import(void *core, int64_t now,
                       const SGIMACEIDMigrationState *state);

#endif
