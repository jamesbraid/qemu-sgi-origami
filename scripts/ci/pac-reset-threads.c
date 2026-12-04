/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * LD_PRELOAD shim for AArch64 Linux: give every thread made by
 * pthread_create() fresh pointer authentication keys before it runs, as
 * Android's Bionic does.  glibc shares the keys, so without it a coroutine
 * backend that stores a signed address passes a cross-thread resume here and
 * fails on Android.  Build it with -mbranch-protection=none: the thread's
 * entry frames were signed with the old keys.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <linux/prctl.h>

#define ALL_KEYS (PR_PAC_APIAKEY | PR_PAC_APIBKEY | PR_PAC_APDAKEY | \
                  PR_PAC_APDBKEY | PR_PAC_APGAKEY)

struct start {
    void *(*fn)(void *);
    void *arg;
};

static void *start(void *opaque)
{
    struct start s = *(struct start *)opaque;

    free(opaque);
    if (prctl(PR_PAC_RESET_KEYS, ALL_KEYS, 0, 0, 0)) {
        perror("pac-reset-threads: PR_PAC_RESET_KEYS");
        abort();
    }
    return s.fn(s.arg);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*fn)(void *), void *arg)
{
    static int (*real)(pthread_t *, const pthread_attr_t *,
                       void *(*)(void *), void *);
    struct start *s = malloc(sizeof(*s));
    int ret;

    if (!real) {
        real = dlsym(RTLD_NEXT, "pthread_create");
    }
    s->fn = fn;
    s->arg = arg;
    ret = real(thread, attr, start, s);
    if (ret) {
        free(s);
    }
    return ret;
}
