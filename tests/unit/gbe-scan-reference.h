/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef TESTS_GBE_SCAN_REFERENCE_H
#define TESTS_GBE_SCAN_REFERENCE_H
#include "hw/display/sgi/gbe-scan.h"

void frozen_gbe_scan_resolve_row(GBEScan *scan, const GBEScanHost *host,
                                 unsigned y, uint32_t *dst);
#endif
