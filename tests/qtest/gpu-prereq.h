/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * GPU prerequisites of the lend tests. Kept out of prereq.h because that
 * header is also used by the unit tests' libqtest stand-in, which cannot
 * include libqtest.h.
 */
#ifndef QTEST_GPU_PREREQ_H
#define QTEST_GPU_PREREQ_H

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#ifdef __linux__
#include <glob.h>
#endif

/*
 * The GPU tests run on a software adapter, which sgi-gpu refuses unless
 * SGI_GPU=software; a caller's own SGI_GPU wins (empty runs on a real GPU).
 * A Linux host with no lavapipe keeps its real GPU, or they would all skip.
 */
static inline void qtest_gpu_software_default(void)
{
#ifdef __linux__
    glob_t lavapipe;
    int found = glob("/usr/share/vulkan/icd.d/lvp_icd*.json", 0, NULL,
                     &lavapipe);

    globfree(&lavapipe);
    if (found) {
        return;
    }
#endif
    g_setenv("SGI_GPU", "software", false);
}

/*
 * Whether an adapter opens for sgi-gpu: the GPU test device reports it, so no
 * machine has to realize. @adapter, if given, gets the adapter's name.
 */
static inline bool qtest_gpu_opens(char **adapter)
{
    QTestState *qts = qtest_init("-M none -S -device x-sgi-gpu-test,id=g");
    bool opens = false;

    for (int i = 0; i < 3000; i++) {
        QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine/peripheral/g', "
                             "'property': 'state'}}");
        const char *state = qdict_get_str(r, "return");
        bool opening = !strcmp(state, "opening");

        opens = !strcmp(state, "ready");
        qobject_unref(r);
        if (!opening) {
            break;
        }
        g_usleep(100 * 1000);
    }
    if (opens && adapter) {
        QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine/peripheral/g', "
                             "'property': 'adapter'}}");

        *adapter = g_strdup(qdict_get_str(r, "return"));
        qobject_unref(r);
    }
    qtest_quit(qts);
    return opens;
}

/*
 * Whether the adapter sgi-gpu opens is WARP, D3D12's software adapter, which
 * cannot build the engines' raster kernels: FXC refuses their loops and DXC
 * runs out of memory after minutes. Always false off Windows.
 */
static inline bool qtest_adapter_is_warp(void)
{
#ifdef _WIN32
    g_autofree char *adapter = NULL;

    return qtest_gpu_opens(&adapter) && strstr(adapter, "Basic Render Driver");
#else
    return false;
#endif
}

#endif
