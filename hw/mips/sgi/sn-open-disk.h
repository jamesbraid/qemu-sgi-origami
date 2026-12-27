/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Shared SGI Volume Header, EFS, XFS, and ELF64 disk/CD kernel loader for
 * open-source SN0 (IP27) and SN1 (IP35) PROM boot.
 */

#ifndef HW_MIPS_SGI_SN_OPEN_DISK_H
#define HW_MIPS_SGI_SN_OPEN_DISK_H

#include "hw/core/boards.h"

typedef struct SNOpenDiskResult {
    uint64_t entry;
    char root_dev[32];
    char boot_path[128];
} SNOpenDiskResult;

uint64_t sgi_sn_open_load_elf64_buf(uint8_t *ram0, uint64_t ram0_size,
                                    const uint8_t *data, size_t len,
                                    const char *label);

uint64_t sgi_sn_open_load_elf64_file(uint8_t *ram0, uint64_t ram0_size,
                                     const char *filename);

bool sgi_sn_open_boot_disk(MachineState *machine,
                           uint8_t *ram0, uint64_t ram0_size,
                           const char *arch_kernel,
                           const char *explicit_path,
                           SNOpenDiskResult *out);

#endif
