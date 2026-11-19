/*
 * A test hook for the KONA shell's fault path, in rust/sgi-gpu/src/kona.rs.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_DISPLAY_SGI_GPU_KONA_H
#define HW_DISPLAY_SGI_GPU_KONA_H

#include "iris_engine.h"

/*
 * Kind 0 panics inside the engine (contained as a device fault), 1 reports
 * the GPU lost. Returns what the call answers.
 */
int sgi_kona_test_fault(IrisEngine *eng, uint32_t kind);

#endif
