/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The KONA engine runs a store on its worker after the store returns. A
 * qtest that reads what a store did, a reply in guest memory or a register
 * the stream changes, settles the worker first: the fence quiesces it,
 * resumes it and delivers what the settled stores raised. A device that is
 * not there is no worker to settle.
 */
#ifndef TESTS_QTEST_SGI_KONA_FENCE_H
#define TESTS_QTEST_SGI_KONA_FENCE_H

#include "libqtest.h"
#include "qobject/qdict.h"

static inline void kona_fence_at(QTestState *s, const char *path)
{
    QDict *rsp = qtest_qmp(s, "{'execute': 'qom-set', 'arguments': "
                           "{'path': %s, 'property': "
                           "'x-test-device-fence', 'value': true}}", path);

    qobject_unref(rsp);
}

static inline void kona_fence(QTestState *s)
{
    kona_fence_at(s, "/machine/module0/kona0");
}

static inline uint32_t kona_readl(QTestState *s, uint64_t addr)
{
    kona_fence(s);
    return qtest_readl(s, addr);
}

static inline void kona_memread(QTestState *s, uint64_t addr, void *data,
                                size_t size)
{
    kona_fence(s);
    qtest_memread(s, addr, data, size);
}

#endif
