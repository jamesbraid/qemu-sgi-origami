/* SPDX-License-Identifier: BSD-3-Clause */
/* Idle detection without the idle-detect library: no CPU can opt in. */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "idle-detect.h"

bool mips_idle_detect_attach(MIPSCPU *cpu, Error **errp)
{
    error_setg(errp, "idle-detect needs QEMU built with the SGI engine "
               "crates (Rust)");
    return false;
}

bool mips_idle_detect_parked(MIPSCPU *cpu)
{
    return false;
}

void mips_idle_detect_exception(MIPSCPU *cpu, uint64_t pc)
{
    g_assert_not_reached();
}

void mips_idle_detect_breakpoint(MIPSCPU *cpu)
{
    g_assert_not_reached();
}

void mips_idle_detect_reset(MIPSCPU *cpu)
{
    g_assert_not_reached();
}
