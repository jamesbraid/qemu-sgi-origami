/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Release the x-gpu boards and close the GPU before exit(): NVIDIA's atexit
 * handler runs before any exit notifier, so those are too late.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/notify.h"
#include "system/runstate.h"
#include "system/runstate-action.h"
#include "system/system.h"
#include "hw/display/sgi-gpu.h"

static QLIST_HEAD(, SgiGpuRelease) releases =
    QLIST_HEAD_INITIALIZER(releases);
static bool registered, released, check;

static void sgi_gpu_release_all(void)
{
    SgiGpuRelease *r;
    int left;

    if (released) {
        return;
    }
    released = true;
    while ((r = QLIST_FIRST(&releases))) {
        QLIST_REMOVE(r, next);
        r->release(r->opaque);
    }
    left = sgi_gpu_close();
    if (left && check) {
        error_report("sgi-gpu: close left %d users", left);
        abort();
    }
}

static void sgi_gpu_release_shutdown(Notifier *n, void *data)
{
    /* The VM stays and can be continued. */
    if (shutdown_action == SHUTDOWN_ACTION_PAUSE) {
        return;
    }
    /* vm_shutdown() calls no handler when the VM is not live. */
    if (!runstate_is_live(runstate_get())) {
        sgi_gpu_release_all();
    }
}

static void sgi_gpu_release_vm_state(void *opaque, bool running,
                                     RunState state)
{
    if (!running && state == RUN_STATE_SHUTDOWN &&
        shutdown_action != SHUTDOWN_ACTION_PAUSE) {
        sgi_gpu_release_all();
    }
}

/* Too late to help, but it flags an exit that left the GPU open. */
static void sgi_gpu_release_exit(Notifier *n, void *data)
{
    if (!released || sgi_gpu_ready(sgi_gpu_open())) {
        error_report("sgi-gpu: exiting without closing the GPU");
        abort();
    }
}

void sgi_gpu_add_release(SgiGpuRelease *r, void (*release)(void *opaque),
                         void *opaque)
{
    static Notifier shutdown = { .notify = sgi_gpu_release_shutdown };
    static Notifier at_exit = { .notify = sgi_gpu_release_exit };

    r->release = release;
    r->opaque = opaque;
    QLIST_INSERT_HEAD(&releases, r, next);
    if (registered) {
        return;
    }
    registered = true;
    qemu_register_shutdown_notifier(&shutdown);
    qemu_add_vm_change_state_handler_prio(sgi_gpu_release_vm_state, NULL,
                                          INT_MIN);
    if (getenv("SGI_GPU_CLOSE_CHECK")) {
        check = true;
        qemu_add_exit_notifier(&at_exit);
    }
}

void sgi_gpu_remove_release(SgiGpuRelease *r)
{
    QLIST_SAFE_REMOVE(r, next);
}

bool sgi_gpu_disabled_by_env(void)
{
    const char *mode = getenv("SGI_GPU");

    return mode && !g_ascii_strcasecmp(mode, "off");
}

void sgi_gpu_realize_error(SgiGpu *gpu, const char *who, Error **errp)
{
    const char *why = gpu ? sgi_gpu_lost(gpu) : NULL;

    if (why) {
        error_setg(errp, "%s: the engine could not be built: %s", who, why);
    } else {
        error_setg(errp, "%s: the engine could not be built (see the "
                   "message above)", who);
    }
}
