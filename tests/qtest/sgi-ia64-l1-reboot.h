/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The SAL's controller requests ("* rst", "p N rst", the L2 probe) sent
 * through a node's 16550, and what the machine does about them.
 */
#ifndef SGI_IA64_L1_REBOOT_H
#define SGI_IA64_L1_REBOOT_H

#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

#define L1_SAL_SLOT 18
#define L1_TASK3_RESET 0x0ffff003
#define L1_TASK3_L2 0x1ffff003
#define L1_UART_LSR 0x28

/* The test file's HDLC framer with the L1's check bytes. */
typedef unsigned (*L1Encode)(uint8_t *wire, const uint8_t *payload,
                             unsigned len);

/* Request code 0 with one string argument, from the SAL's slot. */
static inline void l1_text_request(QTestState *qts, L1Encode encode,
                                   uint64_t uart, uint32_t dest,
                                   const char *text)
{
    uint8_t payload[40] = { L1_SAL_SLOT, 0, 0, 0, 0, 0, 0, 1, 1 };
    uint8_t wire[100];
    unsigned len = 9 + strlen(text) + 1;
    unsigned n;

    stl_be_p(payload + 1, dest);
    strcpy((char *)payload + 9, text);
    n = encode(wire, payload, len);
    for (unsigned i = 0; i < n; i++) {
        qtest_writeb(qts, uart, wire[i]);
    }
}

/* The next bytes in @uart's receive FIFO are a no-argument reply. */
static inline void l1_expect_status(QTestState *qts, L1Encode encode,
                                    uint64_t uart, int32_t status)
{
    uint8_t payload[6] = { 0x20 | L1_SAL_SLOT, 0, 0, 0, 0, 0 };
    uint8_t want[40];
    unsigned n;

    stl_be_p(payload + 1, status);
    n = encode(want, payload, sizeof(payload));
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(qtest_readb(qts, uart + L1_UART_LSR) & 1, ==, 1);
        g_assert_cmphex(qtest_readb(qts, uart), ==, want[i]);
    }
    g_assert_cmphex(qtest_readb(qts, uart + L1_UART_LSR) & 1, ==, 0);
}

static inline void l1_expect_silent(QTestState *qts, uint64_t uart)
{
    g_assert_cmphex(qtest_readb(qts, uart + L1_UART_LSR) & 1, ==, 0);
}

/*
 * The reset the guest asked for, as @event: RESET after a machine reset, which
 * also clears the reply, or SHUTDOWN under "-action reboot=shutdown", which
 * leaves the reply to read.
 */
#define L1_NO_REBOOT "-action reboot=shutdown -action shutdown=pause"

static inline void l1_expect_guest_event(QTestState *qts, const char *event)
{
    QDict *ev = qtest_qmp_eventwait_ref(qts, event);
    QDict *data = qdict_get_qdict(ev, "data");

    g_assert_true(qdict_get_bool(data, "guest"));
    g_assert_cmpstr(qdict_get_str(data, "reason"), ==, "guest-reset");
    qobject_unref(ev);
}

static inline bool l1_count_reset(QTestState *qts, const char *name,
                                  QDict *event, void *opaque)
{
    unsigned *seen = opaque;

    *seen += !strcmp(name, "RESET");
    return false;
}

/* Counts RESET events from now on; they stay queued for the waits. */
static inline void l1_watch_resets(QTestState *qts, unsigned *seen)
{
    *seen = 0;
    qtest_qmp_set_event_callback(qts, l1_count_reset, seen);
}

/* No reset ran: the next qtest command follows any reset the last asked for. */
static inline void l1_expect_no_reset(QTestState *qts, const unsigned *seen)
{
    qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
    g_assert_cmpuint(*seen, ==, 0);
}

#endif
