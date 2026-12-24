/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Task-priority patching for Windows guests (docs: visual-workstation.rst).
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/datadir.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "system/address-spaces.h"
#include "system/hw_accel.h"
#include "system/kvm.h"
#include "system/physmem.h"
#include "system/qtest.h"
#include "cpu.h"
#include "trace.h"
#include "visws-tpr.h"

#define TPR_ROM 0xd8000
#define KERNEL_BASE 0x80000000u
#define VAPIC_PORT 0x7e
#define PAGE 0x1000
#define KPCR_SELF 0x1c
/* Looking at the guest costs a state sync, so look at every 64th write. */
#define TRY_EVERY 64
/* A guest that is no Windows kernel stops being looked at after this many. */
#define MAX_TRIES 4096

struct VisWSTPR {
    uint8_t *image;
    gsize size;
    gsize sig_off;
    bool done;
    unsigned writes;
    unsigned tries;
};

/* MinGW has no memmem(). */
static bool find_signature(VisWSTPR *tpr)
{
    for (tpr->sig_off = 0; tpr->sig_off + 8 <= tpr->size; tpr->sig_off++) {
        if (!memcmp(tpr->image + tpr->sig_off, "kvm aPiC", 8)) {
            return true;
        }
    }
    return false;
}

VisWSTPR *visws_tpr_new(MachineState *machine)
{
    g_autofree char *path = NULL;
    VisWSTPR *tpr;
    MemoryRegionSection port;

    /* A qtest keeps the patcher under TCG so CI can check the install. */
    if (machine->smp.cpus != 1 || !(kvm_enabled() || qtest_driver())) {
        trace_visws_tpr_unused(machine->smp.cpus, kvm_enabled());
        return NULL;
    }
    tpr = g_new0(VisWSTPR, 1);
    port = memory_region_find(get_system_io(), VAPIC_PORT, 2);
    if (!port.mr) {
        trace_visws_tpr_no_vapic();
        goto fail;
    }
    memory_region_unref(port.mr);
    path = qemu_find_file(QEMU_FILE_TYPE_BIOS, "kvmvapic.bin");
    if (!path || !g_file_get_contents(path, (char **)&tpr->image, &tpr->size,
                                      NULL) ||
        !find_signature(tpr)) {
        warn_report("tpr-patching: kvmvapic.bin not found or not a vapic "
                    "option ROM, off");
        goto fail;
    }
    return tpr;
fail:
    g_free(tpr->image);
    g_free(tpr);
    return NULL;
}

/* A Windows kernel runs: paging on, a KPCR behind FS, low RAM mapped 1:1. */
static bool guest_ready(VisWSTPR *tpr, CPUState *cs)
{
    hwaddr end = TPR_ROM + tpr->size;
    CPUX86State *env = &X86_CPU(cs)->env;
    target_ulong fs;
    uint32_t self;

    cpu_synchronize_state(cs);
    fs = env->segs[R_FS].base;
    if (!(env->cr[0] & CR0_PG_MASK) || fs < KERNEL_BASE ||
        cpu_memory_rw_debug(cs, fs + KPCR_SELF, &self, sizeof(self), 0) < 0 ||
        self != fs) {
        return false;
    }
    for (hwaddr pa = TPR_ROM; pa < end; pa += PAGE) {
        TranslateForDebugResult res;

        if (!cpu_translate_for_debug(cs, KERNEL_BASE + pa, &res) ||
            res.physaddr != pa) {
            return false;
        }
    }
    return true;
}

static int is_rom_alias(Object *child, void *opaque)
{
    MemoryRegion *mr = (MemoryRegion *)object_dynamic_cast(child,
                                                           TYPE_MEMORY_REGION);

    return mr && !strcmp(memory_region_name(mr), "kvmvapic-rom");
}

/* The device adds this alias over the ROM's pages once it accepts the ROM. */
static bool vapic_took_rom(void)
{
    Object *vapic = object_resolve_type_unambiguous("kvmvapic", NULL);

    return vapic && object_child_foreach(vapic, is_rom_alias, NULL);
}

static bool rom_installed(VisWSTPR *tpr)
{
    uint8_t sig[8];

    physical_memory_read(TPR_ROM + tpr->sig_off, sig, sizeof(sig));
    return !memcmp(sig, "kvm aPiC", sizeof(sig));
}

bool visws_tpr_install(VisWSTPR *tpr, CPUState *cs)
{
    CPUX86State *env = &X86_CPU(cs)->env;
    CPUState *saved = current_cpu;
    uint64_t cs_base;
    target_ulong eip;

    physical_memory_write(TPR_ROM, tpr->image, tpr->size);
    /* The option ROM's own start-up is a 16-bit write from inside the ROM. */
    cpu_synchronize_state(cs);
    cs_base = env->segs[R_CS].base;
    eip = env->eip;
    env->segs[R_CS].base = 0;
    env->eip = TPR_ROM;
    current_cpu = cs;
    address_space_stw_le(&address_space_io, VAPIC_PORT, tpr->sig_off,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    current_cpu = saved;
    env->segs[R_CS].base = cs_base;
    env->eip = eip;

    if (!vapic_took_rom()) {
        warn_report("tpr-patching: kvmvapic did not take the ROM");
        return false;
    }
    tpr->done = true;
    trace_visws_tpr_install(tpr->tries);
    return true;
}

void visws_tpr_reset(VisWSTPR *tpr)
{
    static const uint8_t zero[8];

    tpr->done = false;
    tpr->writes = 0;
    tpr->tries = 0;
    /* kvmvapic forgets its ROM on reset, so a stale signature must go. */
    if (rom_installed(tpr)) {
        physical_memory_write(TPR_ROM + tpr->sig_off, zero, sizeof(zero));
    }
}

void visws_tpr_regs_written(void *opaque, int n, int level)
{
    VisWSTPR *tpr = opaque;

    if (!level || !kvm_enabled() || tpr->done || tpr->tries >= MAX_TRIES ||
        !current_cpu || tpr->writes++ % TRY_EVERY) {
        return;
    }
    tpr->tries++;
    if (!guest_ready(tpr, current_cpu)) {
        trace_visws_tpr_look(tpr->tries, tpr->writes);
        return;
    }
    /* A restored snapshot already holds a live ROM. */
    if (rom_installed(tpr)) {
        tpr->done = true;
    } else if (!visws_tpr_install(tpr, current_cpu)) {
        tpr->tries = MAX_TRIES;
    }
}
